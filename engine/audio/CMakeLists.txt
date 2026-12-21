# engine/audio/CMakeLists.txt
#
# Audio subsystem library (Milestone 13: Audio Playback Core & Spatial Audio).
# Strictly independent of Rendering, Editor, and Game modules.

find_package(SDL3 CONFIG REQUIRED)

add_library(engine_audio STATIC
    src/audio_clip.cpp
    src/audio_mixer.cpp
    src/audio_source.cpp
    src/audio_spatial.cpp
    src/audio_system.cpp
    src/wav_decoder.cpp
    src/null/null_audio_backend.cpp
    src/sdl3/sdl_audio_backend.cpp
)
add_library(anteray::engine_audio ALIAS engine_audio)

target_include_directories(engine_audio
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)

target_link_libraries(engine_audio
    PUBLIC
        anteray::engine_flags
        anteray::engine_core
    PRIVATE
        SDL3::SDL3
)
