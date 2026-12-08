// HTTP transport built on libcurl: a RangeSource for URLs, and checks of what
// a server or CDN supports.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "j2k_fetch/range_source.hpp"

namespace j2kf {

struct HttpOptions {
  std::vector<std::string> headers;      // extra request headers, "Name: value"
  long timeout_seconds = 30;
  std::string user_agent = "j2k_fetch/0.1";
  // When the server answers a Range request with the whole resource (200),
  // keep it and serve later reads from memory instead of failing.
  bool allow_full_download = false;
  uint64_t max_full_download = 64ull << 20;
};

struct HttpResponse {
  long status = 0;
  std::string http_version;
  std::string effective_url;
  std::multimap<std::string, std::string> headers;  // names in lower case, last response only
  std::vector<uint8_t> body;
  bool body_truncated = false;  // stopped at the caller's limit
  double seconds = 0;

  // The value of a header, or "" when absent. Repeated headers are joined with ", ".
  std::string header(const std::string& lower_name) const;
  bool has_header(const std::string& lower_name) const { return headers.count(lower_name) != 0; }
};

class HttpClient {
 public:
  explicit HttpClient(HttpOptions options = {});
  ~HttpClient();
  HttpClient(const HttpClient&) = delete;
  HttpClient& operator=(const HttpClient&) = delete;

  // Sends a request. Reads at most `max_body` bytes of the body; the transfer
  // stops there. Throws fetch_error on a network failure (not on HTTP errors).
  HttpResponse request(const std::string& method, const std::string& url,
                       const std::vector<std::string>& headers, uint64_t max_body);

  const HttpOptions& options() const { return options_; }

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  HttpOptions options_;
};

struct RequestRecord {
  std::string range;   // "bytes=a-b"
  long status = 0;
  uint64_t bytes = 0;  // body bytes received
  double seconds = 0;
};

class HttpRangeSource : public RangeSource {
 public:
  explicit HttpRangeSource(std::string url, HttpOptions options = {});

  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override;
  std::optional<uint64_t> size() const override { return size_; }
  std::string describe() const override { return url_; }

  const std::vector<RequestRecord>& requests() const { return requests_; }
  uint64_t bytes_received() const;
  bool fell_back_to_full_download() const { return full_.has_value(); }
  double last_read_seconds() const override { return last_seconds_; }

 private:
  std::string url_;
  HttpClient client_;
  std::optional<uint64_t> size_;
  std::optional<std::vector<uint8_t>> full_;
  std::vector<RequestRecord> requests_;
  double last_seconds_ = -1;
};

// What a server answers to the requests that partial fetching depends on.
struct ServerReport {
  std::string url;
  std::string effective_url;
  std::string http_version;

  // GET with Range: bytes=0-15
  long range_status = 0;
  bool range_supported = false;        // 206 with a matching Content-Range
  std::string accept_ranges;
  std::string content_range;
  std::optional<uint64_t> total_size;
  std::string content_type;
  std::string content_encoding;        // a compressed body breaks byte offsets
  std::string etag, last_modified, cache_control, age, via, x_cache, cf_cache_status, server;

  // GET with Range: bytes=0-0,8-8
  long multi_status = 0;
  bool multi_range_supported = false;  // 206 multipart/byteranges
  std::string multi_content_type;

  // Range past the end
  long past_end_status = 0;            // 416 expected

  // Browser (CORS), for a page served from `origin`
  std::string origin;
  std::string allow_origin;            // on the ranged GET
  std::string expose_headers;
  bool cors_get_ok = false;            // allow-origin matches
  bool cors_exposes_content_range = false;
  long preflight_status = 0;
  std::string preflight_allow_origin, preflight_allow_headers, preflight_allow_methods, preflight_max_age;
  // Current browsers send a single "bytes=a-b" range without a preflight
  // (it is a CORS-safelisted header); a multi-range request needs one.
  bool cors_preflight_ok = false;      // allows the Range header from origin
  bool browser_ready() const { return range_supported && cors_get_ok && cors_exposes_content_range; }

  std::vector<std::string> notes;
};

ServerReport probe_server(const std::string& url, const std::string& origin, const HttpOptions& options = {});

}  // namespace j2kf
