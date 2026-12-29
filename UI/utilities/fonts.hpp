#pragma once

#include <windows.h>

#include <filesystem>

#include "imgui.h"

namespace debugger_fonts
{
inline void LoadChineseFont(ImGuiIO &io)
{
  wchar_t windowsDir[MAX_PATH];
  const UINT length = GetWindowsDirectoryW(windowsDir, MAX_PATH);
  if(length == 0 || length >= MAX_PATH) return;

  const auto path = std::filesystem::path(windowsDir) / L"Fonts/msyh.ttc";
  std::error_code ec;
  if(!std::filesystem::is_regular_file(path, ec)) return;

  const auto utf8 = path.u8string();
  io.Fonts->AddFontFromFileTTF(reinterpret_cast<const char *>(utf8.c_str()), 18.0f,
                              nullptr, io.Fonts->GetGlyphRangesChineseFull());
}
} // namespace debugger_fonts
