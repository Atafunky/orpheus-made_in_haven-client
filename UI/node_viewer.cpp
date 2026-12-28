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
#include <filesystem>

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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

std::filesystem::path ViewerModuleDirectory()
{
  HMODULE module = nullptr;
  if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&ViewerModuleDirectory), &module))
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
      return std::filesystem::path(buffer).parent_path();
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::string GraphPathFromIni(const std::filesystem::path &iniPath)
{
  std::error_code ec;
  if(!std::filesystem::is_regular_file(iniPath, ec))
    return {};
  try
  {
    const auto entries = ini_file::Load(iniPath);
    const auto configured = ini_file::FindValue(entries, "viewer", "graph_path");
    if(!configured || configured->empty())
      return {};
    std::filesystem::path graphPath(*configured);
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
  if(const char *overridePath = std::getenv("OV_GAME_GRAPHS"); overridePath && *overridePath)
    return overridePath;
  const std::filesystem::path moduleDir = ViewerModuleDirectory();
  return moduleDir.empty() ? std::string() : GraphPathFromIni(moduleDir / L"injector.ini");
}

} // namespace

struct Viewer::Impl
{
  statescript::GraphViewModel graphModel;
  char nodeIdInput[32] = {};
  bool resetRequested = false;
  bool wrapExpressions = false;
  std::unordered_map<std::uint32_t, float> nodeHeat;
  std::uint64_t lastExecutionSequence = 0;

  std::unique_ptr<ed::EditorContext, decltype(&ed::DestroyEditor)> editor{nullptr, ed::DestroyEditor};
  statescript_view::ViewState view;
  std::unordered_set<void *> linkedPins;
  int framesUntilFit = 0;
  bool layoutPending = false;
  std::unordered_set<int> observedItems;
  bool graphSelectionPending = false;
  std::uint32_t pendingGraphId = 0;
  std::vector<int> pendingObservedItems;
  ed::NodeId contextNodeId = 0;
  ed::LinkId contextLinkId = 0;
  ed::PinId contextPinId = 0;

  Node *FindNode(ed::NodeId id);
  Link *FindLink(ed::LinkId id);
  Pin *FindPin(ed::PinId id);
  Node *FindStatescriptNodeByInput();
  void RebuildEditor();
  void DrawToolbar();
  void DrawVariableList(const char *label, const std::vector<debug_client::ScriptVariable> &variables,
                        bool truncated, const std::string &scopeKey,
                        const std::unordered_set<std::string> *changedVariables);
  void DrawVariableSidebar(const debug_client::PlayerScript *script,
                           const std::unordered_set<std::string> *changedVariables,
                           bool observationMode);
  void QueueGraphSelection(std::uint32_t graphId, const debug_client::PlayerScript &script);
  void DrawContextMenus();
  void DrawEditorContent(const debug_client::PlayerScript *script,
                         const std::unordered_set<std::string> *changedVariables);
  void Draw(const debug_client::PlayerScript *script,
            const std::unordered_set<std::string> *changedVariables,
            bool observationMode);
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
  for(Node &node : view.nodes)
    if(observedItems.contains(node.SsItem)) node.Color = ImColor(255, 190, 45);
  for(const Link &link : view.links)
  {
    linkedPins.insert(link.StartPinID.AsPointer());
    linkedPins.insert(link.EndPinID.AsPointer());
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
    const long long candidate = node.SsItem;
    if(candidate == value)
      return &node;
  }
  return nullptr;
}

void Viewer::Impl::DrawToolbar()
{
  if(const auto *graph = graphModel.current_graph())
    ImGui::TextDisabled("Graph 0x%04X  |  %d nodes  |  %d links  |  %d sockets  |  %d containers%s",
                        static_cast<unsigned>(graph->index), static_cast<int>(graph->nodes.size()),
                        static_cast<int>(graph->links.size()), graph->socketCount,
                        graph->containerCount, graph->isRoot ? "  |  root" : "");
  else
    ImGui::TextDisabled("No graph selected");

  ImGui::SameLine();
  ImGui::SetNextItemWidth(100.0f);
  ImGui::InputText("##goto_item", nodeIdInput, sizeof(nodeIdInput), ImGuiInputTextFlags_CharsDecimal);
  ImGui::SameLine();
  if(ImGui::Button("Go to Item"))
  {
    if(Node *node = FindStatescriptNodeByInput())
    {
      ed::ClearSelection();
      ed::SelectNode(node->ID, false);
      ed::NavigateToSelection(true, 0.25f);
    }
  }
  ImGui::SameLine();
  if(ImGui::SmallButton(wrapExpressions ? "Wrap Expr: On" : "Wrap Expr: Off"))
    wrapExpressions = !wrapExpressions;
  if(ImGui::IsItemHovered())
    ImGui::SetTooltip("Wrap long expression text in graph nodes");
}

void Viewer::Impl::DrawVariableList(const char *label,
                                    const std::vector<debug_client::ScriptVariable> &variables,
                                    bool truncated, const std::string &scopeKey,
                                    const std::unordered_set<std::string> *changedVariables)
{
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.74f, 0.82f, 0.92f, 1.0f));
  ImGui::TextUnformatted(label);
  ImGui::PopStyleColor();
  ImGui::SameLine();
  ImGui::TextDisabled("%zu%s", variables.size(), truncated ? "  ·  truncated" : "");
  if(variables.empty())
  {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.48f, 0.53f, 0.61f, 1.0f));
    ImGui::TextUnformatted("No values in this scope");
    ImGui::PopStyleColor();
    return;
  }
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(6.0f, 4.0f));
  if(ImGui::BeginTable(("##vars_" + scopeKey).c_str(), 3,
                       ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                       ImGuiTableFlags_SizingStretchProp))
  {
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 112.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    for(const auto &variable : variables)
    {
      ImGui::PushID(static_cast<int>(variable.id));
      const bool changed = changedVariables &&
          changedVariables->contains(scopeKey + "/" + std::to_string(variable.id));
      ImGui::TableNextRow();
      if(changed)
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(135, 86, 22, 105));
      ImGui::TableNextColumn();
      ImGui::PushStyleColor(ImGuiCol_Text, changed ? ImVec4(1.0f, 0.78f, 0.26f, 1.0f)
                                                   : ImVec4(0.55f, 0.72f, 0.91f, 1.0f));
      ImGui::Text("0x%08X", variable.id);
      ImGui::PopStyleColor();
      ImGui::TableNextColumn();
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
      ImGui::TextWrapped("%s", variable.value.empty() ? "<empty>" : variable.value.c_str());
      ImGui::PopTextWrapPos();
      ImGui::TableNextColumn();
      ImGui::PushStyleColor(ImGuiCol_Text, variable.resolved
                                             ? ImVec4(0.40f, 0.86f, 0.62f, 1.0f)
                                             : ImVec4(0.95f, 0.47f, 0.43f, 1.0f));
      ImGui::TextUnformatted(variable.resolved ? "resolved" : "pending");
      ImGui::PopStyleColor();
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::PopStyleVar();
}

void Viewer::Impl::DrawVariableSidebar(
    const debug_client::PlayerScript *script,
    const std::unordered_set<std::string> *changedVariables,
    bool observationMode)
{
  if(!script)
  {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.60f, 0.68f, 1.0f));
    ImGui::TextWrapped("Inspect a player to load StateScript variables.");
    ImGui::PopStyleColor();
    return;
  }
  if(!observationMode)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.075f, 0.09f, 0.12f, 0.96f));
  ImGui::BeginChild("##script_summary", ImVec2(0, 70.0f), true);
  ImGui::TextColored(ImVec4(0.42f, 0.78f, 1.0f, 1.0f), "STATE SCRIPT");
  ImGui::Text("Entity  %016llX", static_cast<unsigned long long>(script->entity));
  ImGui::SameLine();
  ImGui::TextDisabled("VM %llums", static_cast<unsigned long long>(script->nowMs));
  ImGui::TextDisabled("%zu graph instances  ·  %zu recent node events",
                      script->instances.size(), script->executions.size());
  ImGui::EndChild();
  if(!observationMode)
    ImGui::PopStyleColor();
  ImGui::Spacing();
  DrawVariableList("Entity scope", script->variables, script->variablesTruncated,
                   "entity", changedVariables);
  for(const auto &instance : script->instances)
  {
    ImGui::PushID(static_cast<int>(instance.id));
    ImGui::Spacing();
    if(!observationMode)
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.065f, 0.075f, 0.10f, 0.92f));
    const ImGuiChildFlags cardFlags = observationMode
        ? ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize
        : ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
    ImGui::BeginChild(("##instance_card_" + std::to_string(instance.id)).c_str(),
                      ImVec2(0, 0), cardFlags);
    char graphLabel[48]{};
    std::snprintf(graphLabel, sizeof(graphLabel), "Graph 0x%04X", instance.graph);
    if(ImGui::SmallButton(graphLabel))
      QueueGraphSelection(instance.graph, *script);
    if(ImGui::IsItemHovered()) ImGui::SetTooltip("Switch viewer to this graph");
    ImGui::SameLine();
    ImGui::TextDisabled("instance %u", instance.id);
    if(instance.parentInstance)
    {
      ImGui::SameLine();
      ImGui::TextDisabled("mounted from %u", *instance.parentInstance);
    }
    DrawVariableList("Instance scope", instance.variables, instance.variablesTruncated,
                     "instance/" + std::to_string(instance.id), changedVariables);
    ImGui::EndChild();
    if(!observationMode)
      ImGui::PopStyleColor();
    ImGui::PopID();
  }
  if(script->instancesTruncated || script->observationsTruncated)
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Snapshot is truncated.");
}

void Viewer::Impl::QueueGraphSelection(std::uint32_t graphId,
                                       const debug_client::PlayerScript &script)
{
  pendingGraphId = graphId;
  pendingObservedItems.clear();
  for(const auto &site : script.observations)
    if(site.graph == graphId)
      pendingObservedItems.push_back(static_cast<int>(site.node));
  graphSelectionPending = true;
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

void Viewer::Impl::DrawEditorContent(
    const debug_client::PlayerScript *script,
    const std::unordered_set<std::string> *changedVariables)
{
  ed::Begin("Node editor");
  {
    ImVec2 cursorTopLeft = ImGui::GetCursorScreenPos();

    const auto *graph = graphModel.current_graph();
    statescript_view::DrawNodes(view, linkedPins, script,
                                graph ? graph->index : -1, wrapExpressions, changedVariables,
                                &nodeHeat, &lastExecutionSequence);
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

void Viewer::Impl::Draw(const debug_client::PlayerScript *script,
                        const std::unordered_set<std::string> *changedVariables,
                        bool observationMode)
{
  if(graphSelectionPending)
  {
    graphSelectionPending = false;
    if(graphModel.SelectGraphId(static_cast<int>(pendingGraphId)))
    {
      observedItems.clear();
      observedItems.insert(pendingObservedItems.begin(), pendingObservedItems.end());
      RebuildEditor();
    }
    pendingObservedItems.clear();
  }
  EditorScope scope;
  ed::SetCurrentEditor(editor.get());
  DrawToolbar();
  if(resetRequested)
    RebuildEditor();

  if(ImGui::BeginTable("##viewer_layout", 2,
                       ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                       ImVec2(0, 0)))
  {
    ImGui::TableSetupColumn("Entity variables", ImGuiTableColumnFlags_WidthFixed, 360.0f);
    ImGui::TableSetupColumn("Graph", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::BeginChild("##variables", ImVec2(0, 0));
    DrawVariableSidebar(script, changedVariables, observationMode);
    ImGui::EndChild();
    ImGui::TableNextColumn();
    ImGui::BeginChild("##graph", ImVec2(0, 0));
    if(framesUntilFit > 0 && --framesUntilFit == 0 && ed::GetNodeCount() > 0)
      ed::NavigateToContent();
    DrawEditorContent(script, changedVariables);
    ed::End();

    if(layoutPending)
    {
      if(const auto *graph = graphModel.current_graph())
        statescript_layout::LayoutGraph(view, *graph);
      layoutPending = false;
    }
    ImGui::EndChild();
    ImGui::EndTable();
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

bool Viewer::SelectGraph(std::uint32_t graphId, const std::vector<int> &observedItems)
{
  if(!impl_ || !impl_->graphModel.SelectGraphId(static_cast<int>(graphId)))
    return false;
  impl_->observedItems.clear();
  impl_->observedItems.insert(observedItems.begin(), observedItems.end());
  impl_->RebuildEditor();
  return true;
}

void Viewer::Draw(const debug_client::PlayerScript *script,
                  const std::unordered_set<std::string> *changedVariables,
                  bool observationMode)
{
  if(!impl_)
  {
    ImGui::TextUnformatted("Node viewer is not initialised.");
    return;
  }
  ImGui::PushID(this);
  impl_->Draw(script, changedVariables, observationMode);
  ImGui::PopID();
}
} // namespace node_viewer
