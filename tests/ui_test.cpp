// Standalone host for the remote debugger UI without a game.
//
// This is the debugger_ui_test CMake target. It owns a normal Win32 + D3D11
// window and reuses the same debug client, Match Inspector, StateScript Node
// Viewer, entity list and XYZ history UI as the injected DLL.

#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#    define NOMINMAX
#endif

#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>

#include <vector>

#include "UI/d3d11hooks.h"
#include "UI/ui.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace d3d11hooks
{
void Install() {}
void Uninstall() {}
HWND GetGameWindow() { return nullptr; }
ID3D11Device *GetDevice() { return nullptr; }
ID3D11DeviceContext *GetContext() { return nullptr; }
IDXGISwapChain *GetSwapchain() { return nullptr; }
} // namespace d3d11hooks

namespace
{
ID3D11Device *device = nullptr;
ID3D11DeviceContext *context = nullptr;
IDXGISwapChain *swapchain = nullptr;
ID3D11RenderTargetView *render_target = nullptr;
UINT resize_width = 0;
UINT resize_height = 0;
bool occluded = false;

void create_render_target()
{
  ID3D11Texture2D *back_buffer = nullptr;
  if(swapchain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)) == S_OK)
  {
    device->CreateRenderTargetView(back_buffer, nullptr, &render_target);
    back_buffer->Release();
  }
}

void cleanup_render_target()
{
  if(render_target)
  {
    render_target->Release();
    render_target = nullptr;
  }
}

bool create_device(HWND window)
{
  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 2;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL selected{};
  HRESULT result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                  levels, 2, D3D11_SDK_VERSION, &desc, &swapchain,
                                                  &device, &selected, &context);
  if(result == DXGI_ERROR_UNSUPPORTED)
    result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &desc, &swapchain, &device,
                                           &selected, &context);
  if(result != S_OK)
    return false;
  create_render_target();
  return true;
}

void cleanup_device()
{
  cleanup_render_target();
  if(swapchain) swapchain->Release();
  if(context) context->Release();
  if(device) device->Release();
  swapchain = nullptr;
  context = nullptr;
  device = nullptr;
}

LRESULT WINAPI window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  if(ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam))
    return 1;
  switch(message)
  {
  case WM_SIZE:
    if(wparam != SIZE_MINIMIZED)
    {
      resize_width = LOWORD(lparam);
      resize_height = HIWORD(lparam);
    }
    return 0;
  case WM_SYSCOMMAND:
    if((wparam & 0xfff0) == SC_KEYMENU)
      return 0;
    break;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int)
{
  ImGui_ImplWin32_EnableDpiAwareness();
  WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, window_proc, 0L, 0L, instance, nullptr, nullptr, nullptr,
                 nullptr, L"OrpheusUiTestWindow", nullptr};
  RegisterClassExW(&wc);
  HWND window = CreateWindowW(wc.lpszClassName, L"ORPHEUS Remote Debugger - Made in Haven",
                              WS_OVERLAPPEDWINDOW, 100, 100, 1400, 900, nullptr, nullptr, instance,
                              nullptr);
  if(!create_device(window))
  {
    MessageBoxW(window, L"Failed to create a D3D11 device.", L"ORPHEUS UI Test", MB_ICONERROR);
    cleanup_device();
    UnregisterClassW(wc.lpszClassName, instance);
    return 1;
  }
  ShowWindow(window, SW_SHOWDEFAULT);
  UpdateWindow(window);

  overlay_ui::Init();
  ImGui_ImplWin32_Init(window);
  ImGui_ImplDX11_Init(device, context);

  overlay_ui::FrameInfo frame{};
  std::vector<overlay_ui::LogEntry> log;
  bool done = false;
  while(!done)
  {
    MSG message;
    while(PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE))
    {
      TranslateMessage(&message);
      DispatchMessageW(&message);
      if(message.message == WM_QUIT)
        done = true;
    }
    if(done)
      break;
    if(occluded && swapchain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
    {
      Sleep(10);
      continue;
    }
    occluded = false;
    if(resize_width && resize_height)
    {
      cleanup_render_target();
      swapchain->ResizeBuffers(0, resize_width, resize_height, DXGI_FORMAT_UNKNOWN, 0);
      resize_width = resize_height = 0;
      create_render_target();
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    overlay_ui::Draw(frame, log);
    ImGui::Render();
    const float clear[4] = {0.07f, 0.08f, 0.10f, 1.0f};
    context->OMSetRenderTargets(1, &render_target, nullptr);
    context->ClearRenderTargetView(render_target, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    occluded = swapchain->Present(1, 0) == DXGI_STATUS_OCCLUDED;
  }

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  overlay_ui::Shutdown();
  cleanup_device();
  DestroyWindow(window);
  UnregisterClassW(wc.lpszClassName, instance);
  return 0;
}
