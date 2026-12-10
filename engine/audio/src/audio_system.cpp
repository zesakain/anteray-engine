/// @file audio_system.cpp
/// @brief Authoritative engine AudioSystem lifecycle, clip registry, command queue, and voice pool.

#include "audio/audio_system.h"

#include "audio_command_queue.h"
#include "audio_mixer.h"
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

struct VoiceSlotMeta {
    uint32_t generation{1};
    AudioClipHandle clipHandle{};
    std::atomic<uint32_t>* clipRefCount{nullptr};
};

} // namespace

struct AudioSystem::Impl {
    std::vector<std::byte> clipStorage{};
    std::unique_ptr<SlotMap<AudioClipSlot>> clips{};
    std::vector<AudioClipHandle> pendingDestroyClips{};

    std::vector<VoiceSlotMeta> voiceMeta{};
    std::vector<std::atomic<uint8_t>> sharedVoiceStates{};
    std::vector<MixVoiceState> mixVoices{};
    AudioCommandQueue<512> commandQueue{};

    float mainThreadMasterVolume{1.0F};
    float audioThreadMasterVolume{1.0F};
    uint32_t outputSampleRateHz{48000U};
    std::atomic<uint64_t> callbackCount{0U};
    AudioListener activeListener{};

    static void renderCallback(void* userData, float* outSamples, uint32_t frameCount,
                               uint32_t channels) noexcept {
        if (userData == nullptr) {
            return;
        }
        auto* self = static_cast<Impl*>(userData);
        self->callbackCount.fetch_add(1U, std::memory_order_relaxed);
        mixAudioBlock(self->commandQueue, self->mixVoices, self->sharedVoiceStates,
                      self->audioThreadMasterVolume, self->outputSampleRateHz, outSamples,
                      frameCount, channels);
    }

    void initialize(uint32_t maxVoices, uint32_t sampleRateHz) {
        const size_t bytes = SlotMap<AudioClipSlot>::requiredBytes(kMaxClipCapacity);
        clipStorage.assign(bytes + SlotMap<AudioClipSlot>::requiredAlignment(), std::byte{0});
        clips = std::make_unique<SlotMap<AudioClipSlot>>(clipStorage.data(), kMaxClipCapacity);
        pendingDestroyClips.clear();
        pendingDestroyClips.reserve(32);

        voiceMeta = std::vector<VoiceSlotMeta>(maxVoices);
        sharedVoiceStates = std::vector<std::atomic<uint8_t>>(maxVoices);
        for (auto& s : sharedVoiceStates) {
            s.store(static_cast<uint8_t>(VoiceState::Idle), std::memory_order_relaxed);
        }
        mixVoices = std::vector<MixVoiceState>(maxVoices);
        commandQueue.reset();

        mainThreadMasterVolume = 1.0F;
        audioThreadMasterVolume = 1.0F;
        outputSampleRateHz = sampleRateHz;
        callbackCount.store(0U, std::memory_order_relaxed);
    }

    void reset() noexcept {
        for (size_t i = 0; i < voiceMeta.size(); ++i) {
            if (voiceMeta[i].clipRefCount != nullptr) {
                voiceMeta[i].clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
                voiceMeta[i].clipRefCount = nullptr;
            }
            voiceMeta[i].clipHandle = {};
            sharedVoiceStates[i].store(static_cast<uint8_t>(VoiceState::Idle),
                                       std::memory_order_release);
        }
        commandQueue.reset();
        mixVoices.clear();
        sharedVoiceStates.clear();
        voiceMeta.clear();
        pendingDestroyClips.clear();
        if (clips != nullptr) {
            clips->clear();
            clips.reset();
        }
        clipStorage.clear();
    }

    [[nodiscard]] bool resolveVoice(AudioVoiceHandle handle, uint32_t& outIndex) const noexcept {
        if (!handle.isValid() || handle.index >= voiceMeta.size()) {
            return false;
        }
        if (voiceMeta[handle.index].generation != handle.generation) {
            return false;
        }
        const auto s = static_cast<VoiceState>(
            sharedVoiceStates[handle.index].load(std::memory_order_acquire));
        if (s == VoiceState::Idle || s == VoiceState::Stopping) {
            return false;
        }
        outIndex = handle.index;
        return true;
    }

    void releaseVoiceSlot(uint32_t idx) noexcept {
        VoiceSlotMeta& meta = voiceMeta[idx];
        if (meta.clipRefCount != nullptr) {
            meta.clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
            meta.clipRefCount = nullptr;
        }
        meta.clipHandle = {};
        sharedVoiceStates[idx].store(static_cast<uint8_t>(VoiceState::Idle),
                                     std::memory_order_release);
        ++meta.generation;
        if (meta.generation == 0U) {
            meta.generation = 1U;
        }
    }

    void reclaimCompletedAndRetired() noexcept {
        for (uint32_t i = 0; i < static_cast<uint32_t>(voiceMeta.size()); ++i) {
            const auto s =
                static_cast<VoiceState>(sharedVoiceStates[i].load(std::memory_order_acquire));
            if (s == VoiceState::Stopping) {
                releaseVoiceSlot(i);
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
    const uint32_t hwRate = (backend->getCapabilities().nativeSampleRateHz > 0U)
                                ? backend->getCapabilities().nativeSampleRateHz
                                : config.sampleRateHz;
    impl_->initialize(config.maxVoices, hwRate);
    backend->setRenderCallback(&Impl::renderCallback, impl_.get());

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

    for (uint32_t i = 0; i < static_cast<uint32_t>(impl_->voiceMeta.size()); ++i) {
        const auto s =
            static_cast<VoiceState>(impl_->sharedVoiceStates[i].load(std::memory_order_acquire));
        if (s == VoiceState::Idle) {
            VoiceSlotMeta& meta = impl_->voiceMeta[i];
            clipSlot->activeVoiceRefCount.fetch_add(1U, std::memory_order_acq_rel);
            meta.clipHandle = clip;
            meta.clipRefCount = &clipSlot->activeVoiceRefCount;
            impl_->sharedVoiceStates[i].store(static_cast<uint8_t>(VoiceState::Playing),
                                              std::memory_order_release);

            const AudioCommand cmd{
                .type = AudioCommandType::StartVoice,
                .slotIndex = i,
                .generation = meta.generation,
                .clipPtr = &clipSlot->clip,
                .floatArg = std::clamp(volume, 0.0F, 4.0F),
                .floatArg2 = std::clamp(pitch, 0.1F, 4.0F),
                .boolArg = loop,
            };
            if (!impl_->commandQueue.tryPush(cmd)) {
                impl_->releaseVoiceSlot(i);
                return Error{.code = ErrorCode::OutOfMemory,
                             .message = "Audio command queue overflow"};
            }
            return AudioVoiceHandle{i, meta.generation};
        }
    }

    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio voice capacity exhausted"};
}

Result<void> AudioSystem::pauseVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    impl_->sharedVoiceStates[idx].store(static_cast<uint8_t>(VoiceState::Paused),
                                        std::memory_order_release);
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::PauseVoice,
            .slotIndex = idx,
            .generation = voice.generation,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::resumeVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    impl_->sharedVoiceStates[idx].store(static_cast<uint8_t>(VoiceState::Playing),
                                        std::memory_order_release);
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::ResumeVoice,
            .slotIndex = idx,
            .generation = voice.generation,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::stopVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    const bool pushed = impl_->commandQueue.tryPush(AudioCommand{
        .type = AudioCommandType::StopVoice,
        .slotIndex = idx,
        .generation = voice.generation,
    });
    impl_->releaseVoiceSlot(idx);
    if (!pushed) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setVoiceVolume(AudioVoiceHandle voice, float volume) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetVoiceVolume,
            .slotIndex = idx,
            .generation = voice.generation,
            .floatArg = std::clamp(volume, 0.0F, 4.0F),
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setVoicePitch(AudioVoiceHandle voice, float pitch) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetVoicePitch,
            .slotIndex = idx,
            .generation = voice.generation,
            .floatArg = std::clamp(pitch, 0.1F, 4.0F),
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setVoiceLooping(AudioVoiceHandle voice, bool loop) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetVoiceLooping,
            .slotIndex = idx,
            .generation = voice.generation,
            .boolArg = loop,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

bool AudioSystem::isVoiceActive(AudioVoiceHandle voice) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return false;
    }
    uint32_t idx = 0;
    return impl_->resolveVoice(voice, idx);
}

uint32_t AudioSystem::getActiveVoiceCount() const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return 0;
    }
    uint32_t count = 0;
    for (const auto& stateAtom : impl_->sharedVoiceStates) {
        const auto s = static_cast<VoiceState>(stateAtom.load(std::memory_order_acquire));
        if (s == VoiceState::Playing || s == VoiceState::Paused) {
            ++count;
        }
    }
    return count;
}

void AudioSystem::setMasterVolume(float volume) noexcept {
    if (impl_ != nullptr) {
        const float clamped = std::clamp(volume, 0.0F, 4.0F);
        impl_->mainThreadMasterVolume = clamped;
        (void)impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetMasterVolume,
            .floatArg = clamped,
        });
    }
}

float AudioSystem::getMasterVolume() const noexcept {
    if (impl_ != nullptr) {
        return impl_->mainThreadMasterVolume;
    }
    return 1.0F;
}

void AudioSystem::renderMixForTesting(float* outSamples, uint32_t frameCount,
                                      uint32_t channels) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return;
    }
    Impl::renderCallback(impl_.get(), outSamples, frameCount, channels);
}

uint64_t AudioSystem::getDroppedCommandCount() const noexcept {
    return (impl_ != nullptr) ? impl_->commandQueue.getDroppedCount() : 0ULL;
}

uint64_t AudioSystem::getCallbackCount() const noexcept {
    return (impl_ != nullptr) ? impl_->callbackCount.load(std::memory_order_relaxed) : 0ULL;
}

void AudioSystem::setListener(const AudioListener& listener) noexcept {
    if (impl_ != nullptr) {
        impl_->activeListener = listener;
    }
}

const AudioListener& AudioSystem::getListener() const noexcept {
    static const AudioListener kDefaultListener{};
    return (impl_ != nullptr) ? impl_->activeListener : kDefaultListener;
}

Result<void> AudioSystem::setVoiceSpatialParams(AudioVoiceHandle voice, float leftGain,
                                                float rightGain, float dopplerPitchScale) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetVoiceSpatial,
            .slotIndex = idx,
            .generation = voice.generation,
            .floatArg = std::clamp(leftGain, 0.0F, 4.0F),
            .floatArg2 = std::clamp(rightGain, 0.0F, 4.0F),
            .floatArg3 = std::clamp(dopplerPitchScale, 0.25F, 4.0F),
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

} // namespace eng::audio
