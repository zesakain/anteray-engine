/// @file editor_theme.cpp
/// @brief Theme application, design tokens, and desktop typography implementation for Dear ImGui.

#include "editor/editor_theme.h"

#include "core/log.h"

#include <fstream>
#include <imgui.h>

namespace eng::editor {

namespace {

ThemeType s_activeThemeType = ThemeType::Dark;
ThemeColors s_activeColors = ThemeColors::anterayDark();
ImFont* s_bodyFont = nullptr;
ImFont* s_headingFont = nullptr;
ImFont* s_secondaryFont = nullptr;
ImFont* s_monoFont = nullptr;
int s_pushedFontDepth = 0;

inline ImVec4 toImVec4(const Color4f& c) noexcept {
    return ImVec4(c.r, c.g, c.b, c.a);
}

} // namespace

void applyEditorTheme(ThemeType type) {
    s_activeThemeType = type;
    switch (type) {
    case ThemeType::Midnight:
        applyEditorTheme(ThemeColors::anterayMidnight());
        break;
    case ThemeType::Light:
        applyEditorTheme(ThemeColors::anterayLight());
        break;
    case ThemeType::Dark:
    default:
        applyEditorTheme(ThemeColors::anterayDark());
        break;
    }
}

void applyEditorTheme(const ThemeColors& colors) {
    s_activeColors = colors;

    if (ImGui::GetCurrentContext() == nullptr) {
        return;
    }

    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* imColors = style.Colors;

    // Base surface & text
    imColors[ImGuiCol_Text] = toImVec4(colors.textPrimary);
    imColors[ImGuiCol_TextDisabled] = toImVec4(colors.textDisabled);
    imColors[ImGuiCol_WindowBg] = toImVec4(colors.backgroundPanel);
    imColors[ImGuiCol_ChildBg] = toImVec4(colors.backgroundWorkspace);
    imColors[ImGuiCol_PopupBg] = toImVec4(colors.surfacePopup);

    // Borders & dividers
    imColors[ImGuiCol_Border] = toImVec4(colors.borderSubtle);
    imColors[ImGuiCol_BorderShadow] = ImVec4(0.0F, 0.0F, 0.0F, 0.0F);

    // Frame inputs (InputText, Checkbox, Slider, etc.)
    imColors[ImGuiCol_FrameBg] = toImVec4(colors.buttonNormal);
    imColors[ImGuiCol_FrameBgHovered] = toImVec4(colors.buttonHovered);
    imColors[ImGuiCol_FrameBgActive] = toImVec4(colors.buttonActive);

    // Title bar & headers
    imColors[ImGuiCol_TitleBg] = toImVec4(colors.backgroundApp);
    imColors[ImGuiCol_TitleBgActive] = toImVec4(colors.surfaceHeader);
    imColors[ImGuiCol_TitleBgCollapsed] = toImVec4(colors.backgroundApp);
    imColors[ImGuiCol_MenuBarBg] = toImVec4(colors.backgroundApp);

    // Scrollbars & grabs
    imColors[ImGuiCol_ScrollbarBg] = toImVec4(colors.scrollbarTrack);
    imColors[ImGuiCol_ScrollbarGrab] = toImVec4(colors.scrollbarThumb);
    imColors[ImGuiCol_ScrollbarGrabHovered] = toImVec4(colors.scrollbarThumbHovered);
    imColors[ImGuiCol_ScrollbarGrabActive] = toImVec4(colors.scrollbarThumbActive);

    // Interactive controls & selections
    imColors[ImGuiCol_CheckMark] = toImVec4(colors.accentPrimary);
    imColors[ImGuiCol_SliderGrab] = toImVec4(colors.accentPrimary);
    imColors[ImGuiCol_SliderGrabActive] = toImVec4(colors.accentHovered);

    imColors[ImGuiCol_Button] = toImVec4(colors.buttonNormal);
    imColors[ImGuiCol_ButtonHovered] = toImVec4(colors.buttonHovered);
    imColors[ImGuiCol_ButtonActive] = toImVec4(colors.buttonActive);

    imColors[ImGuiCol_Header] = toImVec4(colors.surfaceHeader);
    imColors[ImGuiCol_HeaderHovered] = toImVec4(colors.buttonHovered);
    imColors[ImGuiCol_HeaderActive] = toImVec4(colors.accentPrimary);

    imColors[ImGuiCol_Separator] = toImVec4(colors.splitterNormal);
    imColors[ImGuiCol_SeparatorHovered] = toImVec4(colors.splitterHovered);
    imColors[ImGuiCol_SeparatorActive] = toImVec4(colors.splitterActive);

    imColors[ImGuiCol_ResizeGrip] = ImVec4(0.0F, 0.0F, 0.0F, 0.0F);
    imColors[ImGuiCol_ResizeGripHovered] = toImVec4(colors.accentPrimary);
    imColors[ImGuiCol_ResizeGripActive] = toImVec4(colors.accentHovered);

    // Docking & tabs
    imColors[ImGuiCol_Tab] = toImVec4(colors.surfaceHeader);
    imColors[ImGuiCol_TabHovered] = toImVec4(colors.surfaceElevated);
    imColors[ImGuiCol_TabActive] = toImVec4(colors.backgroundPanel);
    imColors[ImGuiCol_TabUnfocused] = toImVec4(colors.backgroundApp);
    imColors[ImGuiCol_TabUnfocusedActive] = toImVec4(colors.surfaceHeader);
    imColors[ImGuiCol_TabSelectedOverline] = toImVec4(colors.accentPrimary);
    imColors[ImGuiCol_TabDimmedSelectedOverline] = toImVec4(colors.borderMedium);

#if defined(ImGuiConfigFlags_DockingEnable)
    imColors[ImGuiCol_DockingPreview] =
        ImVec4(colors.accentPrimary.r, colors.accentPrimary.g, colors.accentPrimary.b, 0.30F);
    imColors[ImGuiCol_DockingEmptyBg] = toImVec4(colors.backgroundWorkspace);
#endif
    imColors[ImGuiCol_DragDropTarget] = toImVec4(colors.accentHovered);

    // Tables
    imColors[ImGuiCol_TableHeaderBg] = toImVec4(colors.surfaceHeader);
    imColors[ImGuiCol_TableBorderStrong] = toImVec4(colors.borderMedium);
    imColors[ImGuiCol_TableBorderLight] = toImVec4(colors.borderSubtle);
    imColors[ImGuiCol_TableRowBg] = ImVec4(0.0F, 0.0F, 0.0F, 0.0F);
    imColors[ImGuiCol_TableRowBgAlt] =
        ImVec4(colors.surfaceHeader.r, colors.surfaceHeader.g, colors.surfaceHeader.b, 0.40F);

    // Plots & highlights
    imColors[ImGuiCol_PlotLines] = toImVec4(colors.statusInfo);
    imColors[ImGuiCol_PlotLinesHovered] = toImVec4(colors.accentHovered);
    imColors[ImGuiCol_PlotHistogram] = toImVec4(colors.accentPrimary);
    imColors[ImGuiCol_PlotHistogramHovered] = toImVec4(colors.accentHovered);
    imColors[ImGuiCol_TextSelectedBg] = toImVec4(colors.selectionActive);
    imColors[ImGuiCol_NavHighlight] = toImVec4(colors.borderFocus);

    // Spacing and sizing tokens (professional studio desktop aesthetic)
    style.WindowRounding = ThemeMetrics::kWindowRounding;
    style.ChildRounding = ThemeMetrics::kChildRounding;
    style.FrameRounding = ThemeMetrics::kFrameRounding;
    style.PopupRounding = ThemeMetrics::kPopupRounding;
    style.ScrollbarRounding = ThemeMetrics::kScrollbarRounding;
    style.GrabRounding = ThemeMetrics::kGrabRounding;
    style.TabRounding = ThemeMetrics::kTabRounding;

    style.WindowBorderSize = ThemeMetrics::kWindowBorderSize;
    style.ChildBorderSize = ThemeMetrics::kChildBorderSize;
    style.PopupBorderSize = ThemeMetrics::kPopupBorderSize;
    style.FrameBorderSize = ThemeMetrics::kFrameBorderSize;
    style.TabBorderSize = ThemeMetrics::kTabBorderSize;

    style.WindowPadding = ImVec2(ThemeMetrics::kWindowPaddingX, ThemeMetrics::kWindowPaddingY);
    style.FramePadding = ImVec2(ThemeMetrics::kFramePaddingX, ThemeMetrics::kFramePaddingY);
    style.ItemSpacing = ImVec2(ThemeMetrics::kItemSpacingX, ThemeMetrics::kItemSpacingY);
    style.ItemInnerSpacing =
        ImVec2(ThemeMetrics::kItemInnerSpacingX, ThemeMetrics::kItemInnerSpacingY);
    style.CellPadding = ImVec2(ThemeMetrics::kCellPaddingX, ThemeMetrics::kCellPaddingY);
    style.IndentSpacing = ThemeMetrics::kIndentSpacing;
    style.ScrollbarSize = ThemeMetrics::kScrollbarSize;
    style.GrabMinSize = ThemeMetrics::kGrabMinSize;
    style.TabBarBorderSize = 1.0F;
    style.TabBarOverlineSize = 2.0F;
#if defined(ImGuiConfigFlags_DockingEnable)
    style.DockingSeparatorSize = ThemeMetrics::kSplitterSize;
#endif
    style.WindowMenuButtonPosition = ImGuiDir_Right;
    style.ColorButtonPosition = ImGuiDir_Right;
    style.HoverStationaryDelay = ThemeMotion::kHoverDurationSec;
    style.HoverDelayNormal = ThemeMotion::kHoverDurationSec;
    style.HoverDelayShort = ThemeMotion::kHoverDurationSec * 0.5F;
}

ThemeType getActiveThemeType() noexcept {
    return s_activeThemeType;
}

const ThemeColors& getActiveThemeColors() noexcept {
    return s_activeColors;
}

const char* getThemeName(ThemeType type) noexcept {
    switch (type) {
    case ThemeType::Dark:
        return "ANTERAY Dark";
    case ThemeType::Midnight:
        return "ANTERAY Midnight";
    case ThemeType::Light:
        return "ANTERAY Light";
    default:
        return "Unknown";
    }
}

ThemeType themeTypeFromName(std::string_view name) noexcept {
    // Preserve legacy "Hikari *" theme names so existing editor_preferences.json files load
    // cleanly.
    if (name == "ANTERAY Midnight" || name == "Hikari Midnight" || name == "Midnight") {
        return ThemeType::Midnight;
    }
    if (name == "ANTERAY Light" || name == "Hikari Light" || name == "Light") {
        return ThemeType::Light;
    }
    return ThemeType::Dark;
}

bool loadEditorFonts(float fontScale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    s_bodyFont = nullptr;
    s_headingFont = nullptr;
    s_secondaryFont = nullptr;
    s_monoFont = nullptr;

    const float clampedScale =
        (fontScale >= ThemeTypography::kMinFontScale && fontScale <= ThemeTypography::kMaxFontScale)
            ? fontScale
            : 1.0F;
    const float bodySize = ThemeTypography::kBodySize * clampedScale;
    const float headingSize = ThemeTypography::kHeadingSize * clampedScale;
    const float secondarySize = ThemeTypography::kSecondarySize * clampedScale;
    const float monoSize = ThemeTypography::kMonospaceSize * clampedScale;

    static const ImWchar glyphRanges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin Supplement
        0x2000, 0x206F, // General Punctuation
        0x2190, 0x21FF, // Arrows
        0x2200, 0x22FF, // Mathematical Operators
        0x25A0, 0x25FF, // Geometric Shapes (▶, ◀, ■, ●, ⊞, etc.)
        0x2600, 0x26FF, // Miscellaneous Symbols (⚙, ⚠, etc.)
        0x2700, 0x27BF, // Dingbats (✓, ✕, etc.)
        0,
    };

    const char* uiFontCandidates[] = {
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };

    const char* monoFontCandidates[] = {
        "C:/Windows/Fonts/consola.ttf",
        "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    };

    const char* loadedUiPath = nullptr;
    for (const char* path : uiFontCandidates) {
        std::ifstream f(path, std::ios::binary);
        if (f.good()) {
            loadedUiPath = path;
            break;
        }
    }

    if (loadedUiPath != nullptr) {
        s_bodyFont = io.Fonts->AddFontFromFileTTF(loadedUiPath, bodySize, nullptr, glyphRanges);
        s_headingFont =
            io.Fonts->AddFontFromFileTTF(loadedUiPath, headingSize, nullptr, glyphRanges);
        s_secondaryFont =
            io.Fonts->AddFontFromFileTTF(loadedUiPath, secondarySize, nullptr, glyphRanges);
    }

    for (const char* path : monoFontCandidates) {
        std::ifstream f(path, std::ios::binary);
        if (f.good()) {
            s_monoFont = io.Fonts->AddFontFromFileTTF(path, monoSize, nullptr, glyphRanges);
            if (s_monoFont != nullptr) {
                break;
            }
        }
    }

    if (s_bodyFont != nullptr) {
        io.FontDefault = s_bodyFont;
        ENG_LOG_INFO("Editor", "Loaded ANTERAY Editor typography hierarchy from system fonts");
        return true;
    }

    s_bodyFont = io.Fonts->AddFontDefault();
    s_headingFont = s_bodyFont;
    s_secondaryFont = s_bodyFont;
    s_monoFont = s_bodyFont;
    ENG_LOG_WARN("Editor", "No system TTF fonts found; using default Dear ImGui bitmap font");
    return false;
}

void pushEditorFont(EditorFontRole role) noexcept {
    if (ImGui::GetCurrentContext() == nullptr) {
        return;
    }
    ImFont* target = s_bodyFont;
    switch (role) {
    case EditorFontRole::Heading:
        target = s_headingFont;
        break;
    case EditorFontRole::Secondary:
        target = s_secondaryFont;
        break;
    case EditorFontRole::Monospace:
        target = s_monoFont;
        break;
    case EditorFontRole::Body:
    default:
        target = s_bodyFont;
        break;
    }
    if (target != nullptr) {
        ImGui::PushFont(target);
        ++s_pushedFontDepth;
    }
}

void popEditorFont() noexcept {
    if (ImGui::GetCurrentContext() == nullptr || s_pushedFontDepth <= 0) {
        return;
    }
    ImGui::PopFont();
    --s_pushedFontDepth;
}

} // namespace eng::editor
