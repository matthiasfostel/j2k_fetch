// WebAssembly entry points. The bytes come from a JavaScript reader, called
// synchronously: in a Web worker it does a synchronous XMLHttpRequest with a
// Range header (see web/src/j2k-fetch.mjs).
#include <emscripten.h>

#include <cstdint>
#include <cstring>

#include "j2k_fetch/j2k_fetch.h"

// Calls Module.j2kfRead(handle, offset, length), which returns
// { bytes: Uint8Array, total?: number }. Returns the bytes copied, or -1 with
// the message in Module.j2kfLastError.
EM_JS(int, j2kf_js_read, (int handle, double offset, double length, uint8_t* out, double* total), {
  try {
    const r = Module.j2kfRead(handle, offset, length);
    const n = Math.min(r.bytes.length, length);
    HEAPU8.set(r.bytes.subarray(0, n), out);
    if (r.total !== undefined && r.total !== null) HEAPF64[total >> 3] = r.total;
    return n;
  } catch (e) {
    Module.j2kfLastError = String(e && e.message ? e.message : e);
    return -1;
  }
});

namespace {

int64_t trampoline(void* user, uint64_t offset, uint64_t length, uint8_t* out, uint64_t* total, char* err,
                   size_t err_len) {
  const int handle = static_cast<int>(reinterpret_cast<intptr_t>(user));
  double t = -1;
  const int n = j2kf_js_read(handle, static_cast<double>(offset), static_cast<double>(length), out, &t);
  if (t >= 0) *total = static_cast<uint64_t>(t);
  if (n < 0) {
    std::strncpy(err, "read failed", err_len - 1);
    err[err_len - 1] = 0;
    return -1;
  }
  return n;
}

}  // namespace

extern "C" {

// Options as numbers: JavaScript cannot fill a C struct directly.
EMSCRIPTEN_KEEPALIVE j2kf_result* j2kf_wasm_fetch(int handle, int discard, int format, int keep_layers,
                                                  int force_whole_file, int adaptive, double read_ahead,
                                                  double max_read_ahead, double first_read, double whole_file_below,
                                                  int min_discard_for_walk, int max_walk_requests,
                                                  int use_layer_ladder, int max_layers, int approximate, char* err,
                                                  int err_len) {
  j2kf_options o;
  j2kf_options_init(&o);
  o.discard = static_cast<uint32_t>(discard);
  o.format = static_cast<uint32_t>(format);
  o.keep_layers = static_cast<uint32_t>(keep_layers);
  o.threads = 1;
  o.force_whole_file = static_cast<uint32_t>(force_whole_file);
  if (adaptive >= 0) o.adaptive = static_cast<uint32_t>(adaptive);
  if (read_ahead > 0) o.read_ahead = static_cast<uint64_t>(read_ahead);
  if (max_read_ahead > 0) o.max_read_ahead = static_cast<uint64_t>(max_read_ahead);
  if (first_read > 0) o.first_read = static_cast<uint64_t>(first_read);
  if (whole_file_below >= 0) o.whole_file_below = static_cast<uint64_t>(whole_file_below);
  if (min_discard_for_walk >= 0) o.min_discard_for_walk = static_cast<uint32_t>(min_discard_for_walk);
  if (max_walk_requests > 0) o.max_walk_requests = static_cast<uint32_t>(max_walk_requests);
  if (use_layer_ladder >= 0) o.use_layer_ladder = static_cast<uint32_t>(use_layer_ladder);
  if (max_layers > 0) o.max_layers = static_cast<uint32_t>(max_layers);
  o.approximate = approximate > 0 ? 1 : 0;
  return j2kf_fetch_callback(trampoline, reinterpret_cast<void*>(static_cast<intptr_t>(handle)), &o, err,
                             static_cast<size_t>(err_len));
}

// Numbers of a result: width, height, source size, bytes read, requests,
// round trip (ms), bandwidth (bytes/s), read-ahead, layers, levels before
// and after the discard, layers kept, and 1 when the file had the Second
// Life layer sizes.
EMSCRIPTEN_KEEPALIVE void j2kf_wasm_result_numbers(const j2kf_result* r, double* out) {
  out[0] = j2kf_result_width(r);
  out[1] = j2kf_result_height(r);
  out[2] = static_cast<double>(j2kf_result_source_size(r));
  out[3] = static_cast<double>(j2kf_result_bytes_read(r));
  out[4] = j2kf_result_requests(r);
  out[5] = j2kf_result_rtt_ms(r);
  out[6] = j2kf_result_bandwidth(r);
  out[7] = static_cast<double>(j2kf_result_read_ahead(r));
  out[8] = j2kf_result_layers(r);
  out[9] = j2kf_result_levels_before(r);
  out[10] = j2kf_result_levels_after(r);
  out[11] = j2kf_result_layers_kept(r);
  out[12] = j2kf_result_layer_ladder(r);
}

}  // extern "C"
