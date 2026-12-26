/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2015-2026 Baldur Karlsson
 * Copyright (c) 2014 Crytek
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 ******************************************************************************/

// Windows backend: import address table (IAT) patching plus interception of the
// process' module loader functions, so modules that appear after registration
// are hooked as well.
//
// It is a standalone re-implementation of RenderDoc's `win32_hook.cpp`. The
// behaviour is kept equivalent, but the RenderDoc helpers (common/threading.h,
// common/common.h, strings/string_utils.h, RDOC_ASSERT, Threading::CriticalSection,
// StringFormat::Wide2UTF8, ...) are replaced with std:: and Win32 equivalents.

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "hooks.h"
#include "hooks_internal.h"
#include "hooks_win32.h"

#if defined(_WIN64)
#define HOOK_IMAGE_SNAP_BY_ORDINAL(x) IMAGE_SNAP_BY_ORDINAL64(x)
#define HOOK_IMAGE_ORDINAL(x) IMAGE_ORDINAL64(x)
#else
#define HOOK_IMAGE_SNAP_BY_ORDINAL(x) IMAGE_SNAP_BY_ORDINAL32(x)
#define HOOK_IMAGE_ORDINAL(x) IMAGE_ORDINAL32(x)
#endif

namespace
{
// -----------------------------------------------------------------------------
// Small string helpers (ASCII lower-casing is enough for library names)
// -----------------------------------------------------------------------------

std::string ToLowerAscii(const char *str)
{
  std::string result(str != nullptr ? str : "");
  for(char &c : result)
  {
    if(c >= 'A' && c <= 'Z')
      c = char(c - 'A' + 'a');
  }
  return result;
}

std::string ToLowerAscii(const std::string &str)
{
  return ToLowerAscii(str.c_str());
}

std::string WideToUtf8(const wchar_t *wide)
{
  if(wide == nullptr || wide[0] == L'\0')
    return std::string();

  const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if(length <= 0)
    return std::string();

  std::string result(size_t(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, result.data(), length, nullptr, nullptr);
  result.resize(size_t(length - 1));
  return result;
}

std::string FileNameFromPath(const std::string &path)
{
  const size_t slash = path.find_last_of("\\/");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

// -----------------------------------------------------------------------------
// State
// -----------------------------------------------------------------------------

struct ExportNames
{
  DWORD base = 0;
  // Indexed by (export ordinal - base); entries are empty for ordinal-only
  // exports, which cannot be mapped back to a name.
  std::vector<std::string> names;
};

struct ModuleHooks
{
  // Lower case library name as registered, e.g. "d3d11.dll".
  std::string libraryName;

  // First module that was found for this library. May be null when the library
  // is not loaded (or is only an API set forwarder that never appears as a
  // module), or when manual module hooking has not bound it yet.
  HMODULE module = nullptr;

  // Additional module handles, for the rare case that several copies of the
  // same library are loaded at once.
  std::vector<HMODULE> alternateModules;

  // Registered function hooks, kept sorted by FunctionHook::operator<.
  std::vector<FunctionHook> functions;

  // Fired exactly once, then moved out of the vector.
  std::vector<FunctionLoadCallback> loadedCallbacks;

  // True once `module` has been bound and original function pointers have been
  // resolved for it.
  bool functionsBound = false;

  DWORD ordinalBase = 0;
  std::vector<std::string> exportNames;
};

using InterceptCallback = std::function<HMODULE(const std::string &, HANDLE, DWORD)>;

struct HookState
{
  // Protects all of the members below. Never held across a Win32 loader call
  // (LoadLibrary/GetProcAddress/FreeLibrary) to avoid lock-order inversions
  // with the loader lock; see the comments in ApplyHooksToModule().
  std::mutex lock;

  std::vector<std::unique_ptr<ModuleHooks>> sets;
  std::map<std::string, ModuleHooks *> setsByName;

  // IAT entry -> value that was there before we patched it.
  std::map<void **, void *> installedEntries;

  std::set<std::string> ignoredLibraries;    // lower case
  // Cache of modules that do not correspond to any registered hook set, so we
  // only pay for resolving their file name once per GetProcAddress() call.
  std::set<HMODULE> unboundModules;

  InterceptCallback interceptLoad;

  HMODULE ownModule = nullptr;
  std::string ownModuleName;

  std::atomic<bool> hookAllModules{true};
  std::atomic<int> suppressCount{0};
  std::atomic<bool> invokingCallbacks{false};
  std::atomic<bool> missedOrdinals{false};
};

HookState *g_State = nullptr;
std::once_flag g_InitOnce;

// -----------------------------------------------------------------------------
// Loader functions that are intercepted internally
// -----------------------------------------------------------------------------

HMODULE WINAPI Hooked_LoadLibraryExA(LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
HMODULE WINAPI Hooked_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
HMODULE WINAPI Hooked_LoadLibraryA(LPCSTR lpLibFileName);
HMODULE WINAPI Hooked_LoadLibraryW(LPCWSTR lpLibFileName);
FARPROC WINAPI Hooked_GetProcAddress(HMODULE hModule, LPCSTR lpProcName);

bool IsInterceptedLoaderFunction(const std::string &function)
{
  return function == "LoadLibraryA" || function == "LoadLibraryW" ||
         function == "LoadLibraryExA" || function == "LoadLibraryExW" ||
         function == "GetProcAddress";
}

// -----------------------------------------------------------------------------
// Registry helpers. All of these require HookState::lock to be held.
// -----------------------------------------------------------------------------

ModuleHooks *FindSet(const std::string &libraryName)
{
  const auto it = g_State->setsByName.find(libraryName);
  return it == g_State->setsByName.end() ? nullptr : it->second;
}

ModuleHooks &GetOrCreateSet(const std::string &libraryName)
{
  if(ModuleHooks *existing = FindSet(libraryName))
    return *existing;

  g_State->sets.push_back(std::make_unique<ModuleHooks>());
  ModuleHooks *created = g_State->sets.back().get();
  created->libraryName = libraryName;
  g_State->setsByName[libraryName] = created;
  return *created;
}

void AddFunctionLocked(ModuleHooks &set, const FunctionHook &hook)
{
  const auto position =
      std::lower_bound(set.functions.begin(), set.functions.end(), hook,
                       [](const FunctionHook &a, const FunctionHook &b) {
                         return a.function < b.function;
                       });

  if(position != set.functions.end() && position->function == hook.function)
  {
    // Re-registration (e.g. RegisterHooks() called twice) updates in place so
    // the hook list never grows duplicate entries.
    position->orig = hook.orig;
    position->hook = hook.hook;
    return;
  }

  set.functions.insert(position, hook);
}

void ForgetUnboundModule(HMODULE module)
{
  g_State->unboundModules.erase(module);
}

void RegisterLoaderHooksLocked()
{
  struct LoaderHook
  {
    const char *function;
    void *hook;
  };

  static const LoaderHook loaderHooks[] = {
      {"LoadLibraryA", reinterpret_cast<void *>(&Hooked_LoadLibraryA)},
      {"LoadLibraryW", reinterpret_cast<void *>(&Hooked_LoadLibraryW)},
      {"LoadLibraryExA", reinterpret_cast<void *>(&Hooked_LoadLibraryExA)},
      {"LoadLibraryExW", reinterpret_cast<void *>(&Hooked_LoadLibraryExW)},
      {"GetProcAddress", reinterpret_cast<void *>(&Hooked_GetProcAddress)},
  };

  // Windows 10+ forwards the kernel32 loader exports through API set stubs, and
  // some modules import directly from those names, so hook both.
  static const char *const apiSetLibraries[] = {
      "api-ms-win-core-libraryloader-l1-1-0.dll",
      "api-ms-win-core-libraryloader-l1-1-1.dll",
      "api-ms-win-core-libraryloader-l1-1-2.dll",
      "api-ms-win-core-libraryloader-l1-2-0.dll",
      "api-ms-win-core-libraryloader-l1-2-1.dll",
  };

  for(const LoaderHook &loaderHook : loaderHooks)
  {
    AddFunctionLocked(GetOrCreateSet("kernel32.dll"),
                      FunctionHook(loaderHook.function, nullptr, loaderHook.hook));
  }

  for(const char *apiSet : apiSetLibraries)
  {
    for(const LoaderHook &loaderHook : loaderHooks)
      AddFunctionLocked(GetOrCreateSet(apiSet),
                        FunctionHook(loaderHook.function, nullptr, loaderHook.hook));
  }
}

void InitHookState()
{
  // Intentionally leaked: the loader interception can still be entered while
  // the process tears down its static objects.
  g_State = new HookState();

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    RegisterLoaderHooksLocked();
  }

  // Identify the module that contains this code. It is never patched, which is
  // what allows the hooks to call the real loader functions directly.
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&g_State), &g_State->ownModule);

  wchar_t ownPath[1024] = {};
  if(g_State->ownModule != nullptr &&
     GetModuleFileNameW(g_State->ownModule, ownPath, ARRAYSIZE(ownPath)) != 0)
  {
    g_State->ownModuleName = ToLowerAscii(FileNameFromPath(WideToUtf8(ownPath)));
  }
}

void EnsureInit()
{
  std::call_once(g_InitOnce, InitHookState);
}

// -----------------------------------------------------------------------------
// Module discovery
// -----------------------------------------------------------------------------

struct LoadedModule
{
  std::string name;
  HMODULE module;
};

std::vector<LoadedModule> SnapshotModules()
{
  std::vector<LoadedModule> modules;

  HANDLE snapshot = INVALID_HANDLE_VALUE;
  for(int attempt = 0; attempt < 10; attempt++)
  {
    snapshot =
        CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if(snapshot != INVALID_HANDLE_VALUE)
      break;
    // The module list can change while it is being snapshotted.
    if(GetLastError() != ERROR_BAD_LENGTH)
      break;
  }

  if(snapshot == INVALID_HANDLE_VALUE)
  {
    HOOKS_ERROR("CreateToolhelp32Snapshot() failed with error %lu", GetLastError());
    return modules;
  }

  MODULEENTRY32W entry = {};
  entry.dwSize = sizeof(entry);

  if(Module32FirstW(snapshot, &entry))
  {
    do
    {
      modules.push_back({WideToUtf8(entry.szModule), entry.hModule});
    } while(Module32NextW(snapshot, &entry));
  }

  CloseHandle(snapshot);
  return modules;
}

// Modules whose IAT is intentionally left alone. These are loader-adjacent
// system libraries that call GetProcAddress/LoadLibrary internally (patching
// them risks recursion and crashes) plus overlay/hooking DLLs that do their own
// patching, where interfering leads to crashes.
bool IsDefaultIgnoredModule(const std::string &lowerName)
{
  static const char *const exactIgnored[] = {
      "kernel32.dll",     "powrprof.dll",       "coremessaging.dll", "opengl32.dll",
      "gdi32.dll",        "gdi32full.dll",      "windows.storage.dll", "nvoglv32.dll",
      "nvoglv64.dll",     "vulkan-1.dll",       "atio6axx.dll",      "atioglxx.dll",
      "nvcuda.dll",
  };

  static const char *const prefixIgnored[] = {
      "cudart",    "msvcr",    "msvcp",  "nv-vk", "amdvlk",  "igvk", "nvopencl",
      "nvapi",
      // The C/C++ runtime calls GetProcAddress/LoadLibrary internally and tears
      // the process down after other DLLs have been unloaded; patching its
      // imports leaves dangling pointers while the process exits.
      "vcruntime", "ucrtbase", "msvcrt", "concrt", "vccorlib",
  };

  static const char *const substringIgnored[] = {
      "fraps",
      "gameoverlayrenderer",
  };

  for(const char *ignored : exactIgnored)
  {
    if(lowerName == ignored)
      return true;
  }

  for(const char *ignored : prefixIgnored)
  {
    const size_t length = strlen(ignored);
    if(lowerName.size() >= length && lowerName.compare(0, length, ignored) == 0)
      return true;
  }

  for(const char *ignored : substringIgnored)
  {
    if(lowerName.find(ignored) != std::string::npos)
      return true;
  }

  return false;
}

bool IsAPISetLibrary(const std::string &name)
{
  if(name.find('\\') != std::string::npos || name.find('/') != std::string::npos)
    return false;

  static const char prefix[] = "api-ms-win";
  const size_t length = sizeof(prefix) - 1;
  return name.size() >= length && ToLowerAscii(name).compare(0, length, prefix) == 0;
}

// -----------------------------------------------------------------------------
// PE parsing
// -----------------------------------------------------------------------------

bool ReadImageHeaders(HMODULE module, const BYTE **baseOut, const IMAGE_NT_HEADERS **ntOut)
{
  const BYTE *base = reinterpret_cast<const BYTE *>(module);
  if(base == nullptr)
    return false;

  const auto *dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  if(dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
    return false;

  const LONG peOffset = dosHeader->e_lfanew;
  if(peOffset <= 0 || peOffset > 0x1000)
    return false;

  const auto *ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + peOffset);
  if(ntHeaders->Signature != IMAGE_NT_SIGNATURE)
    return false;

  const WORD expectedMagic =
      sizeof(void *) == 8 ? IMAGE_NT_OPTIONAL_HDR64_MAGIC : IMAGE_NT_OPTIONAL_HDR32_MAGIC;
  if(ntHeaders->OptionalHeader.Magic != expectedMagic)
    return false;

  *baseOut = base;
  *ntOut = ntHeaders;
  return true;
}

// Builds the ordinal -> name mapping from the export directory. The vector is
// indexed by (ordinal - base) so that an ordinal import can be translated.
ExportNames ReadExportNames(HMODULE module)
{
  ExportNames result;

  const BYTE *base = nullptr;
  const IMAGE_NT_HEADERS *ntHeaders = nullptr;
  if(!ReadImageHeaders(module, &base, &ntHeaders))
    return result;

  const IMAGE_OPTIONAL_HEADER &optionalHeader = ntHeaders->OptionalHeader;
  const IMAGE_DATA_DIRECTORY &directory =
      optionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];

  const DWORD exportRva = directory.VirtualAddress;
  if(exportRva == 0 || exportRva >= optionalHeader.SizeOfImage)
    return result;
  if(uint64_t(exportRva) + sizeof(IMAGE_EXPORT_DIRECTORY) > optionalHeader.SizeOfImage)
    return result;
  if(directory.Size != 0 && uint64_t(exportRva) + directory.Size > optionalHeader.SizeOfImage)
    return result;

  const auto *exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(base + exportRva);
  const DWORD functionCount = exports->NumberOfFunctions;
  const DWORD nameCount = exports->NumberOfNames;

  // Sanity limit; a real module never has millions of exports.
  if(functionCount == 0 || functionCount > 0x100000 || nameCount > functionCount)
    return result;

  const auto rvaFits = [&](DWORD rva, uint64_t bytes) {
    return rva != 0 && uint64_t(rva) + bytes <= optionalHeader.SizeOfImage;
  };

  if(!rvaFits(exports->AddressOfNameOrdinals, uint64_t(nameCount) * sizeof(WORD)) ||
     !rvaFits(exports->AddressOfNames, uint64_t(nameCount) * sizeof(DWORD)))
    return result;

  const auto *nameOrdinals = reinterpret_cast<const WORD *>(base + exports->AddressOfNameOrdinals);
  const auto *names = reinterpret_cast<const DWORD *>(base + exports->AddressOfNames);

  result.base = exports->Base;
  result.names.resize(functionCount);

  for(DWORD i = 0; i < nameCount; i++)
  {
    const WORD index = nameOrdinals[i];
    if(index >= functionCount)
      continue;

    const DWORD nameRva = names[i];
    if(!rvaFits(nameRva, 1))
      continue;

    const char *name = reinterpret_cast<const char *>(base + nameRva);
    if(name[0] == '\0')
      continue;

    result.names[index] = name;
  }

  return result;
}

const FunctionHook *FindFunction(const std::vector<FunctionHook> &functions,
                                 const std::string &name)
{
  const auto position = std::lower_bound(functions.begin(), functions.end(), name,
                                         [](const FunctionHook &hook, const std::string &value) {
                                           return hook.function < value;
                                         });
  if(position != functions.end() && position->function == name)
    return &*position;
  return nullptr;
}

// -----------------------------------------------------------------------------
// IAT patching
// -----------------------------------------------------------------------------

enum class PatchResult
{
  Patched,
  AlreadyPatched,
  Failed,
};

PatchResult PatchImportEntry(void **entry, const FunctionHook &hook)
{
  if(*entry == hook.hook)
    return PatchResult::AlreadyPatched;

  DWORD oldProtection = 0;
  if(!VirtualProtect(entry, sizeof(void *), PAGE_READWRITE, &oldProtection))
  {
    HOOKS_ERROR("VirtualProtect(%p) failed to make the IAT entry writable (error %lu)", entry,
                GetLastError());
    return PatchResult::Failed;
  }

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    // emplace keeps the first original value across re-hooks.
    g_State->installedEntries.emplace(entry, *entry);
    *entry = hook.hook;
  }

  DWORD ignored = 0;
  if(!VirtualProtect(entry, sizeof(void *), oldProtection, &ignored))
  {
    HOOKS_ERROR("VirtualProtect(%p) failed to restore the IAT entry protection (error %lu)", entry,
                GetLastError());
  }

  return PatchResult::Patched;
}

// Resolves the original function pointers for a library that just became
// available, records its export names and marks it bound.
//
// Loader calls (GetProcAddress) are deliberately made without HookState::lock.
void BindModule(const std::string &lowerName, HMODULE module)
{
  if(module == nullptr || module == g_State->ownModule)
    return;

  ModuleHooks *set = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    set = FindSet(lowerName);
  }
  if(set == nullptr)
    return;

  HMODULE currentModule = nullptr;
  bool wasBound = false;
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    currentModule = set->module;
    wasBound = set->functionsBound;
  }

  if(currentModule == module)
    return;

  bool rebind = false;
  if(currentModule != nullptr && wasBound)
  {
    // If the old module is still loaded at the same file name this is simply a
    // second copy of the library, otherwise the library was replaced and all
    // original pointers are stale.
    wchar_t oldPath[1024] = {};
    const bool oldStillLoaded =
        GetModuleFileNameW(currentModule, oldPath, ARRAYSIZE(oldPath)) != 0;
    if(oldStillLoaded && ToLowerAscii(FileNameFromPath(WideToUtf8(oldPath))) == lowerName)
    {
      std::lock_guard<std::mutex> lock(g_State->lock);
      if(std::find(set->alternateModules.begin(), set->alternateModules.end(), module) ==
         set->alternateModules.end())
        set->alternateModules.push_back(module);
      ForgetUnboundModule(module);
      HOOKS_DEBUG("%s: additional copy of the library at %p", lowerName.c_str(), module);
      return;
    }

    HOOKS_WARN("%s moved from %p to %p, re-initialising original function pointers",
               lowerName.c_str(), currentModule, module);
    rebind = true;
  }

  std::vector<FunctionHook> functions;
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    functions = set->functions;
  }

  struct OriginalBinding
  {
    void **slot;
    void *value;
  };
  std::vector<OriginalBinding> originals;
  originals.reserve(functions.size());

  for(const FunctionHook &hook : functions)
  {
    if(hook.orig == nullptr)
      continue;
    // On a fresh bind only fill in pointers that are still null (an earlier
    // alias may already have provided the real address). On a rebind every
    // pointer must be refreshed because the old module is gone.
    if(!rebind && *hook.orig != nullptr)
      continue;

    void *address = reinterpret_cast<void *>(GetProcAddress(module, hook.function.c_str()));
    originals.push_back({hook.orig, address});
  }

  const ExportNames exports = ReadExportNames(module);

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    set->module = module;
    set->functionsBound = true;
    set->ordinalBase = exports.base;
    set->exportNames = exports.names;
    for(const OriginalBinding &original : originals)
      *original.slot = original.value;
    ForgetUnboundModule(module);
  }

  HOOKS_DEBUG("%s bound to module %p (%zu exports, base ordinal %u)", lowerName.c_str(), module,
              size_t(exports.names.size()), exports.base);
}

// Applies all matching hooks to the imports of one module.
void ApplyHooksToModule(const std::string &moduleName, HMODULE module)
{
  if(module == nullptr || module == g_State->ownModule)
    return;

  const std::string lowerName = ToLowerAscii(moduleName);
  if(lowerName.empty() || lowerName == g_State->ownModuleName)
    return;
  if(IsDefaultIgnoredModule(lowerName))
    return;

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    if(g_State->ignoredLibraries.find(lowerName) != g_State->ignoredLibraries.end())
      return;
  }

  wchar_t modulePath[1024] = {};
  if(GetModuleFileNameW(module, modulePath, ARRAYSIZE(modulePath)) == 0)
    return;

  // Windows 11 hotpatch "DLLs" under WinSxS are not real modules and cannot be
  // loaded by path; leave them alone.
  if(lowerName.find("hotpatch") != std::string::npos)
  {
    std::wstring lowerPath(modulePath);
    for(wchar_t &c : lowerPath)
      c = wchar_t(towlower(c));
    if(lowerPath.find(L"\\windows\\winsxs\\") != std::wstring::npos)
      return;
  }

  // Pin the module for the duration of the scan, so it cannot be unloaded
  // between the snapshot and the IAT access below.
  const HMODULE pinned = LoadLibraryW(modulePath);
  if(pinned == nullptr)
  {
    HOOKS_WARN("could not pin %s while hooking its imports (error %lu)", lowerName.c_str(),
               GetLastError());
    return;
  }
  if(pinned != module)
  {
    // The path resolved to a different module than the snapshot entry, e.g.
    // because a newer copy was loaded. Not safe to patch the stale handle.
    FreeLibrary(pinned);
    return;
  }

  const BYTE *constBase = nullptr;
  const IMAGE_NT_HEADERS *ntHeaders = nullptr;
  if(!ReadImageHeaders(module, &constBase, &ntHeaders))
  {
    FreeLibrary(pinned);
    return;
  }

  // The import thunks themselves are written to below, so keep a mutable view
  // of the image base. Only the IAT entries inside it are modified.
  BYTE *base = const_cast<BYTE *>(constBase);

  const IMAGE_OPTIONAL_HEADER &optionalHeader = ntHeaders->OptionalHeader;
  const DWORD importRva = optionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
  if(importRva == 0 || importRva >= optionalHeader.SizeOfImage)
  {
    FreeLibrary(pinned);
    return;
  }
  if(uint64_t(importRva) + sizeof(IMAGE_IMPORT_DESCRIPTOR) > optionalHeader.SizeOfImage)
  {
    FreeLibrary(pinned);
    return;
  }

  // Snapshot of the hook data for each hook set this module imports from, taken
  // under the lock. Keeping it local means no locking is needed while walking
  // the (potentially large) import descriptors below.
  struct SetSnapshot
  {
    std::vector<FunctionHook> functions;
    std::vector<std::string> exportNames;
    DWORD ordinalBase = 0;
    bool bound = false;
    bool namesLoaded = false;
  };

  std::map<ModuleHooks *, SetSnapshot> snapshots;
  bool stopModule = false;

  const auto *importDesc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + importRva);
  for(; !stopModule && importDesc->Name != 0; importDesc++)
  {
    if(importDesc->Name >= optionalHeader.SizeOfImage ||
       importDesc->OriginalFirstThunk == 0 ||
       importDesc->OriginalFirstThunk >= optionalHeader.SizeOfImage ||
       importDesc->FirstThunk >= optionalHeader.SizeOfImage)
      continue;

    const char *importedLibrary = reinterpret_cast<const char *>(base + importDesc->Name);
    if(importedLibrary[0] == '\0')
      continue;

    ModuleHooks *set = nullptr;
    {
      std::lock_guard<std::mutex> lock(g_State->lock);
      set = FindSet(ToLowerAscii(importedLibrary));
    }
    if(set == nullptr)
      continue;

    SetSnapshot &snapshot = snapshots[set];
    if(snapshot.functions.empty())
    {
      std::lock_guard<std::mutex> lock(g_State->lock);
      snapshot.functions = set->functions;
      snapshot.ordinalBase = set->ordinalBase;
      snapshot.bound = set->functionsBound;
    }
    if(snapshot.functions.empty())
      continue;

    const auto *originalThunks =
        reinterpret_cast<const IMAGE_THUNK_DATA *>(base + importDesc->OriginalFirstThunk);
    auto *importThunks = reinterpret_cast<IMAGE_THUNK_DATA *>(base + importDesc->FirstThunk);

    for(; originalThunks->u1.AddressOfData != 0; originalThunks++, importThunks++)
    {
      std::string importedFunction;

      if(HOOK_IMAGE_SNAP_BY_ORDINAL(originalThunks->u1.AddressOfData))
      {
        const WORD ordinal = WORD(HOOK_IMAGE_ORDINAL(originalThunks->u1.AddressOfData));

        if(!snapshot.namesLoaded)
        {
          std::lock_guard<std::mutex> lock(g_State->lock);
          snapshot.exportNames = set->exportNames;
          snapshot.namesLoaded = true;
        }

        if(ordinal < snapshot.ordinalBase ||
           size_t(ordinal - snapshot.ordinalBase) >= snapshot.exportNames.size() ||
           snapshot.exportNames[ordinal - snapshot.ordinalBase].empty())
        {
          // The name behind this ordinal is not known yet (the exporting
          // library has not been discovered). A second pass will retry.
          if(!snapshot.bound)
            g_State->missedOrdinals = true;
          HOOKS_DEBUG("%s imports ordinal %u from %s which has no name yet", lowerName.c_str(),
                      uint32_t(ordinal), importedLibrary);
          continue;
        }

        importedFunction = snapshot.exportNames[ordinal - snapshot.ordinalBase];
      }
      else
      {
        const auto *importByName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(
            base + originalThunks->u1.AddressOfData);
        importedFunction = reinterpret_cast<const char *>(importByName->Name);
      }

      const FunctionHook *function = FindFunction(snapshot.functions, importedFunction);
      if(function == nullptr)
        continue;

      void **iatEntry = reinterpret_cast<void **>(&importThunks->u1.Function);
      const PatchResult result = PatchImportEntry(iatEntry, *function);

      if(result == PatchResult::Failed)
      {
        stopModule = true;
        break;
      }

      if(result == PatchResult::Patched)
      {
        HOOKS_DEBUG("%s: patched %s!%s", lowerName.c_str(), importedLibrary,
                    importedFunction.c_str());
      }

      if(result == PatchResult::AlreadyPatched && !g_State->missedOrdinals.load())
      {
        // Every earlier import of this module was already ours, so the module
        // has been processed before; there is no point walking the rest.
        stopModule = true;
        break;
      }
    }
  }

  FreeLibrary(pinned);
}

void FireLoadedCallbacks()
{
  if(g_State->invokingCallbacks.exchange(true))
    return;

  struct PendingCallback
  {
    FunctionLoadCallback callback;
    HMODULE module;
    std::string libraryName;
  };

  std::vector<PendingCallback> pending;
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    for(std::unique_ptr<ModuleHooks> &set : g_State->sets)
    {
      if(set->module == nullptr)
        continue;

      for(FunctionLoadCallback &callback : set->loadedCallbacks)
      {
        if(callback)
          pending.push_back({std::move(callback), set->module, set->libraryName});
      }
      set->loadedCallbacks.clear();
    }
  }

  for(PendingCallback &entry : pending)
  {
    HOOKS_DEBUG("firing load callback for %s (%p)", entry.libraryName.c_str(), entry.module);
    try
    {
      entry.callback(reinterpret_cast<void *>(entry.module), entry.libraryName.c_str());
    }
    catch(...)
    {
      HOOKS_ERROR("library load callback for %s threw an exception", entry.libraryName.c_str());
    }
  }

  g_State->invokingCallbacks = false;
}

void HookAllModules()
{
  if(!g_State->hookAllModules.load())
    return;

  const std::vector<LoadedModule> modules = SnapshotModules();

  // Bind first: original function pointers and ordinal names must be available
  // before any IAT entry is patched, otherwise a hook could run with a null
  // original pointer.
  for(const LoadedModule &module : modules)
    BindModule(ToLowerAscii(module.name), module.module);

  for(const LoadedModule &module : modules)
    ApplyHooksToModule(module.name, module.module);

  FireLoadedCallbacks();
}

void ApplyAllHooks()
{
  HookAllModules();

  if(g_State->missedOrdinals.load())
  {
    HOOKS_DEBUG("ordinal names were missing on the first pass, applying hooks again");
    // Keep the flag set during the second pass so that the already-patched
    // early exit does not stop a module before its ordinal imports are seen.
    HookAllModules();
    g_State->missedOrdinals = false;
  }
}

// -----------------------------------------------------------------------------
// Loader hooks
// -----------------------------------------------------------------------------

bool IsHookingSuppressed()
{
  return g_State->suppressCount.load(std::memory_order_relaxed) > 0;
}

HMODULE WINAPI Hooked_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags)
{
  EnsureInit();

  if(lpLibFileName == nullptr)
    return LoadLibraryExW(lpLibFileName, hFile, dwFlags);

  bool rescan = !IsHookingSuppressed();

  InterceptCallback intercept;
  if(rescan)
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    intercept = g_State->interceptLoad;
  }

  if(intercept)
  {
    HMODULE intercepted = intercept(WideToUtf8(lpLibFileName), hFile, dwFlags);
    if(intercepted != nullptr)
      return intercepted;
    rescan = false;
  }

  if(rescan)
  {
    // A load that resolves to an already loaded module cannot introduce new
    // imports, so skip the rescan for it. Search-order flags do not change
    // whether an already loaded module is reused, hence they are ignored for
    // this decision.
    DWORD flagsWithoutSearchOrder = dwFlags;
    if(wcschr(lpLibFileName, L'\\') == nullptr && wcschr(lpLibFileName, L'/') == nullptr)
    {
      flagsWithoutSearchOrder &= ~(LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                   LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS |
                                   LOAD_WITH_ALTERED_SEARCH_PATH);
#ifdef LOAD_LIBRARY_SAFE_CURRENT_DIRS
      flagsWithoutSearchOrder &= ~LOAD_LIBRARY_SAFE_CURRENT_DIRS;
#endif
    }

    if(flagsWithoutSearchOrder == 0 && GetModuleHandleW(lpLibFileName) != nullptr)
      rescan = false;

    if((dwFlags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)) != 0)
      rescan = false;
  }

  SetLastError(S_OK);

  HMODULE module = LoadLibraryExW(lpLibFileName, hFile, dwFlags);
  const DWORD lastError = GetLastError();

  HOOKS_DEBUG("LoadLibraryW(%ls) -> %p (rescan=%d)", lpLibFileName, (void *)module, rescan ? 1 : 0);

  if(rescan && module != nullptr && !IsAPISetLibrary(WideToUtf8(lpLibFileName)))
    HookAllModules();

  SetLastError(lastError);
  return module;
}

HMODULE WINAPI Hooked_LoadLibraryExA(LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags)
{
  EnsureInit();

  if(lpLibFileName == nullptr)
    return LoadLibraryExA(lpLibFileName, hFile, dwFlags);

  bool rescan = !IsHookingSuppressed();

  InterceptCallback intercept;
  if(rescan)
  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    intercept = g_State->interceptLoad;
  }

  if(intercept)
  {
    HMODULE intercepted = intercept(std::string(lpLibFileName), hFile, dwFlags);
    if(intercepted != nullptr)
      return intercepted;
    rescan = false;
  }

  if(rescan)
  {
    DWORD flagsWithoutSearchOrder = dwFlags;
    if(strchr(lpLibFileName, '\\') == nullptr && strchr(lpLibFileName, '/') == nullptr)
    {
      flagsWithoutSearchOrder &= ~(LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                   LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS |
                                   LOAD_WITH_ALTERED_SEARCH_PATH);
#ifdef LOAD_LIBRARY_SAFE_CURRENT_DIRS
      flagsWithoutSearchOrder &= ~LOAD_LIBRARY_SAFE_CURRENT_DIRS;
#endif
    }

    if(flagsWithoutSearchOrder == 0 && GetModuleHandleA(lpLibFileName) != nullptr)
      rescan = false;

    if((dwFlags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)) != 0)
      rescan = false;
  }

  SetLastError(S_OK);

  HMODULE module = LoadLibraryExA(lpLibFileName, hFile, dwFlags);
  const DWORD lastError = GetLastError();

  if(rescan && module != nullptr && !IsAPISetLibrary(lpLibFileName))
    HookAllModules();

  SetLastError(lastError);
  return module;
}

HMODULE WINAPI Hooked_LoadLibraryA(LPCSTR lpLibFileName)
{
  return Hooked_LoadLibraryExA(lpLibFileName, nullptr, 0);
}

HMODULE WINAPI Hooked_LoadLibraryW(LPCWSTR lpLibFileName)
{
  return Hooked_LoadLibraryExW(lpLibFileName, nullptr, 0);
}

bool IsOrdinalProcName(LPCSTR procName)
{
  return reinterpret_cast<uintptr_t>(procName) <= 0xFFFF;
}

FARPROC WINAPI Hooked_GetProcAddress(HMODULE hModule, LPCSTR lpProcName)
{
  EnsureInit();

  if(hModule == nullptr || lpProcName == nullptr || hModule == g_State->ownModule)
    return GetProcAddress(hModule, lpProcName);

  if(IsHookingSuppressed())
    return GetProcAddress(hModule, lpProcName);

  const bool byOrdinal = IsOrdinalProcName(lpProcName);

  HOOKS_DEBUG("GetProcAddress mod=%p name=%s", (void *)hModule, byOrdinal ? "<ordinal>" : lpProcName);

  for(int attempt = 0; attempt < 2; attempt++)
  {
    ModuleHooks *set = nullptr;
    std::vector<FunctionHook> functions;
    std::vector<std::string> exportNames;
    DWORD ordinalBase = 0;
    bool knownUnbound = false;

    {
      std::lock_guard<std::mutex> lock(g_State->lock);
      for(std::unique_ptr<ModuleHooks> &candidate : g_State->sets)
      {
        const bool matches = candidate->module == hModule ||
                             std::find(candidate->alternateModules.begin(),
                                       candidate->alternateModules.end(),
                                       hModule) != candidate->alternateModules.end();
        if(matches)
        {
          set = candidate.get();
          break;
        }
      }

      if(set != nullptr)
      {
        functions = set->functions;
        exportNames = set->exportNames;
        ordinalBase = set->ordinalBase;
      }
      else
      {
        knownUnbound = g_State->unboundModules.find(hModule) != g_State->unboundModules.end();
      }
    }

    if(set == nullptr)
    {
      if(knownUnbound)
        return GetProcAddress(hModule, lpProcName);

      // The module may have appeared without passing through the intercepted
      // loader functions. Resolve its name once and try to bind it.
      wchar_t modulePath[1024] = {};
      if(GetModuleFileNameW(hModule, modulePath, ARRAYSIZE(modulePath)) == 0)
        return GetProcAddress(hModule, lpProcName);

      const std::string libraryName =
          ToLowerAscii(FileNameFromPath(WideToUtf8(modulePath)));

      bool haveSet = false;
      {
        std::lock_guard<std::mutex> lock(g_State->lock);
        haveSet = FindSet(libraryName) != nullptr;
      }

      if(!haveSet)
      {
        std::lock_guard<std::mutex> lock(g_State->lock);
        g_State->unboundModules.insert(hModule);
        return GetProcAddress(hModule, lpProcName);
      }

      BindModule(libraryName, hModule);
      continue;
    }

    if(functions.empty())
      return GetProcAddress(hModule, lpProcName);

    std::string lookupName;
    if(byOrdinal)
    {
      const WORD ordinal = WORD(reinterpret_cast<uintptr_t>(lpProcName) & 0xFFFF);
      if(ordinal < ordinalBase)
      {
        HOOKS_ERROR("ordinal %u is below the ordinal base %u of %s", uint32_t(ordinal),
                    uint32_t(ordinalBase), set->libraryName.c_str());
        return GetProcAddress(hModule, lpProcName);
      }

      const size_t index = size_t(ordinal - ordinalBase);
      if(index >= exportNames.size() || exportNames[index].empty())
        return GetProcAddress(hModule, lpProcName);

      lookupName = exportNames[index];
    }
    else
    {
      lookupName = lpProcName;
    }

    const FunctionHook *function = FindFunction(functions, lookupName);
    if(function == nullptr)
      return GetProcAddress(hModule, lpProcName);

    const FARPROC realFunction = GetProcAddress(hModule, lpProcName);
    if(realFunction == nullptr)
      return nullptr;

    return reinterpret_cast<FARPROC>(function->hook);
  }

  return GetProcAddress(hModule, lpProcName);
}
}

// -----------------------------------------------------------------------------
// Public API (Windows implementation)
// -----------------------------------------------------------------------------

void LibraryHooks::BeginHookRegistration()
{
  EnsureInit();

  std::lock_guard<std::mutex> lock(g_State->lock);
  g_State->unboundModules.clear();
}

void LibraryHooks::EndHookRegistration()
{
  EnsureInit();

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    for(std::unique_ptr<ModuleHooks> &set : g_State->sets)
      std::sort(set->functions.begin(), set->functions.end());
  }

  ApplyAllHooks();
}

void LibraryHooks::RegisterFunctionHook(const char *libraryName, const FunctionHook &hook)
{
  EnsureInit();

  if(libraryName == nullptr || hook.function.empty() || hook.hook == nullptr)
  {
    HOOKS_ERROR("invalid function hook registration");
    return;
  }

  const std::string lowerName = ToLowerAscii(libraryName);

  static const char apiSetLoaderPrefix[] = "api-ms-win-core-libraryloader";
  const bool isApiSetLoader =
      lowerName.compare(0, sizeof(apiSetLoaderPrefix) - 1, apiSetLoaderPrefix) == 0;

  if((lowerName == "kernel32.dll" || isApiSetLoader) &&
     IsInterceptedLoaderFunction(hook.function))
  {
    HOOKS_ERROR("cannot hook %s!%s: the loader functions are intercepted internally",
                libraryName, hook.function.c_str());
    return;
  }

  std::lock_guard<std::mutex> lock(g_State->lock);
  AddFunctionLocked(GetOrCreateSet(lowerName), hook);
  g_State->unboundModules.clear();
}

void LibraryHooks::RegisterLibraryHook(const char *libraryName, FunctionLoadCallback loadedCallback)
{
  EnsureInit();

  if(libraryName == nullptr)
    return;

  std::lock_guard<std::mutex> lock(g_State->lock);
  ModuleHooks &set = GetOrCreateSet(ToLowerAscii(libraryName));
  if(loadedCallback)
    set.loadedCallbacks.push_back(std::move(loadedCallback));
  g_State->unboundModules.clear();
}

void LibraryHooks::IgnoreLibrary(const char *libraryName)
{
  EnsureInit();

  if(libraryName == nullptr)
    return;

  std::lock_guard<std::mutex> lock(g_State->lock);
  g_State->ignoredLibraries.insert(ToLowerAscii(libraryName));
}

void LibraryHooks::RemoveHooks()
{
  RemoveHookCallbacks();
  EnsureInit();

  std::lock_guard<std::mutex> lock(g_State->lock);
  for(const auto &entry : g_State->installedEntries)
  {
    void **iatEntry = entry.first;

    DWORD oldProtection = 0;
    if(!VirtualProtect(iatEntry, sizeof(void *), PAGE_READWRITE, &oldProtection))
    {
      HOOKS_ERROR("VirtualProtect(%p) failed while removing a hook (error %lu)", iatEntry,
                  GetLastError());
      continue;
    }

    *iatEntry = entry.second;

    DWORD ignored = 0;
    if(!VirtualProtect(iatEntry, sizeof(void *), oldProtection, &ignored))
      HOOKS_ERROR("VirtualProtect(%p) failed while restoring protection (error %lu)", iatEntry,
                  GetLastError());
  }

  g_State->installedEntries.clear();
}

void LibraryHooks::Refresh()
{
  EnsureInit();

  {
    std::lock_guard<std::mutex> lock(g_State->lock);
    g_State->unboundModules.clear();
  }

  ApplyAllHooks();
}

void LibraryHooks::ReplayInitialise()
{
  // Nothing to do on Windows: all hooks are only installed by RegisterHooks().
}

bool LibraryHooks::Detect(const char *identifier)
{
  EnsureInit();

  if(identifier == nullptr || identifier[0] == '\0')
    return false;

  const std::vector<LoadedModule> modules = SnapshotModules();
  for(const LoadedModule &module : modules)
  {
    if(GetProcAddress(module.module, identifier) != nullptr)
      return true;
  }

  return false;
}

void Win32_RegisterManualModuleHooking()
{
  EnsureInit();

  std::lock_guard<std::mutex> lock(g_State->lock);
  g_State->hookAllModules = false;
}

void Win32_InterceptLibraryLoads(InterceptCallback callback)
{
  EnsureInit();

  std::lock_guard<std::mutex> lock(g_State->lock);
  g_State->interceptLoad = std::move(callback);
}

void Win32_ManualHookModule(std::string modName, HMODULE module)
{
  EnsureInit();

  if(module == nullptr)
    return;

  const std::string lowerName = ToLowerAscii(modName);
  BindModule(lowerName, module);
  ApplyHooksToModule(lowerName, module);
  FireLoadedCallbacks();
}

ScopedSuppressHooking::ScopedSuppressHooking()
{
  EnsureInit();
  m_PreviousCount = ++g_State->suppressCount;
}

ScopedSuppressHooking::~ScopedSuppressHooking()
{
  if(g_State != nullptr)
    --g_State->suppressCount;
}

namespace hooks_detail
{
void PlatformDebugOutput(const char *message)
{
  if(message == nullptr)
    return;

  OutputDebugStringA(message);
  OutputDebugStringA("\n");
}
}

#else    // !defined(_WIN32)

// The hook management layer builds everywhere, but only Windows has a backend.
// These stubs keep the library linkable on other platforms.

#include <utility>

#include "hooks.h"
#include "hooks_internal.h"

namespace hooks_detail
{
void PlatformDebugOutput(const char *message)
{
  (void)message;
}
}

void LibraryHooks::BeginHookRegistration()
{
}

void LibraryHooks::EndHookRegistration()
{
  HOOKS_WARN("function hooking is not implemented on this platform");
}

void LibraryHooks::RegisterFunctionHook(const char *libraryName, const FunctionHook &hook)
{
  (void)libraryName;
  (void)hook;
}

void LibraryHooks::RegisterLibraryHook(const char *libraryName, FunctionLoadCallback loadedCallback)
{
  (void)libraryName;
  (void)loadedCallback;
}

void LibraryHooks::IgnoreLibrary(const char *libraryName)
{
  (void)libraryName;
}

void LibraryHooks::RemoveHooks()
{
}

void LibraryHooks::Refresh()
{
}

void LibraryHooks::ReplayInitialise()
{
}

bool LibraryHooks::Detect(const char *identifier)
{
  (void)identifier;
  return false;
}

ScopedSuppressHooking::ScopedSuppressHooking() : m_PreviousCount(0)
{
}

ScopedSuppressHooking::~ScopedSuppressHooking()
{
}

#endif    // _WIN32
