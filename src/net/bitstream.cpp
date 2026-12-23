// SPDX-License-Identifier: AGPL-3.0-only
#include "net/bitstream.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace shooter::net {

void BitWriter::clear() noexcept {
  buffer_.clear();
  bit_pos_ = 0;
}

void BitWriter::writeBits(std::uint64_t value, int bit_count) {
  if (bit_count <= 0) {
    return;
  }
  if (bit_count > 64) {
    bit_count = 64;
  }
  if (bit_count < 64) {
    value &= ((std::uint64_t{1} << bit_count) - 1u);
  }

  const std::size_t needed_bytes =
      (bit_pos_ + static_cast<std::size_t>(bit_count) + 7u) / 8u;
  if (buffer_.size() < needed_bytes) {
    buffer_.resize(needed_bytes, 0u);
  }

  int remaining = bit_count;
  while (remaining > 0) {
    const std::size_t byte_index = bit_pos_ >> 3;
    const std::size_t bit_offset = bit_pos_ & 7u;
    const int avail = 8 - static_cast<int>(bit_offset);
    const int take = std::min(remaining, avail);
    const std::uint64_t mask =
        (take == 8) ? 0xFFu : ((std::uint64_t{1} << take) - 1u);
    buffer_[byte_index] |= static_cast<std::uint8_t>(
        (value & mask) << static_cast<std::size_t>(bit_offset));
    value >>= take;
    bit_pos_ += static_cast<std::size_t>(take);
    remaining -= take;
  }
}

void BitWriter::writeQuantizedFloat(double value, double min_val, double max_val,
                                    int bit_count) {
  if (bit_count <= 0) {
    return;
  }
  if (bit_count > 32) {
    bit_count = 32;
  }
  const std::uint64_t max_quant =
      (bit_count >= 32) ? 0xFFFFFFFFULL : ((std::uint64_t{1} << bit_count) - 1u);
  if (!(min_val < max_val) || !std::isfinite(min_val) ||
      !std::isfinite(max_val)) {
    writeBits(0u, bit_count);
    return;
  }

  double clamped = value;
  if (!std::isfinite(clamped)) {
    clamped = min_val;
  } else {
    clamped = std::clamp(clamped, min_val, max_val);
  }

  const double norm = (clamped - min_val) / (max_val - min_val);
  double scaled = norm * static_cast<double>(max_quant);
  if (scaled < 0.0) {
    scaled = 0.0;
  } else if (scaled > static_cast<double>(max_quant)) {
    scaled = static_cast<double>(max_quant);
  }
  const std::uint64_t q = static_cast<std::uint64_t>(std::llround(scaled));
  writeBits(std::min(q, max_quant), bit_count);
}

BitReader::BitReader(const std::uint8_t* data, std::size_t byte_len) noexcept
    : data_(data),
      total_bits_(data != nullptr ? byte_len * 8u : 0u),
      bit_pos_(0),
      overflow_(false) {}

std::uint64_t BitReader::readBits(int bit_count) noexcept {
  if (bit_count <= 0) {
    return 0u;
  }
  if (bit_count > 64) {
    overflow_ = true;
    return 0u;
  }
  const std::size_t count = static_cast<std::size_t>(bit_count);
  if (bit_pos_ + count > total_bits_ || data_ == nullptr) {
    overflow_ = true;
    return 0u;
  }

  std::uint64_t result = 0u;
  int shift = 0;
  int remaining = bit_count;
  while (remaining > 0) {
    const std::size_t byte_index = bit_pos_ >> 3;
    const std::size_t bit_offset = bit_pos_ & 7u;
    const int avail = 8 - static_cast<int>(bit_offset);
    const int take = std::min(remaining, avail);
    const unsigned mask = (take == 8) ? 0xFFu : ((1u << take) - 1u);
    const std::uint64_t chunk =
        (static_cast<std::uint64_t>(data_[byte_index]) >> bit_offset) & mask;
    result |= chunk << shift;
    bit_pos_ += static_cast<std::size_t>(take);
    shift += take;
    remaining -= take;
  }
  return result;
}

double BitReader::readQuantizedFloat(double min_val, double max_val,
                                     int bit_count) noexcept {
  if (bit_count <= 0) {
    return min_val;
  }
  if (bit_count > 32) {
    bit_count = 32;
  }
  const std::uint64_t max_quant =
      (bit_count >= 32) ? 0xFFFFFFFFULL : ((std::uint64_t{1} << bit_count) - 1u);
  const std::uint64_t q = readBits(bit_count) & max_quant;
  if (overflow_ || max_quant == 0u || !(min_val < max_val) ||
      !std::isfinite(min_val) || !std::isfinite(max_val)) {
    return min_val;
  }
  const double t = static_cast<double>(q) / static_cast<double>(max_quant);
  return min_val + t * (max_val - min_val);
}

}  // namespace shooter::net
