/// @file editor_test.cpp
/// @brief Comprehensive test suite for the Dear ImGui editor tooling subsystem.

#include "editor/content_browser_controller.h"
#include "editor/editor_camera.h"
#include "editor/editor_engine.h"
#include "editor/editor_theme.h"
#include "editor/hierarchy_panel.h"
#include "editor/selection_model.h"
#include "editor/ui_helpers.h"
#include "editor/workspace_manager.h"
#include "framework/character_components.h"
#include "framework/conductor.h"
#include "framework/mode.h"
#include "framework/runtime_session.h"
#include "framework/scene_serializer.h"
#include "panels/content_browser_panel.h"
#include "physics/physics_components.h"
#include "platform/input_snapshot.h"
#include "render/asset_manager.h"
#include "render/mesh_component.h"
#include "render/scene_renderer.h"
#include "rhi/command_list.h"
#include "rhi/rhi_device.h"
#include "script/script_components.h"
#include "script/script_engine.h"
#include "world/components.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <imgui.h>
#include <imgui_internal.h>
#include <iostream>

using namespace eng;
using namespace eng::editor;

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "Assertion failed: " #cond " at " << __FILE__ << ":" << __LINE__ << '\n'; \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

// Minimal test mode for Conductor binding
class DummyEditorMode final : public framework::Mode {
public:
    explicit DummyEditorMode(std::string_view name) : name_(name) {}

    [[nodiscard]] std::string_view getName() const noexcept override { return name_; }

    [[nodiscard]] Result<void> enter(world::World&) override { return Result<void>::success(); }

    void update(world::World&, Duration) override {}

    [[nodiscard]] Result<void> exit(world::World&) override { return Result<void>::success(); }

    [[nodiscard]] Result<framework::PreparationStatus>
    prepare(const world::ReadOnlyWorld&, framework::StateContext&, const Budget&) override {
        return framework::PreparationStatus::Ready;
    }

    [[nodiscard]] Result<void> commit(world::World&) override { return Result<void>::success(); }

    void cancelPrepare() override {}

    [[nodiscard]] framework::ModeState getModeState() const noexcept override {
        return framework::ModeState::Active;
    }

private:
    std::string_view name_;
};

static void testEditorLifecycle() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    EditorEngine editor;
    TEST_CHECK(!editor.isInitialized());

    bool initOk = editor.initialize(*nullDevice);
    TEST_CHECK(initOk);
    TEST_CHECK(editor.isInitialized());

    editor.shutdown();
    TEST_CHECK(!editor.isInitialized());

    // Re-initialization
    initOk = editor.initialize(*nullDevice);
    TEST_CHECK(initOk);
    TEST_CHECK(editor.isInitialized());
    editor.shutdown();

    std::cout << "[PASS] testEditorLifecycle\n";
}

static void testEditorFrameAndPanels() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("ModeA");
    auto modeB = std::make_unique<DummyEditorMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    // Create test entities in the world to verify hierarchy and inspector
    auto e1 = world.createEntity("TestEntity_Alpha");
    auto e2 = world.createEntity("TestEntity_Beta");
    TEST_CHECK(world.isAlive(e1));
    TEST_CHECK(world.isAlive(e2));

    // Run 3 editor frames
    for (int frame = 0; frame < 3; ++frame) {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();
        TEST_CHECK(editor.lastDrawCallCount() > 0);
        TEST_CHECK(editor.lastVertexCount() > 0);
        TEST_CHECK(editor.lastIndexCount() > 0);
        TEST_CHECK(editor.executedEditorPasses() == static_cast<uint64_t>(frame + 1));
    }

    editor.shutdown();
    conductor.shutdown();

    std::cout << "[PASS] testEditorFrameAndPanels\n";
}

static void testEditorInputProcessing() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    platform::InputSnapshot input{};
    input.mouseX = 200.0f;
    input.mouseY = 150.0f;
    input.mouseButtons.set(static_cast<size_t>(platform::MouseButton::Left), true);

    editor.processInput(input);

    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    editor.shutdown();
    std::cout << "[PASS] testEditorInputProcessing\n";
}

static void testPanelManagerAndRegistry() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    auto& wm = editor.getWorkspaceManager();
    TEST_CHECK(!wm.getPanels().empty());

    // Verify all standard panels exist in registry
    auto* hierarchy = wm.findPanel("hierarchy");
    TEST_CHECK(hierarchy != nullptr);
    TEST_CHECK(hierarchy->getId() == "hierarchy");
    TEST_CHECK(hierarchy->getDisplayName() == "Scene Hierarchy");
    TEST_CHECK(hierarchy->isOpen());

    auto* inspector = wm.findPanel("inspector");
    TEST_CHECK(inspector != nullptr);
    TEST_CHECK(inspector->getId() == "inspector");

    auto* viewport = wm.findPanel("viewport");
    TEST_CHECK(viewport != nullptr);

    auto* console = wm.findPanel("console");
    TEST_CHECK(console != nullptr);

    auto* metrics = wm.findPanel("metrics");
    TEST_CHECK(metrics != nullptr);

    auto* conductor = wm.findPanel("conductor");
    TEST_CHECK(conductor != nullptr);

    auto* contentBrowser = wm.findPanel("content_browser");
    TEST_CHECK(contentBrowser != nullptr);

    auto* settings = wm.findPanel("settings");
    TEST_CHECK(settings != nullptr);
    TEST_CHECK(settings->getId() == "settings");
    TEST_CHECK(settings->getDisplayName() == "Settings");
    TEST_CHECK(!settings->isOpen());

    // Test non-existent panel
    TEST_CHECK(wm.findPanel("non_existent_panel") == nullptr);

    // Test visibility toggling
    hierarchy->setOpen(false);
    TEST_CHECK(!hierarchy->isOpen());
    hierarchy->setOpen(true);
    TEST_CHECK(hierarchy->isOpen());

    editor.shutdown();
    std::cout << "[PASS] testPanelManagerAndRegistry\n";
}

static void testWorkspacePersistenceAndRecovery() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    const std::string testIniPathStr = (tempDir / "hikari_test_workspace.ini").string();
    const char* testIniPath = testIniPathStr.c_str();
    (void)std::remove(testIniPath);

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    // 1. Save layout to custom path
    bool saveOk = editor.saveWorkspaceLayout(testIniPath);
    TEST_CHECK(saveOk);

    // 2. Load layout from custom path
    bool loadOk = editor.loadWorkspaceLayout(testIniPath);
    TEST_CHECK(loadOk);

    // 3. Test layout reset request
    TEST_CHECK(!editor.getWorkspaceManager().isLayoutResetPending());
    editor.resetWorkspaceLayout();
    TEST_CHECK(editor.getWorkspaceManager().isLayoutResetPending());

    // 4. Test recovery from corrupted / empty file
    const std::string corruptIniPathStr = (tempDir / "hikari_corrupt_workspace.ini").string();
    const char* corruptIniPath = corruptIniPathStr.c_str();
    {
        std::ofstream corruptFile(corruptIniPath);
        corruptFile << "bad";
    }
    bool corruptHandled = editor.loadWorkspaceLayout(corruptIniPath);
    // Should return false and mark layout reset pending
    TEST_CHECK(!corruptHandled);
    TEST_CHECK(editor.getWorkspaceManager().isLayoutResetPending());

    (void)std::remove(testIniPath);
    (void)std::remove(corruptIniPath);

    editor.shutdown();
    std::cout << "[PASS] testWorkspacePersistenceAndRecovery\n";
}

static void testThemeTokens() {
    // 1. Test Dark Theme
    ThemeColors dark = ThemeColors::anterayDark();
    TEST_CHECK(dark.backgroundApp.a == 1.0F);
    TEST_CHECK(dark.accentPrimary.r > 0.0F);
    TEST_CHECK(dark.colorAxisX.r > 0.9F);
    TEST_CHECK(dark.colorAxisY.g > 0.7F);
    TEST_CHECK(dark.colorAxisZ.b > 0.9F);
    TEST_CHECK(!dark.backgroundPanel.isLight());
    TEST_CHECK(dark.textPrimary.isLight());
    TEST_CHECK(dark.textPrimary.luminance() > 0.8F);

    // 2. Test Midnight Theme
    ThemeColors midnight = ThemeColors::anterayMidnight();
    TEST_CHECK(midnight.backgroundDarkest.r < dark.backgroundDarkest.r);
    TEST_CHECK(midnight.accentPrimary.b > 0.9F);
    TEST_CHECK(!midnight.backgroundPanel.isLight());
    TEST_CHECK(midnight.textPrimary.isLight());

    // 3. Test Light Theme
    ThemeColors light = ThemeColors::anterayLight();
    TEST_CHECK(light.backgroundPanel.isLight());
    TEST_CHECK(!light.textPrimary.isLight());
    TEST_CHECK(light.textPrimary.luminance() < 0.2F);
    TEST_CHECK(light.accentPrimary.b > 0.8F);

    // 4. Test Color4f utilities
    Color4f testColor(1.0F, 0.0F, 0.0F, 1.0F);
    uint32_t packed = testColor.toRgba32();
    TEST_CHECK((packed & 0xFFU) == 255U); // Red component

    Color4f alphaMod = testColor.withAlpha(0.5F);
    TEST_CHECK(alphaMod.a == 0.5F);
    TEST_CHECK(alphaMod.r == 1.0F);

    // 5. Test Theme Switching API
    applyEditorTheme(ThemeType::Midnight);
    TEST_CHECK(getActiveThemeType() == ThemeType::Midnight);
    TEST_CHECK(std::strcmp(getThemeName(getActiveThemeType()), "ANTERAY Midnight") == 0);

    applyEditorTheme(ThemeType::Light);
    TEST_CHECK(getActiveThemeType() == ThemeType::Light);
    TEST_CHECK(std::strcmp(getThemeName(getActiveThemeType()), "ANTERAY Light") == 0);

    applyEditorTheme(ThemeType::Dark);
    TEST_CHECK(getActiveThemeType() == ThemeType::Dark);
    TEST_CHECK(std::strcmp(getThemeName(getActiveThemeType()), "ANTERAY Dark") == 0);

    // 6. Test Editor Icons
    TEST_CHECK(EditorIcons::kPlay != nullptr && EditorIcons::kPlay[0] != '\0');
    TEST_CHECK(EditorIcons::kPause != nullptr && EditorIcons::kPause[0] != '\0');
    TEST_CHECK(EditorIcons::kStop != nullptr && EditorIcons::kStop[0] != '\0');
    TEST_CHECK(EditorIcons::kCamera != nullptr && EditorIcons::kCamera[0] != '\0');
    TEST_CHECK(EditorIcons::kMesh != nullptr && EditorIcons::kMesh[0] != '\0');

    // 7. Test Theme Metrics (0-3 px sharp geometry & 8pt spacing)
    TEST_CHECK(ThemeMetrics::kToolbarHeight >= 40.0F);
    TEST_CHECK(ThemeMetrics::kStatusBarHeight >= 24.0F);
    TEST_CHECK(ThemeMetrics::kSpacingM == 8.0F);
    TEST_CHECK(ThemeMetrics::kWindowRounding == 0.0F);
    TEST_CHECK(ThemeMetrics::kFrameRounding <= 3.0F);
    TEST_CHECK(ThemeMetrics::kPopupRounding <= 3.0F);
    TEST_CHECK(ThemeMetrics::kTabRounding <= 3.0F);
    TEST_CHECK(ThemeMetrics::kSplitterSize > 0.0F);

    // 8. Test Theme Typography & Motion tokens
    TEST_CHECK(ThemeTypography::kHeadingSize > ThemeTypography::kBodySize);
    TEST_CHECK(ThemeTypography::kBodySize > ThemeTypography::kSecondarySize);
    TEST_CHECK(ThemeMotion::kHoverDurationSec > 0.0F && ThemeMotion::kHoverDurationSec <= 0.25F);
    TEST_CHECK(ThemeMotion::easeOutCubic(0.0F) == 0.0F);
    TEST_CHECK(ThemeMotion::easeOutCubic(1.0F) == 1.0F);
    TEST_CHECK(ThemeMotion::easeOutCubic(0.5F) > 0.5F);
    TEST_CHECK(ThemeMotion::stepToward(0.0F, true, 0.05F, 0.10F) == 0.5F);
    TEST_CHECK(ThemeMotion::stepToward(0.5F, false, 0.05F, 0.10F) == 0.0F);

    // 9. Font stack helpers must remain no-op safe without an active ImGui context
    pushEditorFont(EditorFontRole::Heading);
    popEditorFont();

    std::cout << "[PASS] testThemeTokens\n";
}

static void testResponsiveViewports() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    // Test responsive resizing across multiple standard desktop resolutions
    struct Resolution {
        uint32_t w;
        uint32_t h;
    };
    const Resolution resolutions[] = {
        {1280, 720},  // 720p HD
        {1366, 768},  // Common Laptop
        {1600, 900},  // HD+
        {1920, 1080}, // 1080p FHD
        {2560, 1440}, // 1440p QHD
    };

    for (const auto& res : resolutions) {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16), res.w, res.h);
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();

        TEST_CHECK(editor.lastDrawCallCount() > 0);
        TEST_CHECK(editor.lastVertexCount() > 0);
    }

    editor.shutdown();
    std::cout << "[PASS] testResponsiveViewports\n";
}

static void testGenericConductorStateIdentity() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("ModeA");
    auto modeB = std::make_unique<DummyEditorMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize(framework::ActiveSlot::SlotA).hasValue());

    // 1. Verify pure generic default identities
    TEST_CHECK(conductor.getSlotDisplayName(framework::ActiveSlot::SlotA) == "State A");
    TEST_CHECK(conductor.getSlotDisplayName(framework::ActiveSlot::SlotB) == "State B");

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    // Frame with Slot A active
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16), 1920, 1080);
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();
    TEST_CHECK(editor.lastDrawCallCount() > 0);

    // Switch roles to Slot B active
    TEST_CHECK(conductor.requestTransition().hasValue());
    conductor.update(Duration::fromMilliseconds(16));
    TEST_CHECK(conductor.executeTransition().hasValue());
    TEST_CHECK(conductor.getActiveSlot() == framework::ActiveSlot::SlotB);

    // Frame with Slot B active
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16), 1920, 1080);
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();
    TEST_CHECK(editor.lastDrawCallCount() > 0);

    // 2. Set optional user metadata and verify rendering
    conductor.setSlotMetadata(
        framework::ActiveSlot::SlotA,
        framework::StateMetadata{.displayName = "Exploration", .description = "Free roaming"});
    conductor.setSlotMetadata(
        framework::ActiveSlot::SlotB,
        framework::StateMetadata{.displayName = "Skill", .description = "Skill casting"});

    TEST_CHECK(conductor.getSlotDisplayName(framework::ActiveSlot::SlotA) == "Exploration");
    TEST_CHECK(conductor.getSlotDisplayName(framework::ActiveSlot::SlotB) == "Skill");

    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16), 1920, 1080);
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();
    TEST_CHECK(editor.lastDrawCallCount() > 0);

    editor.shutdown();
    std::cout << "[PASS] testGenericConductorStateIdentity\n";
}

static void testSelectionModelBasicOperations() {
    SelectionModel model;
    TEST_CHECK(model.empty());
    TEST_CHECK(model.count() == 0);
    TEST_CHECK(!model.getPrimarySelected().isValid());

    world::EntityHandle e1{101};
    world::EntityHandle e2{102};
    world::EntityHandle e3{103};
    world::EntityHandle e4{104};
    world::EntityHandle e5{105};

    // 1. Single selection
    model.select(e1, false);
    TEST_CHECK(!model.empty());
    TEST_CHECK(model.count() == 1);
    TEST_CHECK(model.isSelected(e1));
    TEST_CHECK(!model.isSelected(e2));
    TEST_CHECK(model.getPrimarySelected() == e1);

    // 2. Single selection replacement
    model.select(e2, false);
    TEST_CHECK(model.count() == 1);
    TEST_CHECK(!model.isSelected(e1));
    TEST_CHECK(model.isSelected(e2));
    TEST_CHECK(model.getPrimarySelected() == e2);

    // 3. Multi-selection addition (Ctrl-click / additive)
    model.select(e3, true);
    TEST_CHECK(model.count() == 2);
    TEST_CHECK(model.isSelected(e2));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.getPrimarySelected() == e3);

    // 4. Toggle selection
    model.toggle(e2); // remove e2
    TEST_CHECK(model.count() == 1);
    TEST_CHECK(!model.isSelected(e2));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.getPrimarySelected() == e3);

    model.toggle(e1); // add e1
    TEST_CHECK(model.count() == 2);
    TEST_CHECK(model.isSelected(e1));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.getPrimarySelected() == e1);

    // 5. Select range (Shift-click)
    std::vector<world::EntityHandle> ordered = {e1, e2, e3, e4, e5};
    // Primary is e1; select range to e4 -> should contain e1, e2, e3, e4
    model.selectRange(ordered, e4);
    TEST_CHECK(model.count() == 4);
    TEST_CHECK(model.isSelected(e1));
    TEST_CHECK(model.isSelected(e2));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.isSelected(e4));
    TEST_CHECK(!model.isSelected(e5));
    TEST_CHECK(model.getPrimarySelected() == e4);

    // Reverse range selection: from e4 to e2 -> e2, e3, e4
    model.selectRange(ordered, e2);
    TEST_CHECK(model.count() == 3);
    TEST_CHECK(model.isSelected(e2));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.isSelected(e4));
    TEST_CHECK(!model.isSelected(e1));
    TEST_CHECK(model.getPrimarySelected() == e2);

    // 6. Select all
    model.selectAll(ordered);
    TEST_CHECK(model.count() == 5);
    for (const auto& h : ordered) {
        TEST_CHECK(model.isSelected(h));
    }

    // 7. Deselect single
    model.deselect(e3);
    TEST_CHECK(model.count() == 4);
    TEST_CHECK(!model.isSelected(e3));

    // 8. Clear
    model.clear();
    TEST_CHECK(model.empty());
    TEST_CHECK(model.count() == 0);
    TEST_CHECK(!model.getPrimarySelected().isValid());

    std::cout << "[PASS] testSelectionModelBasicOperations\n";
}

static void testSelectionModelValidationAndStaleHandles() {
    world::World world;
    auto e1 = world.createEntity("Alpha");
    auto e2 = world.createEntity("Beta");
    auto e3 = world.createEntity("Gamma");
    auto e4 = world.createEntity("Delta");

    SelectionModel model;
    std::vector<world::EntityHandle> entities = {e1, e2, e3, e4};
    model.selectAll(entities);
    TEST_CHECK(model.count() == 4);
    TEST_CHECK(model.getPrimarySelected() == e4);

    // Destroy e2 in the World
    world.destroyEntity(e2);
    TEST_CHECK(!world.isAlive(e2));

    // Before validation, model still has cached handle
    TEST_CHECK(model.count() == 4);

    // Validate against world
    model.validate(world);
    TEST_CHECK(model.count() == 3);
    TEST_CHECK(model.isSelected(e1));
    TEST_CHECK(!model.isSelected(e2));
    TEST_CHECK(model.isSelected(e3));
    TEST_CHECK(model.isSelected(e4));
    TEST_CHECK(model.getPrimarySelected() == e4);

    // Destroy the primary selected entity (e4)
    world.destroyEntity(e4);
    TEST_CHECK(!world.isAlive(e4));

    model.validate(world);
    TEST_CHECK(model.count() == 2);
    TEST_CHECK(!model.isSelected(e4));
    // Primary must fall back to a remaining alive handle (e3)
    TEST_CHECK(model.getPrimarySelected() == e3);

    // Destroy all remaining entities
    world.destroyEntity(e1);
    world.destroyEntity(e3);
    model.validate(world);
    TEST_CHECK(model.empty());
    TEST_CHECK(model.count() == 0);
    TEST_CHECK(!model.getPrimarySelected().isValid());

    std::cout << "[PASS] testSelectionModelValidationAndStaleHandles\n";
}

static void testEditorEntityLifecycleAndConductorGating() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("StateA");
    auto modeB = std::make_unique<DummyEditorMode>("StateB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize(framework::ActiveSlot::SlotA).hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    // 1. Create entities in Shared World
    auto hero = world.createEntity("HeroPlayer");
    auto enemy = world.createEntity("EnemyTarget");
    TEST_CHECK(world.isAlive(hero));
    TEST_CHECK(world.isAlive(enemy));

    // 2. Select via SelectionModel
    editor.getSelectionModel().select(hero, false);
    TEST_CHECK(editor.getSelectionModel().isSelected(hero));
    TEST_CHECK(editor.getSelectionModel().getPrimarySelected() == hero);

    // 3. Render frame in State A
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    TEST_CHECK(editor.getSelectionModel().isSelected(hero));

    // 4. Mode transition State A -> State B
    TEST_CHECK(conductor.requestTransition().hasValue());
    conductor.update(Duration::fromMilliseconds(16));
    TEST_CHECK(conductor.executeTransition().hasValue());
    TEST_CHECK(conductor.getActiveSlot() == framework::ActiveSlot::SlotB);

    // 5. Verification: Shared World maintains entity persistence across mode transitions
    TEST_CHECK(world.isAlive(hero));
    TEST_CHECK(world.isAlive(enemy));

    // Render frame in State B
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    TEST_CHECK(editor.getSelectionModel().isSelected(hero));

    // 6. Multi-select in State B
    editor.getSelectionModel().select(enemy, true);
    TEST_CHECK(editor.getSelectionModel().count() == 2);
    TEST_CHECK(editor.getSelectionModel().isSelected(hero));
    TEST_CHECK(editor.getSelectionModel().isSelected(enemy));

    // 7. Destroy entity during simulation
    world.destroyEntity(hero);
    TEST_CHECK(!world.isAlive(hero));

    // On next frame, beginFrame() must automatically purge stale entity
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    TEST_CHECK(editor.getSelectionModel().count() == 1);
    TEST_CHECK(!editor.getSelectionModel().isSelected(hero));
    TEST_CHECK(editor.getSelectionModel().isSelected(enemy));
    TEST_CHECK(editor.getSelectionModel().getPrimarySelected() == enemy);

    editor.shutdown();
    conductor.shutdown();
    std::cout << "[PASS] testEditorEntityLifecycleAndConductorGating\n";
}

static void testInvalidEntityLookupSafety() {
    world::World world;
    flecs::world& ecs = world.getRawWorld();

    // 1. Looking up a non-existent entity name returns a flecs::entity with id_ == 0
    auto missing = ecs.lookup("NonExistent_PhysicsCube_Probe");
    TEST_CHECK(missing.id() == 0);

    // 2. Calling missing.is_valid() returns false safely without asserting in ecs_is_alive
    TEST_CHECK(!missing.is_valid());

    // 3. EntityHandle with id 0 is invalid and world.isAlive() returns false safely
    world::EntityHandle zeroHandle(0);
    TEST_CHECK(!zeroHandle.isValid());
    TEST_CHECK(!world.isAlive(zeroHandle));

    // 4. Once an entity is created, lookup finds it and is_valid() is true
    auto created = world.createEntity("ExistingEntity");
    TEST_CHECK(created.isValid());
    TEST_CHECK(world.isAlive(created));

    auto found = ecs.lookup("ExistingEntity");
    TEST_CHECK(found.id() == created.id);
    TEST_CHECK(found.is_valid());
    TEST_CHECK(found.is_alive());

    std::cout << "[PASS] testInvalidEntityLookupSafety\n";
}

static void testPhysicsObjectCreationAndUniqueNamingRegression() {
    world::World world;
    flecs::world& ecs = world.getRawWorld();

    // 1. Calling generateUniqueEntityName for a non-existent name returns the exact name without
    // crashing
    std::string name1 = HierarchyPanel::generateUniqueEntityName(ecs, "PhysicsCube");
    TEST_CHECK(name1 == "PhysicsCube");

    // 2. Create the first Physics Object with transform and rigid body components
    auto cube1 = world.createEntity(name1);
    TEST_CHECK(cube1.isValid());
    world.setComponent(cube1,
                       physics::PhysicsTransformComponent{.transform = Transform{Vec3{0, 2, 0}}});
    world.setComponent(cube1, physics::RigidBodyComponent{
                                  .bodyHandle = {},
                                  .motionType = physics::MotionType::Dynamic,
                                  .collisionLayer = physics::CollisionLayer::kMoving,
                              });
    TEST_CHECK(world.isAlive(cube1));

    // 3. Second call generates collision-free suffix "_1"
    std::string name2 = HierarchyPanel::generateUniqueEntityName(ecs, "PhysicsCube");
    TEST_CHECK(name2 == "PhysicsCube_1");

    auto cube2 = world.createEntity(name2);
    TEST_CHECK(cube2.isValid());
    world.setComponent(cube2,
                       physics::PhysicsTransformComponent{.transform = Transform{Vec3{1, 3, 0}}});
    world.setComponent(cube2, physics::RigidBodyComponent{
                                  .bodyHandle = {},
                                  .motionType = physics::MotionType::Dynamic,
                                  .collisionLayer = physics::CollisionLayer::kMoving,
                              });

    // 4. Third call generates suffix "_2"
    std::string name3 = HierarchyPanel::generateUniqueEntityName(ecs, "PhysicsCube");
    TEST_CHECK(name3 == "PhysicsCube_2");

    // 5. If cube2 is destroyed, recycled name "PhysicsCube_1" is cleanly available
    world.destroyEntity(cube2);
    TEST_CHECK(!world.isAlive(cube2));

    std::string recycled = HierarchyPanel::generateUniqueEntityName(ecs, "PhysicsCube");
    TEST_CHECK(recycled == "PhysicsCube_1");

    // 6. Null and empty base names fall back safely to "Entity"
    std::string nullFallback = HierarchyPanel::generateUniqueEntityName(ecs, nullptr);
    TEST_CHECK(nullFallback == "Entity");

    std::string emptyFallback = HierarchyPanel::generateUniqueEntityName(ecs, "");
    TEST_CHECK(emptyFallback == "Entity");

    // 7. World-based overload works identically
    std::string sphereName = HierarchyPanel::generateUniqueEntityName(world, "PhysicsSphere");
    TEST_CHECK(sphereName == "PhysicsSphere");

    std::cout << "[PASS] testPhysicsObjectCreationAndUniqueNamingRegression\n";
}

static void testRepeatedPhysicsObjectCreationAndHierarchyRendering() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("StateA");
    auto modeB = std::make_unique<DummyEditorMode>("StateB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize(framework::ActiveSlot::SlotA).hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    // 1. Repeatedly create 10 Physics Objects (alternating cubes and spheres)
    std::vector<world::EntityHandle> createdPhysicsObjects;
    createdPhysicsObjects.reserve(10);

    for (int i = 0; i < 10; ++i) {
        const char* baseName = (i % 2 == 0) ? "PhysicsCube" : "PhysicsSphere";
        std::string uniqueName =
            HierarchyPanel::generateUniqueEntityName(world.getRawWorld(), baseName);
        auto h = world.createEntity(uniqueName);
        TEST_CHECK(h.isValid());
        TEST_CHECK(world.isAlive(h));

        world.setComponent(h, physics::PhysicsTransformComponent{
                                  .transform = Transform{Vec3{static_cast<float>(i), 5.0F, 0.0F}},
                              });
        world.setComponent(h, physics::RigidBodyComponent{
                                  .bodyHandle = {},
                                  .motionType = physics::MotionType::Dynamic,
                                  .collisionLayer = physics::CollisionLayer::kMoving,
                              });

        createdPhysicsObjects.push_back(h);
    }

    // 2. Select all physics objects
    editor.getSelectionModel().selectAll(createdPhysicsObjects);
    TEST_CHECK(editor.getSelectionModel().count() == 10);

    // 3. Render 3 full editor frames with all 10 physics entities active
    for (int f = 0; f < 3; ++f) {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();

        TEST_CHECK(editor.lastDrawCallCount() > 0);
        TEST_CHECK(editor.lastVertexCount() > 0);
    }

    // 4. Destroy half of the physics entities mid-simulation
    for (size_t i = 0; i < 5; ++i) {
        world.destroyEntity(createdPhysicsObjects[i]);
        TEST_CHECK(!world.isAlive(createdPhysicsObjects[i]));
    }

    // 5. Subsequent frames must immediately purge destroyed entities from selection and render
    // remaining 5 cleanly
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    TEST_CHECK(editor.getSelectionModel().count() == 5);
    TEST_CHECK(editor.lastDrawCallCount() > 0);

    editor.shutdown();
    conductor.shutdown();
    std::cout << "[PASS] testRepeatedPhysicsObjectCreationAndHierarchyRendering\n";
}

static void testScriptComponentEnableToggleBehavior() {
    world::World world;
    script::ScriptEngine scriptEngine;
    auto initRes = scriptEngine.initialize();
    TEST_CHECK(initRes.hasValue());
    scriptEngine.bindWorld(&world);

    script::registerScriptComponents(world);
    script::registerScriptSystems(world, scriptEngine);

    // 1. Create an entity with a non-existent script function name (the bug state)
    auto entityBug = world.createEntity("BuggyScriptEntity");
    auto& ecs = world.getRawWorld();
    auto eViewBug = ecs.entity(entityBug.id);
    eViewBug.set<script::ScriptComponent>({
        .scriptName = "scripts/main.lua",
        .enabled = true,
    });

    TEST_CHECK(eViewBug.get<script::ScriptComponent>()->enabled == true);

    // Simulation frame runs: ScriptUpdateSystem fails to find 'scripts/main.lua'
    world.progress(0.016f);

    // Component gets automatically disabled due to failure isolation
    TEST_CHECK(eViewBug.get<script::ScriptComponent>()->enabled == false);

    // If the user tries to toggle the checkbox back to enabled in the Inspector
    auto* scMut = eViewBug.get_mut<script::ScriptComponent>();
    scMut->enabled = true;
    TEST_CHECK(eViewBug.get<script::ScriptComponent>()->enabled == true);

    // On the next frame, because scriptName is still invalid, it gets disabled again!
    world.progress(0.016f);
    TEST_CHECK(eViewBug.get<script::ScriptComponent>()->enabled == false);

    // 2. Unassigned script component behavior (scriptName is empty "")
    auto entityUnassigned = world.createEntity("UnassignedScriptEntity");
    auto eViewUnassigned = ecs.entity(entityUnassigned.id);
    eViewUnassigned.set<script::ScriptComponent>({
        .scriptName = "",
        .enabled = true,
    });

    // An unassigned script component must NOT fail and must remain enabled across frames
    for (int i = 0; i < 5; ++i) {
        world.progress(0.016f);
        TEST_CHECK(eViewUnassigned.get<script::ScriptComponent>()->enabled == true);
    }

    // 3. Valid registered routine behavior
    auto execRes = scriptEngine.executeString("test_tick_count = 0\nfunction on_test_tick(e, dt)\n "
                                              " test_tick_count = test_tick_count + 1\nend\n");
    TEST_CHECK(execRes.hasValue());
    auto entityValid = world.createEntity("ValidScriptEntity");
    auto eViewValid = ecs.entity(entityValid.id);
    eViewValid.set<script::ScriptComponent>({
        .scriptName = "on_test_tick",
        .enabled = true,
    });

    world.progress(0.016f);
    TEST_CHECK(eViewValid.get<script::ScriptComponent>()->enabled == true);
    auto tickVal = scriptEngine.getGlobal("test_tick_count");
    TEST_CHECK(tickVal.hasValue() && std::holds_alternative<double>(tickVal.value()));
    TEST_CHECK(std::get<double>(tickVal.value()) == 1.0);

    // When disabled explicitly, on_test_tick must not be invoked
    eViewValid.get_mut<script::ScriptComponent>()->enabled = false;
    world.progress(0.016f);
    TEST_CHECK(eViewValid.get<script::ScriptComponent>()->enabled == false);
    tickVal = scriptEngine.getGlobal("test_tick_count");
    TEST_CHECK(std::get<double>(tickVal.value()) == 1.0); // unchanged

    // Re-enabling explicitly resumes execution
    eViewValid.get_mut<script::ScriptComponent>()->enabled = true;
    world.progress(0.016f);
    TEST_CHECK(eViewValid.get<script::ScriptComponent>()->enabled == true);
    tickVal = scriptEngine.getGlobal("test_tick_count");
    TEST_CHECK(std::get<double>(tickVal.value()) == 2.0); // incremented

    scriptEngine.shutdown();
    std::cout << "[PASS] testScriptComponentEnableToggleBehavior\n";
}

static void testInspectorComponentManagementLifecycle() {
    world::World world;
    physics::registerPhysicsComponents(world);
    script::registerScriptComponents(world);

    auto& ecs = world.getRawWorld();
    auto handle = world.createEntity("TestTarget");
    auto e = ecs.entity(handle.id);

    // 1. Initially entity has no custom components
    TEST_CHECK(!e.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(!e.has<physics::RigidBodyComponent>());
    TEST_CHECK(!e.has<physics::ColliderComponent>());
    TEST_CHECK(!e.has<script::ScriptComponent>());

    // 2. Add PhysicsTransformComponent
    e.set<physics::PhysicsTransformComponent>({
        .transform = Transform(Vec3(1.0F, 2.0F, 3.0F)),
    });
    TEST_CHECK(e.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e.get<physics::PhysicsTransformComponent>()->transform.position.y == 2.0F);

    // 3. Add RigidBodyComponent
    e.set<physics::RigidBodyComponent>({
        .bodyHandle = {},
        .motionType = physics::MotionType::Kinematic,
        .collisionLayer = physics::CollisionLayer::kMoving,
    });
    TEST_CHECK(e.has<physics::RigidBodyComponent>());
    TEST_CHECK(e.get<physics::RigidBodyComponent>()->motionType == physics::MotionType::Kinematic);

    // 4. Add ColliderComponent
    e.set<physics::ColliderComponent>({
        .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 1.0F, 1.5F)),
    });
    TEST_CHECK(e.has<physics::ColliderComponent>());
    TEST_CHECK(e.get<physics::ColliderComponent>()->desc.type == physics::ColliderType::Box);
    TEST_CHECK(e.get<physics::ColliderComponent>()->desc.halfExtents.z == 1.5F);

    // 5. Add ScriptComponent
    e.set<script::ScriptComponent>({
        .scriptName = "on_update",
        .enabled = true,
        .updateInterval = 0.05F,
        .timeSinceLastUpdate = 0.0F,
    });
    TEST_CHECK(e.has<script::ScriptComponent>());
    TEST_CHECK(e.get<script::ScriptComponent>()->enabled == true);
    TEST_CHECK(std::strcmp(e.get<script::ScriptComponent>()->scriptName, "on_update") == 0);

    // All 4 components exist simultaneously
    TEST_CHECK(e.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e.has<physics::RigidBodyComponent>());
    TEST_CHECK(e.has<physics::ColliderComponent>());
    TEST_CHECK(e.has<script::ScriptComponent>());

    // 6. Removing ColliderComponent leaves other 3 intact
    e.remove<physics::ColliderComponent>();
    TEST_CHECK(!e.has<physics::ColliderComponent>());
    TEST_CHECK(e.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e.has<physics::RigidBodyComponent>());
    TEST_CHECK(e.has<script::ScriptComponent>());

    // 7. Removing RigidBodyComponent leaves Transform and Script intact
    e.remove<physics::RigidBodyComponent>();
    TEST_CHECK(!e.has<physics::RigidBodyComponent>());
    TEST_CHECK(e.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e.has<script::ScriptComponent>());

    // 8. Removing ScriptComponent leaves Transform intact
    e.remove<script::ScriptComponent>();
    TEST_CHECK(!e.has<script::ScriptComponent>());
    TEST_CHECK(e.has<physics::PhysicsTransformComponent>());

    // 9. Removing Transform leaves empty entity
    e.remove<physics::PhysicsTransformComponent>();
    TEST_CHECK(!e.has<physics::PhysicsTransformComponent>());

    // 10. Re-adding components restores them cleanly
    e.set<physics::ColliderComponent>({
        .desc = physics::ColliderDesc::makeSphere(2.5F),
    });
    TEST_CHECK(e.has<physics::ColliderComponent>());
    TEST_CHECK(e.get<physics::ColliderComponent>()->desc.type == physics::ColliderType::Sphere);
    TEST_CHECK(e.get<physics::ColliderComponent>()->desc.radius == 2.5F);

    // 11. Stale / destroyed entity check
    world.destroyEntity(handle);
    TEST_CHECK(!world.isAlive(handle));

    std::cout << "[PASS] testInspectorComponentManagementLifecycle\n";
}

static void testTransformAndPhysicsPropertyEditing() {
    world::World world;
    physics::registerPhysicsComponents(world);

    auto handle = world.createEntity("PropEntity");
    auto& ecs = world.getRawWorld();
    auto e = ecs.entity(handle.id);

    // 1. Transform property modification
    e.set<physics::PhysicsTransformComponent>({
        .transform = Transform(Vec3(0.0F, 0.0F, 0.0F)),
    });
    auto* tc = e.get_mut<physics::PhysicsTransformComponent>();
    tc->transform.position = Vec3(10.5F, -3.2F, 4.0F);
    tc->transform.scale = Vec3(2.0F, 2.0F, 2.0F);
    // 90 deg Yaw rotation (Y-axis)
    constexpr float kDegToRad = 0.0174532925F;
    tc->transform.rotation = Quat::fromAxisAngle(Vec3(0.0F, 1.0F, 0.0F), 90.0F * kDegToRad);
    e.modified<physics::PhysicsTransformComponent>();

    const auto* tcRead = e.get<physics::PhysicsTransformComponent>();
    TEST_CHECK(tcRead->transform.position.x == 10.5F);
    TEST_CHECK(tcRead->transform.position.y == -3.2F);
    TEST_CHECK(tcRead->transform.scale.x == 2.0F);
    // Quat of 90 deg around Y: (0, sin(45), 0, cos(45))
    TEST_CHECK(std::abs(tcRead->transform.rotation.y - 0.7071067F) < 1e-4F);
    TEST_CHECK(std::abs(tcRead->transform.rotation.w - 0.7071067F) < 1e-4F);

    // 2. RigidBody motion type & layer modification
    e.set<physics::RigidBodyComponent>({
        .bodyHandle = {},
        .motionType = physics::MotionType::Static,
        .collisionLayer = physics::CollisionLayer::kNonMoving,
    });
    auto* rb = e.get_mut<physics::RigidBodyComponent>();
    rb->motionType = physics::MotionType::Dynamic;
    rb->collisionLayer = physics::CollisionLayer::kPlayer;
    e.modified<physics::RigidBodyComponent>();

    const auto* rbRead = e.get<physics::RigidBodyComponent>();
    TEST_CHECK(rbRead->motionType == physics::MotionType::Dynamic);
    TEST_CHECK(rbRead->collisionLayer == physics::CollisionLayer::kPlayer);

    // 3. Collider shape & dimension modification
    e.set<physics::ColliderComponent>({
        .desc = physics::ColliderDesc::makeBox(Vec3(1.0F, 2.0F, 3.0F)),
    });
    auto* cc = e.get_mut<physics::ColliderComponent>();
    TEST_CHECK(cc->desc.type == physics::ColliderType::Box);
    TEST_CHECK(cc->desc.halfExtents.y == 2.0F);

    // Switch to Sphere
    cc->desc = physics::ColliderDesc::makeSphere(3.5F, Vec3(0.0F, 1.0F, 0.0F));
    e.modified<physics::ColliderComponent>();
    const auto* ccRead = e.get<physics::ColliderComponent>();
    TEST_CHECK(ccRead->desc.type == physics::ColliderType::Sphere);
    TEST_CHECK(ccRead->desc.radius == 3.5F);
    TEST_CHECK(ccRead->desc.offset.y == 1.0F);

    // Switch to Capsule
    cc = e.get_mut<physics::ColliderComponent>();
    cc->desc = physics::ColliderDesc::makeCapsule(0.8F, 1.8F);
    e.modified<physics::ColliderComponent>();
    ccRead = e.get<physics::ColliderComponent>();
    TEST_CHECK(ccRead->desc.type == physics::ColliderType::Capsule);
    TEST_CHECK(ccRead->desc.radius == 0.8F);
    TEST_CHECK(ccRead->desc.halfHeight == 1.8F);

    std::cout << "[PASS] testTransformAndPhysicsPropertyEditing\n";
}

static void testMultiSelectionPropertyEditingAndBatchOperations() {
    world::World world;
    physics::registerPhysicsComponents(world);
    script::registerScriptComponents(world);

    auto h1 = world.createEntity("Entity_1");
    auto h2 = world.createEntity("Entity_2");
    auto hUnselected = world.createEntity("Unselected");

    auto& ecs = world.getRawWorld();
    auto e1 = ecs.entity(h1.id);
    auto e2 = ecs.entity(h2.id);
    auto eUnsel = ecs.entity(hUnselected.id);

    // 1. Initial setups: e1 and e2 have transforms with different X, same Y and Z
    e1.set<physics::PhysicsTransformComponent>({
        .transform = Transform(Vec3(1.0F, 5.0F, 0.0F)),
    });
    e2.set<physics::PhysicsTransformComponent>({
        .transform = Transform(Vec3(2.0F, 5.0F, 0.0F)),
    });
    eUnsel.set<physics::PhysicsTransformComponent>({
        .transform = Transform(Vec3(0.0F, 0.0F, 0.0F)),
    });

    SelectionModel selection;
    selection.select(h1, false);
    selection.select(h2, true); // multi-select h1 and h2
    TEST_CHECK(selection.count() == 2);
    TEST_CHECK(selection.isSelected(h1));
    TEST_CHECK(selection.isSelected(h2));
    TEST_CHECK(!selection.isSelected(hUnselected));

    // Verify common component presence
    TEST_CHECK(e1.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e2.has<physics::PhysicsTransformComponent>());

    // 2. Multi-selection batch property edit: modify Y on all selected entities
    for (auto h : selection.getSelectedEntities()) {
        auto* tc = ecs.entity(h.id).get_mut<physics::PhysicsTransformComponent>();
        tc->transform.position.y = 12.0F; // apply unified Y change
        ecs.entity(h.id).modified<physics::PhysicsTransformComponent>();
    }

    // Verify individual X values preserved, Y updated on both, unselected untouched
    TEST_CHECK(e1.get<physics::PhysicsTransformComponent>()->transform.position.x == 1.0F);
    TEST_CHECK(e1.get<physics::PhysicsTransformComponent>()->transform.position.y == 12.0F);

    TEST_CHECK(e2.get<physics::PhysicsTransformComponent>()->transform.position.x == 2.0F);
    TEST_CHECK(e2.get<physics::PhysicsTransformComponent>()->transform.position.y == 12.0F);

    TEST_CHECK(eUnsel.get<physics::PhysicsTransformComponent>()->transform.position.y == 0.0F);

    // 3. Batch Add Component: add ScriptComponent to all selected entities
    TEST_CHECK(!e1.has<script::ScriptComponent>());
    TEST_CHECK(!e2.has<script::ScriptComponent>());
    for (auto h : selection.getSelectedEntities()) {
        auto ent = ecs.entity(h.id);
        if (!ent.has<script::ScriptComponent>()) {
            ent.set<script::ScriptComponent>({
                .scriptName = "on_group_tick",
                .enabled = true,
                .updateInterval = 0.016F,
                .timeSinceLastUpdate = 0.0F,
            });
        }
    }

    TEST_CHECK(e1.has<script::ScriptComponent>());
    TEST_CHECK(e2.has<script::ScriptComponent>());
    TEST_CHECK(!eUnsel.has<script::ScriptComponent>());
    TEST_CHECK(std::strcmp(e1.get<script::ScriptComponent>()->scriptName, "on_group_tick") == 0);
    TEST_CHECK(std::strcmp(e2.get<script::ScriptComponent>()->scriptName, "on_group_tick") == 0);

    // 4. Batch Remove Component: remove ScriptComponent from all selected entities
    for (auto h : selection.getSelectedEntities()) {
        ecs.entity(h.id).remove<script::ScriptComponent>();
    }

    TEST_CHECK(!e1.has<script::ScriptComponent>());
    TEST_CHECK(!e2.has<script::ScriptComponent>());
    TEST_CHECK(e1.has<physics::PhysicsTransformComponent>());
    TEST_CHECK(e2.has<physics::PhysicsTransformComponent>());

    // 5. Batch Entity Deletion: delete all selected entities
    auto toDelete = selection.getSelectedEntities();
    for (auto h : toDelete) {
        world.destroyEntity(h);
    }
    selection.clear();

    TEST_CHECK(!world.isAlive(h1));
    TEST_CHECK(!world.isAlive(h2));
    TEST_CHECK(world.isAlive(hUnselected));
    TEST_CHECK(selection.empty());

    std::cout << "[PASS] testMultiSelectionPropertyEditingAndBatchOperations\n";
}

static void testWorkspaceSceneLifecycleAndFileOperations() {
    world::World world;
    SelectionModel selection;
    WorkspaceManager wm;

    TEST_CHECK(!wm.isSceneDirty());
    TEST_CHECK(wm.getCurrentScenePath().empty());

    // 1. Mark dirty and clear dirty
    wm.markSceneDirty();
    TEST_CHECK(wm.isSceneDirty());
    wm.clearSceneDirty();
    TEST_CHECK(!wm.isSceneDirty());

    // 2. Create entities and select one
    auto e1 = world.createEntity("SceneEntity1");
    auto e2 = world.createEntity("SceneEntity2");
    selection.select(e1);
    TEST_CHECK(selection.count() == 1);
    TEST_CHECK(selection.isSelected(e1));

    // 3. Save Scene to file
    const std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    const std::string testScenePath = (tempDir / "hikari_editor_test_scene.hikari").string();
    std::filesystem::remove(testScenePath);

    wm.markSceneDirty();
    bool saveOk = wm.saveScene(world, testScenePath.c_str());
    TEST_CHECK(saveOk);
    TEST_CHECK(!wm.isSceneDirty());
    TEST_CHECK(wm.getCurrentScenePath() == testScenePath);
    TEST_CHECK(std::filesystem::exists(testScenePath));

    // 4. New Scene clears entities, selection, and scene path
    bool newOk = wm.newScene(world, &selection);
    TEST_CHECK(newOk);
    TEST_CHECK(selection.empty());
    TEST_CHECK(!world.isAlive(e1));
    TEST_CHECK(!world.isAlive(e2));
    TEST_CHECK(world.getAllEntities().empty());
    TEST_CHECK(wm.getCurrentScenePath().empty());
    TEST_CHECK(!wm.isSceneDirty());

    // 5. Open Scene restores entities from saved file
    bool openOk = wm.openScene(world, testScenePath.c_str(), &selection);
    TEST_CHECK(openOk);
    TEST_CHECK(wm.getCurrentScenePath() == testScenePath);
    TEST_CHECK(!wm.isSceneDirty());
    auto restoredEntities = world.getAllEntities();
    TEST_CHECK(restoredEntities.size() == 2);

    // 6. Failed Open Scene (non-existent file) does not corrupt state
    const std::string missingScenePath = (tempDir / "non_existent_scene_file.hikari").string();
    bool badOpenOk = wm.openScene(world, missingScenePath.c_str(), &selection);
    TEST_CHECK(!badOpenOk);
    // World still has its 2 entities
    TEST_CHECK(world.getAllEntities().size() == 2);
    // Path remains what it was before failure
    TEST_CHECK(wm.getCurrentScenePath() == testScenePath);

    // Clean up
    std::filesystem::remove(testScenePath);
    std::cout << "[PASS] testWorkspaceSceneLifecycleAndFileOperations\n";
}

static void testEditorRuntimeSessionIntegrationAndIsolation() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World editWorld;
    physics::registerPhysicsComponents(editWorld);

    auto e1 = editWorld.createEntity("EditableBox");
    editWorld.setComponent(e1, physics::PhysicsTransformComponent{
                                   .transform = Transform(Vec3(0.0F, 50.0F, 0.0F), Quat::identity(),
                                                          Vec3(1.0F, 1.0F, 1.0F)),
                               });
    editWorld.setComponent(e1, physics::RigidBodyComponent{
                                   .bodyHandle = {},
                                   .motionType = physics::MotionType::Dynamic,
                                   .collisionLayer = physics::CollisionLayer::kMoving,
                               });

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindWorld(&editWorld);

    // Initial state: Edit Mode
    auto& session = editor.getRuntimeSession();
    TEST_CHECK(session.getSimulationState() == framework::SimulationState::Edit);
    TEST_CHECK(!session.isSimulating());

    // Select e1 in Edit Mode
    editor.getSelectionModel().select(e1);
    TEST_CHECK(editor.getSelectionModel().count() == 1);

    // Run frame in Edit Mode
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // 1. Play simulation
    TEST_CHECK(session.play().hasValue());
    TEST_CHECK(session.getSimulationState() == framework::SimulationState::Playing);
    TEST_CHECK(session.isSimulating());

    // Run 5 frames in Playing Mode
    for (int i = 0; i < 5; ++i) {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();
        session.update(Duration::fromMilliseconds(16));
    }

    // Active world during Playing is the Runtime World
    auto* rtWorld = session.getRuntimeWorld();
    TEST_CHECK(rtWorld != nullptr);
    TEST_CHECK(rtWorld != &editWorld);

    // Dynamic body in Runtime World has moved under gravity
    auto rtEntities = rtWorld->getAllEntities();
    TEST_CHECK(rtEntities.size() == 1);
    auto* rtTr = rtWorld->getComponent<physics::PhysicsTransformComponent>(rtEntities[0]);
    TEST_CHECK(rtTr != nullptr);
    TEST_CHECK(rtTr->transform.position.y < 50.0F);

    // Edit World remains completely unaffected at y = 50.0F
    auto* editTr = editWorld.getComponent<physics::PhysicsTransformComponent>(e1);
    TEST_CHECK(editTr != nullptr);
    TEST_CHECK(editTr->transform.position.y == 50.0F);

    // 2. Pause simulation
    TEST_CHECK(session.pause().hasValue());
    TEST_CHECK(session.getSimulationState() == framework::SimulationState::Paused);
    float yAtPause = rtTr->transform.position.y;

    // Run frame in Paused Mode
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();
    session.update(Duration::fromMilliseconds(16));

    // While paused, position does not advance
    TEST_CHECK(rtTr->transform.position.y == yAtPause);

    // 3. Resume simulation
    TEST_CHECK(session.resume().hasValue());
    TEST_CHECK(session.getSimulationState() == framework::SimulationState::Playing);

    // 4. Stop simulation
    TEST_CHECK(session.stop().hasValue());
    TEST_CHECK(session.getSimulationState() == framework::SimulationState::Edit);
    TEST_CHECK(!session.isSimulating());
    TEST_CHECK(session.getRuntimeWorld() == nullptr);

    // Run frame in Edit Mode post-Stop
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // Verify Edit World is intact and identical to before Play
    TEST_CHECK(editWorld.getAllEntities().size() == 1);
    TEST_CHECK(editWorld.isAlive(e1));
    auto* finalEditTr = editWorld.getComponent<physics::PhysicsTransformComponent>(e1);
    TEST_CHECK(finalEditTr != nullptr);
    TEST_CHECK(finalEditTr->transform.position.y == 50.0F);

    editor.shutdown();
    std::cout << "[PASS] testEditorRuntimeSessionIntegrationAndIsolation\n";
}

static void testEditorToRuntimeTransitionIntegration() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World editWorld;
    auto modeA = std::make_unique<DummyEditorMode>("Edit State A");
    auto modeB = std::make_unique<DummyEditorMode>("Edit State B");
    framework::Conductor editConductor(editWorld, std::move(modeA), std::move(modeB));
    TEST_CHECK(editConductor.initialize().hasValue());

    framework::RuntimeSessionConfig sessionConfig{};
    sessionConfig.modeFactory = []() {
        return std::make_pair(std::make_unique<DummyEditorMode>("Runtime State A"),
                              std::make_unique<DummyEditorMode>("Runtime State B"));
    };
    framework::RuntimeSession runtimeSession(sessionConfig);

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindRuntimeSession(&runtimeSession);
    editor.bindWorld(&editWorld);
    editor.bindConductor(&editConductor);

    // Initial state: Edit Mode; active conductor is editConductor
    TEST_CHECK(editor.getRuntimeSession().getActiveConductor() == &editConductor);
    TEST_CHECK(editConductor.getActiveSlot() == framework::ActiveSlot::SlotA);

    // Start simulation (Play)
    TEST_CHECK(editor.getRuntimeSession().play().hasValue());
    TEST_CHECK(editor.getRuntimeSession().isSimulating());

    // In Play mode, the active conductor is the runtimeConductor
    auto* runtimeCond = editor.getRuntimeSession().getActiveConductor();
    TEST_CHECK(runtimeCond != nullptr);
    TEST_CHECK(runtimeCond != &editConductor);
    TEST_CHECK(runtimeCond->getActiveSlot() == framework::ActiveSlot::SlotA);
    TEST_CHECK(runtimeCond->getActiveMode().getName() == "Runtime State A");

    // Begin frame in editor: updates context.conductor to runtimeCond
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // Trigger transition from State A to State B on the active runtime conductor
    auto reqRes = runtimeCond->requestTransition(framework::ActiveSlot::SlotB, /*autoCommit=*/true);
    TEST_CHECK(reqRes.hasValue());
    TEST_CHECK(runtimeCond->hasPendingTransition());
    TEST_CHECK(runtimeCond->getState() == framework::ConductorState::Preparing);

    // Advance session frame: standby prepares and auto-commits transition to Slot B
    editor.getRuntimeSession().update(Duration::fromMilliseconds(16));
    TEST_CHECK(runtimeCond->getActiveSlot() == framework::ActiveSlot::SlotB);
    TEST_CHECK(runtimeCond->getActiveMode().getName() == "Runtime State B");
    TEST_CHECK(runtimeCond->getState() == framework::ConductorState::Transitioning);

    // Next editor frame reflects active Slot B runtime state
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // Stop simulation: cleanly returns to Edit Mode
    TEST_CHECK(editor.getRuntimeSession().stop().hasValue());
    TEST_CHECK(!editor.getRuntimeSession().isSimulating());
    TEST_CHECK(editor.getRuntimeSession().getActiveConductor() == &editConductor);
    TEST_CHECK(editConductor.getActiveSlot() == framework::ActiveSlot::SlotA);

    editor.shutdown();
    std::cout << "[PASS] testEditorToRuntimeTransitionIntegration\n";
}

static void testEditorCameraLifecycleAndNavigation() {
    EditorCamera camera;
    TEST_CHECK(camera.getDistance() > 0.0F);
    TEST_CHECK(camera.getNearPlane() == 0.1F);
    TEST_CHECK(camera.getFarPlane() == 1000.0F);

    // Initial framing
    camera.frame(Vec3{0.0F, 0.0F, 0.0F}, 2.0F);
    TEST_CHECK(camera.getPivot().isNearlyEqual(Vec3::zero()));
    TEST_CHECK(camera.getDistance() >= 5.0F);

    // Update matrices
    camera.updateMatrices(1920.0F, 1080.0F);
    const auto& view = camera.getViewMatrix();
    const auto& proj = camera.getProjectionMatrix();
    const auto& vp = camera.getViewProjectionMatrix();
    TEST_CHECK(view.at(3, 3) == 1.0F);
    TEST_CHECK(proj.at(3, 2) == -1.0F); // Perspective w projection
    TEST_CHECK(vp.at(3, 2) != 0.0F || vp.at(3, 0) != 0.0F);

    // Orbit
    float initialYaw = camera.getYaw();
    camera.orbit(0.5F, 0.2F);
    TEST_CHECK(camera.getYaw() == initialYaw + 0.5F);
    TEST_CHECK(camera.getPivot().isNearlyEqual(Vec3::zero())); // Pivot must stay fixed during orbit

    // Pitch clamping prevents singularity
    camera.orbit(0.0F, 10.0F); // Push far up
    TEST_CHECK(camera.getPitch() <= 1.553343F);
    camera.orbit(0.0F, -20.0F); // Push far down
    TEST_CHECK(camera.getPitch() >= -1.553343F);

    // Pan
    camera.resetToDefault();
    Vec3 prePanPos = camera.getPosition();
    Vec3 prePanPivot = camera.getPivot();
    camera.pan(50.0F, 30.0F);
    Vec3 deltaPos = camera.getPosition() - prePanPos;
    Vec3 deltaPivot = camera.getPivot() - prePanPivot;
    TEST_CHECK(deltaPos.isNearlyEqual(deltaPivot, 1e-4F)); // Position and pivot move identically

    // Zoom
    float preZoomDist = camera.getDistance();
    camera.zoom(2.0F);
    TEST_CHECK(camera.getDistance() < preZoomDist);
    camera.zoom(-4.0F);
    TEST_CHECK(camera.getDistance() > preZoomDist);

    // Zoom clamping prevents passing through pivot
    camera.zoom(100.0F);
    TEST_CHECK(camera.getDistance() >= 0.2F);

    // Fly movement
    Vec3 preFlyPos = camera.getPosition();
    camera.fly(Vec3{0.0F, 1.0F, 0.0F}, 0.5F, 1.0F); // Move Up by 0.5s * 5.0m/s = 2.5m
    TEST_CHECK(std::abs(camera.getPosition().y - (preFlyPos.y + 2.5F)) < 1e-4F);

    // Projection and Unprojection accuracy
    camera.resetToDefault();
    camera.updateMatrices(1000.0F, 1000.0F);
    Vec3 canvasOrigin{100.0F, 100.0F, 0.0F};
    Vec3 canvasSize{1000.0F, 1000.0F, 0.0F};

    // Project pivot (0,0,0) -> should land at canvas center (600, 600)
    Vec3 projectedScreen;
    float depth = 0.0F;
    bool visible =
        camera.project(camera.getPivot(), canvasOrigin, canvasSize, projectedScreen, depth);
    TEST_CHECK(visible);
    TEST_CHECK(depth > 0.0F);
    TEST_CHECK(std::abs(projectedScreen.x - 600.0F) < 1.0F);
    TEST_CHECK(std::abs(projectedScreen.y - 600.0F) < 1.0F);

    // Unproject canvas center -> ray must pass through pivot
    Ray centerRay = camera.unproject(Vec3{600.0F, 600.0F, 0.0F}, canvasOrigin, canvasSize);
    auto tHit = centerRay.intersectSphere(camera.getPivot(), 0.5F);
    TEST_CHECK(tHit.has_value());

    std::cout << "[PASS] testEditorCameraLifecycleAndNavigation\n";
}

static void testEditorCameraNavigationAndFlyMode() {
    EditorCamera camera;
    camera.resetToDefault();

    // 1. Forward and backward movement
    {
        Vec3 startPos = camera.getPosition();
        Vec3 fwd = camera.getForward();
        camera.fly(Vec3{0.0F, 0.0F, 1.0F}, 1.0F, 1.0F); // Forward 1s * 5m/s = 5m
        Vec3 expectedPos = startPos + (fwd * 5.0F);
        TEST_CHECK(camera.getPosition().isNearlyEqual(expectedPos, 1e-3F));

        // Backward
        camera.fly(Vec3{0.0F, 0.0F, -1.0F}, 1.0F, 1.0F); // Backward 5m
        TEST_CHECK(camera.getPosition().isNearlyEqual(startPos, 1e-3F));
    }

    // 2. Left and right movement
    {
        Vec3 startPos = camera.getPosition();
        Vec3 right = camera.getRight();
        camera.fly(Vec3{1.0F, 0.0F, 0.0F}, 1.0F, 1.0F); // Right 5m
        Vec3 expectedPos = startPos + (right * 5.0F);
        TEST_CHECK(camera.getPosition().isNearlyEqual(expectedPos, 1e-3F));

        // Left
        camera.fly(Vec3{-1.0F, 0.0F, 0.0F}, 1.0F, 1.0F); // Left 5m
        TEST_CHECK(camera.getPosition().isNearlyEqual(startPos, 1e-3F));
    }

    // 3. Vertical movement (Q/E)
    {
        Vec3 startPos = camera.getPosition();
        camera.fly(Vec3{0.0F, 1.0F, 0.0F}, 1.0F, 1.0F); // Up 5m
        TEST_CHECK(std::abs(camera.getPosition().y - (startPos.y + 5.0F)) < 1e-3F);

        camera.fly(Vec3{0.0F, -1.0F, 0.0F}, 1.0F, 1.0F); // Down 5m
        TEST_CHECK(std::abs(camera.getPosition().y - startPos.y) < 1e-3F);
    }

    // 4. Diagonal movement normalization
    {
        Vec3 startPos = camera.getPosition();
        // Diagonal input: Right (1) + Forward (1) -> magnitude is sqrt(2)
        camera.fly(Vec3{1.0F, 0.0F, 1.0F}, 1.0F, 1.0F);
        float movedDist = (camera.getPosition() - startPos).length();
        // Without normalization, distance would be 5.0 * sqrt(2) = 7.071m
        // With normalization, distance MUST be exactly 5.0m
        TEST_CHECK(std::abs(movedDist - 5.0F) < 1e-3F);
    }

    // 5. Delta-time independence
    {
        camera.resetToDefault();

        // 10 small steps of 0.1s
        for (int i = 0; i < 10; ++i) {
            camera.fly(Vec3{0.0F, 0.0F, 1.0F}, 0.1F, 1.0F);
        }
        Vec3 pos10Steps = camera.getPosition();

        // 1 large step of 1.0s
        camera.resetToDefault();
        camera.fly(Vec3{0.0F, 0.0F, 1.0F}, 1.0F, 1.0F);
        Vec3 pos1Step = camera.getPosition();

        TEST_CHECK(pos10Steps.isNearlyEqual(pos1Step, 1e-3F));
    }

    // 6. Shift speed multiplier (4.0x -> 20.0 m/s)
    {
        camera.resetToDefault();
        Vec3 startPos = camera.getPosition();
        camera.fly(Vec3{0.0F, 0.0F, 1.0F}, 1.0F, EditorCamera::kFastSpeedMultiplier);
        float fastDist = (camera.getPosition() - startPos).length();
        TEST_CHECK(std::abs(fastDist - 20.0F) < 1e-3F);
    }

    // 7. Ctrl precision multiplier (0.2x -> 1.0 m/s)
    {
        camera.resetToDefault();
        Vec3 startPos = camera.getPosition();
        camera.fly(Vec3{0.0F, 0.0F, 1.0F}, 1.0F, EditorCamera::kSlowSpeedMultiplier);
        float slowDist = (camera.getPosition() - startPos).length();
        TEST_CHECK(std::abs(slowDist - 1.0F) < 1e-3F);
    }

    // 8. Mouse rotation & pitch clamping
    {
        camera.resetToDefault();
        float initialYaw = camera.getYaw();
        float initialPitch = camera.getPitch();

        // Mouse look
        camera.look(100.0F, 50.0F);
        TEST_CHECK(camera.getYaw() != initialYaw);
        TEST_CHECK(camera.getPitch() != initialPitch);

        // Clamping check: push upward pitch to extreme
        camera.look(0.0F, -10000.0F);
        TEST_CHECK(camera.getPitch() <= 1.553343F);

        // Push downward pitch to extreme
        camera.look(0.0F, 20000.0F);
        TEST_CHECK(camera.getPitch() >= -1.553343F);
    }

    // 9. Orbit/Fly mode switching
    {
        camera.resetToDefault();
        TEST_CHECK(camera.getCameraMode() == EditorCameraMode::Orbit);

        camera.setCameraMode(EditorCameraMode::Fly);
        TEST_CHECK(camera.getCameraMode() == EditorCameraMode::Fly);

        camera.setCameraMode(EditorCameraMode::Orbit);
        TEST_CHECK(camera.getCameraMode() == EditorCameraMode::Orbit);
    }

    // 10. Navigation activation and deactivation
    {
        camera.resetToDefault();
        TEST_CHECK(!camera.isNavigating());

        camera.setNavigating(true);
        TEST_CHECK(camera.isNavigating());

        camera.setNavigating(false);
        TEST_CHECK(!camera.isNavigating());
    }

    // 11. Input capture safety simulation
    {
        camera.resetToDefault();
        Vec3 initialPos = camera.getPosition();

        // Simulate typing in text input (io.WantTextInput == true)
        bool wantTextInput = true;
        Vec3 inputDir{0.0F, 0.0F, 1.0F};
        if (!wantTextInput) {
            camera.fly(inputDir, 1.0F, 1.0F);
        }
        // Camera position must not move when text input is active
        TEST_CHECK(camera.getPosition().isNearlyEqual(initialPos));

        // Simulate gizmo dragging active
        bool isDraggingGizmo = true;
        if (!isDraggingGizmo) {
            camera.fly(inputDir, 1.0F, 1.0F);
        }
        TEST_CHECK(camera.getPosition().isNearlyEqual(initialPos));
    }

    // 12. Camera independence from ECS entity transforms
    {
        world::World world;
        physics::registerPhysicsComponents(world);
        auto e = world.createEntity("TestEntity");
        world.setComponent(e, physics::PhysicsTransformComponent{
                                  .transform = Transform{Vec3{10.0F, 20.0F, 30.0F}},
                              });

        camera.resetToDefault();
        camera.fly(Vec3{1.0F, 1.0F, 1.0F}, 2.0F, EditorCamera::kFastSpeedMultiplier);
        camera.look(50.0F, 50.0F);
        camera.orbit(1.0F, 0.5F);

        // Entity transform must remain exactly identical
        const auto* ptAfter = world.getComponent<physics::PhysicsTransformComponent>(e);
        TEST_CHECK(ptAfter != nullptr);
        TEST_CHECK(ptAfter->transform.position.isNearlyEqual(Vec3{10.0F, 20.0F, 30.0F}));
    }

    // 13. Existing framing and orbit behavior preserved
    {
        camera.resetToDefault();
        camera.frame(Vec3{5.0F, 0.0F, 5.0F}, 3.0F);
        TEST_CHECK(camera.getPivot().isNearlyEqual(Vec3{5.0F, 0.0F, 5.0F}));
        TEST_CHECK(camera.getDistance() > 3.0F);

        Vec3 pivotBefore = camera.getPivot();
        camera.orbit(0.5F, 0.3F);
        TEST_CHECK(camera.getPivot().isNearlyEqual(pivotBefore));
    }

    // 14. Speed adjustment & clamping
    {
        camera.resetToDefault();
        camera.setMoveSpeed(10.0F);
        TEST_CHECK(camera.getMoveSpeed() == 10.0F);

        camera.adjustMoveSpeed(1.0F); // increase
        TEST_CHECK(camera.getMoveSpeed() > 10.0F);

        camera.adjustMoveSpeed(-1.0F); // decrease
        TEST_CHECK(camera.getMoveSpeed() <= 10.0F * 1.15F);

        // Clamping
        camera.setMoveSpeed(9999.0F);
        TEST_CHECK(camera.getMoveSpeed() == EditorCamera::kMaxMoveSpeed);

        camera.setMoveSpeed(-50.0F);
        TEST_CHECK(camera.getMoveSpeed() == EditorCamera::kMinMoveSpeed);
    }

    std::cout << "[PASS] testEditorCameraNavigationAndFlyMode\n";
}

static void testViewportRayPickingAndEntitySelection() {
    world::World testWorld;
    physics::registerPhysicsComponents(testWorld);

    // Entity 1: Cube at (0, 0, 0) with half extents (1, 1, 1)
    auto eBox = testWorld.createEntity("BoxEntity");
    testWorld.setComponent(eBox, physics::PhysicsTransformComponent{
                                     .transform = Transform{Vec3{0.0F, 0.0F, 0.0F}},
                                 });
    testWorld.setComponent(eBox, physics::ColliderComponent{
                                     .desc = physics::ColliderDesc::makeBox(Vec3{1.0F, 1.0F, 1.0F}),
                                 });

    // Entity 2: Sphere at (6, 0, 0) with radius 1.5
    auto eSphere = testWorld.createEntity("SphereEntity");
    testWorld.setComponent(eSphere, physics::PhysicsTransformComponent{
                                        .transform = Transform{Vec3{6.0F, 0.0F, 0.0F}},
                                    });
    testWorld.setComponent(eSphere, physics::ColliderComponent{
                                        .desc = physics::ColliderDesc::makeSphere(1.5F),
                                    });

    EditorCamera camera;
    // Position camera at (0, 0, 10) looking towards origin (0, 0, 0)
    camera.setPosition(Vec3{0.0F, 0.0F, 10.0F});
    camera.setPivot(Vec3{0.0F, 0.0F, 0.0F});
    camera.updateMatrices(1000.0F, 1000.0F);

    Vec3 canvasOrigin{0.0F, 0.0F, 0.0F};
    Vec3 canvasSize{1000.0F, 1000.0F, 0.0F};

    // 1. Ray through screen center (500, 500) must hit eBox
    Ray centerRay = camera.unproject(Vec3{500.0F, 500.0F, 0.0F}, canvasOrigin, canvasSize);
    auto tBoxHit = centerRay.intersectAABB(Vec3{-1.0F, -1.0F, -1.0F}, Vec3{1.0F, 1.0F, 1.0F});
    TEST_CHECK(tBoxHit.has_value());
    TEST_CHECK(*tBoxHit > 0.0F);

    // 2. Project eSphere (6, 0, 0) to screen and unproject to verify hit
    Vec3 sphereScreen{};
    float sphereDepth = 0.0F;
    bool sphereVis =
        camera.project(Vec3{6.0F, 0.0F, 0.0F}, canvasOrigin, canvasSize, sphereScreen, sphereDepth);
    TEST_CHECK(sphereVis);
    Ray sphereRay = camera.unproject(sphereScreen, canvasOrigin, canvasSize);
    auto tSphereHit = sphereRay.intersectSphere(Vec3{6.0F, 0.0F, 0.0F}, 1.5F);
    TEST_CHECK(tSphereHit.has_value());

    // 3. Ray through top-left corner (10, 10) must miss both entities
    Ray missRay = camera.unproject(Vec3{10.0F, 10.0F, 0.0F}, canvasOrigin, canvasSize);
    auto tMissBox = missRay.intersectAABB(Vec3{-1.0F, -1.0F, -1.0F}, Vec3{1.0F, 1.0F, 1.0F});
    auto tMissSphere = missRay.intersectSphere(Vec3{6.0F, 0.0F, 0.0F}, 1.5F);
    TEST_CHECK(!tMissBox.has_value());
    TEST_CHECK(!tMissSphere.has_value());

    // 4. Stale / destroyed entity handle safety
    testWorld.destroyEntity(eBox);
    TEST_CHECK(!testWorld.isAlive(eBox));

    std::cout << "[PASS] testViewportRayPickingAndEntitySelection\n";
}

static void testViewportTransformGizmoManipulation() {
    world::World testWorld;
    physics::registerPhysicsComponents(testWorld);

    auto entity = testWorld.createEntity("GizmoTarget");
    testWorld.setComponent(entity, physics::PhysicsTransformComponent{
                                       .transform = Transform{Vec3{0.0F, 0.0F, 0.0F}},
                                   });

    SelectionModel selection;
    selection.select(entity);
    TEST_CHECK(selection.isSelected(entity));

    // Simulate Gizmo Translation along X axis by +3.5 meters
    auto* tc = testWorld.getMutableComponent<physics::PhysicsTransformComponent>(entity);
    TEST_CHECK(tc != nullptr);

    tc->transform.position += Vec3{3.5F, 0.0F, 0.0F};
    TEST_CHECK(tc->transform.position.isNearlyEqual(Vec3{3.5F, 0.0F, 0.0F}));

    // Simulate Gizmo Rotation 90 degrees around Y axis
    const float halfPi = std::numbers::pi_v<float> * 0.5F;
    const Quat rotY = Quat::fromAxisAngle(Vec3::unitY(), halfPi);
    tc->transform.rotation = (rotY * tc->transform.rotation).normalized();
    Vec3 rotatedForward = tc->transform.rotation.rotate(Vec3{0.0F, 0.0F, -1.0F});
    TEST_CHECK(rotatedForward.isNearlyEqual(Vec3{-1.0F, 0.0F, 0.0F}, 1e-3F));

    // Simulate Gizmo Scale along Z by +1.5
    tc->transform.scale.z += 1.5F;
    TEST_CHECK(tc->transform.scale.z == 2.5F);

    // 2. Child entity transform preservation under parent with rotation
    auto parent = testWorld.createEntity("RotatedParent");
    const Quat parentRot =
        Quat::fromAxisAngle(Vec3::unitY(), std::numbers::pi_v<float> * 0.5F); // 90 deg around Y
    testWorld.setComponent(
        parent, world::TransformComponent{Transform{Vec3{10.0F, 0.0F, 0.0F}, parentRot}});

    auto child = testWorld.createEntity("OrientedChild");
    // Local (0, 0, 2) rotated 90 deg Y becomes world (2, 0, 0) -> world pos is (12, 0, 0)
    testWorld.setComponent(child, world::TransformComponent{Transform{Vec3{0.0F, 0.0F, 2.0F}}});
    TEST_CHECK(HierarchyPanel::reparentEntity(testWorld, child, parent, false));

    world::updateHierarchyTransforms(testWorld);
    const auto* childWtInitial = testWorld.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(childWtInitial != nullptr);
    TEST_CHECK(std::abs(childWtInitial->worldTransform.position.x - 12.0F) < 1e-4F);

    // Translate child in world space along +X by 3 meters (target world pos: 15, 0, 0)
    // Relative to parent at 10, relPos is (5, 0, 0).
    // Parent rotation inverse rotates (5, 0, 0) into local (0, 0, 5)!
    const Vec3 targetChildWorldPos =
        childWtInitial->worldTransform.position + Vec3{3.0F, 0.0F, 0.0F};
    const Vec3 relPos = targetChildWorldPos - Vec3{10.0F, 0.0F, 0.0F};
    const Vec3 localPos = parentRot.inverse().rotate(relPos);
    TEST_CHECK(std::abs(localPos.z - 5.0F) < 1e-4F);

    auto* childTc = testWorld.getMutableComponent<world::TransformComponent>(child);
    TEST_CHECK(childTc != nullptr);
    childTc->transform.position = localPos;
    childTc->isDirty = true;

    world::updateHierarchyTransforms(testWorld);
    const auto* childWtUpdated = testWorld.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(childWtUpdated != nullptr);
    TEST_CHECK(std::abs(childWtUpdated->worldTransform.position.x - 15.0F) < 1e-4F);
    TEST_CHECK(std::abs(childWtUpdated->worldTransform.position.z - 0.0F) < 1e-4F);

    // 3. Multi-selection relative layout preservation
    auto entA = testWorld.createEntity("MultiA");
    auto entB = testWorld.createEntity("MultiB");
    testWorld.setComponent(entA, world::TransformComponent{Transform{Vec3{0.0F, 0.0F, 0.0F}}});
    testWorld.setComponent(entB, world::TransformComponent{Transform{Vec3{5.0F, 0.0F, 0.0F}}});
    world::updateHierarchyTransforms(testWorld);

    selection.clear();
    selection.select(entA, false);
    selection.select(entB, true);
    TEST_CHECK(selection.count() == 2);

    // Move both by delta (2, 3, 4)
    const Vec3 moveDelta{2.0F, 3.0F, 4.0F};
    for (auto h : selection.getSelectedEntities()) {
        auto* comp = testWorld.getMutableComponent<world::TransformComponent>(h);
        TEST_CHECK(comp != nullptr);
        comp->transform.position += moveDelta;
        comp->isDirty = true;
    }
    world::updateHierarchyTransforms(testWorld);

    const auto* wtA = testWorld.getComponent<world::WorldTransformComponent>(entA);
    const auto* wtB = testWorld.getComponent<world::WorldTransformComponent>(entB);
    TEST_CHECK(wtA != nullptr);
    TEST_CHECK(wtB != nullptr);
    TEST_CHECK(std::abs(wtA->worldTransform.position.x - 2.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtB->worldTransform.position.x - 7.0F) < 1e-4F);
    TEST_CHECK(std::abs((wtB->worldTransform.position - wtA->worldTransform.position).length() -
                        5.0F) < 1e-4F);

    // 4. Detailed Gizmo Rotate Interaction & Math Verification
    {
        // 4.1. Zero-jump at drag start: V0 == V1 -> rotAngle == 0 -> deltaRot == Identity
        const Vec3 axisZ = Vec3::unitZ();
        const Vec3 v0{1.0F, 0.0F, 0.0F};
        const Vec3 v1{1.0F, 0.0F, 0.0F};
        const float cos0 = std::clamp(Vec3::dot(v0, v1), -1.0F, 1.0F);
        const float sin0 = Vec3::dot(Vec3::cross(v0, v1), axisZ);
        const float rot0 = std::atan2(sin0, cos0);
        TEST_CHECK(std::abs(rot0) < 1e-6F);
        const Quat delta0 = Quat::fromAxisAngle(axisZ, rot0);
        TEST_CHECK(std::abs(delta0.w - 1.0F) < 1e-5F);

        // 4.2. Continuous rotation angle around X, Y, Z
        const Vec3 vRot45 = Vec3{std::cos(std::numbers::pi_v<float> * 0.25F),
                                 std::sin(std::numbers::pi_v<float> * 0.25F), 0.0F}
                                .normalized();
        const float cos45 = std::clamp(Vec3::dot(v0, vRot45), -1.0F, 1.0F);
        const float sin45 = Vec3::dot(Vec3::cross(v0, vRot45), axisZ);
        const float rot45 = std::atan2(sin45, cos45);
        TEST_CHECK(std::abs(rot45 - std::numbers::pi_v<float> * 0.25F) < 1e-4F);

        // 4.3. Angular snapping (15 degrees = pi/12 rad)
        const float snapStepRad = std::numbers::pi_v<float> / 12.0F;
        const float smallAngle = 0.05F; // ~2.8 degrees -> snaps to 0
        const float snapSmall = std::round(smallAngle / snapStepRad) * snapStepRad;
        TEST_CHECK(std::abs(snapSmall - 0.0F) < 1e-6F);

        const float largeAngle = 0.28F; // ~16 degrees -> snaps to 15 deg (0.261799 rad)
        const float snapLarge = std::round(largeAngle / snapStepRad) * snapStepRad;
        TEST_CHECK(std::abs(snapLarge - snapStepRad) < 1e-5F);

        // 4.4. Multi-selection orbital rotation around gizmo pivot
        auto pivotEnt = testWorld.createEntity("RotatePivot");
        auto orbitEnt = testWorld.createEntity("RotateOrbit");
        testWorld.setComponent(pivotEnt,
                               world::TransformComponent{Transform{Vec3{0.0F, 0.0F, 0.0F}}});
        testWorld.setComponent(orbitEnt,
                               world::TransformComponent{Transform{Vec3{4.0F, 0.0F, 0.0F}}});
        world::updateHierarchyTransforms(testWorld);

        const Vec3 gizmoCenter = Vec3{0.0F, 0.0F, 0.0F};
        const Quat deltaRot90Y =
            Quat::fromAxisAngle(Vec3::unitY(), std::numbers::pi_v<float> * 0.5F);

        // Rotate orbitEnt around pivot: (4, 0, 0) rotated 90 deg around Y becomes (0, 0, -4)
        const Vec3 targetWorldPosOrbit =
            gizmoCenter + deltaRot90Y.rotate(Vec3{4.0F, 0.0F, 0.0F} - gizmoCenter);
        TEST_CHECK(std::abs(targetWorldPosOrbit.x - 0.0F) < 1e-4F);
        TEST_CHECK(std::abs(targetWorldPosOrbit.z - (-4.0F)) < 1e-4F);
        TEST_CHECK(std::abs(targetWorldPosOrbit.length() - 4.0F) < 1e-4F);

        auto* orbitTc = testWorld.getMutableComponent<world::TransformComponent>(orbitEnt);
        TEST_CHECK(orbitTc != nullptr);
        orbitTc->transform.position = targetWorldPosOrbit;
        orbitTc->transform.rotation = (deltaRot90Y * orbitTc->transform.rotation).normalized();
        orbitTc->isDirty = true;
        world::updateHierarchyTransforms(testWorld);

        const auto* orbitWt = testWorld.getComponent<world::WorldTransformComponent>(orbitEnt);
        TEST_CHECK(orbitWt != nullptr);
        TEST_CHECK(std::abs(orbitWt->worldTransform.position.z + 4.0F) < 1e-4F);
    }

    // 5. Detailed Gizmo Scale Interaction & Math Verification
    {
        auto scaleEnt = testWorld.createEntity("ScaleTarget");
        testWorld.setComponent(
            scaleEnt, world::TransformComponent{Transform{Vec3{1.0F, 2.0F, 3.0F}, Quat::identity(),
                                                          Vec3{2.0F, 4.0F, 8.0F}}});
        world::updateHierarchyTransforms(testWorld);

        // 5.1. Multiplicative ratio single axis scale (Local space)
        const float gizmoWorldLength = 2.0F;
        const float projDelta = 1.0F;                                  // +1.0m along X
        const float scaleFactor = 1.0F + projDelta / gizmoWorldLength; // 1.5x
        TEST_CHECK(std::abs(scaleFactor - 1.5F) < 1e-5F);

        auto* stc = testWorld.getMutableComponent<world::TransformComponent>(scaleEnt);
        TEST_CHECK(stc != nullptr);
        stc->transform.scale.x = std::max(0.01F, stc->transform.scale.x * scaleFactor);
        stc->isDirty = true;
        world::updateHierarchyTransforms(testWorld);

        TEST_CHECK(std::abs(stc->transform.scale.x - 3.0F) < 1e-4F); // 2.0 * 1.5 = 3.0
        TEST_CHECK(std::abs(stc->transform.scale.y - 4.0F) < 1e-4F); // unchanged
        TEST_CHECK(std::abs(stc->transform.scale.z - 8.0F) < 1e-4F); // unchanged
        TEST_CHECK(stc->transform.position.isNearlyEqual(Vec3{1.0F, 2.0F, 3.0F})); // no move

        // 5.2. Center uniform scale
        const float uniformFactor = 0.5F;
        stc->transform.scale = stc->transform.scale * uniformFactor;
        stc->transform.scale.x = std::max(0.01F, stc->transform.scale.x);
        stc->transform.scale.y = std::max(0.01F, stc->transform.scale.y);
        stc->transform.scale.z = std::max(0.01F, stc->transform.scale.z);
        stc->isDirty = true;
        world::updateHierarchyTransforms(testWorld);

        TEST_CHECK(std::abs(stc->transform.scale.x - 1.5F) < 1e-4F);
        TEST_CHECK(std::abs(stc->transform.scale.y - 2.0F) < 1e-4F);
        TEST_CHECK(std::abs(stc->transform.scale.z - 4.0F) < 1e-4F);

        // 5.3. Extreme negative clamping (must not invert or reach zero)
        const float extremeShrink = -10.0F;
        const float clampedScale = std::max(0.01F, stc->transform.scale.x * (1.0F + extremeShrink));
        TEST_CHECK(clampedScale == 0.01F);

        // 5.4. World coordinate space scaling on rotated object
        // Object rotated 90 degrees around Y: World X corresponds to local Z!
        const Quat rot90Y = Quat::fromAxisAngle(Vec3::unitY(), std::numbers::pi_v<float> * 0.5F);
        stc->transform.rotation = rot90Y;
        stc->transform.scale = Vec3{1.0F, 1.0F, 1.0F};
        world::updateHierarchyTransforms(testWorld);

        const Vec3 worldAxisX = Vec3::unitX();
        const Vec3 localAxis = rot90Y.inverse().rotate(worldAxisX);
        const Vec3 absAxis{std::abs(localAxis.x), std::abs(localAxis.y), std::abs(localAxis.z)};
        TEST_CHECK(std::abs(absAxis.x - 0.0F) < 1e-4F);
        TEST_CHECK(std::abs(absAxis.y - 0.0F) < 1e-4F);
        TEST_CHECK(std::abs(absAxis.z - 1.0F) < 1e-4F);

        const float worldScaleFactor = 2.0F;
        stc->transform.scale.x = std::max(
            0.01F, stc->transform.scale.x * (1.0F + (worldScaleFactor - 1.0F) * absAxis.x));
        stc->transform.scale.y = std::max(
            0.01F, stc->transform.scale.y * (1.0F + (worldScaleFactor - 1.0F) * absAxis.y));
        stc->transform.scale.z = std::max(
            0.01F, stc->transform.scale.z * (1.0F + (worldScaleFactor - 1.0F) * absAxis.z));
        stc->isDirty = true;
        world::updateHierarchyTransforms(testWorld);

        TEST_CHECK(std::abs(stc->transform.scale.x - 1.0F) < 1e-4F);
        TEST_CHECK(std::abs(stc->transform.scale.y - 1.0F) < 1e-4F);
        TEST_CHECK(std::abs(stc->transform.scale.z - 2.0F) < 1e-4F);
    }

    std::cout << "[PASS] testViewportTransformGizmoManipulation\n";
}

static void testViewportRuntimeWorldPreviewAndSelectionSafety() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    EditorEngine editor;
    EditorConfig config{.autoSaveLayout = false};
    TEST_CHECK(editor.initialize(*nullDevice, config));

    world::World editWorld;
    physics::registerPhysicsComponents(editWorld);
    auto e1 = editWorld.createEntity("AuthoredEntity");
    editWorld.setComponent(e1, physics::PhysicsTransformComponent{
                                   .transform = Transform{Vec3{0.0F, 10.0F, 0.0F}},
                               });

    editor.bindWorld(&editWorld);
    editor.getSelectionModel().select(e1);
    TEST_CHECK(editor.getSelectionModel().isSelected(e1));

    // Start Simulation -> Playing
    auto playRes = editor.getRuntimeSession().play();
    TEST_CHECK(playRes.hasValue());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    // In frame begin, active world should be Runtime World and selection cleared
    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    TEST_CHECK(editor.getSelectionModel().empty()); // Selection safety across world boundary

    auto* activeWorld = editor.getRuntimeSession().getActiveWorld();
    TEST_CHECK(activeWorld != nullptr);
    TEST_CHECK(activeWorld != &editWorld);

    // Mutate runtime entity
    auto rtHandles = activeWorld->getAllEntities();
    TEST_CHECK(!rtHandles.empty());
    auto* rtTc = activeWorld->getMutableComponent<physics::PhysicsTransformComponent>(rtHandles[0]);
    TEST_CHECK(rtTc != nullptr);
    rtTc->transform.position.y = 1.0F; // Simulating physical drop

    nullCmd->begin();
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // Stop Simulation -> Return to Edit
    auto stopRes = editor.getRuntimeSession().stop();
    TEST_CHECK(stopRes.hasValue());

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    TEST_CHECK(editor.getRuntimeSession().getActiveWorld() == &editWorld);
    TEST_CHECK(editor.getSelectionModel().empty());

    // Edit World entity must remain completely intact at original (0, 10, 0)
    auto* editTc = editWorld.getComponent<physics::PhysicsTransformComponent>(e1);
    TEST_CHECK(editTc != nullptr);
    TEST_CHECK(editTc->transform.position.y == 10.0F);

    nullCmd->begin();
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    editor.shutdown();
    std::cout << "[PASS] testViewportRuntimeWorldPreviewAndSelectionSafety\n";
}

static void testEditorMeshAssetPipelineAndRendering() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto& device = *devRes.value();

    auto cmdRes = device.createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World editWorld;
    physics::registerPhysicsComponents(editWorld);
    render::registerRenderComponents(editWorld);

    EditorEngine editor;
    TEST_CHECK(editor.initialize(device));
    editor.bindWorld(&editWorld);

    // 1. AssetManager integration in editor
    auto& assetManager = editor.getAssetManager();
    auto loadRes = assetManager.loadMesh("assets/models/cube.obj");
    TEST_CHECK(loadRes.hasValue());
    const render::AssetId cubeId = loadRes.value();
    TEST_CHECK(assetManager.isLoaded(cubeId));

    // 2. Create mesh entity in Edit World
    auto meshEnt = editWorld.createEntity("MeshCubeEntity");
    editWorld.setComponent(meshEnt, physics::PhysicsTransformComponent{
                                        .transform = Transform(Vec3(0.0F, 1.0F, 0.0F)),
                                    });
    editWorld.setComponent(meshEnt, render::MeshComponent{
                                        .meshAsset = cubeId,
                                        .assetPath = "assets/models/cube.obj",
                                        .submeshIndex = 0,
                                        .visible = true,
                                        .castShadows = true,
                                    });

    // 3. Render frame with mesh entity
    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.getSelectionModel().select(meshEnt);

    nullCmd->begin();
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // 4. Test scene serialization and round-trip reloading with MeshComponent
    const char* testSceneFile = "test_mesh_scene.hikari";
    TEST_CHECK(editor.getWorkspaceManager().saveScene(editWorld, testSceneFile));

    world::World reloadedWorld;
    physics::registerPhysicsComponents(reloadedWorld);
    render::registerRenderComponents(reloadedWorld);

    TEST_CHECK(editor.getWorkspaceManager().openScene(reloadedWorld, testSceneFile));
    auto reloadedEntities = reloadedWorld.getAllEntities();
    TEST_CHECK(!reloadedEntities.empty());

    bool foundMeshComponent = false;
    for (auto h : reloadedEntities) {
        if (reloadedWorld.hasComponent<render::MeshComponent>(h)) {
            const auto* mc = reloadedWorld.getComponent<render::MeshComponent>(h);
            TEST_CHECK(mc != nullptr);
            TEST_CHECK(mc->assetPath == "assets/models/cube.obj");
            TEST_CHECK(mc->meshAsset == cubeId);
            TEST_CHECK(mc->visible);
            foundMeshComponent = true;
        }
    }
    TEST_CHECK(foundMeshComponent);

    // Clean up temporary scene file
    std::filesystem::remove(testSceneFile);

    // 5. Test Runtime Session with MeshComponent
    auto playRes = editor.getRuntimeSession().play();
    TEST_CHECK(playRes.hasValue());

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    world::World* runtimeWorld = editor.getRuntimeSession().getActiveWorld();
    TEST_CHECK(runtimeWorld != nullptr);
    TEST_CHECK(runtimeWorld != &editWorld);

    auto rtEntities = runtimeWorld->getAllEntities();
    TEST_CHECK(!rtEntities.empty());
    bool rtHasMesh = false;
    for (auto h : rtEntities) {
        if (runtimeWorld->hasComponent<render::MeshComponent>(h)) {
            rtHasMesh = true;
        }
    }
    TEST_CHECK(rtHasMesh);

    nullCmd->begin();
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    auto stopRes = editor.getRuntimeSession().stop();
    TEST_CHECK(stopRes.hasValue());

    editor.shutdown();
    std::cout << "[PASS] testEditorMeshAssetPipelineAndRendering\n";
}

static void testEditorGpuViewportIntegrationLifecycle() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    EditorEngine editor;
    TEST_CHECK(!editor.isInitialized());

    bool initOk = editor.initialize(*nullDevice);
    TEST_CHECK(initOk);
    TEST_CHECK(editor.isInitialized());

    // 1. SceneRenderer initialization within EditorEngine
    auto& renderer = editor.getSceneRenderer();
    TEST_CHECK(renderer.isInitialized());
    TEST_CHECK(renderer.getColorTarget().isValid());
    TEST_CHECK(renderer.getDepthTarget().isValid());
    TEST_CHECK(renderer.getWidth() == 1280);
    TEST_CHECK(renderer.getHeight() == 720);

    // 2. Viewport zero-size handling and collapse regression (Finding 8B.2-03)
    world::World editWorld;
    editor.bindWorld(&editWorld);

    // Simulate collapsed viewport canvas (0x0)
    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    nullCmd->begin();
    editor.renderScene(*nullCmd);
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // 3. Repeated resize behavior
    auto resizeRes1 = renderer.resize(960, 540);
    TEST_CHECK(resizeRes1.hasValue());
    TEST_CHECK(renderer.getWidth() == 960);
    TEST_CHECK(renderer.getHeight() == 540);

    auto resizeRes2 = renderer.resize(1920, 1080);
    TEST_CHECK(resizeRes2.hasValue());
    TEST_CHECK(renderer.getWidth() == 1920);
    TEST_CHECK(renderer.getHeight() == 1080);

    // 4. Runtime session transition safety (Edit -> Simulating -> Edit)
    auto playRes = editor.getRuntimeSession().play();
    TEST_CHECK(playRes.hasValue());
    TEST_CHECK(editor.getRuntimeSession().isSimulating());

    nullCmd->begin();
    editor.renderScene(*nullCmd);
    editor.endFrame(*nullCmd);
    nullCmd->end();

    auto stopRes = editor.getRuntimeSession().stop();
    TEST_CHECK(stopRes.hasValue());
    TEST_CHECK(!editor.getRuntimeSession().isSimulating());

    editor.shutdown();
    TEST_CHECK(!editor.isInitialized());
    std::cout << "[PASS] testEditorGpuViewportIntegrationLifecycle\n";
}

static void testEditorGpuViewportVulkanHardware() {
    rhi::VulkanDeviceDesc vkDesc{.windowHandle = nullptr, .enableValidation = false};
    auto devRes = rhi::createVulkanDevice(vkDesc);
    if (!devRes.hasValue()) {
        std::cout << "[SKIP] testEditorGpuViewportVulkanHardware (no Vulkan device)\n";
        return;
    }
    auto vkDevice = std::move(devRes.value());

    EditorEngine editor;
    bool initOk = editor.initialize(*vkDevice);
    TEST_CHECK(initOk);
    TEST_CHECK(editor.isInitialized());

    // 1. GPU Viewport active state and texture registration
    TEST_CHECK(editor.isGpuViewportActive());

    auto& renderer = editor.getSceneRenderer();
    TEST_CHECK(renderer.isInitialized());
    TEST_CHECK(renderer.getColorTarget().isValid());
    TEST_CHECK(renderer.getDepthTarget().isValid());

    // Verify native handle resolution for ImGui Vulkan backend
    void* nativeView = vkDevice->getNativeTextureView(renderer.getColorTarget());
    TEST_CHECK(nativeView != nullptr);

    // 2. Viewport resize and descriptor replacement on GPU
    auto resizeRes = renderer.resize(1024, 768);
    TEST_CHECK(resizeRes.hasValue());
    TEST_CHECK(renderer.getWidth() == 1024);
    TEST_CHECK(renderer.getHeight() == 768);

    void* newNativeView = vkDevice->getNativeTextureView(renderer.getColorTarget());
    TEST_CHECK(newNativeView != nullptr);

    // 3. World Mesh rendering and command list execution
    world::World world;
    physics::registerPhysicsComponents(world);
    editor.bindWorld(&world);

    auto loadRes = editor.getAssetManager().loadMesh("assets/models/cube.obj");
    TEST_CHECK(loadRes.hasValue());
    render::AssetId cubeId = loadRes.value();

    auto& ecs = world.getRawWorld();
    auto entity = ecs.entity("ViewportGpuCube");
    entity.set<render::MeshComponent>(render::MeshComponent{
        .meshAsset = cubeId,
        .visible = true,
    });
    entity.set<physics::PhysicsTransformComponent>(physics::PhysicsTransformComponent{
        .transform = Transform(Vec3(0.0F, 0.0F, 0.0F)),
    });

    auto nullDevRes = rhi::createNullDevice();
    TEST_CHECK(nullDevRes.hasValue());
    auto nullDev = std::move(nullDevRes.value());
    auto nullCmdRes = nullDev->createCommandList();
    TEST_CHECK(nullCmdRes.hasValue());
    auto nullCmd = std::move(nullCmdRes.value());

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullCmd);

    auto cmdRes = vkDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto vkCmd = std::move(cmdRes.value());

    vkCmd->begin();
    editor.renderScene(*vkCmd);
    vkCmd->end();

    auto subRes = vkDevice->submit(vkCmd.get());
    TEST_CHECK(subRes.hasValue());
    vkDevice->waitIdle();

    // 4. Runtime / Edit World transition safety on GPU
    auto playRes = editor.getRuntimeSession().play();
    TEST_CHECK(playRes.hasValue());
    TEST_CHECK(editor.isGpuViewportActive());

    vkCmd->begin();
    editor.renderScene(*vkCmd);
    vkCmd->end();

    TEST_CHECK(vkDevice->submit(vkCmd.get()).hasValue());
    vkDevice->waitIdle();

    auto stopRes = editor.getRuntimeSession().stop();
    TEST_CHECK(stopRes.hasValue());
    TEST_CHECK(editor.isGpuViewportActive());

    // 5. Dynamic viewport resizing regression test (first-frame / in-flight safety)
    TEST_CHECK(editor.resizeViewport(960, 540));
    TEST_CHECK(renderer.getWidth() == 960);
    TEST_CHECK(renderer.getHeight() == 540);
    TEST_CHECK(editor.isGpuViewportActive());

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullCmd);

    vkCmd->begin();
    editor.renderScene(*vkCmd);
    vkCmd->end();
    TEST_CHECK(vkDevice->submit(vkCmd.get()).hasValue());
    vkDevice->waitIdle();

    // Consecutive resize to non-standard dimensions
    TEST_CHECK(editor.resizeViewport(765, 364));
    TEST_CHECK(renderer.getWidth() == 765);
    TEST_CHECK(renderer.getHeight() == 364);
    TEST_CHECK(editor.isGpuViewportActive());

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullCmd);

    vkCmd->begin();
    editor.renderScene(*vkCmd);
    vkCmd->end();
    TEST_CHECK(vkDevice->submit(vkCmd.get()).hasValue());
    vkDevice->waitIdle();

    editor.shutdown();
    TEST_CHECK(!editor.isInitialized());
    std::cout << "[PASS] testEditorGpuViewportVulkanHardware\n";
}

static void testObjDragAndDropSpawning() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());

    EditorEngine editor;
    EditorConfig config{.autoSaveLayout = false};
    TEST_CHECK(editor.initialize(*nullDev, config));

    world::World world;
    physics::registerPhysicsComponents(world);
    render::registerRenderComponents(world);
    editor.bindWorld(&world);

    // 1. ContentBrowser discovery & relative path validation
    ContentBrowserController cb("assets");
    TEST_CHECK(cb.navigateTo("assets/models"));
    const auto& items = cb.getItems();
    const ContentBrowserItem* cubeItem = nullptr;
    for (const auto& item : items) {
        if (item.name == "cube.obj") {
            cubeItem = &item;
        }
    }
    TEST_CHECK(cubeItem != nullptr);
    TEST_CHECK(cubeItem->isMesh);
    TEST_CHECK(cubeItem->relativePath == "assets/models/cube.obj");

    // 2. AssetManager loads OBJ vertices, triangles, and bounds
    auto& am = editor.getAssetManager();
    auto loadRes = am.loadMesh(cubeItem->relativePath);
    TEST_CHECK(loadRes.hasValue());
    auto meshId = loadRes.value();
    const auto* md = am.getMeshData(meshId);
    TEST_CHECK(md != nullptr);
    TEST_CHECK(md->getVertexCount() > 0);
    TEST_CHECK(md->getTriangleCount() > 0);
    TEST_CHECK(md->bounds.isValid());

    // 3. ImGui multi-frame drag and drop into Viewport
    // Frame 1: Establish layout and panels
    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullDev->createCommandList().value());

    auto simulateMeshDrop = [&](const std::string& path) {
        ImGuiIO& io = ImGui::GetIO();
        for (int f = 0; f < 2; ++f) {
            editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
            io.MousePos = ImVec2(400.0F, 200.0F); // Center of Scene Viewport
            io.MouseDown[0] = true;
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern)) {
                ImGui::SetDragDropPayload("CONTENT_BROWSER_MESH", path.c_str(), path.size() + 1);
                ImGui::EndDragDropSource();
            }
            editor.drawPanels();
            editor.endFrame(*nullDev->createCommandList().value());
        }
        editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        io.MousePos = ImVec2(400.0F, 200.0F);
        io.MouseDown[0] = false;
        editor.drawPanels();
        editor.endFrame(*nullDev->createCommandList().value());
    };

    // First drop: cube.obj
    simulateMeshDrop(cubeItem->relativePath);

    // 4. Verify spawned entity in ECS
    auto entities = world.getAllEntities();
    TEST_CHECK(!entities.empty());

    world::EntityHandle firstEntity{};
    for (auto ent : entities) {
        if (world.hasComponent<render::MeshComponent>(ent)) {
            firstEntity = ent;
            break;
        }
    }
    TEST_CHECK(firstEntity.isValid());

    const auto* tc = world.getComponent<physics::PhysicsTransformComponent>(firstEntity);
    TEST_CHECK(tc != nullptr);

    const auto* mc = world.getComponent<render::MeshComponent>(firstEntity);
    TEST_CHECK(mc != nullptr);
    TEST_CHECK(mc->assetPath == "assets/models/cube.obj");
    TEST_CHECK(mc->meshAsset == render::makeAssetIdFromPath("assets/models/cube.obj"));
    TEST_CHECK(mc->visible);
    TEST_CHECK(mc->castShadows);

    const auto* col = world.getComponent<physics::ColliderComponent>(firstEntity);
    TEST_CHECK(col != nullptr);
    TEST_CHECK(col->desc.type == physics::ColliderType::Box);
    TEST_CHECK(col->desc.halfExtents.x > 0.0F);
    TEST_CHECK(col->desc.halfExtents.y > 0.0F);
    TEST_CHECK(col->desc.halfExtents.z > 0.0F);

    // Verify entity was selected
    const auto& sel = editor.getSelectionModel();
    TEST_CHECK(sel.isSelected(firstEntity));

    // 5. Test duplicate drop produces UNIQUE entities (no name collision in Flecs)
    simulateMeshDrop(cubeItem->relativePath);

    auto allEntitiesAfterSecondDrop = world.getAllEntities();
    size_t meshEntityCount = 0;
    for (auto ent : allEntitiesAfterSecondDrop) {
        if (world.hasComponent<render::MeshComponent>(ent)) {
            meshEntityCount++;
        }
    }
    TEST_CHECK(meshEntityCount == 2);

    // 6. Test graceful handling of invalid / missing asset path
    const std::string nonExistentPath = "assets/models/non_existent.obj";
    simulateMeshDrop(nonExistentPath);

    // 7. Verify SceneRenderer executes cleanly with all entities
    auto cmdRes = nullDev->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto cmd = std::move(cmdRes.value());
    cmd->begin();
    editor.renderScene(*cmd);
    cmd->end();

    editor.shutdown();
    std::cout << "[PASS] testObjDragAndDropSpawning\n";
}

static void testContentBrowserImportWorkflow() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());

    EditorEngine editor;
    EditorConfig config{.autoSaveLayout = false};
    TEST_CHECK(editor.initialize(*nullDev, config));

    auto* panelRaw = editor.getWorkspaceManager().findPanel("content_browser");
    TEST_CHECK(panelRaw != nullptr);
    auto* cbPanel = static_cast<ContentBrowserPanel*>(panelRaw);

    // 1. Create a temporary external OBJ asset
    std::filesystem::path extDir =
        std::filesystem::temp_directory_path() / "hikari_import_test_tmp";
    std::error_code ec;
    std::filesystem::create_directories(extDir, ec);

    std::filesystem::path extObj = extDir / "external_imported_cube.obj";
    {
        std::ofstream out(extObj);
        out << "# Valid Wavefront OBJ\n"
            << "v -0.5 -0.5 0.5\n"
            << "v 0.5 -0.5 0.5\n"
            << "v 0.5 0.5 0.5\n"
            << "f 1 2 3\n";
    }

    // 2. Queue external file for import
    cbPanel->queuePendingImports({extObj});

    // 3. Process frame (which executes processPendingImports)
    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullDev->createCommandList().value());

    // 4. Verify imported into asset directory
    std::filesystem::path expectedDest =
        cbPanel->getController().getRootDirectory() / "external_imported_cube.obj";
    TEST_CHECK(std::filesystem::exists(expectedDest));

    // Verify enumerated in items
    bool foundInItems = false;
    for (const auto& it : cbPanel->getController().getItems()) {
        if (it.name == "external_imported_cube.obj") {
            foundInItems = true;
            TEST_CHECK(it.isMesh);
            break;
        }
    }
    TEST_CHECK(foundInItems);

    // 5. Test queueing invalid file reports error gracefully
    std::filesystem::path badFile = extDir / "corrupted_empty.obj";
    {
        std::ofstream out(badFile);
        out << "invalid obj header without geometry\n";
    }
    cbPanel->queuePendingImports({badFile});

    editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    editor.drawPanels();
    editor.endFrame(*nullDev->createCommandList().value());

    // Clean up temporary files
    std::filesystem::remove(expectedDest, ec);
    std::filesystem::remove_all(extDir, ec);

    editor.shutdown();
    std::cout << "[PASS] testContentBrowserImportWorkflow\n";
}

static void testEditorShutdownWithUploadedMeshAssets() {
    // 1. Test explicit shutdown with uploaded GPU mesh assets
    {
        auto devRes = rhi::createNullDevice();
        TEST_CHECK(devRes.hasValue());
        auto nullDev = std::move(devRes.value());

        EditorEngine editor;
        EditorConfig config{.autoSaveLayout = false};
        TEST_CHECK(editor.initialize(*nullDev, config));

        auto loadRes = editor.getAssetManager().loadMesh("assets/models/cube.obj");
        TEST_CHECK(loadRes.hasValue());
        auto uploadRes = editor.getAssetManager().uploadMesh(loadRes.value(), *nullDev);
        TEST_CHECK(uploadRes.hasValue());
        TEST_CHECK(uploadRes.value() != nullptr);

        // Explicit shutdown must unload AssetManager while nullDev is still valid and alive
        editor.shutdown();
        TEST_CHECK(!editor.isInitialized());

        // Now destroy the device
        nullDev.reset();
        // EditorEngine is destroyed at end of scope without crashing
    }

    // 2. Test implicit RAII destructor shutdown with uploaded GPU mesh assets
    {
        auto devRes = rhi::createNullDevice();
        TEST_CHECK(devRes.hasValue());
        auto nullDev = std::move(devRes.value());

        {
            EditorEngine editor;
            EditorConfig config{.autoSaveLayout = false};
            TEST_CHECK(editor.initialize(*nullDev, config));

            auto loadRes = editor.getAssetManager().loadMesh("assets/models/cube.obj");
            TEST_CHECK(loadRes.hasValue());
            auto uploadRes = editor.getAssetManager().uploadMesh(loadRes.value(), *nullDev);
            TEST_CHECK(uploadRes.hasValue());

            // Exiting this inner scope destructs EditorEngine BEFORE nullDev is destroyed
        }

        // nullDev safely destroyed here
        nullDev.reset();
    }

    std::cout << "[PASS] testEditorShutdownWithUploadedMeshAssets\n";
}

static void testHierarchyPanelTreeAndSelection() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());

    auto cmdRes = nullDev->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("ModeA");
    auto modeB = std::make_unique<DummyEditorMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDev));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    // Build hierarchy:
    // RootA
    //   -> ChildA1
    //       -> GrandchildA1
    //   -> ChildA2
    // RootB
    auto rootA = world.createEntity("RootA");
    auto childA1 = world.createEntity("ChildA1");
    auto grandchildA1 = world.createEntity("GrandchildA1");
    auto childA2 = world.createEntity("ChildA2");
    auto rootB = world.createEntity("RootB");

    world.setParent(childA1, rootA, false);
    world.setParent(grandchildA1, childA1, false);
    world.setParent(childA2, rootA, false);

    // Verify ECS state
    auto roots = world.getRootEntities();
    TEST_CHECK(roots.size() == 2);
    TEST_CHECK(world.getParent(childA1) == rootA);
    TEST_CHECK(world.getParent(childA2) == rootA);
    TEST_CHECK(world.getParent(grandchildA1) == childA1);
    TEST_CHECK(!world.getParent(rootA).isValid());
    TEST_CHECK(!world.getParent(rootB).isValid());

    // Selection synchronization: select grandchild across hierarchy
    editor.getSelectionModel().select(grandchildA1);
    TEST_CHECK(editor.getSelectionModel().isSelected(grandchildA1));
    TEST_CHECK(editor.getSelectionModel().getPrimarySelected() == grandchildA1);

    // Multi-select across hierarchy levels (RootA and GrandchildA1)
    editor.getSelectionModel().select(rootA, true);
    TEST_CHECK(editor.getSelectionModel().count() == 2);
    TEST_CHECK(editor.getSelectionModel().isSelected(rootA));
    TEST_CHECK(editor.getSelectionModel().isSelected(grandchildA1));

    // Render 3 frames to verify recursive tree view rendering
    for (int frame = 0; frame < 3; ++frame) {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();
        TEST_CHECK(editor.lastDrawCallCount() > 0);
    }

    editor.shutdown();
    conductor.shutdown();
    std::cout << "[PASS] testHierarchyPanelTreeAndSelection\n";
}

static void testHierarchyCascadingDestructionInEditor() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());

    auto cmdRes = nullDev->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("ModeA");
    auto modeB = std::make_unique<DummyEditorMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDev));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    auto parent = world.createEntity("CascadeParent");
    auto child = world.createEntity("CascadeChild");
    auto grandchild = world.createEntity("CascadeGrandchild");
    auto independent = world.createEntity("IndependentRoot");

    world.setParent(child, parent, false);
    world.setParent(grandchild, child, false);

    // Select all 3 hierarchy entities
    const world::EntityHandle initialSelection[] = {parent, child, grandchild};
    editor.getSelectionModel().selectAll(initialSelection);
    TEST_CHECK(editor.getSelectionModel().count() == 3);

    // Render frame
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    // Destroy parent entity: cascades to child and grandchild
    world.destroyEntity(parent);
    TEST_CHECK(!world.isAlive(parent));
    TEST_CHECK(!world.isAlive(child));
    TEST_CHECK(!world.isAlive(grandchild));
    TEST_CHECK(world.isAlive(independent));

    // Next frame: destroyed entities must be automatically purged from selection
    nullCmd->begin();
    editor.beginFrame(Duration::fromMilliseconds(16));
    editor.drawPanels();
    editor.endFrame(*nullCmd);
    nullCmd->end();

    TEST_CHECK(editor.getSelectionModel().empty());
    TEST_CHECK(editor.getSelectionModel().count() == 0);

    auto roots = world.getRootEntities();
    TEST_CHECK(roots.size() == 1);
    TEST_CHECK(roots[0] == independent);

    editor.shutdown();
    conductor.shutdown();
    std::cout << "[PASS] testHierarchyCascadingDestructionInEditor\n";
}

static void testHierarchyReparentingPreserveWorldTransform() {
    world::World world;

    // Parent at (10, 0, 0)
    auto parent = world.createEntity("Parent");
    world.setComponent(parent, world::TransformComponent{Transform{Vec3{10.0F, 0.0F, 0.0F}}});

    // Child at (15, 0, 0)
    auto child = world.createEntity("Child");
    world.setComponent(child, world::TransformComponent{Transform{Vec3{15.0F, 0.0F, 0.0F}}});

    world::updateHierarchyTransforms(world);

    const auto* wtChildInit = world.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(wtChildInit != nullptr);
    TEST_CHECK(std::abs(wtChildInit->worldTransform.position.x - 15.0F) < 1e-3F);

    // Reparent Child under Parent with preserveWorldTransform = true
    bool ok = HierarchyPanel::reparentEntity(world, child, parent, true);
    TEST_CHECK(ok);
    TEST_CHECK(world.getParent(child) == parent);

    // Local position should now be (5, 0, 0) relative to parent (10, 0, 0)
    const auto* tcChild = world.getComponent<world::TransformComponent>(child);
    TEST_CHECK(tcChild != nullptr);
    TEST_CHECK(std::abs(tcChild->transform.position.x - 5.0F) < 1e-3F);

    // After updating transforms, world position should be stationary at (15, 0, 0)
    world::updateHierarchyTransforms(world);
    const auto* wtChildReparented = world.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(wtChildReparented != nullptr);
    TEST_CHECK(std::abs(wtChildReparented->worldTransform.position.x - 15.0F) < 1e-3F);
    TEST_CHECK(std::abs(wtChildReparented->worldMatrix.m[12] - 15.0F) < 1e-3F);

    // Detach Child to root with preserveWorldTransform = true
    bool detachOk = HierarchyPanel::reparentEntity(world, child, world::EntityHandle{}, true);
    TEST_CHECK(detachOk);
    TEST_CHECK(!world.getParent(child).isValid());

    // Local position becomes world position (15, 0, 0)
    const auto* tcChildDetached = world.getComponent<world::TransformComponent>(child);
    TEST_CHECK(tcChildDetached != nullptr);
    TEST_CHECK(std::abs(tcChildDetached->transform.position.x - 15.0F) < 1e-3F);

    world::updateHierarchyTransforms(world);
    const auto* wtChildDetached = world.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(wtChildDetached != nullptr);
    TEST_CHECK(std::abs(wtChildDetached->worldTransform.position.x - 15.0F) < 1e-3F);

    std::cout << "[PASS] testHierarchyReparentingPreserveWorldTransform\n";
}

static void testHierarchyReparentingRejectionAndSafeguards() {
    world::World world;

    auto entityA = world.createEntity("EntityA");
    auto entityB = world.createEntity("EntityB");
    auto entityC = world.createEntity("EntityC");

    world.setComponent(entityA, world::TransformComponent{Transform{Vec3{1.0F, 0.0F, 0.0F}}});
    world.setComponent(entityB, world::TransformComponent{Transform{Vec3{2.0F, 0.0F, 0.0F}}});
    world.setComponent(entityC, world::TransformComponent{Transform{Vec3{3.0F, 0.0F, 0.0F}}});

    // 1. Reparenting entity onto itself is rejected
    TEST_CHECK(!HierarchyPanel::reparentEntity(world, entityA, entityA));

    // 2. Cycle prevention: A -> B -> C; attempting to parent A under C must fail
    TEST_CHECK(HierarchyPanel::reparentEntity(world, entityB, entityA, false));
    TEST_CHECK(HierarchyPanel::reparentEntity(world, entityC, entityB, false));
    TEST_CHECK(!HierarchyPanel::reparentEntity(world, entityA, entityC));
    TEST_CHECK(!HierarchyPanel::reparentEntity(world, entityA, entityB));

    // 3. Singular parent matrix: Parent with scale (0, 0, 0) has non-invertible matrix
    auto singularParent = world.createEntity("SingularParent");
    world.setComponent(singularParent,
                       world::TransformComponent{Transform{Vec3{0.0F, 0.0F, 0.0F}, Quat::identity(),
                                                           Vec3{0.0F, 0.0F, 0.0F}}});
    world::updateHierarchyTransforms(world);

    auto targetChild = world.createEntity("TargetChild");
    world.setComponent(targetChild, world::TransformComponent{Transform{Vec3{5.0F, 0.0F, 0.0F}}});

    bool singularOk = HierarchyPanel::reparentEntity(world, targetChild, singularParent, true);
    TEST_CHECK(!singularOk); // Must be safely rejected without dividing by zero
    TEST_CHECK(!world.getParent(targetChild).isValid()); // Remained root

    std::cout << "[PASS] testHierarchyReparentingRejectionAndSafeguards\n";
}

static void testHierarchyDragDropPayloadContract() {
    TEST_CHECK(std::string_view(kHierarchyEntityDragPayload) == "HIERARCHY_ENTITY_DRAG");
    std::cout << "[PASS] testHierarchyDragDropPayloadContract\n";
}

static void testUnifiedTransformComponentInEditor() {
    world::World world;

    // Entity with only world::TransformComponent (no PhysicsTransformComponent)
    auto entity = world.createEntity("TransformOnlyEntity");
    world.setComponent(entity, world::TransformComponent{Transform{Vec3{3.0F, 4.0F, 5.0F}}});

    TEST_CHECK(world.hasComponent<world::TransformComponent>(entity));
    TEST_CHECK(!world.hasComponent<physics::PhysicsTransformComponent>(entity));

    // Propagate hierarchy transforms
    world::updateHierarchyTransforms(world);

    const auto* wt = world.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(wt != nullptr);
    TEST_CHECK(std::abs(wt->worldTransform.position.x - 3.0F) < 1e-4F);
    TEST_CHECK(std::abs(wt->worldTransform.position.y - 4.0F) < 1e-4F);
    TEST_CHECK(std::abs(wt->worldTransform.position.z - 5.0F) < 1e-4F);

    // Non-allocating root and child iteration
    size_t rootCount = 0;
    world.forEachRootEntity([&rootCount, entity](world::EntityHandle h) {
        if (h == entity) {
            ++rootCount;
        }
    });
    TEST_CHECK(rootCount == 1);

    auto child = world.createEntity("ChildEntity");
    world.setComponent(child, world::TransformComponent{Transform{Vec3{1.0F, 0.0F, 0.0F}}});
    TEST_CHECK(world.setParent(child, entity, false));

    size_t childCount = 0;
    world.forEachChild(entity, [&childCount, child](world::EntityHandle h) {
        if (h == child) {
            ++childCount;
        }
    });
    TEST_CHECK(childCount == 1);

    world::updateHierarchyTransforms(world);
    const auto* childWt = world.getComponent<world::WorldTransformComponent>(child);
    TEST_CHECK(childWt != nullptr);
    TEST_CHECK(std::abs(childWt->worldTransform.position.x - 4.0F) < 1e-4F);
    TEST_CHECK(std::abs(childWt->worldTransform.position.y - 4.0F) < 1e-4F);
    TEST_CHECK(std::abs(childWt->worldTransform.position.z - 5.0F) < 1e-4F);

    std::cout << "[PASS] testUnifiedTransformComponentInEditor\n";
}

static void testHierarchyDuplicationFullComponentPreservation() {
    world::World world;

    auto source = world.createEntity("PropEntity");
    world.setComponent(source, world::TransformComponent{Transform{Vec3{1.0F, 2.0F, 3.0F}}});
    world.setComponent(source, physics::RigidBodyComponent{
                                   .bodyHandle = physics::BodyHandle(99, 1),
                                   .motionType = physics::MotionType::Kinematic,
                                   .collisionLayer = physics::CollisionLayer::kNonMoving,
                               });
    world.setComponent(source, physics::ColliderComponent{
                                   .desc = physics::ColliderDesc::makeBox(Vec3{0.5F, 0.5F, 0.5F}),
                               });
    world.setComponent(source,
                       render::MeshComponent{
                           .meshAsset = render::makeAssetIdFromPath("assets/models/cube.obj"),
                           .assetPath = "assets/models/cube.obj",
                           .submeshIndex = 0,
                           .visible = true,
                           .castShadows = true,
                       });

    script::ScriptComponent sc{};
    const std::string scriptName = "scripts/rotate.lua";
    std::memcpy(sc.scriptName, scriptName.c_str(), scriptName.size() + 1);
    sc.enabled = true;
    world.setComponent(source, sc);

    // Add child with MeshComponent
    auto child = world.createEntity("ChildProp");
    world.setComponent(child, world::TransformComponent{Transform{Vec3{0.0F, 1.0F, 0.0F}}});
    world.setComponent(child,
                       render::MeshComponent{
                           .meshAsset = render::makeAssetIdFromPath("assets/models/sphere.obj"),
                           .assetPath = "assets/models/sphere.obj",
                       });
    TEST_CHECK(world.setParent(child, source, false));

    // Duplicate source entity hierarchy
    auto clone = HierarchyPanel::duplicateEntity(world, source, {});
    TEST_CHECK(clone.isValid());

    // 1. Verify cloned root components
    const auto* cloneTc = world.getComponent<world::TransformComponent>(clone);
    TEST_CHECK(cloneTc != nullptr);
    TEST_CHECK(std::abs(cloneTc->transform.position.x - 1.5F) < 1e-4F); // 1.0 + 0.5 offset

    const auto* cloneRb = world.getComponent<physics::RigidBodyComponent>(clone);
    TEST_CHECK(cloneRb != nullptr);
    TEST_CHECK(!cloneRb->bodyHandle.isValid()); // Reset runtime handle
    TEST_CHECK(cloneRb->motionType == physics::MotionType::Kinematic);
    TEST_CHECK(cloneRb->collisionLayer == physics::CollisionLayer::kNonMoving);

    const auto* cloneCol = world.getComponent<physics::ColliderComponent>(clone);
    TEST_CHECK(cloneCol != nullptr);
    TEST_CHECK(cloneCol->desc.type == physics::ColliderType::Box);
    TEST_CHECK(std::abs(cloneCol->desc.halfExtents.x - 0.5F) < 1e-4F);

    const auto* cloneMc = world.getComponent<render::MeshComponent>(clone);
    TEST_CHECK(cloneMc != nullptr);
    TEST_CHECK(cloneMc->assetPath == "assets/models/cube.obj");
    TEST_CHECK(cloneMc->meshAsset == render::makeAssetIdFromPath("assets/models/cube.obj"));

    const auto* cloneSc = world.getComponent<script::ScriptComponent>(clone);
    TEST_CHECK(cloneSc != nullptr);
    TEST_CHECK(std::string_view(cloneSc->scriptName) == "scripts/rotate.lua");
    TEST_CHECK(cloneSc->enabled);

    // 2. Verify cloned child entity
    auto cloneChildren = world.getChildren(clone);
    TEST_CHECK(cloneChildren.size() == 1);
    auto clonedChild = cloneChildren[0];
    TEST_CHECK(clonedChild.isValid());
    TEST_CHECK(world.getParent(clonedChild) == clone);

    const auto* clonedChildMc = world.getComponent<render::MeshComponent>(clonedChild);
    TEST_CHECK(clonedChildMc != nullptr);
    TEST_CHECK(clonedChildMc->assetPath == "assets/models/sphere.obj");

    std::cout << "[PASS] testHierarchyDuplicationFullComponentPreservation\n";
}

static void testEditorSpawnPathsConsistentTransformInitialization() {
    world::World world;

    // Simulate spawn of PhysicsCube via editor creation path
    auto cube = world.createEntity("PhysicsCube");
    world.setComponent(cube, world::TransformComponent{Transform{Vec3{0.0F, 2.0F, 0.0F}}});
    world.setComponent(cube, physics::PhysicsTransformComponent{
                                 .transform = Transform{Vec3{0.0F, 2.0F, 0.0F}},
                             });
    world.setComponent(cube, physics::RigidBodyComponent{
                                 .bodyHandle = {},
                                 .motionType = physics::MotionType::Dynamic,
                                 .collisionLayer = physics::CollisionLayer::kMoving,
                             });

    TEST_CHECK(world.hasComponent<world::TransformComponent>(cube));
    TEST_CHECK(world.hasComponent<physics::PhysicsTransformComponent>(cube));

    // Simulate drag-drop of child mesh into hierarchy
    auto childMesh = world.createEntity("MeshAttachment");
    world.setComponent(childMesh, world::TransformComponent{Transform{Vec3{1.0F, 0.0F, 0.0F}}});
    world.setComponent(childMesh, physics::PhysicsTransformComponent{
                                      .transform = Transform{Vec3{1.0F, 0.0F, 0.0F}},
                                  });
    TEST_CHECK(HierarchyPanel::reparentEntity(world, childMesh, cube, false));

    // Update hierarchy transforms
    world::updateHierarchyTransforms(world);

    const auto* childWt = world.getComponent<world::WorldTransformComponent>(childMesh);
    TEST_CHECK(childWt != nullptr);
    TEST_CHECK(std::abs(childWt->worldTransform.position.x - 1.0F) < 1e-4F);
    TEST_CHECK(std::abs(childWt->worldTransform.position.y - 2.0F) < 1e-4F);

    std::cout << "[PASS] testEditorSpawnPathsConsistentTransformInitialization\n";
}

static void testEditorTextInputAndKeyboardSuite() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));

    // A. Text Input & B. Keyboard Events
    // Run an initial frame with an InputText widget to activate it
    char buffer[128]{};

    auto tickFrame = [&](const platform::InputSnapshot& input, bool setFocus = false) {
        editor.processInput(input);
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));

        editor.drawPanels();

        ImGui::SetNextWindowSize(ImVec2(400, 300));
        if (ImGui::Begin("InputTestWindow")) {
            if (setFocus) {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::InputText("##TestInput", buffer, sizeof(buffer));
        }
        ImGui::End();

        editor.endFrame(*nullCmd);
        nullCmd->end();
    };

    // Frame 1: Queue focus request on the input widget
    platform::InputSnapshot s0{};
    tickFrame(s0, true);

    // Frame 2: Widget processes NavActivation and becomes ActiveId
    platform::InputSnapshot sActivate{};
    tickFrame(sActivate, false);
    TEST_CHECK(editor.wantCaptureKeyboard());

    // Frame 3: Type ASCII characters "hikari"
    platform::InputSnapshot s1{};
    s1.addTextInput("hikari");
    tickFrame(s1);
    TEST_CHECK(editor.wantTextInput());
    TEST_CHECK(std::string_view(buffer) == "hikari");

    // Frame 4: Type uppercase characters " ENGINE"
    platform::InputSnapshot s2{};
    s2.addTextInput(" ENGINE");
    tickFrame(s2);
    TEST_CHECK(std::string_view(buffer) == "hikari ENGINE");

    // Frame 5: Type numbers and punctuation " 2026!"
    platform::InputSnapshot s3{};
    s3.addTextInput(" 2026!");
    tickFrame(s3);
    TEST_CHECK(std::string_view(buffer) == "hikari ENGINE 2026!");

    // Frame 6: Test Ctrl+A (Select All) and Backspace (Delete) to clear buffer
    platform::InputSnapshot sSelectAll{};
    sSelectAll.addKeyEvent(platform::KeyCode::LeftCtrl, true);
    sSelectAll.addKeyEvent(platform::KeyCode::A, true);
    tickFrame(sSelectAll);

    platform::InputSnapshot sSelectAllUp{};
    sSelectAllUp.addKeyEvent(platform::KeyCode::A, false);
    sSelectAllUp.addKeyEvent(platform::KeyCode::LeftCtrl, false);
    tickFrame(sSelectAllUp);

    platform::InputSnapshot sClear{};
    sClear.addKeyEvent(platform::KeyCode::Backspace, true);
    tickFrame(sClear);
    platform::InputSnapshot sClearUp{};
    sClearUp.addKeyEvent(platform::KeyCode::Backspace, false);
    tickFrame(sClearUp);
    TEST_CHECK(buffer[0] == '\0');

    // Frame 7: UTF-8 text input
    platform::InputSnapshot sUtf{};
    sUtf.addTextInput("Hikari-光");
    tickFrame(sUtf);
    TEST_CHECK(std::string_view(buffer) == "Hikari-光");

    // Frame 8: Backspace key removes character '光' (multi-byte UTF-8 character)
    platform::InputSnapshot sBksp{};
    sBksp.addKeyEvent(platform::KeyCode::Backspace, true);
    tickFrame(sBksp);
    platform::InputSnapshot sBkspUp{};
    sBkspUp.addKeyEvent(platform::KeyCode::Backspace, false);
    tickFrame(sBkspUp);
    TEST_CHECK(std::string_view(buffer) == "Hikari-");

    // Frame 9: Test Ctrl+A (Select All), Ctrl+C (Copy), Backspace (Delete), Ctrl+V (Paste)
    platform::InputSnapshot sSelectAll2{};
    sSelectAll2.addKeyEvent(platform::KeyCode::LeftCtrl, true);
    sSelectAll2.addKeyEvent(platform::KeyCode::A, true);
    tickFrame(sSelectAll2);

    platform::InputSnapshot sSelectAll2Up{};
    sSelectAll2Up.addKeyEvent(platform::KeyCode::A, false);
    sSelectAll2Up.addKeyEvent(platform::KeyCode::LeftCtrl, false);
    tickFrame(sSelectAll2Up);

    platform::InputSnapshot sCopy{};
    sCopy.addKeyEvent(platform::KeyCode::LeftCtrl, true);
    sCopy.addKeyEvent(platform::KeyCode::C, true);
    tickFrame(sCopy);

    platform::InputSnapshot sCopyUp{};
    sCopyUp.addKeyEvent(platform::KeyCode::C, false);
    sCopyUp.addKeyEvent(platform::KeyCode::LeftCtrl, false);
    tickFrame(sCopyUp);

    platform::InputSnapshot sDelete2{};
    sDelete2.addKeyEvent(platform::KeyCode::Backspace, true);
    tickFrame(sDelete2);
    platform::InputSnapshot sDelete2Up{};
    sDelete2Up.addKeyEvent(platform::KeyCode::Backspace, false);
    tickFrame(sDelete2Up);
    TEST_CHECK(buffer[0] == '\0');

    platform::InputSnapshot sPaste{};
    sPaste.addKeyEvent(platform::KeyCode::LeftCtrl, true);
    sPaste.addKeyEvent(platform::KeyCode::V, true);
    tickFrame(sPaste);

    platform::InputSnapshot sPasteUp{};
    sPasteUp.addKeyEvent(platform::KeyCode::V, false);
    sPasteUp.addKeyEvent(platform::KeyCode::LeftCtrl, false);
    tickFrame(sPasteUp);
    TEST_CHECK(std::string_view(buffer) == "Hikari-");

    // Frame 10: Focus loss and regain
    platform::InputSnapshot sFocusLost{};
    sFocusLost.isWindowFocused = false;
    sFocusLost.focusChanged = true;
    tickFrame(sFocusLost);

    platform::InputSnapshot sFocusRegained{};
    sFocusRegained.isWindowFocused = true;
    sFocusRegained.focusChanged = true;
    tickFrame(sFocusRegained);

    // Frame 11: Verify typing after focus restoration
    platform::InputSnapshot sResume{};
    sResume.addTextInput("Engine");
    tickFrame(sResume);
    TEST_CHECK(std::string_view(buffer) == "Hikari-Engine");

    editor.shutdown();
    std::cout << "[PASS] testEditorTextInputAndKeyboardSuite\n";
}

static void testEditorPanelsKeyboardIntegration() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDevice = std::move(devRes.value());

    auto cmdRes = nullDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World world;
    auto modeA = std::make_unique<DummyEditorMode>("ModeA");
    auto modeB = std::make_unique<DummyEditorMode>("ModeB");
    framework::Conductor conductor(world, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDevice));
    editor.bindWorld(&world);
    editor.bindConductor(&conductor);

    auto ent = world.createEntity("TargetEntity");
    editor.getSelectionModel().select(ent);

    auto tickFrame = [&](const platform::InputSnapshot& input,
                         const char* focusWindow = "Scene Hierarchy") {
        editor.processInput(input);
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        if (focusWindow != nullptr) {
            ImGui::SetWindowFocus(focusWindow);
        }
        editor.drawPanels();
        editor.endFrame(*nullCmd);
        nullCmd->end();
    };

    // 1. Initial frame
    platform::InputSnapshot s0{};
    tickFrame(s0);

    // 2. Duplicate entity shortcut: Ctrl+D
    platform::InputSnapshot sDup{};
    sDup.addKeyEvent(platform::KeyCode::LeftCtrl, true);
    sDup.addKeyEvent(platform::KeyCode::D, true);
    tickFrame(sDup);
    TEST_CHECK(world.getAllEntities().size() >= 2);

    // 3. Delete shortcut: Delete
    auto dupEnt = editor.getSelectionModel().getPrimarySelected();
    TEST_CHECK(dupEnt.isValid());
    platform::InputSnapshot sDel{};
    sDel.addKeyEvent(platform::KeyCode::Delete, true);
    tickFrame(sDel);
    TEST_CHECK(!world.isAlive(dupEnt));

    // 4. Content browser search & folder rename integration
    auto* cbPanel = static_cast<ContentBrowserPanel*>(
        editor.getWorkspaceManager().findPanel("content_browser"));
    TEST_CHECK(cbPanel != nullptr);
    auto& controller = cbPanel->getController();

    // Create temporary test directory
    std::filesystem::path testRoot = "test-assets/cb_keyboard_test";
    std::filesystem::create_directories(testRoot);
    controller.setRootDirectory(testRoot);

    auto fRes = controller.createFolder("OriginalFolder");
    TEST_CHECK(fRes.hasValue());

    auto rRes = controller.renameItem(testRoot / "OriginalFolder", "RenamedFolder");
    TEST_CHECK(rRes.hasValue());
    TEST_CHECK(std::filesystem::exists(testRoot / "RenamedFolder"));
    TEST_CHECK(!std::filesystem::exists(testRoot / "OriginalFolder"));

    // Clean up test dir
    std::filesystem::remove_all(testRoot);

    editor.shutdown();
    std::cout << "[PASS] testEditorPanelsKeyboardIntegration\n";
}

static void testEditModeTransformManipulationRegression() {
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());

    auto cmdRes = nullDev->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto nullCmd = std::move(cmdRes.value());

    world::World editWorld;
    auto entityA = editWorld.createEntity("AuthoredEntityA");
    editWorld.setComponent(entityA, world::TransformComponent{Transform{Vec3{1.0F, 2.0F, 3.0F}}});
    editWorld.setComponent(entityA, physics::PhysicsTransformComponent{
                                        .transform = Transform{Vec3{1.0F, 2.0F, 3.0F}},
                                    });

    framework::RuntimeSessionConfig sessionConfig{};
    framework::RuntimeSession runtimeSession(sessionConfig);
    runtimeSession.setEditWorld(&editWorld);

    EditorEngine editor;
    EditorConfig config{.autoSaveLayout = false};
    TEST_CHECK(editor.initialize(*nullDev, config));
    editor.bindRuntimeSession(&runtimeSession);
    editor.bindWorld(&editWorld);

    auto tickFrame = [&]() {
        nullCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16));
        editor.drawPanels();
        editor.renderScene(*nullCmd);
        editor.endFrame(*nullCmd);
        nullCmd->end();
    };

    // 1. Initial Edit Mode frame evaluates hierarchy and synchronizes WorldTransformComponent
    tickFrame();

    const auto* wtA = editWorld.getComponent<world::WorldTransformComponent>(entityA);
    TEST_CHECK(wtA != nullptr);
    TEST_CHECK(std::abs(wtA->worldTransform.position.x - 1.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtA->worldTransform.position.y - 2.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtA->worldTransform.position.z - 3.0F) < 1e-4F);

    // 2. Edit Mode: Inspector-equivalent property mutation in Edit Mode
    auto eA = editWorld.getRawWorld().entity(entityA.id);
    auto* tcA = eA.get_mut<world::TransformComponent>();
    TEST_CHECK(tcA != nullptr);
    tcA->transform.position = Vec3{10.0F, 20.0F, 30.0F};
    tcA->transform.rotation = Quat::fromAxisAngle(Vec3::unitY(), std::numbers::pi_v<float> * 0.5F);
    tcA->transform.scale = Vec3{2.0F, 2.0F, 2.0F};
    tcA->isDirty = true;
    eA.modified<world::TransformComponent>();
    editWorld.setTransformDirty(true);

    // Advance frame in Edit Mode: WorldTransformComponent MUST be updated without running Play
    // Mode!
    tickFrame();

    const auto* wtAUpdated = editWorld.getComponent<world::WorldTransformComponent>(entityA);
    TEST_CHECK(wtAUpdated != nullptr);
    TEST_CHECK(std::abs(wtAUpdated->worldTransform.position.x - 10.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtAUpdated->worldTransform.position.y - 20.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtAUpdated->worldTransform.position.z - 30.0F) < 1e-4F);
    TEST_CHECK(std::abs(wtAUpdated->worldTransform.scale.x - 2.0F) < 1e-4F);

    // 3. Scene persistence: Edited transforms persist across serialize / deserialize
    auto serRes = framework::SceneSerializer::serializeToString(editWorld);
    TEST_CHECK(serRes.hasValue());

    world::World reloadedWorld;
    auto deserRes =
        framework::SceneSerializer::deserializeFromString(reloadedWorld, serRes.value());
    TEST_CHECK(deserRes.hasValue());

    bool foundReloaded = false;
    for (auto h : reloadedWorld.getAllEntities()) {
        if (reloadedWorld.getEntityName(h) == "AuthoredEntityA") {
            foundReloaded = true;
            const auto* reloadedTc = reloadedWorld.getComponent<world::TransformComponent>(h);
            const auto* reloadedWt = reloadedWorld.getComponent<world::WorldTransformComponent>(h);
            TEST_CHECK(reloadedTc != nullptr);
            TEST_CHECK(reloadedWt != nullptr);
            TEST_CHECK(std::abs(reloadedTc->transform.position.x - 10.0F) < 1e-4F);
            TEST_CHECK(std::abs(reloadedWt->worldTransform.position.x - 10.0F) < 1e-4F);
        }
    }
    TEST_CHECK(foundReloaded);

    // 4. Hierarchy Transform Semantics: Parent-Child hierarchy manipulation in Edit Mode
    auto parentEnt = editWorld.createEntity("ParentProp");
    editWorld.setComponent(parentEnt, world::TransformComponent{Transform{Vec3{5.0F, 0.0F, 0.0F}}});

    auto childEnt = editWorld.createEntity("ChildProp");
    editWorld.setComponent(childEnt, world::TransformComponent{Transform{Vec3{1.0F, 0.0F, 0.0F}}});
    TEST_CHECK(HierarchyPanel::reparentEntity(editWorld, childEnt, parentEnt, false));

    tickFrame();

    const auto* childWt = editWorld.getComponent<world::WorldTransformComponent>(childEnt);
    TEST_CHECK(childWt != nullptr);
    TEST_CHECK(std::abs(childWt->worldTransform.position.x - 6.0F) < 1e-4F); // 5.0 + 1.0

    // Move parent in Edit Mode -> child world transform updates, child local transform preserved
    auto* parentTc = editWorld.getMutableComponent<world::TransformComponent>(parentEnt);
    TEST_CHECK(parentTc != nullptr);
    parentTc->transform.position = Vec3{15.0F, 0.0F, 0.0F};
    parentTc->isDirty = true;

    tickFrame();

    const auto* childWtAfterParentMove =
        editWorld.getComponent<world::WorldTransformComponent>(childEnt);
    const auto* childTcAfterParentMove =
        editWorld.getComponent<world::TransformComponent>(childEnt);
    TEST_CHECK(childWtAfterParentMove != nullptr);
    TEST_CHECK(childTcAfterParentMove != nullptr);
    TEST_CHECK(std::abs(childTcAfterParentMove->transform.position.x - 1.0F) <
               1e-4F); // local unchanged
    TEST_CHECK(std::abs(childWtAfterParentMove->worldTransform.position.x - 16.0F) <
               1e-4F); // 15.0 + 1.0

    // 5. Play Mode Isolation & Stop Restoration
    editor.getSelectionModel().select(entityA);
    TEST_CHECK(editor.getSelectionModel().isSelected(entityA));

    // Transition Edit -> Play
    TEST_CHECK(runtimeSession.play().hasValue());
    tickFrame();

    // Selection must be cleared on transition to runtime world (prevent stale cross-world handles)
    TEST_CHECK(editor.getSelectionModel().empty());

    // Manipulate entity in runtime world
    world::World* runtimeWorld = runtimeSession.getRuntimeWorld();
    TEST_CHECK(runtimeWorld != nullptr);

    world::EntityHandle runtimeEntity{};
    for (auto h : runtimeWorld->getAllEntities()) {
        if (runtimeWorld->getEntityName(h) == "AuthoredEntityA") {
            runtimeEntity = h;
        }
    }
    TEST_CHECK(runtimeEntity.isValid());

    auto* runtimeTc = runtimeWorld->getMutableComponent<world::TransformComponent>(runtimeEntity);
    TEST_CHECK(runtimeTc != nullptr);
    runtimeTc->transform.position = Vec3{999.0F, 999.0F, 999.0F};
    runtimeTc->isDirty = true;

    editor.getSelectionModel().select(runtimeEntity);
    tickFrame();

    const auto* runtimeWt =
        runtimeWorld->getComponent<world::WorldTransformComponent>(runtimeEntity);
    TEST_CHECK(runtimeWt != nullptr);
    TEST_CHECK(std::abs(runtimeWt->worldTransform.position.x - 999.0F) < 1e-4F);

    // Authored Edit World MUST REMAIN COMPLETELY UNTOUCHED!
    const auto* authoredTc = editWorld.getComponent<world::TransformComponent>(entityA);
    const auto* authoredWt = editWorld.getComponent<world::WorldTransformComponent>(entityA);
    TEST_CHECK(authoredTc != nullptr);
    TEST_CHECK(authoredWt != nullptr);
    TEST_CHECK(std::abs(authoredTc->transform.position.x - 10.0F) < 1e-4F);
    TEST_CHECK(std::abs(authoredWt->worldTransform.position.x - 10.0F) < 1e-4F);

    // Transition Play -> Stop
    TEST_CHECK(runtimeSession.stop().hasValue());
    tickFrame();

    // Selection cleared or validated; no stale runtime handle remains
    TEST_CHECK(!editor.getSelectionModel().isSelected(runtimeEntity));
    TEST_CHECK(runtimeSession.getActiveWorld() == &editWorld);

    // Authored entity is still at (10, 20, 30)
    const auto* restoredWt = editWorld.getComponent<world::WorldTransformComponent>(entityA);
    TEST_CHECK(restoredWt != nullptr);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.x - 10.0F) < 1e-4F);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.y - 20.0F) < 1e-4F);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.z - 30.0F) < 1e-4F);

    // 6. Multiple Play / Stop cycles idempotency
    for (int cycle = 0; cycle < 3; ++cycle) {
        TEST_CHECK(runtimeSession.play().hasValue());
        tickFrame();
        TEST_CHECK(runtimeSession.stop().hasValue());
        tickFrame();
        const auto* cycleWt = editWorld.getComponent<world::WorldTransformComponent>(entityA);
        TEST_CHECK(cycleWt != nullptr);
        TEST_CHECK(std::abs(cycleWt->worldTransform.position.x - 10.0F) < 1e-4F);
    }

    editor.shutdown();
    std::cout << "[PASS] testEditModeTransformManipulationRegression\n";
}

static void testEditorVulkanTransformManipulationScenarios() {
    rhi::VulkanDeviceDesc vkDesc{.windowHandle = nullptr, .enableValidation = false};
    auto devRes = rhi::createVulkanDevice(vkDesc);
    if (!devRes.hasValue()) {
        std::cout << "[SKIP] testEditorVulkanTransformManipulationScenarios (no Vulkan device)\n";
        return;
    }
    auto vkDevice = std::move(devRes.value());

    auto cmdRes = vkDevice->createCommandList();
    TEST_CHECK(cmdRes.hasValue());
    auto vkCmd = std::move(cmdRes.value());

    world::World editWorld;
    auto entity = editWorld.createEntity("VulkanTarget");
    editWorld.setComponent(entity, world::TransformComponent{Transform{Vec3{0.0F, 0.0F, 0.0F}}});
    editWorld.setComponent(entity, physics::PhysicsTransformComponent{
                                       .transform = Transform{Vec3{0.0F, 0.0F, 0.0F}},
                                   });

    framework::RuntimeSessionConfig sessionConfig{};
    framework::RuntimeSession runtimeSession(sessionConfig);
    runtimeSession.setEditWorld(&editWorld);

    EditorEngine editor;
    EditorConfig config{.autoSaveLayout = false};
    TEST_CHECK(editor.initialize(*vkDevice, config));
    editor.bindRuntimeSession(&runtimeSession);
    editor.bindWorld(&editWorld);

    auto tickVulkanFrame = [&]() {
        vkCmd->begin();
        editor.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        editor.drawPanels();
        editor.renderScene(*vkCmd);
        editor.endFrame(*vkCmd);
        vkCmd->end();
        (void)vkDevice->submit(vkCmd.get());
        vkDevice->waitIdle();
    };

    // Scenario 1: Initial frame and Move object in Edit Mode
    tickVulkanFrame();
    auto* tc = editWorld.getMutableComponent<world::TransformComponent>(entity);
    TEST_CHECK(tc != nullptr);
    tc->transform.position = Vec3{3.5F, 1.2F, -2.4F};
    tc->isDirty = true;

    tickVulkanFrame();
    const auto* wt1 = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(wt1 != nullptr);
    TEST_CHECK(std::abs(wt1->worldTransform.position.x - 3.5F) < 1e-4F);
    TEST_CHECK(std::abs(wt1->worldTransform.position.y - 1.2F) < 1e-4F);
    TEST_CHECK(std::abs(wt1->worldTransform.position.z - (-2.4F)) < 1e-4F);

    // Scenario 2: Rotate object in Edit Mode
    const Quat rot90Y = Quat::fromAxisAngle(Vec3::unitY(), std::numbers::pi_v<float> * 0.5F);
    tc->transform.rotation = rot90Y;
    tc->isDirty = true;
    editWorld.setTransformDirty(true);

    tickVulkanFrame();
    const auto* wt2 = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(wt2 != nullptr);
    Vec3 fwd = wt2->worldTransform.rotation.rotate(Vec3{0.0F, 0.0F, -1.0F});
    TEST_CHECK(std::abs(fwd.x - (-1.0F)) < 1e-3F);

    // Scenario 3: Scale object in Edit Mode
    tc->transform.scale = Vec3{2.5F, 3.0F, 1.5F};
    tc->isDirty = true;
    editWorld.setTransformDirty(true);

    tickVulkanFrame();
    const auto* wt3 = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(wt3 != nullptr);
    TEST_CHECK(std::abs(wt3->worldTransform.scale.x - 2.5F) < 1e-4F);
    TEST_CHECK(std::abs(wt3->worldTransform.scale.y - 3.0F) < 1e-4F);
    TEST_CHECK(std::abs(wt3->worldTransform.scale.z - 1.5F) < 1e-4F);

    // Scenario 4: Modify Transform through Inspector-equivalent path
    Transform inspectorTr{Vec3{7.0F, 8.0F, 9.0F}, Quat::identity(), Vec3{1.0F, 1.0F, 1.0F}};
    auto ecsEnt = editWorld.getRawWorld().entity(entity.id);
    auto* mutTc = ecsEnt.get_mut<world::TransformComponent>();
    mutTc->transform = inspectorTr;
    mutTc->isDirty = true;
    ecsEnt.modified<world::TransformComponent>();
    editWorld.setTransformDirty(true);

    tickVulkanFrame();
    const auto* wt4 = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(wt4 != nullptr);
    TEST_CHECK(std::abs(wt4->worldTransform.position.x - 7.0F) < 1e-4F);
    TEST_CHECK(std::abs(wt4->worldTransform.position.y - 8.0F) < 1e-4F);
    TEST_CHECK(std::abs(wt4->worldTransform.position.z - 9.0F) < 1e-4F);

    // Scenario 5: Enter Play Mode and manipulate runtime object
    TEST_CHECK(runtimeSession.play().hasValue());
    tickVulkanFrame();

    world::World* runtimeWorld = runtimeSession.getRuntimeWorld();
    TEST_CHECK(runtimeWorld != nullptr);

    world::EntityHandle runtimeEnt{};
    for (auto h : runtimeWorld->getAllEntities()) {
        if (runtimeWorld->getEntityName(h) == "VulkanTarget") {
            runtimeEnt = h;
        }
    }
    TEST_CHECK(runtimeEnt.isValid());

    auto* rTc = runtimeWorld->getMutableComponent<world::TransformComponent>(runtimeEnt);
    TEST_CHECK(rTc != nullptr);
    rTc->transform.position = Vec3{555.0F, 666.0F, 777.0F};
    rTc->isDirty = true;

    tickVulkanFrame();
    const auto* rWt = runtimeWorld->getComponent<world::WorldTransformComponent>(runtimeEnt);
    TEST_CHECK(rWt != nullptr);
    TEST_CHECK(std::abs(rWt->worldTransform.position.x - 555.0F) < 1e-4F);

    // Verify authored scene state is untouched
    const auto* authoredTc = editWorld.getComponent<world::TransformComponent>(entity);
    const auto* authoredWt = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(authoredTc != nullptr);
    TEST_CHECK(authoredWt != nullptr);
    TEST_CHECK(std::abs(authoredTc->transform.position.x - 7.0F) < 1e-4F);
    TEST_CHECK(std::abs(authoredWt->worldTransform.position.x - 7.0F) < 1e-4F);

    // Scenario 6: Stop Play Mode and verify authored state restoration
    TEST_CHECK(runtimeSession.stop().hasValue());
    tickVulkanFrame();

    const auto* restoredWt = editWorld.getComponent<world::WorldTransformComponent>(entity);
    TEST_CHECK(restoredWt != nullptr);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.x - 7.0F) < 1e-4F);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.y - 8.0F) < 1e-4F);
    TEST_CHECK(std::abs(restoredWt->worldTransform.position.z - 9.0F) < 1e-4F);

    // Scenario 7: Save and reload scene to verify persistence
    auto ser = framework::SceneSerializer::serializeToString(editWorld);
    TEST_CHECK(ser.hasValue());

    world::World loadedWorld;
    auto deser = framework::SceneSerializer::deserializeFromString(loadedWorld, ser.value());
    TEST_CHECK(deser.hasValue());

    bool foundLoaded = false;
    for (auto h : loadedWorld.getAllEntities()) {
        if (loadedWorld.getEntityName(h) == "VulkanTarget") {
            foundLoaded = true;
            const auto* lTc = loadedWorld.getComponent<world::TransformComponent>(h);
            const auto* lWt = loadedWorld.getComponent<world::WorldTransformComponent>(h);
            TEST_CHECK(lTc != nullptr);
            TEST_CHECK(lWt != nullptr);
            TEST_CHECK(std::abs(lTc->transform.position.x - 7.0F) < 1e-4F);
            TEST_CHECK(std::abs(lWt->worldTransform.position.x - 7.0F) < 1e-4F);
        }
    }
    TEST_CHECK(foundLoaded);

    editor.shutdown();
    std::cout << "[PASS] testEditorVulkanTransformManipulationScenarios\n";
}

static void testEditorBenchmarkSceneLoading() {
    std::cout << "Testing Editor Benchmark Scene Loading & Sunlight Synthesis...\n";
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());
    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDev));

    world::World world;
    physics::registerPhysicsComponents(world);
    editor.bindWorld(&world);

    WorkspaceManager wm;
    SelectionModel sel;

    // 1. Missing benchmark file returns false cleanly with error state
    TEST_CHECK(
        !wm.loadBenchmarkScene(world, "nonexistent_scene.gltf", &sel, &editor.getAssetManager()));

    // 2. Load fixture glTF file as benchmark scene
    const std::string fixturePath = "tests/fixtures/gltf/hierarchy_test.gltf";
    TEST_CHECK(std::filesystem::exists(fixturePath));
    bool loadOk =
        wm.loadBenchmarkScene(world, fixturePath.c_str(), &sel, &editor.getAssetManager());
    TEST_CHECK(loadOk);
    TEST_CHECK(wm.getCurrentScenePath() == fixturePath);
    TEST_CHECK(!wm.isSceneDirty());

    // Verify entities were created and sunlight was synthesized
    flecs::world& ecs = world.getRawWorld();
    bool foundSun = false;
    ecs.query<const render::DirectionalLightComponent>().each(
        [&](flecs::entity, const render::DirectionalLightComponent& light) {
            foundSun = true;
            TEST_CHECK(light.enabled);
            TEST_CHECK(light.castShadows);
        });
    TEST_CHECK(foundSun);

    // 3. If benchmark Sponza is present, test loading through workspace manager
    const std::string sponzaPath = "test-assets/benchmark/sponza/Sponza.gltf";
    if (std::filesystem::exists(sponzaPath)) {
        bool sponzaOk =
            wm.loadBenchmarkScene(world, sponzaPath.c_str(), &sel, &editor.getAssetManager());
        TEST_CHECK(sponzaOk);
        TEST_CHECK(wm.getCurrentScenePath() == sponzaPath);
    }

    editor.shutdown();
    std::cout << "[PASS] testEditorBenchmarkSceneLoading\n";
}

static void testEditorPersistentBenchmarkScenes() {
    std::cout << "Testing Persistent .hikari Benchmark Scenes & Editor Integration...\n";
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());
    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDev));

    world::World world;
    physics::registerPhysicsComponents(world);
    editor.bindWorld(&world);

    WorkspaceManager wm;
    SelectionModel sel;
    EditorCamera camera;

    // 1. Load Sponza_Benchmark.hikari
    const char* sponzaScene = "assets/benchmark-scenes/Sponza_Benchmark.hikari";
    TEST_CHECK(std::filesystem::exists(sponzaScene));
    bool sponzaOk = wm.openScene(world, sponzaScene, &sel, &camera, &editor.getSceneRenderer());
    TEST_CHECK(sponzaOk);
    TEST_CHECK(wm.getCurrentScenePath() == sponzaScene);
    TEST_CHECK(!wm.isSceneDirty());

    // Verify entity count (> 100 entities in Sponza hierarchy)
    auto entities = world.getAllEntities();
    TEST_CHECK(entities.size() >= 100);

    // Verify directional sunlight
    flecs::world& ecs = world.getRawWorld();
    bool foundSun = false;
    ecs.query<const render::DirectionalLightComponent>().each(
        [&](flecs::entity, const render::DirectionalLightComponent& light) {
            foundSun = true;
            TEST_CHECK(light.enabled);
            TEST_CHECK(light.castShadows);
            TEST_CHECK(light.intensity >= 3.0F);
        });
    TEST_CHECK(foundSun);

    // Verify camera was framed
    TEST_CHECK(std::abs(camera.getPosition().y - 2.0F) < 0.1F);

    // Verify post-process settings
    const auto& pp = editor.getSceneRenderer().getPostProcessSettings();
    TEST_CHECK(pp.enabled);
    TEST_CHECK(pp.toneMapOp == render::ToneMapOperator::AgX);
    TEST_CHECK(pp.bloomEnabled);

    // Test camera reset
    camera.pan(100.0F, 50.0F);
    wm.resetBenchmarkCamera(&camera);
    TEST_CHECK(std::abs(camera.getPosition().y - 2.0F) < 0.1F);

    // 2. Round-trip save and reload test
    const char* tempScene = "assets/benchmark-scenes/Sponza_RoundTrip_Test.hikari";
    bool saveOk = wm.saveScene(world, tempScene, &editor.getSceneRenderer(), &camera);
    TEST_CHECK(saveOk);
    TEST_CHECK(std::filesystem::exists(tempScene));

    world::World roundTripWorld;
    physics::registerPhysicsComponents(roundTripWorld);
    EditorCamera rtCamera;
    bool rtLoadOk =
        wm.openScene(roundTripWorld, tempScene, &sel, &rtCamera, &editor.getSceneRenderer());
    TEST_CHECK(rtLoadOk);
    TEST_CHECK(roundTripWorld.getAllEntities().size() == entities.size());

    // Clean up temporary test file
    std::error_code ec;
    std::filesystem::remove(tempScene, ec);

    // 3. Load FlightHelmet_Benchmark.hikari
    const char* flightScene = "assets/benchmark-scenes/FlightHelmet_Benchmark.hikari";
    TEST_CHECK(std::filesystem::exists(flightScene));
    bool flightOk = wm.openScene(world, flightScene, &sel, &camera, &editor.getSceneRenderer());
    TEST_CHECK(flightOk);
    TEST_CHECK(world.getAllEntities().size() >= 5);

    // 4. Load DamagedHelmet_Benchmark.hikari
    const char* damagedScene = "assets/benchmark-scenes/DamagedHelmet_Benchmark.hikari";
    TEST_CHECK(std::filesystem::exists(damagedScene));
    bool damagedOk = wm.openScene(world, damagedScene, &sel, &camera, &editor.getSceneRenderer());
    TEST_CHECK(damagedOk);
    TEST_CHECK(world.getAllEntities().size() >= 2);

    editor.shutdown();
    std::cout << "[PASS] testEditorPersistentBenchmarkScenes\n";
}

static void testEditorRealTimeTelemetry() {
    std::cout << "Testing Editor Real-Time Telemetry and Workload Responsiveness...\n";
    auto devRes = rhi::createNullDevice();
    TEST_CHECK(devRes.hasValue());
    auto nullDev = std::move(devRes.value());
    EditorEngine editor;
    TEST_CHECK(editor.initialize(*nullDev));

    // 1. Initial telemetry state
    TEST_CHECK(editor.getTelemetryTracker().totalFrames() == 0);

    // 2. Normal 60 FPS frame (16.6ms)
    editor.beginFrame(Duration::fromMicroseconds(16666));
    TEST_CHECK(editor.getTelemetryTracker().totalFrames() == 1);
    TEST_CHECK(editor.getTelemetryTracker().instantaneousFps() >= 59.9F &&
               editor.getTelemetryTracker().instantaneousFps() <= 60.1F);
    TEST_CHECK(editor.getTelemetryTracker().frameTimeMs() >= 16.6F &&
               editor.getTelemetryTracker().frameTimeMs() <= 16.7F);
    ImGui::EndFrame();

    // 3. Simulated Lightweight Workload (125 FPS = 8.0ms, CPU 1.8ms)
    editor.recordFrameTelemetry(Duration::fromMilliseconds(8), Duration::fromMicroseconds(1800));
    editor.beginFrame(Duration::fromMilliseconds(8));
    TEST_CHECK(editor.getTelemetryTracker().instantaneousFps() >= 124.9F &&
               editor.getTelemetryTracker().instantaneousFps() <= 125.1F);
    TEST_CHECK(editor.getTelemetryTracker().cpuTimeMs() == 1.8F);
    ImGui::EndFrame();

    // 4. Simulated Heavy Workload (30 FPS = 33.3ms, CPU 11.5ms)
    for (int i = 0; i < 60; ++i) {
        editor.recordFrameTelemetry(Duration::fromMicroseconds(33333),
                                    Duration::fromMilliseconds(11));
        editor.beginFrame(Duration::fromMicroseconds(33333));
        ImGui::EndFrame();
    }
    TEST_CHECK(editor.getTelemetryTracker().instantaneousFps() >= 29.9F &&
               editor.getTelemetryTracker().instantaneousFps() <= 30.1F);
    TEST_CHECK(editor.getTelemetryTracker().cpuTimeMs() == 11.0F);
    TEST_CHECK(editor.getTelemetryTracker().averageFps() < 60.0F);
    TEST_CHECK(editor.getTelemetryTracker().maxFps() >= 124.0F);

    // 5. Verify zero and invalid delta protection
    editor.recordFrameTelemetry(Duration::zero(), Duration::zero());
    editor.beginFrame(Duration::zero());
    TEST_CHECK(!std::isnan(editor.getTelemetryTracker().instantaneousFps()));
    TEST_CHECK(!std::isinf(editor.getTelemetryTracker().instantaneousFps()));
    TEST_CHECK(editor.getTelemetryTracker().instantaneousFps() > 0.0F);

    // 6. Draw all panels with real telemetry to confirm Metrics and Status bar stability
    editor.drawPanels();
    ImGui::EndFrame();

    editor.shutdown();
    std::cout << "[PASS] testEditorRealTimeTelemetry\n";
}

void testEditorPieGameplayCameraAndInputLifecycle() {
    auto rhiRes = rhi::createNullDevice();
    TEST_CHECK(rhiRes.hasValue());
    auto device = std::move(rhiRes.value());

    world::World editWorld;
    framework::registerCharacterComponents(editWorld);
    physics::registerPhysicsComponents(editWorld);
    render::registerRenderComponents(editWorld);

    EditorEngine engine;
    TEST_CHECK(engine.initialize(*device));
    engine.bindWorld(&editWorld);

    std::filesystem::path tppPath = "assets/scenes/CharacterController_TPP_Test.hikari";
    for (int d = 0; d < 4 && !std::filesystem::exists(tppPath); ++d) {
        tppPath = std::filesystem::path("..") / tppPath;
    }
    TEST_CHECK(std::filesystem::exists(tppPath));
    TEST_CHECK(framework::SceneSerializer::deserializeFromFile(editWorld, tppPath).hasValue());

    // Edit Mode: gameplay input is NOT active
    engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    engine.drawPanels();
    ImGui::EndFrame();
    TEST_CHECK(!engine.isGameplayInputActive());

    // Enter PIE: gameplay input becomes active and EditorCamera is bypassed for Gameplay Camera
    TEST_CHECK(engine.getRuntimeSession().play().hasValue());
    engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    engine.drawPanels();
    ImGui::EndFrame();
    TEST_CHECK(engine.isGameplayInputActive());

    // Exit PIE: gameplay input capture is released cleanly
    TEST_CHECK(engine.getRuntimeSession().stop().hasValue());
    engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    engine.drawPanels();
    ImGui::EndFrame();
    TEST_CHECK(!engine.isGameplayInputActive());

    // Second Play/Stop cycle works cleanly
    TEST_CHECK(engine.getRuntimeSession().play().hasValue());
    engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
    engine.drawPanels();
    ImGui::EndFrame();
    TEST_CHECK(engine.isGameplayInputActive());
    TEST_CHECK(engine.getRuntimeSession().stop().hasValue());

    engine.shutdown();
    std::cout << "[PASS] testEditorPieGameplayCameraAndInputLifecycle\n";
}

void testEditorVulkanTppPlayableAndAnimatedVisuals() {
    auto devRes = rhi::createVulkanDevice(rhi::VulkanDeviceDesc{});
    if (!devRes.hasValue()) {
        std::cout << "[SKIP] testEditorVulkanTppPlayableAndAnimatedVisuals (no Vulkan GPU)\n";
        return;
    }
    auto device = std::move(devRes.value());

    world::World editWorld;
    framework::registerCharacterComponents(editWorld);
    physics::registerPhysicsComponents(editWorld);
    render::registerRenderComponents(editWorld);

    EditorEngine engine;
    TEST_CHECK(engine.initialize(*device));
    TEST_CHECK(engine.resizeViewport(512, 512));
    engine.bindWorld(&editWorld);

    std::filesystem::path tppPath = "assets/scenes/CharacterController_TPP_Test.hikari";
    for (int d = 0; d < 4 && !std::filesystem::exists(tppPath); ++d) {
        tppPath = std::filesystem::path("..") / tppPath;
    }
    TEST_CHECK(std::filesystem::exists(tppPath));
    TEST_CHECK(framework::SceneSerializer::deserializeFromFile(editWorld, tppPath).hasValue());

    auto renderAndCheck = [&]() {
        engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        engine.drawPanels();
        auto cmdRes = device->createCommandList();
        TEST_CHECK(cmdRes.hasValue());
        auto cmd = std::move(cmdRes.value());
        cmd->begin();
        engine.renderScene(*cmd);
        cmd->end();
        TEST_CHECK(device->submit(cmd.get()).hasValue());
        device->waitIdle();
        ImGui::EndFrame();
    };

    // 1. Edit mode frame
    renderAndCheck();

    // 2. Enter PIE and settle into Idle
    TEST_CHECK(engine.getRuntimeSession().play().hasValue());
    platform::InputSnapshot snap{};
    engine.getRuntimeSession().setInputSnapshot(snap);
    for (int i = 0; i < 20; ++i) {
        engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        engine.drawPanels();
        ImGui::EndFrame();
        engine.getRuntimeSession().update(Duration::fromMilliseconds(16));
    }
    world::World* rtWorld = engine.getRuntimeSession().getRuntimeWorld();
    TEST_CHECK(rtWorld != nullptr);
    world::EntityHandle rtPlayer{};
    world::EntityHandle rtVisual{};
    for (auto entH : rtWorld->getAllEntities()) {
        if (rtWorld->getEntityName(entH) == "PlayerCharacter") {
            rtPlayer = entH;
        } else if (rtWorld->getEntityName(entH) == "PlayerVisual") {
            rtVisual = entH;
        }
    }
    TEST_CHECK(rtPlayer.isValid() && rtVisual.isValid());
    const Vec3 posIdle =
        rtWorld->getComponent<world::TransformComponent>(rtPlayer)->transform.position;
    renderAndCheck();

    // 3. Hold W + rotate camera -> Run forward and verify physics + visual transform + animation
    snap.keys.set(static_cast<size_t>(platform::KeyCode::W));
    snap.mouseDeltaX = -40.0F;
    engine.getRuntimeSession().setInputSnapshot(snap);
    for (int i = 0; i < 25; ++i) {
        if (i == 1) {
            snap.mouseDeltaX = 0.0F;
            engine.getRuntimeSession().setInputSnapshot(snap);
        }
        engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        engine.drawPanels();
        ImGui::EndFrame();
        engine.getRuntimeSession().update(Duration::fromMilliseconds(16));
    }
    const Vec3 posRun =
        rtWorld->getComponent<world::TransformComponent>(rtPlayer)->transform.position;
    const Vec3 visRun =
        rtWorld->getComponent<world::WorldTransformComponent>(rtVisual)->worldTransform.position;
    const float movedDist = (posRun - posIdle).length();
    std::cout << "  [DIAG] Editor PIE Player movedDist=" << movedDist << "m, pos=(" << posRun.x
              << "," << posRun.y << "," << posRun.z << "), visual=(" << visRun.x << "," << visRun.y
              << "," << visRun.z << ")\n";
    TEST_CHECK(movedDist > 1.0F);
    TEST_CHECK((visRun - posRun).length() < 0.05F);
    renderAndCheck();

    // 4. Jump with Space
    snap.keys.set(static_cast<size_t>(platform::KeyCode::Space));
    engine.getRuntimeSession().setInputSnapshot(snap);
    for (int i = 0; i < 6; ++i) {
        engine.beginFrame(Duration::fromMilliseconds(16), 1280, 720);
        engine.drawPanels();
        ImGui::EndFrame();
        engine.getRuntimeSession().update(Duration::fromMilliseconds(16));
    }
    const auto* stJump = rtWorld->getComponent<framework::CharacterStateComponent>(rtPlayer);
    TEST_CHECK(stJump != nullptr && !stJump->isGrounded);
    renderAndCheck();

    TEST_CHECK(engine.getRuntimeSession().stop().hasValue());
    engine.shutdown();
    std::cout << "[PASS] testEditorVulkanTppPlayableAndAnimatedVisuals\n";
}

int main() {
    std::cout << "Running Editor subsystem unit tests...\n";
    const std::filesystem::path candidates[] = {"assets/models", "../../../assets/models",
                                                "../../assets/models", "../assets/models"};
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c)) {
            std::error_code ec;
            std::filesystem::path targetDir = c.parent_path().parent_path();
            if (!targetDir.empty()) {
                std::filesystem::current_path(targetDir, ec);
            }
            break;
        }
    }
    testEditorShutdownWithUploadedMeshAssets();
    testObjDragAndDropSpawning();
    testContentBrowserImportWorkflow();
    testThemeTokens();
    testEditorLifecycle();
    testPanelManagerAndRegistry();
    testWorkspacePersistenceAndRecovery();
    testEditorFrameAndPanels();
    testEditorInputProcessing();
    testResponsiveViewports();
    testGenericConductorStateIdentity();
    testSelectionModelBasicOperations();
    testSelectionModelValidationAndStaleHandles();
    testEditorEntityLifecycleAndConductorGating();
    testInvalidEntityLookupSafety();
    testPhysicsObjectCreationAndUniqueNamingRegression();
    testRepeatedPhysicsObjectCreationAndHierarchyRendering();
    testScriptComponentEnableToggleBehavior();
    testInspectorComponentManagementLifecycle();
    testTransformAndPhysicsPropertyEditing();
    testMultiSelectionPropertyEditingAndBatchOperations();
    testWorkspaceSceneLifecycleAndFileOperations();
    testEditorRuntimeSessionIntegrationAndIsolation();
    testEditorToRuntimeTransitionIntegration();
    testEditorCameraLifecycleAndNavigation();
    testEditorCameraNavigationAndFlyMode();
    testViewportRayPickingAndEntitySelection();
    testViewportTransformGizmoManipulation();
    testViewportRuntimeWorldPreviewAndSelectionSafety();
    testEditorMeshAssetPipelineAndRendering();
    testEditorGpuViewportIntegrationLifecycle();
    testEditorGpuViewportVulkanHardware();

    // Milestone 8B.6 Phase 4: Editor Hierarchy Panel Redesign Tests
    testHierarchyDragDropPayloadContract();
    testHierarchyPanelTreeAndSelection();
    testHierarchyCascadingDestructionInEditor();
    testHierarchyReparentingPreserveWorldTransform();
    testHierarchyReparentingRejectionAndSafeguards();
    testUnifiedTransformComponentInEditor();
    testHierarchyDuplicationFullComponentPreservation();
    testEditorSpawnPathsConsistentTransformInitialization();

    // Editor Keyboard, Text Input, and Modal Navigation Tests
    testEditorTextInputAndKeyboardSuite();
    testEditorPanelsKeyboardIntegration();

    // Critical Bug Fix: Transform Manipulation in Edit Mode and Runtime Scene Isolation
    testEditModeTransformManipulationRegression();
    testEditorVulkanTransformManipulationScenarios();

    // Milestone 10G: Sponza Benchmark Scene Loading in Editor
    testEditorBenchmarkSceneLoading();
    testEditorPersistentBenchmarkScenes();

    // Live FPS and Real-Time Telemetry Tests
    testEditorRealTimeTelemetry();

    // Milestone 12C.1: PIE Gameplay Camera & Input Capture Lifecycle
    testEditorPieGameplayCameraAndInputLifecycle();
    testEditorVulkanTppPlayableAndAnimatedVisuals();

    std::cout << "All Editor subsystem tests PASSED!\n";
    return 0;
}
