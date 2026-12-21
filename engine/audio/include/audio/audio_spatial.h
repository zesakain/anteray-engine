/// @file audio_spatial.h
/// @brief 3D spatial audio listener, source configuration, attenuation, panning, and Doppler math.
///
/// Purpose:
/// Provides pure, allocation-free 3D spatial audio types and math functions using ANTERAY's
/// `core/math.h` (`Vec3`, `Quat`, `Transform`) without any rendering or ECS dependencies.
///
/// Thread-safety:
/// Value types and pure math functions; safe to evaluate on the main thread before snapshotting
/// gains and Doppler pitch into the lock-free `AudioCommandQueue`.

#pragma once

#include "core/math.h"

#include <cstdint>

namespace eng::audio {

/// @enum AttenuationModel
/// @brief Distance rolloff curve for 3D spatial audio sources.
enum class AttenuationModel : uint8_t {
    Linear = 0,
    InverseDistance = 1,
    Exponential = 2,
};

/// @struct AudioListener
/// @brief World-space 3D listener state (single active listener policy).
struct AudioListener {
    Vec3 position{0.0F, 0.0F, 0.0F};
    Vec3 forward{0.0F, 0.0F, -1.0F};
    Vec3 up{0.0F, 1.0F, 0.0F};
    Vec3 velocity{0.0F, 0.0F, 0.0F};
    bool active{true};

    /// Constructs an `AudioListener` from an engine `Transform` (right-handed `-Z` forward, `+Y`
    /// up) and linear velocity in meters/second.
    [[nodiscard]] static AudioListener
    fromTransform(const Transform& transform, const Vec3& velocityMetersPerSec = {}) noexcept;
};

/// @struct SpatialSourceConfig
/// @brief Per-source 3D spatialization, attenuation, and Doppler parameters.
///
/// Units and ranges:
/// - `referenceDistanceMeters`: > 0.0F (distance at which gain is 1.0).
/// - `maxDistanceMeters`: >= `referenceDistanceMeters` (distance at which gain reaches 0.0).
/// - `rolloffFactor`: >= 0.0F.
/// - `speedOfSoundMetersPerSec`: > 0.0F (default 343.0 m/s).
struct SpatialSourceConfig {
    bool spatialized{false};
    Vec3 position{0.0F, 0.0F, 0.0F};
    Vec3 velocity{0.0F, 0.0F, 0.0F};
    float referenceDistanceMeters{1.0F};
    float maxDistanceMeters{50.0F};
    float rolloffFactor{1.0F};
    AttenuationModel attenuationModel{AttenuationModel::InverseDistance};
    bool dopplerEnabled{true};
    float dopplerFactor{1.0F};
    float speedOfSoundMetersPerSec{343.0F};
};

/// @struct SpatialEvalResult
/// @brief Evaluated stereo channel gains and Doppler pitch multiplier for a source.
struct SpatialEvalResult {
    float leftGain{1.0F};
    float rightGain{1.0F};
    float dopplerPitchScale{1.0F};
    float attenuationGain{1.0F};
    float pan{0.0F};
};

/// Computes bounded distance attenuation gain in `[0.0F, 1.0F]`.
[[nodiscard]] float computeDistanceAttenuation(float distanceMeters, float referenceDistanceMeters,
                                               float maxDistanceMeters, float rolloffFactor,
                                               AttenuationModel model) noexcept;

/// Computes stereo pan in `[-1.0F, 1.0F]` and equal-power `(leftGain, rightGain)` in `[0.0F,
/// 1.0F]`.
void computeEqualPowerPan(const AudioListener& listener, const Vec3& sourcePosition, float& outPan,
                          float& outLeftGain, float& outRightGain) noexcept;

/// Computes listener-relative radial Doppler pitch multiplier, clamped to `[0.25F, 4.0F]`.
[[nodiscard]] float computeDopplerPitch(const Vec3& listenerPos, const Vec3& listenerVel,
                                        const Vec3& sourcePos, const Vec3& sourceVel,
                                        float speedOfSoundMetersPerSec,
                                        float dopplerFactor) noexcept;

/// Evaluates combined distance attenuation, equal-power stereo panning, and Doppler pitch.
[[nodiscard]] SpatialEvalResult evaluateSpatialAudio(const AudioListener& listener,
                                                     const SpatialSourceConfig& source) noexcept;

} // namespace eng::audio
