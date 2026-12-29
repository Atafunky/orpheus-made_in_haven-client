#include "UI/node_viewer.hpp"
#include "UI/graph_view_model.hpp"
#include "UI/statescript_layout.hpp"
#include "UI/statescript_annotations.hpp"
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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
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

std::filesystem::path EnvironmentPath(const wchar_t *name)
{
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if(needed == 0) return {};
  std::wstring value(needed, L'\0');
  const DWORD size = GetEnvironmentVariableW(name, value.data(), needed);
  if(size == 0 || size >= needed) return {};
  value.resize(size);
  return value;
}

statescript::ResourcePaths ViewerResources(const std::filesystem::path &moduleDir)
{
  auto iniPath = EnvironmentPath(L"OV_LAUNCHER_INI");
  if(iniPath.empty()) iniPath = ini_file::DefaultPath(moduleDir);
  std::vector<ini_file::Entry> entries;
  std::error_code ec;
  if(std::filesystem::exists(iniPath, ec)) entries = ini_file::Load(iniPath);
  if(ec) throw std::runtime_error("Unable to access viewer INI: " + ec.message());
  const auto resolve = [&](const char *key, std::initializer_list<const wchar_t *> overrides) {
    for(const auto *name : overrides)
      if(auto path = EnvironmentPath(name); !path.empty()) return path;
    return ini_file::ResolvePath(iniPath, ini_file::FindValue(entries, "viewer", key).value_or(L""));
  };
  statescript::ResourcePaths resources;
  resources.graph = resolve("graph_path", {L"OV_GAME_GRAPHS"});
  resources.schema = resolve("stu_types", {L"OV_STU_TYPES", L"OV_TYPES_TXT"});
  resources.nodeNames = resolve("node_names", {L"OV_NODE_NAMES", L"OV_NODE_NAMES_FILE"});
  if(resources.nodeNames.empty())
  {
    resources.nodeNames = moduleDir / L"data/statescript_node_names.txt";
    if(!std::filesystem::is_regular_file(resources.nodeNames, ec))
      resources.nodeNames = moduleDir / L"statescript_node_names.txt";
  }
  return resources;
}

} // namespace

struct Viewer::Impl
{
  statescript::GraphViewModel graphModel;
  statescript_annotations::Store annotations;
  char nodeIdInput[32] = {};
  bool resetRequested = false;
  bool wrapExpressions = false;
  std::unordered_map<std::uint32_t, float> nodeHeat;
  std::unordered_map<std::uint32_t, float> graphHeat;
  std::uint64_t lastExecutionSequence = 0;
  std::uint64_t inspectedEntity = 0;
  std::uint32_t selectedInstanceId = 0;
  bool hasSelectedInstance = false;

  std::unique_ptr<ed::EditorContext, decltype(&ed::DestroyEditor)> editor{nullptr, ed::DestroyEditor};
  statescript_view::ViewState view;
  std::unordered_set<void *> linkedPins;
  int framesUntilFit = 0;
  bool layoutPending = false;
  std::unordered_set<int> observedItems;
  bool graphSelectionPending = false;
  std::uint32_t pendingGraphId = 0;
  std::vector<int> pendingObservedItems;
  struct GraphHistoryEntry
  {
    std::uint32_t graphId = 0;
    std::uint32_t selectedInstanceId = 0;
    std::vector<int> observedItems;
  };
  std::vector<GraphHistoryEntry> graphHistory;
  bool pendingBackNavigation = false;
  std::uint32_t pendingSelectedInstanceId = 0;
  bool pendingHasSelectedInstance = false;
  ed::NodeId contextNodeId = 0;
  ed::LinkId contextLinkId = 0;
  ed::PinId contextPinId = 0;
  char nodeAnnotationInput[256] = {};
  char variableAnnotationInput[256] = {};

  Node *FindNode(ed::NodeId id);
  Link *FindLink(ed::LinkId id);
  Pin *FindPin(ed::PinId id);
  Node *FindStatescriptNodeByInput();
  void RebuildEditor();
  void DrawToolbar();
  void DrawVariableList(const char *label, const std::vector<debug_client::ScriptVariable> &variables,
                        bool truncated, const std::string &scopeKey,
                        const std::unordered_set<std::string> *changedVariables,
                        std::uint32_t graphId, statescript_annotations::VariableScope scope);
  void DrawEntityVariableColumn(const debug_client::PlayerScript *script,
                                const std::unordered_set<std::string> *changedVariables,
                                bool observationMode);
  void DrawAllGraphVariables(const debug_client::PlayerScript *script,
                             const std::unordered_set<std::string> *changedVariables,
                             bool observationMode);
  void DrawGraphNavigationColumn(const debug_client::PlayerScript *script);
  void DrawGraphVariableOverlay(const debug_client::PlayerScript *script,
                               const std::unordered_set<std::string> *changedVariables,
                               const ImVec2 &editorTopLeft, const ImVec2 &editorSize);
  std::unordered_map<int, std::vector<std::uint32_t>> BuildSubgraphTargets(
      const debug_client::PlayerScript *script) const;
  void EnterSubgraph(std::uint32_t instanceId, const debug_client::PlayerScript &script);
  void QueueGraphSelection(std::uint32_t graphId, const debug_client::PlayerScript &script,
                           bool pushHistory = true);
  void QueueBackNavigation();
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
  nodeHeat.clear();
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
  {
    const auto assetId = 0x0580000000000000ULL |
                         static_cast<std::uint64_t>(static_cast<unsigned>(graph->index));
    ImGui::TextDisabled("Graph ID 0x%04X  [0x%016llX]  |  %d nodes  |  %d links  |  %d sockets  |  %d containers%s",
                        static_cast<unsigned>(graph->index),
                        static_cast<unsigned long long>(assetId),
                        static_cast<int>(graph->nodes.size()), static_cast<int>(graph->links.size()),
                        graph->socketCount, graph->containerCount,
                        graph->isRoot ? "  |  root" : "");
  }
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

  const float backWidth = 88.0f;
  ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - backWidth);
  ImGui::BeginDisabled(graphHistory.empty());
  if(ImGui::Button("\xE2\x86\x90 Back", ImVec2(backWidth, 0.0f)))
    QueueBackNavigation();
  ImGui::EndDisabled();
  if(!graphHistory.empty() && ImGui::IsItemHovered())
    ImGui::SetTooltip("Return to the previous graph");

  if(!graphHistory.empty())
  {
    ImGui::TextDisabled("Path");
    ImGui::SameLine();
    for(const auto &entry : graphHistory)
    {
      ImGui::TextDisabled("0x%04X", entry.graphId);
      ImGui::SameLine();
      ImGui::TextDisabled("> ");
      ImGui::SameLine();
    }
    if(const auto *graph = graphModel.current_graph())
      ImGui::TextDisabled("0x%04X", static_cast<unsigned>(graph->index));
  }
}

void Viewer::Impl::DrawVariableList(const char *label,
                                    const std::vector<debug_client::ScriptVariable> &variables,
                                    bool truncated, const std::string &scopeKey,
                                    const std::unordered_set<std::string> *changedVariables,
                                    std::uint32_t graphId, statescript_annotations::VariableScope scope)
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
    ImGui::TableSetupColumn("Name / ID", ImGuiTableColumnFlags_WidthFixed, 150.0f);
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
      const statescript_annotations::VariableKey key{graphId, scope, variable.id};
      const auto *annotation = annotations.VariableName(key);
      ImGui::BeginGroup();
      if(annotation)
      {
        ImGui::PushStyleColor(ImGuiCol_Text, changed ? ImVec4(1.0f, 0.78f, 0.26f, 1.0f)
                                                     : ImVec4(0.84f, 0.89f, 0.96f, 1.0f));
        ImGui::TextUnformatted(annotation->c_str());
        ImGui::PopStyleColor();
        ImGui::TextDisabled("0x%08X", variable.id);
      }
      else
      {
        ImGui::PushStyleColor(ImGuiCol_Text, changed ? ImVec4(1.0f, 0.78f, 0.26f, 1.0f)
                                                     : ImVec4(0.55f, 0.72f, 0.91f, 1.0f));
        ImGui::Text("0x%08X", variable.id);
        ImGui::PopStyleColor();
      }
      ImGui::EndGroup();
      if(ImGui::BeginPopupContextItem("##variable_annotation"))
      {
        ImGui::TextUnformatted("Variable annotation");
        // Preserve the edit across frames, including the click that leaves the input.
        if(ImGui::IsWindowAppearing())
        {
          std::snprintf(variableAnnotationInput, sizeof(variableAnnotationInput), "%s",
                        annotation ? annotation->c_str() : "");
          ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(220.0f);
        const bool submit = ImGui::InputText("##variable_name", variableAnnotationInput,
                                            sizeof(variableAnnotationInput), ImGuiInputTextFlags_EnterReturnsTrue);
        bool saved = false;
        if(ImGui::Button("Save") || submit)
          saved = annotations.SetVariableName(key, variableAnnotationInput);
        ImGui::SameLine();
        if(ImGui::Button("Clear"))
          saved = annotations.SetVariableName(key, {});
        if(saved)
          ImGui::CloseCurrentPopup();
        else if(!annotations.error().empty())
          ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.36f, 1.0f), "%s", annotations.error().c_str());
        ImGui::EndPopup();
      }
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

void Viewer::Impl::DrawEntityVariableColumn(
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

  if(inspectedEntity != script->entity)
  {
    inspectedEntity = script->entity;
    hasSelectedInstance = false;
  }
  const auto selected = std::find_if(script->instances.begin(), script->instances.end(),
      [this](const auto &instance) { return instance.id == selectedInstanceId; });
  if(!hasSelectedInstance || selected == script->instances.end())
  {
    hasSelectedInstance = !script->instances.empty();
    if(hasSelectedInstance)
      selectedInstanceId = script->instances.front().id;
  }

  ImGui::Spacing();
  ImGui::TextColored(ImVec4(0.42f, 0.78f, 1.0f, 1.0f), "ENTITY SCOPE");
  const float entityScopeHeight = std::max(120.0f, ImGui::GetContentRegionAvail().y * 0.40f);
  ImGui::BeginChild("##entity_scope_panel", ImVec2(0, entityScopeHeight), true);
  DrawVariableList("Entity variables", script->variables, script->variablesTruncated,
                   "entity", changedVariables,
                   static_cast<std::uint32_t>(graphModel.current_graph() ? graphModel.current_graph()->index : 0),
                   statescript_annotations::VariableScope::Entity);
  ImGui::EndChild();
  ImGui::Spacing();
  DrawGraphNavigationColumn(script);
}

void Viewer::Impl::DrawAllGraphVariables(
    const debug_client::PlayerScript *script,
    const std::unordered_set<std::string> *changedVariables,
    bool observationMode)
{
  if(!script)
  {
    ImGui::TextDisabled("Inspect a player to load graph variables.");
    return;
  }

  if(!observationMode)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.07f, 0.10f, 0.96f));
  ImGui::BeginChild("##all_graph_variables_panel", ImVec2(0, 0), true);
  ImGui::TextColored(ImVec4(0.52f, 0.83f, 1.0f, 1.0f), "ALL GRAPH VARIABLES");
  ImGui::SameLine();
  ImGui::TextDisabled("%zu instances", script->instances.size());
  ImGui::Separator();

  for(const auto &instance : script->instances)
  {
    ImGui::PushID(static_cast<int>(instance.id));
    const auto assetId = 0x0580000000000000ULL |
                         static_cast<std::uint64_t>(instance.graph);
    ImGui::Text("Graph 0x%04X  [0x%016llX]  ·  instance %u",
                instance.graph, static_cast<unsigned long long>(assetId), instance.id);
    if(instance.parentInstance)
    {
      ImGui::SameLine();
      ImGui::TextDisabled("parent %u", *instance.parentInstance);
    }
    DrawVariableList("Variables", instance.variables, instance.variablesTruncated,
                     "instance/" + std::to_string(instance.id), changedVariables,
                     instance.graph, statescript_annotations::VariableScope::Instance);
    ImGui::Separator();
    ImGui::PopID();
  }
  if(script->instances.empty())
    ImGui::TextDisabled("No graph instances");
  ImGui::EndChild();
  if(!observationMode)
    ImGui::PopStyleColor();
}

void Viewer::Impl::DrawGraphNavigationColumn(const debug_client::PlayerScript *script)
{
  if(!script)
  {
    ImGui::TextDisabled("Inspect a player to browse graph instances.");
    return;
  }

  ImGui::TextColored(ImVec4(0.42f, 0.78f, 1.0f, 1.0f), "GRAPH OUTLINE");
  ImGui::BeginChild("##graph_outline", ImVec2(0, 0), true);

  std::unordered_map<std::uint32_t, std::vector<const debug_client::ScriptInstance *>> children;
  std::unordered_set<std::uint32_t> knownInstances;
  for(const auto &instance : script->instances)
  {
    knownInstances.insert(instance.id);
    if(instance.parentInstance)
      children[*instance.parentInstance].push_back(&instance);
  }

  auto drawInstance = [&](const auto &self, const debug_client::ScriptInstance &instance) -> void
  {
    const auto childIt = children.find(instance.id);
    const bool hasChildren = childIt != children.end() && !childIt->second.empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanFullWidth;
    if(!hasChildren)
      flags |= ImGuiTreeNodeFlags_Leaf;
    if(instance.id == selectedInstanceId)
      flags |= ImGuiTreeNodeFlags_Selected;

    char label[160]{};
    const auto assetId = 0x0580000000000000ULL |
                         static_cast<std::uint64_t>(instance.graph);
    std::snprintf(label, sizeof(label), "Graph 0x%04X  [0x%016llX]  ·  instance %u##outline_%u",
                  instance.graph, static_cast<unsigned long long>(assetId), instance.id, instance.id);
    const auto heat = graphHeat.find(instance.graph);
    const bool hot = heat != graphHeat.end() && heat->second > 0.01f;
    if(hot)
    {
      const int glow = static_cast<int>(255.0f *
                                        std::pow(std::clamp(heat->second, 0.0f, 1.0f), 0.72f));
      const ImVec4 color(1.0f, 0.30f + 0.35f * (1.0f - heat->second), 0.08f,
                         0.12f + 0.42f * (glow / 255.0f));
      ImGui::PushStyleColor(ImGuiCol_Header, color);
      ImGui::PushStyleColor(ImGuiCol_HeaderHovered, color);
      ImGui::PushStyleColor(ImGuiCol_HeaderActive, color);
    }
    const bool open = ImGui::TreeNodeEx(label, flags);
    if(hot)
      ImGui::PopStyleColor(3);
    if(ImGui::IsItemClicked())
    {
      selectedInstanceId = instance.id;
      hasSelectedInstance = true;
      QueueGraphSelection(instance.graph, *script);
    }
    if(open)
    {
      if(hasChildren)
        for(const auto *child : childIt->second)
          self(self, *child);
      ImGui::TreePop();
    }
  };

  bool foundRoot = false;
  for(const auto &instance : script->instances)
  {
    if(instance.parentInstance && knownInstances.contains(*instance.parentInstance))
      continue;
    foundRoot = true;
    drawInstance(drawInstance, instance);
  }
  if(!foundRoot)
    ImGui::TextDisabled("No graph instances");
  ImGui::EndChild();

  if(script->instancesTruncated || script->observationsTruncated)
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Snapshot is truncated.");
}

std::unordered_map<int, std::vector<std::uint32_t>> Viewer::Impl::BuildSubgraphTargets(
    const debug_client::PlayerScript *script) const
{
  std::unordered_map<int, std::vector<std::uint32_t>> targets;
  if(!script || !hasSelectedInstance)
    return targets;

  for(const auto &instance : script->instances)
  {
    if(!instance.parentInstance || *instance.parentInstance != selectedInstanceId ||
       !instance.parentState)
      continue;
    targets[static_cast<int>(*instance.parentState)].push_back(instance.id);
  }
  return targets;
}

void Viewer::Impl::EnterSubgraph(std::uint32_t instanceId,
                                 const debug_client::PlayerScript &script)
{
  const auto instance = std::find_if(script.instances.begin(), script.instances.end(),
      [instanceId](const auto &candidate) { return candidate.id == instanceId; });
  if(instance == script.instances.end())
    return;
  selectedInstanceId = instance->id;
  hasSelectedInstance = true;
  QueueGraphSelection(instance->graph, script);
}

void Viewer::Impl::QueueGraphSelection(std::uint32_t graphId,
                                       const debug_client::PlayerScript &script,
                                       bool pushHistory)
{
  const auto *current = graphModel.current_graph();
  if(pushHistory && current && static_cast<std::uint32_t>(current->index) != graphId)
  {
    GraphHistoryEntry entry;
    entry.graphId = static_cast<std::uint32_t>(current->index);
    entry.selectedInstanceId = selectedInstanceId;
    entry.observedItems.assign(observedItems.begin(), observedItems.end());
    graphHistory.push_back(std::move(entry));
  }
  pendingGraphId = graphId;
  pendingObservedItems.clear();
  for(const auto &site : script.observations)
    if(site.graph == graphId)
      pendingObservedItems.push_back(static_cast<int>(site.node));
  graphSelectionPending = true;
  pendingBackNavigation = false;
  pendingHasSelectedInstance = false;
}

void Viewer::Impl::QueueBackNavigation()
{
  if(graphHistory.empty())
    return;
  const GraphHistoryEntry &entry = graphHistory.back();
  pendingGraphId = entry.graphId;
  pendingObservedItems = entry.observedItems;
  pendingSelectedInstanceId = entry.selectedInstanceId;
  pendingHasSelectedInstance = true;
  pendingBackNavigation = true;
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
        const auto *existing = graphModel.current_graph() && node->SsItem >= 0
            ? annotations.NodeName(static_cast<std::uint32_t>(graphModel.current_graph()->index),
                                   static_cast<std::uint32_t>(node->SsItem)) : nullptr;
        if(nodeAnnotationInput[0] == '\0' && existing)
          std::snprintf(nodeAnnotationInput, sizeof(nodeAnnotationInput), "%s", existing->c_str());
        ImGui::Separator();
        ImGui::SetNextItemWidth(220.0f);
        ImGui::InputText("Annotation", nodeAnnotationInput, sizeof(nodeAnnotationInput));
        if(ImGui::Button("Save annotation") && graphModel.current_graph() && node->SsItem >= 0)
        {
          annotations.SetNodeName(static_cast<std::uint32_t>(graphModel.current_graph()->index),
                                  static_cast<std::uint32_t>(node->SsItem), nodeAnnotationInput);
          resetRequested = true;
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if(ImGui::Button("Clear") && graphModel.current_graph() && node->SsItem >= 0)
        {
          annotations.SetNodeName(static_cast<std::uint32_t>(graphModel.current_graph()->index),
                                  static_cast<std::uint32_t>(node->SsItem), {});
          nodeAnnotationInput[0] = '\0';
          resetRequested = true;
          ImGui::CloseCurrentPopup();
        }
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
        ImGui::Text("Node: %p", pin->Owner.AsPointer());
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
    const ImVec2 editorSize = ImGui::GetContentRegionAvail();

    const auto *graph = graphModel.current_graph();
    const auto subgraphTargets = BuildSubgraphTargets(script);
    std::uint32_t requestedSubgraph = std::numeric_limits<std::uint32_t>::max();
    statescript_view::DrawNodes(view, linkedPins, script,
                                graph ? graph->index : -1, wrapExpressions, changedVariables,
                                &nodeHeat, &graphHeat, &lastExecutionSequence, &annotations,
                                &subgraphTargets, &requestedSubgraph);
    statescript_view::DrawGroups(view);

    for(Link &link : view.links)
      ed::Link(link.ID, link.StartPinID, link.EndPinID, link.Color, 2.0f);

    ImGui::SetCursorScreenPos(cursorTopLeft);
    if(requestedSubgraph != std::numeric_limits<std::uint32_t>::max() && script)
      EnterSubgraph(requestedSubgraph, *script);
  }

  ed::Suspend();

  if(ed::ShowNodeContextMenu(&contextNodeId))
  {
    nodeAnnotationInput[0] = '\0';
    ImGui::OpenPopup("Node Context Menu");
  }
  else if(ed::ShowPinContextMenu(&contextPinId))
    ImGui::OpenPopup("Pin Context Menu");
  else if(ed::ShowLinkContextMenu(&contextLinkId))
    ImGui::OpenPopup("Link Context Menu");

  ed::Resume();

  DrawContextMenus();
}

void Viewer::Impl::DrawGraphVariableOverlay(
    const debug_client::PlayerScript *script,
    const std::unordered_set<std::string> *changedVariables,
    const ImVec2 &editorTopLeft, const ImVec2 &editorSize)
{
  if(!script)
    return;

  const int currentGraphId = graphModel.current_graph() ? graphModel.current_graph()->index : -1;
  if(currentGraphId < 0)
    return;

  auto active = std::find_if(script->instances.begin(), script->instances.end(),
      [this, currentGraphId](const auto &instance) {
        return instance.id == selectedInstanceId &&
               static_cast<int>(instance.graph) == currentGraphId;
      });
  if(active == script->instances.end())
    active = std::find_if(script->instances.begin(), script->instances.end(),
        [currentGraphId](const auto &instance) {
          return static_cast<int>(instance.graph) == currentGraphId;
        });
  if(active == script->instances.end())
    return;

  const float width = std::min(390.0f, std::max(260.0f, editorSize.x * 0.36f));
  const float height = std::min(310.0f, std::max(150.0f, editorSize.y * 0.42f));

  // Use a real sibling ImGui window for the overlay. Moving the cursor inside
  // the graph child with SetCursorScreenPos() marks the child as having an
  // explicit cursor position and trips ImGui's parent-boundary assertion when
  // EndChild() runs.
  ImGui::SetNextWindowPos(ImVec2(editorTopLeft.x + editorSize.x - width - 10.0f,
                                editorTopLeft.y + 10.0f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.075f, 0.11f, 0.91f));
  ImGui::Begin("##graph_variables_overlay", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
  // The node editor can bring its host window forward after a pan or drag.
  // Keep this sibling overlay in front without taking keyboard focus.
  if(!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
  ImGui::TextColored(ImVec4(0.52f, 0.83f, 1.0f, 1.0f), "CURRENT GRAPH");
  ImGui::SameLine();
  ImGui::TextDisabled("0x%04X  ·  instance %u", currentGraphId, active->id);
  DrawVariableList("Graph variables", active->variables, active->variablesTruncated,
                   "instance/" + std::to_string(active->id), changedVariables,
                   active->graph, statescript_annotations::VariableScope::Instance);
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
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
      if(pendingHasSelectedInstance)
      {
        selectedInstanceId = pendingSelectedInstanceId;
        hasSelectedInstance = true;
      }
      if(pendingBackNavigation && !graphHistory.empty())
        graphHistory.pop_back();
      RebuildEditor();
    }
    pendingObservedItems.clear();
    pendingBackNavigation = false;
    pendingHasSelectedInstance = false;
  }
  EditorScope scope;
  ed::SetCurrentEditor(editor.get());
  DrawToolbar();
  if(!annotations.error().empty())
    ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.36f, 1.0f), "Annotation storage: %s",
                       annotations.error().c_str());
  if(resetRequested)
    RebuildEditor();

  if(ImGui::BeginTable("##viewer_layout", 3,
                       ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                       ImVec2(0, 0)))
  {
    ImGui::TableSetupColumn("Entity variables", ImGuiTableColumnFlags_WidthFixed, 360.0f);
    ImGui::TableSetupColumn("Graph variables", ImGuiTableColumnFlags_WidthFixed, 390.0f);
    ImGui::TableSetupColumn("Graph", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::BeginChild("##entity_variables", ImVec2(0, 0));
    DrawEntityVariableColumn(script, changedVariables, observationMode);
    ImGui::EndChild();
    ImGui::TableNextColumn();
    DrawAllGraphVariables(script, changedVariables, observationMode);
    ImGui::TableNextColumn();
    if(const auto *graph = graphModel.current_graph())
    {
      const auto heat = graphHeat.find(static_cast<std::uint32_t>(graph->index));
      if(heat != graphHeat.end())
      {
        const int glow = static_cast<int>(255.0f *
                                          std::pow(std::clamp(heat->second, 0.0f, 1.0f), 0.72f));
        ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                               IM_COL32(255, 128, 32, 18 + glow / 4));
      }
    }
    ImGui::BeginChild("##graph", ImVec2(0, 0));
    const ImVec2 graphTopLeft = ImGui::GetCursorScreenPos();
    const ImVec2 graphSize = ImGui::GetContentRegionAvail();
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
    // Draw the variable panel after the graph child has ended. It is a sibling
    // window positioned over the graph, so it cannot affect the child cursor
    // or its parent-boundary bookkeeping.
    DrawGraphVariableOverlay(script, changedVariables, graphTopLeft, graphSize);
    ImGui::EndTable();
  }
}

Viewer::Viewer() = default;
Viewer::~Viewer() = default;

void Viewer::Init()
{
  EditorScope scope;
  impl_ = std::make_unique<Impl>();
  const auto moduleDir = ViewerModuleDirectory();
  try
  {
    impl_->graphModel.Load(ViewerResources(moduleDir));
  }
  catch(const std::exception &error)
  {
    impl_->graphModel.database().error = error.what();
  }
  if(!moduleDir.empty())
    impl_->annotations.Load(moduleDir / L"statescript_annotations.json");
  impl_->RebuildEditor();
}

void Viewer::Shutdown() { impl_.reset(); }

bool Viewer::SelectGraph(std::uint32_t graphId, const std::vector<int> &observedItems)
{
  if(!impl_ || !impl_->graphModel.SelectGraphId(static_cast<int>(graphId)))
    return false;
  // A new external inspection starts a fresh navigation path. This prevents
  // the Back button from returning into a graph belonging to a previous entity.
  impl_->graphHistory.clear();
  impl_->pendingBackNavigation = false;
  impl_->pendingHasSelectedInstance = false;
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
