/// @file audio_system.cpp
/// @brief Authoritative engine AudioSystem lifecycle and backend coordination.

#include "audio/audio_system.h"

#include "core/log.h"

namespace eng::audio {

namespace {

const AudioCapabilities kUninitializedCapabilities{
    .backendName = "None",
    .nativeFormat = AudioSampleFormat::Unknown,
    .nativeSampleRateHz = 0,
    .nativeChannels = 0,
    .maxConcurrentVoices = 0,
    .hasPhysicalOutput = false,
    .supportsDeviceEnumeration = false,
    .supportsSpatialAudio = false,
    .supportsStreaming = false,
    .isHeadless = true,
};

} // namespace

AudioSystem::~AudioSystem() noexcept {
    shutdown();
}

Result<void> AudioSystem::initialize(const AudioConfig& config) {
    if (isInitialized()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSystem is already initialized"};
    }

    auto validRes = validateAudioConfig(config);
    if (!validRes.hasValue()) {
        state_ = AudioState::Failed;
        return validRes;
    }

    if (config.backendType == AudioBackendType::Null) {
        return initializeWithBackend(createNullAudioBackend(), config);
    }

    auto sdlBackend = createSdlAudioBackend();
    auto sdlRes = initializeWithBackend(std::move(sdlBackend), config);
    if (sdlRes.hasValue()) {
        return sdlRes;
    }

    if (!config.allowNullFallback) {
        return sdlRes;
    }

    ENG_LOG_INFO("Audio",
                 "SDL3 hardware audio backend unavailable; falling back to NullAudioBackend");
    state_ = AudioState::Uninitialized;
    return initializeWithBackend(createNullAudioBackend(), config);
}

Result<void> AudioSystem::initializeWithBackend(std::unique_ptr<AudioBackend> backend,
                                                const AudioConfig& config) {
    if (isInitialized()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSystem is already initialized"};
    }

    if (backend == nullptr) {
        state_ = AudioState::Failed;
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioSystem::initializeWithBackend requires a non-null backend"};
    }

    auto validRes = validateAudioConfig(config);
    if (!validRes.hasValue()) {
        state_ = AudioState::Failed;
        return validRes;
    }

    auto initRes = backend->initialize(config);
    if (!initRes.hasValue()) {
        backend->shutdown();
        backend_.reset();
        state_ = AudioState::Failed;
        ENG_LOG_FORMAT(LogLevel::Error, "Audio", "Audio backend initialization failed: %.*s",
                       static_cast<int>(initRes.error().message.size()),
                       initRes.error().message.data());
        return initRes;
    }

    backend_ = std::move(backend);
    config_ = config;
    state_ = AudioState::Initialized;
    return Result<void>::success();
}

void AudioSystem::shutdown() noexcept {
    if (backend_ != nullptr) {
        backend_->shutdown();
        backend_.reset();
    }
    config_ = {};
    state_ = AudioState::Uninitialized;
}

const AudioCapabilities& AudioSystem::getCapabilities() const noexcept {
    if (backend_ != nullptr && isInitialized()) {
        return backend_->getCapabilities();
    }
    return kUninitializedCapabilities;
}

std::string_view AudioSystem::getActiveBackendName() const noexcept {
    if (backend_ != nullptr && isInitialized()) {
        return backend_->getBackendName();
    }
    return "None";
}

uint32_t AudioSystem::enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept {
    if (backend_ == nullptr || !isInitialized()) {
        return 0;
    }
    return backend_->enumerateOutputDevices(outDevices);
}

Result<void> AudioSystem::suspend() noexcept {
    if (!isInitialized() || backend_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot suspend AudioSystem when not initialized"};
    }
    if (state_ == AudioState::Suspended) {
        return Result<void>::success();
    }
    auto res = backend_->suspend();
    if (!res.hasValue()) {
        return res;
    }
    state_ = AudioState::Suspended;
    return Result<void>::success();
}

Result<void> AudioSystem::resume() noexcept {
    if (!isInitialized() || backend_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot resume AudioSystem when not initialized"};
    }
    if (state_ == AudioState::Initialized) {
        return Result<void>::success();
    }
    auto res = backend_->resume();
    if (!res.hasValue()) {
        return res;
    }
    state_ = AudioState::Initialized;
    return Result<void>::success();
}

} // namespace eng::audio
