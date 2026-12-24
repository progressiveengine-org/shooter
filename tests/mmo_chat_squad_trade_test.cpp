// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/mmo_cluster_net.hpp"
#include "net/net_protocol.hpp"
#include "net/ws_bridge.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/native.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::net;

bool cellHasEvent(const CellAppNode& cell,
                  WorldSyncEventKind kind,
                  std::uint32_t target_id) {
  for (const auto& ev : cell.replicatedWorldEvents()) {
    if (ev.kind == kind && ev.target_id == target_id) {
      return true;
    }
  }
  return false;
}

bool packetsContainEvent(const std::vector<ServerWorldEventsPacket>& pkts,
                         WorldSyncEventKind kind,
                         std::uint32_t target_id,
                         const WorldSyncEvent** out_ev = nullptr) {
  for (const auto& pkt : pkts) {
    for (const auto& ev : pkt.events) {
      if (ev.kind == kind && ev.target_id == target_id) {
        if (out_ev != nullptr) {
          *out_ev = &ev;
        }
        return true;
      }
    }
  }
  return false;
}

void appendWorldEvents(std::vector<ServerWorldEventsPacket>& dst,
                       std::vector<ServerWorldEventsPacket>&& src) {
  for (auto& pkt : src) {
    dst.push_back(std::move(pkt));
  }
}

void appendChatMessages(std::vector<ChatMessagePacket>& dst,
                        std::vector<ChatMessagePacket>&& src) {
  for (auto& msg : src) {
    dst.push_back(std::move(msg));
  }
}

bool packetsContainChat(const std::vector<ChatMessagePacket>& msgs,
                        ChatChannel channel,
                        const std::string& text,
                        const ChatMessagePacket** out_msg = nullptr) {
  for (const auto& msg : msgs) {
    if (msg.channel == channel && msg.text == text) {
      if (out_msg != nullptr) {
        *out_msg = &msg;
      }
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Test 1: Protocol ChatMessage & WorldSyncEvent Roundtrip / Corrupt Guards
// ---------------------------------------------------------------------------
void testProtocolChatAndWorldSyncExtensions() {
  // Verify packet header accepts PacketType::ChatMessage.
  {
    BitWriter hdr_w;
    const PacketHeader hdr{
        .magic = kPacketMagic,
        .version = kProtocolVersion,
        .type = PacketType::ChatMessage,
        .client_id = 42u,
    };
    writePacketHeader(hdr, hdr_w);
    BitReader hdr_r(hdr_w.bytes());
    PacketHeader parsed{};
    assert(readPacketHeader(hdr_r, parsed));
    assert(parsed.type == PacketType::ChatMessage);
    assert(parsed.client_id == 42u);
  }

  // Roundtrip all three chat channels.
  const std::vector<ChatMessagePacket> samples = {
      ChatMessagePacket{
          .channel = ChatChannel::All,
          .sender_entity_id = 0x1122334455667788ULL,
          .sender_team_id = 0u,
          .sender_callsign = "ALPHA-1",
          .text = "HELLO SECTOR",
      },
      ChatMessagePacket{
          .channel = ChatChannel::Squad,
          .sender_entity_id = 7u,
          .sender_team_id = 2u,
          .sender_callsign = "BRAVO-2",
          .text = "FLANKING RAMP",
      },
      ChatMessagePacket{
          .channel = ChatChannel::Trade,
          .sender_entity_id = 999999u,
          .sender_team_id = 1u,
          .sender_callsign = "TRADER",
          .text = "WTS ARMOR PLATE 2X",
      },
  };

  for (const auto& sample : samples) {
    BitWriter w;
    encodeChatMessage(sample, w);
    assert(!w.bytes().empty());

    BitReader r(w.bytes());
    ChatMessagePacket decoded{};
    assert(decodeChatMessage(r, decoded));
    assert(!r.overflow());
    assert(decoded.channel == sample.channel);
    assert(decoded.sender_entity_id == sample.sender_entity_id);
    assert(decoded.sender_team_id == sample.sender_team_id);
    assert(decoded.sender_callsign == sample.sender_callsign);
    assert(decoded.text == sample.text);
  }

  // Non-printable control characters must be stripped cleanly.
  {
    ChatMessagePacket dirty{};
    dirty.channel = ChatChannel::All;
    dirty.sender_entity_id = 11u;
    dirty.sender_team_id = 1u;
    dirty.sender_callsign = std::string("A\x01L\x07\nP");
    dirty.text = std::string("HI\x02\x1F\r\nTHERE\x7F!");
    BitWriter w;
    encodeChatMessage(dirty, w);
    BitReader r(w.bytes());
    ChatMessagePacket decoded{};
    assert(decodeChatMessage(r, decoded));
    assert(decoded.sender_callsign == "ALP");
    assert(decoded.text == "HITHERE!");
  }

  // Malformed ChatMessage buffers must be rejected.
  {
    // Empty buffer.
    std::uint8_t empty_byte = 0u;
    BitReader bad(&empty_byte, 0u);
    ChatMessagePacket out{};
    assert(!decodeChatMessage(bad, out));
  }
  {
    // Truncated buffer.
    BitWriter w;
    encodeChatMessage(samples[0], w);
    const std::vector<std::uint8_t> truncated(w.bytes().begin(),
                                              w.bytes().end() - 3);
    BitReader bad(truncated);
    ChatMessagePacket out{};
    assert(!decodeChatMessage(bad, out));
  }
  {
    // Invalid channel values (3 and 255).
    for (std::uint8_t bad_ch : {std::uint8_t{3u}, std::uint8_t{255u}}) {
      BitWriter w;
      w.writeU8(bad_ch);
      w.writeU64(1u);
      w.writeU8(0u);
      w.writeU8(0u);
      w.writeU8(0u);
      BitReader bad(w.bytes());
      ChatMessagePacket out{};
      assert(!decodeChatMessage(bad, out));
    }
  }
  {
    // Callsign length > 24 must be rejected.
    BitWriter w;
    w.writeU8(0u);
    w.writeU64(1u);
    w.writeU8(0u);
    w.writeU8(25u);
    for (int i = 0; i < 25; ++i) {
      w.writeU8('A');
    }
    w.writeU8(0u);
    BitReader bad(w.bytes());
    ChatMessagePacket out{};
    assert(!decodeChatMessage(bad, out));
  }
  {
    // Text length > 160 must be rejected.
    BitWriter w;
    w.writeU8(0u);
    w.writeU64(1u);
    w.writeU8(0u);
    w.writeU8(0u);
    w.writeU8(161u);
    for (int i = 0; i < 161; ++i) {
      w.writeU8('B');
    }
    BitReader bad(w.bytes());
    ChatMessagePacket out{};
    assert(!decodeChatMessage(bad, out));
  }
  {
    // Declared length larger than remaining bytes must be rejected.
    BitWriter w;
    w.writeU8(0u);
    w.writeU64(1u);
    w.writeU8(0u);
    w.writeU8(10u);
    w.writeU8('A');
    BitReader bad(w.bytes());
    ChatMessagePacket out{};
    assert(!decodeChatMessage(bad, out));
  }

  // WorldSyncEvent extension kinds: DoorToggled (5), BreakerToggled (6),
  // SquadInvite (7), PlayerTradeOffer (8).
  {
    ServerWorldEventsPacket pkt{};
    pkt.server_tick = 77u;

    WorldSyncEvent e_door{};
    e_door.kind = WorldSyncEventKind::DoorToggled;
    e_door.target_id = 501u;
    e_door.actor_id = 12u;
    e_door.position = Vec3{1.0, 0.0, 2.0};
    e_door.team_id = 0u;
    pkt.events.push_back(e_door);

    WorldSyncEvent e_breaker{};
    e_breaker.kind = WorldSyncEventKind::BreakerToggled;
    e_breaker.target_id = 502u;
    e_breaker.actor_id = 13u;
    e_breaker.position = Vec3{3.0, 0.5, -4.0};
    e_breaker.team_id = 1u;
    pkt.events.push_back(e_breaker);

    WorldSyncEvent e_invite{};
    e_invite.kind = WorldSyncEventKind::SquadInvite;
    e_invite.target_id = 503u;
    e_invite.actor_id = 14u;
    e_invite.position = Vec3{-2.0, 0.0, 6.0};
    e_invite.team_id = 0u;
    pkt.events.push_back(e_invite);

    WorldSyncEvent e_trade{};
    e_trade.kind = WorldSyncEventKind::PlayerTradeOffer;
    e_trade.target_id = 504u;
    e_trade.actor_id = 15u;
    e_trade.position = Vec3{4.0, 1.0, 8.0};
    e_trade.team_id = 2u;
    pkt.events.push_back(e_trade);

    BitWriter w;
    encodeWorldEvents(pkt, w);
    BitReader r(w.bytes());
    ServerWorldEventsPacket decoded{};
    assert(decodeWorldEvents(r, decoded));
    assert(decoded.server_tick == 77u);
    assert(decoded.events.size() == 4u);
    assert(decoded.events[0].kind == WorldSyncEventKind::DoorToggled);
    assert(decoded.events[0].target_id == 501u);
    assert(decoded.events[1].kind == WorldSyncEventKind::BreakerToggled);
    assert(decoded.events[1].target_id == 502u);
    assert(decoded.events[2].kind == WorldSyncEventKind::SquadInvite);
    assert(decoded.events[2].target_id == 503u);
    assert(decoded.events[3].kind == WorldSyncEventKind::PlayerTradeOffer);
    assert(decoded.events[3].target_id == 504u);
  }

  // Invalid world event kind 16 must still be rejected.
  {
    BitWriter w;
    w.writeU32(1u);
    w.writeU16(1u);
    w.writeU8(16u);
    w.writeU32(1u);
    w.writeU64(1u);
    w.writeU32(0u);
    w.writeU32(0u);
    w.writeU32(0u);
    w.writeU8(0u);
    BitReader bad(w.bytes());
    ServerWorldEventsPacket out{};
    assert(!decodeWorldEvents(bad, out));
  }

  std::printf(
      "[mmo_chat_squad_trade_test] Protocol roundtrip and malformed guards "
      "passed\n");
}

// ---------------------------------------------------------------------------
// Test 2: Live Multi-Client Networked Chat (ALL / SQUAD), Team Isolation,
//         and Door/Breaker/Trade WorldSyncEvent Extensions
// ---------------------------------------------------------------------------
void testLiveChatSquadAndExtendedWorldSync() {
  spatial::Bvh3D empty_bvh;
  BaseAppRouter router;

  std::uint16_t ws_port = 0u;
  bool started = false;
#if SH_HAS_PROGRESSIVE_ENGINE
  for (std::uint16_t candidate = 29430u; candidate <= 29460u; ++candidate) {
    if (router.start(0u, 0u, true, nullptr, candidate) &&
        router.clientPort() != router.clusterPort()) {
      ws_port = router.wsPort();
      started = true;
      break;
    }
    router.stop();
  }
#else
  started = router.start(0u, 0u, true, nullptr, 0u) &&
            router.clientPort() != router.clusterPort();
#endif
  assert(started);
  assert(router.clientPort() != router.clusterPort());
#if SH_HAS_PROGRESSIVE_ENGINE
  assert(router.isWsRunning());
  assert(router.wsPort() == ws_port);
  assert(ws_port != 0u);
#endif

  const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};
  CellAppNode cell0;
  const CellBounds2D c0_bounds{-60.0, 60.0, -60.0, 60.0};
  assert(cell0.start(0u, c0_bounds, 0u, router_cluster, true, nullptr));
  cell0.setWorldBvh(&empty_bvh);

  router.setDefaultSpawnPositions({
      Vec3{-8.0, 0.0, 0.0},
      Vec3{-3.0, 0.0, 0.0},
      Vec3{2.0, 0.0, 0.0},
  });

  double now_s = 0.0;
  auto pump_core = [&]() {
    now_s += kFixedDt;
    router.pollAndTick(now_s);
    cell0.pollNetwork(now_s);
    cell0.stepTick(now_s);
  };
  auto pump_native = [](int wait_ms) {
#if SH_HAS_PROGRESSIVE_ENGINE
    if (fs::plat::native::pump() == 0 && wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
      (void)fs::plat::native::pump();
    }
#else
    if (wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    }
#endif
  };

  for (int i = 0; i < 12; ++i) {
    pump_core();
  }
  assert(router.cells().size() == 1u);

  const UdpEndpoint router_client_ep{0x7F000001u, router.clientPort()};
  UdpShooterClient udp_a;
  UdpShooterClient udp_b;
  assert(udp_a.connect(router_client_ep, 0u, nullptr));
  assert(udp_b.connect(router_client_ep, 1u, nullptr));

#if SH_HAS_PROGRESSIVE_ENGINE
  WsShooterClient ws_c;
  const std::string ws_url =
      "ws://127.0.0.1:" + std::to_string(router.wsPort());
  assert(ws_c.connect(ws_url, 0u));
#endif

  std::vector<ServerCombatEventsPacket> combat_a;
  std::vector<ServerCombatEventsPacket> combat_b;
  std::vector<ServerCombatEventsPacket> combat_c;

  auto poll_clients = [&]() {
    udp_a.poll(now_s, empty_bvh, combat_a);
    combat_a.clear();
    udp_b.poll(now_s, empty_bvh, combat_b);
    combat_b.clear();
#if SH_HAS_PROGRESSIVE_ENGINE
    ws_c.poll(now_s, empty_bvh, combat_c);
    combat_c.clear();
#endif
  };

  bool all_ready = false;
  for (int i = 0; i < 200; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    bool ready = udp_a.isConnected() && udp_b.isConnected();
#if SH_HAS_PROGRESSIVE_ENGINE
    ready = ready && ws_c.isConnected();
#endif
    if (ready) {
      all_ready = true;
      break;
    }
  }
  assert(all_ready);
  assert(udp_a.localEntityId() != kInvalidEntityId);
  assert(udp_b.localEntityId() != kInvalidEntityId);
  // Drain initial welcome/state packets before chat assertions.
  for (int i = 0; i < 6; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    (void)udp_a.takeChatMessages();
    (void)udp_b.takeChatMessages();
#if SH_HAS_PROGRESSIVE_ENGINE
    (void)ws_c.takeChatMessages();
    assert(ws_c.localEntityId() != kInvalidEntityId);
#endif
  }

  // -------------------------------------------------------------------------
  // 1) Client A (UDP, team 0) sends ChatChannel::All "HELLO SECTOR"
  //    -> BOTH Client B (UDP, team 1) AND Client C (WS, team 0) receive it!
  // -------------------------------------------------------------------------
  udp_a.sendChatMessage(ChatChannel::All, "ALPHA-UDP", "HELLO SECTOR");

  std::vector<ChatMessagePacket> msgs_a;
  std::vector<ChatMessagePacket> msgs_b;
  std::vector<ChatMessagePacket> msgs_c;
  bool b_got_all = false;
  bool c_got_all = false;
  for (int i = 0; i < 60; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendChatMessages(msgs_a, udp_a.takeChatMessages());
    appendChatMessages(msgs_b, udp_b.takeChatMessages());
#if SH_HAS_PROGRESSIVE_ENGINE
    appendChatMessages(msgs_c, ws_c.takeChatMessages());
    c_got_all = packetsContainChat(msgs_c, ChatChannel::All, "HELLO SECTOR");
#else
    c_got_all = true;
#endif
    b_got_all = packetsContainChat(msgs_b, ChatChannel::All, "HELLO SECTOR");
    if (b_got_all && c_got_all) {
      break;
    }
  }
  assert(b_got_all);
  assert(c_got_all);

  const ChatMessagePacket* b_all_msg = nullptr;
  assert(packetsContainChat(msgs_b, ChatChannel::All, "HELLO SECTOR",
                            &b_all_msg));
  assert(b_all_msg != nullptr);
  assert(b_all_msg->sender_entity_id == udp_a.localEntityId());
  assert(b_all_msg->sender_team_id == 0u);
  assert(b_all_msg->sender_callsign == "ALPHA-UDP");

#if SH_HAS_PROGRESSIVE_ENGINE
  const ChatMessagePacket* c_all_msg = nullptr;
  assert(packetsContainChat(msgs_c, ChatChannel::All, "HELLO SECTOR",
                            &c_all_msg));
  assert(c_all_msg != nullptr);
  assert(c_all_msg->sender_entity_id == udp_a.localEntityId());
  assert(c_all_msg->sender_team_id == 0u);
  assert(c_all_msg->sender_callsign == "ALPHA-UDP");

  // -------------------------------------------------------------------------
  // 2) Client C (WS, team 0) sends ChatChannel::Squad "FLANKING RAMP"
  //    -> Client A (UDP, team 0) receives it, Client B (UDP, team 1) does NOT!
  // -------------------------------------------------------------------------
  ws_c.sendChatMessage(ChatChannel::Squad, "CHARLIE-WS", "FLANKING RAMP");

  msgs_a.clear();
  msgs_b.clear();
  msgs_c.clear();
  bool a_got_squad = false;
  for (int i = 0; i < 60; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendChatMessages(msgs_a, udp_a.takeChatMessages());
    appendChatMessages(msgs_b, udp_b.takeChatMessages());
    appendChatMessages(msgs_c, ws_c.takeChatMessages());
    if (packetsContainChat(msgs_a, ChatChannel::Squad, "FLANKING RAMP")) {
      a_got_squad = true;
      break;
    }
  }
  // Pump extra ticks to guarantee Client B receives nothing for Squad.
  for (int i = 0; i < 15; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendChatMessages(msgs_a, udp_a.takeChatMessages());
    appendChatMessages(msgs_b, udp_b.takeChatMessages());
    appendChatMessages(msgs_c, ws_c.takeChatMessages());
  }
  assert(a_got_squad);
  assert(!packetsContainChat(msgs_b, ChatChannel::Squad, "FLANKING RAMP"));
  assert(!packetsContainChat(msgs_b, ChatChannel::All, "FLANKING RAMP"));

  const ChatMessagePacket* a_squad_msg = nullptr;
  assert(packetsContainChat(msgs_a, ChatChannel::Squad, "FLANKING RAMP",
                            &a_squad_msg));
  assert(a_squad_msg != nullptr);
  assert(a_squad_msg->sender_entity_id == ws_c.localEntityId());
  assert(a_squad_msg->sender_team_id == 0u);
  assert(a_squad_msg->sender_callsign == "CHARLIE-WS");

  // -------------------------------------------------------------------------
  // 3) Client C sends DoorToggled, BreakerToggled, and PlayerTradeOffer
  //    -> Client A and Cell receive all 3 cleanly!
  // -------------------------------------------------------------------------
  WorldSyncEvent door_ev{};
  door_ev.kind = WorldSyncEventKind::DoorToggled;
  door_ev.target_id = 601u;
  door_ev.position = Vec3{-2.0, 0.0, 3.0};
  ws_c.sendWorldAction(door_ev);

  WorldSyncEvent breaker_ev{};
  breaker_ev.kind = WorldSyncEventKind::BreakerToggled;
  breaker_ev.target_id = 602u;
  breaker_ev.position = Vec3{4.0, 0.0, -3.0};
  ws_c.sendWorldAction(breaker_ev);

  WorldSyncEvent trade_ev{};
  trade_ev.kind = WorldSyncEventKind::PlayerTradeOffer;
  trade_ev.target_id = 603u;
  trade_ev.position = Vec3{1.0, 0.0, 5.0};
  ws_c.sendWorldAction(trade_ev);

  std::vector<ServerWorldEventsPacket> a_world;
  bool saw_all_three_a = false;
  for (int i = 0; i < 100; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendWorldEvents(a_world, udp_a.takeWorldEvents());
    const bool a_ok =
        packetsContainEvent(a_world, WorldSyncEventKind::DoorToggled, 601u) &&
        packetsContainEvent(a_world, WorldSyncEventKind::BreakerToggled,
                            602u) &&
        packetsContainEvent(a_world, WorldSyncEventKind::PlayerTradeOffer,
                            603u);
    const bool cell_ok =
        cellHasEvent(cell0, WorldSyncEventKind::DoorToggled, 601u) &&
        cellHasEvent(cell0, WorldSyncEventKind::BreakerToggled, 602u) &&
        cellHasEvent(cell0, WorldSyncEventKind::PlayerTradeOffer, 603u);
    if (a_ok && cell_ok) {
      saw_all_three_a = true;
      break;
    }
  }
  assert(saw_all_three_a);
  assert(cellHasEvent(cell0, WorldSyncEventKind::DoorToggled, 601u));
  assert(cellHasEvent(cell0, WorldSyncEventKind::BreakerToggled, 602u));
  assert(cellHasEvent(cell0, WorldSyncEventKind::PlayerTradeOffer, 603u));

  const WorldSyncEvent* a_door = nullptr;
  const WorldSyncEvent* a_breaker = nullptr;
  const WorldSyncEvent* a_trade = nullptr;
  assert(packetsContainEvent(a_world, WorldSyncEventKind::DoorToggled, 601u,
                             &a_door));
  assert(packetsContainEvent(a_world, WorldSyncEventKind::BreakerToggled,
                             602u, &a_breaker));
  assert(packetsContainEvent(a_world, WorldSyncEventKind::PlayerTradeOffer,
                             603u, &a_trade));
  assert(a_door != nullptr);
  assert(a_breaker != nullptr);
  assert(a_trade != nullptr);
  assert(a_door->team_id == 0u);
  assert(a_breaker->team_id == 0u);
  assert(a_trade->team_id == 0u);

  ws_c.disconnect();
#else
  // UDP-only fallback verification when SH_HAS_PROGRESSIVE_ENGINE is off.
  WorldSyncEvent door_ev{};
  door_ev.kind = WorldSyncEventKind::DoorToggled;
  door_ev.target_id = 601u;
  udp_a.sendWorldAction(door_ev);
  std::vector<ServerWorldEventsPacket> a_world;
  bool saw_door = false;
  for (int i = 0; i < 60; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendWorldEvents(a_world, udp_a.takeWorldEvents());
    if (packetsContainEvent(a_world, WorldSyncEventKind::DoorToggled, 601u) &&
        cellHasEvent(cell0, WorldSyncEventKind::DoorToggled, 601u)) {
      saw_door = true;
      break;
    }
  }
  assert(saw_door);
#endif

  std::printf(
      "[mmo_chat_squad_trade_test] Live chat/squad-isolation/trade sync "
      "passed: clients=%zu ws_port=%u\n",
      router.connectedClientCount(), static_cast<unsigned int>(router.wsPort()));

  udp_a.disconnect();
  udp_b.disconnect();
  cell0.stop();
  router.stop();
}

}  // namespace

int main() {
  testProtocolChatAndWorldSyncExtensions();
  testLiveChatSquadAndExtendedWorldSync();
  std::printf("mmo_chat_squad_trade_test: ALL PASSED\n");
  return 0;
}
