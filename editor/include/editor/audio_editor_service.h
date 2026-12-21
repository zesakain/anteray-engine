/// @file audio_editor_service.h
/// @brief Headless-testable Editor service for audio asset inspection, preview, and diagnostics.
///
/// Purpose:
/// Decouples audio asset inspection (WAV metadata & invalid diagnostics), preview playback
/// lifecycle, and live `AudioSystem` telemetry from Dear ImGui rendering so all behaviors are
/// testable headlessly with `NullAudioBackend`.
///
/// Ownership and Lifetime:
/// Non-owning pointer to `audio::AudioSystem*` (must outlive or call `bindAudioSystem(nullptr)` /
/// `shutdown()` before destruction). Stops any active preview voice on asset switch or shutdown.
///
/// Thread-safety:
/// Main/editor thread only.

#pragma once

#include "audio/audio_resource.h"
#include "audio/audio_system.h"
#include "audio/audio_types.h"
#include "audio/audio_voice.h"
#include "core/result.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace eng::editor {

/// @struct AudioAssetInspection
/// @brief Metadata and validation status for a discovered audio file.
struct AudioAssetInspection {
    std::string filePath{};
    std::string relativePath{};
    std::string extension{};
    bool supportedFormat{false};
    bool valid{false};
    uint32_t sampleRateHz{0};
    uint32_t channels{0};
    uint64_t frameCount{0};
    float durationSeconds{0.0F};
    audio::AudioSampleFormat sampleFormat{audio::AudioSampleFormat::Unknown};
    std::string statusText{};
};

/// @struct AudioDiagnosticsSnapshot
/// @brief Live control-thread telemetry snapshot from the authoritative `AudioSystem`.
struct AudioDiagnosticsSnapshot {
    bool initialized{false};
    std::string backendName{};
    audio::AudioState state{audio::AudioState::Uninitialized};
    audio::AudioCapabilities capabilities{};
    uint32_t activeVoiceCount{0};
    uint64_t callbackCount{0};
    uint64_t droppedCommandCount{0};
    uint64_t droppedEventCount{0};
    audio::AudioCacheStats cacheStats{};
    std::vector<audio::AudioDeviceInfo> outputDevices{};
    std::vector<audio::AudioVoiceDebugInfo> activeVoices{};
};

/// @class AudioEditorService
/// @brief Coordinates Editor audio preview, WAV asset inspection, and live diagnostics.
class AudioEditorService {
public:
    AudioEditorService() noexcept = default;
    ~AudioEditorService() noexcept;

    AudioEditorService(const AudioEditorService&) = delete;
    AudioEditorService& operator=(const AudioEditorService&) = delete;
    AudioEditorService(AudioEditorService&&) noexcept = default;
    AudioEditorService& operator=(AudioEditorService&&) noexcept = default;

    void bindAudioSystem(audio::AudioSystem* audioSystem) noexcept;
    [[nodiscard]] audio::AudioSystem* getAudioSystem() const noexcept { return audioSystem_; }

    /// Reconciles active preview voice completion; call once per editor frame.
    void update() noexcept;

    /// Stops any active preview playback and clears preview state.
    void shutdown() noexcept;

    /// Inspects a single audio file using `audio::createDecoderForFile` (WAV only).
    [[nodiscard]] static AudioAssetInspection
    inspectAudioAsset(const std::filesystem::path& filePath,
                      const std::filesystem::path& projectRoot = {});

    /// Discovers audio files under `rootDir` (project-relative when `rootDir` is given).
    [[nodiscard]] static std::vector<AudioAssetInspection>
    discoverAudioAssets(const std::filesystem::path& rootDir);

    /// Starts preview playback of `filePath` (stops any existing preview voice first).
    [[nodiscard]] Result<void> playPreview(std::string_view filePath);
    [[nodiscard]] Result<void> pausePreview();
    [[nodiscard]] Result<void> resumePreview();
    void stopPreview() noexcept;
    void setPreviewVolume(float volume) noexcept;

    [[nodiscard]] audio::PlaybackState getPreviewState() const noexcept { return previewState_; }
    [[nodiscard]] std::string_view getPreviewPath() const noexcept { return previewPath_; }
    [[nodiscard]] float getPreviewVolume() const noexcept { return previewVolume_; }
    [[nodiscard]] audio::AudioVoiceHandle getPreviewVoice() const noexcept { return previewVoice_; }

    /// Collects live diagnostics from the bound `AudioSystem`.
    [[nodiscard]] AudioDiagnosticsSnapshot collectDiagnostics() const;

private:
    audio::AudioSystem* audioSystem_{nullptr};
    audio::AudioVoiceHandle previewVoice_{};
    audio::PlaybackState previewState_{audio::PlaybackState::Stopped};
    std::string previewPath_{};
    float previewVolume_{0.8F};
};

} // namespace eng::editor
