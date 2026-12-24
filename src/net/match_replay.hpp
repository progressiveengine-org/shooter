// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "gameplay/inventory_and_modes.hpp"
#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"

namespace shooter::net {

inline constexpr std::uint32_t kReplayMagic = 0x52504C59u;  // "RPLY"
inline constexpr std::uint16_t kReplayVersion = 1;

struct ReplayFrame {
  Tick tick = 0;
  double server_time_s = 0.0;
  WorldSnapshotPacket snapshot{};
  ServerCombatEventsPacket combat_events{};
};

/**
 * Compact binary match replay recorder & deterministic playback engine
 * (supports Killcam scrubbing and post-match netcode/hitbox auditing).
 */
class MatchReplayRecorder {
 public:
  void clear();
  void setMaxFrames(std::size_t max_frames) noexcept { max_frames_ = max_frames; }

  void recordFrame(const WorldSnapshotPacket& snap,
                   const ServerCombatEventsPacket& events);

  [[nodiscard]] std::vector<std::uint8_t> serialize() const;
  bool saveToFile(const std::string& path, std::string* why = nullptr) const;

  [[nodiscard]] std::size_t frameCount() const noexcept { return frames_.size(); }
  [[nodiscard]] const std::vector<ReplayFrame>& frames() const noexcept { return frames_; }

 private:
  std::size_t max_frames_ = 3600;  // 60 seconds at 60 Hz
  std::vector<ReplayFrame> frames_;
};

class MatchReplayPlayer {
 public:
  bool deserialize(const std::uint8_t* data, std::size_t size);
  bool loadFromFile(const std::string& path, std::string* why = nullptr);

  [[nodiscard]] std::size_t frameCount() const noexcept { return frames_.size(); }
  [[nodiscard]] const ReplayFrame* frameAt(std::size_t index) const noexcept;
  [[nodiscard]] const ReplayFrame* findByTick(Tick tick) const noexcept;

  /** Extracts the last `window_frames` ending at `end_tick` for a Killcam clip. */
  [[nodiscard]] std::vector<ReplayFrame> extractKillcamWindow(
      Tick end_tick, std::size_t window_frames = 180) const;

 private:
  std::vector<ReplayFrame> frames_;
};

// ---------------------------------------------------------------------------
// BaseApp Persistent Player Stash Store (Extraction Persistence Across Restarts)
// ---------------------------------------------------------------------------

struct PersistentPlayerProfile {
  std::string account_id;
  std::uint32_t stash_credits = 0;
  std::vector<gameplay::AttachmentKind> unlocked_attachments;
  std::vector<gameplay::LootItem> stash_items;
  std::uint32_t raids_extracted = 0;
  std::uint32_t kills_total = 0;
};

/**
 * Lightweight BaseApp persistence store saving and restoring extracted player
 * credits, gear, and stash items across server restarts.
 */
class PlayerStashStore {
 public:
  void clear();

  PersistentPlayerProfile& getOrCreate(const std::string& account_id);
  [[nodiscard]] const PersistentPlayerProfile* find(
      const std::string& account_id) const noexcept;

  /** Transfers a player's extracted raid loot and credits into persistent stash. */
  void commitExtraction(const std::string& account_id,
                        const gameplay::PlayerInventory& inv,
                        std::uint32_t bonus_credits = 0);

  [[nodiscard]] std::vector<std::uint8_t> serialize() const;
  bool deserialize(const std::uint8_t* data, std::size_t size);

  bool saveToFile(const std::string& path, std::string* why = nullptr) const;
  bool loadFromFile(const std::string& path, std::string* why = nullptr);

  [[nodiscard]] std::size_t profileCount() const noexcept { return profiles_.size(); }

 private:
  std::unordered_map<std::string, PersistentPlayerProfile> profiles_;
};

}  // namespace shooter::net
