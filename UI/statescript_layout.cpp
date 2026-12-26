#include "UI/statescript_layout.hpp"
#include "UI/statescript_graph.hpp"

namespace statescript_layout
{
void LayoutGraph(statescript_view::ViewState &, const statescript::Graph &)
{
  // The first implementation intentionally leaves positions untouched. The
  // interface is now isolated so the layered layout can move here without
  // coupling NodeViewer to graph topology.
}
} // namespace statescript_layout
