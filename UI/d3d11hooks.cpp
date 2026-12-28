// =============================================================================
// d3d11hooks.cpp - annotated example: an injected D3D11 + ImGui overlay built
// on top of the RenderDoc-style hook manager in `hooks/`.
//
// Read this file top-to-bottom together with UI/d3d11hooks.h. The important
// parts are marked with "HOOK MANAGER" comments; the rest is ordinary D3D11 /
// ImGui plumbing that any overlay needs.
// =============================================================================

#include "d3d11hooks.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "hooks/hooks.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include "ui.h"    // overlay_ui::Draw() - all window content lives in ui.cpp

// imgui_impl_win32.h intentionally does not declare this to avoid pulling
// <windows.h> into every user of the header; the backend documents that the
// application should forward declare it itself.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam,
                                                             LPARAM lParam);

// overlay_ui::LogLevel mirrors HookLogLevel so the UI header stays free of the
// hooks/ headers.
static_assert(static_cast<int>(HookLogLevel_Debug) == overlay_ui::LogLevel_Debug &&
                  static_cast<int>(HookLogLevel_Comment) == overlay_ui::LogLevel_Comment &&
                  static_cast<int>(HookLogLevel_Warning) == overlay_ui::LogLevel_Warning &&
                  static_cast<int>(HookLogLevel_Error) == overlay_ui::LogLevel_Error,
              "overlay_ui::LogLevel must mirror HookLogLevel");

namespace
{
// =============================================================================
// Small diagnostic log
//
// The hook manager never prints straight to the overlay: it sends every
// diagnostic through the callback installed with SetLogCallback(). We keep the
// last N lines so the ImGui window can display them. This is also a good place
// to see why a hook did not fire (library not loaded, ordinal import, ...).
// =============================================================================

struct LogLine
{
  HookLogLevel level = HookLogLevel_Comment;
  std::string text;
};

std::mutex g_LogMutex;
std::deque<LogLine> g_LogLines;
constexpr size_t kMaxLogLines = 80;

const char *HookLevelName(HookLogLevel level)
{
  switch(level)
  {
    case HookLogLevel_Debug: return "debug";
    case HookLogLevel_Comment: return "info";
    case HookLogLevel_Warning: return "warn";
    case HookLogLevel_Error: return "error";
  }
  return "?";
}

// Appends one line to <directory of this DLL>\overlay.log. Temporary debug
// aid: the injected process has no console, so this is how we see which hooks
// actually fire.
void AppendLogFile(const char *line)
{
  static std::wstring path;
  if(path.empty())
  {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&AppendLogFile), &self);
    wchar_t modulePath[MAX_PATH] = {};
    GetModuleFileNameW(self, modulePath, MAX_PATH);
    std::wstring directory(modulePath);
    const size_t slash = directory.find_last_of(L"\\/");
    if(slash != std::wstring::npos)
      directory.resize(slash);
    path = directory + L"\\overlay.log";
  }

  FILE *file = _wfopen(path.c_str(), L"a");
  if(!file)
    return;
  SYSTEMTIME now = {};
  GetLocalTime(&now);
  fprintf(file, "[%02u:%02u:%02u.%03u] %s\n", now.wHour, now.wMinute, now.wSecond,
          now.wMilliseconds, line);
  fclose(file);
}

void AppendLog(HookLogLevel level, const char *format, ...)
{
  char buffer[1024] = {};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);

  // The default hook-manager sink is OutputDebugStringA. We replaced it with
  // this callback, so keep feeding the debugger as well.
  char debugLine[1100] = {};
  snprintf(debugLine, sizeof(debugLine), "[d3d11hooks][%s] %s\n", HookLevelName(level), buffer);
  OutputDebugStringA(debugLine);
  AppendLogFile(debugLine);

  std::lock_guard<std::mutex> lock(g_LogMutex);
  g_LogLines.push_back({level, buffer});
  while(g_LogLines.size() > kMaxLogLines)
    g_LogLines.pop_front();
}

// =============================================================================
// Hook function types
//
// These must match the real exports exactly; the manager only stores void* and
// HookedFunction<T> gives us the typed original pointer back.
// =============================================================================

using CreateDeviceFn = HRESULT(WINAPI *)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
                                         const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **,
                                         D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

using CreateDeviceAndSwapChainFn =
    HRESULT(WINAPI *)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
                      UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D11Device **,
                      D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

using CreateDXGIFactoryFn = HRESULT(WINAPI *)(REFIID, void **);
using CreateDXGIFactory2Fn = HRESULT(WINAPI *)(UINT, REFIID, void **);

using PresentFn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
using Present1Fn =
    HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
using CreateSwapChainFn =
    HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *,
                                 IDXGISwapChain **);
using CreateSwapChainForHwndFn =
    HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *,
                                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *,
                                 IDXGISwapChain1 **);

// =============================================================================
// Global overlay state
// =============================================================================

std::atomic<bool> g_Installed{false};
std::atomic<bool> g_Stopping{false};

std::mutex g_OverlayMutex;    // serialises ImGui init + render
std::mutex g_TargetMutex;     // protects g_TargetSwapchain
std::mutex g_PatchMutex;      // protects g_VtablePatches

std::atomic<bool> g_ImGuiReady{false};    // written by the render thread, read by WndProc
bool g_InitFailed = false;

HWND g_GameWindow = nullptr;
std::atomic<WNDPROC> g_OriginalWndProc{nullptr};

ID3D11Device *g_Device = nullptr;
ID3D11DeviceContext *g_Context = nullptr;
IDXGISwapChain *g_TargetSwapchain = nullptr;    // holds one reference

// Some engines (Overwatch included) do not import D3D11/DXGI through their
// IAT and never call kernel32!LoadLibraryW/GetProcAddress for them: they parse
// the PEB and hash export names instead. IAT hooks cannot see those calls, so
// the demo also patches the process-wide IDXGISwapChain vtable, obtained from a
// throwaway swapchain created inside the target process. The vtable is shared
// by every swapchain instance, so the game's Present lands in our hook even if
// we never saw it being created.
std::atomic<bool> g_VtableCapture{false};
std::atomic<IDXGISwapChain *> g_DummySwapchain{nullptr};

unsigned long long g_FrameCounter = 0;
float g_Fps = 0.0f;
std::chrono::steady_clock::time_point g_FpsStartTime;
unsigned g_FpsFrameCount = 0;

// =============================================================================
// Manual COM vtable patching
//
// The hook manager deals with imports in a module's IAT. IDXGISwapChain::Present
// and IDXGIFactory::CreateSwapChain are COM methods, reached through an object's
// vtable, never through the IAT. They are therefore patched here by hand. This is
// deliberately kept separate from the hook set so the boundary is obvious.
// =============================================================================

struct VtablePatch
{
  void **vtable = nullptr;
  size_t index = 0;
  void *original = nullptr;
  void *replacement = nullptr;
};

std::vector<VtablePatch> g_VtablePatches;

// Returns true if this call installed a new patch.
bool PatchVtableEntry(void **vtable, size_t index, void *replacement)
{
  if(!vtable || !replacement)
    return false;

  std::lock_guard<std::mutex> lock(g_PatchMutex);

  for(const VtablePatch &patch : g_VtablePatches)
  {
    if(patch.vtable == vtable && patch.index == index)
      return false;    // already patched (possibly by another interface view)
  }

  DWORD oldProtect = 0;
  if(!VirtualProtect(&vtable[index], sizeof(void *), PAGE_READWRITE, &oldProtect))
  {
    AppendLog(HookLogLevel_Warning, "VirtualProtect(vtable[%zu]) failed: %lu", index,
              GetLastError());
    return false;
  }

  void *original = vtable[index];
  vtable[index] = replacement;

  DWORD ignored = 0;
  VirtualProtect(&vtable[index], sizeof(void *), oldProtect, &ignored);
  FlushInstructionCache(GetCurrentProcess(), &vtable[index], sizeof(void *));

  g_VtablePatches.push_back({vtable, index, original, replacement});
  return true;
}

void *FindVtableOriginal(void **vtable, size_t index, void *replacement)
{
  std::lock_guard<std::mutex> lock(g_PatchMutex);
  for(const VtablePatch &patch : g_VtablePatches)
  {
    if(patch.vtable == vtable && patch.index == index && patch.replacement == replacement)
      return patch.original;
  }
  return nullptr;
}

void RestoreVtablePatches()
{
  std::lock_guard<std::mutex> lock(g_PatchMutex);
  for(const VtablePatch &patch : g_VtablePatches)
  {
    DWORD oldProtect = 0;
    if(VirtualProtect(&patch.vtable[patch.index], sizeof(void *), PAGE_READWRITE, &oldProtect))
    {
      patch.vtable[patch.index] = patch.original;
      DWORD ignored = 0;
      VirtualProtect(&patch.vtable[patch.index], sizeof(void *), oldProtect, &ignored);
      FlushInstructionCache(GetCurrentProcess(), &patch.vtable[patch.index], sizeof(void *));
    }
  }
  g_VtablePatches.clear();
}

// COM vtable slots, counted from the IUnknown pointer.
constexpr size_t kPresentIndex = 8;                             // IDXGISwapChain::Present
constexpr size_t kPresent1Index = 22;                           // IDXGISwapChain1::Present1
constexpr size_t kFactoryCreateSwapChainIndex = 10;             // IDXGIFactory::CreateSwapChain
constexpr size_t kFactory2CreateSwapChainForHwndIndex = 15;     // IDXGIFactory2::CreateSwapChainForHwnd

// =============================================================================
// Forward declarations (the hook set below needs to point at these)
// =============================================================================

HRESULT WINAPI Hooked_D3D11CreateDevice(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
                                        const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **,
                                        D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
HRESULT WINAPI Hooked_D3D11CreateDeviceAndSwapChain(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
                                                    const D3D_FEATURE_LEVEL *, UINT, UINT,
                                                    const DXGI_SWAP_CHAIN_DESC *,
                                                    IDXGISwapChain **, ID3D11Device **,
                                                    D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
HRESULT WINAPI Hooked_CreateDXGIFactory(REFIID, void **);
HRESULT WINAPI Hooked_CreateDXGIFactory1(REFIID, void **);
HRESULT WINAPI Hooked_CreateDXGIFactory2(UINT, REFIID, void **);

HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain *, UINT, UINT);
HRESULT STDMETHODCALLTYPE Hooked_Present1(IDXGISwapChain1 *, UINT, UINT,
                                          const DXGI_PRESENT_PARAMETERS *);
HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChain(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *,
                                                 IDXGISwapChain **);
HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChainForHwnd(
    IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);

LRESULT CALLBACK Hooked_WndProc(HWND, UINT, WPARAM, LPARAM);

void InstallPresentHooks(IDXGISwapChain *swapchain);
void PatchFactoryObject(IUnknown *factoryUnknown);
void PatchFactoryFromDevice(ID3D11Device *device);
void RenderOverlay(IDXGISwapChain *swapchain);

// =============================================================================
// PRESENT HOOK FOR ENGINES THAT BYPASS THE LOADER IAT
//
// Overwatch resolves D3D11/DXGI exports by walking the PEB and hashing export
// names: it never touches its import table and never calls
// kernel32!LoadLibraryW/GetProcAddress for them, so the IAT hooks above stay
// silent. A throwaway D3D11 device + swapchain gives us the CDXGISwapChain
// vtable, which the whole process shares, so patching Present/Present1 there
// intercepts the game's presents no matter how it created its swapchain.
// =============================================================================

bool InstallPresentHooksFromDummySwapchain()
{
  // The temporary swapchain needs a real, but invisible, window.
  WNDCLASSEXW windowClass = {sizeof(windowClass)};
  windowClass.lpfnWndProc = DefWindowProcW;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = L"d3d11hooks_dummy_window";
  if(!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
  {
    AppendLog(HookLogLevel_Error, "vtable capture: RegisterClassExW failed: %lu", GetLastError());
    return false;
  }

  HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64,
                                64, nullptr, nullptr, windowClass.hInstance, nullptr);
  if(!window)
  {
    AppendLog(HookLogLevel_Error, "vtable capture: CreateWindowExW failed: %lu", GetLastError());
    return false;
  }

  DXGI_SWAP_CHAIN_DESC desc = {};
  desc.BufferCount = 1;
  desc.BufferDesc.Width = 64;
  desc.BufferDesc.Height = 64;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                      D3D_FEATURE_LEVEL_10_0};
  ID3D11Device *device = nullptr;
  ID3D11DeviceContext *context = nullptr;
  IDXGISwapChain *swapchain = nullptr;
  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;

  const HRESULT hr = D3D11CreateDeviceAndSwapChain(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
      &desc, &swapchain, &device, &level, &context);
  if(FAILED(hr) || !swapchain)
  {
    AppendLog(HookLogLevel_Error, "vtable capture: D3D11CreateDeviceAndSwapChain failed 0x%08lX",
              static_cast<unsigned long>(hr));
    if(context)
      context->Release();
    if(device)
      device->Release();
    DestroyWindow(window);
    return false;
  }

  g_DummySwapchain.store(swapchain);

  // Note: creating the dummy device may itself pass through the IAT hooks
  // (d3d11.dll imports CreateDXGIFactory2/CreateSwapChain from dxgi.dll), in
  // which case InstallPresentHooks() already patched this vtable. "Already
  // patched" is success, so verify the slot instead of trusting the return
  // value of PatchVtableEntry().
  void **vtable = *reinterpret_cast<void ***>(swapchain);
  PatchVtableEntry(vtable, kPresentIndex, reinterpret_cast<void *>(&Hooked_Present));
  const bool presentPatched = vtable[kPresentIndex] == reinterpret_cast<void *>(&Hooked_Present);

  IDXGISwapChain1 *swapchain1 = nullptr;
  if(SUCCEEDED(swapchain->QueryInterface(__uuidof(IDXGISwapChain1),
                                         reinterpret_cast<void **>(&swapchain1))) &&
     swapchain1)
  {
    void **vtable1 = *reinterpret_cast<void ***>(swapchain1);
    PatchVtableEntry(vtable1, kPresent1Index, reinterpret_cast<void *>(&Hooked_Present1));
    swapchain1->Release();
  }

  g_VtableCapture.store(presentPatched);
  AppendLog(HookLogLevel_Comment,
            "vtable capture: dummy swapchain %p, Present %s (device %p, feature level 0x%X)",
            swapchain, presentPatched ? "patched" : "NOT patched", device, unsigned(level));

  // The dummy may have become g_TargetSwapchain while it was created inside the
  // hooked factory; it must never be the render target.
  {
    std::lock_guard<std::mutex> lock(g_TargetMutex);
    if(g_TargetSwapchain == swapchain)
    {
      g_TargetSwapchain->Release();
      g_TargetSwapchain = nullptr;
    }
  }

  // Keep the dummy swapchain and its window alive on purpose: releasing them
  // would let the allocator hand their address to the game's swapchain, which
  // would then be mistaken for the dummy.
  if(context)
    context->Release();
  if(device)
    device->Release();
  return presentPatched;
}

DWORD WINAPI DummySwapchainThread(LPVOID)
{
  // Let the target finish its own start-up burst first. The vtable patch is
  // retroactive, so it does not matter whether the game created its swapchain
  // before or after this point.
  Sleep(1000);
  AppendLog(HookLogLevel_Comment, "vtable capture: starting");
  InstallPresentHooksFromDummySwapchain();
  return 0;
}

// =============================================================================
// HOOK MANAGER - the actual hook set
//
// A global instance registers itself in LibraryHook's constructor. Its
// RegisterHooks() is called once by LibraryHooks::RegisterHooks(), and only
// fills in a declarative table; it does not patch anything directly.
// =============================================================================

struct D3D11HookSet final : LibraryHook
{
  HookedFunction<CreateDeviceFn> CreateDevice;
  HookedFunction<CreateDeviceAndSwapChainFn> CreateDeviceAndSwapChain;
  HookedFunction<CreateDXGIFactoryFn> CreateDXGIFactory;
  HookedFunction<CreateDXGIFactoryFn> CreateDXGIFactory1;
  HookedFunction<CreateDXGIFactory2Fn> CreateDXGIFactory2;

  void RegisterHooks() override
  {
    // Register(library, export, replacement). The manager lower-cases the
    // library name and patches every loaded module that imports this export,
    // as well as modules loaded later (through LoadLibrary* interception).
    CreateDevice.Register("d3d11.dll", "D3D11CreateDevice",
                          reinterpret_cast<void *>(&Hooked_D3D11CreateDevice));
    CreateDeviceAndSwapChain.Register("d3d11.dll", "D3D11CreateDeviceAndSwapChain",
                                      reinterpret_cast<void *>(&Hooked_D3D11CreateDeviceAndSwapChain));

    // Extra demonstration: dxgi.dll exports are hooked through exactly the same
    // mechanism. Hooking the factory exports catches games that create their
    // device first and only later create a swapchain on the factory.
    CreateDXGIFactory.Register("dxgi.dll", "CreateDXGIFactory",
                               reinterpret_cast<void *>(&Hooked_CreateDXGIFactory));
    CreateDXGIFactory1.Register("dxgi.dll", "CreateDXGIFactory1",
                                reinterpret_cast<void *>(&Hooked_CreateDXGIFactory1));
    CreateDXGIFactory2.Register("dxgi.dll", "CreateDXGIFactory2",
                                reinterpret_cast<void *>(&Hooked_CreateDXGIFactory2));

    // RegisterLibraryHook() fires exactly once, the first time the library is
    // seen loaded and all of its registered functions are bound. Useful for
    // logging or for work that needs the real module handle.
    LibraryHooks::RegisterLibraryHook("d3d11.dll", [](void *module, const char *name) {
      AppendLog(HookLogLevel_Comment, "%s loaded at %p: function hooks are installed", name,
                module);
    });
  }

  void RemoveHooks() override { AppendLog(HookLogLevel_Comment, "D3D11HookSet::RemoveHooks()"); }

  void OptionsUpdated() override
  {
    AppendLog(HookLogLevel_Comment, "D3D11HookSet::OptionsUpdated()");
  }
};

// Static initialisation happens before DllMain, so LibraryHooks::RegisterHooks()
// already sees this instance.
D3D11HookSet g_HookSet;

// =============================================================================
// HOOK MANAGER - hook implementations
//
// Each hook calls the real export through the HookedFunction<T> slot, then
// does its own work. The manager guarantees the original pointer is filled
// before the IAT is patched, so this is safe even during startup.
// =============================================================================

HRESULT WINAPI Hooked_D3D11CreateDevice(IDXGIAdapter *adapter, D3D_DRIVER_TYPE driverType,
                                        HMODULE software, UINT flags,
                                        const D3D_FEATURE_LEVEL *featureLevels,
                                        UINT featureLevelCount, UINT sdkVersion,
                                        ID3D11Device **device, D3D_FEATURE_LEVEL *featureLevel,
                                        ID3D11DeviceContext **immediateContext)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: D3D11CreateDevice");
  CreateDeviceFn original = g_HookSet.CreateDevice();
  if(!original)
    return E_FAIL;    // should never happen: the manager patches only after binding

  const HRESULT hr = original(adapter, driverType, software, flags, featureLevels,
                              featureLevelCount, sdkVersion, device, featureLevel,
                              immediateContext);

  if(SUCCEEDED(hr) && device && *device)
  {
    AppendLog(HookLogLevel_Comment, "D3D11CreateDevice -> device %p", *device);
    // The device was created before its swapchain in this code path. The game
    // will probably ask an IDXGIFactory for the swapchain next; patch the
    // factory methods now so that call is captured.
    PatchFactoryFromDevice(*device);
  }

  return hr;
}

HRESULT WINAPI Hooked_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter *adapter, D3D_DRIVER_TYPE driverType, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL *featureLevels, UINT featureLevelCount, UINT sdkVersion,
    const DXGI_SWAP_CHAIN_DESC *swapChainDesc, IDXGISwapChain **swapChain, ID3D11Device **device,
    D3D_FEATURE_LEVEL *featureLevel, ID3D11DeviceContext **immediateContext)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: D3D11CreateDeviceAndSwapChain");
  CreateDeviceAndSwapChainFn original = g_HookSet.CreateDeviceAndSwapChain();
  if(!original)
    return E_FAIL;

  const HRESULT hr =
      original(adapter, driverType, software, flags, featureLevels, featureLevelCount, sdkVersion,
               swapChainDesc, swapChain, device, featureLevel, immediateContext);

  if(SUCCEEDED(hr))
  {
    if(device && *device)
      PatchFactoryFromDevice(*device);
    if(swapChain && *swapChain)
      InstallPresentHooks(*swapChain);
  }

  return hr;
}

HRESULT WINAPI Hooked_CreateDXGIFactory(REFIID riid, void **factory)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: CreateDXGIFactory");
  CreateDXGIFactoryFn original = g_HookSet.CreateDXGIFactory();
  if(!original)
    return E_FAIL;

  const HRESULT hr = original(riid, factory);
  if(SUCCEEDED(hr) && factory && *factory)
    PatchFactoryObject(reinterpret_cast<IUnknown *>(*factory));
  return hr;
}

HRESULT WINAPI Hooked_CreateDXGIFactory1(REFIID riid, void **factory)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: CreateDXGIFactory1");
  CreateDXGIFactoryFn original = g_HookSet.CreateDXGIFactory1();
  if(!original)
    return E_FAIL;

  const HRESULT hr = original(riid, factory);
  if(SUCCEEDED(hr) && factory && *factory)
    PatchFactoryObject(reinterpret_cast<IUnknown *>(*factory));
  return hr;
}

HRESULT WINAPI Hooked_CreateDXGIFactory2(UINT flags, REFIID riid, void **factory)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: CreateDXGIFactory2");
  CreateDXGIFactory2Fn original = g_HookSet.CreateDXGIFactory2();
  if(!original)
    return E_FAIL;

  const HRESULT hr = original(flags, riid, factory);
  if(SUCCEEDED(hr) && factory && *factory)
    PatchFactoryObject(reinterpret_cast<IUnknown *>(*factory));
  return hr;
}

// =============================================================================
// Swapchain capture
// =============================================================================

void InstallPresentHooks(IDXGISwapChain *swapchain)
{
  if(!swapchain)
    return;

  AppendLog(HookLogLevel_Comment, "InstallPresentHooks(%p)", swapchain);
  void **vtable = *reinterpret_cast<void ***>(swapchain);
  const bool installed =
      PatchVtableEntry(vtable, kPresentIndex, reinterpret_cast<void *>(&Hooked_Present));

  // Present1 is used by some engines. It only exists on IDXGISwapChain1+, so
  // ask for that interface before touching slot 22.
  IDXGISwapChain1 *swapchain1 = nullptr;
  if(SUCCEEDED(swapchain->QueryInterface(__uuidof(IDXGISwapChain1),
                                         reinterpret_cast<void **>(&swapchain1))) &&
     swapchain1)
  {
    PatchVtableEntry(*reinterpret_cast<void ***>(swapchain1), kPresent1Index,
                     reinterpret_cast<void *>(&Hooked_Present1));
    swapchain1->Release();
  }

  std::lock_guard<std::mutex> lock(g_TargetMutex);
  if(!g_TargetSwapchain)
  {
    g_TargetSwapchain = swapchain;
    g_TargetSwapchain->AddRef();
    AppendLog(HookLogLevel_Comment, "captured swapchain %p; Present/Present1 hooks installed%s",
              swapchain, installed ? "" : " (vtable was already patched)");
  }
}

void PatchFactoryObject(IUnknown *factoryUnknown)
{
  if(!factoryUnknown)
    return;

  // IDXGIFactory::CreateSwapChain (slot 10) is the older entry point.
  IDXGIFactory *factory = nullptr;
  if(SUCCEEDED(factoryUnknown->QueryInterface(__uuidof(IDXGIFactory),
                                              reinterpret_cast<void **>(&factory))) &&
     factory)
  {
    if(PatchVtableEntry(*reinterpret_cast<void ***>(factory), kFactoryCreateSwapChainIndex,
                        reinterpret_cast<void *>(&Hooked_CreateSwapChain)))
    {
      AppendLog(HookLogLevel_Comment, "IDXGIFactory::CreateSwapChain hooked");
    }
    factory->Release();
  }

  // IDXGIFactory2::CreateSwapChainForHwnd (slot 15) is what most modern Win32
  // engines use.
  IDXGIFactory2 *factory2 = nullptr;
  if(SUCCEEDED(factoryUnknown->QueryInterface(__uuidof(IDXGIFactory2),
                                              reinterpret_cast<void **>(&factory2))) &&
     factory2)
  {
    if(PatchVtableEntry(*reinterpret_cast<void ***>(factory2),
                        kFactory2CreateSwapChainForHwndIndex,
                        reinterpret_cast<void *>(&Hooked_CreateSwapChainForHwnd)))
    {
      AppendLog(HookLogLevel_Comment, "IDXGIFactory2::CreateSwapChainForHwnd hooked");
    }
    factory2->Release();
  }
}

void PatchFactoryFromDevice(ID3D11Device *device)
{
  if(!device)
    return;

  // device -> IDXGIDevice -> adapter -> its parent factory. This also covers
  // injection into a process whose factory was created before we arrived.
  IDXGIDevice *dxgiDevice = nullptr;
  if(FAILED(device->QueryInterface(__uuidof(IDXGIDevice),
                                   reinterpret_cast<void **>(&dxgiDevice))) ||
     !dxgiDevice)
    return;

  IDXGIAdapter *adapter = nullptr;
  if(SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter)
  {
    IUnknown *parent = nullptr;
    if(SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory),
                                    reinterpret_cast<void **>(&parent))) &&
       parent)
    {
      PatchFactoryObject(parent);
      parent->Release();
    }
    adapter->Release();
  }

  dxgiDevice->Release();
}

HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChain(IDXGIFactory *self, IUnknown *device,
                                                 DXGI_SWAP_CHAIN_DESC *desc,
                                                 IDXGISwapChain **swapchain)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: IDXGIFactory::CreateSwapChain");
  CreateSwapChainFn original = reinterpret_cast<CreateSwapChainFn>(
      FindVtableOriginal(*reinterpret_cast<void ***>(self), kFactoryCreateSwapChainIndex,
                         reinterpret_cast<void *>(&Hooked_CreateSwapChain)));
  if(!original)
    return E_FAIL;

  const HRESULT hr = original(self, device, desc, swapchain);
  if(SUCCEEDED(hr) && swapchain && *swapchain)
    InstallPresentHooks(*swapchain);
  return hr;
}

HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChainForHwnd(
    IDXGIFactory2 *self, IUnknown *device, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1 *desc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreenDesc, IDXGIOutput *restrictToOutput,
    IDXGISwapChain1 **swapchain)
{
  AppendLog(HookLogLevel_Comment, "HOOK FIRED: IDXGIFactory2::CreateSwapChainForHwnd");
  CreateSwapChainForHwndFn original = reinterpret_cast<CreateSwapChainForHwndFn>(
      FindVtableOriginal(*reinterpret_cast<void ***>(self), kFactory2CreateSwapChainForHwndIndex,
                         reinterpret_cast<void *>(&Hooked_CreateSwapChainForHwnd)));
  if(!original)
    return E_FAIL;

  const HRESULT hr =
      original(self, device, hwnd, desc, fullscreenDesc, restrictToOutput, swapchain);
  if(SUCCEEDED(hr) && swapchain && *swapchain)
    InstallPresentHooks(*swapchain);
  return hr;
}

// =============================================================================
// Window procedure: forwards input to ImGui and toggles the overlay with Insert.
// Subclassing the game's window is necessary because ImGui's Win32 backend
// consumes WM_* messages.
// =============================================================================

LRESULT CALLBACK Hooked_WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
  if(msg == WM_KEYDOWN && wparam == VK_INSERT)
  {
    overlay_ui::ToggleVisible();
    AppendLog(HookLogLevel_Comment, "overlay %s (Insert)", overlay_ui::Visible() ? "shown" : "hidden");
    return 0;
  }

  if(msg == WM_KEYDOWN && wparam == VK_F2 && (lparam & (1LL << 30)) == 0)
  {
    overlay_ui::ToggleObservationMode();
    AppendLog(HookLogLevel_Comment,
              overlay_ui::ObservationMode() ? "observation mode enabled (F2)"
                                             : "observation mode disabled (F2)");
    return 0;
  }

  if(overlay_ui::Visible() && g_ImGuiReady && ImGui::GetCurrentContext())
  {
    const bool handled = ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam) != 0;
    ImGuiIO &io = ImGui::GetIO();
    const bool isInputMessage = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
                                (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
                                msg == WM_CHAR;

    // While the menu is being used, keep the game from also reacting to the
    // same keys/clicks. When the mouse is not over the menu everything is
    // forwarded as usual.
    if(handled || (isInputMessage && (io.WantCaptureMouse || io.WantCaptureKeyboard)))
      return 0;
  }

  WNDPROC original = g_OriginalWndProc.load();
  if(original)
    return CallWindowProcW(original, hwnd, msg, wparam, lparam);
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// =============================================================================
// ImGui overlay
// =============================================================================

bool IsTargetSwapchain(IDXGISwapChain *swapchain)
{
  std::lock_guard<std::mutex> lock(g_TargetMutex);
  return g_TargetSwapchain == swapchain;
}

// Decides whether a Present call belongs to the game (and not to our dummy).
bool ShouldRenderOn(IDXGISwapChain *swapchain)
{
  if(swapchain == nullptr)
    return false;
  if(g_VtableCapture.load())
    return swapchain != g_DummySwapchain.load();
  return IsTargetSwapchain(swapchain);
}

bool InitOverlay(IDXGISwapChain *swapchain)
{
  ID3D11Device *device = nullptr;
  if(FAILED(swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void **>(&device))) ||
     !device)
  {
    AppendLog(HookLogLevel_Error, "swapchain %p is not backed by an ID3D11Device", swapchain);
    g_InitFailed = true;
    return false;
  }

  ID3D11DeviceContext *context = nullptr;
  device->GetImmediateContext(&context);

  DXGI_SWAP_CHAIN_DESC desc = {};
  if(!context || FAILED(swapchain->GetDesc(&desc)) || !desc.OutputWindow)
  {
    AppendLog(HookLogLevel_Error, "cannot initialise overlay: no immediate context or window");
    if(context)
      context->Release();
    device->Release();
    g_InitFailed = true;
    return false;
  }

  IMGUI_CHECKVERSION();
  overlay_ui::Init();

  if(!ImGui_ImplWin32_Init(desc.OutputWindow))
  {
    AppendLog(HookLogLevel_Error, "ImGui_ImplWin32_Init failed");
    overlay_ui::Shutdown();
    context->Release();
    device->Release();
    g_InitFailed = true;
    return false;
  }

  if(!ImGui_ImplDX11_Init(device, context))
  {
    AppendLog(HookLogLevel_Error, "ImGui_ImplDX11_Init failed");
    ImGui_ImplWin32_Shutdown();
    overlay_ui::Shutdown();
    context->Release();
    device->Release();
    g_InitFailed = true;
    return false;
  }

  // The backends keep their own references, and we keep these for
  // CreateRenderTargetView()/OMSetRenderTargets() in RenderOverlay().
  g_Device = device;
  g_Context = context;
  g_GameWindow = desc.OutputWindow;

  // Hook the window procedure so ImGui receives mouse/keyboard input. The
  // previous procedure is called for everything ImGui does not want.
  SetLastError(0);
  g_OriginalWndProc.store(reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
      g_GameWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Hooked_WndProc))));
  if(!g_OriginalWndProc.load())
  {
    AppendLog(HookLogLevel_Warning, "SetWindowLongPtrW failed: %lu (mouse input will not work)",
              GetLastError());
  }

  g_ImGuiReady = true;
  g_InitFailed = false;
  g_FpsStartTime = std::chrono::steady_clock::now();
  g_FpsFrameCount = 0;

  AppendLog(HookLogLevel_Comment, "overlay initialised: hwnd=%p device=%p context=%p",
            g_GameWindow, g_Device, g_Context);
  return true;
}

void ShutdownOverlay()
{
  g_ImGuiReady = false;

  if(g_GameWindow && g_OriginalWndProc.load())
  {
    SetWindowLongPtrW(g_GameWindow, GWLP_WNDPROC,
                      reinterpret_cast<LONG_PTR>(g_OriginalWndProc.load()));
  }
  g_OriginalWndProc.store(nullptr);
  g_GameWindow = nullptr;

  if(ImGui::GetCurrentContext())
  {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    overlay_ui::Shutdown();
  }

  if(g_Context)
  {
    g_Context->Release();
    g_Context = nullptr;
  }
  if(g_Device)
  {
    g_Device->Release();
    g_Device = nullptr;
  }
}

// The log buffer is written from hook threads, so the UI only ever sees a copy.
std::vector<overlay_ui::LogEntry> SnapshotLog()
{
  std::lock_guard<std::mutex> lock(g_LogMutex);
  std::vector<overlay_ui::LogEntry> entries;
  entries.reserve(g_LogLines.size());
  for(const LogLine &line : g_LogLines)
    entries.push_back({static_cast<int>(line.level), line.text});
  return entries;
}

// Snapshot of everything the overlay window displays; ui.cpp decides how.
overlay_ui::FrameInfo BuildFrameInfo()
{
  overlay_ui::FrameInfo info;
  info.createDevice = g_HookSet.CreateDevice() != nullptr;
  info.createDeviceAndSwapChain = g_HookSet.CreateDeviceAndSwapChain() != nullptr;
  info.createDXGIFactory = g_HookSet.CreateDXGIFactory() != nullptr;
  info.createDXGIFactory1 = g_HookSet.CreateDXGIFactory1() != nullptr;
  info.createDXGIFactory2 = g_HookSet.CreateDXGIFactory2() != nullptr;
  info.device = g_Device;
  info.context = g_Context;
  {
    std::lock_guard<std::mutex> lock(g_TargetMutex);
    info.swapchain = g_TargetSwapchain;
  }
  info.frames = g_FrameCounter;
  info.fps = g_Fps;
  return info;
}

void RenderOverlay(IDXGISwapChain *swapchain)
{
  if(g_Stopping.load() || !overlay_ui::Visible())
    return;

  std::lock_guard<std::mutex> lock(g_OverlayMutex);
  if(g_Stopping.load())
    return;

  if(!g_ImGuiReady)
  {
    if(g_InitFailed || !InitOverlay(swapchain))
      return;
  }

  ImGui_ImplDX11_NewFrame();
  ImGui_ImplWin32_NewFrame();
  ImGui::NewFrame();

  // All window content lives in ui.cpp; this file only owns the swapchain.
  overlay_ui::Draw(BuildFrameInfo(), SnapshotLog());

  ImGui::Render();

  ID3D11Texture2D *backBuffer = nullptr;
  if(FAILED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                 reinterpret_cast<void **>(&backBuffer))) ||
     !backBuffer)
    return;

  ID3D11RenderTargetView *renderTarget = nullptr;
  const HRESULT rtvResult = g_Device->CreateRenderTargetView(backBuffer, nullptr, &renderTarget);
  backBuffer->Release();
  if(FAILED(rtvResult) || !renderTarget)
    return;

  // Save the render targets the game had bound, draw ImGui over the current
  // backbuffer, then restore them. ImGui's DX11 backend saves/restores the rest
  // of the pipeline (viewport, shaders, blend/depth/rasterizer state, ...).
  ID3D11RenderTargetView *previousRTV = nullptr;
  ID3D11DepthStencilView *previousDSV = nullptr;
  g_Context->OMGetRenderTargets(1, &previousRTV, &previousDSV);

  g_Context->OMSetRenderTargets(1, &renderTarget, nullptr);
  ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
  g_Context->OMSetRenderTargets(1, &previousRTV, previousDSV);

  if(previousRTV)
    previousRTV->Release();
  if(previousDSV)
    previousDSV->Release();
  renderTarget->Release();

  ++g_FrameCounter;
  ++g_FpsFrameCount;
  const auto now = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration<double>(now - g_FpsStartTime).count();
  if(elapsed >= 0.5)
  {
    g_Fps = static_cast<float>(g_FpsFrameCount / elapsed);
    g_FpsFrameCount = 0;
    g_FpsStartTime = now;
  }
}

HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain *swapchain, UINT syncInterval,
                                         UINT flags)
{
  static LONG calls = 0;
  const LONG call = InterlockedIncrement(&calls);
  if(call <= 3 || (call % 600) == 0)
    AppendLog(HookLogLevel_Comment, "HOOK FIRED: Present #%ld swapchain=%p target=%d", call,
              swapchain, ShouldRenderOn(swapchain) ? 1 : 0);

  PresentFn original = reinterpret_cast<PresentFn>(FindVtableOriginal(
      *reinterpret_cast<void ***>(swapchain), kPresentIndex,
      reinterpret_cast<void *>(&Hooked_Present)));
  if(!original)
    return E_FAIL;

  if(ShouldRenderOn(swapchain))
    RenderOverlay(swapchain);

  return original(swapchain, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE Hooked_Present1(IDXGISwapChain1 *swapchain, UINT syncInterval,
                                          UINT flags, const DXGI_PRESENT_PARAMETERS *params)
{
  Present1Fn original = reinterpret_cast<Present1Fn>(FindVtableOriginal(
      *reinterpret_cast<void ***>(swapchain), kPresent1Index,
      reinterpret_cast<void *>(&Hooked_Present1)));
  if(!original)
    return E_FAIL;

  auto *base = static_cast<IDXGISwapChain *>(swapchain);
  if(ShouldRenderOn(base))
    RenderOverlay(base);

  return original(swapchain, syncInterval, flags, params);
}

}    // namespace


// =============================================================================
// Public entry points
// =============================================================================

namespace d3d11hooks
{
void Install()
{
  bool expected = false;
  if(!g_Installed.compare_exchange_strong(expected, true))
    return;

  g_Stopping.store(false);
  g_InitFailed = false;

  // HOOK MANAGER: route the manager's diagnostics into the overlay log. The
  // callback may call back into the hooking API (the manager promises not to
  // hold its internal lock while invoking it).
  LibraryHooks::SetLogLevel(HookLogLevel_Comment);
  LibraryHooks::SetLogCallback([](HookLogLevel level, const char *message) {
    AppendLog(level, "[hooks] %s", message);
  });

  AppendLog(HookLogLevel_Comment, "LibraryHooks::RegisterHooks() ...");

  // HOOK MANAGER: the one call that applies the whole hook set. It runs each
  // LibraryHook::RegisterHooks(), then patches every loaded module and starts
  // intercepting LoadLibrary*/GetProcAddress for modules loaded later.
  LibraryHooks::RegisterHooks();

  AppendLog(HookLogLevel_Comment, "LibraryHooks::RegisterHooks() returned");

  // Engines like Overwatch never route D3D11 through their IAT, so also patch
  // the process-wide swapchain vtable. A worker thread does it because the
  // device creation calls back into the loader, and this runs inside DllMain.
  HANDLE thread = CreateThread(nullptr, 0, &DummySwapchainThread, nullptr, 0, nullptr);
  if(thread)
    CloseHandle(thread);
  else
    AppendLog(HookLogLevel_Error, "vtable capture: CreateThread failed: %lu", GetLastError());
}

void Uninstall()
{
  bool expected = true;
  if(!g_Installed.compare_exchange_strong(expected, false))
    return;

  // Prevent a Present call that is already in flight from re-initialising the
  // overlay while we tear it down.
  g_Stopping.store(true);

  {
    std::lock_guard<std::mutex> lock(g_OverlayMutex);
    RestoreVtablePatches();
    ShutdownOverlay();
  }

  {
    std::lock_guard<std::mutex> lock(g_TargetMutex);
    if(g_TargetSwapchain)
    {
      g_TargetSwapchain->Release();
      g_TargetSwapchain = nullptr;
    }
  }

  // HOOK MANAGER: restores every IAT entry that was changed. The registrations
  // stay in place, which is also why Refresh() can reinstall them later.
  LibraryHooks::RemoveHooks();

  LibraryHooks::SetLogCallback(nullptr);
}
HWND GetGameWindow()
{
  return g_GameWindow;
}

ID3D11Device *GetDevice()
{
  return g_Device;
}

ID3D11DeviceContext *GetContext()
{
  return g_Context;
}

IDXGISwapChain *GetSwapchain()
{
  std::lock_guard<std::mutex> lock(g_TargetMutex);
  return g_TargetSwapchain;
}
}    // namespace d3d11hooks
