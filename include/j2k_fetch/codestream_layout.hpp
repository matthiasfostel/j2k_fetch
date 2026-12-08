// Reads the structure of a JPEG 2000 file without its packet data: the file
// format boxes, the main header, and the header of every tile-part. This is
// what decides how the bytes for a resolution can be located.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "j2k_fetch/byte_cache.hpp"

namespace j2kf {

enum class Container { codestream, jp2, jph, other_box_file };
enum class Progression : uint8_t { LRCP = 0, RLCP = 1, RPCL = 2, PCRL = 3, CPRL = 4 };

const char* to_string(Container c);
std::string to_string(Progression p);  // "PRCL", or "unknown(N)" for other values

// One tile-part: its SOT marker segment, header and body.
struct TilePart {
  uint64_t sot_offset = 0;   // absolute offset of the SOT marker
  uint64_t length = 0;       // SOT to the end of the body (Psot, or to EOC when Psot is 0)
  uint64_t body_offset = 0;  // first byte after SOD
  uint16_t tile = 0;
  uint8_t part = 0;
  uint8_t num_parts = 0;     // TNsot; 0 when not given
  uint32_t plt_segments = 0;
  uint64_t plt_packets = 0;  // packets that the PLT segments give a length for
  uint64_t plt_bytes = 0;    // sum of those lengths
  bool has_ppt = false;
  bool has_cod = false;      // COD in the tile-part header (may change the order)
  bool has_coc = false;
  bool has_poc = false;
  std::optional<Progression> cod_progression;
};

struct Component {
  uint8_t bit_depth = 0;
  bool is_signed = false;
  uint8_t dx = 1, dy = 1;
};

struct CodestreamLayout {
  Container container = Container::codestream;
  std::string brand;                   // ftyp brand of a JP2/JPH file
  uint64_t codestream_offset = 0;      // SOC
  std::optional<uint64_t> codestream_length;
  uint64_t main_header_length = 0;     // SOC to the first SOT

  // SIZ
  uint16_t rsiz = 0;
  uint32_t width = 0, height = 0;      // of the reference grid, minus the image offset
  uint32_t x0 = 0, y0 = 0;
  uint32_t tile_width = 0, tile_height = 0, tile_x0 = 0, tile_y0 = 0;
  uint32_t tiles_x = 0, tiles_y = 0;
  std::vector<Component> components;

  // COD of the main header
  Progression progression = Progression::LRCP;
  uint8_t progression_raw = 0;
  uint16_t layers = 0;
  uint8_t levels = 0;                  // decomposition levels (resolutions = levels + 1)
  uint8_t min_levels = 0;              // smallest over COD and the COC of the main header
  uint8_t codeblock_style = 0;
  bool ht = false;                     // HT block coder (Part 15)
  bool user_precincts = false;
  bool sop = false, eph = false;
  uint8_t mct = 0;
  uint8_t transform = 0;               // 0: 9/7, 1: 5/3

  // Other main-header marker segments
  bool has_cap = false;
  bool has_coc = false;
  bool has_poc = false;
  bool has_ppm = false;
  bool has_prf = false;
  bool has_cpf = false;
  uint32_t tlm_segments = 0;
  uint64_t tlm_entries = 0;
  uint32_t plm_segments = 0;
  uint64_t plm_packets = 0;

  // Tile-parts, in codestream order
  std::vector<TilePart> tile_parts;
  bool tile_parts_complete = false;    // the walk reached EOC or the end
  bool reached_eoc = false;

  std::vector<std::string> warnings;

  uint32_t num_tiles() const { return tiles_x * tiles_y; }
  bool has_plt() const;
  bool has_ppt() const;
  bool tile_headers_change_order() const;
};

struct LayoutOptions {
  bool scan_tile_parts = true;
  size_t max_tile_parts = 65536;
};

// Throws fetch_error when the data is not a JPEG 2000 file or is damaged.
CodestreamLayout read_layout(ByteCache& cache, const LayoutOptions& options = {});

}  // namespace j2kf
