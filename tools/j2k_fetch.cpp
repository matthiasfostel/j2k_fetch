// j2k_fetch: fetches a JPEG 2000 file at a discard level, reading only the
// bytes that level needs where it can, and writes a reduced codestream.
//
//   j2k_fetch <url or file> -d N -o out.j2c [options]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/reduce.hpp"
#if defined(J2KF_WITH_CURL)
#include "j2k_fetch/http.hpp"
#endif

using namespace j2kf;

namespace {

const char* kUsage =
    "usage: j2k_fetch <url or file> -d N [-o out.j2c] [options]\n"
    "\n"
    "Fetches the image at discard level N (each level halves the width and\n"
    "height) and writes it as a JPEG 2000 codestream with N fewer levels.\n"
    "\n"
    "options:\n"
    "  -d, --discard N        discard level (default 0)\n"
    "  -o, --output FILE      where to write the codestream (default: none)\n"
    "  --whole                always fetch the whole file\n"
    "  --read-ahead BYTES     size of each read while walking headers (default 4096)\n"
    "  --first-read BYTES     size of the first read (default 16384)\n"
    "  --whole-below BYTES    fetch files up to this size whole (default 65536)\n"
    "  --min-discard-walk N   multi-layer LRCP: walk only from this level (default 1)\n"
    "  --max-requests N       then fetch the rest at once (default 32)\n"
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
  bool json = false;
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
    } else if (a == "--whole") {
      opt.force_whole_file = true;
    } else if (a == "--read-ahead") {
      opt.read_ahead = number();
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
    const auto start = std::chrono::steady_clock::now();
    ReduceResult r = fetch_reduced(*source, opt);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!output.empty()) {
      std::FILE* f = std::fopen(output.c_str(), "wb");
      if (!f || std::fwrite(r.codestream.data(), 1, r.codestream.size(), f) != r.codestream.size()) {
        std::cerr << "cannot write " << output << "\n";
        return 1;
      }
      std::fclose(f);
    }
    if (json) {
      std::cout << "{\"input\": " << json_str(input) << ", \"discard\": " << r.discard << ", \"width\": " << r.width
                << ", \"height\": " << r.height << ", \"levels_before\": " << r.levels_before
                << ", \"levels_after\": " << r.levels_after << ", \"progression\": " << json_str(r.progression)
                << ", \"layers\": " << r.layers << ", \"strategy\": " << json_str(r.strategy)
                << ", \"reason\": " << json_str(r.reason) << ", \"source_size\": " << r.source_size
                << ", \"bytes_read\": " << r.bytes_read << ", \"requests\": " << r.reads
                << ", \"packets_walked\": " << r.packets_walked << ", \"packets_kept\": " << r.packets_kept
                << ", \"output_size\": " << r.codestream.size() << ", \"seconds\": " << secs << "}\n";
    } else {
      std::cout << input << "\n"
                << "  discard " << r.discard << ": " << r.width << " x " << r.height << " (" << r.levels_before
                << " -> " << r.levels_after << " levels), " << r.progression << ", " << r.layers << " layer(s)\n"
                << "  strategy " << r.strategy << ": " << r.reason << "\n"
                << "  read " << r.bytes_read << " of " << r.source_size << " bytes in " << r.reads << " request(s), "
                << secs * 1000 << " ms\n"
                << "  packets: " << r.packets_kept << " kept of " << r.packets_walked << " walked\n"
                << "  output " << r.codestream.size() << " bytes" << (output.empty() ? "" : " -> " + output) << "\n";
    }
  } catch (const std::exception& e) {
    std::cerr << "j2k_fetch: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
