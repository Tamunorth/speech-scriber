#include "demucs_preprocessor.h"
#include <iostream>

#ifdef HAS_DEMUCS

#include <onnxruntime_cxx_api.h>

struct DemucsPreprocessor::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "DemucsPreprocessor"};
    std::unique_ptr<Ort::Session> session;
    bool ready = false;
};

DemucsPreprocessor::DemucsPreprocessor() : m_impl(std::make_unique<Impl>()) {}
DemucsPreprocessor::~DemucsPreprocessor() = default;

bool DemucsPreprocessor::initialize(const std::string& modelPath, bool useGPU) {
    try {
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(4);

        if (useGPU) {
            try {
                OrtCUDAProviderOptions cudaOpts;
                cudaOpts.device_id = 0;
                opts.AppendExecutionProvider_CUDA(cudaOpts);
            } catch (...) {
                std::cerr << "  Demucs: CUDA not available, using CPU.\n";
            }
        }

        m_impl->session = std::make_unique<Ort::Session>(
            m_impl->env, modelPath.c_str(), opts);
        m_impl->ready = true;
        std::cout << "  Demucs vocal isolation ready: " << modelPath << "\n";
        return true;
    } catch (const Ort::Exception& e) {
        std::cerr << "  Error loading Demucs model: " << e.what() << "\n";
        return false;
    }
}

std::vector<float> DemucsPreprocessor::isolateVocals(const std::vector<float>& audio) {
    if (!m_impl->ready || !m_impl->session) {
        return audio;
    }

    // TODO: Implement actual Demucs inference
    // 1. Upsample from 16kHz to 44.1kHz (Demucs expects 44.1kHz)
    // 2. Reshape to model input format (batch, channels, samples)
    // 3. Run ONNX inference
    // 4. Extract vocals stem (index depends on model variant)
    // 5. Downsample vocals back to 16kHz
    // 6. Return vocal-only audio

    return audio; // passthrough until inference is implemented
}

bool DemucsPreprocessor::isReady() const {
    return m_impl && m_impl->ready;
}

#else // !HAS_DEMUCS

struct DemucsPreprocessor::Impl {
    bool ready = false;
};

DemucsPreprocessor::DemucsPreprocessor() : m_impl(std::make_unique<Impl>()) {}
DemucsPreprocessor::~DemucsPreprocessor() = default;

bool DemucsPreprocessor::initialize(const std::string& modelPath, bool /*useGPU*/) {
    std::cerr << "Warning: Demucs support not compiled in. "
              << "Build with -DUSE_DEMUCS=ON to enable.\n";
    (void)modelPath;
    return false;
}

std::vector<float> DemucsPreprocessor::isolateVocals(const std::vector<float>& audio) {
    return audio;
}

bool DemucsPreprocessor::isReady() const {
    return false;
}

#endif // HAS_DEMUCS
