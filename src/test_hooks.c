/* Deterministic fault-injection and measurement entries. This TU is added
   only to the MIZU_TEST_HOOKS build; production call sites remain guarded. */

#include "mizu.h"
#include <math.h>
#include <stdlib.h>
#ifndef _WIN32
# include <pthread.h>
# include <sys/mman.h>
# include <unistd.h>
#endif

static int notify_longjmp_armed;
static int notify_endpoint_failure_armed;
static int read_mutation;
static int read_mutation_seen;
static uint64_t alloc_count;
static int interop_fault_mode;
static unsigned interop_fault_hits[MIZU_TEST_INTEROP_SITE_N];

int mizu_test_interop_trigger(int site) {
  if (interop_fault_mode != site) return 0;
  interop_fault_mode = 0;
  interop_fault_hits[site]++;
  return 1;
}

void mizu_test_interop_short_rewrite(size_t *n, int site) {
  if (!mizu_test_interop_trigger(site) || *n == 0 || *n == SIZE_MAX) return;
  (*n)--;
}

SEXP mizu_test_interop_fault(SEXP mode) {
  const int value = Rf_asInteger(mode);
  if (value < 0 || value >= MIZU_TEST_INTEROP_SITE_N)
    Rf_error("mizu test: invalid interop fault mode");
  const int old = interop_fault_mode;
  interop_fault_mode = value;
  return Rf_ScalarInteger(old);
}

SEXP mizu_test_interop_hits(SEXP site) {
  const int value = Rf_asInteger(site);
  if (value < 0 || value >= MIZU_TEST_INTEROP_SITE_N)
    Rf_error("mizu test: invalid interop fault site");
  return Rf_ScalarInteger((int) interop_fault_hits[value]);
}

static int stage_bytes_fault_mode;

int mizu_test_stage_bytes_overflow(void) {
  if (stage_bytes_fault_mode != 2) return 0;
  stage_bytes_fault_mode = 0;
  return 1;
}

SEXP mizu_test_stage_bytes_fail(SEXP mode) {
  const int value = Rf_asInteger(mode);
  if (value < 0 || value > 2)
    Rf_error("mizu test: invalid byte-stream fault mode");
  const int old = stage_bytes_fault_mode;
  stage_bytes_fault_mode = value;
  mizu_stage_bytes_test_fail = value == 1;
  return Rf_ScalarInteger(old);
}

static int cancel_result_armed;

void mizu_test_cancel_result_now(mizu_result_sink *sink) {
  if (!cancel_result_armed) return;
  cancel_result_armed = 0;
  mizu_task task = mizu_task_make(sink->seq, sink->rs_index);
  (void) mizu_pool_cancel(sink->p, &task);
}

SEXP mizu_test_cancel_result(SEXP on) {
  if (TYPEOF(on) != LGLSXP || XLENGTH(on) != 1 || LOGICAL(on)[0] == NA_LOGICAL)
    Rf_error("mizu test: expected one non-NA logical");
  const int old = cancel_result_armed;
  cancel_result_armed = LOGICAL(on)[0];
  return Rf_ScalarLogical(old);
}

SEXP mizu_test_rk_fail(SEXP on) {
  if (TYPEOF(on) != LGLSXP || XLENGTH(on) != 1 || LOGICAL(on)[0] == NA_LOGICAL)
    Rf_error("mizu test: expected one non-NA logical");
  return Rf_ScalarLogical(mizu_pool_rk_test_fail_set(LOGICAL(on)[0]));
}

void mizu_test_alloc_count_reset(void) {
  alloc_count = 0;
#ifdef MIZU_DEBUG
  MIZU_R_ASSERT(mizu_self_pid() > 0);
#endif
}

#define COUNTED_CALL(name, call) \
  SEXP name { alloc_count++; return call; }

COUNTED_CALL(mizu_test_alloc_vector(SEXPTYPE t, R_xlen_t n),
             Rf_allocVector(t, n))
COUNTED_CALL(mizu_test_cons(SEXP a, SEXP b), Rf_cons(a, b))
COUNTED_CALL(mizu_test_lcons(SEXP a, SEXP b), Rf_lcons(a, b))
COUNTED_CALL(mizu_test_mk_closure(SEXP f, SEXP b, SEXP e),
             R_mkClosure(f, b, e))
COUNTED_CALL(mizu_test_mk_char_len_ce(const char *p, int n, cetype_t ce),
             Rf_mkCharLenCE(p, n, ce))
COUNTED_CALL(mizu_test_alloc_s4_object(void), Rf_allocS4Object())
COUNTED_CALL(mizu_test_set_attrib(SEXP x, SEXP n, SEXP v),
             Rf_setAttrib(x, n, v))
COUNTED_CALL(mizu_test_classgets(SEXP x, SEXP v), Rf_classgets(x, v))
COUNTED_CALL(mizu_test_scalar_string(SEXP v), Rf_ScalarString(v))
COUNTED_CALL(mizu_test_mk_string(const char *v), Rf_mkString(v))
COUNTED_CALL(mizu_test_lang3(SEXP a, SEXP b, SEXP c), Rf_lang3(a, b, c))

#undef COUNTED_CALL

void mizu_test_notify_post_announce(void) {
  if (!notify_longjmp_armed) return;
  notify_longjmp_armed = 0;
  Rf_error("mizu test: post-announce longjmp");
}

SEXP mizu_test_notify_longjmp(SEXP on) {
  if (TYPEOF(on) != LGLSXP || XLENGTH(on) != 1 || LOGICAL(on)[0] == NA_LOGICAL)
    Rf_error("mizu test: expected one non-NA logical");
  const int old = notify_longjmp_armed;
  notify_longjmp_armed = LOGICAL(on)[0];
  return Rf_ScalarLogical(old);
}

void mizu_test_notify_endpoint_failure(void) {
  if (!notify_endpoint_failure_armed) return;
  notify_endpoint_failure_armed = 0;
  Rf_error("mizu test: endpoint failure");
}

SEXP mizu_test_notify_endpoint_failure_set(SEXP on) {
  if (TYPEOF(on) != LGLSXP || XLENGTH(on) != 1 || LOGICAL(on)[0] == NA_LOGICAL)
    Rf_error("mizu test: expected one non-NA logical");
  const int old = notify_endpoint_failure_armed;
  notify_endpoint_failure_armed = LOGICAL(on)[0];
  return Rf_ScalarLogical(old);
}

SEXP mizu_test_read_mutation(SEXP mode) {
  if (TYPEOF(mode) != INTSXP || XLENGTH(mode) != 1 || INTEGER(mode)[0] < 0 ||
      INTEGER(mode)[0] > 2)
    Rf_error("mizu test: expected read mutation mode 0, 1 or 2");
  const int old = INTEGER(mode)[0] == 0 ? read_mutation_seen : read_mutation;
  if (INTEGER(mode)[0] == 0) read_mutation_seen = 0;
  read_mutation = INTEGER(mode)[0];
  return Rf_ScalarInteger(old);
}

void mizu_test_read_kind_mutation(const mizu_slot_hdr *hdr) {
  if (read_mutation != 1) return;
  read_mutation = 0;
  read_mutation_seen = 1;
  ((mizu_slot_hdr *) (uintptr_t) hdr)->kind = UINT32_MAX;
}

void mizu_test_read_len_mutation(const mizu_slot_hdr *hdr) {
  if (read_mutation != 2) return;
  read_mutation = 0;
  read_mutation_seen = 2;
  ((mizu_slot_hdr *) (uintptr_t) hdr)->len = 0;
}

static int test_codec_read_task(const unsigned char *bytes, size_t len) {
  mizu_codec_task_read task;
  SEXP expr = mizu_codec_read_task(bytes, len, &task);
  if (expr == NULL) return 0;
  PROTECT(expr);
  SEXP args = mizu_codec_read_task_args(&task);
  if (args == NULL) {
    UNPROTECT(1);
    return 0;
  }
  PROTECT(args);
  UNPROTECT(2);
  return 1;
}

SEXP mizu_codec_read_task_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  return Rf_ScalarLogical(
    test_codec_read_task(RAW(bytes), (size_t) XLENGTH(bytes))
  );
}

SEXP mizu_codec_read_task_alloc_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  mizu_test_alloc_count_reset();
  const int task = test_codec_read_task(RAW(bytes), (size_t) XLENGTH(bytes));
  return Rf_ScalarReal(task ? (double) alloc_count : NA_REAL);
}

/* path + 1 gives unfixed builds a valid zero at path[-1], exposing the
   missing guard without relying on an out-of-bounds read. */
SEXP mizu_test_view_walk_empty_path(SEXP xp) {
  mizu_shm *shm = mizu_region(xp);
  int32_t path[2] = {0, 0};
  return mizu_view_walk_path((unsigned char *) shm->addr, (int64_t) shm->size,
                             path + 1, 0, xp);
}

SEXP mizu_test_view_path_entry_empty(SEXP xp) {
  mizu_shm *shm = mizu_region(xp);
  int32_t path[2] = {0, 0};
  const unsigned char *leaf;
  mizu_mizl_entry out;
  const int empty = mizu_view_path_entry(
    (const unsigned char *) shm->addr, (int64_t) shm->size, path + 1, 0, &leaf,
    &out
  );
  const int short_input = mizu_view_path_entry(
    (const unsigned char *) shm->addr, 1, path, 1, &leaf, &out
  );
  return Rf_ScalarInteger(empty == -1 && short_input == -1 ? -1 : 0);
}

SEXP mizu_test_nil_pin(SEXP xp) {
  mizu_r_handle *rh = mizu_r_handle_get(xp, Rf_install("mizu_channel"),
                                       "channel");
  mizu_r_pin(rh->core, rh, R_NilValue);
  return R_NilValue;
}

struct test_batch_anchor {
  SEXP anchor;
  SEXP values;
};

static SEXP test_batch_anchor_run(void *d) {
  struct test_batch_anchor *a = (struct test_batch_anchor *) d;
  mizu_r_batch_anchor_set(a->anchor);
  for (R_xlen_t i = 0; i < XLENGTH(a->values); i++)
    mizu_r_batch_anchor_push(VECTOR_ELT(a->values, i));
  return R_NilValue;
}

static void test_batch_anchor_clean(void *d, Rboolean jump) {
  (void) d;
  (void) jump;
  mizu_r_batch_anchor_set(NULL);
}

SEXP mizu_test_batch_anchor(SEXP anchor, SEXP values) {
  if (TYPEOF(anchor) != VECSXP || TYPEOF(values) != VECSXP)
    Rf_error("mizu test: expected list anchor and values");
  struct test_batch_anchor a = { anchor, values };
  return R_UnwindProtect(test_batch_anchor_run, &a, test_batch_anchor_clean,
                         &a, NULL);
}

#define TEST_VIEW_CANARY 64
#define TEST_VIEW_CAP (2 * 1024 * 1024)
static _Alignas(MIZU_HEADER_SIZE) union {
  max_align_t align;
  unsigned char bytes[TEST_VIEW_CAP + 2 * TEST_VIEW_CANARY];
} test_view_dest;
static size_t test_view_capacity;
static int test_view_fault_mode;
static char test_view_name[MIZU_NAME_MAX];

static size_t test_view_size_arg(SEXP x) {
  const double n = Rf_asReal(x);
  if (!(n >= 0) || n != floor(n) || n > TEST_VIEW_CAP)
    Rf_error("mizu test: invalid writer capacity");
  return (size_t) n;
}

static unsigned char *test_view_dest_reset(SEXP capacity) {
  test_view_capacity = test_view_size_arg(capacity);
  memset(test_view_dest.bytes, 0xA5, sizeof test_view_dest.bytes);
  return test_view_dest.bytes + TEST_VIEW_CANARY;
}

int mizu_test_view_mode(void) {
  return test_view_fault_mode;
}

void mizu_test_view_created(const mizu_shm *shm) {
  memcpy(test_view_name, shm->name, shm->name_len + 1);
}

SEXP mizu_test_serialize_write(SEXP x, SEXP capacity) {
  unsigned char *dst = test_view_dest_reset(capacity);
  return Rf_ScalarReal((double) mizu_view_serialize_into(
    dst, test_view_capacity, x));
}

SEXP mizu_test_layout_write(SEXP x, SEXP capacity, SEXP foreign) {
  unsigned char *dst = test_view_dest_reset(capacity);
  const int fx = Rf_asLogical(foreign) == TRUE;
  SEXP holder = PROTECT(Rf_allocVector(VECSXP, 1));
  mizu_view_layout_plan plan = { .root = holder };
  if (mizu_view_layout_size_plan(x, fx, NULL, 0, &plan) == 0)
    Rf_error("mizu test: value has no shared-memory layout");
  const size_t used = mizu_view_layout_write_plan(dst, test_view_capacity, x,
                                                  fx, &plan);
  UNPROTECT(1);
  return Rf_ScalarReal((double) used);
}

SEXP mizu_test_layout_write_staged(SEXP x, SEXP capacity, SEXP foreign) {
  unsigned char *dst = test_view_dest_reset(capacity);
  const int fx = Rf_asLogical(foreign) == TRUE;
  SEXP holder = PROTECT(Rf_allocVector(VECSXP, 1));
  mizu_view_layout_plan plan = { .root = holder };
  if (mizu_view_layout_size_plan(x, fx, NULL, 0, &plan) == 0)
    Rf_error("mizu test: value has no shared-memory layout");
  memset(dst + MIZU_ZC_REFCOUNT_OFF, 0,
         MIZU_HEADER_SIZE - MIZU_ZC_REFCOUNT_OFF);
  const size_t used = mizu_view_layout_write_plan_staged(
    dst, test_view_capacity, x, fx, &plan);
  UNPROTECT(1);
  return Rf_ScalarReal((double) used);
}

SEXP mizu_test_layout_size(SEXP x, SEXP foreign) {
  SEXP holder = PROTECT(Rf_allocVector(VECSXP, 1));
  mizu_view_layout_plan plan = { .root = holder };
  const size_t total = mizu_view_layout_size_plan(
    x, Rf_asLogical(foreign) == TRUE, NULL, 0, &plan);
  UNPROTECT(1);
  return Rf_ScalarReal((double) total);
}

SEXP mizu_test_view_cache_anchor(SEXP anchor) {
  mizu_view_altrep_init(NULL, anchor);
  return R_NilValue;
}

SEXP mizu_test_write_bytes(SEXP n_sexp) {
  const double n = Rf_asReal(n_sexp);
  if (!(n >= 0) || n != floor(n) ||
      n > test_view_capacity + 2 * TEST_VIEW_CANARY)
    Rf_error("mizu test: invalid byte count");
  SEXP out = Rf_allocVector(RAWSXP, (R_xlen_t) n);
  memcpy(RAW(out), test_view_dest.bytes, (size_t) n);
  return out;
}

SEXP mizu_test_view_fault(SEXP mode) {
  const int value = Rf_asInteger(mode);
  if (value < 0 || value > MIZU_TEST_VIEW_FAIL_RESULT)
    Rf_error("mizu test: invalid view fault mode");
  const int old = test_view_fault_mode;
  test_view_fault_mode = value;
  return Rf_ScalarInteger(old);
}

SEXP mizu_test_view_create(SEXP x, SEXP mode) {
  test_view_fault_mode = Rf_asInteger(mode);
  test_view_name[0] = '\0';
  SEXP result = mizu_view_create(x);
  /* no stage follows to drop the REFHELD mark list, which pins emitted views */
  mizu_zc_ref_reset();
  test_view_fault_mode = 0;
  return result;
}

SEXP mizu_test_weakref(SEXP key, SEXP value) {
  return R_MakeWeakRef(key, value, R_NilValue, TRUE);
}

SEXP mizu_test_view_name(SEXP x) {
  return mizu_view_shm_name(x);
}

SEXP mizu_test_view_attrs_match(SEXP x, SEXP id) {
  return Rf_ScalarLogical(mizu_view_attrs_match(x, id));
}

SEXP mizu_test_view_table_state(SEXP x) {
  if (!mizu_view_check(x)) return R_NilValue;
  mizu_view_owned *owned =
    (mizu_view_owned *) R_ExternalPtrAddr(R_altrep_data1(x));
  SEXP out = Rf_allocVector(INTSXP, 2);
  INTEGER(out)[0] = owned != NULL && owned->root_ctx != NULL ?
    owned->root_ctx->state : -1;
  INTEGER(out)[1] = owned != NULL && owned->root_ctx != NULL ?
    (int) owned->root_ctx->decodes : 0;
  return out;
}

SEXP mizu_test_view_persistent_name(SEXP name, SEXP x) {
  if (!mizu_view_check(x)) Rf_error("mizu test: not a view");
  mizu_view_owned *owned =
    (mizu_view_owned *) R_ExternalPtrAddr(R_altrep_data1(x));
  return mizu_view_shared_read_name(name,
                                    owned != NULL ? owned->root_ctx : NULL);
}

SEXP mizu_test_view_region_alive(SEXP name) {
  const char *region = name == R_NilValue ? test_view_name :
    CHAR(STRING_ELT(name, 0));
  if (region[0] == '\0') return Rf_ScalarLogical(FALSE);
  mizu_shm *shm;
  if (mizu_shm_open(&shm, region) != MIZU_OK)
    return Rf_ScalarLogical(FALSE);
  mizu_shm_close(shm, 0);
  return Rf_ScalarLogical(TRUE);
}

#ifndef _WIN32
static mizu_shm *test_held_mapping;

/* Holds x's mapping from C, and nothing else of x. */
SEXP mizu_test_mapping_hold(SEXP x) {
  mizu_shm *shm = mizu_view_chain_shm(x);
  if (shm == NULL || test_held_mapping != NULL)
    Rf_error("mizu test: no mapping to hold");
  mizu_shm_retain(shm);
  test_held_mapping = shm;
  return Rf_ScalarInteger((int) atomic_load(&shm->refs));
}

static void *test_mapping_close_main(void *shm) {
  mizu_shm_close((mizu_shm *) shm, 0);
  return NULL;
}

/* The holders left, the first double of a root vector, and whether the pages
   are still mapped after a close on another thread. */
SEXP mizu_test_mapping_drop(void) {
  mizu_shm *shm = test_held_mapping;
  if (shm == NULL) Rf_error("mizu test: no mapping held");
  test_held_mapping = NULL;
  unsigned char *base = (unsigned char *) mizu_shm_addr(shm);
  SEXP out = PROTECT(Rf_allocVector(REALSXP, 3));
  REAL(out)[0] = (double) atomic_load(&shm->refs);
  memcpy(REAL(out) + 1, base + MIZU_HEADER_SIZE, sizeof(double));
  pthread_t th;
  if (pthread_create(&th, NULL, test_mapping_close_main, shm) != 0)
    Rf_error("mizu test: no thread");
  pthread_join(th, NULL);
  REAL(out)[2] =
    (double) (msync(base, (size_t) sysconf(_SC_PAGESIZE), MS_ASYNC) == 0);
  UNPROTECT(1);
  return out;
}

static void *test_array_release_main(void *array) {
  struct ArrowArray *a = (struct ArrowArray *) array;
  a->release(a);
  return NULL;
}

SEXP mizu_test_array_release_offthread(SEXP xp) {
  struct ArrowArray *a = (struct ArrowArray *) R_ExternalPtrAddr(xp);
  pthread_t th;
  if (a == NULL || a->release == NULL ||
      pthread_create(&th, NULL, test_array_release_main, a) != 0)
    Rf_error("mizu test: no array to release");
  pthread_join(th, NULL);
  return R_NilValue;
}
#endif

#define TEST_INTEROP_CANARY 64
#define TEST_INTEROP_CAP (2 * 1024 * 1024)
static union {
  max_align_t align;
  unsigned char bytes[TEST_INTEROP_CAP + 2 * TEST_INTEROP_CANARY];
} test_interop_dest;

static size_t test_interop_emit(int kind, SEXP object, unsigned char *dst,
                                size_t limit) {
  switch (kind) {
  case 1:
    return mizu_interop_write(dst, limit, object, NULL, MIZU_R_CAPS);
  case 2: {
    size_t n = 0;
    const mizu_ixw_status status = mizu_interop_write_task(
      dst, limit, object, MIZU_LANG_R, MIZU_R_IDENT, NULL, NULL, MIZU_R_CAPS,
      240, R_NilValue, 0, 1, NULL, &n);
    return status == IXW_OK ? n : status == IXW_ABANDON ? SIZE_MAX : 0;
  }
  case 3:
    if (TYPEOF(object) != VECSXP || XLENGTH(object) != 2)
      Rf_error("mizu test: map canary expects list(spec, x)");
    return mizu_interop_write_map_desc(dst, limit, VECTOR_ELT(object, 0),
                                       VECTOR_ELT(object, 1), MIZU_LANG_R,
                                       MIZU_R_IDENT, NULL);
  case 4:
    if (TYPEOF(object) != VECSXP || XLENGTH(object) != 2)
      Rf_error("mizu test: runner canary expects list(name, seed)");
    return mizu_interop_write_runner(dst, limit, VECTOR_ELT(object, 0), 0, 1,
                                     VECTOR_ELT(object, 1), MIZU_LANG_R,
                                     MIZU_R_IDENT);
  default:
    Rf_error("mizu test: invalid interop canary kind");
  }
}

SEXP mizu_test_interop_exec_runner(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu test: expected a raw vector");
  uint64_t ident;
  return mizu_interop_exec_runner(RAW(bytes), (size_t) XLENGTH(bytes), &ident);
}

SEXP mizu_test_interop_fill(SEXP kind, SEXP object, SEXP capacity) {
  const int k = Rf_asInteger(kind);
  const size_t n = test_interop_emit(k, object, NULL, 0);
  if (n == 0 || n == SIZE_MAX || n > TEST_INTEROP_CAP)
    Rf_error("mizu test: interop canary value is not writable");
  const double capd = Rf_asReal(capacity);
  if (!(capd >= 0) || capd != floor(capd) || capd > (double) n)
    Rf_error("mizu test: invalid interop canary capacity");
  const size_t cap = (size_t) capd;
  SEXP expected = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  if (test_interop_emit(k, object, RAW(expected), n) != n)
    Rf_error("mizu test: interop canary exact write mismatch");
  memset(test_interop_dest.bytes, 0xA5, n + 2 * TEST_INTEROP_CANARY);
  unsigned char *dst = test_interop_dest.bytes + TEST_INTEROP_CANARY;
  const size_t used = test_interop_emit(k, object, dst, cap);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(out, 0, Rf_ScalarReal((double) n));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal((double) used));
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP,
                                      (R_xlen_t) (n + 2 * TEST_INTEROP_CANARY)));
  memcpy(RAW(bytes), test_interop_dest.bytes, n + 2 * TEST_INTEROP_CANARY);
  SET_VECTOR_ELT(out, 2, bytes);
  SEXP result = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(result, 0, out);
  SET_VECTOR_ELT(result, 1, expected);
  UNPROTECT(4);
  return result;
}
