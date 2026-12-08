// Checks read_layout() against files made by OpenHTJ2K and OpenJPEG.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"
#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/memory_range_source.hpp"

using namespace j2kf;

static int failures = 0;
#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                                \
    }                                                                            \
  } while (0)

// Counts the reads that reach the source.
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
  int reads = 0;
  uint64_t bytes = 0;

 private:
  RangeSource& inner_;
};

static std::string dir;

static CodestreamLayout layout_of(const std::string& name, uint64_t block = 16 * 1024, int* reads = nullptr,
                                  uint64_t* bytes = nullptr) {
  FileRangeSource file(dir + "/" + name);
  CountingSource counting(file);
  ByteCache cache(counting, block);
  CodestreamLayout L = read_layout(cache);
  if (reads) *reads = counting.reads;
  if (bytes) *bytes = counting.bytes;
  return L;
}

static bool throws(const std::function<void()>& f) {
  try {
    f();
  } catch (const fetch_error&) {
    return true;
  }
  return false;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: layout_test <data dir>\n");
    return 2;
  }
  dir = argv[1];

  {  // OpenHTJ2K, LRCP, three layers, one tile, no PLT
    const auto L = layout_of("lrcp_layers.j2k");
    CHECK(L.container == Container::codestream);
    CHECK(L.width == 256 && L.height == 256);
    CHECK(L.components.size() == 3 && L.components[0].bit_depth == 8);
    CHECK(L.progression == Progression::LRCP);
    CHECK(L.layers == 3);
    CHECK(L.levels == 5);
    CHECK(!L.ht);
    CHECK(L.num_tiles() == 1);
    CHECK(L.tile_parts.size() == 1);
    CHECK(L.reached_eoc && L.tile_parts_complete);
    CHECK(!L.has_plt() && L.tlm_segments == 0);
    CHECK(L.warnings.empty());
  }
  {  // The same in RLCP
    const auto L = layout_of("rlcp_layers.j2k");
    CHECK(L.progression == Progression::RLCP);
    CHECK(L.layers == 3);
  }
  {  // JP2 with four tiles and TLM
    const auto L = layout_of("lrcp_tiles.jp2");
    CHECK(L.container == Container::jp2);
    CHECK(L.brand == "jp2 ");
    CHECK(L.codestream_offset == 85);
    CHECK(L.tiles_x == 2 && L.tiles_y == 2);
    CHECK(L.tile_parts.size() == 4);
    CHECK(L.tlm_entries == 4);
    for (size_t i = 0; i < L.tile_parts.size(); ++i) CHECK(L.tile_parts[i].tile == i);
    CHECK(L.reached_eoc);
  }
  {  // Transcoded to HTJ2K, RLCP
    const auto L = layout_of("lrcp_tiles_ht.jph");
    CHECK(L.container == Container::jph);
    CHECK(L.ht && L.has_cap);
    CHECK(L.progression == Progression::RLCP);
    CHECK(L.layers == 2);
  }
  {  // OpenJPEG, PLT and TLM: 3 layers x 6 resolutions x 3 components
    const auto L = layout_of("opj_lrcp_plt_tlm.j2k");
    CHECK(L.has_plt());
    CHECK(L.tile_parts.size() == 1);
    CHECK(L.tile_parts[0].plt_packets == 54);
    CHECK(L.tile_parts[0].plt_bytes == L.tile_parts[0].sot_offset + L.tile_parts[0].length - L.tile_parts[0].body_offset);
    CHECK(L.tlm_entries == 1);
    CHECK(L.warnings.empty());
  }
  {  // Four tiles, each with PLT: 2 layers x 6 resolutions x 3 components
    const auto L = layout_of("opj_lrcp_tiles_plt.j2k");
    CHECK(L.tile_parts.size() == 4);
    for (const auto& tp : L.tile_parts) CHECK(tp.plt_packets == 36);
    CHECK(L.warnings.empty());
  }
  {  // RLCP in a JP2 file with PLT
    const auto L = layout_of("opj_rlcp_plt.jp2");
    CHECK(L.container == Container::jp2);
    CHECK(L.progression == Progression::RLCP);
    CHECK(L.has_plt());
  }
  {  // One tile-part per resolution
    const auto L = layout_of("opj_rlcp_tp_r.j2k");
    CHECK(L.tile_parts.size() == 6);
    for (size_t i = 0; i < L.tile_parts.size(); ++i) {
      CHECK(L.tile_parts[i].tile == 0);
      CHECK(L.tile_parts[i].part == i);
    }
  }
  {  // RPCL is read; the tools refuse it later
    const auto L = layout_of("opj_rpcl.j2k");
    CHECK(L.progression == Progression::RPCL);
    CHECK(to_string(L.progression) == "RPCL");
  }
  {  // Small reads: the headers take a fraction of the file
    int reads = 0;
    uint64_t bytes = 0;
    const auto L = layout_of("opj_lrcp_plt_tlm.j2k", 512, &reads, &bytes);
    CHECK(L.has_plt());
    FileRangeSource file(dir + "/opj_lrcp_plt_tlm.j2k");
    CHECK(bytes < *file.size() / 4);
    CHECK(reads <= 4);
  }
  {  // Not JPEG 2000, and a cut-off main header
    MemoryRangeSource junk(std::vector<uint8_t>(64, 0x42));
    ByteCache c1(junk);
    CHECK(throws([&] { read_layout(c1); }));

    FileRangeSource file(dir + "/lrcp_layers.j2k");
    MemoryRangeSource cut(file.read(0, 60));
    ByteCache c2(cut);
    CHECK(throws([&] { read_layout(c2); }));
  }
  {  // A codestream cut in its tile data: the walk ends with a warning
    FileRangeSource file(dir + "/lrcp_tiles.jp2");
    MemoryRangeSource cut(file.read(0, 4000));
    ByteCache c(cut);
    const auto L = read_layout(c);
    CHECK(!L.warnings.empty());
  }

  if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
  else std::printf("layout_test: all checks passed\n");
  return failures ? 1 : 0;
}
