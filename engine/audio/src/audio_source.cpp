/// @file audio_source.cpp
/// @brief AudioSource playback controller implementation.

#include "audio/audio_source.h"

#include "audio/audio_system.h"

#include <algorithm>

namespace eng::audio {

AudioSource::AudioSource(AudioSystem* audioSystem) noexcept : audioSystem_(audioSystem) {}

AudioSource::~AudioSource() noexcept {
    stop();
}

AudioSource::AudioSource(AudioSource&& other) noexcept
    : audioSystem_(other.audioSystem_), clip_(other.clip_), activeVoice_(other.activeVoice_),
      bus_(other.bus_), volume_(other.volume_), pitch_(other.pitch_), loop_(other.loop_),
      state_(other.state_), spatial_(other.spatial_) {
    other.audioSystem_ = nullptr;
    other.clip_ = {};
    other.activeVoice_ = {};
    other.state_ = PlaybackState::Stopped;
}

AudioSource& AudioSource::operator=(AudioSource&& other) noexcept {
    if (this != &other) {
        stop();
        audioSystem_ = other.audioSystem_;
        clip_ = other.clip_;
        activeVoice_ = other.activeVoice_;
        volume_ = other.volume_;
        pitch_ = other.pitch_;
        loop_ = other.loop_;
        state_ = other.state_;
        bus_ = other.bus_;
        spatial_ = other.spatial_;

        other.audioSystem_ = nullptr;
        other.clip_ = {};
        other.activeVoice_ = {};
        other.state_ = PlaybackState::Stopped;
    }
    return *this;
}

void AudioSource::bind(AudioSystem* audioSystem) noexcept {
    if (audioSystem_ != audioSystem) {
        stop();
        audioSystem_ = audioSystem;
    }
}

void AudioSource::setClip(AudioClipHandle clip) noexcept {
    if (state_ != PlaybackState::Stopped) {
        stop();
    }
    clip_ = clip;
}

Result<void> AudioSource::play() {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSource::play requires an initialized AudioSystem"};
    }
    if (!clip_.isValid()) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioSource::play requires a valid AudioClipHandle"};
    }

    if (activeVoice_.isValid()) {
        (void)audioSystem_->stopVoice(activeVoice_);
        activeVoice_ = {};
    }

    auto voiceRes = audioSystem_->playClip(clip_, volume_, pitch_, loop_, bus_);
    if (!voiceRes.hasValue()) {
        state_ = PlaybackState::Stopped;
        return voiceRes.error();
    }

    activeVoice_ = voiceRes.value();
    state_ = PlaybackState::Playing;
    if (spatial_.spatialized) {
        updateSpatial();
    }
    return Result<void>::success();
}

Result<void> AudioSource::pause() {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSource::pause requires an initialized AudioSystem"};
    }
    if (state_ == PlaybackState::Paused) {
        return Result<void>::success();
    }
    if (state_ != PlaybackState::Playing || !activeVoice_.isValid()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSource::pause called when not playing"};
    }
    auto res = audioSystem_->pauseVoice(activeVoice_);
    if (!res.hasValue()) {
        return res;
    }
    state_ = PlaybackState::Paused;
    return Result<void>::success();
}

Result<void> AudioSource::resume() {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSource::resume requires an initialized AudioSystem"};
    }
    if (state_ == PlaybackState::Playing) {
        return Result<void>::success();
    }
    if (state_ != PlaybackState::Paused || !activeVoice_.isValid()) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "AudioSource::resume called when not paused"};
    }
    auto res = audioSystem_->resumeVoice(activeVoice_);
    if (!res.hasValue()) {
        return res;
    }
    state_ = PlaybackState::Playing;
    return Result<void>::success();
}

void AudioSource::stop() noexcept {
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && activeVoice_.isValid()) {
        (void)audioSystem_->stopVoice(activeVoice_);
    }
    activeVoice_ = {};
    state_ = PlaybackState::Stopped;
}

void AudioSource::setVolume(float volume) noexcept {
    volume_ = std::clamp(volume, 0.0F, 4.0F);
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && activeVoice_.isValid()) {
        (void)audioSystem_->setVoiceVolume(activeVoice_, volume_);
    }
}

void AudioSource::setPitch(float pitch) noexcept {
    pitch_ = std::clamp(pitch, 0.1F, 4.0F);
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && activeVoice_.isValid()) {
        (void)audioSystem_->setVoicePitch(activeVoice_, pitch_);
    }
}

void AudioSource::setLooping(bool loop) noexcept {
    loop_ = loop;
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && activeVoice_.isValid()) {
        (void)audioSystem_->setVoiceLooping(activeVoice_, loop_);
    }
}

void AudioSource::setBus(AudioBusHandle bus) noexcept {
    bus_ = bus;
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && activeVoice_.isValid()) {
        (void)audioSystem_->setVoiceBus(activeVoice_, bus_);
    }
}

void AudioSource::setSpatialConfig(const SpatialSourceConfig& spatial) noexcept {
    spatial_ = spatial;
    updateSpatial();
}

void AudioSource::setSpatialized(bool enabled) noexcept {
    spatial_.spatialized = enabled;
    updateSpatial();
}

void AudioSource::setPosition(const Vec3& position) noexcept {
    spatial_.position = position;
    updateSpatial();
}

void AudioSource::setVelocity(const Vec3& velocity) noexcept {
    spatial_.velocity = velocity;
    updateSpatial();
}

void AudioSource::syncFromTransform(const Transform& worldTransform,
                                    const Vec3& velocityMetersPerSec) noexcept {
    spatial_.position = worldTransform.position;
    spatial_.velocity = velocityMetersPerSec;
    updateSpatial();
}

void AudioSource::updateSpatial() noexcept {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized() || !activeVoice_.isValid()) {
        return;
    }
    const SpatialEvalResult eval = evaluateSpatialAudio(audioSystem_->getListener(), spatial_);
    (void)audioSystem_->setVoiceSpatialParams(activeVoice_, eval.leftGain, eval.rightGain,
                                              eval.dopplerPitchScale);
}

PlaybackState AudioSource::getState() const noexcept {
    if (state_ == PlaybackState::Playing && audioSystem_ != nullptr && activeVoice_.isValid()) {
        if (!audioSystem_->isVoiceActive(activeVoice_)) {
            return PlaybackState::Stopped;
        }
    }
    return state_;
}

} // namespace eng::audio
