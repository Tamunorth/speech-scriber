#include "audio_capture.h"
#include <portaudio.h>
#include <pa_win_wasapi.h>

// paWinWasapiLoopback may not be defined in older PortAudio versions
#ifndef paWinWasapiLoopback
#define paWinWasapiLoopback (static_cast<PaWasapiFlags>(1 << 8))
#endif

#include <iostream>
#include <algorithm>
#include <cstring>
#include <cmath>

AudioCapture::AudioCapture(int sampleRate, float windowSeconds)
    : m_sampleRate(sampleRate),
      m_windowSamples(static_cast<int>(sampleRate * windowSeconds)),
      m_ring(RING_SIZE, 0.0f) {
    Pa_Initialize();
}

AudioCapture::~AudioCapture() {
    stop();
    Pa_Terminate();
}

std::vector<std::pair<int, std::string>> AudioCapture::listDevices() const {
    std::vector<std::pair<int, std::string>> devices;
    int numDevices = Pa_GetDeviceCount();

    // Find the WASAPI host API index — the modern Windows audio API.
    // Filtering to WASAPI prevents each physical device from appearing
    // 2-4 times across MME, DirectSound, WDM-KS, and WASAPI.
    PaHostApiIndex wasapiIndex = -1;
    for (PaHostApiIndex i = 0; i < Pa_GetHostApiCount(); i++) {
        const PaHostApiInfo* apiInfo = Pa_GetHostApiInfo(i);
        if (apiInfo && apiInfo->type == paWASAPI) {
            wasapiIndex = i;
            break;
        }
    }

    // List WASAPI input devices
    for (int i = 0; i < numDevices; ++i) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
        if (!info || info->maxInputChannels <= 0) continue;

        // If WASAPI is available, only list WASAPI devices.
        // Fall back to listing all devices if WASAPI isn't found.
        if (wasapiIndex >= 0 && info->hostApi != wasapiIndex) continue;

        devices.push_back({i, std::string(info->name)});
    }

    // Also list WASAPI loopback (system audio output) devices
    if (wasapiIndex >= 0) {
        for (int i = 0; i < numDevices; ++i) {
            const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
            if (!info || info->maxOutputChannels <= 0) continue;
            if (info->hostApi != wasapiIndex) continue;

            // Skip if already listed as an input device
            bool alreadyListed = false;
            for (const auto& d : devices) {
                if (d.first == i) { alreadyListed = true; break; }
            }
            if (alreadyListed) continue;

            devices.push_back({i, std::string(info->name) + " [Loopback]"});
        }
    }

    return devices;
}

bool AudioCapture::start(int deviceIndex) {
    if (m_running.load()) return true;

    PaStreamParameters inputParams;
    std::memset(&inputParams, 0, sizeof(inputParams));

    if (deviceIndex < 0) {
        inputParams.device = Pa_GetDefaultInputDevice();
    } else {
        inputParams.device = deviceIndex;
    }

    if (inputParams.device == paNoDevice) {
        std::cerr << "Error: No input device available.\n";
        return false;
    }

    const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(inputParams.device);
    if (!deviceInfo) {
        std::cerr << "Error: Could not get device info.\n";
        return false;
    }

    // Determine if this is a loopback device (output-only device selected
    // from the "[Loopback]" entries in listDevices).
    bool isLoopback = (deviceInfo->maxInputChannels <= 0 &&
                       deviceInfo->maxOutputChannels > 0);

    // Configure WASAPI auto-convert so Windows handles resampling from the
    // device's native rate (typically 48 kHz) to our requested 16 kHz.
    PaWasapiStreamInfo wasapiInfo;
    std::memset(&wasapiInfo, 0, sizeof(wasapiInfo));
    wasapiInfo.size        = sizeof(PaWasapiStreamInfo);
    wasapiInfo.hostApiType = paWASAPI;
    wasapiInfo.version     = 1;
    wasapiInfo.flags       = paWinWasapiAutoConvert;

    // Enable loopback flag for output devices used as capture sources
    if (isLoopback) {
        wasapiInfo.flags |= paWinWasapiLoopback;
    }

    const PaHostApiInfo* hostApi = Pa_GetHostApiInfo(deviceInfo->hostApi);
    bool isWasapi = hostApi && hostApi->type == paWASAPI;

    inputParams.channelCount = 1;
    inputParams.sampleFormat = paFloat32;
    inputParams.suggestedLatency = deviceInfo->defaultHighInputLatency;
    inputParams.hostApiSpecificStreamInfo = isWasapi ? &wasapiInfo : nullptr;

    PaError err = Pa_OpenStream(
        reinterpret_cast<PaStream**>(&m_stream),
        &inputParams,
        nullptr,        // no output
        m_sampleRate,
        0,              // let PortAudio choose optimal buffer size per device
        paClipOff,
        &AudioCapture::paCallback,
        this
    );

    if (err != paNoError && deviceIndex >= 0) {
        // Requested device failed — fall back to the system default.
        std::cerr << "PortAudio: device " << deviceIndex
                  << " failed (" << Pa_GetErrorText(err)
                  << "), falling back to default input.\n";

        inputParams.device = Pa_GetDefaultInputDevice();
        if (inputParams.device == paNoDevice) {
            std::cerr << "Error: No default input device available.\n";
            return false;
        }
        deviceInfo = Pa_GetDeviceInfo(inputParams.device);
        if (!deviceInfo) {
            std::cerr << "Error: Could not get default device info.\n";
            return false;
        }
        inputParams.suggestedLatency = deviceInfo->defaultHighInputLatency;
        hostApi = Pa_GetHostApiInfo(deviceInfo->hostApi);
        isWasapi = hostApi && hostApi->type == paWASAPI;

        // Reset WASAPI info for fallback (no loopback on default input)
        wasapiInfo.flags = paWinWasapiAutoConvert;
        inputParams.hostApiSpecificStreamInfo = isWasapi ? &wasapiInfo : nullptr;

        err = Pa_OpenStream(
            reinterpret_cast<PaStream**>(&m_stream),
            &inputParams,
            nullptr,
            m_sampleRate,
            0,
            paClipOff,
            &AudioCapture::paCallback,
            this
        );
    }

    if (err != paNoError) {
        std::cerr << "PortAudio error (open): " << Pa_GetErrorText(err) << "\n";
        return false;
    }

    err = Pa_StartStream(reinterpret_cast<PaStream*>(m_stream));
    if (err != paNoError) {
        std::cerr << "PortAudio error (start): " << Pa_GetErrorText(err) << "\n";
        Pa_CloseStream(reinterpret_cast<PaStream*>(m_stream));
        m_stream = nullptr;
        return false;
    }

    m_running.store(true);
    std::cout << "  Audio capture started: " << deviceInfo->name
              << (isLoopback ? " [Loopback]" : "") << "\n";
    return true;
}

void AudioCapture::stop() {
    if (!m_running.load()) return;
    m_running.store(false);

    if (m_stream) {
        Pa_StopStream(reinterpret_cast<PaStream*>(m_stream));
        Pa_CloseStream(reinterpret_cast<PaStream*>(m_stream));
        m_stream = nullptr;
    }
}

// ── High-pass filter (80 Hz 2nd-order Butterworth at 16 kHz) ────────────
//
// Direct Form I: y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] - a1*y[n-1] - a2*y[n-2]
//
// Coefficients computed via bilinear transform for a 2nd-order Butterworth
// high-pass filter with cutoff = 80 Hz, sample rate = 16000 Hz.
float AudioCapture::applyHighPass(float sample) {
    constexpr float b0 =  0.96927808f;
    constexpr float b1 = -1.93855615f;
    constexpr float b2 =  0.96927808f;
    constexpr float a1 = -1.93803772f;
    constexpr float a2 =  0.93907458f;

    float y = b0 * sample + b1 * m_hpX1 + b2 * m_hpX2
                          - a1 * m_hpY1 - a2 * m_hpY2;
    m_hpX2 = m_hpX1; m_hpX1 = sample;
    m_hpY2 = m_hpY1; m_hpY1 = y;
    return y;
}

// ── Lock-free reads ─────────────────────────────────────────────────────

std::vector<float> AudioCapture::getAudioWindow() const {
    size_t wp = m_writePos.load(std::memory_order_acquire);
    std::vector<float> result(m_windowSamples);

    // Read the last m_windowSamples from the ring buffer
    size_t start = (wp >= static_cast<size_t>(m_windowSamples))
                     ? (wp - m_windowSamples) : 0;
    size_t count = wp - start;

    // Zero-fill if not enough data yet
    size_t zeroFill = m_windowSamples - count;
    std::fill(result.begin(), result.begin() + zeroFill, 0.0f);

    for (size_t i = 0; i < count; ++i) {
        result[zeroFill + i] = m_ring[(start + i) & RING_MASK];
    }

    return result;
}

size_t AudioCapture::getNewAudio(float* out, size_t maxSamples) {
    size_t wp = m_writePos.load(std::memory_order_acquire);
    size_t available = wp - m_readPos;

    if (available > RING_SIZE) {
        // Reader fell behind — skip to most recent data
        m_readPos = wp - RING_SIZE;
        available = RING_SIZE;
    }

    size_t toRead = std::min(available, maxSamples);
    for (size_t i = 0; i < toRead; ++i) {
        out[i] = m_ring[(m_readPos + i) & RING_MASK];
    }
    m_readPos += toRead;
    return toRead;
}

// ── PortAudio callback (single producer) ────────────────────────────────

int AudioCapture::paCallback(const void* input, void* /*output*/,
                              unsigned long frameCount,
                              const PaStreamCallbackTimeInfo* /*timeInfo*/,
                              PaStreamCallbackFlags statusFlags,
                              void* userData) {
    auto* self = static_cast<AudioCapture*>(userData);
    const float* in = static_cast<const float*>(input);

    if (statusFlags & paInputOverflow) {
        fprintf(stderr, "Warning: audio input overflow detected\n");
    }

    if (!in) return paContinue;

    size_t wp = self->m_writePos.load(std::memory_order_relaxed);
    for (unsigned long i = 0; i < frameCount; ++i) {
        float filtered = self->applyHighPass(in[i]);
        self->m_ring[wp & RING_MASK] = filtered;
        ++wp;
    }
    self->m_writePos.store(wp, std::memory_order_release);

    return paContinue;
}
