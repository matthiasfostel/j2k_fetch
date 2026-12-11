// Fetches what a discard level needs and builds a codestream at that
// reduced resolution.
//
// Discard level d keeps resolutions 0 .. levels-d of every component: the
// image is ceil(width / 2^d) x ceil(height / 2^d). The output is a JPEG 2000
// codestream (Part 1) with d fewer decomposition levels, whose packets are the
// input's packets for those resolutions, unchanged. A decoder gives the same
// samples as when it decodes the full codestream with "reduce d".
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "j2k_fetch/range_source.hpp"

namespace j2kf {

struct ReduceOptions {
  unsigned discard = 0;

  // Size of each read while walking packet headers (the read-ahead). With
  // `adaptive` this is the smallest; it grows to what the link carries in one
  // round trip, up to max_read_ahead.
  uint64_t read_ahead = 4096;
  uint64_t max_read_ahead = 256 * 1024;
  // The first read, which usually takes the whole main header and, for a
  // small file, the whole file.
  uint64_t first_read = 16384;
  // Fetch the whole file at once when it is no larger than this...
  uint64_t whole_file_below = 64 * 1024;
  // ...or when an LRCP file with several layers is asked for a discard level
  // below this.
  unsigned min_discard_for_walk = 1;
  // Measure the round-trip time and bandwidth of the reads, size the
  // read-ahead from them, and fetch the rest of a tile at once as soon as
  // that is predicted to be quicker than walking on.
  bool adaptive = true;
  // A hard limit: after this many requests in a tile's walk, fetch the rest of
  // the tile at once.
  unsigned max_walk_requests = 64;
  // Always fetch the whole file (for testing and comparison).
  bool force_whole_file = false;
  // When the file uses something the reduction cannot handle (unsupported_error:
  // tile-part COD/COC/POC/PPT, PPM, POC, a progression other than LRCP / RLCP, ...),
  // fetch the whole file and return its codestream as it is, at full size, instead
  // of failing: ReduceResult::reduced is then false, and the caller applies the
  // discard level itself (e.g. when decoding). Off by default.
  bool unreduced_fallback = false;

  // Quality layers. An LRCP file keeps each layer in one run of bytes, so a
  // planner that knows where the layers end can read them in one request.
  //
  // use_layer_ladder: when the file's layers match the sizes the Second Life
  // viewer's Kakadu encoder gives them (see layer_ladder()), read every layer
  // below the last one in one request, then walk only the last. The output
  // is the same; only the requests change. A file that doesn't match is
  // walked as before.
  bool use_layer_ladder = true;
  // Keep at most this many quality layers (0: all). Fewer layers mean fewer
  // bytes and a lower quality than a full decode.
  unsigned max_layers = 0;
  // For a file that matches the ladder: drop the top ceil(discard / 2)
  // layers (at least one layer stays). Each layer of the ladder is four times
  // the bytes of the one below, as each discard level is a quarter of the
  // pixels, and on 2048x2048 tests this kept the result within 44-51 dB
  // (RGB) and 39-47 dB (RGBA) PSNR of the exact one at every level. Other
  // files keep every layer.
  bool approximate = false;
};

// The running byte totals at the end of each quality layer that the Second
// Life viewer asks Kakadu for when it encodes a texture
// (indra/llkdu/llimagej2ckdu.cpp): 600, then 2000 and four times the last
// until width * height * components / 8, which ends the last layer. A
// reversible (5/3) texture of at least 32 pixels on a side has one more layer
// with no limit, given as 0. The totals count from the start of the codestream.
std::vector<uint64_t> layer_ladder(uint32_t width, uint32_t height, uint32_t components, bool reversible);

struct ReduceResult {
  std::vector<uint8_t> codestream;
  uint32_t width = 0, height = 0;
  unsigned discard = 0;
  unsigned levels_before = 0, levels_after = 0;
  std::string progression;
  uint16_t layers = 0;

  // How the bytes were fetched: "whole_file", "walk", "ladder" (the layers
  // below the last in one read, then a walk), with "+rest" when the walk
  // fetched the rest of the tile at once.
  std::string strategy;
  std::string reason;          // why the strategy was chosen
  uint64_t source_size = 0;    // 0 when unknown
  uint64_t bytes_read = 0;     // from the source
  unsigned reads = 0;          // requests to the source
  uint64_t packets_walked = 0; // packet headers decoded
  uint64_t packets_kept = 0;
  double seconds_reading = 0;  // time spent in the source's reads
  double rtt_ms = 0;           // estimated round-trip time (adaptive)
  double bandwidth = 0;        // estimated bytes per second (adaptive)
  uint64_t read_ahead = 0;     // the last read-ahead used
  std::string switch_reason;   // why the walk fetched the rest, if it did
  // False when unreduced_fallback returned the whole codestream at full size (then
  // width, height and levels_after are the full image's, and strategy is
  // "whole_file_unreduced" with the reduction's error in reason).
  bool reduced = true;
  // The quality layers in the output (all of them unless max_layers or
  // approximate dropped some), and whether the file matched the layer ladder.
  uint16_t layers_kept = 0;
  bool layer_ladder = false;
};

// Throws fetch_error when the source cannot be read, is not JPEG 2000, or
// uses something the reduction does not support (see packet_walker.hpp).
ReduceResult fetch_reduced(RangeSource& source, const ReduceOptions& options);

}  // namespace j2kf
