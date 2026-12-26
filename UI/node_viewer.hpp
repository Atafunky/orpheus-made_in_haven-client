#pragma once

#include <memory>

namespace node_viewer
{
// One read-only StateScript viewer per host window. Keep the ImGui context
// alive through Shutdown() or destruction, whichever releases the editor.
class Viewer
{
public:
  Viewer();
  ~Viewer();
  Viewer(const Viewer &) = delete;
  Viewer &operator=(const Viewer &) = delete;

  void Init();
  void Shutdown();
  void Draw(); // Inside an active ImGui window.

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace node_viewer
