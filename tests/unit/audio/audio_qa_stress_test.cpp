/// @file audio_qa_stress_test.cpp
/// @brief Milestone 13H: Automated Audio QA, AudioTest project validation, stress tests, and
/// callback performance profiling.

#include "audio/audio_decoder.h"
#include "audio/audio_effect.h"
#include "audio/audio_system.h"
#include "audio/audio_types.h"
#include "core/job_system.h"
#include "framework/audio_components.h"
#include "framework/conductor.h"
#include "framework/mode.h"
#include "framework/runtime_session.h"
#include "framework/scene_serializer.h"
#include "hub/project_validator.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

using namespace eng;

[[nodiscard]] std::filesystem::path findRepoRoot() {
    std::filesystem::path cur = std::filesystem::current_path();
    for (int i = 0; i < 6; ++i) {
        std::error_code ec;
        if (std::filesystem::exists(cur / "projects" / "AudioTest" / "AudioTest.anteray-project",
                                    ec)) {
            return cur;
        }
        cur = cur.parent_path();
    }
    return {};
}

class QaMode final : public framework::Mode {
public:
    explicit QaMode(std::string name) : name_(std::move(name)) {}
    [[nodiscard]] std::string_view getName() const noexcept override { return name_; }
    [[nodiscard]] Result<void> enter(world::World&) override { return Result<void>::success(); }
    void update(world::World&, Duration) override {}
    [[nodiscard]] Result<void> exit(world::World&) override { return Result<void>::success(); }
    [[nodiscard]] Result<framework::PreparationStatus>
    prepare(const world::ReadOnlyWorld&, framework::StateContext&, const Budget&) override {
        return framework::PreparationStatus::Ready;
    }
    [[nodiscard]] Result<void> commit(world::World&) override { return Result<void>::success(); }
    void cancelPrepare() override {}
    [[nodiscard]] framework::ModeState getModeState() const noexcept override {
        return framework::ModeState::Active;
    }

private:
    std::string name_;
};

int testAudioTestProjectAndScenes() {
    const auto repoRoot = findRepoRoot();
    TEST_CHECK(!repoRoot.empty());
    const auto projectDir = repoRoot / "projects" / "AudioTest";

    // 1. Validate project through ANTERAY Hub validateProjectDirectory
    const auto valRes = hub::validateProjectDirectory(projectDir);
    TEST_CHECK(valRes.isValid());

    // 2. Verify all 7 generated WAV assets decode cleanly
    const std::array<const char*, 7> expectedAssets{
        "Assets/Audio/sfx/click_48k_mono.wav",
        "Assets/Audio/sfx/explosion_44k_mono.wav",
        "Assets/Audio/music/theme_48k_stereo.wav",
        "Assets/Audio/ambient/wind_loop_48k_mono.wav",
        "Assets/Audio/spatial/beacon_48k_mono.wav",
        "Assets/Audio/test-signals/sine_440hz_48k_mono.wav",
        "Assets/Audio/test-signals/sine_1000hz_44k_mono.wav",
    };
    for (const char* rel : expectedAssets) {
        auto decRes = audio::createDecoderForFile((projectDir / rel).string());
        TEST_CHECK(decRes.hasValue());
        const auto meta = decRes.value()->getMetadata();
        TEST_CHECK(meta.sampleRateHz >= 44100U);
        TEST_CHECK(meta.frameCount > 0U);
        decRes.value()->close();
    }

    // 3. Load and run every AudioTest scene through RuntimeSession with NullAudioBackend
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    const std::array<const char*, 6> scenes{
        "Scenes/AudioOverview.anteray",  "Scenes/SpatialAudio.anteray",
        "Scenes/MixerEffects.anteray",   "Scenes/Streaming.anteray",
        "Scenes/MultipleVoices.anteray", "Scenes/LuaAudio.anteray",
    };

    const auto prevCwd = std::filesystem::current_path();
    std::filesystem::current_path(repoRoot);

    for (const char* relScene : scenes) {
        world::World editWorld;
        framework::registerAudioComponents(editWorld);
        auto desRes = framework::SceneSerializer::deserializeFromFile(
            editWorld, (projectDir / relScene).string());
        TEST_CHECK(desRes.hasValue());

        framework::RuntimeSession session;
        session.setEditWorld(&editWorld);
        session.setAudioSystem(&audio);
        TEST_CHECK(session.play().hasValue());
        for (int f = 0; f < 5; ++f) {
            session.update(Duration::fromMilliseconds(16));
        }
        TEST_CHECK(session.stop().hasValue());

        std::array<float, 256> mix{};
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        audio.update();
        TEST_CHECK(audio.getActiveVoiceCount() == 0U);
    }

    std::filesystem::current_path(prevCwd);
    audio.shutdown();
    return 0;
}

int testStressPlayStopAndConductorAndScenes() {
    const auto repoRoot = findRepoRoot();
    TEST_CHECK(!repoRoot.empty());
    const auto wavPath =
        (repoRoot / "projects" / "AudioTest" / "Assets" / "Audio" / "sfx" / "click_48k_mono.wav")
            .string();

    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null, .maxVoices = 64U})
                   .hasValue());
    auto clipRes = audio.loadClipFromFile(wavPath);
    TEST_CHECK(clipRes.hasValue());

    std::array<float, 256> mix{};

    // 1. 2,000 play/stop cycles
    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kPlayStopIters = 2000;
    for (int i = 0; i < kPlayStopIters; ++i) {
        auto vRes = audio.playClip(clipRes.value(), 0.5F, 1.0F, false);
        TEST_CHECK(vRes.hasValue());
        TEST_CHECK(audio.stopVoice(vRes.value()).hasValue());
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        audio.update();
    }
    const auto t1 = std::chrono::steady_clock::now();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);
    TEST_CHECK(audio.getDroppedCommandCount() == 0U);
    const double playStopMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("[Stress] %d play/stop cycles: %.2f ms\n", kPlayStopIters, playStopMs);

    // 2. 500 Conductor A/B switches with active continuous audio
    world::World world;
    world::registerHierarchySystems(world);
    framework::registerAudioComponents(world);
    framework::registerAudioSystems(world, audio, world::SystemGroup::Continuous);

    auto ent = world.createEntity("StressMusic");
    framework::AudioSourceComponent src{};
    src.clipHandle = clipRes.value();
    src.loop = true;
    src.playOnStart = true;
    src.spatialized = false;
    world.setComponent(ent, src);

    framework::Conductor conductor(world, std::make_unique<QaMode>("A"),
                                   std::make_unique<QaMode>("B"));
    TEST_CHECK(conductor.initialize().hasValue());
    conductor.update(Duration::fromMilliseconds(16));
    const auto origVoice = world.getComponent<framework::AudioSourceComponent>(ent)->activeVoice;
    TEST_CHECK(origVoice.isValid());

    const auto c0 = std::chrono::steady_clock::now();
    constexpr int kConductorSwitches = 500;
    for (int i = 0; i < kConductorSwitches; ++i) {
        const auto next = (conductor.getActiveSlot() == framework::ActiveSlot::SlotA)
                              ? framework::ActiveSlot::SlotB
                              : framework::ActiveSlot::SlotA;
        TEST_CHECK(conductor.requestTransition(next, true).hasValue());
        for (int s = 0; s < 30 && conductor.getState() != framework::ConductorState::Active; ++s) {
            conductor.update(Duration::fromMilliseconds(16));
            audio.update();
        }
        TEST_CHECK(conductor.getState() == framework::ConductorState::Active);
        TEST_CHECK(world.getComponent<framework::AudioSourceComponent>(ent)->activeVoice ==
                   origVoice);
    }
    const auto c1 = std::chrono::steady_clock::now();
    const double condMs = std::chrono::duration<double, std::milli>(c1 - c0).count();
    std::printf("[Stress] %d Conductor A/B switches: %.2f ms\n", kConductorSwitches, condMs);

    conductor.shutdown();
    world.destroyEntity(ent);
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // 3. 100 scene load/unload cycles
    const auto sceneFile =
        (repoRoot / "projects" / "AudioTest" / "Scenes" / "AudioOverview.anteray").string();
    const auto prevCwd = std::filesystem::current_path();
    std::filesystem::current_path(repoRoot);
    const auto s0 = std::chrono::steady_clock::now();
    constexpr int kSceneCycles = 100;
    for (int i = 0; i < kSceneCycles; ++i) {
        world::World editWorld;
        framework::registerAudioComponents(editWorld);
        TEST_CHECK(
            framework::SceneSerializer::deserializeFromFile(editWorld, sceneFile).hasValue());
        framework::RuntimeSession session;
        session.setEditWorld(&editWorld);
        session.setAudioSystem(&audio);
        TEST_CHECK(session.play().hasValue());
        session.update(Duration::fromMilliseconds(16));
        TEST_CHECK(session.stop().hasValue());
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        audio.update();
        TEST_CHECK(audio.getActiveVoiceCount() == 0U);
    }
    const auto s1 = std::chrono::steady_clock::now();
    std::filesystem::current_path(prevCwd);
    const double sceneMs = std::chrono::duration<double, std::milli>(s1 - s0).count();
    std::printf("[Stress] %d scene load/unload cycles: %.2f ms\n", kSceneCycles, sceneMs);

    // 4. JobSystem concurrent stream decode + seek/loop stress
    JobSystemConfig jobCfg{};
    jobCfg.workerCount = 2U;
    std::vector<std::byte> jobBacking(JobSystem::requiredBytes(jobCfg));
    JobSystem jobs(jobBacking, jobCfg);
    audio.bindJobSystem(&jobs);
    const auto musicPath = (repoRoot / "projects" / "AudioTest" / "Assets" / "Audio" / "music" /
                            "theme_48k_stereo.wav")
                               .string();
    auto streamRes = audio.createStream({.filePath = musicPath, .loop = true});
    TEST_CHECK(streamRes.hasValue());
    auto svRes = audio.playStream(streamRes.value(), 0.5F);
    TEST_CHECK(svRes.hasValue());
    for (int i = 0; i < 40; ++i) {
        if (i % 10 == 5) {
            TEST_CHECK(audio.seekStream(streamRes.value(), 24000ULL).hasValue());
        }
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        audio.update();
    }
    TEST_CHECK(audio.stopVoice(svRes.value()).hasValue());
    audio.destroyStream(streamRes.value());
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    audio.bindJobSystem(nullptr);

    audio.shutdown();
    return 0;
}

int testCallbackPerformanceProfile() {
    const auto repoRoot = findRepoRoot();
    TEST_CHECK(!repoRoot.empty());
    const auto wav44k = (repoRoot / "projects" / "AudioTest" / "Assets" / "Audio" / "test-signals" /
                         "sine_1000hz_44k_mono.wav")
                            .string();

    audio::AudioSystem audio;
    TEST_CHECK(audio
                   .initialize({.backendType = audio::AudioBackendType::Null,
                                .sampleRateHz = 48000U,
                                .channels = 2U,
                                .bufferFrames = 512U,
                                .maxVoices = 64U})
                   .hasValue());
    auto clipRes = audio.loadClipFromFile(wav44k);
    TEST_CHECK(clipRes.hasValue());

    auto fxBusRes = audio.createBus("BenchBus");
    TEST_CHECK(fxBusRes.hasValue());
    TEST_CHECK(audio
                   .addBusEffect(fxBusRes.value(),
                                 audio::AudioEffectParams{.type = audio::AudioEffectType::LowPass,
                                                          .enabled = true,
                                                          .cutoffHz = 2000.0F})
                   .hasValue());

    std::array<float, 1024> mix{};
    const std::array<uint32_t, 3> voiceCounts{1U, 16U, 64U};

    for (uint32_t vc : voiceCounts) {
        std::vector<audio::AudioVoiceHandle> handles;
        handles.reserve(vc);
        for (uint32_t i = 0; i < vc; ++i) {
            auto vRes = audio.playClip(clipRes.value(), 0.2F, 1.0F + 0.01F * static_cast<float>(i),
                                       true, fxBusRes.value());
            TEST_CHECK(vRes.hasValue());
            handles.push_back(vRes.value());
        }

        // Warmup
        audio.renderMixForTesting(mix.data(), 512U, 2U);

        constexpr size_t kIters = 200U;
        std::vector<double> durationsUs;
        durationsUs.reserve(kIters);
        for (size_t it = 0; it < kIters; ++it) {
            const auto t0 = std::chrono::steady_clock::now();
            audio.renderMixForTesting(mix.data(), 512U, 2U);
            const auto t1 = std::chrono::steady_clock::now();
            durationsUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        }

        std::sort(durationsUs.begin(), durationsUs.end());
        const double p50 = durationsUs[kIters / 2U];
        const double p95 = durationsUs[(kIters * 95U) / 100U];
        const double p99 = durationsUs[(kIters * 99U) / 100U];
        std::printf("[Profile] %2u voices (512 frames @ 48kHz + resamp + LowPass): "
                    "p50=%.1f us, p95=%.1f us, p99=%.1f us (budget: 10667 us)\n",
                    vc, p50, p95, p99);
        // Must stay well below 10.67 ms period budget
        TEST_CHECK(p99 < 10667.0);

        for (auto h : handles) {
            (void)audio.stopVoice(h);
        }
        audio.renderMixForTesting(mix.data(), 512U, 2U);
        audio.update();
    }

    audio.shutdown();
    return 0;
}

} // namespace

int main() {
    if (testAudioTestProjectAndScenes() != 0) {
        return 1;
    }
    if (testStressPlayStopAndConductorAndScenes() != 0) {
        return 1;
    }
    if (testCallbackPerformanceProfile() != 0) {
        return 1;
    }
    std::printf("audio_qa_stress_test: all QA, stress, and profile checks passed.\n");
    return 0;
}
