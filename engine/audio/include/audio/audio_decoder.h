/// @file audio_decoder.h
/// @brief Abstract audio decoder interface and built-in WAV decoder factory (Milestone 13E).
///
/// Purpose:
/// Provides incremental, frame-based audio decoding into canonical Float32 interleaved PCM
/// without exposing third-party decoder types in public engine headers.
///
/// Supported Formats (Milestone 13E):
/// - WAV (RIFF/WAVE: 8/16/24/32-bit PCM and 32-bit IEEE_FLOAT).
/// - Compressed formats (OGG Vorbis, FLAC) are not bundled without a dedicated approved ADR
///   and return `ErrorCode::NotSupported`.

#pragma once

#include "audio/audio_types.h"
#include "core/result.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace eng::audio {

/// @struct AudioDecoderMetadata
/// @brief Decoded stream metadata extracted by an `AudioDecoder`.
struct AudioDecoderMetadata {
    uint32_t sampleRateHz{0};
    uint32_t channels{0};
    uint64_t frameCount{0};
    float durationSeconds{0.0F};
    AudioSampleFormat sourceFormat{AudioSampleFormat::Unknown};
    bool seekable{false};
};

/// @class AudioDecoder
/// @brief Incremental, frame-based audio decoder interface.
class AudioDecoder {
public:
    virtual ~AudioDecoder() = default;

    /// Opens an audio file from disk and parses its header/metadata.
    [[nodiscard]] virtual Result<void> openFile(std::string_view filePath) = 0;

    /// Opens an in-memory audio buffer (caller must keep `data` alive until `close()`).
    [[nodiscard]] virtual Result<void> openMemory(std::span<const std::byte> data) = 0;

    /// Decodes up to `frameCount` frames into `outInterleavedFloat` (must hold `frameCount *
    /// metadata.channels` floats). Returns the actual number of frames decoded (`0` at EOF).
    [[nodiscard]] virtual Result<uint32_t> readFrames(float* outInterleavedFloat,
                                                      uint32_t frameCount) = 0;

    /// Seeks to `frameIndex` (0-based). Returns `NotSupported` if stream is non-seekable.
    [[nodiscard]] virtual Result<void> seekFrame(uint64_t frameIndex) = 0;

    [[nodiscard]] virtual AudioDecoderMetadata getMetadata() const noexcept = 0;
    [[nodiscard]] virtual bool isOpen() const noexcept = 0;
    [[nodiscard]] virtual bool isEndOfStream() const noexcept = 0;
    virtual void close() noexcept = 0;
};

/// Creates a built-in RIFF/WAVE decoder.
[[nodiscard]] std::unique_ptr<AudioDecoder> createWavDecoder();

/// Selects and opens an appropriate decoder based on `filePath` extension.
/// Returns `ErrorCode::NotSupported` for formats without an approved decoder.
[[nodiscard]] Result<std::unique_ptr<AudioDecoder>> createDecoderForFile(std::string_view filePath);

} // namespace eng::audio
