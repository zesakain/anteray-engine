/// @file audio_system.cpp
/// @brief Authoritative engine AudioSystem lifecycle, clip registry, and voice pool.

#include "audio/audio_system.h"

#include "core/log.h"
#include "core/slot_map.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

namespace eng::audio {

namespace {

constexpr uint32_t kMaxClipCapacity = 256U;

const AudioCapabilities kUninitializedCapabilities{
    .backendName = "None",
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

struct AudioClipSlot {
    AudioClip clip{};
    std::atomic<uint32_t> activeVoiceRefCount{0};
    bool pendingDestroy{false};

    AudioClipSlot() = default;
    explicit AudioClipSlot(AudioClip c) : clip(std::move(c)) {}
    AudioClipSlot(const AudioClipSlot&) = delete;
    AudioClipSlot& operator=(const AudioClipSlot&) = delete;
    AudioClipSlot(AudioClipSlot&& other) noexcept
        : clip(std::move(other.clip)),
          activeVoiceRefCount(other.activeVoiceRefCount.load(std::memory_order_relaxed)),
          pendingDestroy(other.pendingDestroy) {}
    AudioClipSlot& operator=(AudioClipSlot&& other) noexcept {
        if (this != &other) {
            clip = std::move(other.clip);
            activeVoiceRefCount.store(other.activeVoiceRefCount.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            pendingDestroy = other.pendingDestroy;
        }
        return *this;
    }
};

struct VoiceSlot {
    uint32_t generation{1};
    std::atomic<uint8_t> state{static_cast<uint8_t>(VoiceState::Idle)};
    AudioClipHandle clipHandle{};
    const AudioClip* clipPtr{nullptr};
    std::atomic<uint32_t>* clipRefCount{nullptr};
    float volume{1.0F};
    float pitch{1.0F};
    bool loop{false};
};

} // namespace

struct AudioSystem::Impl {
    std::vector<std::byte> clipStorage{};
    std::unique_ptr<SlotMap<AudioClipSlot>> clips{};
    std::vector<AudioClipHandle> pendingDestroyClips{};
    std::vector<VoiceSlot> voices{};
    std::atomic<float> masterVolume{1.0F};

    void initialize(uint32_t maxVoices) {
        const size_t bytes = SlotMap<AudioClipSlot>::requiredBytes(kMaxClipCapacity);
        clipStorage.assign(bytes + SlotMap<AudioClipSlot>::requiredAlignment(), std::byte{0});
        clips = std::make_unique<SlotMap<AudioClipSlot>>(clipStorage.data(), kMaxClipCapacity);
        pendingDestroyClips.clear();
        pendingDestroyClips.reserve(32);

        voices = std::vector<VoiceSlot>(maxVoices);
        masterVolume.store(1.0F, std::memory_order_relaxed);
    }

    void reset() noexcept {
        for (auto& v : voices) {
            if (v.clipRefCount != nullptr) {
                v.clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
                v.clipRefCount = nullptr;
            }
            v.clipPtr = nullptr;
            v.clipHandle = {};
            v.state.store(static_cast<uint8_t>(VoiceState::Idle), std::memory_order_release);
        }
        voices.clear();
        pendingDestroyClips.clear();
        if (clips != nullptr) {
            clips->clear();
            clips.reset();
        }
        clipStorage.clear();
    }

    [[nodiscard]] VoiceSlot* resolveVoice(AudioVoiceHandle handle, uint32_t& outIndex) noexcept {
        if (!handle.isValid() || handle.index >= voices.size()) {
            return nullptr;
        }
        VoiceSlot& slot = voices[handle.index];
        if (slot.generation != handle.generation) {
            return nullptr;
        }
        const auto s = static_cast<VoiceState>(slot.state.load(std::memory_order_acquire));
        if (s == VoiceState::Idle || s == VoiceState::Stopping) {
            return nullptr;
        }
        outIndex = handle.index;
        return &slot;
    }

    void releaseVoiceSlot(VoiceSlot& slot) noexcept {
        if (slot.clipRefCount != nullptr) {
            slot.clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
            slot.clipRefCount = nullptr;
        }
        slot.clipPtr = nullptr;
        slot.clipHandle = {};
        slot.state.store(static_cast<uint8_t>(VoiceState::Idle), std::memory_order_release);
        ++slot.generation;
        if (slot.generation == 0U) {
            slot.generation = 1U;
        }
    }

    void reclaimCompletedAndRetired() noexcept {
        for (auto& v : voices) {
            const auto s = static_cast<VoiceState>(v.state.load(std::memory_order_acquire));
            if (s == VoiceState::Stopping) {
                releaseVoiceSlot(v);
            }
        }
        if (clips == nullptr) {
            return;
        }
        for (size_t i = 0; i < pendingDestroyClips.size();) {
            const AudioClipHandle h = pendingDestroyClips[i];
            AudioClipSlot* slot = clips->get(h);
            if (slot == nullptr) {
                pendingDestroyClips[i] = pendingDestroyClips.back();
                pendingDestroyClips.pop_back();
                continue;
            }
            if (slot->activeVoiceRefCount.load(std::memory_order_acquire) == 0U) {
                (void)clips->erase(h);
                pendingDestroyClips[i] = pendingDestroyClips.back();
                pendingDestroyClips.pop_back();
                continue;
            }
            ++i;
        }
    }
};

AudioSystem::AudioSystem() noexcept : impl_(std::make_unique<Impl>()) {}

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

    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->initialize(config.maxVoices);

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
    if (impl_ != nullptr) {
        impl_->reset();
    }
    config_ = {};
    state_ = AudioState::Uninitialized;
}

void AudioSystem::update() noexcept {
    if (!isInitialized()) {
        return;
    }
    if (backend_ != nullptr) {
        (void)backend_->pollDeviceEvents();
    }
    if (impl_ != nullptr) {
        impl_->reclaimCompletedAndRetired();
    }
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

Result<AudioClipHandle> AudioSystem::createClip(const AudioClipDesc& desc) {
    if (!isInitialized() || impl_ == nullptr || impl_->clips == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot create AudioClip when AudioSystem is not initialized"};
    }
    auto clipRes = AudioClip::createFromPcm(desc);
    if (!clipRes.hasValue()) {
        return clipRes.error();
    }
    AudioClipHandle handle = impl_->clips->emplace(std::move(clipRes.value()));
    if (!handle.isValid()) {
        return Error{.code = ErrorCode::OutOfMemory,
                     .message = "AudioSystem clip registry capacity exhausted"};
    }
    return handle;
}

void AudioSystem::destroyClip(AudioClipHandle handle) noexcept {
    if (impl_ == nullptr || impl_->clips == nullptr || !handle.isValid()) {
        return;
    }
    AudioClipSlot* slot = impl_->clips->get(handle);
    if (slot == nullptr || slot->pendingDestroy) {
        return;
    }
    if (slot->activeVoiceRefCount.load(std::memory_order_acquire) == 0U) {
        (void)impl_->clips->erase(handle);
        return;
    }
    slot->pendingDestroy = true;
    impl_->pendingDestroyClips.push_back(handle);
}

AudioClipInfo AudioSystem::getClipInfo(AudioClipHandle handle) const noexcept {
    if (impl_ == nullptr || impl_->clips == nullptr || !handle.isValid()) {
        return AudioClipInfo{};
    }
    const AudioClipSlot* slot = impl_->clips->get(handle);
    if (slot == nullptr || slot->pendingDestroy) {
        return AudioClipInfo{};
    }
    return AudioClipInfo{
        .sampleRateHz = slot->clip.getSampleRateHz(),
        .channels = slot->clip.getChannels(),
        .frameCount = slot->clip.getFrameCount(),
        .durationSeconds = slot->clip.getDurationSeconds(),
        .valid = slot->clip.isValid(),
    };
}

Result<AudioVoiceHandle> AudioSystem::playClip(AudioClipHandle clip, float volume, float pitch,
                                               bool loop) {
    if (!isInitialized() || impl_ == nullptr || impl_->clips == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot play clip when AudioSystem is not initialized"};
    }
    AudioClipSlot* clipSlot = impl_->clips->get(clip);
    if (clipSlot == nullptr || clipSlot->pendingDestroy || !clipSlot->clip.isValid()) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioSystem::playClip received invalid or destroyed clip handle"};
    }

    impl_->reclaimCompletedAndRetired();

    for (uint32_t i = 0; i < static_cast<uint32_t>(impl_->voices.size()); ++i) {
        VoiceSlot& v = impl_->voices[i];
        const auto s = static_cast<VoiceState>(v.state.load(std::memory_order_acquire));
        if (s == VoiceState::Idle) {
            clipSlot->activeVoiceRefCount.fetch_add(1U, std::memory_order_acq_rel);
            v.clipHandle = clip;
            v.clipPtr = &clipSlot->clip;
            v.clipRefCount = &clipSlot->activeVoiceRefCount;
            v.volume = std::clamp(volume, 0.0F, 4.0F);
            v.pitch = std::clamp(pitch, 0.1F, 4.0F);
            v.loop = loop;
            v.state.store(static_cast<uint8_t>(VoiceState::Playing), std::memory_order_release);
            return AudioVoiceHandle{i, v.generation};
        }
    }

    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio voice capacity exhausted"};
}

Result<void> AudioSystem::pauseVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    slot->state.store(static_cast<uint8_t>(VoiceState::Paused), std::memory_order_release);
    return Result<void>::success();
}

Result<void> AudioSystem::resumeVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    slot->state.store(static_cast<uint8_t>(VoiceState::Playing), std::memory_order_release);
    return Result<void>::success();
}

Result<void> AudioSystem::stopVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    impl_->releaseVoiceSlot(*slot);
    return Result<void>::success();
}

Result<void> AudioSystem::setVoiceVolume(AudioVoiceHandle voice, float volume) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    slot->volume = std::clamp(volume, 0.0F, 4.0F);
    return Result<void>::success();
}

Result<void> AudioSystem::setVoicePitch(AudioVoiceHandle voice, float pitch) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    slot->pitch = std::clamp(pitch, 0.1F, 4.0F);
    return Result<void>::success();
}

Result<void> AudioSystem::setVoiceLooping(AudioVoiceHandle voice, bool loop) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    VoiceSlot* slot = impl_->resolveVoice(voice, idx);
    if (slot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    slot->loop = loop;
    return Result<void>::success();
}

bool AudioSystem::isVoiceActive(AudioVoiceHandle voice) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return false;
    }
    uint32_t idx = 0;
    return impl_->resolveVoice(voice, idx) != nullptr;
}

uint32_t AudioSystem::getActiveVoiceCount() const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return 0;
    }
    uint32_t count = 0;
    for (const auto& v : impl_->voices) {
        const auto s = static_cast<VoiceState>(v.state.load(std::memory_order_acquire));
        if (s == VoiceState::Playing || s == VoiceState::Paused) {
            ++count;
        }
    }
    return count;
}

void AudioSystem::setMasterVolume(float volume) noexcept {
    if (impl_ != nullptr) {
        impl_->masterVolume.store(std::clamp(volume, 0.0F, 4.0F), std::memory_order_release);
    }
}

float AudioSystem::getMasterVolume() const noexcept {
    if (impl_ != nullptr) {
        return impl_->masterVolume.load(std::memory_order_acquire);
    }
    return 1.0F;
}

} // namespace eng::audio
