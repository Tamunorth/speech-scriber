#pragma once

#include <vector>
#include <string>
#include <atomic>
#include <mutex>
#include <functional>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>
#endif

// ── NDI Type Definitions (subset for audio receive) ─────────────
// These mirror the NDI SDK structs so we can dynamically load the DLL
// without requiring the SDK to be installed at build time.

struct NDIlib_source_t {
    const char* p_ndi_name;
    const char* p_url_address;
};

struct NDIlib_find_create_t {
    bool        show_local_sources;
    const char* p_groups;
    const char* p_extra_ips;
};

enum NDIlib_frame_type_e {
    NDIlib_frame_type_none          = 0,
    NDIlib_frame_type_video         = 1,
    NDIlib_frame_type_audio         = 2,
    NDIlib_frame_type_metadata      = 3,
    NDIlib_frame_type_error         = 4,
    NDIlib_frame_type_status_change = 100,
};

enum NDIlib_recv_bandwidth_e {
    NDIlib_recv_bandwidth_metadata_only = -10,
    NDIlib_recv_bandwidth_audio_only    =  10,
    NDIlib_recv_bandwidth_lowest        =   0,
    NDIlib_recv_bandwidth_highest       = 100,
};

enum NDIlib_recv_color_format_e {
    NDIlib_recv_color_format_BGRX_BGRA = 0,
    NDIlib_recv_color_format_UYVY_BGRA = 1,
    NDIlib_recv_color_format_RGBX_RGBA = 2,
    NDIlib_recv_color_format_UYVY_RGBA = 3,
    NDIlib_recv_color_format_best      = 100,
};

struct NDIlib_recv_create_v3_t {
    NDIlib_source_t             source_to_connect_to;
    NDIlib_recv_color_format_e  color_format;
    NDIlib_recv_bandwidth_e     bandwidth;
    bool                        allow_video_fields;
    const char*                 p_ndi_recv_name;
};

// Audio frame v2 — p_data is float* planar audio
struct NDIlib_audio_frame_v2_t {
    int         sample_rate;
    int         no_channels;
    int         no_samples;
    int64_t     timecode;
    float*      p_data;
    int         channel_stride_in_bytes;
    const char* p_metadata;
    int64_t     timestamp;
};

// Video frame v2 (we don't use it but capture_v2 requires its pointer)
struct NDIlib_video_frame_v2_t_recv {
    int         xres;
    int         yres;
    int         FourCC;
    int         frame_rate_N;
    int         frame_rate_D;
    float       picture_aspect_ratio;
    int         frame_format_type;
    int64_t     timecode;
    uint8_t*    p_data;
    int         line_stride_in_bytes;
    const char* p_metadata;
    int64_t     timestamp;
};

// Metadata frame
struct NDIlib_metadata_frame_t {
    int         length;
    int64_t     timecode;
    char*       p_data;
};

// Opaque handle types
typedef void* NDIlib_find_instance_t;
typedef void* NDIlib_recv_instance_t;

// ── NDI Function Pointer Types ──────────────────────────────────
using pfn_NDIlib_initialize           = bool (*)();
using pfn_NDIlib_destroy              = void (*)();
using pfn_NDIlib_find_create_v2       = NDIlib_find_instance_t (*)(const NDIlib_find_create_t* p_create_settings);
using pfn_NDIlib_find_destroy         = void (*)(NDIlib_find_instance_t p_instance);
using pfn_NDIlib_find_wait_for_sources = bool (*)(NDIlib_find_instance_t p_instance, uint32_t timeout_in_ms);
using pfn_NDIlib_find_get_current_sources = const NDIlib_source_t* (*)(NDIlib_find_instance_t p_instance, uint32_t* p_no_sources);
using pfn_NDIlib_recv_create_v3       = NDIlib_recv_instance_t (*)(const NDIlib_recv_create_v3_t* p_create_settings);
using pfn_NDIlib_recv_destroy         = void (*)(NDIlib_recv_instance_t p_instance);
using pfn_NDIlib_recv_capture_v2      = NDIlib_frame_type_e (*)(
    NDIlib_recv_instance_t p_instance,
    NDIlib_video_frame_v2_t_recv* p_video_data,
    NDIlib_audio_frame_v2_t* p_audio_data,
    NDIlib_metadata_frame_t* p_metadata,
    uint32_t timeout_in_ms);
using pfn_NDIlib_recv_free_audio_v2   = void (*)(NDIlib_recv_instance_t p_instance, const NDIlib_audio_frame_v2_t* p_audio_data);
using pfn_NDIlib_recv_free_video_v2   = void (*)(NDIlib_recv_instance_t p_instance, const NDIlib_video_frame_v2_t_recv* p_video_data);
using pfn_NDIlib_recv_free_metadata   = void (*)(NDIlib_recv_instance_t p_instance, const NDIlib_metadata_frame_t* p_metadata);

// ── NdiSource — for listSources() result ────────────────────────
struct NdiSource {
    std::string name;
    std::string url;
};

// ── NdiAudioCapture ─────────────────────────────────────────────
// Dynamically loads the NDI runtime DLL and captures audio from an
// NDI source, resampling to 16 kHz mono and writing into the same
// ring buffer format that AudioCapture/PortAudio uses.
class NdiAudioCapture {
public:
    NdiAudioCapture(int sampleRate = 16000, float windowSeconds = 4.0f);
    ~NdiAudioCapture();

    // Load the NDI runtime DLL and initialize the library.
    // Returns false if the DLL is not found or init fails.
    bool initialize();

    // Discover NDI sources on the network (blocks up to timeoutMs).
    std::vector<NdiSource> listSources(uint32_t timeoutMs = 3000);

    // Connect to an NDI source by name. Returns false if not found.
    bool connect(const std::string& sourceName);

    // Blocking capture loop — runs until stop() is called.
    // Resamples audio to 16 kHz mono and writes into the ring buffer.
    void captureLoop();

    // Signal the capture loop to exit and clean up.
    void stop();

    // Get the current audio window (thread-safe copy) — same interface
    // as AudioCapture::getAudioWindow().
    std::vector<float> getAudioWindow() const;

    bool isRunning() const { return m_running.load(); }

private:
    // Audio ring buffer (matches AudioCapture layout)
    int m_sampleRate;
    int m_windowSamples;
    std::vector<float> m_buffer;
    mutable std::mutex m_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};

    // NDI handles
    NDIlib_find_instance_t m_finder  = nullptr;
    NDIlib_recv_instance_t m_receiver = nullptr;

#ifdef _WIN32
    HMODULE m_ndiDll = nullptr;
#endif

    // NDI function pointers
    pfn_NDIlib_initialize               m_NDIlib_initialize = nullptr;
    pfn_NDIlib_destroy                  m_NDIlib_destroy = nullptr;
    pfn_NDIlib_find_create_v2           m_NDIlib_find_create_v2 = nullptr;
    pfn_NDIlib_find_destroy             m_NDIlib_find_destroy = nullptr;
    pfn_NDIlib_find_wait_for_sources    m_NDIlib_find_wait_for_sources = nullptr;
    pfn_NDIlib_find_get_current_sources m_NDIlib_find_get_current_sources = nullptr;
    pfn_NDIlib_recv_create_v3           m_NDIlib_recv_create_v3 = nullptr;
    pfn_NDIlib_recv_destroy             m_NDIlib_recv_destroy = nullptr;
    pfn_NDIlib_recv_capture_v2          m_NDIlib_recv_capture_v2 = nullptr;
    pfn_NDIlib_recv_free_audio_v2       m_NDIlib_recv_free_audio_v2 = nullptr;
    pfn_NDIlib_recv_free_video_v2       m_NDIlib_recv_free_video_v2 = nullptr;
    pfn_NDIlib_recv_free_metadata       m_NDIlib_recv_free_metadata = nullptr;

    // Write resampled 16 kHz mono samples into the ring buffer.
    void writeToBuffer(const float* samples, int count);

    // Resample from srcRate to 16 kHz mono using linear interpolation.
    std::vector<float> resampleToMono16k(const float* data,
                                          int numSamples,
                                          int numChannels,
                                          int channelStrideBytes,
                                          int srcSampleRate);
};
