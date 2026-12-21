/// @file audio_panel.h
/// @brief Dockable Audio Asset Browser, Preview, Mixer, and Live Diagnostics panel.

#pragma once

#include "editor/audio_editor_service.h"
#include "editor/editor_panel.h"

#include <array>
#include <string>
#include <vector>

namespace eng::editor {

class AudioPanel final : public EditorPanel {
public:
    AudioPanel() = default;
    ~AudioPanel() override = default;

    [[nodiscard]] std::string_view getId() const noexcept override { return "audio"; }

    [[nodiscard]] std::string_view getDisplayName() const noexcept override { return "Audio"; }

    [[nodiscard]] std::string_view getCategory() const noexcept override { return "Audio"; }

    void draw(EditorContext& ctx) override;

private:
    void drawAssetBrowserAndPreview(EditorContext& ctx);
    void drawMixer(EditorContext& ctx);
    void drawDiagnostics(EditorContext& ctx);

    std::vector<AudioAssetInspection> discoveredAssets_{};
    int32_t selectedAssetIndex_{-1};
    bool assetsScanned_{false};

    std::array<char, 64> newBusName_{"SFX"};
    std::string mixerErrorText_{};
};

} // namespace eng::editor
