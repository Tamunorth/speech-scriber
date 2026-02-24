#include "speaker_diarizer.h"

#ifdef HAS_DIARIZE

#include <onnxruntime_cxx_api.h>
#include <cmath>
#include <complex>
#include <numeric>
#include <algorithm>
#include <iostream>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ── Fbank feature extraction (kaldi-compatible) ─────────────────

namespace fbank {

static constexpr int SAMPLE_RATE = 16000;
static constexpr int FFT_SIZE = 512;
static constexpr int FRAME_LEN = 400;   // 25ms at 16kHz
static constexpr int FRAME_SHIFT = 160; // 10ms at 16kHz
static constexpr int NUM_MELS = 80;
static constexpr float PREEMPH = 0.97f;
static constexpr float MEL_LOW = 20.0f;
static constexpr float MEL_HIGH = 8000.0f;
static constexpr float FLOOR = 1e-10f;

static float hzToMel(float hz) {
    return 2595.0f * std::log10(1.0f + hz / 700.0f);
}

static float melToHz(float mel) {
    return 700.0f * (std::pow(10.0f, mel / 2595.0f) - 1.0f);
}

/// Compute the [NUM_MELS x (FFT_SIZE/2+1)] triangular filterbank matrix.
static std::vector<std::vector<float>> computeFilterbank() {
    const int nfft2 = FFT_SIZE / 2 + 1; // 257
    const int nFilters = NUM_MELS;

    float melLow = hzToMel(MEL_LOW);
    float melHigh = hzToMel(MEL_HIGH);

    // nFilters + 2 mel points (including edges)
    std::vector<float> melPoints(nFilters + 2);
    for (int i = 0; i < nFilters + 2; i++) {
        melPoints[i] = melLow + i * (melHigh - melLow) / (nFilters + 1);
    }

    // Convert mel points to FFT bin indices
    std::vector<float> hzPoints(nFilters + 2);
    std::vector<int> bins(nFilters + 2);
    for (int i = 0; i < nFilters + 2; i++) {
        hzPoints[i] = melToHz(melPoints[i]);
        bins[i] = static_cast<int>(std::floor((FFT_SIZE + 1) * hzPoints[i] / SAMPLE_RATE));
    }

    // Build triangular filters
    std::vector<std::vector<float>> fb(nFilters, std::vector<float>(nfft2, 0.0f));
    for (int m = 0; m < nFilters; m++) {
        int left = bins[m];
        int center = bins[m + 1];
        int right = bins[m + 2];

        for (int k = left; k < center && k < nfft2; k++) {
            if (center != left)
                fb[m][k] = static_cast<float>(k - left) / (center - left);
        }
        for (int k = center; k < right && k < nfft2; k++) {
            if (right != center)
                fb[m][k] = static_cast<float>(right - k) / (right - center);
        }
    }
    return fb;
}

/// In-place radix-2 Cooley-Tukey FFT.
static void fft(std::vector<std::complex<float>>& x) {
    int N = static_cast<int>(x.size());
    if (N <= 1) return;

    // Bit-reversal permutation
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }

    // Butterfly stages
    for (int len = 2; len <= N; len <<= 1) {
        float angle = -2.0f * static_cast<float>(M_PI) / len;
        std::complex<float> wn(std::cos(angle), std::sin(angle));
        for (int i = 0; i < N; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (int j = 0; j < len / 2; j++) {
                auto u = x[i + j];
                auto v = x[i + j + len / 2] * w;
                x[i + j] = u + v;
                x[i + j + len / 2] = u - v;
                w *= wn;
            }
        }
    }
}

/// Extract 80-dim log-mel fbank features from 16kHz mono PCM.
/// Returns [num_frames x NUM_MELS] in row-major order.
static std::vector<float> extract(const std::vector<float>& audio,
                                  int& outNumFrames) {
    static auto filterbank = computeFilterbank();

    const int nSamples = static_cast<int>(audio.size());
    const int nfft2 = FFT_SIZE / 2 + 1;

    // Pre-emphasis
    std::vector<float> emphasized(nSamples);
    emphasized[0] = audio[0];
    for (int i = 1; i < nSamples; i++) {
        emphasized[i] = audio[i] - PREEMPH * audio[i - 1];
    }

    // Hamming window (cached)
    static std::vector<float> window;
    if (window.empty()) {
        window.resize(FRAME_LEN);
        for (int i = 0; i < FRAME_LEN; i++) {
            window[i] = 0.54f - 0.46f * std::cos(2.0f * static_cast<float>(M_PI) * i / (FRAME_LEN - 1));
        }
    }

    // Count frames
    int numFrames = 0;
    if (nSamples >= FRAME_LEN) {
        numFrames = 1 + (nSamples - FRAME_LEN) / FRAME_SHIFT;
    }
    if (numFrames <= 0) {
        outNumFrames = 0;
        return {};
    }

    std::vector<float> features(numFrames * NUM_MELS);
    std::vector<std::complex<float>> fftBuf(FFT_SIZE);

    for (int f = 0; f < numFrames; f++) {
        int offset = f * FRAME_SHIFT;

        // Windowed frame → FFT buffer (zero-padded to FFT_SIZE)
        for (int i = 0; i < FFT_SIZE; i++) {
            if (i < FRAME_LEN && offset + i < nSamples)
                fftBuf[i] = std::complex<float>(emphasized[offset + i] * window[i], 0.0f);
            else
                fftBuf[i] = std::complex<float>(0.0f, 0.0f);
        }

        fft(fftBuf);

        // Power spectrum
        std::vector<float> power(nfft2);
        for (int k = 0; k < nfft2; k++) {
            power[k] = std::norm(fftBuf[k]); // |z|^2
        }

        // Mel filterbank application + log
        for (int m = 0; m < NUM_MELS; m++) {
            float energy = 0.0f;
            for (int k = 0; k < nfft2; k++) {
                energy += filterbank[m][k] * power[k];
            }
            features[f * NUM_MELS + m] = std::log(std::max(energy, FLOOR));
        }
    }

    outNumFrames = numFrames;
    return features;
}

/// Apply utterance-level mean normalization (simple CMVN).
static void meanNormalize(std::vector<float>& features, int numFrames) {
    if (numFrames <= 0) return;

    for (int m = 0; m < NUM_MELS; m++) {
        float sum = 0.0f;
        for (int f = 0; f < numFrames; f++) {
            sum += features[f * NUM_MELS + m];
        }
        float mean = sum / numFrames;
        for (int f = 0; f < numFrames; f++) {
            features[f * NUM_MELS + m] -= mean;
        }
    }
}

} // namespace fbank

// ── Speaker profile (embedding centroid) ────────────────────────

struct SpeakerProfile {
    std::vector<float> embedding; // Running centroid (256-dim)
    int sampleCount = 0;         // Number of embeddings averaged

    void update(const std::vector<float>& emb, float alpha = 0.3f) {
        if (embedding.empty()) {
            embedding = emb;
            sampleCount = 1;
            return;
        }
        // Exponential moving average
        for (size_t i = 0; i < embedding.size(); i++) {
            embedding[i] = (1.0f - alpha) * embedding[i] + alpha * emb[i];
        }
        sampleCount++;
    }
};

static float cosineSimilarity(const std::vector<float>& a,
                               const std::vector<float>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0f;

    float dot = 0.0f, na = 0.0f, nb = 0.0f;
    for (size_t i = 0; i < a.size(); i++) {
        dot += a[i] * b[i];
        na += a[i] * a[i];
        nb += b[i] * b[i];
    }
    float denom = std::sqrt(na) * std::sqrt(nb);
    return denom > 1e-8f ? dot / denom : 0.0f;
}

// ── SpeakerDiarizer::Impl ───────────────────────────────────────

struct SpeakerDiarizer::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    Ort::AllocatorWithDefaultOptions allocator;

    std::string inputName;
    std::string outputName;
    int embeddingDim = 0;

    std::vector<SpeakerProfile> profiles;
    float similarityThreshold = 0.55f;
    bool ready = false;

    bool init(const std::string& modelPath, bool useGPU) {
        try {
            env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "speaker_diarizer");

            Ort::SessionOptions opts;
            opts.SetIntraOpNumThreads(2);
            opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

            if (useGPU) {
                // Attempt CUDA EP; falls back to CPU if unavailable
                try {
                    OrtCUDAProviderOptions cuda_opts{};
                    opts.AppendExecutionProvider_CUDA(cuda_opts);
                } catch (...) {
                    std::cerr << "  CUDA not available for diarizer, using CPU.\n";
                }
            }

#ifdef _WIN32
            // ONNX Runtime on Windows needs wstring for model path
            std::wstring wpath(modelPath.begin(), modelPath.end());
            session = std::make_unique<Ort::Session>(*env, wpath.c_str(), opts);
#else
            session = std::make_unique<Ort::Session>(*env, modelPath.c_str(), opts);
#endif

            // Discover input/output names
            auto inName = session->GetInputNameAllocated(0, allocator);
            auto outName = session->GetOutputNameAllocated(0, allocator);
            inputName = inName.get();
            outputName = outName.get();

            // Discover embedding dimension from output shape
            auto outInfo = session->GetOutputTypeInfo(0);
            auto tensorInfo = outInfo.GetTensorTypeAndShapeInfo();
            auto shape = tensorInfo.GetShape();
            // Shape is typically [1, emb_dim] or [batch, emb_dim]
            embeddingDim = (shape.size() >= 2) ? static_cast<int>(shape[1]) : 256;

            ready = true;
            std::cerr << "  Speaker diarizer ready (embedding dim: " << embeddingDim << ")\n";
            return true;
        } catch (const Ort::Exception& e) {
            std::cerr << "  ONNX error: " << e.what() << "\n";
            return false;
        }
    }

    std::vector<float> extractEmbedding(const std::vector<float>& audio) {
        // 1. Extract fbank features
        int numFrames = 0;
        auto features = fbank::extract(audio, numFrames);
        if (numFrames < 10) return {}; // Too short

        // 2. Mean normalization (simple CMVN)
        fbank::meanNormalize(features, numFrames);

        // 3. Run ONNX inference
        try {
            std::vector<int64_t> inputShape = {1, numFrames, fbank::NUM_MELS};
            auto memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

            auto inputTensor = Ort::Value::CreateTensor<float>(
                memInfo, features.data(), features.size(),
                inputShape.data(), inputShape.size());

            const char* inNames[] = {inputName.c_str()};
            const char* outNames[] = {outputName.c_str()};

            auto outputs = session->Run(
                Ort::RunOptions{nullptr},
                inNames, &inputTensor, 1,
                outNames, 1);

            float* embData = outputs[0].GetTensorMutableData<float>();
            auto outShape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
            int dim = (outShape.size() >= 2) ? static_cast<int>(outShape[1]) : embeddingDim;

            return std::vector<float>(embData, embData + dim);
        } catch (const Ort::Exception& e) {
            std::cerr << "  Diarizer inference error: " << e.what() << "\n";
            return {};
        }
    }

    SpeakerDiarizer::Result matchSpeaker(const std::vector<float>& embedding) {
        if (embedding.empty()) {
            return {-1, 0.0f, false};
        }

        // Find best matching profile
        int bestId = -1;
        float bestSim = -1.0f;
        for (size_t i = 0; i < profiles.size(); i++) {
            float sim = cosineSimilarity(embedding, profiles[i].embedding);
            if (sim > bestSim) {
                bestSim = sim;
                bestId = static_cast<int>(i);
            }
        }

        // Match or create new profile
        if (bestId >= 0 && bestSim >= similarityThreshold) {
            profiles[bestId].update(embedding);
            return {bestId, bestSim, false};
        } else {
            // New speaker
            int newId = static_cast<int>(profiles.size());
            SpeakerProfile profile;
            profile.update(embedding, 1.0f); // First embedding = full weight
            profiles.push_back(std::move(profile));
            return {newId, 1.0f, true};
        }
    }
};

// ── Public API ──────────────────────────────────────────────────

SpeakerDiarizer::SpeakerDiarizer() : m_impl(std::make_unique<Impl>()) {}
SpeakerDiarizer::~SpeakerDiarizer() = default;

bool SpeakerDiarizer::initialize(const std::string& modelPath, bool useGPU) {
    return m_impl->init(modelPath, useGPU);
}

SpeakerDiarizer::Result SpeakerDiarizer::process(const std::vector<float>& audio16kMono) {
    if (!m_impl->ready) return {-1, 0.0f, false};

    auto embedding = m_impl->extractEmbedding(audio16kMono);
    return m_impl->matchSpeaker(embedding);
}

int SpeakerDiarizer::numSpeakers() const {
    return static_cast<int>(m_impl->profiles.size());
}

void SpeakerDiarizer::reset() {
    m_impl->profiles.clear();
}

bool SpeakerDiarizer::isReady() const {
    return m_impl->ready;
}

void SpeakerDiarizer::setSimilarityThreshold(float threshold) {
    m_impl->similarityThreshold = threshold;
}

#else // !HAS_DIARIZE — stub implementation

struct SpeakerDiarizer::Impl {};

SpeakerDiarizer::SpeakerDiarizer() : m_impl(std::make_unique<Impl>()) {}
SpeakerDiarizer::~SpeakerDiarizer() = default;
bool SpeakerDiarizer::initialize(const std::string&, bool) { return false; }
SpeakerDiarizer::Result SpeakerDiarizer::process(const std::vector<float>&) { return {-1, 0.0f, false}; }
int SpeakerDiarizer::numSpeakers() const { return 0; }
void SpeakerDiarizer::reset() {}
bool SpeakerDiarizer::isReady() const { return false; }
void SpeakerDiarizer::setSimilarityThreshold(float) {}

#endif // HAS_DIARIZE
