/// @file wav_decoder.cpp
/// @brief Zero-dependency RIFF/WAVE PCM and IEEE_FLOAT incremental decoder implementation.

#include "wav_decoder.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

namespace eng::audio {

namespace {

[[nodiscard]] uint16_t readLe16(const std::byte* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(std::to_integer<uint8_t>(p[0])) |
                                 (static_cast<uint16_t>(std::to_integer<uint8_t>(p[1])) << 8U));
}

[[nodiscard]] uint32_t readLe32(const std::byte* p) noexcept {
    return static_cast<uint32_t>(std::to_integer<uint8_t>(p[0])) |
           (static_cast<uint32_t>(std::to_integer<uint8_t>(p[1])) << 8U) |
           (static_cast<uint32_t>(std::to_integer<uint8_t>(p[2])) << 16U) |
           (static_cast<uint32_t>(std::to_integer<uint8_t>(p[3])) << 24U);
}

[[nodiscard]] bool fourCcEquals(const std::byte* p, const char* tag) noexcept {
    return std::memcmp(p, tag, 4U) == 0;
}

[[nodiscard]] bool hasExtensionInsensitive(std::string_view path, std::string_view ext) noexcept {
    if (path.size() < ext.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - ext.size());
    for (size_t i = 0; i < ext.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(tail[i])) !=
            std::tolower(static_cast<unsigned char>(ext[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

WavAudioDecoder::~WavAudioDecoder() noexcept {
    close();
}

void WavAudioDecoder::close() noexcept {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    memory_ = {};
    memoryCursor_ = 0U;
    totalSourceBytes_ = 0U;
    metadata_ = {};
    formatTag_ = 0U;
    bitsPerSample_ = 0U;
    blockAlign_ = 0U;
    dataStartOffset_ = 0U;
    dataByteSize_ = 0U;
    currentFrame_ = 0U;
    open_ = false;
    eof_ = false;
}

bool WavAudioDecoder::readExact(void* dst, size_t bytes) noexcept {
    if (bytes == 0U) {
        return true;
    }
    if (file_ != nullptr) {
        return std::fread(dst, 1U, bytes, file_) == bytes;
    }
    if (memoryCursor_ + bytes > memory_.size()) {
        return false;
    }
    std::memcpy(dst, memory_.data() + memoryCursor_, bytes);
    memoryCursor_ += bytes;
    return true;
}

bool WavAudioDecoder::seekAbsolute(uint64_t offset) noexcept {
    if (offset > totalSourceBytes_) {
        return false;
    }
    if (file_ != nullptr) {
#if defined(_WIN32)
        return _fseeki64(file_, static_cast<long long>(offset), SEEK_SET) == 0;
#else
        return std::fseek(file_, static_cast<long>(offset), SEEK_SET) == 0;
#endif
    }
    memoryCursor_ = offset;
    return true;
}

uint64_t WavAudioDecoder::tellAbsolute() const noexcept {
    if (file_ != nullptr) {
#if defined(_WIN32)
        const auto pos = _ftelli64(file_);
#else
        const auto pos = std::ftell(file_);
#endif
        return (pos >= 0) ? static_cast<uint64_t>(pos) : 0ULL;
    }
    return memoryCursor_;
}

Result<void> WavAudioDecoder::openFile(std::string_view filePath) {
    close();
    if (filePath.empty()) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "WAV file path is empty"};
    }
    const std::string pathStr(filePath);
    file_ = std::fopen(pathStr.c_str(), "rb");
    if (file_ == nullptr) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Failed to open WAV file on disk"};
    }

#if defined(_WIN32)
    _fseeki64(file_, 0, SEEK_END);
    const long long sz = _ftelli64(file_);
    _fseeki64(file_, 0, SEEK_SET);
#else
    std::fseek(file_, 0, SEEK_END);
    const long sz = std::ftell(file_);
    std::fseek(file_, 0, SEEK_SET);
#endif
    if (sz < 44) {
        close();
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "WAV file is too small to contain valid RIFF header"};
    }
    totalSourceBytes_ = static_cast<uint64_t>(sz);
    return parseHeader();
}

Result<void> WavAudioDecoder::openMemory(std::span<const std::byte> data) {
    close();
    if (data.size() < 44U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "WAV memory buffer too small for RIFF header"};
    }
    memory_ = data;
    memoryCursor_ = 0U;
    totalSourceBytes_ = data.size();
    return parseHeader();
}

Result<void> WavAudioDecoder::parseHeader() {
    std::array<std::byte, 12> riffHeader{};
    if (!readExact(riffHeader.data(), riffHeader.size())) {
        close();
        return Error{.code = ErrorCode::InvalidArgument, .message = "Failed to read RIFF header"};
    }
    if (!fourCcEquals(riffHeader.data(), "RIFF") || !fourCcEquals(riffHeader.data() + 8U, "WAVE")) {
        close();
        return Error{.code = ErrorCode::InvalidArgument, .message = "Invalid RIFF/WAVE signature"};
    }

    bool foundFmt = false;
    bool foundData = false;
    uint32_t sampleRate = 0U;
    uint16_t channels = 0U;

    while (tellAbsolute() + 8ULL <= totalSourceBytes_) {
        std::array<std::byte, 8> chunkHdr{};
        if (!readExact(chunkHdr.data(), chunkHdr.size())) {
            break;
        }
        const uint32_t chunkSize = readLe32(chunkHdr.data() + 4U);
        const uint64_t chunkPayloadStart = tellAbsolute();
        if (chunkPayloadStart + chunkSize > totalSourceBytes_) {
            close();
            return Error{.code = ErrorCode::InvalidArgument,
                         .message = "Truncated WAV chunk extends past end of stream"};
        }

        if (fourCcEquals(chunkHdr.data(), "fmt ")) {
            if (chunkSize < 16U) {
                close();
                return Error{.code = ErrorCode::InvalidArgument,
                             .message = "Invalid WAV fmt chunk size"};
            }
            std::array<std::byte, 40> fmtBuf{};
            const size_t toRead = std::min<size_t>(chunkSize, fmtBuf.size());
            if (!readExact(fmtBuf.data(), toRead)) {
                close();
                return Error{.code = ErrorCode::InvalidArgument,
                             .message = "Failed to read WAV fmt chunk"};
            }

            formatTag_ = readLe16(fmtBuf.data());
            channels = readLe16(fmtBuf.data() + 2U);
            sampleRate = readLe32(fmtBuf.data() + 4U);
            blockAlign_ = readLe16(fmtBuf.data() + 12U);
            bitsPerSample_ = readLe16(fmtBuf.data() + 14U);

            if (formatTag_ == 0xFFFEU && toRead >= 26U) {
                formatTag_ = readLe16(fmtBuf.data() + 24U);
            }
            foundFmt = true;
        } else if (fourCcEquals(chunkHdr.data(), "data")) {
            dataStartOffset_ = chunkPayloadStart;
            dataByteSize_ = chunkSize;
            foundData = true;
        }

        if (foundFmt && foundData) {
            break;
        }

        // Advance to next chunk (RIFF chunks are word-aligned).
        const uint64_t paddedSize = static_cast<uint64_t>(chunkSize) + (chunkSize & 1U);
        if (!seekAbsolute(chunkPayloadStart + paddedSize)) {
            break;
        }
    }

    if (!foundFmt || !foundData) {
        close();
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "WAV stream missing required fmt or data chunk"};
    }
    if (sampleRate < 8000U || sampleRate > 192000U || channels < 1U || channels > 8U) {
        close();
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "WAV sample rate or channel count outside supported bounds"};
    }

    const bool validPcm = (formatTag_ == 1U) && (bitsPerSample_ == 8U || bitsPerSample_ == 16U ||
                                                 bitsPerSample_ == 24U || bitsPerSample_ == 32U);
    const bool validFloat = (formatTag_ == 3U) && (bitsPerSample_ == 32U);
    if (!validPcm && !validFloat) {
        close();
        return Error{.code = ErrorCode::NotSupported,
                     .message = "Unsupported WAV encoding (expected PCM 8/16/24/32 or Float32)"};
    }

    const uint16_t expectedBlockAlign = static_cast<uint16_t>(channels * (bitsPerSample_ / 8U));
    if (blockAlign_ == 0U || blockAlign_ != expectedBlockAlign) {
        close();
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "WAV blockAlign inconsistent with channels and bitsPerSample"};
    }

    const uint64_t totalFrames = dataByteSize_ / blockAlign_;
    if (totalFrames == 0U) {
        close();
        return Error{.code = ErrorCode::InvalidArgument, .message = "WAV data chunk is empty"};
    }

    if (!seekAbsolute(dataStartOffset_)) {
        close();
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Failed to seek to WAV data chunk"};
    }

    metadata_.sampleRateHz = sampleRate;
    metadata_.channels = channels;
    metadata_.frameCount = totalFrames;
    metadata_.durationSeconds = static_cast<float>(totalFrames) / static_cast<float>(sampleRate);
    metadata_.sourceFormat =
        (formatTag_ == 3U) ? AudioSampleFormat::Float32 : AudioSampleFormat::Int16;
    metadata_.seekable = true;

    currentFrame_ = 0U;
    open_ = true;
    eof_ = false;
    return Result<void>::success();
}

Result<uint32_t> WavAudioDecoder::readFrames(float* outInterleavedFloat, uint32_t frameCount) {
    if (!open_) {
        return Error{.code = ErrorCode::InvalidState, .message = "WavAudioDecoder is not open"};
    }
    if (outInterleavedFloat == nullptr || frameCount == 0U) {
        return 0U;
    }
    if (eof_ || currentFrame_ >= metadata_.frameCount) {
        eof_ = true;
        return 0U;
    }

    const uint64_t framesRemaining = metadata_.frameCount - currentFrame_;
    const uint32_t framesToRead =
        static_cast<uint32_t>(std::min<uint64_t>(frameCount, framesRemaining));
    const uint32_t maxChunkFrames = static_cast<uint32_t>(scratchBytes_.size() / blockAlign_);

    uint32_t totalRead = 0U;
    while (totalRead < framesToRead) {
        const uint32_t chunkFrames = std::min(framesToRead - totalRead, maxChunkFrames);
        const size_t chunkBytes = static_cast<size_t>(chunkFrames) * blockAlign_;
        if (!readExact(scratchBytes_.data(), chunkBytes)) {
            eof_ = true;
            return Error{.code = ErrorCode::InvalidArgument,
                         .message = "Unexpected EOF while reading WAV sample data"};
        }

        const uint32_t sampleCount = chunkFrames * metadata_.channels;
        float* dst = outInterleavedFloat + (static_cast<size_t>(totalRead) * metadata_.channels);
        const std::byte* src = scratchBytes_.data();

        if (formatTag_ == 3U && bitsPerSample_ == 32U) {
            for (uint32_t i = 0; i < sampleCount; ++i) {
                const uint32_t rawBits = readLe32(src + (static_cast<size_t>(i) * 4U));
                float s = 0.0F;
                std::memcpy(&s, &rawBits, sizeof(float));
                if (!std::isfinite(s) || std::fabs(s) < 1e-20F) {
                    dst[i] = 0.0F;
                } else {
                    dst[i] = std::clamp(s, -1.0F, 1.0F);
                }
            }
        } else if (formatTag_ == 1U && bitsPerSample_ == 16U) {
            constexpr float kScale = 1.0F / 32768.0F;
            for (uint32_t i = 0; i < sampleCount; ++i) {
                const int16_t s =
                    static_cast<int16_t>(readLe16(src + (static_cast<size_t>(i) * 2U)));
                dst[i] = static_cast<float>(s) * kScale;
            }
        } else if (formatTag_ == 1U && bitsPerSample_ == 8U) {
            constexpr float kScale = 1.0F / 128.0F;
            for (uint32_t i = 0; i < sampleCount; ++i) {
                const int32_t s = static_cast<int32_t>(std::to_integer<uint8_t>(src[i])) - 128;
                dst[i] = static_cast<float>(s) * kScale;
            }
        } else if (formatTag_ == 1U && bitsPerSample_ == 24U) {
            constexpr float kScale = 1.0F / 8388608.0F;
            for (uint32_t i = 0; i < sampleCount; ++i) {
                const std::byte* p = src + (static_cast<size_t>(i) * 3U);
                int32_t val = static_cast<int32_t>(std::to_integer<uint8_t>(p[0])) |
                              (static_cast<int32_t>(std::to_integer<uint8_t>(p[1])) << 8) |
                              (static_cast<int32_t>(std::to_integer<uint8_t>(p[2])) << 16);
                if ((val & 0x800000) != 0) {
                    val |= ~0xFFFFFF;
                }
                dst[i] = static_cast<float>(val) * kScale;
            }
        } else if (formatTag_ == 1U && bitsPerSample_ == 32U) {
            constexpr float kScale = 1.0F / 2147483648.0F;
            for (uint32_t i = 0; i < sampleCount; ++i) {
                const int32_t val =
                    static_cast<int32_t>(readLe32(src + (static_cast<size_t>(i) * 4U)));
                dst[i] = static_cast<float>(val) * kScale;
            }
        }

        totalRead += chunkFrames;
        currentFrame_ += chunkFrames;
    }

    if (currentFrame_ >= metadata_.frameCount) {
        eof_ = true;
    }
    return totalRead;
}

Result<void> WavAudioDecoder::seekFrame(uint64_t frameIndex) {
    if (!open_) {
        return Error{.code = ErrorCode::InvalidState, .message = "WavAudioDecoder is not open"};
    }
    if (frameIndex > metadata_.frameCount) {
        return Error{.code = ErrorCode::OutOfBounds,
                     .message = "WAV seek frame index exceeds frameCount"};
    }
    const uint64_t targetOffset = dataStartOffset_ + (frameIndex * blockAlign_);
    if (!seekAbsolute(targetOffset)) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "WAV file seek failed"};
    }
    currentFrame_ = frameIndex;
    eof_ = (currentFrame_ >= metadata_.frameCount);
    return Result<void>::success();
}

std::unique_ptr<AudioDecoder> createWavDecoder() {
    return std::make_unique<WavAudioDecoder>();
}

Result<std::unique_ptr<AudioDecoder>> createDecoderForFile(std::string_view filePath) {
    if (hasExtensionInsensitive(filePath, ".wav")) {
        auto dec = createWavDecoder();
        auto res = dec->openFile(filePath);
        if (!res.hasValue()) {
            return res.error();
        }
        return dec;
    }
    if (hasExtensionInsensitive(filePath, ".ogg") || hasExtensionInsensitive(filePath, ".flac") ||
        hasExtensionInsensitive(filePath, ".mp3")) {
        return Error{.code = ErrorCode::NotSupported,
                     .message =
                         "Compressed audio decoders (OGG/FLAC/MP3) are not bundled without an "
                         "approved dependency ADR"};
    }
    return Error{.code = ErrorCode::NotSupported,
                 .message = "Unsupported audio file extension (only .wav is supported)"};
}

} // namespace eng::audio
