/* Deterministic fault-injection and measurement entries. This TU is added
   only to the MIZU_TEST_HOOKS build; production call sites remain guarded. */

#include "mizu.h"

static int notify_longjmp_armed;
static int notify_endpoint_failure_armed;
static int read_mutation;
static int read_mutation_seen;
static uint64_t alloc_count;

void mizu_test_alloc_count_reset(void) {
  alloc_count = 0;
#ifdef MIZU_DEBUG
  MIZU_ASSERT(mizu_self_pid() > 0);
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

SEXP mizu_codec_read_task_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  SEXP expr, args;
  const int task = mizu_codec_read_task(RAW(bytes), (size_t) XLENGTH(bytes),
                                        &expr, &args);
  if (task) {
    PROTECT(expr);
    PROTECT(args);
    UNPROTECT(2);
  }
  return Rf_ScalarLogical(task);
}

SEXP mizu_codec_read_task_alloc_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  mizu_test_alloc_count_reset();
  SEXP expr, args;
  const int task = mizu_codec_read_task(RAW(bytes), (size_t) XLENGTH(bytes),
                                        &expr, &args);
  if (task) {
    PROTECT(expr);
    PROTECT(args);
    UNPROTECT(2);
  }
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
  return Rf_ScalarInteger(mizu_view_path_entry(
    (const unsigned char *) shm->addr, (int64_t) shm->size, path + 1, 0, &leaf,
    &out
  ));
}
