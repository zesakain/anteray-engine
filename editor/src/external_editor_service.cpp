/// @file external_editor_service.cpp
/// @brief Implementation of external IDE discovery, argument parsing, and process launching.

#include "editor/external_editor_service.h"

#include "core/log.h"
#include "platform/host_os.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace eng::editor {

namespace {

ExternalEditorService::CommandHook sCommandHook = nullptr;

bool findInPath(const std::string& binaryName, std::string& outPath) {
    if (auto resolved = platform::host::findExecutableInPath(binaryName)) {
        outPath = resolved->string();
        return true;
    }
    return false;
}

std::string replaceAll(std::string str, const std::string& from, const std::string& to) {
    if (from.empty()) {
        return str;
    }
    size_t startPos = 0;
    while ((startPos = str.find(from, startPos)) != std::string::npos) {
        str.replace(startPos, from.length(), to);
        startPos += to.length();
    }
    return str;
}

std::vector<std::string> tokenizeArguments(const std::string& commandLine) {
    std::vector<std::string> tokens;
    std::string current;
    bool inQuotes = false;
    char quoteChar = '\0';

    for (size_t i = 0; i < commandLine.size(); ++i) {
        char c = commandLine[i];
        if (!inQuotes && (c == ' ' || c == '\t' || c == '\n')) {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
        } else if (c == '"' || c == '\'') {
            if (inQuotes && c == quoteChar) {
                inQuotes = false;
                quoteChar = '\0';
            } else if (!inQuotes) {
                inQuotes = true;
                quoteChar = c;
            } else {
                current.push_back(c);
            }
        } else {
            current.push_back(c);
        }
    }

    if (!current.empty()) {
        tokens.push_back(current);
    }

    return tokens;
}

} // namespace

void ExternalEditorService::setCommandHook(CommandHook hook) noexcept {
    sCommandHook = hook;
}

void ExternalEditorService::clearCommandHook() noexcept {
    sCommandHook = nullptr;
}

bool ExternalEditorService::isSupportedScriptFile(const std::filesystem::path& path) noexcept {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return (ext == ".lua");
}

std::vector<DetectedEditor> ExternalEditorService::detectAvailableEditors() {
    std::vector<DetectedEditor> editors;

    // 1. System Default
    DetectedEditor sysDef{};
    sysDef.type = ExternalEditorType::SystemDefault;
    sysDef.name = "System Default";
    const std::string defaultCmd(platform::host::getSystemDefaultOpenCommand());
    std::string defaultPath;
    if (defaultCmd == "ShellExecute") {
        sysDef.executablePath = defaultCmd;
        sysDef.isAvailable = true;
    } else if (findInPath(defaultCmd, defaultPath)) {
        sysDef.executablePath = defaultPath;
        sysDef.isAvailable = true;
    } else {
        sysDef.executablePath = defaultCmd;
        sysDef.isAvailable = false;
    }
    editors.push_back(std::move(sysDef));

    // 2. Visual Studio Code
    DetectedEditor vsc{};
    vsc.type = ExternalEditorType::VisualStudioCode;
    vsc.name = "Visual Studio Code";
    std::string codePath;
    if (findInPath("code", codePath)) {
        vsc.executablePath = codePath;
        vsc.isAvailable = true;
    } else {
        vsc.executablePath = "code";
        vsc.isAvailable = false;
    }
    editors.push_back(std::move(vsc));

    // 3. Neovim
    DetectedEditor nvim{};
    nvim.type = ExternalEditorType::Neovim;
    nvim.name = "Neovim";
    std::string nvimPath;
    if (findInPath("nvim", nvimPath)) {
        nvim.executablePath = nvimPath;
        nvim.isAvailable = true;
    } else {
        nvim.executablePath = "nvim";
        nvim.isAvailable = false;
    }
    editors.push_back(std::move(nvim));

    // 4. Visual Studio (available when devenv is on PATH)
    if (!platform::host::getExecutableExtension().empty()) {
        DetectedEditor vs{};
        vs.type = ExternalEditorType::VisualStudio;
        vs.name = "Visual Studio";
        std::string vsPath;
        if (findInPath("devenv", vsPath)) {
            vs.executablePath = vsPath;
            vs.isAvailable = true;
        } else {
            vs.executablePath = "devenv.exe";
            vs.isAvailable = false;
        }
        editors.push_back(std::move(vs));
    }

    return editors;
}

std::string ExternalEditorService::resolveExecutable(const ScriptingPreferences& prefs) {
    switch (prefs.editorType) {
    case ExternalEditorType::SystemDefault:
        return std::string(platform::host::getSystemDefaultOpenCommand());

    case ExternalEditorType::VisualStudioCode: {
        std::string path;
        if (findInPath("code", path)) {
            return path;
        }
        return "code";
    }

    case ExternalEditorType::Neovim: {
        std::string path;
        if (findInPath("nvim", path)) {
            return path;
        }
        return "nvim";
    }

    case ExternalEditorType::VisualStudio: {
        std::string path;
        if (findInPath("devenv", path)) {
            return path;
        }
        return "devenv.exe";
    }

    case ExternalEditorType::Custom:
        return prefs.customExecutablePath;
    }

    return "xdg-open";
}

std::vector<std::string>
ExternalEditorService::formatArguments(const std::string& argTemplate,
                                       const std::filesystem::path& filePath, uint32_t line) {
    std::string substituted = argTemplate;
    if (substituted.empty()) {
        substituted = "\"{file}\"";
    }

    std::string absPath = filePath.string();
    std::error_code ec;
    auto absolute = std::filesystem::absolute(filePath, ec);
    if (!ec) {
        absPath = absolute.string();
    }

    substituted = replaceAll(substituted, "{file}", absPath);
    substituted = replaceAll(substituted, "{line}", std::to_string(line));

    return tokenizeArguments(substituted);
}

Result<void> ExternalEditorService::openFile(const std::filesystem::path& filePath,
                                             const ScriptingPreferences& prefs, uint32_t line) {
    std::error_code ec;
    if (!std::filesystem::exists(filePath, ec) || !std::filesystem::is_regular_file(filePath, ec)) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "Script file does not exist or is not a regular file"};
    }

    if (!isSupportedScriptFile(filePath)) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "File is not a supported Lua script (.lua)"};
    }

    std::string executable = resolveExecutable(prefs);
    if (executable.empty()) {
        return Error{.code = ErrorCode::InvalidArgument,
                     .message = "No external editor executable configured or resolved"};
    }

    if (prefs.editorType == ExternalEditorType::Custom) {
        if (!std::filesystem::exists(executable, ec)) {
            return Error{.code = ErrorCode::InvalidArgument,
                         .message = "Custom editor executable not found: " + executable};
        }
    }

    std::vector<std::string> args;
    if (prefs.editorType == ExternalEditorType::SystemDefault) {
        std::filesystem::path absPath = std::filesystem::absolute(filePath, ec);
        args.push_back(ec ? filePath.string() : absPath.string());
    } else {
        args = formatArguments(prefs.argumentsTemplate, filePath, line);
    }

    if (sCommandHook != nullptr) {
        if (sCommandHook(executable, args)) {
            return Result<void>::success();
        }
        return Error{.code = ErrorCode::PlatformInitFailed,
                     .message = "Mock command hook rejected launch"};
    }

    if (prefs.editorType == ExternalEditorType::SystemDefault) {
        return platform::host::openWithSystemDefault(filePath);
    }

    auto launchRes = platform::host::launchProcess(executable, args, {}, false);
    if (!launchRes.hasValue()) {
        return launchRes.error();
    }
    return Result<void>::success();
}

Result<void> ExternalEditorService::testLaunch(const ScriptingPreferences& prefs) {
    std::error_code ec;
    std::filesystem::path tempPath =
        std::filesystem::temp_directory_path() / "anteray_editor_test.lua";
    {
        std::ofstream out(tempPath, std::ios::out | std::ios::trunc);
        out << "-- ANTERAY Editor External Script Test\n";
        out << "print(\"ANTERAY script editor integration active!\")\n";
    }

    auto res = openFile(tempPath, prefs, 1);
    return res;
}

} // namespace eng::editor
