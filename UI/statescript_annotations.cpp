#include "UI/statescript_annotations.hpp"

#include <charconv>
#include <fstream>
#include <sstream>
#include <system_error>

namespace statescript_annotations
{
namespace
{
std::uint64_t NodeKey(std::uint32_t graph, std::uint32_t item)
{
  return (static_cast<std::uint64_t>(graph) << 32) | item;
}

std::string HexEncode(const std::string &value)
{
  static constexpr char digits[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(value.size() * 2);
  for(unsigned char c : value)
  {
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 15]);
  }
  return out;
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
  value ^= static_cast<std::size_t>(key.instance) * 0x85EBCA6Bu;
  return value;
}

bool Store::Load(const std::filesystem::path &path)
{
  path_ = path;
  nodeNames_.clear();
  variableNames_.clear();
  error_.clear();
  std::ifstream input(path, std::ios::binary);
  if(!input)
  {
    std::error_code ec;
    if(!std::filesystem::exists(path, ec) && !ec) return true;
    error_ = "Unable to read annotation file";
    return false;
  }
  std::string line;
  std::size_t lineNumber = 0;
  while(std::getline(input, line))
  {
    ++lineNumber;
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
        variableNames_[VariableKey{graph, static_cast<VariableScope>(scope), instance, id}] = std::move(name);
    }
    (void)lineNumber;
  }
  return true;
}

bool Store::SetNodeName(std::uint32_t graph, std::uint32_t item, std::string name)
{
  const auto key = NodeKey(graph, item);
  if(name.empty()) nodeNames_.erase(key); else nodeNames_[key] = std::move(name);
  return Save();
}

bool Store::SetVariableName(VariableKey key, std::string name)
{
  if(name.empty()) variableNames_.erase(key); else variableNames_[key] = std::move(name);
  return Save();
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
  if(path_.empty()) { error_ = "Annotation path is empty"; return false; }
  const auto temporary = path_.wstring() + L".tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if(!output) { error_ = "Unable to create annotation file"; return false; }
  output << "# StateScript annotations v1\n";
  for(const auto &[key, name] : nodeNames_)
    output << "N " << std::hex << static_cast<std::uint32_t>(key >> 32) << ' '
           << static_cast<std::uint32_t>(key) << ' ' << HexEncode(name) << '\n';
  for(const auto &[key, name] : variableNames_)
    output << "V " << std::hex << key.graph << ' ' << static_cast<unsigned int>(key.scope) << ' '
           << key.instance << ' ' << key.id << ' ' << HexEncode(name) << '\n';
  output.close();
  if(!output) { error_ = "Unable to write annotation file"; return false; }
  std::error_code ec;
  std::filesystem::rename(temporary, path_, ec);
  if(ec)
  {
    std::filesystem::remove(path_, ec);
    ec.clear();
    std::filesystem::rename(temporary, path_, ec);
  }
  if(ec) { error_ = "Unable to replace annotation file"; return false; }
  error_.clear();
  return true;
}
} // namespace statescript_annotations
