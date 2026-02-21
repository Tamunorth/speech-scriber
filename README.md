# Sermon Scribe 🎤📖

Real-time Bible verse detection during live sermons.

## What it does
1. **Listens** to live audio via microphone (PortAudio)
2. **Transcribes** speech in real-time (whisper.cpp, GPU-accelerated)
3. **Detects** Bible verse references using BM25 + phonetic matching + edit distance
4. **Displays** top 5 matching verses as cards with highlighted text

## Architecture
- **C++17**, cross-platform (Windows + macOS)
- **whisper.cpp** — local speech-to-text (no cloud API)
- **PortAudio** — cross-platform audio capture
- **BM25/TF-IDF** — fast text search over Bible verse database
- **Phonetic matching** — handles transcription errors ("world" vs "word")
- **Edit distance** — fuzzy matching for close-but-not-exact phrases
- **ImGui** — lightweight cross-platform GUI (optional, console fallback)

## Building

### Prerequisites
- CMake 3.16+
- C++17 compiler (MSVC on Windows, Clang on macOS)
- PortAudio
- A Whisper GGML model (e.g., `ggml-large-v3-turbo.bin`)

### Build
```bash
git submodule update --init --recursive
mkdir build && cd build
cmake .. -DUSE_CUDA=ON
cmake --build . --config Release
```

### Run
```bash
./sermon_scribe --model path/to/ggml-model.bin --bibles bibles/
```

## Bible Translations
Drop JSON files into `bibles/` — see `bibles/README.md` for format.
Any number of translations can be loaded simultaneously.

## Options
```
--model <path>    Whisper model path
--bibles <dir>    Bible translations directory
--lang <code>     Language (default: en)
--mic <id>        Microphone device index
--cpu             Disable CUDA
--headless        Console mode (no GUI)
```
