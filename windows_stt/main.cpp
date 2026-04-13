// windows_stt - WinRT SpeechRecognizer wrapper with JSON-line stdout output
// Standalone exe: no whisper, no portaudio, no nlohmann/json

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.SpeechRecognition.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Globalization.h>

#include <iostream>
#include <string>
#include <atomic>
#include <mutex>
#include <thread>
#include <csignal>

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Media::SpeechRecognition;
using namespace Windows::Devices::Enumeration;
using namespace Windows::Globalization;

// ── Globals ──────────────────────────────────────────────
static std::atomic<bool> g_running{true};
static DWORD g_mainThreadId = 0;
static std::mutex g_stdoutMutex;

static constexpr UINT WM_RESTART_SESSION = WM_USER + 1;

// ── Signal handler ───────────────────────────────────────
void signalHandler(int) {
    g_running.store(false);
    PostThreadMessage(g_mainThreadId, WM_QUIT, 0, 0);
}

// ── Helpers ──────────────────────────────────────────────

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

std::string toUtf8(const winrt::hstring& hs) {
    if (hs.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, hs.c_str(), static_cast<int>(hs.size()),
                                  nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string result(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, hs.c_str(), static_cast<int>(hs.size()),
                        result.data(), len, nullptr, nullptr);
    return result;
}

winrt::hstring toHstring(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                  nullptr, 0);
    if (len <= 0) return {};
    std::wstring ws(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                        ws.data(), len);
    return winrt::hstring(ws);
}

void emitJson(const std::string& type, const std::string& payload) {
    std::lock_guard<std::mutex> lock(g_stdoutMutex);
    std::cout << "{\"type\":\"" << type << "\"," << payload << "}\n" << std::flush;
}

void emitStatus(const std::string& message) {
    emitJson("status", "\"message\":\"" + jsonEscape(message) + "\"");
}

void emitError(const std::string& message) {
    emitJson("error", "\"message\":\"" + jsonEscape(message) + "\"");
}

// ── Mic enumeration ──────────────────────────────────────

int listMicrophones() {
    try {
        auto devices = DeviceInformation::FindAllAsync(DeviceClass::AudioCapture).get();

        std::lock_guard<std::mutex> lock(g_stdoutMutex);
        std::cout << "[";
        for (uint32_t i = 0; i < devices.Size(); i++) {
            if (i > 0) std::cout << ",";
            auto dev = devices.GetAt(i);
            std::string name = jsonEscape(toUtf8(dev.Name()));
            std::string deviceId = jsonEscape(toUtf8(dev.Id()));
            std::cout << "{\"id\":" << i
                      << ",\"name\":\"" << name
                      << "\",\"deviceId\":\"" << deviceId << "\"}";
        }
        std::cout << "]\n" << std::flush;
        return 0;
    } catch (const winrt::hresult_error& e) {
        std::cerr << "Failed to enumerate microphones: " << toUtf8(e.message()) << "\n";
        return 1;
    }
}

// ── Stdin monitor thread ─────────────────────────────────
// Detects when the parent process dies (stdin pipe broken) and posts WM_QUIT.

void stdinMonitorThread() {
    HANDLE hStdin = GetStdHandle(STD_INPUT_HANDLE);
    while (g_running.load()) {
        DWORD available = 0;
        BOOL ok = PeekNamedPipe(hStdin, nullptr, 0, nullptr, &available, nullptr);
        if (!ok) {
            // Pipe broken — parent died
            g_running.store(false);
            PostThreadMessage(g_mainThreadId, WM_QUIT, 0, 0);
            return;
        }
        // Drain any available bytes so the pipe doesn't fill up
        if (available > 0) {
            char buf[256];
            DWORD bytesRead = 0;
            ReadFile(hStdin, buf, (std::min)(available, (DWORD)sizeof(buf)), &bytesRead, nullptr);
        }
        Sleep(200);
    }
}

// ── Usage ────────────────────────────────────────────────

void printUsage() {
    std::cout <<
        "windows_stt - Windows built-in speech-to-text (WinRT SpeechRecognizer)\n\n"
        "Usage: windows_stt [options]\n"
        "  --json          Enable JSON output (always on, accepted for compat)\n"
        "  --list-mics     List audio capture devices as JSON and exit\n"
        "  --lang <code>   Language code (default: en-US)\n"
        "  --mic <id>      Microphone index (accepted but ignored; uses system default)\n"
        "  --headless      No-op (always headless)\n"
        "  --help          Show this help message\n";
}

// ── Main ─────────────────────────────────────────────────

// ── Parent process validation ────────────────────────────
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

    return parentName == "vies_projection_support.exe"
        || parentName == "flutter_tester.exe"
        || parentName == "cmd.exe"
        || parentName == "powershell.exe"
        || parentName == "pwsh.exe"
        || parentName == "bash.exe"
        || parentName == "conhost.exe";
}

int main(int argc, char* argv[]) {
    SetConsoleOutputCP(CP_UTF8);

    if (!validateParentProcess()) {
        std::cerr << "This engine must be launched by Vies." << std::endl;
        return 1;
    }

    g_mainThreadId = GetCurrentThreadId();

    std::string lang = "en-US";
    bool doListMics = false;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--json") {
            // Always on, accepted for compatibility
        } else if (arg == "--list-mics") {
            doListMics = true;
        } else if (arg == "--lang" && i + 1 < argc) {
            lang = argv[++i];
        } else if (arg == "--mic" && i + 1 < argc) {
            ++i; // Accepted but ignored
        } else if (arg == "--headless") {
            // No-op
        } else if (arg == "--help") {
            printUsage();
            return 0;
        }
    }

    // Initialize WinRT apartment — STA required for SpeechRecognizer
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    if (doListMics) {
        int ret = listMicrophones();
        winrt::uninit_apartment();
        return ret;
    }

    // Install signal handlers
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    // Start stdin monitor thread
    std::thread stdinThread(stdinMonitorThread);
    stdinThread.detach();

    // Warn (but don't block) if running elevated — WinRT SpeechRecognizer
    // throws 0x800455A0 from admin processes because the UWP audio broker
    // service refuses high-integrity callers.
    {
        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            TOKEN_ELEVATION elev{};
            DWORD size = 0;
            if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &size)
                && elev.TokenIsElevated) {
                emitError("Running as Administrator. Windows Speech Recognition "
                          "does not work in elevated processes. Please launch "
                          "the app from a normal (non-admin) terminal or shortcut.");
                CloseHandle(token);
                winrt::uninit_apartment();
                return 1;
            }
            CloseHandle(token);
        }
    }

    try {
        emitStatus("Initializing speech recognizer...");

        // Create recognizer with specified language
        Language language(toHstring(lang));
        SpeechRecognizer recognizer(language);

        // Try dictation constraint (online, best quality) first.
        // Falls back to no-constraint mode (offline) if online speech is disabled.
        bool usedDictation = false;
        {
            emitStatus("Compiling dictation constraints...");
            SpeechRecognitionTopicConstraint dictation(
                SpeechRecognitionScenario::Dictation, L"dictation");
            recognizer.Constraints().Append(dictation);

            bool dictationOk = false;
            try {
                auto compileResult = recognizer.CompileConstraintsAsync().get();
                dictationOk = (compileResult.Status() == SpeechRecognitionResultStatus::Success);
            } catch (...) {
                dictationOk = false;
            }

            if (dictationOk) {
                usedDictation = true;
            } else {
                // Dictation constraint failed — online speech likely disabled.
                // Fall back to offline recognition (no constraints).
                emitStatus("Online dictation unavailable, using offline recognition...");
                recognizer.Constraints().Clear();
                auto fallbackResult = recognizer.CompileConstraintsAsync().get();
                if (fallbackResult.Status() != SpeechRecognitionResultStatus::Success) {
                    emitError("Speech recognition unavailable. Enable 'Online speech recognition' "
                              "in Windows Settings > Privacy & Security > Speech for best results, "
                              "or install the English speech pack in Settings > Time & Language > Speech.");
                    winrt::uninit_apartment();
                    return 1;
                }
            }
        }

        // Subscribe to hypothesis events (partial results)
        recognizer.HypothesisGenerated(
            [](const SpeechRecognizer&, const SpeechRecognitionHypothesisGeneratedEventArgs& args) {
                std::string text = toUtf8(args.Hypothesis().Text());
                if (!text.empty()) {
                    emitJson("transcript", "\"text\":\"" + jsonEscape(text) + "\"");
                }
            });

        // Subscribe to result events (final results)
        recognizer.ContinuousRecognitionSession().ResultGenerated(
            [](const SpeechContinuousRecognitionSession&,
               const SpeechContinuousRecognitionResultGeneratedEventArgs& args) {
                auto result = args.Result();
                if (result.Status() == SpeechRecognitionResultStatus::Success) {
                    std::string text = toUtf8(result.Text());
                    if (!text.empty()) {
                        emitJson("transcript",
                                 "\"text\":\"" + jsonEscape(text) + "\",\"isFinal\":true");
                    }
                }
            });

        // Subscribe to session completed (timeout or error — auto-restart)
        recognizer.ContinuousRecognitionSession().Completed(
            [](const SpeechContinuousRecognitionSession&,
               const SpeechContinuousRecognitionCompletedEventArgs& args) {
                // Post restart message to main thread
                auto status = args.Status();
                if (status == SpeechRecognitionResultStatus::TimeoutExceeded ||
                    status == SpeechRecognitionResultStatus::Success ||
                    status == SpeechRecognitionResultStatus::UserCanceled) {
                    // UserCanceled (5) fires when the online dictation service
                    // disconnects or times out — not an actual user action.
                    // Restart the session seamlessly.
                    PostThreadMessage(g_mainThreadId, WM_RESTART_SESSION, 0, 0);
                } else if (status == SpeechRecognitionResultStatus::MicrophoneUnavailable) {
                    emitError("Microphone access denied. Check Windows Settings > "
                              "Privacy & Security > Microphone.");
                    g_running.store(false);
                    PostThreadMessage(g_mainThreadId, WM_QUIT, 0, 0);
                } else {
                    emitError("Recognition session ended with status: " +
                              std::to_string(static_cast<int>(status)));
                    g_running.store(false);
                    PostThreadMessage(g_mainThreadId, WM_QUIT, 0, 0);
                }
            });

        // Start continuous recognition
        recognizer.ContinuousRecognitionSession().StartAsync().get();
        emitJson("listening", usedDictation
            ? "\"message\":\"Ready (online dictation)\""
            : "\"message\":\"Ready (offline)\"");

        // ── Message pump ─────────────────────────────────
        MSG msg;
        while (g_running.load()) {
            BOOL ret = GetMessage(&msg, nullptr, 0, 0);
            if (ret == 0 || ret == -1) {
                // WM_QUIT or error
                break;
            }

            if (msg.message == WM_RESTART_SESSION) {
                if (!g_running.load()) break;
                try {
                    recognizer.ContinuousRecognitionSession().StartAsync().get();
                    emitStatus("Session restarted after timeout");
                } catch (const winrt::hresult_error& e) {
                    emitError("Failed to restart session: " + toUtf8(e.message()));
                    break;
                }
                continue;
            }

            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        // ── Cleanup ──────────────────────────────────────
        try {
            recognizer.ContinuousRecognitionSession().StopAsync().get();
        } catch (...) {
            // Ignore errors during shutdown
        }

    } catch (const winrt::hresult_error& e) {
        std::string msg = toUtf8(e.message());

        // Detect microphone access denied specifically
        if (e.code() == HRESULT(0x80070005) /* E_ACCESSDENIED */) {
            emitError("Microphone access denied. Check Windows Settings > "
                      "Privacy & Security > Microphone and ensure this app is allowed.");
        } else {
            emitError("WinRT error: " + msg + " (0x" +
                      ([&]() -> std::string {
                          char buf[16];
                          snprintf(buf, sizeof(buf), "%08X",
                                   static_cast<unsigned int>(static_cast<uint32_t>(e.code())));
                          return buf;
                      })() + ")");
        }
        winrt::uninit_apartment();
        return 1;
    } catch (const std::exception& e) {
        emitError(std::string("Unexpected error: ") + e.what());
        winrt::uninit_apartment();
        return 1;
    }

    winrt::uninit_apartment();
    return 0;
}
