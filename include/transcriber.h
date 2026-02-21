#pragma once
#include <string>
#include <vector>
#include <functional>
#include <memory>

// Wraps whisper.cpp for live transcription
class Transcriber {
public:
    struct Segment {
        std::string text;
        float startTime;
        float endTime;
    };

    // Callback fired when new transcription is available
    using TranscriptionCallback = std::function<void(const std::string& fullText, const std::vector<Segment>& segments)>;

    Transcriber(const std::string& modelPath, bool useCuda = true);
    ~Transcriber();

    // Transcribe audio buffer (16kHz float32 PCM)
    std::vector<Segment> transcribe(const std::vector<float>& audio, const std::string& language = "en");

    // Get full accumulated transcript
    const std::string& getFullTranscript() const { return m_fullTranscript; }

    void setCallback(TranscriptionCallback cb) { m_callback = cb; }

    // Override the default initial prompt used to condition the decoder.
    void setInitialPrompt(const std::string& prompt);

    // Enable Silero VAD to suppress hallucinations during silence.
    // Must be called before the first transcribe() call.
    void enableVAD(const std::string& vadModelPath, int minSpeechDurationMs = 250);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::string m_fullTranscript;
    std::string m_initialPrompt; // Stored so the c_str() pointer stays valid
    std::string m_vadModelPath;  // Stored so the c_str() pointer stays valid
    TranscriptionCallback m_callback;
};
