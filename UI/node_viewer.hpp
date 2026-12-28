#pragma once

#include <memory>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "UI/debug_snapshot.hpp"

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
  bool SelectGraph(std::uint32_t graphId, const std::vector<int> &observedItems);
  void Draw(const debug_client::PlayerScript *script,
            const std::unordered_set<std::string> *changedVariables = nullptr,
            bool observationMode = false);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace node_viewer
