/// @file editor_panel.h
/// @brief Panel interface and shared editor execution context.
///
/// Purpose:
/// Establishes the reusable panel contract and non-owning shared context for all
/// dockable panels in the Hikari Editor.
///
/// Invariants & Rules:
/// - Built ONLY when ANTERAY_BUILD_EDITOR=ON.
/// - Exception-free and RTTI-free.
/// - Does not own World or Conductor.
///
/// Thread Safety:
/// Main thread only.

#pragma once

#include "core/math.h"
#include "framework/simulation_state.h"

#include <cstdint>
#include <string_view>

namespace eng {
class FrameTelemetryTracker;
} // namespace eng

namespace eng {
class JobSystem;
} // namespace eng

namespace eng::world {
class World;
} // namespace eng::world

namespace eng::framework {
class Conductor;
class RuntimeSession;
} // namespace eng::framework

namespace eng::rhi {
class RhiDevice;
} // namespace eng::rhi

namespace eng::render {
class AssetManager;
class SceneRenderer;
} // namespace eng::render

namespace eng::audio {
class AudioSystem;
} // namespace eng::audio

namespace eng::editor {

class AudioEditorService;
class SelectionModel;
class EditorCamera;
class EditorEngine;

/// @struct EditorContext
/// @brief Non-owning execution context passed to editor panels each frame.
struct EditorContext {
    world::World* world{nullptr};
    framework::Conductor* conductor{nullptr};
    framework::RuntimeSession* runtimeSession{nullptr};
    audio::AudioSystem* audioSystem{nullptr};
    AudioEditorService* audioService{nullptr};
    rhi::RhiDevice* rhiDevice{nullptr};
    render::AssetManager* assetManager{nullptr};
    render::SceneRenderer* sceneRenderer{nullptr};
    JobSystem* jobSystem{nullptr};
    EditorEngine* editorEngine{nullptr};
    SelectionModel* selection{nullptr};
    EditorCamera* editorCamera{nullptr};

    void* viewportTextureId{nullptr};
    void* logoTextureId{nullptr};
    uint32_t sceneRenderWidth{0};
    uint32_t sceneRenderHeight{0};
    bool gpuRenderingActive{false};
    bool requestViewportResize{false};
    uint32_t requestedViewportWidth{0};
    uint32_t requestedViewportHeight{0};
    Mat4 viewportCameraViewProj{Mat4::identity()};

    uint64_t selectedEntityId{0};
    framework::SimulationState simulationState{framework::SimulationState::Edit};
    bool isRuntimeActive{false};
    bool isSimulating{false};
    bool isPaused{false};
    bool useGameplayCameraInPie{true};
    bool gameplayCameraActive{false};
    bool isGameplayInputCaptured{false};

    uint32_t windowWidth{1280};
    uint32_t windowHeight{720};
    float fontScale{1.0F};

    float lastFrameTimeMs{16.6F};
    float currentFps{60.0F};
    float averageFps{60.0F};
    float minFps{60.0F};
    float maxFps{60.0F};
    float averageFrameTimeMs{16.6F};
    float minFrameTimeMs{16.6F};
    float maxFrameTimeMs{16.6F};
    float cpuTimeMs{2.0F};
    float averageCpuTimeMs{2.0F};
    bool hasGpuTiming{false};
    float gpuTimeMs{0.0F};
    float averageGpuTimeMs{0.0F};
    const FrameTelemetryTracker* telemetry{nullptr};

    uint32_t lastDrawCalls{0};
    uint32_t lastVertices{0};
    uint32_t lastIndices{0};
    uint32_t lastSceneDrawCalls{0};
    uint32_t lastSceneShadowDrawCalls{0};
    uint32_t lastSceneTriangles{0};
    uint32_t lastSceneVertices{0};
    uint64_t executedPasses{0};

    bool isSceneDirty{false};
    bool requestMarkDirty{false};

    void markDirty() noexcept {
        if (!isRuntimeActive) {
            requestMarkDirty = true;
        }
    }
};

/// @class EditorPanel
/// @brief Base contract for an extensible, dockable editor panel.
class EditorPanel {
public:
    virtual ~EditorPanel() = default;

    /// Unique programmatic identifier (used in dockspace and layout queries).
    [[nodiscard]] virtual std::string_view getId() const noexcept = 0;

    /// Human-readable title displayed in the panel tab and window menu.
    [[nodiscard]] virtual std::string_view getDisplayName() const noexcept = 0;

    /// Logical category for menu grouping (e.g., "General", "Scene", "Profiling").
    [[nodiscard]] virtual std::string_view getCategory() const noexcept { return "General"; }

    /// Whether this panel is currently open/visible.
    [[nodiscard]] virtual bool isOpen() const noexcept { return isOpen_; }

    /// Toggles or sets panel visibility.
    virtual void setOpen(bool open) noexcept { isOpen_ = open; }

    /// Renders panel content using Dear ImGui.
    virtual void draw(EditorContext& ctx) = 0;

protected:
    bool isOpen_{true};
};

} // namespace eng::editor
