#pragma once
#include <cstdio>

#include "j2k_fetch/range_source.hpp"

namespace j2kf {

class FileRangeSource : public RangeSource {
 public:
  explicit FileRangeSource(const std::string& path);
  ~FileRangeSource() override;
  FileRangeSource(const FileRangeSource&) = delete;
  FileRangeSource& operator=(const FileRangeSource&) = delete;

  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override;
  std::optional<uint64_t> size() const override { return size_; }
  std::string describe() const override { return path_; }

 private:
  std::string path_;
  std::FILE* file_ = nullptr;
  uint64_t size_ = 0;
};

}  // namespace j2kf
