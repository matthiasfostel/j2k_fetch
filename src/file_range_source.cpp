#include "j2k_fetch/file_range_source.hpp"

#include <algorithm>

namespace j2kf {

namespace {
bool seek(std::FILE* f, uint64_t offset) {
#if defined(_WIN32)
  return _fseeki64(f, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
  return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}
}  // namespace

FileRangeSource::FileRangeSource(const std::string& path) : path_(path) {
  file_ = std::fopen(path.c_str(), "rb");
  if (!file_) throw fetch_error("cannot open " + path);
#if defined(_WIN32)
  _fseeki64(file_, 0, SEEK_END);
  size_ = static_cast<uint64_t>(_ftelli64(file_));
#else
  fseeko(file_, 0, SEEK_END);
  size_ = static_cast<uint64_t>(ftello(file_));
#endif
}

FileRangeSource::~FileRangeSource() {
  if (file_) std::fclose(file_);
}

std::vector<uint8_t> FileRangeSource::read(uint64_t offset, uint64_t length) {
  if (offset >= size_) return {};
  length = std::min(length, size_ - offset);
  std::vector<uint8_t> out(static_cast<size_t>(length));
  if (!seek(file_, offset) || std::fread(out.data(), 1, out.size(), file_) != out.size())
    throw fetch_error("cannot read " + path_);
  return out;
}

}  // namespace j2kf
