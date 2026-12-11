// j2k_fetch: fetches a JPEG 2000 file at a discard level, reading only the
// bytes that level needs where it can, and writes a reduced codestream.
//
//   j2k_fetch <url or file> -d N -o out.j2c [options]
//
// The output is HTJ2K (a codestream, or a JPH file for -o *.jph) unless
// --part1 asks for the reduced Part 1 codestream.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/reduce.hpp"
#if defined(J2KF_WITH_OPENHTJ2K)
#include "j2k_fetch/j2k_fetch.hpp"
#endif
#if defined(J2KF_WITH_CURL)
#include "j2k_fetch/http.hpp"
#endif

using namespace j2kf;

namespace {

const char* kUsage =
    "usage: j2k_fetch <url or file> -d N [-o out.j2c] [options]\n"
    "\n"
    "Fetches the image at discard level N (each level halves the width and\n"
    "height) and writes it with N fewer decomposition levels, transcoded to\n"
    "HTJ2K: a codestream, or a JPH file when FILE ends in .jph.\n"
    "\n"
    "options:\n"
    "  -d, --discard N        discard level (default 0)\n"
    "  -o, --output FILE      where to write the result (default: none)\n"
    "  --part1                write the reduced Part 1 codestream, not HTJ2K\n"
    "  --keep-layers          HTJ2K: keep the quality layers (default: one layer)\n"
    "  --order lrcp|rlcp      HTJ2K: progression order of the output (default: the input's)\n"
    "  --threads N            transcoder threads, 0 = all (default 1)\n"
    "  --whole                always fetch the whole file\n"
    "  --unreduced-fallback   if the reduction can't handle the file, output it whole, at full size\n"
    "  --approximate          drop the top quality layers of a file with the Second Life layer sizes\n"
    "                         (fewer bytes, slightly lower quality than a full decode)\n"
    "  --max-layers N         keep at most N quality layers (fewer bytes, lower quality)\n"
    "  --no-ladder            don't plan reads from the Second Life layer sizes\n"
    "  --read-ahead BYTES     smallest read while walking headers (default 4096)\n"
    "  --max-read-ahead BYTES largest (default 262144)\n"
    "  --fixed                no adaptive read-ahead or time-based switch\n"
    "  --first-read BYTES     size of the first read (default 16384)\n"
    "  --whole-below BYTES    fetch files up to this size whole (default 65536)\n"
    "  --min-discard-walk N   multi-layer LRCP: walk only from this level (default 1)\n"
    "  --max-requests N       then fetch the rest at once (default 64)\n"
    "  -H, --header H         add a request header (repeatable)\n"
    "  --json                 print the result as JSON\n";

bool is_url(const std::string& s) { return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0; }

std::string json_str(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}

}  // namespace

int main(int argc, char** argv) {
  std::string input, output;
  ReduceOptions opt;
  bool json = false, part1 = false, keep_layers = false;
  int order = -1;
  unsigned threads = 1;
  std::vector<std::string> headers;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::cerr << a << " needs a value\n" << kUsage;
        std::exit(2);
      }
      return argv[++i];
    };
    auto number = [&]() { return std::strtoull(value().c_str(), nullptr, 10); };
    if (a == "-h" || a == "--help") {
      std::cout << kUsage;
      return 0;
    } else if (a == "-d" || a == "--discard") {
      opt.discard = static_cast<unsigned>(number());
    } else if (a == "-o" || a == "--output") {
      output = value();
    } else if (a == "--part1") {
      part1 = true;
    } else if (a == "--keep-layers") {
      keep_layers = true;
    } else if (a == "--order") {
      const std::string v = value();
      if (v == "lrcp" || v == "LRCP") {
        order = 0;
      } else if (v == "rlcp" || v == "RLCP") {
        order = 1;
      } else {
        std::cerr << "--order: lrcp or rlcp\n";
        return 2;
      }
    } else if (a == "--threads") {
      threads = static_cast<unsigned>(number());
    } else if (a == "--whole") {
      opt.force_whole_file = true;
    } else if (a == "--unreduced-fallback") {
      opt.unreduced_fallback = true;
    } else if (a == "--approximate") {
      opt.approximate = true;
    } else if (a == "--max-layers") {
      opt.max_layers = static_cast<unsigned>(number());
    } else if (a == "--no-ladder") {
      opt.use_layer_ladder = false;
    } else if (a == "--read-ahead") {
      opt.read_ahead = number();
    } else if (a == "--max-read-ahead") {
      opt.max_read_ahead = number();
    } else if (a == "--fixed") {
      opt.adaptive = false;
    } else if (a == "--first-read") {
      opt.first_read = number();
    } else if (a == "--whole-below") {
      opt.whole_file_below = number();
    } else if (a == "--min-discard-walk") {
      opt.min_discard_for_walk = static_cast<unsigned>(number());
    } else if (a == "--max-requests") {
      opt.max_walk_requests = static_cast<unsigned>(number());
    } else if (a == "-H" || a == "--header") {
      headers.push_back(value());
    } else if (a == "--json") {
      json = true;
    } else if (!a.empty() && a[0] == '-') {
      std::cerr << "unknown option " << a << "\n" << kUsage;
      return 2;
    } else if (input.empty()) {
      input = a;
    } else {
      std::cerr << "only one input\n" << kUsage;
      return 2;
    }
  }
  if (input.empty()) {
    std::cerr << kUsage;
    return 2;
  }

  try {
    std::unique_ptr<RangeSource> source;
    if (is_url(input)) {
#if defined(J2KF_WITH_CURL)
      HttpOptions ho;
      ho.headers = headers;
      ho.allow_full_download = true;
      source = std::make_unique<HttpRangeSource>(input, ho);
#else
      throw fetch_error("built without HTTP support");
#endif
    } else {
      source = std::make_unique<FileRangeSource>(input);
    }
#if !defined(J2KF_WITH_OPENHTJ2K)
    if (!part1) throw fetch_error("built without OpenHTJ2K: only --part1 output");
#endif
    const auto start = std::chrono::steady_clock::now();
    std::vector<uint8_t> data;
    ReduceResult r;
    double transcode_secs = 0;
    std::string format = "Part 1 codestream";
    if (part1) {
      r = fetch_reduced(*source, opt);
      data = std::move(r.codestream);
    } else {
#if defined(J2KF_WITH_OPENHTJ2K)
      FetchOptions fo;
      fo.reduce = opt;
      const bool jph = output.size() >= 4 && output.compare(output.size() - 4, 4, ".jph") == 0;
      fo.format = jph ? OutputFormat::jph : OutputFormat::htj2k_codestream;
      format = jph ? "HTJ2K (JPH file)" : "HTJ2K codestream";
      fo.keep_layers = keep_layers;
      fo.threads = threads;
      fo.progression = static_cast<OutputProgression>(order);
      FetchResult fr = fetch(*source, fo);
      data = std::move(fr.data);
      r = std::move(fr.info);
      transcode_secs = fr.transcode_seconds;
#endif
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!output.empty()) {
      std::FILE* f = std::fopen(output.c_str(), "wb");
      if (!f || std::fwrite(data.data(), 1, data.size(), f) != data.size()) {
        std::cerr << "cannot write " << output << "\n";
        return 1;
      }
      std::fclose(f);
    }
    if (json) {
      std::cout << "{\"input\": " << json_str(input) << ", \"discard\": " << r.discard << ", \"width\": " << r.width
                << ", \"height\": " << r.height << ", \"levels_before\": " << r.levels_before
                << ", \"levels_after\": " << r.levels_after << ", \"progression\": " << json_str(r.progression)
                << ", \"layers\": " << r.layers << ", \"layers_kept\": " << r.layers_kept
                << ", \"layer_ladder\": " << (r.layer_ladder ? "true" : "false") << ", \"reduced\": " << (r.reduced ? "true" : "false")
                << ", \"strategy\": " << json_str(r.strategy)
                << ", \"reason\": " << json_str(r.reason) << ", \"source_size\": " << r.source_size
                << ", \"bytes_read\": " << r.bytes_read << ", \"requests\": " << r.reads
                << ", \"rtt_ms\": " << r.rtt_ms << ", \"bandwidth\": " << r.bandwidth
                << ", \"read_ahead\": " << r.read_ahead << ", \"switch_reason\": " << json_str(r.switch_reason)
                << ", \"packets_walked\": " << r.packets_walked << ", \"packets_kept\": " << r.packets_kept
                << ", \"output_size\": " << data.size() << ", \"format\": " << json_str(format)
                << ", \"transcode_seconds\": " << transcode_secs << ", \"seconds\": " << secs << "}\n";
    } else {
      std::cout << input << "\n"
                << "  discard " << r.discard << ": " << r.width << " x " << r.height << " (" << r.levels_before
                << " -> " << r.levels_after << " levels), " << r.progression << ", " << r.layers << " layer(s)"
                << (r.layers_kept < r.layers ? ", kept " + std::to_string(r.layers_kept) : std::string())
                << (r.layer_ladder ? ", Second Life layer sizes" : "") << "\n"
                << "  strategy " << r.strategy << ": " << r.reason << "\n"
                << "  read " << r.bytes_read << " of " << r.source_size << " bytes in " << r.reads << " request(s), "
                << secs * 1000 << " ms\n"
                << "  packets: " << r.packets_kept << " kept of " << r.packets_walked << " walked\n";
      if (r.rtt_ms > 0)
        std::cout << "  link: round trip " << r.rtt_ms << " ms, " << r.bandwidth / 1e6 << " MB/s; read-ahead "
                  << r.read_ahead << " bytes\n";
      if (!r.switch_reason.empty()) std::cout << "  switched: " << r.switch_reason << "\n";
      std::cout
                << "  output " << data.size() << " bytes, " << format;
      if (!part1) std::cout << " (transcoded in " << transcode_secs * 1000 << " ms)";
      std::cout << (output.empty() ? "" : " -> " + output) << "\n";
    }
  } catch (const std::exception& e) {
    std::cerr << "j2k_fetch: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
