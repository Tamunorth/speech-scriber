#pragma once
#include "transcriber_interface.h"
#include <memory>

class QwenTranscriber : public ITranscriber {
public:
    QwenTranscriber(const std::string& modelPath, bool useCuda = true);
    ~QwenTranscriber() override;

    std::vector<TranscriptSegment> transcribe(
        const std::vector<float>& audio, const std::string& lang = "en") override;

    bool supportsStreaming() const override { return true; }
    bool supportsSongLyrics() const override { return true; }
    std::string engineName() const override { return "qwen"; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
