/// @file audio_clip.cpp
/// @brief Decoded PCM AudioClip validation and normalization.

#include "audio/audio_clip.h"

#include <algorithm>
#include <cmath>

namespace eng::audio {

Result<AudioClip> AudioClip::createFromPcm(const AudioClipDesc& desc) {
    if (desc.sampleRateHz < 8000U || desc.sampleRateHz > 192000U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioClipDesc::sampleRateHz must be in [8000, 192000]"};
    }
    if (desc.channels < 1U || desc.channels > 8U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioClipDesc::channels must be in [1, 8]"};
    }
    if (desc.frameCount == 0U) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioClipDesc::frameCount must be > 0"};
    }

    const uint64_t expectedSamples64 =
        static_cast<uint64_t>(desc.frameCount) * static_cast<uint64_t>(desc.channels);
    if (expectedSamples64 > 256ULL * 1024ULL * 1024ULL) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "AudioClipDesc sample count exceeds safety limit"};
    }
    const size_t expectedSamples = static_cast<size_t>(expectedSamples64);

    AudioClip clip;
    clip.sampleRateHz_ = desc.sampleRateHz;
    clip.channels_ = desc.channels;
    clip.frameCount_ = desc.frameCount;
    clip.durationSeconds_ =
        static_cast<float>(desc.frameCount) / static_cast<float>(desc.sampleRateHz);

    if (desc.format == AudioSampleFormat::Float32) {
        if (desc.floatSamples.size() != expectedSamples) {
            return Error{.code = ErrorCode::InvalidArgument,
                         .message = "AudioClipDesc::floatSamples size does not match frameCount * "
                                    "channels"};
        }
        clip.samples_.resize(expectedSamples);
        for (size_t i = 0; i < expectedSamples; ++i) {
            const float s = desc.floatSamples[i];
            clip.samples_[i] = std::isfinite(s) ? std::clamp(s, -4.0F, 4.0F) : 0.0F;
        }
    } else if (desc.format == AudioSampleFormat::Int16) {
        if (desc.int16Samples.size() != expectedSamples) {
            return Error{.code = ErrorCode::InvalidArgument,
                         .message = "AudioClipDesc::int16Samples size does not match frameCount * "
                                    "channels"};
        }
        clip.samples_.resize(expectedSamples);
        constexpr float kInvInt16Max = 1.0F / 32768.0F;
        for (size_t i = 0; i < expectedSamples; ++i) {
            clip.samples_[i] = static_cast<float>(desc.int16Samples[i]) * kInvInt16Max;
        }
    } else {
        return Error{.code = ErrorCode::NotSupported,
                     .message = "Unsupported AudioSampleFormat (only Float32 and Int16 PCM are "
                                "supported)"};
    }

    return clip;
}

} // namespace eng::audio
