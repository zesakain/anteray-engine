/// @file audio_clip.h
/// @brief Decoded PCM audio clip data and handle-based resource descriptors.
///
/// Purpose:
/// Represents validated, playable PCM audio data normalized to canonical Float32 interleaved
/// samples, plus generational handles (`AudioClipHandle`) managed by `AudioSystem`.
///
/// Ownership and Lifetime:
/// - `AudioClip` owns its normalized PCM sample buffer via `std::vector<float>`.
/// - When registered with `AudioSystem::createClip()`, `AudioSystem` owns the clip slot and
///   guarantees sample memory remains valid while any active voice references it, even if
///   `destroyClip()` is called mid-playback.
///
/// Limitations (Milestone 13B):
/// - Accepts decoded PCM (`Float32` or `Int16`) only. Compressed formats (MP3, OGG, FLAC)
///   require a dedicated decoder ADR in a future milestone.
///
/// Thread-safety:
/// - Construction and validation occur on the main thread.
/// - Read-only access to `samples()` from the audio thread is safe while the clip's
///   `activeVoiceRefCount > 0`.

#pragma once

#include "audio/audio_types.h"
#include "core/generational_handle.h"
#include "core/result.h"

#include <cstdint>
#include <span>
#include <vector>

namespace eng::audio {

/// Generational handle referencing a clip registered in `AudioSystem`.
using AudioClipHandle = GenerationalHandle;

/// @struct AudioClipDesc
/// @brief Input descriptor for creating a decoded PCM AudioClip.
///
/// Units and ranges:
/// - `sampleRateHz`: [8000, 192000] Hz.
/// - `channels`: [1, 8].
/// - `frameCount`: > 0.
/// - Sample span length must equal `frameCount * channels`.
struct AudioClipDesc {
    AudioSampleFormat format{AudioSampleFormat::Float32};
    uint32_t sampleRateHz{48000};
    uint32_t channels{1};
    uint32_t frameCount{0};
    std::span<const float> floatSamples{};
    std::span<const int16_t> int16Samples{};
};

/// @struct AudioClipInfo
/// @brief Lightweight metadata snapshot for a registered AudioClip.
struct AudioClipInfo {
    uint32_t sampleRateHz{0};
    uint32_t channels{0};
    uint32_t frameCount{0};
    float durationSeconds{0.0F};
    bool valid{false};
};

/// @class AudioClip
/// @brief Immutable decoded PCM clip normalized to canonical Float32 interleaved samples.
class AudioClip {
public:
    AudioClip() noexcept = default;

    /// Validates `desc` and constructs an `AudioClip` normalized to Float32 interleaved samples.
    ///
    /// Cost / Thread-safety:
    /// - Cold / control-thread operation (allocates `std::vector<float>`). Forbidden in the
    ///   real-time audio callback or hot frame loops.
    ///
    /// Errors:
    /// - `ErrorCode::InvalidArgument` if format, sample rate, channels, frameCount, or sample
    ///   buffer size is invalid or empty.
    [[nodiscard]] static Result<AudioClip> createFromPcm(const AudioClipDesc& desc);

    [[nodiscard]] bool isValid() const noexcept {
        return frameCount_ > 0U && channels_ >= 1U && sampleRateHz_ >= 8000U && !samples_.empty();
    }

    [[nodiscard]] uint32_t getSampleRateHz() const noexcept { return sampleRateHz_; }
    [[nodiscard]] uint32_t getChannels() const noexcept { return channels_; }
    [[nodiscard]] uint32_t getFrameCount() const noexcept { return frameCount_; }
    [[nodiscard]] float getDurationSeconds() const noexcept { return durationSeconds_; }
    [[nodiscard]] std::span<const float> getSamples() const noexcept { return samples_; }

private:
    uint32_t sampleRateHz_{0};
    uint32_t channels_{0};
    uint32_t frameCount_{0};
    float durationSeconds_{0.0F};
    std::vector<float> samples_{};
};

} // namespace eng::audio
