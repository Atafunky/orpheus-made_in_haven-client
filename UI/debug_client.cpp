#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "UI/debug_client.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <array>
#include <algorithm>
#include <string>

namespace debug_client
{
namespace proto = ::orpheus::debugger::v1;
using Socket = SOCKET;
namespace {
constexpr std::uint32_t kProtocolVersion = 2;
constexpr std::size_t kMaxFrameBytes = 64 * 1024;
struct WinsockLifetime {
  WinsockLifetime() { WSADATA data{}; ready = WSAStartup(MAKEWORD(2, 2), &data) == 0; }
  ~WinsockLifetime() { if(ready) WSACleanup(); }
  bool ready = false;
};
WinsockLifetime &winsock() { static WinsockLifetime instance; return instance; }
std::string error_text(int code = WSAGetLastError()) { return "Winsock error " + std::to_string(code); }
bool receive_all(Socket socket, char *data, int size) {
  while(size > 0) { const int n = recv(socket, data, size, 0); if(n <= 0) return false; data += n; size -= n; }
  return true;
}
bool read_blocking(Socket socket, proto::Frame &frame) {
  std::array<char, 4> prefix{};
  if(!receive_all(socket, prefix.data(), 4)) return false;
  const auto byte = [](char v) { return static_cast<std::uint32_t>(static_cast<unsigned char>(v)); };
  const auto size = (byte(prefix[0]) << 24) | (byte(prefix[1]) << 16) | (byte(prefix[2]) << 8) | byte(prefix[3]);
  if(!size || size > kMaxFrameBytes) return false;
  std::string payload(size, '\0');
  return receive_all(socket, payload.data(), static_cast<int>(size)) &&
         frame.ParseFromArray(payload.data(), static_cast<int>(size));
}
} // namespace

std::uintptr_t Client::invalid_socket() { return static_cast<std::uintptr_t>(INVALID_SOCKET); }
Client::Client() { (void)winsock(); }
Client::~Client() { Disconnect(); }

void Client::Disconnect() {
  if(socket_ != invalid_socket()) {
    const auto socket = static_cast<Socket>(socket_);
    if(connected_) { proto::Frame frame; frame.mutable_disconnect(); (void)SendFrame(frame); }
    connected_ = false;
    shutdown(socket, SD_BOTH); closesocket(socket); socket_ = invalid_socket();
  }
  connected_ = false; status_ = "Disconnected"; build_.clear(); lobbyPlayers_ = 0;
  rooms_.clear(); matches_.clear(); matchesTruncated_ = false; supportsDetail_ = false; supportsScriptInspection_ = false;
  subscription_ = Subscription::None;
  supportsEntities_ = entitiesOnly_ = false;
  subscriptionMatchId_.clear();
  subscriptionEntity_ = 0;
  detail_.reset(); playerScript_.reset(); scriptRevision_ = 0;
  receiveBuffer_.clear(); receiveQueue_.clear();
}

bool Client::Connect(const std::string &host, std::uint16_t port) {
  Disconnect();
  if(!winsock().ready) { status_ = "Winsock initialization failed"; return false; }
  addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM; hints.ai_protocol = IPPROTO_TCP;
  addrinfo *resolved = nullptr;
  const auto service = std::to_string(port);
  const int result = getaddrinfo(host.c_str(), service.c_str(), &hints, &resolved);
  if(result) { status_ = "Address resolution failed (" + std::to_string(result) + ")"; return false; }
  Socket socket = INVALID_SOCKET; int error = 0;
  for(auto *entry = resolved; entry; entry = entry->ai_next) {
    socket = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
    if(socket == INVALID_SOCKET) continue;
    DWORD timeout = 1500;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    if(::connect(socket, entry->ai_addr, static_cast<int>(entry->ai_addrlen)) == 0) break;
    error = WSAGetLastError(); closesocket(socket); socket = INVALID_SOCKET;
  }
  freeaddrinfo(resolved);
  if(socket == INVALID_SOCKET) { status_ = error_text(error); return false; }
  socket_ = static_cast<std::uintptr_t>(socket);
  proto::Frame hello;
  if(!read_blocking(socket, hello) || !hello.has_hello()) { Fail("Connected, but server handshake failed"); return false; }
  if(hello.hello().protocol() != kProtocolVersion) { Fail("Unsupported debugger protocol version"); return false; }
  build_ = hello.hello().build();
  for(const auto &capability : hello.hello().capabilities()) {
    supportsDetail_ |= capability == "match_detail";
    supportsEntities_ |= capability == "match_entities";
    supportsScriptInspection_ |= capability == "player_script";
  }
  u_long nonblocking = 1;
  if(ioctlsocket(socket, FIONBIO, &nonblocking) != 0) { Fail("Unable to configure debugger socket"); return false; }
  connected_ = true; status_ = "Connected"; return true;
}

bool Client::SendFrame(const proto::Frame &frame) {
  if(socket_ == invalid_socket()) return false;
  std::string payload;
  if(!frame.SerializeToString(&payload) || payload.empty() || payload.size() > kMaxFrameBytes) return false;
  const auto size = static_cast<std::uint32_t>(payload.size());
  std::string bytes{static_cast<char>(size >> 24), static_cast<char>(size >> 16),
                    static_cast<char>(size >> 8), static_cast<char>(size)};
  bytes += payload;
  auto socket = static_cast<Socket>(socket_);
  std::size_t offset = 0;
  while(offset < bytes.size()) {
    const int n = send(socket, bytes.data() + offset, static_cast<int>(bytes.size() - offset), 0);
    if(n > 0) { offset += static_cast<std::size_t>(n); continue; }
    if(WSAGetLastError() != WSAEWOULDBLOCK) { Fail("Debugger request failed"); return false; }
    fd_set writable; FD_ZERO(&writable); FD_SET(socket, &writable);
    timeval wait{0, 100000};
    if(select(0, nullptr, &writable, nullptr, &wait) <= 0) { Fail("Debugger send timed out"); return false; }
  }
  return true;
}

bool Client::SubscribeLobby() {
  subscription_ = Subscription::Lobby;
  subscriptionMatchId_.clear();
  subscriptionEntity_ = 0;
  rooms_.clear(); detail_.reset(); playerScript_.reset(); status_ = "Waiting for lobby data";
  proto::Frame frame; frame.mutable_subscribe_lobby(); return SendFrame(frame);
}
bool Client::SubscribeMatches() {
  subscription_ = Subscription::Matches;
  subscriptionMatchId_.clear();
  subscriptionEntity_ = 0;
  matches_.clear(); detail_.reset(); playerScript_.reset(); matchesTruncated_ = false; status_ = "Waiting for match list";
  proto::Frame frame; frame.mutable_subscribe_matches(); return SendFrame(frame);
}
bool Client::SubscribeMatch(std::string id, bool entitiesOnly) {
  if (entitiesOnly && !supportsEntities_) return false;
  entitiesOnly_ = entitiesOnly;
  subscription_ = Subscription::Match;
  subscriptionMatchId_ = id;
  subscriptionEntity_ = 0;
  detail_.reset(); playerScript_.reset(); status_ = "Waiting for match data";
  proto::Frame frame;
  frame.mutable_subscribe_match()->set_id(id);
  frame.mutable_subscribe_match()->set_entities_only(entitiesOnly);
  return SendFrame(frame);
}
bool Client::SubscribePlayerScript(std::string matchId, std::uint64_t entity) {
  subscription_ = Subscription::PlayerScript;
  subscriptionMatchId_ = matchId;
  subscriptionEntity_ = entity;
  detail_.reset(); playerScript_.reset(); status_ = "Waiting for StateScript data";
  proto::Frame frame;
  auto *query = frame.mutable_subscribe_player_script();
  query->set_match_id(matchId);
  query->set_entity(entity);
  return SendFrame(frame);
}

bool Client::RequestMatchSample() {
  // GetMatch leaves the normal subscription in place. Wait for fresh data
  // before asking again, even on a slow connection or a very fast UI loop.
  const auto now = std::chrono::steady_clock::now();
  if (!connected_ || subscription_ != Subscription::Match || !detail_ ||
      samplePending_ || now < nextSample_) return false;
  proto::Frame frame;
  frame.mutable_get_match()->set_id(detail_->id);
  frame.mutable_get_match()->set_entities_only(entitiesOnly_);
  if (!SendFrame(frame)) return false;
  samplePending_ = true;
  nextSample_ = now + std::chrono::milliseconds(16);
  return true;
}

void Client::Pump(MatchObserver onMatch) {
  if(!connected_) return;
  const auto socket = static_cast<Socket>(socket_);
  for(;;) {
    u_long available = 0;
    if(ioctlsocket(socket, FIONREAD, &available) != 0) { Fail("Debugger connection failed"); return; }
    if(!available) {
      fd_set readable; FD_ZERO(&readable); FD_SET(socket, &readable); timeval wait{0, 0};
      if(select(0, &readable, nullptr, nullptr, &wait) > 0) {
        char probe = 0; const int n = recv(socket, &probe, 1, MSG_PEEK);
        if(n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) Fail("Debugger disconnected");
      }
      break;
    }
    std::array<char, 8192> bytes{};
    const int n = recv(socket, bytes.data(), static_cast<int>(std::min<std::size_t>(available, bytes.size())), 0);
    if(n <= 0) { if(WSAGetLastError() != WSAEWOULDBLOCK) Fail("Debugger connection failed"); break; }
    receiveBuffer_.insert(receiveBuffer_.end(), bytes.begin(), bytes.begin() + n);
    while(receiveBuffer_.size() >= 4) {
      const auto b = [this](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(receiveBuffer_[i])); };
      const auto size = (b(0) << 24) | (b(1) << 16) | (b(2) << 8) | b(3);
      if(!size || size > kMaxFrameBytes) { Fail("Invalid debugger frame length"); return; }
      if(receiveBuffer_.size() < size + 4) break;
      proto::Frame frame;
      if(!frame.ParseFromArray(receiveBuffer_.data() + 4, static_cast<int>(size))) { Fail("Invalid debugger frame"); return; }
      receiveQueue_.push_back(std::move(frame));
      receiveBuffer_.erase(receiveBuffer_.begin(), receiveBuffer_.begin() + static_cast<std::ptrdiff_t>(size + 4));
    }
  }
  while(!receiveQueue_.empty()) { Apply(receiveQueue_.front(), onMatch); receiveQueue_.pop_front(); }
}

void Client::Apply(const proto::Frame &frame, MatchObserver onMatch) {
  if(frame.has_error()) {
    // Only discard data for the active view. A response from a subscription
    // that was replaced can still be in the socket queue during a transition.
    if(subscription_ == Subscription::Match)
      detail_.reset();
    else if(subscription_ == Subscription::PlayerScript) {
      playerScript_.reset();
      ++scriptRevision_;
    }
    status_ = frame.error().message();
    return;
  }
  if(frame.has_lobby_state()) {
    if(subscription_ != Subscription::Lobby) return;
    lobbyPlayers_ = static_cast<int>(frame.lobby_state().connected_players()); rooms_.clear();
    for(const auto &room : frame.lobby_state().rooms())
      rooms_.push_back(Room{room.id(), room.name(), room.status(), static_cast<int>(room.players())});
    status_ = "Connected"; return;
  }
  if(frame.has_matches_state()) {
    if(subscription_ != Subscription::Matches) return;
    matches_.clear(); matchesTruncated_ = frame.matches_state().truncated();
    for(const auto &match : frame.matches_state().matches()) matches_.push_back(Match{match.id(), match.name(), match.map()});
    status_ = "Connected"; return;
  }
  if(frame.has_match_state()) {
    if(subscription_ != Subscription::Match) return;
    const auto &state = frame.match_state();
    if(!subscriptionMatchId_.empty() && state.id() != subscriptionMatchId_) return;
    if (state.entities_only() != entitiesOnly_) return;
    MatchDetail detail{state.id(), state.tick(), state.truncated(), {}, entitiesOnly_, {}};
    for (const auto &row : state.entities()) {
      detail.entities.push_back(WorldEntity{row.entity(), row.owner(), row.team(), row.definition(),
        row.name(), row.kind(), row.has_parent() ? std::optional(row.parent()) : std::nullopt,
        row.has_health() ? std::optional(row.health()) : std::nullopt,
        row.has_max_health() ? std::optional(row.max_health()) : std::nullopt,
        row.x(), row.y(), row.z()});
    }
    for(const auto &actor : state.actors())
      detail.actors.push_back(Actor{actor.entity(), actor.is_player(), actor.team(), actor.alive(),
        actor.has_health() ? std::optional<float>(actor.health()) : std::nullopt,
        actor.has_max_health() ? std::optional<float>(actor.max_health()) : std::nullopt,
        actor.x(), actor.y(), actor.z()});
    detail_ = std::move(detail); status_ = "Connected";
    samplePending_ = false;
    if (onMatch) onMatch(*detail_);
    return;
  }
  if(frame.has_player_script_state()) {
    if(subscription_ != Subscription::PlayerScript) return;
    const auto &state = frame.player_script_state();
    if((!subscriptionMatchId_.empty() && state.match_id() != subscriptionMatchId_) ||
       (subscriptionEntity_ != 0 && state.entity() != subscriptionEntity_))
      return;
    PlayerScript script;
    script.entity = state.entity(); script.nowMs = state.now_ms();
    script.observationsTruncated = state.observations_truncated();
    script.instancesTruncated = state.instances_truncated();
    script.variablesTruncated = state.variables_truncated();
    for(const auto &variable : state.variables())
      script.variables.push_back(ScriptVariable{variable.id(), variable.value(), variable.resolved()});
    for(const auto &instance : state.instances()) {
      ScriptInstance row;
      row.id = instance.id(); row.graph = instance.graph();
      if(instance.has_parent_instance()) row.parentInstance = instance.parent_instance();
      if(instance.has_parent_state()) row.parentState = instance.parent_state();
      row.statesTruncated = instance.states_truncated();
      row.variablesTruncated = instance.variables_truncated();
      for(const auto &variable : instance.variables())
        row.variables.push_back(ScriptVariable{variable.id(), variable.value(), variable.resolved()});
      for(const auto &active : instance.active_states())
        row.activeStates.push_back(ScriptActiveState{active.raw(), active.kind(), active.activation(), active.start_ms()});
      script.instances.push_back(std::move(row));
    }
    for(const auto &site : state.node_observations())
      script.observations.push_back(ScriptNodeObservation{site.graph(), site.node(), site.client_scope_skipped()});
    for(const auto &event : state.recent_executions())
      script.executions.push_back(ScriptNodeExecution{event.sequence(), event.at_ms(),
          event.instance(), event.graph(), event.node()});
    playerScript_ = std::move(script);
    ++scriptRevision_;
    status_ = "Connected";
  }
}

void Client::Fail(const char *message) { connected_ = false; Disconnect(); status_ = message; }
} // namespace debug_client
