// node_viewer.cpp - blueprint-style node editor demo.
//
// Ported from imgui-node-editor's examples/blueprints-example so the overlay
// can show the same node widgets (UI/utilities/builders.*, drawing.*,
// widgets.*). The example's host application (GLFW/Win32 window, renderer,
// texture loader, left-hand selection pane) is not part of this demo:
//   * node_viewer is renderer-agnostic - it draws through ImGui draw lists
//     only, so both the DX11 overlay and the standalone test window share it;
//   * no node settings file is written (the overlay runs inside a game, and
//     io.IniFilename is already disabled there as well);
//   * the header background image is optional. Without one the blueprint
//     builder falls back to the solid node header colour.
// Everything the demo owns lives in g_Demo; Init()/Shutdown() bound its
// lifetime to the ImGui context.
// =============================================================================

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#    define IMGUI_DEFINE_MATH_OPERATORS
#endif

#include "UI/node_viewer.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_node_editor.h>

#include "UI/statescript_graph.hpp"
#include "UI/graph_view_model.hpp"
#include "UI/debug_session.hpp"
#include "UI/utilities/builders.h"
#include "UI/utilities/widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ed = ax::NodeEditor;
namespace util = ax::NodeEditor::Utilities;
using ax::Widgets::IconType;

namespace
{
// =============================================================================
// Data model (same shape as examples/blueprints-example)
// =============================================================================

enum class PinType
{
  Flow,
  Bool,
  Int,
  Float,
  String,
  Object,
  Function,
  Delegate,
};

enum class PinKind
{
  Output,
  Input
};

enum class NodeType
{
  Blueprint,
  Simple,
  Tree,
  Comment,
  Houdini,
  Statescript
};

enum class GraphMode
{
  BlueprintDemo,
  Statescript
};

struct Node;

struct Pin
{
  ed::PinId ID;
  Node *Owner = nullptr;
  std::string Name;
  PinType Type = PinType::Flow;
  PinKind Kind = PinKind::Input;
  char Text[128] = "Edit Me\nMultiline!";    // edited next to a String output

  // Statescript pin metadata. FieldName is the serialized field name and is
  // used to resolve links; Config pins carry a value instead of an edge.
  std::string FieldName;
  std::string ValueClass;
  std::string ValueText;
  bool IsFlow = false;
  bool IsConfig = false;

  Pin(int id, const char *name, PinType type)
      : ID(id), Name(name), Type(type), Kind(PinKind::Input)
  {
  }
};

struct Node
{
  ed::NodeId ID;
  std::string Name;
  std::vector<Pin> Inputs;
  std::vector<Pin> Outputs;
  ImColor Color;
  NodeType Type = NodeType::Blueprint;
  ImVec2 Size;

  // Statescript metadata, filled for NodeType::Statescript only.
  int SsItem = -1;
  int SsUid = 0;
  int SsRid = 0;
  int SsState = -1;
  int SsRemote = -1;
  int SsContainer = -1;
  bool SsClientOnly = false;
  bool SsServerOnly = false;
  std::string SsClass;

  Node(int id, const char *name, ImColor color = ImColor(255, 255, 255))
      : ID(id), Name(name), Color(color), Size(0, 0)
  {
  }
};

struct Link
{
  ed::LinkId ID;
  ed::PinId StartPinID;
  ed::PinId EndPinID;
  ImColor Color;

  Link(ed::LinkId id, ed::PinId startPinId, ed::PinId endPinId)
      : ID(id), StartPinID(startPinId), EndPinID(endPinId), Color(255, 255, 255)
  {
  }
};

struct StatescriptGroup
{
  ed::NodeId ID = 0;
  std::vector<int> Members;    // indices into statescript::Graph::nodes
};

struct DemoState
{
  ed::EditorContext *editor = nullptr;
  int nextId = 1;
  std::vector<Node> nodes;
  std::vector<Link> links;
  bool showOrdinals = false;
  bool resetRequested = false;
  int framesUntilFit = 2;    // node sizes are only known after the first draw
  const int pinIconSize = 24;

  // Graph selection. The whole game_graphs database is loaded from disk at
  // startup; if it cannot be loaded, the original blueprint demo remains
  // available.
  GraphMode graphMode = GraphMode::BlueprintDemo;
  statescript::Database statescriptDatabase;
  statescript::GraphViewModel graphModel;
  statescript::DebugSession debugSession;
  int statescriptGraphIndex = 11;    // position in Database::graphs
  bool statescriptLayoutPending = false;
  std::vector<ed::NodeId> statescriptNodeIds;    // same order as Graph::nodes
  std::vector<StatescriptGroup> statescriptGroups;
  // StateScript is a source-backed view. Cache linked pins while building so
  // rendering does not scan every edge for every pin.
  std::unordered_set<void *> linkedPins;
  bool readOnly = true;

  // Zoom / highlight controls for statescript nodes.
  int nodeIdMode = 0;              // 0 = item (pos), 1 = uid, 2 = rid
  char nodeIdInput[32] = {};
  ed::NodeId statescriptHighlightNode = 0;

  // Context-menu / link-drag state, kept across frames just like the example.
  ed::NodeId contextNodeId = 0;
  ed::LinkId contextLinkId = 0;
  ed::PinId contextPinId = 0;
  bool createNewNode = false;
  ed::PinId draggedLinkPinId = 0;     // pin at the loose end, used to dim pins
  ed::PinId createNodeFromPinId = 0;  // pin the new node should auto-connect to
  ImVec2 openPopupPosition = ImVec2(0, 0);
};

DemoState g_nv;

int GetNextId() { return g_nv.nextId++; }

statescript::Graph *CurrentStatescriptGraph()
{
  statescript::Database &database = g_nv.statescriptDatabase;
  if(!database.loaded || g_nv.statescriptGraphIndex < 0 ||
     g_nv.statescriptGraphIndex >= static_cast<int>(database.graphs.size()))
    return nullptr;
  if(!statescript::EnsureGraphLoaded(database, g_nv.statescriptGraphIndex))
    return nullptr;
  return &database.graphs[static_cast<size_t>(g_nv.statescriptGraphIndex)];
}

// =============================================================================
// Small helpers
// =============================================================================

const char *GetNodeTypeName(NodeType type)
{
  switch(type)
  {
    case NodeType::Blueprint: return "Blueprint";
    case NodeType::Simple: return "Simple";
    case NodeType::Tree: return "Tree";
    case NodeType::Comment: return "Comment";
    case NodeType::Houdini: return "Houdini";
    case NodeType::Statescript: return "Statescript";
  }
  return "Unknown";
}

ImRect ImGui_GetItemRect()
{
  return ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}

ImRect ImRect_Expanded(const ImRect &rect, float x, float y)
{
  ImRect result = rect;
  result.Min.x -= x;
  result.Min.y -= y;
  result.Max.x += x;
  result.Max.y += y;
  return result;
}

Node *FindNode(ed::NodeId id)
{
  for(Node &node : g_nv.nodes)
    if(node.ID == id)
      return &node;
  return nullptr;
}

Link *FindLink(ed::LinkId id)
{
  for(Link &link : g_nv.links)
    if(link.ID == id)
      return &link;
  return nullptr;
}

Pin *FindPin(ed::PinId id)
{
  if(!id)
    return nullptr;

  for(Node &node : g_nv.nodes)
  {
    for(Pin &pin : node.Inputs)
      if(pin.ID == id)
        return &pin;

    for(Pin &pin : node.Outputs)
      if(pin.ID == id)
        return &pin;
  }

  return nullptr;
}

bool IsPinLinked(ed::PinId id)
{
  if(!id)
    return false;

  for(const Link &link : g_nv.links)
    if(link.StartPinID == id || link.EndPinID == id)
      return true;

  return false;
}

bool CanCreateLink(Pin *a, Pin *b)
{
  if(!a || !b || a == b || a->Kind == b->Kind || a->Type != b->Type || a->Owner == b->Owner)
    return false;

  // An input takes one link, which also rules out a second link between the
  // same pins.
  Pin *input = a->Kind == PinKind::Input ? a : b;
  return !IsPinLinked(input->ID);
}

void BuildNode(Node *node)
{
  for(Pin &input : node->Inputs)
  {
    input.Owner = node;
    input.Kind = PinKind::Input;
  }

  for(Pin &output : node->Outputs)
  {
    output.Owner = node;
    output.Kind = PinKind::Output;
  }
}

// Erasing nodes moves every later element, so their pins must be re-pointed
// at the element that now owns them.
void BuildNodes()
{
  for(Node &node : g_nv.nodes)
    BuildNode(&node);
}

// =============================================================================
// Node factories
// =============================================================================

Node *AddNode(const char *name, ImColor color = ImColor(255, 255, 255),
              NodeType type = NodeType::Blueprint)
{
  g_nv.nodes.emplace_back(GetNextId(), name, color);
  Node *node = &g_nv.nodes.back();
  node->Type = type;
  return node;
}

Pin *AddInput(Node *node, const char *name, PinType type)
{
  node->Inputs.emplace_back(GetNextId(), name, type);
  return &node->Inputs.back();
}

Pin *AddOutput(Node *node, const char *name, PinType type)
{
  node->Outputs.emplace_back(GetNextId(), name, type);
  return &node->Outputs.back();
}

Node *SpawnInputActionNode()
{
  Node *node = AddNode("InputAction Fire", ImColor(255, 128, 128));
  AddOutput(node, "", PinType::Delegate);
  AddOutput(node, "Pressed", PinType::Flow);
  AddOutput(node, "Released", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnBranchNode()
{
  Node *node = AddNode("Branch");
  AddInput(node, "", PinType::Flow);
  AddInput(node, "Condition", PinType::Bool);
  AddOutput(node, "True", PinType::Flow);
  AddOutput(node, "False", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnDoNNode()
{
  Node *node = AddNode("Do N");
  AddInput(node, "Enter", PinType::Flow);
  AddInput(node, "N", PinType::Int);
  AddInput(node, "Reset", PinType::Flow);
  AddOutput(node, "Exit", PinType::Flow);
  AddOutput(node, "Counter", PinType::Int);
  BuildNode(node);
  return node;
}

Node *SpawnOutputActionNode()
{
  Node *node = AddNode("OutputAction");
  AddInput(node, "Sample", PinType::Float);
  AddOutput(node, "Condition", PinType::Bool);
  AddInput(node, "Event", PinType::Delegate);
  BuildNode(node);
  return node;
}

Node *SpawnPrintStringNode()
{
  Node *node = AddNode("Print String");
  AddInput(node, "", PinType::Flow);
  AddInput(node, "In String", PinType::String);
  AddOutput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnMessageNode()
{
  Node *node = AddNode("", ImColor(128, 195, 248), NodeType::Simple);
  AddOutput(node, "Message", PinType::String);
  BuildNode(node);
  return node;
}

Node *SpawnSetTimerNode()
{
  Node *node = AddNode("Set Timer", ImColor(128, 195, 248));
  AddInput(node, "", PinType::Flow);
  AddInput(node, "Object", PinType::Object);
  AddInput(node, "Function Name", PinType::Function);
  AddInput(node, "Time", PinType::Float);
  AddInput(node, "Looping", PinType::Bool);
  AddOutput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnLessNode()
{
  Node *node = AddNode("<", ImColor(128, 195, 248), NodeType::Simple);
  AddInput(node, "", PinType::Float);
  AddInput(node, "", PinType::Float);
  AddOutput(node, "", PinType::Float);
  BuildNode(node);
  return node;
}

Node *SpawnWeirdNode()
{
  Node *node = AddNode("o.O", ImColor(128, 195, 248), NodeType::Simple);
  AddInput(node, "", PinType::Float);
  AddOutput(node, "", PinType::Float);
  AddOutput(node, "", PinType::Float);
  BuildNode(node);
  return node;
}

Node *SpawnTraceByChannelNode()
{
  Node *node = AddNode("Single Line Trace by Channel", ImColor(255, 128, 64));
  AddInput(node, "", PinType::Flow);
  AddInput(node, "Start", PinType::Flow);
  AddInput(node, "End", PinType::Int);
  AddInput(node, "Trace Channel", PinType::Float);
  AddInput(node, "Trace Complex", PinType::Bool);
  AddInput(node, "Actors to Ignore", PinType::Int);
  AddInput(node, "Draw Debug Type", PinType::Bool);
  AddInput(node, "Ignore Self", PinType::Bool);
  AddOutput(node, "", PinType::Flow);
  AddOutput(node, "Out Hit", PinType::Float);
  AddOutput(node, "Return Value", PinType::Bool);
  BuildNode(node);
  return node;
}

Node *SpawnTreeSequenceNode()
{
  Node *node = AddNode("Sequence", ImColor(255, 255, 255), NodeType::Tree);
  AddInput(node, "", PinType::Flow);
  AddOutput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnTreeTaskNode()
{
  Node *node = AddNode("Move To", ImColor(255, 255, 255), NodeType::Tree);
  AddInput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnTreeTask2Node()
{
  Node *node = AddNode("Random Wait", ImColor(255, 255, 255), NodeType::Tree);
  AddInput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnComment()
{
  Node *node = AddNode("Test Comment", ImColor(255, 255, 255), NodeType::Comment);
  node->Size = ImVec2(300, 200);
  BuildNode(node);
  return node;
}

Node *SpawnHoudiniTransformNode()
{
  Node *node = AddNode("Transform", ImColor(255, 255, 255), NodeType::Houdini);
  AddInput(node, "", PinType::Flow);
  AddOutput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

Node *SpawnHoudiniGroupNode()
{
  Node *node = AddNode("Group", ImColor(255, 255, 255), NodeType::Houdini);
  AddInput(node, "", PinType::Flow);
  AddInput(node, "", PinType::Flow);
  AddOutput(node, "", PinType::Flow);
  BuildNode(node);
  return node;
}

// =============================================================================
// Default graph (same nodes, positions and links as the example)
// =============================================================================

void SpawnInitialGraph()
{
  Node *node = nullptr;
  ed::NodeId sequenceId = 0, taskId = 0, task2Id = 0;
  ed::NodeId transformId = 0, groupId = 0;

  node = SpawnInputActionNode();      ed::SetNodePosition(node->ID, ImVec2(-252, 220));
  node = SpawnBranchNode();           ed::SetNodePosition(node->ID, ImVec2(-300, 351));
  node = SpawnDoNNode();              ed::SetNodePosition(node->ID, ImVec2(-238, 504));
  node = SpawnOutputActionNode();     ed::SetNodePosition(node->ID, ImVec2(71, 80));
  node = SpawnSetTimerNode();         ed::SetNodePosition(node->ID, ImVec2(168, 316));

  node = SpawnTreeSequenceNode();     ed::SetNodePosition(node->ID, ImVec2(1028, 329));
  sequenceId = node->ID;
  node = SpawnTreeTaskNode();         ed::SetNodePosition(node->ID, ImVec2(1204, 458));
  taskId = node->ID;
  node = SpawnTreeTask2Node();        ed::SetNodePosition(node->ID, ImVec2(868, 538));
  task2Id = node->ID;

  node = SpawnComment();              ed::SetNodePosition(node->ID, ImVec2(112, 576));
  ed::SetGroupSize(node->ID, ImVec2(384, 154));
  node = SpawnComment();              ed::SetNodePosition(node->ID, ImVec2(800, 224));
  ed::SetGroupSize(node->ID, ImVec2(640, 400));

  node = SpawnLessNode();             ed::SetNodePosition(node->ID, ImVec2(366, 652));
  node = SpawnWeirdNode();            ed::SetNodePosition(node->ID, ImVec2(144, 652));
  node = SpawnMessageNode();          ed::SetNodePosition(node->ID, ImVec2(-348, 698));
  node = SpawnPrintStringNode();      ed::SetNodePosition(node->ID, ImVec2(-69, 652));

  node = SpawnHoudiniTransformNode(); ed::SetNodePosition(node->ID, ImVec2(500, -70));
  transformId = node->ID;
  node = SpawnHoudiniGroupNode();     ed::SetNodePosition(node->ID, ImVec2(500, 42));
  groupId = node->ID;

  BuildNodes();

  if(Node *sequence = FindNode(sequenceId))
  {
    if(Node *task = FindNode(taskId))
      g_nv.links.emplace_back(Link(GetNextId(), sequence->Outputs[0].ID, task->Inputs[0].ID));
    if(Node *task2 = FindNode(task2Id))
      g_nv.links.emplace_back(Link(GetNextId(), sequence->Outputs[0].ID, task2->Inputs[0].ID));
  }

  if(Node *transform = FindNode(transformId))
  {
    if(Node *group = FindNode(groupId))
      g_nv.links.emplace_back(Link(GetNextId(), transform->Outputs[0].ID, group->Inputs[0].ID));
  }
}

// =============================================================================
// Statescript graphs (game_graphs_*.json.gz)
// =============================================================================

ImColor GetStatescriptNodeColor(const std::string &className)
{
  if(className.rfind("STUStatescriptEntry", 0) == 0)
    return ImColor(226, 112, 112);
  if(className.rfind("STUStatescriptState", 0) == 0)
    return ImColor(106, 166, 238);
  if(className.rfind("STUStatescriptAction", 0) == 0)
    return ImColor(106, 198, 148);
  return ImColor(150, 150, 150);
}

PinType GetStatescriptPinType(const statescript::Pin &pin)
{
  if(pin.flow)
    return PinType::Flow;

  if(pin.valueClass == "STUConfigVarBool")
    return PinType::Bool;
  if(pin.valueClass == "STUConfigVarInt")
    return PinType::Int;
  if(pin.valueClass == "STUConfigVarFloat")
    return PinType::Float;
  if(pin.valueClass == "STUConfigVarString")
    return PinType::String;
  return PinType::Object;
}

void BuildStatescriptGraph()
{
  statescript::Graph *current = CurrentStatescriptGraph();
  if(!current)
    return;
  const statescript::Graph &graph = *current;

  g_nv.statescriptNodeIds.assign(graph.nodes.size(), 0);
  g_nv.statescriptGroups.clear();

  for(size_t index = 0; index < graph.nodes.size(); ++index)
  {
    const statescript::Node &source = graph.nodes[index];
    Node *node =
        AddNode(source.title.c_str(), GetStatescriptNodeColor(source.className),
                NodeType::Statescript);

    node->SsItem = source.item;
    node->SsUid = source.uid;
    node->SsRid = source.rid;
    node->SsState = source.stateIndex;
    node->SsRemote = source.remoteIndex;
    node->SsContainer = source.container;
    node->SsClientOnly = source.clientOnly;
    node->SsServerOnly = source.serverOnly;
    node->SsClass = source.className;

    for(const statescript::Pin &sourcePin : source.inputs)
    {
      Pin *pin = AddInput(node, sourcePin.label.c_str(), GetStatescriptPinType(sourcePin));
      pin->FieldName = sourcePin.field;
      pin->ValueClass = sourcePin.valueClass;
      pin->ValueText = sourcePin.valueText;
      pin->IsFlow = sourcePin.flow;
      pin->IsConfig = sourcePin.config;
    }

    for(const statescript::Pin &sourcePin : source.outputs)
    {
      Pin *pin = AddOutput(node, sourcePin.label.c_str(), GetStatescriptPinType(sourcePin));
      pin->FieldName = sourcePin.field;
      pin->ValueClass = sourcePin.valueClass;
      pin->ValueText = sourcePin.valueText;
      pin->IsFlow = sourcePin.flow;
      pin->IsConfig = sourcePin.config;
    }

    BuildNode(node);
    g_nv.statescriptNodeIds[index] = node->ID;

    // A temporary grid; the real layout runs after the first draw, when the
    // actual node sizes are known from imgui-node-editor.
    ed::SetNodePosition(node->ID, ImVec2(static_cast<float>(index % 8) * 320.0f,
                                         static_cast<float>(index / 8) * 200.0f));
  }

  g_nv.linkedPins.clear();
  for(const statescript::Link &sourceLink : graph.links)
  {
    if(sourceLink.fromNode < 0 || sourceLink.toNode < 0 ||
       sourceLink.fromNode >= static_cast<int>(g_nv.statescriptNodeIds.size()) ||
       sourceLink.toNode >= static_cast<int>(g_nv.statescriptNodeIds.size()))
      continue;

    Node *from = FindNode(g_nv.statescriptNodeIds[sourceLink.fromNode]);
    Node *to = FindNode(g_nv.statescriptNodeIds[sourceLink.toNode]);
    if(!from || !to)
      continue;

    Pin *fromPin = nullptr;
    for(Pin &pin : from->Outputs)
      if(pin.FieldName == sourceLink.fromField)
      {
        fromPin = &pin;
        break;
      }

    Pin *toPin = nullptr;
    for(Pin &pin : to->Inputs)
      if(pin.FieldName == sourceLink.toField)
      {
        toPin = &pin;
        break;
      }

    if(!fromPin || !toPin)
      continue;

    g_nv.links.emplace_back(Link(GetNextId(), fromPin->ID, toPin->ID));
    g_nv.links.back().Color = ImColor(255, 255, 255);
    g_nv.linkedPins.insert(fromPin->ID.AsPointer());
    g_nv.linkedPins.insert(toPin->ID.AsPointer());
  }

  // Non-empty containers become comment groups around their member nodes.
  for(const statescript::Container &container : graph.containers)
  {
    if(container.members.empty())
      continue;

    const std::string name = "Group #" + std::to_string(container.item) + " 路 " +
                             container.className;
    Node *group = AddNode(name.c_str(), ImColor(255, 255, 255), NodeType::Comment);
    group->Size = ImVec2(220.0f, 140.0f);
    ed::SetNodePosition(group->ID, ImVec2(0.0f, static_cast<float>(graph.nodes.size()) * 220.0f));
    g_nv.statescriptGroups.push_back({group->ID, container.members});
  }

  BuildNodes();

  g_nv.statescriptLayoutPending = true;
  g_nv.framesUntilFit = 2;
}

void BuildCurrentGraph()
{
  if(g_nv.graphMode == GraphMode::Statescript && CurrentStatescriptGraph())
    BuildStatescriptGraph();
  // The original blueprint demo graph is kept in this file for reference but
  // intentionally no longer shown from the GUI.
}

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

void LayoutStatescriptGraph()
{
  statescript::Graph *currentGraph = CurrentStatescriptGraph();
  if(!currentGraph)
  {
    g_nv.statescriptLayoutPending = false;
    return;
  }
  const statescript::Graph &graph = *currentGraph;
  const int count = static_cast<int>(graph.nodes.size());
  if(count == 0 || g_nv.statescriptNodeIds.size() != graph.nodes.size())
  {
    g_nv.statescriptLayoutPending = false;
    return;
  }

  std::vector<Node *> nodes(static_cast<size_t>(count), nullptr);
  std::vector<ImVec2> nodeSizes(static_cast<size_t>(count), ImVec2(240.0f, 90.0f));
  for(int i = 0; i < count; ++i)
  {
    nodes[i] = FindNode(g_nv.statescriptNodeIds[i]);
    if(!nodes[i])
    {
      g_nv.statescriptLayoutPending = false;
      return;
    }
    if(nodes[i]->Size.x > 1.0f && nodes[i]->Size.y > 1.0f)
      nodeSizes[i] = nodes[i]->Size;
  }

  const int groupCount = static_cast<int>(g_nv.statescriptGroups.size());
  std::vector<int> nodeGroup(static_cast<size_t>(count), -1);
  for(int gi = 0; gi < groupCount; ++gi)
  {
    for(int member : g_nv.statescriptGroups[static_cast<size_t>(gi)].Members)
    {
      if(member < 0 || member >= count || nodeGroup[member] != -1)
        continue;
      nodeGroup[member] = gi;
    }
  }

  struct LayoutCluster
  {
    bool isGroup = false;
    int groupIndex = -1;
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
    cluster.groupIndex = gi;

    std::unordered_set<int> seen;
    for(int member : g_nv.statescriptGroups[static_cast<size_t>(gi)].Members)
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

    Node *groupNode = FindNode(g_nv.statescriptGroups[static_cast<size_t>(gi)].ID);
    if(groupNode)
    {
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
        ed::SetNodePosition(nodes[cluster.members.front()]->ID, clusterPosition);
      continue;
    }

    Node *groupNode = FindNode(g_nv.statescriptGroups[static_cast<size_t>(cluster.groupIndex)].ID);
    if(groupNode)
    {
      groupNode->Size = cluster.groupDummySize;
      ed::SetNodePosition(groupNode->ID, clusterPosition);
      ed::SetGroupSize(groupNode->ID, cluster.groupDummySize);
    }
    const ImVec2 contentOrigin(clusterPosition.x + cluster.xOffset,
                               clusterPosition.y + cluster.topOffset);
    for(size_t i = 0; i < cluster.members.size(); ++i)
      ed::SetNodePosition(nodes[cluster.members[i]]->ID,
                          ImVec2(contentOrigin.x + cluster.memberLocal[i].x,
                                 contentOrigin.y + cluster.memberLocal[i].y));
  }

  g_nv.statescriptLayoutPending = false;
}

std::string GetEnvironmentString(const char *name)
{
#if defined(_MSC_VER)
  char *value = nullptr;
  size_t length = 0;
  std::string result;
  if(_dupenv_s(&value, &length, name) == 0 && value && *value)
    result = value;
  if(value)
    std::free(value);
  return result;
#else
  const char *value = std::getenv(name);
  return value && *value ? std::string(value) : std::string();
#endif
}

bool LoadStatescriptDatabase(const std::string &explicitPath, statescript::Database &out)
{
  std::vector<std::string> candidates;
  if(!explicitPath.empty())
    candidates.push_back(explicitPath);

  for(const char *name : {"OV_GAME_GRAPHS"})
  {
    const std::string value = GetEnvironmentString(name);
    if(!value.empty())
      candidates.push_back(value);
  }

  candidates.emplace_back(
      "D:/Games/Overwatch.MULTi.1.74.0.0.104319-DevHackers/ORPHEUS/runtime-data/data/"
      "game_graphs_174.json.gz");
  candidates.emplace_back("game_graphs_174.json.gz");

  std::string firstRealError;
  for(const std::string &candidate : candidates)
  {
    statescript::Database database;
    if(statescript::LoadDatabase(candidate, database))
    {
      out = std::move(database);
      return true;
    }

    if(firstRealError.empty() && database.error.rfind("cannot open", 0) != 0)
      firstRealError = database.error;
    out.error = database.error;
  }

  if(!firstRealError.empty())
    out.error = firstRealError;
  return false;
}

// =============================================================================
// Editor lifetime
// =============================================================================

void DestroyEditor()
{
  if(!g_nv.editor)
    return;

  ed::SetCurrentEditor(g_nv.editor);
  ed::DestroyEditor(g_nv.editor);
  g_nv.editor = nullptr;
  ed::SetCurrentEditor(nullptr);

  g_nv.nodes.clear();
  g_nv.links.clear();
  g_nv.nextId = 1;

  g_nv.statescriptNodeIds.clear();
  g_nv.statescriptGroups.clear();
  g_nv.linkedPins.clear();
  g_nv.statescriptLayoutPending = false;
  g_nv.statescriptHighlightNode = 0;

  g_nv.contextNodeId = 0;
  g_nv.contextLinkId = 0;
  g_nv.contextPinId = 0;
  g_nv.createNewNode = false;
  g_nv.draggedLinkPinId = 0;
  g_nv.createNodeFromPinId = 0;
}

void CreateEditor()
{
  ed::Config config;
  // No NodeEditor.json next to the game executable; the demo graph is rebuilt
  // from SpawnInitialGraph() / BuildStatescriptGraph() every time instead.
  config.SettingsFile = nullptr;

  g_nv.editor = ed::CreateEditor(&config);
  ed::SetCurrentEditor(g_nv.editor);

  BuildCurrentGraph();

  // Fit the view once the first frame has measured every node. The
  // statescript layout also creates comment groups, whose final size is only
  // known one frame after the node positions were computed.
  g_nv.framesUntilFit = g_nv.graphMode == GraphMode::Statescript ? 3 : 2;
}

// =============================================================================
// Drawing helpers
// =============================================================================

ImColor GetIconColor(PinType type)
{
  switch(type)
  {
    default:
    case PinType::Flow: return ImColor(255, 255, 255);
    case PinType::Bool: return ImColor(220, 48, 48);
    case PinType::Int: return ImColor(68, 201, 156);
    case PinType::Float: return ImColor(147, 226, 74);
    case PinType::String: return ImColor(124, 21, 153);
    case PinType::Object: return ImColor(51, 150, 215);
    case PinType::Function: return ImColor(218, 0, 183);
    case PinType::Delegate: return ImColor(255, 48, 48);
  }
}

void DrawPinIcon(const Pin &pin, bool connected, int alpha)
{
  IconType iconType;
  ImColor color = GetIconColor(pin.Type);
  color.Value.w = alpha / 255.0f;
  switch(pin.Type)
  {
    case PinType::Flow: iconType = IconType::Flow; break;
    case PinType::Bool: iconType = IconType::Circle; break;
    case PinType::Int: iconType = IconType::Circle; break;
    case PinType::Float: iconType = IconType::Circle; break;
    case PinType::String: iconType = IconType::Circle; break;
    case PinType::Object: iconType = IconType::Circle; break;
    case PinType::Function: iconType = IconType::Circle; break;
    case PinType::Delegate: iconType = IconType::Square; break;
    default: return;
  }

  const ImVec2 size(static_cast<float>(g_nv.pinIconSize),
                    static_cast<float>(g_nv.pinIconSize));
  ax::Widgets::Icon(size, iconType, connected, color, ImColor(32, 32, 32, alpha));
}

void DrawStatescriptNodes(Pin *newLinkPin, util::BlueprintNodeBuilder &builder)
{
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Statescript)
      continue;

    builder.Begin(node.ID);
    builder.Header(node.Color);
    ImGui::Spring(0);
    ImGui::TextUnformatted(node.Name.c_str());
    ImGui::Spring(1);
    ImGui::TextDisabled("#%d", node.SsItem);
    ImGui::Dummy(ImVec2(0, 28));
    builder.EndHeader();

    for(Pin &input : node.Inputs)
    {
      float alpha = ImGui::GetStyle().Alpha;
      if(newLinkPin && !CanCreateLink(newLinkPin, &input) && &input != newLinkPin)
        alpha = alpha * (48.0f / 255.0f);

      builder.Input(input.ID);
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      DrawPinIcon(input, g_nv.linkedPins.find(input.ID.AsPointer()) != g_nv.linkedPins.end(),
                  static_cast<int>(alpha * 255));
      ImGui::Spring(0);
      if(!input.Name.empty())
      {
        ImGui::TextUnformatted(input.Name.c_str());
        ImGui::Spring(0);
      }
      ImGui::PopStyleVar();
      builder.EndInput();
    }

    for(Pin &output : node.Outputs)
    {
      float alpha = ImGui::GetStyle().Alpha;
      if(newLinkPin && !CanCreateLink(newLinkPin, &output) && &output != newLinkPin)
        alpha = alpha * (48.0f / 255.0f);

      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      builder.Output(output.ID);
      if(!output.Name.empty())
      {
        ImGui::Spring(0);
        ImGui::TextUnformatted(output.Name.c_str());
      }
      ImGui::Spring(0);
      DrawPinIcon(output, g_nv.linkedPins.find(output.ID.AsPointer()) != g_nv.linkedPins.end(),
                  static_cast<int>(alpha * 255));
      ImGui::PopStyleVar();
      builder.EndOutput();
    }

    builder.End();
    node.Size = ed::GetNodeSize(node.ID);
  }
}

bool MatchGraphFilter(const statescript::Graph &graph, int arrayIndex, const std::string &needle)
{
  if(needle.empty())
    return true;
  if(std::to_string(arrayIndex).find(needle) != std::string::npos)
    return true;
  if(std::to_string(graph.index).find(needle) != std::string::npos)
    return true;
  if(needle == "root" && graph.isRoot)
    return true;
  if(needle == "mode" && !graph.modeScripts.empty())
    return true;
  for(const std::string &mode : graph.modeScripts)
    if(mode.find(needle) != std::string::npos)
      return true;
  return false;
}

void DrawGraphSelector()
{
  const statescript::Database &database = g_nv.statescriptDatabase;
  if(!database.loaded || database.graphs.empty())
    return;

  const int graphCount = static_cast<int>(database.graphs.size());
  const int current = std::clamp(g_nv.statescriptGraphIndex, 0, graphCount - 1);
  const statescript::Graph &currentGraph = database.graphs[static_cast<size_t>(current)];

  std::string display = "Graph [" + std::to_string(current) + "] id " +
                        std::to_string(currentGraph.index);
  if(currentGraph.isRoot)
    display += " 路 root";
  if(!currentGraph.modeScripts.empty())
    display += " 路 mode";

  ImGui::SetNextItemWidth(270.0f);
  if(ImGui::BeginCombo("##graph_selector", display.c_str(), ImGuiComboFlags_HeightLarge))
  {
    static char filter[64] = "";
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##graph_filter", filter, sizeof(filter));
    ImGui::BeginChild("##graph_list", ImVec2(0.0f, 320.0f), false,
                      ImGuiWindowFlags_HorizontalScrollbar);

    const std::string needle = filter;
    for(int i = 0; i < graphCount; ++i)
    {
      const statescript::Graph &graph = database.graphs[static_cast<size_t>(i)];
      if(!MatchGraphFilter(graph, i, needle))
        continue;

      std::string entry = "[" + std::to_string(i) + "] id " + std::to_string(graph.index);
      if(graph.isRoot)
        entry += " 路 root";
      if(!graph.modeScripts.empty())
      {
        entry += " 路 " + graph.modeScripts.front();
        if(graph.modeScripts.size() > 1)
          entry += " +" + std::to_string(graph.modeScripts.size() - 1);
      }

      if(ImGui::Selectable(entry.c_str(), i == current))
      {
        g_nv.statescriptGraphIndex = i;
        g_nv.graphMode = GraphMode::Statescript;
        g_nv.resetRequested = true;
        ImGui::CloseCurrentPopup();
      }
    }

    ImGui::EndChild();
    ImGui::EndCombo();
  }
}

Node *FindStatescriptNodeByInput()
{
  if(g_nv.nodeIdInput[0] == '\0')
    return nullptr;
  char *end = nullptr;
  const long long value = std::strtoll(g_nv.nodeIdInput, &end, 0);
  if(end == g_nv.nodeIdInput || *end != '\0')
    return nullptr;
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Statescript)
      continue;
    const long long candidate = g_nv.nodeIdMode == 0   ? node.SsItem
                                : g_nv.nodeIdMode == 1 ? node.SsUid
                                                       : node.SsRid;
    if(candidate == value)
      return &node;
  }
  return nullptr;
}

void DrawToolbar()
{
  const bool statescriptAvailable = g_nv.statescriptDatabase.loaded &&
                                    !g_nv.statescriptDatabase.graphs.empty();

  ImGui::TextDisabled("Statescript 路 game_graphs");
  if(statescriptAvailable)
  {
    ImGui::SameLine();
    DrawGraphSelector();
  }

  ImGui::SameLine();
  if(ImGui::Button("Zoom to Content"))
    ed::NavigateToContent();

  ImGui::SameLine();
  if(ImGui::Button("Show Flow"))
  {
    for(Link &link : g_nv.links)
      ed::Flow(link.ID);
  }

  ImGui::SameLine();
  ImGui::Checkbox("Ordinals", &g_nv.showOrdinals);

  ImGui::SameLine();
  if(ImGui::Button("Reset Layout"))
    g_nv.resetRequested = true;

  ImGui::SameLine();
  if(ImGui::Button("Reload data"))
  {
    const int previousArray = g_nv.statescriptGraphIndex;
    int previousIndex = -1;
    const statescript::Database &oldDatabase = g_nv.statescriptDatabase;
    if(oldDatabase.loaded && previousArray >= 0 &&
       previousArray < static_cast<int>(oldDatabase.graphs.size()))
      previousIndex = oldDatabase.graphs[static_cast<size_t>(previousArray)].index;

    statescript::Database database;
    if(LoadStatescriptDatabase(g_nv.statescriptDatabase.path, database))
    {
      g_nv.statescriptDatabase = std::move(database);

      int next = previousArray;
      if(previousIndex >= 0)
      {
        for(int i = 0; i < static_cast<int>(g_nv.statescriptDatabase.graphs.size()); ++i)
        {
          if(g_nv.statescriptDatabase.graphs[static_cast<size_t>(i)].index == previousIndex)
          {
            next = i;
            break;
          }
        }
      }
      if(next < 0 || next >= static_cast<int>(g_nv.statescriptDatabase.graphs.size()))
        next = 0;

      g_nv.statescriptGraphIndex = next;
      g_nv.graphMode = GraphMode::Statescript;
      g_nv.statescriptHighlightNode = 0;
      g_nv.resetRequested = true;
    }
    else
    {
      g_nv.statescriptDatabase.error = database.error;
    }
  }

  // Jump to / highlight a node by Item (pos), UID or RID.
  ImGui::TextDisabled("Node");
  ImGui::SameLine();
  static const char *const kIdModes[] = {"Item", "UID", "RID"};
  ImGui::SetNextItemWidth(86.0f);
  ImGui::Combo("##node_id_mode", &g_nv.nodeIdMode, kIdModes, IM_ARRAYSIZE(kIdModes));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(96.0f);
  ImGui::InputText("##node_id_input", g_nv.nodeIdInput, sizeof(g_nv.nodeIdInput),
                   ImGuiInputTextFlags_CharsDecimal);
  ImGui::SameLine();
  if(ImGui::Button("Go"))
  {
    if(Node *node = FindStatescriptNodeByInput())
    {
      ed::ClearSelection();
      ed::SelectNode(node->ID, false);
      ed::NavigateToSelection(true, 0.25f);
    }
  }
  ImGui::SameLine();
  if(ImGui::Button("Highlight"))
  {
    if(Node *node = FindStatescriptNodeByInput())
      g_nv.statescriptHighlightNode = node->ID;
  }
  if(g_nv.statescriptHighlightNode)
  {
    ImGui::SameLine();
    if(ImGui::Button("Clear Highlight"))
      g_nv.statescriptHighlightNode = 0;
  }

  ImGui::TextDisabled("%d rendered nodes, %d links, %.0f FPS",
                      static_cast<int>(g_nv.nodes.size()),
                      static_cast<int>(g_nv.links.size()), ImGui::GetIO().Framerate);

  if(g_nv.graphMode == GraphMode::Statescript && CurrentStatescriptGraph())
  {
    const statescript::Graph &graph = *CurrentStatescriptGraph();
    ImGui::TextDisabled(
        "graph [%d] id %d  路  %d nodes, %d links, %d sockets, %d containers%s",
        graph.arrayIndex, graph.index, static_cast<int>(graph.nodes.size()),
        static_cast<int>(graph.links.size()), graph.socketCount, graph.containerCount,
        graph.isRoot ? "  路  root" : "");

    const statescript::Database &database = g_nv.statescriptDatabase;
    ImGui::TextDisabled("%s  路  %d graphs (%d loaded), %d nodes, %d sockets loaded",
                        database.path.c_str(), database.graphCount,
                        database.loadedGraphCount, database.totalNodes,
                        database.totalSockets);
  }

  if(!g_nv.statescriptDatabase.error.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "game_graphs: %s",
                       g_nv.statescriptDatabase.error.c_str());

  if(g_nv.statescriptDatabase.loaded && !g_nv.statescriptDatabase.schemaLoaded &&
     !g_nv.statescriptDatabase.schemaError.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "stu schema: %s",
                       g_nv.statescriptDatabase.schemaError.c_str());
}

// The result of QueryNewLink is always a start pin and an end pin; the example
// highlights the pin the link is being dragged from. Kept as a helper so both
// the "node creation" and "link creation" paths use the same lookup.
Pin *ResolveDraggedPin()
{
  return FindPin(g_nv.draggedLinkPinId);
}

// =============================================================================
// Node rendering - blueprint/simple nodes (BlueprintNodeBuilder), tree nodes,
// Houdini nodes and comment groups. Layout code follows the example.
// =============================================================================

void DrawBlueprintAndSimpleNodes(Pin *newLinkPin, util::BlueprintNodeBuilder &builder)
{
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Blueprint && node.Type != NodeType::Simple)
      continue;

    const bool isSimple = node.Type == NodeType::Simple;

    bool hasOutputDelegates = false;
    for(Pin &output : node.Outputs)
      if(output.Type == PinType::Delegate)
        hasOutputDelegates = true;

    builder.Begin(node.ID);
    if(!isSimple)
    {
      builder.Header(node.Color);
      ImGui::Spring(0);
      ImGui::TextUnformatted(node.Name.c_str());
      ImGui::Spring(1);
      ImGui::Dummy(ImVec2(0, 28));
      if(hasOutputDelegates)
      {
        ImGui::BeginVertical("delegates", ImVec2(0, 28));
        ImGui::Spring(1, 0);
        for(Pin &output : node.Outputs)
        {
          if(output.Type != PinType::Delegate)
            continue;

          float alpha = ImGui::GetStyle().Alpha;
          if(newLinkPin && !CanCreateLink(newLinkPin, &output) && &output != newLinkPin)
            alpha = alpha * (48.0f / 255.0f);

          ed::BeginPin(output.ID, ed::PinKind::Output);
          ed::PinPivotAlignment(ImVec2(1.0f, 0.5f));
          ed::PinPivotSize(ImVec2(0, 0));
          ImGui::BeginHorizontal(output.ID.AsPointer());
          ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
          if(!output.Name.empty())
          {
            ImGui::TextUnformatted(output.Name.c_str());
            ImGui::Spring(0);
          }
          DrawPinIcon(output, g_nv.linkedPins.find(output.ID.AsPointer()) != g_nv.linkedPins.end(),
                  static_cast<int>(alpha * 255));
          ImGui::Spring(0, ImGui::GetStyle().ItemSpacing.x / 2);
          ImGui::EndHorizontal();
          ImGui::PopStyleVar();
          ed::EndPin();
        }
        ImGui::Spring(1, 0);
        ImGui::EndVertical();
        ImGui::Spring(0, ImGui::GetStyle().ItemSpacing.x / 2);
      }
      else
        ImGui::Spring(0);
      builder.EndHeader();
    }

    for(Pin &input : node.Inputs)
    {
      float alpha = ImGui::GetStyle().Alpha;
      if(newLinkPin && !CanCreateLink(newLinkPin, &input) && &input != newLinkPin)
        alpha = alpha * (48.0f / 255.0f);

      builder.Input(input.ID);
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      DrawPinIcon(input, g_nv.linkedPins.find(input.ID.AsPointer()) != g_nv.linkedPins.end(),
                  static_cast<int>(alpha * 255));
      ImGui::Spring(0);
      if(!input.Name.empty())
      {
        ImGui::TextUnformatted(input.Name.c_str());
        ImGui::Spring(0);
      }
      if(input.Type == PinType::Bool)
      {
        ImGui::Button("Hello");
        ImGui::Spring(0);
      }
      ImGui::PopStyleVar();
      builder.EndInput();
    }

    if(isSimple)
    {
      builder.Middle();

      ImGui::Spring(1, 0);
      ImGui::TextUnformatted(node.Name.c_str());
      ImGui::Spring(1, 0);
    }

    for(Pin &output : node.Outputs)
    {
      if(!isSimple && output.Type == PinType::Delegate)
        continue;

      float alpha = ImGui::GetStyle().Alpha;
      if(newLinkPin && !CanCreateLink(newLinkPin, &output) && &output != newLinkPin)
        alpha = alpha * (48.0f / 255.0f);

      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      builder.Output(output.ID);
      if(output.Type == PinType::String)
      {
        ImGui::PushItemWidth(100.0f);
        ImGui::InputText("##edit", output.Text, IM_ARRAYSIZE(output.Text));
        ImGui::PopItemWidth();
        ImGui::Spring(0);
      }
      if(!output.Name.empty())
      {
        ImGui::Spring(0);
        ImGui::TextUnformatted(output.Name.c_str());
      }
      ImGui::Spring(0);
      DrawPinIcon(output, g_nv.linkedPins.find(output.ID.AsPointer()) != g_nv.linkedPins.end(),
                  static_cast<int>(alpha * 255));
      ImGui::PopStyleVar();
      builder.EndOutput();
    }

    builder.End();
  }
}

void DrawTreeNodes(Pin *newLinkPin)
{
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Tree)
      continue;

    const float rounding = 5.0f;
    const float padding = 12.0f;

    const ImVec4 pinBackground = ed::GetStyle().Colors[ed::StyleColor_NodeBg];

    ed::PushStyleColor(ed::StyleColor_NodeBg, ImColor(128, 128, 128, 200));
    ed::PushStyleColor(ed::StyleColor_NodeBorder, ImColor(32, 32, 32, 200));
    ed::PushStyleColor(ed::StyleColor_PinRect, ImColor(60, 180, 255, 150));
    ed::PushStyleColor(ed::StyleColor_PinRectBorder, ImColor(60, 180, 255, 150));

    ed::PushStyleVar(ed::StyleVar_NodePadding, ImVec4(0, 0, 0, 0));
    ed::PushStyleVar(ed::StyleVar_NodeRounding, rounding);
    ed::PushStyleVar(ed::StyleVar_SourceDirection, ImVec2(0.0f, 1.0f));
    ed::PushStyleVar(ed::StyleVar_TargetDirection, ImVec2(0.0f, -1.0f));
    ed::PushStyleVar(ed::StyleVar_LinkStrength, 0.0f);
    ed::PushStyleVar(ed::StyleVar_PinBorderWidth, 1.0f);
    ed::PushStyleVar(ed::StyleVar_PinRadius, 5.0f);
    ed::BeginNode(node.ID);

    ImGui::BeginVertical(node.ID.AsPointer());
    ImGui::BeginHorizontal("inputs");
    ImGui::Spring(0, padding * 2);

    ImRect inputsRect;
    int inputAlpha = 200;
    if(!node.Inputs.empty())
    {
      Pin &pin = node.Inputs[0];
      ImGui::Dummy(ImVec2(0, padding));
      ImGui::Spring(1, 0);
      inputsRect = ImGui_GetItemRect();

      ed::PushStyleVar(ed::StyleVar_PinArrowSize, 10.0f);
      ed::PushStyleVar(ed::StyleVar_PinArrowWidth, 10.0f);
      ed::PushStyleVar(ed::StyleVar_PinCorners, ImDrawFlags_RoundBottom);
      ed::BeginPin(pin.ID, ed::PinKind::Input);
      ed::PinPivotRect(inputsRect.GetTL(), inputsRect.GetBR());
      ed::PinRect(inputsRect.GetTL(), inputsRect.GetBR());
      ed::EndPin();
      ed::PopStyleVar(3);

      if(newLinkPin && !CanCreateLink(newLinkPin, &pin) && &pin != newLinkPin)
        inputAlpha = static_cast<int>(255 * ImGui::GetStyle().Alpha * (48.0f / 255.0f));
    }
    else
      ImGui::Dummy(ImVec2(0, padding));

    ImGui::Spring(0, padding * 2);
    ImGui::EndHorizontal();

    ImGui::BeginHorizontal("content_frame");
    ImGui::Spring(1, padding);

    ImGui::BeginVertical("content", ImVec2(0.0f, 0.0f));
    ImGui::Dummy(ImVec2(160, 0));
    ImGui::Spring(1);
    ImGui::TextUnformatted(node.Name.c_str());
    ImGui::Spring(1);
    ImGui::EndVertical();
    ImRect contentRect = ImGui_GetItemRect();

    ImGui::Spring(1, padding);
    ImGui::EndHorizontal();

    ImGui::BeginHorizontal("outputs");
    ImGui::Spring(0, padding * 2);

    ImRect outputsRect;
    int outputAlpha = 200;
    if(!node.Outputs.empty())
    {
      Pin &pin = node.Outputs[0];
      ImGui::Dummy(ImVec2(0, padding));
      ImGui::Spring(1, 0);
      outputsRect = ImGui_GetItemRect();

      ed::PushStyleVar(ed::StyleVar_PinCorners, ImDrawFlags_RoundTop);
      ed::BeginPin(pin.ID, ed::PinKind::Output);
      ed::PinPivotRect(outputsRect.GetTL(), outputsRect.GetBR());
      ed::PinRect(outputsRect.GetTL(), outputsRect.GetBR());
      ed::EndPin();
      ed::PopStyleVar();

      if(newLinkPin && !CanCreateLink(newLinkPin, &pin) && &pin != newLinkPin)
        outputAlpha = static_cast<int>(255 * ImGui::GetStyle().Alpha * (48.0f / 255.0f));
    }
    else
      ImGui::Dummy(ImVec2(0, padding));

    ImGui::Spring(0, padding * 2);
    ImGui::EndHorizontal();

    ImGui::EndVertical();

    ed::EndNode();
    ed::PopStyleVar(7);
    ed::PopStyleColor(4);

    ImDrawList *drawList = ed::GetNodeBackgroundDrawList(node.ID);

    const auto topRoundCornersFlags = ImDrawFlags_RoundTop;
    const auto bottomRoundCornersFlags = ImDrawFlags_RoundBottom;

    drawList->AddRectFilled(inputsRect.GetTL() + ImVec2(0, 1), inputsRect.GetBR(),
                            IM_COL32(static_cast<int>(255 * pinBackground.x),
                                     static_cast<int>(255 * pinBackground.y),
                                     static_cast<int>(255 * pinBackground.z), inputAlpha),
                            4.0f, bottomRoundCornersFlags);
    drawList->AddRect(inputsRect.GetTL() + ImVec2(0, 1), inputsRect.GetBR(),
                      IM_COL32(static_cast<int>(255 * pinBackground.x),
                               static_cast<int>(255 * pinBackground.y),
                               static_cast<int>(255 * pinBackground.z), inputAlpha),
                      4.0f, 1.0f, bottomRoundCornersFlags);
    drawList->AddRectFilled(outputsRect.GetTL(), outputsRect.GetBR() - ImVec2(0, 1),
                            IM_COL32(static_cast<int>(255 * pinBackground.x),
                                     static_cast<int>(255 * pinBackground.y),
                                     static_cast<int>(255 * pinBackground.z), outputAlpha),
                            4.0f, topRoundCornersFlags);
    drawList->AddRect(outputsRect.GetTL(), outputsRect.GetBR() - ImVec2(0, 1),
                      IM_COL32(static_cast<int>(255 * pinBackground.x),
                               static_cast<int>(255 * pinBackground.y),
                               static_cast<int>(255 * pinBackground.z), outputAlpha),
                      4.0f, 1.0f, topRoundCornersFlags);
    drawList->AddRectFilled(contentRect.GetTL(), contentRect.GetBR(), IM_COL32(24, 64, 128, 200), 0.0f);
    drawList->AddRect(contentRect.GetTL(), contentRect.GetBR(), IM_COL32(48, 128, 255, 100), 0.0f);
  }
}

void DrawHoudiniNodes(Pin *newLinkPin)
{
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Houdini)
      continue;

    const float rounding = 10.0f;
    const float padding = 12.0f;

    ed::PushStyleColor(ed::StyleColor_NodeBg, ImColor(229, 229, 229, 200));
    ed::PushStyleColor(ed::StyleColor_NodeBorder, ImColor(125, 125, 125, 200));
    ed::PushStyleColor(ed::StyleColor_PinRect, ImColor(229, 229, 229, 60));
    ed::PushStyleColor(ed::StyleColor_PinRectBorder, ImColor(125, 125, 125, 60));

    const ImVec4 pinBackground = ed::GetStyle().Colors[ed::StyleColor_NodeBg];

    ed::PushStyleVar(ed::StyleVar_NodePadding, ImVec4(0, 0, 0, 0));
    ed::PushStyleVar(ed::StyleVar_NodeRounding, rounding);
    ed::PushStyleVar(ed::StyleVar_SourceDirection, ImVec2(0.0f, 1.0f));
    ed::PushStyleVar(ed::StyleVar_TargetDirection, ImVec2(0.0f, -1.0f));
    ed::PushStyleVar(ed::StyleVar_LinkStrength, 0.0f);
    ed::PushStyleVar(ed::StyleVar_PinBorderWidth, 1.0f);
    ed::PushStyleVar(ed::StyleVar_PinRadius, 6.0f);
    ed::BeginNode(node.ID);

    struct PinShape
    {
      ImRect Rect;
      int Alpha;
    };
    std::vector<PinShape> pinShapes;

    ImGui::BeginVertical(node.ID.AsPointer());
    if(!node.Inputs.empty())
    {
      ImGui::BeginHorizontal("inputs");
      ImGui::Spring(1, 0);

      ImRect inputsRect;
      for(Pin &pin : node.Inputs)
      {
        ImGui::Dummy(ImVec2(padding, padding));
        inputsRect = ImGui_GetItemRect();
        ImGui::Spring(1, 0);
        inputsRect.Min.y -= padding;
        inputsRect.Max.y -= padding;

        ed::PushStyleVar(ed::StyleVar_PinCorners, ImDrawFlags_RoundAll);
        ed::BeginPin(pin.ID, ed::PinKind::Input);
        ed::PinPivotRect(inputsRect.GetCenter(), inputsRect.GetCenter());
        ed::PinRect(inputsRect.GetTL(), inputsRect.GetBR());
        ed::EndPin();
        ed::PopStyleVar();

        int inputAlpha = 200;
        if(newLinkPin && !CanCreateLink(newLinkPin, &pin) && &pin != newLinkPin)
          inputAlpha = static_cast<int>(255 * ImGui::GetStyle().Alpha * (48.0f / 255.0f));

        pinShapes.push_back({inputsRect, inputAlpha});
      }

      ImGui::EndHorizontal();
    }

    ImGui::BeginHorizontal("content_frame");
    ImGui::Spring(1, padding);

    ImGui::BeginVertical("content", ImVec2(0.0f, 0.0f));
    ImGui::Dummy(ImVec2(160, 0));
    ImGui::Spring(1);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
    ImGui::TextUnformatted(node.Name.c_str());
    ImGui::PopStyleColor();
    ImGui::Spring(1);
    ImGui::EndVertical();

    ImGui::Spring(1, padding);
    ImGui::EndHorizontal();

    if(!node.Outputs.empty())
    {
      ImGui::BeginHorizontal("outputs");
      ImGui::Spring(1, 0);

      ImRect outputsRect;
      for(Pin &pin : node.Outputs)
      {
        ImGui::Dummy(ImVec2(padding, padding));
        outputsRect = ImGui_GetItemRect();
        ImGui::Spring(1, 0);
        outputsRect.Min.y += padding;
        outputsRect.Max.y += padding;

        ed::PushStyleVar(ed::StyleVar_PinCorners, ImDrawFlags_RoundAll);
        ed::BeginPin(pin.ID, ed::PinKind::Output);
        ed::PinPivotRect(outputsRect.GetCenter(), outputsRect.GetCenter());
        ed::PinRect(outputsRect.GetTL(), outputsRect.GetBR());
        ed::EndPin();
        ed::PopStyleVar();

        int outputAlpha = 200;
        if(newLinkPin && !CanCreateLink(newLinkPin, &pin) && &pin != newLinkPin)
          outputAlpha = static_cast<int>(255 * ImGui::GetStyle().Alpha * (48.0f / 255.0f));

        pinShapes.push_back({outputsRect, outputAlpha});
      }

      ImGui::EndHorizontal();
    }

    ImGui::EndVertical();

    ImDrawList *drawList = ImGui::GetWindowDrawList();
    for(PinShape &pinShape : pinShapes)
    {
      const auto pinColor = IM_COL32(static_cast<int>(255 * pinBackground.x),
                                     static_cast<int>(255 * pinBackground.y),
                                     static_cast<int>(255 * pinBackground.z), pinShape.Alpha);
      drawList->AddRectFilled(pinShape.Rect.GetTL(), pinShape.Rect.GetBR(), pinColor, 4.0f,
                              ImDrawFlags_RoundAll);
      drawList->AddRect(pinShape.Rect.GetTL(), pinShape.Rect.GetBR(), pinColor, 4.0f, 1.0f,
                        ImDrawFlags_RoundAll);
    }

    ed::EndNode();
    ed::PopStyleVar(7);
    ed::PopStyleColor(4);
  }
}

void DrawCommentNodes()
{
  for(Node &node : g_nv.nodes)
  {
    if(node.Type != NodeType::Comment)
      continue;

    const float commentAlpha = 0.75f;

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, commentAlpha);
    ed::PushStyleColor(ed::StyleColor_NodeBg, ImColor(255, 255, 255, 64));
    ed::PushStyleColor(ed::StyleColor_NodeBorder, ImColor(255, 255, 255, 64));
    ed::BeginNode(node.ID);
    ImGui::PushID(node.ID.AsPointer());
    ImGui::BeginVertical("content");
    ImGui::BeginHorizontal("horizontal");
    ImGui::Spring(1);
    ImGui::TextUnformatted(node.Name.c_str());
    ImGui::Spring(1);
    ImGui::EndHorizontal();
    ed::Group(node.Size);
    ImGui::EndVertical();
    ImGui::PopID();
    ed::EndNode();
    ed::PopStyleColor(2);
    ImGui::PopStyleVar();

    if(ed::BeginGroupHint(node.ID))
    {
      auto bgAlpha = static_cast<int>(ImGui::GetStyle().Alpha * 255);

      auto min = ed::GetGroupMin();

      ImGui::SetCursorScreenPos(min - ImVec2(-8, ImGui::GetTextLineHeightWithSpacing() + 4));
      ImGui::BeginGroup();
      ImGui::TextUnformatted(node.Name.c_str());
      ImGui::EndGroup();

      auto drawList = ed::GetHintBackgroundDrawList();

      auto hintBounds = ImGui_GetItemRect();
      auto hintFrameBounds = ImRect_Expanded(hintBounds, 8, 4);

      drawList->AddRectFilled(hintFrameBounds.GetTL(), hintFrameBounds.GetBR(),
                              IM_COL32(255, 255, 255, 64 * bgAlpha / 255), 4.0f);
      drawList->AddRect(hintFrameBounds.GetTL(), hintFrameBounds.GetBR(),
                        IM_COL32(255, 255, 255, 128 * bgAlpha / 255), 4.0f);
    }
    ed::EndGroupHint();
  }
}

// =============================================================================
// Popups: create / delete / context menus (ported from the example)
// =============================================================================

void DrawCreateNewNodePopup()
{
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
  if(ImGui::BeginPopup("Create New Node"))
  {
    const ImVec2 newNodePosition = g_nv.openPopupPosition;

    Node *node = nullptr;
    if(ImGui::MenuItem("Input Action"))
      node = SpawnInputActionNode();
    if(ImGui::MenuItem("Output Action"))
      node = SpawnOutputActionNode();
    if(ImGui::MenuItem("Branch"))
      node = SpawnBranchNode();
    if(ImGui::MenuItem("Do N"))
      node = SpawnDoNNode();
    if(ImGui::MenuItem("Set Timer"))
      node = SpawnSetTimerNode();
    if(ImGui::MenuItem("Less"))
      node = SpawnLessNode();
    if(ImGui::MenuItem("Weird"))
      node = SpawnWeirdNode();
    if(ImGui::MenuItem("Trace by Channel"))
      node = SpawnTraceByChannelNode();
    if(ImGui::MenuItem("Print String"))
      node = SpawnPrintStringNode();
    ImGui::Separator();
    if(ImGui::MenuItem("Comment"))
      node = SpawnComment();
    ImGui::Separator();
    if(ImGui::MenuItem("Sequence"))
      node = SpawnTreeSequenceNode();
    if(ImGui::MenuItem("Move To"))
      node = SpawnTreeTaskNode();
    if(ImGui::MenuItem("Random Wait"))
      node = SpawnTreeTask2Node();
    ImGui::Separator();
    if(ImGui::MenuItem("Message"))
      node = SpawnMessageNode();
    ImGui::Separator();
    if(ImGui::MenuItem("Transform"))
      node = SpawnHoudiniTransformNode();
    if(ImGui::MenuItem("Group"))
      node = SpawnHoudiniGroupNode();

    if(node)
    {
      BuildNodes();
      g_nv.createNewNode = false;

      ed::SetNodePosition(node->ID, newNodePosition);

      // The popup was opened by releasing a link on empty canvas: connect the
      // new node to that pin if the types allow it.
      if(ed::PinId pinId = g_nv.createNodeFromPinId; pinId)
      {
        if(Pin *startPin = FindPin(pinId))
        {
          std::vector<Pin> &pins =
              startPin->Kind == PinKind::Input ? node->Outputs : node->Inputs;

          for(Pin &pin : pins)
          {
            if(CanCreateLink(startPin, &pin))
            {
              Pin *endPin = &pin;
              if(startPin->Kind == PinKind::Input)
                std::swap(startPin, endPin);

              g_nv.links.emplace_back(Link(GetNextId(), startPin->ID, endPin->ID));
              g_nv.links.back().Color = GetIconColor(startPin->Type);
              break;
            }
          }
        }
      }

      g_nv.createNodeFromPinId = 0;
    }

    ImGui::EndPopup();
  }
  else
  {
    g_nv.createNewNode = false;
    g_nv.createNodeFromPinId = 0;
  }
  ImGui::PopStyleVar();
}

void DrawContextMenus()
{
  ed::Suspend();

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));

  if(ImGui::BeginPopup("Node Context Menu"))
  {
    Node *node = FindNode(g_nv.contextNodeId);

    ImGui::TextUnformatted("Node Context Menu");
    ImGui::Separator();
    if(node)
    {
      ImGui::Text("ID: %p", node->ID.AsPointer());
      ImGui::Text("Type: %s", GetNodeTypeName(node->Type));
      ImGui::Text("Inputs: %d", static_cast<int>(node->Inputs.size()));
      ImGui::Text("Outputs: %d", static_cast<int>(node->Outputs.size()));

      if(node->Type == NodeType::Statescript)
      {
        ImGui::Separator();
        ImGui::Text("Class: %s", node->SsClass.c_str());
        ImGui::Text("Item: #%d  uid: %d  rid: %d", node->SsItem, node->SsUid, node->SsRid);
        if(node->SsState >= 0)
          ImGui::Text("State index: %d", node->SsState);
        if(node->SsRemote >= 0)
          ImGui::Text("Remote index: %d", node->SsRemote);
        if(node->SsContainer >= 0)
          ImGui::Text("Container: #%d", node->SsContainer);
        if(node->SsClientOnly)
          ImGui::TextUnformatted("client_only");
        if(node->SsServerOnly)
          ImGui::TextUnformatted("server_only");
      }
    }
    else
      ImGui::Text("Unknown node: %p", g_nv.contextNodeId.AsPointer());
    ImGui::Separator();
    if(!g_nv.readOnly && ImGui::MenuItem("Delete"))
      ed::DeleteNode(g_nv.contextNodeId);
    ImGui::EndPopup();
  }

  if(ImGui::BeginPopup("Pin Context Menu"))
  {
    Pin *pin = FindPin(g_nv.contextPinId);

    ImGui::TextUnformatted("Pin Context Menu");
    ImGui::Separator();
    if(pin)
    {
      ImGui::Text("ID: %p", pin->ID.AsPointer());
      if(pin->Owner)
        ImGui::Text("Node: %p", pin->Owner->ID.AsPointer());
      else
        ImGui::Text("Node: %s", "<none>");
      if(!pin->FieldName.empty())
      {
        ImGui::Separator();
        ImGui::Text("Field: %s", pin->FieldName.c_str());
        if(!pin->ValueClass.empty())
          ImGui::Text("Class: %s", pin->ValueClass.c_str());
        if(!pin->ValueText.empty())
          ImGui::TextWrapped("Value: %s", pin->ValueText.c_str());
      }
    }
    else
      ImGui::Text("Unknown pin: %p", g_nv.contextPinId.AsPointer());

    ImGui::EndPopup();
  }

  if(ImGui::BeginPopup("Link Context Menu"))
  {
    Link *link = FindLink(g_nv.contextLinkId);

    ImGui::TextUnformatted("Link Context Menu");
    ImGui::Separator();
    if(link)
    {
      ImGui::Text("ID: %p", link->ID.AsPointer());
      ImGui::Text("From: %p", link->StartPinID.AsPointer());
      ImGui::Text("To: %p", link->EndPinID.AsPointer());
    }
    else
      ImGui::Text("Unknown link: %p", g_nv.contextLinkId.AsPointer());
    ImGui::Separator();
    if(!g_nv.readOnly && ImGui::MenuItem("Delete"))
      ed::DeleteLink(g_nv.contextLinkId);
    ImGui::EndPopup();
  }

  DrawCreateNewNodePopup();

  ImGui::PopStyleVar();

  ed::Resume();
}

void HandleLinkAndNodeCreation()
{
  if(!ed::BeginCreate(ImColor(255, 255, 255), 2.0f))
  {
    g_nv.draggedLinkPinId = 0;
    ed::EndCreate();
    return;
  }

  auto showLabel = [](const char *label, ImColor color)
  {
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetTextLineHeight());
    ImVec2 size = ImGui::CalcTextSize(label);

    ImVec2 padding = ImGui::GetStyle().FramePadding;
    ImVec2 spacing = ImGui::GetStyle().ItemSpacing;

    ImGui::SetCursorPos(ImGui::GetCursorPos() + ImVec2(spacing.x, -spacing.y));

    ImVec2 rectMin = ImGui::GetCursorScreenPos() - padding;
    ImVec2 rectMax = ImGui::GetCursorScreenPos() + size + padding;

    ImDrawList *drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(rectMin, rectMax, color, size.y * 0.15f);
    ImGui::TextUnformatted(label);
  };

  ed::PinId startPinId = 0, endPinId = 0;
  if(ed::QueryNewLink(&startPinId, &endPinId))
  {
    Pin *startPin = FindPin(startPinId);
    Pin *endPin = FindPin(endPinId);

    g_nv.draggedLinkPinId = startPin ? startPin->ID : (endPin ? endPin->ID : ed::PinId(0));

    if(startPin && startPin->Kind == PinKind::Input)
    {
      std::swap(startPin, endPin);
      std::swap(startPinId, endPinId);
    }

    if(startPin && endPin)
    {
      if(endPin == startPin)
      {
        ed::RejectNewItem(ImColor(255, 0, 0), 2.0f);
      }
      else if(endPin->Kind == startPin->Kind)
      {
        showLabel("x Incompatible Pin Kind", ImColor(45, 32, 32, 180));
        ed::RejectNewItem(ImColor(255, 0, 0), 2.0f);
      }
      else if(endPin->Type != startPin->Type)
      {
        showLabel("x Incompatible Pin Type", ImColor(45, 32, 32, 180));
        ed::RejectNewItem(ImColor(255, 128, 128), 1.0f);
      }
      else if(IsPinLinked(endPinId))
      {
        showLabel("x Input Already Linked", ImColor(45, 32, 32, 180));
        ed::RejectNewItem(ImColor(255, 0, 0), 2.0f);
      }
      else
      {
        showLabel("+ Create Link", ImColor(32, 45, 32, 180));
        if(ed::AcceptNewItem(ImColor(128, 255, 128), 4.0f))
        {
          g_nv.links.emplace_back(Link(GetNextId(), startPinId, endPinId));
          g_nv.links.back().Color = GetIconColor(startPin->Type);
          g_nv.draggedLinkPinId = 0;
        }
      }
    }
  }

  ed::PinId pinId = 0;
  if(ed::QueryNewNode(&pinId))
  {
    g_nv.draggedLinkPinId = pinId;
    if(FindPin(pinId))
      showLabel("+ Create Node", ImColor(32, 45, 32, 180));

    if(ed::AcceptNewItem())
    {
      g_nv.createNewNode = true;
      g_nv.createNodeFromPinId = pinId;
      g_nv.draggedLinkPinId = 0;
      ed::Suspend();
      ImGui::OpenPopup("Create New Node");
      ed::Resume();
    }
  }

  ed::EndCreate();
}

void HandleNodeAndLinkDeletion()
{
  if(!ed::BeginDelete())
  {
    ed::EndDelete();
    return;
  }

  // Collect first and edit our vectors afterwards, so pointers stay valid
  // while the editor is still iterating its own deletion lists.
  std::vector<ed::NodeId> deletedNodes;
  ed::NodeId nodeId = 0;
  while(ed::QueryDeletedNode(&nodeId))
  {
    if(ed::AcceptDeletedItem())
      deletedNodes.push_back(nodeId);
  }

  std::vector<ed::PinId> deletedPins;
  for(ed::NodeId id : deletedNodes)
  {
    if(Node *node = FindNode(id))
    {
      for(Pin &pin : node->Inputs)
        deletedPins.push_back(pin.ID);
      for(Pin &pin : node->Outputs)
        deletedPins.push_back(pin.ID);
    }
  }

  if(!deletedNodes.empty())
  {
    g_nv.nodes.erase(std::remove_if(g_nv.nodes.begin(), g_nv.nodes.end(),
                                      [&](const Node &node)
                                      {
                                        return std::find(deletedNodes.begin(), deletedNodes.end(),
                                                         node.ID) != deletedNodes.end();
                                      }),
                       g_nv.nodes.end());

    g_nv.links.erase(
        std::remove_if(g_nv.links.begin(), g_nv.links.end(),
                       [&](const Link &link)
                       {
                         return std::find(deletedPins.begin(), deletedPins.end(), link.StartPinID) !=
                                    deletedPins.end() ||
                                std::find(deletedPins.begin(), deletedPins.end(), link.EndPinID) !=
                                    deletedPins.end();
                       }),
        g_nv.links.end());

    BuildNodes();
  }

  ed::LinkId linkId = 0;
  while(ed::QueryDeletedLink(&linkId))
  {
    if(ed::AcceptDeletedItem())
    {
      auto it = std::find_if(g_nv.links.begin(), g_nv.links.end(),
                             [&](const Link &link) { return link.ID == linkId; });
      if(it != g_nv.links.end())
        g_nv.links.erase(it);
    }
  }

  ed::EndDelete();
}

void DrawEditorContent()
{
  // Pins incompatible with the link currently being dragged are dimmed, just
  // like in the example. The pin is resolved by id, so inserting/erasing
  // nodes cannot leave a dangling pointer behind.
  Pin *newLinkPin = ResolveDraggedPin();

  ed::Begin("Node editor");
  {
    ImVec2 cursorTopLeft = ImGui::GetCursorScreenPos();

    util::BlueprintNodeBuilder builder;

    DrawBlueprintAndSimpleNodes(newLinkPin, builder);
    DrawStatescriptNodes(newLinkPin, builder);
    DrawTreeNodes(newLinkPin);
    DrawHoudiniNodes(newLinkPin);
    DrawCommentNodes();

    for(Link &link : g_nv.links)
      ed::Link(link.ID, link.StartPinID, link.EndPinID, link.Color, 2.0f);

    if(!g_nv.createNewNode)
    {
      if(!g_nv.readOnly && g_nv.graphMode != GraphMode::Statescript)
        HandleLinkAndNodeCreation();
      if(!g_nv.readOnly)
        HandleNodeAndLinkDeletion();
    }

    ImGui::SetCursorScreenPos(cursorTopLeft);
  }

  ed::Suspend();

  ImVec2 openPopupPosition = ImGui::GetMousePos();
  g_nv.openPopupPosition = openPopupPosition;

  if(ed::ShowNodeContextMenu(&g_nv.contextNodeId))
    ImGui::OpenPopup("Node Context Menu");
  else if(ed::ShowPinContextMenu(&g_nv.contextPinId))
    ImGui::OpenPopup("Pin Context Menu");
  else if(ed::ShowLinkContextMenu(&g_nv.contextLinkId))
    ImGui::OpenPopup("Link Context Menu");
  else if(g_nv.graphMode != GraphMode::Statescript && ed::ShowBackgroundContextMenu())
  {
    ImGui::OpenPopup("Create New Node");
    g_nv.createNewNode = true;
    g_nv.createNodeFromPinId = 0;
  }

  ed::Resume();

  DrawContextMenus();
}

}    // namespace

// =============================================================================
// Public API
namespace node_viewer
{
void Init()
{
  if(g_nv.editor)
    DestroyEditor();

  g_nv.statescriptDatabase = statescript::Database();
  g_nv.statescriptGraphIndex = 11;
  g_nv.statescriptNodeIds.clear();
  g_nv.statescriptGroups.clear();
  g_nv.linkedPins.clear();
  g_nv.statescriptLayoutPending = false;
  g_nv.statescriptHighlightNode = 0;
  g_nv.graphMode = GraphMode::Statescript;

  statescript::Database database;
  if(LoadStatescriptDatabase(std::string(), database))
  {
    g_nv.statescriptDatabase = std::move(database);
    if(g_nv.statescriptGraphIndex < 0 ||
       g_nv.statescriptGraphIndex >=
           static_cast<int>(g_nv.statescriptDatabase.graphs.size()))
      g_nv.statescriptGraphIndex = 0;
  }
  else
  {
    g_nv.statescriptDatabase = std::move(database);
  }

  CreateEditor();
}

void Shutdown() { DestroyEditor(); }

void Draw()
{
  if(!g_nv.editor)
  {
    ImGui::TextUnformatted("Node viewer is not initialised.");
    return;
  }

  ed::SetCurrentEditor(g_nv.editor);

  DrawToolbar();

  if(g_nv.resetRequested)
  {
    g_nv.resetRequested = false;
    DestroyEditor();
    CreateEditor();
  }

  if(g_nv.framesUntilFit > 0 && --g_nv.framesUntilFit == 0 &&
     ed::GetNodeCount() > 0)
    ed::NavigateToContent();

  DrawEditorContent();

  ed::End();

  // Node sizes are only known after the nodes were submitted once; fit the
  // statescript graph then. The view is zoomed to the content on the next
  // frame, after the new positions have been applied.
  if(g_nv.statescriptLayoutPending)
    LayoutStatescriptGraph();

  auto editorMin = ImGui::GetItemRectMin();
  auto editorMax = ImGui::GetItemRectMax();

  if(g_nv.statescriptHighlightNode)
  {
    if(Node *highlight = FindNode(g_nv.statescriptHighlightNode))
    {
      ImDrawList *drawList = ImGui::GetWindowDrawList();
      drawList->PushClipRect(editorMin, editorMax);
      ImVec2 p0 = ed::GetNodePosition(highlight->ID);
      ImVec2 p1 = p0 + ed::GetNodeSize(highlight->ID);
      p0 = ed::CanvasToScreen(p0);
      p1 = ed::CanvasToScreen(p1);
      // GetCurrentZoom() returns the canvas inverse scale (1 / zoom).
      const float inverseZoom = std::max(0.0001f, ed::GetCurrentZoom());
      const float zoom = 1.0f / inverseZoom;
      const float expand = 5.0f * zoom;
      const float thickness = std::clamp(2.5f * zoom, 1.0f, 8.0f);
      drawList->AddRect(p0 - ImVec2(expand, expand), p1 + ImVec2(expand, expand),
                        IM_COL32(255, 210, 40, 255), 6.0f * zoom, 0, thickness);
      drawList->PopClipRect();
    }
    else
    {
      g_nv.statescriptHighlightNode = 0;
    }
  }

  if(g_nv.showOrdinals)
  {
    int nodeCount = ed::GetNodeCount();
    std::vector<ed::NodeId> orderedNodeIds;
    orderedNodeIds.resize(static_cast<size_t>(nodeCount));
    ed::GetOrderedNodeIds(orderedNodeIds.data(), nodeCount);

    ImDrawList *drawList = ImGui::GetWindowDrawList();
    drawList->PushClipRect(editorMin, editorMax);

    int ordinal = 0;
    for(ed::NodeId nodeId : orderedNodeIds)
    {
      ImVec2 p0 = ed::GetNodePosition(nodeId);
      ImVec2 p1 = p0 + ed::GetNodeSize(nodeId);
      p0 = ed::CanvasToScreen(p0);
      p1 = ed::CanvasToScreen(p1);

      ImGuiTextBuffer buffer;
      buffer.appendf("#%d", ordinal++);

      ImVec2 textSize = ImGui::CalcTextSize(buffer.c_str());
      ImVec2 padding = ImVec2(2.0f, 2.0f);
      ImVec2 widgetSize = textSize + padding * 2;

      ImVec2 widgetPosition = ImVec2(p1.x, p0.y) + ImVec2(0.0f, -widgetSize.y);
      drawList->AddRectFilled(widgetPosition, widgetPosition + widgetSize,
                              IM_COL32(100, 80, 80, 190), 3.0f, ImDrawFlags_RoundAll);
      drawList->AddRect(widgetPosition, widgetPosition + widgetSize,
                        IM_COL32(200, 160, 160, 190), 3.0f, 1.0f, ImDrawFlags_RoundAll);
      drawList->AddText(widgetPosition + padding, IM_COL32(255, 255, 255, 255), buffer.c_str());
    }
    drawList->PopClipRect();
  }
}
}    // namespace node_viewer
