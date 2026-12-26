#include <windows.h>

#include "ui.h"

#include "d3d11hooks.h"
#include "imgui.h"


#include <cmath>
#include <algorithm>
#include <unordered_map>
// =============================================================================
// ImGui overlay window
//
// Everything below is pure UI: the ImGui context, the window layout, the log
// panel and the visibility state. d3d11hooks.cpp only hands over a FrameInfo
// snapshot each frame, so changing the menu never means touching hook code.
// =============================================================================
#include "node_viewer.hpp"
namespace {
node_viewer::Viewer g_Viewer;
bool g_Visible = true;
bool g_ShowDemoWindow = false;
float g_WindowScale = 1.0f;
void DrawLog(const std::vector<overlay_ui::LogEntry> &log) {
  ImGui::BeginChild("##hook_log", ImVec2(0, 150), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);

  for (const overlay_ui::LogEntry &line : log) {
    ImVec4 color(0.80f, 0.85f, 0.90f, 1.0f);
    if (line.level == overlay_ui::LogLevel_Warning)
      color = ImVec4(1.00f, 0.80f, 0.30f, 1.0f);
    else if (line.level == overlay_ui::LogLevel_Error)
      color = ImVec4(1.00f, 0.45f, 0.45f, 1.0f);
    ImGui::TextColored(color, "%s", line.text.c_str());
  }
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
    ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();
}

void DrawMenu(const overlay_ui::FrameInfo &info,
              const std::vector<overlay_ui::LogEntry> &log) {
  bool visible = g_Visible;

  ImGui::SetNextWindowSize(ImVec2(660.0f, 700.0f), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_FirstUseEver);

  if (ImGui::Begin("hooks manager - D3D11 overlay", &visible)) {
    ImGui::SeparatorText("Live hook-manager log");
    DrawLog(log);

    ImGui::Checkbox("Show the full ImGui demo window", &g_ShowDemoWindow);
  }
  ImGui::End();

  // The StateScript viewer has its own window so the hook-manager window stays
  // readable. ImGui remembers both windows' positions/sizes for the session.
  ImGui::SetNextWindowSize(ImVec2(1000.0f, 720.0f), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowPos(ImVec2(740.0f, 40.0f), ImGuiCond_FirstUseEver);
  if (ImGui::Begin("nodeView")) {
    g_Viewer.Draw();
  }
  ImGui::End();
  g_Visible = visible;
}

float GetWindowScale(HWND hwnd)
{
  if (!hwnd)
    return 1.0f;

  // GetDpiForWindow 在较新 SDK 中可用；若需兼容更老的系统可动态获取或回退
  UINT dpi = GetDpiForWindow(hwnd);
  if (dpi == 0)
  {
    HDC hdc = GetDC(hwnd);
    if (hdc)
    {
      dpi = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
      ReleaseDC(hwnd, hdc);
    }
  }
  return dpi > 0 ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
}

} // namespace

namespace overlay_ui {
void Init() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();

  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr; // do not write imgui.ini into the game directory
  io.LogFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

  ImGui::StyleColorsDark();
  ImGui::GetStyle().WindowRounding = 4.0f;
  ImGui::GetStyle().FrameRounding = 3.0f;
  io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/msyh.ttc", // 微软雅黑
                               18.0f, nullptr,
                               io.Fonts->GetGlyphRangesChineseFull());
  float xscale;
  xscale = GetWindowScale(d3d11hooks::GetGameWindow())*1.5;
  ImGui::GetIO().FontGlobalScale = xscale;
  g_WindowScale = xscale;
  g_Viewer.Init();
}

void Shutdown() {
  if (ImGui::GetCurrentContext()) {
    g_Viewer.Shutdown();
    ImGui::DestroyContext();
  }
}

void Draw(const FrameInfo &info, const std::vector<LogEntry> &log) {
  DrawMenu(info, log);
}

bool Visible() { return g_Visible; }

void SetVisible(bool visible) { g_Visible = visible; }

void ToggleVisible() { g_Visible = !g_Visible; }
} // namespace overlay_ui

// =============================================================================
// DLL entry point
// =============================================================================

// The injected DLL's entry point. The hook manager expects to be initialised
// once, as early as possible, and before the target creates its D3D11 device.
//
// - PROCESS_ATTACH: register the hook set. LibraryHooks::RegisterHooks() scans
//   all modules and installs the IAT hooks from d3d11hooks.cpp.
// - PROCESS_DETACH: `reserved` is non-null when the whole process is exiting;
//   in that case the process is about to die and touching D3D/ImGui is both
//   unnecessary and risky. A null `reserved` means FreeLibrary() while the
//   process keeps running, so restore our patches before the code disappears.
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  switch (reason) {
  case DLL_PROCESS_ATTACH:
    DisableThreadLibraryCalls(instance);
    d3d11hooks::Install();
    break;

  case DLL_PROCESS_DETACH:
    if (reserved == nullptr)
      d3d11hooks::Uninstall();
    break;

  default:
    break;
  }

  return TRUE;
}
