/// @file console_panel.cpp
/// @brief Structured log console panel implementation with log level badges and detail preview.

#include "panels/console_panel.h"

#include "core/log.h"
#include "core/time/cpu_profiler.h"
#include "editor/editor_theme.h"
#include "imgui_utils.h"

#include <algorithm>
#include <cstring>
#include <imgui.h>

namespace eng::editor {

namespace {
size_t s_selectedLogIndex = static_cast<size_t>(-1);
bool s_collapseDuplicates = false;
} // namespace

void ConsolePanel::draw([[maybe_unused]] EditorContext& ctx) {
    ENG_CPU_PROFILE_SCOPE(ConsoleAndTelemetryPanels);
    if (!isOpen_) {
        return;
    }

    if (ImGui::Begin(getDisplayName().data(), &isOpen_)) {
        auto& logger = Logger::defaultLogger();

        // 1. Top Filter Bar
        if (ImGui::Button("Clear")) {
            logger.clear();
            s_selectedLogIndex = static_cast<size_t>(-1);
        }
        ImGui::SameLine();

        const auto& theme = getActiveThemeColors();

        // Level filter buttons
        auto drawFilterBtn = [this, &theme](int levelIdx, const char* name, ImVec4 color) {
            bool isSelected = (selectedLogLevel_ == levelIdx);
            if (isSelected) {
                ImGui::PushStyleColor(ImGuiCol_Button, color);
                ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textInverse));
            }
            if (ImGui::Button(name)) {
                selectedLogLevel_ = levelIdx;
            }
            if (isSelected) {
                ImGui::PopStyleColor(2);
            }
            ImGui::SameLine();
        };

        drawFilterBtn(0, "All", toImVec4(theme.accentPrimary));
        drawFilterBtn(1, "Info", toImVec4(theme.statusInfo));
        drawFilterBtn(2, "Warning", toImVec4(theme.statusWarning));
        drawFilterBtn(3, "Error", toImVec4(theme.statusError));

        ImGui::SetNextItemWidth(140.0F);
        ImGui::InputTextWithHint("##LogSearch", "Search logs...", filterBuffer_.data(),
                                 filterBuffer_.size());

        ImGui::SameLine();
        ImGui::Checkbox("Auto-Scroll", &autoScroll_);
        ImGui::SameLine();
        ImGui::Checkbox("Collapse", &s_collapseDuplicates);

        ImGui::SameLine();
        ImGui::TextDisabled("| %zu / %zu entries", logger.count(), logger.capacity());

        ImGui::Separator();

        // 2. Split view: Log table (top 75%) and Detail preview pane (bottom 25%)
        float totalHeight = ImGui::GetContentRegionAvail().y;
        float tableHeight =
            (s_selectedLogIndex < logger.count()) ? (totalHeight - 75.0F) : totalHeight;

        ImGui::BeginChild("LogTableRegion", ImVec2(0.0F, tableHeight), false);

        if (ImGui::BeginTable("ConsoleTable", 3,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 65.0F);
            ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthFixed, 85.0F);
            ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();

            auto renderLogRow = [&](size_t i, const LogRecord* record) {
                ImGui::TableNextRow();

                // Column 1: Level badge
                ImGui::TableSetColumnIndex(0);
                ImVec4 badgeColor = toImVec4(theme.textSecondary);
                if (record->level == LogLevel::Info) {
                    badgeColor = toImVec4(theme.statusInfo);
                } else if (record->level == LogLevel::Warning) {
                    badgeColor = toImVec4(theme.statusWarning);
                } else if (record->level >= LogLevel::Error) {
                    badgeColor = toImVec4(theme.statusError);
                }

                bool isSelected = (s_selectedLogIndex == i);
                char rowId[32];
                std::snprintf(rowId, sizeof(rowId), "[%s]##%zu", toString(record->level).data(), i);
                if (ImGui::Selectable(rowId, isSelected, ImGuiSelectableFlags_SpanAllColumns)) {
                    s_selectedLogIndex = i;
                }

                // Column 2: Category
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("System");

                // Column 3: Message
                ImGui::TableSetColumnIndex(2);
                ImGui::TextColored(badgeColor, "%.*s", static_cast<int>(record->messageLength),
                                   record->message.data());
            };

            const bool isUnfiltered = (selectedLogLevel_ == 0 && filterBuffer_[0] == '\0');
            if (isUnfiltered) {
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(logger.count()));
                while (clipper.Step()) {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                        const size_t i = static_cast<size_t>(row);
                        const auto* record = logger.peek(i);
                        if (record != nullptr) {
                            renderLogRow(i, record);
                        }
                    }
                }
            } else {
                for (size_t i = 0; i < logger.count(); ++i) {
                    const auto* record = logger.peek(i);
                    if (record == nullptr) {
                        continue;
                    }

                    // Filter by level
                    if (selectedLogLevel_ == 1 && record->level < LogLevel::Info) {
                        continue;
                    }
                    if (selectedLogLevel_ == 2 && record->level < LogLevel::Warning) {
                        continue;
                    }
                    if (selectedLogLevel_ == 3 && record->level < LogLevel::Error) {
                        continue;
                    }

                    // Filter by search text
                    if (filterBuffer_[0] != '\0') {
                        std::string_view msg(record->message.data(), record->messageLength);
                        if (msg.find(filterBuffer_.data()) == std::string_view::npos) {
                            continue;
                        }
                    }

                    renderLogRow(i, record);
                }
            }

            if (autoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0F);
            }

            ImGui::EndTable();
        }
        ImGui::EndChild();

        // 3. Detail Preview Pane
        if (s_selectedLogIndex < logger.count()) {
            const auto* record = logger.peek(s_selectedLogIndex);
            if (record != nullptr) {
                ImGui::Separator();
                ImGui::BeginChild("LogDetailRegion", ImVec2(0.0F, 0.0F), true);
                ImGui::TextColored(toImVec4(theme.accentPrimary), "Selected Log Details:");
                ImGui::SameLine();
                if (ImGui::SmallButton("Copy")) {
                    char copyBuf[512];
                    const size_t copyLen = std::min(record->messageLength, sizeof(copyBuf) - 1);
                    std::memcpy(copyBuf, record->message.data(), copyLen);
                    copyBuf[copyLen] = '\0';
                    ImGui::SetClipboardText(copyBuf);
                }
                ImGui::Text("Level: %s | Thread ID: Main", toString(record->level).data());
                ImGui::TextWrapped("%.*s", static_cast<int>(record->messageLength),
                                   record->message.data());
                ImGui::EndChild();
            }
        }
    }
    ImGui::End();
}

} // namespace eng::editor
