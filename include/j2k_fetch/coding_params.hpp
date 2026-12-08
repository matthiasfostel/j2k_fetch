// The coding parameters that decide the layout of packets: per component,
// the decomposition levels, code-block size and style, and precinct sizes,
// from COD and COC of the main header. Also keeps the raw marker segments
// that a reduced codestream rewrites.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"

namespace j2kf {

// Code-block style bits (SPcod/SPcoc)
enum : uint8_t {
  CBLK_BYPASS = 0x01,
  CBLK_RESET = 0x02,
  CBLK_TERMALL = 0x04,
  CBLK_VCAUSAL = 0x08,
  CBLK_PTERM = 0x10,
  CBLK_SEGSYM = 0x20,
  CBLK_HT = 0x40,
};

struct ComponentCoding {
  uint8_t levels = 0;
  uint8_t xcb = 6, ycb = 6;        // exponents (log2 of the code-block size)
  uint8_t style = 0;
  uint8_t transform = 0;
  std::vector<uint8_t> ppx, ppy;   // per resolution, exponents; 15 when not given
  uint8_t dx = 1, dy = 1;          // subsampling from SIZ
};

// A marker segment as found in the main header: code and the bytes after the
// marker (Lxxx included).
struct RawSegment {
  uint16_t marker = 0;
  std::vector<uint8_t> bytes;
};

struct CodingParams {
  uint16_t layers = 0;
  Progression progression = Progression::LRCP;
  bool sop = false, eph = false;
  std::vector<ComponentCoding> components;
  std::vector<RawSegment> main_header;  // every segment between SIZ (included) and the first SOT

  uint8_t max_levels() const;
};

// Parses the main header found by read_layout(). Throws fetch_error.
CodingParams read_coding_params(ByteCache& cache, const CodestreamLayout& layout);

}  // namespace j2kf
