/// @file audio_mixer.h
/// @brief Real-time-safe multi-bus audio mixer and DSP effect processor (Milestone 13D).

#pragma once

#include "audio/audio_bus.h"
#include "audio/audio_clip.h"
#include "audio/audio_effect.h"
#include "audio/audio_voice.h"
#include "audio_command_queue.h"
#include "audio_ring_buffer.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>

namespace eng::audio {

inline constexpr uint32_t kMaxMixChunkFrames = 512U;

/// @struct MixVoiceState
/// @brief Audio-thread-owned mixing state for one pre-allocated voice slot.
struct MixVoiceState {
    uint32_t generation{0};
    uint32_t busIndex{0};
    VoiceState state{VoiceState::Idle};
    const AudioClip* clip{nullptr};
    AudioSampleRingBuffer* streamRingBuffer{nullptr};
    double cursorFrame{0.0};
    uint32_t streamSampleRateHz{48000U};
    double streamFracPos{0.0};
    uint32_t streamFlushEpoch{0U};
    std::array<float, 8> streamPrevFrame{};
    std::array<float, 8> streamCurrFrame{};
    bool streamHasCachedFrames{false};
    float volume{1.0F};
    float pitch{1.0F};
    float leftGain{1.0F};
    float rightGain{1.0F};
    float dopplerPitchScale{1.0F};
    bool loop{false};
};

/// @struct MixBusEffectSlot
/// @brief Audio-thread-owned stateful DSP effect slot on a bus.
struct MixBusEffectSlot {
    AudioEffectParams params{};
    std::array<float, 2> z1{};
    std::array<float, 2> x1{};

    void resetState() noexcept {
        z1 = {0.0F, 0.0F};
        x1 = {0.0F, 0.0F};
    }
};

/// @struct MixBusState
/// @brief Audio-thread-owned bus state and pre-allocated stereo accumulation buffer.
struct MixBusState {
    uint32_t parentIndex{0};
    uint32_t depth{0};
    float gain{1.0F};
    bool audible{false};
    std::array<MixBusEffectSlot, kMaxEffectsPerBus> effects{};
    std::array<float, kMaxMixChunkFrames * 2U> stereoBuffer{};
};

/// Processes up to `maxCommands` from `queue`, mixes active voices into their routed buses,
/// applies bus DSP effects and hierarchical gains leaf-to-root into Master, and writes clamped
/// output into `outSamples`.
///
/// Real-Time Safety:
/// - Zero heap allocations, zero blocking locks, zero I/O, zero logging.
void mixAudioBlock(AudioCommandQueue<512>& queue, std::span<MixVoiceState> mixVoices,
                   std::span<MixBusState> mixBuses,
                   std::span<std::atomic<uint8_t>> sharedVoiceStates, float& masterVolume,
                   uint32_t outputSampleRateHz, float* outSamples, uint32_t frameCount,
                   uint32_t outChannels, uint32_t maxCommands = 256U) noexcept;

} // namespace eng::audio
