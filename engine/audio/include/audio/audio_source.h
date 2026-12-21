/// @file audio_source.h
/// @brief Playback control emitter associating an AudioClip with bounded AudioVoice playback.
///
/// Purpose:
/// Separates playback control (`AudioSource`) from sample data (`AudioClip`) and active mixing
/// instances (`AudioVoice`). One `AudioSource` owns at most one active `AudioVoiceHandle` at a
/// time.
///
/// Ownership and Lifetime:
/// - Non-owning pointer to `AudioSystem*` (must outlive `AudioSource` if bound).
/// - Destructor automatically stops any active voice owned by this source without blocking.
///
/// Thread-safety:
/// Main thread only.

#pragma once

#include "audio/audio_bus.h"
#include "audio/audio_clip.h"
#include "audio/audio_spatial.h"
#include "audio/audio_voice.h"
#include "core/result.h"

namespace eng::audio {

class AudioSystem;

/// @class AudioSource
/// @brief High-level playback emitter controlling a single active voice.
class AudioSource {
public:
    AudioSource() noexcept = default;
    explicit AudioSource(AudioSystem* audioSystem) noexcept;
    ~AudioSource() noexcept;

    AudioSource(const AudioSource&) = delete;
    AudioSource& operator=(const AudioSource&) = delete;
    AudioSource(AudioSource&& other) noexcept;
    AudioSource& operator=(AudioSource&& other) noexcept;

    /// Binds this source to an `AudioSystem`. Stops any previously active voice first.
    void bind(AudioSystem* audioSystem) noexcept;

    /// Assigns an `AudioClipHandle`. If currently playing or paused, stops the active voice first.
    void setClip(AudioClipHandle clip) noexcept;

    /// Starts playback of the assigned clip.
    ///
    /// Contract:
    /// - If already playing or paused, stops the previous voice before allocating a new one
    ///   (guarantees one active voice per `AudioSource`).
    /// - Returns `ErrorCode::InvalidState` if unbound or `AudioSystem` is not initialized.
    /// - Returns `ErrorCode::InvalidArgument` if clip is invalid.
    /// - Returns `ErrorCode::OutOfMemory` if voice capacity is exhausted.
    [[nodiscard]] Result<void> play();

    /// Pauses active playback, preserving cursor position.
    [[nodiscard]] Result<void> pause();

    /// Resumes paused playback.
    [[nodiscard]] Result<void> resume();

    /// Stops playback and releases the associated voice.
    void stop() noexcept;

    /// Sets linear gain (`>= 0.0F`, clamped to `[0.0F, 4.0F]`).
    void setVolume(float volume) noexcept;

    /// Sets playback pitch/rate multiplier (clamped to `[0.1F, 4.0F]`).
    void setPitch(float pitch) noexcept;

    /// Enables or disables looping.
    void setLooping(bool loop) noexcept;

    /// Routes this source to an audio bus (defaults to Master if invalid/default handle).
    void setBus(AudioBusHandle bus) noexcept;
    [[nodiscard]] AudioBusHandle getBus() const noexcept { return bus_; }

    /// Configures 3D spatialization, attenuation, and Doppler parameters.
    void setSpatialConfig(const SpatialSourceConfig& spatial) noexcept;
    void setSpatialized(bool enabled) noexcept;
    void setPosition(const Vec3& position) noexcept;
    void setVelocity(const Vec3& velocity) noexcept;

    /// Snapshots world-space transform and velocity into this source and updates active voice
    /// spatial parameters if playing.
    void syncFromTransform(const Transform& worldTransform,
                           const Vec3& velocityMetersPerSec = {}) noexcept;

    /// Re-evaluates spatial gains and Doppler pitch against the bound `AudioSystem` listener.
    void updateSpatial() noexcept;

    [[nodiscard]] PlaybackState getState() const noexcept;
    [[nodiscard]] AudioClipHandle getClip() const noexcept { return clip_; }
    [[nodiscard]] AudioVoiceHandle getActiveVoice() const noexcept { return activeVoice_; }
    [[nodiscard]] float getVolume() const noexcept { return volume_; }
    [[nodiscard]] float getPitch() const noexcept { return pitch_; }
    [[nodiscard]] bool isLooping() const noexcept { return loop_; }
    [[nodiscard]] const SpatialSourceConfig& getSpatialConfig() const noexcept { return spatial_; }

private:
    AudioSystem* audioSystem_{nullptr};
    AudioClipHandle clip_{};
    AudioVoiceHandle activeVoice_{};
    AudioBusHandle bus_{};
    float volume_{1.0F};
    float pitch_{1.0F};
    bool loop_{false};
    PlaybackState state_{PlaybackState::Stopped};
    SpatialSourceConfig spatial_{};
};

} // namespace eng::audio
