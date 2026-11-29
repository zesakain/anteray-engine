/// @file linux_host_os.cpp
/// @brief Linux/POSIX implementation of cold-path host OS utilities.

#include "platform/host_os.h"

#include <cstdlib>
#include <spawn.h>
#include <sstream>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

extern char** environ;

namespace eng::platform::host {

bool shouldForceHeadlessEnvironment() noexcept {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): std::getenv executed during single-threaded startup
    const char* displayEnv = std::getenv("DISPLAY");
    // NOLINTNEXTLINE(concurrency-mt-unsafe): std::getenv executed during single-threaded startup
    const char* waylandEnv = std::getenv("WAYLAND_DISPLAY");
    return (displayEnv == nullptr && waylandEnv == nullptr);
}

void configureHeadlessEnvironment() noexcept {
    // In headless mode (CI / headless simulation tests), disable desktop session D-Bus
    // connection to avoid third-party libdbus lock-order-inversion false positives.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): setenv executed during single-threaded startup
    ::setenv("DBUS_SESSION_BUS_ADDRESS", "disabled:", 1);
}

std::filesystem::path getUserConfigDirectory() {
    if (const char* xdgConfig = std::getenv("XDG_CONFIG_HOME");
        xdgConfig != nullptr && xdgConfig[0] != '\0') {
        return std::filesystem::path(xdgConfig);
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".config";
    }
    return std::filesystem::current_path();
}

std::string_view getExecutableExtension() noexcept {
    return "";
}

char getPathListSeparator() noexcept {
    return ':';
}

bool isExecutableFile(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
    return ::access(path.c_str(), X_OK) == 0;
}

std::optional<std::filesystem::path> findExecutableInPath(std::string_view binaryName) {
    if (binaryName.empty()) {
        return std::nullopt;
    }
    const char* pathEnv = std::getenv("PATH");
    if (pathEnv == nullptr || pathEnv[0] == '\0') {
        return std::nullopt;
    }

    std::stringstream ss(pathEnv);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) {
            continue;
        }
        const std::filesystem::path candidate = std::filesystem::path(dir) / binaryName;
        if (isExecutableFile(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::string_view getSystemDefaultOpenCommand() noexcept {
    return "xdg-open";
}

Result<void> openWithSystemDefault(const std::filesystem::path& path) {
    auto res = launchProcess("xdg-open", {path.string()}, {}, false);
    if (!res.hasValue()) {
        return res.error();
    }
    return Result<void>::success();
}

Result<uint64_t> launchProcess(const std::filesystem::path& executable,
                               const std::vector<std::string>& args,
                               const std::filesystem::path& workingDir, bool detached) {
    if (executable.empty()) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "Executable path is empty"};
    }

    std::error_code ec;
    if (!workingDir.empty() && (!std::filesystem::exists(workingDir, ec) ||
                                !std::filesystem::is_directory(workingDir, ec))) {
        return Error{.code = ErrorCode::InvalidState,
                     .message = "Launch working directory does not exist"};
    }

    if (!detached && workingDir.empty()) {
        std::string exeStorage = executable.string();
        std::vector<std::string> argStorage = args;
        std::vector<char*> argvList;
        argvList.reserve(2U + argStorage.size());
        argvList.push_back(exeStorage.data());
        for (auto& a : argStorage) {
            argvList.push_back(a.data());
        }
        argvList.push_back(nullptr);

        pid_t pid = 0;
        const int ret =
            ::posix_spawnp(&pid, exeStorage.c_str(), nullptr, nullptr, argvList.data(), environ);
        if (ret != 0) {
            return Error{.code = ErrorCode::PlatformInitFailed,
                         .message = "posix_spawnp failed to launch process"};
        }
        return static_cast<uint64_t>(pid);
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        return Error{.code = ErrorCode::InvalidState, .message = "Failed to fork child process"};
    }
    if (pid == 0) {
        if (detached) {
            (void)::setsid();
        }
        if (!workingDir.empty()) {
            if (::chdir(workingDir.c_str()) != 0) {
                ::_exit(127);
            }
        }

        std::vector<std::string> storage;
        storage.reserve(1U + args.size());
        storage.push_back(executable.string());
        for (const auto& a : args) {
            storage.push_back(a);
        }

        std::vector<char*> argvPtrs;
        argvPtrs.reserve(storage.size() + 1U);
        for (auto& s : storage) {
            argvPtrs.push_back(s.data());
        }
        argvPtrs.push_back(nullptr);

        ::execvp(storage[0].c_str(), argvPtrs.data());
        ::_exit(127);
    }

    return static_cast<uint64_t>(pid);
}

} // namespace eng::platform::host
