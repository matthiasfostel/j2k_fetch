// j2k_fetch: fetch a JPEG 2000 image at a discard level, reading only the
// bytes it needs where it can, and transcode it to HTJ2K.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "j2k_fetch/range_source.hpp"
#include "j2k_fetch/reduce.hpp"

namespace j2kf {

enum class OutputFormat {
  htj2k_codestream,  // HTJ2K (Part 15) codestream, .j2c/.jhc
  jph,               // HTJ2K in a JPH file
  part1_codestream,  // the reduced Part 1 codestream, not transcoded
};

// Progression order of the HTJ2K output.
enum class OutputProgression {
  input = -1,  // the order of the input (LRCP or RLCP)
  lrcp = 0,    // layer, resolution, component, position
  rlcp = 1,    // resolution, layer, component, position: the resolutions come first, so a
               // reader can stop after the ones it needs
};

struct FetchOptions {
  ReduceOptions reduce;                       // discard level and fetch strategy
  OutputFormat format = OutputFormat::htj2k_codestream;
  bool keep_layers = false;                   // HTJ2K: keep the quality layers (default: merge into one)
  unsigned threads = 1;                       // transcoder threads; 0 = all hardware threads
  OutputProgression progression = OutputProgression::input;  // HTJ2K output only
};

struct FetchResult {
  std::vector<uint8_t> data;   // the output file
  ReduceResult info;           // sizes and transfer statistics (its codestream is moved into data)
  double fetch_seconds = 0;
  double transcode_seconds = 0;
};

// Reads from any source: a file, memory, a URL (HttpRangeSource) or a
// caller's own transport. Throws fetch_error, or std::exception from the
// transcoder.
FetchResult fetch(RangeSource& source, const FetchOptions& options);

// Transcodes a Part 1 codestream (or JP2 file) to HTJ2K.
std::vector<uint8_t> transcode_to_htj2k(const std::vector<uint8_t>& part1, bool jph, bool keep_layers,
                                        unsigned threads,
                                        OutputProgression progression = OutputProgression::input);

const char* version();

}  // namespace j2kf
