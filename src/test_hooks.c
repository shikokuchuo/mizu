/* Deterministic fault-injection and measurement entries. This TU is added
   only to the MIZU_TEST_HOOKS build; production call sites remain guarded. */

#include "mizu.h"

static int notify_longjmp_armed;
static uint64_t alloc_count;

void mizu_test_alloc_count_reset(void) { alloc_count = 0; }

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
