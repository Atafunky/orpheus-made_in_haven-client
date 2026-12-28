#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace debug_client
{
struct ScriptActiveState
{
  std::uint32_t raw = 0;
  std::string kind;
  std::uint32_t activation = 0;
  std::uint64_t startMs = 0;
};

struct ScriptVariable
{
  std::uint32_t id = 0;
  std::string value;
  bool resolved = false;
};

struct ScriptInstance
{
  std::uint32_t id = 0, graph = 0;
  std::optional<std::uint32_t> parentInstance, parentState;
  std::vector<ScriptActiveState> activeStates;
  std::vector<ScriptVariable> variables;
  bool statesTruncated = false, variablesTruncated = false;
};

struct ScriptNodeObservation
{
  std::uint32_t graph = 0, node = 0;
  bool clientScopeSkipped = false;
};

struct ScriptNodeExecution
{
  std::uint64_t sequence = 0, atMs = 0;
  std::uint32_t instance = 0, graph = 0, node = 0;
};

struct PlayerScript
{
  std::uint64_t entity = 0, nowMs = 0;
  std::vector<ScriptInstance> instances;
  std::vector<ScriptNodeObservation> observations;
  std::vector<ScriptNodeExecution> executions;
  std::vector<ScriptVariable> variables;
  bool observationsTruncated = false, instancesTruncated = false, variablesTruncated = false;
};
} // namespace debug_client
