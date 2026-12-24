// SPDX-License-Identifier: AGPL-3.0-only
#include "net/match_replay.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::net {

namespace {

constexpr std::uint32_t kStashMagic = 0x53545348u;  // "STSH"
constexpr std::uint16_t kStashVersion = 1u;
constexpr std::size_t kMaxReplayFrames = 1000000u;
constexpr std::size_t kMaxStashProfiles = 100000u;
constexpr std::size_t kMaxStashItems = 100000u;
constexpr std::size_t kMaxStashAttachments = 4096u;
constexpr std::size_t kMaxStashStringBytes = 65535u;

void writeStashString(const std::string& s, BitWriter& out) {
  const std::size_t len = std::min<std::size_t>(s.size(), kMaxStashStringBytes);
  out.writeU32(static_cast<std::uint32_t>(len));
  for (std::size_t i = 0u; i < len; ++i) {
    out.writeU8(static_cast<std::uint8_t>(s[i]));
  }
}

bool readStashString(BitReader& in, std::string& out) {
  out.clear();
  const std::uint32_t len = in.readU32();
  if (in.overflow() || static_cast<std::size_t>(len) > kMaxStashStringBytes ||
      in.bitsRemaining() / 8u < static_cast<std::size_t>(len)) {
    return false;
  }
  out.resize(static_cast<std::size_t>(len));
  for (std::size_t i = 0u; i < static_cast<std::size_t>(len); ++i) {
    out[i] = static_cast<char>(in.readU8());
  }
  return !in.overflow();
}

std::uint32_t addCreditsClamped(std::uint32_t a, std::uint32_t b) noexcept {
  const std::uint64_t sum = static_cast<std::uint64_t>(a) +
                            static_cast<std::uint64_t>(b);
  const std::uint64_t max_val = std::numeric_limits<std::uint32_t>::max();
  return static_cast<std::uint32_t>(std::min(sum, max_val));
}

}  // namespace

// ============================================================================
// MatchReplayRecorder
// ============================================================================

void MatchReplayRecorder::clear() {
  frames_.clear();
}

void MatchReplayRecorder::recordFrame(const WorldSnapshotPacket& snap,
                                      const ServerCombatEventsPacket& events) {
  ReplayFrame frame{};
  frame.tick = snap.server_tick;
  frame.server_time_s = snap.server_time_s;
  frame.snapshot = snap;
  frame.combat_events = events;
  frames_.push_back(std::move(frame));

  if (frames_.size() > max_frames_) {
    const std::size_t excess = frames_.size() - max_frames_;
    frames_.erase(frames_.begin(),
                  frames_.begin() + static_cast<std::ptrdiff_t>(excess));
  }
}

std::vector<std::uint8_t> MatchReplayRecorder::serialize() const {
  BitWriter out;
  out.writeU32(kReplayMagic);
  out.writeU16(kReplayVersion);
  out.writeU32(static_cast<std::uint32_t>(frames_.size()));
  for (const ReplayFrame& f : frames_) {
    encodeSnapshot(f.snapshot, out);
    encodeCombatEvents(f.combat_events, out);
  }
  return out.bytes();
}

bool MatchReplayRecorder::saveToFile(const std::string& path,
                                     std::string* why) const {
  const std::vector<std::uint8_t> data = serialize();
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.is_open()) {
    if (why != nullptr) {
      *why = "failed to open replay file for writing: " + path;
    }
    return false;
  }
  if (!data.empty()) {
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
  }
  file.flush();
  if (!file.good()) {
    if (why != nullptr) {
      *why = "failed to write replay file: " + path;
    }
    return false;
  }
  return true;
}

// ============================================================================
// MatchReplayPlayer
// ============================================================================

bool MatchReplayPlayer::deserialize(const std::uint8_t* data,
                                    std::size_t size) {
  frames_.clear();
  if (data == nullptr || size < 10u) {
    return false;
  }

  BitReader in(data, size);
  const std::uint32_t magic = in.readU32();
  const std::uint16_t version = in.readU16();
  const std::uint32_t frame_count = in.readU32();
  if (in.overflow() || magic != kReplayMagic || version != kReplayVersion ||
      frame_count > kMaxReplayFrames) {
    return false;
  }

  frames_.reserve(static_cast<std::size_t>(frame_count));
  for (std::uint32_t i = 0u; i < frame_count; ++i) {
    ReplayFrame frame{};
    if (!decodeSnapshot(in, frame.snapshot)) {
      frames_.clear();
      return false;
    }
    if (!decodeCombatEvents(in, frame.combat_events)) {
      frames_.clear();
      return false;
    }
    frame.tick = frame.snapshot.server_tick;
    frame.server_time_s = frame.snapshot.server_time_s;
    frames_.push_back(std::move(frame));
  }

  if (in.overflow()) {
    frames_.clear();
    return false;
  }
  return true;
}

bool MatchReplayPlayer::loadFromFile(const std::string& path,
                                     std::string* why) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    if (why != nullptr) {
      *why = "failed to open replay file for reading: " + path;
    }
    return false;
  }
  const std::streamoff end_pos = file.tellg();
  if (end_pos <= 0) {
    if (why != nullptr) {
      *why = "replay file is empty or unreadable: " + path;
    }
    return false;
  }
  file.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> buf(static_cast<std::size_t>(end_pos));
  file.read(reinterpret_cast<char*>(buf.data()),
            static_cast<std::streamsize>(buf.size()));
  if (!file.good()) {
    if (why != nullptr) {
      *why = "failed to read replay file: " + path;
    }
    return false;
  }
  if (!deserialize(buf.data(), buf.size())) {
    if (why != nullptr) {
      *why = "invalid replay payload: " + path;
    }
    return false;
  }
  return true;
}

const ReplayFrame* MatchReplayPlayer::frameAt(std::size_t index) const noexcept {
  if (index >= frames_.size()) {
    return nullptr;
  }
  return &frames_[index];
}

const ReplayFrame* MatchReplayPlayer::findByTick(Tick tick) const noexcept {
  if (frames_.empty()) {
    return nullptr;
  }
  const auto it =
      std::lower_bound(frames_.begin(), frames_.end(), tick,
                       [](const ReplayFrame& f, Tick t) { return f.tick < t; });
  if (it != frames_.end() && it->tick == tick) {
    return &(*it);
  }
  return nullptr;
}

std::vector<ReplayFrame> MatchReplayPlayer::extractKillcamWindow(
    Tick end_tick, std::size_t window_frames) const {
  if (frames_.empty() || window_frames == 0u) {
    return {};
  }
  const auto end_it =
      std::upper_bound(frames_.begin(), frames_.end(), end_tick,
                       [](Tick t, const ReplayFrame& f) { return t < f.tick; });
  if (end_it == frames_.begin()) {
    return {};
  }
  const std::size_t count =
      static_cast<std::size_t>(end_it - frames_.begin());
  const std::size_t start =
      (count > window_frames) ? (count - window_frames) : 0u;
  return std::vector<ReplayFrame>(
      frames_.begin() + static_cast<std::ptrdiff_t>(start), end_it);
}

// ============================================================================
// PlayerStashStore
// ============================================================================

void PlayerStashStore::clear() {
  profiles_.clear();
}

PersistentPlayerProfile& PlayerStashStore::getOrCreate(
    const std::string& account_id) {
  const auto it = profiles_.find(account_id);
  if (it != profiles_.end()) {
    return it->second;
  }
  PersistentPlayerProfile profile{};
  profile.account_id = account_id;
  auto [inserted, _] =
      profiles_.emplace(account_id, std::move(profile));
  return inserted->second;
}

const PersistentPlayerProfile* PlayerStashStore::find(
    const std::string& account_id) const noexcept {
  const auto it = profiles_.find(account_id);
  if (it == profiles_.end()) {
    return nullptr;
  }
  return &it->second;
}

void PlayerStashStore::commitExtraction(const std::string& account_id,
                                        const gameplay::PlayerInventory& inv,
                                        std::uint32_t bonus_credits) {
  PersistentPlayerProfile& profile = getOrCreate(account_id);
  const std::uint32_t loot_credits = inv.backpackValue();
  profile.stash_credits = addCreditsClamped(profile.stash_credits, loot_credits);
  profile.stash_credits =
      addCreditsClamped(profile.stash_credits, bonus_credits);

  for (const gameplay::LootItem& item : inv.backpack) {
    profile.stash_items.push_back(item);
  }

  for (const gameplay::AttachmentKind att : inv.primary_attachments) {
    if (std::find(profile.unlocked_attachments.begin(),
                  profile.unlocked_attachments.end(),
                  att) == profile.unlocked_attachments.end()) {
      profile.unlocked_attachments.push_back(att);
    }
  }

  profile.raids_extracted += 1u;
}

std::vector<std::uint8_t> PlayerStashStore::serialize() const {
  std::vector<const PersistentPlayerProfile*> ordered;
  ordered.reserve(profiles_.size());
  for (const auto& entry : profiles_) {
    ordered.push_back(&entry.second);
  }
  std::sort(ordered.begin(), ordered.end(),
            [](const PersistentPlayerProfile* a,
               const PersistentPlayerProfile* b) {
              return a->account_id < b->account_id;
            });

  BitWriter out;
  out.writeU32(kStashMagic);
  out.writeU16(kStashVersion);
  out.writeU32(static_cast<std::uint32_t>(ordered.size()));

  for (const PersistentPlayerProfile* profile : ordered) {
    writeStashString(profile->account_id, out);
    out.writeU32(profile->stash_credits);
    out.writeU32(profile->raids_extracted);
    out.writeU32(profile->kills_total);

    const std::size_t att_count = std::min<std::size_t>(
        profile->unlocked_attachments.size(), kMaxStashAttachments);
    out.writeU32(static_cast<std::uint32_t>(att_count));
    for (std::size_t i = 0u; i < att_count; ++i) {
      out.writeU8(
          static_cast<std::uint8_t>(profile->unlocked_attachments[i]));
    }

    const std::size_t item_count = std::min<std::size_t>(
        profile->stash_items.size(), kMaxStashItems);
    out.writeU32(static_cast<std::uint32_t>(item_count));
    for (std::size_t i = 0u; i < item_count; ++i) {
      const gameplay::LootItem& item = profile->stash_items[i];
      out.writeU32(item.item_id);
      out.writeU8(static_cast<std::uint8_t>(item.kind));
      out.writeU16(item.subtype);
      out.writeU16(item.quantity);
      out.writeU32(item.value_credits);
      writeStashString(item.label, out);
    }
  }
  return out.bytes();
}

bool PlayerStashStore::deserialize(const std::uint8_t* data, std::size_t size) {
  profiles_.clear();
  if (data == nullptr || size < 10u) {
    return false;
  }

  BitReader in(data, size);
  const std::uint32_t magic = in.readU32();
  const std::uint16_t version = in.readU16();
  const std::uint32_t profile_count = in.readU32();
  if (in.overflow() || magic != kStashMagic || version != kStashVersion ||
      static_cast<std::size_t>(profile_count) > kMaxStashProfiles) {
    return false;
  }

  std::unordered_map<std::string, PersistentPlayerProfile> loaded;
  loaded.reserve(static_cast<std::size_t>(profile_count));

  for (std::uint32_t p = 0u; p < profile_count; ++p) {
    PersistentPlayerProfile profile{};
    if (!readStashString(in, profile.account_id)) {
      profiles_.clear();
      return false;
    }
    if (profile.account_id.empty()) {
      profiles_.clear();
      return false;
    }
    profile.stash_credits = in.readU32();
    profile.raids_extracted = in.readU32();
    profile.kills_total = in.readU32();
    if (in.overflow()) {
      profiles_.clear();
      return false;
    }

    const std::uint32_t att_count = in.readU32();
    if (in.overflow() ||
        static_cast<std::size_t>(att_count) > kMaxStashAttachments ||
        in.bitsRemaining() / 8u < static_cast<std::size_t>(att_count)) {
      profiles_.clear();
      return false;
    }
    profile.unlocked_attachments.reserve(static_cast<std::size_t>(att_count));
    for (std::uint32_t i = 0u; i < att_count; ++i) {
      profile.unlocked_attachments.push_back(
          static_cast<gameplay::AttachmentKind>(in.readU8()));
    }
    if (in.overflow()) {
      profiles_.clear();
      return false;
    }

    const std::uint32_t item_count = in.readU32();
    if (in.overflow() ||
        static_cast<std::size_t>(item_count) > kMaxStashItems ||
        in.bitsRemaining() / 8u <
            static_cast<std::size_t>(item_count) * 17u) {
      profiles_.clear();
      return false;
    }
    profile.stash_items.reserve(static_cast<std::size_t>(item_count));
    for (std::uint32_t i = 0u; i < item_count; ++i) {
      gameplay::LootItem item{};
      item.item_id = in.readU32();
      item.kind = static_cast<gameplay::LootItemKind>(in.readU8());
      item.subtype = in.readU16();
      item.quantity = in.readU16();
      item.value_credits = in.readU32();
      if (in.overflow() || !readStashString(in, item.label)) {
        profiles_.clear();
        return false;
      }
      profile.stash_items.push_back(std::move(item));
    }
    if (in.overflow()) {
      profiles_.clear();
      return false;
    }

    const std::string key = profile.account_id;
    loaded[key] = std::move(profile);
  }

  profiles_ = std::move(loaded);
  return true;
}

bool PlayerStashStore::saveToFile(const std::string& path,
                                  std::string* why) const {
  const std::vector<std::uint8_t> data = serialize();
  const std::string tmp_path = path + ".tmp";
  {
    std::ofstream file(tmp_path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
      if (why != nullptr) {
        *why = "failed to open stash temp file: " + tmp_path;
      }
      return false;
    }
    if (!data.empty()) {
      file.write(reinterpret_cast<const char*>(data.data()),
                 static_cast<std::streamsize>(data.size()));
    }
    file.flush();
    if (!file.good()) {
      if (why != nullptr) {
        *why = "failed to write stash temp file: " + tmp_path;
      }
      return false;
    }
  }
  if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
    (void)std::remove(tmp_path.c_str());
    if (why != nullptr) {
      *why = "failed to rename stash temp file into place: " + path;
    }
    return false;
  }
  return true;
}

bool PlayerStashStore::loadFromFile(const std::string& path,
                                    std::string* why) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    if (why != nullptr) {
      *why = "failed to open stash file: " + path;
    }
    return false;
  }
  const std::streamoff end_pos = file.tellg();
  if (end_pos <= 0) {
    if (why != nullptr) {
      *why = "stash file is empty or unreadable: " + path;
    }
    return false;
  }
  file.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> buf(static_cast<std::size_t>(end_pos));
  file.read(reinterpret_cast<char*>(buf.data()),
            static_cast<std::streamsize>(buf.size()));
  if (!file.good()) {
    if (why != nullptr) {
      *why = "failed to read stash file: " + path;
    }
    return false;
  }
  if (!deserialize(buf.data(), buf.size())) {
    if (why != nullptr) {
      *why = "invalid stash payload: " + path;
    }
    return false;
  }
  return true;
}

}  // namespace shooter::net
