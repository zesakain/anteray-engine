/// @file sdl_audio_backend.h
/// @brief Private SDL3 Audio hardware backend implementation.

#pragma once

#include "audio/audio_backend.h"

#include <SDL3/SDL_audio.h>
#include <atomic>

namespace eng::audio {

/// @class SdlAudioBackend
/// @brief SDL3 AudioStream-based hardware backend (WASAPI on Windows, PipeWire/Pulse/ALSA on
/// Linux).
class SdlAudioBackend final : public AudioBackend {
public:
    SdlAudioBackend() noexcept = default;
    ~SdlAudioBackend() noexcept override;

    [[nodiscard]] Result<void> initialize(const AudioConfig& config) override;
    void shutdown() noexcept override;
    [[nodiscard]] bool isInitialized() const noexcept override { return initialized_; }

    [[nodiscard]] const AudioCapabilities& getCapabilities() const noexcept override {
        return capabilities_;
    }

    [[nodiscard]] uint32_t getRenderSampleRateHz() const noexcept override {
        return initialized_ ? config_.sampleRateHz : 0U;
    }

    [[nodiscard]] std::string_view getBackendName() const noexcept override { return "SDL3"; }

    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept override;

    void setRenderCallback(AudioRenderCallback callback, void* userData) noexcept override;

    [[nodiscard]] bool pollDeviceEvents() noexcept override;

    [[nodiscard]] Result<void> suspend() noexcept override;
    [[nodiscard]] Result<void> resume() noexcept override;

private:
    static void SDLCALL streamCallback(void* userdata, SDL_AudioStream* stream,
                                       int additionalAmount, int totalAmount) noexcept;

    [[nodiscard]] Result<void> openDefaultStream(const AudioConfig& config) noexcept;
    void closeStream() noexcept;

    AudioConfig config_{};
    AudioCapabilities capabilities_{
        .backendName = "SDL3",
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

    SDL_AudioStream* stream_{nullptr};
    std::atomic<AudioRenderCallback> renderCallback_{nullptr};
    std::atomic<void*> renderUserData_{nullptr};
    uint32_t activeChannels_{2};
    bool sdlAudioSubsysInit_{false};
    bool initialized_{false};
    bool suspended_{false};
};

} // namespace eng::audio
