/// @file audio_playback_test.cpp
/// @brief Deterministic playback core regression and stress tests for Milestone 13B.

#include "audio/audio_clip.h"
#include "audio/audio_source.h"
#include "audio/audio_system.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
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

void testClipValidationAndNormalization() {
    // Reject invalid frameCount
    {
        eng::audio::AudioClipDesc bad{};
        bad.frameCount = 0U;
        TEST_CHECK(!eng::audio::AudioClip::createFromPcm(bad).hasValue());
    }
    // Reject mismatched sample span size
    {
        std::array<float, 3> samples{0.1F, 0.2F, 0.3F};
        eng::audio::AudioClipDesc bad{};
        bad.channels = 2U;
        bad.frameCount = 2U;
        bad.floatSamples = samples;
        TEST_CHECK(!eng::audio::AudioClip::createFromPcm(bad).hasValue());
    }
    // Valid Int16 normalization
    {
        std::array<int16_t, 4> pcm{16384, -16384, 32767, -32768};
        eng::audio::AudioClipDesc desc{};
        desc.format = eng::audio::AudioSampleFormat::Int16;
        desc.sampleRateHz = 48000U;
        desc.channels = 1U;
        desc.frameCount = 4U;
        desc.int16Samples = pcm;

        auto res = eng::audio::AudioClip::createFromPcm(desc);
        TEST_CHECK(res.hasValue());
        TEST_CHECK(res.value().isValid());
        TEST_CHECK(std::fabs(res.value().getSamples()[0] - 0.5F) < 1e-3F);
        TEST_CHECK(std::fabs(res.value().getSamples()[1] + 0.5F) < 1e-3F);
        TEST_CHECK(std::fabs(res.value().getDurationSeconds() - (4.0F / 48000.0F)) < 1e-6F);
    }

    std::cout << "[PASS] testClipValidationAndNormalization\n";
}

void testDeterministicMixingAndGain() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    std::array<float, 4> monoA{0.25F, 0.25F, 0.25F, 0.25F};
    std::array<float, 4> monoB{0.50F, 0.50F, 0.50F, 0.50F};

    auto clipARes = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = monoA,
    });
    auto clipBRes = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = monoB,
    });
    TEST_CHECK(clipARes.hasValue() && clipBRes.hasValue());

    // Play both simultaneously with different gains and master volume 0.5
    audio.setMasterVolume(0.5F);
    auto vA = audio.playClip(clipARes.value(), 1.0F, 1.0F, false);
    auto vB = audio.playClip(clipBRes.value(), 0.5F, 1.0F, false);
    TEST_CHECK(vA.hasValue() && vB.hasValue());
    TEST_CHECK(audio.getActiveVoiceCount() == 2U);

    // Expected per channel: (0.25 * 1.0 + 0.50 * 0.5) * 0.5 = 0.25
    std::array<float, 8> outStereo{};
    audio.renderMixForTesting(outStereo.data(), 4U, 2U);
    for (float s : outStereo) {
        TEST_CHECK(std::fabs(s - 0.25F) < kEps);
    }

    // Next render block: both one-shot voices should complete and output silence
    audio.renderMixForTesting(outStereo.data(), 4U, 2U);
    for (float s : outStereo) {
        TEST_CHECK(std::fabs(s) < kEps);
    }
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);
    TEST_CHECK(!audio.isVoiceActive(vA.value()));
    TEST_CHECK(!audio.isVoiceActive(vB.value()));

    audio.shutdown();
    std::cout << "[PASS] testDeterministicMixingAndGain\n";
}

void testLoopingPauseResumeAndClamping() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(4U)).hasValue());

    std::array<float, 2> loud{0.8F, 0.8F};
    auto clipRes = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 2U,
        .floatSamples = loud,
    });
    TEST_CHECK(clipRes.hasValue());

    auto v1 = audio.playClip(clipRes.value(), 2.0F, 1.0F, true);
    TEST_CHECK(v1.hasValue());

    // 0.8 * 2.0 = 1.6 -> must clamp to 1.0F, and loop across 6 frames
    std::array<float, 12> out{};
    audio.renderMixForTesting(out.data(), 6U, 2U);
    for (float s : out) {
        TEST_CHECK(std::fabs(s - 1.0F) < kEps);
    }
    TEST_CHECK(audio.isVoiceActive(v1.value()));

    // Pause -> must output silence
    TEST_CHECK(audio.pauseVoice(v1.value()).hasValue());
    audio.renderMixForTesting(out.data(), 4U, 2U);
    for (uint32_t i = 0; i < 8U; ++i) {
        TEST_CHECK(std::fabs(out[i]) < kEps);
    }

    // Resume -> must output audio again
    TEST_CHECK(audio.resumeVoice(v1.value()).hasValue());
    audio.renderMixForTesting(out.data(), 2U, 2U);
    for (uint32_t i = 0; i < 4U; ++i) {
        TEST_CHECK(std::fabs(out[i] - 1.0F) < kEps);
    }

    audio.shutdown();
    std::cout << "[PASS] testLoopingPauseResumeAndClamping\n";
}

void testClipLifetimeDuringActivePlayback() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(4U)).hasValue());

    std::array<float, 4> pcm{0.4F, 0.4F, 0.4F, 0.4F};
    auto clipRes = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = pcm,
    });
    TEST_CHECK(clipRes.hasValue());
    const auto clip = clipRes.value();

    auto voiceRes = audio.playClip(clip, 1.0F, 1.0F, false);
    TEST_CHECK(voiceRes.hasValue());

    // Destroy clip while voice is still playing!
    audio.destroyClip(clip);
    TEST_CHECK(!audio.getClipInfo(clip).valid);

    // Active playback must still succeed safely without use-after-free
    std::array<float, 8> out{};
    audio.renderMixForTesting(out.data(), 4U, 2U);
    for (float s : out) {
        TEST_CHECK(std::fabs(s - 0.4F) < kEps);
    }

    // Complete voice and reclaim retired clip
    audio.renderMixForTesting(out.data(), 2U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::cout << "[PASS] testClipLifetimeDuringActivePlayback\n";
}

void testAudioSourceLifecycleAndVoiceExhaustion() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(2U)).hasValue());

    std::array<float, 4> pcm{0.2F, 0.2F, 0.2F, 0.2F};
    auto clip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = pcm,
    });
    TEST_CHECK(clip.hasValue());

    {
        eng::audio::AudioSource src1(&audio);
        eng::audio::AudioSource src2(&audio);
        eng::audio::AudioSource src3(&audio);

        src1.setClip(clip.value());
        src2.setClip(clip.value());
        src3.setClip(clip.value());

        src1.setLooping(true);
        src2.setLooping(true);

        TEST_CHECK(src1.play().hasValue());
        const auto firstVoice = src1.getActiveVoice();
        // Repeated play() must not leak voices: stops previous voice and stays at 1 voice
        TEST_CHECK(src1.play().hasValue());
        TEST_CHECK(!audio.isVoiceActive(firstVoice));
        TEST_CHECK(audio.getActiveVoiceCount() == 1U);
        std::array<float, 8> sink{};
        audio.renderMixForTesting(sink.data(), 4U, 2U);

        TEST_CHECK(src2.play().hasValue());
        TEST_CHECK(audio.getActiveVoiceCount() == 2U);

        // 3rd source must fail with OutOfMemory (no silent voice stealing)
        auto res3 = src3.play();
        TEST_CHECK(!res3.hasValue());
        TEST_CHECK(res3.error().code == eng::ErrorCode::OutOfMemory);

        // Pause / Resume / Replace clip stops active voice
        TEST_CHECK(src1.pause().hasValue());
        TEST_CHECK(src1.getState() == eng::audio::PlaybackState::Paused);
        TEST_CHECK(src1.resume().hasValue());
        TEST_CHECK(src1.getState() == eng::audio::PlaybackState::Playing);
        src1.setClip(clip.value());
        TEST_CHECK(src1.getState() == eng::audio::PlaybackState::Stopped);
        TEST_CHECK(audio.getActiveVoiceCount() == 1U);
    }

    // Destructor of src2 must have stopped its voice
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::cout << "[PASS] testAudioSourceLifecycleAndVoiceExhaustion\n";
}

void testCommandQueueSaturationAndStress() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(32U)).hasValue());

    std::array<float, 4> pcm{0.1F, 0.1F, 0.1F, 0.1F};
    auto clip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 1U,
        .frameCount = 4U,
        .floatSamples = pcm,
    });
    TEST_CHECK(clip.hasValue());

    // Rapid voice create/destroy cycles (1000 iterations)
    std::array<float, 64> scratch{};
    for (int i = 0; i < 1000; ++i) {
        auto v = audio.playClip(clip.value(), 0.5F, 1.0F, false);
        TEST_CHECK(v.hasValue());
        TEST_CHECK(audio.stopVoice(v.value()).hasValue());
        if ((i % 16) == 0) {
            audio.renderMixForTesting(scratch.data(), 32U, 2U);
            audio.update();
        }
    }
    audio.renderMixForTesting(scratch.data(), 32U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // Queue saturation test: push > 512 commands without draining
    auto vLoop = audio.playClip(clip.value(), 1.0F, 1.0F, true);
    TEST_CHECK(vLoop.hasValue());
    bool hitOverflow = false;
    for (int i = 0; i < 700; ++i) {
        auto res = audio.setVoiceVolume(vLoop.value(), 0.5F);
        if (!res.hasValue()) {
            TEST_CHECK(res.error().code == eng::ErrorCode::OutOfMemory);
            hitOverflow = true;
            break;
        }
    }
    TEST_CHECK(hitOverflow);
    TEST_CHECK(audio.getDroppedCommandCount() > 0ULL);

    audio.renderMixForTesting(scratch.data(), 32U, 2U);
    TEST_CHECK(audio.getCallbackCount() > 0ULL);

    // Repeated suspend/resume
    for (int i = 0; i < 20; ++i) {
        TEST_CHECK(audio.suspend().hasValue());
        TEST_CHECK(audio.resume().hasValue());
    }

    audio.shutdown();
    std::cout << "[PASS] testCommandQueueSaturationAndStress\n";
}

} // namespace

int main() {
    testClipValidationAndNormalization();
    testDeterministicMixingAndGain();
    testLoopingPauseResumeAndClamping();
    testClipLifetimeDuringActivePlayback();
    testAudioSourceLifecycleAndVoiceExhaustion();
    testCommandQueueSaturationAndStress();
    std::cout << "All Milestone 13B audio playback core tests passed.\n";
    return 0;
}
