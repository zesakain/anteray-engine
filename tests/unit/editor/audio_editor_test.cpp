/// @file audio_editor_test.cpp
/// @brief Tests for Milestone 13G: Audio Asset Browser/Inspector, Preview, Mixer, and Diagnostics.

#include "audio/audio_system.h"
#include "audio/audio_types.h"
#include "editor/audio_editor_service.h"
#include "editor/editor_engine.h"
#include "editor/workspace_manager.h"
#include "rhi/rhi_device.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

using namespace eng;

[[nodiscard]] bool writeWav(const std::filesystem::path& path, uint32_t sampleRate,
                            uint16_t channels, uint32_t frames) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        return false;
    }
    const uint16_t bits = 16U;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * (bits / 8U));
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t dataBytes = frames * blockAlign;
    const uint32_t riffSize = 36U + dataBytes;
    auto w16 = [&out](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto w32 = [&out](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    out.write("RIFF", 4);
    w32(riffSize);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    w32(16U);
    w16(1U);
    w16(channels);
    w32(sampleRate);
    w32(byteRate);
    w16(blockAlign);
    w16(bits);
    out.write("data", 4);
    w32(dataBytes);
    for (uint32_t i = 0; i < frames * channels; ++i) {
        const int16_t s = 4000;
        out.write(reinterpret_cast<const char*>(&s), 2);
    }
    return out.good();
}

int testAssetDiscoveryAndInvalidDiagnostics() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "anteray_13g_assets";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "sfx", ec);

    const auto goodWav = dir / "sfx" / "tone.wav";
    const auto badWav = dir / "sfx" / "corrupt.wav";
    const auto oggFile = dir / "sfx" / "unsupported.ogg";
    TEST_CHECK(writeWav(goodWav, 44100U, 2U, 4410U));
    {
        std::ofstream bad(badWav, std::ios::binary);
        bad << "NOT_A_RIFF_WAV";
    }
    {
        std::ofstream ogg(oggFile, std::ios::binary);
        ogg << "OggS";
    }

    const auto assets = editor::AudioEditorService::discoverAudioAssets(dir);
    TEST_CHECK(assets.size() == 3U);

    bool sawGood = false;
    bool sawBad = false;
    bool sawOgg = false;
    for (const auto& a : assets) {
        if (a.relativePath == "sfx/tone.wav") {
            sawGood = true;
            TEST_CHECK(a.supportedFormat && a.valid);
            TEST_CHECK(a.sampleRateHz == 44100U);
            TEST_CHECK(a.channels == 2U);
            TEST_CHECK(a.frameCount == 4410U);
            TEST_CHECK(a.durationSeconds > 0.09F && a.durationSeconds < 0.11F);
        } else if (a.relativePath == "sfx/corrupt.wav") {
            sawBad = true;
            TEST_CHECK(a.supportedFormat && !a.valid);
        } else if (a.relativePath == "sfx/unsupported.ogg") {
            sawOgg = true;
            TEST_CHECK(!a.supportedFormat && !a.valid);
        }
    }
    TEST_CHECK(sawGood && sawBad && sawOgg);

    std::filesystem::remove_all(dir, ec);
    return 0;
}

int testPreviewLifecycleAndShutdownCleanup() {
    const std::filesystem::path wav1 =
        std::filesystem::temp_directory_path() / "anteray_13g_prev1.wav";
    const std::filesystem::path wav2 =
        std::filesystem::temp_directory_path() / "anteray_13g_prev2.wav";
    TEST_CHECK(writeWav(wav1, 48000U, 1U, 4800U));
    TEST_CHECK(writeWav(wav2, 48000U, 1U, 4800U));

    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    editor::AudioEditorService svc;
    svc.bindAudioSystem(&audio);

    TEST_CHECK(svc.playPreview(wav1.string()).hasValue());
    TEST_CHECK(svc.getPreviewState() == audio::PlaybackState::Playing);
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    TEST_CHECK(svc.pausePreview().hasValue());
    TEST_CHECK(svc.getPreviewState() == audio::PlaybackState::Paused);

    TEST_CHECK(svc.resumePreview().hasValue());
    TEST_CHECK(svc.getPreviewState() == audio::PlaybackState::Playing);

    // Switching preview asset must stop previous voice (still 1 active voice)
    TEST_CHECK(svc.playPreview(wav2.string()).hasValue());
    std::array<float, 256> mix{};
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    // Shutdown must clean up preview voice
    svc.shutdown();
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::error_code ec;
    std::filesystem::remove(wav1, ec);
    std::filesystem::remove(wav2, ec);
    return 0;
}

int testMixerQueriesCycleValidationAndTelemetry() {
    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    auto sfxRes = audio.createBus("SFX");
    auto musicRes = audio.createBus("Music");
    TEST_CHECK(sfxRes.hasValue() && musicRes.hasValue());

    // Enumerate buses directly from authoritative AudioSystem
    std::array<audio::AudioBusHandle, audio::kMaxAudioBuses> buses{};
    const uint32_t busCount = audio.enumerateBuses(buses);
    TEST_CHECK(busCount == 3U);
    TEST_CHECK(audio.getBusName(sfxRes.value()) == "SFX");

    // Cycle validation: Music -> SFX, then SFX -> Music must fail
    TEST_CHECK(audio.setBusParent(musicRes.value(), sfxRes.value()).hasValue());
    TEST_CHECK(!audio.setBusParent(sfxRes.value(), musicRes.value()).hasValue());

    // Effect inspection
    auto fxSlotRes = audio.addBusEffect(
        sfxRes.value(), audio::AudioEffectParams{.type = audio::AudioEffectType::LowPass,
                                                 .enabled = true,
                                                 .cutoffHz = 1200.0F});
    TEST_CHECK(fxSlotRes.hasValue());
    const auto fxReadback = audio.getBusEffectParams(sfxRes.value(), fxSlotRes.value());
    TEST_CHECK(fxReadback.type == audio::AudioEffectType::LowPass);
    TEST_CHECK(fxReadback.cutoffHz == 1200.0F);

    // Diagnostics snapshot
    editor::AudioEditorService svc;
    svc.bindAudioSystem(&audio);
    const auto diag = svc.collectDiagnostics();
    TEST_CHECK(diag.initialized);
    TEST_CHECK(diag.capabilities.isHeadless);
    TEST_CHECK(!diag.backendName.empty());
    TEST_CHECK(diag.activeVoiceCount == 0U);

    svc.shutdown();
    audio.shutdown();
    return 0;
}

int testEditorEngineShutdownStopsPreview() {
    auto rhiRes = rhi::createNullDevice();
    TEST_CHECK(rhiRes.hasValue());

    audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = audio::AudioBackendType::Null}).hasValue());

    const std::filesystem::path wav =
        std::filesystem::temp_directory_path() / "anteray_13g_engine_shutdown.wav";
    TEST_CHECK(writeWav(wav, 48000U, 1U, 4800U));

    editor::EditorEngine editor;
    TEST_CHECK(editor.initialize(*rhiRes.value(), {.autoSaveLayout = false}));
    editor.bindAudioSystem(&audio);
    TEST_CHECK(editor.getWorkspaceManager().findPanel("audio") != nullptr);
    TEST_CHECK(editor.getAudioEditorService().playPreview(wav.string()).hasValue());
    TEST_CHECK(audio.getActiveVoiceCount() == 1U);

    editor.shutdown();
    std::array<float, 256> mix{};
    audio.renderMixForTesting(mix.data(), 128U, 2U);
    audio.update();
    TEST_CHECK(audio.getActiveVoiceCount() == 0U);

    audio.shutdown();
    std::error_code ec;
    std::filesystem::remove(wav, ec);
    return 0;
}

} // namespace

int main() {
    if (testAssetDiscoveryAndInvalidDiagnostics() != 0) {
        return 1;
    }
    if (testPreviewLifecycleAndShutdownCleanup() != 0) {
        return 1;
    }
    if (testMixerQueriesCycleValidationAndTelemetry() != 0) {
        return 1;
    }
    if (testEditorEngineShutdownStopsPreview() != 0) {
        return 1;
    }
    std::printf("audio_editor_test: all tests passed.\n");
    return 0;
}
