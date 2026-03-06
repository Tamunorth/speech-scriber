#pragma once
#include <string>
#include <vector>
#include <memory>

// Demucs vocal isolation preprocessor.
// Separates vocals from instruments using a Demucs ONNX model.
// When active, the vocal-only audio is fed to the ASR engine instead of the
// raw mix, dramatically improving transcription of worship songs.
class DemucsPreprocessor {
public:
    DemucsPreprocessor();
    ~DemucsPreprocessor();

    // Load the Demucs ONNX model. Returns false on failure.
    bool initialize(const std::string& modelPath, bool useGPU = false);

    // Process audio and return vocal-isolated output.
    // Input: 16kHz mono float32 PCM
    // Output: 16kHz mono float32 PCM (vocals only)
    // If the model is not loaded or processing fails, returns the input unchanged.
    std::vector<float> isolateVocals(const std::vector<float>& audio);

    // True after successful initialize()
    bool isReady() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
