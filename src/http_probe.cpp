#include <algorithm>
#include <cctype>

#include "http_internal.hpp"
#include "j2k_fetch/http.hpp"

namespace j2kf {

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// True when a comma-separated header list names `item` (case-insensitive) or is "*".
bool list_has(const std::string& list, const std::string& item) {
  const std::string l = lower(list);
  size_t start = 0;
  while (start <= l.size()) {
    size_t end = l.find(',', start);
    if (end == std::string::npos) end = l.size();
    std::string token = l.substr(start, end - start);
    token.erase(0, token.find_first_not_of(" \t"));
    token.erase(token.find_last_not_of(" \t") + 1);
    if (token == item || token == "*") return true;
    start = end + 1;
  }
  return false;
}

bool origin_allowed(const std::string& allow, const std::string& origin) {
  return allow == "*" || (!origin.empty() && allow == origin);
}

}  // namespace

ServerReport probe_server(const std::string& url, const std::string& origin, const HttpOptions& options) {
  HttpClient client(options);
  ServerReport rep;
  rep.url = url;
  rep.origin = origin;
  std::vector<std::string> base = {"Accept-Encoding: identity"};
  if (!origin.empty()) base.push_back("Origin: " + origin);

  // 1. A single range
  {
    auto h = base;
    h.push_back("Range: bytes=0-15");
    HttpResponse r = client.request("GET", url, h, 4096);
    rep.effective_url = r.effective_url;
    rep.http_version = r.http_version;
    rep.range_status = r.status;
    rep.accept_ranges = r.header("accept-ranges");
    rep.content_range = r.header("content-range");
    rep.content_type = r.header("content-type");
    rep.content_encoding = r.header("content-encoding");
    rep.etag = r.header("etag");
    rep.last_modified = r.header("last-modified");
    rep.cache_control = r.header("cache-control");
    rep.age = r.header("age");
    rep.via = r.header("via");
    rep.x_cache = r.header("x-cache");
    rep.cf_cache_status = r.header("cf-cache-status");
    rep.server = r.header("server");
    rep.allow_origin = r.header("access-control-allow-origin");
    rep.expose_headers = r.header("access-control-expose-headers");

    ContentRange cr;
    if (r.status == 206 && parse_content_range(rep.content_range, cr) && cr.has_span && cr.first == 0) {
      rep.range_supported = true;
      rep.total_size = cr.total;
      if (!cr.total) rep.notes.push_back("Content-Range does not give the total size");
    } else if (r.status == 200) {
      rep.notes.push_back("the server ignored the Range header and started sending the whole file");
      const std::string len = r.header("content-length");
      if (!len.empty()) {
        try { rep.total_size = std::stoull(len); } catch (const std::exception&) {}
      }
    } else if (r.status >= 400) {
      rep.notes.push_back("HTTP " + std::to_string(r.status) + " for a ranged GET");
    }
    if (!rep.content_encoding.empty()) {
      const std::string enc = lower(rep.content_encoding);
      bool compressed = false;
      for (const char* c : {"gzip", "x-gzip", "deflate", "br", "zstd", "compress", "x-compress"})
        if (list_has(enc, c) && enc != "*") compressed = true;
      if (compressed)
        rep.notes.push_back("the body is sent with Content-Encoding \"" + rep.content_encoding +
                            "\" although identity was asked for: byte offsets would not match the file");
      else if (enc != "identity")
        rep.notes.push_back("Content-Encoding \"" + rep.content_encoding +
                            "\" is not a compression; it is ignored (a server misconfiguration)");
    }
    if (!origin.empty()) {
      rep.cors_get_ok = origin_allowed(rep.allow_origin, origin);
      rep.cors_exposes_content_range = list_has(rep.expose_headers, "content-range");
      const std::string vary = lower(r.header("vary"));
      if (rep.allow_origin == origin && vary.find("origin") == std::string::npos)
        rep.notes.push_back("Access-Control-Allow-Origin echoes the origin but Vary does not name Origin: "
                            "a CDN may serve one origin's answer to another");
    }
  }

  // 2. Several ranges in one request
  if (rep.range_supported) {
    auto h = base;
    h.push_back("Range: bytes=0-0,8-8");
    HttpResponse r = client.request("GET", url, h, 4096);
    rep.multi_status = r.status;
    rep.multi_content_type = r.header("content-type");
    rep.multi_range_supported =
        r.status == 206 && lower(rep.multi_content_type).rfind("multipart/byteranges", 0) == 0;
  }

  // 3. A range past the end
  if (rep.range_supported && rep.total_size) {
    auto h = base;
    h.push_back("Range: bytes=" + std::to_string(*rep.total_size + 100) + "-" + std::to_string(*rep.total_size + 200));
    HttpResponse r = client.request("GET", url, h, 4096);
    rep.past_end_status = r.status;
  }

  // 4. CORS preflight, as a browser sends it before a request with a Range
  //    header that is not CORS-safelisted (several ranges, for example)
  if (!origin.empty()) {
    HttpResponse r = client.request("OPTIONS", url,
                                    {"Origin: " + origin, "Access-Control-Request-Method: GET",
                                     "Access-Control-Request-Headers: range"},
                                    4096);
    rep.preflight_status = r.status;
    rep.preflight_allow_origin = r.header("access-control-allow-origin");
    rep.preflight_allow_headers = r.header("access-control-allow-headers");
    rep.preflight_allow_methods = r.header("access-control-allow-methods");
    rep.preflight_max_age = r.header("access-control-max-age");
    rep.cors_preflight_ok = r.status >= 200 && r.status < 300 &&
                            origin_allowed(rep.preflight_allow_origin, origin) &&
                            list_has(rep.preflight_allow_headers, "range");
  }
  return rep;
}

}  // namespace j2kf
