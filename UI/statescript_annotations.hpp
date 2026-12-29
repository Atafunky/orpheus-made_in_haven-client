#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace statescript_annotations
{
enum class VariableScope { Entity, Instance };

struct VariableKey
{
  std::uint32_t graph = 0;
  VariableScope scope = VariableScope::Entity;
  std::uint32_t instance = 0;
  std::uint32_t id = 0;

  bool operator==(const VariableKey &) const = default;
};

struct VariableKeyHash
{
  std::size_t operator()(const VariableKey &key) const noexcept;
};

class Store
{
public:
  bool Load(const std::filesystem::path &path);
  bool SetNodeName(std::uint32_t graph, std::uint32_t item, std::string name);
  bool SetVariableName(VariableKey key, std::string name);
  const std::string *NodeName(std::uint32_t graph, std::uint32_t item) const;
  const std::string *VariableName(VariableKey key) const;
  const std::string &error() const { return error_; }

private:
  bool Save();
  std::filesystem::path path_;
  std::unordered_map<std::uint64_t, std::string> nodeNames_;
  std::unordered_map<VariableKey, std::string, VariableKeyHash> variableNames_;
  std::string error_;
};
} // namespace statescript_annotations
