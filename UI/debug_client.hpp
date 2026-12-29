#pragma once

#include "remote_debugger.pb.h"
#include "UI/debug_snapshot.hpp"
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace debug_client
{
namespace proto = ::orpheus::debugger::v1;

struct Room { std::string id, name, status; int players = 0; };
struct Match { std::string id, name, map; };
struct Actor {
  std::uint64_t entity = 0;
  bool isPlayer = false;
  int team = 0;
  bool alive = false;
  std::optional<float> health, maxHealth;
  float x = 0, y = 0, z = 0;
};
struct WorldEntity {
  std::uint32_t entity = 0, owner = 0, team = 0;
  std::uint64_t definition = 0;
  std::string name, kind;
  std::optional<std::uint32_t> parent;
  std::optional<float> health, maxHealth;
  float x = 0, y = 0, z = 0;
};
struct MatchDetail {
  std::string id;
  std::uint32_t tick = 0;
  bool truncated = false;
  std::vector<Actor> actors;
  bool entitiesOnly = false;
  std::vector<WorldEntity> entities;
};
class Client
{
public:
  Client();
  ~Client();
  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;
  bool Connect(const std::string &host, std::uint16_t port);
  void Disconnect();
  bool SubscribeLobby();
  bool SubscribeMatches();
  bool SubscribeMatch(std::string id, bool entitiesOnly = false);
  bool supports_entities() const { return supportsEntities_; }
  bool SubscribePlayerScript(std::string matchId, std::uint64_t entity);
  using MatchObserver = void (*)(const MatchDetail &);
  void Pump(MatchObserver onMatch = nullptr);
  bool RequestMatchSample();
  bool connected() const { return connected_; }
  const std::string &status() const { return status_; }
  const std::string &build() const { return build_; }
  int lobby_players() const { return lobbyPlayers_; }
  const std::vector<Room> &rooms() const { return rooms_; }
  const std::vector<Match> &matches() const { return matches_; }
  bool matches_truncated() const { return matchesTruncated_; }
  bool supports_detail() const { return supportsDetail_; }
  bool supports_script_inspection() const { return supportsScriptInspection_; }
  const std::optional<MatchDetail> &detail() const { return detail_; }
  const std::optional<PlayerScript> &player_script() const { return playerScript_; }
  std::uint64_t script_revision() const { return scriptRevision_; }

private:
  enum class Subscription { None, Lobby, Matches, Match, PlayerScript };
  static std::uintptr_t invalid_socket();
  bool SendFrame(const proto::Frame &frame);
  bool ReadAvailable();
  void Apply(const proto::Frame &frame, MatchObserver onMatch);
  void Fail(const char *message);
  std::uintptr_t socket_ = invalid_socket();
  bool connected_ = false;
  Subscription subscription_ = Subscription::None;
  std::string subscriptionMatchId_;
  std::uint64_t subscriptionEntity_ = 0;
  std::string status_ = "Disconnected", build_;
  int lobbyPlayers_ = 0;
  std::vector<Room> rooms_;
  std::vector<Match> matches_;
  bool matchesTruncated_ = false, supportsDetail_ = false, supportsScriptInspection_ = false;
  std::optional<MatchDetail> detail_;
  bool supportsEntities_ = false, entitiesOnly_ = false;
  bool samplePending_ = false;
  std::chrono::steady_clock::time_point nextSample_{};
  std::optional<PlayerScript> playerScript_;
  std::uint64_t scriptRevision_ = 0;
  std::vector<char> receiveBuffer_;
  std::deque<proto::Frame> receiveQueue_;
};
} // namespace debug_client
