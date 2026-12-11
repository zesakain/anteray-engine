/// @file audio_system.cpp
/// @brief Authoritative engine AudioSystem lifecycle, clip registry, mixer buses, and voice pool.

#include "audio/audio_system.h"

#include "audio_command_queue.h"
#include "audio_mixer.h"
#include "audio_ring_buffer.h"
#include "core/assert.h"
#include "core/job_system.h"
#include "core/log.h"
#include "core/slot_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace eng::audio {

namespace {

constexpr uint32_t kMaxClipCapacity = 256U;
constexpr uint32_t kMaxAudioStreams = 32U;

[[nodiscard]] constexpr uint64_t fnv1a64(std::string_view sv) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : sv) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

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
    uint64_t pathHash{0};
    uint64_t lastUsedTick{0};
    size_t memoryBytes{0};
    bool pendingDestroy{false};

    AudioClipSlot() = default;
    explicit AudioClipSlot(AudioClip c, uint64_t hash = 0U, uint64_t tick = 0U)
        : clip(std::move(c)), pathHash(hash), lastUsedTick(tick),
          memoryBytes(clip.getSamples().size() * sizeof(float)) {}
    AudioClipSlot(const AudioClipSlot&) = delete;
    AudioClipSlot& operator=(const AudioClipSlot&) = delete;
    AudioClipSlot(AudioClipSlot&& other) noexcept
        : clip(std::move(other.clip)),
          activeVoiceRefCount(other.activeVoiceRefCount.load(std::memory_order_relaxed)),
          pathHash(other.pathHash), lastUsedTick(other.lastUsedTick),
          memoryBytes(other.memoryBytes), pendingDestroy(other.pendingDestroy) {}
    AudioClipSlot& operator=(AudioClipSlot&& other) noexcept {
        if (this != &other) {
            clip = std::move(other.clip);
            activeVoiceRefCount.store(other.activeVoiceRefCount.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            pathHash = other.pathHash;
            lastUsedTick = other.lastUsedTick;
            memoryBytes = other.memoryBytes;
            pendingDestroy = other.pendingDestroy;
        }
        return *this;
    }
};

struct CachedClipRef {
    uint64_t pathHash{0};
    std::string filePath{};
    AudioClipHandle handle{};
};

struct VoiceSlotMeta {
    uint32_t generation{1};
    uint32_t busIndex{0};
    AudioClipHandle clipHandle{};
    std::atomic<uint32_t>* clipRefCount{nullptr};
    std::atomic<uint32_t>* streamRefCount{nullptr};
    bool needsStopRetry{false};
    bool stopRequested{false};
};

struct AudioStreamSlot {
    uint32_t generation{1};
    bool allocated{false};
    bool pendingDestroy{false};
    std::unique_ptr<AudioDecoder> decoder{};
    AudioDecoderMetadata metadata{};
    AudioSampleRingBuffer ringBuffer{};
    std::vector<float> decodeScratch{};
    std::atomic<uint8_t> resourceState{static_cast<uint8_t>(AudioResourceState::Unloaded)};
    std::atomic<bool> cancelRequested{false};
    std::atomic<bool> jobInFlight{false};
    JobHandle activeJob{};
    std::atomic<uint32_t> activeVoiceRefCount{0};
    std::atomic<bool> loop{false};
    uint32_t refillThresholdFrames{4096U};
    uint32_t refillChunkFrames{4096U};
    std::atomic<uint32_t> seekEpoch{0U};
    uint32_t jobEpoch{0U};
};

bool refillStreamChunk(AudioStreamSlot& slot, uint32_t expectedEpoch) noexcept {
    if (slot.cancelRequested.load(std::memory_order_acquire) ||
        slot.seekEpoch.load(std::memory_order_acquire) != expectedEpoch) {
        if (slot.cancelRequested.load(std::memory_order_acquire)) {
            slot.resourceState.store(static_cast<uint8_t>(AudioResourceState::Cancelled),
                                     std::memory_order_release);
        }
        return false;
    }
    if (slot.decoder == nullptr || !slot.decoder->isOpen()) {
        return false;
    }

    const uint32_t freeFrames = slot.ringBuffer.availableToWrite();
    if (freeFrames == 0U) {
        return true;
    }

    const uint32_t channels = std::max(1U, slot.metadata.channels);
    const uint32_t maxScratchFrames = static_cast<uint32_t>(slot.decodeScratch.size() / channels);
    const uint32_t wantFrames = std::min({freeFrames, slot.refillChunkFrames, maxScratchFrames});
    if (wantFrames == 0U) {
        return true;
    }

    auto readRes = slot.decoder->readFrames(slot.decodeScratch.data(), wantFrames);
    if (!readRes.hasValue()) {
        slot.resourceState.store(static_cast<uint8_t>(AudioResourceState::Failed),
                                 std::memory_order_release);
        slot.ringBuffer.setEndOfStream(true);
        return false;
    }

    const uint32_t gotFrames = readRes.value();
    if (gotFrames > 0U) {
        (void)slot.ringBuffer.writeFrames(slot.decodeScratch.data(), gotFrames);
    }

    if (slot.decoder->isEndOfStream()) {
        if (slot.loop.load(std::memory_order_acquire)) {
            auto seekRes = slot.decoder->seekFrame(0ULL);
            if (!seekRes.hasValue()) {
                slot.resourceState.store(static_cast<uint8_t>(AudioResourceState::Failed),
                                         std::memory_order_release);
                slot.ringBuffer.setEndOfStream(true);
                return false;
            }
            slot.ringBuffer.setEndOfStream(false);
        } else {
            slot.ringBuffer.setEndOfStream(true);
        }
    }
    return true;
}

void streamDecodeJobFn(void* ctx) noexcept {
    if (ctx == nullptr) {
        return;
    }
    auto* slot = static_cast<AudioStreamSlot*>(ctx);
    (void)refillStreamChunk(*slot, slot->jobEpoch);
    slot->jobInFlight.store(false, std::memory_order_release);
}

struct BusSlotMeta {
    uint32_t generation{1};
    uint32_t parentIndex{0};
    float gain{1.0F};
    bool allocated{false};
    bool muted{false};
    bool solo{false};
    bool active{true};
    bool hasSyncedOnce{false};
    uint32_t syncedParentIndex{0};
    uint32_t syncedDepth{0};
    float syncedGain{1.0F};
    bool syncedAudible{false};
    std::array<char, 64> name{};
    std::array<AudioEffectParams, kMaxEffectsPerBus> effects{};
};

} // namespace

struct AudioSystem::Impl {
    std::vector<std::byte> clipStorage{};
    std::unique_ptr<SlotMap<AudioClipSlot>> clips{};
    std::vector<AudioClipHandle> pendingDestroyClips{};
    std::vector<CachedClipRef> cachedClipRefs{};
    size_t resourceBudgetBytes{64ULL * 1024ULL * 1024ULL};
    uint64_t cacheTick{1U};
    uint64_t cacheHits{0U};
    uint64_t cacheMisses{0U};
    uint64_t cacheEvictions{0U};

    std::vector<VoiceSlotMeta> voiceMeta{};
    std::vector<std::atomic<uint8_t>> sharedVoiceStates{};
    std::vector<MixVoiceState> mixVoices{};

    std::array<BusSlotMeta, kMaxAudioBuses> busMeta{};
    std::vector<MixBusState> mixBuses{};

    std::array<std::unique_ptr<AudioStreamSlot>, kMaxAudioStreams> streams{};
    std::array<uint32_t, kMaxAudioStreams> streamGenerations{};
    JobSystem* jobSystem{nullptr};
    uint64_t (*clipHashOverrideFn)(std::string_view) noexcept {nullptr};
    std::thread::id ownerThreadId{};

    AudioCommandQueue<512> commandQueue{};

    float mainThreadMasterVolume{1.0F};
    float audioThreadMasterVolume{1.0F};
    std::atomic<uint32_t> outputSampleRateHz{48000U};
    uint32_t lastAudioThreadSampleRateHz{48000U};
    std::atomic<uint64_t> callbackCount{0U};
    AudioListener activeListener{};

    static constexpr size_t kMaxVoiceEvents = 256U;
    std::array<AudioVoiceEvent, kMaxVoiceEvents> voiceEvents{};
    size_t voiceEventHead{0U};
    size_t voiceEventCount{0U};
    uint64_t droppedEventCount{0U};

    void pushVoiceEvent(const AudioVoiceEvent& ev) noexcept {
        if (voiceEventCount == kMaxVoiceEvents) {
            voiceEventHead = (voiceEventHead + 1U) % kMaxVoiceEvents;
            --voiceEventCount;
            ++droppedEventCount;
        }
        const size_t tail = (voiceEventHead + voiceEventCount) % kMaxVoiceEvents;
        voiceEvents[tail] = ev;
        ++voiceEventCount;
    }

    static void renderCallback(void* userData, float* outSamples, uint32_t frameCount,
                               uint32_t channels) noexcept {
        if (userData == nullptr) {
            return;
        }
        auto* self = static_cast<Impl*>(userData);
        self->callbackCount.fetch_add(1U, std::memory_order_relaxed);
        const uint32_t rateHz = self->outputSampleRateHz.load(std::memory_order_acquire);
        if (rateHz != self->lastAudioThreadSampleRateHz) {
            self->lastAudioThreadSampleRateHz = rateHz;
            for (auto& bus : self->mixBuses) {
                for (auto& ef : bus.effects) {
                    ef.resetState();
                }
            }
        }
        mixAudioBlock(self->commandQueue, self->mixVoices, self->mixBuses, self->sharedVoiceStates,
                      self->audioThreadMasterVolume, rateHz, outSamples, frameCount, channels);
    }

    void initialize(uint32_t maxVoices, uint32_t sampleRateHz) {
        const size_t bytes = SlotMap<AudioClipSlot>::requiredBytes(kMaxClipCapacity);
        clipStorage.assign(bytes + SlotMap<AudioClipSlot>::requiredAlignment(), std::byte{0});
        clips = std::make_unique<SlotMap<AudioClipSlot>>(clipStorage.data(), clipStorage.size(),
                                                         kMaxClipCapacity);
        pendingDestroyClips.clear();
        pendingDestroyClips.reserve(32);
        cachedClipRefs.clear();
        cachedClipRefs.reserve(64);
        cacheTick = 1U;
        cacheHits = 0U;
        cacheMisses = 0U;
        cacheEvictions = 0U;

        voiceMeta = std::vector<VoiceSlotMeta>(maxVoices);
        sharedVoiceStates = std::vector<std::atomic<uint8_t>>(maxVoices);
        for (auto& s : sharedVoiceStates) {
            s.store(static_cast<uint8_t>(VoiceState::Idle), std::memory_order_relaxed);
        }
        mixVoices = std::vector<MixVoiceState>(maxVoices);

        for (auto& b : busMeta) {
            b = BusSlotMeta{};
        }
        // Index 0 is always the built-in Master bus.
        busMeta[0].allocated = true;
        busMeta[0].generation = 1U;
        busMeta[0].parentIndex = 0U;
        busMeta[0].gain = 1.0F;
        busMeta[0].active = true;
        std::snprintf(busMeta[0].name.data(), busMeta[0].name.size(), "Master");

        mixBuses = std::vector<MixBusState>(kMaxAudioBuses);
        mixBuses[0].audible = true;
        mixBuses[0].gain = 1.0F;
        busMeta[0].hasSyncedOnce = true;
        busMeta[0].syncedParentIndex = 0U;
        busMeta[0].syncedDepth = 0U;
        busMeta[0].syncedGain = 1.0F;
        busMeta[0].syncedAudible = true;

        streamGenerations.fill(1U);
        ownerThreadId = std::this_thread::get_id();
        clipHashOverrideFn = nullptr;

        commandQueue.reset();

        mainThreadMasterVolume = 1.0F;
        audioThreadMasterVolume = 1.0F;
        outputSampleRateHz.store(sampleRateHz, std::memory_order_release);
        lastAudioThreadSampleRateHz = sampleRateHz;
        callbackCount.store(0U, std::memory_order_relaxed);
        activeListener = AudioListener{};
        voiceEventHead = 0U;
        voiceEventCount = 0U;
        droppedEventCount = 0U;
    }

    void reset() noexcept {
        for (size_t i = 0; i < voiceMeta.size(); ++i) {
            if (voiceMeta[i].clipRefCount != nullptr) {
                voiceMeta[i].clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
                voiceMeta[i].clipRefCount = nullptr;
            }
            if (voiceMeta[i].streamRefCount != nullptr) {
                voiceMeta[i].streamRefCount->fetch_sub(1U, std::memory_order_acq_rel);
                voiceMeta[i].streamRefCount = nullptr;
            }
            voiceMeta[i].clipHandle = {};
            sharedVoiceStates[i].store(static_cast<uint8_t>(VoiceState::Idle),
                                       std::memory_order_release);
        }
        for (auto& s : streams) {
            if (s != nullptr) {
                s->cancelRequested.store(true, std::memory_order_release);
                if (jobSystem != nullptr && s->activeJob.isValid()) {
                    (void)jobSystem->wait(s->activeJob);
                    (void)jobSystem->reclaim(s->activeJob);
                }
                if (s->decoder != nullptr) {
                    s->decoder->close();
                }
                s.reset();
            }
        }
        commandQueue.reset();
        mixBuses.clear();
        for (auto& b : busMeta) {
            b = BusSlotMeta{};
        }
        mixVoices.clear();
        sharedVoiceStates.clear();
        voiceMeta.clear();
        pendingDestroyClips.clear();
        cachedClipRefs.clear();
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
        if (s == VoiceState::Idle || s == VoiceState::Stopping || s == VoiceState::Retired) {
            return false;
        }
        outIndex = handle.index;
        return true;
    }

    [[nodiscard]] bool resolveBus(AudioBusHandle handle, uint32_t& outIndex) const noexcept {
        if (!handle.isValid() || handle.index >= kMaxAudioBuses) {
            return false;
        }
        const BusSlotMeta& b = busMeta[handle.index];
        if (!b.allocated || b.generation != handle.generation) {
            return false;
        }
        outIndex = handle.index;
        return true;
    }

    [[nodiscard]] bool wouldCreateBusCycle(uint32_t childIdx,
                                           uint32_t proposedParentIdx) const noexcept {
        if (childIdx == 0U || childIdx == proposedParentIdx) {
            return true;
        }
        uint32_t curr = proposedParentIdx;
        for (uint32_t step = 0; step < kMaxAudioBuses; ++step) {
            if (curr == childIdx) {
                return true;
            }
            if (curr == 0U || curr >= kMaxAudioBuses || !busMeta[curr].allocated) {
                return false;
            }
            curr = busMeta[curr].parentIndex;
        }
        return true;
    }

    [[nodiscard]] uint32_t computeBusDepth(uint32_t idx) const noexcept {
        if (idx == 0U || idx >= kMaxAudioBuses || !busMeta[idx].allocated) {
            return 0U;
        }
        uint32_t depth = 0U;
        uint32_t curr = idx;
        while (curr != 0U && depth < kMaxAudioBuses) {
            ++depth;
            curr = busMeta[curr].parentIndex;
        }
        return depth;
    }

    [[nodiscard]] bool isBusInSoloPath(uint32_t idx) const noexcept {
        if (busMeta[idx].solo) {
            return true;
        }
        // Ancestor solo check
        uint32_t curr = busMeta[idx].parentIndex;
        for (uint32_t step = 0; step < kMaxAudioBuses && curr != 0U; ++step) {
            if (busMeta[curr].allocated && busMeta[curr].solo) {
                return true;
            }
            curr = busMeta[curr].parentIndex;
        }
        // Descendant solo check
        for (uint32_t c = 1U; c < kMaxAudioBuses; ++c) {
            if (!busMeta[c].allocated || !busMeta[c].solo) {
                continue;
            }
            uint32_t p = busMeta[c].parentIndex;
            for (uint32_t step = 0; step < kMaxAudioBuses && p != 0U; ++step) {
                if (p == idx) {
                    return true;
                }
                p = busMeta[p].parentIndex;
            }
        }
        return false;
    }

    void assertOwnerThread() const noexcept {
        ENG_ASSERT(std::this_thread::get_id() == ownerThreadId,
                   "AudioSystem SPSC control methods must be called from the owning simulation "
                   "thread");
    }

    [[nodiscard]] uint64_t hashClipPath(std::string_view sv) const noexcept {
        return (clipHashOverrideFn != nullptr) ? clipHashOverrideFn(sv) : fnv1a64(sv);
    }

    bool syncBusesToAudioThread() noexcept {
        bool anySolo = false;
        for (uint32_t i = 1U; i < kMaxAudioBuses; ++i) {
            if (busMeta[i].allocated && busMeta[i].solo) {
                anySolo = true;
                break;
            }
        }

        bool allSynced = true;
        for (uint32_t i = 0U; i < kMaxAudioBuses; ++i) {
            BusSlotMeta& b = busMeta[i];
            bool audible = false;
            if (b.allocated && b.active && !b.muted) {
                if (i == 0U) {
                    audible = true;
                } else {
                    audible = !anySolo || isBusInSoloPath(i);
                }
            }
            const uint32_t depth = computeBusDepth(i);
            if (b.hasSyncedOnce && b.syncedParentIndex == b.parentIndex && b.syncedDepth == depth &&
                b.syncedGain == b.gain && b.syncedAudible == audible) {
                continue;
            }
            if (!commandQueue.tryPush(AudioCommand{
                    .type = AudioCommandType::ConfigureBus,
                    .slotIndex = i,
                    .generation = b.generation,
                    .floatArg = b.gain,
                    .u32Arg = b.parentIndex,
                    .u32Arg2 = depth,
                    .boolArg = audible,
                })) {
                allSynced = false;
                continue;
            }
            b.hasSyncedOnce = true;
            b.syncedParentIndex = b.parentIndex;
            b.syncedDepth = depth;
            b.syncedGain = b.gain;
            b.syncedAudible = audible;
        }
        return allSynced;
    }

    void releaseVoiceSlot(uint32_t idx) noexcept {
        VoiceSlotMeta& meta = voiceMeta[idx];
        if (meta.clipRefCount != nullptr) {
            meta.clipRefCount->fetch_sub(1U, std::memory_order_acq_rel);
            meta.clipRefCount = nullptr;
        }
        if (meta.streamRefCount != nullptr) {
            meta.streamRefCount->fetch_sub(1U, std::memory_order_acq_rel);
            meta.streamRefCount = nullptr;
        }
        meta.clipHandle = {};
        meta.busIndex = 0U;
        meta.needsStopRetry = false;
        meta.stopRequested = false;
        sharedVoiceStates[idx].store(static_cast<uint8_t>(VoiceState::Idle),
                                     std::memory_order_release);
        ++meta.generation;
        if (meta.generation == 0U) {
            meta.generation = 1U;
        }
    }

    [[nodiscard]] AudioStreamSlot* resolveStream(AudioStreamHandle handle,
                                                 uint32_t& outIndex) const noexcept {
        if (!handle.isValid() || handle.index >= kMaxAudioStreams) {
            return nullptr;
        }
        AudioStreamSlot* s = streams[handle.index].get();
        if (s == nullptr || !s->allocated || s->pendingDestroy ||
            s->generation != handle.generation) {
            return nullptr;
        }
        outIndex = handle.index;
        return s;
    }

    void updateStreams() noexcept {
        for (uint32_t i = 0; i < kMaxAudioStreams; ++i) {
            AudioStreamSlot* s = streams[i].get();
            if (s == nullptr || !s->allocated) {
                continue;
            }
            if (s->activeJob.isValid() && !s->jobInFlight.load(std::memory_order_acquire)) {
                if (jobSystem != nullptr) {
                    (void)jobSystem->reclaim(s->activeJob);
                }
                s->activeJob = JobHandle::invalid();
            }
            if (s->pendingDestroy) {
                if (!s->jobInFlight.load(std::memory_order_acquire) &&
                    s->activeVoiceRefCount.load(std::memory_order_acquire) == 0U) {
                    if (s->decoder != nullptr) {
                        s->decoder->close();
                    }
                    streams[i].reset();
                }
                continue;
            }
            if (s->jobInFlight.load(std::memory_order_acquire) ||
                s->cancelRequested.load(std::memory_order_acquire)) {
                continue;
            }
            const bool needMore = s->ringBuffer.availableToWrite() >= s->refillThresholdFrames;
            const bool hasMoreData =
                (s->decoder != nullptr && (!s->decoder->isEndOfStream() || s->loop.load()));
            if (needMore && hasMoreData) {
                if (jobSystem != nullptr) {
                    s->jobEpoch = s->seekEpoch.load(std::memory_order_acquire);
                    s->jobInFlight.store(true, std::memory_order_release);
                    auto jobRes = jobSystem->submit(JobDesc(&streamDecodeJobFn, s));
                    if (jobRes.hasValue()) {
                        s->activeJob = jobRes.value();
                    } else {
                        s->jobInFlight.store(false, std::memory_order_release);
                        (void)refillStreamChunk(*s, s->seekEpoch.load(std::memory_order_acquire));
                    }
                } else {
                    (void)refillStreamChunk(*s, s->seekEpoch.load(std::memory_order_acquire));
                }
            }
        }
    }

    void reclaimCompletedAndRetired() noexcept {
        for (uint32_t i = 0; i < static_cast<uint32_t>(voiceMeta.size()); ++i) {
            const auto s =
                static_cast<VoiceState>(sharedVoiceStates[i].load(std::memory_order_acquire));
            if (s == VoiceState::Stopping && voiceMeta[i].needsStopRetry) {
                if (commandQueue.tryPush(AudioCommand{
                        .type = AudioCommandType::StopVoice,
                        .slotIndex = i,
                        .generation = voiceMeta[i].generation,
                    })) {
                    voiceMeta[i].needsStopRetry = false;
                }
            } else if (s == VoiceState::Retired) {
                const AudioVoiceHandle retiredHandle{i, voiceMeta[i].generation};
                const AudioVoiceEventType evType = voiceMeta[i].stopRequested
                                                       ? AudioVoiceEventType::Stopped
                                                       : AudioVoiceEventType::Finished;
                pushVoiceEvent(AudioVoiceEvent{.type = evType, .voice = retiredHandle});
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
    if (backend_ != nullptr && backend_->pollDeviceEvents() && impl_ != nullptr) {
        const uint32_t newRate = backend_->getCapabilities().nativeSampleRateHz;
        if (newRate >= 8000U && newRate <= 192000U &&
            newRate != impl_->outputSampleRateHz.load(std::memory_order_relaxed)) {
            impl_->outputSampleRateHz.store(newRate, std::memory_order_release);
            config_.sampleRateHz = newRate;
        }
    }
    if (impl_ != nullptr) {
        impl_->assertOwnerThread();
        impl_->reclaimCompletedAndRetired();
        (void)impl_->syncBusesToAudioThread();
        impl_->updateStreams();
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
    if (impl_ != nullptr) {
        impl_->assertOwnerThread();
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
    if (impl_ != nullptr) {
        impl_->assertOwnerThread();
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
    impl_->assertOwnerThread();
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
    impl_->assertOwnerThread();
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
                                               bool loop, AudioBusHandle bus) {
    if (!isInitialized() || impl_ == nullptr || impl_->clips == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot play clip when AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    AudioClipSlot* clipSlot = impl_->clips->get(clip);
    if (clipSlot == nullptr || clipSlot->pendingDestroy || !clipSlot->clip.isValid()) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioSystem::playClip received invalid or destroyed clip handle"};
    }

    uint32_t busIndex = 0U;
    if (bus.isValid()) {
        if (!impl_->resolveBus(bus, busIndex)) {
            return Error{.code = ErrorCode::HandleResolutionFailed,
                         .message = "Invalid or stale AudioBusHandle"};
        }
    }

    impl_->reclaimCompletedAndRetired();

    for (uint32_t i = 0; i < static_cast<uint32_t>(impl_->voiceMeta.size()); ++i) {
        const auto s =
            static_cast<VoiceState>(impl_->sharedVoiceStates[i].load(std::memory_order_acquire));
        if (s == VoiceState::Idle) {
            VoiceSlotMeta& meta = impl_->voiceMeta[i];
            clipSlot->activeVoiceRefCount.fetch_add(1U, std::memory_order_acq_rel);
            meta.clipHandle = clip;
            meta.busIndex = busIndex;
            meta.clipRefCount = &clipSlot->activeVoiceRefCount;
            meta.stopRequested = false;
            impl_->sharedVoiceStates[i].store(static_cast<uint8_t>(VoiceState::Playing),
                                              std::memory_order_release);

            const AudioCommand cmd{
                .type = AudioCommandType::StartVoice,
                .slotIndex = i,
                .generation = meta.generation,
                .clipPtr = &clipSlot->clip,
                .floatArg = std::clamp(volume, 0.0F, 4.0F),
                .floatArg2 = std::clamp(pitch, 0.1F, 4.0F),
                .u32Arg = busIndex,
                .boolArg = loop,
            };
            if (!impl_->commandQueue.tryPush(cmd)) {
                impl_->releaseVoiceSlot(i);
                impl_->pushVoiceEvent(AudioVoiceEvent{
                    .type = AudioVoiceEventType::Error,
                    .voice = {},
                    .errorCode = ErrorCode::OutOfMemory,
                });
                return Error{.code = ErrorCode::OutOfMemory,
                             .message = "Audio command queue overflow"};
            }
            const AudioVoiceHandle handle{i, meta.generation};
            impl_->pushVoiceEvent(
                AudioVoiceEvent{.type = AudioVoiceEventType::Started, .voice = handle});
            return handle;
        }
    }

    impl_->pushVoiceEvent(AudioVoiceEvent{
        .type = AudioVoiceEventType::Error,
        .voice = {},
        .errorCode = ErrorCode::OutOfMemory,
    });
    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio voice capacity exhausted"};
}

Result<void> AudioSystem::pauseVoice(AudioVoiceHandle voice) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    uint8_t expected = static_cast<uint8_t>(VoiceState::Playing);
    if (!impl_->sharedVoiceStates[idx].compare_exchange_strong(
            expected, static_cast<uint8_t>(VoiceState::Paused), std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        if (expected == static_cast<uint8_t>(VoiceState::Paused)) {
            return Result<void>::success();
        }
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "AudioVoiceHandle retired or stopping before pause"};
    }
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
    impl_->assertOwnerThread();
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    uint8_t expected = static_cast<uint8_t>(VoiceState::Paused);
    if (!impl_->sharedVoiceStates[idx].compare_exchange_strong(
            expected, static_cast<uint8_t>(VoiceState::Playing), std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        if (expected == static_cast<uint8_t>(VoiceState::Playing)) {
            return Result<void>::success();
        }
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "AudioVoiceHandle retired or stopping before resume"};
    }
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
    impl_->assertOwnerThread();
    uint32_t idx = 0;
    if (!impl_->resolveVoice(voice, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    uint8_t curr = impl_->sharedVoiceStates[idx].load(std::memory_order_acquire);
    while (curr == static_cast<uint8_t>(VoiceState::Playing) ||
           curr == static_cast<uint8_t>(VoiceState::Paused)) {
        if (impl_->sharedVoiceStates[idx].compare_exchange_weak(
                curr, static_cast<uint8_t>(VoiceState::Stopping), std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            impl_->voiceMeta[idx].stopRequested = true;
            const bool pushed = impl_->commandQueue.tryPush(AudioCommand{
                .type = AudioCommandType::StopVoice,
                .slotIndex = idx,
                .generation = voice.generation,
            });
            impl_->voiceMeta[idx].needsStopRetry = !pushed;
            if (!pushed) {
                return Error{.code = ErrorCode::OutOfMemory,
                             .message = "Audio command queue overflow"};
            }
            return Result<void>::success();
        }
    }
    // Voice concurrently transitioned to Retired (or Stopping) on the audio/control thread;
    // preserve Retired so reclaimCompletedAndRetired() releases it cleanly without overwriting.
    return Result<void>::success();
}

Result<void> AudioSystem::setVoiceVolume(AudioVoiceHandle voice, float volume) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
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
    impl_->assertOwnerThread();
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
    impl_->assertOwnerThread();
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

VoiceState AudioSystem::getVoiceState(AudioVoiceHandle voice) const noexcept {
    if (!isInitialized() || impl_ == nullptr || !voice.isValid() ||
        voice.index >= impl_->voiceMeta.size()) {
        return VoiceState::Idle;
    }
    if (impl_->voiceMeta[voice.index].generation != voice.generation) {
        return VoiceState::Idle;
    }
    return static_cast<VoiceState>(
        impl_->sharedVoiceStates[voice.index].load(std::memory_order_acquire));
}

size_t AudioSystem::drainVoiceEvents(std::span<AudioVoiceEvent> outEvents) noexcept {
    if (impl_ == nullptr || outEvents.empty() || impl_->voiceEventCount == 0U) {
        return 0U;
    }
    if (isInitialized()) {
        impl_->assertOwnerThread();
    }
    const size_t toDrain = std::min(outEvents.size(), impl_->voiceEventCount);
    for (size_t i = 0; i < toDrain; ++i) {
        outEvents[i] = impl_->voiceEvents[impl_->voiceEventHead];
        impl_->voiceEventHead = (impl_->voiceEventHead + 1U) % Impl::kMaxVoiceEvents;
    }
    impl_->voiceEventCount -= toDrain;
    return toDrain;
}

uint64_t AudioSystem::getDroppedEventCount() const noexcept {
    return impl_ != nullptr ? impl_->droppedEventCount : 0U;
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
        impl_->assertOwnerThread();
        const float clamped = std::clamp(volume, 0.0F, 4.0F);
        impl_->mainThreadMasterVolume = clamped;
        impl_->busMeta[0].gain = clamped;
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

void AudioSystem::setClipPathHashOverrideForTesting(
    uint64_t (*hashFn)(std::string_view) noexcept) noexcept {
    if (impl_ != nullptr) {
        impl_->clipHashOverrideFn = hashFn;
    }
}

uint64_t AudioSystem::getDroppedCommandCount() const noexcept {
    return (impl_ != nullptr) ? impl_->commandQueue.getDroppedCount() : 0ULL;
}

uint64_t AudioSystem::getCallbackCount() const noexcept {
    return (impl_ != nullptr) ? impl_->callbackCount.load(std::memory_order_relaxed) : 0ULL;
}

void AudioSystem::setListener(const AudioListener& listener) noexcept {
    if (impl_ != nullptr) {
        if (isInitialized()) {
            impl_->assertOwnerThread();
        }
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
    impl_->assertOwnerThread();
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

AudioBusHandle AudioSystem::getMasterBus() const noexcept {
    if (!isInitialized() || impl_ == nullptr || !impl_->busMeta[0].allocated) {
        return AudioBusHandle{};
    }
    return AudioBusHandle{0U, impl_->busMeta[0].generation};
}

Result<AudioBusHandle> AudioSystem::createBus(std::string_view name, AudioBusHandle parent) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t parentIdx = 0U;
    if (parent.isValid() && !impl_->resolveBus(parent, parentIdx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale parent AudioBusHandle"};
    }

    for (uint32_t i = 1U; i < kMaxAudioBuses; ++i) {
        BusSlotMeta& b = impl_->busMeta[i];
        if (!b.allocated) {
            b.allocated = true;
            b.parentIndex = parentIdx;
            b.gain = 1.0F;
            b.muted = false;
            b.solo = false;
            b.active = true;
            b.effects = {};
            const size_t copyLen = std::min(name.size(), b.name.size() - 1U);
            if (copyLen > 0U) {
                std::memcpy(b.name.data(), name.data(), copyLen);
            }
            b.name[copyLen] = '\0';

            (void)impl_->syncBusesToAudioThread();
            return AudioBusHandle{i, b.generation};
        }
    }

    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio bus capacity exhausted"};
}

Result<void> AudioSystem::destroyBus(AudioBusHandle bus) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    if (idx == 0U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Cannot destroy the built-in Master audio bus"};
    }

    const uint32_t fallbackParent = impl_->busMeta[idx].parentIndex;

    // Reroute any child buses to fallbackParent
    for (uint32_t i = 1U; i < kMaxAudioBuses; ++i) {
        if (impl_->busMeta[i].allocated && impl_->busMeta[i].parentIndex == idx) {
            impl_->busMeta[i].parentIndex = fallbackParent;
        }
    }

    // Reroute any active voices to fallbackParent
    for (uint32_t v = 0U; v < static_cast<uint32_t>(impl_->voiceMeta.size()); ++v) {
        const auto s =
            static_cast<VoiceState>(impl_->sharedVoiceStates[v].load(std::memory_order_acquire));
        if ((s == VoiceState::Playing || s == VoiceState::Paused) &&
            impl_->voiceMeta[v].busIndex == idx) {
            impl_->voiceMeta[v].busIndex = fallbackParent;
            (void)impl_->commandQueue.tryPush(AudioCommand{
                .type = AudioCommandType::SetVoiceBus,
                .slotIndex = v,
                .generation = impl_->voiceMeta[v].generation,
                .u32Arg = fallbackParent,
            });
        }
    }

    // Clear effects on destroyed bus slot
    for (uint32_t e = 0U; e < kMaxEffectsPerBus; ++e) {
        (void)impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetBusEffect,
            .slotIndex = idx,
            .u32Arg = e,
            .boolArg = false,
            .effectType = AudioEffectType::None,
        });
    }

    BusSlotMeta& b = impl_->busMeta[idx];
    b.allocated = false;
    b.muted = false;
    b.solo = false;
    b.active = false;
    b.effects = {};
    ++b.generation;
    if (b.generation == 0U) {
        b.generation = 1U;
    }

    impl_->syncBusesToAudioThread();
    return Result<void>::success();
}

Result<void> AudioSystem::setBusParent(AudioBusHandle bus, AudioBusHandle parent) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t busIdx = 0U;
    if (!impl_->resolveBus(bus, busIdx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    if (busIdx == 0U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Master bus cannot have a parent"};
    }
    uint32_t parentIdx = 0U;
    if (parent.isValid() && !impl_->resolveBus(parent, parentIdx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale parent AudioBusHandle"};
    }
    if (impl_->wouldCreateBusCycle(busIdx, parentIdx)) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "Bus routing cycle detected"};
    }

    impl_->busMeta[busIdx].parentIndex = parentIdx;
    if (!impl_->syncBusesToAudioThread()) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setBusGain(AudioBusHandle bus, float gain) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    const float clamped = std::clamp(gain, 0.0F, 4.0F);
    impl_->busMeta[idx].gain = clamped;
    if (idx == 0U) {
        impl_->mainThreadMasterVolume = clamped;
    }
    if (!impl_->syncBusesToAudioThread()) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setBusMuted(AudioBusHandle bus, bool muted) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    impl_->busMeta[idx].muted = muted;
    if (!impl_->syncBusesToAudioThread()) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setBusSolo(AudioBusHandle bus, bool solo) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    impl_->busMeta[idx].solo = solo;
    if (!impl_->syncBusesToAudioThread()) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::setBusActive(AudioBusHandle bus, bool active) noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    impl_->busMeta[idx].active = active;
    if (!impl_->syncBusesToAudioThread()) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

AudioBusInfo AudioSystem::getBusInfo(AudioBusHandle bus) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return AudioBusInfo{};
    }
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return AudioBusInfo{};
    }
    const BusSlotMeta& b = impl_->busMeta[idx];
    AudioBusHandle parentHandle{};
    if (idx != 0U) {
        parentHandle = AudioBusHandle{b.parentIndex, impl_->busMeta[b.parentIndex].generation};
    }
    return AudioBusInfo{
        .gain = b.gain,
        .muted = b.muted,
        .solo = b.solo,
        .active = b.active,
        .valid = true,
        .parentBus = parentHandle,
    };
}

bool AudioSystem::isBusValid(AudioBusHandle bus) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return false;
    }
    uint32_t idx = 0U;
    return impl_->resolveBus(bus, idx);
}

AudioBusHandle AudioSystem::findBusByName(std::string_view name) const noexcept {
    if (!isInitialized() || impl_ == nullptr || name.empty()) {
        return {};
    }
    for (uint32_t i = 0U; i < kMaxAudioBuses; ++i) {
        if (!impl_->busMeta[i].allocated) {
            continue;
        }
        if (std::string_view(impl_->busMeta[i].name.data()) == name) {
            return AudioBusHandle{i, impl_->busMeta[i].generation};
        }
    }
    return {};
}

std::string_view AudioSystem::getBusName(AudioBusHandle bus) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return {};
    }
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return {};
    }
    return std::string_view(impl_->busMeta[idx].name.data());
}

uint32_t AudioSystem::enumerateBuses(std::span<AudioBusHandle> outBuses) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < kMaxAudioBuses && count < outBuses.size(); ++i) {
        if (impl_->busMeta[i].allocated) {
            outBuses[count++] = AudioBusHandle{i, impl_->busMeta[i].generation};
        }
    }
    return count;
}

AudioEffectParams AudioSystem::getBusEffectParams(AudioBusHandle bus,
                                                  uint32_t slotIndex) const noexcept {
    if (!isInitialized() || impl_ == nullptr || slotIndex >= kMaxEffectsPerBus) {
        return AudioEffectParams{};
    }
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return AudioEffectParams{};
    }
    return impl_->busMeta[idx].effects[slotIndex];
}

uint32_t
AudioSystem::enumerateActiveVoices(std::span<AudioVoiceDebugInfo> outVoices) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t i = 0U;
         i < static_cast<uint32_t>(impl_->voiceMeta.size()) && count < outVoices.size(); ++i) {
        const auto s =
            static_cast<VoiceState>(impl_->sharedVoiceStates[i].load(std::memory_order_acquire));
        if (s != VoiceState::Playing && s != VoiceState::Paused) {
            continue;
        }
        const VoiceSlotMeta& meta = impl_->voiceMeta[i];
        const uint32_t busIdx = meta.busIndex < kMaxAudioBuses ? meta.busIndex : 0U;
        outVoices[count++] = AudioVoiceDebugInfo{
            .voice = AudioVoiceHandle{i, meta.generation},
            .clip = meta.clipHandle,
            .bus = AudioBusHandle{busIdx, impl_->busMeta[busIdx].generation},
            .state = s,
            .isStreaming = (meta.streamRefCount != nullptr),
        };
    }
    return count;
}

Result<void> AudioSystem::setVoiceBus(AudioVoiceHandle voice, AudioBusHandle bus) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t voiceIdx = 0U;
    if (!impl_->resolveVoice(voice, voiceIdx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioVoiceHandle"};
    }
    uint32_t busIdx = 0U;
    if (bus.isValid() && !impl_->resolveBus(bus, busIdx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    impl_->voiceMeta[voiceIdx].busIndex = busIdx;
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetVoiceBus,
            .slotIndex = voiceIdx,
            .generation = voice.generation,
            .u32Arg = busIdx,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<uint32_t> AudioSystem::addBusEffect(AudioBusHandle bus, const AudioEffectParams& params) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    const AudioEffectParams clean = params.sanitized();
    for (uint32_t slot = 0U; slot < kMaxEffectsPerBus; ++slot) {
        if (impl_->busMeta[idx].effects[slot].type == AudioEffectType::None) {
            impl_->busMeta[idx].effects[slot] = clean;
            if (!impl_->commandQueue.tryPush(AudioCommand{
                    .type = AudioCommandType::SetBusEffect,
                    .slotIndex = idx,
                    .floatArg = clean.gain,
                    .floatArg2 = clean.cutoffHz,
                    .u32Arg = slot,
                    .boolArg = clean.enabled,
                    .effectType = clean.type,
                })) {
                impl_->busMeta[idx].effects[slot] = {};
                return Error{.code = ErrorCode::OutOfMemory,
                             .message = "Audio command queue overflow"};
            }
            return slot;
        }
    }
    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio bus effect slots exhausted"};
}

Result<void> AudioSystem::setBusEffectParams(AudioBusHandle bus, uint32_t slotIndex,
                                             const AudioEffectParams& params) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    if (slotIndex >= kMaxEffectsPerBus) {
        return Error{.code = ErrorCode::OutOfBounds, .message = "Effect slot index out of bounds"};
    }
    const AudioEffectParams clean = params.sanitized();
    impl_->busMeta[idx].effects[slotIndex] = clean;
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetBusEffect,
            .slotIndex = idx,
            .floatArg = clean.gain,
            .floatArg2 = clean.cutoffHz,
            .u32Arg = slotIndex,
            .boolArg = clean.enabled,
            .effectType = clean.type,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<void> AudioSystem::removeBusEffect(AudioBusHandle bus, uint32_t slotIndex) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t idx = 0U;
    if (!impl_->resolveBus(bus, idx)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }
    if (slotIndex >= kMaxEffectsPerBus) {
        return Error{.code = ErrorCode::OutOfBounds, .message = "Effect slot index out of bounds"};
    }
    impl_->busMeta[idx].effects[slotIndex] = AudioEffectParams{};
    if (!impl_->commandQueue.tryPush(AudioCommand{
            .type = AudioCommandType::SetBusEffect,
            .slotIndex = idx,
            .u32Arg = slotIndex,
            .boolArg = false,
            .effectType = AudioEffectType::None,
        })) {
        return Error{.code = ErrorCode::OutOfMemory, .message = "Audio command queue overflow"};
    }
    return Result<void>::success();
}

Result<AudioClipHandle> AudioSystem::loadClipFromFile(std::string_view filePath) {
    if (!isInitialized() || impl_ == nullptr || impl_->clips == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot load clip when AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    if (filePath.empty()) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "Audio file path is empty"};
    }

    const uint64_t hash = impl_->hashClipPath(filePath);
    for (size_t i = 0; i < impl_->cachedClipRefs.size();) {
        const CachedClipRef& ref = impl_->cachedClipRefs[i];
        AudioClipSlot* existing = impl_->clips->get(ref.handle);
        if (existing == nullptr || existing->pendingDestroy) {
            impl_->cachedClipRefs[i] = impl_->cachedClipRefs.back();
            impl_->cachedClipRefs.pop_back();
            continue;
        }
        if (ref.pathHash == hash && ref.filePath == filePath) {
            existing->lastUsedTick = ++impl_->cacheTick;
            ++impl_->cacheHits;
            return ref.handle;
        }
        ++i;
    }

    ++impl_->cacheMisses;

    auto decRes = createDecoderForFile(filePath);
    if (!decRes.hasValue()) {
        return decRes.error();
    }
    auto& decoder = decRes.value();
    const AudioDecoderMetadata meta = decoder->getMetadata();
    if (meta.frameCount == 0U || meta.channels == 0U ||
        meta.frameCount > (256ULL * 1024ULL * 1024ULL) / meta.channels) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Decoded audio clip exceeds maximum supported frame count"};
    }

    const size_t totalSamples = static_cast<size_t>(meta.frameCount) * meta.channels;
    const size_t neededBytes = totalSamples * sizeof(float);
    if (neededBytes > impl_->resourceBudgetBytes) {
        return Error{.code = ErrorCode::OutOfMemory,
                     .message = "Audio clip exceeds configured resource memory budget"};
    }

    // Evict unreferenced LRU cached clips if needed to fit within budgetBytes
    auto computeUsedClipBytes = [&]() -> size_t {
        size_t sum = 0U;
        for (const auto& ref : impl_->cachedClipRefs) {
            if (const AudioClipSlot* s = impl_->clips->get(ref.handle)) {
                sum += s->memoryBytes;
            }
        }
        return sum;
    };

    while (computeUsedClipBytes() + neededBytes > impl_->resourceBudgetBytes) {
        size_t victimIdx = impl_->cachedClipRefs.size();
        uint64_t oldestTick = UINT64_MAX;
        for (size_t i = 0; i < impl_->cachedClipRefs.size(); ++i) {
            const AudioClipSlot* s = impl_->clips->get(impl_->cachedClipRefs[i].handle);
            if (s != nullptr && !s->pendingDestroy &&
                s->activeVoiceRefCount.load(std::memory_order_acquire) == 0U &&
                s->lastUsedTick < oldestTick) {
                oldestTick = s->lastUsedTick;
                victimIdx = i;
            }
        }
        if (victimIdx >= impl_->cachedClipRefs.size()) {
            return Error{.code = ErrorCode::OutOfMemory,
                         .message = "Audio resource budget exhausted (active clips cannot be "
                                    "evicted)"};
        }
        const AudioClipHandle victimHandle = impl_->cachedClipRefs[victimIdx].handle;
        impl_->cachedClipRefs[victimIdx] = impl_->cachedClipRefs.back();
        impl_->cachedClipRefs.pop_back();
        (void)impl_->clips->erase(victimHandle);
        ++impl_->cacheEvictions;
    }

    std::vector<float> pcm(totalSamples);
    uint64_t framesDecoded = 0U;
    while (framesDecoded < meta.frameCount) {
        const uint32_t want =
            static_cast<uint32_t>(std::min<uint64_t>(4096U, meta.frameCount - framesDecoded));
        auto readRes = decoder->readFrames(pcm.data() + (framesDecoded * meta.channels), want);
        if (!readRes.hasValue()) {
            return readRes.error();
        }
        if (readRes.value() == 0U) {
            break;
        }
        framesDecoded += readRes.value();
    }
    decoder->close();

    if (framesDecoded == 0U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Audio decoder produced zero frames"};
    }

    auto clipRes = AudioClip::createFromPcm({
        .format = AudioSampleFormat::Float32,
        .sampleRateHz = meta.sampleRateHz,
        .channels = meta.channels,
        .frameCount = static_cast<uint32_t>(framesDecoded),
        .floatSamples =
            std::span<const float>(pcm.data(), static_cast<size_t>(framesDecoded) * meta.channels),
    });
    if (!clipRes.hasValue()) {
        return clipRes.error();
    }

    AudioClipHandle handle =
        impl_->clips->emplace(std::move(clipRes.value()), hash, ++impl_->cacheTick);
    if (!handle.isValid()) {
        return Error{.code = ErrorCode::OutOfMemory,
                     .message = "AudioSystem clip registry capacity exhausted"};
    }
    impl_->cachedClipRefs.push_back(
        CachedClipRef{.pathHash = hash, .filePath = std::string(filePath), .handle = handle});
    return handle;
}

void AudioSystem::unloadCachedClip(std::string_view filePath) noexcept {
    if (!isInitialized() || impl_ == nullptr || impl_->clips == nullptr || filePath.empty()) {
        return;
    }
    impl_->assertOwnerThread();
    const uint64_t hash = impl_->hashClipPath(filePath);
    for (size_t i = 0; i < impl_->cachedClipRefs.size(); ++i) {
        if (impl_->cachedClipRefs[i].pathHash == hash &&
            impl_->cachedClipRefs[i].filePath == filePath) {
            const AudioClipHandle h = impl_->cachedClipRefs[i].handle;
            impl_->cachedClipRefs[i] = impl_->cachedClipRefs.back();
            impl_->cachedClipRefs.pop_back();
            destroyClip(h);
            return;
        }
    }
}

void AudioSystem::setResourceMemoryBudget(size_t budgetBytes) noexcept {
    if (impl_ != nullptr) {
        if (isInitialized()) {
            impl_->assertOwnerThread();
        }
        impl_->resourceBudgetBytes = budgetBytes;
    }
}

AudioCacheStats AudioSystem::getCacheStats() const noexcept {
    AudioCacheStats stats{};
    if (impl_ == nullptr) {
        return stats;
    }
    stats.budgetBytes = impl_->resourceBudgetBytes;
    stats.evictionCount = impl_->cacheEvictions;
    stats.cacheHits = impl_->cacheHits;
    stats.cacheMisses = impl_->cacheMisses;
    if (impl_->clips != nullptr) {
        for (const auto& ref : impl_->cachedClipRefs) {
            if (const AudioClipSlot* s = impl_->clips->get(ref.handle)) {
                if (!s->pendingDestroy) {
                    ++stats.loadedClipCount;
                    stats.usedClipBytes += s->memoryBytes;
                }
            }
        }
    }
    for (const auto& st : impl_->streams) {
        if (st != nullptr && st->allocated && !st->pendingDestroy) {
            ++stats.activeStreamCount;
            stats.usedStreamBufferBytes += st->ringBuffer.getMemoryBytes();
        }
    }
    return stats;
}

void AudioSystem::bindJobSystem(JobSystem* jobSystem) noexcept {
    if (impl_ == nullptr || impl_->jobSystem == jobSystem) {
        return;
    }
    if (isInitialized()) {
        impl_->assertOwnerThread();
    }
    if (impl_->jobSystem != nullptr) {
        for (auto& s : impl_->streams) {
            if (s != nullptr && s->activeJob.isValid()) {
                (void)impl_->jobSystem->wait(s->activeJob);
                (void)impl_->jobSystem->reclaim(s->activeJob);
                s->activeJob = JobHandle::invalid();
                s->jobInFlight.store(false, std::memory_order_release);
            }
        }
    }
    impl_->jobSystem = jobSystem;
}

Result<AudioStreamHandle> AudioSystem::createStream(const AudioStreamDesc& desc) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot create stream when AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    if (desc.filePath.empty() && desc.memoryData.empty()) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioStreamDesc requires either filePath or memoryData"};
    }

    uint32_t freeIdx = kMaxAudioStreams;
    for (uint32_t i = 0U; i < kMaxAudioStreams; ++i) {
        if (impl_->streams[i] == nullptr) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx >= kMaxAudioStreams) {
        return Error{.code = ErrorCode::OutOfMemory,
                     .message = "AudioSystem stream capacity exhausted"};
    }

    std::unique_ptr<AudioDecoder> decoder;
    if (!desc.filePath.empty()) {
        auto decRes = createDecoderForFile(desc.filePath);
        if (!decRes.hasValue()) {
            return decRes.error();
        }
        decoder = std::move(decRes.value());
    } else {
        decoder = createWavDecoder();
        auto openRes = decoder->openMemory(desc.memoryData);
        if (!openRes.hasValue()) {
            return openRes.error();
        }
    }

    const AudioDecoderMetadata meta = decoder->getMetadata();
    const uint32_t bufFrames = std::clamp(desc.bufferFrames, 1024U, 131072U);
    const uint32_t threshold = std::clamp(desc.refillThresholdFrames, 256U, bufFrames / 2U);
    const uint32_t chunkFrames = std::min(4096U, bufFrames / 2U);

    uint32_t gen = impl_->streamGenerations[freeIdx];
    if (gen == 0U) {
        gen = 1U;
    }
    impl_->streamGenerations[freeIdx] = (gen + 1U == 0U) ? 1U : (gen + 1U);

    auto slot = std::make_unique<AudioStreamSlot>();
    slot->generation = gen;
    slot->allocated = true;
    slot->pendingDestroy = false;
    slot->decoder = std::move(decoder);
    slot->metadata = meta;
    slot->ringBuffer.initialize(bufFrames, meta.channels);
    slot->decodeScratch.assign(static_cast<size_t>(chunkFrames) * meta.channels, 0.0F);
    slot->loop.store(desc.loop, std::memory_order_relaxed);
    slot->refillThresholdFrames = threshold;
    slot->refillChunkFrames = chunkFrames;
    slot->resourceState.store(static_cast<uint8_t>(AudioResourceState::Loading),
                              std::memory_order_relaxed);

    // Pre-fill initial buffer frames on creation so playback starts without underrun.
    if (!refillStreamChunk(*slot, slot->seekEpoch.load(std::memory_order_relaxed))) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Failed to pre-fill audio stream buffer"};
    }
    slot->resourceState.store(static_cast<uint8_t>(AudioResourceState::Ready),
                              std::memory_order_release);

    impl_->streams[freeIdx] = std::move(slot);
    return AudioStreamHandle{freeIdx, gen};
}

void AudioSystem::destroyStream(AudioStreamHandle handle) noexcept {
    if (impl_ == nullptr || !handle.isValid() || handle.index >= kMaxAudioStreams) {
        return;
    }
    if (isInitialized()) {
        impl_->assertOwnerThread();
    }
    AudioStreamSlot* s = impl_->streams[handle.index].get();
    if (s == nullptr || !s->allocated || s->generation != handle.generation) {
        return;
    }

    s->cancelRequested.store(true, std::memory_order_release);
    s->pendingDestroy = true;
    s->resourceState.store(static_cast<uint8_t>(AudioResourceState::Cancelled),
                           std::memory_order_release);

    // Stop any active voices referencing this stream.
    for (uint32_t v = 0U; v < static_cast<uint32_t>(impl_->voiceMeta.size()); ++v) {
        if (impl_->voiceMeta[v].streamRefCount == &s->activeVoiceRefCount) {
            const auto vs = static_cast<VoiceState>(
                impl_->sharedVoiceStates[v].load(std::memory_order_acquire));
            if (vs == VoiceState::Playing || vs == VoiceState::Paused) {
                (void)stopVoice(AudioVoiceHandle{v, impl_->voiceMeta[v].generation});
            }
        }
    }

    if (!s->jobInFlight.load(std::memory_order_acquire) &&
        s->activeVoiceRefCount.load(std::memory_order_acquire) == 0U) {
        if (s->decoder != nullptr) {
            s->decoder->close();
        }
        impl_->streams[handle.index].reset();
    }
}

Result<AudioVoiceHandle> AudioSystem::playStream(AudioStreamHandle stream, float volume,
                                                 AudioBusHandle bus) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Cannot play stream when AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t streamIdx = 0U;
    AudioStreamSlot* streamSlot = impl_->resolveStream(stream, streamIdx);
    if (streamSlot == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioStreamHandle"};
    }

    uint32_t busIndex = 0U;
    if (bus.isValid() && !impl_->resolveBus(bus, busIndex)) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioBusHandle"};
    }

    impl_->reclaimCompletedAndRetired();

    for (uint32_t i = 0U; i < static_cast<uint32_t>(impl_->voiceMeta.size()); ++i) {
        const auto s =
            static_cast<VoiceState>(impl_->sharedVoiceStates[i].load(std::memory_order_acquire));
        if (s == VoiceState::Idle) {
            VoiceSlotMeta& meta = impl_->voiceMeta[i];
            streamSlot->activeVoiceRefCount.fetch_add(1U, std::memory_order_acq_rel);
            meta.clipHandle = {};
            meta.busIndex = busIndex;
            meta.clipRefCount = nullptr;
            meta.streamRefCount = &streamSlot->activeVoiceRefCount;
            meta.stopRequested = false;
            impl_->sharedVoiceStates[i].store(static_cast<uint8_t>(VoiceState::Playing),
                                              std::memory_order_release);

            const AudioCommand cmd{
                .type = AudioCommandType::StartVoice,
                .slotIndex = i,
                .generation = meta.generation,
                .clipPtr = nullptr,
                .streamRingBuffer = &streamSlot->ringBuffer,
                .floatArg = std::clamp(volume, 0.0F, 4.0F),
                .floatArg2 = 1.0F,
                .u32Arg = busIndex,
                .u32Arg2 = streamSlot->metadata.sampleRateHz,
                .boolArg = streamSlot->loop.load(std::memory_order_relaxed),
            };
            if (!impl_->commandQueue.tryPush(cmd)) {
                impl_->releaseVoiceSlot(i);
                impl_->pushVoiceEvent(AudioVoiceEvent{
                    .type = AudioVoiceEventType::Error,
                    .voice = {},
                    .errorCode = ErrorCode::OutOfMemory,
                });
                return Error{.code = ErrorCode::OutOfMemory,
                             .message = "Audio command queue overflow"};
            }
            const AudioVoiceHandle handle{i, meta.generation};
            impl_->pushVoiceEvent(
                AudioVoiceEvent{.type = AudioVoiceEventType::Started, .voice = handle});
            return handle;
        }
    }

    impl_->pushVoiceEvent(AudioVoiceEvent{
        .type = AudioVoiceEventType::Error,
        .voice = {},
        .errorCode = ErrorCode::OutOfMemory,
    });
    return Error{.code = ErrorCode::OutOfMemory, .message = "Audio voice capacity exhausted"};
}

Result<void> AudioSystem::seekStream(AudioStreamHandle stream, uint64_t frameIndex) {
    if (!isInitialized() || impl_ == nullptr) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    impl_->assertOwnerThread();
    uint32_t streamIdx = 0U;
    AudioStreamSlot* s = impl_->resolveStream(stream, streamIdx);
    if (s == nullptr || s->decoder == nullptr) {
        return Error{.code = ErrorCode::HandleResolutionFailed,
                     .message = "Invalid or stale AudioStreamHandle"};
    }

    if (s->jobInFlight.load(std::memory_order_acquire) && impl_->jobSystem != nullptr &&
        s->activeJob.isValid()) {
        (void)impl_->jobSystem->wait(s->activeJob);
        (void)impl_->jobSystem->reclaim(s->activeJob);
        s->activeJob = JobHandle::invalid();
        s->jobInFlight.store(false, std::memory_order_release);
    }

    s->seekEpoch.fetch_add(1U, std::memory_order_acq_rel);
    auto seekRes = s->decoder->seekFrame(frameIndex);
    if (!seekRes.hasValue()) {
        return seekRes;
    }
    s->ringBuffer.requestConsumerFlushToWriteCursor();
    (void)refillStreamChunk(*s, s->seekEpoch.load(std::memory_order_acquire));
    return Result<void>::success();
}

AudioStreamInfo AudioSystem::getStreamInfo(AudioStreamHandle stream) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return AudioStreamInfo{};
    }
    uint32_t idx = 0U;
    const AudioStreamSlot* s = impl_->resolveStream(stream, idx);
    if (s == nullptr) {
        return AudioStreamInfo{};
    }
    return AudioStreamInfo{
        .sampleRateHz = s->metadata.sampleRateHz,
        .channels = s->metadata.channels,
        .totalFrames = s->metadata.frameCount,
        .durationSeconds = s->metadata.durationSeconds,
        .state = static_cast<AudioResourceState>(s->resourceState.load(std::memory_order_acquire)),
        .underrunCount = s->ringBuffer.getUnderrunCount(),
        .loop = s->loop.load(std::memory_order_relaxed),
        .valid = true,
    };
}

AudioResourceState AudioSystem::getStreamState(AudioStreamHandle stream) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return AudioResourceState::Unloaded;
    }
    if (!stream.isValid() || stream.index >= kMaxAudioStreams) {
        return AudioResourceState::Unloaded;
    }
    const AudioStreamSlot* s = impl_->streams[stream.index].get();
    if (s == nullptr || s->generation != stream.generation) {
        return AudioResourceState::Unloaded;
    }
    return static_cast<AudioResourceState>(s->resourceState.load(std::memory_order_acquire));
}

uint64_t AudioSystem::getStreamUnderrunCount(AudioStreamHandle stream) const noexcept {
    if (!isInitialized() || impl_ == nullptr) {
        return 0ULL;
    }
    uint32_t idx = 0U;
    const AudioStreamSlot* s = impl_->resolveStream(stream, idx);
    return (s != nullptr) ? s->ringBuffer.getUnderrunCount() : 0ULL;
}

} // namespace eng::audio
