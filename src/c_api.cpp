#define J2KF_C_BUILDING
#include "j2k_fetch/j2k_fetch.h"

#include <cstddef>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>

#include "j2k_fetch/file_range_source.hpp"
#include "j2k_fetch/j2k_fetch.hpp"
#include "j2k_fetch/memory_range_source.hpp"
#if defined(J2KF_WITH_CURL)
#include "j2k_fetch/http.hpp"
#endif

struct j2kf_result {
  j2kf::FetchResult r;
};

namespace {

void set_err(char* err, size_t len, const char* msg) {
  if (!err || len == 0) return;
  std::strncpy(err, msg, len - 1);
  err[len - 1] = '\0';
}

j2kf::FetchOptions to_cpp(const j2kf_options* o) {
  j2kf_options d;
  j2kf_options_init(&d);
  if (!o) o = &d;
  j2kf::FetchOptions f;
  f.reduce.discard = o->discard;
  f.reduce.force_whole_file = o->force_whole_file != 0;
  f.reduce.read_ahead = o->read_ahead;
  f.reduce.first_read = o->first_read;
  f.reduce.whole_file_below = o->whole_file_below;
  f.reduce.min_discard_for_walk = o->min_discard_for_walk;
  f.reduce.max_walk_requests = o->max_walk_requests;
  if (o->struct_size >= offsetof(j2kf_options, adaptive) + sizeof o->adaptive) {
    f.reduce.max_read_ahead = o->max_read_ahead;
    f.reduce.adaptive = o->adaptive != 0;
  }
  f.format = o->format == J2KF_FORMAT_JPH     ? j2kf::OutputFormat::jph
             : o->format == J2KF_FORMAT_PART1 ? j2kf::OutputFormat::part1_codestream
                                              : j2kf::OutputFormat::htj2k_codestream;
  f.keep_layers = o->keep_layers != 0;
  f.threads = o->threads;
  if (o->struct_size >= offsetof(j2kf_options, progression) + sizeof o->progression) {
    if (o->progression < J2KF_PROGRESSION_INPUT || o->progression > J2KF_PROGRESSION_RLCP)
      throw std::invalid_argument("progression must be J2KF_PROGRESSION_INPUT, _LRCP or _RLCP");
    f.progression = static_cast<j2kf::OutputProgression>(o->progression);
  }
  if (o->struct_size >= offsetof(j2kf_options, unreduced_fallback) + sizeof o->unreduced_fallback)
    f.reduce.unreduced_fallback = o->unreduced_fallback != 0;
  if (o->struct_size >= offsetof(j2kf_options, approximate) + sizeof o->approximate) {
    f.reduce.use_layer_ladder = o->use_layer_ladder != 0;
    f.reduce.max_layers = o->max_layers;
    f.reduce.approximate = o->approximate != 0;
  }
  return f;
}

j2kf_result* run(j2kf::RangeSource& src, const j2kf_options* o, char* err, size_t err_len) {
  try {
    auto* res = new j2kf_result;
    try {
      res->r = j2kf::fetch(src, to_cpp(o));
    } catch (...) {
      delete res;
      throw;
    }
    return res;
  } catch (const std::exception& e) {
    set_err(err, err_len, e.what());
  } catch (...) {
    set_err(err, err_len, "unknown error");
  }
  return nullptr;
}

class CallbackSource : public j2kf::RangeSource {
 public:
  CallbackSource(j2kf_read_fn fn, void* user) : fn_(fn), user_(user) {}
  std::vector<uint8_t> read(uint64_t offset, uint64_t length) override {
    if (size_ && offset >= *size_) return {};
    std::vector<uint8_t> out(static_cast<size_t>(length));
    char msg[512] = {0};
    uint64_t total = UINT64_MAX;
    const int64_t n = fn_(user_, offset, length, out.data(), &total, msg, sizeof msg);
    if (total != UINT64_MAX) size_ = total;
    if (n < 0) throw j2kf::fetch_error(msg[0] ? msg : "the read callback failed");
    out.resize(static_cast<size_t>(std::min<uint64_t>(static_cast<uint64_t>(n), length)));
    return out;
  }
  std::optional<uint64_t> size() const override { return size_; }
  std::string describe() const override { return "callback"; }

 private:
  j2kf_read_fn fn_;
  void* user_;
  std::optional<uint64_t> size_;
};

}  // namespace

extern "C" {

void j2kf_options_init(j2kf_options* o) {
  if (!o) return;
  std::memset(o, 0, sizeof *o);
  o->struct_size = sizeof *o;
  const j2kf::ReduceOptions d;
  o->format = J2KF_FORMAT_HTJ2K;
  o->threads = 1;
  o->read_ahead = d.read_ahead;
  o->first_read = d.first_read;
  o->whole_file_below = d.whole_file_below;
  o->min_discard_for_walk = d.min_discard_for_walk;
  o->max_walk_requests = d.max_walk_requests;
  o->max_read_ahead = d.max_read_ahead;
  o->adaptive = d.adaptive ? 1 : 0;
  o->progression = J2KF_PROGRESSION_INPUT;
  o->unreduced_fallback = 0;
  o->use_layer_ladder = d.use_layer_ladder ? 1 : 0;
  o->max_layers = d.max_layers;
  o->approximate = d.approximate ? 1 : 0;
}

j2kf_result* j2kf_fetch_url(const char* url, const j2kf_options* o, char* err, size_t err_len) {
#if defined(J2KF_WITH_CURL)
  try {
    j2kf::HttpOptions ho;
    ho.allow_full_download = true;
    j2kf::HttpRangeSource src(url ? url : "", ho);
    return run(src, o, err, err_len);
  } catch (const std::exception& e) {
    set_err(err, err_len, e.what());
    return nullptr;
  }
#else
  (void)url;
  (void)o;
  set_err(err, err_len, "built without HTTP support: use j2kf_fetch_callback");
  return nullptr;
#endif
}

j2kf_result* j2kf_fetch_file(const char* path, const j2kf_options* o, char* err, size_t err_len) {
  try {
    j2kf::FileRangeSource src(path ? path : "");
    return run(src, o, err, err_len);
  } catch (const std::exception& e) {
    set_err(err, err_len, e.what());
    return nullptr;
  }
}

j2kf_result* j2kf_fetch_memory(const uint8_t* data, size_t size, const j2kf_options* o, char* err,
                               size_t err_len) {
  try {
    j2kf::MemoryRangeSource src(std::vector<uint8_t>(data, data + size));
    return run(src, o, err, err_len);
  } catch (const std::exception& e) {
    set_err(err, err_len, e.what());
    return nullptr;
  }
}

j2kf_result* j2kf_fetch_callback(j2kf_read_fn read, void* user, const j2kf_options* o, char* err,
                                 size_t err_len) {
  if (!read) {
    set_err(err, err_len, "no read callback");
    return nullptr;
  }
  CallbackSource src(read, user);
  return run(src, o, err, err_len);
}

const uint8_t* j2kf_result_data(const j2kf_result* r) { return r ? r->r.data.data() : nullptr; }
size_t j2kf_result_size(const j2kf_result* r) { return r ? r->r.data.size() : 0; }
uint32_t j2kf_result_width(const j2kf_result* r) { return r ? r->r.info.width : 0; }
uint32_t j2kf_result_height(const j2kf_result* r) { return r ? r->r.info.height : 0; }
uint64_t j2kf_result_source_size(const j2kf_result* r) { return r ? r->r.info.source_size : 0; }
uint64_t j2kf_result_bytes_read(const j2kf_result* r) { return r ? r->r.info.bytes_read : 0; }
uint32_t j2kf_result_requests(const j2kf_result* r) { return r ? r->r.info.reads : 0; }
const char* j2kf_result_strategy(const j2kf_result* r) { return r ? r->r.info.strategy.c_str() : ""; }
double j2kf_result_rtt_ms(const j2kf_result* r) { return r ? r->r.info.rtt_ms : 0; }
double j2kf_result_bandwidth(const j2kf_result* r) { return r ? r->r.info.bandwidth : 0; }
uint64_t j2kf_result_read_ahead(const j2kf_result* r) { return r ? r->r.info.read_ahead : 0; }
const char* j2kf_result_switch_reason(const j2kf_result* r) { return r ? r->r.info.switch_reason.c_str() : ""; }
const char* j2kf_result_progression(const j2kf_result* r) { return r ? r->r.info.progression.c_str() : ""; }
uint32_t j2kf_result_layers(const j2kf_result* r) { return r ? r->r.info.layers : 0; }
uint32_t j2kf_result_levels_before(const j2kf_result* r) { return r ? r->r.info.levels_before : 0; }
uint32_t j2kf_result_levels_after(const j2kf_result* r) { return r ? r->r.info.levels_after : 0; }
int j2kf_result_reduced(const j2kf_result* r) { return r && r->r.info.reduced ? 1 : 0; }
uint32_t j2kf_result_layers_kept(const j2kf_result* r) { return r ? r->r.info.layers_kept : 0; }
int j2kf_result_layer_ladder(const j2kf_result* r) { return r && r->r.info.layer_ladder ? 1 : 0; }
const char* j2kf_result_reason(const j2kf_result* r) { return r ? r->r.info.reason.c_str() : ""; }
void j2kf_result_free(j2kf_result* r) { delete r; }

int j2kf_has_http(void) {
#if defined(J2KF_WITH_CURL)
  return 1;
#else
  return 0;
#endif
}

const char* j2kf_version(void) { return j2kf::version(); }

}  // extern "C"
