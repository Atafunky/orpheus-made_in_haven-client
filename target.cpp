

#include <Windows.h>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <TlHelp32.h>
#include <string>
int main()
{
    //打印自己的LoadLibrbayW的地址
    printf("LoadLibraryW: %p\n", LoadLibraryW);
    fflush(stdout);
    scanf("%*c");
    //打印所拥有的dll
    DWORD pid = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
        pid
    );
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    uintptr_t result = 0;
    if (Module32FirstW(snapshot, &entry))
    {
        do
        {
            std::wstring current =
                std::filesystem::path(entry.szExePath).filename().wstring();

            std::wcout << current << std::endl;
        } while (Module32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return 0;
}
