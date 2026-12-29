#pragma once

#include <windows.h>

#include "injector/ini_file.h"

#include <filesystem>
#include <string>
#include <vector>

namespace injector {

struct Config {
    std::filesystem::path configPath;
    std::filesystem::path exe;
    std::filesystem::path workingDir;
    std::wstring args;

    // Attach mode (used when exe is empty).
    DWORD pid = 0;
    std::wstring processName;

    std::vector<std::filesystem::path> dlls;
    DWORD timeoutMs = 10000;
    DWORD pollMs = 50;
    bool waitForExit = true;
    std::filesystem::path graphPath;
    std::filesystem::path stuTypesPath;
    std::filesystem::path nodeNamesPath;
    float uiScale = ini_file::kDefaultUiScale;
};

// Finds the launcher INI beside the executable.
std::filesystem::path DefaultConfigPath();

// Parses an INI-style UTF-8 config. Relative paths are resolved against the
// config file's directory. Throws std::runtime_error with a line number on
// syntax/parse errors.
Config LoadConfig(const std::filesystem::path& path);

// Creates a default config file when path does not exist. Returns true if a
// new file was written, false if the file already existed. Never overwrites.
bool EnsureDefaultConfig(const std::filesystem::path& path);

// Checks mode consistency and verifies referenced files/directories exist.
void ValidateConfig(const Config& config);

// Reads the configured PE files and checks their type and architecture.
void PreflightImages(const Config& config);

std::string ToUtf8(const std::wstring& value);

} // namespace injector
