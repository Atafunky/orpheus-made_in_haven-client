#pragma once

#include "UI/statescript_view.hpp"

namespace statescript { struct Graph; }

namespace statescript_layout
{
// Computes positions for graph nodes and container groups after the first draw
// has supplied measured NodeEditor sizes. The view owns NodeEditor IDs; this
// module only consumes the graph topology and writes positions through them.
void LayoutGraph(statescript_view::ViewState &view, const statescript::Graph &graph);
} // namespace statescript_layout
