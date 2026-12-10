// A source of bytes that can be read at any offset: a local file, a buffer in
// memory or a URL fetched with HTTP Range requests.
#pragma once
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace j2kf {

class fetch_error : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The codestream is valid (as far as the reduction can tell) but uses something the
// reduction cannot handle: the packet walk's limits (see packet_walker.hpp), or packet
// headers it reads differently than they were written. With
// ReduceOptions::unreduced_fallback the whole codestream is returned instead.
class unsupported_error : public fetch_error {
 public:
  using fetch_error::fetch_error;
};

class RangeSource {
 public:
  virtual ~RangeSource() = default;

  // Reads up to `length` bytes from `offset`. Returns fewer bytes only at the
  // end of the resource, and none when `offset` is at or past the end.
  // Throws fetch_error when the bytes cannot be read.
  virtual std::vector<uint8_t> read(uint64_t offset, uint64_t length) = 0;

  // The total size in bytes, once it is known.
  virtual std::optional<uint64_t> size() const = 0;

  // A short description for messages, such as the path or URL.
  virtual std::string describe() const = 0;

  // How long the last read took, in seconds, when the source measures it
  // itself (an HTTP transfer, or a simulated link); negative when it does not,
  // and the caller then times the call.
  virtual double last_read_seconds() const { return -1; }
};

}  // namespace j2kf
