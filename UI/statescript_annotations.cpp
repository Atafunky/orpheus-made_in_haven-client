#include "UI/statescript_annotations.hpp"

#include <json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <vector>

namespace statescript_annotations
{
namespace
{
std::uint64_t NodeKey(std::uint32_t graph, std::uint32_t item)
{
  return (static_cast<std::uint64_t>(graph) << 32) | item;
}

bool HexDecode(const std::string &value, std::string &out)
{
  if(value.size() % 2 != 0) return false;
  out.clear();
  out.reserve(value.size() / 2);
  for(std::size_t i = 0; i < value.size(); i += 2)
  {
    unsigned int byte = 0;
    const auto result = std::from_chars(value.data() + i, value.data() + i + 2, byte, 16);
    if(result.ec != std::errc{} || result.ptr != value.data() + i + 2) return false;
    out.push_back(static_cast<char>(byte));
  }
  return true;
}
}

std::size_t VariableKeyHash::operator()(const VariableKey &key) const noexcept
{
  std::size_t value = (static_cast<std::size_t>(key.graph) << 32) ^ key.id;
  value ^= static_cast<std::size_t>(key.scope) * 0x9E3779B9u;
  return value;
}

bool Store::Load(const std::filesystem::path &path)
{
  path_ = path;
  nodeNames_.clear();
  variableNames_.clear();
  error_.clear();
  writable_ = false;
  auto fail = [this](const char *message) {
    nodeNames_.clear();
    variableNames_.clear();
    error_ = message;
    return false;
  };
  std::error_code ec;
  if(std::filesystem::exists(path, ec))
  {
    try
    {
      std::ifstream input(path, std::ios::binary);
      if(!input) return fail("Unable to read annotation JSON");
      const auto data = nlohmann::json::parse(input);
      if(data.at("version") != 1 || !data.at("nodes").is_array() ||
         !data.at("variables").is_array())
        return fail("Unsupported annotation JSON format");
      const auto id = [](const nlohmann::json &entry, const char *field) {
        const auto &value = entry.at(field);
        if(!value.is_number_integer() || value < 0 || value > UINT32_MAX)
          throw std::runtime_error("Invalid annotation ID");
        return value.get<std::uint32_t>();
      };
      for(const auto &entry : data.at("nodes"))
        nodeNames_.insert_or_assign(NodeKey(id(entry, "graph"), id(entry, "node")),
                                    entry.at("name").get<std::string>());
      for(const auto &entry : data.at("variables"))
      {
        const auto scope = entry.at("scope").get<std::string>();
        if(scope != "entity" && scope != "instance")
          return fail("Invalid annotation variable scope");
        const VariableKey key{id(entry, "graph"), scope == "entity" ? VariableScope::Entity :
                              VariableScope::Instance, id(entry, "variable")};
        variableNames_.insert_or_assign(key, entry.at("name").get<std::string>());
      }
    }
    catch(const std::exception &)
    {
      return fail("Invalid annotation JSON. Restore or repair the file before saving.");
    }
    writable_ = true;
    return true;
  }
  if(ec) return fail("Unable to access annotation JSON");
  auto legacy = path;
  legacy.replace_extension(L".txt");
  if(!std::filesystem::exists(legacy, ec))
  {
    if(ec) return fail("Unable to access legacy annotation file");
    writable_ = true;
    return true;
  }
  std::ifstream input(legacy, std::ios::binary);
  if(!input) return fail("Unable to read legacy annotation file");
  std::string line;
  while(std::getline(input, line))
  {
    if(line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    char kind = 0;
    unsigned int graph = 0, id = 0, scope = 0, instance = 0;
    std::string encoded;
    if(!(fields >> kind >> std::hex >> graph)) continue;
    if(kind == 'N')
    {
      if(!(fields >> id >> encoded)) continue;
      std::string name;
      if(graph <= UINT32_MAX && id <= UINT32_MAX && HexDecode(encoded, name) && !name.empty())
        nodeNames_[NodeKey(graph, id)] = std::move(name);
    }
    else if(kind == 'V')
    {
      if(!(fields >> scope >> instance >> id >> encoded)) continue;
      std::string name;
      if(graph <= UINT32_MAX && scope <= 1 && instance <= UINT32_MAX && id <= UINT32_MAX &&
         HexDecode(encoded, name) && !name.empty())
      {
        const VariableKey key{graph, static_cast<VariableScope>(scope), id};
        // Old files may contain several runtime instances for one graph variable.
        // Use the first legacy name unless there is an explicit instance-free entry.
        if(instance == 0) variableNames_.insert_or_assign(key, std::move(name));
        else variableNames_.try_emplace(key, std::move(name));
      }
    }
  }
  if(input.bad()) return fail("Unable to read legacy annotation file");
  writable_ = true;
  return true;
}

bool Store::SetNodeName(std::uint32_t graph, std::uint32_t item, std::string name)
{
  const auto key = NodeKey(graph, item);
  auto previous = nodeNames_.extract(key);
  if(!name.empty()) nodeNames_.emplace(key, std::move(name));
  if(Save()) return true;
  nodeNames_.erase(key);
  if(!previous.empty()) nodeNames_.insert(std::move(previous));
  return false;
}

bool Store::SetVariableName(VariableKey key, std::string name)
{
  auto previous = variableNames_.extract(key);
  if(!name.empty()) variableNames_.emplace(key, std::move(name));
  if(Save()) return true;
  variableNames_.erase(key);
  if(!previous.empty()) variableNames_.insert(std::move(previous));
  return false;
}

const std::string *Store::NodeName(std::uint32_t graph, std::uint32_t item) const
{
  const auto it = nodeNames_.find(NodeKey(graph, item));
  return it == nodeNames_.end() ? nullptr : &it->second;
}

const std::string *Store::VariableName(VariableKey key) const
{
  const auto it = variableNames_.find(key);
  return it == variableNames_.end() ? nullptr : &it->second;
}

bool Store::Save()
{
  if(!writable_)
  {
    if(error_.empty()) error_ = "Annotation storage is unavailable";
    return false;
  }
  using Json = nlohmann::json;
  Json data = {{"version", 1}, {"nodes", Json::array()}, {"variables", Json::array()}};
  std::vector<std::uint64_t> nodes;
  for(const auto &[key, name] : nodeNames_) nodes.push_back(key);
  std::sort(nodes.begin(), nodes.end());
  for(const auto key : nodes)
    data["nodes"].push_back({{"graph", static_cast<std::uint32_t>(key >> 32)},
                             {"node", static_cast<std::uint32_t>(key)}, {"name", nodeNames_.at(key)}});
  std::vector<VariableKey> variables;
  for(const auto &[key, name] : variableNames_) variables.push_back(key);
  std::sort(variables.begin(), variables.end(), [](const auto &a, const auto &b) {
    return std::tie(a.graph, a.scope, a.id) < std::tie(b.graph, b.scope, b.id);
  });
  for(const auto &key : variables)
    data["variables"].push_back({{"graph", key.graph}, {"variable", key.id},
                                {"scope", key.scope == VariableScope::Entity ? "entity" : "instance"},
                                {"name", variableNames_.at(key)}});
  std::string contents;
  try { contents = data.dump(2); }
  catch(const std::exception &) { error_ = "Annotation name must contain valid UTF-8"; return false; }
  auto temporary = path_;
  temporary += L".tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if(!output) { error_ = "Unable to create annotation file"; return false; }
  output << contents << '\n';
  output.close();
  if(!output) { error_ = "Unable to write annotation file"; return false; }
  std::error_code ec;
  std::filesystem::rename(temporary, path_, ec);
  if(ec)
  {
    error_ = "Unable to replace annotation file: " + ec.message();
    std::filesystem::remove(temporary, ec);
    return false;
  }
  error_.clear();
  return true;
}
} // namespace statescript_annotations
