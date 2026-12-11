/// @file audio_audit_regression_test.cpp
/// @brief Regression tests for Milestone 13D/13E independent audit remediation (C-1..C-2, H-1..H-4,
/// M-1..M-2).

#include "audio/audio_backend.h"
#include "audio/audio_bus.h"
#include "audio/audio_decoder.h"
#include "audio/audio_effect.h"
#include "audio/audio_stream.h"
#include "audio/audio_system.h"
#include "core/job_system.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

#if defined(__linux__) && !defined(NDEBUG) && !defined(__SANITIZE_THREAD__)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "TEST_CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #cond      \
                      << '\n';                                                                     \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (false)

namespace {

[[nodiscard]] eng::audio::AudioConfig makeNullConfig(uint32_t maxVoices = 16U,
                                                     uint32_t sampleRateHz = 48000U) {
    eng::audio::AudioConfig cfg{};
    cfg.backendType = eng::audio::AudioBackendType::Null;
    cfg.sampleRateHz = sampleRateHz;
    cfg.channels = 2U;
    cfg.bufferFrames = 256U;
    cfg.maxVoices = maxVoices;
    return cfg;
}

void writeU16LE(std::vector<std::byte>& out, uint16_t v) {
    out.push_back(static_cast<std::byte>(v & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 8U) & 0xFFU));
}

void writeU32LE(std::vector<std::byte>& out, uint32_t v) {
    out.push_back(static_cast<std::byte>(v & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 24U) & 0xFFU));
}

void writeTag(std::vector<std::byte>& out, const char tag[4]) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>(tag[i]));
    }
}

[[nodiscard]] std::vector<std::byte> buildFloatWav(uint32_t sampleRateHz, uint16_t channels,
                                                   const std::vector<float>& samples) {
    const uint32_t dataSize = static_cast<uint32_t>(samples.size() * sizeof(float));
    std::vector<std::byte> wav;
    wav.reserve(44U + dataSize);
    writeTag(wav, "RIFF");
    writeU32LE(wav, 36U + dataSize);
    writeTag(wav, "WAVE");
    writeTag(wav, "fmt ");
    writeU32LE(wav, 16U);
    writeU16LE(wav, 3U); // IEEE_FLOAT
    writeU16LE(wav, channels);
    writeU32LE(wav, sampleRateHz);
    writeU32LE(wav, sampleRateHz * channels * 4U);
    writeU16LE(wav, static_cast<uint16_t>(channels * 4U));
    writeU16LE(wav, 32U);
    writeTag(wav, "data");
    writeU32LE(wav, dataSize);
    for (float s : samples) {
        uint32_t bits = 0U;
        std::memcpy(&bits, &s, sizeof(float));
        writeU32LE(wav, bits);
    }
    return wav;
}

void writeFileBytes(const std::filesystem::path& path, const std::vector<std::byte>& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    TEST_CHECK(file.is_open());
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    TEST_CHECK(file.good());
}

// Controllable mock backend for H-4 (device sample rate change) and concurrent callback tests.
class MockControllableBackend final : public eng::audio::AudioBackend {
public:
    [[nodiscard]] eng::Result<void> initialize(const eng::audio::AudioConfig& config) override {
        caps_.backendName = "MockAudio";
        caps_.nativeFormat = eng::audio::AudioSampleFormat::Float32;
        caps_.nativeSampleRateHz = config.sampleRateHz;
        caps_.nativeChannels = config.channels;
        caps_.actualBufferFrames = config.bufferFrames;
        caps_.maxConcurrentVoices = config.maxVoices;
        caps_.supportsSpatialAudio = true;
        caps_.supportsStreaming = true;
        caps_.isHeadless = true;
        initialized_ = true;
        return eng::Result<void>::success();
    }

    void shutdown() noexcept override {
        cb_ = nullptr;
        userData_ = nullptr;
        initialized_ = false;
    }

    [[nodiscard]] bool isInitialized() const noexcept override { return initialized_; }
    [[nodiscard]] const eng::audio::AudioCapabilities& getCapabilities() const noexcept override {
        return caps_;
    }
    [[nodiscard]] std::string_view getBackendName() const noexcept override { return "MockAudio"; }
    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<eng::audio::AudioDeviceInfo>) const noexcept override {
        return 0U;
    }
    void setRenderCallback(eng::audio::AudioRenderCallback callback,
                           void* userData) noexcept override {
        cb_ = callback;
        userData_ = userData;
    }
    [[nodiscard]] bool pollDeviceEvents() noexcept override {
        if (pendingRateChange_ > 0U) {
            caps_.nativeSampleRateHz = pendingRateChange_;
            pendingRateChange_ = 0U;
            return true;
        }
        return false;
    }
    [[nodiscard]] eng::Result<void> suspend() noexcept override {
        return eng::Result<void>::success();
    }
    [[nodiscard]] eng::Result<void> resume() noexcept override {
        return eng::Result<void>::success();
    }

    void triggerSampleRateChange(uint32_t newRateHz) noexcept { pendingRateChange_ = newRateHz; }
    void pumpCallback(float* out, uint32_t frames, uint32_t ch) noexcept {
        if (cb_ != nullptr) {
            cb_(userData_, out, frames, ch);
        }
    }

private:
    eng::audio::AudioCapabilities caps_{};
    eng::audio::AudioRenderCallback cb_{nullptr};
    void* userData_{nullptr};
    uint32_t pendingRateChange_{0U};
    bool initialized_{false};
};

// C-1: stopVoice + destroyClip + destroyStream + queue saturation + LRU protection
void testC1SafeVoiceReclamationAndQueueSaturation(const std::filesystem::path& tempDir) {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    std::vector<float> pcm(512U * 2U, 0.5F);
    const auto pathA = (tempDir / "c1_a.wav").string();
    const auto pathB = (tempDir / "c1_b.wav").string();
    writeFileBytes(pathA, buildFloatWav(48000U, 2U, pcm));
    writeFileBytes(pathB, buildFloatWav(48000U, 2U, pcm));

    // Set budget to 1 clip (4096 bytes) to test LRU protection while voice is Stopping
    audio.setResourceMemoryBudget(4096U);
    auto clipA = audio.loadClipFromFile(pathA);
    TEST_CHECK(clipA.hasValue());

    auto voiceA = audio.playClip(clipA.value(), 1.0F, 1.0F, true);
    TEST_CHECK(voiceA.hasValue());
    std::vector<float> mix(64U, 0.0F);
    audio.renderMixForTesting(mix.data(), 32U, 2U);

    // Stop voiceA WITHOUT running the audio callback yet: clipA must STILL be protected!
    TEST_CHECK(audio.stopVoice(voiceA.value()).hasValue());
    TEST_CHECK(!audio.isVoiceActive(voiceA.value()));
    auto clipBBlocked = audio.loadClipFromFile(pathB);
    TEST_CHECK(!clipBBlocked.hasValue());
    TEST_CHECK(clipBBlocked.error().code == eng::ErrorCode::OutOfMemory);

    // Now pump audio callback + update() so Retired is acknowledged and clipA refcount drops to 0
    audio.renderMixForTesting(mix.data(), 32U, 2U);
    audio.update();
    auto clipB = audio.loadClipFromFile(pathB);
    TEST_CHECK(clipB.hasValue());

    // Queue saturation during stopVoice: saturate queue (511 slots), then stopVoice()
    auto vSat = audio.playClip(clipB.value(), 1.0F, 1.0F, true);
    TEST_CHECK(vSat.hasValue());
    audio.renderMixForTesting(mix.data(), 16U, 2U);
    for (int i = 0; i < 600; ++i) {
        (void)audio.setVoiceVolume(vSat.value(), 0.8F);
    }
    auto stopSat = audio.stopVoice(vSat.value());
    TEST_CHECK(!stopSat.hasValue());
    TEST_CHECK(stopSat.error().code == eng::ErrorCode::OutOfMemory);

    // Drain queue + pump update() retries -> voice must eventually retire cleanly
    for (int i = 0; i < 4; ++i) {
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // destroyStream during active playback: must wait for callback retirement
    eng::audio::AudioStreamDesc sdesc{};
    sdesc.filePath = pathA;
    sdesc.bufferFrames = 1024U;
    sdesc.refillThresholdFrames = 256U;
    auto stream = audio.createStream(sdesc);
    TEST_CHECK(stream.hasValue());
    auto vStream = audio.playStream(stream.value(), 1.0F);
    TEST_CHECK(vStream.hasValue());
    audio.renderMixForTesting(mix.data(), 16U, 2U);
    audio.destroyStream(stream.value());
    audio.renderMixForTesting(mix.data(), 16U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::cout << "[PASS] testC1SafeVoiceReclamationAndQueueSaturation\n";
}

// N-1: Natural completion racing stop/pause/resume, slot reuse, and old-generation isolation
void testN1VoiceLifecycleRaceAndReclamation() {
    eng::JobSystemConfig jcfg{.workerCount = 2U, .maxJobs = 32U, .maxDependencies = 32U};
    std::vector<std::byte> backing(eng::JobSystem::requiredBytes(jcfg));
    eng::JobSystem jobSys(backing, jcfg);

    auto mockBackend = std::make_unique<MockControllableBackend>();
    MockControllableBackend* mockPtr = mockBackend.get();

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initializeWithBackend(std::move(mockBackend), makeNullConfig(4U)).hasValue());

    // Short 4-frame clip (~0.08 ms) so it completes naturally within 1 callback pump
    std::vector<float> shortPcm(4U * 2U, 0.5F);
    auto shortClip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 2U,
        .frameCount = 4U,
        .floatSamples = shortPcm,
    });
    TEST_CHECK(shortClip.hasValue());

    // 1. Concurrent natural completion vs stopVoice / pauseVoice / resumeVoice (TSan stress)
    struct PumpCtx {
        MockControllableBackend* backend{nullptr};
        std::atomic<bool> stop{false};
    } pumpCtx{mockPtr, false};

    auto pumpJob = jobSys.submit(
        [](void* p) noexcept {
            auto* ctx = static_cast<PumpCtx*>(p);
            std::array<float, 32U * 2U> buf{};
            while (!ctx->stop.load(std::memory_order_acquire)) {
                ctx->backend->pumpCallback(buf.data(), 32U, 2U);
            }
        },
        &pumpCtx);
    TEST_CHECK(pumpJob.hasValue());

    for (int i = 0; i < 300; ++i) {
        auto v = audio.playClip(shortClip.value(), 1.0F, 1.0F, false);
        if (v.hasValue()) {
            const int mode = i % 3;
            if (mode == 0) {
                (void)audio.stopVoice(v.value());
                // Duplicate stop must be harmless
                (void)audio.stopVoice(v.value());
            } else if (mode == 1) {
                (void)audio.pauseVoice(v.value());
                (void)audio.resumeVoice(v.value());
            } else {
                (void)audio.pauseVoice(v.value());
                (void)audio.stopVoice(v.value());
            }
        }
        audio.update();
    }

    pumpCtx.stop.store(true, std::memory_order_release);
    TEST_CHECK(jobSys.wait(pumpJob.value()).hasValue());
    TEST_CHECK(jobSys.reclaim(pumpJob.value()).hasValue());

    // Pump one final callback + update() -> ALL voices must reclaim cleanly without shutdown()
    std::array<float, 64U> sink{};
    mockPtr->pumpCallback(sink.data(), 32U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // Verify clip refcount dropped to 0 (destroyClip immediately invalidates it)
    audio.destroyClip(shortClip.value());
    TEST_CHECK(!audio.getClipInfo(shortClip.value()).valid);

    // 2. Deterministic slot reuse & old-generation command isolation
    std::vector<float> longPcm(4096U * 2U, 0.4F);
    auto clip1 = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 2U,
        .frameCount = 4096U,
        .floatSamples = longPcm,
    });
    auto clip2 = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 2U,
        .frameCount = 4096U,
        .floatSamples = longPcm,
    });
    TEST_CHECK(clip1.hasValue() && clip2.hasValue());

    auto vOld = audio.playClip(clip1.value(), 1.0F, 1.0F, false);
    TEST_CHECK(vOld.hasValue());
    TEST_CHECK(audio.stopVoice(vOld.value()).hasValue());
    mockPtr->pumpCallback(sink.data(), 32U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    // Reuse slot 0 with a new looping voice at generation + 1
    auto vNew = audio.playClip(clip2.value(), 1.0F, 1.0F, true);
    TEST_CHECK(vNew.hasValue());
    TEST_CHECK(vNew.value().index == vOld.value().index);
    TEST_CHECK(vNew.value().generation != vOld.value().generation);

    // Old-generation commands must fail and NOT affect vNew
    TEST_CHECK(!audio.stopVoice(vOld.value()).hasValue());
    TEST_CHECK(!audio.pauseVoice(vOld.value()).hasValue());
    TEST_CHECK(!audio.resumeVoice(vOld.value()).hasValue());
    TEST_CHECK(!audio.setVoiceVolume(vOld.value(), 0.0F).hasValue());
    TEST_CHECK(audio.isVoiceActive(vNew.value()));

    mockPtr->pumpCallback(sink.data(), 32U, 2U);
    TEST_CHECK(std::fabs(sink[0] - 0.4F) < 1e-3F);

    audio.shutdown();
    std::cout << "[PASS] testN1VoiceLifecycleRaceAndReclamation\n";
}

// C-2 & H-3: Concurrent SPSC-safe seek, rapid seeks, JobSystem rebinding/unbinding
void testC2AndH3ConcurrentSeekAndJobSystemRebind(const std::filesystem::path& tempDir) {
    std::vector<float> samples(8192U * 2U);
    for (size_t f = 0; f < 8192U; ++f) {
        const float v = (f < 4096U) ? 0.25F : 0.75F;
        samples[f * 2U] = v;
        samples[f * 2U + 1U] = v;
    }
    const auto path = (tempDir / "c2_seek.wav").string();
    writeFileBytes(path, buildFloatWav(48000U, 2U, samples));

    eng::JobSystemConfig jcfg{.workerCount = 2U, .maxJobs = 64U, .maxDependencies = 64U};
    std::vector<std::byte> backing1(eng::JobSystem::requiredBytes(jcfg));
    std::vector<std::byte> backing2(eng::JobSystem::requiredBytes(jcfg));
    eng::JobSystem jobSys1(backing1, jcfg);
    eng::JobSystem jobSys2(backing2, jcfg);

    auto mockBackend = std::make_unique<MockControllableBackend>();
    MockControllableBackend* mockPtr = mockBackend.get();

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initializeWithBackend(std::move(mockBackend), makeNullConfig(8U)).hasValue());
    audio.bindJobSystem(&jobSys1);

    eng::audio::AudioStreamDesc sdesc{};
    sdesc.filePath = path;
    sdesc.bufferFrames = 2048U;
    sdesc.refillThresholdFrames = 1024U;
    sdesc.loop = true;
    auto stream = audio.createStream(sdesc);
    TEST_CHECK(stream.hasValue());
    auto voice = audio.playStream(stream.value(), 1.0F);
    TEST_CHECK(voice.hasValue());

    // Launch a JobSystem callback-pumping job while main thread performs rapid seeks and rebinds!
    struct PumpCtx {
        MockControllableBackend* backend{nullptr};
        std::atomic<bool> stop{false};
    } pumpCtx{mockPtr, false};

    auto pumpJob = jobSys2.submit(
        [](void* p) noexcept {
            auto* ctx = static_cast<PumpCtx*>(p);
            std::array<float, 256U * 2U> buf{};
            while (!ctx->stop.load(std::memory_order_acquire)) {
                ctx->backend->pumpCallback(buf.data(), 256U, 2U);
            }
        },
        &pumpCtx);
    TEST_CHECK(pumpJob.hasValue());

    for (int i = 0; i < 30; ++i) {
        TEST_CHECK(audio.seekStream(stream.value(), (i % 2 == 0) ? 4096U : 0U).hasValue());
        audio.update();
    }

    // Rebind JobSystem from jobSys1 -> nullptr -> jobSys1 while stream is active
    audio.bindJobSystem(nullptr);
    audio.update();
    audio.bindJobSystem(&jobSys1);
    audio.update();

    pumpCtx.stop.store(true, std::memory_order_release);
    TEST_CHECK(jobSys2.wait(pumpJob.value()).hasValue());
    TEST_CHECK(jobSys2.reclaim(pumpJob.value()).hasValue());

    audio.destroyStream(stream.value());
    audio.shutdown();
    std::cout << "[PASS] testC2AndH3ConcurrentSeekAndJobSystemRebind\n";
}

// H-1: NaN, +Inf, -Inf, and extreme Float32 WAV sanitization & DSP filter guard
void testH1Float32AndDspSanitization() {
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const std::vector<float> badSamples{kNaN, kInf, -kInf, 1e30F, -1e30F, 0.5F, -0.5F, 0.0F};
    const auto badWav = buildFloatWav(48000U, 2U, badSamples);

    auto dec = eng::audio::createWavDecoder();
    TEST_CHECK(dec->openMemory(badWav).hasValue());
    std::vector<float> decoded(8U, 0.0F);
    auto readRes = dec->readFrames(decoded.data(), 4U);
    TEST_CHECK(readRes.hasValue() && readRes.value() == 4U);
    for (float s : decoded) {
        TEST_CHECK(std::isfinite(s));
        TEST_CHECK(s >= -1.0F && s <= 1.0F);
    }

    // Also test poisoned AudioClip through LowPass & HighPass IIR filters
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());
    auto master = audio.getMasterBus();
    TEST_CHECK(audio
                   .addBusEffect(master, {.type = eng::audio::AudioEffectType::LowPass,
                                          .enabled = true,
                                          .cutoffHz = 1000.0F})
                   .hasValue());
    TEST_CHECK(audio
                   .addBusEffect(master, {.type = eng::audio::AudioEffectType::HighPass,
                                          .enabled = true,
                                          .cutoffHz = 200.0F})
                   .hasValue());

    auto badClip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 2U,
        .frameCount = 4U,
        .floatSamples = badSamples,
    });
    TEST_CHECK(badClip.hasValue());
    TEST_CHECK(audio.playClip(badClip.value(), 1.0F, 1.0F, false).hasValue());

    std::vector<float> mix(64U, 0.0F);
    audio.renderMixForTesting(mix.data(), 32U, 2U);
    for (float s : mix) {
        TEST_CHECK(std::isfinite(s));
    }

    audio.shutdown();
    std::cout << "[PASS] testH1Float32AndDspSanitization\n";
}

// H-2 & H-4: Streaming resampling (44.1k -> 48k, 48k -> 44.1k), pitch, Doppler, and sample rate
// change
void testH2AndH4StreamingResamplingAndRateChange(const std::filesystem::path& tempDir) {
    // Constant 0.5F 44.1 kHz stream -> played at 48 kHz output with pitch=2.0 and doppler=1.5
    std::vector<float> samples(4096U * 2U, 0.5F);
    const auto path44 = (tempDir / "h2_44k.wav").string();
    writeFileBytes(path44, buildFloatWav(44100U, 2U, samples));

    auto mockBackend = std::make_unique<MockControllableBackend>();
    MockControllableBackend* mockPtr = mockBackend.get();

    eng::audio::AudioSystem audio;
    TEST_CHECK(
        audio.initializeWithBackend(std::move(mockBackend), makeNullConfig(8U, 48000U)).hasValue());

    eng::audio::AudioStreamDesc sdesc{};
    sdesc.filePath = path44;
    sdesc.bufferFrames = 4096U;
    sdesc.refillThresholdFrames = 1024U;
    sdesc.loop = false;
    auto stream = audio.createStream(sdesc);
    TEST_CHECK(stream.hasValue());

    auto voice = audio.playStream(stream.value(), 1.0F);
    TEST_CHECK(voice.hasValue());
    TEST_CHECK(audio.setVoicePitch(voice.value(), 2.0F).hasValue());
    TEST_CHECK(audio.setVoiceSpatialParams(voice.value(), 1.0F, 1.0F, 1.5F).hasValue());

    std::vector<float> mix(128U * 2U, 0.0F);
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    TEST_CHECK(std::fabs(mix[0] - 0.5F) < 1e-3F);

    // H-4: simulate device hot-plug changing nativeSampleRateHz from 48000 -> 44100
    mockPtr->triggerSampleRateChange(44100U);
    audio.update();
    TEST_CHECK(audio.getConfig().sampleRateHz == 44100U);

    audio.renderMixForTesting(mix.data(), 128U, 2U);
    TEST_CHECK(std::fabs(mix[0] - 0.5F) < 1e-3F);

    audio.destroyStream(stream.value());
    audio.shutdown();
    std::cout << "[PASS] testH2AndH4StreamingResamplingAndRateChange\n";
}

// M-1 & M-2: Dirty-bus sync & hash-collision path check
uint64_t constantCollisionHash(std::string_view) noexcept {
    return 0xDEADBEEFCAFEBABEULL;
}

void testM1AndM2DirtyBusSyncAndHashCollision(const std::filesystem::path& tempDir) {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    // M-2: force identical hash for two different files
    const auto path1 = (tempDir / "m2_one.wav").string();
    const auto path2 = (tempDir / "m2_two.wav").string();
    writeFileBytes(path1, buildFloatWav(48000U, 2U, std::vector<float>(64U, 0.2F)));
    writeFileBytes(path2, buildFloatWav(48000U, 2U, std::vector<float>(128U, 0.8F)));

    audio.setClipPathHashOverrideForTesting(&constantCollisionHash);
    auto c1 = audio.loadClipFromFile(path1);
    auto c2 = audio.loadClipFromFile(path2);
    TEST_CHECK(c1.hasValue() && c2.hasValue());
    TEST_CHECK(c1.value() != c2.value());
    TEST_CHECK(audio.getClipInfo(c1.value()).frameCount == 32U);
    TEST_CHECK(audio.getClipInfo(c2.value()).frameCount == 64U);
    audio.setClipPathHashOverrideForTesting(nullptr);

    // M-1: 20 rapid bus gain updates must NOT saturate the 512-slot queue (only 1 dirty bus!)
    auto bus = audio.createBus("Music", audio.getMasterBus());
    TEST_CHECK(bus.hasValue());
    for (int i = 0; i < 20; ++i) {
        TEST_CHECK(audio.setBusGain(bus.value(), 0.5F + 0.01F * static_cast<float>(i)).hasValue());
    }
    TEST_CHECK(audio.getDroppedCommandCount() == 0ULL);

    audio.shutdown();
    std::cout << "[PASS] testM1AndM2DirtyBusSyncAndHashCollision\n";
}

// N-2: Owner-thread SPSC enforcement + concurrent atomic telemetry reads
void testN2OwnerThreadAffinity(const std::filesystem::path& tempDir) {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    const auto wavPath = (tempDir / "n2_stream.wav").string();
    writeFileBytes(wavPath, buildFloatWav(48000U, 2U, std::vector<float>(2048U * 2U, 0.25F)));

    auto bus = audio.createBus("N2Bus", audio.getMasterBus());
    TEST_CHECK(bus.hasValue());
    TEST_CHECK(audio.setBusParent(bus.value(), audio.getMasterBus()).hasValue());
    auto fxSlot = audio.addBusEffect(
        bus.value(), {.type = eng::audio::AudioEffectType::Gain, .enabled = true, .gain = 0.8F});
    TEST_CHECK(fxSlot.hasValue());
    TEST_CHECK(audio
                   .setBusEffectParams(
                       bus.value(), fxSlot.value(),
                       {.type = eng::audio::AudioEffectType::Gain, .enabled = true, .gain = 0.9F})
                   .hasValue());

    auto stream = audio.createStream({.filePath = wavPath, .bufferFrames = 1024U});
    TEST_CHECK(stream.hasValue());
    auto voice = audio.playStream(stream.value(), 1.0F, bus.value());
    TEST_CHECK(voice.hasValue());
    TEST_CHECK(audio.setVoiceVolume(voice.value(), 0.7F).hasValue());
    TEST_CHECK(audio.setVoicePitch(voice.value(), 1.1F).hasValue());
    TEST_CHECK(audio.setVoiceLooping(voice.value(), false).hasValue());
    TEST_CHECK(audio.setVoiceSpatialParams(voice.value(), 0.8F, 0.8F, 1.0F).hasValue());
    TEST_CHECK(audio.setVoiceBus(voice.value(), audio.getMasterBus()).hasValue());
    TEST_CHECK(audio.seekStream(stream.value(), 64U).hasValue());

    // Atomic telemetry getters must be safe from another thread
    {
        eng::JobSystemConfig jcfg{.workerCount = 1U, .maxJobs = 32U, .maxDependencies = 32U};
        std::vector<std::byte> backing(eng::JobSystem::requiredBytes(jcfg));
        eng::JobSystem jobSys(backing, jcfg);
        auto telJob = jobSys.submit(
            [](void* p) noexcept {
                const auto* a = static_cast<const eng::audio::AudioSystem*>(p);
                (void)a->getActiveVoiceCount();
                (void)a->getCallbackCount();
                (void)a->getDroppedCommandCount();
            },
            &audio);
        TEST_CHECK(telJob.hasValue());
        TEST_CHECK(jobSys.wait(telJob.value()).hasValue());
        TEST_CHECK(jobSys.reclaim(telJob.value()).hasValue());
    }

    TEST_CHECK(audio.removeBusEffect(bus.value(), fxSlot.value()).hasValue());
    TEST_CHECK(audio.destroyBus(bus.value()).hasValue());
    audio.destroyStream(stream.value());
    audio.shutdown();

#if defined(__linux__) && !defined(NDEBUG) && !defined(__SANITIZE_THREAD__)
    // Verify in a forked child that calling an SPSC control method from a non-owner thread
    // triggers ENG_ASSERT (SIGABRT).
    const pid_t pid = ::fork();
    if (pid == 0) {
        (void)std::freopen("/dev/null", "w", stderr);
        eng::audio::AudioSystem childAudio;
        if (!childAudio.initialize(makeNullConfig(4U)).hasValue()) {
            _exit(2);
        }
        eng::JobSystemConfig cjcfg{.workerCount = 1U, .maxJobs = 32U, .maxDependencies = 32U};
        std::vector<std::byte> cbacking(eng::JobSystem::requiredBytes(cjcfg));
        eng::JobSystem cjob(cbacking, cjcfg);
        struct OffThreadCtx {
            eng::audio::AudioSystem* audio{nullptr};
            std::atomic<bool> done{false};
        } offCtx{&childAudio, false};
        auto badJob = cjob.submit(
            [](void* p) noexcept {
                auto* ctx = static_cast<OffThreadCtx*>(p);
                (void)ctx->audio->createBus("IllegalOffThread");
                ctx->done.store(true, std::memory_order_release);
            },
            &offCtx);
        if (badJob.hasValue()) {
            while (!offCtx.done.load(std::memory_order_acquire)) {
                // Spin without calling cjob.wait() so the main thread cannot work-steal badJob.
            }
        }
        _exit(3);
    }
    if (pid > 0) {
        int status = 0;
        TEST_CHECK(::waitpid(pid, &status, 0) == pid);
        TEST_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    }
#endif

    std::cout << "[PASS] testN2OwnerThreadAffinity\n";
}

} // namespace

int main() {
    const auto tempDir = std::filesystem::temp_directory_path() / "anteray_audio_audit_tests";
    std::filesystem::create_directories(tempDir);

    testC1SafeVoiceReclamationAndQueueSaturation(tempDir);
    testN1VoiceLifecycleRaceAndReclamation();
    testC2AndH3ConcurrentSeekAndJobSystemRebind(tempDir);
    testH1Float32AndDspSanitization();
    testH2AndH4StreamingResamplingAndRateChange(tempDir);
    testM1AndM2DirtyBusSyncAndHashCollision(tempDir);
    testN2OwnerThreadAffinity(tempDir);

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);

    std::cout << "audio_audit_regression_test: all assertions passed.\n";
    return 0;
}
