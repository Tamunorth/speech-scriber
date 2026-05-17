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
#include <array>
#include <deque>
#include <mutex>

#ifdef _WIN32
#define NOMINMAX
#include <conio.h>
#include <windows.h>
#include <tlhelp32.h>
#endif

// ── Constants ────────────────────────────────────────────
static const float SILENCE_THRESHOLD = 0.005f;
static const int   SAMPLE_RATE       = 16000;

static std::atomic<bool> g_running{true};

void signalHandler(int) {
    g_running.store(false);
}

// ── SPSC Queue ───────────────────────────────────────────
// Lock-free single-producer / single-consumer queue.
template<typename T, size_t Capacity = 256>
class SPSCQueue {
    std::array<T, Capacity> m_data;
    std::atomic<size_t> m_head{0};
    std::atomic<size_t> m_tail{0};
public:
    bool push(T&& item) {
        size_t head = m_head.load(std::memory_order_relaxed);
        size_t next = (head + 1) % Capacity;
        if (next == m_tail.load(std::memory_order_acquire)) return false; // full
        m_data[head] = std::move(item);
        m_head.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& item) {
        size_t tail = m_tail.load(std::memory_order_relaxed);
        if (tail == m_head.load(std::memory_order_acquire)) return false; // empty
        item = std::move(m_data[tail]);
        m_tail.store((tail + 1) % Capacity, std::memory_order_release);
        return true;
    }
};

// ── Pipeline Message Types ───────────────────────────────
struct AudioChunk {
    std::vector<float> audio;
    float rms;
};

struct TranscriptResult {
    std::string text;
    std::vector<TranscriptSegment> segments;
    int speaker = -1;
};

// ── TranscriptAccumulator ────────────────────────────────
// Rolling window of recent transcript segments for verse search context.
class TranscriptAccumulator {
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::string>> m_segments;
    static constexpr int WINDOW_SECONDS = 10;
public:
    void add(const std::string& text) {
        auto now = std::chrono::steady_clock::now();
        m_segments.push_back({now, text});
        // Evict old segments
        auto cutoff = now - std::chrono::seconds(WINDOW_SECONDS);
        while (!m_segments.empty() && m_segments.front().first < cutoff) {
            m_segments.pop_front();
        }
    }
    std::string getContext() const {
        std::string result;
        for (auto& [_, text] : m_segments) {
            if (!result.empty()) result += ' ';
            result += text;
        }
        return result;
    }
};

// ── Overlap Deduplication ────────────────────────────────
static std::vector<std::string> splitWords(const std::string& s) {
    std::vector<std::string> words;
    std::istringstream iss(s);
    std::string w;
    while (iss >> w) words.push_back(w);
    return words;
}

static std::string deduplicateOverlap(const std::string& previous, const std::string& current) {
    if (previous.empty()) return current;

    auto prevWords = splitWords(previous);
    auto currWords = splitWords(current);

    if (prevWords.empty() || currWords.empty()) return current;

    // Find longest suffix of prevWords that matches prefix of currWords
    size_t maxOverlap = (std::min)(prevWords.size(), currWords.size());
    size_t bestOverlap = 0;

    for (size_t len = 1; len <= maxOverlap; ++len) {
        bool match = true;
        for (size_t j = 0; j < len; ++j) {
            if (prevWords[prevWords.size() - len + j] != currWords[j]) {
                match = false;
                break;
            }
        }
        if (match) bestOverlap = len;
    }

    // Return current with overlapping prefix removed
    std::string result;
    for (size_t i = bestOverlap; i < currWords.size(); ++i) {
        if (!result.empty()) result += ' ';
        result += currWords[i];
    }
    return result;
}

// ── Utility Functions ────────────────────────────────────
float computeRMS(const float* data, size_t count) {
    if (count == 0) return 0.0f;
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) sum += (double)data[i] * data[i];
    return static_cast<float>(std::sqrt(sum / count));
}

float computeRMS(const std::vector<float>& audio) {
    return computeRMS(audio.data(), audio.size());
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

// ── Parent process validation ────────────────────────────
// Prevents standalone execution — engine must be launched by Vies.
#ifdef _WIN32
static bool validateParentProcess() {
    DWORD parentPid = 0;
    DWORD myPid = GetCurrentProcessId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32 pe{};
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) {
        do {
            if (pe.th32ProcessID == myPid) {
                parentPid = pe.th32ParentProcessID;
                break;
            }
        } while (Process32Next(snap, &pe));
    }

    if (parentPid == 0) { CloseHandle(snap); return false; }

    // Look up parent's exe name
    std::string parentName;
    if (Process32First(snap, &pe)) {
        do {
            if (pe.th32ProcessID == parentPid) {
                parentName = pe.szExeFile;
                break;
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);

    // Allow Vies app, debug runners, and common dev tools
    return parentName == "vies_projection_support.exe"
        || parentName == "flutter_tester.exe"
        || parentName == "cmd.exe"
        || parentName == "powershell.exe"
        || parentName == "pwsh.exe"
        || parentName == "bash.exe"
        || parentName == "conhost.exe";
}
#endif

#ifdef _WIN32
static std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring ws((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), ws.data(), len);
    return ws;
}

// Probe for a working NVIDIA driver via the driver shim (nvcuda.dll).
// Returns true only when cuInit(0) succeeds. A missing nvcuda.dll, a missing
// cuInit export, or any non-zero cuInit result means the system cannot run
// CUDA, so we must fall back to CPU BEFORE whisper.cpp loads ggml-cuda.dll
// (which on broken installs fast-fails the process via __fastfail / 0xC0000409).
static bool nvidiaDriverUsable() {
    HMODULE m = LoadLibraryW(L"nvcuda.dll");
    if (!m) return false;
    using CuInit_t = int (*)(unsigned int);
    auto cuInit = (CuInit_t)GetProcAddress(m, "cuInit");
    bool ok = false;
    if (cuInit) {
        __try {
            ok = (cuInit(0) == 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
    }
    FreeLibrary(m);
    return ok;
}
#endif

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

#ifdef _WIN32
    // Enable UTF-8 console output
    SetConsoleOutputCP(CP_UTF8);

    // Validate parent process — prevent standalone extraction
    if (!validateParentProcess()) {
        std::cerr << "This engine must be launched by Vies." << std::endl;
        return 1;
    }

    // Restrict DLL search paths. AddDllDirectory entries (added later) will be
    // searched alongside the application directory and the user-configured dirs.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
                           | LOAD_LIBRARY_SEARCH_USER_DIRS
                           | LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
#endif

    // ── Parse args ──
    std::string whisperModel = "third_party/whisper.cpp/models/ggml-large-v3-turbo.bin";
    std::string biblesDir = "bibles";
    std::string dllDir;
    std::string language = "en";
    std::string outputDir = ".";
    int micDevice = -2; // -2 = interactive select, -1 = default
    bool useCuda = true;
    bool headless = false;
    bool interactive = true;
    bool jsonOutput = false;
    bool listMics = false;
    std::string initialPrompt; // Empty = use built-in default
    bool useVAD = false;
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
        else if (arg == "--dll-dir" && i + 1 < argc) dllDir = argv[++i];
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
                      << "  --dll-dir <path>    Additional DLL search dir (CUDA runtime, etc.)\n"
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

#ifdef _WIN32
    if (!dllDir.empty()) {
        std::wstring wpath = utf8ToWide(dllDir);
        if (!wpath.empty()) {
            DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(wpath.c_str());
            if (cookie == nullptr) {
                std::cerr << "[dll-dir] AddDllDirectory failed for: "
                          << dllDir << " (GetLastError=" << GetLastError() << ")\n";
            } else {
                std::cerr << "[dll-dir] added: " << dllDir << "\n";
            }
        } else {
            std::cerr << "[dll-dir] utf8ToWide failed for: " << dllDir << "\n";
        }
    }

    // GPU pre-flight: if no usable NVIDIA driver, force CPU before whisper.cpp
    // ever asks ggml to load ggml-cuda.dll. Also set CUDA_VISIBLE_DEVICES="" so
    // ggml's static cuda backend registration (which runs unconditionally on
    // first ggml access) sees zero devices and skips the cudaGetDeviceProperties
    // loop whose GGML_ABORT on driver mismatch causes the 0xC0000409 fast-fail.
    if (useCuda && !nvidiaDriverUsable()) {
        std::cerr << "[gpu] No usable NVIDIA driver detected, falling back to CPU.\n";
        useCuda = false;
        SetEnvironmentVariableA("CUDA_VISIBLE_DEVICES", "");
        SetEnvironmentVariableA("GGML_DISABLE_VULKAN", "1");
    } else if (!useCuda) {
        // User explicitly passed --cpu. Still neuter cuda enumeration so a
        // borderline-broken driver doesn't crash us during ggml registry init.
        SetEnvironmentVariableA("CUDA_VISIBLE_DEVICES", "");
    }
#endif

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

    // Thread-safe JSON emission — stdout writes are atomic per-line with flush,
    // but we add a mutex for safety with multi-threaded access.
    std::mutex jsonMutex;
    auto emitJson = [&](const std::string& type, const std::string& payload) {
        if (jsonOutput) {
            std::lock_guard<std::mutex> lock(jsonMutex);
            std::cout << "{\"type\":\"" << type << "\"," << payload << "}\n" << std::flush;
        }
    };

    // ── List mics mode ──
    if (listMics) {
        AudioCapture audioTmp(SAMPLE_RATE, 6.0f);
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
                                                              v0.2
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
        ndiCapture = std::make_unique<NdiAudioCapture>(SAMPLE_RATE, 6.0f);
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
    AudioCapture audio(SAMPLE_RATE, 6.0f);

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

    // Lambda to get audio window from the active source
    auto getAudioWindow = [&]() -> std::vector<float> {
#ifdef HAS_NDI
        if (useNdi) return ndiCapture->getAudioWindow();
#endif
        return audio.getAudioWindow();
    };

    auto isAudioRunning = [&]() -> bool {
#ifdef HAS_NDI
        if (useNdi) return ndiCapture->isRunning();
#endif
        return audio.isRunning();
    };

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

    // ── Print status ──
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

    // ══════════════════════════════════════════════════════
    // ══  4-Thread Pipeline Architecture                 ══
    // ══════════════════════════════════════════════════════
    //
    //  Thread 1 (Audio)     --SPSC-->  Thread 2 (Transcription)
    //  Thread 2 (Transcr.)  --SPSC-->  Thread 3 (Verse Search)
    //  Thread 3 (Verse)     --mutex->  Thread 4 (UI / main)
    //

    // ── Inter-thread queues ──
    SPSCQueue<AudioChunk, 64>       audioToTranscriptQueue;
    SPSCQueue<TranscriptResult, 64> transcriptToVerseQueue;

    // ── Shared state for UI (protected by mutex) ──
    std::mutex uiMutex;
    std::vector<VerseMatch> sharedMatches;
    std::string sharedTranscript;

    // ── Pause flag (controlled via stdin commands) ──
    std::atomic<bool> audioPaused{false};

    // ──────────────────────────────────────────────────────
    // Thread 1: Audio — accumulates 2s chunks with 500ms overlap
    // ──────────────────────────────────────────────────────
    std::thread audioThread([&]() {
        // For PortAudio we can use getNewAudio() for incremental reads.
        // For NDI (and as fallback) we use getAudioWindow() with time-based sending.
        // Both paths send ~2.5s chunks (2s new + 500ms overlap) to the transcriber.

        const size_t CHUNK_SAMPLES   = 2 * SAMPLE_RATE;   // 2s = 32000 samples
        const size_t OVERLAP_SAMPLES = SAMPLE_RATE / 2;    // 500ms = 8000 samples

        std::vector<float> overlapBuffer(OVERLAP_SAMPLES, 0.0f);
        std::vector<float> accumBuffer;
        accumBuffer.reserve(96000); // 6s max

        if (!useNdi) {
            // ── PortAudio path: use getNewAudio() for incremental reads ──
            while (g_running.load(std::memory_order_relaxed)) {
                float tempBuf[4800]; // 300ms at 16kHz
                size_t got = audio.getNewAudio(tempBuf, 4800);
                if (got == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                accumBuffer.insert(accumBuffer.end(), tempBuf, tempBuf + got);

                // Send when we have 2s of new audio
                if (accumBuffer.size() >= CHUNK_SAMPLES) {
                    AudioChunk chunk;
                    // Prepend overlap from previous chunk
                    chunk.audio.reserve(overlapBuffer.size() + accumBuffer.size());
                    chunk.audio.insert(chunk.audio.end(), overlapBuffer.begin(), overlapBuffer.end());
                    chunk.audio.insert(chunk.audio.end(), accumBuffer.begin(), accumBuffer.end());

                    chunk.rms = computeRMS(chunk.audio);

                    // Save last 500ms as overlap for next chunk
                    if (accumBuffer.size() >= OVERLAP_SAMPLES) {
                        overlapBuffer.assign(accumBuffer.end() - OVERLAP_SAMPLES, accumBuffer.end());
                    }

                    if (!audioPaused.load(std::memory_order_relaxed)) {
                        if (!audioToTranscriptQueue.push(std::move(chunk))) {
                            emitJson("warning", "\"message\":\"Audio queue full, dropping chunk\"");
                        }
                    }
                    accumBuffer.clear();
                }
            }
        } else {
            // ── NDI / fallback path: use getAudioWindow() with time-based sending ──
            auto lastSend = std::chrono::steady_clock::now();
            const size_t SEND_SAMPLES = CHUNK_SAMPLES + OVERLAP_SAMPLES; // 2.5s = 40000

            while (g_running.load(std::memory_order_relaxed)) {
                auto now = std::chrono::steady_clock::now();
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSend);

                // Accumulate for 2 seconds before sending
                if (elapsed.count() < 2000) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }

                auto window = getAudioWindow();
                if (window.empty()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }

                // Extract the most recent 2.5s (with 500ms overlap)
                AudioChunk chunk;
                if (window.size() > SEND_SAMPLES) {
                    chunk.audio.assign(window.end() - SEND_SAMPLES, window.end());
                } else {
                    chunk.audio = std::move(window);
                }

                chunk.rms = computeRMS(chunk.audio);
                if (!audioPaused.load(std::memory_order_relaxed)) {
                    if (!audioToTranscriptQueue.push(std::move(chunk))) {
                        emitJson("warning", "\"message\":\"Audio queue full, dropping chunk\"");
                    }
                }
                lastSend = now;
            }
        }
    });

    // ──────────────────────────────────────────────────────
    // Thread 2: Transcription — runs ASR engine on audio chunks
    // ──────────────────────────────────────────────────────
    std::thread transcriptionThread([&]() {
        std::string previousTranscript;
        int lastEmittedSpeaker = -1;

        while (g_running.load(std::memory_order_relaxed)) {
            AudioChunk chunk;
            if (!audioToTranscriptQueue.pop(chunk)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            // Skip silence — no point running ASR on quiet audio
            if (chunk.rms < SILENCE_THRESHOLD) {
                continue;
            }

            auto segments = transcriber->transcribe(chunk.audio, language);
            if (segments.empty()) continue;

            TranscriptResult result;
            for (auto& seg : segments) {
                result.text += seg.text + " ";
            }
            result.segments = std::move(segments);

            // Trim whitespace
            while (!result.text.empty() && result.text.front() == ' ')
                result.text.erase(result.text.begin());
            while (!result.text.empty() && result.text.back() == ' ')
                result.text.pop_back();

            if (result.text.size() <= 3) continue;

            bool isLyrics = false;

            // Deduplicate overlap with previous transcript
            std::string deduplicated = deduplicateOverlap(previousTranscript, result.text);
            previousTranscript = result.text;

            // Use the deduplicated text if non-empty; otherwise the entire
            // chunk was overlap (skip it).
            if (!deduplicated.empty()) {
                result.text = deduplicated;
            }

            // Speaker diarization (runs on the audio chunk)
            if (useDiarize && diarizer.isReady()) {
                auto spkResult = diarizer.process(chunk.audio);
                result.speaker = spkResult.speakerId;

                // Emit speaker_change event when speaker switches
                if (jsonOutput && result.speaker != lastEmittedSpeaker && result.speaker >= 0) {
                    emitJson("speaker_change",
                        "\"speaker\":" + std::to_string(result.speaker) +
                        ",\"totalSpeakers\":" + std::to_string(diarizer.numSpeakers()) +
                        ",\"confidence\":" + std::to_string(spkResult.confidence));
                    lastEmittedSpeaker = result.speaker;
                }
            }

            // Emit lyrics event when Demucs is isolating vocals + engine supports songs
            if (isLyrics && jsonOutput && !result.text.empty()) {
                emitJson("lyrics", "\"text\":\"" + jsonEscape(result.text) + "\"");
            }

            transcriptToVerseQueue.push(std::move(result));
        }
    });

    // ──────────────────────────────────────────────────────
    // Thread 3: Verse Search — matches transcripts to Bible verses
    // ──────────────────────────────────────────────────────
    std::thread verseSearchThread([&]() {
        std::string lastLoggedTranscript;
        std::string lastTopVerse;
        std::string fullTranscript;
        TranscriptAccumulator accumulator;

        while (g_running.load(std::memory_order_relaxed)) {
            TranscriptResult transcript;
            if (!transcriptToVerseQueue.pop(transcript)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            // Add to rolling context window
            accumulator.add(transcript.text);
            fullTranscript += transcript.text + " ";

            // Log transcript to file
            if (transcriptLog.is_open() && transcript.text != lastLoggedTranscript) {
                transcriptLog << "[" << getTimeStr() << "] " << transcript.text << "\n";
                transcriptLog.flush();
                lastLoggedTranscript = transcript.text;
            }

            // Emit transcript JSON
            if (jsonOutput) {
                std::string payload = "\"text\":\"" + jsonEscape(transcript.text) + "\"";
                if (transcript.speaker >= 0) {
                    payload += ",\"speaker\":" + std::to_string(transcript.speaker);
                }
                emitJson("transcript", payload);
            }

            // Update shared transcript for UI (even without verse match)
            {
                std::lock_guard<std::mutex> lock(uiMutex);
                sharedTranscript = transcript.text;
            }

            // Search for verses using rolling context window
            std::string context = accumulator.getContext();
            if (context.size() > 10) {
                auto matches = matcher.findMatches(context, 5);

                if (!matches.empty() && matches[0].score > 0.82f) {
                    std::string topVerse = matches[0].verse->book + " " +
                        std::to_string(matches[0].verse->chapter) + ":" +
                        std::to_string(matches[0].verse->verse);

                    // Log new verse detections
                    if (topVerse != lastTopVerse) {
                        lastTopVerse = topVerse;
                        if (versesLog.is_open()) {
                            versesLog << "[" << getTimeStr() << "] "
                                      << topVerse << " ("
                                      << matches[0].verse->translation
                                      << ") - score: "
                                      << std::fixed << std::setprecision(2)
                                      << matches[0].score << "\n"
                                      << "  Transcript: \"" << transcript.text << "\"\n"
                                      << "  Verse: \"" << matches[0].verse->text << "\"\n\n";
                            versesLog.flush();
                        }
                    }

                    // Emit verse matches as JSON
                    if (jsonOutput) {
                        std::ostringstream matchJson;
                        matchJson << "\"matches\":[";
                        for (size_t mi = 0; mi < matches.size(); mi++) {
                            auto& m = matches[mi];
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
                        matchJson << "],\"transcript\":\"" << jsonEscape(transcript.text) << "\"";
                        if (transcript.speaker >= 0) {
                            matchJson << ",\"speaker\":" << transcript.speaker;
                        }
                        emitJson("verses", matchJson.str());
                    }

                    // Update shared state for UI thread
                    {
                        std::lock_guard<std::mutex> lock(uiMutex);
                        sharedMatches = matches;
                    }
                }
            }
        }

        // On shutdown, finalize the transcript log
        if (transcriptLog.is_open()) {
            transcriptLog << "\n=== END OF SESSION ===\n";
            transcriptLog << "\n--- Full Transcript ---\n" << fullTranscript << "\n";
            transcriptLog.close();
        }
        if (versesLog.is_open()) {
            versesLog << "\n=== END OF SESSION ===\n";
            versesLog.close();
        }
    });

    // ──────────────────────────────────────────────────────
    // Thread 4: Command reader (stdin) — parses JSON commands from parent
    // ──────────────────────────────────────────────────────
    std::thread stdinThread([&]() {
        std::string line;
        while (std::getline(std::cin, line) && g_running.load(std::memory_order_relaxed)) {
            if (line.empty()) continue;
            // Minimal JSON parsing: look for "command":"<value>"
            auto cmdPos = line.find("\"command\"");
            if (cmdPos == std::string::npos) continue;
            auto colonPos = line.find(':', cmdPos + 9);
            if (colonPos == std::string::npos) continue;
            auto q1 = line.find('"', colonPos + 1);
            auto q2 = line.find('"', q1 + 1);
            if (q1 == std::string::npos || q2 == std::string::npos) continue;
            std::string cmd = line.substr(q1 + 1, q2 - q1 - 1);

            if (cmd == "pause") {
                audioPaused.store(true, std::memory_order_relaxed);
                emitJson("status", "\"message\":\"Paused\"");
            } else if (cmd == "resume") {
                audioPaused.store(false, std::memory_order_relaxed);
                emitJson("status", "\"message\":\"Listening...\"");
            } else if (cmd == "quit") {
                emitJson("status", "\"message\":\"Shutting down\"");
                g_running.store(false, std::memory_order_relaxed);
            }
        }
    });

    // ──────────────────────────────────────────────────────
    // Thread 5: UI (main thread) — renders at ~60fps
    // ──────────────────────────────────────────────────────
    while (g_running.load(std::memory_order_relaxed)) {
        std::vector<VerseMatch> displayMatches;
        std::string displayTranscript;
        {
            std::lock_guard<std::mutex> lock(uiMutex);
            displayMatches = sharedMatches;
            displayTranscript = sharedTranscript;
        }

        if (!headless) {
            if (!ui.beginFrame()) break;
            ui.renderTranscript(displayTranscript);
            ui.renderVerseCards(displayMatches);
            ui.renderStatus(isAudioRunning(), whisperModel, bibleDB.size());
            ui.endFrame();
        } else if (!jsonOutput) {
            static std::string lastRenderedTranscript;
            static float lastRenderedScore = -1;
            if (!displayTranscript.empty() && displayTranscript != lastRenderedTranscript) {
                ui.renderTranscript(displayTranscript);
                lastRenderedTranscript = displayTranscript;
            }
            float topScore = displayMatches.empty() ? -1 : displayMatches[0].score;
            if (!displayMatches.empty() && topScore != lastRenderedScore) {
                ui.renderVerseCards(displayMatches);
                lastRenderedScore = topScore;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(16)); // ~60fps
    }

    // ── Shutdown ──
    g_running.store(false);

    // Join all pipeline threads
    if (audioThread.joinable()) audioThread.join();
    if (transcriptionThread.joinable()) transcriptionThread.join();
    if (verseSearchThread.joinable()) verseSearchThread.join();
    // stdin thread will exit when the pipe closes (parent kills process)
    if (stdinThread.joinable()) {
        stdinThread.detach(); // Don't block shutdown waiting for stdin EOF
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

    std::cout << "\n\n  Transcript saved: " << transcriptFile;
    std::cout << "\n  Verses saved: " << versesFile;
    std::cout << "\n\n=== Sermon Scribe stopped. ===\n";
    return 0;
}
