#include "j2k_fetch/packet_walker.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <tuple>

namespace j2kf {

namespace {

uint32_t ceil_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }
uint32_t ceil_pow2(uint32_t a, unsigned e) { return ceil_div(a, uint64_t(1) << e); }
uint32_t floor_pow2(uint32_t a, unsigned e) { return a >> e; }

int floor_log2(uint32_t v) {
  int n = -1;
  while (v) {
    v >>= 1;
    ++n;
  }
  return n;
}

constexpr uint32_t kInf = 0x7FFFFFFF;

class TagTree {
 public:
  TagTree() = default;
  TagTree(uint32_t w, uint32_t h) {
    do {
      dims_.push_back({w, h});
      offsets_.push_back(nodes_.size());
      nodes_.resize(nodes_.size() + size_t(w) * h);
      w = (w + 1) / 2;
      h = (h + 1) / 2;
    } while (dims_.back().first * dims_.back().second > 1);
  }

  // Returns true when the leaf's value is below `threshold`; reads bits as needed.
  template <class Bits>
  bool decode(Bits& bits, uint32_t x, uint32_t y, uint32_t threshold) {
    // Path from the leaf to the root
    size_t path[40];
    int n = 0;
    for (size_t level = 0; level < dims_.size(); ++level) {
      path[n++] = offsets_[level] + size_t(y) * dims_[level].first + x;
      x >>= 1;
      y >>= 1;
    }
    uint32_t low = 0;
    Node* node = nullptr;
    for (int i = n - 1; i >= 0; --i) {
      node = &nodes_[path[i]];
      if (low > node->low)
        node->low = low;
      else
        low = node->low;
      while (low < threshold && low < node->value) {
        if (bits.bit())
          node->value = low;
        else
          ++low;
      }
      node->low = low;
    }
    return node->value < threshold;
  }

 private:
  struct Node {
    uint32_t value = kInf;
    uint32_t low = 0;
  };
  std::vector<std::pair<uint32_t, uint32_t>> dims_;
  std::vector<size_t> offsets_;
  std::vector<Node> nodes_;
};

struct CodeBlock {
  bool included = false;
  uint32_t lblock = 3;
  struct Seg {
    uint32_t max_passes, passes;
  };
  std::vector<Seg> segs;
};

struct BandPrecinct {
  uint32_t cbw = 0, cbh = 0;  // code-blocks across and down in this precinct
  TagTree inclusion, zero_bitplanes;
  std::vector<CodeBlock> blocks;
};

struct PrecinctState {
  std::vector<BandPrecinct> bands;
};

struct Resolution {
  uint32_t x0, y0, x1, y1;
  uint8_t ppx, ppy;
  uint32_t precincts_x = 0, precincts_y = 0;
};

struct Comp {
  ComponentCoding coding;
  uint32_t tcx0, tcy0, tcx1, tcy1;
  std::vector<Resolution> res;
};

class HeaderBits {
 public:
  HeaderBits(TileStream& s, uint64_t pos) : s_(s), pos_(pos) {}
  int bit() {
    if (left_ == 0) {
      if (pos_ >= s_.size()) throw unsupported_error("a packet header runs past the end of the tile data");
      cur_ = s_.byte(pos_++);
      left_ = prev_ff_ ? 7 : 8;
      prev_ff_ = cur_ == 0xFF;
    }
    return (cur_ >> --left_) & 1;
  }
  uint32_t bits(int n) {
    uint32_t v = 0;
    while (n-- > 0) v = (v << 1) | static_cast<uint32_t>(bit());
    return v;
  }
  // Ends the header: the rest of the byte is padding, and a header byte of
  // 0xFF is followed by one more byte.
  uint64_t finish() {
    left_ = 0;
    if (prev_ff_) {
      ++pos_;
      prev_ff_ = false;
    }
    return pos_;
  }

 private:
  TileStream& s_;
  uint64_t pos_;
  uint8_t cur_ = 0;
  int left_ = 0;
  bool prev_ff_ = false;
};

}  // namespace

// ---------------------------------------------------------------- TileStream

TileStream::TileStream(ByteCache& cache, const CodestreamLayout& layout, uint16_t tile) : cache_(cache) {
  for (const auto& tp : layout.tile_parts) {
    if (tp.tile != tile) continue;
    const uint64_t end = tp.sot_offset + tp.length;
    const uint64_t len = end > tp.body_offset ? end - tp.body_offset : 0;
    segments_.push_back({tp.body_offset, len, size_});
    size_ += len;
  }
}

const TileStream::Segment& TileStream::find(uint64_t pos) {
  if (last_ < segments_.size()) {
    const auto& s = segments_[last_];
    if (pos >= s.stream_offset && pos < s.stream_offset + s.length) return s;
  }
  for (size_t i = 0; i < segments_.size(); ++i) {
    const auto& s = segments_[i];
    if (pos >= s.stream_offset && pos < s.stream_offset + s.length) {
      last_ = i;
      return s;
    }
  }
  throw unsupported_error("position " + std::to_string(pos) + " is past the tile data");
}

uint8_t TileStream::byte(uint64_t pos) {
  const auto& s = find(pos);
  const uint64_t file_pos = s.file_offset + (pos - s.stream_offset);
  if (read_ahead_ && !cache_.has(file_pos)) prefetch(pos, std::min(read_ahead_, size_ - pos));
  return cache_.u8(file_pos);
}

bool TileStream::loaded(uint64_t pos) {
  if (pos >= size_) return true;
  const auto& s = find(pos);
  return cache_.has(s.file_offset + (pos - s.stream_offset));
}

void TileStream::copy(uint64_t pos, uint64_t length, std::vector<uint8_t>& out) {
  while (length > 0) {
    const auto& s = find(pos);
    const uint64_t within = pos - s.stream_offset;
    const uint64_t n = std::min(length, s.length - within);
    const size_t at = out.size();
    out.resize(at + static_cast<size_t>(n));
    if (!cache_.get(s.file_offset + within, n, out.data() + at)) throw fetch_error("the tile data is cut off");
    pos += n;
    length -= n;
  }
}

void TileStream::prefetch(uint64_t pos, uint64_t length) {
  for (const auto& s : segments_) {
    const uint64_t a = std::max(pos, s.stream_offset);
    const uint64_t b = std::min(pos + length, s.stream_offset + s.length);
    if (a < b) cache_.prefetch(s.file_offset + (a - s.stream_offset), b - a);
  }
}

// ---------------------------------------------------------------- TileWalker

struct TileWalker::Impl {
  TileStream stream;
  const CodingParams& params;
  std::vector<Comp> comps;
  std::map<std::tuple<uint16_t, uint8_t, uint32_t>, PrecinctState> precincts;
  std::vector<std::tuple<uint16_t, uint8_t, uint16_t, uint32_t>> order;
  size_t index = 0;
  uint64_t pos = 0;

  Impl(ByteCache& cache, const CodestreamLayout& L, const CodingParams& P, uint16_t tile)
      : stream(cache, L, tile), params(P) {
    if (L.has_ppm) throw unsupported_error("packed packet headers (PPM) are not supported");
    for (const auto& tp : L.tile_parts)
      if (tp.tile == tile && (tp.has_ppt || tp.has_cod || tp.has_coc || tp.has_poc))
        throw unsupported_error("tile-part headers with PPT, COD, COC or POC are not supported");
    if (L.has_poc) throw unsupported_error("progression order changes (POC) are not supported");
    if (P.progression != Progression::LRCP && P.progression != Progression::RLCP)
      throw unsupported_error(to_string(P.progression) + " is not supported: only LRCP and RLCP");
    for (const auto& c : P.components)
      if (c.style & CBLK_HT) throw unsupported_error("the HT block coder is not supported by the packet walk yet");

    // Tile bounds on the reference grid (B.3)
    const uint32_t p = tile % L.tiles_x, q = tile / L.tiles_x;
    const uint32_t xsiz = L.width + L.x0, ysiz = L.height + L.y0;
    const uint32_t tx0 = std::max<uint32_t>(L.tile_x0 + p * L.tile_width, L.x0);
    const uint32_t ty0 = std::max<uint32_t>(L.tile_y0 + q * L.tile_height, L.y0);
    const uint32_t tx1 = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(L.tile_x0) + (p + 1) * uint64_t(L.tile_width), xsiz));
    const uint32_t ty1 = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(L.tile_y0) + (q + 1) * uint64_t(L.tile_height), ysiz));

    for (const auto& cc : P.components) {
      Comp c;
      c.coding = cc;
      c.tcx0 = ceil_div(tx0, cc.dx);
      c.tcy0 = ceil_div(ty0, cc.dy);
      c.tcx1 = ceil_div(tx1, cc.dx);
      c.tcy1 = ceil_div(ty1, cc.dy);
      for (unsigned r = 0; r <= cc.levels; ++r) {
        Resolution R;
        const unsigned e = cc.levels - r;
        R.x0 = ceil_pow2(c.tcx0, e);
        R.y0 = ceil_pow2(c.tcy0, e);
        R.x1 = ceil_pow2(c.tcx1, e);
        R.y1 = ceil_pow2(c.tcy1, e);
        R.ppx = cc.ppx[r];
        R.ppy = cc.ppy[r];
        R.precincts_x = R.x1 > R.x0 ? ceil_pow2(R.x1, R.ppx) - floor_pow2(R.x0, R.ppx) : 0;
        R.precincts_y = R.y1 > R.y0 ? ceil_pow2(R.y1, R.ppy) - floor_pow2(R.y0, R.ppy) : 0;
        c.res.push_back(R);
      }
      comps.push_back(std::move(c));
    }

    // Progression order (B.12)
    const uint8_t max_r = P.max_levels();
    auto add = [&](uint16_t l, uint8_t r) {
      for (uint16_t ci = 0; ci < comps.size(); ++ci) {
        const Comp& c = comps[ci];
        if (r > c.coding.levels) continue;
        const uint32_t n = c.res[r].precincts_x * c.res[r].precincts_y;
        for (uint32_t pr = 0; pr < n; ++pr) order.emplace_back(l, r, ci, pr);
      }
    };
    if (P.progression == Progression::LRCP) {
      for (uint16_t l = 0; l < P.layers; ++l)
        for (uint8_t r = 0; r <= max_r; ++r) add(l, r);
    } else {
      for (uint8_t r = 0; r <= max_r; ++r)
        for (uint16_t l = 0; l < P.layers; ++l) add(l, r);
    }
  }

  PrecinctState& precinct(uint16_t ci, uint8_t r, uint32_t pr) {
    auto key = std::make_tuple(ci, r, pr);
    auto it = precincts.find(key);
    if (it != precincts.end()) return it->second;
    const Comp& c = comps[ci];
    const Resolution& R = c.res[r];
    const unsigned levels = c.coding.levels;
    // Precinct bounds in resolution coordinates (unclipped)
    const uint32_t px = pr % R.precincts_x, py = pr / R.precincts_x;
    const uint64_t prx0 = (uint64_t(floor_pow2(R.x0, R.ppx)) + px) << R.ppx;
    const uint64_t pry0 = (uint64_t(floor_pow2(R.y0, R.ppy)) + py) << R.ppy;

    PrecinctState st;
    const int nbands = r == 0 ? 1 : 3;
    const unsigned xcb = std::min<unsigned>(c.coding.xcb, R.ppx - (r == 0 ? 0 : 1));
    const unsigned ycb = std::min<unsigned>(c.coding.ycb, R.ppy - (r == 0 ? 0 : 1));
    for (int b = 0; b < nbands; ++b) {
      // Band bounds (B-15)
      unsigned xob = 0, yob = 0, nb = levels;
      if (r > 0) {
        nb = levels - r + 1;
        xob = (b == 0 || b == 2) ? 1 : 0;  // HL, HH
        yob = (b == 1 || b == 2) ? 1 : 0;  // LH, HH
      }
      const uint64_t half = r > 0 ? (uint64_t(1) << (nb - 1)) : 0;
      auto band_coord = [&](uint32_t v, unsigned ob) -> uint64_t {
        const uint64_t off = half * ob;
        return v > off ? (v - off + (uint64_t(1) << nb) - 1) >> nb : 0;
      };
      const uint64_t bx0 = band_coord(c.tcx0, xob), bx1 = band_coord(c.tcx1, xob);
      const uint64_t by0 = band_coord(c.tcy0, yob), by1 = band_coord(c.tcy1, yob);
      // Precinct in band coordinates
      const unsigned shift = r > 0 ? 1 : 0;
      const uint64_t ppx0 = prx0 >> shift, ppy0 = pry0 >> shift;
      const uint64_t ppx1 = ppx0 + (uint64_t(1) << (R.ppx - shift));
      const uint64_t ppy1 = ppy0 + (uint64_t(1) << (R.ppy - shift));
      const uint64_t x0 = std::max(bx0, ppx0), x1 = std::min(bx1, ppx1);
      const uint64_t y0 = std::max(by0, ppy0), y1 = std::min(by1, ppy1);
      BandPrecinct bp;
      if (x1 > x0 && y1 > y0) {
        bp.cbw = static_cast<uint32_t>(((x1 + (uint64_t(1) << xcb) - 1) >> xcb) - (x0 >> xcb));
        bp.cbh = static_cast<uint32_t>(((y1 + (uint64_t(1) << ycb) - 1) >> ycb) - (y0 >> ycb));
        bp.inclusion = TagTree(bp.cbw, bp.cbh);
        bp.zero_bitplanes = TagTree(bp.cbw, bp.cbh);
        bp.blocks.resize(size_t(bp.cbw) * bp.cbh);
      }
      st.bands.push_back(std::move(bp));
    }
    return precincts.emplace(key, std::move(st)).first->second;
  }

  static uint32_t max_passes(uint8_t style, bool first, uint32_t prev_max) {
    if (style & CBLK_TERMALL) return 1;
    if (style & CBLK_BYPASS) {
      if (first) return 10;
      return (prev_max == 1 || prev_max == 10) ? 2 : 1;
    }
    return 109;
  }

  bool next(Packet& out) {
    if (index >= order.size()) return false;
    const auto [l, r, ci, pr] = order[index++];
    out = Packet{};
    out.layer = l;
    out.resolution = r;
    out.component = ci;
    out.precinct = pr;
    out.offset = pos;
    if (pos >= stream.size()) throw unsupported_error("the tile data ends before packet " + std::to_string(index - 1));

    uint64_t p = pos;
    // SOP
    if (params.sop && p + 6 <= stream.size() && stream.byte(p) == 0xFF && stream.byte(p + 1) == 0x91) p += 6;

    HeaderBits bits(stream, p);
    uint64_t body = 0;
    const uint8_t style = comps[ci].coding.style;
    if (!bits.bit()) {
      out.empty = true;
    } else {
      PrecinctState& st = precinct(ci, r, pr);
      for (auto& band : st.bands) {
        for (uint32_t y = 0; y < band.cbh; ++y) {
          for (uint32_t x = 0; x < band.cbw; ++x) {
            CodeBlock& cb = band.blocks[size_t(y) * band.cbw + x];
            bool included;
            const bool first = !cb.included;
            if (first)
              included = band.inclusion.decode(bits, x, y, uint32_t(l) + 1);
            else
              included = bits.bit() != 0;
            if (!included) continue;
            if (first) {
              uint32_t t = 1;
              while (!band.zero_bitplanes.decode(bits, x, y, t)) {
                if (++t > 80) throw unsupported_error("a damaged packet header (zero bit-planes)");
              }
              cb.included = true;
            }
            // Number of coding passes (Table B.4)
            uint32_t passes;
            if (!bits.bit())
              passes = 1;
            else if (!bits.bit())
              passes = 2;
            else {
              uint32_t v = bits.bits(2);
              if (v != 3)
                passes = 3 + v;
              else if ((v = bits.bits(5)) != 31)
                passes = 6 + v;
              else
                passes = 37 + bits.bits(7);
            }
            // Lblock
            while (bits.bit()) {
              if (++cb.lblock > 32) throw unsupported_error("a damaged packet header (Lblock)");
            }
            // Lengths of the codeword segments
            if (cb.segs.empty() || cb.segs.back().passes == cb.segs.back().max_passes) {
              const bool first_seg = cb.segs.empty();
              cb.segs.push_back({max_passes(style, first_seg, first_seg ? 0 : cb.segs.back().max_passes), 0});
            }
            uint32_t n = passes;
            for (;;) {
              CodeBlock::Seg& s = cb.segs.back();
              const uint32_t take = std::min(s.max_passes - s.passes, n);
              const int nbits = static_cast<int>(cb.lblock) + floor_log2(take);
              if (nbits > 32) throw unsupported_error("a damaged packet header (length)");
              body += bits.bits(nbits);
              s.passes += take;
              n -= take;
              if (n == 0) break;
              cb.segs.push_back({max_passes(style, false, s.max_passes), 0});
            }
          }
        }
      }
    }
    p = bits.finish();
    // EPH
    if (params.eph) {
      if (p + 2 > stream.size() || stream.byte(p) != 0xFF || stream.byte(p + 1) != 0x92)
        throw unsupported_error("EPH marker missing after a packet header");
      p += 2;
    }
    out.header_length = static_cast<uint32_t>(p - pos);
    out.body_length = body;
    pos = p + body;
    if (pos > stream.size())
      throw unsupported_error("a packet runs past the end of the tile data (damaged header or unsupported coding)");
    return true;
  }
};

TileWalker::TileWalker(ByteCache& cache, const CodestreamLayout& layout, const CodingParams& params, uint16_t tile)
    : impl_(new Impl(cache, layout, params, tile)) {}
TileWalker::~TileWalker() = default;
bool TileWalker::next(Packet& out) { return impl_->next(out); }
size_t TileWalker::num_packets() const { return impl_->order.size(); }
uint8_t TileWalker::resolution_of(size_t i) const { return std::get<1>(impl_->order.at(i)); }
uint16_t TileWalker::layer_of(size_t i) const { return std::get<0>(impl_->order.at(i)); }
uint16_t TileWalker::component_of(size_t i) const { return std::get<2>(impl_->order.at(i)); }
TileStream& TileWalker::stream() { return impl_->stream; }

}  // namespace j2kf
