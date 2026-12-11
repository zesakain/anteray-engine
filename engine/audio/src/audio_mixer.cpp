/// @file audio_mixer.cpp
/// @brief Deterministic, real-time-safe multi-voice audio mixer.

#include "audio_mixer.h"

#include <algorithm>
#include <cmath>

namespace eng::audio {

namespace {

void applyCommand(const AudioCommand& cmd, std::span<MixVoiceState> mixVoices,
                  std::span<std::atomic<uint8_t>> sharedVoiceStates, float& masterVolume) noexcept {
    if (cmd.type == AudioCommandType::SetMasterVolume) {
        masterVolume = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        return;
    }

    if (cmd.slotIndex >= mixVoices.size()) {
        return;
    }

    MixVoiceState& mv = mixVoices[cmd.slotIndex];

    if (cmd.type == AudioCommandType::StartVoice) {
        mv.generation = cmd.generation;
        mv.clip = cmd.clipPtr;
        mv.cursorFrame = 0.0;
        mv.volume = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        mv.pitch = std::clamp(cmd.floatArg2, 0.1F, 4.0F);
        mv.leftGain = 1.0F;
        mv.rightGain = 1.0F;
        mv.dopplerPitchScale = 1.0F;
        mv.loop = cmd.boolArg;
        mv.state =
            (mv.clip != nullptr && mv.clip->isValid()) ? VoiceState::Playing : VoiceState::Stopping;
        if (mv.state == VoiceState::Stopping && cmd.slotIndex < sharedVoiceStates.size()) {
            sharedVoiceStates[cmd.slotIndex].store(static_cast<uint8_t>(VoiceState::Stopping),
                                                   std::memory_order_release);
        }
        return;
    }

    if (mv.generation != cmd.generation || mv.state == VoiceState::Idle ||
        mv.state == VoiceState::Stopping) {
        return;
    }

    switch (cmd.type) {
    case AudioCommandType::StopVoice:
        mv.state = VoiceState::Idle;
        mv.clip = nullptr;
        break;
    case AudioCommandType::PauseVoice:
        if (mv.state == VoiceState::Playing) {
            mv.state = VoiceState::Paused;
        }
        break;
    case AudioCommandType::ResumeVoice:
        if (mv.state == VoiceState::Paused) {
            mv.state = VoiceState::Playing;
        }
        break;
    case AudioCommandType::SetVoiceVolume:
        mv.volume = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        break;
    case AudioCommandType::SetVoicePitch:
        mv.pitch = std::clamp(cmd.floatArg, 0.1F, 4.0F);
        break;
    case AudioCommandType::SetVoiceLooping:
        mv.loop = cmd.boolArg;
        break;
    case AudioCommandType::SetVoiceSpatial:
        mv.leftGain = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        mv.rightGain = std::clamp(cmd.floatArg2, 0.0F, 4.0F);
        mv.dopplerPitchScale = std::clamp(cmd.floatArg3, 0.25F, 4.0F);
        break;
    case AudioCommandType::StartVoice:
    case AudioCommandType::SetMasterVolume:
    case AudioCommandType::SetVoiceBus:
    case AudioCommandType::ConfigureBus:
    case AudioCommandType::SetBusEffect:
        break;
    }
}

[[nodiscard]] float sampleClipLinear(std::span<const float> samples, uint32_t clipChannels,
                                     uint32_t frameCount, double framePos,
                                     uint32_t channel) noexcept {
    if (frameCount == 0U || clipChannels == 0U) {
        return 0.0F;
    }
    const uint32_t clampedCh = std::min(channel, clipChannels - 1U);
    const double maxIdx = static_cast<double>(frameCount - 1U);
    const double clampedPos = std::clamp(framePos, 0.0, maxIdx);
    const uint32_t i0 = static_cast<uint32_t>(clampedPos);
    const uint32_t i1 = std::min(i0 + 1U, frameCount - 1U);
    const float frac = static_cast<float>(clampedPos - static_cast<double>(i0));

    const float s0 = samples[(static_cast<size_t>(i0) * clipChannels) + clampedCh];
    const float s1 = samples[(static_cast<size_t>(i1) * clipChannels) + clampedCh];
    return s0 + (frac * (s1 - s0));
}

} // namespace

void mixAudioBlock(AudioCommandQueue<512>& queue, std::span<MixVoiceState> mixVoices,
                   std::span<std::atomic<uint8_t>> sharedVoiceStates, float& masterVolume,
                   uint32_t outputSampleRateHz, float* outSamples, uint32_t frameCount,
                   uint32_t outChannels, uint32_t maxCommands) noexcept {
    if (outSamples == nullptr || frameCount == 0U || outChannels == 0U) {
        return;
    }

    // 1. Bounded command drain
    AudioCommand cmd{};
    for (uint32_t i = 0; i < maxCommands; ++i) {
        if (!queue.tryPop(cmd)) {
            break;
        }
        applyCommand(cmd, mixVoices, sharedVoiceStates, masterVolume);
    }

    // 2. Clear output buffer
    const size_t totalSamples = static_cast<size_t>(frameCount) * static_cast<size_t>(outChannels);
    std::fill_n(outSamples, totalSamples, 0.0F);

    if (outputSampleRateHz == 0U) {
        return;
    }

    // 3. Mix active voices
    for (size_t vIdx = 0; vIdx < mixVoices.size(); ++vIdx) {
        MixVoiceState& mv = mixVoices[vIdx];
        if (mv.state != VoiceState::Playing || mv.clip == nullptr || !mv.clip->isValid()) {
            continue;
        }

        const std::span<const float> clipSamples = mv.clip->getSamples();
        const uint32_t clipFrames = mv.clip->getFrameCount();
        const uint32_t clipChannels = mv.clip->getChannels();
        const double rateRatio = (static_cast<double>(mv.clip->getSampleRateHz()) /
                                  static_cast<double>(outputSampleRateHz)) *
                                 static_cast<double>(mv.pitch) *
                                 static_cast<double>(mv.dopplerPitchScale);
        const float gain = mv.volume * masterVolume;
        const float leftGain = gain * mv.leftGain;
        const float rightGain = gain * mv.rightGain;

        for (uint32_t f = 0; f < frameCount; ++f) {
            if (mv.cursorFrame >= static_cast<double>(clipFrames)) {
                if (mv.loop) {
                    mv.cursorFrame = std::fmod(mv.cursorFrame, static_cast<double>(clipFrames));
                } else {
                    mv.state = VoiceState::Stopping;
                    mv.clip = nullptr;
                    if (vIdx < sharedVoiceStates.size()) {
                        sharedVoiceStates[vIdx].store(static_cast<uint8_t>(VoiceState::Stopping),
                                                      std::memory_order_release);
                    }
                    break;
                }
            }

            const size_t outBase = static_cast<size_t>(f) * static_cast<size_t>(outChannels);
            if (clipChannels == 1U) {
                const float mono =
                    sampleClipLinear(clipSamples, 1U, clipFrames, mv.cursorFrame, 0U);
                if (outChannels == 1U) {
                    outSamples[outBase] += mono * (0.5F * (leftGain + rightGain));
                } else {
                    outSamples[outBase + 0U] += mono * leftGain;
                    outSamples[outBase + 1U] += mono * rightGain;
                    for (uint32_t ch = 2U; ch < outChannels; ++ch) {
                        outSamples[outBase + ch] += mono * gain;
                    }
                }
            } else {
                for (uint32_t ch = 0; ch < outChannels; ++ch) {
                    const uint32_t srcCh = (ch < clipChannels) ? ch : (ch % clipChannels);
                    const float chGain = (ch == 0U) ? leftGain : ((ch == 1U) ? rightGain : gain);
                    const float s = sampleClipLinear(clipSamples, clipChannels, clipFrames,
                                                     mv.cursorFrame, srcCh) *
                                    chGain;
                    outSamples[outBase + ch] += s;
                }
            }

            mv.cursorFrame += rateRatio;
        }
    }

    // 4. Clamp final mixed output to [-1.0, 1.0] to prevent hard digital wraparound
    for (size_t i = 0; i < totalSamples; ++i) {
        outSamples[i] = std::clamp(outSamples[i], -1.0F, 1.0F);
    }
}

} // namespace eng::audio
