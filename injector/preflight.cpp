#include "injector/config.h"

#include <fstream>
#include <stdexcept>

namespace injector {
namespace {

#if defined(_M_X64)
constexpr WORD kLauncherMachine = IMAGE_FILE_MACHINE_AMD64;
#elif defined(_M_IX86)
constexpr WORD kLauncherMachine = IMAGE_FILE_MACHINE_I386;
#elif defined(_M_ARM64)
constexpr WORD kLauncherMachine = IMAGE_FILE_MACHINE_ARM64;
#else
#error Unsupported launcher architecture
#endif

void CheckImage(const std::filesystem::path& path, bool dll) {
    const std::string label = std::string(dll ? "inject.dll" : "target.exe") +
                              " (" + ToUtf8(path.wstring()) + ")";
    const auto fail = [&](const char* message) {
        throw std::runtime_error("preflight: " + label + ": " + message);
    };
    std::ifstream in(path, std::ios::binary);
    if (!in) fail("cannot read file");
    IMAGE_DOS_HEADER dos{};
    IMAGE_FILE_HEADER header{};
    DWORD signature = 0;
    WORD magic = 0;
    if (!in.read(reinterpret_cast<char*>(&dos), sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        !in.seekg(dos.e_lfanew) ||
        !in.read(reinterpret_cast<char*>(&signature), sizeof(signature)) ||
        signature != IMAGE_NT_SIGNATURE ||
        !in.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        header.SizeOfOptionalHeader < sizeof(magic) ||
        !in.read(reinterpret_cast<char*>(&magic), sizeof(magic)) ||
        (magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC && magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) ||
        !(header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE)) {
        fail("invalid Windows executable image");
    }
    const auto minimumOptionalSize = magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC
        ? sizeof(IMAGE_OPTIONAL_HEADER32) : sizeof(IMAGE_OPTIONAL_HEADER64);
    const auto optionalStart = static_cast<std::streamoff>(dos.e_lfanew) +
                               sizeof(signature) + sizeof(header);
    const auto tableEnd = optionalStart + header.SizeOfOptionalHeader +
                          header.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (header.NumberOfSections == 0 || header.SizeOfOptionalHeader < minimumOptionalSize ||
        !in.seekg(0, std::ios::end) || in.tellg() < static_cast<std::streamoff>(tableEnd)) {
        fail("truncated Windows executable image");
    }
    if (static_cast<bool>(header.Characteristics & IMAGE_FILE_DLL) != dll) {
        fail(dll ? "expected a DLL" : "expected an executable, found a DLL");
    }
    if (header.Machine != kLauncherMachine ||
        magic != (kLauncherMachine == IMAGE_FILE_MACHINE_I386 ? IMAGE_NT_OPTIONAL_HDR32_MAGIC
                                                            : IMAGE_NT_OPTIONAL_HDR64_MAGIC)) {
        fail("architecture does not match the launcher build");
    }
}

} // namespace

void PreflightImages(const Config& config) {
    if (!config.exe.empty()) CheckImage(config.exe, false);
    for (const auto& dll : config.dlls) CheckImage(dll, true);
}

} // namespace injector
