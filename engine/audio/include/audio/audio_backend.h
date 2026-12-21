/// @file audio_backend.h
/// @brief Abstract platform-independent audio backend interface.
///
/// Purpose:
/// Isolates OS and third-party audio APIs (e.g., WASAPI, ALSA, PulseAudio, PipeWire, or
/// cross-platform wrappers) behind a minimal lifecycle and capability interface.
///
/// Ownership and Lifetime:
/// Created by backend factories (such as `createNullAudioBackend()`) and owned via
/// `std::unique_ptr<AudioBackend>` by `AudioSystem`.
///
/// Thread-safety:
/// `initialize()`, `shutdown()`, `suspend()`, `resume()`, and `enumerateOutputDevices()` are
/// main-thread lifecycle operations. Future real-time audio callbacks (Phase 13B+) must remain
/// strictly internal to the backend implementation and obey real-time safety rules.
///
/// Cost:
/// Cold-path lifecycle interface; zero allocations in `getCapabilities()` and `getBackendName()`.

#pragma once

#include "audio/audio_types.h"
#include "core/result.h"

#include <memory>
#include <span>
#include <string_view>

namespace eng::audio {

/// Real-time audio render callback invoked by the backend to fill `outSamples`.
///
/// Contract (Real-Time Safety):
/// - `outSamples` is a pre-allocated interleaved Float32 buffer of `frameCount * channels` floats.
/// - Must perform zero heap allocations, zero blocking locks, zero I/O, zero logging, and zero
///   ECS/script calls.
using AudioRenderCallback = void (*)(void* userData, float* outSamples, uint32_t frameCount,
                                     uint32_t channels) noexcept;

/// @class AudioBackend
/// @brief Abstract backend interface for audio device initialization and capability reporting.
class AudioBackend {
public:
    virtual ~AudioBackend() = default;

    /// Initializes the backend with a validated AudioConfig.
    ///
    /// Contract:
    /// - Must not be called if already initialized (returns `ErrorCode::InvalidState`).
    /// - On failure, backend must remain in a clean uninitialized state.
    [[nodiscard]] virtual Result<void> initialize(const AudioConfig& config) = 0;

    /// Shuts down the backend and releases any OS/device resources.
    ///
    /// Contract: Idempotent; safe to call multiple times or when uninitialized.
    virtual void shutdown() noexcept = 0;

    /// Returns true if the backend is currently initialized (including while suspended).
    [[nodiscard]] virtual bool isInitialized() const noexcept = 0;

    /// Returns accurate capabilities of this backend.
    [[nodiscard]] virtual const AudioCapabilities& getCapabilities() const noexcept = 0;

    /// Sample rate of the Float32 frames requested from the render callback, in Hz.
    /// Backends with an intermediate stream must report its input rate, not the device rate.
    /// A zero rate means it is unknown; AudioSystem then uses the requested configuration.
    [[nodiscard]] virtual uint32_t getRenderSampleRateHz() const noexcept {
        return getCapabilities().nativeSampleRateHz;
    }

    /// Returns the human-readable backend identifier (e.g. "NullAudio", "SDL3").
    [[nodiscard]] virtual std::string_view getBackendName() const noexcept = 0;

    /// Populates `outDevices` with available output devices without heap allocation.
    ///
    /// @return Total number of output devices written into `outDevices` (0 in Null backend).
    [[nodiscard]] virtual uint32_t
    enumerateOutputDevices(std::span<AudioDeviceInfo> outDevices) const noexcept = 0;

    /// Registers the real-time render callback invoked on the audio thread (or test harness).
    /// Must be called before `resume()` or while initialized; passing `nullptr` clears it.
    virtual void setRenderCallback(AudioRenderCallback callback, void* userData) noexcept = 0;

    /// Polls backend-specific device hot-plug / disconnect / format-change events on main thread.
    /// Returns true if device state changed or recovery was performed.
    [[nodiscard]] virtual bool pollDeviceEvents() noexcept { return false; }

    /// Suspends hardware output (e.g. OS focus loss) without destroying persistent audio state.
    [[nodiscard]] virtual Result<void> suspend() noexcept = 0;

    /// Resumes previously suspended hardware output.
    [[nodiscard]] virtual Result<void> resume() noexcept = 0;
};

/// Creates the headless NullAudioBackend instance.
///
/// Ownership and Lifetime: Caller owns the returned `std::unique_ptr<AudioBackend>`.
[[nodiscard]] std::unique_ptr<AudioBackend> createNullAudioBackend();

/// Creates the SDL3 hardware AudioBackend instance.
///
/// Ownership and Lifetime: Caller owns the returned `std::unique_ptr<AudioBackend>`.
[[nodiscard]] std::unique_ptr<AudioBackend> createSdlAudioBackend();

} // namespace eng::audio
