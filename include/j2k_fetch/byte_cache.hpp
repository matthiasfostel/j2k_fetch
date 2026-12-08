// Reads a RangeSource in aligned blocks and keeps them, so that parsing many
// small marker segments costs few requests.
#pragma once
#include <cstdint>
#include <map>
#include <vector>

#include "j2k_fetch/range_source.hpp"

namespace j2kf {

class ByteCache {
 public:
  explicit ByteCache(RangeSource& source, uint64_t block_size = 16 * 1024);

  // Copies `length` bytes at `offset`. Returns false when the resource ends first.
  bool get(uint64_t offset, uint64_t length, uint8_t* out);
  bool get(uint64_t offset, std::vector<uint8_t>& out, uint64_t length);

  uint8_t u8(uint64_t offset);
  uint16_t u16(uint64_t offset);
  uint32_t u32(uint64_t offset);
  uint64_t u64(uint64_t offset);

  // Loads the blocks covering [offset, offset+length) with one read of the
  // source, so later get() calls in that span cost no request.
  void prefetch(uint64_t offset, uint64_t length);

  // True when the byte at `offset` is already loaded (or known to be past the end).
  bool has(uint64_t offset) const;

  std::optional<uint64_t> size() const { return source_.size(); }
  uint64_t block_size() const { return block_size_; }
  RangeSource& source() { return source_; }

 private:
  const std::vector<uint8_t>* block(uint64_t index);

  RangeSource& source_;
  uint64_t block_size_;
  std::map<uint64_t, std::vector<uint8_t>> blocks_;
};

// Thrown by the u8/u16/u32/u64 readers when the resource ends.
class truncated_error : public fetch_error {
 public:
  using fetch_error::fetch_error;
};

}  // namespace j2kf
