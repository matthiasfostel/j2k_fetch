/* Checks the C interface: file, memory and callback sources, options,
 * errors. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "j2k_fetch/j2k_fetch.h"

static int failures = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) {                                                          \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
      ++failures;                                                        \
    }                                                                    \
  } while (0)

typedef struct {
  unsigned char* data;
  size_t size;
  int calls;
} mem;

static int64_t read_mem(void* user, uint64_t offset, uint64_t length, uint8_t* out, uint64_t* total, char* err,
                        size_t err_len) {
  mem* m = (mem*)user;
  (void)err;
  (void)err_len;
  m->calls++;
  *total = m->size;
  if (offset >= m->size) return 0;
  if (length > m->size - offset) length = m->size - offset;
  memcpy(out, m->data + offset, (size_t)length);
  return (int64_t)length;
}

static int64_t read_fail(void* user, uint64_t offset, uint64_t length, uint8_t* out, uint64_t* total, char* err,
                         size_t err_len) {
  (void)user, (void)offset, (void)length, (void)out, (void)total;
  snprintf(err, err_len, "network down");
  return -1;
}

/* An HTJ2K codestream: SOC, SIZ, then a CAP marker segment */
static int is_htj2k(const uint8_t* p, size_t n) {
  if (n < 6 || p[0] != 0xFF || p[1] != 0x4F || p[2] != 0xFF || p[3] != 0x51) return 0;
  size_t lsiz = ((size_t)p[4] << 8) | p[5];
  return n > 4 + lsiz + 2 && p[4 + lsiz] == 0xFF && p[5 + lsiz] == 0x50;
}

/* The progression order (Sprog) of the first COD marker segment, or -1 */
static int cod_progression(const uint8_t* p, size_t n) {
  for (size_t i = 0; i + 5 < n; ++i)
    if (p[i] == 0xFF && p[i + 1] == 0x52) return p[i + 5];
  return -1;
}

int main(int argc, char** argv) {
  char err[256];
  char path[1024];
  if (argc < 2) return 2;
  snprintf(path, sizeof path, "%s/lrcp_7layers_512.j2k", argv[1]);

  j2kf_options o;
  j2kf_options_init(&o);
  CHECK(o.struct_size == sizeof o);
  CHECK(o.read_ahead == 4096 && o.max_walk_requests == 64 && o.adaptive == 1);

  /* File, discard 2, HTJ2K */
  o.discard = 2;
  j2kf_result* r = j2kf_fetch_file(path, &o, err, sizeof err);
  CHECK(r != NULL);
  if (r) {
    CHECK(j2kf_result_width(r) == 128 && j2kf_result_height(r) == 128);
    CHECK(is_htj2k(j2kf_result_data(r), j2kf_result_size(r)));
    CHECK(strcmp(j2kf_result_strategy(r), "walk") == 0);
    CHECK(j2kf_result_bytes_read(r) < j2kf_result_source_size(r));
    j2kf_result_free(r);
  }

  /* The same bytes through a callback */
  FILE* f = fopen(path, "rb");
  mem m = {0};
  if (f) {
    fseek(f, 0, SEEK_END);
    m.size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    m.data = (unsigned char*)malloc(m.size);
    CHECK(fread(m.data, 1, m.size, f) == m.size);
    fclose(f);
  }
  CHECK(m.data != NULL);
  r = j2kf_fetch_callback(read_mem, &m, &o, err, sizeof err);
  CHECK(r != NULL);
  if (r) {
    CHECK(j2kf_result_width(r) == 128);
    CHECK((int)j2kf_result_requests(r) == m.calls);
    j2kf_result_free(r);
  }

  /* Memory, Part 1 output, whole file */
  o.format = J2KF_FORMAT_PART1;
  o.force_whole_file = 1;
  r = j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err);
  CHECK(r != NULL);
  if (r) {
    CHECK(!is_htj2k(j2kf_result_data(r), j2kf_result_size(r)));
    CHECK(strcmp(j2kf_result_strategy(r), "whole_file") == 0);
    j2kf_result_free(r);
  }

  /* Progression order of the output: the input's, or RLCP / LRCP on request */
  o.format = J2KF_FORMAT_HTJ2K;
  o.force_whole_file = 0;
  CHECK(o.progression == J2KF_PROGRESSION_INPUT);
  CHECK(o.unreduced_fallback == 0);
  r = j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err);
  CHECK(r != NULL && cod_progression(j2kf_result_data(r), j2kf_result_size(r)) == J2KF_PROGRESSION_LRCP);
  j2kf_result_free(r);
  o.progression = J2KF_PROGRESSION_RLCP;
  r = j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err);
  CHECK(r != NULL && is_htj2k(j2kf_result_data(r), j2kf_result_size(r)));
  CHECK(r != NULL && cod_progression(j2kf_result_data(r), j2kf_result_size(r)) == J2KF_PROGRESSION_RLCP);
  j2kf_result_free(r);
  o.progression = 7;
  CHECK(j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err) == NULL);
  CHECK(strstr(err, "progression") != NULL);
  o.progression = J2KF_PROGRESSION_INPUT;

  /* unreduced_fallback: a COD in the tile-part header is refused, or kept whole */
  {
    char tp[1024];
    snprintf(tp, sizeof tp, "%s/tilepart_cod.j2k", argv[1]);
    j2kf_options f;
    j2kf_options_init(&f);
    f.discard = 1;
    CHECK(j2kf_fetch_file(tp, &f, err, sizeof err) == NULL);
    CHECK(strstr(err, "tile-part") != NULL);
    f.unreduced_fallback = 1;
    f.progression = J2KF_PROGRESSION_RLCP;
    j2kf_result* u = j2kf_fetch_file(tp, &f, err, sizeof err);
    CHECK(u != NULL);
    if (u) {
      CHECK(j2kf_result_reduced(u) == 0);
      CHECK(strcmp(j2kf_result_strategy(u), "whole_file_unreduced") == 0);
      CHECK(j2kf_result_width(u) == 256 && j2kf_result_levels_after(u) == j2kf_result_levels_before(u));
      CHECK(is_htj2k(j2kf_result_data(u), j2kf_result_size(u)));
      CHECK(cod_progression(j2kf_result_data(u), j2kf_result_size(u)) == J2KF_PROGRESSION_RLCP);
      j2kf_result_free(u);
    }
    /* a file the reduction handles is reduced as usual */
    j2kf_result* n = j2kf_fetch_file(path, &f, err, sizeof err);
    CHECK(n != NULL && j2kf_result_reduced(n) == 1 && j2kf_result_width(n) == 256);
    if (n) j2kf_result_free(n);
  }

  /* Quality layers: the defaults, max_layers, and a file with the Second Life layer sizes */
  CHECK(o.use_layer_ladder == 1 && o.max_layers == 0 && o.approximate == 0);
  {
    char sl[1024];
    snprintf(sl, sizeof sl, "%s/sl_ladder_512.j2k", argv[1]);
    j2kf_options f;
    j2kf_options_init(&f);
    f.discard = 2;
    f.format = J2KF_FORMAT_PART1;
    f.whole_file_below = 0;
    j2kf_result* a = j2kf_fetch_file(sl, &f, err, sizeof err);
    CHECK(a != NULL && j2kf_result_layer_ladder(a) == 1 && j2kf_result_layers_kept(a) == 5);
    CHECK(a != NULL && strcmp(j2kf_result_strategy(a), "ladder") == 0);
    if (a) j2kf_result_free(a);
    f.approximate = 1;
    a = j2kf_fetch_file(sl, &f, err, sizeof err);
    CHECK(a != NULL && j2kf_result_layers_kept(a) == 4);
    if (a) j2kf_result_free(a);
    f.approximate = 0;
    f.max_layers = 2;
    a = j2kf_fetch_file(sl, &f, err, sizeof err);
    CHECK(a != NULL && j2kf_result_layers_kept(a) == 2);
    if (a) j2kf_result_free(a);
    f.max_layers = 0;
    f.use_layer_ladder = 0;
    a = j2kf_fetch_file(sl, &f, err, sizeof err);
    CHECK(a != NULL && j2kf_result_layer_ladder(a) == 0 && strcmp(j2kf_result_strategy(a), "walk") == 0);
    if (a) j2kf_result_free(a);
  }

  /* JPH */
  o.format = J2KF_FORMAT_JPH;
  o.force_whole_file = 0;
  r = j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err);
  CHECK(r != NULL && j2kf_result_size(r) > 12 && memcmp(j2kf_result_data(r) + 4, "jP  ", 4) == 0);
  j2kf_result_free(r);

  /* Errors */
  err[0] = 0;
  CHECK(j2kf_fetch_callback(read_fail, NULL, &o, err, sizeof err) == NULL);
  CHECK(strstr(err, "network down") != NULL);
  o.discard = 9;
  CHECK(j2kf_fetch_memory(m.data, m.size, &o, err, sizeof err) == NULL);
  CHECK(strstr(err, "discard level") != NULL);
  CHECK(j2kf_fetch_file("/no/such/file.j2k", NULL, err, sizeof err) == NULL);
  CHECK(j2kf_version() != NULL);

  free(m.data);
  if (failures)
    fprintf(stderr, "%d check(s) failed\n", failures);
  else
    printf("c_api_test: all checks passed\n");
  return failures ? 1 : 0;
}
