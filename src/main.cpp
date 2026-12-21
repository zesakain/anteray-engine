/// @file main.cpp
/// @brief Primary engine executable for Hikari: Two-State Conductor over Shared World.

#include "anim/animation_components.h"
#include "audio/audio_system.h"
#include "core/job_system.h"
#include "core/log.h"
#include "core/time.h"
#include "core/time/cpu_profiler.h"
#include "framework/audio_components.h"
#include "framework/audio_script_bindings.h"
#include "framework/character_animation.h"
#include "framework/character_components.h"
#include "framework/conductor.h"
#include "framework/mode.h"
#include "framework/third_person_camera.h"
#include "physics/physics_components.h"
#include "physics/physics_world.h"
#include "platform/platform.h"
#include "render/asset_manager.h"
#include "render/gltf_scene_importer.h"
#include "render/image.h"
#include "render/light_components.h"
#include "render/mesh_component.h"
#include "render/render_graph.h"
#include "render/scene_renderer.h"
#include "rhi/command_list.h"
#include "rhi/rhi_device.h"
#include "script/script_components.h"
#include "script/script_engine.h"
#include "ui/ui_system.h"
#include "world/world.h"

#if defined(ANTERAY_BUILD_EDITOR)
#include "editor/editor_camera.h"
#include "editor/editor_engine.h"
#include "editor/editor_panel.h"
#include "editor/workspace_manager.h"
#include "framework/runtime_session.h"
#include "framework/scene_serializer.h"
#include "world/hierarchy_systems.h"
#endif

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

using namespace eng;

namespace {

// -----------------------------------------------------------------------------
// Demonstration Gameplay Modes
// -----------------------------------------------------------------------------

class StateAMode final : public framework::Mode {
public:
    [[nodiscard]] std::string_view getName() const noexcept override { return "State A"; }

    [[nodiscard]] Result<void> enter(world::World& /*world*/) override {
        ENG_LOG_INFO("Conductor", "Entering State A (Active Role)");
        return Result<void>::success();
    }

    void update(world::World& /*world*/, Duration /*delta*/) override {
        // Authoritative State A continuous simulation update
    }

    [[nodiscard]] Result<void> exit(world::World& /*world*/) override {
        ENG_LOG_INFO("Conductor", "Exiting State A");
        return Result<void>::success();
    }

    [[nodiscard]] Result<framework::PreparationStatus>
    prepare(const world::ReadOnlyWorld& /*world*/, framework::StateContext& /*standbyContext*/,
            const Budget& /*budget*/) override {
        // Speculatively prepares entry state for State A
        return framework::PreparationStatus::Ready;
    }

    [[nodiscard]] Result<void> commit(world::World& /*world*/) override {
        return Result<void>::success();
    }

    void cancelPrepare() override {}

    [[nodiscard]] framework::ModeState getModeState() const noexcept override {
        return framework::ModeState::Active;
    }
};

class StateBMode final : public framework::Mode {
public:
    [[nodiscard]] std::string_view getName() const noexcept override { return "State B"; }

    [[nodiscard]] Result<void> enter(world::World& /*world*/) override {
        ENG_LOG_INFO("Conductor", "Entering State B (Active Role) with entry slow-motion");
        return Result<void>::success();
    }

    void update(world::World& /*world*/, Duration /*delta*/) override {
        // Authoritative State B continuous simulation update
    }

    [[nodiscard]] Result<void> exit(world::World& /*world*/) override {
        ENG_LOG_INFO("Conductor", "Exiting State B");
        return Result<void>::success();
    }

    [[nodiscard]] Result<framework::PreparationStatus>
    prepare(const world::ReadOnlyWorld& /*world*/, framework::StateContext& /*standbyContext*/,
            const Budget& /*budget*/) override {
        // Standby preparation: speculatively prepares entry state for State B
        return framework::PreparationStatus::Ready;
    }

    [[nodiscard]] Result<void> commit(world::World& /*world*/) override {
        return Result<void>::success();
    }

    void cancelPrepare() override {}

    [[nodiscard]] framework::ModeState getModeState() const noexcept override {
        return framework::ModeState::Active;
    }
};

} // namespace

int main(int argc, char* argv[]) {
    bool headless = false;
    uint32_t targetFrames = 0; // 0 = continuous until window close / quit
    uint32_t windowWidth = 1280;
    uint32_t windowHeight = 720;
    std::string scenePath;
    uint32_t profileFrames = 0;
    std::string profileScenario = "idle";

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--headless") {
            headless = true;
        } else if (arg == "--frames" && i + 1 < argc) {
            targetFrames = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--width" && i + 1 < argc) {
            windowWidth = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--height" && i + 1 < argc) {
            windowHeight = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--scene" && i + 1 < argc) {
            scenePath = argv[++i];
        } else if (arg == "--profile-frames" && i + 1 < argc) {
            profileFrames = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--profile-scenario" && i + 1 < argc) {
            profileScenario = argv[++i];
        } else if (arg == "--benchmark" && i + 1 < argc) {
            std::string benchName = argv[++i];
            if (benchName == "sponza") {
                scenePath = "test-assets/benchmark/sponza/Sponza.gltf";
            } else if (benchName == "flight_helmet" || benchName == "helmet") {
                scenePath = "test-assets/benchmark/flight_helmet/FlightHelmet.gltf";
            } else if (benchName == "damaged_helmet") {
                scenePath = "test-assets/DamagedHelmet.glb";
            } else {
                scenePath = benchName;
            }
        } else if (arg == "--version") {
            std::cout << "ANTERAY ENGINE 0.1.0 (Phase 6 Architecture Complete)\n";
            std::cout << "Architecture: Two-State Conductor over Shared World (C++20)\n";
            return 0;
        } else if (arg == "--help") {
            std::cout << "ANTERAY ENGINE\n";
            std::cout << "Usage: anteray [options]\n\n";
            std::cout << "Options:\n";
            std::cout << "  --headless         Run continuous headless simulation without window\n";
            std::cout << "  --frames <count>   Execute for <count> simulation frames then exit\n";
            std::cout << "  --width <pixels>   Set window width in pixels (default: 1280)\n";
            std::cout << "  --height <pixels>  Set window height in pixels (default: 720)\n";
            std::cout << "  --scene <path>     Load scene or glTF model (.hikari, .gltf, .glb)\n";
            std::cout << "  --benchmark <name> Load benchmark scene (sponza, flight_helmet, "
                         "damaged_helmet)\n";
            std::cout << "  --version          Display engine build version\n";
            std::cout << "  --help             Display command-line options\n";
            return 0;
        }
    }

    if (headless && targetFrames == 0) {
        targetFrames = 60; // Default headless run limit for CI / automated runs
    }

    ENG_LOG_INFO("Core", "=== ANTERAY ENGINE 0.1.0 Initializing ===");

    // 1. Core Job System
    JobSystemConfig jobConfig{.workerCount = 4, .maxJobs = 1024, .maxDependencies = 2048};
    size_t jobBytes = JobSystem::requiredBytes(jobConfig);
    std::vector<std::byte> jobStorage(jobBytes);
    JobSystem jobSystem(jobStorage, jobConfig);

    // 2. Platform Subsystem
    platform::PlatformConfig platConfig{.headless = headless};
    auto platRes = platform::createPlatform(platConfig);
    if (!platRes.hasValue()) {
        ENG_LOG_CRITICAL("Platform", "Failed to initialize platform subsystem");
        return 1;
    }
    auto platform = std::move(platRes.value());

    // 3. Window & RHI Device
    std::unique_ptr<rhi::RhiDevice> rhiDevice;
    std::unique_ptr<platform::Window> window;

    if (headless) {
        auto devRes = rhi::createNullDevice();
        ENG_ASSERT(devRes.hasValue(), "Failed to create Null RHI device in headless mode");
        rhiDevice = std::move(devRes.value());
    } else {
        auto winRes = platform->createWindow(platform::WindowDesc{.title = "ANTERAY ENGINE",
                                                                  .width = windowWidth,
                                                                  .height = windowHeight,
                                                                  .vulkan = true});
        if (winRes.hasValue()) {
            window = std::move(winRes.value());
            if (std::filesystem::exists("assets/textures/branding/hikari_logo.jpg")) {
                auto iconRes = render::ImageDecoder::decodeFromFile(
                    "assets/textures/branding/hikari_logo.jpg", 4, true);
                if (iconRes.hasValue() && iconRes.value().width > 0 && iconRes.value().height > 0) {
                    const auto& img = iconRes.value();
                    const uint32_t side = std::max(img.width, img.height);
                    std::vector<uint8_t> squarePixels(
                        static_cast<size_t>(side) * static_cast<size_t>(side) * 4ULL, 0U);
                    // Fill square canvas with canonical logo background edge pixel to preserve
                    // original aspect ratio without stretching on OS taskbars.
                    const uint8_t bgR = img.pixels[0];
                    const uint8_t bgG = img.pixels[1];
                    const uint8_t bgB = img.pixels[2];
                    for (size_t i = 0; i < squarePixels.size(); i += 4) {
                        squarePixels[i] = bgR;
                        squarePixels[i + 1] = bgG;
                        squarePixels[i + 2] = bgB;
                        squarePixels[i + 3] = 255U;
                    }
                    const uint32_t offsetX = (side - img.width) / 2U;
                    const uint32_t offsetY = (side - img.height) / 2U;
                    for (uint32_t y = 0; y < img.height; ++y) {
                        const uint8_t* srcRow =
                            img.pixels.data() + (static_cast<size_t>(y) * img.width * 4ULL);
                        uint8_t* dstRow =
                            squarePixels.data() +
                            ((static_cast<size_t>(y + offsetY) * side + offsetX) * 4ULL);
                        std::memcpy(dstRow, srcRow, static_cast<size_t>(img.width) * 4ULL);
                    }
                    window->setIcon(squarePixels.data(), side, side);
                }
            }
            rhi::VulkanDeviceDesc vkDesc{.windowHandle = window->getNativeHandle(),
                                         .enableValidation = false};
            auto devRes = rhi::createVulkanDevice(vkDesc);
            if (devRes.hasValue()) {
                rhiDevice = std::move(devRes.value());
            }
        }
        if (!rhiDevice) {
            ENG_LOG_WARN("RHI", "Vulkan device unavailable; falling back to NullDevice");
            auto devRes = rhi::createNullDevice();
            rhiDevice = std::move(devRes.value());
        }
    }

    // 4. Command List
    auto cmdRes = rhiDevice->createCommandList();
    if (!cmdRes.hasValue()) {
        ENG_LOG_CRITICAL("RHI", "Failed to create main command list");
        return 1;
    }
    auto mainCmd = std::move(cmdRes.value());

    uint32_t frameCount = 0;

    {
        // 5. Shared Simulation World & Subsystems
        physics::PhysicsWorld physicsWorld;
        script::ScriptEngine scriptEngine;
        world::World world;

        physics::registerPhysicsComponents(world);
        physics::registerPhysicsSystems(world, physicsWorld);

        anim::registerAnimationComponents(world);
        render::registerRenderComponents(world);
        framework::registerCharacterComponents(world);
        framework::registerCharacterAnimationComponents(world);
        framework::registerAudioComponents(world);
        world.getRawWorld().component<framework::ThirdPersonCameraComponent>(
            "ThirdPersonCameraComponent");

        audio::AudioSystem audioSystem;
        audio::AudioConfig audioConfig{};
        audioConfig.backendType =
            headless ? audio::AudioBackendType::Null : audio::AudioBackendType::Auto;
        audioConfig.allowNullFallback = true;
        if (audioSystem.initialize(audioConfig).hasValue()) {
            audioSystem.bindJobSystem(&jobSystem);
            ENG_LOG_FORMAT(LogLevel::Info, "Audio", "AudioSystem initialized (%s)",
                           std::string(audioSystem.getActiveBackendName()).c_str());
        } else {
            ENG_LOG_WARN("Audio", "AudioSystem initialization failed; continuing without audio");
        }

        (void)scriptEngine.initialize();
        scriptEngine.bindWorld(&world);
        // Standard entity update hook for editor / game scripts
        (void)scriptEngine.executeString(R"(
function on_update(entity, dt)
    -- Default Lua entity tick handler
end
)");
        script::registerScriptComponents(world);
        script::registerScriptSystems(world, scriptEngine);
#if !defined(ANTERAY_BUILD_EDITOR)
        framework::AudioScriptBridge runtimeAudioScriptBridge;
        if (audioSystem.isInitialized()) {
            framework::registerAudioSystems(world, audioSystem);
            (void)framework::registerAudioScriptBindings(scriptEngine, audioSystem);
            runtimeAudioScriptBridge.bind(&scriptEngine, &audioSystem);
        }
#endif

        ui::UiSystem uiSystem;
        (void)uiSystem.initialize({.width = 1280, .height = 720}, *rhiDevice);

        const std::string_view kMainHudRml = R"(
<rml>
<head>
<title>ANTERAY Diagnostics HUD</title>
<style>
body {
    font-family: Arial;
    font-size: 14px;
    color: #ffffff;
    margin: 0;
    padding: 0;
}
.hud-banner {
    position: absolute;
    top: 20px;
    left: 20px;
    width: 320px;
    height: 48px;
    background-color: #1a2538;
}
.hud-bar {
    position: absolute;
    bottom: 24px;
    left: 20px;
    width: 260px;
    height: 24px;
    background-color: #2b7a3d;
}
</style>
</head>
<body>
<div class="hud-banner"></div>
<div class="hud-bar"></div>
</body>
</rml>
)";
        auto hudRes = uiSystem.loadDocumentFromMemory(kMainHudRml, "main_hud");
        if (hudRes.hasValue()) {
            uiSystem.showDocument(hudRes.value());
        }

        // 6. Two-State Conductor
        auto modeA = std::make_unique<StateAMode>();
        auto modeB = std::make_unique<StateBMode>();
        framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
        auto initRes = conductor.initialize();
        if (!initRes.hasValue()) {
            ENG_LOG_CRITICAL("Conductor", "Failed to initialize Two-State Conductor");
            return 1;
        }

#if defined(ANTERAY_BUILD_EDITOR)
        framework::RuntimeSessionConfig sessionConfig{};
        sessionConfig.modeFactory = []() {
            return std::make_pair(std::make_unique<StateAMode>(), std::make_unique<StateBMode>());
        };
        framework::RuntimeSession runtimeSession(sessionConfig);
        runtimeSession.setAudioSystem(&audioSystem);
        editor::EditorEngine editorEngine;
        if (editorEngine.initialize(*rhiDevice)) {
            editorEngine.bindJobSystem(&jobSystem);
            editorEngine.bindAudioSystem(&audioSystem);
            editorEngine.bindRuntimeSession(&runtimeSession);
            editorEngine.bindWorld(&world);
            editorEngine.bindConductor(&conductor);
            ENG_LOG_INFO("Editor",
                         "EditorEngine successfully initialized and bound to World & Conductor");

            if (!scenePath.empty()) {
                std::error_code ec;
                const std::filesystem::path sceneFs =
                    std::filesystem::weakly_canonical(scenePath, ec);
                const std::filesystem::path candidateRoot =
                    (ec ? std::filesystem::path(scenePath) : sceneFs).parent_path().parent_path();
                if (!candidateRoot.empty() &&
                    std::filesystem::is_directory(candidateRoot / "Assets", ec)) {
                    editorEngine.getAssetManager().setProjectRoot(candidateRoot);
                    framework::setCharacterAnimationProjectRoot(candidateRoot);
                }
                bool ok = editorEngine.getWorkspaceManager().loadSceneAsync(
                    world, scenePath.c_str(), &editorEngine.getSelectionModel(), nullptr,
                    &editorEngine.getSceneRenderer(), &editorEngine.getAssetManager(), &jobSystem);
                if (ok) {
                    ENG_LOG_INFO("Core",
                                 "Initiated asynchronous load of startup scene: " + scenePath);
                } else {
                    ENG_LOG_WARN("Core", "Failed to start asynchronous load of startup scene: " +
                                             scenePath);
                }
            }
        }
#endif

        ENG_LOG_INFO("Core", "=== Initialization Complete. Entering Main Loop ===");

        // 7. Authoritative Simulation Frame Loop
        bool running = true;
        const Duration fixedStep = Duration::fromMilliseconds(16);
        uint32_t lastWindowWidth = window ? window->getWidth() : 1280;
        uint32_t lastWindowHeight = window ? window->getHeight() : 720;

        Timestamp lastFrameTimestamp = Timestamp::now();
        Duration lastCpuDuration = Duration::fromMilliseconds(2);

        if (profileFrames > 0) {
            CpuProfiler::instance().configure(profileFrames);
#if !defined(ANTERAY_BUILD_EDITOR)
            CpuProfiler::instance().setRecording(true);
#endif
        }
#if defined(ANTERAY_BUILD_EDITOR)
        uint32_t warmupFramesRemaining = 120;
        bool scenarioConfigured = false;
        bool profilingStarted = false;
#endif

        while (running) {
            CpuProfiler::instance().beginFrame();
            const Timestamp currentFrameTimestamp = Timestamp::now();
            Duration frameDuration = currentFrameTimestamp - lastFrameTimestamp;
            lastFrameTimestamp = currentFrameTimestamp;

            {
                ENG_CPU_PROFILE_SCOPE(MainFrameLoop);

#if defined(ANTERAY_BUILD_EDITOR)
                if (profileFrames > 0 && editorEngine.isInitialized() &&
                    !editorEngine.getWorkspaceManager().isAsyncLoading()) {
                    if (!scenarioConfigured) {
                        scenarioConfigured = true;
                        auto& wm = editorEngine.getWorkspaceManager();
                        if (profileScenario == "hierarchy_collapsed") {
                            if (auto* p = wm.findPanel("hierarchy")) {
                                p->setOpen(false);
                            }
                        } else if (profileScenario == "inspector_hidden") {
                            if (auto* p = wm.findPanel("inspector")) {
                                p->setOpen(false);
                            }
                        } else if (profileScenario == "content_browser_hidden") {
                            if (auto* p = wm.findPanel("content_browser")) {
                                p->setOpen(false);
                            }
                        } else if (profileScenario == "play_mode") {
                            (void)editorEngine.getRuntimeSession().play();
                        }
                    }
                    if (warmupFramesRemaining > 0) {
                        warmupFramesRemaining--;
                    } else if (!profilingStarted) {
                        profilingStarted = true;
                        CpuProfiler::instance().setRecording(true);
                    }
                    if (profilingStarted) {
                        if (auto* cam = editorEngine.getViewportCamera()) {
                            const float dirSign = ((frameCount / 120) % 2 == 0) ? 1.0F : -1.0F;
                            if (profileScenario == "translate") {
                                cam->fly(Vec3(0.4F * dirSign, 0.0F, 0.8F * dirSign), 0.016F);
                            } else if (profileScenario == "rotate") {
                                cam->look(0.005F, 0.001F * dirSign);
                            } else if (profileScenario == "combined") {
                                cam->fly(Vec3(0.4F * dirSign, 0.0F, 0.8F * dirSign), 0.016F);
                                cam->look(0.005F, 0.001F * dirSign);
                            }
                        }
                    }
                }
#endif

                const Timestamp cpuStartTimestamp = Timestamp::now();
                std::optional<ScopedCpuTimer> cpuFrameScope;
                cpuFrameScope.emplace(CpuScope::CpuFrame);

                {
                    ENG_CPU_PROFILE_SCOPE(PollEvents);
                    platform->pollEvents();
                }
                const auto& input = platform->getCurrentInput();
                const auto& prevInput = platform->getPreviousInput();

                if (window && window->shouldClose()) {
                    running = false;
                    break;
                }

                uint32_t currentWidth = window ? window->getWidth() : 1280;
                uint32_t currentHeight = window ? window->getHeight() : 720;

                if (window && !window->isMinimized()) {
                    if (currentWidth != lastWindowWidth || currentHeight != lastWindowHeight) {
                        (void)rhiDevice->resize(currentWidth, currentHeight);
                        uiSystem.resize(currentWidth, currentHeight);
                        lastWindowWidth = currentWidth;
                        lastWindowHeight = currentHeight;
                    }
                }

                // Test mode switch every 30 frames in headless
                if (headless && frameCount > 0 && (frameCount % 30) == 0) {
                    if (conductor.getState() == framework::ConductorState::Active) {
                        (void)conductor.requestTransition();
                    } else if (conductor.getState() == framework::ConductorState::Prepared) {
                        (void)conductor.executeTransition();
                    }
                }

                // 1. Process Input for UI and Editor
                uiSystem.processInput(input, prevInput);
#if defined(ANTERAY_BUILD_EDITOR)
                if (editorEngine.isInitialized()) {
                    std::optional<Duration> gpuDur = std::nullopt;
                    const auto& gpuTimings = editorEngine.getGpuPassTimings();
                    if (gpuTimings.valid) {
                        gpuDur = Duration::fromMicroseconds(
                            static_cast<int64_t>(gpuTimings.totalSceneMs * 1000.0F));
                    }
                    editorEngine.recordFrameTelemetry(frameDuration, lastCpuDuration, gpuDur);
                    editorEngine.processInput(input);
                    editorEngine.beginFrame(frameDuration, currentWidth, currentHeight);
                    editorEngine.drawPanels();
                }
#endif

                // 3. Update Conductor, World, and UI clocks
                {
                    ENG_CPU_PROFILE_SCOPE(EcsSystemsAndQueries);
#if defined(ANTERAY_BUILD_EDITOR)
                    if (editorEngine.isInitialized()) {
                        const bool captureGameplayMouse = editorEngine.isGameplayInputActive();
                        if (window != nullptr &&
                            window->isRelativeMouseMode() != captureGameplayMouse) {
                            window->setRelativeMouseMode(captureGameplayMouse);
                        }
                        if (editorEngine.getRuntimeSession().isSimulating()) {
                            editorEngine.getRuntimeSession().setInputSnapshot(
                                captureGameplayMouse ? input : platform::InputSnapshot{});
                        }
                        editorEngine.getRuntimeSession().update(fixedStep);
                        if (!editorEngine.getRuntimeSession().isSimulating() &&
                            (conductor.getState() == framework::ConductorState::Preparing ||
                             conductor.getState() == framework::ConductorState::Transitioning)) {
                            conductor.update(fixedStep);
                        }
                    } else {
                        conductor.update(fixedStep);
                    }
#else
                    conductor.update(fixedStep);
                    if (audioSystem.isInitialized()) {
                        audioSystem.update();
                        runtimeAudioScriptBridge.update();
                    }
#endif
                    uiSystem.update(fixedStep);
                }

                // 3. Swapchain image acquisition (deferred until after CPU simulation & UI layout)
                Duration acquireDuration = Duration::zero();
                if (window) {
                    ENG_CPU_PROFILE_SCOPE(AcquireNextImage);
                    const Timestamp acqStart = Timestamp::now();
                    (void)rhiDevice->acquireNextImage();
                    acquireDuration = Timestamp::now() - acqStart;
                }

                // 4. Record Frame Rendering Commands
                {
                    ENG_CPU_PROFILE_SCOPE(RhiCommandRecordAndSubmit);
                    mainCmd->begin();

#if defined(ANTERAY_BUILD_EDITOR)
                    if (editorEngine.isInitialized()) {
                        editorEngine.renderScene(*mainCmd);
                    }
#endif

                    rhi::RenderPassBeginInfo passInfo{
                        .clearColor = {0.08F, 0.12F, 0.20F,
                                       1.0F}, // Deep Hikari Blue background baseline
                        .clearTarget = true,
                    };
                    mainCmd->beginRenderPass(passInfo);

                    // Visible diagnostic mode indicator rectangle at top right
                    // Blue in State A, Amber in State B, Magenta during transition
                    float modeColor[4] = {0.2F, 0.5F, 0.9F, 1.0F};
                    if (conductor.getState() == framework::ConductorState::Transitioning) {
                        modeColor[0] = 0.8F;
                        modeColor[1] = 0.2F;
                        modeColor[2] = 0.8F;
                    } else if (conductor.getActiveSlot() == framework::ActiveSlot::SlotB) {
                        modeColor[0] = 0.9F;
                        modeColor[1] = 0.6F;
                        modeColor[2] = 0.1F;
                    }
                    mainCmd->clearRect(1000, 20, 240, 48, modeColor[0], modeColor[1], modeColor[2],
                                       1.0F);

                    // Render runtime UI
                    uiSystem.render(*mainCmd);

#if defined(ANTERAY_BUILD_EDITOR)
                    if (editorEngine.isInitialized()) {
                        editorEngine.endFrame(*mainCmd);
                    }
#endif

                    mainCmd->endRenderPass();
                    mainCmd->end();
                }

                // Measure CPU frame recording duration (excluding swapchain acquire/fence wait,
                // queue submit, and present)
                cpuFrameScope.reset();
                const Timestamp cpuEndTimestamp = Timestamp::now();
                const Duration totalRecorded = cpuEndTimestamp - cpuStartTimestamp;
                lastCpuDuration = totalRecorded > acquireDuration
                                      ? (totalRecorded - acquireDuration)
                                      : Duration::zero();

                // 5. Submit recorded commands to GPU queue
                {
                    ENG_CPU_PROFILE_SCOPE(RhiCommandRecordAndSubmit);
                    (void)rhiDevice->submit(mainCmd.get());
                }

                // 6. Present rendered swapchain image to display
                {
                    ENG_CPU_PROFILE_SCOPE(PresentAndFramePacing);
                    if (window) {
                        (void)rhiDevice->present();
                    }

#if defined(ANTERAY_BUILD_EDITOR)
                    if (editorEngine.isInitialized()) {
                        uint32_t fpsCap =
                            editorEngine.getGraphicsSettings().performance.frameRateLimit;
                        if (fpsCap > 0) {
                            Duration targetFrameDuration =
                                Duration::fromSeconds(1.0 / static_cast<double>(fpsCap));
                            Duration elapsed = Timestamp::now() - currentFrameTimestamp;
                            if (elapsed < targetFrameDuration) {
                                std::this_thread::sleep_for(std::chrono::microseconds(
                                    (targetFrameDuration - elapsed).asMicroseconds()));
                            }
                        }
                    }
#endif
                }

                frameCount++;

                // Periodic telemetry logging (on frame 1 and every 300 frames)
                if (frameCount == 1 || (frameCount % 300) == 0) {
                    const auto& uiStats = uiSystem.renderStats();
                    uint32_t editorDraws = 0;
                    uint32_t editorVerts = 0;
                    uint32_t editorIdxs = 0;
                    uint64_t editorPasses = 0;
#if defined(ANTERAY_BUILD_EDITOR)
                    if (editorEngine.isInitialized()) {
                        editorDraws = editorEngine.lastDrawCallCount();
                        editorVerts = editorEngine.lastVertexCount();
                        editorIdxs = editorEngine.lastIndexCount();
                        editorPasses = editorEngine.executedEditorPasses();
                        const auto& tel = editorEngine.getTelemetryTracker();
                        const auto& qStats = rhiDevice->getQueueTimingStats();
                        const auto& gTim = editorEngine.getGpuPassTimings();
                        const auto& cTim = editorEngine.getSceneRenderer().getCpuPassTimings();
                        ENG_LOG_FORMAT(
                            LogLevel::Info, "Render",
                            "Frame %u Telemetry: FPS: %.1f (Avg: %.1f), Frame: %.2f ms, CPU: %.2f "
                            "ms, "
                            "GPU: %.2f ms [Shad=%.2f Dep=%.2f PBR=%.2f GI=%.2f Blm=%.2f TM=%.2f] "
                            "SceneCPU: %.2f ms [Shad=%.2f Dep=%.2f PBR=%.2f] (Acq: %.2f ms, Fence: "
                            "%.2f ms) | "
                            "UI Draws: %u (Tris: %u), Editor Draws: %u (Verts: %u, Idxs: %u, "
                            "Passes: "
                            "%llu)",
                            frameCount, static_cast<double>(tel.instantaneousFps()),
                            static_cast<double>(tel.averageFps()),
                            static_cast<double>(tel.frameTimeMs()),
                            static_cast<double>(tel.cpuTimeMs()),
                            static_cast<double>(gTim.totalSceneMs),
                            static_cast<double>(gTim.shadowPassMs),
                            static_cast<double>(gTim.depthPrepassMs),
                            static_cast<double>(gTim.mainPbrPassMs),
                            static_cast<double>(gTim.gtaoPassMs + gTim.ssgiPassMs + gTim.ssrPassMs),
                            static_cast<double>(gTim.bloomDownsampleMs + gTim.bloomUpsampleMs),
                            static_cast<double>(gTim.toneMappingMs),
                            static_cast<double>(cTim.totalRenderSceneMs),
                            static_cast<double>(cTim.shadowRecordMs),
                            static_cast<double>(cTim.depthPrepassRecordMs),
                            static_cast<double>(cTim.mainPbrRecordMs),
                            static_cast<double>(qStats.acquireTimeMs),
                            static_cast<double>(qStats.fenceWaitTimeMs), uiStats.drawCalls,
                            uiStats.triangleCount, editorDraws, editorVerts, editorIdxs,
                            static_cast<unsigned long long>(editorPasses));
                    } else
#endif
                    {
                        const double fpsVal = frameDuration.asNanoseconds() > 0
                                                  ? (1.0 / frameDuration.toSeconds())
                                                  : 60.0;
                        ENG_LOG_FORMAT(
                            LogLevel::Info, "Render",
                            "Frame %u Telemetry: FPS: %.1f, Frame: %.2f ms, CPU: %.2f ms | "
                            "UI Draws: %u (Tris: %u), Editor Draws: %u (Verts: "
                            "%u, Idxs: %u, Passes: %llu)",
                            frameCount, fpsVal, frameDuration.toSeconds() * 1000.0,
                            lastCpuDuration.toSeconds() * 1000.0, uiStats.drawCalls,
                            uiStats.triangleCount, editorDraws, editorVerts, editorIdxs,
                            static_cast<unsigned long long>(editorPasses));
                    }
                }
            }
            CpuProfiler::instance().endFrame();

            if (profileFrames > 0 && CpuProfiler::instance().recordedFrames() >= profileFrames) {
                CpuProfiler::instance().printReport(profileScenario);
                running = false;
            }
            if (targetFrames > 0 && frameCount >= targetFrames) {
                running = false;
            }
        }

        ENG_LOG_FORMAT(
            LogLevel::Info, "Core",
            "=== Simulation loop ended after %u frames. Tearing down... ===", frameCount);

        // 8. Graceful Reverse Shutdown
#if defined(ANTERAY_BUILD_EDITOR)
        editorEngine.shutdown();
#else
        runtimeAudioScriptBridge.reset();
#endif
        conductor.shutdown();
        uiSystem.shutdown();
        scriptEngine.unbindWorld();
        scriptEngine.shutdown();
        audioSystem.shutdown();
    } // Subsystems (editorEngine, conductor, uiSystem, world, scriptEngine, physicsWorld) destroyed
      // here

    // 9. Graceful Device & Platform Teardown
    // Command lists must be destroyed before the device that allocated them
    mainCmd.reset();

    // RHI device must be destroyed before the window and surface it renders to
    rhiDevice.reset();

    // Window must be destroyed before platform/SDL shutdown
    window.reset();

    platform->shutdown();

    Logger::defaultLogger().flush(stdout);
    std::cout << "ANTERAY simulation completed cleanly (" << frameCount << " frames).\n";
    return 0;
}
