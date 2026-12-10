/// @file audio_mixer.h
/// @brief Real-time-safe voice mixing core for Milestone 13B.

#pragma once

#include "audio/audio_clip.h"
#include "audio/audio_voice.h"
#include "audio_command_queue.h"

#include <atomic>
#include <cstdint>
#include <span>

namespace eng::audio {

/// @struct MixVoiceState
/// @brief Audio-thread-owned mixing state for one pre-allocated voice slot.
struct MixVoiceState {
    uint32_t generation{0};
    VoiceState state{VoiceState::Idle};
    const AudioClip* clip{nullptr};
    double cursorFrame{0.0};
    float volume{1.0F};
    float pitch{1.0F};
    float leftGain{1.0F};
    float rightGain{1.0F};
    float dopplerPitchScale{1.0F};
    bool loop{false};
};

/// Processes up to `maxCommands` from `queue` and mixes active voices into `outSamples`.
///
/// Real-Time Safety:
/// - Zero heap allocations, zero blocking locks, zero I/O, zero logging.
void mixAudioBlock(AudioCommandQueue<512>& queue, std::span<MixVoiceState> mixVoices,
                   std::span<std::atomic<uint8_t>> sharedVoiceStates, float& masterVolume,
                   uint32_t outputSampleRateHz, float* outSamples, uint32_t frameCount,
                   uint32_t outChannels, uint32_t maxCommands = 256U) noexcept;

} // namespace eng::audio
