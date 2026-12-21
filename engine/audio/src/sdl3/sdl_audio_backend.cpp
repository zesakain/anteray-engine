/// @file sdl_audio_backend.cpp
/// @brief Private SDL3 Audio hardware backend implementation.

#include "sdl3/sdl_audio_backend.h"

#include "core/log.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace eng::audio {

namespace {

constexpr uint32_t kMaxCallbackChunkFrames = 512U;
constexpr uint32_t kMaxSupportedChannels = 8U;

[[nodiscard]] AudioSampleFormat toEngineSampleFormat(SDL_AudioFormat fmt) noexcept {
    if (fmt == SDL_AUDIO_F32) {
        return AudioSampleFormat::Float32;
    }
    if (fmt == SDL_AUDIO_S16) {
        return AudioSampleFormat::Int16;
    }
    return AudioSampleFormat::Unknown;
}

} // namespace

SdlAudioBackend::~SdlAudioBackend() noexcept {
    shutdown();
}

Result<void> SdlAudioBackend::initialize(const AudioConfig& config) {
    if (initialized_) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "SdlAudioBackend is already initialized"};
    }

    auto validRes = validateAudioConfig(config);
    if (!validRes.hasValue()) {
        return validRes;
    }

    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        ENG_LOG_FORMAT(LogLevel::Warning, "Audio", "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s",
                       SDL_GetError());
        return Error{.code = ErrorCode::DeviceCreationFailed,
                     .message = "Failed to initialize SDL3 audio subsystem"};
    }
    sdlAudioSubsysInit_ = true;

    auto openRes = openDefaultStream(config);
    if (!openRes.hasValue()) {
        shutdown();
        return openRes;
    }

    config_ = config;
    initialized_ = true;
    suspended_ = false;

    const char* driverName = SDL_GetCurrentAudioDriver();
    ENG_LOG_FORMAT(LogLevel::Info, "Audio",
                   "SdlAudioBackend initialized (driver=%s, %u Hz, %u ch, period=%u frames)",
                   driverName != nullptr ? driverName : "unknown", capabilities_.nativeSampleRateHz,
                   capabilities_.nativeChannels, capabilities_.actualBufferFrames);
    return Result<void>::success();
}

Result<void> SdlAudioBackend::openDefaultStream(const AudioConfig& config) noexcept {
    std::array<char, 16> hintBuf{};
    std::snprintf(hintBuf.data(), hintBuf.size(), "%u", config.bufferFrames);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, hintBuf.data());

    SDL_AudioSpec desiredSpec{};
    desiredSpec.format = SDL_AUDIO_F32;
    desiredSpec.channels = static_cast<int>(config.channels);
    desiredSpec.freq = static_cast<int>(config.sampleRateHz);

    SDL_AudioStream* newStream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desiredSpec, &SdlAudioBackend::streamCallback, this);
    if (newStream == nullptr) {
        ENG_LOG_FORMAT(LogLevel::Warning, "Audio", "SDL_OpenAudioDeviceStream failed: %s",
                       SDL_GetError());
        return Error{.code = ErrorCode::DeviceCreationFailed,
                     .message = "Failed to open SDL3 default audio playback device stream"};
    }

    const SDL_AudioDeviceID devId = SDL_GetAudioStreamDevice(newStream);
    SDL_AudioSpec hwSpec{};
    int actualFrames = static_cast<int>(config.bufferFrames);
    if (devId != 0 && SDL_GetAudioDeviceFormat(devId, &hwSpec, &actualFrames)) {
        capabilities_.nativeFormat = toEngineSampleFormat(hwSpec.format);
        capabilities_.nativeSampleRateHz =
            (hwSpec.freq > 0) ? static_cast<uint32_t>(hwSpec.freq) : config.sampleRateHz;
        capabilities_.nativeChannels =
            (hwSpec.channels > 0) ? static_cast<uint32_t>(hwSpec.channels) : config.channels;
        capabilities_.actualBufferFrames =
            (actualFrames > 0) ? static_cast<uint32_t>(actualFrames) : config.bufferFrames;
    } else {
        capabilities_.nativeFormat = AudioSampleFormat::Float32;
        capabilities_.nativeSampleRateHz = config.sampleRateHz;
        capabilities_.nativeChannels = config.channels;
        capabilities_.actualBufferFrames = config.bufferFrames;
    }

    const char* driverName = SDL_GetCurrentAudioDriver();
    const bool isDummy = (driverName != nullptr && std::strcmp(driverName, "dummy") == 0);

    capabilities_.backendName = "SDL3";
    capabilities_.maxConcurrentVoices = config.maxVoices;
    capabilities_.hasPhysicalOutput = !isDummy;
    capabilities_.supportsDeviceEnumeration = !isDummy;
    capabilities_.supportsHotPlug = !isDummy;
    capabilities_.supportsSpatialAudio = true;
    capabilities_.supportsStreaming = true;
    capabilities_.isHeadless = isDummy;

    activeChannels_ = config.channels;
    stream_ = newStream;

    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        ENG_LOG_FORMAT(LogLevel::Warning, "Audio", "SDL_ResumeAudioStreamDevice failed: %s",
                       SDL_GetError());
        closeStream();
        return Error{.code = ErrorCode::DeviceCreationFailed,
                     .message = "Failed to start SDL3 audio playback device"};
    }

    return Result<void>::success();
}

void SdlAudioBackend::closeStream() noexcept {
    if (stream_ != nullptr) {
        // SDL_DestroyAudioStream acquires the stream lock and waits for any active callback.
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
}

void SdlAudioBackend::shutdown() noexcept {
    renderCallback_.store(nullptr, std::memory_order_release);
    renderUserData_.store(nullptr, std::memory_order_release);

    closeStream();

    if (sdlAudioSubsysInit_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdlAudioSubsysInit_ = false;
    }

    initialized_ = false;
    suspended_ = false;
    capabilities_ = AudioCapabilities{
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
}

uint32_t
SdlAudioBackend::enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept {
    if (!initialized_) {
        return 0;
    }

    int count = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    if (ids == nullptr || count <= 0) {
        if (ids != nullptr) {
            SDL_free(ids);
        }
        return 0;
    }

    const uint32_t toCopy =
        std::min(static_cast<uint32_t>(count), static_cast<uint32_t>(outDevices.size()));
    for (uint32_t i = 0; i < toCopy; ++i) {
        AudioDeviceInfo& dst = outDevices[i];
        dst = AudioDeviceInfo{};
        dst.deviceIndex = i;
        dst.isDefault = (i == 0);

        const char* name = SDL_GetAudioDeviceName(ids[i]);
        if (name != nullptr) {
            const size_t len = std::min(std::strlen(name), dst.name.size() - 1U);
            std::memcpy(dst.name.data(), name, len);
            dst.name[len] = '\0';
        }

        SDL_AudioSpec spec{};
        if (SDL_GetAudioDeviceFormat(ids[i], &spec, nullptr)) {
            dst.defaultSampleRateHz = (spec.freq > 0) ? static_cast<uint32_t>(spec.freq) : 0U;
            dst.maxChannels = (spec.channels > 0) ? static_cast<uint32_t>(spec.channels) : 0U;
        }
    }

    SDL_free(ids);
    return toCopy;
}

void SdlAudioBackend::setRenderCallback(AudioRenderCallback callback, void* userData) noexcept {
    renderUserData_.store(userData, std::memory_order_release);
    renderCallback_.store(callback, std::memory_order_release);
}

bool SdlAudioBackend::pollDeviceEvents() noexcept {
    if (!initialized_) {
        return false;
    }

    SDL_PumpEvents();
    std::array<SDL_Event, 16> events{};
    const int n =
        SDL_PeepEvents(events.data(), static_cast<int>(events.size()), SDL_GETEVENT,
                       SDL_EVENT_AUDIO_DEVICE_ADDED, SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED);
    if (n <= 0) {
        return false;
    }

    bool needsRecovery = false;
    const SDL_AudioDeviceID activeDev =
        (stream_ != nullptr) ? SDL_GetAudioStreamDevice(stream_) : 0;

    for (int i = 0; i < n; ++i) {
        const SDL_Event& ev = events[static_cast<size_t>(i)];
        if (ev.type == SDL_EVENT_AUDIO_DEVICE_REMOVED && ev.adevice.which == activeDev) {
            needsRecovery = true;
        } else if (ev.type == SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED &&
                   ev.adevice.which == activeDev) {
            needsRecovery = true;
        }
    }

    if (needsRecovery) {
        ENG_LOG_WARN("Audio", "Active SDL3 audio device removed or format changed; reopening "
                              "default playback stream");
        closeStream();
        if (openDefaultStream(config_).hasValue() && suspended_) {
            (void)SDL_PauseAudioStreamDevice(stream_);
        }
        return true;
    }

    return true;
}

Result<void> SdlAudioBackend::suspend() noexcept {
    if (!initialized_ || stream_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot suspend uninitialized SdlAudioBackend"};
    }
    if (!SDL_PauseAudioStreamDevice(stream_)) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "SDL_PauseAudioStreamDevice failed"};
    }
    suspended_ = true;
    return Result<void>::success();
}

Result<void> SdlAudioBackend::resume() noexcept {
    if (!initialized_ || stream_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot resume uninitialized SdlAudioBackend"};
    }
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "SDL_ResumeAudioStreamDevice failed"};
    }
    suspended_ = false;
    return Result<void>::success();
}

void SDLCALL SdlAudioBackend::streamCallback(void* userdata, SDL_AudioStream* stream,
                                             int additionalAmount, int /*totalAmount*/) noexcept {
    if (userdata == nullptr || stream == nullptr || additionalAmount <= 0) {
        return;
    }

    const auto* self = static_cast<const SdlAudioBackend*>(userdata);
    const uint32_t channels = std::clamp(self->activeChannels_, 1U, kMaxSupportedChannels);
    const uint32_t bytesPerFrame = channels * static_cast<uint32_t>(sizeof(float));
    uint32_t framesRemaining = static_cast<uint32_t>(additionalAmount) / bytesPerFrame;
    if (framesRemaining == 0U) {
        framesRemaining = 1U;
    }

    const AudioRenderCallback cb = self->renderCallback_.load(std::memory_order_acquire);
    void* cbUserData = self->renderUserData_.load(std::memory_order_acquire);

    // Engine mixing uses a fixed stack buffer. SDL's submission below can lock or allocate.
    std::array<float, kMaxCallbackChunkFrames * kMaxSupportedChannels> scratch{};

    while (framesRemaining > 0U) {
        const uint32_t chunkFrames = std::min(framesRemaining, kMaxCallbackChunkFrames);
        const uint32_t sampleCount = chunkFrames * channels;
        if (cb != nullptr) {
            cb(cbUserData, scratch.data(), chunkFrames, channels);
        } else {
            std::fill_n(scratch.data(), sampleCount, 0.0F);
        }
        (void)SDL_PutAudioStreamData(stream, scratch.data(),
                                     static_cast<int>(sampleCount * sizeof(float)));
        framesRemaining -= chunkFrames;
    }
}

std::unique_ptr<AudioBackend> createSdlAudioBackend() {
    return std::make_unique<SdlAudioBackend>();
}

} // namespace eng::audio
