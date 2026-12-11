/// @file audio_components.h
/// @brief Flecs ECS components and synchronization systems for ANTERAY Audio.
///
/// Purpose:
/// Integrates `eng::audio::AudioSystem` into the shared simulation `World` without coupling
/// `engine/audio` to Flecs or Lua. Provides lightweight POD-like components for listeners and
/// sources, deterministic active-listener selection, transform/velocity synchronization, and
/// automatic voice cleanup on entity destruction.
///
/// Ownership and Lifetime:
/// Components are value types stored in Flecs archetypes with zero owning raw pointers.
/// Active `AudioVoiceHandle`s are owned by `AudioSystem` and stopped automatically via
/// `flecs::OnRemove` observers when entities or components are destroyed.
///
/// Thread-safety:
/// Registered systems execute on the simulation/control thread under `SystemGroup::Continuous`
/// (preserving audio playback across Two-State Conductor A/B switches).
///
/// Cost:
/// Hot-path systems perform zero heap allocations and only emit spatial SPSC commands when
/// listener or source transforms/parameters change.

#pragma once

#include "audio/audio_bus.h"
#include "audio/audio_clip.h"
#include "audio/audio_spatial.h"
#include "audio/audio_voice.h"
#include "core/math.h"
#include "world/entity.h"
#include "world/system_group.h"
#include "world/world.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace eng::audio {
class AudioSystem;
} // namespace eng::audio

namespace eng::framework {

/// @struct AudioListenerComponent
/// @brief Marks an entity as an audio listener candidate in the shared World.
///
/// Selection Policy:
/// Among all enabled entities with `AudioListenerComponent::active == true`, the listener with
/// the highest `priority` is selected; ties are broken deterministically by lowest `EntityHandle`
/// id. If no active listener exists, `AudioSystem` is reset to a default origin listener.
struct AudioListenerComponent {
    bool active{true};
    int32_t priority{0};
    bool estimateVelocity{true};
    Vec3 previousPosition{0.0F, 0.0F, 0.0F};
    bool hasPreviousPosition{false};
};

/// @struct AudioSourceComponent
/// @brief ECS audio emitter associating an entity transform with bounded `AudioVoiceHandle`
/// playback.
struct AudioSourceComponent {
    std::array<char, 256> clipPath{};
    std::array<char, 64> busName{};

    audio::AudioClipHandle clipHandle{};
    audio::AudioVoiceHandle activeVoice{};
    audio::AudioBusHandle busHandle{};

    float volume{1.0F};
    float pitch{1.0F};
    bool loop{false};
    bool playOnStart{false};

    bool spatialized{true};
    audio::AttenuationModel attenuationModel{audio::AttenuationModel::InverseDistance};
    float referenceDistanceMeters{1.0F};
    float maxDistanceMeters{50.0F};
    float rolloffFactor{1.0F};
    bool dopplerEnabled{true};
    float dopplerFactor{1.0F};

    audio::PlaybackState playbackState{audio::PlaybackState::Stopped};
    bool enabled{true};
    bool playRequested{false};
    bool stopRequested{false};
    bool pauseRequested{false};
    bool hasStarted{false};
    bool clipLoadAttempted{false};

    Vec3 previousPosition{0.0F, 0.0F, 0.0F};
    bool hasPreviousPosition{false};
    bool spatialDirty{true};
    float lastSentVolume{1.0F};
    float lastSentPitch{1.0F};
    bool lastSentLoop{false};

    /// Assigns `clipPath` into the fixed buffer and resets `clipLoadAttempted`.
    void setClipPath(std::string_view path) noexcept {
        clipPath.fill('\0');
        const size_t n = std::min(path.size(), clipPath.size() - 1U);
        if (n > 0U) {
            std::memcpy(clipPath.data(), path.data(), n);
        }
        clipHandle = {};
        clipLoadAttempted = false;
    }

    /// Assigns `busName` into the fixed buffer and clears cached `busHandle`.
    void setBusName(std::string_view name) noexcept {
        busName.fill('\0');
        const size_t n = std::min(name.size(), busName.size() - 1U);
        if (n > 0U) {
            std::memcpy(busName.data(), name.data(), n);
        }
        busHandle = {};
    }
};

/// Registers `AudioListenerComponent` and `AudioSourceComponent` in the Flecs World.
void registerAudioComponents(world::World& world);

/// Registers audio listener/source sync systems and `OnRemove` cleanup observers.
///
/// Scheduling:
/// Systems run in `flecs::OnStore` (after `flecs::PreStore` hierarchy transform propagation)
/// under `group` (default `SystemGroup::Continuous`).
void registerAudioSystems(world::World& world, audio::AudioSystem& audioSystem,
                          world::SystemGroup group = world::SystemGroup::Continuous);

/// Deterministically selects the active `AudioListenerComponent` entity, or invalid handle if none.
[[nodiscard]] world::EntityHandle selectActiveAudioListener(world::World& world) noexcept;

} // namespace eng::framework
