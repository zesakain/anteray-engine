/// @file audio_system.h
/// @brief Single authoritative engine audio subsystem coordinating backend lifecycle.
///
/// Purpose:
/// Owns the active AudioBackend instance and exposes explicit initialization, shutdown,
/// suspend/resume, configuration validation, and capability queries to the engine runtime.
///
/// Architectural Role (Two-State Conductor):
/// Owned once by the engine runtime (independent of Mode A and Mode B). Mode transitions never
/// recreate, reset, or duplicate `AudioSystem` or its underlying backend.
///
/// Ownership and Lifetime:
/// Owned by the application runtime via `std::unique_ptr<AudioSystem>` or stack value.
/// Destructor guarantees orderly `shutdown()`.
///
/// Thread-safety:
/// Main-thread lifecycle API. Does not spawn ad-hoc `std::thread` instances.
///
/// Cost:
/// Cold-path initialization/shutdown only. State and capability accessors perform zero
/// allocations.

#pragma once

#include "audio/audio_backend.h"
#include "audio/audio_types.h"
#include "core/result.h"

#include <memory>
#include <span>
#include <string_view>

namespace eng::audio {

/// @class AudioSystem
/// @brief Authoritative audio subsystem managing backend lifecycle and capabilities.
class AudioSystem {
public:
    AudioSystem() noexcept = default;
    ~AudioSystem() noexcept;

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;
    AudioSystem(AudioSystem&&) noexcept = default;
    AudioSystem& operator=(AudioSystem&&) noexcept = default;

    /// Initializes the audio subsystem using the backend strategy specified in `config`.
    ///
    /// Contract:
    /// - Validates `config` before touching any backend.
    /// - If `isInitialized()` is true, returns `ErrorCode::InvalidState`.
    /// - In Milestone 13A, only `NullAudioBackend` is compiled. `AudioBackendType::Auto` falls
    ///   back to Null when `allowNullFallback` is true; otherwise returns
    ///   `ErrorCode::NotSupported`.
    [[nodiscard]] Result<void> initialize(const AudioConfig& config = {});

    /// Initializes the audio subsystem with an externally constructed backend instance.
    ///
    /// Useful for dependency injection and deterministic failure testing without hardware.
    /// Errors:
    /// - `ErrorCode::InvalidArgument` if `backend` is null or `config` is invalid.
    /// - `ErrorCode::InvalidState` if already initialized.
    /// - Propagates any backend `initialize()` error and transitions state to `AudioState::Failed`.
    [[nodiscard]] Result<void> initializeWithBackend(std::unique_ptr<AudioBackend> backend,
                                                     const AudioConfig& config = {});

    /// Shuts down the active backend and resets AudioSystem to `AudioState::Uninitialized`.
    ///
    /// Contract: Idempotent; safe to call multiple times or after a failed initialization.
    void shutdown() noexcept;

    /// Returns the current lifecycle state of the AudioSystem.
    [[nodiscard]] AudioState getState() const noexcept { return state_; }

    /// Returns true if the AudioSystem is initialized (active or suspended).
    [[nodiscard]] bool isInitialized() const noexcept {
        return state_ == AudioState::Initialized || state_ == AudioState::Suspended;
    }

    /// Returns the configuration used to initialize the AudioSystem.
    [[nodiscard]] const AudioConfig& getConfig() const noexcept { return config_; }

    /// Returns the active backend's reported capabilities, or default headless capabilities if
    /// uninitialized.
    [[nodiscard]] const AudioCapabilities& getCapabilities() const noexcept;

    /// Returns the active backend's name, or `"None"` if uninitialized.
    [[nodiscard]] std::string_view getActiveBackendName() const noexcept;

    /// Populates `outDevices` with available output devices without heap allocation.
    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept;

    /// Suspends audio output (e.g., OS focus loss) without destroying persistent state.
    [[nodiscard]] Result<void> suspend() noexcept;

    /// Resumes suspended audio output.
    [[nodiscard]] Result<void> resume() noexcept;

private:
    std::unique_ptr<AudioBackend> backend_{};
    AudioConfig config_{};
    AudioState state_{AudioState::Uninitialized};
};

} // namespace eng::audio
