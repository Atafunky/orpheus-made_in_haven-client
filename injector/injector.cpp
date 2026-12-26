//
// Created by youyou on 2026/11/21.
//

#include "injector.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <Psapi.h>
#include <TlHelp32.h>

namespace injector{
    uintptr_t remote_load_library(DWORD pid)
    {
        // 1. 获取本地 kernel32.dll
        HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
        if (!hKernel32)
            throw std::runtime_error("GetModuleHandleW failed");

        // 2. 获取 LoadLibraryW 地址
        FARPROC address = GetProcAddress(hKernel32, "LoadLibraryW");
        if (!address)
            throw std::runtime_error("GetProcAddress failed");

        // 3. 获取实际拥有该函数地址的模块
        HMODULE owner = nullptr;

        if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address),
            &owner))
        {
            throw std::runtime_error("GetModuleHandleExW failed");
        }

        // 4. 获取模块完整路径
        wchar_t modulePath[MAX_PATH] = {};

        if (!GetModuleFileNameW(owner, modulePath, MAX_PATH))
            throw std::runtime_error("GetModuleFileNameW failed");

        std::wstring wanted =
            std::filesystem::path(modulePath).filename().wstring();

        // 5. 枚举目标进程模块
        HANDLE snapshot = CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
            pid
        );

        if (snapshot == INVALID_HANDLE_VALUE)
        {
            // DWORD err1 = GetLastError();
            // std::cout << "CreateToolhelp32Snapshot failed, GetLastError=" << err1 << std::endl;
            throw std::runtime_error("CreateToolhelp32Snapshot failed");
        }
        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);

        uintptr_t result = 0;

        if (Module32FirstW(snapshot, &entry))
        {
            do
            {
                std::wstring current =
                    std::filesystem::path(entry.szExePath).filename().wstring();
                // std::wcout << L"current: " << current << std::endl;
                // Windows 文件名不区分大小写
                if (_wcsicmp(current.c_str(), wanted.c_str()) == 0)
                {
                    // 本地地址偏移量与目标模块基址的关系
                    uintptr_t offset =
                        reinterpret_cast<uintptr_t>(address) -
                        reinterpret_cast<uintptr_t>(owner);

                    result =
                        reinterpret_cast<uintptr_t>(entry.modBaseAddr) +
                        offset;

                    break;
                }

            } while (Module32NextW(snapshot, &entry));
        }

        CloseHandle(snapshot);

        if (!result)
            throw std::runtime_error("Loader DLL not found in target process");

        return result;
    }

    std::vector<DWORD> FindPids(const std::wstring& name)
    {
        std::vector<DWORD> pids;

        HANDLE snapshot = CreateToolhelp32Snapshot(
            TH32CS_SNAPPROCESS,
            0
        );

        if (snapshot == INVALID_HANDLE_VALUE)
            return pids;

        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);

        if (Process32FirstW(snapshot, &entry))
        {
            do
            {
                if (_wcsicmp(entry.szExeFile, name.c_str()) == 0)
                {
                    pids.push_back(entry.th32ProcessID);
                }

            } while (Process32NextW(snapshot, &entry));
        }

        CloseHandle(snapshot);

        return pids;
    }

    // One module-list lookup. Returns the base, or 0. When the snapshot itself
    // could not be read, *snapshotError gets the Win32 error; the caller retries
    // those because the loader list is unstable while the target is starting.
    static uintptr_t loaded_module_once(DWORD pid, const std::filesystem::path& path,
                                        DWORD* snapshotError)
    {
        *snapshotError = 0;
        const std::wstring wanted = path.filename().wstring();

        HANDLE snapshot = CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
            pid
        );
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            *snapshotError = GetLastError();
            return 0;
        }

        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);

        uintptr_t result = 0;
        if (Module32FirstW(snapshot, &entry))
        {
            do
            {
                std::wstring current =
                    std::filesystem::path(entry.szExePath).filename().wstring();

                if (_wcsicmp(current.c_str(), wanted.c_str()) == 0)
                {
                    result = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
                    break;
                }
            } while (Module32NextW(snapshot, &entry));
        }
        else
        {
            const DWORD firstError = GetLastError();
            if (firstError == ERROR_BAD_LENGTH || firstError == ERROR_PARTIAL_COPY)
                *snapshotError = firstError;
        }

        CloseHandle(snapshot);
        return result;
    }

    uintptr_t loaded_module(DWORD pid, const std::filesystem::path& path, DWORD timeoutMs)
    {
        // While the target is still loading DLLs, its loader list changes under
        // the snapshot: CreateToolhelp32Snapshot()/Module32FirstW() can fail with
        // ERROR_BAD_LENGTH (24), ERROR_PARTIAL_COPY (299) or come back cut short.
        // MSDN explicitly says to retry ERROR_BAD_LENGTH. Treating such a failure
        // as "module not loaded" is what produced the bogus
        // "DLL did not load (thread exit 0x...)" reports.
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeoutMs);
        for (;;)
        {
            DWORD snapshotError = 0;
            const uintptr_t base = loaded_module_once(pid, path, &snapshotError);
            if (base)
                return base;
            // The list was read successfully and the module really is not there.
            if (snapshotError == 0)
                return 0;
            if (std::chrono::steady_clock::now() >= deadline)
                return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    class ScopedHandle {
    public:
        ScopedHandle() = default;
        explicit ScopedHandle(HANDLE h) : h_(h) {}
        ~ScopedHandle() { reset(); }

        ScopedHandle(const ScopedHandle&) = delete;
        ScopedHandle& operator=(const ScopedHandle&) = delete;
        ScopedHandle(ScopedHandle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
        ScopedHandle& operator=(ScopedHandle&& o) noexcept {
            if (this != &o) { reset(o.h_); o.h_ = nullptr; }
            return *this;
        }

        HANDLE get() const noexcept { return h_; }
        explicit operator bool() const noexcept { return h_ && h_ != INVALID_HANDLE_VALUE; }
        void reset(HANDLE h = nullptr) noexcept {
            if (h_ && h_ != INVALID_HANDLE_VALUE && h_ != h) CloseHandle(h_);
            h_ = h;
        }

    private:
        HANDLE h_ = nullptr;
    };

    std::runtime_error LastError(const char* what)
    {
        return std::runtime_error(std::string(what) +
            " failed, GetLastError=" + std::to_string(::GetLastError()));
    }

    uintptr_t Inject(const std::wstring& dllPath, DWORD pid, DWORD timeoutMs)
    {
        // ---------- 1. 参数校验 ----------
        std::error_code ec;
        std::filesystem::path absPath = std::filesystem::weakly_canonical(dllPath, ec);
        if (ec)
            absPath = std::filesystem::absolute(dllPath, ec);

        if (ec || !std::filesystem::is_regular_file(absPath, ec))
            throw std::invalid_argument(
                "DLL path is not a file: " + absPath.string());

        if (pid == 0 || pid == 0xFFFFFFFFu || timeoutMs == 0 || timeoutMs == INFINITE)
            throw std::invalid_argument("PID and timeout must be positive and finite");

        static_assert(sizeof(void*) == 8, "Use 64-bit build for the x64 client");

        const std::wstring dllW = absPath.wstring();

        // ---------- 2. 已加载 → 直接返回（幂等） ----------
        if (uintptr_t loaded = loaded_module(pid, dllW))
            return loaded;

        // ---------- 3. 拿目标进程里 LoadLibraryW 的真实地址 ----------
        const uintptr_t loader = remote_load_library(pid);
        if (!loader)
            throw std::runtime_error("remote_load_library returned null");

        // ---------- 4. 打开目标进程 ----------
        const DWORD access =
            PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
            PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ;

        ScopedHandle process(OpenProcess(access, FALSE, pid));
        if (!process)
            throw LastError("OpenProcess");

        // ---------- 5. 在目标进程分配内存并写入 UTF-16 路径 ----------
        std::wstring remotePath = dllW;
        remotePath.push_back(L'\0');
        const SIZE_T bytes = remotePath.size() * sizeof(wchar_t);

        LPVOID remote = VirtualAllocEx(
            process.get(), nullptr, bytes,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remote)
            throw LastError("VirtualAllocEx");

        HANDLE thread = nullptr;
        bool threadCreated  = false;   // 是否成功创建了远程线程
        bool threadFinished = false;   // 远程线程是否已结束

        try {
            SIZE_T written = 0;
            if (!WriteProcessMemory(process.get(), remote,
                                    remotePath.data(), bytes, &written))
                throw LastError("WriteProcessMemory");
            if (written != bytes)
                throw std::runtime_error(
                    "Incomplete remote write: " + std::to_string(written) +
                    "/" + std::to_string(bytes) + " bytes");

            // ---------- 6. 在目标进程里执行 LoadLibraryW(remotePath) ----------
            thread = CreateRemoteThread(
                process.get(), nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(loader),
                remote, 0, nullptr);
            if (!thread)
                throw LastError("CreateRemoteThread");
            threadCreated = true;

            // 等待远程线程返回
            const DWORD wait = WaitForSingleObject(thread, timeoutMs);
            // DWORD code = 0;
            // GetExitCodeThread(thread, &code);
            // std::cout << "wait=" << wait << " code=" << std::hex << code << std::dec << std::endl;
            if (wait == WAIT_TIMEOUT)
                throw std::runtime_error(
                    "DLL loader in PID " + std::to_string(pid) +
                    " timed out; remote path retained until process exit");
            if (wait != WAIT_OBJECT_0)
                throw LastError("WaitForSingleObject");
            threadFinished = true;

            DWORD code = 0;
            if (!GetExitCodeThread(thread, &code))
                throw LastError("GetExitCodeThread");

            // ---------- 7. 复查：LoadLibraryW 返回的 HMODULE 被 DWORD 截断，
            //              真正是否加载成功以目标进程模块快照为准。
            //              目标进程启动期间模块列表会抖动（ERROR_BAD_LENGTH /
            //              ERROR_PARTIAL_COPY），所以这里允许重试一段时间。 ----------
            uintptr_t loaded = loaded_module(pid, dllW, 2000);
            if (!loaded) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%#x", static_cast<unsigned>(code));
                if (code == 0)
                    throw std::runtime_error(
                        "LoadLibraryW returned NULL in PID " + std::to_string(pid) +
                        " (DLL rejected, or a dependency is missing): " + absPath.string());
                throw std::runtime_error(
                    "DLL load could not be confirmed in PID " + std::to_string(pid) +
                    " (LoadLibraryW returned " + buf +
                    " but the module is not in the module list): " + absPath.string());
            }

            // ---------- 8. 成功：释放远端内存 + 关线程 ----------
            VirtualFreeEx(process.get(), remote, 0, MEM_RELEASE);
            remote = nullptr;
            CloseHandle(thread);
            thread = nullptr;

            return loaded;
        }
        catch (...) {
            if (remote && !(threadCreated && !threadFinished)) {
                VirtualFreeEx(process.get(), remote, 0, MEM_RELEASE);
                remote = nullptr;
            }
            if (thread) {
                CloseHandle(thread);
                thread = nullptr;
            }
            throw;
        }
        // process 由 ScopedHandle 自动 CloseHandle
    }
}