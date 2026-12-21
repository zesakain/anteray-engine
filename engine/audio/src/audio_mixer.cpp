/// @file audio_mixer.cpp
/// @brief Deterministic, real-time-safe multi-bus audio mixer and DSP effects.

#include "audio_mixer.h"

#include <algorithm>
#include <cmath>

namespace eng::audio {

namespace {

constexpr float kTwoPi = 6.28318530717958647692F;
constexpr float kDenormalThreshold = 1e-20F;

[[nodiscard]] float sanitizeFiniteSample(float x) noexcept {
    if (!std::isfinite(x) || std::fabs(x) < kDenormalThreshold) {
        return 0.0F;
    }
    return x;
}

void applyCommand(const AudioCommand& cmd, std::span<MixVoiceState> mixVoices,
                  std::span<MixBusState> mixBuses,
                  std::span<std::atomic<uint8_t>> sharedVoiceStates, float& masterVolume) noexcept {
    if (cmd.type == AudioCommandType::SetMasterVolume) {
        masterVolume = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        if (!mixBuses.empty()) {
            mixBuses[0].gain = masterVolume;
        }
        return;
    }

    if (cmd.type == AudioCommandType::ConfigureBus) {
        if (cmd.slotIndex < mixBuses.size()) {
            MixBusState& bus = mixBuses[cmd.slotIndex];
            bus.parentIndex = (cmd.u32Arg < mixBuses.size()) ? cmd.u32Arg : 0U;
            bus.depth = cmd.u32Arg2;
            bus.gain = std::clamp(cmd.floatArg, 0.0F, 4.0F);
            bus.audible = cmd.boolArg;
            if (cmd.slotIndex == 0U) {
                masterVolume = bus.gain;
            }
            if (!bus.audible) {
                for (auto& ef : bus.effects) {
                    ef.resetState();
                }
            }
        }
        return;
    }

    if (cmd.type == AudioCommandType::SetBusEffect) {
        if (cmd.slotIndex < mixBuses.size() && cmd.u32Arg < kMaxEffectsPerBus) {
            MixBusEffectSlot& ef = mixBuses[cmd.slotIndex].effects[cmd.u32Arg];
            const AudioEffectType prevType = ef.params.type;
            ef.params.type = cmd.effectType;
            ef.params.enabled = cmd.boolArg;
            ef.params.gain = std::clamp(cmd.floatArg, 0.0F, 4.0F);
            ef.params.cutoffHz = std::clamp(cmd.floatArg2, 20.0F, 20000.0F);
            if (prevType != ef.params.type) {
                ef.resetState();
            }
        }
        return;
    }

    if (cmd.slotIndex >= mixVoices.size()) {
        return;
    }

    MixVoiceState& mv = mixVoices[cmd.slotIndex];

    if (cmd.type == AudioCommandType::StartVoice) {
        mv.generation = cmd.generation;
        mv.busIndex = (cmd.u32Arg < mixBuses.size()) ? cmd.u32Arg : 0U;
        mv.clip = cmd.clipPtr;
        mv.streamRingBuffer = cmd.streamRingBuffer;
        mv.cursorFrame = 0.0;
        mv.streamSampleRateHz = (cmd.u32Arg2 > 0U) ? cmd.u32Arg2 : 48000U;
        mv.streamFracPos = 0.0;
        mv.streamFlushEpoch =
            (mv.streamRingBuffer != nullptr) ? mv.streamRingBuffer->getFlushEpoch() : 0U;
        mv.streamPrevFrame = {};
        mv.streamCurrFrame = {};
        mv.streamHasCachedFrames = false;
        mv.volume = std::clamp(cmd.floatArg, 0.0F, 4.0F);
        mv.pitch = std::clamp(cmd.floatArg2, 0.1F, 4.0F);
        mv.leftGain = 1.0F;
        mv.rightGain = 1.0F;
        mv.dopplerPitchScale = 1.0F;
        mv.loop = cmd.boolArg;
        const bool hasClip = (mv.clip != nullptr && mv.clip->isValid());
        const bool hasStream = (mv.streamRingBuffer != nullptr);
        if (hasClip || hasStream) {
            mv.state = VoiceState::Playing;
        } else {
            mv.state = VoiceState::Idle;
            mv.clip = nullptr;
            mv.streamRingBuffer = nullptr;
            if (cmd.slotIndex < sharedVoiceStates.size()) {
                sharedVoiceStates[cmd.slotIndex].store(static_cast<uint8_t>(VoiceState::Retired),
                                                       std::memory_order_release);
            }
        }
        return;
    }

    if (mv.generation != cmd.generation || mv.state == VoiceState::Idle ||
        mv.state == VoiceState::Stopping || mv.state == VoiceState::Retired) {
        return;
    }

    switch (cmd.type) {
    case AudioCommandType::StopVoice:
        mv.state = VoiceState::Idle;
        mv.clip = nullptr;
        mv.streamRingBuffer = nullptr;
        if (cmd.slotIndex < sharedVoiceStates.size()) {
            sharedVoiceStates[cmd.slotIndex].store(static_cast<uint8_t>(VoiceState::Retired),
                                                   std::memory_order_release);
        }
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
    case AudioCommandType::SetVoiceBus:
        mv.busIndex = (cmd.u32Arg < mixBuses.size()) ? cmd.u32Arg : 0U;
        break;
    case AudioCommandType::StartVoice:
    case AudioCommandType::SetMasterVolume:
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

void processBusEffects(MixBusState& bus, uint32_t chunkFrames, uint32_t sampleRateHz) noexcept {
    if (sampleRateHz == 0U) {
        return;
    }
    const float dt = 1.0F / static_cast<float>(sampleRateHz);
    const float maxCutoff = 0.45F * static_cast<float>(sampleRateHz);

    for (MixBusEffectSlot& slot : bus.effects) {
        if (!slot.params.enabled || slot.params.type == AudioEffectType::None) {
            continue;
        }
        if (slot.params.type == AudioEffectType::Gain) {
            const float g = slot.params.gain;
            for (uint32_t f = 0; f < chunkFrames; ++f) {
                const size_t idx = static_cast<size_t>(f) * 2U;
                bus.stereoBuffer[idx] *= g;
                bus.stereoBuffer[idx + 1U] *= g;
            }
        } else if (slot.params.type == AudioEffectType::LowPass) {
            const float fc = std::clamp(slot.params.cutoffHz, 20.0F, maxCutoff);
            const float rc = 1.0F / (kTwoPi * fc);
            const float alpha = dt / (rc + dt);
            for (uint32_t f = 0; f < chunkFrames; ++f) {
                const size_t idx = static_cast<size_t>(f) * 2U;
                const float xL = sanitizeFiniteSample(bus.stereoBuffer[idx]);
                const float xR = sanitizeFiniteSample(bus.stereoBuffer[idx + 1U]);
                slot.z1[0] = sanitizeFiniteSample(slot.z1[0] + alpha * (xL - slot.z1[0]));
                slot.z1[1] = sanitizeFiniteSample(slot.z1[1] + alpha * (xR - slot.z1[1]));
                bus.stereoBuffer[idx] = slot.z1[0];
                bus.stereoBuffer[idx + 1U] = slot.z1[1];
            }
        } else if (slot.params.type == AudioEffectType::HighPass) {
            const float fc = std::clamp(slot.params.cutoffHz, 20.0F, maxCutoff);
            const float rc = 1.0F / (kTwoPi * fc);
            const float alpha = rc / (rc + dt);
            for (uint32_t f = 0; f < chunkFrames; ++f) {
                const size_t idx = static_cast<size_t>(f) * 2U;
                const float xL = sanitizeFiniteSample(bus.stereoBuffer[idx]);
                const float xR = sanitizeFiniteSample(bus.stereoBuffer[idx + 1U]);
                const float yL = sanitizeFiniteSample(alpha * (slot.z1[0] + xL - slot.x1[0]));
                const float yR = sanitizeFiniteSample(alpha * (slot.z1[1] + xR - slot.x1[1]));
                slot.x1[0] = xL;
                slot.x1[1] = xR;
                slot.z1[0] = yL;
                slot.z1[1] = yR;
                bus.stereoBuffer[idx] = yL;
                bus.stereoBuffer[idx + 1U] = yR;
            }
        }
    }
}

void mixChunk(std::span<MixVoiceState> mixVoices, std::span<MixBusState> mixBuses,
              std::span<std::atomic<uint8_t>> sharedVoiceStates, uint32_t outputSampleRateHz,
              float* outSamples, uint32_t chunkFrames, uint32_t outChannels) noexcept {
    // 1. Clear bus stereo buffers for audible buses
    uint32_t maxDepth = 0U;
    for (MixBusState& bus : mixBuses) {
        if (bus.audible) {
            std::fill_n(bus.stereoBuffer.data(), static_cast<size_t>(chunkFrames) * 2U, 0.0F);
            maxDepth = std::max(maxDepth, bus.depth);
        }
    }

    // 2. Accumulate active voices into their routed bus stereo buffer
    for (size_t vIdx = 0; vIdx < mixVoices.size(); ++vIdx) {
        MixVoiceState& mv = mixVoices[vIdx];
        if (mv.state != VoiceState::Playing) {
            continue;
        }

        const uint32_t targetBus = (mv.busIndex < mixBuses.size()) ? mv.busIndex : 0U;
        float* busBuf = mixBuses[targetBus].stereoBuffer.data();
        const bool busAudible = mixBuses[targetBus].audible;
        const float leftGain = mv.volume * mv.leftGain;
        const float rightGain = mv.volume * mv.rightGain;

        if (mv.streamRingBuffer != nullptr) {
            const uint32_t streamCh = std::clamp(mv.streamRingBuffer->getChannels(), 1U, 8U);
            const uint32_t currentFlushEpoch = mv.streamRingBuffer->getFlushEpoch();
            if (currentFlushEpoch != mv.streamFlushEpoch) {
                mv.streamFlushEpoch = currentFlushEpoch;
                mv.streamHasCachedFrames = false;
                mv.streamFracPos = 0.0;
            }

            if (!mv.streamHasCachedFrames) {
                bool underrun = false;
                const uint32_t r0 =
                    mv.streamRingBuffer->readFrames(mv.streamPrevFrame.data(), 1U, underrun);
                if (r0 == 0U) {
                    if (mv.streamRingBuffer->isEndOfStream() &&
                        mv.streamRingBuffer->availableToRead() == 0U) {
                        mv.state = VoiceState::Idle;
                        mv.streamRingBuffer = nullptr;
                        if (vIdx < sharedVoiceStates.size()) {
                            sharedVoiceStates[vIdx].store(static_cast<uint8_t>(VoiceState::Retired),
                                                          std::memory_order_release);
                        }
                    }
                    continue;
                }
                const uint32_t r1 =
                    mv.streamRingBuffer->readFrames(mv.streamCurrFrame.data(), 1U, underrun);
                if (r1 == 0U) {
                    mv.streamCurrFrame = mv.streamPrevFrame;
                }
                mv.streamHasCachedFrames = true;
                mv.streamFracPos = 0.0;
            }

            const double rawRateRatio = (static_cast<double>(mv.streamSampleRateHz) /
                                         static_cast<double>(outputSampleRateHz)) *
                                        static_cast<double>(mv.pitch) *
                                        static_cast<double>(mv.dopplerPitchScale);
            const double rateRatio = std::clamp(rawRateRatio, 0.01, 16.0);

            for (uint32_t f = 0; f < chunkFrames; ++f) {
                bool streamEnded = false;
                while (mv.streamFracPos >= 1.0) {
                    mv.streamPrevFrame = mv.streamCurrFrame;
                    bool underrun = false;
                    const uint32_t rNext =
                        mv.streamRingBuffer->readFrames(mv.streamCurrFrame.data(), 1U, underrun);
                    if (rNext == 0U) {
                        if (mv.streamRingBuffer->isEndOfStream() &&
                            mv.streamRingBuffer->availableToRead() == 0U) {
                            streamEnded = true;
                            break;
                        }
                        // Underrun: keep silence and wait for producer refill.
                        mv.streamPrevFrame = {};
                        mv.streamCurrFrame = {};
                        mv.streamFracPos = 0.0;
                        break;
                    }
                    mv.streamFracPos -= 1.0;
                }

                if (streamEnded) {
                    mv.state = VoiceState::Idle;
                    mv.streamRingBuffer = nullptr;
                    if (vIdx < sharedVoiceStates.size()) {
                        sharedVoiceStates[vIdx].store(static_cast<uint8_t>(VoiceState::Retired),
                                                      std::memory_order_release);
                    }
                    break;
                }

                if (busAudible) {
                    const float frac = static_cast<float>(mv.streamFracPos);
                    const size_t dstBase = static_cast<size_t>(f) * 2U;
                    const float sL = mv.streamPrevFrame[0] +
                                     frac * (mv.streamCurrFrame[0] - mv.streamPrevFrame[0]);
                    if (streamCh == 1U) {
                        busBuf[dstBase] += sL * leftGain;
                        busBuf[dstBase + 1U] += sL * rightGain;
                    } else {
                        const float sR = mv.streamPrevFrame[1] +
                                         frac * (mv.streamCurrFrame[1] - mv.streamPrevFrame[1]);
                        busBuf[dstBase] += sL * leftGain;
                        busBuf[dstBase + 1U] += sR * rightGain;
                    }
                }

                mv.streamFracPos += rateRatio;
            }
            continue;
        }

        if (mv.clip == nullptr || !mv.clip->isValid()) {
            continue;
        }

        const std::span<const float> clipSamples = mv.clip->getSamples();
        const uint32_t clipFrames = mv.clip->getFrameCount();
        const uint32_t clipChannels = mv.clip->getChannels();
        const double rateRatio = (static_cast<double>(mv.clip->getSampleRateHz()) /
                                  static_cast<double>(outputSampleRateHz)) *
                                 static_cast<double>(mv.pitch) *
                                 static_cast<double>(mv.dopplerPitchScale);

        for (uint32_t f = 0; f < chunkFrames; ++f) {
            if (mv.cursorFrame >= static_cast<double>(clipFrames)) {
                if (mv.loop) {
                    mv.cursorFrame = std::fmod(mv.cursorFrame, static_cast<double>(clipFrames));
                } else {
                    mv.state = VoiceState::Idle;
                    mv.clip = nullptr;
                    if (vIdx < sharedVoiceStates.size()) {
                        sharedVoiceStates[vIdx].store(static_cast<uint8_t>(VoiceState::Retired),
                                                      std::memory_order_release);
                    }
                    break;
                }
            }

            if (busAudible) {
                const size_t outBase = static_cast<size_t>(f) * 2U;
                if (clipChannels == 1U) {
                    const float mono =
                        sampleClipLinear(clipSamples, 1U, clipFrames, mv.cursorFrame, 0U);
                    busBuf[outBase] += mono * leftGain;
                    busBuf[outBase + 1U] += mono * rightGain;
                } else {
                    const float sL =
                        sampleClipLinear(clipSamples, clipChannels, clipFrames, mv.cursorFrame, 0U);
                    const float sR =
                        sampleClipLinear(clipSamples, clipChannels, clipFrames, mv.cursorFrame, 1U);
                    busBuf[outBase] += sL * leftGain;
                    busBuf[outBase + 1U] += sR * rightGain;
                }
            }

            mv.cursorFrame += rateRatio;
        }
    }

    // 3. Process child buses leaf-to-root (depth maxDepth down to 1)
    for (uint32_t d = maxDepth; d > 0U; --d) {
        for (size_t bIdx = 1; bIdx < mixBuses.size(); ++bIdx) {
            MixBusState& bus = mixBuses[bIdx];
            if (!bus.audible || bus.depth != d) {
                continue;
            }
            processBusEffects(bus, chunkFrames, outputSampleRateHz);
            const uint32_t parentIdx = (bus.parentIndex < mixBuses.size()) ? bus.parentIndex : 0U;
            if (mixBuses[parentIdx].audible && parentIdx != bIdx) {
                const float g = bus.gain;
                float* dst = mixBuses[parentIdx].stereoBuffer.data();
                for (uint32_t f = 0; f < chunkFrames; ++f) {
                    const size_t idx = static_cast<size_t>(f) * 2U;
                    dst[idx] += bus.stereoBuffer[idx] * g;
                    dst[idx + 1U] += bus.stereoBuffer[idx + 1U] * g;
                }
            }
        }
    }

    // 4. Process Master bus (index 0) and write clamped output
    const size_t totalOut = static_cast<size_t>(chunkFrames) * static_cast<size_t>(outChannels);
    if (mixBuses.empty() || !mixBuses[0].audible) {
        std::fill_n(outSamples, totalOut, 0.0F);
        return;
    }

    MixBusState& master = mixBuses[0];
    processBusEffects(master, chunkFrames, outputSampleRateHz);
    const float mGain = master.gain;

    for (uint32_t f = 0; f < chunkFrames; ++f) {
        const size_t srcIdx = static_cast<size_t>(f) * 2U;
        const float rawL = master.stereoBuffer[srcIdx] * mGain;
        const float rawR = master.stereoBuffer[srcIdx + 1U] * mGain;
        const float outL = std::isfinite(rawL) ? std::clamp(rawL, -1.0F, 1.0F) : 0.0F;
        const float outR = std::isfinite(rawR) ? std::clamp(rawR, -1.0F, 1.0F) : 0.0F;
        const size_t dstBase = static_cast<size_t>(f) * static_cast<size_t>(outChannels);
        if (outChannels == 1U) {
            outSamples[dstBase] = std::clamp(0.5F * (outL + outR), -1.0F, 1.0F);
        } else {
            outSamples[dstBase] = outL;
            outSamples[dstBase + 1U] = outR;
            for (uint32_t ch = 2U; ch < outChannels; ++ch) {
                outSamples[dstBase + ch] = ((ch & 1U) == 0U) ? outL : outR;
            }
        }
    }
}

} // namespace

void mixAudioBlock(AudioCommandQueue<512>& queue, std::span<MixVoiceState> mixVoices,
                   std::span<MixBusState> mixBuses,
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
        applyCommand(cmd, mixVoices, mixBuses, sharedVoiceStates, masterVolume);
    }

    if (outputSampleRateHz == 0U) {
        std::fill_n(outSamples, static_cast<size_t>(frameCount) * static_cast<size_t>(outChannels),
                    0.0F);
        return;
    }

    // 2. Mix in bounded chunks <= kMaxMixChunkFrames
    uint32_t framesLeft = frameCount;
    uint32_t frameOffset = 0U;
    while (framesLeft > 0U) {
        const uint32_t chunkFrames = std::min(framesLeft, kMaxMixChunkFrames);
        float* chunkOut =
            outSamples + (static_cast<size_t>(frameOffset) * static_cast<size_t>(outChannels));
        mixChunk(mixVoices, mixBuses, sharedVoiceStates, outputSampleRateHz, chunkOut, chunkFrames,
                 outChannels);
        frameOffset += chunkFrames;
        framesLeft -= chunkFrames;
    }
}

} // namespace eng::audio
