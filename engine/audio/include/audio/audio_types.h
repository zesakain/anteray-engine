/// @file audio_types.h
/// @brief Core value types, configuration, capabilities, and validation for ANTERAY Audio.
///
/// Purpose:
/// Defines platform-independent and backend-agnostic types for configuring and inspecting the
/// engine audio subsystem without exposing third-party or OS-specific audio headers.
///
/// Ownership and Lifetime:
/// Pure value types and POD-like structs with zero dynamic heap allocations.
///
/// Thread-safety:
/// Immutable value types and thread-safe pure validation functions.
///
/// Cost:
/// Zero heap allocations; safe to pass by value or const reference.

#pragma once

#include "core/result.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace eng::audio {

/// @enum AudioBackendType
/// @brief Selects the audio backend implementation strategy.
enum class AudioBackendType : uint8_t {
    /// Automatic selection: chooses a platform hardware backend when available, or falls back
    /// to NullAudioBackend if `AudioConfig::allowNullFallback` is true.
    Auto = 0,

    /// Explicit headless Null backend (zero physical audio output).
    Null = 1,

    /// Explicit platform default hardware backend (fails if unavailable unless fallback is
    /// enabled).
    PlatformDefault = 2,
};

/// @enum AudioSampleFormat
/// @brief PCM sample representation supported by an audio backend.
enum class AudioSampleFormat : uint8_t {
    Unknown = 0,
    Int16 = 1,
    Float32 = 2,
};

/// @enum AudioState
/// @brief Explicit lifecycle state of the AudioSystem.
enum class AudioState : uint8_t {
    Uninitialized = 0,
    Initialized = 1,
    Suspended = 2,
    Failed = 3,
};

/// @struct AudioConfig
/// @brief Initialization parameters for the engine audio subsystem.
///
/// Units and ranges:
/// - `sampleRateHz`: [8000, 192000] Hz (default 48000 Hz).
/// - `channels`: [1, 8] output channels (default 2 = stereo).
/// - `bufferFrames`: [64, 8192] frames per audio callback period (default 512).
/// - `maxVoices`: [1, 4096] concurrent voice budget (default 64).
struct AudioConfig {
    AudioBackendType backendType{AudioBackendType::Auto};
    uint32_t sampleRateHz{48000};
    uint32_t channels{2};
    uint32_t bufferFrames{512};
    uint32_t maxVoices{64};
    bool allowNullFallback{true};
};

/// @struct AudioCapabilities
/// @brief Read-only capability report exposed by an initialized AudioBackend.
struct AudioCapabilities {
    std::string_view backendName{};
    AudioSampleFormat nativeFormat{AudioSampleFormat::Unknown};
    uint32_t nativeSampleRateHz{0};
    uint32_t nativeChannels{0};
    uint32_t actualBufferFrames{0};
    uint32_t maxConcurrentVoices{0};
    bool hasPhysicalOutput{false};
    bool supportsDeviceEnumeration{false};
    bool supportsHotPlug{false};
    bool supportsSpatialAudio{false};
    bool supportsStreaming{false};
    bool isHeadless{true};
};

/// @struct AudioDeviceInfo
/// @brief Fixed-size descriptor for a discovered audio output device.
///
/// Ownership and Lifetime:
/// Self-contained value type using a fixed character buffer; zero heap allocations.
struct AudioDeviceInfo {
    std::array<char, 128> name{};
    uint32_t deviceIndex{0};
    uint32_t defaultSampleRateHz{0};
    uint32_t maxChannels{0};
    bool isDefault{false};
};

/// Validates an AudioConfig against supported engine bounds.
///
/// Errors:
/// - `ErrorCode::InvalidArgument` if any numeric field is outside its valid range.
[[nodiscard]] constexpr Result<void> validateAudioConfig(const AudioConfig& config) noexcept {
    if (config.sampleRateHz < 8000U || config.sampleRateHz > 192000U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioConfig::sampleRateHz must be in [8000, 192000]"};
    }
    if (config.channels < 1U || config.channels > 8U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioConfig::channels must be in [1, 8]"};
    }
    if (config.bufferFrames < 64U || config.bufferFrames > 8192U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioConfig::bufferFrames must be in [64, 8192]"};
    }
    if (config.maxVoices < 1U || config.maxVoices > 4096U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioConfig::maxVoices must be in [1, 4096]"};
    }
    return Result<void>::success();
}

/// Converts an AudioState enum value to a human-readable string.
[[nodiscard]] constexpr std::string_view audioStateToString(AudioState state) noexcept {
    switch (state) {
    case AudioState::Uninitialized:
        return "Uninitialized";
    case AudioState::Initialized:
        return "Initialized";
    case AudioState::Suspended:
        return "Suspended";
    case AudioState::Failed:
        return "Failed";
    }
    return "Unknown";
}

} // namespace eng::audio
