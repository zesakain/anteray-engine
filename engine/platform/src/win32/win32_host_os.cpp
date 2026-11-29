/// @file win32_host_os.cpp
/// @brief Windows (Win32) implementation of cold-path host OS utilities.

#include "platform/host_os.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <cstdlib>
#include <sstream>
#include <system_error>

namespace eng::platform::host {

bool shouldForceHeadlessEnvironment() noexcept {
    return false;
}

void configureHeadlessEnvironment() noexcept {}

std::filesystem::path getUserConfigDirectory() {
    if (const char* appData = std::getenv("APPDATA"); appData != nullptr && appData[0] != '\0') {
        return std::filesystem::path(appData);
    }
    if (const char* userProfile = std::getenv("USERPROFILE");
        userProfile != nullptr && userProfile[0] != '\0') {
        return std::filesystem::path(userProfile) / "AppData" / "Roaming";
    }
    return std::filesystem::current_path();
}

std::string_view getExecutableExtension() noexcept {
    return ".exe";
}

char getPathListSeparator() noexcept {
    return ';';
}

bool isExecutableFile(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(path, ec) && std::filesystem::is_regular_file(path, ec);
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
    while (std::getline(ss, dir, ';')) {
        if (dir.empty()) {
            continue;
        }
        const std::filesystem::path base = std::filesystem::path(dir) / binaryName;
        if (isExecutableFile(base)) {
            return base;
        }
        std::filesystem::path exeCandidate = base;
        exeCandidate += ".exe";
        if (isExecutableFile(exeCandidate)) {
            return exeCandidate;
        }
        std::filesystem::path cmdCandidate = base;
        cmdCandidate += ".cmd";
        if (isExecutableFile(cmdCandidate)) {
            return cmdCandidate;
        }
    }
    return std::nullopt;
}

std::string_view getSystemDefaultOpenCommand() noexcept {
    return "ShellExecute";
}

Result<void> openWithSystemDefault(const std::filesystem::path& path) {
    std::error_code ec;
    const std::filesystem::path absPath = std::filesystem::absolute(path, ec);
    const std::wstring widePath = (ec ? path : absPath).wstring();
    HINSTANCE res =
        ShellExecuteW(nullptr, L"open", widePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(res) <= 32) {
        return Error{.code = ErrorCode::PlatformInitFailed,
                     .message = "Failed to launch external target via ShellExecuteW"};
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

    std::wstring cmdLine = L"\"" + executable.wstring() + L"\"";
    for (const auto& a : args) {
        cmdLine += L" \"" + std::filesystem::path(a).wstring() + L"\"";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    const DWORD flags = detached ? (DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP) : 0U;
    const std::wstring wideCwd = workingDir.wstring();
    const wchar_t* cwdPtr = wideCwd.empty() ? nullptr : wideCwd.c_str();

    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE, flags, nullptr, cwdPtr,
                        &si, &pi)) {
        return Error{.code = ErrorCode::PlatformInitFailed,
                     .message = "CreateProcessW failed to launch process"};
    }

    const uint64_t pid = static_cast<uint64_t>(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
}

} // namespace eng::platform::host
