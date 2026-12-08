#include "j2k_fetch/byte_cache.hpp"

#include <algorithm>
#include <cstring>
#include <string>

namespace j2kf {

ByteCache::ByteCache(RangeSource& source, uint64_t block_size)
    : source_(source), block_size_(block_size ? block_size : 1) {}

const std::vector<uint8_t>* ByteCache::block(uint64_t index) {
  auto it = blocks_.find(index);
  if (it == blocks_.end()) {
    it = blocks_.emplace(index, source_.read(index * block_size_, block_size_)).first;
  }
  return &it->second;
}

bool ByteCache::has(uint64_t offset) const {
  if (source_.size() && offset >= *source_.size()) return true;
  return blocks_.count(offset / block_size_) != 0;
}

void ByteCache::prefetch(uint64_t offset, uint64_t length) {
  if (length == 0) return;
  uint64_t first = offset / block_size_;
  uint64_t last = (offset + length - 1) / block_size_;
  while (first <= last && blocks_.count(first)) ++first;
  while (last > first && blocks_.count(last)) --last;
  if (first > last) return;
  std::vector<uint8_t> data = source_.read(first * block_size_, (last - first + 1) * block_size_);
  for (uint64_t b = first; b <= last; ++b) {
    const uint64_t start = (b - first) * block_size_;
    std::vector<uint8_t> chunk;
    if (start < data.size()) {
      const uint64_t end = std::min<uint64_t>(data.size(), start + block_size_);
      chunk.assign(data.begin() + static_cast<std::ptrdiff_t>(start),
                   data.begin() + static_cast<std::ptrdiff_t>(end));
    }
    blocks_[b] = std::move(chunk);
  }
}

bool ByteCache::get(uint64_t offset, uint64_t length, uint8_t* out) {
  while (length > 0) {
    const uint64_t index = offset / block_size_;
    const uint64_t within = offset % block_size_;
    const std::vector<uint8_t>* b = block(index);
    if (within >= b->size()) return false;
    const uint64_t n = std::min<uint64_t>(length, b->size() - within);
    std::memcpy(out, b->data() + within, static_cast<size_t>(n));
    out += n;
    offset += n;
    length -= n;
    if (length > 0 && b->size() < block_size_) return false;
  }
  return true;
}

bool ByteCache::get(uint64_t offset, std::vector<uint8_t>& out, uint64_t length) {
  out.resize(static_cast<size_t>(length));
  return get(offset, length, out.data());
}

namespace {
[[noreturn]] void truncated(uint64_t offset) {
  throw truncated_error("the data ends before byte " + std::to_string(offset));
}
}  // namespace

uint8_t ByteCache::u8(uint64_t offset) {
  uint8_t b[1];
  if (!get(offset, 1, b)) truncated(offset);
  return b[0];
}
uint16_t ByteCache::u16(uint64_t offset) {
  uint8_t b[2];
  if (!get(offset, 2, b)) truncated(offset);
  return static_cast<uint16_t>((b[0] << 8) | b[1]);
}
uint32_t ByteCache::u32(uint64_t offset) {
  uint8_t b[4];
  if (!get(offset, 4, b)) truncated(offset);
  return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
}
uint64_t ByteCache::u64(uint64_t offset) {
  return (uint64_t(u32(offset)) << 32) | u32(offset + 4);
}

}  // namespace j2kf
