/// @file audio_ecs_lua_test.cpp
/// @brief Headless integration tests for Milestone 13F: ECS, Lua, Events, and Conductor audio.

#include "audio/audio_system.h"
#include "audio/audio_types.h"
#include "core/math.h"
#include "framework/audio_components.h"
#include "framework/audio_script_bindings.h"
#include "framework/conductor.h"
#include "framework/mode.h"
#include "framework/runtime_session.h"
#include "framework/scene_serializer.h"
#include "script/script_engine.h"
#include "world/components.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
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

[[nodiscard]] std::vector<float> makeToneSamples(uint32_t frames, uint32_t channels,
                                                 float value = 0.5F) {
    return std::vector<float>(static_cast<size_t>(frames) * channels, value);
}

[[nodiscard]] bool writeTestWavFile(const std::filesystem::path& path, uint32_t sampleRate,
                                    uint16_t channels, uint32_t frames) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        return false;
    }
    const uint16_t bitsPerSample = 16U;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8U));
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t dataBytes = frames * blockAlign;
    const uint32_t riffSize = 36U + dataBytes;

    auto writeU16 = [&out](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto writeU32 = [&out](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };

    out.write("RIFF", 4);
    writeU32(riffSize);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    writeU32(16U);
    writeU16(1U); // PCM
    writeU16(channels);
    writeU32(sampleRate);
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSample);
    out.write("data", 4);
    writeU32(dataBytes);

    for (uint32_t i = 0; i < frames * channels; ++i) {
        const int16_t sample = static_cast<int16_t>(8000);
        out.write(reinterpret_cast<const char*>(&sample), 2);
    }
    return out.good();
}

class TestMode final : public framework::Mode {
public:
    explicit TestMode(std::string name) : name_(std::move(name)) {}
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

int testListenerLifecycleAndPriority() {
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    world::World world;
    world::registerHierarchySystems(world);
    framework::registerAudioComponents(world);
    framework::registerAudioSystems(world, audio);
    world.setSystemGroupActive(world::SystemGroup::Continuous, true);

    // 1. No listener -> origin fallback
    world.progress(0.016F);
    TEST_CHECK(audio.getListener().position.x == 0.0F);
    TEST_CHECK(!framework::selectActiveAudioListener(world).isValid());

    // 2. Two listeners with different priorities
    auto l1 = world.createEntity("ListenerLow");
    world.setComponent(l1, world::TransformComponent{Transform(Vec3{10.0F, 0.0F, 0.0F})});
    world.setComponent(l1, framework::AudioListenerComponent{.active = true, .priority = 1});

    auto l2 = world.createEntity("ListenerHigh");
    world.setComponent(l2, world::TransformComponent{Transform(Vec3{25.0F, 0.0F, 0.0F})});
    world.setComponent(l2, framework::AudioListenerComponent{.active = true, .priority = 5});

    world.progress(0.016F);
    TEST_CHECK(framework::selectActiveAudioListener(world) == l2);
    TEST_CHECK(audio.getListener().position.x == 25.0F);

    // 3. Destroy active listener -> deterministic fallback to l1
    world.destroyEntity(l2);
    world.progress(0.016F);
    TEST_CHECK(framework::selectActiveAudioListener(world) == l1);
    TEST_CHECK(audio.getListener().position.x == 10.0F);

    // 4. Destroy remaining listener -> fallback to origin
    world.destroyEntity(l1);
    world.progress(0.016F);
    TEST_CHECK(!framework::selectActiveAudioListener(world).isValid());
    TEST_CHECK(audio.getListener().position.x == 0.0F);

    audio.shutdown();
    return 0;
}

int testEcsSourceLifecycleAndCleanup() {
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    auto samples = makeToneSamples(4800U, 1U, 0.5F);
    audio::AudioClipDesc desc{};
    desc.sampleRateHz = 48000U;
    desc.channels = 1U;
    desc.frameCount = 4800U;
    desc.floatSamples = samples;
    auto clipRes = audio.createClip(desc);
    TEST_CHECK(clipRes.hasValue());

    world::World world;
    world::registerHierarchySystems(world);
    framework::registerAudioComponents(world);
    framework::registerAudioSystems(world, audio);
    world.setSystemGroupActive(world::SystemGroup::Continuous, true);

    auto e = world.createEntity("Emitter");
    world.setComponent(e, world::TransformComponent{Transform(Vec3{0.0F, 0.0F, -2.0F})});
    framework::AudioSourceComponent src{};
    src.clipHandle = clipRes.value();
    src.loop = true;
    src.playOnStart = true;
    world.setComponent(e, src);

    world.progress(0.016F);
    const auto* activeSrc = world.getComponent<framework::AudioSourceComponent>(e);
    TEST_CHECK(activeSrc != nullptr);
    TEST_CHECK(activeSrc->activeVoice.isValid());
    TEST_CHECK(activeSrc->playbackState == audio::PlaybackState::Playing);
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    // Pause and resume via component requests
    if (auto* mutSrc = world.getMutableComponent<framework::AudioSourceComponent>(e)) {
        mutSrc->pauseRequested = true;
    }
    world.progress(0.016F);
    TEST_CHECK(world.getComponent<framework::AudioSourceComponent>(e)->playbackState ==
               audio::PlaybackState::Paused);

    if (auto* mutSrc = world.getMutableComponent<framework::AudioSourceComponent>(e)) {
        mutSrc->playRequested = true;
    }
    world.progress(0.016F);
    TEST_CHECK(world.getComponent<framework::AudioSourceComponent>(e)->playbackState ==
               audio::PlaybackState::Playing);

    // Entity destruction must stop voice and reclaim without leaks
    world.destroyEntity(e);
    std::array<float, 256> mix{};
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // Invalid clip handle must not crash or allocate a voice
    auto badEnt = world.createEntity("BadEmitter");
    framework::AudioSourceComponent badSrc{};
    badSrc.setClipPath("nonexistent/audio/file.wav");
    badSrc.playOnStart = true;
    world.setComponent(badEnt, badSrc);
    world.progress(0.016F);
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);
    TEST_CHECK(!world.getComponent<framework::AudioSourceComponent>(badEnt)->activeVoice.isValid());

    audio.shutdown();
    return 0;
}

int testSceneSerializerAudioRoundTrip() {
    world::World srcWorld;
    framework::registerAudioComponents(srcWorld);

    auto lEnt = srcWorld.createEntity("Listener");
    srcWorld.setComponent(lEnt, framework::AudioListenerComponent{.active = true, .priority = 3});

    auto sEnt = srcWorld.createEntity("Source");
    framework::AudioSourceComponent src{};
    src.setClipPath("assets/audio/test.wav");
    src.setBusName("SFX");
    src.volume = 0.75F;
    src.pitch = 1.25F;
    src.loop = true;
    src.playOnStart = true;
    src.attenuationModel = audio::AttenuationModel::Linear;
    src.maxDistanceMeters = 30.0F;
    srcWorld.setComponent(sEnt, src);

    auto serRes = framework::SceneSerializer::serializeToString(srcWorld);
    TEST_CHECK(serRes.hasValue());

    world::World dstWorld;
    framework::registerAudioComponents(dstWorld);
    auto desRes = framework::SceneSerializer::deserializeFromString(dstWorld, serRes.value(), true);
    TEST_CHECK(desRes.hasValue());

    auto dstLEnt = dstWorld.getRawWorld().lookup("Listener");
    TEST_CHECK(dstLEnt.is_valid());
    const auto* lc = dstLEnt.get<framework::AudioListenerComponent>();
    TEST_CHECK(lc != nullptr && lc->priority == 3 && lc->active);

    auto dstSEnt = dstWorld.getRawWorld().lookup("Source");
    TEST_CHECK(dstSEnt.is_valid());
    const auto* sc = dstSEnt.get<framework::AudioSourceComponent>();
    TEST_CHECK(sc != nullptr);
    TEST_CHECK(std::string_view(sc->clipPath.data()) == "assets/audio/test.wav");
    TEST_CHECK(std::string_view(sc->busName.data()) == "SFX");
    TEST_CHECK(sc->volume == 0.75F);
    TEST_CHECK(sc->pitch == 1.25F);
    TEST_CHECK(sc->loop);
    TEST_CHECK(sc->playOnStart);
    TEST_CHECK(sc->attenuationModel == audio::AttenuationModel::Linear);
    TEST_CHECK(sc->maxDistanceMeters == 30.0F);
    return 0;
}

int testLuaApiEventsAndSafety() {
    const std::filesystem::path tmpWav =
        std::filesystem::temp_directory_path() / "anteray_13f_lua_test.wav";
    TEST_CHECK(writeTestWavFile(tmpWav, 48000U, 1U, 256U));

    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());
    auto sfxBusRes = audio.createBus("SFX");
    TEST_CHECK(sfxBusRes.hasValue());

    script::ScriptEngine scripts;
    TEST_CHECK(scripts.initialize().hasValue());
    TEST_CHECK(framework::registerAudioScriptBindings(scripts, audio).hasValue());

    framework::AudioScriptBridge bridge;
    bridge.bind(&scripts, &audio);

    TEST_CHECK(scripts.setGlobal("TEST_WAV", tmpWav.string()).hasValue());
    const auto execRes = scripts.executeString(R"(
        started_count = 0
        finished_count = 0
        stopped_count = 0
        error_count = 0
        last_voice = nil

        function on_audio_started(v)
            started_count = started_count + 1
            last_voice = v
        end
        function on_audio_finished(v)
            finished_count = finished_count + 1
        end
        function on_audio_stopped(v)
            stopped_count = stopped_count + 1
        end
        function on_audio_error(v, err)
            error_count = error_count + 1
        end

        assert(audio.preload(TEST_WAV) == true)
        v1 = Audio.play(TEST_WAV, 0.8, 1.0, false, "SFX")
        assert(v1 ~= nil)
        assert(audio.get_state(v1) == "playing")
        assert(audio.pause(v1) == true)
        assert(audio.get_state(v1) == "paused")
        assert(audio.resume(v1) == true)
        assert(audio.set_volume(v1, 0.5) == true)
        assert(audio.set_pitch(v1, 1.1) == true)
        assert(audio.set_looping(v1, false) == true)
        assert(audio.set_spatial(v1, Vec3(2, 0, -1)) == true)
        assert(audio.set_listener(Vec3(0, 0, 0), Vec3(0, 0, -1), Vec3(0, 1, 0)) == true)

        -- Invalid argument safety checks (must not crash)
        local bad1, err1 = audio.play("")
        assert(bad1 == nil and err1 == "invalid_path")
        local bad2, err2 = audio.play("nonexistent_13f.wav")
        assert(bad2 == nil and err2 == "clip_load_failed")
        local ok3, err3 = audio.stop(99999999)
        assert(ok3 == false and err3 == "voice_not_active")
        local ok4, err4 = audio.set_volume(v1, -1.0)
        assert(ok4 == false and err4 == "invalid_volume")
        local ok5, err5 = audio.set_pitch(v1, 0.0)
        assert(ok5 == false and err5 == "invalid_pitch")
    )");
    TEST_CHECK(execRes.hasValue());

    // Pump audio until natural EOS finishes v1
    std::array<float, 1024> mix{};
    audio.renderMixForTesting(mix.data(), 512U, 2U);
    audio.update();
    bridge.update();

    auto startedRes = scripts.getGlobal("started_count");
    auto finishedRes = scripts.getGlobal("finished_count");
    TEST_CHECK(startedRes.hasValue() && std::get<double>(startedRes.value()) == 1.0);
    TEST_CHECK(finishedRes.hasValue() && std::get<double>(finishedRes.value()) == 1.0);

    // Pump again to verify no duplicate completion events
    audio.update();
    bridge.update();
    finishedRes = scripts.getGlobal("finished_count");
    TEST_CHECK(finishedRes.hasValue() && std::get<double>(finishedRes.value()) == 1.0);

    // Explicit stop must fire on_audio_stopped
    TEST_CHECK(scripts
                   .executeString("v2 = audio.play(TEST_WAV, 1.0, 1.0, true)\n"
                                  "assert(v2 ~= nil)\n"
                                  "assert(audio.stop(v2) == true)")
                   .hasValue());
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    bridge.update();

    auto stoppedRes = scripts.getGlobal("stopped_count");
    TEST_CHECK(stoppedRes.hasValue() && std::get<double>(stoppedRes.value()) == 1.0);

    // Standby mode must reject mutating audio calls
    scripts.setExecutionMode(script::ScriptExecutionMode::Standby);
    auto standbyRes = scripts.executeString("audio.play(TEST_WAV)");
    TEST_CHECK(!standbyRes.hasValue());
    scripts.setExecutionMode(script::ScriptExecutionMode::Active);

    // Script voice cap must prevent unbounded voice creation
    TEST_CHECK(scripts
                   .executeString(R"(
        capped = {}
        hit_limit = false
        for i = 1, 64 do
            local v, err = audio.play(TEST_WAV, 0.2, 1.0, true)
            if v == nil then
                hit_limit = (err == "script_voice_limit_reached")
                break
            end
            capped[#capped + 1] = v
        end
        assert(hit_limit == true)
        for _, v in ipairs(capped) do
            audio.stop(v)
        end
    )")
                   .hasValue());
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    bridge.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // Bounded event ring overflow must not crash and must track dropped count
    auto clipRes = audio.loadClipFromFile(tmpWav.string());
    TEST_CHECK(clipRes.hasValue());
    for (int i = 0; i < 300; ++i) {
        auto vRes = audio.playClip(clipRes.value());
        TEST_CHECK(vRes.hasValue());
        TEST_CHECK(audio.stopVoice(vRes.value()).hasValue());
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        audio.update();
    }
    TEST_CHECK(audio.getDroppedEventCount() > 0U);
    bridge.update();

    bridge.reset();
    scripts.shutdown();
    audio.shutdown();
    std::error_code ec;
    std::filesystem::remove(tmpWav, ec);
    return 0;
}

int testConductorTransitionPreservesSharedAudio() {
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    auto samples = makeToneSamples(4800U, 1U, 0.5F);
    audio::AudioClipDesc desc{};
    desc.sampleRateHz = 48000U;
    desc.channels = 1U;
    desc.frameCount = 4800U;
    desc.floatSamples = samples;
    auto clipRes = audio.createClip(desc);
    TEST_CHECK(clipRes.hasValue());

    world::World world;
    world::registerHierarchySystems(world);
    framework::registerAudioComponents(world);
    framework::registerAudioSystems(world, audio, world::SystemGroup::Continuous);

    auto e = world.createEntity("SharedMusic");
    framework::AudioSourceComponent src{};
    src.clipHandle = clipRes.value();
    src.loop = true;
    src.playOnStart = true;
    src.spatialized = false;
    world.setComponent(e, src);

    auto modeA = std::make_unique<TestMode>("ModeA");
    auto modeB = std::make_unique<TestMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    conductor.update(Duration::fromMilliseconds(16));
    const auto* initialSrc = world.getComponent<framework::AudioSourceComponent>(e);
    TEST_CHECK(initialSrc != nullptr && initialSrc->activeVoice.isValid());
    const audio::AudioVoiceHandle originalVoice = initialSrc->activeVoice;
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    // Repeatedly switch SlotA <-> SlotB; shared audio voice must remain identical and unbroken
    for (int i = 0; i < 10; ++i) {
        const auto target = (conductor.getActiveSlot() == framework::ActiveSlot::SlotA)
                                ? framework::ActiveSlot::SlotB
                                : framework::ActiveSlot::SlotA;
        TEST_CHECK(conductor.requestTransition(target, /*autoCommit=*/true).hasValue());
        for (int step = 0; step < 30 && conductor.getState() != framework::ConductorState::Active;
             ++step) {
            conductor.update(Duration::fromMilliseconds(16));
            audio.update();
        }
        TEST_CHECK(conductor.getState() == framework::ConductorState::Active);
        TEST_CHECK(conductor.getActiveSlot() == target);
        const auto* currentSrc = world.getComponent<framework::AudioSourceComponent>(e);
        TEST_CHECK(currentSrc != nullptr);
        TEST_CHECK(currentSrc->activeVoice == originalVoice);
        TEST_CHECK(audio.getActiveVoiceCount() == 1U);
    }

    conductor.shutdown();
    audio.shutdown();
    return 0;
}

int testRuntimeSessionAudioCleanup() {
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    world::World editWorld;
    framework::registerAudioComponents(editWorld);

    const std::filesystem::path tmpWav =
        std::filesystem::temp_directory_path() / "anteray_13f_session_test.wav";
    TEST_CHECK(writeTestWavFile(tmpWav, 48000U, 1U, 4800U));

    auto e = editWorld.createEntity("SessionEmitter");
    framework::AudioSourceComponent src{};
    src.setClipPath(tmpWav.string());
    src.loop = true;
    src.playOnStart = true;
    editWorld.setComponent(e, src);

    framework::RuntimeSession session;
    session.setEditWorld(&editWorld);
    session.setAudioSystem(&audio);

    TEST_CHECK(session.play().hasValue());
    session.update(Duration::fromMilliseconds(16));
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    // Stopping PIE cleans up runtime-world voices while keeping shared AudioSystem initialized
    TEST_CHECK(session.stop().hasValue());
    std::array<float, 256> mix{};
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.isInitialized());
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::error_code ec;
    std::filesystem::remove(tmpWav, ec);
    return 0;
}

} // namespace

int main() {
    if (testListenerLifecycleAndPriority() != 0) {
        return 1;
    }
    if (testEcsSourceLifecycleAndCleanup() != 0) {
        return 1;
    }
    if (testSceneSerializerAudioRoundTrip() != 0) {
        return 1;
    }
    if (testLuaApiEventsAndSafety() != 0) {
        return 1;
    }
    if (testConductorTransitionPreservesSharedAudio() != 0) {
        return 1;
    }
    if (testRuntimeSessionAudioCleanup() != 0) {
        return 1;
    }
    std::printf("audio_ecs_lua_test: all tests passed.\n");
    return 0;
}
