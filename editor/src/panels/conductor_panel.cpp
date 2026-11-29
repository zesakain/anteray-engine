/// @file conductor_panel.cpp
/// @brief Two-State Conductor visual state machine and transition control panel implementation.

#include "panels/conductor_panel.h"

#include "editor/editor_theme.h"
#include "framework/conductor.h"
#include "imgui_utils.h"

#include <imgui.h>

namespace eng::editor {

void ConductorPanel::draw(EditorContext& ctx) {
    if (!isOpen_) {
        return;
    }

    if (ImGui::Begin(getDisplayName().data(), &isOpen_)) {
        if (ctx.conductor != nullptr) {
            const auto& theme = getActiveThemeColors();
            auto activeSlot = ctx.conductor->getActiveSlot();
            auto state = ctx.conductor->getState();

            std::string_view slotAName =
                ctx.conductor->getSlotDisplayName(framework::ActiveSlot::SlotA);
            const auto& metaA = ctx.conductor->getSlotMetadata(framework::ActiveSlot::SlotA);

            std::string_view slotBName =
                ctx.conductor->getSlotDisplayName(framework::ActiveSlot::SlotB);
            const auto& metaB = ctx.conductor->getSlotMetadata(framework::ActiveSlot::SlotB);

            // 1. Two-State Mirrored Cards (Slot A vs Slot B)
            ImGui::Columns(2, nullptr, true);

            // Card 1: Slot A
            bool isSlotAActive = (activeSlot == framework::ActiveSlot::SlotA);
            if (isSlotAActive) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, toImVec4(theme.accentSubtle));
            }
            ImGui::BeginChild("SlotACard", ImVec2(0.0F, 110.0F), true);
            if (metaA.displayName.empty()) {
                ImGui::TextColored(isSlotAActive ? toImVec4(theme.accentPrimary)
                                                 : toImVec4(theme.textSecondary),
                                   "State A");
            } else {
                ImGui::TextColored(isSlotAActive ? toImVec4(theme.accentPrimary)
                                                 : toImVec4(theme.textSecondary),
                                   "State A (%.*s)", static_cast<int>(metaA.displayName.size()),
                                   metaA.displayName.data());
            }
            ImGui::Separator();
            if (isSlotAActive) {
                ImGui::TextColored(toImVec4(theme.statusSuccess), "[ACTIVE]");
                ImGui::TextDisabled("Role: Authoritative Execution");
                if (!metaA.description.empty()) {
                    ImGui::TextDisabled("%.*s", static_cast<int>(metaA.description.size()),
                                        metaA.description.data());
                } else {
                    ImGui::TextDisabled("Simulation: Continuous + State A");
                }
            } else {
                ImGui::TextColored(toImVec4(theme.statusWarning), "[STANDBY]");
                ImGui::TextDisabled("Role: Standby Preparation");
                ImGui::TextDisabled("Budget: 0.50 ms/frame");
            }
            ImGui::EndChild();
            if (isSlotAActive) {
                ImGui::PopStyleColor();
            }
            ImGui::NextColumn();

            // Card 2: Slot B
            bool isSlotBActive = (activeSlot == framework::ActiveSlot::SlotB);
            if (isSlotBActive) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg,
                                      toImVec4(theme.statusWarning.withAlpha(0.18F)));
            }
            ImGui::BeginChild("SlotBCard", ImVec2(0.0F, 110.0F), true);
            if (metaB.displayName.empty()) {
                ImGui::TextColored(isSlotBActive ? toImVec4(theme.statusWarning)
                                                 : toImVec4(theme.textSecondary),
                                   "State B");
            } else {
                ImGui::TextColored(isSlotBActive ? toImVec4(theme.statusWarning)
                                                 : toImVec4(theme.textSecondary),
                                   "State B (%.*s)", static_cast<int>(metaB.displayName.size()),
                                   metaB.displayName.data());
            }
            ImGui::Separator();
            if (isSlotBActive) {
                ImGui::TextColored(toImVec4(theme.statusSuccess), "[ACTIVE]");
                ImGui::TextDisabled("Role: Authoritative Execution");
                if (!metaB.description.empty()) {
                    ImGui::TextDisabled("%.*s", static_cast<int>(metaB.description.size()),
                                        metaB.description.data());
                } else {
                    ImGui::TextDisabled("Simulation: Continuous + State B");
                }
            } else {
                ImGui::TextColored(toImVec4(theme.statusWarning), "[STANDBY]");
                ImGui::TextDisabled("Role: Standby Preparation");
                ImGui::TextDisabled("Budget: 0.50 ms/frame");
            }
            ImGui::EndChild();
            if (isSlotBActive) {
                ImGui::PopStyleColor();
            }
            ImGui::NextColumn();

            ImGui::Columns(1);
            ImGui::Separator();
            ImGui::Spacing();

            // 2. Lifecycle State Machine
            const char* stateStr = "Active";
            ImVec4 stateColor = toImVec4(theme.statusSuccess);

            switch (state) {
            case framework::ConductorState::Uninitialized:
                stateStr = "Uninitialized";
                stateColor = toImVec4(theme.textMuted);
                break;
            case framework::ConductorState::Active:
                stateStr = "Active (Authoritative Steady State)";
                stateColor = toImVec4(theme.statusSuccess);
                break;
            case framework::ConductorState::Preparing:
                stateStr = "Preparing (Standby Incremental Budget)";
                stateColor = toImVec4(theme.statusWarning);
                break;
            case framework::ConductorState::Prepared:
                stateStr = "Prepared (Ready to Commit Transition)";
                stateColor = toImVec4(theme.statusInfo);
                break;
            case framework::ConductorState::Committing:
                stateStr = "Committing (Cache Validation <= 0.2ms)";
                stateColor = toImVec4(theme.accentPrimary);
                break;
            case framework::ConductorState::Transitioning:
                stateStr = "Transitioning (Slow-Motion Transition Curve)";
                stateColor = toImVec4(theme.accentHovered);
                break;
            case framework::ConductorState::Terminated:
                stateStr = "Terminated";
                stateColor = toImVec4(theme.statusError);
                break;
            }

            ImGui::Text("Conductor Lifecycle: ");
            ImGui::SameLine();
            ImGui::TextColored(stateColor, "%s", stateStr);
            ImGui::TextDisabled("Committed Transitions: %u",
                                ctx.conductor->getSuccessfulTransitionsCount());

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // 3. Interactive Transition Controls
            if (state == framework::ConductorState::Active) {
                auto targetSlot =
                    isSlotAActive ? framework::ActiveSlot::SlotB : framework::ActiveSlot::SlotA;
                std::string_view targetName = isSlotAActive ? slotBName : slotAName;
                char btnLabel[64];
                std::snprintf(btnLabel, sizeof(btnLabel), "Request Transition to %.*s",
                              static_cast<int>(targetName.size()), targetName.data());
                if (ImGui::Button(btnLabel, ImVec2(-1.0F, 30.0F))) {
                    (void)ctx.conductor->requestTransition(targetSlot, true);
                }
            } else if (state == framework::ConductorState::Prepared) {
                if (ImGui::Button("Commit Transition Switch", ImVec2(200.0F, 30.0F))) {
                    (void)ctx.conductor->executeTransition();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(100.0F, 30.0F))) {
                    ctx.conductor->cancelTransition();
                }
            } else if (state == framework::ConductorState::Preparing) {
                ImGui::TextDisabled("Standby mode is preparing within frame budget...");
                if (ImGui::Button("Cancel Preparation", ImVec2(160.0F, 30.0F))) {
                    ctx.conductor->cancelTransition();
                }
            }
        } else {
            ImGui::TextDisabled("No active Conductor bound");
        }
    }
    ImGui::End();
}

} // namespace eng::editor
