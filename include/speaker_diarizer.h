#pragma once

#include <string>
#include <vector>
#include <memory>

/// Lightweight speaker diarizer using WeSpeaker ONNX embeddings.
/// Extracts 80-dim fbank features from raw PCM, runs an ONNX embedding
/// model, and maintains online speaker profiles via cosine similarity.
class SpeakerDiarizer {
public:
    struct Result {
        int speakerId;      // 0-based speaker ID, -1 if undetermined
        float confidence;   // Cosine similarity to matched profile [0..1]
        bool isNewSpeaker;  // True when a new profile was created
    };

    SpeakerDiarizer();
    ~SpeakerDiarizer();

    /// Load ONNX embedding model. Returns false on failure.
    bool initialize(const std::string& modelPath, bool useGPU = false);

    /// Process a 16kHz mono float32 audio buffer and return speaker ID.
    /// Expects at least 0.5s of audio (8000 samples) for reliable results.
    Result process(const std::vector<float>& audio16kMono);

    /// Number of distinct speakers detected so far.
    int numSpeakers() const;

    /// Clear all speaker profiles (start fresh).
    void reset();

    /// True after successful initialize().
    bool isReady() const;

    /// Set the cosine similarity threshold for matching an existing speaker.
    /// Default: 0.55. Lower = more aggressive merging, higher = more splits.
    void setSimilarityThreshold(float threshold);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
