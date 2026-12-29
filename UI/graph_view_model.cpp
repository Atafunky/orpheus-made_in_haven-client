#include "UI/graph_view_model.hpp"

namespace statescript
{
bool GraphViewModel::Load(const ResourcePaths &paths)
{
  Database next;
  if(!LoadDatabase(paths, next))
  {
    database_.paths = paths;
    database_.error = next.error;
    return false;
  }

  const int wantedId = selectedGraphId_;
  database_ = std::move(next);
  selectedArrayIndex_ = -1;
  selectedGraphId_ = wantedId;

  if(wantedId >= 0 && SelectGraphId(wantedId))
    return true;
  if(!database_.graphs.empty())
    return SelectArrayIndex(0);
  return true;
}

bool GraphViewModel::Reload()
{
  if(database_.paths.graph.empty())
    return false;
  return Load(database_.paths);
}

void GraphViewModel::SetDatabase(Database database)
{
  database_ = std::move(database);
  selectedArrayIndex_ = -1;
  selectedGraphId_ = -1;
  if(!database_.graphs.empty())
    SelectArrayIndex(0);
}

bool GraphViewModel::SelectArrayIndex(int arrayIndex)
{
  if(arrayIndex < 0 || arrayIndex >= static_cast<int>(database_.graphs.size()))
    return false;
  if(!EnsureGraphLoaded(database_, arrayIndex))
    return false;
  selectedArrayIndex_ = arrayIndex;
  selectedGraphId_ = database_.graphs[static_cast<std::size_t>(arrayIndex)].index;
  return true;
}

bool GraphViewModel::SelectGraphId(int graphId)
{
  for(int i = 0; i < static_cast<int>(database_.graphs.size()); ++i)
  {
    if(database_.graphs[static_cast<std::size_t>(i)].index == graphId)
      return SelectArrayIndex(i);
  }
  return false;
}

const Graph *GraphViewModel::current_graph() const
{
  if(selectedArrayIndex_ < 0 || selectedArrayIndex_ >= static_cast<int>(database_.graphs.size()))
    return nullptr;
  return database_.graphs[static_cast<std::size_t>(selectedArrayIndex_)].loaded
             ? &database_.graphs[static_cast<std::size_t>(selectedArrayIndex_)]
             : nullptr;
}

Graph *GraphViewModel::current_graph()
{
  if(!SelectArrayIndex(selectedArrayIndex_))
    return nullptr;
  return &database_.graphs[static_cast<std::size_t>(selectedArrayIndex_)];
}
} // namespace statescript
