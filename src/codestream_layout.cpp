#include "j2k_fetch/codestream_layout.hpp"

#include <algorithm>
#include <cstdio>

namespace j2kf {

namespace {

constexpr uint16_t SOC = 0xFF4F, CAP = 0xFF50, SIZ = 0xFF51, COD = 0xFF52, COC = 0xFF53,
                   TLM = 0xFF55, PRF = 0xFF56, PLM = 0xFF57, PLT = 0xFF58, CPF = 0xFF59,
                   POC = 0xFF5F, PPM = 0xFF60, PPT = 0xFF61, SOT = 0xFF90, SOD = 0xFF93,
                   EOC = 0xFFD9;

constexpr uint32_t box_type(char a, char b, char c, char d) {
  return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) |
         (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d));
}

std::string fourcc(uint32_t v) {
  std::string s;
  for (int shift = 24; shift >= 0; shift -= 8) {
    const char c = static_cast<char>((v >> shift) & 0xFF);
    s += (c >= 0x20 && c < 0x7F) ? c : '?';
  }
  return s;
}

std::string hex16(uint16_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%04X", v);
  return buf;
}

[[noreturn]] void bad(const std::string& what) { throw fetch_error(what); }

// Counts the lengths in a run of Iplt/Iplm bytes: 7 bits per byte, the high
// bit set on every byte of a length but its last.
void count_packet_lengths(const std::vector<uint8_t>& bytes, size_t begin, size_t end,
                          uint64_t& packets, uint64_t* total) {
  uint64_t value = 0;
  for (size_t i = begin; i < end; ++i) {
    value = (value << 7) | (bytes[i] & 0x7F);
    if (!(bytes[i] & 0x80)) {
      ++packets;
      if (total) *total += value;
      value = 0;
    }
  }
}

// Finds the contiguous codestream box of a JP2/JPH file.
void read_boxes(ByteCache& cache, CodestreamLayout& out) {
  uint64_t pos = 0;
  const std::optional<uint64_t> file_size = cache.size();
  for (int count = 0; count < 4096; ++count) {
    uint64_t length = cache.u32(pos);
    const uint32_t type = cache.u32(pos + 4);
    uint64_t header = 8;
    if (length == 1) {
      length = cache.u64(pos + 8);
      header = 16;
    } else if (length == 0) {
      if (!file_size) bad("a box that runs to the end of a file of unknown size");
      length = *file_size - pos;
    }
    if (length < header) bad("a box of length " + std::to_string(length) + " at " + std::to_string(pos));
    if (type == box_type('f', 't', 'y', 'p')) {
      const uint32_t brand = cache.u32(pos + header);
      out.brand = fourcc(brand);
      if (brand == box_type('j', 'p', 'h', ' '))
        out.container = Container::jph;
      else if (brand == box_type('j', 'p', '2', ' '))
        out.container = Container::jp2;
      else
        out.container = Container::other_box_file;
    } else if (type == box_type('j', 'p', '2', 'c')) {
      out.codestream_offset = pos + header;
      out.codestream_length = length - header;
      return;
    }
    pos += length;
    if (file_size && pos >= *file_size) break;
  }
  bad("no contiguous codestream (jp2c) box was found");
}

void read_siz(ByteCache& c, uint64_t p, CodestreamLayout& out) {
  out.rsiz = c.u16(p + 4);
  const uint32_t xsiz = c.u32(p + 6), ysiz = c.u32(p + 10);
  out.x0 = c.u32(p + 14);
  out.y0 = c.u32(p + 18);
  out.tile_width = c.u32(p + 22);
  out.tile_height = c.u32(p + 26);
  out.tile_x0 = c.u32(p + 30);
  out.tile_y0 = c.u32(p + 34);
  const uint16_t csiz = c.u16(p + 38);
  if (xsiz <= out.x0 || ysiz <= out.y0 || out.tile_width == 0 || out.tile_height == 0 || csiz == 0)
    bad("the SIZ marker segment is not valid");
  out.width = xsiz - out.x0;
  out.height = ysiz - out.y0;
  out.tiles_x = static_cast<uint32_t>((uint64_t(xsiz) - out.tile_x0 + out.tile_width - 1) / out.tile_width);
  out.tiles_y = static_cast<uint32_t>((uint64_t(ysiz) - out.tile_y0 + out.tile_height - 1) / out.tile_height);
  out.components.resize(csiz);
  for (uint16_t i = 0; i < csiz; ++i) {
    const uint8_t ssiz = c.u8(p + 40 + 3u * i);
    out.components[i].bit_depth = static_cast<uint8_t>((ssiz & 0x7F) + 1);
    out.components[i].is_signed = (ssiz & 0x80) != 0;
    out.components[i].dx = c.u8(p + 41 + 3u * i);
    out.components[i].dy = c.u8(p + 42 + 3u * i);
  }
}

Progression to_progression(uint8_t v) { return static_cast<Progression>(v); }

}  // namespace

const char* to_string(Container c) {
  switch (c) {
    case Container::codestream: return "codestream";
    case Container::jp2: return "JP2";
    case Container::jph: return "JPH";
    case Container::other_box_file: return "box file";
  }
  return "?";
}

std::string to_string(Progression p) {
  switch (static_cast<uint8_t>(p)) {
    case 0: return "LRCP";
    case 1: return "RLCP";
    case 2: return "RPCL";
    case 3: return "PCRL";
    case 4: return "CPRL";
    case 5: return "PRCL";
  }
  return "unknown(" + std::to_string(static_cast<int>(p)) + ")";
}

bool CodestreamLayout::has_plt() const {
  for (const auto& tp : tile_parts)
    if (tp.plt_segments) return true;
  return false;
}

bool CodestreamLayout::has_ppt() const {
  for (const auto& tp : tile_parts)
    if (tp.has_ppt) return true;
  return false;
}

bool CodestreamLayout::tile_headers_change_order() const {
  for (const auto& tp : tile_parts) {
    if (tp.has_poc) return true;
    if (tp.cod_progression && *tp.cod_progression != progression) return true;
  }
  return false;
}

CodestreamLayout read_layout(ByteCache& c, const LayoutOptions& options) {
  CodestreamLayout out;

  // File format
  const uint16_t first = c.u16(0);
  if (first == SOC) {
    out.container = Container::codestream;
    out.codestream_offset = 0;
    if (c.size()) out.codestream_length = *c.size();
  } else if (c.u32(0) == 12 && c.u32(4) == box_type('j', 'P', ' ', ' ')) {
    read_boxes(c, out);
  } else {
    bad("not a JPEG 2000 file: it starts with neither SOC nor a JP2 signature box");
  }

  // Main header
  const uint64_t cs = out.codestream_offset;
  if (c.u16(cs) != SOC) bad("the codestream does not start with SOC");
  if (c.u16(cs + 2) != SIZ) bad("SIZ does not follow SOC");
  uint64_t pos = cs + 2;
  bool seen_cod = false;
  for (;;) {
    const uint16_t marker = c.u16(pos);
    if (marker == SOT) break;
    if (marker == EOC) bad("the codestream ends in its main header");
    if (marker < 0xFF30) bad("no marker at byte " + std::to_string(pos) + " of the main header");
    const uint16_t lseg = c.u16(pos + 2);
    if (lseg < 2) bad("a marker segment of length " + std::to_string(lseg));
    switch (marker) {
      case SIZ: read_siz(c, pos, out); break;
      case COD: {
        const uint8_t scod = c.u8(pos + 4);
        out.user_precincts = scod & 1;
        out.sop = (scod & 2) != 0;
        out.eph = (scod & 4) != 0;
        out.progression_raw = c.u8(pos + 5);
        out.progression = to_progression(out.progression_raw);
        out.layers = c.u16(pos + 6);
        out.mct = c.u8(pos + 8);
        out.levels = c.u8(pos + 9);
        out.codeblock_style = c.u8(pos + 12);
        out.ht = (out.codeblock_style & 0x40) != 0;
        out.transform = c.u8(pos + 13);
        if (!seen_cod || out.levels < out.min_levels) out.min_levels = out.levels;
        seen_cod = true;
        break;
      }
      case COC: {
        out.has_coc = true;
        const uint64_t cidx = out.components.size() < 257 ? 1 : 2;
        const uint8_t levels = c.u8(pos + 5 + cidx);
        if (!seen_cod || levels < out.min_levels) out.min_levels = levels;
        break;
      }
      case CAP: out.has_cap = true; break;
      case PRF: out.has_prf = true; break;
      case CPF: out.has_cpf = true; break;
      case POC: out.has_poc = true; break;
      case PPM: out.has_ppm = true; break;
      case TLM: {
        ++out.tlm_segments;
        const uint8_t stlm = c.u8(pos + 5);
        const unsigned st = (stlm >> 4) & 3;
        const unsigned sp = (stlm >> 6) & 1;
        const unsigned entry = (st == 3 ? 0 : st) + (sp ? 4 : 2);
        if (lseg >= 4) out.tlm_entries += (lseg - 4) / entry;
        break;
      }
      case PLM: {
        ++out.plm_segments;
        std::vector<uint8_t> seg;
        if (!c.get(pos + 2, seg, lseg)) bad("the data ends in a PLM marker segment");
        size_t i = 3;  // after Lplm and Zplm
        while (i < seg.size()) {
          const size_t n = seg[i++];
          const size_t end = std::min(seg.size(), i + n);
          count_packet_lengths(seg, i, end, out.plm_packets, nullptr);
          i = end;
        }
        break;
      }
      default: break;
    }
    pos += 2 + uint64_t(lseg);
  }
  if (!seen_cod) bad("the main header has no COD marker segment");
  out.main_header_length = pos - cs;

  if (!options.scan_tile_parts) return out;

  // Tile-parts
  const std::optional<uint64_t> cs_end =
      out.codestream_length ? std::optional<uint64_t>(cs + *out.codestream_length) : std::nullopt;
  while (out.tile_parts.size() < options.max_tile_parts) {
    if (cs_end && pos + 2 > *cs_end) {
      out.warnings.push_back("the codestream ends without EOC");
      out.tile_parts_complete = true;
      break;
    }
    if (cs_end && pos + 2 == *cs_end) {
      // The two bytes left are EOC when the codestream is well formed; not
      // reading them saves a request at the far end of the file.
      out.reached_eoc = true;
      out.tile_parts_complete = true;
      break;
    }
    uint16_t marker;
    try {
      marker = c.u16(pos);
    } catch (const truncated_error&) {
      out.warnings.push_back("the data ends without EOC");
      out.tile_parts_complete = true;
      break;
    }
    if (marker == EOC) {
      out.reached_eoc = true;
      out.tile_parts_complete = true;
      break;
    }
    if (marker != SOT) {
      out.warnings.push_back("expected SOT or EOC at byte " + std::to_string(pos) + ", found " +
                             hex16(marker));
      break;
    }
    TilePart tp;
    tp.sot_offset = pos;
    tp.tile = c.u16(pos + 4);
    const uint32_t psot = c.u32(pos + 6);
    tp.part = c.u8(pos + 10);
    tp.num_parts = c.u8(pos + 11);
    uint64_t h = pos + 2 + c.u16(pos + 2);
    for (;;) {
      const uint16_t m = c.u16(h);
      if (m == SOD) {
        tp.body_offset = h + 2;
        break;
      }
      if (m < 0xFF30) bad("no marker at byte " + std::to_string(h) + " of a tile-part header");
      const uint16_t lseg = c.u16(h + 2);
      if (lseg < 2) bad("a marker segment of length " + std::to_string(lseg));
      switch (m) {
        case PLT: {
          ++tp.plt_segments;
          std::vector<uint8_t> seg;
          if (!c.get(h + 2, seg, lseg)) bad("the data ends in a PLT marker segment");
          count_packet_lengths(seg, 3, seg.size(), tp.plt_packets, &tp.plt_bytes);
          break;
        }
        case PPT: tp.has_ppt = true; break;
        case COD:
          tp.has_cod = true;
          tp.cod_progression = to_progression(c.u8(h + 5));
          break;
        case COC: tp.has_coc = true; break;
        case POC: tp.has_poc = true; break;
        default: break;
      }
      h += 2 + uint64_t(lseg);
    }
    if (psot != 0) {
      tp.length = psot;
    } else if (cs_end) {
      tp.length = *cs_end - pos;
      // The last tile-part: its body runs to EOC.
      if (tp.length >= 2 && c.u16(*cs_end - 2) == EOC) tp.length -= 2;
    } else {
      out.warnings.push_back("a tile-part with Psot = 0 in data of unknown size");
      out.tile_parts.push_back(tp);
      break;
    }
    if (tp.body_offset > pos + tp.length)
      bad("the header of the tile-part at " + std::to_string(pos) + " is longer than its Psot");
    if (tp.plt_segments && tp.plt_bytes != pos + tp.length - tp.body_offset)
      out.warnings.push_back("the PLT lengths of the tile-part at byte " + std::to_string(pos) + " add up to " +
                             std::to_string(tp.plt_bytes) + " bytes, its body is " +
                             std::to_string(pos + tp.length - tp.body_offset));
    out.tile_parts.push_back(tp);
    pos += tp.length;
  }
  if (!out.tile_parts_complete && out.tile_parts.size() >= options.max_tile_parts)
    out.warnings.push_back("stopped after " + std::to_string(options.max_tile_parts) + " tile-parts");
  return out;
}

}  // namespace j2kf
