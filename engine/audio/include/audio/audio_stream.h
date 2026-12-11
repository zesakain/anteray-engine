/// @file audio_stream.h
/// @brief Streaming audio resource handles, descriptors, and metadata (Milestone 13E).

#pragma once

#include "audio/audio_resource.h"
#include "core/generational_handle.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace eng::audio {

/// Generational handle referencing a streaming audio resource in `AudioSystem`.
using AudioStreamHandle = GenerationalHandle;

/// @struct AudioStreamDesc
/// @brief Configuration for opening an incrementally decoded audio stream.
///
/// Provide either `filePath` (disk file) or `memoryData` (in-memory buffer whose lifetime
/// must outlive the stream).
struct AudioStreamDesc {
    std::string_view filePath{};
    std::span<const std::byte> memoryData{};
    uint32_t bufferFrames{16384};
    uint32_t refillThresholdFrames{4096};
    bool loop{false};
};

/// @struct AudioStreamInfo
/// @brief Read-only status and telemetry snapshot for an `AudioStreamHandle`.
struct AudioStreamInfo {
    uint32_t sampleRateHz{0};
    uint32_t channels{0};
    uint64_t totalFrames{0};
    float durationSeconds{0.0F};
    AudioResourceState state{AudioResourceState::Unloaded};
    uint64_t underrunCount{0};
    bool loop{false};
    bool valid{false};
};

} // namespace eng::audio
