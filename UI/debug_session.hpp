#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace statescript
{
// Runtime overlay state is separate from the immutable graph definition. A
// graph may have many live instances, including instances in different rooms.
struct RuntimeNodeState
{
  std::uint32_t activationCount = 0;
  std::uint64_t lastTick = 0;
  bool active = false;
};

struct ScriptInstanceKey
{
  std::uint64_t targetId = 0;
  std::uint64_t instanceId = 0;

  bool operator==(const ScriptInstanceKey &other) const
  {
    return targetId == other.targetId && instanceId == other.instanceId;
  }
};

struct ScriptInstanceKeyHash
{
  std::size_t operator()(const ScriptInstanceKey &key) const
  {
    const auto mix = key.targetId ^ (key.instanceId + 0x9e3779b97f4a7c15ULL +
                                     (key.targetId << 6) + (key.targetId >> 2));
    return static_cast<std::size_t>(mix ^ (mix >> 32));
  }
};

class DebugSession
{
public:
  void SelectTarget(std::uint64_t targetId) { selectedTargetId_ = targetId; }
  std::uint64_t selected_target() const { return selectedTargetId_; }

  void SelectInstance(std::uint64_t instanceId) { selectedInstanceId_ = instanceId; }
  std::uint64_t selected_instance() const { return selectedInstanceId_; }

  RuntimeNodeState &Node(std::uint64_t targetId, std::uint64_t instanceId, int nodeItem)
  {
    return states_[ScriptInstanceKey{targetId, instanceId}][nodeItem];
  }

  const std::unordered_map<int, RuntimeNodeState> *FindInstance(
      std::uint64_t targetId, std::uint64_t instanceId) const
  {
    const auto it = states_.find(ScriptInstanceKey{targetId, instanceId});
    return it == states_.end() ? nullptr : &it->second;
  }

  const RuntimeNodeState *FindNode(std::uint64_t targetId, std::uint64_t instanceId,
                                   int nodeItem) const
  {
    const auto *instance = FindInstance(targetId, instanceId);
    if(!instance)
      return nullptr;
    const auto it = instance->find(nodeItem);
    return it == instance->end() ? nullptr : &it->second;
  }

  void ClearTarget(std::uint64_t targetId)
  {
    for(auto it = states_.begin(); it != states_.end();)
    {
      if(it->first.targetId == targetId)
        it = states_.erase(it);
      else
        ++it;
    }
    if(selectedTargetId_ == targetId)
    {
      selectedTargetId_ = 0;
      selectedInstanceId_ = 0;
    }
  }

private:
  std::uint64_t selectedTargetId_ = 0;
  std::uint64_t selectedInstanceId_ = 0;
  std::unordered_map<ScriptInstanceKey, std::unordered_map<int, RuntimeNodeState>,
                     ScriptInstanceKeyHash>
      states_;
};
} // namespace statescript
