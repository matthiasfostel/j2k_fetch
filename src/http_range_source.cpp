#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include "http_internal.hpp"
#include "j2k_fetch/http.hpp"

namespace j2kf {

namespace {

void global_init() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

struct Transfer {
  HttpResponse* response;
  uint64_t max_body;
};

size_t on_header(char* data, size_t size, size_t n, void* user) {
  auto* t = static_cast<Transfer*>(user);
  const std::string line(data, size * n);
  if (line.rfind("HTTP/", 0) == 0) {
    // A new response (after a redirect or 100 Continue): keep only the last.
    t->response->headers.clear();
    return size * n;
  }
  const size_t colon = line.find(':');
  if (colon != std::string::npos) {
    std::string name = line.substr(0, colon);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    t->response->headers.emplace(trim(name), trim(line.substr(colon + 1)));
  }
  return size * n;
}

size_t on_body(char* data, size_t size, size_t n, void* user) {
  auto* t = static_cast<Transfer*>(user);
  auto& body = t->response->body;
  const uint64_t room = t->max_body > body.size() ? t->max_body - body.size() : 0;
  const size_t take = static_cast<size_t>(std::min<uint64_t>(room, size * n));
  body.insert(body.end(), data, data + take);
  if (take < size * n) {
    t->response->body_truncated = true;
    return 0;  // stop the transfer
  }
  return size * n;
}

// The CA certificates for HTTPS. libcurl looks where its build was told to,
// which is wrong when the library travels to another distribution (a Python
// wheel built on AlmaLinux, run on Ubuntu). Use J2KF_CA_BUNDLE, CURL_CA_BUNDLE
// or SSL_CERT_FILE when set; otherwise libcurl's own default if that file
// exists (libcurl 7.70 and later report it); otherwise the first of the usual
// system bundles. Empty: leave it to libcurl.
const std::string& ca_bundle() {
  static const std::string path = [] {
    for (const char* var : {"J2KF_CA_BUNDLE", "CURL_CA_BUNDLE", "SSL_CERT_FILE"}) {
      const char* v = std::getenv(var);
      if (v && *v) return std::string(v);
    }
    auto exists = [](const char* f) { return f && *f && std::ifstream(f).good(); };
#if LIBCURL_VERSION_NUM >= 0x074600  // 7.70: the built-in paths are reported
    const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
    if (info && info->age >= CURLVERSION_NINTH && (exists(info->cainfo) || (info->capath && *info->capath))) {
      return std::string();
    }
#endif
    for (const char* f : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                          "/etc/ssl/ca-bundle.pem", "/etc/pki/tls/cacert.pem", "/etc/ssl/cert.pem"}) {
      if (exists(f)) return std::string(f);
    }
    return std::string();
  }();
  return path;
}

}  // namespace

std::string HttpResponse::header(const std::string& lower_name) const {
  std::string out;
  auto range = headers.equal_range(lower_name);
  for (auto it = range.first; it != range.second; ++it) {
    if (!out.empty()) out += ", ";
    out += it->second;
  }
  return out;
}

struct HttpClient::Impl {
  CURL* curl = nullptr;
};

HttpClient::HttpClient(HttpOptions options) : impl_(new Impl), options_(std::move(options)) {
  global_init();
  impl_->curl = curl_easy_init();
  if (!impl_->curl) throw fetch_error("curl_easy_init failed");
}

HttpClient::~HttpClient() {
  if (impl_ && impl_->curl) curl_easy_cleanup(impl_->curl);
}

HttpResponse HttpClient::request(const std::string& method, const std::string& url,
                                 const std::vector<std::string>& headers, uint64_t max_body) {
  CURL* c = impl_->curl;
  curl_easy_reset(c);
  HttpResponse response;
  Transfer transfer{&response, max_body};

  curl_slist* list = nullptr;
  for (const auto& h : options_.headers) list = curl_slist_append(list, h.c_str());
  for (const auto& h : headers) list = curl_slist_append(list, h.c_str());

  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, options_.timeout_seconds);
  curl_easy_setopt(c, CURLOPT_USERAGENT, options_.user_agent.c_str());
  if (!ca_bundle().empty()) curl_easy_setopt(c, CURLOPT_CAINFO, ca_bundle().c_str());
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
  curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(c, CURLOPT_HEADERDATA, &transfer);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &transfer);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  if (method == "HEAD")
    curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
  else if (method != "GET")
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method.c_str());

  const auto start = std::chrono::steady_clock::now();
  const CURLcode rc = curl_easy_perform(c);
  response.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  curl_slist_free_all(list);

  if (rc != CURLE_OK && !(rc == CURLE_WRITE_ERROR && response.body_truncated))
    throw fetch_error(std::string(curl_easy_strerror(rc)) + " (" + url + ")");

  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &response.status);
  char* effective = nullptr;
  if (curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &effective) == CURLE_OK && effective)
    response.effective_url = effective;
  long version = 0;
  if (curl_easy_getinfo(c, CURLINFO_HTTP_VERSION, &version) == CURLE_OK) {
    switch (version) {
      case CURL_HTTP_VERSION_1_0: response.http_version = "HTTP/1.0"; break;
      case CURL_HTTP_VERSION_1_1: response.http_version = "HTTP/1.1"; break;
      case CURL_HTTP_VERSION_2_0: response.http_version = "HTTP/2"; break;
#ifdef CURL_HTTP_VERSION_3
      case CURL_HTTP_VERSION_3: response.http_version = "HTTP/3"; break;
#endif
      default: break;
    }
  }
  return response;
}

bool parse_content_range(const std::string& value, ContentRange& out) {
  // "bytes first-last/total", "bytes first-last/*" or "bytes */total"
  const std::string prefix = "bytes ";
  if (value.compare(0, prefix.size(), prefix) != 0) return false;
  const std::string rest = value.substr(prefix.size());
  const size_t slash = rest.find('/');
  if (slash == std::string::npos) return false;
  const std::string span = rest.substr(0, slash), total = rest.substr(slash + 1);
  out = ContentRange{};
  try {
    if (span != "*") {
      const size_t dash = span.find('-');
      if (dash == std::string::npos) return false;
      out.first = std::stoull(span.substr(0, dash));
      out.last = std::stoull(span.substr(dash + 1));
      out.has_span = true;
    }
    if (total != "*") out.total = std::stoull(total);
  } catch (const std::exception&) {
    return false;
  }
  return out.has_span || out.total.has_value();
}

HttpRangeSource::HttpRangeSource(std::string url, HttpOptions options)
    : url_(std::move(url)), client_(std::move(options)) {}

uint64_t HttpRangeSource::bytes_received() const {
  uint64_t n = 0;
  for (const auto& r : requests_) n += r.bytes;
  return n;
}

std::vector<uint8_t> HttpRangeSource::read(uint64_t offset, uint64_t length) {
  auto slice = [&](const std::vector<uint8_t>& all) {
    if (offset >= all.size()) return std::vector<uint8_t>();
    const uint64_t end = std::min<uint64_t>(all.size(), offset + length);
    return std::vector<uint8_t>(all.begin() + static_cast<std::ptrdiff_t>(offset),
                                all.begin() + static_cast<std::ptrdiff_t>(end));
  };
  last_seconds_ = 0;  // served from memory, or nothing to read
  if (full_) return slice(*full_);
  if (length == 0 || (size_ && offset >= *size_)) return {};

  const std::string range = "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1);
  // Ask for the bytes as stored: a compressed body would not match the offsets.
  const uint64_t limit = client_.options().allow_full_download
                             ? std::max(length, client_.options().max_full_download)
                             : length;
  HttpResponse r = client_.request("GET", url_, {"Range: " + range, "Accept-Encoding: identity"}, limit);
  requests_.push_back({range, r.status, r.body.size(), r.seconds});
  last_seconds_ = r.seconds;

  if (r.status == 206) {
    ContentRange cr;
    if (!parse_content_range(r.header("content-range"), cr) || !cr.has_span || cr.first != offset)
      throw fetch_error("the server answered " + range + " with Content-Range \"" + r.header("content-range") + "\"");
    if (cr.total) size_ = cr.total;
    if (r.body.size() > length) r.body.resize(static_cast<size_t>(length));
    return std::move(r.body);
  }
  if (r.status == 416) {
    ContentRange cr;
    if (parse_content_range(r.header("content-range"), cr) && cr.total) size_ = cr.total;
    return {};
  }
  if (r.status == 200) {
    if (!client_.options().allow_full_download)
      throw fetch_error("the server ignored the Range header and sent the whole file (HTTP 200)");
    if (r.body_truncated)
      throw fetch_error("the server ignored the Range header, and the file is larger than " +
                        std::to_string(client_.options().max_full_download) + " bytes");
    size_ = r.body.size();
    full_ = std::move(r.body);
    return slice(*full_);
  }
  throw fetch_error("HTTP " + std::to_string(r.status) + " for " + range + " of " + url_);
}

}  // namespace j2kf
