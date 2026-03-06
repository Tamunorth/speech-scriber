#pragma once
#include "transcriber_interface.h"
#include <memory>

class VoxtralTranscriber : public ITranscriber {
public:
    VoxtralTranscriber(const std::string& modelPath, bool useCuda = true);
    ~VoxtralTranscriber() override;

    std::vector<TranscriptSegment> transcribe(
        const std::vector<float>& audio, const std::string& lang = "en") override;

    bool supportsStreaming() const override { return true; }
    bool supportsSongLyrics() const override { return false; }
    std::string engineName() const override { return "voxtral"; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
