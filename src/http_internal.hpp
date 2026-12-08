#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace j2kf {

struct ContentRange {
  bool has_span = false;
  uint64_t first = 0, last = 0;
  std::optional<uint64_t> total;
};

bool parse_content_range(const std::string& value, ContentRange& out);

}  // namespace j2kf
