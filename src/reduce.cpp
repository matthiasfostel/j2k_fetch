#include "j2k_fetch/reduce.hpp"

#include <algorithm>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"
#include "j2k_fetch/coding_params.hpp"
#include "j2k_fetch/packet_walker.hpp"

namespace j2kf {

namespace {

constexpr uint16_t SIZ = 0xFF51, COD = 0xFF52, COC = 0xFF53, TLM = 0xFF55, PLM = 0xFF57, QCD = 0xFF5C,
                   QCC = 0xFF5D, POC = 0xFF5F, PPM = 0xFF60;

class CountingSource : public RangeSource {
 public:
  explicit CountingSource(RangeSource& inner) : inner_(inner) {}
  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override {
    ++reads;
    auto out = inner_.read(offset, length);
    bytes += out.size();
    return out;
  }
  std::optional<uint64_t> size() const override { return inner_.size(); }
  std::string describe() const override { return inner_.describe(); }
  unsigned reads = 0;
  uint64_t bytes = 0;

 private:
  RangeSource& inner_;
};

void put16(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  v[at] = static_cast<uint8_t>(x >> 8);
  v[at + 1] = static_cast<uint8_t>(x);
}
void put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  put16(v, at, x >> 16);
  put16(v, at + 2, x & 0xFFFF);
}
uint32_t get32(const std::vector<uint8_t>& v, size_t at) {
  return (uint32_t(v[at]) << 24) | (uint32_t(v[at + 1]) << 16) | (uint32_t(v[at + 2]) << 8) | v[at + 3];
}
void append16(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back(static_cast<uint8_t>(x >> 8));
  v.push_back(static_cast<uint8_t>(x));
}
void append32(std::vector<uint8_t>& v, uint32_t x) {
  append16(v, x >> 16);
  append16(v, x & 0xFFFF);
}
uint32_t ceil_shift(uint32_t v, unsigned d) { return static_cast<uint32_t>((uint64_t(v) + (uint64_t(1) << d) - 1) >> d); }

// SPcod/SPcoc at `p` (the levels byte): fewer levels, fewer precinct sizes.
void reduce_sp(std::vector<uint8_t>& b, size_t p, bool user_precincts, unsigned d) {
  const unsigned levels = b[p];
  b[p] = static_cast<uint8_t>(levels - d);
  if (user_precincts) {
    // Sizes for resolutions levels-d+1 .. levels go
    const size_t first = p + 5 + (levels - d) + 1;
    b.erase(b.begin() + static_cast<std::ptrdiff_t>(first), b.begin() + static_cast<std::ptrdiff_t>(first + d));
  }
  put16(b, 0, static_cast<uint32_t>(b.size()));
}

// SPqcd/SPqcc from `p` (the Sqcx byte): fewer step sizes.
void reduce_q(std::vector<uint8_t>& b, size_t p, unsigned d) {
  const unsigned style = b[p] & 0x1F;
  if (style == 1) return;  // derived: one value, valid for any number of levels
  const size_t each = style == 0 ? 1 : 2;
  const size_t count = (b.size() - p - 1) / each;
  if (count < 1 + 3 * size_t(d)) throw fetch_error("a QCD or QCC marker segment has too few step sizes");
  b.resize(b.size() - 3 * size_t(d) * each);
  put16(b, 0, static_cast<uint32_t>(b.size()));
}

std::vector<uint8_t> reduced_main_header(const CodestreamLayout& L, const CodingParams& P, unsigned d,
                                         uint32_t& out_w, uint32_t& out_h) {
  std::vector<uint8_t> out = {0xFF, 0x4F};
  const size_t ci = L.components.size() < 257 ? 1 : 2;
  for (RawSegment seg : P.main_header) {
    auto& b = seg.bytes;
    switch (seg.marker) {
      case SIZ: {
        // Lsiz Rsiz Xsiz Ysiz XOsiz YOsiz XTsiz YTsiz XTOsiz YTOsiz Csiz ...
        const uint32_t xsiz = get32(b, 4), ysiz = get32(b, 8), xo = get32(b, 12), yo = get32(b, 16);
        const uint32_t xt = get32(b, 20), yt = get32(b, 24), xto = get32(b, 28), yto = get32(b, 32);
        const uint32_t nxsiz = ceil_shift(xsiz, d), nysiz = ceil_shift(ysiz, d);
        const uint32_t nxo = ceil_shift(xo, d), nyo = ceil_shift(yo, d);
        const uint32_t nxto = ceil_shift(xto, d), nyto = ceil_shift(yto, d);
        uint32_t nxt, nyt;
        const uint32_t mask = (uint32_t(1) << d) - 1;
        if (L.tiles_x == 1) {
          nxt = std::max<uint32_t>(1, nxsiz - nxto);
        } else {
          if ((xt & mask) || (xto & mask))
            throw fetch_error("the tile width is not a multiple of 2^discard");
          nxt = xt >> d;
        }
        if (L.tiles_y == 1) {
          nyt = std::max<uint32_t>(1, nysiz - nyto);
        } else {
          if ((yt & mask) || (yto & mask))
            throw fetch_error("the tile height is not a multiple of 2^discard");
          nyt = yt >> d;
        }
        put32(b, 4, nxsiz);
        put32(b, 8, nysiz);
        put32(b, 12, nxo);
        put32(b, 16, nyo);
        put32(b, 20, nxt);
        put32(b, 24, nyt);
        put32(b, 28, nxto);
        put32(b, 32, nyto);
        out_w = nxsiz - nxo;
        out_h = nysiz - nyo;
        break;
      }
      case COD: reduce_sp(b, 7, b[2] & 1, d); break;
      case COC: reduce_sp(b, 3 + ci, b[2 + ci] & 1, d); break;
      case QCD: reduce_q(b, 2, d); break;
      case QCC: reduce_q(b, 2 + ci, d); break;
      case TLM:
      case PLM:
        continue;  // packet and tile-part lengths no longer apply
      case POC:
      case PPM:
        throw fetch_error("POC and PPM are not supported");
      default: break;
    }
    append16(out, seg.marker);
    out.insert(out.end(), b.begin(), b.end());
  }
  return out;
}

}  // namespace

ReduceResult fetch_reduced(RangeSource& raw_source, const ReduceOptions& opt) {
  CountingSource source(raw_source);
  ByteCache cache(source, std::max<uint64_t>(opt.read_ahead, 512));
  cache.prefetch(0, std::max<uint64_t>(opt.first_read, opt.read_ahead));

  ReduceResult res;
  res.discard = opt.discard;
  const CodestreamLayout L = read_layout(cache);
  const CodingParams P = read_coding_params(cache, L);
  res.progression = to_string(P.progression);
  res.layers = P.layers;
  res.levels_before = P.max_levels();
  for (const auto& c : P.components)
    if (opt.discard > c.levels)
      throw fetch_error("discard level " + std::to_string(opt.discard) + " is more than the " +
                        std::to_string(c.levels) + " decomposition levels of a component");
  res.levels_after = res.levels_before - opt.discard;
  if (L.codestream_length) res.source_size = L.codestream_offset + *L.codestream_length;
  if (source.size()) res.source_size = *source.size();

  // Strategy
  bool whole = false;
  if (opt.force_whole_file) {
    whole = true;
    res.reason = "asked for";
  } else if (opt.discard == 0) {
    whole = true;
    res.reason = "discard 0 needs every packet";
  } else if (res.source_size && res.source_size <= opt.whole_file_below) {
    whole = true;
    res.reason = "the file is small (" + std::to_string(res.source_size) + " bytes)";
  } else if (P.progression == Progression::LRCP && P.layers > 1 && opt.discard < opt.min_discard_for_walk) {
    whole = true;
    res.reason = "LRCP with several layers at a low discard level";
  } else {
    res.reason = P.progression == Progression::RLCP || P.layers == 1
                     ? "the wanted resolutions come first in each tile"
                     : "LRCP with several layers: walk the packet headers";
  }
  if (whole) {
    res.strategy = "whole_file";
    if (res.source_size) cache.prefetch(0, res.source_size);
  } else {
    res.strategy = "walk";
  }

  // Walk each tile and keep the packets of the wanted resolutions
  uint32_t out_w = 0, out_h = 0;
  std::vector<uint8_t> out = reduced_main_header(L, P, opt.discard, out_w, out_h);
  res.width = out_w;
  res.height = out_h;
  const unsigned reads_before_walk = source.reads;
  for (uint32_t t = 0; t < L.num_tiles(); ++t) {
    TileWalker walker(cache, L, P, static_cast<uint16_t>(t));
    TileStream& stream = walker.stream();
    // The last packet needed, so the walk can stop there
    // (found by walking; for RLCP the first unneeded packet ends it).
    std::vector<uint8_t> data;
    uint16_t sop_seq = 0;
    Packet pk;
    const bool rlcp_like = P.progression == Progression::RLCP || P.layers == 1;
    bool budget_spent = false;
    uint16_t last_layer = static_cast<uint16_t>(P.layers - 1);
    while (walker.next(pk)) {
      ++res.packets_walked;
      const unsigned keep_r = P.components[pk.component].levels - opt.discard;
      const bool needed = pk.resolution <= keep_r;
      if (needed) {
        if (pk.body_length) stream.prefetch(pk.offset + pk.header_length, pk.body_length);
        const size_t at = data.size();
        stream.copy(pk.offset, pk.length(), data);
        // Renumber SOP so the sequence has no gaps
        if (P.sop && pk.length() >= 6 && data[at] == 0xFF && data[at + 1] == 0x91) {
          data[at + 4] = static_cast<uint8_t>(sop_seq >> 8);
          data[at + 5] = static_cast<uint8_t>(sop_seq);
        }
        ++sop_seq;
        ++res.packets_kept;
      } else if (rlcp_like) {
        // Resolutions only increase from here on
        bool all_higher = true;
        for (const auto& c : P.components)
          if (pk.resolution <= c.levels - opt.discard) all_higher = false;
        if (all_higher) break;
      } else if (pk.layer == last_layer) {
        // LRCP: the rest of the last layer is higher resolutions
        bool all_higher = true;
        for (const auto& c : P.components)
          if (pk.resolution <= c.levels - opt.discard) all_higher = false;
        if (all_higher) break;
      }
      if (!whole && !budget_spent && source.reads - reads_before_walk >= opt.max_walk_requests) {
        // Too many round trips: take the rest of this tile's data at once
        budget_spent = true;
        res.strategy = "walk+rest";
        const uint64_t next = pk.offset + pk.length();
        if (next < stream.size()) stream.prefetch(next, stream.size() - next);
      }
    }
    append16(out, 0xFF90);
    append16(out, 10);
    append16(out, t);
    append32(out, static_cast<uint32_t>(12 + 2 + data.size()));
    out.push_back(0);
    out.push_back(1);
    append16(out, 0xFF93);
    out.insert(out.end(), data.begin(), data.end());
  }
  append16(out, 0xFFD9);

  res.codestream = std::move(out);
  res.bytes_read = source.bytes;
  res.reads = source.reads;
  return res;
}

}  // namespace j2kf
