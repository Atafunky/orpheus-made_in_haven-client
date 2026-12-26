#pragma once

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif

#include <imgui.h>
#include <imgui_node_editor.h>

#include <string>
#include <unordered_set>
#include <vector>

namespace statescript { struct Graph; }

namespace statescript_view
{
namespace ed = ax::NodeEditor;

enum class PinType { Flow, Bool, Int, Float, String, Object, Function, Delegate };
enum class PinKind { Output, Input };
enum class NodeType { Comment, Statescript };

struct Node;
struct Pin
{
  ed::PinId ID;
  Node *Owner = nullptr;
  std::string Name;
  PinType Type = PinType::Flow;
  PinKind Kind = PinKind::Input;
  std::string FieldName;
  std::string ValueClass;
  std::string ValueText;
  bool IsFlow = false;
  bool IsConfig = false;

  Pin(int id, const char *name, PinType type)
      : ID(id), Name(name), Type(type), Kind(PinKind::Input) {}
};

struct Node
{
  ed::NodeId ID;
  std::string Name;
  std::vector<Pin> Inputs;
  std::vector<Pin> Outputs;
  ImColor Color;
  NodeType Type = NodeType::Statescript;
  ImVec2 Size;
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
      : ID(id), Name(name), Color(color), Size(0, 0) {}
};

struct Link
{
  ed::LinkId ID;
  ed::PinId StartPinID;
  ed::PinId EndPinID;
  ImColor Color;
  Link(ed::LinkId id, ed::PinId start, ed::PinId end)
      : ID(id), StartPinID(start), EndPinID(end), Color(255, 255, 255) {}
};

struct ContainerGroup
{
  ed::NodeId ID = 0;
  std::vector<int> Members;
};

struct ViewState
{
  std::vector<Node> nodes;
  std::vector<Link> links;
  std::vector<ContainerGroup> groups;
};

using CanLink = bool (*)(Pin *, Pin *);
void BuildGraph(ViewState &view, const statescript::Graph &graph, int &nextId);
using CanLink = bool (*)(Pin *, Pin *);
void DrawNodes(ViewState &view, const Pin *draggedPin, const std::unordered_set<void *> &linkedPins,
               CanLink canLink);
void DrawGroups(ViewState &view);
void DrawGroups(ViewState &view);
} // namespace statescript_view
