// j2k_probe: reports whether a JPEG 2000 file, and the server it is on, allow
// fetching only the bytes needed for a reduced resolution.
//
//   j2k_probe <url or file> [--origin URL] [--json] [-H "Name: value"]
//             [--max-tile-parts N] [--block-size BYTES]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"
#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/http.hpp"

using namespace j2kf;

namespace {

const char* kUsage =
    "usage: j2k_probe <url or file> [options]\n"
    "\n"
    "Checks whether the bytes for a reduced resolution can be fetched on their own:\n"
    "the server's answers to Range and CORS requests, the progression order, and\n"
    "the markers that locate packets (TLM, PLT, PLM, PPM, PPT).\n"
    "\n"
    "options:\n"
    "  --origin URL         origin of the web page for the CORS checks\n"
    "                       (default https://example.org; give your web app's)\n"
    "  --no-cors            skip the CORS checks\n"
    "  --json               print a JSON report\n"
    "  -H, --header H       add a request header, \"Name: value\" (repeatable)\n"
    "  --max-tile-parts N   stop the tile-part walk after N (default 65536)\n"
    "  --block-size BYTES   size of each ranged read (default 16384)\n"
    "  --timeout SECONDS    per request (default 30)\n";

bool is_url(const std::string& s) { return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0; }

std::string json_str(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}
const char* json_bool(bool b) { return b ? "true" : "false"; }

struct Verdict {
  bool order_supported = false;
  std::string order_note;
  std::string locate;         // exact_plt, exact_plm, packed_headers, tile_part_prefix, header_walk, whole_file
  std::string locate_note;
  bool every_tile_part_has_plt = false;
  bool within_size_limit = true;
  std::vector<std::string> notes;
};

Verdict judge(const CodestreamLayout& L) {
  Verdict v;
  const auto order = L.progression;
  v.order_supported = order == Progression::LRCP || order == Progression::RLCP;
  if (!v.order_supported)
    v.order_note = to_string(order) + " is not supported (only LRCP and RLCP); it would be refused";
  if (L.has_poc || L.tile_headers_change_order()) {
    v.order_supported = false;
    v.order_note = "the progression changes inside the file (POC, or a COD in a tile-part header): not supported";
  }
  if (v.order_supported) v.order_note = to_string(order) + " is supported";

  bool all_plt = !L.tile_parts.empty();
  for (const auto& tp : L.tile_parts) all_plt = all_plt && tp.plt_segments > 0;
  v.every_tile_part_has_plt = all_plt;

  if (all_plt) {
    v.locate = "exact_plt";
    v.locate_note = "every tile-part has PLT: the byte range of each packet is known from the headers";
  } else if (L.plm_segments) {
    v.locate = "exact_plm";
    v.locate_note = "PLM in the main header gives the length of each packet";
  } else if (L.has_ppm || L.has_ppt()) {
    v.locate = "packed_headers";
    v.locate_note = "packet headers are packed in PPM/PPT: decoding them gives each packet's length";
  } else if (order == Progression::RLCP || (order == Progression::LRCP && L.layers == 1)) {
    v.locate = "tile_part_prefix";
    v.locate_note = std::string(order == Progression::RLCP ? "RLCP" : "LRCP with one layer (the same as RLCP)") +
        " without packet lengths: the wanted resolutions are the first bytes of each tile; read from the "
        "start of each tile and stop after their last packet, parsing packet headers as the bytes arrive";
  } else if (order == Progression::LRCP) {
    v.locate = "whole_file";
    v.locate_note =
        "LRCP without packet lengths: the wanted packets are spread through every layer and their lengths are "
        "only in the packet headers, so either fetch the whole file or walk the packet headers with many small "
        "requests";
  } else {
    v.locate = "whole_file";
    v.locate_note = "no packet lengths in the headers";
  }
  if (!L.tile_parts.empty() && L.num_tiles() > 0 && L.tile_parts.size() > L.num_tiles())
    v.notes.push_back(std::to_string(L.tile_parts.size()) + " tile-parts for " + std::to_string(L.num_tiles()) +
                      " tiles: tile-parts split at resolution boundaries can be fetched whole");
  if (L.tlm_segments)
    v.notes.push_back("TLM gives every tile-part's offset without walking SOT marker segments");
  v.within_size_limit = L.width <= 2048 && L.height <= 2048;
  if (!v.within_size_limit) v.notes.push_back("larger than 2048x2048");
  if (L.layers > 1 && order == Progression::LRCP)
    v.notes.push_back(std::to_string(L.layers) + " quality layers: each resolution's packets appear in every layer");
  return v;
}

void print_text(const std::string& input, const ServerReport* srv, const CodestreamLayout* L, const Verdict* v,
                const HttpRangeSource* http, const std::string& error) {
  std::ostream& o = std::cout;
  o << "j2k_probe " << input << "\n";
  if (srv) {
    o << "\nServer\n";
    if (!srv->effective_url.empty() && srv->effective_url != srv->url) o << "  redirected to       " << srv->effective_url << "\n";
    o << "  protocol            " << (srv->http_version.empty() ? "?" : srv->http_version) << "\n";
    o << "  ranged GET          HTTP " << srv->range_status << (srv->range_supported ? " (Range supported)" : " (Range NOT supported)") << "\n";
    o << "  Accept-Ranges       " << (srv->accept_ranges.empty() ? "(absent)" : srv->accept_ranges) << "\n";
    o << "  Content-Range       " << (srv->content_range.empty() ? "(absent)" : srv->content_range) << "\n";
    o << "  size                " << (srv->total_size ? std::to_string(*srv->total_size) + " bytes" : "unknown") << "\n";
    if (!srv->content_type.empty()) o << "  Content-Type        " << srv->content_type << "\n";
    if (!srv->content_encoding.empty()) o << "  Content-Encoding    " << srv->content_encoding << "\n";
    if (srv->range_supported) {
      o << "  several ranges      HTTP " << srv->multi_status
        << (srv->multi_range_supported ? " multipart/byteranges (supported)" : " (not supported: one range per request)") << "\n";
      if (srv->past_end_status) o << "  range past the end  HTTP " << srv->past_end_status << (srv->past_end_status == 416 ? "" : " (416 expected)") << "\n";
    }
    if (!srv->etag.empty()) o << "  ETag                " << srv->etag << "\n";
    if (!srv->last_modified.empty()) o << "  Last-Modified       " << srv->last_modified << "\n";
    if (!srv->cache_control.empty()) o << "  Cache-Control       " << srv->cache_control << "\n";
    std::string cdn;
    if (!srv->server.empty()) cdn += "Server: " + srv->server + "  ";
    if (!srv->via.empty()) cdn += "Via: " + srv->via + "  ";
    if (!srv->x_cache.empty()) cdn += "X-Cache: " + srv->x_cache + "  ";
    if (!srv->cf_cache_status.empty()) cdn += "CF-Cache-Status: " + srv->cf_cache_status + "  ";
    if (!srv->age.empty()) cdn += "Age: " + srv->age;
    if (!cdn.empty()) o << "  CDN                 " << cdn << "\n";
    if (!srv->origin.empty()) {
      o << "\nBrowser (origin " << srv->origin << ")\n";
      o << "  Allow-Origin        " << (srv->allow_origin.empty() ? "(absent)" : srv->allow_origin) << (srv->cors_get_ok ? "  ok" : "  BLOCKED") << "\n";
      o << "  Expose-Headers      " << (srv->expose_headers.empty() ? "(absent)" : srv->expose_headers)
        << (srv->cors_exposes_content_range ? "  ok" : "  Content-Range not readable by the page") << "\n";
      o << "  preflight (Range)   HTTP " << srv->preflight_status << (srv->cors_preflight_ok ? "  ok" : "  not allowed (only needed for several ranges per request)") << "\n";
      o << "  ready for the web   " << (srv->browser_ready() ? "yes" : "no") << "\n";
    }
    for (const auto& n : srv->notes) o << "  note: " << n << "\n";
  }
  if (L) {
    o << "\nFile\n";
    o << "  format              " << to_string(L->container) << (L->brand.empty() ? "" : " (brand '" + L->brand + "')") << "\n";
    o << "  codestream          at byte " << L->codestream_offset;
    if (L->codestream_length) o << ", " << *L->codestream_length << " bytes";
    o << "; main header " << L->main_header_length << " bytes\n";
    o << "  image               " << L->width << " x " << L->height << ", " << L->components.size() << " component(s)";
    if (!L->components.empty()) o << ", " << int(L->components[0].bit_depth) << " bit" << (L->components[0].is_signed ? " signed" : "");
    o << "\n";
    o << "  tiles               " << L->tiles_x << " x " << L->tiles_y << " of " << L->tile_width << " x " << L->tile_height << "\n";
    o << "  block coder         " << (L->ht ? "HT (Part 15)" : "Part 1 (EBCOT)") << (L->has_cap ? ", CAP present" : "") << "\n";
    o << "  progression         " << to_string(L->progression) << "\n";
    o << "  quality layers      " << L->layers << "\n";
    o << "  resolutions         " << int(L->levels) + 1 << " (" << int(L->levels) << " decomposition levels";
    if (L->min_levels != L->levels) o << ", " << int(L->min_levels) << " in some component";
    o << ")\n";
    o << "  wavelet             " << (L->transform == 1 ? "5/3 reversible" : "9/7 irreversible") << "\n";
    o << "  SOP / EPH           " << (L->sop ? "yes" : "no") << " / " << (L->eph ? "yes" : "no") << "\n";
    o << "  POC                 " << (L->has_poc ? "yes" : "no") << "\n";
    o << "  TLM                 " << (L->tlm_segments ? std::to_string(L->tlm_entries) + " entries" : "no") << "\n";
    o << "  PLM                 " << (L->plm_segments ? std::to_string(L->plm_packets) + " packets" : "no") << "\n";
    o << "  PPM                 " << (L->has_ppm ? "yes" : "no") << "\n";
    uint64_t plt_tp = 0, plt_packets = 0;
    for (const auto& tp : L->tile_parts) {
      if (tp.plt_segments) ++plt_tp;
      plt_packets += tp.plt_packets;
    }
    o << "  tile-parts          " << L->tile_parts.size() << (L->tile_parts_complete ? "" : " (walk stopped early)") << "\n";
    o << "  PLT                 " << plt_tp << " of " << L->tile_parts.size() << " tile-parts";
    if (plt_packets) o << ", " << plt_packets << " packets";
    o << "\n";
    o << "  PPT                 " << (L->has_ppt() ? "yes" : "no") << "\n";
    for (const auto& w : L->warnings) o << "  warning: " << w << "\n";
  }
  if (v) {
    o << "\nVerdict\n";
    o << "  order               " << v->order_note << "\n";
    o << "  locating packets    " << v->locate << ": " << v->locate_note << "\n";
    for (const auto& n : v->notes) o << "  note: " << n << "\n";
  }
  if (http) {
    o << "\nThis probe read " << http->bytes_received() << " bytes in " << http->requests().size() << " ranged request(s)";
    if (http->fell_back_to_full_download()) o << " (the whole file, since Range was ignored)";
    o << "\n";
  }
  if (!error.empty()) o << "\nerror: " << error << "\n";
}

void print_json(const std::string& input, const ServerReport* srv, const CodestreamLayout* L, const Verdict* v,
                const HttpRangeSource* http, const std::string& error) {
  std::ostringstream o;
  o << "{\n  \"input\": " << json_str(input);
  if (srv) {
    o << ",\n  \"server\": {"
      << "\"effective_url\": " << json_str(srv->effective_url) << ", \"http_version\": " << json_str(srv->http_version)
      << ", \"range_status\": " << srv->range_status << ", \"range_supported\": " << json_bool(srv->range_supported)
      << ", \"accept_ranges\": " << json_str(srv->accept_ranges) << ", \"content_range\": " << json_str(srv->content_range)
      << ", \"total_size\": " << (srv->total_size ? std::to_string(*srv->total_size) : "null")
      << ", \"content_type\": " << json_str(srv->content_type) << ", \"content_encoding\": " << json_str(srv->content_encoding)
      << ", \"multi_status\": " << srv->multi_status << ", \"multi_range_supported\": " << json_bool(srv->multi_range_supported)
      << ", \"past_end_status\": " << srv->past_end_status
      << ", \"etag\": " << json_str(srv->etag) << ", \"last_modified\": " << json_str(srv->last_modified)
      << ", \"cache_control\": " << json_str(srv->cache_control) << ", \"server\": " << json_str(srv->server)
      << ", \"via\": " << json_str(srv->via) << ", \"x_cache\": " << json_str(srv->x_cache)
      << ", \"cf_cache_status\": " << json_str(srv->cf_cache_status) << ", \"age\": " << json_str(srv->age)
      << ", \"cors\": {\"origin\": " << json_str(srv->origin) << ", \"allow_origin\": " << json_str(srv->allow_origin)
      << ", \"expose_headers\": " << json_str(srv->expose_headers) << ", \"get_ok\": " << json_bool(srv->cors_get_ok)
      << ", \"exposes_content_range\": " << json_bool(srv->cors_exposes_content_range)
      << ", \"preflight_status\": " << srv->preflight_status << ", \"preflight_allow_headers\": " << json_str(srv->preflight_allow_headers)
      << ", \"preflight_ok\": " << json_bool(srv->cors_preflight_ok) << ", \"browser_ready\": " << json_bool(srv->browser_ready()) << "}"
      << ", \"notes\": [";
    for (size_t i = 0; i < srv->notes.size(); ++i) o << (i ? ", " : "") << json_str(srv->notes[i]);
    o << "]}";
  }
  if (L) {
    uint64_t plt_tp = 0;
    for (const auto& tp : L->tile_parts) plt_tp += tp.plt_segments ? 1 : 0;
    o << ",\n  \"file\": {"
      << "\"container\": " << json_str(to_string(L->container)) << ", \"brand\": " << json_str(L->brand)
      << ", \"codestream_offset\": " << L->codestream_offset
      << ", \"codestream_length\": " << (L->codestream_length ? std::to_string(*L->codestream_length) : "null")
      << ", \"main_header_length\": " << L->main_header_length
      << ", \"width\": " << L->width << ", \"height\": " << L->height << ", \"components\": " << L->components.size()
      << ", \"bit_depth\": " << (L->components.empty() ? 0 : int(L->components[0].bit_depth))
      << ", \"tiles_x\": " << L->tiles_x << ", \"tiles_y\": " << L->tiles_y
      << ", \"tile_width\": " << L->tile_width << ", \"tile_height\": " << L->tile_height
      << ", \"ht\": " << json_bool(L->ht) << ", \"progression\": " << json_str(to_string(L->progression))
      << ", \"layers\": " << L->layers << ", \"levels\": " << int(L->levels) << ", \"min_levels\": " << int(L->min_levels)
      << ", \"transform\": " << int(L->transform) << ", \"sop\": " << json_bool(L->sop) << ", \"eph\": " << json_bool(L->eph)
      << ", \"poc\": " << json_bool(L->has_poc) << ", \"tlm_entries\": " << L->tlm_entries
      << ", \"plm_packets\": " << L->plm_packets << ", \"ppm\": " << json_bool(L->has_ppm)
      << ", \"tile_parts\": " << L->tile_parts.size() << ", \"tile_parts_with_plt\": " << plt_tp
      << ", \"ppt\": " << json_bool(L->has_ppt()) << ", \"tile_parts_complete\": " << json_bool(L->tile_parts_complete)
      << ", \"warnings\": [";
    for (size_t i = 0; i < L->warnings.size(); ++i) o << (i ? ", " : "") << json_str(L->warnings[i]);
    o << "]}";
  }
  if (v) {
    o << ",\n  \"verdict\": {\"order_supported\": " << json_bool(v->order_supported)
      << ", \"order_note\": " << json_str(v->order_note) << ", \"locate\": " << json_str(v->locate)
      << ", \"locate_note\": " << json_str(v->locate_note) << ", \"within_size_limit\": " << json_bool(v->within_size_limit)
      << ", \"notes\": [";
    for (size_t i = 0; i < v->notes.size(); ++i) o << (i ? ", " : "") << json_str(v->notes[i]);
    o << "]}";
  }
  if (http)
    o << ",\n  \"transfer\": {\"requests\": " << http->requests().size() << ", \"bytes\": " << http->bytes_received()
      << ", \"full_download\": " << json_bool(http->fell_back_to_full_download()) << "}";
  if (!error.empty()) o << ",\n  \"error\": " << json_str(error);
  o << "\n}\n";
  std::cout << o.str();
}

}  // namespace

int main(int argc, char** argv) {
  std::string input, origin = "https://example.org";
  bool json = false, cors = true;
  LayoutOptions layout_options;
  uint64_t block_size = 16 * 1024;
  HttpOptions http_options;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::cerr << a << " needs a value\n" << kUsage;
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      std::cout << kUsage;
      return 0;
    } else if (a == "--json") {
      json = true;
    } else if (a == "--origin") {
      origin = value();
    } else if (a == "--no-cors") {
      cors = false;
    } else if (a == "-H" || a == "--header") {
      http_options.headers.push_back(value());
    } else if (a == "--max-tile-parts") {
      layout_options.max_tile_parts = std::strtoull(value().c_str(), nullptr, 10);
    } else if (a == "--block-size") {
      block_size = std::strtoull(value().c_str(), nullptr, 10);
    } else if (a == "--timeout") {
      http_options.timeout_seconds = std::strtol(value().c_str(), nullptr, 10);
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
  if (!cors) origin.clear();

  std::unique_ptr<ServerReport> srv;
  std::unique_ptr<CodestreamLayout> layout;
  std::unique_ptr<Verdict> verdict;
  std::unique_ptr<RangeSource> source;
  HttpRangeSource* http = nullptr;
  std::string error;
  try {
    if (is_url(input)) {
      srv.reset(new ServerReport(probe_server(input, origin, http_options)));
      HttpOptions o = http_options;
      o.allow_full_download = true;  // still read the headers when Range is ignored
      auto h = std::make_unique<HttpRangeSource>(input, o);
      http = h.get();
      source = std::move(h);
    } else {
      source = std::make_unique<FileRangeSource>(input);
    }
    ByteCache cache(*source, block_size);
    layout.reset(new CodestreamLayout(read_layout(cache, layout_options)));
    verdict.reset(new Verdict(judge(*layout)));
  } catch (const std::exception& e) {
    error = e.what();
  }
  if (json)
    print_json(input, srv.get(), layout.get(), verdict.get(), http, error);
  else
    print_text(input, srv.get(), layout.get(), verdict.get(), http, error);
  return error.empty() ? 0 : 1;
}
