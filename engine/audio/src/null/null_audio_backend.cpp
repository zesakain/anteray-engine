/// @file null_audio_backend.cpp
/// @brief Headless Null Audio Backend implementation.

#include "null/null_audio_backend.h"

#include "core/log.h"

namespace eng::audio {

Result<void> NullAudioBackend::initialize(const AudioConfig& config) {
    if (initialized_) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "NullAudioBackend is already initialized"};
    }

    auto validRes = validateAudioConfig(config);
    if (!validRes.hasValue()) {
        return validRes;
    }

    capabilities_.backendName = "NullAudio";
    capabilities_.nativeFormat = AudioSampleFormat::Float32;
    capabilities_.nativeSampleRateHz = config.sampleRateHz;
    capabilities_.nativeChannels = config.channels;
    capabilities_.actualBufferFrames = config.bufferFrames;
    capabilities_.maxConcurrentVoices = config.maxVoices;
    capabilities_.hasPhysicalOutput = false;
    capabilities_.supportsDeviceEnumeration = false;
    capabilities_.supportsHotPlug = false;
    capabilities_.supportsSpatialAudio = false;
    capabilities_.supportsStreaming = false;
    capabilities_.isHeadless = true;

    initialized_ = true;
    suspended_ = false;

    ENG_LOG_FORMAT(LogLevel::Info, "Audio",
                   "NullAudioBackend initialized (headless, %u Hz, %u ch, maxVoices=%u)",
                   config.sampleRateHz, config.channels, config.maxVoices);
    return Result<void>::success();
}

void NullAudioBackend::shutdown() noexcept {
    if (!initialized_) {
        return;
    }
    initialized_ = false;
    suspended_ = false;
    capabilities_.nativeFormat = AudioSampleFormat::Unknown;
    capabilities_.nativeSampleRateHz = 0;
    capabilities_.nativeChannels = 0;
    capabilities_.actualBufferFrames = 0;
    capabilities_.maxConcurrentVoices = 0;
    renderCallback_ = nullptr;
    renderUserData_ = nullptr;
    ENG_LOG_INFO("Audio", "NullAudioBackend shut down");
}

uint32_t
NullAudioBackend::enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept {
    (void)outDevices;
    // Headless backend does not expose physical audio output devices.
    return 0;
}

void NullAudioBackend::setRenderCallback(AudioRenderCallback callback, void* userData) noexcept {
    renderCallback_ = callback;
    renderUserData_ = userData;
}

Result<void> NullAudioBackend::suspend() noexcept {
    if (!initialized_) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot suspend uninitialized NullAudioBackend"};
    }
    suspended_ = true;
    return Result<void>::success();
}

Result<void> NullAudioBackend::resume() noexcept {
    if (!initialized_) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot resume uninitialized NullAudioBackend"};
    }
    suspended_ = false;
    return Result<void>::success();
}

std::unique_ptr<AudioBackend> createNullAudioBackend() {
    return std::make_unique<NullAudioBackend>();
}

} // namespace eng::audio
