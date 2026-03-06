#pragma once
#include <string>
#include <vector>
#include <functional>

struct TranscriptSegment {
    std::string text;
    float startTime = 0.0f;
    float endTime = 0.0f;
};

class ITranscriber {
public:
    virtual ~ITranscriber() = default;

    // Transcribe audio buffer (16kHz float32 mono PCM)
    virtual std::vector<TranscriptSegment> transcribe(
        const std::vector<float>& audio, const std::string& lang = "en") = 0;

    // Whether this engine supports true streaming (not batch-window)
    virtual bool supportsStreaming() const { return false; }

    // Whether this engine can transcribe song lyrics without hallucinating
    virtual bool supportsSongLyrics() const { return false; }

    // Get the engine name for display/logging
    virtual std::string engineName() const = 0;

    // Optional: set initial prompt / vocabulary hints
    virtual void setInitialPrompt(const std::string& /*prompt*/) {}

    // Optional: enable VAD
    virtual void enableVAD(const std::string& /*modelPath*/, int /*minSpeechMs*/ = 250) {}

    using Callback = std::function<void(const std::string& fullText,
                                         const std::vector<TranscriptSegment>& segments)>;
    void setCallback(Callback cb) { m_callback = std::move(cb); }

protected:
    Callback m_callback;
    std::string m_fullTranscript;
};
