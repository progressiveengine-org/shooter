// SPDX-License-Identifier: AGPL-3.0-only
#include "net/dedicated_server.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace shooter::net {

namespace {

[[nodiscard]] std::uint64_t steadyClockMicros() noexcept {
  const auto now = std::chrono::steady_clock::now();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          now.time_since_epoch())
          .count());
}

void writePacket(PacketType type,
                 std::uint16_t client_id,
                 const BitWriter& body,
                 BitWriter& out) {
  out.clear();
  const PacketHeader hdr{
      .magic = kPacketMagic,
      .version = kProtocolVersion,
      .type = type,
      .client_id = client_id,
  };
  writePacketHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
}

}  // namespace

bool DedicatedShooterServer::start(const DedicatedServerConfig& cfg,
                                   const spatial::Bvh3D* world_bvh,
                                   std::string* why) {
  stop();

  cfg_ = cfg;
  if (cfg_.tick_hz == 0u) {
    cfg_.tick_hz = kDefaultTickHz;
  }
  if (!socket_.openAndBind(cfg_.port, cfg_.loopback_only, why)) {
    return false;
  }

  world_.setWorldBvh(world_bvh);
  world_.setAoiRadiusMeters(cfg_.aoi_radius_m);
  world_.setLagCompensationEnabled(cfg_.lag_comp_enabled);

  clients_.clear();
  endpoint_to_client_.clear();
  pending_shots_.clear();
  stats_ = DedicatedServerStats{};
  next_client_id_ = 1u;
  return true;
}

void DedicatedShooterServer::stop() {
  for (const auto& entry : clients_) {
    world_.removePlayer(entry.second.entity_id);
  }
  clients_.clear();
  endpoint_to_client_.clear();
  pending_shots_.clear();
  socket_.close();
  stats_.connected_clients = 0u;
}

void DedicatedShooterServer::sendPacket(const UdpEndpoint& dst,
                                        PacketType type,
                                        std::uint16_t client_id,
                                        const BitWriter& body) {
  if (!socket_.isOpen()) {
    return;
  }
  BitWriter out;
  writePacket(type, client_id, body, out);
  if (socket_.sendTo(dst, out.bytes().data(), out.bytes().size())) {
    stats_.packets_out += 1u;
    stats_.bytes_out += static_cast<std::uint64_t>(out.bytes().size());
  }
}

const WorldSnapshotPacket* DedicatedShooterServer::findBaseline(
    const ClientConn& c, Tick tick) const noexcept {
  if (tick == 0u) {
    return nullptr;
  }
  for (auto it = c.sent_snapshots.rbegin(); it != c.sent_snapshots.rend();
       ++it) {
    if (it->server_tick == tick) {
      return &(*it);
    }
  }
  return nullptr;
}

void DedicatedShooterServer::pollNetwork(double now_s) {
  if (!socket_.isOpen()) {
    return;
  }

  std::uint8_t buf[kMaxDatagramBytes];
  constexpr int kMaxPacketsPerPoll = 512;

  for (int i = 0; i < kMaxPacketsPerPoll; ++i) {
    UdpEndpoint src{};
    const int n = socket_.recvFrom(src, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    stats_.packets_in += 1u;
    stats_.bytes_in += static_cast<std::uint64_t>(n);

    BitReader in(buf, static_cast<std::size_t>(n));
    PacketHeader hdr{};
    if (!readPacketHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case PacketType::ClientHello: {
        ClientHelloPacket hello{};
        if (!decodeClientHello(in, hello)) {
          continue;
        }

        const auto ep_it = endpoint_to_client_.find(src);
        if (ep_it != endpoint_to_client_.end()) {
          const auto cl_it = clients_.find(ep_it->second);
          if (cl_it != clients_.end()) {
            ClientConn& conn = cl_it->second;
            conn.last_heard_s = now_s;

            Vec3 spawn_pos{0.0, 0.0, 14.0};
            if (const auto* slot = world_.findPlayer(conn.entity_id)) {
              spawn_pos = slot->character.position;
            }

            BitWriter body;
            const ServerWelcomePacket welcome{
                .assigned_client_id = conn.client_id,
                .assigned_entity_id = conn.entity_id,
                .tick_hz = cfg_.tick_hz,
                .spawn_position = spawn_pos,
            };
            encodeServerWelcome(welcome, body);
            sendPacket(src, PacketType::ServerWelcome, conn.client_id, body);
            continue;
          }
          endpoint_to_client_.erase(ep_it);
        }

        const std::uint16_t assigned_id = next_client_id_++;
        if (next_client_id_ == 0u) {
          next_client_id_ = 1u;
        }
        const std::uint16_t slot_index =
            static_cast<std::uint16_t>((assigned_id - 1u) % 16u);
        const double spawn_x = -6.0 + static_cast<double>(slot_index) * 1.5;
        const Vec3 spawn_pos{spawn_x, 0.0, 14.0};
        const EntityId entity_id =
            world_.spawnPlayer(spawn_pos, hello.requested_team);

        ClientConn conn{};
        conn.client_id = assigned_id;
        conn.entity_id = entity_id;
        conn.endpoint = src;
        conn.last_heard_s = now_s;
        conn.acked_snapshot_tick = 0u;
        clients_.emplace(assigned_id, std::move(conn));
        endpoint_to_client_[src] = assigned_id;

        BitWriter body;
        const ServerWelcomePacket welcome{
            .assigned_client_id = assigned_id,
            .assigned_entity_id = entity_id,
            .tick_hz = cfg_.tick_hz,
            .spawn_position = spawn_pos,
        };
        encodeServerWelcome(welcome, body);
        sendPacket(src, PacketType::ServerWelcome, assigned_id, body);
        stats_.connected_clients = clients_.size();
        break;
      }

      case PacketType::ClientInput: {
        ClientInputPacket inp{};
        if (!decodeClientInputPacket(in, inp)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        ClientConn& conn = it->second;
        conn.last_heard_s = now_s;
        if (inp.acked_snapshot_tick > conn.acked_snapshot_tick) {
          conn.acked_snapshot_tick = inp.acked_snapshot_tick;
        }
        world_.submitInput(conn.entity_id, inp.cmd);
        break;
      }

      case PacketType::Ping: {
        PingPongPacket ping{};
        if (!decodePingPong(in, ping)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it != clients_.end() && it->second.endpoint == src) {
          it->second.last_heard_s = now_s;
        }
        BitWriter body;
        encodePingPong(ping, body);
        sendPacket(src, PacketType::Pong, hdr.client_id, body);
        break;
      }

      case PacketType::ClientWorldAction: {
        ServerWorldEventsPacket pkt{};
        if (!decodeWorldEvents(in, pkt) || pkt.events.empty()) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        it->second.last_heard_s = now_s;
        BitWriter world_body;
        encodeWorldEvents(pkt, world_body);
        for (const auto& entry : clients_) {
          sendPacket(entry.second.endpoint, PacketType::ServerWorldEvents,
                     entry.second.client_id, world_body);
        }
        break;
      }

      case PacketType::ChatMessage: {
        ChatMessagePacket msg{};
        if (!decodeChatMessage(in, msg)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        ClientConn& conn = it->second;
        conn.last_heard_s = now_s;
        std::uint8_t sender_team = 0u;
        if (const auto* slot = world_.findPlayer(conn.entity_id)) {
          sender_team = slot->character.team_id;
        }
        msg.sender_entity_id = conn.entity_id;
        msg.sender_team_id = sender_team;
        BitWriter chat_body;
        encodeChatMessage(msg, chat_body);
        for (const auto& entry : clients_) {
          if (msg.channel == ChatChannel::Squad) {
            std::uint8_t peer_team = 0u;
            if (const auto* slot = world_.findPlayer(entry.second.entity_id)) {
              peer_team = slot->character.team_id;
            }
            if (peer_team != msg.sender_team_id) {
              continue;
            }
          }
          sendPacket(entry.second.endpoint, PacketType::ChatMessage,
                     entry.second.client_id, chat_body);
        }
        break;
      }

      case PacketType::Disconnect: {
        const auto it = clients_.find(hdr.client_id);
        if (it != clients_.end() && it->second.endpoint == src) {
          world_.removePlayer(it->second.entity_id);
          endpoint_to_client_.erase(it->second.endpoint);
          clients_.erase(it);
          stats_.connected_clients = clients_.size();
        }
        break;
      }

      default:
        break;
    }
  }
}

void DedicatedShooterServer::stepAndBroadcast(double now_s) {
  if (!socket_.isOpen()) {
    return;
  }

  // 1) Prune timed-out clients.
  if (cfg_.client_timeout_s > 0.0) {
    for (auto it = clients_.begin(); it != clients_.end();) {
      const ClientConn& conn = it->second;
      if (now_s - conn.last_heard_s > cfg_.client_timeout_s) {
        world_.removePlayer(conn.entity_id);
        endpoint_to_client_.erase(conn.endpoint);
        it = clients_.erase(it);
      } else {
        ++it;
      }
    }
  }
  stats_.connected_clients = clients_.size();

  // 2) Step authoritative fixed tick and record wall-clock cost.
  const auto step_start = std::chrono::steady_clock::now();
  world_.stepTick();
  const auto step_end = std::chrono::steady_clock::now();
  const double step_ms =
      std::chrono::duration<double, std::milli>(step_end - step_start).count();
  stats_.last_tick_ms = step_ms;
  stats_.max_tick_ms = std::max(stats_.max_tick_ms, step_ms);
  stats_.ticks_run = world_.currentTick();

  // 3) Assemble combat events from this tick.
  ServerCombatEventsPacket combat{};
  combat.server_tick = world_.currentTick();

  pending_shots_.clear();
  pending_shots_.reserve(world_.lastTickShots().size());
  for (const auto& shot : world_.lastTickShots()) {
    ShotFiredNetEvent ev{};
    ev.shooter_id = shot.shooter_id;
    ev.weapon_id = shot.weapon_id;
    ev.muzzle_pos = shot.muzzle_pos;
    ev.dir = shot.dir;
    pending_shots_.push_back(ev);
  }
  combat.shots = pending_shots_;
  combat.tracers = world_.lastTickTracers();
  combat.impacts = world_.lastTickImpacts();
  combat.detonations = world_.lastTickDetonations();

  const bool has_combat_events =
      !combat.shots.empty() || !combat.tracers.empty() ||
      !combat.impacts.empty() || !combat.detonations.empty();

  BitWriter combat_body;
  if (has_combat_events) {
    encodeCombatEvents(combat, combat_body);
  }

  // 4) Broadcast AoI-filtered delta snapshots and combat events per client.
  for (auto& entry : clients_) {
    ClientConn& conn = entry.second;
    const WorldSnapshotPacket snap = world_.buildSnapshotFor(conn.entity_id);
    const WorldSnapshotPacket* baseline =
        findBaseline(conn, conn.acked_snapshot_tick);

    BitWriter snap_body;
    encodeDeltaSnapshot(snap, baseline, snap_body);

    conn.sent_snapshots.push_back(snap);
    while (conn.sent_snapshots.size() > 32u) {
      conn.sent_snapshots.pop_front();
    }

    sendPacket(conn.endpoint, PacketType::ServerSnapshotDelta, conn.client_id,
               snap_body);
    if (has_combat_events) {
      sendPacket(conn.endpoint, PacketType::ServerCombatEvents, conn.client_id,
                 combat_body);
    }
  }
}

bool UdpShooterClient::connect(const UdpEndpoint& server_ep,
                               std::uint8_t team_id,
                               std::string* why) {
  disconnect();

  if (!socket_.openAndBind(0u, false, why)) {
    return false;
  }

  server_ep_ = server_ep;
  team_id_ = team_id;
  connected_ = false;
  client_id_ = 0u;
  local_entity_id_ = kInvalidEntityId;
  nonce_ = static_cast<std::uint32_t>(steadyClockMicros() & 0x7FFFFFFFu) | 1u;
  last_hello_s_ = -10.0;
  last_ping_s_ = 0.0;
  ping_token_ = 1u;
  rtt_ms_ = 0.0;
  last_received_snap_tick_ = 0u;
  received_snapshots_.clear();
  pending_world_events_.clear();
  pending_chat_messages_.clear();
  bytes_sent_ = 0u;
  bytes_received_ = 0u;

  sendHello(0.0);
  return true;
}

void UdpShooterClient::disconnect() {
  if (socket_.isOpen() && client_id_ != 0u) {
    BitWriter out;
    writePacket(PacketType::Disconnect, client_id_, BitWriter{}, out);
    if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
      bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
    }
  }
  socket_.close();
  connected_ = false;
  client_id_ = 0u;
  local_entity_id_ = kInvalidEntityId;
  last_received_snap_tick_ = 0u;
  received_snapshots_.clear();
  pending_world_events_.clear();
  pending_chat_messages_.clear();
}

void UdpShooterClient::sendHello(double now_s) {
  if (!socket_.isOpen()) {
    return;
  }

  BitWriter body;
  const ClientHelloPacket hello{
      .client_nonce = nonce_,
      .requested_team = team_id_,
  };
  encodeClientHello(hello, body);

  BitWriter out;
  writePacket(PacketType::ClientHello, client_id_, body, out);
  if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
    bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
  }
  last_hello_s_ = now_s;
}

const WorldSnapshotPacket* UdpShooterClient::findReceivedSnapshot(
    Tick tick) const noexcept {
  if (tick == 0u) {
    return nullptr;
  }
  for (const auto& snap : received_snapshots_) {
    if (snap.server_tick == tick) {
      return &snap;
    }
  }
  return nullptr;
}

void UdpShooterClient::poll(double now_s,
                            const spatial::Bvh3D& world,
                            std::vector<ServerCombatEventsPacket>& out_events) {
  if (!socket_.isOpen()) {
    return;
  }

  if (!connected_ && (last_hello_s_ < 0.0 || (now_s - last_hello_s_) >= 0.25)) {
    sendHello(now_s);
  }

  std::uint8_t buf[kMaxDatagramBytes];
  constexpr int kMaxPacketsPerPoll = 512;

  for (int i = 0; i < kMaxPacketsPerPoll; ++i) {
    UdpEndpoint src{};
    const int n = socket_.recvFrom(src, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    bytes_received_ += static_cast<std::uint64_t>(n);

    BitReader in(buf, static_cast<std::size_t>(n));
    PacketHeader hdr{};
    if (!readPacketHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case PacketType::ServerWelcome: {
        ServerWelcomePacket welcome{};
        if (!decodeServerWelcome(in, welcome)) {
          continue;
        }
        const bool was_connected = connected_;
        connected_ = true;
        client_id_ = welcome.assigned_client_id;
        if (!was_connected || local_entity_id_ != welcome.assigned_entity_id) {
          local_entity_id_ = welcome.assigned_entity_id;
          predicted_.init(local_entity_id_, welcome.spawn_position);
        }
        break;
      }

      case PacketType::ServerSnapshotDelta: {
        BitReader peek = in;
        (void)peek.readU32();  // server_tick
        (void)peek.readU64();  // server_time_s
        (void)peek.readU32();  // last_processed_input_seq
        const bool has_baseline = peek.readBool();
        Tick baseline_tick = 0u;
        if (has_baseline) {
          baseline_tick = peek.readU32();
        }
        if (peek.overflow()) {
          continue;
        }
        const WorldSnapshotPacket* baseline =
            has_baseline ? findReceivedSnapshot(baseline_tick) : nullptr;
        if (has_baseline && baseline == nullptr) {
          continue;
        }

        WorldSnapshotPacket decoded{};
        if (!decodeDeltaSnapshot(in, baseline, decoded)) {
          continue;
        }

        last_received_snap_tick_ = decoded.server_tick;
        received_snapshots_.push_back(decoded);
        while (received_snapshots_.size() > 32u) {
          received_snapshots_.pop_front();
        }
        predicted_.applyServerSnapshot(decoded, world);
        break;
      }

      case PacketType::ServerCombatEvents: {
        ServerCombatEventsPacket ev{};
        if (decodeCombatEvents(in, ev)) {
          out_events.push_back(std::move(ev));
        }
        break;
      }

      case PacketType::ServerWorldEvents: {
        ServerWorldEventsPacket ev{};
        if (decodeWorldEvents(in, ev)) {
          pending_world_events_.push_back(std::move(ev));
        }
        break;
      }

      case PacketType::ChatMessage: {
        ChatMessagePacket msg{};
        if (decodeChatMessage(in, msg)) {
          pending_chat_messages_.push_back(std::move(msg));
        }
        break;
      }

      case PacketType::Pong: {
        PingPongPacket pong{};
        if (!decodePingPong(in, pong)) {
          continue;
        }
        const std::uint64_t now_us = steadyClockMicros();
        if (now_us >= pong.timestamp_us) {
          const double sample_ms =
              static_cast<double>(now_us - pong.timestamp_us) * 1e-3;
          if (rtt_ms_ <= 0.0) {
            rtt_ms_ = sample_ms;
          } else {
            rtt_ms_ = rtt_ms_ * 0.75 + sample_ms * 0.25;
          }
        }
        break;
      }

      default:
        break;
    }
  }
}

InputCmd UdpShooterClient::sendInputTick(const InputCmd& raw_input,
                                         const spatial::Bvh3D& world,
                                         double dt_s,
                                         double now_s) {
  (void)now_s;
  InputCmd input = raw_input;
  input.client_rtt_ms =
      static_cast<std::uint16_t>(std::clamp(rtt_ms_, 0.0, 500.0));
  const InputCmd predicted_cmd = predicted_.sampleAndPredict(input, world, dt_s);

  if (socket_.isOpen()) {
    ClientInputPacket pkt{};
    pkt.cmd = predicted_cmd;
    pkt.acked_snapshot_tick = last_received_snap_tick_;

    BitWriter body;
    encodeClientInputPacket(pkt, body);

    BitWriter out;
    writePacket(PacketType::ClientInput, client_id_, body, out);
    if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
      bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
    }
  }
  return predicted_cmd;
}

void UdpShooterClient::sendPing(double now_s) {
  if (!socket_.isOpen()) {
    return;
  }

  const PingPongPacket ping{
      .token = ping_token_++,
      .timestamp_us = steadyClockMicros(),
  };
  BitWriter body;
  encodePingPong(ping, body);

  BitWriter out;
  writePacket(PacketType::Ping, client_id_, body, out);
  if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
    bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
  }
  last_ping_s_ = now_s;
}

void UdpShooterClient::sendWorldAction(const WorldSyncEvent& ev) {
  if (!socket_.isOpen()) {
    return;
  }
  ServerWorldEventsPacket pkt{};
  pkt.server_tick = last_received_snap_tick_;
  pkt.events.push_back(ev);
  BitWriter body;
  encodeWorldEvents(pkt, body);

  BitWriter out;
  writePacket(PacketType::ClientWorldAction, client_id_, body, out);
  if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
    bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
  }
}

std::vector<ServerWorldEventsPacket> UdpShooterClient::takeWorldEvents() {
  std::vector<ServerWorldEventsPacket> out;
  out.reserve(pending_world_events_.size());
  for (auto& pkt : pending_world_events_) {
    out.push_back(std::move(pkt));
  }
  pending_world_events_.clear();
  return out;
}

void UdpShooterClient::sendChatMessage(ChatChannel channel,
                                       const std::string& callsign,
                                       const std::string& text) {
  if (!socket_.isOpen()) {
    return;
  }
  ChatMessagePacket pkt{};
  pkt.channel = channel;
  pkt.sender_entity_id = local_entity_id_;
  pkt.sender_team_id = team_id_;
  pkt.sender_callsign = callsign;
  pkt.text = text;
  BitWriter body;
  encodeChatMessage(pkt, body);

  BitWriter out;
  writePacket(PacketType::ChatMessage, client_id_, body, out);
  if (socket_.sendTo(server_ep_, out.bytes().data(), out.bytes().size())) {
    bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
  }
}

std::vector<ChatMessagePacket> UdpShooterClient::takeChatMessages() {
  std::vector<ChatMessagePacket> out;
  out.reserve(pending_chat_messages_.size());
  for (auto& msg : pending_chat_messages_) {
    out.push_back(std::move(msg));
  }
  pending_chat_messages_.clear();
  return out;
}

}  // namespace shooter::net
