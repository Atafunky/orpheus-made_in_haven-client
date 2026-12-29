#include "UI/statescript_view.hpp"
#include "UI/statescript_graph.hpp"

#include <algorithm>
#include <string>

namespace statescript_view
{
namespace
{
PinType pin_type(const statescript::Pin &source)
{
  if(source.flow) return PinType::Flow;
  if(source.valueClass == "STUConfigVarBool") return PinType::Bool;
  if(source.valueClass == "STUConfigVarInt") return PinType::Int;
  if(source.valueClass == "STUConfigVarFloat") return PinType::Float;
  if(source.valueClass == "STUConfigVarString") return PinType::String;
  return PinType::Object;
}

ImColor node_color(const std::string &className)
{
  if(className.rfind("STUStatescriptEntry", 0) == 0) return ImColor(226, 112, 112);
  if(className.rfind("STUStatescriptState", 0) == 0) return ImColor(106, 166, 238);
  if(className.rfind("STUStatescriptAction", 0) == 0) return ImColor(106, 198, 148);
  return ImColor(150, 150, 150);
}

Pin *find_pin(Node &node, const std::string &field, bool output)
{
  auto &pins = output ? node.Outputs : node.Inputs;
  auto it = std::find_if(pins.begin(), pins.end(), [&](const Pin &pin) {
    return pin.FieldName == field;
  });
  return it == pins.end() ? nullptr : &*it;
}
}

void BuildGraph(ViewState &view, const statescript::Graph &graph, int &nextId)
{
  view.nodes.clear();
  view.links.clear();
  view.groups.clear();
  std::vector<ed::NodeId> ids;
  ids.reserve(graph.nodes.size());

  for(std::size_t i = 0; i < graph.nodes.size(); ++i)
  {
    const statescript::Node &source = graph.nodes[i];
    view.nodes.emplace_back(nextId++, source.title.c_str(), node_color(source.className));
    Node &node = view.nodes.back();
    node.SsItem = source.item;
    node.SsUid = source.uid;
    node.SsRid = source.rid;
    node.SsState = source.stateIndex;
    node.SsRemote = source.remoteIndex;
    node.SsContainer = source.container;
    node.SsClientOnly = source.clientOnly;
    node.SsServerOnly = source.serverOnly;
    node.SsClass = source.className;

    for(const statescript::Pin &sourcePin : source.inputs)
    {
      node.Inputs.emplace_back(nextId++, sourcePin.label.c_str(), pin_type(sourcePin));
      Pin &pin = node.Inputs.back();
      pin.Owner = node.ID;
      pin.FieldName = sourcePin.field;
      pin.ValueClass = sourcePin.valueClass;
      pin.ValueText = sourcePin.valueText;
      pin.IsFlow = sourcePin.flow;
      pin.IsConfig = sourcePin.config;
    }
    for(const statescript::Pin &sourcePin : source.outputs)
    {
      node.Outputs.emplace_back(nextId++, sourcePin.label.c_str(), pin_type(sourcePin));
      Pin &pin = node.Outputs.back();
      pin.Owner = node.ID;
      pin.Kind = PinKind::Output;
      pin.FieldName = sourcePin.field;
      pin.ValueClass = sourcePin.valueClass;
      pin.ValueText = sourcePin.valueText;
      pin.IsFlow = sourcePin.flow;
      pin.IsConfig = sourcePin.config;
    }
    ids.push_back(node.ID);
    ed::SetNodePosition(node.ID, ImVec2(static_cast<float>(i % 8) * 320.0f,
                                        static_cast<float>(i / 8) * 200.0f));
  }

  for(const statescript::Link &source : graph.links)
  {
    if(source.fromNode < 0 || source.toNode < 0 ||
       source.fromNode >= static_cast<int>(view.nodes.size()) ||
       source.toNode >= static_cast<int>(view.nodes.size()))
      continue;
    Node &from = view.nodes[static_cast<std::size_t>(source.fromNode)];
    Node &to = view.nodes[static_cast<std::size_t>(source.toNode)];
    Pin *output = find_pin(from, source.fromField, true);
    Pin *input = find_pin(to, source.toField, false);
    if(output && input)
      view.links.emplace_back(nextId++, output->ID, input->ID);
  }

  for(const statescript::Container &source : graph.containers)
  {
    if(source.members.empty()) continue;
    const std::string title = "Group #" + std::to_string(source.item) + " / " + source.className;
    view.nodes.emplace_back(nextId++, title.c_str(), ImColor(255, 255, 255));
    Node &group = view.nodes.back();
    group.Type = NodeType::Comment;
    group.Size = ImVec2(220.0f, 140.0f);
    ed::SetNodePosition(group.ID, ImVec2(0.0f,
                                         static_cast<float>(graph.nodes.size() + view.groups.size()) * 220.0f));
    view.groups.push_back({group.ID, source.members});
  }
}
} // namespace statescript_view
