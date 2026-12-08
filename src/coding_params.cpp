#include "j2k_fetch/coding_params.hpp"

#include <algorithm>

namespace j2kf {

namespace {

constexpr uint16_t SIZ = 0xFF51, COD = 0xFF52, COC = 0xFF53, SOT = 0xFF90;

// Reads SPcod/SPcoc starting at `p` (decomposition levels). `user_precincts`
// says whether precinct sizes follow.
void read_sp(const std::vector<uint8_t>& b, size_t p, bool user_precincts, ComponentCoding& out) {
  if (p + 5 > b.size()) throw fetch_error("a COD or COC marker segment is too short");
  out.levels = b[p];
  if (out.levels > 32) throw fetch_error("more than 32 decomposition levels");
  out.xcb = static_cast<uint8_t>((b[p + 1] & 0x0F) + 2);
  out.ycb = static_cast<uint8_t>((b[p + 2] & 0x0F) + 2);
  if (out.xcb > 10 || out.ycb > 10 || out.xcb + out.ycb > 12) throw fetch_error("code-block size out of range");
  out.style = b[p + 3];
  out.transform = b[p + 4];
  out.ppx.assign(out.levels + 1u, 15);
  out.ppy.assign(out.levels + 1u, 15);
  if (user_precincts) {
    if (p + 5 + out.levels + 1u > b.size()) throw fetch_error("precinct sizes missing from COD or COC");
    for (unsigned r = 0; r <= out.levels; ++r) {
      out.ppx[r] = b[p + 5 + r] & 0x0F;
      out.ppy[r] = b[p + 5 + r] >> 4;
      if (r > 0 && (out.ppx[r] == 0 || out.ppy[r] == 0))
        throw fetch_error("a precinct size of 1 above resolution 0");
    }
  }
}

}  // namespace

uint8_t CodingParams::max_levels() const {
  uint8_t m = 0;
  for (const auto& c : components) m = std::max(m, c.levels);
  return m;
}

CodingParams read_coding_params(ByteCache& c, const CodestreamLayout& layout) {
  CodingParams out;
  const uint64_t cs = layout.codestream_offset;
  const uint64_t end = cs + layout.main_header_length;
  const size_t ncomp = layout.components.size();
  out.components.resize(ncomp);
  for (size_t i = 0; i < ncomp; ++i) {
    out.components[i].dx = layout.components[i].dx;
    out.components[i].dy = layout.components[i].dy;
  }

  ComponentCoding defaults;
  std::vector<bool> has_coc(ncomp, false);
  std::vector<std::pair<size_t, ComponentCoding>> cocs;
  uint64_t pos = cs + 2;  // after SOC
  while (pos < end) {
    const uint16_t marker = c.u16(pos);
    if (marker == SOT) break;
    const uint16_t len = c.u16(pos + 2);
    RawSegment seg;
    seg.marker = marker;
    if (!c.get(pos + 2, seg.bytes, len)) throw fetch_error("the main header is cut off");
    const auto& b = seg.bytes;
    if (marker == COD) {
      if (b.size() < 12) throw fetch_error("the COD marker segment is too short");
      const uint8_t scod = b[2];
      out.sop = scod & 2;
      out.eph = scod & 4;
      out.progression = static_cast<Progression>(b[3]);
      out.layers = static_cast<uint16_t>((b[4] << 8) | b[5]);
      read_sp(b, 7, scod & 1, defaults);
    } else if (marker == COC) {
      const size_t ci = ncomp < 257 ? 1 : 2;
      if (b.size() < 2 + ci + 1) throw fetch_error("a COC marker segment is too short");
      const size_t comp = ci == 1 ? b[2] : size_t((b[2] << 8) | b[3]);
      if (comp >= ncomp) throw fetch_error("a COC marker segment names component " + std::to_string(comp));
      const uint8_t scoc = b[2 + ci];
      ComponentCoding cc;
      read_sp(b, 3 + ci, scoc & 1, cc);
      cocs.emplace_back(comp, cc);
    } else if (marker == SIZ) {
      // kept as is; the layout already read it
    }
    out.main_header.push_back(std::move(seg));
    pos += 2 + uint64_t(len);
  }
  if (out.layers == 0) throw fetch_error("no COD marker segment, or zero layers");
  for (size_t i = 0; i < ncomp; ++i) {
    const uint8_t dx = out.components[i].dx, dy = out.components[i].dy;
    out.components[i] = defaults;
    out.components[i].dx = dx;
    out.components[i].dy = dy;
  }
  for (auto& [comp, cc] : cocs) {
    const uint8_t dx = out.components[comp].dx, dy = out.components[comp].dy;
    out.components[comp] = cc;
    out.components[comp].dx = dx;
    out.components[comp].dy = dy;
  }
  return out;
}

}  // namespace j2kf
