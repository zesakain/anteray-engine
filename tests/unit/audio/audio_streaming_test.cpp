/// @file audio_streaming_test.cpp
/// @brief Deterministic AudioDecoder, Resource Cache, and Streaming tests for Milestone 13E.

#include "audio/audio_decoder.h"
#include "audio/audio_resource.h"
#include "audio/audio_stream.h"
#include "audio/audio_system.h"
#include "core/job_system.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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

constexpr float kEps = 1e-3F;

[[nodiscard]] eng::audio::AudioConfig makeNullConfig(uint32_t maxVoices = 16U) {
    eng::audio::AudioConfig cfg{};
    cfg.backendType = eng::audio::AudioBackendType::Null;
    cfg.sampleRateHz = 48000U;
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

[[nodiscard]] std::vector<std::byte> buildWavBuffer(uint16_t audioFormat, uint16_t bitsPerSample,
                                                    uint32_t sampleRateHz, uint16_t channels,
                                                    const std::vector<float>& interleavedSamples) {
    const uint32_t sampleCount = static_cast<uint32_t>(interleavedSamples.size());
    const uint16_t bytesPerSample = static_cast<uint16_t>(bitsPerSample / 8U);
    const uint32_t dataSize = sampleCount * bytesPerSample;
    const uint32_t riffSize = 36U + dataSize;

    std::vector<std::byte> wav;
    wav.reserve(44U + dataSize);

    writeTag(wav, "RIFF");
    writeU32LE(wav, riffSize);
    writeTag(wav, "WAVE");
    writeTag(wav, "fmt ");
    writeU32LE(wav, 16U);
    writeU16LE(wav, audioFormat);
    writeU16LE(wav, channels);
    writeU32LE(wav, sampleRateHz);
    writeU32LE(wav, sampleRateHz * channels * bytesPerSample);
    writeU16LE(wav, static_cast<uint16_t>(channels * bytesPerSample));
    writeU16LE(wav, bitsPerSample);
    writeTag(wav, "data");
    writeU32LE(wav, dataSize);

    for (float s : interleavedSamples) {
        if (audioFormat == 3U && bitsPerSample == 32U) {
            uint32_t bits = 0;
            std::memcpy(&bits, &s, sizeof(float));
            writeU32LE(wav, bits);
        } else if (audioFormat == 1U && bitsPerSample == 16U) {
            const float clamped = s < -1.0F ? -1.0F : (s > 1.0F ? 1.0F : s);
            const int32_t q = static_cast<int32_t>(std::lround(clamped * 32767.0F));
            writeU16LE(wav, static_cast<uint16_t>(static_cast<int16_t>(q)));
        } else if (audioFormat == 1U && bitsPerSample == 24U) {
            const float clamped = s < -1.0F ? -1.0F : (s > 1.0F ? 1.0F : s);
            const int32_t q = static_cast<int32_t>(std::lround(clamped * 8388607.0F));
            wav.push_back(static_cast<std::byte>(q & 0xFF));
            wav.push_back(static_cast<std::byte>((q >> 8) & 0xFF));
            wav.push_back(static_cast<std::byte>((q >> 16) & 0xFF));
        }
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

void testWavDecoderFormatsAndSeek() {
    const std::vector<float> expected{0.5F, -0.5F, 0.25F, -0.25F, 0.0F, 0.75F, -0.75F, 0.125F};

    // 16-bit PCM
    {
        const auto wav16 = buildWavBuffer(1U, 16U, 48000U, 2U, expected);
        auto dec = eng::audio::createWavDecoder();
        TEST_CHECK(dec->openMemory(wav16).hasValue());
        TEST_CHECK(dec->isOpen());
        const auto meta = dec->getMetadata();
        TEST_CHECK(meta.sampleRateHz == 48000U);
        TEST_CHECK(meta.channels == 2U);
        TEST_CHECK(meta.frameCount == 4U);
        TEST_CHECK(meta.seekable);

        std::vector<float> out(8U, 0.0F);
        auto readRes = dec->readFrames(out.data(), 4U);
        TEST_CHECK(readRes.hasValue() && readRes.value() == 4U);
        for (size_t i = 0; i < expected.size(); ++i) {
            TEST_CHECK(std::fabs(out[i] - expected[i]) < 1e-3F);
        }
        TEST_CHECK(dec->isEndOfStream());

        // Seek back to frame 2
        TEST_CHECK(dec->seekFrame(2U).hasValue());
        TEST_CHECK(!dec->isEndOfStream());
        std::vector<float> tail(4U, 0.0F);
        auto tailRes = dec->readFrames(tail.data(), 2U);
        TEST_CHECK(tailRes.hasValue() && tailRes.value() == 2U);
        TEST_CHECK(std::fabs(tail[0] - expected[4]) < 1e-3F);
        TEST_CHECK(std::fabs(tail[1] - expected[5]) < 1e-3F);
    }

    // 24-bit PCM
    {
        const auto wav24 = buildWavBuffer(1U, 24U, 44100U, 2U, expected);
        auto dec = eng::audio::createWavDecoder();
        TEST_CHECK(dec->openMemory(wav24).hasValue());
        std::vector<float> out(8U, 0.0F);
        auto readRes = dec->readFrames(out.data(), 4U);
        TEST_CHECK(readRes.hasValue() && readRes.value() == 4U);
        for (size_t i = 0; i < expected.size(); ++i) {
            TEST_CHECK(std::fabs(out[i] - expected[i]) < 1e-4F);
        }
    }

    // 32-bit IEEE Float
    {
        const auto wav32 = buildWavBuffer(3U, 32U, 48000U, 2U, expected);
        auto dec = eng::audio::createWavDecoder();
        TEST_CHECK(dec->openMemory(wav32).hasValue());
        std::vector<float> out(8U, 0.0F);
        auto readRes = dec->readFrames(out.data(), 4U);
        TEST_CHECK(readRes.hasValue() && readRes.value() == 4U);
        for (size_t i = 0; i < expected.size(); ++i) {
            TEST_CHECK(std::fabs(out[i] - expected[i]) < kEps);
        }
    }
}

void testDecoderErrorHandling(const std::filesystem::path& tempDir) {
    // Missing file
    {
        auto res = eng::audio::createDecoderForFile((tempDir / "does_not_exist.wav").string());
        TEST_CHECK(!res.hasValue());
    }

    // Unsupported compressed extensions (ADR-0006: no unapproved external codecs)
    {
        auto oggRes = eng::audio::createDecoderForFile((tempDir / "music.ogg").string());
        TEST_CHECK(!oggRes.hasValue());
        TEST_CHECK(oggRes.error().code == eng::ErrorCode::NotSupported);

        auto flacRes = eng::audio::createDecoderForFile((tempDir / "music.flac").string());
        TEST_CHECK(!flacRes.hasValue());
        TEST_CHECK(flacRes.error().code == eng::ErrorCode::NotSupported);
    }

    // Corrupted RIFF header
    {
        std::vector<std::byte> bad(64U, std::byte{0x41});
        auto dec = eng::audio::createWavDecoder();
        auto res = dec->openMemory(bad);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(!dec->isOpen());
    }
}

void testPreloadedCacheAndLruEviction(const std::filesystem::path& tempDir) {
    // Each WAV has 512 stereo frames -> 512 * 2 * 4 = 4096 bytes decoded Float32.
    std::vector<float> toneA(512U * 2U, 0.25F);
    std::vector<float> toneB(512U * 2U, 0.50F);
    std::vector<float> toneC(512U * 2U, 0.75F);

    const auto pathA = (tempDir / "clip_a.wav").string();
    const auto pathB = (tempDir / "clip_b.wav").string();
    const auto pathC = (tempDir / "clip_c.wav").string();
    writeFileBytes(pathA, buildWavBuffer(3U, 32U, 48000U, 2U, toneA));
    writeFileBytes(pathB, buildWavBuffer(3U, 32U, 48000U, 2U, toneB));
    writeFileBytes(pathC, buildWavBuffer(3U, 32U, 48000U, 2U, toneC));

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    // Budget fits 2 clips (8192 bytes).
    audio.setResourceMemoryBudget(8192U);

    auto clipA = audio.loadClipFromFile(pathA);
    TEST_CHECK(clipA.hasValue());
    auto clipA2 = audio.loadClipFromFile(pathA);
    TEST_CHECK(clipA2.hasValue() && clipA2.value() == clipA.value());

    auto stats = audio.getCacheStats();
    TEST_CHECK(stats.cacheHits == 1U);
    TEST_CHECK(stats.cacheMisses == 1U);
    TEST_CHECK(stats.loadedClipCount == 1U);

    // Pin clipA with an active playing voice so LRU must evict clipB instead of clipA!
    auto voiceA = audio.playClip(clipA.value(), 1.0F, 1.0F, true);
    TEST_CHECK(voiceA.hasValue());
    std::vector<float> mix(64U, 0.0F);
    audio.renderMixForTesting(mix.data(), 32U, 2U); // activate voiceA

    auto clipB = audio.loadClipFromFile(pathB);
    TEST_CHECK(clipB.hasValue());

    // Loading clipC exceeds 8192 budget; clipA is active, so clipB must be evicted.
    auto clipC = audio.loadClipFromFile(pathC);
    TEST_CHECK(clipC.hasValue());

    stats = audio.getCacheStats();
    TEST_CHECK(stats.evictionCount >= 1U);
    TEST_CHECK(audio.getClipInfo(clipA.value()).valid);
    TEST_CHECK(!audio.getClipInfo(clipB.value()).valid);
    TEST_CHECK(audio.getClipInfo(clipC.value()).valid);

    audio.unloadCachedClip(pathC);
    TEST_CHECK(!audio.getClipInfo(clipC.value()).valid);
    TEST_CHECK(audio.stopVoice(voiceA.value()).hasValue());
    audio.renderMixForTesting(mix.data(), 32U, 2U);
    audio.shutdown();
}

void testStreamingSyncUnderrunLoopAndEof(const std::filesystem::path& tempDir) {
    // 2048 stereo frames (~42.6 ms at 48 kHz)
    std::vector<float> samples(2048U * 2U, 0.4F);
    const auto streamPath = (tempDir / "stream_sync.wav").string();
    writeFileBytes(streamPath, buildWavBuffer(3U, 32U, 48000U, 2U, samples));

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    eng::audio::AudioStreamDesc desc{};
    desc.filePath = streamPath;
    desc.bufferFrames = 512U;
    desc.refillThresholdFrames = 256U;
    desc.loop = false;

    auto streamRes = audio.createStream(desc);
    TEST_CHECK(streamRes.hasValue());
    const auto stream = streamRes.value();
    TEST_CHECK(audio.getStreamState(stream) == eng::audio::AudioResourceState::Ready);

    const auto info = audio.getStreamInfo(stream);
    TEST_CHECK(info.valid);
    TEST_CHECK(info.sampleRateHz == 48000U);
    TEST_CHECK(info.channels == 2U);
    TEST_CHECK(info.totalFrames == 2048U);

    auto voiceRes = audio.playStream(stream, 0.5F);
    TEST_CHECK(voiceRes.hasValue());

    // Render 256 frames -> should produce ~0.2F (0.4 * 0.5)
    std::vector<float> mix(256U * 2U, 0.0F);
    audio.renderMixForTesting(mix.data(), 256U, 2U);
    TEST_CHECK(std::fabs(mix[0] - 0.2F) < kEps);

    // Drain past the 512-frame prefill WITHOUT calling update() to trigger a deterministic underrun
    audio.renderMixForTesting(mix.data(), 256U, 2U);
    audio.renderMixForTesting(mix.data(), 256U, 2U);
    TEST_CHECK(audio.getStreamUnderrunCount(stream) > 0U);
    // Underrun must output silence (0.0F), never garbage
    TEST_CHECK(std::fabs(mix[0]) < kEps);

    // Now pump update() and render until EOF
    for (int i = 0; i < 16; ++i) {
        audio.update();
        audio.renderMixForTesting(mix.data(), 256U, 2U);
    }
    TEST_CHECK(!audio.isVoiceActive(voiceRes.value()));

    audio.destroyStream(stream);
    audio.update();
    audio.shutdown();
}

void testStreamingWithJobSystemSeekLoopAndCancel(const std::filesystem::path& tempDir) {
    std::vector<float> samples(4096U * 2U);
    for (size_t f = 0; f < 4096U; ++f) {
        const float v = (f < 2048U) ? 0.25F : 0.75F;
        samples[f * 2U] = v;
        samples[f * 2U + 1U] = v;
    }
    const auto streamPath = (tempDir / "stream_job.wav").string();
    writeFileBytes(streamPath, buildWavBuffer(3U, 32U, 48000U, 2U, samples));

    eng::JobSystemConfig jobCfg{};
    jobCfg.workerCount = 2U;
    jobCfg.maxJobs = 64U;
    jobCfg.maxDependencies = 64U;
    std::vector<std::byte> jobBacking(eng::JobSystem::requiredBytes(jobCfg));
    eng::JobSystem jobSystem(jobBacking, jobCfg);

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());
    audio.bindJobSystem(&jobSystem);

    eng::audio::AudioStreamDesc desc{};
    desc.filePath = streamPath;
    desc.bufferFrames = 1024U;
    desc.refillThresholdFrames = 512U;
    desc.loop = true;

    auto streamRes = audio.createStream(desc);
    TEST_CHECK(streamRes.hasValue());
    const auto stream = streamRes.value();

    auto voiceRes = audio.playStream(stream, 1.0F);
    TEST_CHECK(voiceRes.hasValue());

    std::vector<float> mix(256U * 2U, 0.0F);
    audio.renderMixForTesting(mix.data(), 256U, 2U);
    TEST_CHECK(std::fabs(mix[0] - 0.25F) < kEps);

    // Seek to second half (0.75F)
    TEST_CHECK(audio.seekStream(stream, 2048U).hasValue());
    audio.renderMixForTesting(mix.data(), 256U, 2U);
    TEST_CHECK(std::fabs(mix[0] - 0.75F) < kEps);

    // Pump async refills + render beyond totalFrames to verify seamless looping
    for (int i = 0; i < 20; ++i) {
        audio.update();
        audio.renderMixForTesting(mix.data(), 256U, 2U);
    }
    TEST_CHECK(audio.isVoiceActive(voiceRes.value()));

    // Cancel/destroy mid-playback while background jobs may be active
    audio.destroyStream(stream);
    for (int i = 0; i < 4; ++i) {
        audio.update();
        audio.renderMixForTesting(mix.data(), 128U, 2U);
    }

    audio.shutdown();
}

void testLoadUnloadStress(const std::filesystem::path& tempDir) {
    std::vector<float> samples(512U * 2U, 0.1F);
    const auto path = (tempDir / "stress.wav").string();
    writeFileBytes(path, buildWavBuffer(1U, 16U, 48000U, 2U, samples));

    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize(makeNullConfig(8U)).hasValue());

    for (int i = 0; i < 100; ++i) {
        auto clipRes = audio.loadClipFromFile(path);
        TEST_CHECK(clipRes.hasValue());
        audio.unloadCachedClip(path);
        audio.update();
    }

    for (int i = 0; i < 32; ++i) {
        eng::audio::AudioStreamDesc desc{};
        desc.filePath = path;
        desc.bufferFrames = 256U;
        desc.refillThresholdFrames = 128U;
        auto streamRes = audio.createStream(desc);
        TEST_CHECK(streamRes.hasValue());
        audio.destroyStream(streamRes.value());
        audio.update();
    }

    audio.shutdown();
}

} // namespace

int main() {
    const auto tempDir = std::filesystem::temp_directory_path() / "anteray_audio_13e_tests";
    std::filesystem::create_directories(tempDir);

    testWavDecoderFormatsAndSeek();
    testDecoderErrorHandling(tempDir);
    testPreloadedCacheAndLruEviction(tempDir);
    testStreamingSyncUnderrunLoopAndEof(tempDir);
    testStreamingWithJobSystemSeekLoopAndCancel(tempDir);
    testLoadUnloadStress(tempDir);

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);

    std::cout << "audio_streaming_test: all assertions passed.\n";
    return 0;
}
