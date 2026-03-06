#pragma once
#include <portaudio.h>
#include <vector>
#include <string>
#include <functional>
#include <atomic>
#include <cstring>

// Lock-free SPSC ring buffer for live audio capture via PortAudio
class AudioCapture {
public:
    AudioCapture(int sampleRate = 16000, float windowSeconds = 6.0f);
    ~AudioCapture();

    // List available input devices: returns {index, name}
    // Includes WASAPI loopback (output) devices with "[Loopback]" suffix
    std::vector<std::pair<int, std::string>> listDevices() const;

    // Start capturing from device index (-1 = default)
    bool start(int deviceIndex = -1);
    void stop();

    // Get the current audio window (last N seconds) — lock-free
    std::vector<float> getAudioWindow() const;

    // Get only NEW (unread) audio samples since last call — lock-free
    // Returns number of samples written to `out`. Caller provides buffer.
    size_t getNewAudio(float* out, size_t maxSamples);

    bool isRunning() const { return m_running.load(); }

private:
    int m_sampleRate;
    int m_windowSamples;

    // Lock-free SPSC ring buffer
    // Producer: PortAudio callback writes samples
    // Consumer: getAudioWindow() / getNewAudio() reads samples
    static constexpr size_t RING_SIZE = 1 << 18; // 262144 samples (~16s at 16kHz)
    static constexpr size_t RING_MASK = RING_SIZE - 1;
    std::vector<float> m_ring;
    std::atomic<size_t> m_writePos{0}; // monotonically increasing, masked by RING_MASK on access
    size_t m_readPos = 0;              // only accessed by consumer thread

    // High-pass filter state (80 Hz 2nd-order Butterworth IIR)
    float m_hpX1 = 0, m_hpX2 = 0; // input history
    float m_hpY1 = 0, m_hpY2 = 0; // output history
    float applyHighPass(float sample);

    std::atomic<bool> m_running{false};
    void* m_stream = nullptr; // PaStream*

    static int paCallback(const void* input, void* output,
                          unsigned long frameCount,
                          const PaStreamCallbackTimeInfo* timeInfo,
                          PaStreamCallbackFlags statusFlags,
                          void* userData);
};
