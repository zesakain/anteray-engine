/// @file hub_app.cpp
/// @brief Standalone Dear ImGui application controller for Hikari Machine Hub.

#include "hub_app.h"

#include "core/log.h"
#include "platform/host_os.h"
#include "render/image.h"
#include "rhi/command_list.h"
#include "rhi/rhi_device.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <imgui.h>
#include <system_error>

namespace eng::hub {

namespace {

constexpr ImVec4 kAccentBlue{0.20F, 0.54F, 0.96F, 1.00F};
constexpr ImVec4 kAccentCyan{0.28F, 0.78F, 0.98F, 1.00F};
constexpr ImVec4 kStatusGreen{0.22F, 0.82F, 0.48F, 1.00F};
constexpr ImVec4 kStatusAmber{0.96F, 0.70F, 0.22F, 1.00F};
constexpr ImVec4 kStatusRed{0.94F, 0.34F, 0.36F, 1.00F};

std::string formatTimestamp(int64_t unixSeconds) {
    if (unixSeconds <= 0) {
        return "Never";
    }
    const std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &t);
#else
    localtime_r(&t, &tmBuf);
#endif
    char out[32]{};
    if (std::strftime(out, sizeof(out), "%Y-%m-%d %H:%M", &tmBuf) == 0) {
        return std::to_string(unixSeconds);
    }
    return std::string(out);
}

bool secondaryButton(const char* label, const ImVec2& size = ImVec2(0.0F, 0.0F)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15F, 0.19F, 0.27F, 1.00F));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.21F, 0.26F, 0.36F, 1.00F));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12F, 0.15F, 0.22F, 1.00F));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return clicked;
}

bool dangerSubtleButton(const char* label, const ImVec2& size = ImVec2(0.0F, 0.0F)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22F, 0.13F, 0.15F, 1.00F));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.35F, 0.17F, 0.20F, 1.00F));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.28F, 0.12F, 0.15F, 1.00F));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return clicked;
}

void copyStringToBuf(std::string_view src, char* dst, size_t dstSize) {
    if (dst == nullptr || dstSize == 0) {
        return;
    }
    const size_t n = std::min(src.size(), dstSize - 1U);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

int64_t nowUnixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

ImGuiKey mapKeyCode(platform::KeyCode code) {
    using K = platform::KeyCode;
    switch (code) {
    case K::Tab:
        return ImGuiKey_Tab;
    case K::Left:
        return ImGuiKey_LeftArrow;
    case K::Right:
        return ImGuiKey_RightArrow;
    case K::Up:
        return ImGuiKey_UpArrow;
    case K::Down:
        return ImGuiKey_DownArrow;
    case K::PageUp:
        return ImGuiKey_PageUp;
    case K::PageDown:
        return ImGuiKey_PageDown;
    case K::Home:
        return ImGuiKey_Home;
    case K::End:
        return ImGuiKey_End;
    case K::Delete:
        return ImGuiKey_Delete;
    case K::Backspace:
        return ImGuiKey_Backspace;
    case K::Return:
        return ImGuiKey_Enter;
    case K::Escape:
        return ImGuiKey_Escape;
    case K::Space:
        return ImGuiKey_Space;
    case K::A:
        return ImGuiKey_A;
    case K::C:
        return ImGuiKey_C;
    case K::V:
        return ImGuiKey_V;
    case K::X:
        return ImGuiKey_X;
    case K::Z:
        return ImGuiKey_Z;
    default:
        return ImGuiKey_None;
    }
}

} // namespace

HubApp::~HubApp() {
    shutdown();
}

bool HubApp::initialize(rhi::RhiDevice& device, const HubConfig& config) {
    if (initialized_) {
        return true;
    }

    device_ = &device;
    config_ = config;
    recentStoragePath_ = config.recentProjectsPath.empty()
                             ? RecentProjectsStore::defaultStoragePath()
                             : config.recentProjectsPath;

    imguiContext_ = ImGui::CreateContext();
    if (imguiContext_ == nullptr) {
        return false;
    }
    ImGui::SetCurrentContext(imguiContext_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Try system desktop UI font if available, fall back to built-in ProggyClean.
    constexpr const char* kSystemFont = "/usr/share/fonts/noto/NotoSans-Regular.ttf";
    std::error_code ec;
    if (std::filesystem::exists(kSystemFont, ec)) {
        io.Fonts->AddFontFromFileTTF(kSystemFont, 16.0F);
    }

    applyTheme();

    if (!imguiBackend_.initialize(device)) {
        ImGui::DestroyContext(imguiContext_);
        imguiContext_ = nullptr;
        return false;
    }

    copyStringToBuf(config.customEngineExecutable.string(), engineOverrideBuf_.data(),
                    engineOverrideBuf_.size());
    rescanEnvironment();

    // Load Hikari branding logo if available
    if (!engineInfo_.repositoryRoot.empty()) {
        const std::filesystem::path logoPath =
            engineInfo_.repositoryRoot / "assets/textures/branding/hikari_logo.jpg";
        if (std::filesystem::exists(logoPath, ec)) {
            auto imgRes = render::ImageDecoder::decodeFromFile(logoPath.string(), 4, true);
            if (imgRes.hasValue()) {
                auto texRes = render::GpuTexture::create(device, imgRes.value(), false);
                if (texRes.hasValue()) {
                    logoTexture_ = std::move(texRes.value());
                    logoTextureId_ = imguiBackend_.registerTexture(logoTexture_->getTexture(),
                                                                   logoTexture_->getSampler());
                }
            }
        }
    }

    auto loadRes = recents_.load(recentStoragePath_);
    if (!loadRes.hasValue()) {
        setStatus(true, "Failed to load recent projects: " + std::string(loadRes.error().message));
    }

    copyStringToBuf("MyAnterayProject", createProjectNameBuf_.data(), createProjectNameBuf_.size());
    const std::filesystem::path defaultProjectsRoot =
        std::filesystem::current_path(ec) / "projects";
    copyStringToBuf(defaultProjectsRoot.string(), createParentDirBuf_.data(),
                    createParentDirBuf_.size());

    initialized_ = true;
    return true;
}

void HubApp::shutdown() {
    if (!initialized_) {
        return;
    }

    if (benchmarkWorker_.joinable()) {
        benchmarkWorker_.join();
    }

    if (device_ != nullptr) {
        device_->waitIdle();
    }

    if (logoTextureId_ != 0) {
        imguiBackend_.unregisterTexture(logoTextureId_);
        logoTextureId_ = 0;
    }
    logoTexture_.reset();
    imguiBackend_.shutdown();

    if (imguiContext_ != nullptr) {
        ImGui::DestroyContext(imguiContext_);
        imguiContext_ = nullptr;
    }

    device_ = nullptr;
    initialized_ = false;
}

void HubApp::applyTheme() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0F;
    style.ChildRounding = 10.0F;
    style.FrameRounding = 6.0F;
    style.PopupRounding = 8.0F;
    style.ScrollbarRounding = 6.0F;
    style.GrabRounding = 6.0F;
    style.TabRounding = 6.0F;
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 1.0F;
    style.FrameBorderSize = 0.0F;
    style.WindowPadding = ImVec2(18.0F, 18.0F);
    style.FramePadding = ImVec2(12.0F, 7.0F);
    style.ItemSpacing = ImVec2(10.0F, 9.0F);
    style.ScrollbarSize = 10.0F;

    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.055F, 0.070F, 0.098F, 1.00F);
    c[ImGuiCol_ChildBg] = ImVec4(0.082F, 0.102F, 0.145F, 1.00F);
    c[ImGuiCol_PopupBg] = ImVec4(0.086F, 0.106F, 0.150F, 0.98F);
    c[ImGuiCol_Border] = ImVec4(0.165F, 0.205F, 0.290F, 0.85F);
    c[ImGuiCol_Separator] = ImVec4(0.165F, 0.205F, 0.290F, 0.70F);
    c[ImGuiCol_FrameBg] = ImVec4(0.110F, 0.137F, 0.192F, 1.00F);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.145F, 0.180F, 0.250F, 1.00F);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.175F, 0.215F, 0.300F, 1.00F);
    c[ImGuiCol_Button] = ImVec4(0.165F, 0.450F, 0.840F, 1.00F);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.215F, 0.530F, 0.940F, 1.00F);
    c[ImGuiCol_ButtonActive] = ImVec4(0.130F, 0.370F, 0.720F, 1.00F);
    c[ImGuiCol_Header] = ImVec4(0.155F, 0.380F, 0.680F, 0.85F);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.195F, 0.455F, 0.800F, 0.90F);
    c[ImGuiCol_HeaderActive] = ImVec4(0.155F, 0.400F, 0.720F, 1.00F);
    c[ImGuiCol_PlotHistogram] = kAccentCyan;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.060F, 0.075F, 0.105F, 0.60F);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.200F, 0.250F, 0.340F, 0.85F);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.270F, 0.335F, 0.450F, 1.00F);
    c[ImGuiCol_ScrollbarGrabActive] = kAccentBlue;
    c[ImGuiCol_Text] = ImVec4(0.93F, 0.95F, 0.98F, 1.00F);
    c[ImGuiCol_TextDisabled] = ImVec4(0.55F, 0.61F, 0.71F, 1.00F);
}

void HubApp::rescanEnvironment() {
    const std::filesystem::path overridePath(engineOverrideBuf_.data());
    engineInfo_ = EngineLauncher::discover(config_.hubExecutablePath, overridePath);
    if (!engineInfo_.repositoryRoot.empty()) {
        samples_ = SampleCatalog::discoverSamples(engineInfo_.repositoryRoot);
    } else {
        samples_.clear();
    }
    recents_.refreshAvailability();
}

void HubApp::processInput(const platform::InputSnapshot& input) {
    if (!initialized_) {
        return;
    }

    ImGui::SetCurrentContext(imguiContext_);
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(input.mouseX, input.mouseY);
    io.AddMouseButtonEvent(
        0, input.mouseButtons.test(static_cast<size_t>(platform::MouseButton::Left)));
    io.AddMouseButtonEvent(
        1, input.mouseButtons.test(static_cast<size_t>(platform::MouseButton::Right)));
    io.AddMouseButtonEvent(
        2, input.mouseButtons.test(static_cast<size_t>(platform::MouseButton::Middle)));
    io.AddMouseWheelEvent(input.wheelDeltaX, input.wheelDeltaY);

    if (input.textInputLength > 0) {
        io.AddInputCharactersUTF8(input.textInput.data());
    }

    const bool ctrl = input.keys.test(static_cast<size_t>(platform::KeyCode::LeftCtrl)) ||
                      input.keys.test(static_cast<size_t>(platform::KeyCode::RightCtrl));
    const bool shift = input.keys.test(static_cast<size_t>(platform::KeyCode::LeftShift)) ||
                       input.keys.test(static_cast<size_t>(platform::KeyCode::RightShift));
    const bool alt = input.keys.test(static_cast<size_t>(platform::KeyCode::LeftAlt)) ||
                     input.keys.test(static_cast<size_t>(platform::KeyCode::RightAlt));
    io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
    io.AddKeyEvent(ImGuiMod_Shift, shift);
    io.AddKeyEvent(ImGuiMod_Alt, alt);

    for (uint32_t i = 0; i < input.keyEventCount; ++i) {
        const auto& ev = input.keyEvents[i];
        const ImGuiKey ik = mapKeyCode(ev.code);
        if (ik != ImGuiKey_None) {
            io.AddKeyEvent(ik, ev.down);
        }
    }
}

void HubApp::beginFrame(float deltaSeconds, uint32_t width, uint32_t height) {
    if (!initialized_) {
        return;
    }

    ImGui::SetCurrentContext(imguiContext_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize =
        ImVec2(static_cast<float>(std::max(1U, width)), static_cast<float>(std::max(1U, height)));
    io.DisplayFramebufferScale = ImVec2(1.0F, 1.0F);
    io.DeltaTime = std::max(0.0001F, deltaSeconds);
    ImGui::NewFrame();
}

void HubApp::drawUi() {
    if (!initialized_) {
        return;
    }

    ImGui::SetCurrentContext(imguiContext_);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::Begin("AnterayHubRoot", nullptr, kRootFlags);

    pollBenchmarkSetup();

    ImGui::BeginChild("HubSidebar", ImVec2(228.0F, 0.0F), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawSidebar();
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("HubContent", ImVec2(0.0F, 0.0F), false);
    drawStatusBanner();

    switch (activeTab_) {
    case HubTab::Home:
        drawHomeTab();
        break;
    case HubTab::Projects:
        drawProjectsTab();
        break;
    case HubTab::Templates:
        drawTemplatesTab();
        break;
    case HubTab::Samples:
        drawSamplesTab();
        break;
    case HubTab::Settings:
        drawSettingsTab();
        break;
    }
    ImGui::EndChild();

    ImGui::End();
}

void HubApp::endFrame(rhi::RhiCommandList& cmdList) {
    if (!initialized_) {
        return;
    }

    ImGui::SetCurrentContext(imguiContext_);
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData != nullptr && imguiBackend_.isInitialized() && cmdList.isRecording()) {
        imguiBackend_.renderDrawData(drawData, cmdList);
    }
}

void HubApp::drawSidebar() {
    if (logoTextureId_ != 0) {
        const float boxSize = 80.0F;
        const float imgSize = 72.0F;
        const float offsetX = (ImGui::GetContentRegionAvail().x - boxSize) * 0.5F;
        if (offsetX > 0.0F) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offsetX);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.025F, 0.032F, 0.050F, 1.00F));
        ImGui::BeginChild("LogoFrame", ImVec2(boxSize, boxSize), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::SetCursorPos(ImVec2((boxSize - imgSize) * 0.5F, (boxSize - imgSize) * 0.5F));
        // Crop outer black padding of hikari_logo.jpg so the emblem fills the frame cleanly
        ImGui::Image(static_cast<ImTextureID>(logoTextureId_), ImVec2(imgSize, imgSize),
                     ImVec2(0.14F, 0.14F), ImVec2(0.86F, 0.86F));
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::Spacing();
    }

    ImGui::TextColored(kAccentCyan, "ANTERAY HUB");
    ImGui::TextDisabled("Engine v%s", kCurrentEngineVersion.data());
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    auto navButton = [&](const char* label, HubTab tab) {
        const bool selected = (activeTab_ == tab);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.165F, 0.450F, 0.840F, 0.95F));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.215F, 0.530F, 0.940F, 1.00F));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.105F, 0.130F, 0.185F, 1.00F));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.150F, 0.185F, 0.260F, 1.00F));
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.08F, 0.50F));
        if (ImGui::Button(label, ImVec2(-1.0F, 38.0F))) {
            activeTab_ = tab;
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    };

    navButton("  Home", HubTab::Home);
    navButton("  Projects", HubTab::Projects);
    navButton("  Templates", HubTab::Templates);
    navButton("  Samples", HubTab::Samples);
    navButton("  Settings", HubTab::Settings);

    const float footerHeight = 84.0F;
    const float remaining = ImGui::GetContentRegionAvail().y - footerHeight;
    if (remaining > 8.0F) {
        ImGui::Dummy(ImVec2(0.0F, remaining));
    } else {
        ImGui::Spacing();
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0F, 10.0F));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.065F, 0.082F, 0.118F, 1.00F));
    ImGui::BeginChild("EngineStatusBox", ImVec2(-1.0F, 0.0F),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextDisabled("ENGINE STATUS");
    if (engineInfo_.available) {
        ImGui::TextColored(kStatusGreen, "Ready (%s)", engineInfo_.buildFlavor.c_str());
        ImGui::TextDisabled("%s", engineInfo_.executablePath.filename().string().c_str());
    } else {
        ImGui::TextColored(kStatusAmber, "Editor Unavailable");
        ImGui::TextDisabled("Configure in Settings");
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void HubApp::drawStatusBanner() {
    if (statusMessage_.empty()) {
        return;
    }
    const ImVec4 bg =
        statusIsError_ ? ImVec4(0.32F, 0.10F, 0.12F, 0.95F) : ImVec4(0.09F, 0.25F, 0.18F, 0.95F);
    const ImVec4 border = statusIsError_ ? kStatusRed : kStatusGreen;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("StatusBanner", ImVec2(0.0F, 0.0F),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float availW = ImGui::GetContentRegionAvail().x;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(120.0F, availW - 92.0F));
    ImGui::TextUnformatted(statusMessage_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::SameLine(std::max(120.0F, availW - 76.0F));
    if (secondaryButton("Dismiss", ImVec2(76.0F, 0.0F))) {
        statusMessage_.clear();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::Spacing();
}

void HubApp::drawHomeTab() {
    ImGui::TextColored(kAccentCyan, "Welcome to ANTERAY Hub");
    ImGui::TextDisabled("Create, validate, and launch ANTERAY ENGINE projects and benchmarks.");
    ImGui::Spacing();

    if (ImGui::Button("Create New Project", ImVec2(190.0F, 38.0F))) {
        activeTab_ = HubTab::Templates;
    }
    ImGui::SameLine();
    if (secondaryButton("Open Existing Project", ImVec2(190.0F, 38.0F))) {
        activeTab_ = HubTab::Projects;
    }
    ImGui::SameLine();
    if (secondaryButton("Browse Samples", ImVec2(170.0F, 38.0F))) {
        activeTab_ = HubTab::Samples;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Recent Projects (%zu)", recents_.entries().size());
    ImGui::Spacing();
    if (recents_.entries().empty()) {
        ImGui::BeginChild("EmptyRecents", ImVec2(0.0F, 0.0F),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextDisabled("No recent projects yet.");
        ImGui::TextWrapped("Create a new project from the Templates tab or open an existing "
                           "project directory in the Projects tab.");
        ImGui::EndChild();
        return;
    }

    const size_t maxHome = std::min<size_t>(recents_.entries().size(), 5U);
    for (size_t i = 0; i < maxHome; ++i) {
        const auto& entry = recents_.entries()[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginChild("HomeRecentCard", ImVec2(0.0F, 0.0F),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::Text("%s", entry.projectName.empty() ? "(Unnamed)" : entry.projectName.c_str());
        ImGui::SameLine();
        if (!entry.existsOnDisk) {
            ImGui::TextColored(kStatusRed, "Missing");
        } else {
            ImGui::TextColored(kStatusGreen, "Available");
        }
        ImGui::TextDisabled("%s  |  Engine %s", entry.projectDirectory.string().c_str(),
                            entry.engineVersion.empty() ? "unspecified"
                                                        : entry.engineVersion.c_str());
        ImGui::Spacing();
        ImGui::BeginDisabled(!entry.existsOnDisk || !engineInfo_.available);
        if (ImGui::SmallButton("Open in Editor")) {
            openProjectDirectory(entry.projectDirectory, true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (secondaryButton("Validate")) {
            activeReport_ = validateProjectDirectory(entry.projectDirectory);
            activeTab_ = HubTab::Projects;
        }
        ImGui::EndChild();
        ImGui::PopID();
    }
}

void HubApp::drawProjectsTab() {
    ImGui::TextColored(kAccentCyan, "Projects");
    ImGui::TextDisabled("Validate existing project directories or launch recent workspaces.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Open Existing Project Directory");
    const float btnValidateW = 132.0F;
    const float btnOpenW = 112.0F;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float inputW = std::max(160.0F, ImGui::GetContentRegionAvail().x - btnValidateW -
                                              btnOpenW - spacing * 2.0F);
    ImGui::SetNextItemWidth(inputW);
    ImGui::InputText("##OpenProjectDir", openProjectPathBuf_.data(), openProjectPathBuf_.size());
    ImGui::SameLine();
    if (secondaryButton("Validate & Add", ImVec2(btnValidateW, 0.0F))) {
        openProjectDirectory(openProjectPathBuf_.data(), false);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!engineInfo_.available);
    if (ImGui::Button("Open Editor", ImVec2(btnOpenW, 0.0F))) {
        openProjectDirectory(openProjectPathBuf_.data(), true);
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Recent Projects (%zu)", recents_.entries().size());
    ImGui::Spacing();
    std::filesystem::path toRemove{};
    if (recents_.entries().empty()) {
        ImGui::TextDisabled("No recent projects recorded.");
    } else {
        for (size_t i = 0; i < recents_.entries().size(); ++i) {
            const auto& entry = recents_.entries()[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginChild("ProjectRow", ImVec2(0.0F, 0.0F),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::Text("%s", entry.projectName.c_str());
            ImGui::SameLine();
            if (!entry.existsOnDisk) {
                ImGui::TextColored(kStatusRed, "Missing on disk");
            } else {
                ImGui::TextColored(kStatusGreen, "Available");
            }
            ImGui::TextDisabled("%s", entry.projectDirectory.string().c_str());
            ImGui::TextDisabled("Engine %s  |  Opened %s",
                                entry.engineVersion.empty() ? "unspecified"
                                                            : entry.engineVersion.c_str(),
                                formatTimestamp(entry.lastOpenedTimestamp).c_str());
            ImGui::Spacing();

            ImGui::BeginDisabled(!entry.existsOnDisk || !engineInfo_.available);
            if (ImGui::SmallButton("Open in Editor")) {
                openProjectDirectory(entry.projectDirectory, true);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (secondaryButton("Validate")) {
                activeReport_ = validateProjectDirectory(entry.projectDirectory);
            }
            ImGui::SameLine();
            if (dangerSubtleButton("Remove")) {
                toRemove = entry.projectDirectory;
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
    }

    if (!toRemove.empty()) {
        if (recents_.remove(toRemove)) {
            (void)recents_.saveAtomic(recentStoragePath_);
            setStatus(false, "Removed project from recent list (files on disk were not deleted).");
        }
    }

    if (activeReport_.has_value()) {
        ImGui::Spacing();
        drawValidationReport(*activeReport_);
    }
}

void HubApp::drawValidationReport(const ProjectValidationReport& report) {
    ImGui::BeginChild("ValidationReport", ImVec2(0.0F, 0.0F),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::Text("Validation Report: %s", report.projectDirectory.string().c_str());
    ImGui::SameLine();
    if (report.status == ProjectValidationStatus::Valid) {
        ImGui::TextColored(kStatusGreen, "[VALID]");
    } else if (report.status == ProjectValidationStatus::ValidWithWarnings) {
        ImGui::TextColored(kStatusAmber, "[VALID WITH WARNINGS]");
    } else {
        ImGui::TextColored(kStatusRed, "[INVALID]");
    }
    ImGui::Separator();
    ImGui::Spacing();

    if (report.issues.empty()) {
        ImGui::TextColored(kStatusGreen,
                           "All manifest, directory, and startup scene checks passed.");
    } else {
        for (const auto& issue : report.issues) {
            const ImVec4 col =
                (issue.severity == ValidationIssueSeverity::Error) ? kStatusRed : kStatusAmber;
            ImGui::TextColored(col, "[%s] %s", issue.code.c_str(), issue.message.c_str());
        }
    }
    ImGui::EndChild();
}

void HubApp::drawTemplatesTab() {
    ImGui::TextColored(kAccentCyan, "Create New Project from Template");
    ImGui::TextDisabled("Select a starter template and configure your new workspace.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const auto& templates = TemplateRegistry::builtinTemplates();
    if (selectedTemplateIndex_ >= templates.size()) {
        selectedTemplateIndex_ = 0;
    }

    ImGui::BeginChild("TemplateList", ImVec2(270.0F, 260.0F), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < templates.size(); ++i) {
        const auto& tmpl = templates[i];
        const bool selected = (i == selectedTemplateIndex_);
        std::string label = tmpl.name + "  (" + tmpl.category + ")";
        if (ImGui::Selectable(label.c_str(), selected, 0, ImVec2(0.0F, 28.0F))) {
            selectedTemplateIndex_ = i;
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    const auto& activeTmpl = templates[selectedTemplateIndex_];
    ImGui::BeginChild("TemplateDetails", ImVec2(0.0F, 260.0F), ImGuiChildFlags_Borders);
    ImGui::TextColored(kAccentCyan, "%s", activeTmpl.name.c_str());
    ImGui::TextWrapped("%s", activeTmpl.description.c_str());
    ImGui::Spacing();
    ImGui::TextDisabled("Startup Scene: %s", activeTmpl.defaultStartupScene.empty()
                                                 ? "(None - opens empty scene)"
                                                 : activeTmpl.defaultStartupScene.c_str());
    ImGui::Spacing();
    ImGui::Text("Verified Capabilities:");
    for (const auto& cap : activeTmpl.capabilities) {
        ImGui::BulletText("%s", cap.c_str());
    }
    ImGui::Spacing();
    ImGui::Text("Requirements:");
    for (const auto& req : activeTmpl.requirements) {
        ImGui::BulletText("%s", req.c_str());
    }
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::BeginChild("CreateProjectForm", ImVec2(0.0F, 0.0F),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::Text("Project Configuration");
    ImGui::Spacing();
    ImGui::SetNextItemWidth(-160.0F);
    ImGui::InputText("Project Name", createProjectNameBuf_.data(), createProjectNameBuf_.size());
    ImGui::SetNextItemWidth(-160.0F);
    ImGui::InputText("Parent Directory", createParentDirBuf_.data(), createParentDirBuf_.size());

    const auto nameCheck = validateProjectName(createProjectNameBuf_.data());
    const std::filesystem::path previewTarget =
        std::filesystem::path(createParentDirBuf_.data()) / createProjectNameBuf_.data();
    std::error_code ec;
    const bool targetExists = std::filesystem::exists(previewTarget, ec);

    ImGui::TextDisabled("Target Location: %s", previewTarget.string().c_str());
    if (!nameCheck.hasValue()) {
        ImGui::TextColored(kStatusRed, "Invalid name: %s",
                           std::string(nameCheck.error().message).c_str());
    } else if (targetExists) {
        ImGui::TextColored(kStatusRed, "Target directory already exists (will not overwrite).");
    }

    const bool canCreate = nameCheck.hasValue() && !targetExists;
    ImGui::Spacing();
    ImGui::BeginDisabled(!canCreate);
    if (secondaryButton("Create Project", ImVec2(160.0F, 36.0F))) {
        std::filesystem::create_directories(createParentDirBuf_.data(), ec);
        ProjectCreateRequest req{
            .projectName = createProjectNameBuf_.data(),
            .parentDirectory = createParentDirBuf_.data(),
            .templateId = activeTmpl.id,
            .repositoryRoot = engineInfo_.repositoryRoot,
        };
        auto res = TemplateRegistry::createProjectFromBuiltin(req);
        if (res.hasValue()) {
            openProjectDirectory(res.value().projectDirectory, false);
            setStatus(false, "Created project '" + res.value().metadata.projectName + "' at " +
                                 res.value().projectDirectory.string());
        } else {
            setStatus(true, "Project creation failed: " + std::string(res.error().message));
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!engineInfo_.available);
    if (ImGui::Button("Create & Open in Editor", ImVec2(210.0F, 36.0F))) {
        std::filesystem::create_directories(createParentDirBuf_.data(), ec);
        ProjectCreateRequest req{
            .projectName = createProjectNameBuf_.data(),
            .parentDirectory = createParentDirBuf_.data(),
            .templateId = activeTmpl.id,
            .repositoryRoot = engineInfo_.repositoryRoot,
        };
        auto res = TemplateRegistry::createProjectFromBuiltin(req);
        if (res.hasValue()) {
            openProjectDirectory(res.value().projectDirectory, true);
        } else {
            setStatus(true, "Project creation failed: " + std::string(res.error().message));
        }
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    ImGui::EndChild();
}

void HubApp::drawSamplesTab() {
    const std::filesystem::path setupScript =
        engineInfo_.repositoryRoot / "tools" / "setup_benchmark_scenes.py";
    std::error_code ec;
    const bool hasSetupScript =
        !engineInfo_.repositoryRoot.empty() && std::filesystem::is_regular_file(setupScript, ec);
    const bool isBusy = benchmarkSetupRunning_.load();

    bool anyMissingDownloadable = false;
    for (const auto& s : samples_) {
        if (s.downloadable && !s.canOpenInEditor) {
            anyMissingDownloadable = true;
            break;
        }
    }

    ImGui::TextColored(kAccentCyan, "Benchmark & Sample Library");
    if (hasSetupScript && anyMissingDownloadable) {
        const float btnW = 240.0F;
        ImGui::SameLine(std::max(260.0F, ImGui::GetContentRegionAvail().x - btnW));
        ImGui::BeginDisabled(isBusy);
        if (ImGui::Button("Download & Generate All", ImVec2(btnW, 30.0F))) {
            startBenchmarkSetup("all");
        }
        ImGui::EndDisabled();
    }
    ImGui::TextDisabled("Cataloged from repository/package assets without duplicating large "
                        "datasets into projects.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (isBusy) {
        ImGui::BeginChild("BenchmarkProgress", ImVec2(0.0F, 0.0F),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextColored(kStatusAmber, "Downloading & generating '%s'... Please wait.",
                           benchmarkSetupActiveScene_.c_str());
        ImGui::ProgressBar(-1.0F * static_cast<float>(ImGui::GetTime()), ImVec2(-1.0F, 6.0F), "");
        ImGui::EndChild();
        ImGui::Spacing();
    }

    if (samples_.empty()) {
        ImGui::TextDisabled(
            "No repository/asset root detected. Configure Engine/Repo path in Settings.");
        return;
    }

    for (size_t i = 0; i < samples_.size(); ++i) {
        const auto& sample = samples_[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginChild("SampleCard", ImVec2(0.0F, 0.0F),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextColored(kAccentCyan, "%s", sample.name.c_str());
        ImGui::SameLine();
        if (sample.canOpenInEditor) {
            ImGui::TextColored(kStatusGreen, "Ready  |  %s",
                               SampleCatalog::formatByteSize(sample.measuredDiskBytes).c_str());
        } else {
            ImGui::TextColored(kStatusRed, "Missing Assets");
        }
        ImGui::TextWrapped("%s", sample.purpose.c_str());
        ImGui::TextDisabled("Scene: %s", sample.sceneRelativePath.c_str());
        ImGui::TextDisabled("Note: %s", sample.knownLimitations.c_str());
        ImGui::Spacing();

        ImGui::BeginDisabled(!sample.canOpenInEditor || !engineInfo_.available);
        if (ImGui::SmallButton("Open Sample in Editor")) {
            launchSampleInEditor(sample);
        }
        ImGui::EndDisabled();

        if (sample.downloadable && !sample.canOpenInEditor && hasSetupScript) {
            ImGui::SameLine();
            ImGui::BeginDisabled(isBusy);
            if (secondaryButton("Download & Generate")) {
                startBenchmarkSetup(sample.id);
            }
            ImGui::EndDisabled();
        }
        ImGui::EndChild();
        ImGui::PopID();
    }
}

void HubApp::drawSettingsTab() {
    ImGui::Text("Hub Settings & Engine Discovery");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginChild("SettingsPanel", ImVec2(0.0F, 0.0F), true);
    ImGui::Text("Detected Engine Executable:");
    ImGui::TextDisabled("%s", engineInfo_.available ? engineInfo_.executablePath.string().c_str()
                                                    : "(Not found)");
    ImGui::Text("Build Flavor: %s | Version: %s",
                engineInfo_.buildFlavor.empty() ? "unknown" : engineInfo_.buildFlavor.c_str(),
                engineInfo_.engineVersion.c_str());
    ImGui::Text("Repository Root: %s", engineInfo_.repositoryRoot.empty()
                                           ? "(Not detected)"
                                           : engineInfo_.repositoryRoot.string().c_str());
    ImGui::Text("Recent Projects Store: %s", recentStoragePath_.string().c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::InputText("Custom Engine Executable Override", engineOverrideBuf_.data(),
                     engineOverrideBuf_.size());
    if (ImGui::Button("Rescan Engine & Samples", ImVec2(220.0F, 34.0F))) {
        rescanEnvironment();
        setStatus(!engineInfo_.available,
                  engineInfo_.available
                      ? "Discovered ANTERAY executable: " + engineInfo_.executablePath.string()
                      : "Could not locate ANTERAY executable.");
    }
    ImGui::EndChild();
}

void HubApp::openProjectDirectory(const std::filesystem::path& projectDir, bool launchInEditor) {
    ProjectValidationReport report = validateProjectDirectory(projectDir);
    activeReport_ = report;

    if (!report.isValid() || !report.metadata.has_value()) {
        setStatus(true, "Project validation failed for: " + projectDir.string());
        activeTab_ = HubTab::Projects;
        return;
    }

    RecentProjectEntry entry{};
    entry.projectName = report.metadata->projectName;
    entry.projectDirectory = projectDir;
    entry.manifestPath = report.manifestPath;
    entry.lastOpenedTimestamp = nowUnixSeconds();
    entry.engineVersion = report.metadata->engineVersion;
    entry.existsOnDisk = true;
    recents_.upsert(std::move(entry));
    (void)recents_.saveAtomic(recentStoragePath_);

    if (launchInEditor) {
        launchProjectInEditor(projectDir, *report.metadata);
    } else {
        setStatus(false, "Validated and added project '" + report.metadata->projectName + "'.");
    }
}

void HubApp::launchProjectInEditor(const std::filesystem::path& projectDir,
                                   const ProjectMetadata& metadata) {
    if (!engineInfo_.available) {
        setStatus(true, "Cannot launch Editor: ANTERAY executable not found.");
        return;
    }
    const auto args = EngineLauncher::buildProjectLaunchArgs(projectDir, metadata);
    const std::filesystem::path workDir =
        engineInfo_.repositoryRoot.empty() ? projectDir : engineInfo_.repositoryRoot;
    auto launchRes = EngineLauncher::launchDetached(engineInfo_.executablePath, args, workDir);
    if (launchRes.hasValue()) {
        setStatus(false, "Launched ANTERAY Editor (PID " + std::to_string(launchRes.value()) +
                             ") for '" + metadata.projectName + "'.");
    } else {
        setStatus(true, "Failed to launch Editor: " + std::string(launchRes.error().message));
    }
}

void HubApp::launchSampleInEditor(const SampleEntry& sample) {
    if (!engineInfo_.available || engineInfo_.repositoryRoot.empty()) {
        setStatus(true, "Cannot launch sample: ANTERAY executable or repository root unavailable.");
        return;
    }
    const std::filesystem::path sceneAbs = engineInfo_.repositoryRoot / sample.sceneRelativePath;
    const auto args = EngineLauncher::buildSceneLaunchArgs(sceneAbs);
    auto launchRes = EngineLauncher::launchDetached(engineInfo_.executablePath, args,
                                                    engineInfo_.repositoryRoot);
    if (launchRes.hasValue()) {
        setStatus(false, "Launched sample '" + sample.name + "' in ANTERAY Editor (PID " +
                             std::to_string(launchRes.value()) + ").");
    } else {
        setStatus(true, "Failed to launch sample: " + std::string(launchRes.error().message));
    }
}

void HubApp::startBenchmarkSetup(std::string sceneId) {
    if (benchmarkSetupRunning_.load()) {
        return;
    }
    if (engineInfo_.repositoryRoot.empty()) {
        setStatus(true, "Cannot setup benchmark: repository/asset root not detected.");
        return;
    }

    const std::filesystem::path setupScript =
        engineInfo_.repositoryRoot / "tools" / "setup_benchmark_scenes.py";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(setupScript, ec)) {
        setStatus(true, "Missing benchmark setup script: " + setupScript.string());
        return;
    }

    auto pythonExe = platform::host::findExecutableInPath("python3");
    if (!pythonExe.has_value()) {
        pythonExe = platform::host::findExecutableInPath("python");
    }
    if (!pythonExe.has_value()) {
        setStatus(true, "Python 3 not found in PATH. Install Python 3 to download benchmarks.");
        return;
    }

    const std::string genName = std::string("generate_benchmark_scenes") +
                                std::string(platform::host::getExecutableExtension());
    std::filesystem::path generatorExe;
    if (engineInfo_.available && !engineInfo_.executablePath.empty()) {
        const auto sibling = engineInfo_.executablePath.parent_path() / genName;
        if (std::filesystem::is_regular_file(sibling, ec)) {
            generatorExe = sibling;
        }
    }
    if (generatorExe.empty() && !config_.hubExecutablePath.empty()) {
        const auto hubSibling = config_.hubExecutablePath.parent_path() / genName;
        if (std::filesystem::is_regular_file(hubSibling, ec)) {
            generatorExe = hubSibling;
        }
    }

    if (benchmarkWorker_.joinable()) {
        benchmarkWorker_.join();
    }

    benchmarkSetupActiveScene_ = sceneId;
    benchmarkSetupRunning_.store(true);
    benchmarkSetupCompleted_.store(false);
    setStatus(false, "Downloading and generating benchmark scene '" + sceneId + "'...");

    const std::string pyStr = pythonExe->string();
    const std::string scriptStr = setupScript.string();
    const std::string rootStr = engineInfo_.repositoryRoot.string();
    const std::string genStr = generatorExe.string();

    benchmarkWorker_ = std::thread([this, sceneId, pyStr, scriptStr, rootStr, genStr]() {
        std::string cmd = "\"" + pyStr + "\" \"" + scriptStr + "\" --root \"" + rootStr +
                          "\" --scene \"" + sceneId + "\"";
        if (!genStr.empty()) {
            cmd += " --generator \"" + genStr + "\"";
        }
        const int rc = std::system(cmd.c_str());
        {
            std::lock_guard<std::mutex> lock(benchmarkResultMutex_);
            benchmarkSetupSuccess_ = (rc == 0);
            benchmarkSetupMessage_ =
                (rc == 0)
                    ? ("Benchmark scene '" + sceneId + "' downloaded and generated successfully.")
                    : ("Benchmark setup failed for '" + sceneId + "' (exit code " +
                       std::to_string(rc) + "). Check console output.");
        }
        benchmarkSetupRunning_.store(false);
        benchmarkSetupCompleted_.store(true);
    });
}

void HubApp::pollBenchmarkSetup() {
    if (!benchmarkSetupCompleted_.exchange(false)) {
        return;
    }
    if (benchmarkWorker_.joinable()) {
        benchmarkWorker_.join();
    }
    bool ok = false;
    std::string msg;
    {
        std::lock_guard<std::mutex> lock(benchmarkResultMutex_);
        ok = benchmarkSetupSuccess_;
        msg = benchmarkSetupMessage_;
    }
    rescanEnvironment();
    setStatus(!ok, std::move(msg));
}

void HubApp::setStatus(bool isError, std::string message) {
    statusIsError_ = isError;
    statusMessage_ = std::move(message);
}

} // namespace eng::hub
