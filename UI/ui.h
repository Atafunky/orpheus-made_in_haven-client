#pragma once

// =============================================================================
// ui.h - everything ImGui draws, kept out of the hooking/rendering code.
//
// d3d11hooks.cpp owns the swapchain, the device/context and the hook manager;
// it collects a FrameInfo snapshot once per frame and hands it to Draw().
// ui.cpp owns the ImGui context, the window layout, the log panel and the
// visibility state, so changing the menu never touches the hook code.
// =============================================================================

#include <string>
#include <vector>

namespace overlay_ui
{
// Mirrors HookLogLevel; kept as plain ints so this header has no dependency on
// hooks/hooks.h. d3d11hooks.cpp static_asserts that the values line up.
enum LogLevel : int
{
  LogLevel_Debug = 0,
  LogLevel_Comment = 1,
  LogLevel_Warning = 2,
  LogLevel_Error = 3,
};

struct LogEntry
{
  int level = LogLevel_Comment;
  std::string text;
};

// Immutable per-frame snapshot of what the overlay window displays.
struct FrameInfo
{
  bool createDevice = false;             // D3D11CreateDevice bound
  bool createDeviceAndSwapChain = false; // D3D11CreateDeviceAndSwapChain bound
  bool createDXGIFactory = false;        // CreateDXGIFactory bound
  bool createDXGIFactory1 = false;       // CreateDXGIFactory1 bound
  bool createDXGIFactory2 = false;       // CreateDXGIFactory2 bound

  void *device = nullptr;
  void *context = nullptr;
  void *swapchain = nullptr;
  unsigned long long frames = 0;
  float fps = 0.0f;
};

// Creates the ImGui context and applies the demo style. Must be called before
// the first Draw() and while no ImGui frame is in progress.
void Init();

// Destroys the ImGui context. Safe to call when Init() never ran.
void Shutdown();

// Draws the menu. Must only be called between ImGui::NewFrame() and
// ImGui::Render() on the render thread.
void Draw(const FrameInfo &info, const std::vector<LogEntry> &log);

bool Visible();
void SetVisible(bool visible);
void ToggleVisible();
bool ObservationMode();
void ToggleObservationMode();
}    // namespace overlay_ui
