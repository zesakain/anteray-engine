/// @file audio_voice.h
/// @brief Voice handles, playback states, and descriptors for bounded voice management.

#pragma once

#include "audio/audio_clip.h"
#include "core/generational_handle.h"

#include <cstdint>

namespace eng::audio {

/// Generational handle referencing an active or paused voice in `AudioSystem`.
using AudioVoiceHandle = GenerationalHandle;

/// @enum VoiceState
/// @brief Internal lifecycle state of a pre-allocated voice slot.
enum class VoiceState : uint8_t {
    Idle = 0,
    Playing = 1,
    Paused = 2,
    Stopping = 3,
    Retired = 4,
};

/// @enum PlaybackState
/// @brief High-level playback state exposed by `AudioSource`.
enum class PlaybackState : uint8_t {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
};

} // namespace eng::audio
