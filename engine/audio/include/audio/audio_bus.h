/// @file audio_bus.h
/// @brief Audio mixer bus handles and descriptors for hierarchical routing.
///
/// Purpose:
/// Defines generational bus handles (`AudioBusHandle`) and configuration types for
/// hierarchical audio mixing (Master bus and user-defined sub-buses).

#pragma once

#include "core/generational_handle.h"

#include <cstdint>

namespace eng::audio {

/// Generational handle referencing an audio bus in `AudioSystem`.
using AudioBusHandle = GenerationalHandle;

/// Maximum number of simultaneous buses (index 0 is always the built-in Master bus).
inline constexpr uint32_t kMaxAudioBuses = 32U;

/// @struct AudioBusInfo
/// @brief Read-only snapshot of a mixer bus state.
struct AudioBusInfo {
    float gain{1.0F};
    bool muted{false};
    bool solo{false};
    bool active{true};
    bool valid{false};
    AudioBusHandle parentBus{};
};

} // namespace eng::audio
