#pragma once
#include "transcriber_interface.h"
#include <memory>

class WhisperTranscriber : public ITranscriber {
public:
    WhisperTranscriber(const std::string& modelPath, bool useCuda = true);
    ~WhisperTranscriber() override;

    std::vector<TranscriptSegment> transcribe(
        const std::vector<float>& audio, const std::string& lang = "en") override;

    bool supportsStreaming() const override { return false; }
    bool supportsSongLyrics() const override { return false; }
    std::string engineName() const override { return "whisper"; }

    void setInitialPrompt(const std::string& prompt) override;
    void enableVAD(const std::string& modelPath, int minSpeechMs = 250) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::string m_initialPrompt;
    std::string m_vadModelPath;
};
