/// @file audio_command_queue.h
/// @brief Bounded, lock-free Single-Producer Single-Consumer (SPSC) audio command ring buffer.
///
/// Purpose:
/// Transfers playback and mixer control commands from the main simulation thread (single producer)
/// to the real-time audio callback thread (single consumer) without mutexes or heap allocations.

#pragma once

#include "audio/audio_effect.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace eng::audio {

class AudioClip;
class AudioSampleRingBuffer;

/// @enum AudioCommandType
/// @brief Real-time audio thread command opcodes.
enum class AudioCommandType : uint8_t {
    StartVoice = 0,
    StopVoice = 1,
    PauseVoice = 2,
    ResumeVoice = 3,
    SetVoiceVolume = 4,
    SetVoicePitch = 5,
    SetVoiceLooping = 6,
    SetMasterVolume = 7,
    SetVoiceSpatial = 8,
    SetVoiceBus = 9,
    ConfigureBus = 10,
    SetBusEffect = 11,
};

/// @struct AudioCommand
/// @brief Fixed-size POD command transferred over the SPSC queue.
struct AudioCommand {
    AudioCommandType type{AudioCommandType::StopVoice};
    uint32_t slotIndex{0};
    uint32_t generation{0};
    const AudioClip* clipPtr{nullptr};
    AudioSampleRingBuffer* streamRingBuffer{nullptr};
    float floatArg{1.0F};
    float floatArg2{1.0F};
    float floatArg3{1.0F};
    uint32_t u32Arg{0};
    uint32_t u32Arg2{0};
    bool boolArg{false};
    bool boolArg2{false};
    AudioEffectType effectType{AudioEffectType::None};
};

/// @class AudioCommandQueue
/// @brief Fixed-capacity lock-free SPSC ring buffer.
template <size_t Capacity = 512U> class AudioCommandQueue {
    static_assert(Capacity >= 16U && (Capacity & (Capacity - 1U)) == 0U,
                  "AudioCommandQueue Capacity must be a power of two >= 16");

public:
    AudioCommandQueue() noexcept = default;

    /// Resets queue indices and counters (must only be called when no consumer is running).
    void reset() noexcept {
        head_.store(0U, std::memory_order_relaxed);
        tail_.store(0U, std::memory_order_relaxed);
        droppedCount_.store(0U, std::memory_order_relaxed);
    }

    /// Producer-only (main thread): pushes a command without blocking.
    /// Returns false if queue is full and increments `droppedCount_`.
    [[nodiscard]] bool tryPush(const AudioCommand& cmd) noexcept {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t nextHead = (head + 1U) & kMask;
        if (nextHead == tail_.load(std::memory_order_acquire)) {
            droppedCount_.fetch_add(1U, std::memory_order_relaxed);
            return false;
        }
        buffer_[head] = cmd;
        head_.store(nextHead, std::memory_order_release);
        return true;
    }

    /// Consumer-only (audio thread): pops a command without blocking.
    [[nodiscard]] bool tryPop(AudioCommand& outCmd) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        outCmd = buffer_[tail];
        tail_.store((tail + 1U) & kMask, std::memory_order_release);
        return true;
    }

    [[nodiscard]] uint64_t getDroppedCount() const noexcept {
        return droppedCount_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] size_t sizeApprox() const noexcept {
        const size_t head = head_.load(std::memory_order_acquire);
        const size_t tail = tail_.load(std::memory_order_acquire);
        return (head - tail) & kMask;
    }

private:
    static constexpr size_t kMask = Capacity - 1U;

    alignas(64) std::atomic<size_t> head_{0U};
    alignas(64) std::atomic<size_t> tail_{0U};
    std::atomic<uint64_t> droppedCount_{0U};
    std::array<AudioCommand, Capacity> buffer_{};
};

} // namespace eng::audio
