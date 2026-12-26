#include "UI/statescript_view.hpp"

#include <imgui_internal.h>
#include "UI/utilities/builders.h"
#include "UI/utilities/widgets.h"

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
} // namespace

void DrawNodes(ViewState &view, const Pin *draggedPin, const std::unordered_set<void *> &linkedPins,
               CanLink canLink)
{
  util::BlueprintNodeBuilder builder;
  for(Node &node : view.nodes)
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

    for(Pin &pin : node.Inputs)
    {
      float alpha = ImGui::GetStyle().Alpha;
      if(draggedPin && canLink && !canLink(const_cast<Pin *>(draggedPin), &pin) && draggedPin != &pin)
        alpha *= 48.0f / 255.0f;
      builder.Input(pin.ID);
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      DrawPin(pin, linkedPins.find(pin.ID.AsPointer()) != linkedPins.end(),
              static_cast<int>(alpha * 255));
      ImGui::Spring(0);
      if(!pin.Name.empty())
      {
        ImGui::TextUnformatted(pin.Name.c_str());
        ImGui::Spring(0);
      }
      ImGui::PopStyleVar();
      builder.EndInput();
    }

    for(Pin &pin : node.Outputs)
    {
      float alpha = ImGui::GetStyle().Alpha;
      if(draggedPin && canLink && !canLink(const_cast<Pin *>(draggedPin), &pin) && draggedPin != &pin)
        alpha *= 48.0f / 255.0f;
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      builder.Output(pin.ID);
      if(!pin.Name.empty())
      {
        ImGui::Spring(0);
        ImGui::TextUnformatted(pin.Name.c_str());
      }
      ImGui::Spring(0);
      DrawPin(pin, linkedPins.find(pin.ID.AsPointer()) != linkedPins.end(),
              static_cast<int>(alpha * 255));
      ImGui::PopStyleVar();
      builder.EndOutput();
    }
    builder.End();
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
