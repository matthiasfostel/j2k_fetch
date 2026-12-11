// Checks the packet walker against the packet lengths that PLT marker
// segments record, and the reduction's choice of strategy.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"
#include "j2k_fetch/coding_params.hpp"
#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/packet_walker.hpp"
#include "j2k_fetch/reduce.hpp"

using namespace j2kf;

static int failures = 0;
#define CHECK(cond)                                                                 \
  do {                                                                              \
    if (!(cond)) {                                                                  \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                                   \
    }                                                                               \
  } while (0)

static std::string dir;

// The packet lengths of one tile, from the PLT segments of its tile-parts.
static std::vector<uint64_t> plt_lengths(ByteCache& c, const CodestreamLayout& L, uint16_t tile) {
  std::vector<uint64_t> out;
  for (const auto& tp : L.tile_parts) {
    if (tp.tile != tile) continue;
    uint64_t h = tp.sot_offset + 12;
    while (h < tp.body_offset - 2) {
      const uint16_t m = c.u16(h), len = c.u16(h + 2);
      if (m == 0xFF58) {
        std::vector<uint8_t> seg;
        c.get(h + 2, seg, len);
        uint64_t v = 0;
        for (size_t i = 3; i < seg.size(); ++i) {
          v = (v << 7) | (seg[i] & 0x7F);
          if (!(seg[i] & 0x80)) {
            out.push_back(v);
            v = 0;
          }
        }
      }
      h += 2 + uint64_t(len);
    }
  }
  return out;
}

static void check_against_plt(const std::string& name) {
  FileRangeSource file(dir + "/" + name);
  ByteCache cache(file, 1024);
  const CodestreamLayout L = read_layout(cache);
  const CodingParams P = read_coding_params(cache, L);
  CHECK(L.has_plt());
  for (uint32_t t = 0; t < L.num_tiles(); ++t) {
    const auto expected = plt_lengths(cache, L, static_cast<uint16_t>(t));
    TileWalker walker(cache, L, P, static_cast<uint16_t>(t));
    CHECK(walker.num_packets() == expected.size());
    Packet pk;
    size_t i = 0;
    uint64_t end = 0;
    while (walker.next(pk)) {
      if (i < expected.size() && pk.length() != expected[i]) {
        std::fprintf(stderr, "%s tile %u packet %zu (l%u r%u c%u p%u): walker %llu, PLT %llu\n", name.c_str(), t, i,
                     pk.layer, pk.resolution, pk.component, pk.precinct, (unsigned long long)pk.length(),
                     (unsigned long long)expected[i]);
        ++failures;
      }
      end = pk.offset + pk.length();
      ++i;
    }
    CHECK(i == expected.size());
    CHECK(end == walker.stream().size());
  }
}

// A source that reports the time a link with this round-trip time and
// bandwidth would take, without waiting (so the tests do not depend on the
// precision of sleeps on a busy machine).
class SlowSource : public RangeSource {
 public:
  SlowSource(RangeSource& inner, double rtt, double bandwidth) : inner_(inner), rtt_(rtt), bw_(bandwidth) {}
  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override {
    auto out = inner_.read(offset, length);
    last_ = rtt_ + out.size() / bw_;
    return out;
  }
  std::optional<uint64_t> size() const override { return inner_.size(); }
  std::string describe() const override { return inner_.describe(); }
  double last_read_seconds() const override { return last_; }

 private:
  RangeSource& inner_;
  double rtt_, bw_, last_ = -1;
};

static ReduceResult reduce_slow(const std::string& name, ReduceOptions o, double rtt, double bw) {
  FileRangeSource file(dir + "/" + name);
  SlowSource slow(file, rtt, bw);
  return fetch_reduced(slow, o);
}

static ReduceResult reduce(const std::string& name, ReduceOptions o) {
  FileRangeSource file(dir + "/" + name);
  return fetch_reduced(file, o);
}

static bool reduce_throws(const std::string& name, unsigned d) {
  try {
    ReduceOptions o;
    o.discard = d;
    reduce(name, o);
  } catch (const fetch_error&) {
    return true;
  }
  return false;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: walker_test <data dir>\n");
    return 2;
  }
  dir = argv[1];

  check_against_plt("opj_lrcp_plt_tlm.j2k");
  check_against_plt("opj_lrcp_tiles_plt.j2k");
  check_against_plt("opj_rlcp_plt.jp2");
  check_against_plt("lrcp_7layers_512_plt.j2k");

  {  // Small files are fetched whole, in one read
    ReduceOptions o;
    o.discard = 2;
    const auto r = reduce("lrcp_layers.j2k", o);
    CHECK(r.strategy == "whole_file");
    CHECK(r.reads == 1);
    CHECK(r.width == 64 && r.height == 64);
  }
  {  // Multi-layer LRCP: the walk reads well under half the file at discard 3
    ReduceOptions o;
    o.discard = 3;
    o.whole_file_below = 0;
    o.adaptive = false;
    const auto r = reduce("lrcp_7layers_512.j2k", o);
    CHECK(r.strategy == "walk");
    CHECK(r.bytes_read < r.source_size / 2);
    CHECK(r.width == 64 && r.height == 64);
    CHECK(r.levels_after == 2);
  }
  {  // Discard 0 or below the walk threshold: whole file
    ReduceOptions o;
    o.whole_file_below = 0;
    o.discard = 0;
    CHECK(reduce("lrcp_7layers_512.j2k", o).strategy == "whole_file");
    o.discard = 1;
    o.min_discard_for_walk = 2;
    CHECK(reduce("lrcp_7layers_512.j2k", o).strategy == "whole_file");
  }
  {  // The request budget: past it, the rest comes in one read
    ReduceOptions o;
    o.discard = 2;
    o.whole_file_below = 0;
    o.read_ahead = 512;
    o.first_read = 512;
    o.max_walk_requests = 3;
    o.adaptive = false;
    const auto r = reduce("lrcp_7layers_512.j2k", o);
    CHECK(r.strategy == "walk+rest");
    CHECK(r.reads <= 3 + 2 + 2);
  }
  {  // RLCP stops once past the wanted resolutions
    ReduceOptions o;
    o.discard = 4;
    o.whole_file_below = 0;
    o.adaptive = false;
    const auto r = reduce("opj_rlcp_tp_r.j2k", o);
    CHECK(r.packets_walked < 3 * 3 * 6);
    CHECK(r.bytes_read < r.source_size);
  }
  {  // Latency-bound link (30 ms, 50 MB/s): few requests, large reads
    ReduceOptions o;
    o.discard = 3;
    o.whole_file_below = 0;
    o.first_read = 4096;
    const auto r = reduce_slow("lrcp_7layers_512.j2k", o, 0.030, 50e6);
    CHECK(r.reads <= 5);
    CHECK(r.rtt_ms > 15 && r.rtt_ms < 60);
    CHECK(r.read_ahead >= 64 * 1024);
  }
  {  // Bandwidth-bound link (1 ms, 300 KB/s): walk on, read little
    ReduceOptions o;
    o.discard = 3;
    o.whole_file_below = 0;
    o.first_read = 4096;
    const auto r = reduce_slow("lrcp_7layers_512.j2k", o, 0.001, 300e3);
    CHECK(r.strategy == "walk");
    CHECK(r.bytes_read < r.source_size * 6 / 10);
    CHECK(r.read_ahead == 4096);
    CHECK(r.bandwidth > 150e3 && r.bandwidth < 600e3);
  }
  {  // Slow round trips and a cut-off budget of time: switches to the rest
    ReduceOptions o;
    o.discard = 1;
    o.whole_file_below = 0;
    o.first_read = 4096;
    o.max_read_ahead = 4096;  // keep the reads small, so walking costs round trips
    const auto r = reduce_slow("lrcp_7layers_512.j2k", o, 0.020, 20e6);
    CHECK(r.strategy == "walk+rest");
    CHECK(r.switch_reason.find("predicted") != std::string::npos);
    CHECK(r.reads <= 8);
  }
  // The Second Life viewer's layer sizes
  CHECK((layer_ladder(2048, 2048, 3, false) ==
         std::vector<uint64_t>{600, 2000, 8000, 32000, 128000, 512000, 1572864}));
  CHECK((layer_ladder(2048, 2048, 4, false) ==
         std::vector<uint64_t>{600, 2000, 8000, 32000, 128000, 512000, 2048000, 2097152}));
  CHECK((layer_ladder(1024, 1024, 4, false) ==
         std::vector<uint64_t>{600, 2000, 8000, 32000, 128000, 512000, 524288}));
  CHECK((layer_ladder(512, 512, 3, false) == std::vector<uint64_t>{600, 2000, 8000, 32000, 98304}));
  CHECK((layer_ladder(128, 128, 4, false) == std::vector<uint64_t>{600, 2000, 8000, 8192}));
  CHECK((layer_ladder(64, 64, 3, true) == std::vector<uint64_t>{600, 1536, 0}));
  CHECK((layer_ladder(16, 16, 3, true) == std::vector<uint64_t>{600}));
  // The layers' COD field of a reduced codestream
  auto cod_layers = [](const std::vector<uint8_t>& cs) {
    for (size_t i = 2; i + 8 < cs.size();) {
      const unsigned m = cs[i] << 8 | cs[i + 1], len = cs[i + 2] << 8 | cs[i + 3];
      if (m == 0xFF52) return unsigned(cs[i + 6] << 8 | cs[i + 7]);
      i += 2 + len;
    }
    return 0u;
  };
  {  // A file with those sizes (512x512, 5 layers): the same output in fewer reads
    for (unsigned d = 1; d <= 4; ++d) {
      ReduceOptions o;
      o.discard = d;
      o.whole_file_below = 0;
      o.adaptive = false;
      const ReduceResult r = reduce("sl_ladder_512.j2k", o);
      o.use_layer_ladder = false;
      const ReduceResult w = reduce("sl_ladder_512.j2k", o);
      CHECK(r.layer_ladder && !w.layer_ladder);
      CHECK(r.strategy == "ladder" && w.strategy == "walk");
      CHECK(r.codestream == w.codestream);
      CHECK(r.layers_kept == 5 && cod_layers(r.codestream) == 5);
      CHECK(r.reads <= 4 && r.reads <= w.reads);
    }
  }
  {  // RGBA, 256x256: the last layer (32000 -> 32768) is a sliver
    for (unsigned d = 1; d <= 3; ++d) {
      ReduceOptions o;
      o.discard = d;
      o.whole_file_below = 0;
      o.adaptive = false;
      const ReduceResult r = reduce("sl_ladder_rgba_256.j2k", o);
      o.use_layer_ladder = false;
      const ReduceResult w = reduce("sl_ladder_rgba_256.j2k", o);
      CHECK(r.layer_ladder && r.strategy == "ladder" && r.codestream == w.codestream);
      CHECK(r.reads <= w.reads && r.bytes_read <= w.bytes_read);
      o.use_layer_ladder = true;
      o.approximate = true;
      CHECK(reduce("sl_ladder_rgba_256.j2k", o).layers_kept == 5 - (d + 1) / 2);
    }
  }
  {  // approximate: the top ceil(d / 2) layers go, in at most three reads
    for (unsigned d = 1; d <= 4; ++d) {
      ReduceOptions o;
      o.discard = d;
      o.whole_file_below = 0;
      o.approximate = true;
      const ReduceResult r = reduce("sl_ladder_512.j2k", o);
      CHECK(r.layers_kept == 5 - (d + 1) / 2);
      CHECK(cod_layers(r.codestream) == r.layers_kept);
      CHECK(r.reads <= 3);
      o.approximate = false;
      CHECK(r.bytes_read < reduce("sl_ladder_512.j2k", o).bytes_read);
    }
    // a file with other layer sizes keeps every layer
    ReduceOptions o;
    o.discard = 2;
    o.approximate = true;
    const ReduceResult r = reduce("lrcp_7layers_512.j2k", o);
    CHECK(!r.layer_ladder && r.layers_kept == 7 && r.strategy == "walk");
  }
  {  // max_layers, on any file; at discard 0 too, without reading the whole file
    ReduceOptions o;
    o.discard = 0;
    o.whole_file_below = 0;
    o.max_layers = 3;
    const ReduceResult r = reduce("lrcp_7layers_512.j2k", o);
    CHECK(r.layers_kept == 3 && cod_layers(r.codestream) == 3);
    CHECK(r.strategy == "walk" && r.width == 512);
    CHECK(r.bytes_read < r.source_size / 2);
    o.discard = 1;
    o.max_layers = 9;  // more than there are: all of them
    CHECK(reduce("lrcp_7layers_512.j2k", o).layers_kept == 7);
  }

  // Refused
  CHECK(reduce_throws("opj_rpcl.j2k", 1));       // RPCL
  CHECK(reduce_throws("lrcp_tiles_ht.jph", 1));  // HT block coder
  CHECK(reduce_throws("lrcp_layers.j2k", 6));    // more than the 5 levels
  CHECK(reduce_throws("tilepart_cod.j2k", 1));   // a COD in the tile-part header

  // unreduced_fallback: the files the reduction refuses come back whole, at full size
  for (const char* name : {"opj_rpcl.j2k", "tilepart_cod.j2k", "lrcp_tiles_ht.jph"}) {
    ReduceOptions o;
    o.discard = 1;
    o.unreduced_fallback = true;
    const ReduceResult r = reduce(name, o);
    std::FILE* f = std::fopen((dir + "/" + name).c_str(), "rb");
    std::vector<uint8_t> file;
    for (int c; (c = std::fgetc(f)) != EOF;) file.push_back(static_cast<uint8_t>(c));
    std::fclose(f);
    // the codestream itself (a JPH file's starts after its boxes)
    const bool inside = r.codestream.size() <= file.size() &&
                        std::search(file.begin(), file.end(), r.codestream.begin(), r.codestream.end()) != file.end();
    CHECK(!r.reduced);
    CHECK(r.strategy == "whole_file_unreduced");
    CHECK(!r.reason.empty());
    CHECK(inside && r.codestream.size() > 100 && r.codestream[0] == 0xFF && r.codestream[1] == 0x4F);
    CHECK(r.width == 256 && r.height == 256 && r.levels_after == r.levels_before);
  }
  {  // a file the reduction handles is reduced as before, fallback or not
    ReduceOptions o;
    o.discard = 1;
    o.unreduced_fallback = true;
    const ReduceResult r = reduce("lrcp_layers.j2k", o);
    CHECK(r.reduced && r.width == 128 && r.strategy != "whole_file_unreduced");
  }
  // a discard level past the file's levels still fails, fallback or not
  {
    bool threw = false;
    try {
      ReduceOptions o;
      o.discard = 6;
      o.unreduced_fallback = true;
      reduce("lrcp_layers.j2k", o);
    } catch (const fetch_error&) {
      threw = true;
    }
    CHECK(threw);
  }

  if (failures)
    std::fprintf(stderr, "%d check(s) failed\n", failures);
  else
    std::printf("walker_test: all checks passed\n");
  return failures ? 1 : 0;
}
