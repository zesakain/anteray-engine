/// @file audio_panel.cpp
/// @brief Dockable Audio Asset Browser, Preview, Mixer, and Live Diagnostics panel.

#include "panels/audio_panel.h"

#include "audio/audio_effect.h"
#include "audio/audio_system.h"
#include "render/asset_manager.h"

#include <array>
#include <filesystem>
#include <imgui.h>
#include <string>

namespace eng::editor {
namespace {

[[nodiscard]] const char* sampleFormatName(audio::AudioSampleFormat fmt) noexcept {
    switch (fmt) {
    case audio::AudioSampleFormat::Int16:
        return "PCM Int16";
    case audio::AudioSampleFormat::Float32:
        return "IEEE Float32";
    case audio::AudioSampleFormat::Unknown:
        return "Unknown";
    }
    return "Unknown";
}

[[nodiscard]] const char* effectTypeName(audio::AudioEffectType t) noexcept {
    switch (t) {
    case audio::AudioEffectType::None:
        return "None";
    case audio::AudioEffectType::Gain:
        return "Gain";
    case audio::AudioEffectType::LowPass:
        return "LowPass";
    case audio::AudioEffectType::HighPass:
        return "HighPass";
    }
    return "None";
}

[[nodiscard]] const char* voiceStateLabel(audio::VoiceState s) noexcept {
    switch (s) {
    case audio::VoiceState::Idle:
        return "Idle";
    case audio::VoiceState::Playing:
        return "Playing";
    case audio::VoiceState::Paused:
        return "Paused";
    case audio::VoiceState::Stopping:
        return "Stopping";
    case audio::VoiceState::Retired:
        return "Retired";
    }
    return "Unknown";
}

} // namespace

void AudioPanel::draw(EditorContext& ctx) {
    if (!isOpen_) {
        return;
    }

    if (ImGui::Begin(getDisplayName().data(), &isOpen_)) {
        if (ctx.audioSystem == nullptr || !ctx.audioSystem->isInitialized()) {
            ImGui::TextDisabled("AudioSystem is not initialized.");
            ImGui::End();
            return;
        }

        if (ImGui::BeginTabBar("AudioPanelTabs")) {
            if (ImGui::BeginTabItem("Assets & Preview")) {
                drawAssetBrowserAndPreview(ctx);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Mixer")) {
                drawMixer(ctx);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Diagnostics")) {
                drawDiagnostics(ctx);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void AudioPanel::drawAssetBrowserAndPreview(EditorContext& ctx) {
    const std::filesystem::path scanRoot =
        (ctx.assetManager != nullptr && !ctx.assetManager->getProjectRoot().empty())
            ? ctx.assetManager->getProjectRoot()
            : std::filesystem::current_path();

    if (!assetsScanned_ || ImGui::Button("Rescan Audio Assets")) {
        discoveredAssets_ = AudioEditorService::discoverAudioAssets(scanRoot);
        assetsScanned_ = true;
        if (selectedAssetIndex_ >= static_cast<int32_t>(discoveredAssets_.size())) {
            selectedAssetIndex_ = -1;
        }
    }
    ImGui::SameLine();
    ImGui::Text("Root: %s (%zu files)", scanRoot.generic_string().c_str(),
                discoveredAssets_.size());

    ImGui::Separator();

    if (ImGui::BeginChild("AudioAssetList", ImVec2(0.0F, 180.0F), true)) {
        for (int32_t i = 0; i < static_cast<int32_t>(discoveredAssets_.size()); ++i) {
            const auto& item = discoveredAssets_[static_cast<size_t>(i)];
            const bool selected = (selectedAssetIndex_ == i);
            std::string label = item.relativePath + " [" + item.statusText + "]";
            if (ImGui::Selectable(label.c_str(), selected)) {
                selectedAssetIndex_ = i;
            }
        }
        if (discoveredAssets_.empty()) {
            ImGui::TextDisabled("No audio files discovered under project root.");
        }
    }
    ImGui::EndChild();

    if (selectedAssetIndex_ >= 0 &&
        selectedAssetIndex_ < static_cast<int32_t>(discoveredAssets_.size())) {
        const auto& asset = discoveredAssets_[static_cast<size_t>(selectedAssetIndex_)];
        ImGui::Separator();
        ImGui::Text("File: %s", asset.relativePath.c_str());
        ImGui::Text("Format: %s | Status: %s", asset.extension.c_str(), asset.statusText.c_str());
        if (asset.valid) {
            ImGui::Text("Sample Rate: %u Hz | Channels: %u | Frames: %llu", asset.sampleRateHz,
                        asset.channels, static_cast<unsigned long long>(asset.frameCount));
            ImGui::Text("Duration: %.2f s | Decoded Format: %s", asset.durationSeconds,
                        sampleFormatName(asset.sampleFormat));

            if (ctx.audioService != nullptr) {
                float vol = ctx.audioService->getPreviewVolume();
                if (ImGui::SliderFloat("Preview Volume", &vol, 0.0F, 2.0F, "%.2f")) {
                    ctx.audioService->setPreviewVolume(vol);
                }

                const auto pState = ctx.audioService->getPreviewState();
                if (ImGui::Button("Play")) {
                    (void)ctx.audioService->playPreview(asset.filePath);
                }
                ImGui::SameLine();
                if (pState == audio::PlaybackState::Playing) {
                    if (ImGui::Button("Pause")) {
                        (void)ctx.audioService->pausePreview();
                    }
                } else if (pState == audio::PlaybackState::Paused) {
                    if (ImGui::Button("Resume")) {
                        (void)ctx.audioService->resumePreview();
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Stop")) {
                    ctx.audioService->stopPreview();
                }
            }
        } else {
            ImGui::TextColored(ImVec4(0.95F, 0.4F, 0.35F, 1.0F), "Cannot preview: %s",
                               asset.statusText.c_str());
        }
    }
}

void AudioPanel::drawMixer(EditorContext& ctx) {
    auto* sys = ctx.audioSystem;
    float masterVol = sys->getMasterVolume();
    if (ImGui::SliderFloat("Master Volume", &masterVol, 0.0F, 2.0F, "%.2f")) {
        sys->setMasterVolume(masterVol);
    }

    ImGui::InputText("New Bus Name", newBusName_.data(), newBusName_.size());
    ImGui::SameLine();
    if (ImGui::Button("Create Bus")) {
        auto res = sys->createBus(newBusName_.data(), sys->getMasterBus());
        if (!res.hasValue()) {
            mixerErrorText_ = std::string(res.error().message);
        } else {
            mixerErrorText_.clear();
        }
    }

    if (!mixerErrorText_.empty()) {
        ImGui::TextColored(ImVec4(0.95F, 0.35F, 0.35F, 1.0F), "Mixer Error: %s",
                           mixerErrorText_.c_str());
    }

    ImGui::Separator();

    std::array<audio::AudioBusHandle, audio::kMaxAudioBuses> buses{};
    const uint32_t busCount = sys->enumerateBuses(buses);

    for (uint32_t i = 0U; i < busCount; ++i) {
        const audio::AudioBusHandle bus = buses[i];
        const audio::AudioBusInfo info = sys->getBusInfo(bus);
        if (!info.valid) {
            continue;
        }
        const std::string_view name = sys->getBusName(bus);
        const bool isMaster = (bus == sys->getMasterBus());

        ImGui::PushID(static_cast<int>(i));
        std::string header = std::string(name.empty() ? "Bus" : name);
        if (isMaster) {
            header += " (Master)";
        }
        if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            float gain = info.gain;
            if (ImGui::SliderFloat("Gain", &gain, 0.0F, 2.0F, "%.2f")) {
                (void)sys->setBusGain(bus, gain);
            }
            bool muted = info.muted;
            if (ImGui::Checkbox("Mute", &muted)) {
                (void)sys->setBusMuted(bus, muted);
            }
            ImGui::SameLine();
            bool solo = info.solo;
            if (ImGui::Checkbox("Solo", &solo)) {
                (void)sys->setBusSolo(bus, solo);
            }
            ImGui::SameLine();
            bool active = info.active;
            if (ImGui::Checkbox("Active", &active)) {
                (void)sys->setBusActive(bus, active);
            }

            if (!isMaster) {
                const std::string_view parentName = sys->getBusName(info.parentBus);
                if (ImGui::BeginCombo("Parent Bus",
                                      parentName.empty() ? "Master" : parentName.data())) {
                    for (uint32_t p = 0U; p < busCount; ++p) {
                        const auto candidate = buses[p];
                        const std::string_view candName = sys->getBusName(candidate);
                        const bool isSelected = (candidate == info.parentBus);
                        if (ImGui::Selectable(candName.empty() ? "Bus" : candName.data(),
                                              isSelected)) {
                            auto parentRes = sys->setBusParent(bus, candidate);
                            if (!parentRes.hasValue()) {
                                mixerErrorText_ = std::string(parentRes.error().message);
                            } else {
                                mixerErrorText_.clear();
                            }
                        }
                    }
                    ImGui::EndCombo();
                }

                if (ImGui::Button("Destroy Bus")) {
                    auto delRes = sys->destroyBus(bus);
                    if (!delRes.hasValue()) {
                        mixerErrorText_ = std::string(delRes.error().message);
                    } else {
                        mixerErrorText_.clear();
                    }
                    ImGui::TreePop();
                    ImGui::PopID();
                    break;
                }
            }

            // Bus Effects
            if (ImGui::TreeNode("Effects")) {
                for (uint32_t slot = 0U; slot < audio::kMaxEffectsPerBus; ++slot) {
                    audio::AudioEffectParams fx = sys->getBusEffectParams(bus, slot);
                    if (fx.type == audio::AudioEffectType::None) {
                        continue;
                    }
                    ImGui::PushID(static_cast<int>(slot));
                    bool changed = false;
                    ImGui::Text("Slot %u: %s", slot, effectTypeName(fx.type));
                    ImGui::SameLine();
                    changed |= ImGui::Checkbox("Enabled", &fx.enabled);
                    if (fx.type == audio::AudioEffectType::Gain) {
                        changed |= ImGui::SliderFloat("Effect Gain", &fx.gain, 0.0F, 4.0F, "%.2f");
                    } else if (fx.type == audio::AudioEffectType::LowPass ||
                               fx.type == audio::AudioEffectType::HighPass) {
                        changed |= ImGui::SliderFloat("Cutoff (Hz)", &fx.cutoffHz, 20.0F, 20000.0F,
                                                      "%.0f");
                    }
                    if (changed) {
                        (void)sys->setBusEffectParams(bus, slot, fx);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Remove")) {
                        (void)sys->removeBusEffect(bus, slot);
                    }
                    ImGui::PopID();
                }

                if (ImGui::Button("+ Gain")) {
                    (void)sys->addBusEffect(
                        bus, audio::AudioEffectParams{.type = audio::AudioEffectType::Gain,
                                                      .enabled = true,
                                                      .gain = 1.0F});
                }
                ImGui::SameLine();
                if (ImGui::Button("+ LowPass")) {
                    (void)sys->addBusEffect(
                        bus, audio::AudioEffectParams{.type = audio::AudioEffectType::LowPass,
                                                      .enabled = true,
                                                      .cutoffHz = 1500.0F});
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HighPass")) {
                    (void)sys->addBusEffect(
                        bus, audio::AudioEffectParams{.type = audio::AudioEffectType::HighPass,
                                                      .enabled = true,
                                                      .cutoffHz = 300.0F});
                }
                ImGui::TreePop();
            }

            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

void AudioPanel::drawDiagnostics(EditorContext& ctx) {
    if (ctx.audioService == nullptr) {
        return;
    }
    const AudioDiagnosticsSnapshot snap = ctx.audioService->collectDiagnostics();

    ImGui::Text("Backend: %s (%s)", snap.backendName.c_str(),
                snap.capabilities.isHeadless ? "Headless" : "Physical");
    ImGui::Text("State: %s | Sample Rate: %u Hz | Buffer Frames: %u",
                audio::audioStateToString(snap.state).data(), snap.capabilities.nativeSampleRateHz,
                snap.capabilities.actualBufferFrames);
    ImGui::Text("Active Voices: %u / %u", snap.activeVoiceCount,
                snap.capabilities.maxConcurrentVoices);
    ImGui::Text("Callbacks: %llu | Dropped Cmds: %llu | Dropped Events: %llu",
                static_cast<unsigned long long>(snap.callbackCount),
                static_cast<unsigned long long>(snap.droppedCommandCount),
                static_cast<unsigned long long>(snap.droppedEventCount));
    ImGui::Text("Cache: %zu / %zu bytes | Clips: %u | Hits: %llu | Misses: %llu | Evictions: %llu",
                snap.cacheStats.usedClipBytes + snap.cacheStats.usedStreamBufferBytes,
                snap.cacheStats.budgetBytes, snap.cacheStats.loadedClipCount,
                static_cast<unsigned long long>(snap.cacheStats.cacheHits),
                static_cast<unsigned long long>(snap.cacheStats.cacheMisses),
                static_cast<unsigned long long>(snap.cacheStats.evictionCount));

    ImGui::Separator();
    ImGui::Text("Output Devices (%zu):", snap.outputDevices.size());
    for (const auto& dev : snap.outputDevices) {
        ImGui::BulletText("%s (%u Hz, %u ch)%s", dev.name.data(), dev.defaultSampleRateHz,
                          dev.maxChannels, dev.isDefault ? " [Default]" : "");
    }

    ImGui::Separator();
    ImGui::Text("Active Voices (%zu):", snap.activeVoices.size());
    for (const auto& v : snap.activeVoices) {
        const std::string_view busName = ctx.audioSystem->getBusName(v.bus);
        ImGui::BulletText("Voice[%u:%u] | %s | Bus: %s | %s", v.voice.index, v.voice.generation,
                          voiceStateLabel(v.state), busName.empty() ? "Master" : busName.data(),
                          v.isStreaming ? "Stream" : "Clip");
    }
}

} // namespace eng::editor
