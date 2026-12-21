/// @file audio_effect.h
/// @brief Bounded, real-time-safe bus effect descriptors for Milestone 13D.

#pragma once

#include <algorithm>
#include <cstdint>

namespace eng::audio {

/// Maximum number of effect slots attached to a single audio bus.
inline constexpr uint32_t kMaxEffectsPerBus = 4U;

/// @enum AudioEffectType
/// @brief Supported real-time DSP effect types on an audio bus.
enum class AudioEffectType : uint8_t {
    None = 0,
    Gain = 1,
    LowPass = 2,
    HighPass = 3,
};

/// @struct AudioEffectParams
/// @brief Explicit configuration parameters for a bus effect slot.
///
/// Units and ranges:
/// - `gain`: Linear gain in `[0.0F, 4.0F]` (used by `AudioEffectType::Gain`).
/// - `cutoffHz`: Filter cutoff frequency in `[20.0F, 20000.0F]` Hz (used by `LowPass` /
/// `HighPass`).
struct AudioEffectParams {
    AudioEffectType type{AudioEffectType::None};
    bool enabled{true};
    float gain{1.0F};
    float cutoffHz{1000.0F};

    [[nodiscard]] constexpr AudioEffectParams sanitized() const noexcept {
        AudioEffectParams out = *this;
        out.gain = std::clamp(gain, 0.0F, 4.0F);
        out.cutoffHz = std::clamp(cutoffHz, 20.0F, 20000.0F);
        return out;
    }
};

} // namespace eng::audio
