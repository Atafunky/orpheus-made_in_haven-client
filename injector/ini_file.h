#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ini_file {

// Prefer launcher.ini, with injector.ini as a compatibility fallback.
std::filesystem::path DefaultPath(const std::filesystem::path& directory);
std::filesystem::path ModuleDirectory();
std::filesystem::path EnvironmentPath(const wchar_t* name);
// The launcher passes its INI to the new game process through its environment.
std::filesystem::path ViewerConfigPath(const std::filesystem::path& moduleDirectory);
std::filesystem::path ResolvePath(const std::filesystem::path& ini, const std::wstring& value);

struct Entry {
    std::string section;
    std::string key;
    std::wstring value;
    int line = 0;
};

// Parses a UTF-8 INI file. Section and key names are lowercased ASCII; values
// have surrounding whitespace trimmed and matching outer quotes removed.
std::vector<Entry> Load(const std::filesystem::path& path);
std::vector<Entry> LoadIfPresent(const std::filesystem::path& path);

inline constexpr float kDefaultUiScale = 1.5f;
float ParseUiScale(std::wstring_view value, int lineNumber);
float ViewerUiScale(const std::filesystem::path& path);

std::optional<std::wstring> FindValue(
    const std::vector<Entry>& entries,
    std::string_view section,
    std::string_view key);

} // namespace ini_file
