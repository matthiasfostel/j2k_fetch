#include <chrono>

#include "j2k_fetch/j2k_fetch.hpp"
#include "transcoder.hpp"

namespace j2kf {

const char* version() { return "0.1.0"; }

std::vector<uint8_t> transcode_to_htj2k(const std::vector<uint8_t>& part1, bool jph, bool keep_layers,
                                        unsigned threads, OutputProgression progression) {
  // The transcoder reads up to 16 bytes past the input when told it may.
  std::vector<uint8_t> padded;
  padded.reserve(part1.size() + 16);
  padded.assign(part1.begin(), part1.end());
  padded.resize(part1.size() + 16, 0);
  open_htj2k::transcode_options o;
  o.input_padded = true;
  o.jph_output = jph;
  o.layers = keep_layers ? open_htj2k::transcode_layers::keep : open_htj2k::transcode_layers::merge;
  o.num_threads = threads;
  o.progression = progression == OutputProgression::lrcp   ? open_htj2k::transcode_progression::lrcp
                  : progression == OutputProgression::rlcp ? open_htj2k::transcode_progression::rlcp
                                                           : open_htj2k::transcode_progression::input;
  std::vector<uint8_t> out;
  open_htj2k::transcode_part1_to_htj2k(padded.data(), part1.size(), out, o);
  return out;
}

FetchResult fetch(RangeSource& source, const FetchOptions& options) {
  FetchResult r;
  auto t0 = std::chrono::steady_clock::now();
  r.info = fetch_reduced(source, options.reduce);
  auto t1 = std::chrono::steady_clock::now();
  r.fetch_seconds = std::chrono::duration<double>(t1 - t0).count();
  if (options.format == OutputFormat::part1_codestream) {
    r.data = std::move(r.info.codestream);
  } else {
    r.data = transcode_to_htj2k(r.info.codestream, options.format == OutputFormat::jph, options.keep_layers,
                                options.threads, options.progression);
    r.info.codestream.clear();
    r.info.codestream.shrink_to_fit();
    r.transcode_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
  }
  return r;
}

}  // namespace j2kf
