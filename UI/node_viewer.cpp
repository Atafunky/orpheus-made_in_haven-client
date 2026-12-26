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

#include "UI/statescript_layout.hpp"
#include "UI/graph_view_model.hpp"
#include "UI/debug_session.hpp"
#include "UI/utilities/builders.h"
#include "UI/utilities/widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ed = ax::NodeEditor;
namespace util = ax::NodeEditor::Utilities;
using statescript_view::Link;
using statescript_view::Node;
using statescript_view::NodeType;
using statescript_view::Pin;
using statescript_view::PinKind;
using statescript_view::PinType;
using statescript_view::ViewState;
using ax::Widgets::IconType;

namespace
{
// =============================================================================
// Data model (same shape as examples/blueprints-example)
// =============================================================================

struct DemoState
{
  ed::EditorContext *editor = nullptr;
  int nextId = 1;
  ViewState view;
  bool showOrdinals = false;
  bool resetRequested = false;
  int framesUntilFit = 2;    // node sizes are only known after the first draw
  const int pinIconSize = 24;

  // Graph selection. The whole game_graphs database is loaded from disk at
  // startup; if it cannot be loaded, the original blueprint demo remains
  // available.
  statescript::GraphViewModel graphModel;
  statescript::DebugSession debugSession;
  bool statescriptLayoutPending = false;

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
  return g_nv.graphModel.current_graph();
}

// =============================================================================
// Small helpers
// =============================================================================

const char *GetNodeTypeName(NodeType type)
{
  return type == NodeType::Comment ? "Comment" : "Statescript";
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
  for(Node &node : g_nv.view.nodes)
    if(node.ID == id)
      return &node;
  return nullptr;
}

Link *FindLink(ed::LinkId id)
{
  for(Link &link : g_nv.view.links)
    if(link.ID == id)
      return &link;
  return nullptr;
}

Pin *FindPin(ed::PinId id)
{
  if(!id)
    return nullptr;

  for(Node &node : g_nv.view.nodes)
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

  for(const Link &link : g_nv.view.links)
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



// Erasing nodes moves every later element, so their pins must be re-pointed
// at the element that now owns them.


// =============================================================================
// Node factories
// =============================================================================























// =============================================================================
// Default graph (same nodes, positions and links as the example)
// =============================================================================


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



void BuildCurrentGraph()
{
  if(const statescript::Graph *graph = CurrentStatescriptGraph())
  {
    statescript_view::BuildGraph(g_nv.view, *graph, g_nv.nextId);
    g_nv.linkedPins.clear();
    for(const Link &link : g_nv.view.links)
    {
      g_nv.linkedPins.insert(link.StartPinID.AsPointer());
      g_nv.linkedPins.insert(link.EndPinID.AsPointer());
    }
    g_nv.statescriptLayoutPending = true;
    g_nv.framesUntilFit = 2;
  }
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

  g_nv.view.nodes.clear();
  g_nv.view.links.clear();
  g_nv.nextId = 1;

  g_nv.view.groups.clear();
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
  g_nv.framesUntilFit = 3;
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
  const statescript::Database &database = g_nv.graphModel.database();
  if(!database.loaded || database.graphs.empty())
    return;

  const int graphCount = static_cast<int>(database.graphs.size());
  const int current = std::clamp(g_nv.graphModel.selected_array_index(), 0, graphCount - 1);
  const statescript::Graph &currentGraph = database.graphs[static_cast<size_t>(current)];

  std::string display = "Graph [" + std::to_string(current) + "] id " +
                        std::to_string(currentGraph.index);
  if(currentGraph.isRoot)
    display += " 璺?root";
  if(!currentGraph.modeScripts.empty())
    display += " 璺?mode";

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
        entry += " 璺?root";
      if(!graph.modeScripts.empty())
      {
        entry += " 璺?" + graph.modeScripts.front();
        if(graph.modeScripts.size() > 1)
          entry += " +" + std::to_string(graph.modeScripts.size() - 1);
      }

      if(ImGui::Selectable(entry.c_str(), i == current))
      {
        g_nv.graphModel.SelectArrayIndex(i);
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
  for(Node &node : g_nv.view.nodes)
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
  const bool statescriptAvailable = g_nv.graphModel.database().loaded &&
                                    !g_nv.graphModel.database().graphs.empty();

  ImGui::TextDisabled("Statescript 璺?game_graphs");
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
    for(Link &link : g_nv.view.links)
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
    g_nv.graphModel.Reload();
    g_nv.statescriptHighlightNode = 0;
    g_nv.resetRequested = true;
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
                      static_cast<int>(g_nv.view.nodes.size()),
                      static_cast<int>(g_nv.view.links.size()), ImGui::GetIO().Framerate);

  if(CurrentStatescriptGraph())
  {
    const statescript::Graph &graph = *CurrentStatescriptGraph();
    ImGui::TextDisabled(
        "graph [%d] id %d  璺? %d nodes, %d links, %d sockets, %d containers%s",
        graph.arrayIndex, graph.index, static_cast<int>(graph.nodes.size()),
        static_cast<int>(graph.links.size()), graph.socketCount, graph.containerCount,
        graph.isRoot ? "  璺? root" : "");

    const statescript::Database &database = g_nv.graphModel.database();
    ImGui::TextDisabled("%s  璺? %d graphs (%d loaded), %d nodes, %d sockets loaded",
                        database.path.c_str(), database.graphCount,
                        database.loadedGraphCount, database.totalNodes,
                        database.totalSockets);
  }

  if(!g_nv.graphModel.database().error.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "game_graphs: %s",
                       g_nv.graphModel.database().error.c_str());

  if(g_nv.graphModel.database().loaded && !g_nv.graphModel.database().schemaLoaded &&
     !g_nv.graphModel.database().schemaError.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "stu schema: %s",
                       g_nv.graphModel.database().schemaError.c_str());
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






// =============================================================================
// Popups: create / delete / context menus (ported from the example)
// =============================================================================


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

  ImGui::PopStyleVar();

  ed::Resume();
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

    statescript_view::DrawNodes(g_nv.view, newLinkPin, g_nv.linkedPins, CanCreateLink);
    statescript_view::DrawGroups(g_nv.view);

    for(Link &link : g_nv.view.links)
      ed::Link(link.ID, link.StartPinID, link.EndPinID, link.Color, 2.0f);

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

  g_nv.graphModel.SetDatabase(statescript::Database());
  g_nv.view.groups.clear();
  g_nv.linkedPins.clear();
  g_nv.statescriptLayoutPending = false;
  g_nv.statescriptHighlightNode = 0;
  g_nv.graphModel.Load(std::string());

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
  {
    if(const auto *graph = CurrentStatescriptGraph())
      statescript_layout::LayoutGraph(g_nv.view, *graph);
    g_nv.statescriptLayoutPending = false;
  }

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
