#include "qwen_transcriber.h"
#include <iostream>

struct QwenTranscriber::Impl {
    // TODO: qwen-asr context will go here
    bool ready = false;
};

QwenTranscriber::QwenTranscriber(const std::string& modelPath, bool useCuda)
    : m_impl(std::make_unique<Impl>()) {
    // TODO: Initialize qwen-asr when library is integrated
    std::cerr << "Warning: Qwen3-ASR engine not yet available. "
              << "Model: " << modelPath << "\n";
    (void)useCuda;
}

QwenTranscriber::~QwenTranscriber() = default;

std::vector<TranscriptSegment> QwenTranscriber::transcribe(
    const std::vector<float>& audio, const std::string& lang) {
    (void)audio; (void)lang;
    // Stub -- returns empty until qwen-asr is integrated
    return {};
}
