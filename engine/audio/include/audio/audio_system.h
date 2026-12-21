/// @file audio_system.h
/// @brief Single authoritative engine audio subsystem coordinating backend lifecycle, clips, and
/// voices.
///
/// Purpose:
/// Owns the active AudioBackend instance, clip registry, and pre-allocated voice pool.
///
/// Architectural Role (Two-State Conductor):
/// Owned once by the engine runtime (independent of Mode A and Mode B). Mode transitions never
/// recreate, reset, or duplicate `AudioSystem` or its underlying backend.
///
/// Ownership and Lifetime:
/// Non-copyable, non-movable. Destructor guarantees orderly `shutdown()`.
///
/// Thread-safety:
/// - `AudioSystem` is a single-producer control object: all lifecycle, playback, mixer,
///   clip/cache, and stream control methods (`update`, `play*`, `stop*`, `pause*`, `resume*`,
///   `setVoice*`, `*Bus*`, `createStream`, `destroyStream`, `seekStream`, `loadClipFromFile`,
///   `setListener`, etc.) must be called from the owning simulation/control thread recorded at
///   `initialize()`. Debug builds enforce this via `ENG_ASSERT`; Release builds rely on this
///   documented contract.
/// - The real-time audio callback reads only lock-free SPSC queues and atomic state.
/// - Atomic telemetry (`getCallbackCount()`, `getDroppedCommandCount()`, `getActiveVoiceCount()`,
///   `getStreamUnderrunCount()`) is safe to read concurrently.

#pragma once

#include "audio/audio_backend.h"
#include "audio/audio_bus.h"
#include "audio/audio_clip.h"
#include "audio/audio_decoder.h"
#include "audio/audio_effect.h"
#include "audio/audio_resource.h"
#include "audio/audio_spatial.h"
#include "audio/audio_stream.h"
#include "audio/audio_types.h"
#include "audio/audio_voice.h"
#include "core/result.h"

#include <memory>
#include <span>
#include <string_view>

namespace eng {
class JobSystem;
} // namespace eng

namespace eng::audio {

/// @class AudioSystem
/// @brief Authoritative audio subsystem managing backend lifecycle, clips, and voices.
class AudioSystem {
public:
    AudioSystem() noexcept;
    ~AudioSystem() noexcept;

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;
    AudioSystem(AudioSystem&&) = delete;
    AudioSystem& operator=(AudioSystem&&) = delete;

    /// Initializes the audio subsystem using the backend strategy specified in `config`.
    [[nodiscard]] Result<void> initialize(const AudioConfig& config = {});

    /// Initializes the audio subsystem with an externally constructed backend instance.
    [[nodiscard]] Result<void> initializeWithBackend(std::unique_ptr<AudioBackend> backend,
                                                     const AudioConfig& config = {});

    /// Shuts down the active backend, clears clips/voices, and resets to `Uninitialized`.
    void shutdown() noexcept;

    /// Polls backend device events and reclaims retired clips/completed voices on the main thread.
    void update() noexcept;

    [[nodiscard]] AudioState getState() const noexcept { return state_; }

    [[nodiscard]] bool isInitialized() const noexcept {
        return state_ == AudioState::Initialized || state_ == AudioState::Suspended;
    }

    [[nodiscard]] const AudioConfig& getConfig() const noexcept { return config_; }
    [[nodiscard]] const AudioCapabilities& getCapabilities() const noexcept;
    [[nodiscard]] std::string_view getActiveBackendName() const noexcept;

    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept;

    [[nodiscard]] Result<void> suspend() noexcept;
    [[nodiscard]] Result<void> resume() noexcept;

    // -------------------------------------------------------------------------
    // Clip & Voice Management (Milestone 13B)
    // -------------------------------------------------------------------------

    /// Registers a decoded PCM clip and returns a generational handle.
    [[nodiscard]] Result<AudioClipHandle> createClip(const AudioClipDesc& desc);

    /// Marks a clip for destruction. If active voices still reference it, sample memory remains
    /// valid until those voices complete, then is reclaimed in `update()` or `shutdown()`.
    void destroyClip(AudioClipHandle handle) noexcept;

    /// Returns metadata for a registered clip (`valid == false` if stale/destroyed).
    [[nodiscard]] AudioClipInfo getClipInfo(AudioClipHandle handle) const noexcept;

    /// Allocates a voice from the pre-allocated pool and starts playback of `clip`.
    /// Returns `ErrorCode::OutOfMemory` if voice capacity is exhausted (no silent stealing).
    [[nodiscard]] Result<AudioVoiceHandle> playClip(AudioClipHandle clip, float volume = 1.0F,
                                                    float pitch = 1.0F, bool loop = false,
                                                    AudioBusHandle bus = {});

    [[nodiscard]] Result<void> pauseVoice(AudioVoiceHandle voice);
    [[nodiscard]] Result<void> resumeVoice(AudioVoiceHandle voice);
    [[nodiscard]] Result<void> stopVoice(AudioVoiceHandle voice);
    [[nodiscard]] Result<void> setVoiceVolume(AudioVoiceHandle voice, float volume);
    [[nodiscard]] Result<void> setVoicePitch(AudioVoiceHandle voice, float pitch);
    [[nodiscard]] Result<void> setVoiceLooping(AudioVoiceHandle voice, bool loop);

    [[nodiscard]] bool isVoiceActive(AudioVoiceHandle voice) const noexcept;
    [[nodiscard]] VoiceState getVoiceState(AudioVoiceHandle voice) const noexcept;
    [[nodiscard]] uint32_t getActiveVoiceCount() const noexcept;

    /// Drains up to `outEvents.size()` queued voice lifecycle events on the control thread.
    [[nodiscard]] size_t drainVoiceEvents(std::span<AudioVoiceEvent> outEvents) noexcept;

    /// Returns the number of voice lifecycle events dropped due to bounded ring overflow.
    [[nodiscard]] uint64_t getDroppedEventCount() const noexcept;

    void setMasterVolume(float volume) noexcept;
    [[nodiscard]] float getMasterVolume() const noexcept;

    // -------------------------------------------------------------------------
    // Spatial Audio (Milestone 13C)
    // -------------------------------------------------------------------------

    /// Sets the single active 3D audio listener.
    void setListener(const AudioListener& listener) noexcept;
    [[nodiscard]] const AudioListener& getListener() const noexcept;

    /// Updates spatial channel gains and Doppler pitch for an active voice via the SPSC queue.
    [[nodiscard]] Result<void> setVoiceSpatialParams(AudioVoiceHandle voice, float leftGain,
                                                     float rightGain, float dopplerPitchScale);

    // -------------------------------------------------------------------------
    // Audio Mixer: Buses, Routing & Effects (Milestone 13D)
    // -------------------------------------------------------------------------

    /// Returns the built-in Master bus handle (always valid while AudioSystem is initialized).
    [[nodiscard]] AudioBusHandle getMasterBus() const noexcept;

    /// Creates a user-defined audio bus routed to `parent` (defaults to Master if invalid).
    [[nodiscard]] Result<AudioBusHandle> createBus(std::string_view name,
                                                   AudioBusHandle parent = {});

    /// Destroys a user-defined bus, rerouting child buses and voices to its parent/Master.
    /// Rejects destroying the Master bus with `ErrorCode::InvalidArgument`.
    [[nodiscard]] Result<void> destroyBus(AudioBusHandle bus) noexcept;

    /// Changes a bus's parent routing. Rejects self-parenting and cycles with `InvalidArgument`.
    [[nodiscard]] Result<void> setBusParent(AudioBusHandle bus, AudioBusHandle parent) noexcept;

    [[nodiscard]] Result<void> setBusGain(AudioBusHandle bus, float gain) noexcept;
    [[nodiscard]] Result<void> setBusMuted(AudioBusHandle bus, bool muted) noexcept;
    [[nodiscard]] Result<void> setBusSolo(AudioBusHandle bus, bool solo) noexcept;
    [[nodiscard]] Result<void> setBusActive(AudioBusHandle bus, bool active) noexcept;
    [[nodiscard]] AudioBusInfo getBusInfo(AudioBusHandle bus) const noexcept;
    [[nodiscard]] std::string_view getBusName(AudioBusHandle bus) const noexcept;
    [[nodiscard]] bool isBusValid(AudioBusHandle bus) const noexcept;
    [[nodiscard]] AudioBusHandle findBusByName(std::string_view name) const noexcept;
    [[nodiscard]] uint32_t enumerateBuses(std::span<AudioBusHandle> outBuses) const noexcept;
    [[nodiscard]] AudioEffectParams getBusEffectParams(AudioBusHandle bus,
                                                       uint32_t slotIndex) const noexcept;
    [[nodiscard]] uint32_t
    enumerateActiveVoices(std::span<AudioVoiceDebugInfo> outVoices) const noexcept;

    /// Routes an active voice to `bus` (or Master if `bus` is default/invalid handle).
    [[nodiscard]] Result<void> setVoiceBus(AudioVoiceHandle voice, AudioBusHandle bus);

    /// Attaches an effect to the first free slot (`0..kMaxEffectsPerBus-1`) on `bus`.
    [[nodiscard]] Result<uint32_t> addBusEffect(AudioBusHandle bus,
                                                const AudioEffectParams& params);

    /// Updates parameters or enabled state for an existing effect slot on `bus`.
    [[nodiscard]] Result<void> setBusEffectParams(AudioBusHandle bus, uint32_t slotIndex,
                                                  const AudioEffectParams& params);

    /// Removes an effect from `slotIndex` on `bus`.
    [[nodiscard]] Result<void> removeBusEffect(AudioBusHandle bus, uint32_t slotIndex);

    // -------------------------------------------------------------------------
    // Preloaded Resource Cache & Streaming (Milestone 13E)
    // -------------------------------------------------------------------------

    /// Loads and caches a preloaded clip from disk (`filePath`), reusing an existing cached
    /// handle if present and evicting unreferenced LRU clips when over `budgetBytes`.
    [[nodiscard]] Result<AudioClipHandle> loadClipFromFile(std::string_view filePath);

    /// Unloads a cached preloaded clip by path (deferred if active voices still reference it).
    void unloadCachedClip(std::string_view filePath) noexcept;

    /// Sets the memory budget for cached preloaded clips + streaming buffers (default 64 MiB).
    void setResourceMemoryBudget(size_t budgetBytes) noexcept;

    /// Returns observable cache usage, hit/miss, and eviction statistics.
    [[nodiscard]] AudioCacheStats getCacheStats() const noexcept;

    /// Binds an optional `JobSystem` for asynchronous background stream decoding.
    /// If unbound, `AudioSystem::update()` decodes incrementally on the main thread.
    void bindJobSystem(JobSystem* jobSystem) noexcept;

    /// Opens an incremental audio stream from `desc.filePath` or `desc.memoryData`.
    [[nodiscard]] Result<AudioStreamHandle> createStream(const AudioStreamDesc& desc);

    /// Cancels and destroys a stream (deferred until any in-flight job and active voice finish).
    void destroyStream(AudioStreamHandle handle) noexcept;

    /// Starts playback of an open stream on the specified bus.
    [[nodiscard]] Result<AudioVoiceHandle> playStream(AudioStreamHandle stream, float volume = 1.0F,
                                                      AudioBusHandle bus = {});

    /// Seeks an open stream to `frameIndex` (waits for any in-flight decode job first).
    [[nodiscard]] Result<void> seekStream(AudioStreamHandle stream, uint64_t frameIndex);

    [[nodiscard]] AudioStreamInfo getStreamInfo(AudioStreamHandle stream) const noexcept;
    [[nodiscard]] AudioResourceState getStreamState(AudioStreamHandle stream) const noexcept;
    [[nodiscard]] uint64_t getStreamUnderrunCount(AudioStreamHandle stream) const noexcept;

    /// Deterministic offline/headless mixing helper: drains queued commands and mixes
    /// `frameCount` frames into `outSamples` (size must be >= `frameCount * channels`).
    void renderMixForTesting(float* outSamples, uint32_t frameCount, uint32_t channels) noexcept;

    /// Test seam: overrides the FNV-1a path hash function used by `loadClipFromFile` /
    /// `unloadCachedClip` to deterministically test hash-collision handling. Pass `nullptr` to
    /// restore the default FNV-1a hash.
    void setClipPathHashOverrideForTesting(uint64_t (*hashFn)(std::string_view) noexcept) noexcept;

    [[nodiscard]] uint64_t getDroppedCommandCount() const noexcept;
    [[nodiscard]] uint64_t getCallbackCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_{};
    std::unique_ptr<AudioBackend> backend_{};
    AudioConfig config_{};
    AudioState state_{AudioState::Uninitialized};
};

} // namespace eng::audio
