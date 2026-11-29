/// @file host_os.h
/// @brief Cold-path host OS utilities (paths, environment probes, process launch).
///
/// Purpose:
/// Isolates OS-specific Win32 and POSIX/Linux implementations behind a single platform interface
/// so higher layers (`editor`, `hub`, `sdl_platform`) contain no platform `#ifdef` branches.
///
/// Thread-safety:
/// `shouldForceHeadlessEnvironment()` and `configureHeadlessEnvironment()` must be called during
/// single-threaded startup. Path and process helpers are safe to call on cold paths.
///
/// Cost:
/// Cold-path only; allocates `std::filesystem::path` and `std::string` / `std::vector`. Never call
/// in the hot path.

#pragma once

#include "core/result.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eng::platform::host {

/// Returns true if the host environment has no display server and should force headless drivers.
[[nodiscard]] bool shouldForceHeadlessEnvironment() noexcept;

/// Configures OS environment variables needed for clean headless execution (single-threaded boot).
void configureHeadlessEnvironment() noexcept;

/// Returns the user-specific configuration root directory (e.g., `%APPDATA%` or
/// `$XDG_CONFIG_HOME`). Falls back to `std::filesystem::current_path()` if no user config directory
/// is defined.
[[nodiscard]] std::filesystem::path getUserConfigDirectory();

/// Returns the host platform executable extension (`".exe"` on Windows, `""` on Linux).
[[nodiscard]] std::string_view getExecutableExtension() noexcept;

/// Returns the host platform `PATH` list delimiter (`';'` on Windows, `':'` on Linux).
[[nodiscard]] char getPathListSeparator() noexcept;

/// Returns true if `path` exists, is a regular file, and is executable on the host OS.
[[nodiscard]] bool isExecutableFile(const std::filesystem::path& path);

/// Searches the host `PATH` for `binaryName`, returning the resolved path if found.
[[nodiscard]] std::optional<std::filesystem::path>
findExecutableInPath(std::string_view binaryName);

/// Returns the human-readable system-default open command identifier (`"ShellExecute"` /
/// `"xdg-open"`).
[[nodiscard]] std::string_view getSystemDefaultOpenCommand() noexcept;

/// Opens `path` with the OS default handler without invoking a shell interpreter.
[[nodiscard]] Result<void> openWithSystemDefault(const std::filesystem::path& path);

/// Launches `executable` with `args` without invoking a shell interpreter.
///
/// @param executable Path or command name of the executable to launch.
/// @param args Argument vector (excluding argv[0]).
/// @param workingDir Optional working directory; empty inherits current directory.
/// @param detached If true, detaches child process into its own process group/session.
/// @return Child process ID on success, or an Error describing the launch failure.
[[nodiscard]] Result<uint64_t> launchProcess(const std::filesystem::path& executable,
                                             const std::vector<std::string>& args,
                                             const std::filesystem::path& workingDir = {},
                                             bool detached = false);

} // namespace eng::platform::host
