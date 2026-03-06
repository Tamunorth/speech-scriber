#include "voxtral_transcriber.h"
#include <iostream>

struct VoxtralTranscriber::Impl {
    // TODO: voxtral.cpp context will go here
    bool ready = false;
    std::string modelPath;
};

VoxtralTranscriber::VoxtralTranscriber(const std::string& modelPath, bool useCuda)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->modelPath = modelPath;
    // TODO: Initialize voxtral.cpp when library is integrated
    // Expected: load Q4_0 GGUF model (~2.5 GB) for RTX 4060
    std::cerr << "Warning: Voxtral Realtime 4B engine not yet available. "
              << "Model: " << modelPath << "\n";
    (void)useCuda;
}

VoxtralTranscriber::~VoxtralTranscriber() = default;

std::vector<TranscriptSegment> VoxtralTranscriber::transcribe(
    const std::vector<float>& audio, const std::string& lang) {
    (void)audio; (void)lang;
    // Stub -- returns empty until voxtral.cpp is integrated
    // When implemented, this will use native RNN-T streaming for true real-time
    return {};
}
