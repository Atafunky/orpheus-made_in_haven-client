#include <iostream>
#include "injector/injector.h"


#define OWEXE LR"(D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\Overwatch\_retail_\Overwatch.exe)"
#define OWDIR LR"(D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\Overwatch\_retail_)"
#define RELAYDLL  LR"(D:\Games\Overwatch.MULTi.1.74.0.0.104319-DevHackers\ORPHEUS\relay\owwfd_relay.dll)"
#define IMGUIDLL LR"(d3d11_imgui_hook.dll)"
#define POLL_SEC 0.05
#define TIMEOUT_SEC 10
bool StartProcess(const std::wstring& exe,
                  const std::wstring& args,
                  const std::wstring& workingDir,
                  HANDLE hStdOut, HANDLE hStdErr,
                  PROCESS_INFORMATION& pi);

int main()
{

    try{
        // auto pids = injector::FindPids(L"blender.exe");
        // if (pids.empty())
        // {
        //     std::cout << "target.exe not found" << std::endl;
        //     return 1;
        // }
        PROCESS_INFORMATION pi{};
        if (StartProcess(OWEXE,
                         L"--tank_Region=US --tank_Locale=zhCN --tank_AudioLocale=zhCN --BNetServer=127.0.0.1:1119 --tank_NoFullScreen=1",
                         OWDIR,
                         nullptr, nullptr, pi)){
            std::cout << "pid: " << pi.dwProcessId << std::endl;
            uintptr_t ptr = 0;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(TIMEOUT_SEC);
            do
            {
                try {ptr = injector::remote_load_library(pi.dwProcessId);}
                catch (std::exception& e) {
                    //sleep
                    std::this_thread::sleep_for(std::chrono::duration<double>(POLL_SEC));
                }
            } while (ptr == 0 && std::chrono::steady_clock::now() < deadline);

            std::cout << "loadlibw ptr: " << reinterpret_cast<const void*>(ptr) << std::endl;
            // std::this_thread::sleep_for(std::chrono::milliseconds(3000));
            auto base = injector::Inject(RELAYDLL, pi.dwProcessId);
            if ( base != 0)
            {
                std::cout << "Relay loaded into Overwatch " << "pid:" << pi.dwProcessId << " at" << reinterpret_cast<const void*>(base) << std::endl;
            }
            injector::Inject(IMGUIDLL, pi.dwProcessId);
            WaitForSingleObject(pi.hProcess, INFINITE);
            return 0;
                         }
        std::cout << "StartProcess failed" << std::endl;
        return 1;
    }
    catch (std::exception& e)
    {
        std::cout << "exception: " << e.what() << std::endl;
        return 1;
    }
}

bool StartProcess(const std::wstring& exe,
                  const std::wstring& args,           // 只包含参数，不含 exe 路径
                  const std::wstring& workingDir,     // 可为空
                  HANDLE hStdOut, HANDLE hStdErr,     // 传 nullptr 表示继承父进程
                  PROCESS_INFORMATION& pi)
{
    // 关键：命令行缓冲区必须可写，且首项是 exe 路径
    std::wstring cmdLine = L"\"" + exe + L"\"";
    if (!args.empty()) cmdLine += L" " + args;

    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (hStdOut || hStdErr) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = hStdOut;
        si.hStdError  = hStdErr;
        si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
    }

    BOOL ok = CreateProcessW(
        /*lpApplicationName*/ nullptr,   // 让系统从命令行首项解析，或直接传 exe.c_str()
        /*lpCommandLine*/     buf.data(),
        /*lpProcessAttributes*/ nullptr,
        /*lpThreadAttributes*/  nullptr,
        /*bInheritHandles*/    (hStdOut || hStdErr) ? TRUE : FALSE,
        /*dwCreationFlags*/    0,        // 见下文“常用标志”
        /*lpEnvironment*/      nullptr,  // 继承父进程环境
        /*lpCurrentDirectory*/ workingDir.empty() ? nullptr : workingDir.c_str(),
        /*lpStartupInfo*/      &si,
        /*lpProcessInformation*/ &pi
    );
    return ok != FALSE;
}