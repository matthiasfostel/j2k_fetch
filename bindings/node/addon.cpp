// Node-API addon over the C interface. Fetching and transcoding run on the
// libuv thread pool; the JavaScript side (index.js) wraps the result.
#include <node_api.h>

#include <cstring>
#include <string>
#include <vector>

#include "j2k_fetch/j2k_fetch.h"

namespace {

#define CALL(env, call)                                         \
  do {                                                          \
    if ((call) != napi_ok) {                                    \
      napi_throw_error((env), nullptr, "Node-API call failed"); \
      return nullptr;                                           \
    }                                                           \
  } while (0)

enum class Kind { url, file, memory };

struct Job {
  Kind kind = Kind::url;
  std::string target;          // URL or path
  std::vector<uint8_t> bytes;  // memory source
  j2kf_options options{};
  j2kf_result* result = nullptr;
  char err[1024] = {0};
  napi_deferred deferred = nullptr;
  napi_async_work work = nullptr;
};

bool get_number(napi_env env, napi_value obj, const char* name, double* out) {
  bool has = false;
  if (napi_has_named_property(env, obj, name, &has) != napi_ok || !has) return false;
  napi_value v;
  napi_valuetype t;
  if (napi_get_named_property(env, obj, name, &v) != napi_ok || napi_typeof(env, v, &t) != napi_ok) return false;
  if (t == napi_boolean) {
    bool b;
    napi_get_value_bool(env, v, &b);
    *out = b ? 1 : 0;
    return true;
  }
  if (t != napi_number) return false;
  return napi_get_value_double(env, v, out) == napi_ok;
}

std::string get_string(napi_env env, napi_value v) {
  size_t len = 0;
  napi_get_value_string_utf8(env, v, nullptr, 0, &len);
  std::string s(len, '\0');
  napi_get_value_string_utf8(env, v, s.data(), len + 1, &len);
  return s;
}

void read_options(napi_env env, napi_value obj, j2kf_options& o) {
  j2kf_options_init(&o);
  napi_valuetype t;
  if (!obj || napi_typeof(env, obj, &t) != napi_ok || t != napi_object) return;
  double d;
  if (get_number(env, obj, "discard", &d)) o.discard = static_cast<uint32_t>(d);
  if (get_number(env, obj, "format", &d)) o.format = static_cast<uint32_t>(d);
  if (get_number(env, obj, "keepLayers", &d)) o.keep_layers = static_cast<uint32_t>(d);
  if (get_number(env, obj, "threads", &d)) o.threads = static_cast<uint32_t>(d);
  if (get_number(env, obj, "progression", &d)) o.progression = static_cast<int32_t>(d);
  if (get_number(env, obj, "wholeFile", &d)) o.force_whole_file = static_cast<uint32_t>(d);
  if (get_number(env, obj, "unreducedFallback", &d)) o.unreduced_fallback = static_cast<uint32_t>(d);
  if (get_number(env, obj, "adaptive", &d)) o.adaptive = static_cast<uint32_t>(d);
  if (get_number(env, obj, "readAhead", &d)) o.read_ahead = static_cast<uint64_t>(d);
  if (get_number(env, obj, "maxReadAhead", &d)) o.max_read_ahead = static_cast<uint64_t>(d);
  if (get_number(env, obj, "firstRead", &d)) o.first_read = static_cast<uint64_t>(d);
  if (get_number(env, obj, "wholeFileBelow", &d)) o.whole_file_below = static_cast<uint64_t>(d);
  if (get_number(env, obj, "minDiscardForWalk", &d)) o.min_discard_for_walk = static_cast<uint32_t>(d);
  if (get_number(env, obj, "maxWalkRequests", &d)) o.max_walk_requests = static_cast<uint32_t>(d);
  if (get_number(env, obj, "useLayerLadder", &d)) o.use_layer_ladder = static_cast<uint32_t>(d);
  if (get_number(env, obj, "maxLayers", &d)) o.max_layers = static_cast<uint32_t>(d);
  if (get_number(env, obj, "approximate", &d)) o.approximate = static_cast<uint32_t>(d);
}

void execute(napi_env, void* data) {
  Job* job = static_cast<Job*>(data);
  switch (job->kind) {
    case Kind::url: job->result = j2kf_fetch_url(job->target.c_str(), &job->options, job->err, sizeof job->err); break;
    case Kind::file: job->result = j2kf_fetch_file(job->target.c_str(), &job->options, job->err, sizeof job->err); break;
    case Kind::memory:
      job->result = j2kf_fetch_memory(job->bytes.data(), job->bytes.size(), &job->options, job->err, sizeof job->err);
      break;
  }
}

void set_num(napi_env env, napi_value obj, const char* name, double v) {
  napi_value n;
  napi_create_double(env, v, &n);
  napi_set_named_property(env, obj, name, n);
}

void set_str(napi_env env, napi_value obj, const char* name, const char* v) {
  napi_value s;
  napi_create_string_utf8(env, v, NAPI_AUTO_LENGTH, &s);
  napi_set_named_property(env, obj, name, s);
}

void complete(napi_env env, napi_status, void* data) {
  Job* job = static_cast<Job*>(data);
  if (!job->result) {
    napi_value msg, error;
    napi_create_string_utf8(env, job->err[0] ? job->err : "j2k_fetch failed", NAPI_AUTO_LENGTH, &msg);
    napi_create_error(env, nullptr, msg, &error);
    napi_reject_deferred(env, job->deferred, error);
  } else {
    j2kf_result* r = job->result;
    napi_value obj, buf;
    napi_create_object(env, &obj);
    void* dst = nullptr;
    napi_create_buffer_copy(env, j2kf_result_size(r), j2kf_result_data(r), &dst, &buf);
    napi_set_named_property(env, obj, "data", buf);
    set_num(env, obj, "width", j2kf_result_width(r));
    set_num(env, obj, "height", j2kf_result_height(r));
    set_num(env, obj, "sourceSize", static_cast<double>(j2kf_result_source_size(r)));
    set_num(env, obj, "bytesRead", static_cast<double>(j2kf_result_bytes_read(r)));
    set_num(env, obj, "requests", j2kf_result_requests(r));
    set_num(env, obj, "rttMs", j2kf_result_rtt_ms(r));
    set_num(env, obj, "bandwidth", j2kf_result_bandwidth(r));
    set_num(env, obj, "readAhead", static_cast<double>(j2kf_result_read_ahead(r)));
    set_str(env, obj, "strategy", j2kf_result_strategy(r));
    set_str(env, obj, "switchReason", j2kf_result_switch_reason(r));
    set_str(env, obj, "progression", j2kf_result_progression(r));
    set_num(env, obj, "layers", j2kf_result_layers(r));
    set_num(env, obj, "levelsBefore", j2kf_result_levels_before(r));
    set_num(env, obj, "levelsAfter", j2kf_result_levels_after(r));
    set_str(env, obj, "reason", j2kf_result_reason(r));
    napi_value reduced;
    napi_get_boolean(env, j2kf_result_reduced(r) != 0, &reduced);
    napi_set_named_property(env, obj, "reduced", reduced);
    set_num(env, obj, "layersKept", j2kf_result_layers_kept(r));
    napi_value ladder;
    napi_get_boolean(env, j2kf_result_layer_ladder(r) != 0, &ladder);
    napi_set_named_property(env, obj, "layerLadder", ladder);
    j2kf_result_free(r);
    napi_resolve_deferred(env, job->deferred, obj);
  }
  napi_delete_async_work(env, job->work);
  delete job;
}

// fetch(kind: 'url'|'file'|'memory', target: string|Uint8Array, options) -> Promise
napi_value Fetch(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value argv[3];
  CALL(env, napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
  if (argc < 2) {
    napi_throw_type_error(env, nullptr, "fetch(kind, target, options)");
    return nullptr;
  }
  auto* job = new Job;
  const std::string kind = get_string(env, argv[0]);
  if (kind == "memory") {
    job->kind = Kind::memory;
    bool is_typed = false;
    napi_is_typedarray(env, argv[1], &is_typed);
    if (!is_typed) {
      delete job;
      napi_throw_type_error(env, nullptr, "memory source must be a Uint8Array or Buffer");
      return nullptr;
    }
    napi_typedarray_type type;
    size_t length, offset;
    void* p;
    napi_value ab;
    CALL(env, napi_get_typedarray_info(env, argv[1], &type, &length, &p, &ab, &offset));
    job->bytes.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + length);
  } else {
    job->kind = kind == "file" ? Kind::file : Kind::url;
    job->target = get_string(env, argv[1]);
  }
  read_options(env, argc > 2 ? argv[2] : nullptr, job->options);

  napi_value promise, name;
  CALL(env, napi_create_promise(env, &job->deferred, &promise));
  CALL(env, napi_create_string_utf8(env, "j2k_fetch", NAPI_AUTO_LENGTH, &name));
  CALL(env, napi_create_async_work(env, nullptr, name, execute, complete, job, &job->work));
  CALL(env, napi_queue_async_work(env, job->work));
  return promise;
}

napi_value Info(napi_env env, napi_callback_info) {
  napi_value obj;
  CALL(env, napi_create_object(env, &obj));
  set_str(env, obj, "version", j2kf_version());
  napi_value b;
  napi_get_boolean(env, j2kf_has_http() != 0, &b);
  napi_set_named_property(env, obj, "http", b);
  return obj;
}

napi_value Init(napi_env env, napi_value exports) {
  napi_property_descriptor props[] = {
      {"fetch", nullptr, Fetch, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"info", nullptr, Info, nullptr, nullptr, nullptr, napi_default, nullptr},
  };
  napi_define_properties(env, exports, 2, props);
  return exports;
}

}  // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
