/// @file audio_components.cpp
/// @brief Flecs ECS audio component registration, observers, and transform/playback sync systems.

#include "framework/audio_components.h"

#include "audio/audio_system.h"
#include "core/log.h"
#include "world/components.h"

#include <cmath>
#include <limits>

namespace eng::framework {
namespace {

[[nodiscard]] Transform resolveEntityWorldTransform(flecs::entity e) noexcept {
    if (const auto* wt = e.get<world::WorldTransformComponent>()) {
        return wt->worldTransform;
    }
    if (const auto* tc = e.get<world::TransformComponent>()) {
        return tc->transform;
    }
    return Transform{};
}

[[nodiscard]] Vec3 computeSafeVelocity(const Vec3& currentPos, const Vec3& prevPos, bool hasPrev,
                                       float dtSeconds) noexcept {
    if (!hasPrev || dtSeconds <= 1.0e-5F) {
        return Vec3{0.0F, 0.0F, 0.0F};
    }
    const float invDt = 1.0F / dtSeconds;
    const Vec3 vel{(currentPos.x - prevPos.x) * invDt, (currentPos.y - prevPos.y) * invDt,
                   (currentPos.z - prevPos.z) * invDt};
    if (!std::isfinite(vel.x) || !std::isfinite(vel.y) || !std::isfinite(vel.z)) {
        return Vec3{0.0F, 0.0F, 0.0F};
    }
    return vel;
}

[[nodiscard]] bool vec3NearlyEqual(const Vec3& a, const Vec3& b) noexcept {
    constexpr float kEps = 1.0e-5F;
    return std::abs(a.x - b.x) <= kEps && std::abs(a.y - b.y) <= kEps &&
           std::abs(a.z - b.z) <= kEps;
}

[[nodiscard]] bool listenerChanged(const audio::AudioListener& a,
                                   const audio::AudioListener& b) noexcept {
    return a.active != b.active || !vec3NearlyEqual(a.position, b.position) ||
           !vec3NearlyEqual(a.forward, b.forward) || !vec3NearlyEqual(a.up, b.up) ||
           !vec3NearlyEqual(a.velocity, b.velocity);
}

struct AudioListenerRuntimeState {
    audio::AudioListener lastListener{};
    bool listenerMovedSinceLastFrame{true};
};

} // namespace

void registerAudioComponents(world::World& world) {
    auto& ecs = world.getRawWorld();
    ecs.component<AudioListenerComponent>("AudioListenerComponent");
    ecs.component<AudioSourceComponent>("AudioSourceComponent");
    ecs.component<AudioListenerRuntimeState>("AudioListenerRuntimeState");
}

world::EntityHandle selectActiveAudioListener(world::World& world) noexcept {
    flecs::entity best{};
    int32_t bestPriority = std::numeric_limits<int32_t>::min();

    world.getRawWorld().each<const AudioListenerComponent>(
        [&best, &bestPriority](flecs::entity e, const AudioListenerComponent& lc) {
            if (!lc.active || !e.is_alive()) {
                return;
            }
            if (!best.is_valid() || lc.priority > bestPriority ||
                (lc.priority == bestPriority && e.id() < best.id())) {
                best = e;
                bestPriority = lc.priority;
            }
        });

    if (!best.is_valid()) {
        return world::EntityHandle{};
    }
    return world::EntityHandle{best.id()};
}

void registerAudioSystems(world::World& world, audio::AudioSystem& audioSystem,
                          world::SystemGroup group) {
    auto& ecs = world.getRawWorld();

    // Stop active voice immediately when AudioSourceComponent is removed or entity is destroyed.
    ecs.observer<AudioSourceComponent>()
        .event(flecs::OnRemove)
        .each([&audioSystem](flecs::iter& /*it*/, size_t /*index*/, AudioSourceComponent& src) {
            if (src.activeVoice.isValid() && audioSystem.isInitialized()) {
                (void)audioSystem.stopVoice(src.activeVoice);
            }
            src.activeVoice = {};
            src.playbackState = audio::PlaybackState::Stopped;
        });

    ecs.set<AudioListenerRuntimeState>({});

    // 1. Listener sync system (runs in OnStore after PreStore hierarchy transform sync).
    auto listenerSys =
        ecs.system<AudioListenerComponent>("AudioListenerSyncSystem")
            .kind(flecs::OnStore)
            .run([&world, &audioSystem](flecs::iter& it) {
                const float dt = it.delta_time();
                while (it.next()) {
                    // Drain iterator; we select deterministically across all active listeners.
                }

                if (!audioSystem.isInitialized()) {
                    return;
                }

                auto* syncState = world.getRawWorld().get_mut<AudioListenerRuntimeState>();
                if (syncState == nullptr) {
                    return;
                }

                const world::EntityHandle activeHandle = selectActiveAudioListener(world);
                audio::AudioListener nextListener{};

                if (activeHandle.isValid()) {
                    flecs::entity e = world.getRawWorld().entity(activeHandle.id);
                    if (auto* lc = e.get_mut<AudioListenerComponent>()) {
                        const Transform tr = resolveEntityWorldTransform(e);
                        const Vec3 vel =
                            lc->estimateVelocity
                                ? computeSafeVelocity(tr.position, lc->previousPosition,
                                                      lc->hasPreviousPosition, dt)
                                : Vec3{0.0F, 0.0F, 0.0F};
                        lc->previousPosition = tr.position;
                        lc->hasPreviousPosition = true;
                        nextListener = audio::AudioListener::fromTransform(tr, vel);
                        nextListener.active = true;
                    }
                }

                syncState->listenerMovedSinceLastFrame =
                    listenerChanged(syncState->lastListener, nextListener);
                if (syncState->listenerMovedSinceLastFrame) {
                    syncState->lastListener = nextListener;
                    audioSystem.setListener(nextListener);
                }
            });

    // 2. Source playback & spatial sync system (runs in OnStore after listener sync).
    auto sourceSys =
        ecs.system<AudioSourceComponent>("AudioSourceSyncSystem")
            .kind(flecs::OnStore)
            .each([&world, &audioSystem](flecs::iter& it, size_t index, AudioSourceComponent& src) {
                if (!audioSystem.isInitialized()) {
                    return;
                }

                const auto* syncState = world.getRawWorld().get<AudioListenerRuntimeState>();
                const bool listenerMoved =
                    (syncState != nullptr) ? syncState->listenerMovedSinceLastFrame : false;

                const float dt = it.delta_time();
                flecs::entity e = it.entity(index);

                if (!src.enabled) {
                    if (src.activeVoice.isValid()) {
                        (void)audioSystem.stopVoice(src.activeVoice);
                        src.activeVoice = {};
                    }
                    src.playbackState = audio::PlaybackState::Stopped;
                    return;
                }

                // Reconcile natural completion / retirement.
                if (src.activeVoice.isValid()) {
                    const auto vs = audioSystem.getVoiceState(src.activeVoice);
                    if (vs == audio::VoiceState::Idle || vs == audio::VoiceState::Retired) {
                        src.activeVoice = {};
                        src.playbackState = audio::PlaybackState::Stopped;
                    }
                }

                if (src.stopRequested) {
                    src.stopRequested = false;
                    src.playRequested = false;
                    src.pauseRequested = false;
                    if (src.activeVoice.isValid()) {
                        (void)audioSystem.stopVoice(src.activeVoice);
                        src.activeVoice = {};
                    }
                    src.playbackState = audio::PlaybackState::Stopped;
                    return;
                }

                if (src.pauseRequested) {
                    src.pauseRequested = false;
                    if (src.activeVoice.isValid() &&
                        src.playbackState == audio::PlaybackState::Playing) {
                        if (audioSystem.pauseVoice(src.activeVoice).hasValue()) {
                            src.playbackState = audio::PlaybackState::Paused;
                        }
                    }
                }

                if (src.playRequested || (src.playOnStart && !src.hasStarted)) {
                    src.playRequested = false;
                    src.hasStarted = true;

                    if (src.activeVoice.isValid() &&
                        src.playbackState == audio::PlaybackState::Paused) {
                        if (audioSystem.resumeVoice(src.activeVoice).hasValue()) {
                            src.playbackState = audio::PlaybackState::Playing;
                        }
                    } else {
                        if (!src.clipHandle.isValid() && src.clipPath[0] != '\0' &&
                            !src.clipLoadAttempted) {
                            src.clipLoadAttempted = true;
                            auto loadRes = audioSystem.loadClipFromFile(src.clipPath.data());
                            if (loadRes.hasValue()) {
                                src.clipHandle = loadRes.value();
                            } else {
                                ENG_LOG_WARN("Audio", "AudioSourceComponent failed to load clip");
                            }
                        }

                        if (!src.busHandle.isValid() && src.busName[0] != '\0') {
                            src.busHandle = audioSystem.findBusByName(src.busName.data());
                        }

                        if (src.clipHandle.isValid()) {
                            if (src.activeVoice.isValid()) {
                                (void)audioSystem.stopVoice(src.activeVoice);
                                src.activeVoice = {};
                            }
                            auto playRes = audioSystem.playClip(src.clipHandle, src.volume,
                                                                src.pitch, src.loop, src.busHandle);
                            if (playRes.hasValue()) {
                                src.activeVoice = playRes.value();
                                src.playbackState = audio::PlaybackState::Playing;
                                src.lastSentVolume = src.volume;
                                src.lastSentPitch = src.pitch;
                                src.lastSentLoop = src.loop;
                                src.spatialDirty = true;
                            }
                        }
                    }
                }

                if (!src.activeVoice.isValid() ||
                    src.playbackState == audio::PlaybackState::Stopped) {
                    return;
                }

                if (src.volume != src.lastSentVolume) {
                    (void)audioSystem.setVoiceVolume(src.activeVoice, src.volume);
                    src.lastSentVolume = src.volume;
                }
                if (src.pitch != src.lastSentPitch) {
                    (void)audioSystem.setVoicePitch(src.activeVoice, src.pitch);
                    src.lastSentPitch = src.pitch;
                }
                if (src.loop != src.lastSentLoop) {
                    (void)audioSystem.setVoiceLooping(src.activeVoice, src.loop);
                    src.lastSentLoop = src.loop;
                }

                const Transform tr = resolveEntityWorldTransform(e);
                const bool posChanged =
                    !src.hasPreviousPosition || !vec3NearlyEqual(tr.position, src.previousPosition);

                if (src.spatialDirty || posChanged || listenerMoved) {
                    if (src.spatialized) {
                        const Vec3 vel = computeSafeVelocity(tr.position, src.previousPosition,
                                                             src.hasPreviousPosition, dt);
                        audio::SpatialSourceConfig cfg{};
                        cfg.spatialized = true;
                        cfg.position = tr.position;
                        cfg.velocity = vel;
                        cfg.referenceDistanceMeters = src.referenceDistanceMeters;
                        cfg.maxDistanceMeters = src.maxDistanceMeters;
                        cfg.rolloffFactor = src.rolloffFactor;
                        cfg.attenuationModel = src.attenuationModel;
                        cfg.dopplerEnabled = src.dopplerEnabled;
                        cfg.dopplerFactor = src.dopplerFactor;
                        const auto eval =
                            audio::evaluateSpatialAudio(audioSystem.getListener(), cfg);
                        (void)audioSystem.setVoiceSpatialParams(
                            src.activeVoice, eval.leftGain, eval.rightGain, eval.dopplerPitchScale);
                    } else if (src.spatialDirty) {
                        (void)audioSystem.setVoiceSpatialParams(src.activeVoice, 1.0F, 1.0F, 1.0F);
                    }
                    src.spatialDirty = false;
                }

                src.previousPosition = tr.position;
                src.hasPreviousPosition = true;
            });

    world.registerSystem(group, listenerSys);
    world.registerSystem(group, sourceSys);
}

} // namespace eng::framework
