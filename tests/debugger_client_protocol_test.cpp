#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "UI/debug_client.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>

#ifdef assert
#undef assert
#endif
#define assert(condition) do { \
  if(!(condition)) { \
    std::fprintf(stderr, "protocol smoke assertion failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    std::exit(1); \
  } \
} while(false)

namespace {
namespace proto = orpheus::debugger::v1;
void write_all(SOCKET socket, const std::string &text) {
  const char *p = text.data(); int left = static_cast<int>(text.size());
  while(left) { int n = send(socket, p, left, 0); assert(n > 0); p += n; left -= n; }
}
void write_frame(SOCKET socket, const proto::Frame &frame) {
  const std::string payload = frame.SerializeAsString();
  const auto prefix = htonl(static_cast<std::uint32_t>(payload.size()));
  write_all(socket, std::string(reinterpret_cast<const char *>(&prefix), sizeof(prefix)) + payload);
}
proto::Frame expect_request(SOCKET socket, proto::Frame::BodyCase body) {
  std::uint32_t length = 0;
  const int prefix_bytes = recv(socket, reinterpret_cast<char *>(&length), 4, MSG_WAITALL);
  if(prefix_bytes != 4) {
    const int error = WSAGetLastError();
    std::fprintf(stderr, "protocol smoke: waiting for request body=%d, prefix read=%d, winsock=%d\n",
                 static_cast<int>(body), prefix_bytes, error);
    throw std::runtime_error("request frame prefix was not received");
  }
  length = ntohl(length);
  if(length == 0 || length > 65536) throw std::runtime_error("request frame length was invalid");
  std::string payload(length, '\0');
  const int payload_bytes = recv(socket, payload.data(), static_cast<int>(length), MSG_WAITALL);
  if(payload_bytes != static_cast<int>(length)) throw std::runtime_error("request frame payload was incomplete");
  proto::Frame request;
  if(!request.ParseFromString(payload)) throw std::runtime_error("request frame could not be parsed");
  if(request.body_case() != body) {
    std::fprintf(stderr, "protocol smoke: expected body=%d, received body=%d\n",
                 static_cast<int>(body), static_cast<int>(request.body_case()));
    throw std::runtime_error("request body did not match expected type");
  }
  return request;
}
bool wait_for(debug_client::Client &client, const std::function<bool()> &ready,
              debug_client::Client::MatchObserver onMatch = nullptr) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while(std::chrono::steady_clock::now() < until) {
    client.Pump(onMatch); if(ready()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}
} // namespace

int main(int argc, char **argv) {
  const bool fixture = argc == 4 && std::string(argv[1]) == "--fixture";
  if(fixture || ((argc == 3 || argc == 4) && std::string(argv[1]) == "--live")) {
    debug_client::Client client;
    const auto port = argc == 4 ? std::stoi(argv[3]) : 3727;
    bool ok = client.Connect(argv[2], static_cast<std::uint16_t>(port)) && client.supports_detail();
    if(ok) ok = client.SubscribeLobby() && wait_for(client, [&] { return client.status() == "Connected"; });
    if(ok) ok = client.SubscribeMatches() && wait_for(client, [&] { return client.status() == "Connected"; });
    if(ok && fixture) {
      assert(client.matches().size() == 2);
      ok = client.SubscribeMatch(client.matches()[0].id) && wait_for(client, [&] { return client.detail().has_value(); });
      assert(ok && client.detail()->id == client.matches()[0].id);
      bool foundBot = false; for(const auto &a : client.detail()->actors) foundBot |= !a.isPlayer && a.health.has_value();
      assert(foundBot);
      assert(client.supports_entities());
      assert(client.SubscribeMatch(client.detail()->id, true));
      assert(wait_for(client, [&] { return client.detail() && client.detail()->entitiesOnly; }));
      assert(client.detail()->actors.empty() && client.detail()->entities.size() == 1);
      const auto &pet = client.detail()->entities.front();
      assert(pet.owner == 701 && pet.definition == 4294967312ULL && pet.z == -4.5f);
      assert(client.RequestMatchSample());
      ok = client.SubscribeMatch(client.matches()[1].id) && wait_for(client, [&] { return client.detail() && client.detail()->id == client.matches()[1].id; });
      assert(ok); for(const auto &a : client.detail()->actors) assert(a.isPlayer);
      ok = client.SubscribePlayerScript(client.matches()[1].id, 0) &&
           wait_for(client, [&] { return client.status() == "Player StateScript is not mounted"; });
      assert(ok && client.connected() && !client.player_script());
      ok = client.SubscribeMatch(std::string(32, '0')) &&
           wait_for(client, [&] { return client.status() == "Match is no longer active"; }) &&
           client.connected() && !client.detail();
    }
    std::printf("connected=%s status=%s build=%s lobby=%d rooms=%zu matches=%zu\n",
                client.connected() ? "true" : "false", client.status().c_str(), client.build().c_str(),
                client.lobby_players(), client.rooms().size(), client.matches().size());
    client.Disconnect(); return ok && !client.connected() ? 0 : 1;
  }

  WSADATA data{}; assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); assert(listener != INVALID_SOCKET);
  sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  assert(bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
  assert(listen(listener, 1) == 0); int addressLength = sizeof(address);
  assert(getsockname(listener, reinterpret_cast<sockaddr *>(&address), &addressLength) == 0);
  const auto port = ntohs(address.sin_port); const std::string id(32, 'A');
  std::atomic<bool> server_ok{true};
  std::thread server([&] {
    SOCKET peer = accept(listener, nullptr, nullptr);
    if(peer == INVALID_SOCKET) { std::fprintf(stderr, "protocol smoke: accept failed winsock=%d\n", WSAGetLastError()); server_ok = false; return; }
    DWORD timeout = 5000;
    setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    try {
    proto::Frame frame; frame.mutable_hello()->set_protocol(2); frame.mutable_hello()->set_build("1.74.0.0.104319");
    frame.mutable_hello()->add_capabilities("match_detail");
    frame.mutable_hello()->add_capabilities("match_entities");
    frame.mutable_hello()->add_capabilities("player_script"); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeMatches).has_subscribe_matches());
    auto *match = frame.mutable_matches_state()->add_matches(); match->set_id(id); match->set_name("Test match");
    frame.mutable_matches_state()->set_truncated(true); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeMatch).subscribe_match().id() == id);
    auto *detail = frame.mutable_match_state(); detail->set_id(id); detail->set_tick(981); detail->set_truncated(true);
    auto *actor = detail->add_actors(); actor->set_entity(7); actor->set_is_player(true); actor->set_team(2);
    actor->set_health(0); actor->set_max_health(200); actor->set_z(-3.5f);
    detail->add_actors()->set_alive(true); write_frame(peer, frame);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    detail->set_tick(982); detail->mutable_actors(0)->set_health(123); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kGetMatch).get_match().id() == id);
    detail->set_tick(983); write_frame(peer, frame);
    detail->set_tick(987); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeMatch).subscribe_match().entities_only());
    write_frame(peer, frame); // late actor page from the same match
    detail->clear_actors(); detail->set_entities_only(true); detail->set_tick(988);
    auto *wall = detail->add_entities(); wall->set_entity(42); wall->set_kind("Wall pillar");
    wall->set_parent(50); wall->set_health(0); wall->set_max_health(400); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kGetMatch).get_match().entities_only());
    detail->clear_entities(); detail->set_tick(989); write_frame(peer, frame);
    assert(!expect_request(peer, proto::Frame::kSubscribeMatch).subscribe_match().entities_only());
    detail->set_entities_only(false); detail->set_tick(990);
    actor = detail->add_actors(); actor->set_entity(7); actor->set_is_player(true);
    actor->set_team(2); actor->set_health(123); write_frame(peer, frame);
    auto script_request = expect_request(peer, proto::Frame::kSubscribePlayerScript);
    assert(script_request.subscribe_player_script().match_id() == id);
    assert(script_request.subscribe_player_script().entity() == 7);
    frame.Clear(); auto *script = frame.mutable_player_script_state();
    script->set_match_id(id); script->set_entity(7); script->set_now_ms(4210);
    auto *instance = script->add_instances(); instance->set_id(2); instance->set_graph(0x1234);
    instance->add_active_states()->set_raw(19);
    auto *instanceVariable = instance->add_variables(); instanceVariable->set_id(44);
    instanceVariable->set_value("instance value"); instanceVariable->set_resolved(true);
    auto *entityVariable = script->add_variables(); entityVariable->set_id(7);
    entityVariable->set_value("entity value");
    auto *site = script->add_node_observations(); site->set_graph(0x1234); site->set_node(19);
    write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeMatch).subscribe_match().id() == id);
    frame.Clear(); frame.mutable_error()->set_message("Match is no longer active"); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeLobby).has_subscribe_lobby());
    frame.Clear(); frame.mutable_lobby_state()->set_connected_players(2);
    frame.mutable_lobby_state()->add_rooms()->set_name("Test room"); write_frame(peer, frame);
    assert(expect_request(peer, proto::Frame::kSubscribeLobby).has_subscribe_lobby());
    frame.Clear(); frame.mutable_lobby_state(); write_frame(peer, frame);
    if(!expect_request(peer, proto::Frame::kDisconnect).has_disconnect()) throw std::runtime_error("disconnect body was empty");
    } catch(const std::exception &error) {
      std::fprintf(stderr, "protocol smoke server: %s\n", error.what());
      server_ok = false;
    }
    closesocket(peer);
  });

  debug_client::Client client;
  if(!client.Connect("127.0.0.1", port)) {
    std::fprintf(stderr, "protocol smoke: client connect/hello failed status=%s port=%u\n", client.status().c_str(), port);
    server.join(); closesocket(listener); WSACleanup(); return 3;
  }
  assert(client.build() == "1.74.0.0.104319");
  assert(client.supports_script_inspection());
  assert(client.SubscribeMatches());
  assert(wait_for(client, [&] { return client.matches().size() == 1; }));
  assert(client.matches_truncated() && client.matches()[0].id == id);
  assert(client.SubscribeMatch(id));
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 981; }));
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 982; }));
  assert(client.RequestMatchSample());
  assert(!client.RequestMatchSample());
  static std::vector<std::uint32_t> ticks;
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 987; },
                  [](const debug_client::MatchDetail &sample) { ticks.push_back(sample.tick); }));
  assert((ticks == std::vector<std::uint32_t>{983, 987}));
  assert(client.supports_entities() && client.SubscribeMatch(client.detail()->id, true));
  ticks.clear();
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 988; },
                  [](const debug_client::MatchDetail &sample) { ticks.push_back(sample.tick); }));
  assert(ticks.size() == 1 && client.detail()->entities.size() == 1 && client.detail()->actors.empty());
  const auto &pillar = client.detail()->entities.front();
  assert(pillar.entity == 42 && pillar.kind == "Wall pillar" && pillar.parent == 50);
  assert(pillar.health == 0 && pillar.maxHealth == 400);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  assert(client.RequestMatchSample());
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 989; }));
  assert(client.detail()->entities.empty());
  assert(client.SubscribeMatch(id));
  assert(wait_for(client, [&] { return client.detail() && client.detail()->tick == 990; }));
  const auto &actor = client.detail()->actors[0];
  assert(actor.entity == 7 && actor.isPlayer && actor.team == 2 && actor.health == 123);
  // Pass an ID stored inside detail_. SubscribePlayerScript clears detail_,
  // so this catches accidental use of a dangling reference during encoding.
  assert(client.SubscribePlayerScript(client.detail()->id, actor.entity));
  assert(!client.RequestMatchSample());
  assert(wait_for(client, [&] { return client.player_script().has_value(); }));
  assert(client.player_script()->entity == 7 && client.player_script()->nowMs == 4210);
  assert(client.player_script()->instances.size() == 1 && client.player_script()->instances[0].graph == 0x1234);
  assert(client.player_script()->variables.size() == 1 && client.player_script()->variables[0].id == 7 &&
         client.player_script()->variables[0].value == "entity value");
  assert(client.player_script()->instances[0].variables.size() == 1 &&
         client.player_script()->instances[0].variables[0].resolved);
  assert(client.player_script()->observations.size() == 1 && client.player_script()->observations[0].node == 19);
  assert(client.SubscribeMatch(id));
  assert(wait_for(client, [&] { return client.status() == "Match is no longer active"; }));
  assert(client.connected() && !client.detail() && client.SubscribeLobby());
  assert(wait_for(client, [&] { return client.rooms().size() == 1; }));
  assert(client.lobby_players() == 2 && client.SubscribeLobby());
  assert(wait_for(client, [&] { return client.status() == "Connected" && client.rooms().empty(); }));
  client.Disconnect(); assert(!client.connected()); server.join(); closesocket(listener); WSACleanup();
  if(!server_ok) return 2;
}
