#include "injector/config.h"

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace injector {
namespace {

std::wstring Trim(std::wstring_view value) {
    size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == L' ' || value[begin] == L'\t' || value[begin] == L'\r')) {
        ++begin;
    }
    size_t end = value.size();
    while (end > begin &&
           (value[end - 1] == L' ' || value[end - 1] == L'\t' || value[end - 1] == L'\r')) {
        --end;
    }
    return std::wstring(value.substr(begin, end - begin));
}

std::wstring ToLowerAscii(std::wstring value) {
    for (wchar_t& ch : value) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return value;
}

std::string ToLowerAscii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return value;
}

std::wstring Utf8LineToWide(std::string_view line, const std::filesystem::path& path, int lineNumber) {
    if (line.empty()) {
        return {};
    }

    const int size = static_cast<int>(line.size());
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), size, nullptr, 0);
    if (needed <= 0) {
        throw std::runtime_error("config " + ToUtf8(path.wstring()) +
                                 ": invalid UTF-8 at line " + std::to_string(lineNumber));
    }

    std::wstring result(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), size, result.data(), needed) <= 0) {
        throw std::runtime_error("config " + ToUtf8(path.wstring()) +
                                 ": failed to decode UTF-8 at line " + std::to_string(lineNumber));
    }
    return result;
}

std::wstring Unquote(std::wstring value) {
    if (value.size() >= 2) {
        const wchar_t first = value.front();
        if ((first == L'"' || first == L'\'') && value.back() == first) {
            return value.substr(1, value.size() - 2);
        }
    }
    return value;
}

std::filesystem::path ResolvePath(const std::filesystem::path& baseDir, const std::wstring& raw) {
    std::filesystem::path value(raw);
    if (value.is_relative()) {
        value = baseDir / value;
    }
    std::error_code ec;
    const std::filesystem::path normalized = std::filesystem::weakly_canonical(value, ec);
    return ec ? value.lexically_normal() : normalized;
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

void CheckKeyAllowed(
    const std::string& section,
    const std::string& key,
    const std::initializer_list<const char*>& allowed,
    int lineNumber) {
    for (const char* candidate : allowed) {
        if (key == candidate) {
            return;
        }
    }
    throw std::runtime_error("config: unknown key '" + key + "' in [" + section +
                             "] at line " + std::to_string(lineNumber));
}

std::string NarrowAsciiKey(const std::wstring& rawKey, int lineNumber) {
    std::string key;
    key.reserve(rawKey.size());
    for (wchar_t ch : rawKey) {
        if (ch > 127) {
            throw std::runtime_error("config: non-ASCII key at line " +
                                     std::to_string(lineNumber));
        }
        key.push_back(static_cast<char>(ch));
    }
    return ToLowerAscii(std::move(key));
}

std::string NarrowAsciiSection(const std::wstring& rawSection, int lineNumber) {
    std::string section;
    section.reserve(rawSection.size());
    for (wchar_t ch : rawSection) {
        if (ch > 127) {
            throw std::runtime_error("config: non-ASCII section name at line " +
                                     std::to_string(lineNumber));
        }
        section.push_back(static_cast<char>(ch));
    }
    return ToLowerAscii(std::move(section));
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
    return std::filesystem::path(buffer).parent_path() / L"injector.ini";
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

    std::ifstream file(absolutePath, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open config file: " + ToUtf8(absolutePath.wstring()));
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    std::string content = buffer.str();
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }

    Config config;
    config.configPath = absolutePath;
    const std::filesystem::path baseDir = absolutePath.parent_path();

    std::string section;
    std::unordered_set<std::string> seenKeys;

    size_t pos = 0;
    int lineNumber = 0;
    while (pos < content.size()) {
        const size_t newline = content.find('\n', pos);
        const std::string lineBytes =
            newline == std::string::npos ? content.substr(pos) : content.substr(pos, newline - pos);
        pos = newline == std::string::npos ? content.size() : newline + 1;
        ++lineNumber;

        const std::wstring wideLine = Utf8LineToWide(lineBytes, absolutePath, lineNumber);
        const std::wstring line = Trim(wideLine);
        if (line.empty() || line[0] == L'#' || line[0] == L';') {
            continue;
        }

        if (line.front() == L'[') {
            if (line.back() != L']' || line.size() < 3) {
                throw std::runtime_error("config: malformed section header at line " +
                                         std::to_string(lineNumber));
            }
            const std::wstring rawSection(line.begin() + 1, line.end() - 1);
            section = NarrowAsciiSection(Trim(rawSection), lineNumber);
            if (section != "target" && section != "inject" && section != "options" && section != "viewer") {
                throw std::runtime_error("config: unknown section [" + section +
                                         "] at line " + std::to_string(lineNumber));
            }
            seenKeys.clear();
            continue;
        }

        const size_t equals = line.find(L'=');
        if (equals == std::wstring::npos) {
            throw std::runtime_error("config: expected key=value at line " +
                                     std::to_string(lineNumber));
        }
        if (section.empty()) {
            throw std::runtime_error("config: key outside section at line " +
                                     std::to_string(lineNumber));
        }

        const std::wstring rawKey = Trim(line.substr(0, equals));
        if (rawKey.empty()) {
            throw std::runtime_error("config: empty key at line " +
                                     std::to_string(lineNumber));
        }
        const std::string key = NarrowAsciiKey(rawKey, lineNumber);

        const std::wstring rawValue = Trim(line.substr(equals + 1));
        const std::wstring value = Unquote(rawValue);

        if (section == "target") {
            CheckKeyAllowed(section, key, {"exe", "working_dir", "args", "pid", "process_name"}, lineNumber);
            RequireUnique(seenKeys, key, lineNumber);
            if (key == "exe") {
                config.exe = value.empty() ? std::filesystem::path() : ResolvePath(baseDir, value);
            } else if (key == "working_dir") {
                config.workingDir = value.empty() ? std::filesystem::path() : ResolvePath(baseDir, value);
            } else if (key == "args") {
                config.args = value;
            } else if (key == "pid") {
                config.pid = value.empty()
                    ? 0
                    : ParseDword(value, "target.pid", lineNumber, 0, 0xFFFFFFFEu);
            } else if (key == "process_name") {
                config.processName = value;
            }
        } else if (section == "inject") {
            CheckKeyAllowed(section, key, {"dll"}, lineNumber);
            if (key == "dll") {
                if (value.empty()) {
                    throw std::runtime_error("config: inject.dll must not be empty at line " +
                                             std::to_string(lineNumber));
                }
                config.dlls.push_back(ResolvePath(baseDir, value));
            }
        } else if (section == "viewer") {
            CheckKeyAllowed(section, key, {"graph_path"}, lineNumber);
            RequireUnique(seenKeys, key, lineNumber);
            if (key == "graph_path") {
                config.graphPath = value.empty() ? std::filesystem::path() : ResolvePath(baseDir, value);
            }
        } else if (section == "options") {
            CheckKeyAllowed(section, key, {"timeout_ms", "poll_ms", "wait_for_exit"}, lineNumber);
            RequireUnique(seenKeys, key, lineNumber);
            if (key == "timeout_ms") {
                config.timeoutMs = ParseDword(
                    value, "options.timeout_ms", lineNumber, 1, 0xFFFFFFFEu);
            } else if (key == "poll_ms") {
                config.pollMs = ParseDword(
                    value, "options.poll_ms", lineNumber, 1, 0xFFFFFFFEu);
            } else if (key == "wait_for_exit") {
                config.waitForExit = ParseBool(value, "options.wait_for_exit", lineNumber);
            }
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
    if (!config.graphPath.empty() && !std::filesystem::is_regular_file(config.graphPath, ec)) {
        throw std::runtime_error("config: viewer.graph_path is not a file: " +
                                 ToUtf8(config.graphPath.wstring()));
    }
}

bool EnsureDefaultConfig(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return false;
    }

    static constexpr const char* kDefaultConfig = R"INI(# injector configuration (UTF-8)
# Default location: injector.ini next to injector.exe
# Override path: injector.exe --config <path>
# Relative paths are resolved against this file's directory.

[target]
# Launch mode: set exe (working_dir and args are optional).
exe=D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\Overwatch\_retail_\Overwatch.exe
working_dir=D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\Overwatch\_retail_
args=--tank_Region=US --tank_Locale=zhCN --tank_AudioLocale=zhCN --BNetServer=127.0.0.1:1119 --tank_NoFullScreen=1

# Attach mode (used when exe is empty): set exactly one of pid or process_name.
# pid=0
# process_name=Overwatch.exe

[inject]
# One dll= line per DLL; injected in order.
dll=D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\ORPHEUS\relay\owwfd_relay.dll
dll=d3d11_imgui_hook.dll

[viewer]
# StateScript graph database; relative paths are resolved from this INI.
graph_path=D:/Games/Overwatch.MULTi.1.74.0.0.104319-DevHackers/ORPHEUS/runtime-data/data/game_graphs_174.json.gz

[options]
timeout_ms=10000
poll_ms=50
# Keep injector running until a launched target exits.
wait_for_exit=true
)INI";

    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            throw std::runtime_error("cannot create config directory " +
                                     ToUtf8(parent.wstring()) + ": " + ec.message());
        }
    }

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        throw std::runtime_error("cannot create default config file: " +
                                 ToUtf8(path.wstring()));
    }
    file << kDefaultConfig;
    file.flush();
    if (!file) {
        throw std::runtime_error("failed to write default config file: " +
                                 ToUtf8(path.wstring()));
    }
    return true;
}

} // namespace injector
