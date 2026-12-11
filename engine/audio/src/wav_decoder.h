/// @file wav_decoder.h
/// @brief Zero-dependency RIFF/WAVE PCM and IEEE_FLOAT incremental decoder.

#pragma once

#include "audio/audio_decoder.h"

#include <array>
#include <cstdio>

namespace eng::audio {

/// @class WavAudioDecoder
/// @brief Incremental RIFF/WAVE decoder supporting 8/16/24/32-bit PCM and 32-bit IEEE_FLOAT.
class WavAudioDecoder final : public AudioDecoder {
public:
    WavAudioDecoder() noexcept = default;
    ~WavAudioDecoder() noexcept override;

    [[nodiscard]] Result<void> openFile(std::string_view filePath) override;
    [[nodiscard]] Result<void> openMemory(std::span<const std::byte> data) override;
    [[nodiscard]] Result<uint32_t> readFrames(float* outInterleavedFloat,
                                              uint32_t frameCount) override;
    [[nodiscard]] Result<void> seekFrame(uint64_t frameIndex) override;

    [[nodiscard]] AudioDecoderMetadata getMetadata() const noexcept override { return metadata_; }
    [[nodiscard]] bool isOpen() const noexcept override { return open_; }
    [[nodiscard]] bool isEndOfStream() const noexcept override { return eof_; }
    void close() noexcept override;

private:
    [[nodiscard]] Result<void> parseHeader();
    [[nodiscard]] bool readExact(void* dst, size_t bytes) noexcept;
    [[nodiscard]] bool seekAbsolute(uint64_t offset) noexcept;
    [[nodiscard]] uint64_t tellAbsolute() const noexcept;

    std::FILE* file_{nullptr};
    std::span<const std::byte> memory_{};
    uint64_t memoryCursor_{0};
    uint64_t totalSourceBytes_{0};

    AudioDecoderMetadata metadata_{};
    uint16_t formatTag_{0};
    uint16_t bitsPerSample_{0};
    uint16_t blockAlign_{0};
    uint64_t dataStartOffset_{0};
    uint64_t dataByteSize_{0};
    uint64_t currentFrame_{0};

    std::array<std::byte, 4096> scratchBytes_{};
    bool open_{false};
    bool eof_{false};
};

} // namespace eng::audio
