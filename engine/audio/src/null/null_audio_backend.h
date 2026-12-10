/// @file null_audio_backend.h
/// @brief Headless Null Audio Backend implementation for CI, tests, and dev environments without
/// audio hardware.

#pragma once

#include "audio/audio_backend.h"

namespace eng::audio {

/// @class NullAudioBackend
/// @brief Hardware-free AudioBackend implementation that accurately reports headless capabilities.
class NullAudioBackend final : public AudioBackend {
public:
    NullAudioBackend() noexcept = default;
    ~NullAudioBackend() noexcept override = default;

    [[nodiscard]] Result<void> initialize(const AudioConfig& config) override;
    void shutdown() noexcept override;
    [[nodiscard]] bool isInitialized() const noexcept override { return initialized_; }

    [[nodiscard]] const AudioCapabilities& getCapabilities() const noexcept override {
        return capabilities_;
    }

    [[nodiscard]] std::string_view getBackendName() const noexcept override { return "NullAudio"; }

    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept override;

    void setRenderCallback(AudioRenderCallback callback, void* userData) noexcept override;

    [[nodiscard]] Result<void> suspend() noexcept override;
    [[nodiscard]] Result<void> resume() noexcept override;

private:
    AudioCapabilities capabilities_{
        .backendName = "NullAudio",
        .nativeFormat = AudioSampleFormat::Unknown,
        .nativeSampleRateHz = 0,
        .nativeChannels = 0,
        .actualBufferFrames = 0,
        .maxConcurrentVoices = 0,
        .hasPhysicalOutput = false,
        .supportsDeviceEnumeration = false,
        .supportsHotPlug = false,
        .supportsSpatialAudio = false,
        .supportsStreaming = false,
        .isHeadless = true,
    };
    AudioRenderCallback renderCallback_{nullptr};
    void* renderUserData_{nullptr};
    bool initialized_{false};
    bool suspended_{false};
};

} // namespace eng::audio
