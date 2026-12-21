/// @file audio_mixer_test.cpp
/// @brief Deterministic AudioMixer unit and stress tests for Milestone 13D.

#include "audio/audio_bus.h"
#include "audio/audio_effect.h"
#include "audio/audio_source.h"
#include "audio/audio_system.h"
#include "core/assert.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <utility>
#include <vector>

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

[[nodiscard]] eng::audio::AudioConfig makeNullConfig(uint32_t maxVoices = 16U) {
    eng::audio::AudioConfig cfg{};
    cfg.backendType = eng::audio::AudioBackendType::Null;
    cfg.sampleRateHz = 48000U;
    cfg.channels = 2U;
    cfg.bufferFrames = 256U;
    cfg.maxVoices = maxVoices;
    return cfg;
}

void testNestedBusRoutingAndGainHierarchy() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    auto master = audio.getMasterBus();
    TEST_CHECK(audio.isBusValid(master));

    auto sfxRes = audio.createBus("SFX", master);
    TEST_CHECK(sfxRes.hasValue());
    auto weaponsRes = audio.createBus("Weapons", sfxRes.value());
    TEST_CHECK(weaponsRes.hasValue());

    // Cumulative gain: Voice(0.5) * Weapons(0.5) * SFX(0.5) * Master(0.8) = 0.1
    TEST_CHECK(audio.setBusGain(weaponsRes.value(), 0.5F).hasValue());
    TEST_CHECK(audio.setBusGain(sfxRes.value(), 0.5F).hasValue());
    audio.setMasterVolume(0.8F);

    std::array<float, 4> dc{1.0F, 1.0F, 1.0F, 1.0F};
    auto clip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = dc,
    });
    TEST_CHECK(clip.hasValue());

    eng::audio::AudioSource src(&audio);
    src.setClip(clip.value());
    src.setBus(weaponsRes.value());
    src.setVolume(0.5F);
    TEST_CHECK(src.play().hasValue());

    std::array<float, 8> out{};
    audio.renderMixForTesting(out.data(), 4U, 2U);
    for (float s : out) {
        TEST_CHECK(std::fabs(s - 0.1F) < kEps);
    }

    // Spatial gain integration on bus (no double master gain):
    // Pan right (+1, 0) * Weapons(0.5) * SFX(0.5) * Master(0.8) = (0.0, 0.2)
    src.stop();
    src.setVolume(1.0F);
    src.setSpatialConfig({
        .spatialized = true,
        .position = eng::Vec3(1.0F, 0.0F, 0.0F),
        .referenceDistanceMeters = 1.0F,
        .maxDistanceMeters = 10.0F,
        .dopplerEnabled = false,
    });
    TEST_CHECK(src.play().hasValue());
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(out[0] < 1e-3F);
    TEST_CHECK(std::fabs(out[1] - 0.2F) < kEps);

    audio.shutdown();
    std::cout << "[PASS] testNestedBusRoutingAndGainHierarchy\n";
}

void testAudioSourceMovePreservesBusAndSpatialPlayback() {
    eng::audio::AudioSystem audio;
    ENG_VERIFY(audio.initialize(makeNullConfig()).hasValue(),
               "NullAudio initialization must succeed");

    const auto bus = audio.createBus("MoveSfx");
    ENG_VERIFY(bus.hasValue(), "The regression needs a dedicated audio bus");
    const std::array<float, 4> pcm{0.5F, 0.5F, 0.5F, 0.5F};
    const auto clip = audio.createClip(
        {.sampleRateHz = 48000U, .channels = 1U, .frameCount = 4U, .floatSamples = pcm});
    ENG_VERIFY(clip.hasValue(), "The regression needs a valid constant PCM clip");

    const auto configure = [&](eng::audio::AudioSource& source) {
        source.setClip(clip.value());
        source.setBus(bus.value());
        source.setLooping(true);
        source.setSpatialConfig({
            .spatialized = true,
            .position = eng::Vec3(1.0F, 0.0F, 0.0F),
            .referenceDistanceMeters = 1.0F,
            .maxDistanceMeters = 10.0F,
            .dopplerEnabled = false,
        });
    };
    const auto checkPlayback = [&](eng::audio::AudioSource& source) {
        ENG_VERIFY(audio.setBusMuted(bus.value(), true).hasValue(),
                   "The source bus must be muted before playback");
        ENG_VERIFY(source.play().hasValue(), "The moved source must be playable");

        std::array<float, 8> out{};
        audio.renderMixForTesting(out.data(), 4U, 2U);
        for (float sample : out) {
            ENG_VERIFY(std::fabs(sample) < kEps,
                       "The moved source must remain routed to the muted bus");
        }

        ENG_VERIFY(audio.setBusMuted(bus.value(), false).hasValue(),
                   "The source bus must be unmuted before checking pan");
        audio.renderMixForTesting(out.data(), 4U, 2U);
        ENG_VERIFY(std::fabs(out[0]) < kEps,
                   "The moved source must stay silent in the left channel");
        ENG_VERIFY(std::fabs(out[1] - 0.5F) < kEps,
                   "The moved source must retain its right-channel pan");

        source.stop();
        audio.renderMixForTesting(out.data(), 4U, 2U);
        audio.update();
    };

    eng::audio::AudioSource original(&audio);
    configure(original);
    eng::audio::AudioSource moved(std::move(original));
    checkPlayback(moved);

    eng::audio::AudioSource incoming(&audio);
    configure(incoming);
    eng::audio::AudioSource assigned(&audio);
    assigned.setBus(audio.getMasterBus());
    assigned = std::move(incoming);
    checkPlayback(assigned);

    std::cout << "[PASS] testAudioSourceMovePreservesBusAndSpatialPlayback\n";
}

void testMuteSoloCycleAndBusRemoval() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    auto master = audio.getMasterBus();
    auto busA = audio.createBus("BusA", master);
    auto busB = audio.createBus("BusB", master);
    auto childA = audio.createBus("ChildA", busA.value());
    TEST_CHECK(busA.hasValue() && busB.hasValue() && childA.hasValue());

    // Cycle prevention: busA -> childA must fail
    auto cycleRes = audio.setBusParent(busA.value(), childA.value());
    TEST_CHECK(!cycleRes.hasValue());
    TEST_CHECK(cycleRes.error().code == eng::ErrorCode::InvalidArgument);

    // Master cannot be destroyed
    auto destroyMaster = audio.destroyBus(master);
    TEST_CHECK(!destroyMaster.hasValue());
    TEST_CHECK(destroyMaster.error().code == eng::ErrorCode::InvalidArgument);

    std::array<float, 4> dc{0.25F, 0.25F, 0.25F, 0.25F};
    auto clip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = dc,
    });
    TEST_CHECK(clip.hasValue());

    eng::audio::AudioSource srcA(&audio);
    eng::audio::AudioSource srcB(&audio);
    srcA.setClip(clip.value());
    srcB.setClip(clip.value());
    srcA.setLooping(true);
    srcB.setLooping(true);
    srcA.setBus(childA.value());
    srcB.setBus(busB.value());
    TEST_CHECK(srcA.play().hasValue());
    TEST_CHECK(srcB.play().hasValue());

    std::array<float, 8> out{};
    // Both playing: 0.25 + 0.25 = 0.50
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(std::fabs(out[0] - 0.50F) < kEps);

    // Solo childA -> busB is silenced, busA path stays audible -> 0.25
    TEST_CHECK(audio.setBusSolo(childA.value(), true).hasValue());
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(std::fabs(out[0] - 0.25F) < kEps);

    // Mute childA -> 0.0
    TEST_CHECK(audio.setBusMuted(childA.value(), true).hasValue());
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(std::fabs(out[0]) < kEps);

    // Unmute & unsolo -> back to 0.50
    TEST_CHECK(audio.setBusMuted(childA.value(), false).hasValue());
    TEST_CHECK(audio.setBusSolo(childA.value(), false).hasValue());
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(std::fabs(out[0] - 0.50F) < kEps);

    // Destroy busA -> childA reroutes to Master safely, handle busA becomes stale
    TEST_CHECK(audio.destroyBus(busA.value()).hasValue());
    TEST_CHECK(!audio.isBusValid(busA.value()));
    TEST_CHECK(audio.isBusValid(childA.value()));
    audio.renderMixForTesting(out.data(), 4U, 2U);
    TEST_CHECK(std::fabs(out[0] - 0.50F) < kEps);

    audio.shutdown();
    std::cout << "[PASS] testMuteSoloCycleAndBusRemoval\n";
}

void testLowPassHighPassAndEffectSlots() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    auto busRes = audio.createBus("FX");
    TEST_CHECK(busRes.hasValue());
    const auto bus = busRes.value();

    // Verify effect slot limit (kMaxEffectsPerBus = 4)
    for (uint32_t s = 0; s < eng::audio::kMaxEffectsPerBus; ++s) {
        auto addRes = audio.addBusEffect(
            bus, {.type = eng::audio::AudioEffectType::Gain, .enabled = true, .gain = 1.0F});
        TEST_CHECK(addRes.hasValue());
    }
    auto overflowRes = audio.addBusEffect(bus, {.type = eng::audio::AudioEffectType::Gain});
    TEST_CHECK(!overflowRes.hasValue());
    TEST_CHECK(overflowRes.error().code == eng::ErrorCode::OutOfMemory);

    // Remove all and test LowPass on DC vs Nyquist alternating signal
    for (uint32_t s = 0; s < eng::audio::kMaxEffectsPerBus; ++s) {
        TEST_CHECK(audio.removeBusEffect(bus, s).hasValue());
    }

    auto lpSlot = audio.addBusEffect(
        bus, {.type = eng::audio::AudioEffectType::LowPass, .enabled = true, .cutoffHz = 500.0F});
    TEST_CHECK(lpSlot.hasValue());

    std::vector<float> dcSig(64U, 1.0F);
    std::vector<float> nyqSig(64U, 0.0F);
    for (size_t i = 0; i < nyqSig.size(); ++i) {
        nyqSig[i] = ((i % 2U) == 0U) ? 1.0F : -1.0F;
    }

    auto dcClip = audio.createClip(
        {.sampleRateHz = 48000U, .channels = 1U, .frameCount = 64U, .floatSamples = dcSig});
    auto nyqClip = audio.createClip(
        {.sampleRateHz = 48000U, .channels = 1U, .frameCount = 64U, .floatSamples = nyqSig});
    TEST_CHECK(dcClip.hasValue() && nyqClip.hasValue());

    // Measure LowPass on DC (steady-state approaches 1.0)
    auto vDc = audio.playClip(dcClip.value(), 1.0F, 1.0F, false, bus);
    TEST_CHECK(vDc.hasValue());
    std::vector<float> out(128U, 0.0F);
    audio.renderMixForTesting(out.data(), 64U, 2U);
    const float dcEnd = out[126];
    TEST_CHECK(dcEnd > 0.90F);
    audio.update();

    // Measure LowPass on Nyquist (heavily attenuated < 0.2)
    auto vNyq = audio.playClip(nyqClip.value(), 1.0F, 1.0F, false, bus);
    TEST_CHECK(vNyq.hasValue());
    audio.renderMixForTesting(out.data(), 64U, 2U);
    const float nyqPeak = std::fabs(out[126]);
    TEST_CHECK(nyqPeak < 0.20F);
    audio.update();

    // Switch slot to HighPass: DC should decay toward 0, Nyquist should stay strong
    TEST_CHECK(audio
                   .setBusEffectParams(bus, lpSlot.value(),
                                       {.type = eng::audio::AudioEffectType::HighPass,
                                        .enabled = true,
                                        .cutoffHz = 2000.0F})
                   .hasValue());

    auto vDcHp = audio.playClip(dcClip.value(), 1.0F, 1.0F, false, bus);
    TEST_CHECK(vDcHp.hasValue());
    audio.renderMixForTesting(out.data(), 64U, 2U);
    TEST_CHECK(std::fabs(out[126]) < 0.10F);
    audio.update();

    auto vNyqHp = audio.playClip(nyqClip.value(), 1.0F, 1.0F, false, bus);
    TEST_CHECK(vNyqHp.hasValue());
    audio.renderMixForTesting(out.data(), 64U, 2U);
    TEST_CHECK(std::fabs(out[126]) > 0.60F);

    audio.shutdown();
    std::cout << "[PASS] testLowPassHighPassAndEffectSlots\n";
}

void testMixerLongDurationStabilityAndClipping() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(16U)).hasValue());

    auto bus = audio.createBus("StressBus");
    TEST_CHECK(bus.hasValue());
    TEST_CHECK(audio
                   .addBusEffect(
                       bus.value(),
                       {.type = eng::audio::AudioEffectType::Gain, .enabled = true, .gain = 2.0F})
                   .hasValue());

    std::array<float, 64> wave{};
    for (size_t i = 0; i < wave.size(); ++i) {
        wave[i] = 0.8F;
    }
    auto clip = audio.createClip(
        {.sampleRateHz = 48000U, .channels = 1U, .frameCount = 64U, .floatSamples = wave});
    TEST_CHECK(clip.hasValue());

    for (int i = 0; i < 6; ++i) {
        TEST_CHECK(audio.playClip(clip.value(), 1.0F, 1.0F, true, bus.value()).hasValue());
    }

    std::array<float, 1024> out{};
    for (int block = 0; block < 200; ++block) {
        audio.renderMixForTesting(out.data(), 512U, 2U);
        for (float s : out) {
            TEST_CHECK(std::isfinite(s));
            TEST_CHECK(s >= -1.0F && s <= 1.0F);
        }
    }

    audio.shutdown();
    std::cout << "[PASS] testMixerLongDurationStabilityAndClipping\n";
}

} // namespace

int main() {
    testNestedBusRoutingAndGainHierarchy();
    testAudioSourceMovePreservesBusAndSpatialPlayback();
    testMuteSoloCycleAndBusRemoval();
    testLowPassHighPassAndEffectSlots();
    testMixerLongDurationStabilityAndClipping();
    std::cout << "All Milestone 13D AudioMixer tests passed.\n";
    return 0;
}
