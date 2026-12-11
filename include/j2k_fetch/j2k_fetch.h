/* j2k_fetch C interface, for language bindings.
 *
 * Fetch a JPEG 2000 image at a discard level, reading only the bytes it needs
 * where it can, and transcode it to HTJ2K. The bytes come from a URL (when the
 * library is built with libcurl), a buffer, a file, or a read callback that a
 * binding implements with its own HTTP client.
 *
 * Every function that can fail returns NULL or a negative value and writes a
 * message to `err` (if not NULL, at most `err_len` bytes, NUL-terminated).
 */
#ifndef J2K_FETCH_H
#define J2K_FETCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(J2KF_C_SHARED)
#if defined(J2KF_C_BUILDING)
#define J2KF_API __declspec(dllexport)
#else
#define J2KF_API __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define J2KF_API __attribute__((visibility("default")))
#else
#define J2KF_API
#endif

#define J2KF_FORMAT_HTJ2K 0 /* HTJ2K codestream */
#define J2KF_FORMAT_JPH 1   /* HTJ2K in a JPH file */
#define J2KF_FORMAT_PART1 2 /* reduced Part 1 codestream, not transcoded */

#define J2KF_PROGRESSION_INPUT (-1) /* the order of the input */
#define J2KF_PROGRESSION_LRCP 0
#define J2KF_PROGRESSION_RLCP 1     /* resolutions first */

typedef struct j2kf_options {
  uint32_t struct_size; /* sizeof(j2kf_options); set by j2kf_options_init */
  uint32_t discard;
  uint32_t format;      /* J2KF_FORMAT_* */
  uint32_t keep_layers; /* nonzero: keep the quality layers in the HTJ2K output */
  uint32_t threads;     /* transcoder threads; 0 = all hardware threads */
  uint32_t force_whole_file;
  uint64_t read_ahead;
  uint64_t first_read;
  uint64_t whole_file_below;
  uint32_t min_discard_for_walk;
  uint32_t max_walk_requests;
  uint64_t max_read_ahead;
  uint32_t adaptive; /* nonzero: size reads and switch strategy from measured timings */
  int32_t progression; /* J2KF_PROGRESSION_*: order of the HTJ2K output (default: the input's) */
  /* nonzero: when the reduction can't handle the file (tile-part COD/COC/POC/PPT, PPM,
   * POC, an order other than LRCP/RLCP, ...), fetch it whole and return it at full
   * size instead of failing; j2kf_result_reduced is then 0. Default 0. */
  uint32_t unreduced_fallback;
  /* Quality layers. use_layer_ladder (default 1): when the file's layers have the
   * sizes the Second Life viewer gives them, read the layers below the last one in
   * one request; the output is the same. max_layers: keep at most this many layers
   * (0 = all; fewer bytes, lower quality). approximate: for a file with those sizes,
   * drop the top ceil(discard / 2) layers (fewer bytes, slightly lower quality). */
  uint32_t use_layer_ladder;
  uint32_t max_layers;
  uint32_t approximate;
} j2kf_options;

/* Fills `o` with the defaults. */
J2KF_API void j2kf_options_init(j2kf_options* o);

/* A read callback: copy up to `length` bytes at `offset` into `out` and
 * return how many were copied (fewer only at the end of the resource, 0 past
 * it), or -1 on an error (then write a message to `err`). Set `*total_size`
 * to the size of the resource when it is known, or leave it alone. */
typedef int64_t (*j2kf_read_fn)(void* user, uint64_t offset, uint64_t length, uint8_t* out,
                                uint64_t* total_size, char* err, size_t err_len);

typedef struct j2kf_result j2kf_result;

J2KF_API j2kf_result* j2kf_fetch_url(const char* url, const j2kf_options* o, char* err, size_t err_len);
J2KF_API j2kf_result* j2kf_fetch_file(const char* path, const j2kf_options* o, char* err, size_t err_len);
J2KF_API j2kf_result* j2kf_fetch_memory(const uint8_t* data, size_t size, const j2kf_options* o, char* err,
                                        size_t err_len);
J2KF_API j2kf_result* j2kf_fetch_callback(j2kf_read_fn read, void* user, const j2kf_options* o, char* err,
                                          size_t err_len);

/* The output file. The pointer stays valid until j2kf_result_free. */
J2KF_API const uint8_t* j2kf_result_data(const j2kf_result* r);
J2KF_API size_t j2kf_result_size(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_width(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_height(const j2kf_result* r);
J2KF_API uint64_t j2kf_result_source_size(const j2kf_result* r);
J2KF_API uint64_t j2kf_result_bytes_read(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_requests(const j2kf_result* r);
/* "whole_file", "walk", "ladder", "walk+rest", "ladder+rest", or "whole_file_unreduced"
 * (unreduced_fallback) */
J2KF_API const char* j2kf_result_strategy(const j2kf_result* r);
/* The link the walk measured (0 when not measured), the last read-ahead, and
 * why the walk fetched the rest of a tile, if it did ("" otherwise). */
J2KF_API double j2kf_result_rtt_ms(const j2kf_result* r);
J2KF_API double j2kf_result_bandwidth(const j2kf_result* r);
J2KF_API uint64_t j2kf_result_read_ahead(const j2kf_result* r);
J2KF_API const char* j2kf_result_switch_reason(const j2kf_result* r);
/* The source file: its progression order ("LRCP" or "RLCP"), quality
 * layers, and decomposition levels before and after the discard; and why
 * the strategy was chosen. */
J2KF_API const char* j2kf_result_progression(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_layers(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_levels_before(const j2kf_result* r);
J2KF_API uint32_t j2kf_result_levels_after(const j2kf_result* r);
J2KF_API const char* j2kf_result_reason(const j2kf_result* r);
/* 1 when the discard level was applied; 0 when unreduced_fallback returned the
 * whole codestream at full size (width, height and levels_after are then the full
 * image's, and the reason is why the reduction failed). */
J2KF_API int j2kf_result_reduced(const j2kf_result* r);
/* The quality layers in the output (fewer than j2kf_result_layers when max_layers
 * or approximate dropped some), and 1 when the file had the Second Life layer sizes. */
J2KF_API uint32_t j2kf_result_layers_kept(const j2kf_result* r);
J2KF_API int j2kf_result_layer_ladder(const j2kf_result* r);
J2KF_API void j2kf_result_free(j2kf_result* r);

/* Nonzero when j2kf_fetch_url is available (built with libcurl). */
J2KF_API int j2kf_has_http(void);
J2KF_API const char* j2kf_version(void);

#ifdef __cplusplus
}
#endif

#endif /* J2K_FETCH_H */
