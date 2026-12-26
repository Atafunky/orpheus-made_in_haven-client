#include "injector/config.h"
#include "injector/injector.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

struct UniqueHandle {
    HANDLE value = nullptr;

    UniqueHandle() = default;
    ~UniqueHandle() {
        if (value) {
            CloseHandle(value);
        }
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    void reset(HANDLE handle) {
        if (value) {
            CloseHandle(value);
        }
        value = handle;
    }
};

struct ScopedEnvironmentVariable {
    std::wstring name;
    std::wstring previous;
    bool hadPrevious = false;

    ScopedEnvironmentVariable(const wchar_t* variableName, const std::wstring& value)
        : name(variableName) {
        const DWORD needed = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
        if (needed > 0) {
            std::wstring buffer(needed, L'\0');
            const DWORD got = GetEnvironmentVariableW(name.c_str(), buffer.data(), needed);
            if (got > 0 && got < needed) {
                hadPrevious = true;
                previous.assign(buffer.data(), got);
            }
        }
        if (!SetEnvironmentVariableW(name.c_str(), value.c_str())) {
            throw std::runtime_error(
                "SetEnvironmentVariableW failed, GetLastError=" +
                std::to_string(::GetLastError()));
        }
    }

    ~ScopedEnvironmentVariable() {
        if (hadPrevious) {
            SetEnvironmentVariableW(name.c_str(), previous.c_str());
        } else {
            SetEnvironmentVariableW(name.c_str(), nullptr);
        }
    }

    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;
};

void PrintUsage(const wchar_t* exe) {
    const std::string name = injector::ToUtf8(exe ? exe : L"injector.exe");
    std::cout
        << "Usage: " << name << " [--config <path>] [--check]\n"
        << "\n"
        << "No arguments: load injector.ini next to injector.exe, then launch/attach\n"
        << "and inject the configured DLLs.\n"
        << "\n"
        << "Options:\n"
        << "  -c, --config <path>  Use a specific INI config file.\n"
        << "      --check          Parse and validate the config without launching.\n"
        << "  -h, --help           Show this help.\n";
}

void PrintConfig(const injector::Config& config) {
    std::cout << "config: " << injector::ToUtf8(config.configPath.wstring()) << '\n';
    if (!config.exe.empty()) {
        std::cout << "mode: launch\n";
        std::cout << "exe: " << injector::ToUtf8(config.exe.wstring()) << '\n';
        if (!config.workingDir.empty()) {
            std::cout << "working_dir: " << injector::ToUtf8(config.workingDir.wstring()) << '\n';
        }
        if (!config.args.empty()) {
            std::cout << "args: " << injector::ToUtf8(config.args) << '\n';
        }
    } else if (config.pid != 0) {
        std::cout << "mode: attach\n";
        std::cout << "pid: " << config.pid << '\n';
    } else {
        std::cout << "mode: attach\n";
        std::cout << "process_name: " << injector::ToUtf8(config.processName) << '\n';
    }
    std::cout << "timeout_ms: " << config.timeoutMs << '\n';
    std::cout << "poll_ms: " << config.pollMs << '\n';
    std::cout << "wait_for_exit: " << (config.waitForExit ? "true" : "false") << '\n';
    for (size_t i = 0; i < config.dlls.size(); ++i) {
        std::cout << "dll[" << i << "]: " << injector::ToUtf8(config.dlls[i].wstring()) << '\n';
    }
    if (!config.graphPath.empty()) {
        std::cout << "viewer.graph_path: " << injector::ToUtf8(config.graphPath.wstring()) << '\n';
    }
}

bool StartProcess(
    const std::wstring& exe,
    const std::wstring& args,
    const std::wstring& workingDir,
    PROCESS_INFORMATION& pi) {
    std::wstring cmdLine = L"\"" + exe + L"\"";
    if (!args.empty()) {
        cmdLine += L" " + args;
    }

    std::vector<wchar_t> buffer(cmdLine.begin(), cmdLine.end());
    buffer.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);

    const BOOL ok = CreateProcessW(
        nullptr,
        buffer.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        workingDir.empty() ? nullptr : workingDir.c_str(),
        &si,
        &pi);
    return ok != FALSE;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    std::filesystem::path configPath;
    bool checkOnly = false;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"-h" || arg == L"--help") {
            PrintUsage(argv[0]);
            return 0;
        }
        if (arg == L"--check") {
            checkOnly = true;
            continue;
        }
        if (arg == L"-c" || arg == L"--config") {
            if (i + 1 >= argc) {
                std::cerr << "missing path after " << injector::ToUtf8(arg) << '\n';
                PrintUsage(argv[0]);
                return 2;
            }
            configPath = argv[++i];
            continue;
        }
        std::cerr << "unknown argument: " << injector::ToUtf8(arg) << '\n';
        PrintUsage(argv[0]);
        return 2;
    }

    try {
        if (configPath.empty()) {
            configPath = injector::DefaultConfigPath();
            if (injector::EnsureDefaultConfig(configPath)) {
                std::cout << "created default config: "
                          << injector::ToUtf8(configPath.wstring()) << '\n';
            }
        }

        const injector::Config config = injector::LoadConfig(configPath);
        injector::ValidateConfig(config);
        PrintConfig(config);

        if (checkOnly) {
            std::cout << "config check: OK\n";
            return 0;
        }

        UniqueHandle processHandle;
        UniqueHandle threadHandle;
        bool launched = false;
        DWORD pid = 0;

        if (!config.exe.empty()) {
            PROCESS_INFORMATION pi{};
            bool started = false;
            DWORD startError = 0;
            if (!config.graphPath.empty()) {
                ScopedEnvironmentVariable graphEnvOverride(
                    L"OV_GAME_GRAPHS", config.graphPath.wstring());
                started = StartProcess(
                    config.exe.wstring(), config.args, config.workingDir.wstring(), pi);
                if (!started) {
                    startError = ::GetLastError();
                }
            } else {
                started = StartProcess(
                    config.exe.wstring(), config.args, config.workingDir.wstring(), pi);
                if (!started) {
                    startError = ::GetLastError();
                }
            }
            if (!started) {
                throw std::runtime_error(
                    "StartProcess failed, GetLastError=" + std::to_string(startError));
            }
            processHandle.reset(pi.hProcess);
            threadHandle.reset(pi.hThread);
            launched = true;
            pid = pi.dwProcessId;
            std::cout << "pid: " << pid << '\n';
        } else if (config.pid != 0) {
            pid = config.pid;
            std::cout << "attaching to pid: " << pid << '\n';
        } else {
            const std::vector<DWORD> pids = injector::FindPids(config.processName);
            if (pids.empty()) {
                throw std::runtime_error(
                    "target process not found: " + injector::ToUtf8(config.processName));
            }
            if (pids.size() > 1) {
                std::string list;
                for (DWORD candidate : pids) {
                    if (!list.empty()) {
                        list += ", ";
                    }
                    list += std::to_string(candidate);
                }
                throw std::runtime_error(
                    "multiple target processes found (" + list +
                    "); set target.pid explicitly");
            }
            pid = pids.front();
            std::cout << "attaching to process " << injector::ToUtf8(config.processName)
                      << " pid: " << pid << '\n';
        }

        uintptr_t loader = 0;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(config.timeoutMs);
        for (;;) {
            try {
                loader = injector::remote_load_library(pid);
            } catch (const std::exception&) {
                loader = 0;
            }
            if (loader != 0 || std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(config.pollMs));
        }
        if (loader == 0) {
            throw std::runtime_error(
                "LoadLibraryW not found in target PID " + std::to_string(pid) +
                " within timeout");
        }
        std::cout << "loadlibw ptr: " << reinterpret_cast<const void*>(loader) << '\n';

        for (const auto& dll : config.dlls) {
            const uintptr_t base =
                injector::Inject(dll.wstring(), pid, config.timeoutMs);
            std::cout << "injected " << injector::ToUtf8(dll.filename().wstring())
                      << " at " << reinterpret_cast<const void*>(base) << '\n';
        }

        if (launched && config.waitForExit) {
            std::cout << "waiting for process exit..." << std::endl;
            WaitForSingleObject(processHandle.value, INFINITE);
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << '\n';
        return 1;
    }
}
