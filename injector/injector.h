//
// Created by youyou on 2026/11/21.
//
#include <string>
#include <vector>
#include <windows.h>
#include <filesystem>
#ifndef INJECT_H
#define INJECT_H



namespace injector {

    uintptr_t remote_load_library(DWORD pid);
    std::vector<DWORD> FindPids(const std::wstring& name = L"Overwatch.exe");
    uintptr_t Inject(
        const std::wstring& dllPath,
        DWORD pid,
        DWORD timeoutMs = 10000
    );
    // Finds a loaded module by file name. While the target is starting, the
    // module list can transiently fail to snapshot; such errors are retried for
    // up to timeoutMs before the module is reported as absent.
    uintptr_t loaded_module(DWORD pid, const std::filesystem::path& path, DWORD timeoutMs = 250);

};

#endif //INJECT_H
