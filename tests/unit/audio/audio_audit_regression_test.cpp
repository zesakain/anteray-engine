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
    explicit MockControllableBackend(uint32_t fixedRenderRate = 0U) noexcept
        : fixedRenderRate_{fixedRenderRate} {}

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
    [[nodiscard]] uint32_t getRenderSampleRateHz() const noexcept override {
        return fixedRenderRate_ > 0U ? fixedRenderRate_ : caps_.nativeSampleRateHz;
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
    uint32_t fixedRenderRate_;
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

    // 3. Deterministic "retirement before command consumption" test:
    //    Voice naturally completes (Retired published) before update() reclaims it;
    //    subsequent pause/resume must fail and stop must preserve Retired.
    auto retClip = audio.createClip({
        .format = eng::audio::AudioSampleFormat::Float32,
        .sampleRateHz = 48000U,
        .channels = 2U,
        .frameCount = 4U,
        .floatSamples = shortPcm,
    });
    TEST_CHECK(retClip.hasValue());
    auto vRet = audio.playClip(retClip.value(), 1.0F, 1.0F, false);
    TEST_CHECK(vRet.hasValue());
    mockPtr->pumpCallback(sink.data(), 32U, 2U); // naturally completes -> Retired
    TEST_CHECK(!audio.pauseVoice(vRet.value()).hasValue());
    TEST_CHECK(!audio.resumeVoice(vRet.value()).hasValue());
    TEST_CHECK(!audio.stopVoice(vRet.value()).hasValue());
    audio.update(); // reclaims Retired -> Idle
    TEST_CHECK(!audio.isVoiceActive(vRet.value()));
    TEST_CHECK(audio.getActiveVoiceCount() == 1U); // only vNew remains active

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

// A backend with its own conversion stage keeps its callback PCM rate when the device changes.
void testRenderRateIndependentOfDeviceRate(const std::filesystem::path& tempDir) {
    constexpr uint32_t kRenderRate = 32000U;
    constexpr float kSlope = 0.001F;
    std::vector<float> pcm(256U * 2U);
    for (size_t frame = 0; frame < pcm.size() / 2U; ++frame) {
        pcm[frame * 2U] = pcm[frame * 2U + 1U] = static_cast<float>(frame) * kSlope;
    }
    const auto path = (tempDir / "render_rate_ramp.wav").string();
    writeFileBytes(path, buildFloatWav(kRenderRate, 2U, pcm));

    auto backend = std::make_unique<MockControllableBackend>(kRenderRate);
    auto* mock = backend.get();
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initializeWithBackend(std::move(backend), makeNullConfig(8U, 44100U))
                   .hasValue());
    TEST_CHECK(audio.getCapabilities().nativeSampleRateHz == 44100U);

    const auto stream = audio.createStream({.filePath = path, .bufferFrames = 1024U});
    TEST_CHECK(stream.hasValue());
    TEST_CHECK(audio.playStream(stream.value(), 1.0F).hasValue());

    std::array<float, 32U * 2U> mix{};
    const auto checkRamp = [&](uint32_t firstFrame) {
        mock->pumpCallback(mix.data(), 32U, 2U);
        for (uint32_t frame = 0; frame < 32U; ++frame) {
            const float expected = static_cast<float>(firstFrame + frame) * kSlope;
            TEST_CHECK(std::fabs(mix[frame * 2U] - expected) < 1e-5F);
        }
    };
    checkRamp(0U);
    mock->triggerSampleRateChange(48000U);
    audio.update();
    TEST_CHECK(audio.getCapabilities().nativeSampleRateHz == 48000U);
    checkRamp(32U);
    std::cout << "[PASS] testRenderRateIndependentOfDeviceRate\n";
}

// N-3 & H-4: Deterministic non-constant ramp waveform tests for streaming resampling,
// sample-rate conversion (44.1k<->48k), pitch, Doppler, loop wrap, underrun, EOS, and seek.
void testN3StreamingResamplingWaveforms(const std::filesystem::path& tempDir) {
    constexpr float kSlope = 0.0001F;
    auto makeRampSamples = [&](uint32_t frames) {
        std::vector<float> s(static_cast<size_t>(frames) * 2U);
        for (uint32_t f = 0; f < frames; ++f) {
            const float v = static_cast<float>(f) * kSlope;
            s[static_cast<size_t>(f) * 2U] = v;
            s[static_cast<size_t>(f) * 2U + 1U] = v;
        }
        return s;
    };

    const auto path44 = (tempDir / "n3_44k.wav").string();
    const auto path48 = (tempDir / "n3_48k.wav").string();
    const auto pathLoop = (tempDir / "n3_loop.wav").string();
    const auto pathEos = (tempDir / "n3_eos.wav").string();
    writeFileBytes(path44, buildFloatWav(44100U, 2U, makeRampSamples(4096U)));
    writeFileBytes(path48, buildFloatWav(48000U, 2U, makeRampSamples(4096U)));
    writeFileBytes(pathLoop, buildFloatWav(48000U, 2U, makeRampSamples(256U)));
    writeFileBytes(pathEos, buildFloatWav(48000U, 2U, makeRampSamples(64U)));

    auto mockBackend = std::make_unique<MockControllableBackend>();
    MockControllableBackend* mockPtr = mockBackend.get();

    eng::audio::AudioSystem audio;
    TEST_CHECK(
        audio.initializeWithBackend(std::move(mockBackend), makeNullConfig(8U, 48000U)).hasValue());

    // A1. 44,100 Hz source -> 48,000 Hz output (rateRatio = 44100/48000 = 0.91875)
    {
        auto s44 = audio.createStream({.filePath = path44, .bufferFrames = 4096U});
        TEST_CHECK(s44.hasValue());
        auto v44 = audio.playStream(s44.value(), 1.0F);
        TEST_CHECK(v44.hasValue());

        std::vector<float> mix(128U * 2U, 0.0F);
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        const double ratio44to48 = 44100.0 / 48000.0;
        for (uint32_t k : {0U, 10U, 50U, 100U}) {
            const float expected = static_cast<float>(k * ratio44to48) * kSlope;
            TEST_CHECK(std::fabs(mix[k * 2U] - expected) < 1e-4F);
        }

        // H-4: Hot-plug device sample-rate change 48,000 -> 44,100 changes active ratio to 1.0
        mockPtr->triggerSampleRateChange(44100U);
        audio.update();
        TEST_CHECK(audio.getConfig().sampleRateHz == 44100U);
        audio.renderMixForTesting(mix.data(), 64U, 2U);
        const float deltaPerFrame = mix[20U * 2U] - mix[19U * 2U];
        TEST_CHECK(std::fabs(deltaPerFrame - kSlope) < 1e-5F);

        audio.destroyStream(s44.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // A2. 48,000 Hz source -> 44,100 Hz output (rateRatio = 48000/44100)
    {
        auto s48 = audio.createStream({.filePath = path48, .bufferFrames = 4096U});
        TEST_CHECK(s48.hasValue());
        auto v48 = audio.playStream(s48.value(), 1.0F);
        TEST_CHECK(v48.hasValue());

        std::vector<float> mix(128U * 2U, 0.0F);
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        const double ratio48to44 = 48000.0 / 44100.0;
        for (uint32_t k : {0U, 10U, 50U, 100U}) {
            const float expected = static_cast<float>(k * ratio48to44) * kSlope;
            TEST_CHECK(std::fabs(mix[k * 2U] - expected) < 1e-4F);
        }

        audio.destroyStream(s48.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // Restore 48,000 Hz output for remaining tests
    mockPtr->triggerSampleRateChange(48000U);
    audio.update();

    // B & C. Pitch (<1.0, 1.0, >1.0) and Doppler (<1.0, 1.0, >1.0) applied exactly once
    {
        auto s48 = audio.createStream({.filePath = path48, .bufferFrames = 4096U});
        TEST_CHECK(s48.hasValue());
        auto v = audio.playStream(s48.value(), 1.0F);
        TEST_CHECK(v.hasValue());
        std::vector<float> mix(32U * 2U, 0.0F);

        // Equal rate, pitch=1.0, doppler=1.0 -> delta = 1.0 * kSlope
        audio.renderMixForTesting(mix.data(), 32U, 2U);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - kSlope) < 1e-5F);

        // Pitch = 0.5 -> delta = 0.5 * kSlope
        TEST_CHECK(audio.setVoicePitch(v.value(), 0.5F).hasValue());
        audio.renderMixForTesting(mix.data(), 32U, 2U);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - (0.5F * kSlope)) < 1e-5F);

        // Pitch = 2.0 -> delta = 2.0 * kSlope
        TEST_CHECK(audio.setVoicePitch(v.value(), 2.0F).hasValue());
        audio.renderMixForTesting(mix.data(), 32U, 2U);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - (2.0F * kSlope)) < 1e-5F);

        // Pitch = 1.0, Doppler = 1.5 -> delta = 1.5 * kSlope (applied once, not 2.25)
        TEST_CHECK(audio.setVoicePitch(v.value(), 1.0F).hasValue());
        TEST_CHECK(audio.setVoiceSpatialParams(v.value(), 1.0F, 1.0F, 1.5F).hasValue());
        audio.renderMixForTesting(mix.data(), 32U, 2U);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - (1.5F * kSlope)) < 1e-5F);

        // Doppler = 0.75 -> delta = 0.75 * kSlope
        TEST_CHECK(audio.setVoiceSpatialParams(v.value(), 1.0F, 1.0F, 0.75F).hasValue());
        audio.renderMixForTesting(mix.data(), 32U, 2U);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - (0.75F * kSlope)) < 1e-5F);

        audio.destroyStream(s48.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // D. Fractional loop boundary (256 frames, pitch = 1.3)
    {
        auto sLoop = audio.createStream({.filePath = pathLoop,
                                         .bufferFrames = 1024U,
                                         .refillThresholdFrames = 256U,
                                         .loop = true});
        TEST_CHECK(sLoop.hasValue());
        auto v = audio.playStream(sLoop.value(), 1.0F);
        TEST_CHECK(v.hasValue());
        TEST_CHECK(audio.setVoicePitch(v.value(), 1.3F).hasValue());

        std::vector<float> mix(300U * 2U, 0.0F);
        audio.update();
        audio.renderMixForTesting(mix.data(), 300U, 2U);
        for (uint32_t f = 0; f < 300U; ++f) {
            TEST_CHECK(std::isfinite(mix[f * 2U]));
            TEST_CHECK(mix[f * 2U] >= 0.0F && mix[f * 2U] <= 255.0F * kSlope + 1e-4F);
        }
        // Frame 200 * 1.3 = 260 > 256 -> must have wrapped back near 0 and resumed ascending
        TEST_CHECK(mix[200U * 2U] < 0.01F);
        TEST_CHECK(mix[220U * 2U] > mix[200U * 2U]);
        TEST_CHECK(audio.isVoiceActive(v.value()));

        audio.destroyStream(sLoop.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // E. Underrun during fractional resampling + clean recovery
    {
        auto sUnderrun = audio.createStream(
            {.filePath = path44, .bufferFrames = 1024U, .refillThresholdFrames = 256U});
        TEST_CHECK(sUnderrun.hasValue());
        auto v = audio.playStream(sUnderrun.value(), 1.0F);
        TEST_CHECK(v.hasValue());

        std::vector<float> mix(512U * 2U, 0.0F);
        // Drain initial 512-frame prefill + force underrun without calling update()
        audio.renderMixForTesting(mix.data(), 512U, 2U);
        audio.renderMixForTesting(mix.data(), 256U, 2U);
        TEST_CHECK(audio.getStreamUnderrunCount(sUnderrun.value()) > 0U);
        // After remaining ~41 prefilled frames drain (44.1k->48k ratio < 1), tail is silence
        TEST_CHECK(std::fabs(mix[200U * 2U]) < 1e-6F);

        // Refill via update() and verify ramp resumes cleanly
        audio.update();
        audio.renderMixForTesting(mix.data(), 64U, 2U);
        TEST_CHECK(mix[10U * 2U] > 0.0F);

        audio.destroyStream(sUnderrun.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // F. EOS during fractional interpolation (64 frames, pitch = 1.3)
    {
        auto sEos = audio.createStream({.filePath = pathEos, .bufferFrames = 1024U});
        TEST_CHECK(sEos.hasValue());
        auto v = audio.playStream(sEos.value(), 1.0F);
        TEST_CHECK(v.hasValue());
        TEST_CHECK(audio.setVoicePitch(v.value(), 1.3F).hasValue());

        std::vector<float> mix(128U * 2U, 0.0F);
        audio.renderMixForTesting(mix.data(), 128U, 2U);
        // Tail past EOS must be silence
        TEST_CHECK(std::fabs(mix[120U * 2U]) < 1e-6F);
        audio.update();
        TEST_CHECK(!audio.isVoiceActive(v.value()));
        TEST_CHECK(audio.getActiveVoiceCount() == 0U);

        audio.destroyStream(sEos.value());
        audio.update();
    }

    // G. Seek + resampling interaction (old interpolation history must be discarded)
    {
        auto sSeek = audio.createStream({.filePath = path48, .bufferFrames = 2048U});
        TEST_CHECK(sSeek.hasValue());
        auto v = audio.playStream(sSeek.value(), 1.0F);
        TEST_CHECK(v.hasValue());
        TEST_CHECK(audio.setVoicePitch(v.value(), 1.25F).hasValue());

        std::vector<float> mix(64U * 2U, 0.0F);
        audio.renderMixForTesting(mix.data(), 64U, 2U);
        TEST_CHECK(mix[0] < 0.01F);

        TEST_CHECK(audio.seekStream(sSeek.value(), 2048U).hasValue());
        audio.renderMixForTesting(mix.data(), 64U, 2U);
        // First sample after seek to frame 2048 must be ~0.2048F, with slope 1.25 * kSlope
        TEST_CHECK(std::fabs(mix[0] - (2048.0F * kSlope)) < 1e-4F);
        TEST_CHECK(std::fabs((mix[20U * 2U] - mix[19U * 2U]) - (1.25F * kSlope)) < 1e-5F);

        audio.destroyStream(sSeek.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    // H. Chunk-boundary continuity across kMaxMixChunkFrames (512) at 44.1 kHz -> 48 kHz
    {
        auto sChunk = audio.createStream({.filePath = path44, .bufferFrames = 4096U});
        TEST_CHECK(sChunk.hasValue());
        auto v = audio.playStream(sChunk.value(), 1.0F);
        TEST_CHECK(v.hasValue());

        std::vector<float> mix(600U * 2U, 0.0F);
        audio.renderMixForTesting(mix.data(), 600U, 2U);
        const float expectedDelta = static_cast<float>(44100.0 / 48000.0) * kSlope;
        const float boundaryDelta = mix[512U * 2U] - mix[511U * 2U];
        TEST_CHECK(std::fabs(boundaryDelta - expectedDelta) < 1e-5F);

        audio.destroyStream(sChunk.value());
        audio.renderMixForTesting(mix.data(), 16U, 2U);
        audio.update();
    }

    audio.shutdown();
    std::cout << "[PASS] testN3StreamingResamplingWaveforms\n";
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
    testRenderRateIndependentOfDeviceRate(tempDir);
    testN3StreamingResamplingWaveforms(tempDir);
    testM1AndM2DirtyBusSyncAndHashCollision(tempDir);
    testN2OwnerThreadAffinity(tempDir);

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);

    std::cout << "audio_audit_regression_test: all assertions passed.\n";
    return 0;
}
