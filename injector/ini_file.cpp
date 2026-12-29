#include "injector/ini_file.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace ini_file {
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

std::wstring DecodeLine(
    std::string_view line,
    const std::filesystem::path& path,
    int lineNumber) {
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

std::string NarrowLowerAscii(
    const std::wstring& raw,
    const char* label,
    int lineNumber) {
    std::string value;
    value.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch > 127) {
            throw std::runtime_error("config: non-ASCII " + std::string(label) +
                                     " at line " + std::to_string(lineNumber));
        }
        value.push_back(static_cast<char>(ch));
    }
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return value;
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

} // namespace

std::filesystem::path DefaultPath(const std::filesystem::path& directory) {
    const auto preferred = directory / L"launcher.ini";
    const auto legacy = directory / L"injector.ini";
    std::error_code ec;
    if (std::filesystem::exists(preferred, ec) || ec) return preferred;
    if (std::filesystem::is_regular_file(legacy, ec)) return legacy;
    return preferred;
}

std::filesystem::path ModuleDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module)) return {};
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size()) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path EnvironmentPath(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD size = GetEnvironmentVariableW(name, value.data(), needed);
    if (size == 0 || size >= needed) return {};
    value.resize(size);
    return value;
}

std::filesystem::path ViewerConfigPath(const std::filesystem::path& moduleDirectory) {
    if (auto path = EnvironmentPath(L"OV_LAUNCHER_INI"); !path.empty()) return path;
    return DefaultPath(moduleDirectory);
}

std::filesystem::path ResolvePath(const std::filesystem::path& ini, const std::wstring& value) {
    if (value.empty()) return {};
    return (ini.parent_path() / std::filesystem::path(value)).lexically_normal();
}

std::vector<Entry> Load(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open config file: " + ToUtf8(path.wstring()));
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

    std::vector<Entry> entries;
    std::string section;
    size_t pos = 0;
    int lineNumber = 0;
    while (pos < content.size()) {
        const size_t newline = content.find('\n', pos);
        const std::string lineBytes =
            newline == std::string::npos ? content.substr(pos) : content.substr(pos, newline - pos);
        pos = newline == std::string::npos ? content.size() : newline + 1;
        ++lineNumber;

        const std::wstring line = Trim(DecodeLine(lineBytes, path, lineNumber));
        if (line.empty() || line[0] == L'#' || line[0] == L';') {
            continue;
        }

        if (line.front() == L'[') {
            if (line.back() != L']' || line.size() < 3) {
                throw std::runtime_error("config: malformed section header at line " +
                                         std::to_string(lineNumber));
            }
            const std::wstring rawSection(line.begin() + 1, line.end() - 1);
            section = NarrowLowerAscii(Trim(rawSection), "section name", lineNumber);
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
        const std::string key = NarrowLowerAscii(rawKey, "key", lineNumber);
        const std::wstring rawValue = Trim(line.substr(equals + 1));
        entries.push_back(Entry{section, key, Unquote(rawValue), lineNumber});
    }

    return entries;
}

std::vector<Entry> LoadIfPresent(const std::filesystem::path& path) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        throw std::runtime_error("Unable to access INI " + ToUtf8(path.wstring()) + ": " + ec.message());
    }
    return exists ? Load(path) : std::vector<Entry>{};
}

float ParseUiScale(std::wstring_view value, int lineNumber) {
    const auto text = ToUtf8(std::wstring(value));
    float scale = 0.0f;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, scale);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(scale) || scale <= 0.0f) {
        throw std::runtime_error("config: viewer.ui_scale must be a finite positive number at line " +
                                 std::to_string(lineNumber));
    }
    return scale;
}

float ViewerUiScale(const std::filesystem::path& path) {
    for (const Entry& entry : LoadIfPresent(path)) {
        if (entry.section == "viewer" && entry.key == "ui_scale") {
            return ParseUiScale(entry.value, entry.line);
        }
    }
    return kDefaultUiScale;
}

std::optional<std::wstring> FindValue(
    const std::vector<Entry>& entries,
    std::string_view section,
    std::string_view key) {
    for (const Entry& entry : entries) {
        if (entry.section == section && entry.key == key) {
            return entry.value;
        }
    }
    return std::nullopt;
}

} // namespace ini_file
