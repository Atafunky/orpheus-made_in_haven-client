#include "UI/statescript_layout.hpp"
#include "UI/statescript_graph.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace statescript_layout
{
namespace ed = ax::NodeEditor;
namespace
{
struct LayeredLayoutResult
{
  std::vector<ImVec2> positions;
  ImVec2 size = ImVec2(0.0f, 0.0f);
};

LayeredLayoutResult ComputeLayeredLayout(int count, const std::vector<ImVec2> &sizes,
                                         const std::vector<std::pair<int, int>> &edges,
                                         const std::vector<int> &sortKeys, float gapX,
                                         float gapY, float componentGap)
{
  LayeredLayoutResult result;
  result.positions.assign(static_cast<size_t>(count), ImVec2(0.0f, 0.0f));
  if(count <= 0)
    return result;

  std::vector<std::vector<int>> adjacency(static_cast<size_t>(count));
  std::vector<std::vector<int>> undirected(static_cast<size_t>(count));
  std::unordered_set<unsigned long long> seenDirected;
  for(const auto &edge : edges)
  {
    const int from = edge.first;
    const int to = edge.second;
    if(from < 0 || to < 0 || from >= count || to >= count || from == to)
      continue;
    const unsigned long long key =
        (static_cast<unsigned long long>(static_cast<unsigned int>(from)) << 32) |
        static_cast<unsigned int>(to);
    if(!seenDirected.insert(key).second)
      continue;
    adjacency[from].push_back(to);
    undirected[from].push_back(to);
    undirected[to].push_back(from);
  }
  for(auto &neighbors : undirected)
  {
    std::sort(neighbors.begin(), neighbors.end());
    neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
  }

  // Strongly connected components (Tarjan), then longest-path layers on the
  // condensation DAG. Cycles end up in one layer instead of confusing layout.
  std::vector<int> discovery(static_cast<size_t>(count), -1);
  std::vector<int> low(static_cast<size_t>(count), 0);
  std::vector<int> componentOf(static_cast<size_t>(count), -1);
  std::vector<int> tarjanStack;
  std::vector<bool> onStack(static_cast<size_t>(count), false);
  int discoveryCounter = 0;
  int componentCount = 0;

  std::function<void(int)> visit = [&](int v)
  {
    discovery[v] = low[v] = discoveryCounter++;
    tarjanStack.push_back(v);
    onStack[v] = true;

    for(int w : adjacency[v])
    {
      if(discovery[w] == -1)
      {
        visit(w);
        low[v] = std::min(low[v], low[w]);
      }
      else if(onStack[w])
      {
        low[v] = std::min(low[v], discovery[w]);
      }
    }

    if(low[v] != discovery[v])
      return;

    while(true)
    {
      const int w = tarjanStack.back();
      tarjanStack.pop_back();
      onStack[w] = false;
      componentOf[w] = componentCount;
      if(w == v)
        break;
    }
    ++componentCount;
  };

  for(int i = 0; i < count; ++i)
    if(discovery[i] == -1)
      visit(i);

  std::vector<std::unordered_set<int>> componentAdjacency(static_cast<size_t>(componentCount));
  std::vector<int> componentIndegree(static_cast<size_t>(componentCount), 0);
  for(int v = 0; v < count; ++v)
  {
    for(int w : adjacency[v])
    {
      const int a = componentOf[v];
      const int b = componentOf[w];
      if(a != b && componentAdjacency[a].insert(b).second)
        ++componentIndegree[b];
    }
  }

  std::deque<int> queue;
  for(int component = 0; component < componentCount; ++component)
    if(componentIndegree[component] == 0)
      queue.push_back(component);

  std::vector<int> topologicalOrder;
  topologicalOrder.reserve(componentCount);
  while(!queue.empty())
  {
    const int component = queue.front();
    queue.pop_front();
    topologicalOrder.push_back(component);
    for(int next : componentAdjacency[component])
      if(--componentIndegree[next] == 0)
        queue.push_back(next);
  }

  std::vector<int> componentLayer(static_cast<size_t>(componentCount), 0);
  for(int component : topologicalOrder)
    for(int next : componentAdjacency[component])
      componentLayer[next] = std::max(componentLayer[next], componentLayer[component] + 1);

  std::vector<int> layer(static_cast<size_t>(count), 0);
  for(int i = 0; i < count; ++i)
    layer[i] = componentLayer[componentOf[i]];

  // Weakly connected components are laid out one below another.
  std::vector<int> componentId(static_cast<size_t>(count), -1);
  std::vector<std::vector<int>> weakComponents;
  for(int start = 0; start < count; ++start)
  {
    if(componentId[start] != -1)
      continue;

    const int id = static_cast<int>(weakComponents.size());
    weakComponents.emplace_back();
    std::vector<int> pending = {start};
    componentId[start] = id;

    while(!pending.empty())
    {
      const int v = pending.back();
      pending.pop_back();
      weakComponents.back().push_back(v);
      for(int w : undirected[v])
        if(componentId[w] == -1)
        {
          componentId[w] = id;
          pending.push_back(w);
        }
    }
  }

  auto sortKey = [&](int node) -> int
  {
    return node >= 0 && node < static_cast<int>(sortKeys.size()) ? sortKeys[node] : node;
  };

  std::sort(weakComponents.begin(), weakComponents.end(),
            [&](const std::vector<int> &a, const std::vector<int> &b)
            {
              if(a.size() != b.size())
                return a.size() > b.size();
              return sortKey(a.front()) < sortKey(b.front());
            });

  std::vector<ImVec2> positions(static_cast<size_t>(count), ImVec2(0.0f, 0.0f));
  float currentY = 0.0f;
  float maximumWidth = 0.0f;

  for(const std::vector<int> &component : weakComponents)
  {
    int maximumLayer = 0;
    for(int node : component)
      maximumLayer = std::max(maximumLayer, layer[node]);

    std::vector<int> layerKeys;
    std::vector<std::vector<int>> layerNodes;
    for(int node : component)
    {
      auto it = std::find(layerKeys.begin(), layerKeys.end(), layer[node]);
      if(it == layerKeys.end())
      {
        layerKeys.push_back(layer[node]);
        layerNodes.push_back({node});
      }
      else
      {
        layerNodes[static_cast<size_t>(it - layerKeys.begin())].push_back(node);
      }
    }

    std::vector<size_t> order(layerKeys.size());
    for(size_t i = 0; i < order.size(); ++i)
      order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return layerKeys[a] < layerKeys[b]; });

    for(size_t i = 0; i < order.size(); ++i)
      std::sort(layerNodes[order[i]].begin(), layerNodes[order[i]].end(),
                [&](int a, int b) { return sortKey(a) < sortKey(b); });

    // A few barycenter sweeps reduce link crossings in tall middle layers.
    for(int pass = 0; pass < 4; ++pass)
    {
      for(size_t layerIndex = 1; layerIndex < order.size(); ++layerIndex)
      {
        std::vector<int> &previous = layerNodes[order[layerIndex - 1]];
        std::vector<int> &current = layerNodes[order[layerIndex]];
        std::unordered_map<int, int> previousPosition;
        for(size_t i = 0; i < previous.size(); ++i)
          previousPosition[previous[i]] = static_cast<int>(i);

        std::vector<std::pair<float, int>> keyed;
        keyed.reserve(current.size());
        for(int node : current)
        {
          float sum = 0.0f;
          int neighbours = 0;
          for(int candidate : undirected[node])
          {
            const auto it = previousPosition.find(candidate);
            if(it != previousPosition.end())
            {
              sum += static_cast<float>(it->second);
              ++neighbours;
            }
          }
          const float key = neighbours > 0 ? sum / static_cast<float>(neighbours)
                                           : static_cast<float>(current.size());
          keyed.emplace_back(key, node);
        }
        std::stable_sort(keyed.begin(), keyed.end(),
                         [&](const std::pair<float, int> &a, const std::pair<float, int> &b)
                         {
                           if(a.first != b.first)
                             return a.first < b.first;
                           return sortKey(a.second) < sortKey(b.second);
                         });
        current.clear();
        for(const auto &entry : keyed)
          current.push_back(entry.second);
      }
    }

    std::vector<float> layerWidth(order.size(), 0.0f);
    std::vector<float> layerHeight(order.size(), 0.0f);
    float maximumHeight = 0.0f;
    for(size_t i = 0; i < order.size(); ++i)
    {
      const std::vector<int> &nodesInLayer = layerNodes[order[i]];
      for(int node : nodesInLayer)
        layerWidth[i] = std::max(layerWidth[i], sizes[node].x);
      layerHeight[i] = gapY * static_cast<float>(nodesInLayer.size() > 0 ? nodesInLayer.size() - 1 : 0);
      for(int node : nodesInLayer)
        layerHeight[i] += sizes[node].y;
      maximumHeight = std::max(maximumHeight, layerHeight[i]);
    }

    float x = 0.0f;
    for(size_t i = 0; i < order.size(); ++i)
    {
      const std::vector<int> &nodesInLayer = layerNodes[order[i]];
      float y = currentY + (maximumHeight - layerHeight[i]) * 0.5f;
      for(int node : nodesInLayer)
      {
        positions[node] = ImVec2(x, y);
        y += sizes[node].y + gapY;
      }
      x += layerWidth[i] + gapX;
    }
    maximumWidth = std::max(maximumWidth, x > 0.0f ? x - gapX : 0.0f);
    currentY += maximumHeight + componentGap;
  }

  result.positions = std::move(positions);
  result.size = ImVec2(maximumWidth, currentY > 0.0f ? currentY - componentGap : 0.0f);
  return result;
}
} // namespace

void LayoutGraph(statescript_view::ViewState &view, const statescript::Graph &graph)
{
  const int count = static_cast<int>(graph.nodes.size());
  if(count == 0 || view.nodes.size() < graph.nodes.size())
    return;

  // BuildGraph appends container comments after the graph nodes.
  std::vector<ImVec2> nodeSizes(graph.nodes.size(), ImVec2(240.0f, 90.0f));
  for(int i = 0; i < count; ++i)
  {
    const auto &node = view.nodes[i];
    if(node.Type != statescript_view::NodeType::Statescript)
      return;
    if(node.Size.x > 1.0f && node.Size.y > 1.0f)
      nodeSizes[i] = node.Size;
  }

  const int groupCount = static_cast<int>(view.groups.size());
  std::vector<int> nodeGroup(static_cast<size_t>(count), -1);
  for(int gi = 0; gi < groupCount; ++gi)
  {
    for(int member : view.groups[static_cast<size_t>(gi)].Members)
    {
      if(member < 0 || member >= count || nodeGroup[member] != -1)
        continue;
      nodeGroup[member] = gi;
    }
  }

  struct LayoutCluster
  {
    bool isGroup = false;
    statescript_view::Node *groupNode = nullptr;
    std::vector<int> members;
    std::vector<ImVec2> memberLocal;
    ImVec2 size = ImVec2(0.0f, 0.0f);
    ImVec2 groupDummySize = ImVec2(0.0f, 0.0f);
    float xOffset = 0.0f;
    float topOffset = 0.0f;
    int sortKey = 0;
  };

  const ImVec4 nodePadding = ed::GetStyle().NodePadding;
  constexpr float kGroupMargin = 20.0f;
  std::vector<LayoutCluster> clusters;
  std::vector<int> groupToCluster(static_cast<size_t>(groupCount), -1);

  // One cluster per non-empty container (group).
  for(int gi = 0; gi < groupCount; ++gi)
  {
    LayoutCluster cluster;
    cluster.isGroup = true;

    std::unordered_set<int> seen;
    for(int member : view.groups[static_cast<size_t>(gi)].Members)
    {
      if(member < 0 || member >= count || nodeGroup[member] != gi || !seen.insert(member).second)
        continue;
      cluster.members.push_back(member);
    }
    if(cluster.members.empty())
      continue;

    int sortKey = graph.nodes[cluster.members.front()].item;
    for(int member : cluster.members)
      sortKey = std::min(sortKey, graph.nodes[member].item);
    cluster.sortKey = sortKey;

    const auto groupNode = std::find_if(view.nodes.begin() + count, view.nodes.end(),
                                       [&](const auto &node) { return node.ID == view.groups[gi].ID; });
    if(groupNode != view.nodes.end())
    {
      cluster.groupNode = &*groupNode;
      const ImVec2 oldSize = groupNode->Size;
      const ImVec2 measured = ed::GetNodeSize(groupNode->ID);
      float topOffset = 0.0f;
      if(measured.y > 1.0f && oldSize.y > 1.0f)
        topOffset = measured.y - oldSize.y - nodePadding.w;
      if(topOffset <= 0.0f || topOffset > 120.0f)
        topOffset = ImGui::GetTextLineHeightWithSpacing() + nodePadding.y;
      cluster.topOffset = topOffset;
      cluster.xOffset = nodePadding.x;
    }

    // Lay out members inside this container independently from the rest of
    // the graph, so the group box never swallows unrelated nodes.
    std::unordered_map<int, int> localIndex;
    for(size_t i = 0; i < cluster.members.size(); ++i)
      localIndex[cluster.members[i]] = static_cast<int>(i);

    std::vector<ImVec2> localSizes;
    std::vector<int> localKeys;
    localSizes.reserve(cluster.members.size());
    localKeys.reserve(cluster.members.size());
    for(int member : cluster.members)
    {
      localSizes.push_back(nodeSizes[member]);
      localKeys.push_back(graph.nodes[member].item);
    }

    std::vector<std::pair<int, int>> localEdges;
    for(const statescript::Link &link : graph.links)
    {
      const auto fromIt = localIndex.find(link.fromNode);
      const auto toIt = localIndex.find(link.toNode);
      if(fromIt != localIndex.end() && toIt != localIndex.end())
        localEdges.emplace_back(fromIt->second, toIt->second);
    }

    const LayeredLayoutResult inner = ComputeLayeredLayout(
        static_cast<int>(cluster.members.size()), localSizes, localEdges, localKeys,
        100.0f, 28.0f, 80.0f);
    cluster.groupDummySize =
        ImVec2(inner.size.x + kGroupMargin * 2.0f, inner.size.y + kGroupMargin * 2.0f);
    cluster.size = ImVec2(cluster.xOffset + cluster.groupDummySize.x + nodePadding.z,
                          cluster.topOffset + cluster.groupDummySize.y + nodePadding.w);
    cluster.memberLocal.reserve(cluster.members.size());
    for(const ImVec2 &position : inner.positions)
      cluster.memberLocal.push_back(ImVec2(position.x + kGroupMargin, position.y + kGroupMargin));

    groupToCluster[gi] = static_cast<int>(clusters.size());
    clusters.push_back(std::move(cluster));
  }

  // Nodes not inside any group become singleton clusters.
  std::vector<int> nodeCluster(static_cast<size_t>(count), -1);
  for(int i = 0; i < count; ++i)
  {
    if(nodeGroup[i] != -1 && groupToCluster[static_cast<size_t>(nodeGroup[i])] >= 0)
    {
      const int ci = groupToCluster[static_cast<size_t>(nodeGroup[i])];
      nodeCluster[i] = ci;
      continue;
    }
    LayoutCluster cluster;
    cluster.isGroup = false;
    cluster.members.push_back(i);
    cluster.memberLocal.push_back(ImVec2(0.0f, 0.0f));
    cluster.size = nodeSizes[i];
    cluster.sortKey = graph.nodes[i].item;
    nodeCluster[i] = static_cast<int>(clusters.size());
    clusters.push_back(std::move(cluster));
  }

  std::vector<ImVec2> clusterSizes;
  std::vector<int> clusterKeys;
  clusterSizes.reserve(clusters.size());
  clusterKeys.reserve(clusters.size());
  for(const LayoutCluster &cluster : clusters)
  {
    clusterSizes.push_back(cluster.size);
    clusterKeys.push_back(cluster.sortKey);
  }

  std::vector<std::pair<int, int>> clusterEdges;
  for(const statescript::Link &link : graph.links)
  {
    if(link.fromNode < 0 || link.toNode < 0 || link.fromNode >= count || link.toNode >= count)
      continue;
    const int fromCluster = nodeCluster[link.fromNode];
    const int toCluster = nodeCluster[link.toNode];
    if(fromCluster >= 0 && toCluster >= 0 && fromCluster != toCluster)
      clusterEdges.emplace_back(fromCluster, toCluster);
  }

  const LayeredLayoutResult outer =
      ComputeLayeredLayout(static_cast<int>(clusters.size()), clusterSizes, clusterEdges,
                           clusterKeys, 160.0f, 40.0f, 120.0f);

  for(size_t ci = 0; ci < clusters.size(); ++ci)
  {
    const LayoutCluster &cluster = clusters[ci];
    const ImVec2 clusterPosition = outer.positions[ci];
    if(!cluster.isGroup)
    {
      if(!cluster.members.empty())
        ed::SetNodePosition(view.nodes[cluster.members.front()].ID, clusterPosition);
      continue;
    }

    if(auto *groupNode = cluster.groupNode)
    {
      groupNode->Size = cluster.groupDummySize;
      ed::SetNodePosition(groupNode->ID, clusterPosition);
      ed::SetGroupSize(groupNode->ID, cluster.groupDummySize);
    }
    const ImVec2 contentOrigin(clusterPosition.x + cluster.xOffset,
                               clusterPosition.y + cluster.topOffset);
    for(size_t i = 0; i < cluster.members.size(); ++i)
      ed::SetNodePosition(view.nodes[cluster.members[i]].ID,
                          ImVec2(contentOrigin.x + cluster.memberLocal[i].x,
                                 contentOrigin.y + cluster.memberLocal[i].y));
  }
}
} // namespace statescript_layout
