#include "j2k_fetch/memory_range_source.hpp"

#include <algorithm>

namespace j2kf {

MemoryRangeSource::MemoryRangeSource(std::vector<uint8_t> data, std::string name)
    : data_(std::move(data)), name_(std::move(name)) {}

std::vector<uint8_t> MemoryRangeSource::read(uint64_t offset, uint64_t length) {
  if (offset >= data_.size()) return {};
  const uint64_t end = std::min<uint64_t>(data_.size(), offset + length);
  return std::vector<uint8_t>(data_.begin() + static_cast<std::ptrdiff_t>(offset),
                              data_.begin() + static_cast<std::ptrdiff_t>(end));
}

std::optional<uint64_t> MemoryRangeSource::size() const { return data_.size(); }

}  // namespace j2kf
