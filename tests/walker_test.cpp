// Checks the packet walker against the packet lengths that PLT marker
// segments record, and the reduction's choice of strategy.
#include <cstdio>
#include <string>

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
    const auto r = reduce("lrcp_7layers_512.j2k", o);
    CHECK(r.strategy == "walk+rest");
    CHECK(r.reads <= 3 + 2 + 2);
  }
  {  // RLCP stops once past the wanted resolutions
    ReduceOptions o;
    o.discard = 4;
    o.whole_file_below = 0;
    const auto r = reduce("opj_rlcp_tp_r.j2k", o);
    CHECK(r.packets_walked < 3 * 3 * 6);
    CHECK(r.bytes_read < r.source_size);
  }
  // Refused
  CHECK(reduce_throws("opj_rpcl.j2k", 1));       // RPCL
  CHECK(reduce_throws("lrcp_tiles_ht.jph", 1));  // HT block coder
  CHECK(reduce_throws("lrcp_layers.j2k", 6));    // more than the 5 levels

  if (failures)
    std::fprintf(stderr, "%d check(s) failed\n", failures);
  else
    std::printf("walker_test: all checks passed\n");
  return failures ? 1 : 0;
}
