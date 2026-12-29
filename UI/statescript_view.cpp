#include "UI/statescript_view.hpp"

#include <imgui_internal.h>
#include "UI/utilities/builders.h"
#include "UI/utilities/widgets.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <cmath>

namespace statescript_view
{
namespace util = ax::NodeEditor::Utilities;
using ax::Widgets::IconType;

namespace
{
ImColor PinColor(PinType type)
{
  switch(type)
  {
    case PinType::Bool: return ImColor(220, 48, 48);
    case PinType::Int: return ImColor(68, 201, 156);
    case PinType::Float: return ImColor(147, 226, 74);
    case PinType::String: return ImColor(124, 21, 153);
    case PinType::Object: return ImColor(51, 150, 215);
    case PinType::Function: return ImColor(218, 0, 183);
    case PinType::Delegate: return ImColor(255, 48, 48);
    default: return ImColor(255, 255, 255);
  }
}

void DrawPin(const Pin &pin, bool connected, int alpha)
{
  IconType icon = pin.Type == PinType::Flow ? IconType::Flow : IconType::Circle;
  if(pin.Type == PinType::Delegate)
    icon = IconType::Square;
  ax::Widgets::Icon(ImVec2(24.0f, 24.0f), icon, connected, PinColor(pin.Type),
                    ImColor(32, 32, 32, alpha));
}

bool IsExpressionPin(const Pin &pin)
{
  return pin.IsConfig &&
         (pin.ValueClass == "STU_919FD47C" || pin.ValueClass == "STUConfigVarExpression" ||
          pin.ValueClass == "STUConfigVarExpressionData");
}

std::string ExpandedExpressionLabel(const Pin &pin)
{
  const std::size_t separator = pin.Name.find(" = ");
  const std::string field = separator == std::string::npos ? pin.Name : pin.Name.substr(0, separator);
  return field + " = " + pin.ValueText;
}

const debug_client::ScriptVariable *FindVariable(
    const std::vector<debug_client::ScriptVariable> &variables, std::uint32_t id)
{
  for(const auto &variable : variables)
    if(variable.id == id)
      return &variable;
  return nullptr;
}

std::string ExpressionResults(const Pin &pin, const debug_client::PlayerScript *script,
                              int graphId,
                              const std::unordered_set<std::string> *changedVariables,
                              bool *hasChanged)
{
  if(!script || !IsExpressionPin(pin))
    return {};

  std::string result;
  std::unordered_set<std::string> shown;
  const std::string &expression = pin.ValueText;
  for(const char *scope : {"entity[0x", "instance[0x"})
  {
    const bool entityScope = scope[0] == 'e';
    std::size_t cursor = 0;
    while((cursor = expression.find(scope, cursor)) != std::string::npos)
    {
      const std::size_t idBegin = cursor + std::char_traits<char>::length(scope);
      const std::size_t idEnd = expression.find(']', idBegin);
      if(idEnd == std::string::npos)
      {
        cursor = idBegin;
        continue;
      }
      const std::string idText = expression.substr(idBegin, idEnd - idBegin);
      char *end = nullptr;
      const unsigned long parsed = std::strtoul(idText.c_str(), &end, 16);
      if(end == idText.c_str() || *end != '\0' || parsed > 0xFFFFFFFFUL)
      {
        cursor = idEnd + 1;
        continue;
      }
      const auto id = static_cast<std::uint32_t>(parsed);
      char key[32]{};
      std::snprintf(key, sizeof(key), "%s0x%X", entityScope ? "entity[" : "instance[", id);
      if(entityScope)
      {
        if(const auto *variable = FindVariable(script->variables, id))
        {
          if(changedVariables && changedVariables->contains("entity/" + std::to_string(id)))
            *hasChanged = true;
          if(shown.insert(key).second)
            result += (result.empty() ? "" : "  ") + std::string(key) + "] = " +
                      (variable->resolved ? variable->value : "<unresolved>");
        }
      }
      else
      {
        for(const auto &instance : script->instances)
        {
          if(graphId >= 0 && static_cast<int>(instance.graph) != graphId)
            continue;
          if(const auto *variable = FindVariable(instance.variables, id))
          {
            if(changedVariables &&
               changedVariables->contains("instance/" + std::to_string(instance.id) + "/" +
                                          std::to_string(id)))
              *hasChanged = true;
            char instanceLabel[64]{};
            std::snprintf(instanceLabel, sizeof(instanceLabel), "%s] #%u", key, instance.id);
            if(shown.insert(instanceLabel).second)
              result += (result.empty() ? "" : "  ") + std::string(instanceLabel) + " = " +
                        (variable->resolved ? variable->value : "<unresolved>");
          }
        }
      }
      cursor = idEnd + 1;
    }
  }
  return result;
}

void DrawConfigText(const Pin &pin, const debug_client::PlayerScript *script, int graphId,
                    bool wrapExpressions,
                    const std::unordered_set<std::string> *changedVariables)
{
  if(IsExpressionPin(pin) && wrapExpressions)
  {
    const std::string label = ExpandedExpressionLabel(pin);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 260.0f);
    ImGui::TextWrapped("%s", label.c_str());
    ImGui::PopTextWrapPos();
  }
  else if(!pin.Name.empty())
  {
    ImGui::TextUnformatted(pin.Name.c_str());
  }

  bool changed = false;
  const std::string values = ExpressionResults(pin, script, graphId, changedVariables, &changed);
  if(!values.empty())
  {
    ImGui::PushStyleColor(ImGuiCol_Text, changed ? ImVec4(1.0f, 0.78f, 0.22f, 1.0f)
                                                 : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 260.0f);
    ImGui::TextWrapped("=> %s", values.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  }
}

bool IsNodeActive(const Node &node, const debug_client::PlayerScript *script, int graphId)
{
  if(!script || node.SsState < 0)
    return false;
  for(const auto &instance : script->instances)
  {
    if(static_cast<int>(instance.graph) != graphId)
      continue;
    for(const auto &state : instance.activeStates)
      if(static_cast<int>(state.raw) == node.SsState)
        return true;
  }
  return false;
}
} // namespace

void DrawNodes(ViewState &view, const std::unordered_set<void *> &linkedPins,
               const debug_client::PlayerScript *script, int graphId, bool wrapExpressions,
               const std::unordered_set<std::string> *changedVariables,
               std::unordered_map<std::uint32_t, float> *nodeHeat,
               std::unordered_map<std::uint32_t, float> *graphHeat,
               std::uint64_t *lastExecutionSequence,
               const statescript_annotations::Store *annotations,
               const std::unordered_map<int, std::vector<std::uint32_t>> *subgraphTargets,
               std::uint32_t *requestedSubgraph)
{
  util::BlueprintNodeBuilder builder;
  if(script && lastExecutionSequence)
  {
    for(const auto &event : script->executions)
    {
      if(event.sequence <= *lastExecutionSequence)
        continue;
      if(graphHeat)
        (*graphHeat)[event.graph] = 1.0f;
      if(nodeHeat && static_cast<int>(event.graph) == graphId)
        (*nodeHeat)[event.node] = 1.0f;
      *lastExecutionSequence = std::max(*lastExecutionSequence, event.sequence);
    }
  }
  const float decay = std::exp(-ImGui::GetIO().DeltaTime / 0.42f);
  if(nodeHeat)
  {
    for(auto it = nodeHeat->begin(); it != nodeHeat->end(); )
    {
      it->second *= decay;
      if(it->second < 0.01f) it = nodeHeat->erase(it); else ++it;
    }
  }
  if(graphHeat)
  {
    for(auto it = graphHeat->begin(); it != graphHeat->end(); )
    {
      it->second *= decay;
      if(it->second < 0.01f) it = graphHeat->erase(it); else ++it;
    }
  }
  for(Node &node : view.nodes)
  {
    if(node.Type != NodeType::Statescript)
      continue;
    const float heat = nodeHeat && node.SsItem >= 0 && nodeHeat->contains(static_cast<std::uint32_t>(node.SsItem))
                           ? (*nodeHeat)[static_cast<std::uint32_t>(node.SsItem)] : 0.0f;
    const bool active = heat > 0.0f;
    const int glow = static_cast<int>(255.0f * std::pow(std::clamp(heat, 0.0f, 1.0f), 0.72f));
    if(active)
    {
      ed::PushStyleColor(ed::StyleColor_NodeBg, ImColor(255, 132, 32, 42 + glow / 2));
      ed::PushStyleColor(ed::StyleColor_NodeBorder, ImColor(255, 190, 64, glow));
    }
    builder.Begin(node.ID);
    builder.Header(active ? ImColor(255, 150, 45, glow) : node.Color);
    ImGui::Spring(0);
    const std::string *customName = annotations && node.SsItem >= 0
        ? annotations->NodeName(static_cast<std::uint32_t>(graphId), static_cast<std::uint32_t>(node.SsItem))
        : nullptr;
    ImGui::TextUnformatted(customName ? customName->c_str() : node.Name.c_str());
    ImGui::Spring(1);
    ImGui::TextDisabled("%s  ·  #%d", node.SsClass.c_str(), node.SsItem);
    ImGui::Dummy(ImVec2(0, 28));
    builder.EndHeader();

    if(subgraphTargets && requestedSubgraph && node.SsState >= 0)
    {
      const auto target = subgraphTargets->find(node.SsState);
      if(target != subgraphTargets->end() && !target->second.empty())
      {
        ImGui::BeginHorizontal("subgraph_entry");
        ImGui::TextDisabled("SUBGRAPH");
        ImGui::Spring(1);
        for(const std::uint32_t instanceId : target->second)
        {
          ImGui::PushID(static_cast<int>(instanceId));
          char label[64]{};
          std::snprintf(label, sizeof(label), "Enter %u", instanceId);
          if(ImGui::SmallButton(label))
            *requestedSubgraph = instanceId;
          ImGui::PopID();
          ImGui::SameLine();
        }
        ImGui::EndHorizontal();
      }
    }

    for(Pin &pin : node.Inputs)
    {
      builder.Input(pin.ID);
      DrawPin(pin, linkedPins.find(pin.ID.AsPointer()) != linkedPins.end(),
              static_cast<int>(ImGui::GetStyle().Alpha * 255));
      ImGui::Spring(0);
      if(!pin.Name.empty() || IsExpressionPin(pin))
      {
        DrawConfigText(pin, script, graphId, wrapExpressions, changedVariables);
        ImGui::Spring(0);
      }
      builder.EndInput();
    }

    for(Pin &pin : node.Outputs)
    {
      builder.Output(pin.ID);
      if(!pin.Name.empty())
      {
        ImGui::Spring(0);
        ImGui::TextUnformatted(pin.Name.c_str());
      }
      ImGui::Spring(0);
      DrawPin(pin, linkedPins.find(pin.ID.AsPointer()) != linkedPins.end(),
              static_cast<int>(ImGui::GetStyle().Alpha * 255));
      builder.EndOutput();
    }
    builder.End();
    if(active) ed::PopStyleColor(2);
    node.Size = ed::GetNodeSize(node.ID);
  }
}

void DrawGroups(ViewState &view)
{
  for(Node &node : view.nodes)
  {
    if(node.Type != NodeType::Comment)
      continue;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.75f);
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
      const int alpha = static_cast<int>(ImGui::GetStyle().Alpha * 255);
      const ImVec2 min = ed::GetGroupMin();
      ImGui::SetCursorScreenPos(min - ImVec2(-8, ImGui::GetTextLineHeightWithSpacing() + 4));
      ImGui::BeginGroup();
      ImGui::TextUnformatted(node.Name.c_str());
      ImGui::EndGroup();
      ImDrawList *draw = ed::GetHintBackgroundDrawList();
      const ImRect bounds(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
      const ImRect frame(ImVec2(bounds.Min.x - 8, bounds.Min.y - 4),
                         ImVec2(bounds.Max.x + 8, bounds.Max.y + 4));
      draw->AddRectFilled(frame.Min, frame.Max, IM_COL32(255, 255, 255, 64 * alpha / 255), 4.0f);
      draw->AddRect(frame.Min, frame.Max, IM_COL32(255, 255, 255, 128 * alpha / 255), 4.0f);
    }
    ed::EndGroupHint();
  }
}
} // namespace statescript_view
