#include "audio_capture.h"
#include <portaudio.h>
#include <pa_win_wasapi.h>
#include <iostream>
#include <algorithm>
#include <cstring>

AudioCapture::AudioCapture(int sampleRate, float windowSeconds)
    : m_sampleRate(sampleRate),
      m_windowSamples(static_cast<int>(sampleRate * windowSeconds)),
      m_buffer(m_windowSamples, 0.0f) {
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

    for (int i = 0; i < numDevices; ++i) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
        if (!info || info->maxInputChannels <= 0) continue;

        // If WASAPI is available, only list WASAPI devices.
        // Fall back to listing all devices if WASAPI isn't found.
        if (wasapiIndex >= 0 && info->hostApi != wasapiIndex) continue;

        devices.push_back({i, std::string(info->name)});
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

    // Configure WASAPI auto-convert so Windows handles resampling from the
    // device's native rate (typically 48 kHz) to our requested 16 kHz.
    PaWasapiStreamInfo wasapiInfo;
    std::memset(&wasapiInfo, 0, sizeof(wasapiInfo));
    wasapiInfo.size        = sizeof(PaWasapiStreamInfo);
    wasapiInfo.hostApiType = paWASAPI;
    wasapiInfo.version     = 1;
    wasapiInfo.flags       = paWinWasapiAutoConvert;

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
    std::cout << "  Audio capture started: " << deviceInfo->name << "\n";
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

std::vector<float> AudioCapture::getAudioWindow() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_buffer;
}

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

    std::lock_guard<std::mutex> lock(self->m_mutex);

    int samplesToShift = static_cast<int>(frameCount);
    int bufSize = self->m_windowSamples;

    // Shift buffer left and append new data
    if (samplesToShift >= bufSize) {
        // New data fills entire buffer
        std::memcpy(self->m_buffer.data(), in + (samplesToShift - bufSize), bufSize * sizeof(float));
    } else {
        // Shift old data left
        std::memmove(self->m_buffer.data(),
                     self->m_buffer.data() + samplesToShift,
                     (bufSize - samplesToShift) * sizeof(float));
        // Copy new data to end
        std::memcpy(self->m_buffer.data() + (bufSize - samplesToShift),
                    in, samplesToShift * sizeof(float));
    }

    return paContinue;
}
