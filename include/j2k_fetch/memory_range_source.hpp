#pragma once
#include "j2k_fetch/range_source.hpp"

namespace j2kf {

class MemoryRangeSource : public RangeSource {
 public:
  explicit MemoryRangeSource(std::vector<uint8_t> data, std::string name = "memory");
  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override;
  std::optional<uint64_t> size() const override;
  std::string describe() const override { return name_; }

 private:
  std::vector<uint8_t> data_;
  std::string name_;
};

}  // namespace j2kf
