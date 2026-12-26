#include "UI/node_viewer.hpp"
#include "UI/graph_view_model.hpp"
#include "UI/statescript_layout.hpp"
#include "injector/ini_file.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace node_viewer
{
namespace ed = ax::NodeEditor;
using statescript_view::Link;
using statescript_view::Node;
using statescript_view::NodeType;
using statescript_view::Pin;

namespace
{
struct EditorScope
{
  ed::EditorContext *previous = ed::GetCurrentEditor();
  ~EditorScope() { ed::SetCurrentEditor(previous); }
};

const char *GetNodeTypeName(NodeType type)
{
  return type == NodeType::Comment ? "Comment" : "Statescript";
}

std::filesystem::path ModuleDirectory()
{
  HMODULE module = nullptr;
  if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module))
    return {};
  std::wstring buffer(MAX_PATH, L'\0');
  for(;;)
  {
    const DWORD length = GetModuleFileNameW(module, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if(length == 0)
      return {};
    if(length < buffer.size())
    {
      buffer.resize(length);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  return std::filesystem::path(buffer).parent_path();
}

std::string EnvironmentGraphPath()
{
  const DWORD needed = GetEnvironmentVariableW(L"OV_GAME_GRAPHS", nullptr, 0);
  if(needed == 0)
    return {};
  std::wstring value(needed, L'\0');
  const DWORD got = GetEnvironmentVariableW(L"OV_GAME_GRAPHS", value.data(), needed);
  if(got == 0 || got >= needed)
    return {};
  value.resize(got);
  return std::filesystem::path(value).string();
}

std::string ReadGraphPathFromIni(const std::filesystem::path &iniPath)
{
  std::error_code ec;
  if(!std::filesystem::is_regular_file(iniPath, ec))
    return {};
  try
  {
    const std::vector<ini_file::Entry> entries = ini_file::Load(iniPath);
    const auto value = ini_file::FindValue(entries, "viewer", "graph_path");
    if(!value || value->empty())
      return {};
    std::filesystem::path graphPath(*value);
    if(graphPath.is_relative())
      graphPath = iniPath.parent_path() / graphPath;
    return graphPath.lexically_normal().string();
  }
  catch(const std::exception &)
  {
    return {};
  }
}

std::string DefaultStatescriptGraphPath()
{
  if(std::string envPath = EnvironmentGraphPath(); !envPath.empty())
    return envPath;

  std::vector<std::filesystem::path> candidates;
  if(const std::filesystem::path moduleDir = ModuleDirectory(); !moduleDir.empty())
    candidates.push_back(moduleDir / L"injector.ini");
  std::error_code ec;
  if(const std::filesystem::path cwd = std::filesystem::current_path(ec); !ec)
    candidates.push_back(cwd / L"injector.ini");

  for(const std::filesystem::path &candidate : candidates)
  {
    if(std::string path = ReadGraphPathFromIni(candidate); !path.empty())
      return path;
  }
  return {};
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

} // namespace

struct Viewer::Impl
{
  statescript::GraphViewModel graphModel;
  char filter[64] = {};
  int nodeIdMode = 0;
  char nodeIdInput[32] = {};
  bool showOrdinals = false;
  bool resetRequested = false;

  std::unique_ptr<ed::EditorContext, decltype(&ed::DestroyEditor)> editor{nullptr, ed::DestroyEditor};
  statescript_view::ViewState view;
  std::unordered_set<void *> linkedPins;
  int framesUntilFit = 0;
  bool layoutPending = false;
  ed::NodeId highlightId = 0;
  ed::NodeId contextNodeId = 0;
  ed::LinkId contextLinkId = 0;
  ed::PinId contextPinId = 0;

  Node *FindNode(ed::NodeId id);
  Link *FindLink(ed::LinkId id);
  Pin *FindPin(ed::PinId id);
  Node *FindStatescriptNodeByInput();
  void RebuildEditor();
  void DrawGraphSelector();
  void DrawToolbar();
  void DrawContextMenus();
  void DrawEditorContent();
  void Draw();
};

Node *Viewer::Impl::FindNode(ed::NodeId id)
{
  for(Node &node : view.nodes)
    if(node.ID == id)
      return &node;
  return nullptr;
}

Link *Viewer::Impl::FindLink(ed::LinkId id)
{
  for(Link &link : view.links)
    if(link.ID == id)
      return &link;
  return nullptr;
}

Pin *Viewer::Impl::FindPin(ed::PinId id)
{
  if(!id)
    return nullptr;

  for(Node &node : view.nodes)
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

void Viewer::Impl::RebuildEditor()
{
  ed::Config config;
  config.SettingsFile = nullptr;
  editor.reset(ed::CreateEditor(&config));
  ed::SetCurrentEditor(editor.get());

  resetRequested = false;
  highlightId = 0;
  contextNodeId = 0;
  contextPinId = 0;
  contextLinkId = 0;
  view = {};
  linkedPins.clear();
  const auto *graph = graphModel.current_graph();
  layoutPending = graph != nullptr;
  // Measure nodes, apply group sizes, then fit the final bounds.
  framesUntilFit = layoutPending ? 3 : 0;
  if(!graph)
    return;

  int nextId = 1;
  statescript_view::BuildGraph(view, *graph, nextId);
  for(const Link &link : view.links)
  {
    linkedPins.insert(link.StartPinID.AsPointer());
    linkedPins.insert(link.EndPinID.AsPointer());
  }
}

void Viewer::Impl::DrawGraphSelector()
{
  const statescript::Database &database = graphModel.database();
  if(!database.loaded || database.graphs.empty())
    return;

  const int graphCount = static_cast<int>(database.graphs.size());
  const int current = std::clamp(graphModel.selected_array_index(), 0, graphCount - 1);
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
        graphModel.SelectArrayIndex(i);
        resetRequested = true;
        ImGui::CloseCurrentPopup();
      }
    }

    ImGui::EndChild();
    ImGui::EndCombo();
  }
}

Node *Viewer::Impl::FindStatescriptNodeByInput()
{
  if(nodeIdInput[0] == '\0')
    return nullptr;
  char *end = nullptr;
  const long long value = std::strtoll(nodeIdInput, &end, 0);
  if(end == nodeIdInput || *end != '\0')
    return nullptr;
  for(Node &node : view.nodes)
  {
    if(node.Type != NodeType::Statescript)
      continue;
    const long long candidate = nodeIdMode == 0   ? node.SsItem
                                : nodeIdMode == 1 ? node.SsUid
                                                       : node.SsRid;
    if(candidate == value)
      return &node;
  }
  return nullptr;
}

void Viewer::Impl::DrawToolbar()
{
  const bool statescriptAvailable = graphModel.database().loaded &&
                                    !graphModel.database().graphs.empty();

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
    for(Link &link : view.links)
      ed::Flow(link.ID);
  }

  ImGui::SameLine();
  ImGui::Checkbox("Ordinals", &showOrdinals);

  ImGui::SameLine();
  if(ImGui::Button("Reset Layout"))
    resetRequested = true;

  ImGui::SameLine();
  if(ImGui::Button("Reload data"))
  {
    graphModel.Reload();
    highlightId = 0;
    resetRequested = true;
  }

  // Jump to / highlight a node by Item (pos), UID or RID.
  ImGui::TextDisabled("Node");
  ImGui::SameLine();
  static const char *const kIdModes[] = {"Item", "UID", "RID"};
  ImGui::SetNextItemWidth(86.0f);
  ImGui::Combo("##node_id_mode", &nodeIdMode, kIdModes, IM_ARRAYSIZE(kIdModes));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(96.0f);
  ImGui::InputText("##node_id_input", nodeIdInput, sizeof(nodeIdInput),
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
      highlightId = node->ID;
  }
  if(highlightId)
  {
    ImGui::SameLine();
    if(ImGui::Button("Clear Highlight"))
      highlightId = 0;
  }

  ImGui::TextDisabled("%d rendered nodes, %d links, %.0f FPS",
                      static_cast<int>(view.nodes.size()),
                      static_cast<int>(view.links.size()), ImGui::GetIO().Framerate);

  if(const auto *current = graphModel.current_graph())
  {
    const auto &graph = *current;
    ImGui::TextDisabled(
        "graph [%d] id %d  璺? %d nodes, %d links, %d sockets, %d containers%s",
        graph.arrayIndex, graph.index, static_cast<int>(graph.nodes.size()),
        static_cast<int>(graph.links.size()), graph.socketCount, graph.containerCount,
        graph.isRoot ? "  璺? root" : "");

    const statescript::Database &database = graphModel.database();
    ImGui::TextDisabled("%s  璺? %d graphs (%d loaded), %d nodes, %d sockets loaded",
                        database.path.c_str(), database.graphCount,
                        database.loadedGraphCount, database.totalNodes,
                        database.totalSockets);
  }

  if(!graphModel.database().error.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "game_graphs: %s",
                       graphModel.database().error.c_str());

  if(graphModel.database().loaded && !graphModel.database().schemaLoaded &&
     !graphModel.database().schemaError.empty())
    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "stu schema: %s",
                       graphModel.database().schemaError.c_str());
}

void Viewer::Impl::DrawContextMenus()
{
  ed::Suspend();

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));

  if(ImGui::BeginPopup("Node Context Menu"))
  {
    Node *node = FindNode(contextNodeId);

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
      ImGui::Text("Unknown node: %p", contextNodeId.AsPointer());
    ImGui::EndPopup();
  }

  if(ImGui::BeginPopup("Pin Context Menu"))
  {
    Pin *pin = FindPin(contextPinId);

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
      ImGui::Text("Unknown pin: %p", contextPinId.AsPointer());

    ImGui::EndPopup();
  }

  if(ImGui::BeginPopup("Link Context Menu"))
  {
    Link *link = FindLink(contextLinkId);

    ImGui::TextUnformatted("Link Context Menu");
    ImGui::Separator();
    if(link)
    {
      ImGui::Text("ID: %p", link->ID.AsPointer());
      ImGui::Text("From: %p", link->StartPinID.AsPointer());
      ImGui::Text("To: %p", link->EndPinID.AsPointer());
    }
    else
      ImGui::Text("Unknown link: %p", contextLinkId.AsPointer());
    ImGui::EndPopup();
  }

  ImGui::PopStyleVar();

  ed::Resume();
}

void Viewer::Impl::DrawEditorContent()
{
  ed::Begin("Node editor");
  {
    ImVec2 cursorTopLeft = ImGui::GetCursorScreenPos();

    statescript_view::DrawNodes(view, linkedPins);
    statescript_view::DrawGroups(view);

    for(Link &link : view.links)
      ed::Link(link.ID, link.StartPinID, link.EndPinID, link.Color, 2.0f);

    ImGui::SetCursorScreenPos(cursorTopLeft);
  }

  ed::Suspend();

  if(ed::ShowNodeContextMenu(&contextNodeId))
    ImGui::OpenPopup("Node Context Menu");
  else if(ed::ShowPinContextMenu(&contextPinId))
    ImGui::OpenPopup("Pin Context Menu");
  else if(ed::ShowLinkContextMenu(&contextLinkId))
    ImGui::OpenPopup("Link Context Menu");

  ed::Resume();

  DrawContextMenus();
}

void Viewer::Impl::Draw()
{
  EditorScope scope;
  ed::SetCurrentEditor(editor.get());
  DrawToolbar();
  if(resetRequested)
    RebuildEditor();

  if(framesUntilFit > 0 && --framesUntilFit == 0 &&
     ed::GetNodeCount() > 0)
    ed::NavigateToContent();

  DrawEditorContent();

  ed::End();

  // Node sizes are only known after the nodes were submitted once; fit the
  // statescript graph then. The view is zoomed to the content on the next
  // frame, after the new positions have been applied.
  if(layoutPending)
  {
    if(const auto *graph = graphModel.current_graph())
      statescript_layout::LayoutGraph(view, *graph);
    layoutPending = false;
  }

  auto editorMin = ImGui::GetItemRectMin();
  auto editorMax = ImGui::GetItemRectMax();

  if(highlightId)
  {
    if(Node *highlight = FindNode(highlightId))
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
      highlightId = 0;
    }
  }

  if(showOrdinals)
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

Viewer::Viewer() = default;
Viewer::~Viewer() = default;

void Viewer::Init()
{
  EditorScope scope;
  impl_ = std::make_unique<Impl>();
  impl_->graphModel.Load(DefaultStatescriptGraphPath());
  impl_->RebuildEditor();
}

void Viewer::Shutdown() { impl_.reset(); }

void Viewer::Draw()
{
  if(!impl_)
  {
    ImGui::TextUnformatted("Node viewer is not initialised.");
    return;
  }
  ImGui::PushID(this);
  impl_->Draw();
  ImGui::PopID();
}
} // namespace node_viewer
