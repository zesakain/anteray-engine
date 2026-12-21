/// @file audio_resource.h
/// @brief Audio resource modes, lifecycle states, and cache telemetry (Milestone 13E).

#pragma once

#include <cstddef>
#include <cstdint>

namespace eng::audio {

/// @enum AudioResourceMode
/// @brief Distinguishes resident preloaded clips from incrementally decoded streams.
enum class AudioResourceMode : uint8_t {
    Preloaded = 0,
    Streaming = 1,
};

/// @enum AudioResourceState
/// @brief Explicit lifecycle state of an audio resource or stream.
enum class AudioResourceState : uint8_t {
    Unloaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
    Cancelled = 4,
};

/// @struct AudioCacheStats
/// @brief Observable memory usage and hit/eviction telemetry for `AudioSystem` resources.
struct AudioCacheStats {
    uint32_t loadedClipCount{0};
    uint32_t activeStreamCount{0};
    size_t usedClipBytes{0};
    size_t usedStreamBufferBytes{0};
    size_t budgetBytes{64ULL * 1024ULL * 1024ULL};
    uint64_t evictionCount{0};
    uint64_t cacheHits{0};
    uint64_t cacheMisses{0};
};

} // namespace eng::audio
