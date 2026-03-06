#include "whisper_transcriber.h"
#include "whisper.h"
#include <iostream>
#include <cstring>

struct WhisperTranscriber::Impl {
    struct whisper_context* ctx = nullptr;
    struct whisper_full_params params;
};

WhisperTranscriber::WhisperTranscriber(const std::string& modelPath, bool useCuda)
    : m_impl(std::make_unique<Impl>()) {

    struct whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = useCuda;

    m_impl->ctx = whisper_init_from_file_with_params(modelPath.c_str(), cparams);
    if (!m_impl->ctx) {
        std::cerr << "Error: Failed to load Whisper model: " << modelPath << "\n";
        return;
    }

    // Configure for live transcription (speed over accuracy)
    m_impl->params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    m_impl->params.print_progress   = false;
    m_impl->params.print_realtime   = false;
    m_impl->params.print_special    = false;
    m_impl->params.print_timestamps = false;
    m_impl->params.single_segment   = true;
    m_impl->params.no_timestamps    = true;
    m_impl->params.n_threads        = 8;
    m_impl->params.language         = "en";
    m_impl->params.suppress_blank   = true;
    m_impl->params.suppress_nst     = true;
    m_impl->params.no_context       = true;
    m_impl->params.entropy_thold    = 2.4f;

    // Condition the decoder on sermon/scripture vocabulary.
    // This helps Whisper recognise Bible book names, theological terms,
    // and common sermon phrases instead of mishearing them.
    m_impl->params.initial_prompt =
        "Sermon transcription. The speaker is a pastor preaching from the Bible. "
        "Scripture references include Genesis, Exodus, Leviticus, Numbers, Deuteronomy, "
        "Joshua, Judges, Ruth, First Samuel, Second Samuel, First Kings, Second Kings, "
        "First Chronicles, Second Chronicles, Ezra, Nehemiah, Esther, Job, Psalms, "
        "Proverbs, Ecclesiastes, Song of Solomon, Isaiah, Jeremiah, Lamentations, "
        "Ezekiel, Daniel, Hosea, Joel, Amos, Obadiah, Jonah, Micah, Nahum, Habakkuk, "
        "Zephaniah, Haggai, Zechariah, Malachi, Matthew, Mark, Luke, John, Acts, Romans, "
        "First Corinthians, Second Corinthians, Galatians, Ephesians, Philippians, "
        "Colossians, First Thessalonians, Second Thessalonians, First Timothy, "
        "Second Timothy, Titus, Philemon, Hebrews, James, First Peter, Second Peter, "
        "First John, Second John, Third John, Jude, Revelation. "
        "Common phrases: chapter, verse, the Bible says, let us read, turn to, "
        "the Word of God, the Lord says, scripture, amen.";

    std::cout << "  Whisper model loaded successfully.\n";
}

void WhisperTranscriber::setInitialPrompt(const std::string& prompt) {
    m_initialPrompt = prompt;
    if (m_impl) {
        m_impl->params.initial_prompt = m_initialPrompt.c_str();
    }
}

void WhisperTranscriber::enableVAD(const std::string& vadModelPath, int minSpeechMs) {
    if (!m_impl) return;
    m_vadModelPath = vadModelPath;
    m_impl->params.vad = true;
    m_impl->params.vad_model_path = m_vadModelPath.c_str();
    m_impl->params.vad_params = whisper_vad_default_params();
    m_impl->params.vad_params.min_speech_duration_ms = minSpeechMs;
    std::cout << "  VAD enabled: " << vadModelPath << "\n";
}

WhisperTranscriber::~WhisperTranscriber() {
    if (m_impl && m_impl->ctx) {
        whisper_free(m_impl->ctx);
    }
}

std::vector<TranscriptSegment> WhisperTranscriber::transcribe(
    const std::vector<float>& audio, const std::string& lang) {

    std::vector<TranscriptSegment> segments;

    if (!m_impl || !m_impl->ctx || audio.empty()) {
        return segments;
    }

    // Set language if different
    m_impl->params.language = lang.c_str();

    // Run inference
    int ret = whisper_full(m_impl->ctx, m_impl->params, audio.data(), audio.size());
    if (ret != 0) {
        return segments;
    }

    // Extract segments
    int nSegments = whisper_full_n_segments(m_impl->ctx);
    std::string currentText;

    for (int i = 0; i < nSegments; ++i) {
        const char* text = whisper_full_get_segment_text(m_impl->ctx, i);
        if (!text) continue;

        TranscriptSegment seg;
        seg.text = text;
        seg.startTime = static_cast<float>(whisper_full_get_segment_t0(m_impl->ctx, i)) / 100.0f;
        seg.endTime = static_cast<float>(whisper_full_get_segment_t1(m_impl->ctx, i)) / 100.0f;

        currentText += seg.text + " ";
        segments.push_back(std::move(seg));
    }

    // Update full transcript
    if (!currentText.empty()) {
        m_fullTranscript = currentText;
        if (m_callback) {
            m_callback(m_fullTranscript, segments);
        }
    }

    return segments;
}
