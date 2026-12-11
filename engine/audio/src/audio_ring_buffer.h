/// @file audio_ring_buffer.h
/// @brief Lock-free Single-Producer Single-Consumer (SPSC) PCM frame ring buffer.
///
/// Purpose:
/// Decouples background/main-thread incremental decoding (single producer) from the real-time
/// audio render callback (single consumer) with zero heap allocations and zero blocking locks.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace eng::audio {

/// @class AudioSampleRingBuffer
/// @brief Fixed-capacity SPSC ring buffer storing interleaved Float32 PCM frames.
class AudioSampleRingBuffer {
public:
    AudioSampleRingBuffer() noexcept = default;

    /// Allocates backing storage for `capacityFrames * channels` Float32 samples.
    /// Must only be called during stream initialization outside the audio callback.
    void initialize(uint32_t capacityFrames, uint32_t channels) {
        capacityFrames_ = std::max(64U, capacityFrames);
        channels_ = std::clamp(channels, 1U, 8U);
        storage_.assign(static_cast<size_t>(capacityFrames_) * channels_, 0.0F);
        reset();
    }

    void reset() noexcept {
        writeFrame_.store(0ULL, std::memory_order_relaxed);
        readFrame_.store(0ULL, std::memory_order_relaxed);
        pendingFlushTargetFrame_.store(0ULL, std::memory_order_relaxed);
        flushEpoch_.store(0U, std::memory_order_relaxed);
        underrunCount_.store(0ULL, std::memory_order_relaxed);
        endOfStream_.store(false, std::memory_order_relaxed);
    }

    /// Producer-only (control thread during seek): marks all currently buffered frames up to
    /// `writeFrame_` as discarded so the consumer skips them without the producer mutating
    /// `readFrame_`.
    void requestConsumerFlushToWriteCursor() noexcept {
        const uint64_t w = writeFrame_.load(std::memory_order_relaxed);
        pendingFlushTargetFrame_.store(w, std::memory_order_release);
        flushEpoch_.fetch_add(1U, std::memory_order_release);
        endOfStream_.store(false, std::memory_order_release);
    }

    [[nodiscard]] uint32_t getFlushEpoch() const noexcept {
        return flushEpoch_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint32_t getCapacityFrames() const noexcept { return capacityFrames_; }
    [[nodiscard]] uint32_t getChannels() const noexcept { return channels_; }

    [[nodiscard]] uint32_t availableToRead() const noexcept {
        const uint64_t w = writeFrame_.load(std::memory_order_acquire);
        const uint64_t r = readFrame_.load(std::memory_order_relaxed);
        return (w >= r) ? static_cast<uint32_t>(w - r) : 0U;
    }

    [[nodiscard]] uint32_t availableToWrite() const noexcept {
        const uint64_t w = writeFrame_.load(std::memory_order_relaxed);
        const uint64_t r = readFrame_.load(std::memory_order_acquire);
        const uint64_t used = (w >= r) ? (w - r) : 0ULL;
        return (used < capacityFrames_) ? (capacityFrames_ - static_cast<uint32_t>(used)) : 0U;
    }

    /// Producer-only: writes up to `frameCount` interleaved frames without overwriting unread data.
    [[nodiscard]] uint32_t writeFrames(const float* srcInterleaved, uint32_t frameCount) noexcept {
        if (srcInterleaved == nullptr || frameCount == 0U || capacityFrames_ == 0U) {
            return 0U;
        }
        const uint64_t w = writeFrame_.load(std::memory_order_relaxed);
        const uint64_t r = readFrame_.load(std::memory_order_acquire);
        const uint32_t freeFrames =
            (w - r < capacityFrames_) ? (capacityFrames_ - static_cast<uint32_t>(w - r)) : 0U;
        const uint32_t toWrite = std::min(frameCount, freeFrames);
        if (toWrite == 0U) {
            return 0U;
        }

        const uint32_t writeIdx = static_cast<uint32_t>(w % capacityFrames_);
        const uint32_t firstPart = std::min(toWrite, capacityFrames_ - writeIdx);
        const uint32_t secondPart = toWrite - firstPart;

        std::memcpy(storage_.data() + (static_cast<size_t>(writeIdx) * channels_), srcInterleaved,
                    static_cast<size_t>(firstPart) * channels_ * sizeof(float));
        if (secondPart > 0U) {
            std::memcpy(storage_.data(),
                        srcInterleaved + (static_cast<size_t>(firstPart) * channels_),
                        static_cast<size_t>(secondPart) * channels_ * sizeof(float));
        }

        writeFrame_.store(w + toWrite, std::memory_order_release);
        return toWrite;
    }

    /// Consumer-only (audio thread): reads up to `frameCount` frames into `dstInterleaved`.
    /// Zero-fills any shortfall and increments `underrunCount_` if `!isEndOfStream()`.
    [[nodiscard]] uint32_t readFrames(float* dstInterleaved, uint32_t frameCount,
                                      bool& outUnderrun) noexcept {
        outUnderrun = false;
        if (dstInterleaved == nullptr || frameCount == 0U || capacityFrames_ == 0U) {
            return 0U;
        }
        uint64_t r = readFrame_.load(std::memory_order_relaxed);
        const uint64_t flushTarget = pendingFlushTargetFrame_.load(std::memory_order_acquire);
        if (r < flushTarget) {
            r = flushTarget;
            readFrame_.store(r, std::memory_order_release);
        }
        const uint64_t w = writeFrame_.load(std::memory_order_acquire);
        const uint32_t avail = (w >= r) ? static_cast<uint32_t>(w - r) : 0U;
        const uint32_t toRead = std::min(frameCount, avail);

        if (toRead > 0U) {
            const uint32_t readIdx = static_cast<uint32_t>(r % capacityFrames_);
            const uint32_t firstPart = std::min(toRead, capacityFrames_ - readIdx);
            const uint32_t secondPart = toRead - firstPart;

            std::memcpy(dstInterleaved,
                        storage_.data() + (static_cast<size_t>(readIdx) * channels_),
                        static_cast<size_t>(firstPart) * channels_ * sizeof(float));
            if (secondPart > 0U) {
                std::memcpy(dstInterleaved + (static_cast<size_t>(firstPart) * channels_),
                            storage_.data(),
                            static_cast<size_t>(secondPart) * channels_ * sizeof(float));
            }
            readFrame_.store(r + toRead, std::memory_order_release);
        }

        if (toRead < frameCount) {
            const size_t zeroSamples = static_cast<size_t>(frameCount - toRead) * channels_;
            std::fill_n(dstInterleaved + (static_cast<size_t>(toRead) * channels_), zeroSamples,
                        0.0F);
            if (!endOfStream_.load(std::memory_order_acquire)) {
                underrunCount_.fetch_add(1ULL, std::memory_order_relaxed);
                outUnderrun = true;
            }
        }

        return toRead;
    }

    void setEndOfStream(bool eos) noexcept { endOfStream_.store(eos, std::memory_order_release); }
    [[nodiscard]] bool isEndOfStream() const noexcept {
        return endOfStream_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t getUnderrunCount() const noexcept {
        return underrunCount_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] size_t getMemoryBytes() const noexcept { return storage_.size() * sizeof(float); }

private:
    std::vector<float> storage_{};
    uint32_t capacityFrames_{0};
    uint32_t channels_{2};
    alignas(64) std::atomic<uint64_t> writeFrame_{0};
    alignas(64) std::atomic<uint64_t> readFrame_{0};
    alignas(64) std::atomic<uint64_t> pendingFlushTargetFrame_{0};
    std::atomic<uint32_t> flushEpoch_{0};
    std::atomic<uint64_t> underrunCount_{0};
    std::atomic<bool> endOfStream_{false};
};

} // namespace eng::audio
