#include "j2k_fetch/reduce.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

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
    const auto t0 = std::chrono::steady_clock::now();
    auto out = inner_.read(offset, length);
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double own = inner_.last_read_seconds();
    if (own >= 0) t = own;
    seconds += t;
    bytes += out.size();
    samples.push_back({static_cast<double>(out.size()), t});
    return out;
  }
  struct Sample {
    double bytes, seconds;
  };
  std::vector<Sample> samples;
  double seconds = 0;
  std::optional<uint64_t> size() const override { return inner_.size(); }
  std::string describe() const override { return inner_.describe(); }
  double last_read_seconds() const override { return inner_.last_read_seconds(); }
  unsigned reads = 0;
  uint64_t bytes = 0;

 private:
  RangeSource& inner_;
};

// Round-trip time and bandwidth from the reads so far: a least-squares fit
// of seconds = rtt + bytes / bandwidth.
struct Link {
  bool known = false;
  double rtt = 0;        // seconds
  double bandwidth = 0;  // bytes per second
};

Link estimate_link(const std::vector<CountingSource::Sample>& s) {
  Link l;
  if (s.empty()) return l;
  double mx = 0, my = 0, min_y = s[0].seconds, max_x = 0, best_rate = 0;
  for (const auto& p : s) {
    mx += p.bytes;
    my += p.seconds;
    min_y = std::min(min_y, p.seconds);
    max_x = std::max(max_x, p.bytes);
    if (p.seconds > 0) best_rate = std::max(best_rate, p.bytes / p.seconds);
  }
  mx /= s.size();
  my /= s.size();
  double sxx = 0, sxy = 0;
  for (const auto& p : s) {
    sxx += (p.bytes - mx) * (p.bytes - mx);
    sxy += (p.bytes - mx) * (p.seconds - my);
  }
  const double floor_rtt = 1e-4;
  if (s.size() >= 2 && sxx > 0) {
    const double b = sxy / sxx, a = my - b * mx;
    if (b > 0) {
      l.bandwidth = 1 / b;
      l.rtt = std::max(floor_rtt, std::min(a, min_y));
    } else {
      // Time does not grow with size: the round trip dominates
      l.rtt = std::max(floor_rtt, min_y);
      l.bandwidth = std::max(best_rate, 1.0) * 4;
    }
  } else {
    // One size only: split the time evenly between latency and transfer
    l.rtt = std::max(floor_rtt, min_y / 2);
    l.bandwidth = best_rate > 0 ? best_rate * 2 : 1e9;
  }
  l.known = true;
  return l;
}

uint64_t pow2_clamp(double v, uint64_t lo, uint64_t hi) {
  uint64_t p = 1;
  while (p < v && p < hi) p <<= 1;
  return std::min(hi, std::max(lo, p));
}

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
                                         uint16_t layers, uint32_t& out_w, uint32_t& out_h) {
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
            throw unsupported_error("the tile width is not a multiple of 2^discard");
          nxt = xt >> d;
        }
        if (L.tiles_y == 1) {
          nyt = std::max<uint32_t>(1, nysiz - nyto);
        } else {
          if ((yt & mask) || (yto & mask))
            throw unsupported_error("the tile height is not a multiple of 2^discard");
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
      case COD:
        put16(b, 4, layers);  // SGcod: Lcod Scod order layers(2) MCT
        reduce_sp(b, 7, b[2] & 1, d);
        break;
      case COC: reduce_sp(b, 3 + ci, b[2 + ci] & 1, d); break;
      case QCD: reduce_q(b, 2, d); break;
      case QCC: reduce_q(b, 2 + ci, d); break;
      case TLM:
      case PLM:
        continue;  // packet and tile-part lengths no longer apply
      case POC:
      case PPM:
        throw unsupported_error("POC and PPM are not supported");
      default: break;
    }
    append16(out, seg.marker);
    out.insert(out.end(), b.begin(), b.end());
  }
  return out;
}

}  // namespace

std::vector<uint64_t> layer_ladder(uint32_t width, uint32_t height, uint32_t components, bool reversible) {
  // As llimagej2ckdu.cpp computes it, in 32-bit unsigned and float arithmetic
  constexpr uint32_t first_packet = 600, min_layer = 2000, max_layers = 64;
  uint32_t max_bytes = width * height * components;
  max_bytes = static_cast<uint32_t>(static_cast<float>(max_bytes) * (1.f / 8.f));
  std::vector<uint64_t> t = {first_packet};
  for (uint32_t i = min_layer; i < max_bytes && t.size() < max_layers - 1; i *= 4) t.push_back(i);
  if (t.back() < max_bytes) t.push_back(max_bytes);
  if (reversible && (width >= 32 || height >= 32)) t.push_back(0);
  return t;
}

namespace {
// Layer l of the ladder adds less than a quarter of what layer l-1 added.
bool is_sliver(const std::vector<uint64_t>& t, unsigned l) {
  return l >= 2 && l < t.size() && (t[l] - t[l - 1]) * 4 < t[l - 1] - t[l - 2];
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

  // Quality layers: the ladder, and how many layers to keep
  std::vector<uint64_t> ladder;
  if (opt.use_layer_ladder && P.layers > 1 && L.num_tiles() == 1 && res.source_size) {
    const bool reversible = !P.components.empty() && P.components[0].transform == 1;
    std::vector<uint64_t> t =
        layer_ladder(L.width, L.height, static_cast<uint32_t>(L.components.size()), reversible);
    const uint64_t size = res.source_size - L.codestream_offset;
    // The layers below the last end where the ladder says, so the file is
    // longer than the last but one total; and the last ends by its total.
    if (t.size() == P.layers && size > t[t.size() - 2] &&
        (t.back() == 0 || size <= t.back() + t.back() / 100 + 1024)) {
      if (t.back() == 0) t.back() = size;
      ladder = std::move(t);
    }
  }
  res.layer_ladder = !ladder.empty();
  uint16_t kept = P.layers;
  if (opt.max_layers) kept = static_cast<uint16_t>(std::min<unsigned>(kept, opt.max_layers));
  if (opt.approximate && !ladder.empty()) {
    const unsigned drop = (opt.discard + 1) / 2;
    kept = static_cast<uint16_t>(std::min<unsigned>(kept, P.layers > drop ? P.layers - drop : 1));
  }
  res.layers_kept = kept;
  const bool all_layers = kept == P.layers;

  // Strategy
  bool whole = false;
  if (opt.force_whole_file) {
    whole = true;
    res.reason = "asked for";
  } else if (opt.discard == 0 && all_layers) {
    whole = true;
    res.reason = "discard 0 needs every packet";
  } else if (res.source_size && res.source_size <= opt.whole_file_below) {
    whole = true;
    res.reason = "the file is small (" + std::to_string(res.source_size) + " bytes)";
  } else if (P.progression == Progression::LRCP && P.layers > 1 && all_layers &&
             opt.discard < opt.min_discard_for_walk) {
    whole = true;
    res.reason = "LRCP with several layers at a low discard level";
  } else if (P.progression == Progression::LRCP && !ladder.empty()) {
    res.reason = "LRCP whose layers match the Second Life viewer's sizes: read the layers below the last "
                 "wanted one at once, then walk";
  } else {
    res.reason = P.progression == Progression::RLCP || P.layers == 1
                     ? "the wanted resolutions come first in each tile"
                     : "LRCP with several layers: walk the packet headers";
  }
  if (whole) {
    res.strategy = "whole_file";
    if (res.source_size) cache.prefetch(0, res.source_size);
  } else {
    res.strategy = P.progression == Progression::LRCP && !ladder.empty() ? "ladder" : "walk";
  }
  const bool use_ladder = res.strategy == "ladder";

  try {
  // Walk each tile and keep the packets of the wanted resolutions
  uint32_t out_w = 0, out_h = 0;
  std::vector<uint8_t> out = reduced_main_header(L, P, opt.discard, kept, out_w, out_h);
  res.width = out_w;
  res.height = out_h;
  for (uint32_t t = 0; t < L.num_tiles(); ++t) {
    TileWalker walker(cache, L, P, static_cast<uint16_t>(t));
    TileStream& stream = walker.stream();
    std::vector<uint8_t> data;
    uint16_t sop_seq = 0;
    Packet pk;

    // The last packet needed: the walk stops there
    size_t last_needed = 0;
    bool any_needed = false;
    for (size_t i = 0; i < walker.num_packets(); ++i) {
      const unsigned keep_r = P.components[walker.component_of(i)].levels - opt.discard;
      if (walker.resolution_of(i) <= keep_r && walker.layer_of(i) < kept) {
        last_needed = i;
        any_needed = true;
      }
    }

    const unsigned reads_before = source.reads;
    const double seconds_before = source.seconds;
    uint64_t read_ahead = std::max<uint64_t>(opt.read_ahead, 512);
    auto tune = [&] {
      if (!opt.adaptive || whole) return;
      const Link link = estimate_link(source.samples);
      if (!link.known) return;
      read_ahead = pow2_clamp(link.rtt * link.bandwidth, std::max<uint64_t>(opt.read_ahead, 512),
                              std::max(opt.max_read_ahead, opt.read_ahead));
      res.rtt_ms = link.rtt * 1000;
      res.bandwidth = link.bandwidth;
    };
    tune();
    if (!whole) stream.set_read_ahead(read_ahead);
    res.read_ahead = whole ? 0 : read_ahead;
    bool rest_fetched = whole;
    unsigned tuned_at = source.reads;

    // The ladder: the layers below the last one kept end by their totals, so
    // one read takes them all. The last is walked, after a read sized from the
    // share of wanted bytes in the layers before it.
    //
    // When the last layer kept is a sliver (the ladder's last total just
    // above the one before, as with 2048x2048 RGBA: 2048000, then 2097152),
    // reading the layers below it would read nearly the whole file: then the
    // read stops a layer earlier, and the walk goes on through both.
    const unsigned top = kept - 1u;
    unsigned walk_from = top;  // the first layer walked; the ones below are read at once
    if (use_ladder && top >= 2 && is_sliver(ladder, top)) walk_from = top - 1;
    std::vector<uint64_t> layer_bytes(kept, 0), wanted_bytes(kept, 0);
    uint64_t next_pos = 0;  // in the tile stream: where the next packet starts
    if (use_ladder && any_needed && walk_from >= 1) {
      const uint64_t to = std::min(L.codestream_offset + ladder[walk_from - 1], res.source_size);
      cache.prefetch(0, to);
    }

    for (size_t i = 0; any_needed && i <= last_needed; ++i) {
      if (use_ladder && walk_from >= 1 && walker.layer_of(i) == walk_from &&
          (i == 0 || walker.layer_of(i - 1) != walk_from)) {
        auto share = [&](unsigned l) {
          return layer_bytes[l] ? double(wanted_bytes[l]) / double(layer_bytes[l]) : 1.0;
        };
        // The share falls from layer to layer, by about as much as over the
        // two before, and on a 2048x2048 test by 3x or more into the file's
        // last full-size layer.
        // A guess that's short costs a request more; one that's long, bytes.
        const unsigned w = walk_from;
        const bool last_big = w + 1u == P.layers || (w + 2u == P.layers && is_sliver(ladder, w + 1));
        const double f1 = share(w - 1);
        double f = last_big ? f1 * 0.3 : f1;
        if (w >= 2 && share(w - 2) > 0) f = std::min(f, f1 * f1 / share(w - 2));
        const double est = f * double(ladder[w] - ladder[w - 1]) * 1.25 +
                           double(std::max<uint64_t>(opt.read_ahead, 512));
        stream.prefetch(next_pos, std::min<uint64_t>(static_cast<uint64_t>(est), stream.size() - next_pos));
      }
      if (!walker.next(pk)) break;
      ++res.packets_walked;
      next_pos = pk.offset + pk.length();
      const unsigned keep_r = P.components[pk.component].levels - opt.discard;
      const bool wanted = pk.resolution <= keep_r && pk.layer < kept;
      if (pk.layer < kept) {
        layer_bytes[pk.layer] += pk.length();
        if (wanted) wanted_bytes[pk.layer] += pk.length();
      }
      if (wanted) {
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
      }
      if (rest_fetched || i == last_needed) continue;
      const uint64_t next = pk.offset + pk.length();
      if (next >= stream.size() || stream.loaded(next)) continue;

      // The next packet needs a request. Retune the read-ahead, and decide
      // whether to walk on or take the rest of the tile in one read.
      if (source.reads != tuned_at) {
        tune();
        stream.set_read_ahead(read_ahead);
        res.read_ahead = read_ahead;
        tuned_at = source.reads;
      }
      const unsigned walk_reads = source.reads - reads_before;
      std::string why;
      if (walk_reads >= opt.max_walk_requests) {
        why = "the walk reached " + std::to_string(opt.max_walk_requests) + " requests";
      } else if (opt.adaptive && walk_reads >= 3) {
        const Link link = estimate_link(source.samples);
        const double progress = double(i + 1) / double(last_needed + 1);
        const double spent = source.seconds - seconds_before;
        const double walk_left = spent / progress * (1 - progress);
        const double rest_left = link.rtt + double(stream.size() - next) / link.bandwidth;
        if (rest_left < walk_left) {
          char buf[160];
          std::snprintf(buf, sizeof buf, "the rest (%.0f ms predicted) beat walking on (%.0f ms predicted)",
                        rest_left * 1000, walk_left * 1000);
          why = buf;
        }
      }
      if (!why.empty()) {
        rest_fetched = true;
        if (res.strategy.find("+rest") == std::string::npos) res.strategy += "+rest";
        res.switch_reason = why;
        stream.prefetch(next, stream.size() - next);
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
  } catch (const unsupported_error& e) {
    if (!opt.unreduced_fallback) throw;
    // The whole codestream, as it is: the caller applies the discard level.
    const uint64_t end = L.codestream_length ? L.codestream_offset + *L.codestream_length
                                             : (res.source_size ? res.source_size : source.size().value_or(0));
    if (end <= L.codestream_offset) throw fetch_error(std::string(e.what()) + "; and the file size is unknown");
    cache.prefetch(0, end);
    std::vector<uint8_t> whole;
    if (!cache.get(L.codestream_offset, whole, end - L.codestream_offset)) throw fetch_error("the file is cut off");
    res.codestream = std::move(whole);
    res.reduced = false;
    res.strategy = "whole_file_unreduced";
    res.reason = e.what();
    res.width = L.width;
    res.height = L.height;
    res.levels_after = res.levels_before;
  }
  res.bytes_read = source.bytes;
  res.reads = source.reads;
  res.seconds_reading = source.seconds;
  return res;
}

}  // namespace j2kf
