/// @file audio_spatial_test.cpp
/// @brief Deterministic 3D spatial audio regression tests for Milestone 13C.

#include "audio/audio_source.h"
#include "audio/audio_spatial.h"
#include "audio/audio_system.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "TEST_CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #cond      \
                      << '\n';                                                                     \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (false)

namespace {

constexpr float kEps = 1e-4F;

void testDistanceAttenuationModelsAndBoundaries() {
    using eng::audio::AttenuationModel;
    using eng::audio::computeDistanceAttenuation;

    // Reference distance and zero distance -> 1.0
    for (auto model : {AttenuationModel::Linear, AttenuationModel::InverseDistance,
                       AttenuationModel::Exponential}) {
        TEST_CHECK(std::fabs(computeDistanceAttenuation(0.0F, 1.0F, 10.0F, 1.0F, model) - 1.0F) <
                   kEps);
        TEST_CHECK(std::fabs(computeDistanceAttenuation(1.0F, 1.0F, 10.0F, 1.0F, model) - 1.0F) <
                   kEps);
        // Beyond max distance -> 0.0
        TEST_CHECK(std::fabs(computeDistanceAttenuation(10.0F, 1.0F, 10.0F, 1.0F, model)) < kEps);
        TEST_CHECK(std::fabs(computeDistanceAttenuation(25.0F, 1.0F, 10.0F, 1.0F, model)) < kEps);
    }

    // Linear midpoint: ref=1, max=11, dist=6 -> 0.5
    TEST_CHECK(
        std::fabs(computeDistanceAttenuation(6.0F, 1.0F, 11.0F, 1.0F, AttenuationModel::Linear) -
                  0.5F) < kEps);

    // InverseDistance: ref=1, max=100, rolloff=1, dist=3 -> 1 / (1 + 2) = 1/3
    TEST_CHECK(std::fabs(computeDistanceAttenuation(3.0F, 1.0F, 100.0F, 1.0F,
                                                    AttenuationModel::InverseDistance) -
                         (1.0F / 3.0F)) < kEps);

    // Exponential: ref=1, max=100, rolloff=2, dist=2 -> 2^-2 = 0.25
    TEST_CHECK(std::fabs(computeDistanceAttenuation(2.0F, 1.0F, 100.0F, 2.0F,
                                                    AttenuationModel::Exponential) -
                         0.25F) < kEps);

    // NaN / negative / degenerate safety
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    TEST_CHECK(std::isfinite(
        computeDistanceAttenuation(nanVal, 1.0F, 10.0F, 1.0F, AttenuationModel::Linear)));
    TEST_CHECK(
        std::fabs(computeDistanceAttenuation(-5.0F, 1.0F, 10.0F, 1.0F, AttenuationModel::Linear) -
                  1.0F) < kEps);

    std::cout << "[PASS] testDistanceAttenuationModelsAndBoundaries\n";
}

void testEqualPowerPanningAndOrientation() {
    eng::audio::AudioListener listener{};
    listener.position = eng::Vec3(0.0F, 0.0F, 0.0F);
    listener.forward = eng::Vec3(0.0F, 0.0F, -1.0F);
    listener.up = eng::Vec3(0.0F, 1.0F, 0.0F);

    float pan = 0.0F;
    float left = 0.0F;
    float right = 0.0F;

    // Directly right (+X) -> pan = +1.0, left ~ 0, right ~ 1
    eng::audio::computeEqualPowerPan(listener, eng::Vec3(5.0F, 0.0F, 0.0F), pan, left, right);
    TEST_CHECK(std::fabs(pan - 1.0F) < kEps);
    TEST_CHECK(left < 1e-3F);
    TEST_CHECK(std::fabs(right - 1.0F) < kEps);

    // Directly left (-X) -> pan = -1.0, left ~ 1, right ~ 0
    eng::audio::computeEqualPowerPan(listener, eng::Vec3(-5.0F, 0.0F, 0.0F), pan, left, right);
    TEST_CHECK(std::fabs(pan + 1.0F) < kEps);
    TEST_CHECK(std::fabs(left - 1.0F) < kEps);
    TEST_CHECK(right < 1e-3F);

    // Directly ahead (-Z) or zero distance -> pan = 0.0, L == R == 0.7071 (constant power)
    eng::audio::computeEqualPowerPan(listener, eng::Vec3(0.0F, 0.0F, -5.0F), pan, left, right);
    TEST_CHECK(std::fabs(pan) < kEps);
    TEST_CHECK(std::fabs(left - right) < kEps);
    TEST_CHECK(std::fabs((left * left) + (right * right) - 1.0F) < kEps);

    eng::audio::computeEqualPowerPan(listener, listener.position, pan, left, right);
    TEST_CHECK(std::fabs(pan) < kEps);
    TEST_CHECK(std::fabs((left * left) + (right * right) - 1.0F) < kEps);

    // Rotated listener (+90 deg around Y -> forward becomes -X, right becomes -Z)
    eng::Transform t{};
    t.position = eng::Vec3(0.0F, 0.0F, 0.0F);
    t.rotation = eng::Quat::fromAxisAngle(eng::Vec3(0.0F, 1.0F, 0.0F), 1.57079632679F);
    const auto rotated = eng::audio::AudioListener::fromTransform(t);
    eng::audio::computeEqualPowerPan(rotated, eng::Vec3(0.0F, 0.0F, -5.0F), pan, left, right);
    TEST_CHECK(std::fabs(pan - 1.0F) < 1e-3F);

    std::cout << "[PASS] testEqualPowerPanningAndOrientation\n";
}

void testDopplerShiftRadialAndClamping() {
    const eng::Vec3 lPos(0.0F, 0.0F, 0.0F);
    const eng::Vec3 sPos(10.0F, 0.0F, 0.0F);
    const float c = 343.0F;

    // Stationary -> 1.0
    TEST_CHECK(std::fabs(eng::audio::computeDopplerPitch(lPos, {}, sPos, {}, c, 1.0F) - 1.0F) <
               kEps);

    // Source approaching listener (-X velocity) -> pitch > 1.0
    const float approaching =
        eng::audio::computeDopplerPitch(lPos, {}, sPos, eng::Vec3(-50.0F, 0.0F, 0.0F), c, 1.0F);
    TEST_CHECK(approaching > 1.1F);

    // Source receding (+X velocity) -> pitch < 1.0
    const float receding =
        eng::audio::computeDopplerPitch(lPos, {}, sPos, eng::Vec3(50.0F, 0.0F, 0.0F), c, 1.0F);
    TEST_CHECK(receding < 0.9F);

    // Purely perpendicular velocity (+Y) -> radial velocity is 0 -> pitch == 1.0
    const float perpendicular =
        eng::audio::computeDopplerPitch(lPos, {}, sPos, eng::Vec3(0.0F, 100.0F, 0.0F), c, 1.0F);
    TEST_CHECK(std::fabs(perpendicular - 1.0F) < kEps);

    // Zero distance -> 1.0 (no division by zero)
    TEST_CHECK(
        std::fabs(eng::audio::computeDopplerPitch(lPos, {}, lPos, eng::Vec3(50.0F, 0, 0), c, 1.0F) -
                  1.0F) < kEps);

    // Extreme supersonic velocity -> clamped safely in [0.25F, 4.0F]
    const float extreme =
        eng::audio::computeDopplerPitch(lPos, {}, sPos, eng::Vec3(-10000.0F, 0.0F, 0.0F), c, 1.0F);
    TEST_CHECK(extreme >= 0.25F && extreme <= 4.0F);

    std::cout << "[PASS] testDopplerShiftRadialAndClamping\n";
}

void testSpatialEvaluationAndMixerIntegration() {
    eng::audio::AudioSystem audio;
    eng::audio::AudioConfig cfg{};
    cfg.backendType = eng::audio::AudioBackendType::Null;
    cfg.channels = 2U;
    cfg.sampleRateHz = 48000U;
    cfg.maxVoices = 8U;
    TEST_CHECK(audio.initialize(cfg).hasValue());

    std::array<float, 4> mono{1.0F, 1.0F, 1.0F, 1.0F};
    auto clip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = mono,
    });
    TEST_CHECK(clip.hasValue());

    eng::Transform listenerXf{};
    listenerXf.position = eng::Vec3(0.0F, 0.0F, 0.0F);
    audio.setListener(eng::audio::AudioListener::fromTransform(listenerXf));

    // Place spatial source directly to the right at reference distance (1.0m)
    eng::audio::AudioSource src(&audio);
    src.setClip(clip.value());
    src.setSpatialConfig({
        .spatialized = true,
        .position = eng::Vec3(1.0F, 0.0F, 0.0F),
        .referenceDistanceMeters = 1.0F,
        .maxDistanceMeters = 20.0F,
        .rolloffFactor = 1.0F,
        .attenuationModel = eng::audio::AttenuationModel::Linear,
        .dopplerEnabled = false,
    });
    TEST_CHECK(src.play().hasValue());

    std::array<float, 8> outStereo{};
    audio.renderMixForTesting(outStereo.data(), 4U, 2U);
    // Left channel ~ 0, Right channel ~ 1.0
    TEST_CHECK(outStereo[0] < 1e-3F);
    TEST_CHECK(std::fabs(outStereo[1] - 1.0F) < kEps);

    // Disabled spatialization -> equal L == R == 1.0
    src.stop();
    src.setSpatialized(false);
    TEST_CHECK(src.play().hasValue());
    audio.renderMixForTesting(outStereo.data(), 4U, 2U);
    TEST_CHECK(std::fabs(outStereo[0] - 1.0F) < kEps);
    TEST_CHECK(std::fabs(outStereo[1] - 1.0F) < kEps);

    // Transform snapshot syncFromTransform
    eng::Transform movedXf{};
    movedXf.position = eng::Vec3(-1.0F, 0.0F, 0.0F);
    src.setSpatialized(true);
    src.syncFromTransform(movedXf, eng::Vec3(0.0F, 0.0F, 0.0F));
    TEST_CHECK(std::fabs(src.getSpatialConfig().position.x + 1.0F) < kEps);

    audio.shutdown();
    std::cout << "[PASS] testSpatialEvaluationAndMixerIntegration\n";
}

} // namespace

int main() {
    testDistanceAttenuationModelsAndBoundaries();
    testEqualPowerPanningAndOrientation();
    testDopplerShiftRadialAndClamping();
    testSpatialEvaluationAndMixerIntegration();
    std::cout << "All Milestone 13C spatial audio tests passed.\n";
    return 0;
}
