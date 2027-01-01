#include "onpdf/core/byte_store.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace onpdf {
namespace {

// 평균 조각 크기 ≈ kMinChunk + 2^13
constexpr std::uint64_t kBoundaryMask = std::uint64_t{0x1FFF} << 48;

constexpr std::uint64_t mix(std::uint64_t x) noexcept {  // splitmix64
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

constexpr std::array<std::uint64_t, 256> kGear = [] {
  std::array<std::uint64_t, 256> table{};
  for (std::size_t i = 0; i < table.size(); ++i) table[i] = mix(i);
  return table;
}();

// 다음 조각의 길이. 경계는 앞 64바이트의 내용만으로 정해진다
std::size_t next_chunk(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() <= ByteStore::kMinChunk) return bytes.size();
  const std::size_t end = std::min(bytes.size(), ByteStore::kMaxChunk);
  std::uint64_t h = 0;
  for (std::size_t i = ByteStore::kMinChunk - 64; i < end; ++i) {
    h = (h << 1) + kGear[bytes[i]];
    if (i >= ByteStore::kMinChunk && (h & kBoundaryMask) == 0) return i + 1;
  }
  return end;
}

std::uint64_t hash_of(std::span<const std::uint8_t> bytes) noexcept {
  std::uint64_t h = bytes.size();
  std::size_t i = 0;
  for (; i + 8 <= bytes.size(); i += 8) {
    std::uint64_t word = 0;
    std::memcpy(&word, bytes.data() + i, 8);
    h = (h ^ word) * 0x9FB21C651E98DF25ULL;
    h ^= h >> 32;
  }
  for (; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 0x100000001B3ULL;
  return mix(h);
}

}  // namespace

ByteStore::Entry ByteStore::add(std::span<const std::uint8_t> bytes) {
  Entry entry;
  entry.size_ = bytes.size();
  while (!bytes.empty()) {
    const std::span<const std::uint8_t> piece = bytes.first(next_chunk(bytes));
    bytes = bytes.subspan(piece.size());
    const std::uint64_t hash = hash_of(piece);
    auto found = pool_.end();
    const auto [from, to] = by_hash_.equal_range(hash);
    for (auto it = from; it != to; ++it) {
      if (std::ranges::equal(it->second->bytes, piece)) {
        found = it->second;
        break;
      }
    }
    if (found == pool_.end()) {
      pool_.push_back({std::vector<std::uint8_t>(piece.begin(), piece.end()), hash, 0});
      found = std::prev(pool_.end());
      by_hash_.emplace(hash, found);
      stored_ += piece.size();
    }
    ++found->users;
    entry.chunks_.push_back(found);
  }
  return entry;
}

std::vector<std::uint8_t> ByteStore::get(const Entry& entry) {
  std::vector<std::uint8_t> out;
  out.reserve(entry.size_);
  for (const auto& chunk : entry.chunks_)
    out.insert(out.end(), chunk->bytes.begin(), chunk->bytes.end());
  return out;
}

void ByteStore::release(Entry& entry) noexcept {
  for (const auto& chunk : entry.chunks_) {
    if (--chunk->users > 0) continue;
    const auto [from, to] = by_hash_.equal_range(chunk->hash);
    for (auto it = from; it != to; ++it) {
      if (it->second == chunk) {
        by_hash_.erase(it);
        break;
      }
    }
    stored_ -= chunk->bytes.size();
    pool_.erase(chunk);
  }
  entry.chunks_.clear();
  entry.size_ = 0;
}

}  // namespace onpdf
