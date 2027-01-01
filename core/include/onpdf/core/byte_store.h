#pragma once

// 서로 비슷한 큰 바이트 덩어리들을 겹치는 부분은 한 번만 들고 보관한다 (#471 — 실행 취소용 문서
// 상태). 내용으로 경계를 정하는 조각으로 나누므로 중간에 몇 바이트가 끼거나 빠져도 나머지 조각은
// 그대로 겹친다. 조각은 해시로 찾고 **바이트를 비교해** 같을 때만 나눠 쓴다. Qt·PDFium 없음. 한
// 스레드용

#include <cstddef>
#include <cstdint>
#include <list>
#include <span>
#include <unordered_map>
#include <vector>

namespace onpdf {

class ByteStore {
  struct Chunk {
    std::vector<std::uint8_t> bytes;
    std::uint64_t hash = 0;
    int users = 0;
  };
  using Pool = std::list<Chunk>;

 public:
  // 보관한 덩어리 하나. 다 쓰면 release 에 넘긴다 (그 전에 ByteStore 가 사라지면 그냥 버려도 된다)
  class Entry {
   public:
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

   private:
    friend class ByteStore;
    std::vector<Pool::iterator> chunks_;
    std::size_t size_ = 0;
  };

  [[nodiscard]] Entry add(std::span<const std::uint8_t> bytes);
  [[nodiscard]] static std::vector<std::uint8_t> get(const Entry& entry);
  void release(Entry& entry) noexcept;

  // 실제로 들고 있는 바이트 (겹친 조각은 한 번만 센다)
  [[nodiscard]] std::size_t stored_bytes() const noexcept { return stored_; }

  static constexpr std::size_t kMinChunk = std::size_t{8} << 10;
  static constexpr std::size_t kMaxChunk = std::size_t{128} << 10;

 private:
  Pool pool_;
  std::unordered_multimap<std::uint64_t, Pool::iterator> by_hash_;
  std::size_t stored_ = 0;
};

}  // namespace onpdf
