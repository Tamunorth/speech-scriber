cmake_minimum_required(VERSION 3.16)
project(SermonScribe VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Options
option(USE_CUDA "Enable CUDA support for whisper.cpp" ON)
option(BUILD_GUI "Build with ImGui UI" OFF)
option(USE_NDI "Enable NDI audio capture (uses dynamic loading, no SDK required)" ON)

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
    src/transcriber.cpp
    src/bible_db.cpp
    src/verse_matcher.cpp
    src/phonetic.cpp
    src/ui_cards.cpp
)

set(HEADERS
    include/audio_capture.h
    include/transcriber.h
    include/bible_db.h
    include/verse_matcher.h
    include/phonetic.h
    include/ui_cards.h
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

# Copy bibles folder to build dir
add_custom_command(TARGET sermon_scribe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/bibles $<TARGET_FILE_DIR:sermon_scribe>/bibles
)
