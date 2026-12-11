/// @file audio_voice.h
/// @brief Voice handles, playback states, and descriptors for bounded voice management.

#pragma once

#include "audio/audio_clip.h"
#include "core/error.h"
#include "core/generational_handle.h"

#include <cstdint>

namespace eng::audio {

/// Generational handle referencing an active or paused voice in `AudioSystem`.
using AudioVoiceHandle = GenerationalHandle;

/// @enum VoiceState
/// @brief Internal lifecycle state of a pre-allocated voice slot.
///
/// State-machine transitions and thread ownership:
/// - `Idle -> Playing`: control thread (`playClip` / `playStream`), after incrementing refcount.
/// - `Playing -> Paused`: control thread (`pauseVoice`) via CAS (`Playing` expected).
/// - `Paused -> Playing`: control thread (`resumeVoice`) via CAS (`Paused` expected).
/// - `Playing/Paused -> Stopping`: control thread (`stopVoice`) via CAS; never overwrites
/// `Retired`.
/// - `Playing/Stopping -> Retired`: audio callback thread on natural completion or `StopVoice`
///   after clearing `MixVoiceState` clip/stream pointers.
/// - `Retired -> Idle`: control thread (`reclaimCompletedAndRetired`), decrementing refcounts
///   exactly once and incrementing slot generation.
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

/// @enum AudioVoiceEventType
/// @brief Control-thread lifecycle event emitted for an audio voice.
enum class AudioVoiceEventType : uint8_t {
    Started = 0,
    Finished = 1,
    Stopped = 2,
    Error = 3,
};

/// @struct AudioVoiceEvent
/// @brief Bounded, allocation-free voice lifecycle event drained on the control thread.
struct AudioVoiceEvent {
    AudioVoiceEventType type{AudioVoiceEventType::Started};
    AudioVoiceHandle voice{};
    ErrorCode errorCode{ErrorCode::Ok};
};

/// @struct AudioVoiceDebugInfo
/// @brief Read-only snapshot of an active or paused voice for editor/telemetry inspection.
struct AudioVoiceDebugInfo {
    AudioVoiceHandle voice{};
    AudioClipHandle clip{};
    AudioBusHandle bus{};
    VoiceState state{VoiceState::Idle};
    bool isStreaming{false};
};

} // namespace eng::audio
