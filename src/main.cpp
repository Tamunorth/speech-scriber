#include "audio_capture.h"
#include "transcriber_interface.h"
#include "whisper_transcriber.h"
#include "qwen_transcriber.h"
#include "voxtral_transcriber.h"
#include "transcriber.h"
#include "bible_db.h"
#include "verse_matcher.h"
#include "ui_cards.h"

#ifdef HAS_NDI
#include "ndi_audio_capture.h"
#endif

#include "speaker_diarizer.h"

#include <iostream>
#include <fstream>
#include <thread>
#include <chrono>
#include <atomic>
#include <string>
#include <cmath>
#include <ctime>
#include <csignal>
#include <iomanip>
#include <sstream>
#include <set>
#include <algorithm>
#include <memory>

#ifdef _WIN32
#include <conio.h>
#include <windows.h>
#endif

static const float UPDATE_INTERVAL_MS = 500.0f;
static const float SILENCE_THRESHOLD = 0.005f;
static const int   SILENCE_STREAK_MAX = 10;

static std::atomic<bool> g_running{true};

void signalHandler(int) {
    g_running.store(false);
}

float computeRMS(const std::vector<float>& audio) {
    if (audio.empty()) return 0.0f;
    double sum = 0.0;
    for (float s : audio) sum += (double)s * s;
    return static_cast<float>(std::sqrt(sum / audio.size()));
}

std::string getTimestamp() {
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%d_%H-%M-%S");
    return oss.str();
}

std::string getTimeStr() {
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%H:%M:%S");
    return oss.str();
}

#ifdef _WIN32
void clearScreen() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    GetConsoleScreenBufferInfo(h, &csbi);
    DWORD len = csbi.dwSize.X * csbi.dwSize.Y;
    DWORD written;
    COORD origin = {0, 0};
    FillConsoleOutputCharacter(h, ' ', len, origin, &written);
    SetConsoleCursorPosition(h, origin);
}

void setCursorPos(int x, int y) {
    COORD pos = {(SHORT)x, (SHORT)y};
    SetConsoleCursorPosition(GetStdHandle(STD_OUTPUT_HANDLE), pos);
}
#else
void clearScreen() { std::cout << "\033[2J\033[H"; }
void setCursorPos(int x, int y) { std::cout << "\033[" << (y+1) << ";" << (x+1) << "H"; }
#endif

// ── Interactive Mic Selector ─────────────────────────────
int selectMicrophone(AudioCapture& audio) {
    auto devices = audio.listDevices();
    if (devices.empty()) {
        std::cerr << "No microphones found!\n";
        return -1;
    }

    int selected = 0;
    int total = devices.size();

    while (true) {
        clearScreen();
        std::cout << "=== Sermon Scribe - Microphone Selection ===\n\n";
        std::cout << "  Use UP/DOWN arrows to navigate, ENTER to select\n\n";

        for (int i = 0; i < total; ++i) {
            if (i == selected) {
                std::cout << "  >> [" << devices[i].first << "] " << devices[i].second << " <<\n";
            } else {
                std::cout << "     [" << devices[i].first << "] " << devices[i].second << "\n";
            }
        }

#ifdef _WIN32
        int key = _getch();
        if (key == 0 || key == 224) {
            key = _getch();
            if (key == 72) selected = (selected - 1 + total) % total; // Up
            if (key == 80) selected = (selected + 1) % total;         // Down
        } else if (key == 13) { // Enter
            return devices[selected].first;
        } else if (key == 27) { // Esc
            return -1;
        }
#else
        std::string input;
        std::getline(std::cin, input);
        if (!input.empty()) {
            return devices[selected].first;
        }
#endif
    }
}

// ── Interactive Translation Selector ─────────────────────
std::set<std::string> selectTranslations(const std::vector<std::string>& available) {
    std::vector<bool> enabled(available.size(), true); // All enabled by default
    int selected = 0;
    int total = available.size();

    while (true) {
        clearScreen();
        std::cout << "=== Sermon Scribe - Bible Translations ===\n\n";
        std::cout << "  UP/DOWN: navigate | SPACE: toggle | ENTER: confirm | A: all | N: none\n\n";

        for (int i = 0; i < total; ++i) {
            std::string check = enabled[i] ? "[X]" : "[ ]";
            if (i == selected) {
                std::cout << "  >> " << check << " " << available[i] << " <<\n";
            } else {
                std::cout << "     " << check << " " << available[i] << "\n";
            }
        }

        int enabledCount = 0;
        for (bool b : enabled) if (b) enabledCount++;
        std::cout << "\n  " << enabledCount << "/" << total << " translations selected\n";

#ifdef _WIN32
        int key = _getch();
        if (key == 0 || key == 224) {
            key = _getch();
            if (key == 72) selected = (selected - 1 + total) % total; // Up
            if (key == 80) selected = (selected + 1) % total;         // Down
        } else if (key == 32) { // Space - toggle
            enabled[selected] = !enabled[selected];
        } else if (key == 13) { // Enter - confirm
            std::set<std::string> result;
            for (int i = 0; i < total; ++i) {
                if (enabled[i]) result.insert(available[i]);
            }
            if (result.empty()) {
                // Must select at least one
                std::cout << "\n  Please select at least one translation!\n";
                std::this_thread::sleep_for(std::chrono::seconds(1));
                continue;
            }
            return result;
        } else if (key == 'a' || key == 'A') { // All
            for (auto& b : enabled) b = true;
        } else if (key == 'n' || key == 'N') { // None
            for (auto& b : enabled) b = false;
        } else if (key == 27) { // Esc - use all
            std::set<std::string> result(available.begin(), available.end());
            return result;
        }
#else
        std::string input;
        std::getline(std::cin, input);
        std::set<std::string> result(available.begin(), available.end());
        return result;
#endif
    }
}

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

#ifdef _WIN32
    // Enable UTF-8 console output
    SetConsoleOutputCP(CP_UTF8);
#endif

    // ── Parse args ──
    std::string whisperModel = "third_party/whisper.cpp/models/ggml-large-v3-turbo.bin";
    std::string biblesDir = "bibles";
    std::string language = "en";
    std::string outputDir = ".";
    int micDevice = -2; // -2 = interactive select, -1 = default
    bool useCuda = true;
    bool headless = false;
    bool interactive = true;
    bool jsonOutput = false;
    bool listMics = false;
    std::string initialPrompt; // Empty = use built-in default
    bool useVAD = true;
    std::string vadModel;
    int vadMinSpeechMs = 250;
#ifdef HAS_NDI
    bool listNdi = false;
    std::string ndiSource; // Empty = use PortAudio mic, non-empty = use NDI
#endif
    bool useDiarize = false;
    std::string diarizeModel;
    float diarizeThreshold = 0.55f;
    std::string engine = "whisper"; // "whisper", "qwen", or "voxtral"

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--model" && i + 1 < argc) whisperModel = argv[++i];
        else if (arg == "--bibles" && i + 1 < argc) biblesDir = argv[++i];
        else if (arg == "--lang" && i + 1 < argc) language = argv[++i];
        else if (arg == "--mic" && i + 1 < argc) { micDevice = std::stoi(argv[++i]); interactive = false; }
        else if (arg == "--output" && i + 1 < argc) outputDir = argv[++i];
        else if (arg == "--cpu") useCuda = false;
        else if (arg == "--headless") headless = true;
        else if (arg == "--no-interactive") interactive = false;
        else if (arg == "--json") { jsonOutput = true; headless = true; interactive = false; }
        else if (arg == "--initial-prompt" && i + 1 < argc) initialPrompt = argv[++i];
        else if (arg == "--vad") useVAD = true;
        else if (arg == "--vad-model" && i + 1 < argc) { vadModel = argv[++i]; useVAD = true; }
        else if (arg == "--vad-min-speech-duration-ms" && i + 1 < argc) vadMinSpeechMs = std::stoi(argv[++i]);
        else if (arg == "--diarize") useDiarize = true;
        else if (arg == "--diarize-model" && i + 1 < argc) { diarizeModel = argv[++i]; useDiarize = true; }
        else if (arg == "--diarize-threshold" && i + 1 < argc) { diarizeThreshold = std::stof(argv[++i]); }
        else if (arg == "--engine" && i + 1 < argc) engine = argv[++i];
        else if (arg == "--list-mics") { listMics = true; }
#ifdef HAS_NDI
        else if (arg == "--list-ndi") { listNdi = true; }
        else if (arg == "--ndi-source" && i + 1 < argc) { ndiSource = argv[++i]; }
#endif
        else if (arg == "--help") {
            std::cout << "Sermon Scribe - Live Bible Verse Detection\n\n"
                      << "Usage: sermon_scribe [options]\n"
                      << "  --model <path>      Whisper model path\n"
                      << "  --bibles <dir>      Bible translations directory (default: bibles/)\n"
                      << "  --lang <code>       Language code (default: en)\n"
                      << "  --mic <id>          Microphone device index (-1 = default)\n"
                      << "  --output <dir>      Output directory for transcripts\n"
                      << "  --cpu               Disable CUDA\n"
                      << "  --headless          Console mode (no GUI)\n"
                      << "  --no-interactive    Skip interactive selection menus\n"
                      << "  --json              Output JSON lines to stdout (for UI integration)\n"
                      << "  --initial-prompt <s> Override initial decoder prompt (Bible vocabulary)\n"
                      << "  --vad               Enable Silero VAD (suppresses hallucinations during silence)\n"
                      << "  --vad-model <path>  Path to Silero VAD model (default: auto-detect)\n"
                      << "  --vad-min-speech-duration-ms <ms>  Min speech duration (default: 250)\n"
                      << "  --diarize           Enable speaker diarization\n"
                      << "  --diarize-model <p> Path to speaker embedding ONNX model\n"
                      << "  --diarize-threshold <f> Cosine similarity threshold (default: 0.55)\n"
                      << "  --engine <name>     ASR engine: whisper, qwen, voxtral (default: whisper)\n"
                      << "  --list-mics         List available microphones as JSON and exit\n"
#ifdef HAS_NDI
                      << "  --list-ndi          List NDI sources as JSON and exit\n"
                      << "  --ndi-source <name> Use NDI audio source instead of microphone\n"
#endif
                      ;
            return 0;
        }
    }

    // Helper: escape a string for JSON
    auto jsonEscape = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else out += c;
        }
        return out;
    };

    // Helper: emit a JSON line to stdout
    auto emitJson = [&](const std::string& type, const std::string& payload) {
        if (jsonOutput) {
            std::cout << "{\"type\":\"" << type << "\"," << payload << "}\n" << std::flush;
        }
    };

    // ── List mics mode ──
    if (listMics) {
        AudioCapture audioTmp(16000, 6.0f);
        auto devices = audioTmp.listDevices();
        std::cout << "[";
        for (size_t i = 0; i < devices.size(); i++) {
            if (i > 0) std::cout << ",";
            std::cout << "{\"id\":" << devices[i].first
                      << ",\"name\":\"" << jsonEscape(devices[i].second) << "\"}";
        }
        std::cout << "]\n";
        return 0;
    }

#ifdef HAS_NDI
    // ── List NDI sources mode ──
    if (listNdi) {
        NdiAudioCapture ndiTmp;
        if (!ndiTmp.initialize()) {
            std::cerr << "NDI runtime not available\n";
            return 1;
        }
        auto sources = ndiTmp.listSources(3000);
        std::cout << "[";
        for (size_t i = 0; i < sources.size(); i++) {
            if (i > 0) std::cout << ",";
            std::cout << "{\"name\":\"" << jsonEscape(sources[i].name)
                      << "\",\"url\":\"" << jsonEscape(sources[i].url) << "\"}";
        }
        std::cout << "]\n";
        ndiTmp.stop();
        return 0;
    }
#endif

    if (!jsonOutput) {
    clearScreen();
    std::cout << R"(
   ____                                  ____            _ _
  / ___|  ___ _ __ _ __ ___   ___  _ __ / ___|  ___ _ __(_) |__   ___
  \___ \ / _ \ '__| '_ ` _ \ / _ \| '_ \\___ \ / __| '__| | '_ \ / _ \
   ___) |  __/ |  | | | | | | (_) | | | |___) | (__| |  | | |_) |  __/
  |____/ \___|_|  |_| |_| |_|\___/|_| |_|____/ \___|_|  |_|_.__/ \___|
                                                              v0.1
    )" << "\n";
    } // end if (!jsonOutput)

    // ── 1. Load Bible database ──
    if (!jsonOutput) std::cout << "  Loading Bible translations from: " << biblesDir << "\n";
    emitJson("status", "\"message\":\"Loading Bible translations...\"");
    BibleDB bibleDB;
    if (!bibleDB.loadFromDirectory(biblesDir)) {
        std::cerr << "  Error: Could not load any Bible translations.\n";
        emitJson("error", "\"message\":\"Could not load Bible translations\"");
        return 1;
    }

    auto allTranslations = bibleDB.loadedTranslations();
    if (!jsonOutput) {
        std::cout << "  Found " << bibleDB.size() << " verses from "
                  << allTranslations.size() << " translation(s): ";
        for (auto& t : allTranslations) std::cout << t << " ";
        std::cout << "\n\n";
    }
    {
        std::string tlist = "\"translations\":[";
        for (size_t i = 0; i < allTranslations.size(); i++) {
            if (i > 0) tlist += ",";
            tlist += "\"" + allTranslations[i] + "\"";
        }
        tlist += "],\"totalVerses\":" + std::to_string(bibleDB.size());
        emitJson("loaded", tlist);
    }

    // ── 2. Interactive translation selection ──
    std::set<std::string> enabledTranslations;
    if (interactive && allTranslations.size() > 1) {
        enabledTranslations = selectTranslations(allTranslations);
    } else {
        enabledTranslations.insert(allTranslations.begin(), allTranslations.end());
    }

    // Filter bible DB to only enabled translations
    // (VerseMatcher will handle this via the DB)
    std::cout << "\n  Active translations: ";
    for (auto& t : enabledTranslations) std::cout << t << " ";
    std::cout << "\n";

    // ── 3. Build search index ──
    std::cout << "  Building verse search index (BM25 + Phonetic)...\n";
    VerseMatcher matcher;
    matcher.buildIndex(bibleDB, enabledTranslations);
    std::cout << "  Index ready.\n\n";

    // ── 4. Initialize ASR engine ──
    std::unique_ptr<ITranscriber> transcriber;
    if (engine == "qwen") {
        std::string qwenModel = whisperModel; // reuse --model for now
        if (!jsonOutput) std::cout << "  Loading Qwen3-ASR model: " << qwenModel << "\n";
        transcriber = std::make_unique<QwenTranscriber>(qwenModel, useCuda);
    } else if (engine == "voxtral") {
        if (!jsonOutput) std::cout << "  Loading Voxtral model: " << whisperModel << "\n";
        transcriber = std::make_unique<VoxtralTranscriber>(whisperModel, useCuda);
    } else {
        // Default: whisper
        if (!jsonOutput) std::cout << "  Loading Whisper model: " << whisperModel << "\n";
        transcriber = std::make_unique<WhisperTranscriber>(whisperModel, useCuda);
    }
    if (!initialPrompt.empty()) {
        transcriber->setInitialPrompt(initialPrompt);
    }
    if (useVAD) {
        if (vadModel.empty()) {
            vadModel = "third_party/whisper.cpp/models/ggml-silero-v6.2.0.bin";
        }
        transcriber->enableVAD(vadModel, vadMinSpeechMs);
    }
    if (!jsonOutput) std::cout << "  " << transcriber->engineName() << " engine ready.\n\n";

    // ── 4b. Speaker diarization (optional) ──
    SpeakerDiarizer diarizer;
    if (useDiarize) {
        if (diarizeModel.empty()) {
            diarizeModel = "models/wespeaker_en_voxceleb_CAM++.onnx";
        }
        diarizer.setSimilarityThreshold(diarizeThreshold);
        if (diarizer.initialize(diarizeModel, useCuda)) {
            std::cout << "  Speaker diarizer ready.\n\n";
        } else {
            std::cerr << "  Warning: Could not initialize speaker diarizer.\n";
            emitJson("error", "\"message\":\"Speaker diarizer failed to initialize\"");
            useDiarize = false;
        }
    }

    // ── 5. Audio capture + mic selection ──
#ifdef HAS_NDI
    // NDI audio capture — used when --ndi-source is specified
    std::unique_ptr<NdiAudioCapture> ndiCapture;
    std::thread ndiThread;
    bool useNdi = !ndiSource.empty();

    if (useNdi) {
        ndiCapture = std::make_unique<NdiAudioCapture>(16000, 6.0f);
        if (!ndiCapture->initialize()) {
            std::cerr << "  Error: NDI runtime not available.\n";
            emitJson("error", "\"message\":\"NDI runtime not available\"");
            return 1;
        }
        if (!ndiCapture->connect(ndiSource)) {
            std::cerr << "  Error: Could not connect to NDI source: " << ndiSource << "\n";
            emitJson("error", "\"message\":\"Could not connect to NDI source\"");
            return 1;
        }
        // Start capture loop in a dedicated thread
        ndiThread = std::thread([&ndiCapture]() {
            ndiCapture->captureLoop();
        });
        std::cout << "  NDI audio capture started: " << ndiSource << "\n";
    }
#else
    constexpr bool useNdi = false;
#endif

    // PortAudio mic — used when no NDI source is specified
    AudioCapture audio(16000, 6.0f);

    if (!useNdi) {
        if (micDevice == -2 && interactive) {
            micDevice = selectMicrophone(audio);
            if (micDevice < 0) {
                std::cerr << "  No microphone selected.\n";
                return 1;
            }
        } else if (micDevice == -2) {
            micDevice = -1; // default
        }

        if (!audio.start(micDevice)) {
            std::cerr << "  Error: Could not start audio capture.\n";
            return 1;
        }
    }

    // ── 6. UI ──
    UICards ui;
    if (!headless) {
        if (!ui.init(1280, 720, "Sermon Scribe")) {
            headless = true;
        }
    }

    // ── 7. Prepare transcript log ──
    std::string timestamp = getTimestamp();
    std::string transcriptFile = outputDir + "/sermon_" + timestamp + ".txt";
    std::string versesFile = outputDir + "/sermon_" + timestamp + "_verses.txt";
    std::ofstream transcriptLog(transcriptFile, std::ios::app);
    std::ofstream versesLog(versesFile, std::ios::app);

    if (transcriptLog.is_open()) {
        transcriptLog << "=== Sermon Transcript - " << timestamp << " ===\n";
        transcriptLog << "Translations: ";
        for (auto& t : enabledTranslations) transcriptLog << t << " ";
        transcriptLog << "\n\n";
    }
    if (versesLog.is_open()) {
        versesLog << "=== Detected Bible Verses - " << timestamp << " ===\n\n";
    }

    // ── Main loop ──
    if (!jsonOutput) {
        clearScreen();
        std::cout << "=== SERMON SCRIBE - LISTENING ===\n";
        std::cout << "  Translations: ";
        for (auto& t : enabledTranslations) std::cout << t << " ";
        std::cout << "\n  Transcript: " << transcriptFile;
        std::cout << "\n  Press Ctrl+C to stop.\n";
        std::cout << "================================\n\n";
    }
    emitJson("listening", "\"transcriptFile\":\"" + jsonEscape(transcriptFile) + "\"");

    std::vector<VerseMatch> currentMatches;
    std::string currentTranscript;
    std::string fullTranscript;
    std::string lastLoggedTranscript;
    int silenceStreak = 0;
    std::string lastTopVerse;
    int currentSpeaker = -1;
    int lastEmittedSpeaker = -1;

    while (g_running.load()) {
#ifdef HAS_NDI
        auto audioWindow = useNdi ? ndiCapture->getAudioWindow() : audio.getAudioWindow();
#else
        auto audioWindow = audio.getAudioWindow();
#endif

        float rms = computeRMS(audioWindow);
        if (rms < SILENCE_THRESHOLD) {
            silenceStreak++;
            if (silenceStreak > SILENCE_STREAK_MAX) {
                if (headless && silenceStreak == SILENCE_STREAK_MAX + 1) {
                    std::cout << ">> [silence]\r" << std::flush;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(static_cast<int>(UPDATE_INTERVAL_MS)));
                continue;
            }
        } else {
            silenceStreak = 0;
        }

        auto segments = transcriber->transcribe(audioWindow, language);
        if (!segments.empty()) {
            currentTranscript.clear();
            for (auto& seg : segments) {
                currentTranscript += seg.text + " ";
            }

            std::string trimmed = currentTranscript;
            while (!trimmed.empty() && trimmed.front() == ' ') trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();

            if (trimmed.size() <= 3) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(static_cast<int>(UPDATE_INTERVAL_MS)));
                continue;
            }

            if (transcriptLog.is_open() && currentTranscript != lastLoggedTranscript) {
                transcriptLog << "[" << getTimeStr() << "] " << trimmed << "\n";
                transcriptLog.flush();
                lastLoggedTranscript = currentTranscript;
            }

            fullTranscript += trimmed + " ";

            // Speaker diarization (runs on the same audio window)
            if (useDiarize && diarizer.isReady()) {
                auto spkResult = diarizer.process(audioWindow);
                currentSpeaker = spkResult.speakerId;

                // Emit speaker_change event when speaker switches
                if (jsonOutput && currentSpeaker != lastEmittedSpeaker && currentSpeaker >= 0) {
                    emitJson("speaker_change",
                        "\"speaker\":" + std::to_string(currentSpeaker) +
                        ",\"totalSpeakers\":" + std::to_string(diarizer.numSpeakers()) +
                        ",\"confidence\":" + std::to_string(spkResult.confidence));
                    lastEmittedSpeaker = currentSpeaker;
                }
            }

            // Emit transcript JSON
            if (jsonOutput) {
                std::string payload = "\"text\":\"" + jsonEscape(trimmed) + "\"";
                if (currentSpeaker >= 0) {
                    payload += ",\"speaker\":" + std::to_string(currentSpeaker);
                }
                emitJson("transcript", payload);
            }

            if (trimmed.size() > 10) {
                currentMatches = matcher.findMatches(trimmed, 5);

                if (!currentMatches.empty() && currentMatches[0].score > 0.82f) {
                    std::string topVerse = currentMatches[0].verse->book + " " +
                        std::to_string(currentMatches[0].verse->chapter) + ":" +
                        std::to_string(currentMatches[0].verse->verse);

                    if (topVerse != lastTopVerse) {
                        lastTopVerse = topVerse;
                        if (versesLog.is_open()) {
                            versesLog << "[" << getTimeStr() << "] "
                                      << topVerse << " ("
                                      << currentMatches[0].verse->translation
                                      << ") - score: "
                                      << std::fixed << std::setprecision(2)
                                      << currentMatches[0].score << "\n"
                                      << "  Transcript: \"" << trimmed << "\"\n"
                                      << "  Verse: \"" << currentMatches[0].verse->text << "\"\n\n";
                            versesLog.flush();
                        }
                    }

                    // Emit verse matches as JSON
                    if (jsonOutput) {
                        std::ostringstream matchJson;
                        matchJson << "\"matches\":[";
                        for (size_t mi = 0; mi < currentMatches.size(); mi++) {
                            auto& m = currentMatches[mi];
                            if (mi > 0) matchJson << ",";
                            matchJson << "{"
                                << "\"book\":\"" << jsonEscape(m.verse->book) << "\","
                                << "\"chapter\":" << m.verse->chapter << ","
                                << "\"verse\":" << m.verse->verse << ","
                                << "\"translation\":\"" << m.verse->translation << "\","
                                << "\"text\":\"" << jsonEscape(m.verse->text) << "\","
                                << "\"score\":" << std::fixed << std::setprecision(3) << m.score
                                << "}";
                        }
                        matchJson << "],\"transcript\":\"" << jsonEscape(trimmed) << "\"";
                        if (currentSpeaker >= 0) {
                            matchJson << ",\"speaker\":" << currentSpeaker;
                        }
                        emitJson("verses", matchJson.str());
                    }
                }
            }
        }

        if (!headless) {
            if (!ui.beginFrame()) break;
            ui.renderTranscript(currentTranscript);
            ui.renderVerseCards(currentMatches);
#ifdef HAS_NDI
            bool audioRunning = useNdi ? ndiCapture->isRunning() : audio.isRunning();
#else
            bool audioRunning = audio.isRunning();
#endif
            ui.renderStatus(audioRunning, whisperModel, bibleDB.size());
            ui.endFrame();
        } else {
            ui.renderTranscript(currentTranscript);
            if (!currentMatches.empty()) {
                ui.renderVerseCards(currentMatches);
            }
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(static_cast<int>(UPDATE_INTERVAL_MS)));
    }

#ifdef HAS_NDI
    if (useNdi) {
        ndiCapture->stop();
        if (ndiThread.joinable()) ndiThread.join();
    } else {
        audio.stop();
    }
#else
    audio.stop();
#endif

    if (transcriptLog.is_open()) {
        transcriptLog << "\n=== END OF SESSION ===\n";
        transcriptLog << "\n--- Full Transcript ---\n" << fullTranscript << "\n";
        transcriptLog.close();
    }
    if (versesLog.is_open()) {
        versesLog << "\n=== END OF SESSION ===\n";
        versesLog.close();
    }

    std::cout << "\n\n  Transcript saved: " << transcriptFile;
    std::cout << "\n  Verses saved: " << versesFile;
    std::cout << "\n\n=== Sermon Scribe stopped. ===\n";
    return 0;
}
