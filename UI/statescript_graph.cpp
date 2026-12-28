// =============================================================================
// statescript_graph.cpp - lazy loader for game_graphs_*.json.gz.
// =============================================================================

#include "UI/statescript_graph.hpp"

#include <json.hpp>
#include <zlib.h>

#include "stu/def.h"
#include "stu/expr.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace statescript
{
namespace
{
using Json = nlohmann::json;

// =============================================================================
// Small JSON / string helpers
// =============================================================================

const Json *Find(const Json &object, const char *key)
{
  if(!object.is_object())
    return nullptr;
  const auto it = object.find(key);
  return it == object.end() ? nullptr : &*it;
}

int GetInt(const Json &object, const char *key, int fallback = 0)
{
  const Json *value = Find(object, key);
  if(!value)
    return fallback;
  if(value->is_number_integer())
    return static_cast<int>(value->get<long long>());
  if(value->is_number_unsigned())
    return static_cast<int>(value->get<unsigned long long>());
  if(value->is_boolean())
    return value->get<bool>() ? 1 : 0;
  return fallback;
}

std::string GetString(const Json &object, const char *key)
{
  const Json *value = Find(object, key);
  return value && value->is_string() ? value->get<std::string>() : std::string();
}

int ArraySize(const Json &object, const char *key)
{
  const Json *value = Find(object, key);
  return value && value->is_array() ? static_cast<int>(value->size()) : 0;
}

std::string ClassOf(const Json &value)
{
  if(value.is_object())
  {
    const Json *cls = Find(value, "$");
    if(cls && cls->is_string())
      return cls->get<std::string>();
  }
  if(value.is_array())
    return "list";
  return std::string();
}

std::string PrettyFieldName(const std::string &field)
{
  if(field.size() > 2 && field.compare(0, 2, "m_") == 0)
    return field.substr(2);
  return field;
}

std::string RootField(const std::string &path)
{
  const size_t separator = path.find_first_of(".[");
  return separator == std::string::npos ? path : path.substr(0, separator);
}

std::string Trim(std::string text, size_t maxLength)
{
  if(text.size() <= maxLength)
    return text;
  if(maxLength <= 3)
    return text.substr(0, maxLength);
  return text.substr(0, maxLength - 3) + "...";
}

std::string FieldLabel(const std::string &path)
{
  static const std::unordered_map<std::string, std::string> kLabels = {
      {"m_beginPlug", "Begin"},
      {"m_inPlug", "In"},
      {"m_outPlug", "Out"},
      {"m_onBeginPlug", "On Begin"},
      {"m_onEndPlug", "On End"},
      {"m_onAbortPlug", "On Abort"},
      {"m_onFinishedPlug", "On Finished"},
      {"m_truePlug", "True"},
      {"m_falsePlug", "False"},
      {"m_onTruePlug", "On True"},
      {"m_onFalsePlug", "On False"},
      {"m_subgraphPlug", "Subgraph"},
      {"m_trueSubgraphPlug", "True Subgraph"},
      {"m_falseSubgraphPlug", "False Subgraph"},
      {"m_topSubgraphPlug", "Top Subgraph"},
      {"m_underSubgraphPlug", "Under Subgraph"},
      {"m_onGoingDownPlug", "On Going Down"},
      {"m_onComingUpPlug", "On Coming Up"},
      {"m_onMinShotsPlug", "On Min Shots"},
      {"m_transitionPlug", "Transition"},
  };

  const auto it = kLabels.find(path);
  if(it != kLabels.end())
    return it->second;

  const std::string root = RootField(path);
  if(root != path)
  {
    const auto rootIt = kLabels.find(root);
    if(rootIt != kLabels.end())
      return rootIt->second + path.substr(root.size());
  }

  return PrettyFieldName(path);
}

int SocketRank(const std::string &path)
{
  static const std::unordered_map<std::string, int> kOrder = {
      {"m_beginPlug", 0},
      {"m_inPlug", 1},
      {"m_outPlug", 2},
      {"m_truePlug", 3},
      {"m_falsePlug", 4},
      {"m_onTruePlug", 5},
      {"m_onFalsePlug", 6},
      {"m_onBeginPlug", 7},
      {"m_onEndPlug", 8},
      {"m_onAbortPlug", 9},
      {"m_onFinishedPlug", 10},
      {"m_subgraphPlug", 11},
      {"m_trueSubgraphPlug", 12},
      {"m_falseSubgraphPlug", 13},
      {"m_topSubgraphPlug", 14},
      {"m_underSubgraphPlug", 15},
      {"m_transitionPlug", 16},
  };
  const auto it = kOrder.find(path);
  if(it != kOrder.end())
    return it->second;

  const auto rootIt = kOrder.find(RootField(path));
  return rootIt != kOrder.end() ? rootIt->second : 1000;
}

int DecodeGraphRef(const std::string &text)
{
  if(text.empty())
    return -1;

  char *end = nullptr;
  const unsigned long long value = std::strtoull(text.c_str(), &end, 0);
  if(end == text.c_str())
    return -1;
  // Asset GUID: 0x0580_XXXX_XXXX_XXXX; low 48 bits hold the graph index.
  const unsigned long long index = value & 0x0000FFFFFFFFFFFFULL;
  if(index > static_cast<unsigned long long>(INT_MAX))
    return -1;
  return static_cast<int>(index);
}

int ParseContainerItem(const std::string &key)
{
  char *end = nullptr;
  const long value = std::strtol(key.c_str(), &end, 10);
  if(end == key.c_str() || *end != '\0' || value < 0)
    return -1;
  return static_cast<int>(value);
}

bool ReadGzipFile(const std::string &path, std::string &out, std::string &error)
{
  gzFile file = gzopen(path.c_str(), "rb");
  if(!file)
  {
    error = "cannot open " + path;
    return false;
  }

  out.clear();
  char buffer[1 << 16];
  for(;;)
  {
    const int got = gzread(file, buffer, static_cast<unsigned>(sizeof(buffer)));
    if(got > 0)
    {
      out.append(buffer, static_cast<size_t>(got));
      continue;
    }
    if(got == 0)
      break;

    int zlibError = 0;
    const char *message = gzerror(file, &zlibError);
    error = "failed to read " + path + ": " + (message ? message : "zlib error");
    gzclose(file);
    return false;
  }

  gzclose(file);
  return true;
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

// =============================================================================
// STU schema (types.txt)
// =============================================================================

const stu::Schema &SchemaInstance()
{
  static const stu::Schema schema = [] {
    std::vector<std::string> candidates;
    for(const char *name : {"OV_STU_TYPES", "OV_TYPES_TXT"})
    {
      const std::string value = GetEnvironmentString(name);
      if(!value.empty())
        candidates.push_back(value);
    }
    candidates.push_back(
        "D:/Games/Overwatch.MULTi.1.74.0.0.104319-DevHackers/ORPHEUS/rust/crates/stu/data/types.txt");
    candidates.push_back("types.txt");
    candidates.push_back("stu/types.txt");
    candidates.push_back("data/types.txt");

    stu::Schema result;
    for(const std::string &candidate : candidates)
    {
      stu::Schema loaded = stu::FromFile(candidate);
      if(loaded.ok())
        return loaded;
      if(result.error.empty() || loaded.error.rfind("cannot open", 0) != std::string::npos)
        result = std::move(loaded);
    }
    return result;
  }();
  return schema;
}

// =============================================================================
// Node display names (data/statescript_node_names.txt)
// =============================================================================

std::string TrimWhitespace(const std::string &text)
{
  size_t begin = 0;
  while(begin < text.size() &&
        std::isspace(static_cast<unsigned char>(text[begin])))
    ++begin;
  size_t end = text.size();
  while(end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
    --end;
  return text.substr(begin, end - begin);
}

bool IsHashClassName(const std::string &className)
{
  if(className.size() != 12 || className.compare(0, 4, "STU_") != 0)
    return false;
  for(size_t i = 4; i < className.size(); ++i)
  {
    const char c = className[i];
    if(!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
      return false;
  }
  return true;
}

const std::unordered_map<std::string, std::string> &NodeNameMap()
{
  static const std::unordered_map<std::string, std::string> mapping = [] {
    std::unordered_map<std::string, std::string> result;
    std::vector<std::string> candidates;
    for(const char *name : {"OV_NODE_NAMES", "OV_NODE_NAMES_FILE"})
    {
      const std::string value = GetEnvironmentString(name);
      if(!value.empty())
        candidates.push_back(value);
    }
    candidates.push_back("D:/CODE/imgui_overlay/data/statescript_node_names.txt");
    candidates.push_back("data/statescript_node_names.txt");
    candidates.push_back("statescript_node_names.txt");
    candidates.push_back("stu/statescript_node_names.txt");

    for(const std::string &candidate : candidates)
    {
      std::ifstream input(candidate, std::ios::binary);
      if(!input.is_open())
        continue;

      result.clear();
      std::string line;
      while(std::getline(input, line))
      {
        if(!line.empty() && line.back() == '\r')
          line.pop_back();
        const std::string trimmed = TrimWhitespace(line);
        if(trimmed.empty() || trimmed[0] == '#')
          continue;

        size_t separator = trimmed.find('\t');
        if(separator == std::string::npos)
          separator = trimmed.find('=');
        if(separator == std::string::npos)
          separator = trimmed.find(' ');
        if(separator == std::string::npos)
          continue;

        const std::string className = TrimWhitespace(trimmed.substr(0, separator));
        const std::string kind = TrimWhitespace(trimmed.substr(separator + 1));
        if(!className.empty() && !kind.empty())
          result[className] = kind;
      }
      if(!result.empty())
        break;
    }
    return result;
  }();
  return mapping;
}

std::string DisplayNameForClass(const std::string &className)
{
  const auto &mapping = NodeNameMap();
  const auto it = mapping.find(className);
  return it == mapping.end() ? std::string() : it->second;
}

// =============================================================================
// Lightweight JSON text scanner (for lazy graph indexing)
// =============================================================================

void SkipWhitespace(const std::string &text, std::size_t &pos, std::size_t end)
{
  while(pos < end &&
        (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n'))
    ++pos;
}

void SkipJsonString(const std::string &text, std::size_t &pos, std::size_t end)
{
  if(pos >= end || text[pos] != '"')
    return;
  ++pos;
  while(pos < end)
  {
    const char c = text[pos++];
    if(c == '\\')
    {
      if(pos < end)
        ++pos;
    }
    else if(c == '"')
    {
      return;
    }
  }
}

void SkipJsonValue(const std::string &text, std::size_t &pos, std::size_t end)
{
  SkipWhitespace(text, pos, end);
  if(pos >= end)
    return;
  const char c = text[pos];
  if(c == '"')
  {
    SkipJsonString(text, pos, end);
    return;
  }
  if(c == '{' || c == '[')
  {
    char stack[256];
    int depth = 0;
    while(pos < end)
    {
      const char current = text[pos];
      if(current == '"')
      {
        SkipJsonString(text, pos, end);
        continue;
      }
      if(current == '{' || current == '[')
      {
        if(depth < static_cast<int>(sizeof(stack)))
          stack[depth] = current == '{' ? '}' : ']';
        ++depth;
        ++pos;
        continue;
      }
      if(current == '}' || current == ']')
      {
        if(depth > 0)
          --depth;
        ++pos;
        if(depth == 0)
          return;
        continue;
      }
      ++pos;
    }
    return;
  }
  while(pos < end)
  {
    const char current = text[pos];
    if(current == ',' || current == '}' || current == ']' || current == ' ' ||
       current == '\t' || current == '\r' || current == '\n')
      break;
    ++pos;
  }
}

template<typename Callback>
void ScanObjectMembers(const std::string &text, std::size_t begin, std::size_t end,
                       Callback callback)
{
  std::size_t pos = begin;
  SkipWhitespace(text, pos, end);
  if(pos >= end || text[pos] != '{')
    return;
  ++pos;

  for(;;)
  {
    SkipWhitespace(text, pos, end);
    if(pos >= end)
      return;
    if(text[pos] == '}')
      return;
    if(text[pos] == ',')
    {
      ++pos;
      continue;
    }
    if(text[pos] != '"')
    {
      ++pos;
      continue;
    }

    const std::size_t key_begin = pos;
    SkipJsonString(text, pos, end);
    const std::size_t key_end = pos;
    std::string key;
    try
    {
      key = Json::parse(text.begin() + static_cast<std::ptrdiff_t>(key_begin),
                        text.begin() + static_cast<std::ptrdiff_t>(key_end))
                .get<std::string>();
    }
    catch(const std::exception &)
    {
      return;
    }

    SkipWhitespace(text, pos, end);
    if(pos >= end || text[pos] != ':')
      return;
    ++pos;
    SkipWhitespace(text, pos, end);
    const std::size_t value_begin = pos;
    SkipJsonValue(text, pos, end);
    const std::size_t value_end = pos;
    callback(key, value_begin, value_end);
  }
}

void CollectGraphSpans(const std::string &text, std::size_t array_begin, std::size_t array_end,
                       std::vector<GraphSpan> &spans)
{
  std::size_t pos = array_begin;
  SkipWhitespace(text, pos, array_end);
  if(pos >= array_end || text[pos] != '[')
    return;
  ++pos;
  for(;;)
  {
    SkipWhitespace(text, pos, array_end);
    if(pos >= array_end)
      return;
    if(text[pos] == ']')
      return;
    if(text[pos] == ',')
    {
      ++pos;
      continue;
    }
    const std::size_t value_begin = pos;
    SkipJsonValue(text, pos, array_end);
    if(pos > value_begin)
      spans.push_back({value_begin, pos});
  }
}

bool ParseTopLevelInt(const std::string &text, std::size_t begin, std::size_t end,
                      const std::string &wanted, int &out)
{
  bool found = false;
  int value = 0;
  ScanObjectMembers(text, begin, end,
                    [&](const std::string &key, std::size_t vb, std::size_t ve) {
                      if(found || key != wanted)
                        return;
                      std::size_t p = vb;
                      SkipWhitespace(text, p, ve);
                      if(p >= ve)
                        return;
                      char *end_ptr = nullptr;
                      const std::string token = text.substr(p, ve - p);
                      const long long parsed = std::strtoll(token.c_str(), &end_ptr, 10);
                      if(end_ptr != token.c_str() && parsed >= INT_MIN && parsed <= INT_MAX)
                      {
                        value = static_cast<int>(parsed);
                        found = true;
                      }
                    });
  if(found)
    out = value;
  return found;
}

// =============================================================================
// Graph construction
// =============================================================================

struct DirectionUsage
{
  long long outgoing = 0;
  long long incoming = 0;
};

struct SocketBuild
{
  Pin pin;
  std::string rootField;
  int schema_direction = 0;    // 0 unknown, 1 input, 2 output
};

struct NodeBuild
{
  Node node;
  std::vector<SocketBuild> sockets;
  std::unordered_map<std::string, int> socketIndex;
};

struct RawLink
{
  int fromNode = -1;
  std::string fromPath;
  int targetItem = 0;
  std::string targetPath;
};

struct GraphBuild
{
  Graph graph;
  std::vector<NodeBuild> nodes;
  std::unordered_map<int, int> posToNode;
  std::vector<RawLink> rawLinks;
};

using ClassUsage = std::unordered_map<std::string, DirectionUsage>;
using FieldUsage = std::unordered_map<std::string, DirectionUsage>;

int SchemaSocketDirection(const stu::Schema &schema, const std::string &className)
{
  if(!schema.ok() || className.empty())
    return 0;
  const stu::ClassDef *cls = schema.ClassByName(className);
  if(!cls)
    return 0;
  if(schema.IsInputPlug(cls->hash))
    return 1;
  if(schema.IsOutputPlug(cls->hash))
    return 2;
  return 0;
}

void CollectSockets(const Json &value, const std::string &path, int nodeIndex, NodeBuild &node,
                    std::vector<RawLink> &rawLinks, const stu::Schema &schema)
{
  if(value.is_object())
  {
    const Json *links = Find(value, "links");
    if(links && links->is_array())
    {
      SocketBuild socket;
      socket.pin.field = path;
      socket.pin.label = FieldLabel(path);
      socket.pin.valueClass = ClassOf(value);
      socket.pin.flow = true;
      socket.pin.hasOutgoing = !links->empty();
      socket.rootField = RootField(path);
      socket.schema_direction = SchemaSocketDirection(schema, socket.pin.valueClass);

      const int socketIndex = static_cast<int>(node.sockets.size());
      node.sockets.push_back(std::move(socket));
      node.socketIndex.emplace(path, socketIndex);

      for(const Json &link : *links)
      {
        if(!link.is_array() || link.size() < 2)
          continue;
        const Json &targetItem = link[0];
        const Json &targetPath = link[1];
        if(!(targetItem.is_number_integer() || targetItem.is_number_unsigned()) ||
           !targetPath.is_string())
          continue;

        RawLink raw;
        raw.fromNode = nodeIndex;
        raw.fromPath = path;
        raw.targetItem = targetItem.is_number_unsigned()
                             ? static_cast<int>(targetItem.get<unsigned long long>())
                             : static_cast<int>(targetItem.get<long long>());
        raw.targetPath = targetPath.get<std::string>();
        rawLinks.push_back(std::move(raw));
      }
    }

    for(auto it = value.begin(); it != value.end(); ++it)
    {
      if(it.key() == "links")
        continue;
      const Json &child = it.value();
      if(!child.is_object() && !child.is_array())
        continue;

      std::string childPath = path.empty() ? it.key() : path + "." + it.key();
      CollectSockets(child, childPath, nodeIndex, node, rawLinks, schema);
    }
  }
  else if(value.is_array())
  {
    for(size_t index = 0; index < value.size(); ++index)
    {
      const Json &child = value[index];
      if(!child.is_object() && !child.is_array())
        continue;

      const std::string childPath = path + "[" + std::to_string(index) + "]";
      CollectSockets(child, childPath, nodeIndex, node, rawLinks, schema);
    }
  }
}

bool IsReadableFieldName(const std::string &field)
{
  if(field.size() <= 2 || field.compare(0, 2, "m_") != 0)
    return false;

  const std::string body = field.substr(2);
  if(body.size() == 8 &&
     std::all_of(body.begin(), body.end(),
                 [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }))
    return false;

  return true;
}

bool IsSkippedConfigField(const std::string &field)
{
  static const char *const kSkipped[] = {
      "m_stateGroup", "m_dataFlow", "m_teamColor", "m_transitionPlug",
  };
  for(const char *name : kSkipped)
    if(field == name)
      return true;
  return false;
}

Pin MakeConfigPin(const std::string &field, const Json &value)
{
  Pin pin;
  pin.field = field;
  pin.valueClass = ClassOf(value);
  const std::size_t valueLimit =
      pin.valueClass == "STU_919FD47C" || pin.valueClass == "STUConfigVarExpression" ||
              pin.valueClass == "STUConfigVarExpressionData"
          ? 4096
          : 256;
  pin.valueText = Trim(stu::FormatValue(value), valueLimit);
  pin.label = PrettyFieldName(field) + " = " + Trim(pin.valueText, 64);
  pin.input = true;
  pin.config = true;
  return pin;
}

bool IsKnownInputField(const std::string &rootField)
{
  return rootField == "m_beginPlug" || rootField == "m_inPlug" || rootField == "m_F198FD3A";
}

bool BuildGraph(const Json &graphJson, int arrayIndex, Graph &out, std::string &error)
{
  if(!graphJson.is_object())
  {
    error = "graph entry is not a JSON object";
    return false;
  }

  const stu::Schema &schema = SchemaInstance();
  GraphBuild gb;

  gb.graph.arrayIndex = arrayIndex;
  gb.graph.index = GetInt(graphJson, "index", -1);
  gb.graph.totalItems = GetInt(graphJson, "items");
  gb.graph.entryCount = ArraySize(graphJson, "entries");
  gb.graph.stateCount = ArraySize(graphJson, "states");
  gb.graph.remoteCount = ArraySize(graphJson, "remote");
  gb.graph.containerCount =
      Find(graphJson, "containers") && Find(graphJson, "containers")->is_object()
          ? static_cast<int>(Find(graphJson, "containers")->size())
          : 0;

  const Json *nodesJson = Find(graphJson, "nodes");
  if(nodesJson && nodesJson->is_array())
  {
    gb.nodes.reserve(nodesJson->size());

    for(const Json &nodeJson : *nodesJson)
    {
      NodeBuild node;
      if(nodeJson.is_object())
      {
        node.node.className = GetString(nodeJson, "class");
        node.node.displayName = DisplayNameForClass(node.node.className);
        node.node.title = node.node.className;
        if(IsHashClassName(node.node.className) && !node.node.displayName.empty())
          node.node.title += " \xC2\xB7 " + node.node.displayName;
        node.node.item = GetInt(nodeJson, "pos");
        node.node.uid = GetInt(nodeJson, "uid");
        node.node.rid = GetInt(nodeJson, "rid");
        node.node.stateIndex = GetInt(nodeJson, "state", -1);
        node.node.remoteIndex = GetInt(nodeJson, "remote", -1);
        node.node.clientOnly = GetInt(nodeJson, "client_only") != 0;
        node.node.serverOnly = GetInt(nodeJson, "server_only") != 0;

        const Json *fields = Find(nodeJson, "fields");
        if(fields && fields->is_object())
        {
          if(const Json *container = Find(*fields, "m_0B1AA8CA");
             container && container->is_object())
            node.node.container = GetInt(*container, "item", -1);

          const int nodeIndex = static_cast<int>(gb.nodes.size());

          for(auto it = fields->begin(); it != fields->end(); ++it)
          {
            const std::string &fieldName = it.key();
            const Json &fieldValue = it.value();

            const size_t socketsBefore = node.sockets.size();
            CollectSockets(fieldValue, fieldName, nodeIndex, node, gb.rawLinks, schema);
            const bool hasSockets = node.sockets.size() > socketsBefore;

            if(!hasSockets && !fieldValue.is_null() && IsReadableFieldName(fieldName) &&
               !IsSkippedConfigField(fieldName))
              node.node.inputs.push_back(MakeConfigPin(fieldName, fieldValue));
          }
        }
      }

      const int nodeIndex = static_cast<int>(gb.nodes.size());
      gb.posToNode[node.node.item] = nodeIndex;
      gb.graph.socketCount += static_cast<int>(node.sockets.size());
      gb.nodes.push_back(std::move(node));
    }
  }

  if(const Json *containers = Find(graphJson, "containers"); containers && containers->is_object())
  {
    std::unordered_map<int, int> itemToContainer;
    for(auto it = containers->begin(); it != containers->end(); ++it)
    {
      const int item = ParseContainerItem(it.key());
      if(item < 0)
        continue;

      Container container;
      container.item = item;
      container.className = GetString(it.value(), "class");
      itemToContainer.emplace(item, static_cast<int>(gb.graph.containers.size()));
      gb.graph.containers.push_back(std::move(container));
    }

    for(int index = 0; index < static_cast<int>(gb.nodes.size()); ++index)
    {
      const int containerItem = gb.nodes[index].node.container;
      if(containerItem < 0)
        continue;
      const auto it = itemToContainer.find(containerItem);
      if(it != itemToContainer.end())
        gb.graph.containers[it->second].members.push_back(index);
    }
  }

  // Resolve links and collect per-graph fallback direction stats.
  ClassUsage classUsage;
  FieldUsage fieldUsage;

  for(const RawLink &raw : gb.rawLinks)
  {
    const auto targetNodeIt = gb.posToNode.find(raw.targetItem);
    if(raw.fromNode < 0 || raw.fromNode >= static_cast<int>(gb.nodes.size()) ||
       targetNodeIt == gb.posToNode.end())
    {
      ++gb.graph.invalidLinkCount;
      continue;
    }

    NodeBuild &targetNode = gb.nodes[targetNodeIt->second];
    const auto targetSocketIt = targetNode.socketIndex.find(raw.targetPath);
    NodeBuild &sourceNode = gb.nodes[raw.fromNode];
    const auto sourceSocketIt = sourceNode.socketIndex.find(raw.fromPath);

    if(targetSocketIt == targetNode.socketIndex.end() ||
       sourceSocketIt == sourceNode.socketIndex.end())
    {
      ++gb.graph.invalidLinkCount;
      continue;
    }

    SocketBuild &sourceSocket = sourceNode.sockets[sourceSocketIt->second];
    SocketBuild &targetSocket = targetNode.sockets[targetSocketIt->second];

    sourceSocket.pin.hasOutgoing = true;
    targetSocket.pin.hasIncoming = true;

    Link link;
    link.fromNode = raw.fromNode;
    link.fromField = raw.fromPath;
    link.toNode = targetNodeIt->second;
    link.toField = raw.targetPath;
    gb.graph.links.push_back(std::move(link));

    classUsage[sourceSocket.pin.valueClass].outgoing++;
    classUsage[targetSocket.pin.valueClass].incoming++;
    fieldUsage[sourceSocket.rootField].outgoing++;
    fieldUsage[targetSocket.rootField].incoming++;
  }

  // Finalize input/output sides for every node's sockets.
  gb.graph.nodes.reserve(gb.nodes.size());

  for(NodeBuild &nodeBuild : gb.nodes)
  {
    std::vector<Pin> configInputs = std::move(nodeBuild.node.inputs);
    std::vector<Pin> socketInputs;
    std::vector<Pin> socketOutputs;

    for(SocketBuild &socketBuild : nodeBuild.sockets)
    {
      Pin pin = socketBuild.pin;
      bool input = false;
      bool output = false;

      if(socketBuild.schema_direction == 1)
      {
        input = true;
      }
      else if(socketBuild.schema_direction == 2)
      {
        output = true;
      }
      else
      {
        // Fallback only when the schema did not identify the plug class.
        input = pin.hasIncoming;
        output = pin.hasOutgoing;

        if(!input && !output)
        {
          if(const auto usage = classUsage.find(pin.valueClass); usage != classUsage.end())
          {
            if(usage->second.outgoing > 0 && usage->second.incoming == 0)
              output = true;
            else if(usage->second.incoming > 0 && usage->second.outgoing == 0)
              input = true;
          }
        }

        if(!input && !output)
        {
          if(const auto usage = fieldUsage.find(socketBuild.rootField);
             usage != fieldUsage.end())
          {
            if(usage->second.outgoing > 0 && usage->second.incoming == 0)
              output = true;
            else if(usage->second.incoming > 0 && usage->second.outgoing == 0)
              input = true;
          }
        }

        if(!input && !output)
        {
          if(IsKnownInputField(socketBuild.rootField))
            input = true;
          else
            output = true;
        }
      }

      pin.input = input;
      pin.output = output;

      if(input)
        socketInputs.push_back(pin);
      if(output)
        socketOutputs.push_back(pin);
    }

    auto rank = [](const Pin &a, const Pin &b)
    {
      const int left = SocketRank(a.field);
      const int right = SocketRank(b.field);
      return left < right;
    };
    std::stable_sort(socketInputs.begin(), socketInputs.end(), rank);
    std::stable_sort(socketOutputs.begin(), socketOutputs.end(), rank);

    std::vector<Pin> finalInputs;
    finalInputs.reserve(socketInputs.size() + configInputs.size());
    for(Pin &pin : socketInputs)
      finalInputs.push_back(std::move(pin));
    for(Pin &pin : configInputs)
      finalInputs.push_back(std::move(pin));

    nodeBuild.node.inputs = std::move(finalInputs);
    nodeBuild.node.outputs = std::move(socketOutputs);
    gb.graph.nodes.push_back(std::move(nodeBuild.node));
  }

  out = std::move(gb.graph);
  return true;
}

bool ParseGraphSpan(const std::string &text, const GraphSpan &span, Json &out,
                    std::string &error)
{
  if(span.begin >= span.end || span.end > text.size())
  {
    error = "invalid graph source span";
    return false;
  }
  try
  {
    out = Json::parse(text.begin() + static_cast<std::ptrdiff_t>(span.begin),
                      text.begin() + static_cast<std::ptrdiff_t>(span.end));
  }
  catch(const std::exception &exception)
  {
    error = exception.what();
    return false;
  }
  return true;
}

}    // namespace

// =============================================================================
// Public loader
// =============================================================================

bool LoadDatabase(const std::string &path, Database &out)
{
  Database database;
  database.path = path;

  std::string text;
  if(!ReadGzipFile(path, text, database.error))
  {
    out = std::move(database);
    return false;
  }

  std::size_t graphs_begin = 0, graphs_end = 0;
  bool has_graphs = false;
  std::size_t roots_begin = 0, roots_end = 0;
  bool has_roots = false;
  std::size_t scripts_begin = 0, scripts_end = 0;
  bool has_scripts = false;

  ScanObjectMembers(text, 0, text.size(),
                    [&](const std::string &key, std::size_t vb, std::size_t ve) {
                      if(key == "graphs")
                      {
                        graphs_begin = vb;
                        graphs_end = ve;
                        has_graphs = true;
                      }
                      else if(key == "roots")
                      {
                        roots_begin = vb;
                        roots_end = ve;
                        has_roots = true;
                      }
                      else if(key == "mode_scripts")
                      {
                        scripts_begin = vb;
                        scripts_end = ve;
                        has_scripts = true;
                      }
                    });

  if(!has_graphs)
  {
    database.error = "missing 'graphs' array";
    out = std::move(database);
    return false;
  }

  std::size_t check = graphs_begin;
  SkipWhitespace(text, check, graphs_end);
  if(check >= graphs_end || text[check] != '[')
  {
    database.error = "'graphs' is not an array";
    out = std::move(database);
    return false;
  }

  CollectGraphSpans(text, graphs_begin, graphs_end, database.spans);

  std::unordered_set<int> rootIds;
  if(has_roots)
  {
    try
    {
      const Json roots = Json::parse(text.begin() + static_cast<std::ptrdiff_t>(roots_begin),
                                     text.begin() + static_cast<std::ptrdiff_t>(roots_end));
      if(const Json *rootGraphs = Find(roots, "graphs"); rootGraphs && rootGraphs->is_array())
      {
        for(const Json &value : *rootGraphs)
        {
          if(value.is_number_integer())
            rootIds.insert(static_cast<int>(value.get<long long>()));
          else if(value.is_number_unsigned())
            rootIds.insert(static_cast<int>(value.get<unsigned long long>()));
        }
      }
    }
    catch(const std::exception &)
    {
      // roots metadata is optional for the viewer.
    }
  }

  std::unordered_map<int, std::vector<std::string>> modeScriptRefs;
  if(has_scripts)
  {
    try
    {
      const Json scripts = Json::parse(text.begin() + static_cast<std::ptrdiff_t>(scripts_begin),
                                       text.begin() + static_cast<std::ptrdiff_t>(scripts_end));
      if(scripts.is_object())
      {
        database.modeScriptCount = static_cast<int>(scripts.size());
        for(auto script = scripts.begin(); script != scripts.end(); ++script)
        {
          if(!script.value().is_object())
            continue;
          for(const char *key : {"graph", "shared_graph"})
          {
            if(const Json *reference = Find(script.value(), key);
               reference && reference->is_string())
            {
              const int graphId = DecodeGraphRef(reference->get<std::string>());
              if(graphId < 0)
                continue;
              std::vector<std::string> &refs = modeScriptRefs[graphId];
              if(std::find(refs.begin(), refs.end(), script.key()) == refs.end())
                refs.push_back(script.key());
            }
          }
        }
      }
    }
    catch(const std::exception &)
    {
      // mode_scripts metadata is optional for the viewer.
    }
  }

  database.graphs.resize(database.spans.size());
  for(std::size_t i = 0; i < database.spans.size(); ++i)
  {
    Graph &graph = database.graphs[i];
    graph.arrayIndex = static_cast<int>(i);
    int index = -1;
    if(ParseTopLevelInt(text, database.spans[i].begin, database.spans[i].end, "index", index))
      graph.index = index;
    graph.isRoot = rootIds.find(graph.index) != rootIds.end();
    if(const auto modes = modeScriptRefs.find(graph.index); modes != modeScriptRefs.end())
      graph.modeScripts = modes->second;
  }

  const stu::Schema &schema = SchemaInstance();
  database.schemaLoaded = schema.ok();
  database.schemaError = schema.error;

  database.graphCount = static_cast<int>(database.graphs.size());
  database.rootCount = static_cast<int>(rootIds.size());
  database.source = std::move(text);
  database.loaded = true;
  database.error.clear();
  out = std::move(database);
  return true;
}

bool EnsureGraphLoaded(Database &database, int arrayIndex)
{
  if(!database.loaded || arrayIndex < 0 ||
     arrayIndex >= static_cast<int>(database.graphs.size()))
  {
    database.error = "graph index out of range";
    return false;
  }
  if(arrayIndex >= static_cast<int>(database.spans.size()))
  {
    database.error = "graph source span missing";
    return false;
  }

  Graph &graph = database.graphs[static_cast<std::size_t>(arrayIndex)];
  if(graph.loaded)
    return true;
  if(!graph.error.empty())
  {
    database.error = graph.error;
    return false;
  }

  Json graphJson;
  std::string parse_error;
  if(!ParseGraphSpan(database.source, database.spans[static_cast<std::size_t>(arrayIndex)],
                     graphJson, parse_error))
  {
    graph.error = "failed to parse graph " + std::to_string(arrayIndex) + ": " + parse_error;
    database.error = graph.error;
    return false;
  }

  // Keep the metadata computed while indexing (root/modeScripts) and allow
  // BuildGraph to fill index/counts/nodes.
  const bool wasRoot = graph.isRoot;
  std::vector<std::string> modes = std::move(graph.modeScripts);
  Graph built;
  std::string build_error;
  if(!BuildGraph(graphJson, arrayIndex, built, build_error))
  {
    graph.error = "failed to build graph " + std::to_string(arrayIndex) + ": " + build_error;
    database.error = graph.error;
    return false;
  }
  built.isRoot = wasRoot;
  built.modeScripts = std::move(modes);
  built.loaded = true;
  built.error.clear();
  database.error.clear();

  database.totalNodes += static_cast<int>(built.nodes.size());
  database.totalSockets += built.socketCount;
  database.totalLinks += static_cast<int>(built.links.size());
  ++database.loadedGraphCount;

  graph = std::move(built);
  return true;
}

}    // namespace statescript
