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

  // Size of each read while walking packet headers (the read-ahead).
  uint64_t read_ahead = 4096;
  // The first read, which usually takes the whole main header and, for a
  // small file, the whole file.
  uint64_t first_read = 16384;
  // Fetch the whole file at once when it is no larger than this...
  uint64_t whole_file_below = 64 * 1024;
  // ...or when an LRCP file with several layers is asked for a discard level
  // below this (little to save, many round trips).
  unsigned min_discard_for_walk = 1;
  // When the walk has made this many requests, fetch the rest of the tile data
  // in one request instead.
  unsigned max_walk_requests = 32;
  // Always fetch the whole file (for testing and comparison).
  bool force_whole_file = false;
};

struct ReduceResult {
  std::vector<uint8_t> codestream;
  uint32_t width = 0, height = 0;
  unsigned discard = 0;
  unsigned levels_before = 0, levels_after = 0;
  std::string progression;
  uint16_t layers = 0;

  // How the bytes were fetched: "whole_file", "walk", or "walk+rest" when the
  // request budget ran out.
  std::string strategy;
  std::string reason;          // why the strategy was chosen
  uint64_t source_size = 0;    // 0 when unknown
  uint64_t bytes_read = 0;     // from the source
  unsigned reads = 0;          // requests to the source
  uint64_t packets_walked = 0; // packet headers decoded
  uint64_t packets_kept = 0;
};

// Throws fetch_error when the source cannot be read, is not JPEG 2000, or
// uses something the reduction does not support (see packet_walker.hpp).
ReduceResult fetch_reduced(RangeSource& source, const ReduceOptions& options);

}  // namespace j2kf
