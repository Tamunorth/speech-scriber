#pragma once
#include <portaudio.h>
#include <vector>
#include <string>
#include <functional>
#include <atomic>
#include <mutex>

// Circular buffer for live audio capture via PortAudio
class AudioCapture {
public:
    AudioCapture(int sampleRate = 16000, float windowSeconds = 4.0f);
    ~AudioCapture();

    // List available input devices: returns {index, name}
    std::vector<std::pair<int, std::string>> listDevices() const;

    // Start capturing from device index (-1 = default)
    bool start(int deviceIndex = -1);
    void stop();

    // Get the current audio window (thread-safe copy)
    std::vector<float> getAudioWindow() const;

    bool isRunning() const { return m_running.load(); }

private:
    int m_sampleRate;
    int m_windowSamples;
    std::vector<float> m_buffer;
    mutable std::mutex m_mutex;
    std::atomic<bool> m_running{false};
    void* m_stream = nullptr; // PaStream*

    static int paCallback(const void* input, void* output,
                          unsigned long frameCount,
                          const PaStreamCallbackTimeInfo* timeInfo,
                          PaStreamCallbackFlags statusFlags,
                          void* userData);
};
