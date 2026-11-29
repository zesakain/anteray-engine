/// @file workspace_manager.cpp
/// @brief Professional docking workspace management and layout persistence implementation.

#include "editor/workspace_manager.h"

#include "core/job_system.h"
#include "core/log.h"
#include "editor/editor_camera.h"
#include "editor/editor_engine.h"
#include "editor/editor_theme.h"
#include "editor/hierarchy_panel.h"
#include "editor/selection_model.h"
#include "editor/ui_helpers.h"
#include "framework/async_scene_loader.h"
#include "framework/conductor.h"
#include "framework/runtime_session.h"
#include "framework/scene.h"
#include "framework/scene_serializer.h"
#include "framework/simulation_state.h"
#include "imgui_utils.h"
#include "panels/settings_panel.h"
#include "physics/physics_components.h"
#include "render/gltf_scene_importer.h"
#include "render/light_components.h"
#include "render/mesh_component.h"
#include "render/scene_renderer.h"
#include "rhi/rhi_device.h"
#include "script/script_components.h"
#include "world/components.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <imgui.h>
#include <imgui_internal.h>
#include <string>

namespace eng::editor {

struct WorkspaceManager::Impl {
    std::vector<std::unique_ptr<EditorPanel>> panels;
    std::string layoutFilePath{"anteray_editor_layout.ini"};
    bool layoutResetPending{false};
    int activeLayoutPreset{0}; // 0 = Default, 1 = Wide Viewport, 2 = Inspector Focus
    float lastMenuBarHeight{ThemeMetrics::kMenuBarHeight};
    bool showAboutModal{false};

    // Native Scene Persistence State
    std::string currentScenePath{""};
    std::string currentSceneName{"Untitled"};
    bool isSceneDirty{false};

    std::optional<Vec3> benchmarkDefaultCameraPos;
    std::optional<Vec3> benchmarkDefaultCameraTarget;

    bool showNewConfirmModal{false};
    bool showOpenConfirmModal{false};
    bool showOpenDialogModal{false};
    bool showSaveAsDialogModal{false};
    bool showSceneErrorModal{false};
    std::string lastSceneError{""};

    char openPathBuffer[512]{"assets/benchmark-scenes/Sponza_Benchmark.hikari"};
    char savePathBuffer[512]{"assets/scenes/my_scene.anteray"};

    // Asynchronous Scene Loading State
    framework::AsyncSceneLoader asyncLoader{};
    bool isAsyncLoading{false};
    bool showLoadingModal{false};
    bool shouldCloseLoadingModal{false};
    int completionFramesRemaining{0};
    std::string asyncLoadingScenePath{""};
    std::string asyncLoadingSceneName{""};
    world::World* asyncTargetWorld{nullptr};
    SelectionModel* asyncTargetSelection{nullptr};
    EditorCamera* asyncTargetCamera{nullptr};
    render::SceneRenderer* asyncTargetRenderer{nullptr};
    render::AssetManager* asyncTargetAssetManager{nullptr};

    bool newScene(world::World& world, SelectionModel* selection) {
        world.clearUserEntities();
        if (selection != nullptr) {
            selection->clear();
        }
        currentScenePath.clear();
        currentSceneName = "Untitled";
        isSceneDirty = false;
        benchmarkDefaultCameraPos.reset();
        benchmarkDefaultCameraTarget.reset();
        ENG_LOG_INFO("Editor", "New Scene created successfully");
        return true;
    }

    bool saveScene(world::World& world, const char* customPath = nullptr,
                   render::SceneRenderer* renderer = nullptr, EditorCamera* camera = nullptr) {
        std::string targetPath = (customPath != nullptr && customPath[0] != '\0')
                                     ? std::string(customPath)
                                     : currentScenePath;
        if (targetPath.empty()) {
            showSaveAsDialogModal = true;
            return false;
        }

        framework::SceneMetadata meta;
        meta.name = currentSceneName;
        meta.generator = "Hikari Editor 0.1.0";

        std::optional<render::GraphicsSettings> graphics;
        std::optional<render::PostProcessSettings> pp;
        if (renderer != nullptr) {
            graphics = renderer->getGraphicsSettings();
            pp = renderer->getPostProcessSettings();
            if (graphics.has_value() && pp.has_value()) {
                graphics->postProcess = *pp;
            }
        }

        std::optional<Vec3> camPos;
        std::optional<Vec3> camTgt;
        if (camera != nullptr) {
            camPos = camera->getPosition();
            camTgt = camera->getPivot();
        }

        auto res = framework::SceneSerializer::serializeToFile(world, targetPath, meta, {}, pp,
                                                               camPos, camTgt, graphics);
        if (!res.hasValue()) {
            lastSceneError = "Failed to save scene: ";
            lastSceneError += res.error().message;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Scene save failed");
            return false;
        }

        currentScenePath = targetPath;
        std::filesystem::path p(currentScenePath);
        currentSceneName = p.stem().string();
        isSceneDirty = false;
        ENG_LOG_INFO("Editor", "Scene successfully saved to disk");
        return true;
    }

    bool openScene(world::World& world, const char* filepath, SelectionModel* selection = nullptr,
                   EditorCamera* camera = nullptr, render::SceneRenderer* renderer = nullptr) {
        if (filepath == nullptr || filepath[0] == '\0') {
            lastSceneError = "Invalid empty scene file path.";
            showSceneErrorModal = true;
            return false;
        }

        if (!std::filesystem::exists(filepath)) {
            lastSceneError = "Scene file does not exist on disk: ";
            lastSceneError += filepath;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Scene file does not exist on disk");
            return false;
        }

        auto res = framework::SceneSerializer::deserializeFromFile(world, filepath, true);
        if (!res.hasValue()) {
            lastSceneError = "Failed to open scene: ";
            lastSceneError += res.error().message;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Scene deserialization failed");
            return false;
        }

        if (selection != nullptr) {
            selection->clear();
        }

        currentScenePath = filepath;
        std::filesystem::path p(currentScenePath);
        currentSceneName = p.stem().string();
        isSceneDirty = false;

        // Restore camera framing if provided in scene file
        benchmarkDefaultCameraPos = res.value().cameraPosition;
        benchmarkDefaultCameraTarget = res.value().cameraTarget;

        if (camera != nullptr && res.value().cameraPosition.has_value()) {
            Vec3 tgt = res.value().cameraTarget.value_or(Vec3::zero());
            camera->lookAt(*res.value().cameraPosition, tgt);
        }

        // Restore scene graphics & post-processing settings if provided in scene file
        if (renderer != nullptr) {
            if (res.value().graphicsSettings.has_value()) {
                (void)renderer->applyGraphicsSettings(*res.value().graphicsSettings);
            }
            if (res.value().postProcessSettings.has_value()) {
                renderer->setPostProcessSettings(*res.value().postProcessSettings);
            }
        }

        ENG_LOG_INFO("Editor",
                     "Scene successfully opened and loaded into World: " + std::string(filepath));
        return true;
    }

    void resetBenchmarkCamera(EditorCamera* camera) noexcept {
        if (camera == nullptr) {
            return;
        }
        if (benchmarkDefaultCameraPos.has_value()) {
            camera->lookAt(*benchmarkDefaultCameraPos,
                           benchmarkDefaultCameraTarget.value_or(Vec3::zero()));
        } else {
            camera->resetToDefault();
        }
    }

    bool loadBenchmarkScene(world::World& world, const char* filepath,
                            SelectionModel* selection = nullptr,
                            render::AssetManager* assetManager = nullptr,
                            EditorCamera* camera = nullptr,
                            render::SceneRenderer* renderer = nullptr) {
        if (filepath == nullptr || filepath[0] == '\0') {
            lastSceneError = "Benchmark scene file does not exist on disk.";
            showSceneErrorModal = true;
            return false;
        }

        // Check if a persistent native scene (.anteray or .hikari) exists for this benchmark
        std::string pathStr(filepath);
        if ((pathStr.ends_with(".anteray") || pathStr.ends_with(".hikari")) &&
            std::filesystem::exists(pathStr)) {
            return openScene(world, filepath, selection, camera, renderer);
        }

        if (!std::filesystem::exists(filepath)) {
            lastSceneError = "Benchmark source file does not exist on disk: ";
            lastSceneError += filepath;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Benchmark source file not found");
            return false;
        }

        newScene(world, selection);

        auto importRes = render::GltfSceneImporter::importScene(filepath, world, assetManager);
        if (!importRes.success) {
            lastSceneError = "Failed to import benchmark scene: " + importRes.errorMessage;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Benchmark scene import failed");
            return false;
        }

        // Ensure default directional sunlight exists if none is in the scene
        flecs::world& ecs = world.getRawWorld();
        bool hasSun = false;
        ecs.query<const render::DirectionalLightComponent>().each(
            [&](flecs::entity, const render::DirectionalLightComponent&) { hasSun = true; });

        if (!hasSun) {
            auto sun = world.createEntity("Sunlight");
            render::DirectionalLightComponent sunLight{};
            sunLight.enabled = true;
            sunLight.direction = Vec3(0.4F, 0.85F, 0.3F).normalized();
            sunLight.color = Vec3(1.0F, 0.96F, 0.90F);
            sunLight.intensity = 3.5F;
            sunLight.castShadows = true;
            sunLight.shadowBias = 0.0025F;
            world.setComponent(sun, sunLight);
        }

        world::updateHierarchyTransforms(world);

        currentScenePath = filepath;
        currentSceneName = std::filesystem::path(filepath).stem().string();
        isSceneDirty = false;

        ENG_LOG_INFO("Editor", "Benchmark scene loaded successfully: " + std::string(filepath));
        return true;
    }

    bool loadSceneAsync(world::World& world, const char* filepath,
                        SelectionModel* selection = nullptr, EditorCamera* camera = nullptr,
                        render::SceneRenderer* renderer = nullptr,
                        render::AssetManager* assetManager = nullptr,
                        JobSystem* jobSystem = nullptr) {
        if (filepath == nullptr || filepath[0] == '\0') {
            lastSceneError = "Invalid empty scene file path.";
            showSceneErrorModal = true;
            return false;
        }

        if (!std::filesystem::exists(filepath)) {
            lastSceneError = "Scene file does not exist on disk: ";
            lastSceneError += filepath;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", lastSceneError);
            return false;
        }

        if (isAsyncLoading) {
            asyncLoader.cancel();
            asyncLoader.reset();
        }

        asyncTargetWorld = &world;
        asyncTargetSelection = selection;
        asyncTargetCamera = camera;
        asyncTargetRenderer = renderer;
        asyncTargetAssetManager = assetManager;

        asyncLoadingScenePath = filepath;
        asyncLoadingSceneName = std::filesystem::path(filepath).stem().string();

        if (jobSystem != nullptr) {
            asyncLoader.bindJobSystem(jobSystem);
        }
        if (assetManager != nullptr) {
            asyncLoader.bindAssetManager(assetManager);
        }

        auto res = asyncLoader.startLoad(filepath);
        if (!res.hasValue()) {
            lastSceneError =
                "Failed to start asynchronous scene loading: " + std::string(res.error().message);
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", lastSceneError);
            return false;
        }

        isAsyncLoading = true;
        showLoadingModal = true;
        shouldCloseLoadingModal = false;
        ENG_LOG_INFO("Editor", "Started asynchronous scene load: " + std::string(filepath));
        return true;
    }

    void cancelAsyncLoad() noexcept {
        if (isAsyncLoading) {
            asyncLoader.cancel();
        }
    }

    void updateAsyncLoading(EditorContext& ctx) {
        if (!isAsyncLoading) {
            return;
        }

        if (completionFramesRemaining > 0) {
            completionFramesRemaining--;
            if (completionFramesRemaining == 0) {
                isAsyncLoading = false;
                showLoadingModal = false;
                shouldCloseLoadingModal = true;
                asyncLoader.reset();
            }
            return;
        }

        if (ctx.rhiDevice != nullptr) {
            asyncLoader.update(*ctx.rhiDevice, 3.0F);
        }

        if (asyncLoader.isReadyToActivate()) {
            if (asyncTargetWorld != nullptr) {
                auto actRes = asyncLoader.activate(*asyncTargetWorld);
                if (actRes.hasValue()) {
                    if (asyncTargetSelection != nullptr) {
                        asyncTargetSelection->clear();
                    }
                    currentScenePath = asyncLoadingScenePath;
                    currentSceneName = asyncLoadingSceneName;
                    isSceneDirty = false;

                    benchmarkDefaultCameraPos = actRes.value().cameraPosition;
                    benchmarkDefaultCameraTarget = actRes.value().cameraTarget;

                    if (asyncTargetCamera != nullptr) {
                        if (actRes.value().cameraPosition.has_value()) {
                            Vec3 tgt = actRes.value().cameraTarget.value_or(Vec3::zero());
                            asyncTargetCamera->lookAt(*actRes.value().cameraPosition, tgt);
                        } else {
                            resetBenchmarkCamera(asyncTargetCamera);
                        }
                    }

                    if (asyncTargetRenderer != nullptr) {
                        if (actRes.value().graphicsSettings.has_value()) {
                            (void)asyncTargetRenderer->applyGraphicsSettings(
                                *actRes.value().graphicsSettings);
                        }
                        if (actRes.value().postProcessSettings.has_value()) {
                            asyncTargetRenderer->setPostProcessSettings(
                                *actRes.value().postProcessSettings);
                        }
                        asyncTargetRenderer->invalidateTaaHistory();
                    }

                    ENG_LOG_INFO("Editor",
                                 "Scene successfully loaded asynchronously: " + currentScenePath);

                    // Smooth transition: brief presentation of completed loading screen (approx
                    // 300ms)
                    completionFramesRemaining = 18;
                    return;
                } else {
                    lastSceneError =
                        "Failed to activate scene: " + std::string(actRes.error().message);
                    showSceneErrorModal = true;
                    ENG_LOG_ERROR("Editor", lastSceneError);
                }
            }
            isAsyncLoading = false;
            showLoadingModal = false;
            shouldCloseLoadingModal = true;
            asyncLoader.reset();
        } else if (asyncLoader.isFailed()) {
            std::string err = std::string(asyncLoader.getErrorMessage());
            if (err.empty()) {
                err = "Unknown error occurred during asynchronous scene load.";
            }
            const auto& assetErrs = asyncLoader.getAssetErrors();
            if (!assetErrs.empty()) {
                err += "\nAsset Diagnostics:";
                for (const auto& ae : assetErrs) {
                    err += "\n - [" + ae.assetType + "] " + ae.path + ": " + ae.reason;
                }
            }
            lastSceneError = err;
            showSceneErrorModal = true;
            ENG_LOG_ERROR("Editor", "Async scene loading failed: " + lastSceneError);

            isAsyncLoading = false;
            showLoadingModal = false;
            shouldCloseLoadingModal = true;
            asyncLoader.reset();
        } else if (asyncLoader.isCancelled()) {
            ENG_LOG_INFO("Editor",
                         "Asynchronous scene loading cancelled. Shared World retained intact.");
            isAsyncLoading = false;
            showLoadingModal = false;
            shouldCloseLoadingModal = true;
            asyncLoader.reset();
        }
    }

    void drawAnterayLoadingScreen(EditorContext& ctx) {
        if (!isAsyncLoading && !shouldCloseLoadingModal) {
            return;
        }

        if (showLoadingModal) {
            ImGui::OpenPopup("Loading Scene##AnterayLoadingScreenModal");
            showLoadingModal = false;
        }

        const auto& theme = getActiveThemeColors();
        ImVec2 center = ImGui::GetMainViewport()->GetCenter();
        ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
        ImGui::SetNextWindowSize(ImVec2(600.0F, 0.0F));

        ImGui::PushStyleColor(ImGuiCol_PopupBg, toImVec4(theme.surfacePopup));
        ImGui::PushStyleColor(ImGuiCol_Border, toImVec4(theme.accentPrimary.withAlpha(0.50F)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5F);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ThemeMetrics::kPopupRounding);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0F, 20.0F));

        if (ImGui::BeginPopupModal("Loading Scene##AnterayLoadingScreenModal", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoTitleBar)) {
            const auto progress = asyncLoader.getProgress();
            const auto& telemetry = asyncLoader.getTelemetry();

            // 1. Official Hikari Logo (Centred, authentic aspect ratio 687x1024)
            const float logoHeight = 160.0F;
            const float logoWidth = logoHeight * (687.0F / 1024.0F); // ~107.34F
            const float availWidth = ImGui::GetContentRegionAvail().x;
            const float logoOffsetX = (availWidth - logoWidth) * 0.5F;

            if (ctx.logoTextureId != nullptr) {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + logoOffsetX);
                const ImVec2 logoTopLeft = ImGui::GetCursorScreenPos();
                const ImVec2 logoBottomRight(logoTopLeft.x + logoWidth, logoTopLeft.y + logoHeight);

                // Render canonical Hikari logo with pure un-tinted colors (no recoloring).
                ImGui::Image(
                    static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(ctx.logoTextureId)),
                    ImVec2(logoWidth, logoHeight), ImVec2(0.0F, 0.0F), ImVec2(1.0F, 1.0F),
                    ImVec4(1.0F, 1.0F, 1.0F, 1.0F));

                // Subtle ambient pulsing aura around the logo frame
                const float elapsed = static_cast<float>(telemetry.totalDuration.toSeconds());
                const float pulseAlpha = 0.28F + 0.22F * std::sin(elapsed * 3.0F);
                const ImU32 glowCol = ImGui::ColorConvertFloat4ToU32(
                    toImVec4(theme.accentPrimary.withAlpha(pulseAlpha)));
                ImGui::GetWindowDrawList()->AddRect(
                    ImVec2(logoTopLeft.x - 3.0F, logoTopLeft.y - 3.0F),
                    ImVec2(logoBottomRight.x + 3.0F, logoBottomRight.y + 3.0F), glowCol,
                    ThemeMetrics::kPopupRounding, 0, 1.5F);
            } else {
                // Headless/null RHI fallback header
                ImGui::Spacing();
                const char* brandText = "A N T E R A Y   E N G I N E";
                float textWidth = ImGui::CalcTextSize(brandText).x;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availWidth - textWidth) * 0.5F);
                ImGui::TextColored(toImVec4(theme.accentPrimary), "%s", brandText);
                ImGui::Spacing();
            }

            ImGui::Spacing();

            // 2. Title & Scene Header
            const char* headerTitle = "ANTERAY ENGINE";
            float hWidth = ImGui::CalcTextSize(headerTitle).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availWidth - hWidth) * 0.5F);
            ImGui::TextColored(toImVec4(theme.accentPrimary), "%s", headerTitle);

            std::string subTitle = "Loading Scene: " + asyncLoadingSceneName;
            float subWidth = ImGui::CalcTextSize(subTitle.c_str()).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availWidth - subWidth) * 0.5F);
            ImGui::TextUnformatted(subTitle.c_str());

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // 3. Phase Name & Operation Detail
            const char* phaseTitle = framework::toPhaseDisplayName(progress.state).data();
            ImGui::TextColored(toImVec4(theme.accentPrimary), "%s", phaseTitle);

            if (!progress.currentOperation.empty()) {
                ImGui::TextDisabled("%s", progress.currentOperation.c_str());
            } else {
                ImGui::TextDisabled("Processing assets...");
            }

            ImGui::Spacing();

            // 4. Progress Bar
            char overlayBuf[64];
            float pct = progress.overallProgress * 100.0F;
            std::snprintf(overlayBuf, sizeof(overlayBuf), "%.1f%%", pct);

            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, toImVec4(theme.accentPrimary));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, toImVec4(theme.surfaceCard));
            ImGui::ProgressBar(progress.overallProgress, ImVec2(-1.0F, 26.0F), overlayBuf);
            ImGui::PopStyleColor(2);

            ImGui::Spacing();
            ImGui::Spacing();

            // 5. Four Statistics Dashboard Cards (2 columns x 2 rows)
            ImGui::PushStyleColor(ImGuiCol_ChildBg, toImVec4(theme.surfaceCard));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ThemeMetrics::kChildRounding);

            const float colWidth = (availWidth - 12.0F) * 0.5F;
            const float cardHeight = 46.0F;

            // Card 1: Entities
            ImGui::BeginChild("##LoadingStatEntities", ImVec2(colWidth, cardHeight), true);
            ImGui::TextDisabled("Entities");
            if (progress.entitiesLoaded > 0) {
                ImGui::TextColored(toImVec4(theme.textPrimary), "%u Committed",
                                   progress.entitiesLoaded);
            } else {
                ImGui::TextColored(toImVec4(theme.textPrimary), "%u Discovered",
                                   progress.entitiesDiscovered);
            }
            ImGui::EndChild();

            ImGui::SameLine(0.0F, 12.0F);

            // Card 2: Meshes & Materials
            ImGui::BeginChild("##LoadingStatMeshes", ImVec2(colWidth, cardHeight), true);
            ImGui::TextDisabled("Meshes / Materials");
            ImGui::TextColored(toImVec4(theme.textPrimary), "%u Meshes | %u Materials",
                               progress.meshesTotal, progress.materialsTotal);
            ImGui::EndChild();

            ImGui::Spacing();

            // Card 3: Textures (Decoded, Uploaded, Failed)
            ImGui::BeginChild("##LoadingStatTextures", ImVec2(colWidth, cardHeight), true);
            ImGui::TextDisabled("Textures");
            if (progress.texturesFailed > 0) {
                ImGui::TextColored(toImVec4(theme.statusError), "%u / %u (Failed: %u)",
                                   progress.texturesUploaded, progress.texturesTotal,
                                   progress.texturesFailed);
            } else {
                ImGui::TextColored(toImVec4(theme.textPrimary), "%u Decoded | %u Uploaded",
                                   progress.texturesDecoded, progress.texturesUploaded);
            }
            ImGui::EndChild();

            ImGui::SameLine(0.0F, 12.0F);

            // Card 4: Memory & Elapsed Time
            ImGui::BeginChild("##LoadingStatMemory", ImVec2(colWidth, cardHeight), true);
            ImGui::TextDisabled("Memory & Time");
            float stagedMb = static_cast<float>(progress.peakRamBytes) / (1024.0F * 1024.0F);
            float vramMb = static_cast<float>(progress.peakVramBytes) / (1024.0F * 1024.0F);
            float elapsedSec = static_cast<float>(telemetry.totalDuration.toSeconds());
            ImGui::TextColored(toImVec4(theme.textPrimary), "RAM: %.1f MB | VRAM: %.1f MB (%.1fs)",
                               stagedMb, vramMb, elapsedSec);
            ImGui::EndChild();

            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // 6. Action Button (Cancel Loading or Complete)
            if (progress.state == framework::AsyncLoadState::SceneReady ||
                progress.state == framework::AsyncLoadState::Completed) {
                ImGui::PushStyleColor(ImGuiCol_Button, toImVec4(theme.statusSuccess));
                ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textInverse));
                if (ImGui::Button("Scene Ready", ImVec2(-1.0F, 30.0F))) {
                    shouldCloseLoadingModal = true;
                    completionFramesRemaining = 0;
                }
                ImGui::PopStyleColor(2);
            } else if (progress.state != framework::AsyncLoadState::Cancelled &&
                       progress.state != framework::AsyncLoadState::Failed) {
                const float btnWidth = 150.0F;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availWidth - btnWidth) * 0.5F);
                if (ImGui::Button("Cancel Loading", ImVec2(btnWidth, 28.0F))) {
                    asyncLoader.cancel();
                }
            } else {
                const float btnWidth = 150.0F;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availWidth - btnWidth) * 0.5F);
                ImGui::BeginDisabled();
                ImGui::Button("Cancelling...", ImVec2(btnWidth, 28.0F));
                ImGui::EndDisabled();
            }

            if (shouldCloseLoadingModal) {
                ImGui::CloseCurrentPopup();
                shouldCloseLoadingModal = false;
            }
            ImGui::EndPopup();
        }

        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }

    void buildDefaultLayout(ImGuiID dockspaceId, int preset = 0) {
        ImGui::DockBuilderRemoveNode(dockspaceId);
        ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);

        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::DockBuilderSetNodeSize(dockspaceId, viewport->Size);

        ImGuiID dockMain = dockspaceId;
        float leftRatio = 0.20F;
        float rightRatio = 0.25F;
        float bottomRatio = 0.28F;

        if (preset == 1) {
            // Wide Viewport layout
            leftRatio = 0.16F;
            rightRatio = 0.20F;
            bottomRatio = 0.22F;
        } else if (preset == 2) {
            // Inspector Focus layout
            leftRatio = 0.18F;
            rightRatio = 0.32F;
            bottomRatio = 0.25F;
        }

        ImGuiID dockLeft =
            ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Left, leftRatio, nullptr, &dockMain);
        ImGuiID dockRight =
            ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Right, rightRatio, nullptr, &dockMain);
        ImGuiID dockBottom =
            ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Down, bottomRatio, nullptr, &dockMain);
        ImGuiID dockCenter = dockMain;

        // Dock individual panels into their respective layout regions
        ImGui::DockBuilderDockWindow("Scene Hierarchy", dockLeft);
        ImGui::DockBuilderDockWindow("Scene Viewport", dockCenter);
        ImGui::DockBuilderDockWindow("Inspector", dockRight);

        // Bottom tabbed group
        ImGui::DockBuilderDockWindow("Console", dockBottom);
        ImGui::DockBuilderDockWindow("Profiler & Telemetry", dockBottom);
        ImGui::DockBuilderDockWindow("Content Browser", dockBottom);
        ImGui::DockBuilderDockWindow("Conductor Monitor", dockBottom);

        ImGui::DockBuilderFinish(dockspaceId);
        ENG_LOG_INFO("Editor", "Workspace docking layout successfully synthesized");
    }

    void drawMainMenuBar(EditorContext& ctx) {
        updateAsyncLoading(ctx);

        const auto& theme = getActiveThemeColors();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ThemeMetrics::kSpacingM, ThemeMetrics::kSpacingS));
        ImGui::PushStyleColor(ImGuiCol_MenuBarBg, toImVec4(theme.backgroundApp));

        if (ImGui::BeginMainMenuBar()) {
            lastMenuBarHeight = ImGui::GetWindowHeight();
            // 1. File Menu
            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New Scene", "Ctrl+N")) {
                    if (isSceneDirty) {
                        showNewConfirmModal = true;
                    } else if (ctx.world != nullptr) {
                        newScene(*ctx.world, ctx.selection);
                        ctx.selectedEntityId = 0;
                    }
                }
                if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) {
                    if (isSceneDirty) {
                        showOpenConfirmModal = true;
                    } else {
                        showOpenDialogModal = true;
                    }
                }
                if (ImGui::MenuItem("Save Scene", "Ctrl+S")) {
                    if (ctx.world != nullptr) {
                        saveScene(*ctx.world, nullptr, ctx.sceneRenderer, ctx.editorCamera);
                    }
                }
                if (ImGui::MenuItem("Save Scene As...", "Ctrl+Shift+S")) {
                    showSaveAsDialogModal = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Save Workspace Layout")) {
                    saveLayoutToFile(layoutFilePath.c_str());
                }
                if (ImGui::MenuItem("Reset Workspace Layout")) {
                    layoutResetPending = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Exit", "Alt+F4")) {
                    ENG_LOG_INFO("Editor", "Exit requested via File menu");
                }
                ImGui::EndMenu();
            }

            // 2. Edit Menu
            if (ImGui::BeginMenu("Edit")) {
                if (ImGui::MenuItem("Undo", "Ctrl+Z", false, false)) {
                }
                if (ImGui::MenuItem("Redo", "Ctrl+Y", false, false)) {
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Cut", "Ctrl+X", false, false)) {
                }
                if (ImGui::MenuItem("Copy", "Ctrl+C", false, false)) {
                }
                if (ImGui::MenuItem("Paste", "Ctrl+V", false, false)) {
                }
                if (ImGui::MenuItem("Delete Selected", "Del", false, ctx.selectedEntityId != 0)) {
                    if (ctx.world != nullptr && ctx.selectedEntityId != 0) {
                        ctx.world->destroyEntity(world::EntityHandle(ctx.selectedEntityId));
                        ctx.selectedEntityId = 0;
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Preferences...", "Ctrl+,")) {
                    for (auto& panel : panels) {
                        if (panel->getId() == "settings" || panel->getId() == "Settings") {
                            auto* sp = static_cast<SettingsPanel*>(panel.get());
                            sp->openToCategory(SettingsCategory::General);
                            break;
                        }
                    }
                }
                if (ImGui::MenuItem("Project Settings...", "Ctrl+Shift+P")) {
                    for (auto& panel : panels) {
                        if (panel->getId() == "settings" || panel->getId() == "Settings") {
                            auto* sp = static_cast<SettingsPanel*>(panel.get());
                            sp->openToCategory(SettingsCategory::GraphicsQuality);
                            break;
                        }
                    }
                }
                ImGui::EndMenu();
            }

            // 3. View Menu
            if (ImGui::BeginMenu("View")) {
                if (ImGui::MenuItem("Reset Layout to Default")) {
                    activeLayoutPreset = 0;
                    layoutResetPending = true;
                }
                ImGui::Separator();
                for (const auto& panel : panels) {
                    bool isOpen = panel->isOpen();
                    if (ImGui::MenuItem(panel->getDisplayName().data(), nullptr, &isOpen)) {
                        panel->setOpen(isOpen);
                    }
                }
                ImGui::EndMenu();
            }

            // 4. GameObject Menu
            if (ImGui::BeginMenu("GameObject")) {
                if (ImGui::MenuItem("Create Empty Entity")) {
                    if (ctx.world != nullptr) {
                        auto name = HierarchyPanel::generateUniqueEntityName(
                            ctx.world->getRawWorld(), "EmptyEntity");
                        auto h = ctx.world->createEntity(name);
                        if (ctx.selection != nullptr) {
                            ctx.selection->select(h, false);
                        }
                        ctx.selectedEntityId = h.id;
                    }
                }
                if (ImGui::BeginMenu("3D Object")) {
                    if (ImGui::MenuItem("Physics Cube")) {
                        if (ctx.world != nullptr) {
                            auto name = HierarchyPanel::generateUniqueEntityName(
                                ctx.world->getRawWorld(), "PhysicsCube");
                            auto h = ctx.world->createEntity(name);
                            ctx.world->setComponent(
                                h, world::TransformComponent{Transform{Vec3{0.0F, 5.0F, 0.0F}}});
                            ctx.world->setComponent(
                                h, physics::PhysicsTransformComponent{
                                       .transform = Transform{Vec3{0.0F, 5.0F, 0.0F}},
                                   });
                            ctx.world->setComponent(
                                h, physics::RigidBodyComponent{
                                       .bodyHandle = {},
                                       .motionType = physics::MotionType::Dynamic,
                                       .collisionLayer = physics::CollisionLayer::kMoving,
                                   });
                            if (ctx.selection != nullptr) {
                                ctx.selection->select(h, false);
                            }
                            ctx.selectedEntityId = h.id;
                            world::updateHierarchyTransforms(*ctx.world);
                            ctx.markDirty();
                        }
                    }
                    if (ImGui::MenuItem("Physics Sphere")) {
                        if (ctx.world != nullptr) {
                            auto name = HierarchyPanel::generateUniqueEntityName(
                                ctx.world->getRawWorld(), "PhysicsSphere");
                            auto h = ctx.world->createEntity(name);
                            ctx.world->setComponent(
                                h, world::TransformComponent{Transform{Vec3{2.0F, 8.0F, 0.0F}}});
                            ctx.world->setComponent(
                                h, physics::PhysicsTransformComponent{
                                       .transform = Transform{Vec3{2.0F, 8.0F, 0.0F}},
                                   });
                            ctx.world->setComponent(
                                h, physics::RigidBodyComponent{
                                       .bodyHandle = {},
                                       .motionType = physics::MotionType::Dynamic,
                                       .collisionLayer = physics::CollisionLayer::kMoving,
                                   });
                            if (ctx.selection != nullptr) {
                                ctx.selection->select(h, false);
                            }
                            ctx.selectedEntityId = h.id;
                            world::updateHierarchyTransforms(*ctx.world);
                            ctx.markDirty();
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                bool canDelete = (ctx.selectedEntityId != 0) ||
                                 (ctx.selection != nullptr && !ctx.selection->empty());
                if (ImGui::MenuItem("Delete Selected Entity", "Del", false, canDelete)) {
                    if (ctx.world != nullptr) {
                        if (ctx.selection != nullptr && !ctx.selection->empty()) {
                            auto selectedEntities = ctx.selection->getSelectedEntities();
                            std::vector<world::EntityHandle> toDelete(selectedEntities.begin(),
                                                                      selectedEntities.end());
                            for (auto h : toDelete) {
                                ctx.world->destroyEntity(h);
                            }
                            ctx.selection->clear();
                            ctx.selectedEntityId = 0;
                        } else if (ctx.selectedEntityId != 0) {
                            ctx.world->destroyEntity(world::EntityHandle(ctx.selectedEntityId));
                            ctx.selectedEntityId = 0;
                        }
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Preferences...", "Ctrl+,")) {
                    for (auto& panel : panels) {
                        if (panel->getId() == "settings" || panel->getId() == "Settings") {
                            auto* sp = static_cast<SettingsPanel*>(panel.get());
                            sp->openToCategory(SettingsCategory::General);
                            break;
                        }
                    }
                }
                if (ImGui::MenuItem("Project Settings...", "Ctrl+Shift+P")) {
                    for (auto& panel : panels) {
                        if (panel->getId() == "settings" || panel->getId() == "Settings") {
                            auto* sp = static_cast<SettingsPanel*>(panel.get());
                            sp->openToCategory(SettingsCategory::GraphicsQuality);
                            break;
                        }
                    }
                }
                ImGui::EndMenu();
            }

            // 5. Component Menu
            if (ImGui::BeginMenu("Component")) {
                bool hasEntity = (ctx.world != nullptr && ctx.selectedEntityId != 0 &&
                                  ctx.world->isAlive(world::EntityHandle(ctx.selectedEntityId)));
                if (ImGui::MenuItem("Physics Transform", nullptr, false, hasEntity)) {
                    if (hasEntity) {
                        flecs::world& ecs = ctx.world->getRawWorld();
                        flecs::entity e = ecs.entity(ctx.selectedEntityId);
                        if (!e.has<physics::PhysicsTransformComponent>()) {
                            e.set<physics::PhysicsTransformComponent>({});
                        }
                    }
                }
                if (ImGui::MenuItem("Rigid Body", nullptr, false, hasEntity)) {
                    if (hasEntity) {
                        flecs::world& ecs = ctx.world->getRawWorld();
                        flecs::entity e = ecs.entity(ctx.selectedEntityId);
                        if (!e.has<physics::RigidBodyComponent>()) {
                            e.set<physics::RigidBodyComponent>({
                                .bodyHandle = {},
                                .motionType = physics::MotionType::Dynamic,
                                .collisionLayer = physics::CollisionLayer::kMoving,
                            });
                        }
                    }
                }
                if (ImGui::MenuItem("Collider", nullptr, false, hasEntity)) {
                    if (hasEntity) {
                        flecs::world& ecs = ctx.world->getRawWorld();
                        flecs::entity e = ecs.entity(ctx.selectedEntityId);
                        if (!e.has<physics::ColliderComponent>()) {
                            e.set<physics::ColliderComponent>({
                                .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 0.5F, 0.5F)),
                            });
                        }
                    }
                }
                if (ImGui::MenuItem("Script Component", nullptr, false, hasEntity)) {
                    if (hasEntity) {
                        flecs::world& ecs = ctx.world->getRawWorld();
                        flecs::entity e = ecs.entity(ctx.selectedEntityId);
                        if (!e.has<script::ScriptComponent>()) {
                            e.set<script::ScriptComponent>({
                                .scriptName = "",
                                .enabled = true,
                                .updateInterval = 0.0f,
                                .timeSinceLastUpdate = 0.0f,
                            });
                        }
                    }
                }
                ImGui::EndMenu();
            }

            // 6. Window Menu
            if (ImGui::BeginMenu("Window")) {
                if (ImGui::BeginMenu("Workspace Layouts")) {
                    if (ImGui::MenuItem("Default Studio", nullptr, activeLayoutPreset == 0)) {
                        activeLayoutPreset = 0;
                        layoutResetPending = true;
                    }
                    if (ImGui::MenuItem("Wide Viewport", nullptr, activeLayoutPreset == 1)) {
                        activeLayoutPreset = 1;
                        layoutResetPending = true;
                    }
                    if (ImGui::MenuItem("Inspector Focus", nullptr, activeLayoutPreset == 2)) {
                        activeLayoutPreset = 2;
                        layoutResetPending = true;
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Save Current Layout")) {
                        saveLayoutToFile(layoutFilePath.c_str());
                    }
                    if (ImGui::MenuItem("Reset Layout")) {
                        layoutResetPending = true;
                    }
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Theme")) {
                    auto currentTheme = getActiveThemeType();
                    if (ImGui::MenuItem("ANTERAY Dark", nullptr, currentTheme == ThemeType::Dark)) {
                        applyEditorTheme(ThemeType::Dark);
                        if (ctx.editorEngine != nullptr) {
                            ctx.editorEngine->getEditorPreferences().appearance.themeName =
                                "ANTERAY Dark";
                        }
                    }
                    if (ImGui::MenuItem("ANTERAY Midnight", nullptr,
                                        currentTheme == ThemeType::Midnight)) {
                        applyEditorTheme(ThemeType::Midnight);
                        if (ctx.editorEngine != nullptr) {
                            ctx.editorEngine->getEditorPreferences().appearance.themeName =
                                "ANTERAY Midnight";
                        }
                    }
                    if (ImGui::MenuItem("ANTERAY Light", nullptr,
                                        currentTheme == ThemeType::Light)) {
                        applyEditorTheme(ThemeType::Light);
                        if (ctx.editorEngine != nullptr) {
                            ctx.editorEngine->getEditorPreferences().appearance.themeName =
                                "ANTERAY Light";
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                for (const auto& panel : panels) {
                    bool isOpen = panel->isOpen();
                    if (ImGui::MenuItem(panel->getDisplayName().data(), nullptr, &isOpen)) {
                        panel->setOpen(isOpen);
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Restore All Panels")) {
                    for (auto& panel : panels) {
                        panel->setOpen(true);
                    }
                }
                ImGui::EndMenu();
            }

            // 7. Tools Menu
            if (ImGui::BeginMenu("Tools")) {
                if (ImGui::MenuItem("Reload Lua Scripts")) {
                    ENG_LOG_INFO("Editor", "Lua gameplay scripts reloaded");
                }
                if (ImGui::MenuItem("Recompile Shaders")) {
                    ENG_LOG_INFO("Editor", "Shader permutations cache refreshed");
                }
                ImGui::EndMenu();
            }

            // 8. Benchmarks Menu (Milestone 10G)
            if (ImGui::BeginMenu("Benchmarks")) {
                if (ImGui::MenuItem("Khronos Sponza Atrium (10G)")) {
                    if (ctx.world != nullptr) {
                        const char* sponzaScene = "assets/benchmark-scenes/Sponza_Benchmark.hikari";
                        const char* target = std::filesystem::exists(sponzaScene)
                                                 ? sponzaScene
                                                 : "test-assets/benchmark/sponza/Sponza.gltf";
                        loadSceneAsync(*ctx.world, target, ctx.selection, ctx.editorCamera,
                                       ctx.sceneRenderer, ctx.assetManager, ctx.jobSystem);
                        ctx.selectedEntityId = 0;
                    }
                }
                if (ImGui::MenuItem("Khronos Flight Helmet")) {
                    if (ctx.world != nullptr) {
                        const char* flightScene =
                            "assets/benchmark-scenes/FlightHelmet_Benchmark.hikari";
                        const char* target =
                            std::filesystem::exists(flightScene)
                                ? flightScene
                                : "test-assets/benchmark/flight_helmet/FlightHelmet.gltf";
                        loadSceneAsync(*ctx.world, target, ctx.selection, ctx.editorCamera,
                                       ctx.sceneRenderer, ctx.assetManager, ctx.jobSystem);
                        ctx.selectedEntityId = 0;
                    }
                }
                if (ImGui::MenuItem("Damaged Helmet PBR")) {
                    if (ctx.world != nullptr) {
                        const char* damagedScene =
                            "assets/benchmark-scenes/DamagedHelmet_Benchmark.hikari";
                        const char* target = std::filesystem::exists(damagedScene)
                                                 ? damagedScene
                                                 : "test-assets/DamagedHelmet.glb";
                        loadSceneAsync(*ctx.world, target, ctx.selection, ctx.editorCamera,
                                       ctx.sceneRenderer, ctx.assetManager, ctx.jobSystem);
                        ctx.selectedEntityId = 0;
                    }
                }
                if (ImGui::MenuItem("Amazon Lumberyard Bistro")) {
                    if (ctx.world != nullptr) {
                        const char* bistroScene = "assets/benchmark-scenes/Bistro_Benchmark.hikari";
                        const char* target = std::filesystem::exists(bistroScene)
                                                 ? bistroScene
                                                 : "test-assets/benchmark/bistro/bistro.gltf";
                        loadSceneAsync(*ctx.world, target, ctx.selection, ctx.editorCamera,
                                       ctx.sceneRenderer, ctx.assetManager, ctx.jobSystem);
                        ctx.selectedEntityId = 0;
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Reset Benchmark Camera")) {
                    resetBenchmarkCamera(ctx.editorCamera);
                }
                ImGui::EndMenu();
            }

            // 9. Help Menu
            if (ImGui::BeginMenu("Help")) {
                if (ImGui::MenuItem("About ANTERAY Editor...")) {
                    showAboutModal = true;
                }
                ImGui::EndMenu();
            }

            // Display active scene name badge on menu bar
            const std::string sceneBadge =
                "Scene: " + currentSceneName + (isSceneDirty ? " *" : "");
            pushEditorFont(EditorFontRole::Secondary);
            float textWidth = ImGui::CalcTextSize(sceneBadge.c_str()).x;
            float avail = ImGui::GetContentRegionAvail().x;
            if (avail > textWidth + ThemeMetrics::kSpacingXL) {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - textWidth -
                                     ThemeMetrics::kSpacingM);
                ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(isSceneDirty ? theme.statusWarning
                                                                           : theme.accentPrimary));
                ImGui::TextUnformatted(sceneBadge.c_str());
                ImGui::PopStyleColor();
            }
            popEditorFont();

            ImGui::EndMainMenuBar();
        }

        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        // Global Scene Shortcuts
        ImGuiIO& io = ImGui::GetIO();
        if (!io.WantTextInput) {
            if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_N, false)) {
                if (isSceneDirty) {
                    showNewConfirmModal = true;
                } else if (ctx.world != nullptr) {
                    newScene(*ctx.world, ctx.selection);
                    ctx.selectedEntityId = 0;
                }
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
                if (isSceneDirty) {
                    showOpenConfirmModal = true;
                } else {
                    showOpenDialogModal = true;
                }
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                if (ctx.world != nullptr) {
                    saveScene(*ctx.world, nullptr, ctx.sceneRenderer, ctx.editorCamera);
                }
            } else if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                showSaveAsDialogModal = true;
            } else if (ImGui::IsKeyPressed(ImGuiKey_F5, false) ||
                       (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_P, false))) {
                if (ctx.runtimeSession != nullptr) {
                    auto st = ctx.runtimeSession->getSimulationState();
                    if (st == framework::SimulationState::Edit ||
                        st == framework::SimulationState::Stopped) {
                        if (ctx.selection != nullptr) {
                            ctx.selection->clear();
                        }
                        ctx.selectedEntityId = 0;
                        (void)ctx.runtimeSession->play();
                    } else if (st == framework::SimulationState::Playing) {
                        (void)ctx.runtimeSession->pause();
                    } else if (st == framework::SimulationState::Paused) {
                        (void)ctx.runtimeSession->resume();
                    }
                }
            } else if ((io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F5, false)) ||
                       (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false))) {
                if (ctx.runtimeSession != nullptr && ctx.runtimeSession->isSimulating()) {
                    if (ctx.selection != nullptr) {
                        ctx.selection->clear();
                    }
                    ctx.selectedEntityId = 0;
                    (void)ctx.runtimeSession->stop();
                }
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) {
                for (auto& panel : panels) {
                    if (panel->getId() == "settings" || panel->getId() == "Settings") {
                        static_cast<SettingsPanel*>(panel.get())
                            ->openToCategory(SettingsCategory::General);
                        break;
                    }
                }
            } else if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_P, false)) {
                for (auto& panel : panels) {
                    if (panel->getId() == "settings" || panel->getId() == "Settings") {
                        static_cast<SettingsPanel*>(panel.get())
                            ->openToCategory(SettingsCategory::GraphicsQuality);
                        break;
                    }
                }
            } else if (ImGui::IsKeyPressed(ImGuiKey_F10, false)) {
                if (ctx.runtimeSession != nullptr && ctx.runtimeSession->getSimulationState() ==
                                                         framework::SimulationState::Paused) {
                    (void)ctx.runtimeSession->step(Duration::fromMilliseconds(16));
                }
            }
        }

        // --- Modals ---

        if (showAboutModal) {
            ImGui::OpenPopup("About ANTERAY Editor");
            showAboutModal = false;
        }
        if (ImGui::BeginPopupModal("About ANTERAY Editor", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            if (ctx.logoTextureId != nullptr) {
                const float logoHeight = 112.0F;
                const float logoWidth = logoHeight * (687.0F / 1024.0F);
                const float avail = ImGui::GetContentRegionAvail().x;
                if (avail > logoWidth) {
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - logoWidth) * 0.5F);
                }
                ImGui::Image(
                    static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(ctx.logoTextureId)),
                    ImVec2(logoWidth, logoHeight), ImVec2(0.0F, 0.0F), ImVec2(1.0F, 1.0F),
                    ImVec4(1.0F, 1.0F, 1.0F, 1.0F));
                ImGui::Spacing();
            }
            ImGui::TextColored(toImVec4(theme.accentPrimary), "ANTERAY ENGINE - Studio Editor");
            ImGui::Text("Architecture: Two-State Conductor over Single Shared World");
            ImGui::Text("Version: 0.1.0 (Stabilization & Brand Consistency)");
            ImGui::Separator();
            ImGui::Text("Graphics RHI: Vulkan 1.3 Dynamic Rendering");
            ImGui::Text("UI Subsystems: Dear ImGui (Editor) & RmlUi (Runtime)");
            ImGui::Separator();
            if (ImGui::Button("Close", ImVec2(120.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (showNewConfirmModal) {
            ImGui::OpenPopup("Unsaved Changes##NewScene");
            showNewConfirmModal = false;
        }
        if (ImGui::BeginPopupModal("Unsaved Changes##NewScene", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextColored(toImVec4(theme.statusWarning), "[!] Unsaved Modifications");
            ImGui::Text("The active scene has unsaved changes.\nDo you want to discard them and "
                        "create a new scene?");
            ImGui::Separator();
            if (ImGui::Button("Discard & Create New", ImVec2(170.0F, 0.0F))) {
                if (ctx.world != nullptr) {
                    newScene(*ctx.world, ctx.selection);
                    ctx.selectedEntityId = 0;
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (showOpenConfirmModal) {
            ImGui::OpenPopup("Unsaved Changes##OpenScene");
            showOpenConfirmModal = false;
        }
        if (ImGui::BeginPopupModal("Unsaved Changes##OpenScene", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextColored(toImVec4(theme.statusWarning), "[!] Unsaved Modifications");
            ImGui::Text("The active scene has unsaved changes.\nDo you want to discard them and "
                        "open a different scene?");
            ImGui::Separator();
            if (ImGui::Button("Discard & Open...", ImVec2(160.0F, 0.0F))) {
                showOpenDialogModal = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (showOpenDialogModal) {
            ImGui::OpenPopup("Open Scene");
            showOpenDialogModal = false;
        }
        if (ImGui::BeginPopupModal("Open Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Enter .anteray or .hikari scene file path:");
            ImGui::InputText("##OpenPath", openPathBuffer, sizeof(openPathBuffer));
            ImGui::Spacing();
            ImGui::TextDisabled("Quick Benchmarks:");
            ImGui::SameLine();
            if (ImGui::SmallButton("Sponza")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/benchmark-scenes/Sponza_Benchmark.hikari");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Flight Helmet")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/benchmark-scenes/FlightHelmet_Benchmark.hikari");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Damaged Helmet")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/benchmark-scenes/DamagedHelmet_Benchmark.hikari");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Bistro")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/benchmark-scenes/Bistro_Benchmark.hikari");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Sample")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/scenes/sample.hikari");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("TPP Character")) {
                std::snprintf(openPathBuffer, sizeof(openPathBuffer),
                              "assets/scenes/CharacterController_TPP_Test.hikari");
            }
            ImGui::Separator();
            if (ImGui::Button("Open", ImVec2(120.0F, 0.0F))) {
                if (ctx.world != nullptr) {
                    if (loadSceneAsync(*ctx.world, openPathBuffer, ctx.selection, ctx.editorCamera,
                                       ctx.sceneRenderer, ctx.assetManager, ctx.jobSystem)) {
                        ctx.selectedEntityId = 0;
                        ImGui::CloseCurrentPopup();
                    }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (showSaveAsDialogModal) {
            ImGui::OpenPopup("Save Scene As");
            showSaveAsDialogModal = false;
        }
        if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Enter destination .anteray scene file path:");
            ImGui::InputText("##SaveAsPath", savePathBuffer, sizeof(savePathBuffer));
            ImGui::Separator();
            if (ImGui::Button("Save", ImVec2(120.0F, 0.0F))) {
                if (ctx.world != nullptr) {
                    if (saveScene(*ctx.world, savePathBuffer, ctx.sceneRenderer,
                                  ctx.editorCamera)) {
                        ImGui::CloseCurrentPopup();
                    }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (showSceneErrorModal) {
            ImGui::OpenPopup("Scene Operation Error");
            showSceneErrorModal = false;
        }
        if (ImGui::BeginPopupModal("Scene Operation Error", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextColored(toImVec4(theme.statusError), "[!] Error:");
            ImGui::TextWrapped("%s", lastSceneError.c_str());
            ImGui::Separator();
            if (ImGui::Button("OK", ImVec2(120.0F, 0.0F))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        drawAnterayLoadingScreen(ctx);
    }

    void drawToolbar(EditorContext& ctx) {
        const auto& theme = getActiveThemeColors();
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        float menuBarHeight = lastMenuBarHeight;
        float toolbarHeight = ThemeMetrics::kToolbarHeight;

        ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->Pos.y + menuBarHeight));
        ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, toolbarHeight));
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ThemeMetrics::kSpacingL, ThemeMetrics::kSpacingXS));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0F);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, toImVec4(theme.backgroundApp));

        if (ImGui::Begin("##EditorToolbar", nullptr, flags)) {
            // Subtle bottom hairline separator between toolbar and dockspace
            ImDrawList* bgDraw = ImGui::GetWindowDrawList();
            const ImVec2 winPos = ImGui::GetWindowPos();
            const ImVec2 winSize = ImGui::GetWindowSize();
            bgDraw->AddLine(ImVec2(winPos.x, winPos.y + winSize.y - 1.0F),
                            ImVec2(winPos.x + winSize.x, winPos.y + winSize.y - 1.0F),
                            ImGui::GetColorU32(toImVec4(theme.borderSubtle)), 1.0F);

            // Group 1: Quick file/edit/build actions & Workspace layout controls
            if (drawIconButton("##ToolbarSave", EditorIcons::kSave, "Save Scene (Ctrl+S)",
                               isSceneDirty, isSceneDirty ? &theme.statusWarning : nullptr, 0.0F,
                               ThemeMetrics::kButtonHeightStandard)) {
                if (ctx.world != nullptr) {
                    saveScene(*ctx.world, nullptr, ctx.sceneRenderer, ctx.editorCamera);
                }
            }
            ImGui::SameLine(0.0F, ThemeMetrics::kSpacingXS);
            ImGui::BeginDisabled(true);
            (void)drawIconButton("##ToolbarUndo", "<", "Undo (Ctrl+Z) - Not yet recorded", false,
                                 nullptr, 24.0F, ThemeMetrics::kButtonHeightStandard);
            ImGui::SameLine(0.0F, ThemeMetrics::kSpacingXXS);
            (void)drawIconButton("##ToolbarRedo", ">", "Redo (Ctrl+Y) - Not yet recorded", false,
                                 nullptr, 24.0F, ThemeMetrics::kButtonHeightStandard);
            ImGui::EndDisabled();
            ImGui::SameLine(0.0F, ThemeMetrics::kSpacingXS);
            if (drawIconButton("##ToolbarBuild", "Build",
                               "Refresh Scripts & Shader Permutations Cache", false, nullptr, 0.0F,
                               ThemeMetrics::kButtonHeightStandard)) {
                ENG_LOG_INFO("Editor", "Build check: Lua scripts and shader cache refreshed");
            }

            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");
            ImGui::SameLine();

            const char* layoutNames[] = {"Default Studio", "Wide Viewport", "Inspector Focus"};
            ImGui::SetNextItemWidth(124.0F);
            if (ImGui::Combo("##LayoutCombo", &activeLayoutPreset, layoutNames, 3)) {
                buildDefaultLayout(ImGui::GetID("AnterayRootDockSpace"), activeLayoutPreset);
            }
            ImGui::SameLine(0.0F, ThemeMetrics::kSpacingXS);
            if (ImGui::Button("Reset Layout", ImVec2(0.0F, ThemeMetrics::kButtonHeightStandard))) {
                layoutResetPending = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Reset Docking Layout to Default");
            }

            // Group 2: Transport simulation controls (Centered Island)
            auto simState =
                ctx.runtimeSession
                    ? ctx.runtimeSession->getSimulationState()
                    : (ctx.isSimulating ? (ctx.isPaused ? framework::SimulationState::Paused
                                                        : framework::SimulationState::Playing)
                                        : framework::SimulationState::Edit);
            bool canPlay = (simState == framework::SimulationState::Edit ||
                            simState == framework::SimulationState::Stopped);
            bool canPause = (simState == framework::SimulationState::Playing);
            bool canResume = (simState == framework::SimulationState::Paused);
            bool canStep = (simState == framework::SimulationState::Paused);
            bool canStop = (simState == framework::SimulationState::Playing ||
                            simState == framework::SimulationState::Paused);

            constexpr float kTransportIslandWidth = 470.0F;
            float centerPosX = (viewport->Size.x - kTransportIslandWidth) * 0.5F;
            if (centerPosX > ImGui::GetCursorPosX()) {
                ImGui::SameLine(centerPosX);
            } else {
                ImGui::SameLine();
            }

            // Play button
            if (drawTransportButton(EditorIcons::kPlay, "Play", theme.transportPlay, !canPlay,
                                    canPlay)) {
                if (ctx.selection != nullptr) {
                    ctx.selection->clear();
                }
                ctx.selectedEntityId = 0;
                if (ctx.runtimeSession != nullptr) {
                    (void)ctx.runtimeSession->play();
                    ctx.world = ctx.runtimeSession->getActiveWorld();
                    ctx.conductor = ctx.runtimeSession->getActiveConductor();
                    ctx.simulationState = ctx.runtimeSession->getSimulationState();
                    ctx.isRuntimeActive = ctx.runtimeSession->isSimulating();
                    ctx.isSimulating = ctx.runtimeSession->isSimulating();
                    ctx.isPaused = false;
                } else {
                    ctx.isSimulating = true;
                    ctx.isPaused = false;
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Start Simulation (F5 / Ctrl+P)");
            }

            ImGui::SameLine();

            // Pause button
            if (drawTransportButton(EditorIcons::kPause, "Pause", theme.transportPause, !canPause,
                                    simState == framework::SimulationState::Paused)) {
                if (ctx.runtimeSession != nullptr) {
                    (void)ctx.runtimeSession->pause();
                    ctx.simulationState = ctx.runtimeSession->getSimulationState();
                    ctx.isPaused = true;
                } else {
                    ctx.isPaused = true;
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Pause Simulation (Ctrl+P)");
            }

            ImGui::SameLine();

            // Resume button
            if (drawTransportButton(EditorIcons::kResume, "Resume", theme.transportResume,
                                    !canResume, canResume)) {
                if (ctx.runtimeSession != nullptr) {
                    (void)ctx.runtimeSession->resume();
                    ctx.simulationState = ctx.runtimeSession->getSimulationState();
                    ctx.isPaused = false;
                } else {
                    ctx.isPaused = false;
                }
            }

            ImGui::SameLine();

            // Step button
            if (drawTransportButton(EditorIcons::kStep, "Step", theme.transportStep, !canStep)) {
                if (ctx.runtimeSession != nullptr) {
                    (void)ctx.runtimeSession->step(Duration::fromMilliseconds(16));
                }
                ENG_LOG_INFO("Editor", "Simulation Step executed");
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Advance Single Frame Step (F10)");
            }

            ImGui::SameLine();

            // Stop button
            if (drawTransportButton(EditorIcons::kStop, "Stop", theme.transportStop, !canStop,
                                    canStop)) {
                if (ctx.selection != nullptr) {
                    ctx.selection->clear();
                }
                ctx.selectedEntityId = 0;
                if (ctx.runtimeSession != nullptr) {
                    (void)ctx.runtimeSession->stop();
                    ctx.world = ctx.runtimeSession->getActiveWorld();
                    ctx.conductor = ctx.runtimeSession->getActiveConductor();
                    ctx.simulationState = ctx.runtimeSession->getSimulationState();
                    ctx.isRuntimeActive = false;
                    ctx.isSimulating = false;
                    ctx.isPaused = false;
                } else {
                    ctx.isSimulating = false;
                    ctx.isPaused = false;
                }
                ENG_LOG_INFO("Editor", "Simulation Stopped; returned to Edit Mode");
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Stop Simulation & Restore Edit State (Shift+F5 / Ctrl+X)");
            }

            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();

            // Simulation Mode Badge
            if (simState == framework::SimulationState::Playing) {
                drawStatusPill("PLAYING", theme.statusSuccess);
            } else if (simState == framework::SimulationState::Paused) {
                drawStatusPill("PAUSED", theme.statusWarning);
            } else {
                drawStatusPill("EDIT MODE", theme.textMuted);
            }

            // Group 3: Two-State Conductor badge & quick switch
            if (ctx.conductor != nullptr) {
                float rightAnchor = viewport->Size.x - 330.0F;
                if (ImGui::GetCursorPosX() < rightAnchor) {
                    ImGui::SameLine(rightAnchor);
                } else {
                    ImGui::SameLine();
                }

                auto activeSlot = ctx.conductor->getActiveSlot();
                auto state = ctx.conductor->getState();

                std::string_view slotName = ctx.conductor->getSlotDisplayName(activeSlot);
                char slotBuf[64];
                std::snprintf(slotBuf, sizeof(slotBuf), "Active: %.*s",
                              static_cast<int>(slotName.size()), slotName.data());

                if (state == framework::ConductorState::Transitioning) {
                    drawBadge("Transitioning", theme.badgeStandby);
                } else {
                    drawBadge(slotBuf, (activeSlot == framework::ActiveSlot::SlotA)
                                           ? theme.accentPrimary
                                           : theme.statusWarning);
                }

                ImGui::SameLine();
                if (state == framework::ConductorState::Active) {
                    auto targetSlot = (activeSlot == framework::ActiveSlot::SlotA)
                                          ? framework::ActiveSlot::SlotB
                                          : framework::ActiveSlot::SlotA;
                    std::string_view targetName = ctx.conductor->getSlotDisplayName(targetSlot);
                    char switchLabel[64];
                    std::snprintf(switchLabel, sizeof(switchLabel), "Switch to %.*s",
                                  static_cast<int>(targetName.size()), targetName.data());
                    if (ImGui::SmallButton(switchLabel)) {
                        (void)ctx.conductor->requestTransition(targetSlot, true);
                    }
                } else if (state == framework::ConductorState::Prepared) {
                    if (ImGui::SmallButton("Commit Switch")) {
                        (void)ctx.conductor->executeTransition();
                    }
                }
            } else {
                ImGui::SameLine();
                ImGui::TextDisabled("[Conductor: Standalone]");
            }

            // Group 4: Settings Quick-Access Toolbar Button
            float settingsAnchor = viewport->Size.x - 85.0F;
            if (ImGui::GetCursorPosX() < settingsAnchor) {
                ImGui::SameLine(settingsAnchor);
            } else {
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("* Settings")) {
                for (auto& panel : panels) {
                    if (panel->getId() == "settings" || panel->getId() == "Settings") {
                        panel->setOpen(!panel->isOpen());
                        break;
                    }
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Open Settings & Preferences (Ctrl+Shift+P / Ctrl+,)");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }

    void drawStatusBar(EditorContext& ctx) {
        const auto& theme = getActiveThemeColors();
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        float statusHeight = ThemeMetrics::kStatusBarHeight;

        ImGui::SetNextWindowPos(
            ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - statusHeight));
        ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, statusHeight));
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ThemeMetrics::kSpacingL, ThemeMetrics::kSpacingXS));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0F);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, toImVec4(theme.backgroundDarkest));

        if (ImGui::Begin("##EditorStatusBar", nullptr, flags)) {
            ImDrawList* bgDraw = ImGui::GetWindowDrawList();
            const ImVec2 winPos = ImGui::GetWindowPos();
            const ImVec2 winSize = ImGui::GetWindowSize();
            bgDraw->AddLine(winPos, ImVec2(winPos.x + winSize.x, winPos.y),
                            ImGui::GetColorU32(toImVec4(theme.borderSubtle)), 1.0F);
            pushEditorFont(EditorFontRole::Secondary);
            // Left: Mode & status badge
            if (ctx.isRuntimeActive) {
                if (ctx.isPaused) {
                    drawStatusPill("RUNTIME PAUSED", theme.statusWarning);
                } else {
                    drawStatusPill("RUNTIME PLAYING", theme.statusSuccess);
                }
            } else {
                drawStatusPill("EDIT MODE", theme.textMuted);
            }
            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");
            ImGui::SameLine();
            if (!currentScenePath.empty()) {
                ImGui::TextColored(toImVec4(theme.textSecondary), "Scene: %s%s",
                                   currentScenePath.c_str(), isSceneDirty ? "*" : "");
            } else {
                ImGui::TextColored(toImVec4(theme.textMuted), "Scene: [Untitled]%s",
                                   isSceneDirty ? "*" : "");
            }
            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");

            // Selected entity badge
            ImGui::SameLine();
            if (ctx.selection != nullptr && ctx.selection->count() > 1) {
                ImGui::TextColored(toImVec4(theme.textPrimary), "Selected: %zu Entities",
                                   ctx.selection->count());
            } else if (ctx.selectedEntityId != 0 && ctx.world != nullptr &&
                       ctx.world->isAlive(world::EntityHandle(ctx.selectedEntityId))) {
                std::string_view nameSv =
                    ctx.world->getEntityName(world::EntityHandle(ctx.selectedEntityId));
                if (!nameSv.empty()) {
                    ImGui::TextColored(toImVec4(theme.textPrimary), "Selected: %.*s (#%llu)",
                                       static_cast<int>(nameSv.size()), nameSv.data(),
                                       static_cast<unsigned long long>(ctx.selectedEntityId));
                } else {
                    ImGui::TextColored(toImVec4(theme.textPrimary), "Selected: Entity #%llu",
                                       static_cast<unsigned long long>(ctx.selectedEntityId));
                }
            } else {
                ImGui::TextColored(toImVec4(theme.textMuted), "No Selection");
            }

            // ECS stats
            if (ctx.world != nullptr) {
                ImGui::SameLine();
                ImGui::TextColored(toImVec4(theme.borderMedium), "|");
                ImGui::SameLine();
                flecs::world& ecs = ctx.world->getRawWorld();
                ImGui::TextColored(toImVec4(theme.textSecondary), "ECS: %d entities",
                                   ecs.count<flecs::Component>());
            }

            // Right: GPU & resolution & performance
            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");
            ImGui::SameLine();
            if (ctx.rhiDevice != nullptr) {
                ImGui::TextColored(toImVec4(theme.textSecondary), "Vulkan 1.3 | %s",
                                   ctx.rhiDevice->getCaps().deviceName.data());
            } else {
                ImGui::TextColored(toImVec4(theme.textMuted), "Null RHI");
            }

            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");
            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.textSecondary), "Viewport: %ux%u", ctx.windowWidth,
                               ctx.windowHeight);

            ImGui::SameLine();
            ImGui::TextColored(toImVec4(theme.borderMedium), "|");
            ImGui::SameLine();

            Color4f fpsColor = (ctx.currentFps >= 55.0F)   ? theme.statusSuccess
                               : (ctx.currentFps >= 30.0F) ? theme.statusWarning
                                                           : theme.statusError;
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            ImVec2 p = ImGui::GetCursorScreenPos();
            const float radius = 3.5F;
            const float lineHeight = ImGui::GetTextLineHeight();
            const float centerY = p.y + (lineHeight * 0.5F);
            drawList->AddCircleFilled(ImVec2(p.x + radius + 1.0F, centerY), radius,
                                      ImGui::GetColorU32(toImVec4(fpsColor)));
            ImGui::Dummy(ImVec2((radius * 2.0F) + 5.0F, lineHeight));
            ImGui::SameLine(0.0F, 0.0F);
            ImGui::TextColored(
                toImVec4(fpsColor), "FPS: %.1f | Frame: %.2f ms | CPU: %.2f ms | GPU: %s",
                static_cast<double>(ctx.currentFps), static_cast<double>(ctx.lastFrameTimeMs),
                static_cast<double>(ctx.cpuTimeMs), ctx.hasGpuTiming ? "Active" : "N/A");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "FPS: %.1f (Avg: %.1f, Min: %.1f, Max: %.1f)\n"
                    "Frame Time: %.2f ms (Avg: %.2f ms)\n"
                    "CPU Time: %.2f ms (Avg: %.2f ms)\n"
                    "GPU Hardware Time: %s",
                    static_cast<double>(ctx.currentFps), static_cast<double>(ctx.averageFps),
                    static_cast<double>(ctx.minFps), static_cast<double>(ctx.maxFps),
                    static_cast<double>(ctx.lastFrameTimeMs),
                    static_cast<double>(ctx.averageFrameTimeMs), static_cast<double>(ctx.cpuTimeMs),
                    static_cast<double>(ctx.averageCpuTimeMs),
                    ctx.hasGpuTiming ? "Active" : "N/A (Queries unsupported)");
            }
            popEditorFont();
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }

    bool saveLayoutToFile(const char* filepath) {
        if (filepath == nullptr || filepath[0] == '\0') {
            return false;
        }
        ImGui::SaveIniSettingsToDisk(filepath);
        ENG_LOG_INFO("Editor", "Saved workspace docking layout to disk");
        return true;
    }

    bool loadLayoutFromFile(const char* filepath) {
        if (filepath == nullptr || filepath[0] == '\0') {
            return false;
        }
        std::ifstream file(filepath);
        if (!file.is_open()) {
            ENG_LOG_INFO("Editor", "No saved layout found. Default layout will be created.");
            layoutResetPending = true;
            return false;
        }
        // Verify file is not empty or corrupted
        file.seekg(0, std::ios::end);
        auto size = file.tellg();
        if (size <= 10) {
            ENG_LOG_WARN("Editor", "Layout file is empty or corrupted. Rebuilding default.");
            layoutResetPending = true;
            return false;
        }

        ImGui::LoadIniSettingsFromDisk(filepath);
        ENG_LOG_INFO("Editor", "Restored workspace docking layout from disk");
        return true;
    }
};

WorkspaceManager::WorkspaceManager() : impl_(std::make_unique<Impl>()) {}
WorkspaceManager::~WorkspaceManager() = default;

WorkspaceManager::WorkspaceManager(WorkspaceManager&&) noexcept = default;
WorkspaceManager& WorkspaceManager::operator=(WorkspaceManager&&) noexcept = default;

void WorkspaceManager::registerPanel(std::unique_ptr<EditorPanel> panel) {
    if (panel != nullptr) {
        impl_->panels.push_back(std::move(panel));
    }
}

EditorPanel* WorkspaceManager::findPanel(std::string_view id) const noexcept {
    for (const auto& panel : impl_->panels) {
        if (panel->getId() == id) {
            return panel.get();
        }
    }
    return nullptr;
}

const std::vector<std::unique_ptr<EditorPanel>>& WorkspaceManager::getPanels() const noexcept {
    return impl_->panels;
}

void WorkspaceManager::setLayoutFilePath(std::string_view path) {
    impl_->layoutFilePath = std::string(path);
}

std::string_view WorkspaceManager::getLayoutFilePath() const noexcept {
    return impl_->layoutFilePath;
}

void WorkspaceManager::requestLayoutReset() noexcept {
    impl_->layoutResetPending = true;
}

bool WorkspaceManager::isLayoutResetPending() const noexcept {
    return impl_->layoutResetPending;
}

bool WorkspaceManager::saveLayout(const char* customPath) {
    return impl_->saveLayoutToFile(customPath != nullptr ? customPath
                                                         : impl_->layoutFilePath.c_str());
}

bool WorkspaceManager::loadLayout(const char* customPath) {
    if (customPath != nullptr) {
        return impl_->loadLayoutFromFile(customPath);
    }
    std::error_code ec;
    if (impl_->layoutFilePath == "anteray_editor_layout.ini" &&
        !std::filesystem::exists(impl_->layoutFilePath, ec) &&
        std::filesystem::exists("hikari_editor_layout.ini", ec)) {
        return impl_->loadLayoutFromFile("hikari_editor_layout.ini");
    }
    return impl_->loadLayoutFromFile(impl_->layoutFilePath.c_str());
}

bool WorkspaceManager::newScene(world::World& world, SelectionModel* selection) {
    return impl_->newScene(world, selection);
}

bool WorkspaceManager::saveScene(world::World& world, const char* customPath,
                                 render::SceneRenderer* renderer, EditorCamera* camera) {
    return impl_->saveScene(world, customPath, renderer, camera);
}

bool WorkspaceManager::openScene(world::World& world, const char* filepath,
                                 SelectionModel* selection, EditorCamera* camera,
                                 render::SceneRenderer* renderer) {
    return impl_->openScene(world, filepath, selection, camera, renderer);
}

bool WorkspaceManager::loadBenchmarkScene(world::World& world, const char* filepath,
                                          SelectionModel* selection,
                                          render::AssetManager* assetManager, EditorCamera* camera,
                                          render::SceneRenderer* renderer) {
    return impl_->loadBenchmarkScene(world, filepath, selection, assetManager, camera, renderer);
}

bool WorkspaceManager::loadSceneAsync(world::World& world, const char* filepath,
                                      SelectionModel* selection, EditorCamera* camera,
                                      render::SceneRenderer* renderer,
                                      render::AssetManager* assetManager, JobSystem* jobSystem) {
    return impl_->loadSceneAsync(world, filepath, selection, camera, renderer, assetManager,
                                 jobSystem);
}

bool WorkspaceManager::isAsyncLoading() const noexcept {
    return impl_->isAsyncLoading;
}

void WorkspaceManager::cancelAsyncLoad() noexcept {
    impl_->cancelAsyncLoad();
}

void WorkspaceManager::resetBenchmarkCamera(EditorCamera* camera) noexcept {
    impl_->resetBenchmarkCamera(camera);
}

std::string_view WorkspaceManager::getCurrentScenePath() const noexcept {
    return impl_->currentScenePath;
}

void WorkspaceManager::setCurrentScenePath(std::string_view path) {
    impl_->currentScenePath = std::string(path);
    std::filesystem::path p(impl_->currentScenePath);
    impl_->currentSceneName = p.stem().string();
}

bool WorkspaceManager::isSceneDirty() const noexcept {
    return impl_->isSceneDirty;
}

void WorkspaceManager::markSceneDirty() noexcept {
    impl_->isSceneDirty = true;
}

void WorkspaceManager::clearSceneDirty() noexcept {
    impl_->isSceneDirty = false;
}

void WorkspaceManager::drawWorkspace(EditorContext& ctx) {
    if (ctx.requestMarkDirty) {
        impl_->isSceneDirty = true;
        ctx.requestMarkDirty = false;
    }
    ctx.isSceneDirty = impl_->isSceneDirty;

    impl_->drawMainMenuBar(ctx);
    impl_->drawToolbar(ctx);
    impl_->drawStatusBar(ctx);

    // DockSpace Host Window
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    float menuBarHeight = impl_->lastMenuBarHeight;
    float toolbarHeight = ThemeMetrics::kToolbarHeight;
    float statusHeight = ThemeMetrics::kStatusBarHeight;

    ImVec2 dockspacePos = ImVec2(viewport->Pos.x, viewport->Pos.y + menuBarHeight + toolbarHeight);
    ImVec2 dockspaceSize =
        ImVec2(viewport->Size.x, viewport->Size.y - menuBarHeight - toolbarHeight - statusHeight);

    ImGui::SetNextWindowPos(dockspacePos);
    ImGui::SetNextWindowSize(dockspaceSize);
    ImGui::SetNextWindowViewport(viewport->ID);

    ImGuiWindowFlags hostFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                 ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));

    ImGui::Begin("##RootDockSpaceHost", nullptr, hostFlags);
    ImGui::PopStyleVar(3);

    ImGuiID dockspaceId = ImGui::GetID("AnterayRootDockSpace");

    // Check if layout needs to be built
    if (impl_->layoutResetPending || ImGui::DockBuilderGetNode(dockspaceId) == nullptr) {
        impl_->buildDefaultLayout(dockspaceId, impl_->activeLayoutPreset);
        impl_->layoutResetPending = false;
    }

    ImGui::DockSpace(dockspaceId, ImVec2(0.0F, 0.0F), ImGuiDockNodeFlags_None);
    ImGui::End();

    // Render all open registered panels
    for (auto& panel : impl_->panels) {
        if (panel->isOpen()) {
            panel->draw(ctx);
        }
    }
}

} // namespace eng::editor
