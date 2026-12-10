/// @file engine_launcher.cpp
/// @brief Engine/Editor discovery and detached process launch implementation.

#include "hub/engine_launcher.h"

#include "platform/host_os.h"

#include <array>
#include <cstdlib>
#include <sstream>
#include <system_error>

namespace eng::hub {

namespace {

std::string inferBuildFlavor(const std::filesystem::path& exePath) {
    const std::string s = exePath.generic_string();
    if (s.find("/release-editor/") != std::string::npos ||
        s.find("/editor-release/") != std::string::npos) {
        return "release-editor";
    }
    if (s.find("/editor/") != std::string::npos) {
        return "editor";
    }
    if (s.find("/release/") != std::string::npos) {
        return "release";
    }
    if (s.find("/debug/") != std::string::npos) {
        return "debug";
    }
    if (s.find("/profile/") != std::string::npos) {
        return "profile";
    }
    return "local";
}

} // namespace

std::filesystem::path EngineLauncher::findRepositoryRoot(const std::filesystem::path& startDir) {
    std::error_code ec;
    std::filesystem::path cur = startDir.empty() ? std::filesystem::current_path(ec) : startDir;
    if (std::filesystem::is_regular_file(cur, ec)) {
        cur = cur.parent_path();
    }
    cur = std::filesystem::weakly_canonical(cur, ec);
    if (ec) {
        return {};
    }

    std::filesystem::path packagedFallback;
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        if (std::filesystem::exists(cur / "CMakeLists.txt", ec) &&
            std::filesystem::is_directory(cur / "engine", ec) &&
            std::filesystem::is_directory(cur / "assets", ec)) {
            return cur;
        }
        if (packagedFallback.empty()) {
            if (std::filesystem::is_directory(cur / "assets" / "benchmark-scenes", ec)) {
                packagedFallback = cur;
            } else if (std::filesystem::is_directory(
                           cur / "share" / "anteray" / "assets" / "benchmark-scenes", ec)) {
                packagedFallback = cur / "share" / "anteray";
            }
        }
        const auto parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return packagedFallback;
}

EngineInstallation EngineLauncher::discover(const std::filesystem::path& hubExecutablePath,
                                            const std::filesystem::path& overrideExecutable,
                                            const std::filesystem::path& searchStartDir) {
    EngineInstallation info{};
    std::error_code ec;

    const std::filesystem::path cwd =
        searchStartDir.empty() ? std::filesystem::current_path(ec) : searchStartDir;

    info.repositoryRoot = findRepositoryRoot(cwd);
    if (info.repositoryRoot.empty() && !hubExecutablePath.empty()) {
        info.repositoryRoot = findRepositoryRoot(hubExecutablePath);
    }

    const std::string exeName =
        std::string("anteray") + std::string(platform::host::getExecutableExtension());

    std::vector<std::filesystem::path> candidates;
    if (!overrideExecutable.empty()) {
        candidates.push_back(overrideExecutable);
    }
    // Prefer official Editor-enabled builds (editor-release, build/editor/bin) before
    // legacy release-editor or non-editor runtime builds (profile, release, debug).
    if (!info.repositoryRoot.empty()) {
        static constexpr std::array<const char*, 3> kEditorBins{
            "build/editor-release/bin",
            "build/editor/bin",
            "build/release-editor/bin",
        };
        for (const char* relBin : kEditorBins) {
            candidates.push_back(info.repositoryRoot / relBin / exeName);
        }
    }
    if (!hubExecutablePath.empty()) {
        candidates.push_back(hubExecutablePath.parent_path() / exeName);
    }
    if (!info.repositoryRoot.empty()) {
        static constexpr std::array<const char*, 3> kFallbackBins{
            "build/profile/bin",
            "build/release/bin",
            "build/debug/bin",
        };
        for (const char* relBin : kFallbackBins) {
            candidates.push_back(info.repositoryRoot / relBin / exeName);
        }
    }

    if (const char* pathEnv = std::getenv("PATH"); pathEnv != nullptr) {
        std::stringstream ss(pathEnv);
        std::string dir;
        const char sep = platform::host::getPathListSeparator();
        while (std::getline(ss, dir, sep)) {
            if (!dir.empty()) {
                candidates.push_back(std::filesystem::path(dir) / exeName);
            }
        }
    }

    for (const auto& candidate : candidates) {
        if (platform::host::isExecutableFile(candidate)) {
            std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, ec);
            info.executablePath = ec ? candidate : canonical;
            info.buildFlavor = inferBuildFlavor(info.executablePath);
            info.available = true;
            break;
        }
    }

    return info;
}

std::vector<std::string>
EngineLauncher::buildProjectLaunchArgs(const std::filesystem::path& projectDir,
                                       const ProjectMetadata& metadata) {
    std::vector<std::string> args;
    if (!metadata.startupScene.empty() && isSafeProjectRelativePath(metadata.startupScene)) {
        std::error_code ec;
        std::filesystem::path sceneAbs =
            std::filesystem::weakly_canonical(projectDir / metadata.startupScene, ec);
        if (ec) {
            sceneAbs = (projectDir / metadata.startupScene).lexically_normal();
        }
        args.emplace_back("--scene");
        args.push_back(sceneAbs.string());
    }
    return args;
}

std::vector<std::string>
EngineLauncher::buildSceneLaunchArgs(const std::filesystem::path& scenePath) {
    std::vector<std::string> args;
    if (!scenePath.empty()) {
        std::error_code ec;
        std::filesystem::path absScene = std::filesystem::weakly_canonical(scenePath, ec);
        if (ec) {
            absScene = scenePath.lexically_normal();
        }
        args.emplace_back("--scene");
        args.push_back(absScene.string());
    }
    return args;
}

Result<uint64_t> EngineLauncher::launchDetached(const std::filesystem::path& executablePath,
                                                const std::vector<std::string>& args,
                                                const std::filesystem::path& workingDir) {
    if (!platform::host::isExecutableFile(executablePath)) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "ANTERAY executable not found or not executable"};
    }

    return platform::host::launchProcess(executablePath, args, workingDir, true);
}

} // namespace eng::hub
