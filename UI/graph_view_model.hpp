#pragma once

#include "UI/statescript_graph.hpp"

#include <string>

namespace statescript
{
// UI-independent selection and lazy-load state. The ImGui view owns only the
// editor IDs; this model owns which source graph is selected.
class GraphViewModel
{
public:
  bool Load(const ResourcePaths &paths);
  bool Reload();
  void SetDatabase(Database database);

  bool SelectArrayIndex(int arrayIndex);
  bool SelectGraphId(int graphId);

  int selected_array_index() const { return selectedArrayIndex_; }
  const Database &database() const { return database_; }
  Database &database() { return database_; }
  const Graph *current_graph() const;
  Graph *current_graph();

private:
  Database database_;
  int selectedArrayIndex_ = -1;
  int selectedGraphId_ = -1;
};
} // namespace statescript
