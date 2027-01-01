// 겹치는 부분을 한 번만 들고 있는 보관소 (#471)
#include "onpdf/core/byte_store.h"

#include <gtest/gtest.h>
#include <random>

namespace onpdf {
namespace {

std::vector<std::uint8_t> noise(std::size_t size, unsigned seed) {
  std::mt19937 rng(seed);
  std::vector<std::uint8_t> out(size);
  for (auto& b : out) b = static_cast<std::uint8_t>(rng());
  return out;
}

TEST(ByteStore, SharesEverythingButTheChange) {
  ByteStore store;
  const auto first = noise(2 << 20, 1);
  auto second = first;
  second.insert(second.begin() + 700'000, {1, 2, 3, 4, 5});  // 뒤가 모두 밀린다
  second.erase(second.begin() + 1'500'000, second.begin() + 1'500'100);
  auto a = store.add(first);
  EXPECT_EQ(store.stored_bytes(), first.size());
  auto b = store.add(second);
  EXPECT_LT(store.stored_bytes(), first.size() + 4 * ByteStore::kMaxChunk);
  EXPECT_EQ(ByteStore::get(a), first);
  EXPECT_EQ(ByteStore::get(b), second);
  store.release(a);
  EXPECT_EQ(ByteStore::get(b), second) << "나눠 쓰던 조각은 남는다";
  EXPECT_EQ(store.stored_bytes(), second.size());
  store.release(b);
  EXPECT_EQ(store.stored_bytes(), 0u);
}

TEST(ByteStore, EdgeSizesAndRepeats) {
  ByteStore store;
  for (const std::size_t size :
       {std::size_t{0}, std::size_t{1}, ByteStore::kMinChunk - 1, ByteStore::kMinChunk,
        ByteStore::kMinChunk + 1, ByteStore::kMaxChunk, ByteStore::kMaxChunk + 1}) {
    SCOPED_TRACE(size);
    const auto bytes = noise(size, 7);
    auto entry = store.add(bytes);
    EXPECT_EQ(entry.size(), size);
    EXPECT_EQ(ByteStore::get(entry), bytes);
    store.release(entry);
    EXPECT_EQ(store.stored_bytes(), 0u);
  }
  // 한 덩어리 안에서도 같은 조각은 한 번만
  const std::vector<std::uint8_t> zeros(10 * ByteStore::kMaxChunk, 0);
  auto entry = store.add(zeros);
  EXPECT_LE(store.stored_bytes(), ByteStore::kMaxChunk);
  EXPECT_EQ(ByteStore::get(entry), zeros);
}

}  // namespace
}  // namespace onpdf
