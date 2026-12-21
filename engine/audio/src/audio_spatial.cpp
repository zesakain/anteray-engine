/// @file audio_spatial.cpp
/// @brief 3D spatial audio listener, attenuation, panning, and Doppler calculations.

#include "audio/audio_spatial.h"

#include <algorithm>
#include <cmath>

namespace eng::audio {

namespace {
constexpr float kPi = 3.14159265358979323846F;

[[nodiscard]] bool isFiniteVec3(const Vec3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
} // namespace

AudioListener AudioListener::fromTransform(const Transform& transform,
                                           const Vec3& velocityMetersPerSec) noexcept {
    Vec3 fwd = transform.rotation.rotate(Vec3(0.0F, 0.0F, -1.0F));
    Vec3 upVec = transform.rotation.rotate(Vec3(0.0F, 1.0F, 0.0F));
    if (fwd.lengthSq() > 1e-8F) {
        fwd = fwd.normalized();
    } else {
        fwd = Vec3(0.0F, 0.0F, -1.0F);
    }
    if (upVec.lengthSq() > 1e-8F) {
        upVec = upVec.normalized();
    } else {
        upVec = Vec3(0.0F, 1.0F, 0.0F);
    }

    return AudioListener{
        .position = isFiniteVec3(transform.position) ? transform.position : Vec3{},
        .forward = fwd,
        .up = upVec,
        .velocity = isFiniteVec3(velocityMetersPerSec) ? velocityMetersPerSec : Vec3{},
        .active = true,
    };
}

float computeDistanceAttenuation(float distanceMeters, float referenceDistanceMeters,
                                 float maxDistanceMeters, float rolloffFactor,
                                 AttenuationModel model) noexcept {
    if (!std::isfinite(distanceMeters) || !std::isfinite(referenceDistanceMeters) ||
        !std::isfinite(maxDistanceMeters) || !std::isfinite(rolloffFactor)) {
        return 1.0F;
    }

    const float dist = std::max(0.0F, distanceMeters);
    const float refDist = std::max(1e-4F, referenceDistanceMeters);
    const float maxDist = std::max(refDist, maxDistanceMeters);
    const float rolloff = std::max(0.0F, rolloffFactor);

    if (dist <= refDist || rolloff <= 0.0F) {
        return 1.0F;
    }
    if (dist >= maxDist) {
        return 0.0F;
    }

    switch (model) {
    case AttenuationModel::Linear: {
        const float span = maxDist - refDist;
        if (span <= 1e-6F) {
            return 0.0F;
        }
        const float gain = 1.0F - (rolloff * ((dist - refDist) / span));
        return std::clamp(gain, 0.0F, 1.0F);
    }
    case AttenuationModel::InverseDistance: {
        const float denom = refDist + (rolloff * (dist - refDist));
        if (denom <= 1e-6F) {
            return 1.0F;
        }
        return std::clamp(refDist / denom, 0.0F, 1.0F);
    }
    case AttenuationModel::Exponential: {
        const float ratio = dist / refDist;
        const float gain = std::pow(ratio, -rolloff);
        return std::isfinite(gain) ? std::clamp(gain, 0.0F, 1.0F) : 0.0F;
    }
    }
    return 1.0F;
}

void computeEqualPowerPan(const AudioListener& listener, const Vec3& sourcePosition, float& outPan,
                          float& outLeftGain, float& outRightGain) noexcept {
    if (!isFiniteVec3(listener.position) || !isFiniteVec3(sourcePosition)) {
        outPan = 0.0F;
        outLeftGain = 0.70710678F;
        outRightGain = 0.70710678F;
        return;
    }

    const Vec3 toSource = sourcePosition - listener.position;
    if (toSource.lengthSq() <= 1e-8F) {
        outPan = 0.0F;
        outLeftGain = 0.70710678F;
        outRightGain = 0.70710678F;
        return;
    }

    Vec3 fwd = (listener.forward.lengthSq() > 1e-8F) ? listener.forward.normalized()
                                                     : Vec3(0.0F, 0.0F, -1.0F);
    Vec3 upVec =
        (listener.up.lengthSq() > 1e-8F) ? listener.up.normalized() : Vec3(0.0F, 1.0F, 0.0F);
    Vec3 rightVec = Vec3::cross(fwd, upVec);
    if (rightVec.lengthSq() <= 1e-8F) {
        rightVec = Vec3(1.0F, 0.0F, 0.0F);
    } else {
        rightVec = rightVec.normalized();
    }

    const Vec3 dir = toSource.normalized();
    outPan = std::clamp(Vec3::dot(dir, rightVec), -1.0F, 1.0F);

    // Equal-power panning: angle in [0, pi/2], L^2 + R^2 == 1.0 (no center dip/phase cancel).
    const float angle = (outPan + 1.0F) * (kPi * 0.25F);
    outLeftGain = std::cos(angle);
    outRightGain = std::sin(angle);
}

float computeDopplerPitch(const Vec3& listenerPos, const Vec3& listenerVel, const Vec3& sourcePos,
                          const Vec3& sourceVel, float speedOfSoundMetersPerSec,
                          float dopplerFactor) noexcept {
    if (!isFiniteVec3(listenerPos) || !isFiniteVec3(listenerVel) || !isFiniteVec3(sourcePos) ||
        !isFiniteVec3(sourceVel) || !std::isfinite(speedOfSoundMetersPerSec) ||
        !std::isfinite(dopplerFactor)) {
        return 1.0F;
    }

    const float factor = std::clamp(dopplerFactor, 0.0F, 4.0F);
    if (factor <= 0.0F) {
        return 1.0F;
    }

    const Vec3 delta = sourcePos - listenerPos;
    const float distSq = delta.lengthSq();
    if (distSq <= 1e-10F) {
        return 1.0F;
    }

    const float c = std::max(1.0F, speedOfSoundMetersPerSec);
    const Vec3 dir = delta / std::sqrt(distSq); // unit vector from listener -> source

    // Positive vListenerRadial: listener moving toward source -> increases observed pitch.
    // Positive vSourceRadial: source moving away from listener -> decreases observed pitch.
    const float vListenerRadial = Vec3::dot(listenerVel, dir) * factor;
    const float vSourceRadial = Vec3::dot(sourceVel, dir) * factor;

    const float num = std::max(0.25F * c, c + vListenerRadial);
    const float den = std::max(0.25F * c, c + vSourceRadial);
    return std::clamp(num / den, 0.25F, 4.0F);
}

SpatialEvalResult evaluateSpatialAudio(const AudioListener& listener,
                                       const SpatialSourceConfig& source) noexcept {
    if (!source.spatialized || !listener.active) {
        return SpatialEvalResult{
            .leftGain = 1.0F,
            .rightGain = 1.0F,
            .dopplerPitchScale = 1.0F,
            .attenuationGain = 1.0F,
            .pan = 0.0F,
        };
    }

    const Vec3 delta = source.position - listener.position;
    const float distance =
        (isFiniteVec3(delta) && delta.lengthSq() > 0.0F) ? std::sqrt(delta.lengthSq()) : 0.0F;

    const float atten = computeDistanceAttenuation(distance, source.referenceDistanceMeters,
                                                   source.maxDistanceMeters, source.rolloffFactor,
                                                   source.attenuationModel);

    float pan = 0.0F;
    float panL = 0.70710678F;
    float panR = 0.70710678F;
    computeEqualPowerPan(listener, source.position, pan, panL, panR);

    const float doppler =
        source.dopplerEnabled
            ? computeDopplerPitch(listener.position, listener.velocity, source.position,
                                  source.velocity, source.speedOfSoundMetersPerSec,
                                  source.dopplerFactor)
            : 1.0F;

    return SpatialEvalResult{
        .leftGain = panL * atten,
        .rightGain = panR * atten,
        .dopplerPitchScale = doppler,
        .attenuationGain = atten,
        .pan = pan,
    };
}

} // namespace eng::audio
