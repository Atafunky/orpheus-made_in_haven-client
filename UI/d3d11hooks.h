#pragma once
#include <d3d11.h>
#include <dxgi.h>

// =============================================================================
// d3d11hooks - a worked example of using the hook manager in `hooks/`.
//
// This file is meant to be read as documentation as much as code. It shows the
// complete workflow for an injected D3D11 overlay:
//
//   1. DllMain(DLL_PROCESS_ATTACH) calls d3d11hooks::Install().
//   2. Install() hands control to LibraryHooks::RegisterHooks(), the single
//      entry point of the hook manager.
//   3. A global `D3D11HookSet : LibraryHook` object has already registered
//      itself during static initialisation. Its RegisterHooks() turns the
//      declarative entries below into real IAT patches:
//
//          d3d11.dll!D3D11CreateDevice
//          d3d11.dll!D3D11CreateDeviceAndSwapChain
//          dxgi.dll!CreateDXGIFactory
//          dxgi.dll!CreateDXGIFactory1
//          dxgi.dll!CreateDXGIFactory2
//
//   4. The CreateDevice/CreateSwapChain hooks remember the swapchain; the
//      CreateDXGIFactory hooks patch the factory's swapchain-creating methods.
//      Because Present() is a COM method (not an import), the demo also patches
//      the swapchain vtable's Present/Present1 slots itself.
//   5. The first Present initialises ImGui from the swapchain's device/context,
//      and every following Present draws the window below over the game frame.
//
// Integration checklist for a real project:
//   * Build this code into the injected DLL, not into the host EXE. The hook
//     manager deliberately never patches its own module, so if it lived in the
//     host, the host's own LoadLibrary*/GetProcAddress imports would not be
//     intercepted. See hooks/README.md, section "自身模块不参与打补丁".
//   * Link the DLL against the `hooks` static library (CMake target `hooks`).
//   * Call Install() exactly once from DllMain(PROCESS_ATTACH).
//   * Inject before the target creates its D3D11 device and swapchain: this
//     demo discovers the swapchain from D3D11CreateDevice* and the DXGI factory
//     calls. A late injection would need to find an already-existing swapchain
//     another way (for example a dummy swapchain or a global Present hook).
//   * This demo targets D3D11. A D3D12 game will not hit any of these imports.
//   * Call Uninstall() only when the DLL is explicitly unloaded while the
//     process keeps running. If the DLL simply lives until process exit, let
//     the process tear it down (do not touch D3D in DLL_PROCESS_DETACH).
//
// The on-screen window doubles as live documentation: it shows the current
// state of the hook set, the manager's own diagnostic log, and a compact API
// cheat sheet. Press Insert to show/hide it.
// =============================================================================

namespace d3d11hooks
{
// Registers the hook set with the hook manager and installs the IAT hooks.
// Safe to call more than once; only the first call does work.
void Install();

// Restores every patch this demo installed (IAT + COM vtable), shuts ImGui
// down and removes the hook set's callbacks. Only call this when the process
// is going to keep running after the DLL is unloaded.
void Uninstall();
HWND GetGameWindow();
ID3D11Device *GetDevice();
ID3D11DeviceContext *GetContext();
IDXGISwapChain *GetSwapchain();
}    // namespace d3d11hooks
