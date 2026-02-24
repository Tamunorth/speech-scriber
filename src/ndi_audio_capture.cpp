#include "ndi_audio_capture.h"

#include <iostream>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <chrono>
#include <thread>

// ── Constructor / Destructor ────────────────────────────────────

NdiAudioCapture::NdiAudioCapture(int sampleRate, float windowSeconds)
    : m_sampleRate(sampleRate),
      m_windowSamples(static_cast<int>(sampleRate * windowSeconds)),
      m_buffer(m_windowSamples, 0.0f) {
}

NdiAudioCapture::~NdiAudioCapture() {
    stop();
}

// ── initialize() — load NDI DLL and bind function pointers ──────

bool NdiAudioCapture::initialize() {
#ifdef _WIN32
    // Try loading the DLL from the same directory as the executable first
    // (the Flutter app bundles it there), then fall back to system search.
    m_ndiDll = LoadLibraryA("Processing.NDI.Lib.x64.dll");
    if (!m_ndiDll) {
        std::cerr << "NDI: Could not load Processing.NDI.Lib.x64.dll\n";
        return false;
    }

    // Helper macro for loading function pointers
    #define LOAD_NDI_FN(name) \
        m_##name = reinterpret_cast<pfn_##name>(GetProcAddress(m_ndiDll, #name)); \
        if (!m_##name) { \
            std::cerr << "NDI: Could not find " #name " in DLL\n"; \
            FreeLibrary(m_ndiDll); m_ndiDll = nullptr; \
            return false; \
        }

    LOAD_NDI_FN(NDIlib_initialize)
    LOAD_NDI_FN(NDIlib_destroy)
    LOAD_NDI_FN(NDIlib_find_create_v2)
    LOAD_NDI_FN(NDIlib_find_destroy)
    LOAD_NDI_FN(NDIlib_find_wait_for_sources)
    LOAD_NDI_FN(NDIlib_find_get_current_sources)
    LOAD_NDI_FN(NDIlib_recv_create_v3)
    LOAD_NDI_FN(NDIlib_recv_destroy)
    LOAD_NDI_FN(NDIlib_recv_capture_v2)
    LOAD_NDI_FN(NDIlib_recv_free_audio_v2)
    LOAD_NDI_FN(NDIlib_recv_free_video_v2)
    LOAD_NDI_FN(NDIlib_recv_free_metadata)

    #undef LOAD_NDI_FN

    // Initialize the NDI library
    if (!m_NDIlib_initialize()) {
        std::cerr << "NDI: NDIlib_initialize() failed (CPU not supported?)\n";
        FreeLibrary(m_ndiDll);
        m_ndiDll = nullptr;
        return false;
    }

    return true;
#else
    std::cerr << "NDI: Only Windows is supported\n";
    return false;
#endif
}

// ── listSources() — discover NDI sources on the network ─────────

std::vector<NdiSource> NdiAudioCapture::listSources(uint32_t timeoutMs) {
    std::vector<NdiSource> result;

    if (!m_NDIlib_find_create_v2) return result;

    NDIlib_find_create_t findSettings{};
    findSettings.show_local_sources = true;
    findSettings.p_groups           = nullptr;
    findSettings.p_extra_ips        = nullptr;

    NDIlib_find_instance_t finder = m_NDIlib_find_create_v2(&findSettings);
    if (!finder) {
        std::cerr << "NDI: Could not create finder\n";
        return result;
    }

    // Wait for sources to appear (up to timeoutMs)
    m_NDIlib_find_wait_for_sources(finder, timeoutMs);

    uint32_t numSources = 0;
    const NDIlib_source_t* sources = m_NDIlib_find_get_current_sources(finder, &numSources);

    for (uint32_t i = 0; i < numSources; i++) {
        NdiSource src;
        src.name = sources[i].p_ndi_name ? sources[i].p_ndi_name : "";
        src.url  = sources[i].p_url_address ? sources[i].p_url_address : "";
        result.push_back(std::move(src));
    }

    m_NDIlib_find_destroy(finder);
    return result;
}

// ── connect() — find source by name and create a receiver ───────

bool NdiAudioCapture::connect(const std::string& sourceName) {
    if (!m_NDIlib_find_create_v2 || !m_NDIlib_recv_create_v3) return false;

    // Create a finder and wait for sources
    NDIlib_find_create_t findSettings{};
    findSettings.show_local_sources = true;
    findSettings.p_groups           = nullptr;
    findSettings.p_extra_ips        = nullptr;

    m_finder = m_NDIlib_find_create_v2(&findSettings);
    if (!m_finder) {
        std::cerr << "NDI: Could not create finder\n";
        return false;
    }

    // Poll for up to 5 seconds to find the named source
    const NDIlib_source_t* matchedSource = nullptr;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (std::chrono::steady_clock::now() < deadline) {
        m_NDIlib_find_wait_for_sources(m_finder, 1000);

        uint32_t numSources = 0;
        const NDIlib_source_t* sources = m_NDIlib_find_get_current_sources(m_finder, &numSources);

        for (uint32_t i = 0; i < numSources; i++) {
            if (sources[i].p_ndi_name && sourceName == sources[i].p_ndi_name) {
                matchedSource = &sources[i];
                break;
            }
        }
        if (matchedSource) break;
    }

    if (!matchedSource) {
        std::cerr << "NDI: Source not found: " << sourceName << "\n";
        m_NDIlib_find_destroy(m_finder);
        m_finder = nullptr;
        return false;
    }

    // Create receiver — audio only bandwidth to save resources
    NDIlib_recv_create_v3_t recvSettings{};
    recvSettings.source_to_connect_to = *matchedSource;
    recvSettings.color_format         = NDIlib_recv_color_format_best;
    recvSettings.bandwidth            = NDIlib_recv_bandwidth_audio_only;
    recvSettings.allow_video_fields   = false;
    recvSettings.p_ndi_recv_name      = "Sermon Scribe NDI Receiver";

    m_receiver = m_NDIlib_recv_create_v3(&recvSettings);
    if (!m_receiver) {
        std::cerr << "NDI: Could not create receiver\n";
        m_NDIlib_find_destroy(m_finder);
        m_finder = nullptr;
        return false;
    }

    std::cout << "  NDI: Connected to " << sourceName << "\n";
    return true;
}

// ── captureLoop() — blocking loop that fills the ring buffer ────

void NdiAudioCapture::captureLoop() {
    if (!m_receiver) return;

    m_running.store(true);
    m_stopRequested.store(false);

    while (!m_stopRequested.load()) {
        NDIlib_audio_frame_v2_t audioFrame{};
        audioFrame.sample_rate           = 48000;
        audioFrame.no_channels           = 2;
        audioFrame.no_samples            = 0;
        audioFrame.timecode              = 0;
        audioFrame.p_data                = nullptr;
        audioFrame.channel_stride_in_bytes = 0;
        audioFrame.p_metadata            = nullptr;
        audioFrame.timestamp             = 0;

        NDIlib_frame_type_e frameType = m_NDIlib_recv_capture_v2(
            m_receiver,
            nullptr,       // no video
            &audioFrame,
            nullptr,       // no metadata
            500            // 500 ms timeout
        );

        switch (frameType) {
            case NDIlib_frame_type_audio: {
                if (audioFrame.p_data && audioFrame.no_samples > 0) {
                    // Resample to 16 kHz mono and write into ring buffer
                    auto resampled = resampleToMono16k(
                        audioFrame.p_data,
                        audioFrame.no_samples,
                        audioFrame.no_channels,
                        audioFrame.channel_stride_in_bytes,
                        audioFrame.sample_rate
                    );
                    writeToBuffer(resampled.data(), static_cast<int>(resampled.size()));
                }
                m_NDIlib_recv_free_audio_v2(m_receiver, &audioFrame);
                break;
            }

            case NDIlib_frame_type_error:
                std::cerr << "NDI: Receiver error\n";
                m_stopRequested.store(true);
                break;

            case NDIlib_frame_type_none:
                // Timeout — no data received, just loop again
                break;

            default:
                // Video/metadata/status — ignore
                break;
        }
    }

    m_running.store(false);
}

// ── stop() — signal capture loop to exit and clean up ───────────

void NdiAudioCapture::stop() {
    m_stopRequested.store(true);

    // Wait for capture loop to finish
    while (m_running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (m_receiver && m_NDIlib_recv_destroy) {
        m_NDIlib_recv_destroy(m_receiver);
        m_receiver = nullptr;
    }

    if (m_finder && m_NDIlib_find_destroy) {
        m_NDIlib_find_destroy(m_finder);
        m_finder = nullptr;
    }

    if (m_NDIlib_destroy) {
        m_NDIlib_destroy();
    }

    // Null out all function pointers so repeated stop() calls are safe
    m_NDIlib_initialize = nullptr;
    m_NDIlib_destroy = nullptr;
    m_NDIlib_find_create_v2 = nullptr;
    m_NDIlib_find_destroy = nullptr;
    m_NDIlib_find_wait_for_sources = nullptr;
    m_NDIlib_find_get_current_sources = nullptr;
    m_NDIlib_recv_create_v3 = nullptr;
    m_NDIlib_recv_destroy = nullptr;
    m_NDIlib_recv_capture_v2 = nullptr;
    m_NDIlib_recv_free_audio_v2 = nullptr;
    m_NDIlib_recv_free_video_v2 = nullptr;
    m_NDIlib_recv_free_metadata = nullptr;

#ifdef _WIN32
    if (m_ndiDll) {
        FreeLibrary(m_ndiDll);
        m_ndiDll = nullptr;
    }
#endif
}

// ── getAudioWindow() — same interface as AudioCapture ───────────

std::vector<float> NdiAudioCapture::getAudioWindow() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_buffer;
}

// ── writeToBuffer() — shift-left ring buffer write ──────────────

void NdiAudioCapture::writeToBuffer(const float* samples, int count) {
    if (count <= 0) return;

    std::lock_guard<std::mutex> lock(m_mutex);
    int bufSize = m_windowSamples;

    if (count >= bufSize) {
        // New data fills entire buffer — copy last bufSize samples
        std::memcpy(m_buffer.data(), samples + (count - bufSize), bufSize * sizeof(float));
    } else {
        // Shift old data left
        std::memmove(m_buffer.data(),
                     m_buffer.data() + count,
                     (bufSize - count) * sizeof(float));
        // Copy new data to end
        std::memcpy(m_buffer.data() + (bufSize - count),
                    samples, count * sizeof(float));
    }
}

// ── resampleToMono16k() — downsample NDI audio to 16 kHz mono ──

std::vector<float> NdiAudioCapture::resampleToMono16k(
    const float* data,
    int numSamples,
    int numChannels,
    int channelStrideBytes,
    int srcSampleRate)
{
    if (!data || numSamples <= 0 || numChannels <= 0 || srcSampleRate <= 0) {
        return {};
    }

    // NDI delivers audio in planar float format:
    //   Channel 0: data[0 .. numSamples-1]
    //   Channel 1: data[channelStride/4 .. channelStride/4 + numSamples-1]
    //   ...
    // channelStrideBytes is the byte offset between channel starts.

    int channelStrideSamples = (channelStrideBytes > 0)
        ? channelStrideBytes / static_cast<int>(sizeof(float))
        : numSamples;

    // Step 1: Mix down to mono by averaging all channels
    std::vector<float> mono(numSamples);
    float invChannels = 1.0f / static_cast<float>(numChannels);

    for (int s = 0; s < numSamples; s++) {
        float sum = 0.0f;
        for (int ch = 0; ch < numChannels; ch++) {
            sum += data[ch * channelStrideSamples + s];
        }
        mono[s] = sum * invChannels;
    }

    // Step 2: Resample to target rate using linear interpolation
    if (srcSampleRate == m_sampleRate) {
        return mono; // Already at target rate
    }

    double ratio = static_cast<double>(srcSampleRate) / static_cast<double>(m_sampleRate);
    int outSamples = static_cast<int>(std::floor(numSamples / ratio));
    if (outSamples <= 0) return {};

    std::vector<float> resampled(outSamples);
    for (int i = 0; i < outSamples; i++) {
        double srcPos = i * ratio;
        int idx0 = static_cast<int>(srcPos);
        int idx1 = (std::min)(idx0 + 1, numSamples - 1);
        float frac = static_cast<float>(srcPos - idx0);
        resampled[i] = mono[idx0] * (1.0f - frac) + mono[idx1] * frac;
    }

    return resampled;
}
