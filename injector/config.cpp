#include "injector/config.h"

#include "default_config.h"

#include <stdexcept>
#include <unordered_set>

namespace injector {
namespace {

std::wstring ToLowerAscii(std::wstring value) {
    for (wchar_t& ch : value) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return value;
}

DWORD ParseDword(
    const std::wstring& raw,
    const std::string& key,
    int lineNumber,
    DWORD minValue,
    DWORD maxValue) {
    if (raw.empty()) {
        throw std::runtime_error("config: invalid value for " + key + " at line " +
                                 std::to_string(lineNumber));
    }
    unsigned long long value = 0;
    for (wchar_t ch : raw) {
        if (ch < L'0' || ch > L'9') {
            throw std::runtime_error("config: invalid value for " + key + " at line " +
                                     std::to_string(lineNumber));
        }
        value = value * 10 + static_cast<unsigned long long>(ch - L'0');
        if (value > maxValue) {
            throw std::runtime_error("config: value out of range for " + key + " at line " +
                                     std::to_string(lineNumber));
        }
    }
    if (value < minValue) {
        throw std::runtime_error("config: value out of range for " + key + " at line " +
                                 std::to_string(lineNumber));
    }
    return static_cast<DWORD>(value);
}

bool ParseBool(const std::wstring& raw, const std::string& key, int lineNumber) {
    const std::wstring value = ToLowerAscii(raw);
    if (value == L"true" || value == L"1" || value == L"yes" || value == L"on") {
        return true;
    }
    if (value == L"false" || value == L"0" || value == L"no" || value == L"off") {
        return false;
    }
    throw std::runtime_error("config: invalid boolean for " + key + " at line " +
                             std::to_string(lineNumber));
}

void RequireUnique(
    std::unordered_set<std::string>& seen,
    const std::string& key,
    int lineNumber) {
    if (!seen.insert(key).second) {
        throw std::runtime_error("config: duplicate key '" + key + "' at line " +
                                 std::to_string(lineNumber));
    }
}

} // namespace

std::filesystem::path DefaultConfigPath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            throw std::runtime_error("GetModuleFileNameW failed, GetLastError=" +
                                     std::to_string(::GetLastError()));
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return ini_file::DefaultPath(std::filesystem::path(buffer).parent_path());
}

std::string ToUtf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = static_cast<int>(value.size());
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), size, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), size, result.data(), needed, nullptr, nullptr);
    return result;
}

Config LoadConfig(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path absolutePath = std::filesystem::weakly_canonical(path, ec);
    if (ec) {
        absolutePath = std::filesystem::absolute(path, ec);
    }
    if (ec) {
        absolutePath = path;
    }

    Config config;
    config.configPath = absolutePath;
    std::unordered_set<std::string> seenKeys;
    for (const auto& [section, key, value, line] : ini_file::Load(absolutePath)) {
        const std::string fullKey = section + "." + key;
        if (fullKey != "inject.dll") RequireUnique(seenKeys, fullKey, line);
        const auto resolve = [&] { return ini_file::ResolvePath(absolutePath, value); };
        if (fullKey == "target.exe") config.exe = resolve();
        else if (fullKey == "target.working_dir") config.workingDir = resolve();
        else if (fullKey == "target.args") config.args = value;
        else if (fullKey == "target.pid") {
            config.pid = value.empty() ? 0 : ParseDword(value, fullKey, line, 0, 0xFFFFFFFEu);
        } else if (fullKey == "target.process_name") config.processName = value;
        else if (fullKey == "inject.dll" && !value.empty()) config.dlls.push_back(resolve());
        else if (fullKey == "viewer.graph_path") config.graphPath = resolve();
        else if (fullKey == "viewer.stu_types") config.stuTypesPath = resolve();
        else if (fullKey == "viewer.node_names") config.nodeNamesPath = resolve();
        else if (fullKey == "viewer.ui_scale") config.uiScale = ini_file::ParseUiScale(value, line);
        else if (fullKey == "options.timeout_ms") {
            config.timeoutMs = ParseDword(value, fullKey, line, 1, 0xFFFFFFFEu);
        } else if (fullKey == "options.poll_ms") {
            config.pollMs = ParseDword(value, fullKey, line, 1, 0xFFFFFFFEu);
        } else if (fullKey == "options.wait_for_exit") {
            config.waitForExit = ParseBool(value, fullKey, line);
        } else {
            throw std::runtime_error("config: unknown key or empty DLL path " + fullKey +
                                     " at line " + std::to_string(line));
        }
    }

    return config;
}

void ValidateConfig(const Config& config) {
    if (config.dlls.empty()) {
        throw std::runtime_error("config: [inject] requires at least one dll= entry");
    }

    std::error_code ec;
    if (!config.exe.empty()) {
        if (config.pid != 0 || !config.processName.empty()) {
            throw std::runtime_error(
                "config: launch mode (target.exe set) cannot also set target.pid or target.process_name");
        }
        if (!std::filesystem::is_regular_file(config.exe, ec)) {
            throw std::runtime_error("config: target.exe is not a file: " +
                                     ToUtf8(config.exe.wstring()));
        }
        if (!config.workingDir.empty() && !std::filesystem::is_directory(config.workingDir, ec)) {
            throw std::runtime_error("config: target.working_dir is not a directory: " +
                                     ToUtf8(config.workingDir.wstring()));
        }
    } else {
        if (!config.workingDir.empty()) {
            throw std::runtime_error("config: target.working_dir requires target.exe");
        }
        const bool hasPid = config.pid != 0;
        const bool hasName = !config.processName.empty();
        if (hasPid == hasName) {
            throw std::runtime_error(
                "config: attach mode (target.exe empty) requires exactly one of target.pid or target.process_name");
        }
    }

    for (const auto& dll : config.dlls) {
        if (!std::filesystem::is_regular_file(dll, ec)) {
            throw std::runtime_error("config: inject.dll is not a file: " +
                                     ToUtf8(dll.wstring()));
        }
    }
    const auto checkViewerFile = [&](const char* key, const std::filesystem::path& path) {
        if (!path.empty() && !std::filesystem::is_regular_file(path, ec)) {
            throw std::runtime_error(std::string("config: ") + key + " is not a file: " +
                                     ToUtf8(path.wstring()));
        }
    };
    checkViewerFile("viewer.graph_path", config.graphPath);
    checkViewerFile("viewer.stu_types", config.stuTypesPath);
    checkViewerFile("viewer.node_names", config.nodeNamesPath);
}

bool EnsureDefaultConfig(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return false;
    if (ec) throw std::runtime_error("cannot access config file: " + ToUtf8(path.wstring()));

    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            throw std::runtime_error("cannot create config directory " +
                                     ToUtf8(parent.wstring()) + ": " + ec.message());
        }
    }

    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) return false;
        throw std::runtime_error("cannot create config file " + ToUtf8(path.wstring()) +
                                 " (Windows error " + std::to_string(error) + ")");
    }
    constexpr DWORD size = sizeof(kDefaultLauncherConfig) - 1;
    DWORD written = 0;
    const bool ok = WriteFile(file, kDefaultLauncherConfig, size, &written, nullptr) && written == size;
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(path.c_str());
        throw std::runtime_error("cannot write config file: " + ToUtf8(path.wstring()));
    }
    return true;
}

} // namespace injector
