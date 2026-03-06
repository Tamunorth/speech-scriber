cmake_minimum_required(VERSION 3.16)
project(SermonScribe VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Options
option(USE_CUDA "Enable CUDA support for whisper.cpp" ON)
option(BUILD_GUI "Build with ImGui UI" OFF)
option(USE_NDI "Enable NDI audio capture (uses dynamic loading, no SDK required)" ON)
option(USE_DIARIZE "Enable speaker diarization with ONNX Runtime" OFF)
option(USE_DEMUCS "Enable Demucs vocal isolation preprocessing" OFF)

# ── whisper.cpp ──────────────────────────────────────────
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/whisper.cpp)

# ── PortAudio (build from source) ────────────────────────
set(PA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/portaudio)

# ── nlohmann/json (header-only) ──────────────────────────
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/json)

# ── Main executable ──────────────────────────────────────
set(SOURCES
    src/main.cpp
    src/audio_capture.cpp
    src/whisper_transcriber.cpp
    src/qwen_transcriber.cpp
    src/voxtral_transcriber.cpp
    src/bible_db.cpp
    src/verse_matcher.cpp
    src/phonetic.cpp
    src/ui_cards.cpp
    src/speaker_diarizer.cpp
    src/demucs_preprocessor.cpp
)

set(HEADERS
    include/audio_capture.h
    include/transcriber_interface.h
    include/transcriber.h
    include/whisper_transcriber.h
    include/qwen_transcriber.h
    include/voxtral_transcriber.h
    include/bible_db.h
    include/verse_matcher.h
    include/phonetic.h
    include/ui_cards.h
    include/speaker_diarizer.h
    include/demucs_preprocessor.h
)

# ── NDI audio capture (dynamic loading, no SDK needed) ────
if(USE_NDI)
    list(APPEND SOURCES src/ndi_audio_capture.cpp)
    list(APPEND HEADERS include/ndi_audio_capture.h)
endif()

add_executable(sermon_scribe ${SOURCES} ${HEADERS})

target_include_directories(sermon_scribe PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party/portaudio/include
)

target_link_libraries(sermon_scribe PRIVATE
    whisper
    portaudio
    nlohmann_json::nlohmann_json
)

if(BUILD_GUI)
    target_compile_definitions(sermon_scribe PRIVATE HAS_GUI=1)
endif()

if(USE_NDI)
    target_compile_definitions(sermon_scribe PRIVATE HAS_NDI=1)
    message(STATUS "NDI audio capture: ENABLED (dynamic loading, no SDK required)")
else()
    message(STATUS "NDI audio capture: DISABLED")
endif()

# ── Speaker diarization (ONNX Runtime) ─────────────────────
if(USE_DIARIZE)
    set(ONNXRUNTIME_ROOT "${CMAKE_SOURCE_DIR}/third_party/onnxruntime" CACHE PATH "ONNX Runtime root directory")

    if(NOT EXISTS "${ONNXRUNTIME_ROOT}/include/onnxruntime_cxx_api.h")
        message(FATAL_ERROR
            "ONNX Runtime not found at ${ONNXRUNTIME_ROOT}\n"
            "Run: powershell -File scripts/setup_diarizer.ps1\n"
            "Or download manually to third_party/onnxruntime/")
    endif()

    find_library(ONNXRUNTIME_LIB onnxruntime PATHS "${ONNXRUNTIME_ROOT}/lib" NO_DEFAULT_PATH)
    if(NOT ONNXRUNTIME_LIB)
        message(FATAL_ERROR "onnxruntime.lib not found in ${ONNXRUNTIME_ROOT}/lib")
    endif()

    target_include_directories(sermon_scribe PRIVATE "${ONNXRUNTIME_ROOT}/include")
    target_link_libraries(sermon_scribe PRIVATE ${ONNXRUNTIME_LIB})
    target_compile_definitions(sermon_scribe PRIVATE HAS_DIARIZE=1)

    # Copy ONNX Runtime DLL to output directory
    file(GLOB ORT_DLLS "${ONNXRUNTIME_ROOT}/lib/*.dll")
    foreach(dll ${ORT_DLLS})
        add_custom_command(TARGET sermon_scribe POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" $<TARGET_FILE_DIR:sermon_scribe>)
    endforeach()

    message(STATUS "Speaker diarization: ENABLED (ONNX Runtime at ${ONNXRUNTIME_ROOT})")
else()
    message(STATUS "Speaker diarization: DISABLED")
endif()

# ── Demucs vocal isolation ────────────────────────────────
if(USE_DEMUCS)
    if(NOT USE_DIARIZE)
        set(ONNXRUNTIME_ROOT "${CMAKE_SOURCE_DIR}/third_party/onnxruntime" CACHE PATH "ONNX Runtime root directory")
        if(NOT EXISTS "${ONNXRUNTIME_ROOT}/include/onnxruntime_cxx_api.h")
            message(FATAL_ERROR "ONNX Runtime not found. Required for Demucs.")
        endif()
        find_library(ONNXRUNTIME_LIB onnxruntime PATHS "${ONNXRUNTIME_ROOT}/lib" NO_DEFAULT_PATH)
        target_include_directories(sermon_scribe PRIVATE "${ONNXRUNTIME_ROOT}/include")
        target_link_libraries(sermon_scribe PRIVATE ${ONNXRUNTIME_LIB})
    endif()
    target_compile_definitions(sermon_scribe PRIVATE HAS_DEMUCS=1)
    message(STATUS "Demucs vocal isolation: ENABLED")
else()
    message(STATUS "Demucs vocal isolation: DISABLED")
endif()

# Copy bibles folder to build dir
add_custom_command(TARGET sermon_scribe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/bibles $<TARGET_FILE_DIR:sermon_scribe>/bibles
)
