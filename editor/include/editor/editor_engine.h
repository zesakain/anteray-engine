/// @file editor_engine.h
/// @brief Dear ImGui developer tooling and inspection workspace for Hikari.
///
/// Purpose:
/// Provides in-engine developer UI for inspecting the Shared World ECS, monitoring
/// Two-State Conductor execution, profiling frame performance, and viewing structured logs.
///
/// Invariants & Isolation:
/// - Built ONLY when ANTERAY_BUILD_EDITOR=ON (EDITOR=1).
/// - Non-editor builds contain ZERO editor code or ImGui symbols.
/// - Encapsulates Dear ImGui headers entirely within private implementation.
///
/// Ownership and Lifetime:
/// Owned by the editor application. Bound non-owning references to World and Conductor.
///
/// Thread-safety:
/// Must be updated and rendered on the main application thread.

#pragma once

#include "core/time/duration.h"
#include "editor/editor_preferences.h"
#include "render/graphics_settings.h"
#include "render/post_process_types.h"

#include <memory>
#include <optional>
#include <string_view>

namespace eng {
class FrameTelemetryTracker;
class JobSystem;
} // namespace eng

namespace eng::platform {
struct InputSnapshot;
class Window;
} // namespace eng::platform

namespace eng::rhi {
class RhiDevice;
class RhiCommandList;
} // namespace eng::rhi

namespace eng::world {
class World;
} // namespace eng::world

namespace eng::framework {
class Conductor;
class RuntimeSession;
} // namespace eng::framework

namespace eng::render {
class AssetManager;
class SceneRenderer;
struct GpuPassTimings;
struct RenderStats;
} // namespace eng::render

namespace eng::audio {
class AudioSystem;
} // namespace eng::audio

namespace eng::editor {

class AudioEditorService;
class EditorCamera;
class SelectionModel;
class WorkspaceManager;

/// @struct EditorConfig
/// @brief Initial panel visibility and layout configuration for EditorEngine.
struct EditorConfig {
    /// Path to the workspace layout file (default: "anteray_editor_layout.ini").
    std::string_view layoutFilePath{"anteray_editor_layout.ini"};

    /// Global UI font scale factor (default: 1.0).
    float fontScale{1.0F};

    /// Whether to automatically save workspace layout on shutdown.
    bool autoSaveLayout{true};

    /// Whether the Dear ImGui demo window is visible.
    bool showDemoWindow{false};
};

/// @class EditorEngine
/// @brief Primary manager for Dear ImGui context, panel rendering, and input processing.
class EditorEngine {
public:
    EditorEngine();
    ~EditorEngine();

    EditorEngine(const EditorEngine&) = delete;
    EditorEngine& operator=(const EditorEngine&) = delete;

    EditorEngine(EditorEngine&& other) noexcept;
    EditorEngine& operator=(EditorEngine&& other) noexcept;

    /// Initializes Dear ImGui context, styling, and custom RHI render pipeline.
    ///
    /// Preconditions : rhiDevice must be valid.
    /// Postconditions: ImGui context created and default font atlas built.
    bool initialize(rhi::RhiDevice& rhiDevice, const EditorConfig& config = {});

    /// Destroys ImGui context and releases GPU resources.
    void shutdown();

    /// Checks whether the editor engine is currently initialized.
    [[nodiscard]] bool isInitialized() const noexcept;

    /// Updates live frame telemetry with monotonic frame duration and CPU workload duration.
    void recordFrameTelemetry(Duration frameDuration, Duration cpuDuration,
                              std::optional<Duration> gpuDuration = std::nullopt) noexcept;

    /// Returns the live frame telemetry tracker.
    [[nodiscard]] const FrameTelemetryTracker& getTelemetryTracker() const noexcept;

    /// Returns the latest measured GPU pass execution timings.
    [[nodiscard]] const render::GpuPassTimings& getGpuPassTimings() const noexcept;

    /// Starts a new ImGui frame with the given delta time and physical window dimensions.
    void beginFrame(Duration dt, uint32_t width = 0, uint32_t height = 0);

    /// Draws all active editor panels (Conductor, World Inspector, Metrics, Console).
    void drawPanels();

    /// Records offscreen GPU scene rendering commands before swapchain presentation.
    ///
    /// Preconditions : cmdList must be recording outside of any active render pass.
    /// Postconditions: color target transitioned to SHADER_READ_ONLY_OPTIMAL for ImGui sampling.
    void renderScene(rhi::RhiCommandList& cmdList);

    /// Finalizes the ImGui frame and records draw commands to the command list.
    void endFrame(rhi::RhiCommandList& cmdList);

    /// Resizes the offscreen GPU viewport render targets and updates ImGui texture registration.
    ///
    /// Synchronizes the GPU device queue, frees previous descriptor sets, and allocates new
    /// targets.
    bool resizeViewport(uint32_t width, uint32_t height);

    /// Translates platform input snapshot states into ImGui mouse and keyboard events.
    void processInput(const platform::InputSnapshot& input);

    /// Returns true if Dear ImGui currently wants to capture keyboard input (e.g. text field
    /// focused).
    [[nodiscard]] bool wantCaptureKeyboard() const noexcept;

    /// Returns true if Dear ImGui is currently capturing text input (e.g. InputText focused).
    [[nodiscard]] bool wantTextInput() const noexcept;

    /// Returns true when PIE is actively playing and gameplay input focus is captured.
    [[nodiscard]] bool isGameplayInputActive() const noexcept;

    /// Binds the authoritative Shared World for entity inspection.
    void bindWorld(world::World* world) noexcept;

    /// Binds the core JobSystem for asynchronous background task execution.
    void bindJobSystem(JobSystem* jobSystem) noexcept;

    /// Returns the bound JobSystem (or nullptr if none).
    [[nodiscard]] JobSystem* getJobSystem() const noexcept;

    /// Binds the active Conductor for time state monitoring and transition triggering.
    void bindConductor(framework::Conductor* conductor) noexcept;

    /// Binds an external runtime simulation session, or uses the internal session if null.
    void bindRuntimeSession(framework::RuntimeSession* session) noexcept;

    /// Binds the shared AudioSystem for editor preview, mixer editing, and diagnostics.
    void bindAudioSystem(audio::AudioSystem* audioSystem) noexcept;

    /// Returns the bound AudioSystem (or nullptr if none).
    [[nodiscard]] audio::AudioSystem* getAudioSystem() const noexcept;

    /// Returns the Editor's AudioEditorService (preview, WAV inspection, diagnostics).
    [[nodiscard]] AudioEditorService& getAudioEditorService() noexcept;

    /// Returns the runtime simulation session.
    [[nodiscard]] framework::RuntimeSession& getRuntimeSession() noexcept;

    /// Returns the runtime simulation session (const).
    [[nodiscard]] const framework::RuntimeSession& getRuntimeSession() const noexcept;

    /// Returns the workspace manager governing panels and docking layout.
    [[nodiscard]] WorkspaceManager& getWorkspaceManager() noexcept;

    /// Returns the workspace manager governing panels and docking layout (const).
    [[nodiscard]] const WorkspaceManager& getWorkspaceManager() const noexcept;

    /// Returns the viewport editor camera, or nullptr if unavailable.
    [[nodiscard]] EditorCamera* getViewportCamera() noexcept;

    /// Returns the centralized selection model governing entity selection across panels.
    [[nodiscard]] SelectionModel& getSelectionModel() noexcept;

    /// Returns the centralized selection model governing entity selection across panels (const).
    [[nodiscard]] const SelectionModel& getSelectionModel() const noexcept;

    /// Returns the registered ImTextureID descriptor for the official Hikari branding logo, or
    /// nullptr.
    [[nodiscard]] void* getLogoTextureId() const noexcept;

    /// Returns the central asset manager repository.
    [[nodiscard]] render::AssetManager& getAssetManager() noexcept;

    /// Returns the central asset manager repository (const).
    [[nodiscard]] const render::AssetManager& getAssetManager() const noexcept;

    /// Returns the internal SceneRenderer subsystem.
    [[nodiscard]] render::SceneRenderer& getSceneRenderer() noexcept;

    /// Returns the internal SceneRenderer subsystem (const).
    [[nodiscard]] const render::SceneRenderer& getSceneRenderer() const noexcept;

    /// Returns the central graphics and scalability configuration.
    [[nodiscard]] const render::GraphicsSettings& getGraphicsSettings() const noexcept;

    /// Validates and applies a modified graphics configuration across renderer subsystems.
    bool applyGraphicsSettings(const render::GraphicsSettings& settings);

    /// Saves graphics settings to disk.
    bool saveGraphicsSettings(const char* filepath = nullptr);

    /// Loads graphics settings from disk.
    bool loadGraphicsSettings(const char* filepath = nullptr);

    /// Returns the central user preferences configuration.
    [[nodiscard]] const EditorPreferences& getEditorPreferences() const noexcept;

    /// Returns the central user preferences configuration (mutable).
    [[nodiscard]] EditorPreferences& getEditorPreferences() noexcept;

    /// Validates and applies modified user preferences across the editor.
    bool applyEditorPreferences(const EditorPreferences& prefs);

    /// Saves editor preferences to the user-level configuration path.
    bool saveEditorPreferences();

    /// Loads editor preferences from the user-level configuration path.
    bool loadEditorPreferences();

    /// Returns the current post-processing settings configured on the internal SceneRenderer.
    [[nodiscard]] const render::PostProcessSettings& getPostProcessSettings() const noexcept;

    /// Configures post-processing settings on the internal SceneRenderer.
    void setPostProcessSettings(const render::PostProcessSettings& settings) noexcept;

    /// Checks whether genuine floating-point HDR scene rendering is active.
    [[nodiscard]] bool isHdrActive() const noexcept;

    /// Checks whether post-processing is operating in SDR fallback mode.
    [[nodiscard]] bool isSdrFallbackActive() const noexcept;

    /// Checks whether GPU viewport presentation is active.
    [[nodiscard]] bool isGpuViewportActive() const noexcept;

    /// Saves the current workspace docking layout to disk.
    bool saveWorkspaceLayout(const char* filepath = nullptr);

    /// Restores the workspace docking layout from disk.
    bool loadWorkspaceLayout(const char* filepath = nullptr);

    /// Resets the workspace docking layout to the default professional configuration.
    void resetWorkspaceLayout() noexcept;

    /// Returns the total number of ImGui draw calls recorded in the last frame.
    [[nodiscard]] uint32_t lastDrawCallCount() const noexcept;

    /// Returns the telemetry metrics collected during the most recent 3D scene render pass.
    [[nodiscard]] const render::RenderStats& lastSceneRenderStats() const noexcept;

    /// Returns the total number of ImGui vertices rendered in the last frame.
    [[nodiscard]] uint32_t lastVertexCount() const noexcept;

    /// Returns the total number of ImGui indices uploaded in the last frame.
    [[nodiscard]] uint32_t lastIndexCount() const noexcept;

    /// Returns the cumulative number of executed editor passes.
    [[nodiscard]] uint64_t executedEditorPasses() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace eng::editor
