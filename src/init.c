#include <R_ext/Rdynload.h>
#define MIZU_R_CORE_CONSTANTS 1
#include "vendor/libmizu/internal.h"
#include "mizu.h"
#include "arrow.h"

#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#include <errno.h>
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#endif

/* Load-time guards. mizu is 64-bit only: the wire formats are built on
   64-bit monotonic positions whose lock-freedom the wrap-arithmetic and
   crash-atomicity arguments depend on; 32-bit targets would fall back to
   lock-based 64-bit atomics, which do not work across processes. (A
   compile-time constant — the check folds away on every supported target.)
   On Linux the death listener has no pre-pidfd fallback, by decision — a
   listener-less mode would turn host death under a parked non-interactive
   peer into a permanent hang, and a second liveness design would double
   exactly the surface this package works hardest to keep small. */
SEXP mizu_onload_probe(void) {
  if (sizeof(void *) < 8) {
    Rf_error("mizu requires 64-bit R: its cross-process wire formats depend on "
             "lock-free 64-bit atomics");
  }
#ifdef __linux__
  long fd = syscall(SYS_pidfd_open, (long) getpid(), 0);
  if (fd >= 0) {
    close((int) fd);
  } else if (errno == ENOSYS) {
    Rf_error("mizu requires Linux kernel >= 5.3: this kernel lacks pidfd_open, "
             "which the peer death listener depends on");
  }
#endif
  return R_NilValue;
}

/* glibc malloc tuning for the spawned peer/worker processes only — the
   host R process is left alone (set GLIBC_TUNABLES there instead). */
SEXP mizu_tune_malloc(void) {
  mizu_tune();
  return R_NilValue;
}

typedef struct {
  const char *name;
  double value;
  int kind;
} mizu_constant;

#define MIZU_CONST_INT(x) {#x, (double) (x), 0}
#define MIZU_CONST_REAL(x) {#x, (double) (x), 1}

static const mizu_constant mizu_constant_table[] = {
  MIZU_CONST_INT(MIZU_ABI_VERSION),
  {"MIZU_SLOT_HDR_SIZE", sizeof(mizu_slot_hdr), 0},
  {"MIZU_RS_HDR_SIZE", sizeof(mizu_rs_hdr), 0},
  {"MIZU_ENTRY_HDR_SIZE", sizeof(mizu_entry_hdr), 0},
  {"MIZU_POOL_HDR_SIZE", sizeof(mizu_pool_hdr), 0},
  {"MIZU_WK_SLOT_SIZE", sizeof(mizu_wk_slot), 0},
  {"MIZU_SUB_SLOT_SIZE", sizeof(mizu_sub_slot), 0},
  MIZU_CONST_INT(MIZU_INJ_META_SIZE),
  MIZU_CONST_INT(MIZU_TIER_SIZE),
  MIZU_CONST_INT(MIZU_KIND_INLINE),
  MIZU_CONST_INT(MIZU_KIND_ARENA),
  MIZU_CONST_INT(MIZU_KIND_SHM_RAW),
  MIZU_CONST_INT(MIZU_KIND_RAWVEC),
  MIZU_CONST_INT(MIZU_KIND_SHM_VEC),
  MIZU_CONST_INT(MIZU_KIND_REF),
  MIZU_CONST_INT(MIZU_KIND_NIL),
  MIZU_CONST_INT(MIZU_KIND_STR1),
  MIZU_CONST_INT(MIZU_KIND_RAWSPILL),
  MIZU_CONST_INT(MIZU_TYPE_LGL),
  MIZU_CONST_INT(MIZU_TYPE_INT),
  MIZU_CONST_INT(MIZU_TYPE_REAL),
  MIZU_CONST_INT(MIZU_TYPE_CPLX),
  MIZU_CONST_INT(MIZU_TYPE_STR),
  MIZU_CONST_INT(MIZU_TYPE_VEC),
  MIZU_CONST_INT(MIZU_TYPE_RAW),
  MIZU_CONST_INT(MIZU_TYPE_INT64),
  MIZU_CONST_INT(MIZU_TYPE_TENSOR),
  MIZU_CONST_INT(MIZU_CAP_MIZS),
  MIZU_CONST_INT(MIZU_CAP_ATTRS),
  MIZU_CONST_INT(MIZU_CAP_MIZL),
  MIZU_CONST_INT(MIZU_CAP_TASKREF),
  MIZU_CONST_INT(MIZU_CAP_MIZL_REF),
  MIZU_CONST_INT(MIZU_CAP_MIZL_TSN),
  MIZU_CONST_INT(MIZU_CAP_MIZL_U64V),
  MIZU_CONST_INT(MIZU_CAP_LABELED),
  MIZU_CONST_INT(MIZU_CAP_ORDERED),
  MIZU_CONST_INT(MIZU_CAP_LABELED_STR),
  MIZU_CONST_INT(MIZU_CAP_LABELED_FACTOR),
  MIZU_CONST_INT(MIZU_CAP_MIZT),
  MIZU_CONST_INT(MIZU_LANG_NONE),
  MIZU_CONST_INT(MIZU_LANG_BYTES),
  MIZU_CONST_INT(MIZU_LANG_R),
  MIZU_CONST_INT(MIZU_LANG_PYTHON),
  MIZU_CONST_INT(MIZU_LIVE_ACQUIRED),
  MIZU_CONST_INT(MIZU_LIVE_HELD),
  MIZU_CONST_INT(MIZU_R_CAPS),
  {"MIZU_R_IDENT", 0, 2},
  MIZU_CONST_INT(MIZU_ZC_FLOOR),
  MIZU_CONST_INT(MIZU_ZC_FLOOR_RAW),
  MIZU_CONST_INT(MIZU_SPIN_BUDGET_NS),
  MIZU_CONST_INT(MIZU_LIVEDIR_MAX),
  MIZU_CONST_INT(MIZU_FAIRNESS_TICK),
  MIZU_CONST_INT(MIZU_HELP_DEPTH_LIMIT),
  MIZU_CONST_INT(MIZU_SPILL_FL_BYTES),
  MIZU_CONST_INT(MIZU_SPILL_FL_MAX),
  MIZU_CONST_INT(MIZU_SPILL_FL_CLASS),
  MIZU_CONST_INT(MIZU_SPILL_FL_FLOOR),
  MIZU_CONST_INT(MIZU_ZC_LENT_BUDGET),
  MIZU_CONST_INT(MIZU_NAME_MAX),
  MIZU_CONST_INT(MIZU_OPEN_CACHE_MAX),
  MIZU_CONST_INT(MIZU_DROP_SOURCE),
  MIZU_CONST_INT(MIZU_CODEC_MAGIC),
  MIZU_CONST_INT(MIZU_PYMIZU_CODEC_MAGIC),
  MIZU_CONST_INT(MIZU_PYMIZU_BUNDLE_MAGIC),
  MIZU_CONST_INT(MIZU_PYMIZU_PICKLE_MAGIC),
  MIZU_CONST_INT(MIZU_INTEROP_MAGIC),
  MIZU_CONST_INT(MIZU_ZC_FLAG_REFHELD),
  MIZU_CONST_INT(MIZU_MIZL_TAG_REMOTE),
  MIZU_CONST_INT(MIZU_REF_ID_MAX),
  MIZU_CONST_INT(MIZU_ENTRY_RUNNER),
  MIZU_CONST_INT(MIZU_MORSEL_X_DESC),
  MIZU_CONST_INT(MIZU_MORSEL_X_RAW),
  MIZU_CONST_INT(MIZU_MORSEL_IDLE),
  MIZU_CONST_INT(MIZU_MORSEL_RUNNING),
  MIZU_CONST_INT(MIZU_MORSEL_ABANDONED),
  MIZU_CONST_REAL(MIZU_MORSEL_T_TARGET),
  MIZU_CONST_INT(MIZU_MORSEL_BATCH_CAP),
  MIZU_CONST_INT(MIZU_IX_DEPTH_MAX),
  MIZU_CONST_INT(MIZU_IX_TAG_NIL),
  MIZU_CONST_INT(MIZU_IX_TAG_LGL1),
  MIZU_CONST_INT(MIZU_IX_TAG_INT),
  MIZU_CONST_INT(MIZU_IX_TAG_REAL),
  MIZU_CONST_INT(MIZU_IX_TAG_STR),
  MIZU_CONST_INT(MIZU_IX_TAG_BYTES),
  MIZU_CONST_INT(MIZU_IX_TAG_LGLV),
  MIZU_CONST_INT(MIZU_IX_TAG_INTV),
  MIZU_CONST_INT(MIZU_IX_TAG_REALV),
  MIZU_CONST_INT(MIZU_IX_TAG_CPLXV),
  MIZU_CONST_INT(MIZU_IX_TAG_RAWV),
  MIZU_CONST_INT(MIZU_IX_TAG_STRV),
  MIZU_CONST_INT(MIZU_IX_TAG_LIST),
  MIZU_CONST_INT(MIZU_IX_TAG_DICT),
  MIZU_CONST_INT(MIZU_IX_TAG_I64V),
  MIZU_CONST_INT(MIZU_IX_TAG_ATTR),
  MIZU_CONST_INT(MIZU_IX_TAG_CPLX),
  MIZU_CONST_INT(MIZU_IX_TAG_ERR),
  MIZU_CONST_INT(MIZU_IX_TAG_TASK),
  MIZU_CONST_INT(MIZU_IX_TAG_REF),
  MIZU_CONST_INT(MIZU_IX_TAG_TENSOR),
  MIZU_CONST_INT(MIZU_IX_TASK_OFF_TAG),
  MIZU_CONST_INT(MIZU_IX_TASK_OFF_TARGET),
  MIZU_CONST_INT(MIZU_IX_TASK_OFF_KIND),
  MIZU_CONST_INT(MIZU_IX_TASK_NAME),
  MIZU_CONST_INT(MIZU_IX_TASK_SOURCE),
  MIZU_CONST_INT(MIZU_IX_TASK_RUNNER),
  MIZU_CONST_INT(MIZU_IX_TASK_KIND_N),
  MIZU_CONST_INT(MIZU_IX_RUNNER_GEN_SHIFT),
  MIZU_CONST_INT(MIZU_IX_ERR_HAS_INDEX),
  MIZU_CONST_INT(MIZU_VIEW_CACHE_MAX),
  MIZU_CONST_INT(MIZU_VIEW_MAX_PATH),
  MIZU_CONST_INT(MIZU_VIEW_REF_SPAN_MAX),
  MIZU_CONST_INT(MIZU_CODEC_MAXDEPTH),
  MIZU_CONST_INT(MIZU_FRAME_MAX_CAND),
  MIZU_CONST_INT(MIZU_INTEROP_ATOMIC_BUF_BYTES),
  MIZU_CONST_INT(MIZU_INTEROP_DATE_SCAN_CHUNK),
  MIZU_CONST_INT(MIZU_INTEROP_SCAN_CHUNK),
  MIZU_CONST_INT(MIZU_ZC_SUMS_MAX),
  MIZU_CONST_INT(MIZU_IX_PLAN_MAX),
  MIZU_CONST_INT(MIZU_IX_ZC_RESERVE),
  MIZU_CONST_INT(SC_NIL),
  MIZU_CONST_INT(SC_SYM),
  MIZU_CONST_INT(SC_LGL),
  MIZU_CONST_INT(SC_INT),
  MIZU_CONST_INT(SC_REAL),
  MIZU_CONST_INT(SC_CPLX),
  MIZU_CONST_INT(SC_RAW),
  MIZU_CONST_INT(SC_STR),
  MIZU_CONST_INT(SC_VEC),
  MIZU_CONST_INT(SC_EXPR),
  MIZU_CONST_INT(SC_LIST),
  MIZU_CONST_INT(SC_LANG),
  MIZU_CONST_INT(SC_MISSING),
  MIZU_CONST_INT(SC_UNBOUND),
  MIZU_CONST_INT(SC_CLOS),
  MIZU_CONST_INT(SC_S4),
  MIZU_CONST_INT(SC_NTYPES),
  MIZU_CONST_INT(SC_TYPE_MASK),
  MIZU_CONST_INT(SC_HASATTR),
  MIZU_CONST_INT(SC_HASTAG),
  MIZU_CONST_INT(SC_HASS4),
  MIZU_CONST_INT(SC_PRIM),
  MIZU_CONST_INT(SC_FRAME),
  MIZU_CONST_INT(SC_IX),
  MIZU_CONST_INT(SC_ENV_GLOBAL),
  MIZU_CONST_INT(SC_ENV_BASE),
  MIZU_CONST_INT(SC_ENV_EMPTY),
  MIZU_CONST_INT(SC_ENV_NS),
  MIZU_CONST_INT(ARROW_PROV_MAX),
  MIZU_CONST_INT(NTFY_TASK),
  MIZU_CONST_INT(NTFY_ANY),
  MIZU_CONST_INT(NTFY_ALL),
  MIZU_CONST_INT(NTFY_MAP),
  MIZU_CONST_INT(MIZU_NOTIFY_QUANTUM_N),
  MIZU_CONST_INT(MIZU_NOTIFY_SCAN_N),
  MIZU_CONST_INT(MIZU_MAP_MORSEL_CAP),
  MIZU_CONST_INT(MIZU_MAP_MORSELS_PER_RUNNER),
  MIZU_CONST_INT(MIZU_RUN_RETIRED),
  MIZU_CONST_INT(MIZU_RUN_SHUTDOWN),
  MIZU_CONST_INT(MIZU_RUN_CONTINUE),
  MIZU_CONST_INT(MIZU_RUN_FATAL),
  MIZU_CONST_INT(MIZU_WORKER_STATE_N),
  MIZU_CONST_INT(MIZU_SUBMITTER_STATE_N),
  MIZU_CONST_INT(MIZU_SLOT_STATE_N),
  MIZU_CONST_INT(MIZU_PARK_STATE_N),
  MIZU_CONST_INT(MIZU_R_GC_BYTES)
};

#undef MIZU_CONST_INT
#undef MIZU_CONST_REAL

SEXP mizu_constants(void) {
  const R_xlen_t n = (R_xlen_t) (sizeof mizu_constant_table /
                                 sizeof mizu_constant_table[0]);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, n));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++) {
    const mizu_constant *c = &mizu_constant_table[i];
    SET_STRING_ELT(names, i, Rf_mkChar(c->name));
    if (c->kind == 2) {
      SEXP ident = PROTECT(Rf_allocVector(INTSXP, 2));
      INTEGER(ident)[0] = MIZU_IDENT_LANG(MIZU_R_IDENT);
      INTEGER(ident)[1] = MIZU_IDENT_CAPS(MIZU_R_IDENT);
      SET_VECTOR_ELT(out, i, ident);
      UNPROTECT(1);
    } else {
      SET_VECTOR_ELT(out, i, c->kind == 1 ? Rf_ScalarReal(c->value) :
                     Rf_ScalarInteger((int) c->value));
    }
  }
  Rf_setAttrib(out, R_NamesSymbol, names);
  UNPROTECT(2);
  return out;
}

/* DL_FUNC hides arity mismatches; reject them at compile time. */
#define MIZU_CALL_ARITY(fn) _Generic(&(fn), \
  SEXP (*)(void): 0, \
  SEXP (*)(SEXP): 1, \
  SEXP (*)(SEXP, SEXP): 2, \
  SEXP (*)(SEXP, SEXP, SEXP): 3, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP): 4, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP): 5, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 6, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 7, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 8, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 9, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 10, \
  SEXP (*)(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP): 11, \
  default: -1)
#define MIZU_CALL_ENTRY(name, fn, n) \
  {name, (DL_FUNC) &fn, \
   (n) + 0 * (int) sizeof(char[MIZU_CALL_ARITY(fn) == (n) ? 1 : -1])}

static const R_CallMethodDef CallEntries[] = {
  MIZU_CALL_ENTRY("mizu_onload_probe", mizu_onload_probe, 0),
  MIZU_CALL_ENTRY("mizu_tune_malloc", mizu_tune_malloc, 0),
  MIZU_CALL_ENTRY("mizu_constants", mizu_constants, 0),
  MIZU_CALL_ENTRY("mizu_bounded_call", mizu_bounded_call, 2),
  MIZU_CALL_ENTRY("mizu_unserialize_call", mizu_unserialize_call, 1),
  MIZU_CALL_ENTRY("mizu_codec_write_call", mizu_codec_write_call, 1),
  MIZU_CALL_ENTRY("mizu_interop_write_call", mizu_interop_write_call, 1),
  MIZU_CALL_ENTRY("mizu_interop_read_call", mizu_interop_read_call, 1),
  MIZU_CALL_ENTRY("mizu_interop_write_err_call", mizu_interop_write_err_call, 2),
  MIZU_CALL_ENTRY("mizu_interop_write_task_call", mizu_interop_write_task_call, 4),
  MIZU_CALL_ENTRY("mizu_interop_map_desc_call", mizu_interop_map_desc_call, 3),
  MIZU_CALL_ENTRY("mizu_interop_runner_call", mizu_interop_runner_call, 6),
  MIZU_CALL_ENTRY("mizu_interop_read_task_call", mizu_interop_read_task_call, 1),
  MIZU_CALL_ENTRY("mizu_stream_read_call", mizu_stream_read_call, 1),
  MIZU_CALL_ENTRY("mizu_codec_read_call", mizu_codec_read_call, 1),
  MIZU_CALL_ENTRY("mizu_codec_cycle_call", mizu_codec_cycle_call, 0),
  MIZU_CALL_ENTRY("mizu_region_create", mizu_region_create, 1),
  MIZU_CALL_ENTRY("mizu_region_open", mizu_region_open, 2),
  MIZU_CALL_ENTRY("mizu_region_name", mizu_region_name, 1),
  MIZU_CALL_ENTRY("mizu_region_size", mizu_region_size, 1),
  MIZU_CALL_ENTRY("mizu_peek", mizu_peek, 3),
  MIZU_CALL_ENTRY("mizu_poke", mizu_poke, 3),
  MIZU_CALL_ENTRY("mizu_prune_call", mizu_prune_call, 0),
  MIZU_CALL_ENTRY("mizu_preamble_write_call", mizu_preamble_write_call, 6),
  MIZU_CALL_ENTRY("mizu_preamble_validate_call", mizu_preamble_validate_call, 1),
  MIZU_CALL_ENTRY("mizu_park_call", mizu_park_call, 4),
  MIZU_CALL_ENTRY("mizu_unpark_call", mizu_unpark_call, 3),
  MIZU_CALL_ENTRY("mizu_epoch_call", mizu_epoch_call, 2),
  MIZU_CALL_ENTRY("mizu_live_open_call", mizu_live_open_call, 1),
  MIZU_CALL_ENTRY("mizu_live_try_call", mizu_live_try_call, 1),
  MIZU_CALL_ENTRY("mizu_live_close_call", mizu_live_close_call, 1),
  MIZU_CALL_ENTRY("mizu_live_dir_call", mizu_live_dir_call, 0),
  MIZU_CALL_ENTRY("mizu_death_watch_call", mizu_death_watch_call, 4),
  MIZU_CALL_ENTRY("mizu_death_fired_call", mizu_death_fired_call, 1),
  MIZU_CALL_ENTRY("mizu_death_stop_call", mizu_death_stop_call, 1),
  MIZU_CALL_ENTRY("mizu_channel_create", mizu_channel_create_call, 5),
  MIZU_CALL_ENTRY("mizu_channel_suffix", mizu_channel_suffix, 1),
  MIZU_CALL_ENTRY("mizu_channel_ready_wait", mizu_channel_ready_wait_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_destroy", mizu_channel_destroy_call, 1),
  MIZU_CALL_ENTRY("mizu_channel_attach", mizu_channel_attach_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_ready_set", mizu_channel_ready_set_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_send", mizu_channel_send_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_send_error", mizu_channel_send_error_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_send_batch", mizu_channel_send_batch_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_recv", mizu_channel_recv_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_recv_batch", mizu_channel_recv_batch_call, 3),
  MIZU_CALL_ENTRY("mizu_channel_recv_notify", mizu_channel_recv_notify, 1),
  MIZU_CALL_ENTRY("mizu_channel_recv_batch_notify", mizu_channel_recv_batch_notify, 2),
  MIZU_CALL_ENTRY("mizu_channel_close", mizu_channel_close_call, 2),
  MIZU_CALL_ENTRY("mizu_channel_close_signal", mizu_channel_close_signal_call, 1),
  MIZU_CALL_ENTRY("mizu_channel_alive", mizu_channel_alive_call, 1),
  MIZU_CALL_ENTRY("mizu_channel_keep_out", mizu_channel_keep_out_call, 1),
  MIZU_CALL_ENTRY("mizu_channel_stat", mizu_channel_stat, 1),
  MIZU_CALL_ENTRY("mizu_sentinel_check", mizu_sentinel_check, 1),
  MIZU_CALL_ENTRY("mizu_decline_check", mizu_decline_check, 1),
  MIZU_CALL_ENTRY("mizu_now_call", mizu_now_call, 0),
  MIZU_CALL_ENTRY("mizu_pool_create", mizu_pool_create_call, 6),
  MIZU_CALL_ENTRY("mizu_pool_suffix", mizu_pool_suffix, 1),
  MIZU_CALL_ENTRY("mizu_pool_ready_wait", mizu_pool_ready_wait_call, 3),
  MIZU_CALL_ENTRY("mizu_pool_destroy", mizu_pool_destroy_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_worker_join", mizu_pool_worker_join_call, 3),
  MIZU_CALL_ENTRY("mizu_pool_leave", mizu_pool_leave_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_lame_duck", mizu_pool_lame_duck_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_retire", mizu_pool_retire_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_attach_call", mizu_pool_attach_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_submit", mizu_pool_submit_call, 4),
  MIZU_CALL_ENTRY("mizu_pool_submit_batch", mizu_pool_submit_batch_call, 5),
  MIZU_CALL_ENTRY("mizu_pool_submit_expr", mizu_pool_submit_expr, 5),
  MIZU_CALL_ENTRY("mizu_pool_submit_spec", mizu_pool_submit_spec, 4),
  MIZU_CALL_ENTRY("mizu_pool_ident", mizu_pool_ident_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_submit_try", mizu_pool_submit_try, 4),
  MIZU_CALL_ENTRY("mizu_pool_submit_map_runner", mizu_pool_submit_map_runner, 6),
  MIZU_CALL_ENTRY("mizu_pool_step", mizu_pool_step_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_run", mizu_pool_run, 2),
  MIZU_CALL_ENTRY("mizu_pool_run_outcome", mizu_pool_run_outcome, 2),
  MIZU_CALL_ENTRY("mizu_pool_set_eval", mizu_pool_set_eval, 1),
  MIZU_CALL_ENTRY("mizu_current_pool_call", mizu_current_pool_call, 0),
  MIZU_CALL_ENTRY("mizu_pool_set_trace", mizu_pool_set_trace_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_deque_pull", mizu_pool_deque_pull_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_exec_fail", mizu_pool_exec_fail_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_dump_call", mizu_pool_dump_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_collect", mizu_pool_collect_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_collect_try", mizu_pool_collect_try, 2),
  MIZU_CALL_ENTRY("mizu_pool_collect_settle", mizu_pool_collect_settle, 1),
  MIZU_CALL_ENTRY("mizu_pool_collect_any", mizu_pool_collect_any_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_collect_all", mizu_pool_collect_all_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_cancel", mizu_pool_cancel_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_task_state", mizu_pool_task_state_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_stop_call", mizu_pool_stop_call, 2),
  MIZU_CALL_ENTRY("mizu_pool_info_call", mizu_pool_info_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_stats_call", mizu_pool_stats_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_map_caps", mizu_pool_map_caps_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_map_cache", mizu_pool_map_cache, 1),
  MIZU_CALL_ENTRY("mizu_pool_map_track", mizu_pool_map_track, 2),
  MIZU_CALL_ENTRY("mizu_pool_signals", mizu_pool_signals_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_help_once", mizu_pool_help_once_call, 1),
  MIZU_CALL_ENTRY("mizu_chan_notify_peek", mizu_chan_notify_peek, 1),
  MIZU_CALL_ENTRY("mizu_chan_notify_set", mizu_chan_notify_set, 2),
  MIZU_CALL_ENTRY("mizu_pool_notify_peek", mizu_pool_notify_peek, 1),
  MIZU_CALL_ENTRY("mizu_pool_notify_set", mizu_pool_notify_set, 2),
  MIZU_CALL_ENTRY("mizu_task_pool", mizu_task_pool_call, 1),
  MIZU_CALL_ENTRY("mizu_chan_notify_arm", mizu_chan_notify_arm_call, 2),
  MIZU_CALL_ENTRY("mizu_chan_notify_disarm", mizu_chan_notify_disarm_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_notify_enroll", mizu_pool_notify_enroll, 6),
  MIZU_CALL_ENTRY("mizu_pool_notify_scan", mizu_pool_notify_scan, 2),
  MIZU_CALL_ENTRY("mizu_pool_notify_remove", mizu_pool_notify_remove, 2),
  MIZU_CALL_ENTRY("mizu_pool_notify_find", mizu_pool_notify_find, 1),
  MIZU_CALL_ENTRY("mizu_pool_notify_count", mizu_pool_notify_count, 1),
  MIZU_CALL_ENTRY("mizu_pool_notify_flush", mizu_pool_notify_flush, 1),
  MIZU_CALL_ENTRY("mizu_map_eligible", mizu_map_eligible, 1),
  MIZU_CALL_ENTRY("mizu_map_stage", mizu_map_stage, 6),
  MIZU_CALL_ENTRY("mizu_map_stage_range", mizu_map_stage_range, 5),
  MIZU_CALL_ENTRY("mizu_map_open", mizu_map_open, 2),
  MIZU_CALL_ENTRY("mizu_map_desc", mizu_map_desc, 1),
  MIZU_CALL_ENTRY("mizu_map_is_template", mizu_map_is_template, 1),
  MIZU_CALL_ENTRY("mizu_map_n_morsels", mizu_map_n_morsels, 1),
  MIZU_CALL_ENTRY("mizu_map_slice", mizu_map_slice, 3),
  MIZU_CALL_ENTRY("mizu_map_xslice", mizu_map_xslice, 3),
  MIZU_CALL_ENTRY("mizu_map_xlist_slice", mizu_map_xlist_slice, 3),
  MIZU_CALL_ENTRY("mizu_map_write", mizu_map_write, 3),
  MIZU_CALL_ENTRY("mizu_map_gather", mizu_map_gather, 1),
  MIZU_CALL_ENTRY("mizu_map_gather_into", mizu_map_gather_into, 3),
  MIZU_CALL_ENTRY("mizu_map_gather_view", mizu_map_gather_view, 3),
  MIZU_CALL_ENTRY("mizu_map_dim_call", mizu_map_dim_call, 2),
  MIZU_CALL_ENTRY("mizu_map_char_assemble", mizu_map_char_assemble, 2),
  MIZU_CALL_ENTRY("mizu_map_splice", mizu_map_splice, 6),
  MIZU_CALL_ENTRY("mizu_map_vsplice", mizu_map_vsplice, 4),
  MIZU_CALL_ENTRY("mizu_map_splice_ix", mizu_map_splice_ix, 3),
  MIZU_CALL_ENTRY("mizu_map_lost", mizu_map_lost, 2),
  MIZU_CALL_ENTRY("mizu_map_next", mizu_map_next, 6),
  MIZU_CALL_ENTRY("mizu_map_batch", mizu_map_batch, 11),
  MIZU_CALL_ENTRY("mizu_map_abandon", mizu_map_abandon, 2),
  MIZU_CALL_ENTRY("mizu_map_cancel_set", mizu_map_cancel_set, 1),
  MIZU_CALL_ENTRY("mizu_map_close", mizu_map_close, 1),
  MIZU_CALL_ENTRY("mizu_map_cancel_get", mizu_map_cancel_get, 1),
  MIZU_CALL_ENTRY("mizu_map_reset", mizu_map_reset, 1),
  MIZU_CALL_ENTRY("mizu_map_swap_x", mizu_map_swap_x, 2),
  MIZU_CALL_ENTRY("mizu_map_swap_x_range", mizu_map_swap_x_range, 4),
  MIZU_CALL_ENTRY("mizu_map_info", mizu_map_info, 1),
  MIZU_CALL_ENTRY("mizu_map_claim_state", mizu_map_claim_state, 2),
  MIZU_CALL_ENTRY("mizu_map_timeout_call", mizu_map_timeout_call, 0),
  MIZU_CALL_ENTRY("mizu_map_rng_base", mizu_map_rng_base, 1),
  MIZU_CALL_ENTRY("mizu_map_rng_seek", mizu_map_rng_seek, 2),
  MIZU_CALL_ENTRY("mizu_map_rng_install", mizu_map_rng_install, 1),
  MIZU_CALL_ENTRY("mizu_strip_srcref", mizu_strip_srcref, 1),
  MIZU_CALL_ENTRY("mizu_view_align64", mizu_view_align64_call, 1),
  MIZU_CALL_ENTRY("mizu_zc_view_check", mizu_zc_view_check_call, 1),
  MIZU_CALL_ENTRY("mizu_zc_refcount", mizu_zc_refcount_call, 1),
  MIZU_CALL_ENTRY("mizu_zc_view_name", mizu_zc_view_name_call, 1),
  MIZU_CALL_ENTRY("mizu_zc_armed_bytes", mizu_zc_armed_bytes_call, 0),
  MIZU_CALL_ENTRY("mizu_zc_gc_boundary_set", mizu_zc_gc_boundary_set_call, 1),
  MIZU_CALL_ENTRY("mizu_pool_zc_info", mizu_pool_zc_info, 1),
  MIZU_CALL_ENTRY("mizu_arrow_stream_alloc", mizu_arrow_stream_alloc, 0),
  MIZU_CALL_ENTRY("mizu_arrow_export", mizu_arrow_export_call, 3),
  MIZU_CALL_ENTRY("mizu_tensor_info", mizu_tensor_info_call, 1),
  MIZU_CALL_ENTRY("mizu_tensor_bytes", mizu_tensor_bytes_call, 1),
  MIZU_CALL_ENTRY("mizu_tensor_export", mizu_tensor_export_call, 1),
  MIZU_CALL_ENTRY("mizu_tensor_keep", mizu_tensor_keep_call, 3),
#ifdef MIZU_TEST_HOOKS
  MIZU_CALL_ENTRY("mizu_test_notify_longjmp", mizu_test_notify_longjmp, 1),
  MIZU_CALL_ENTRY("mizu_test_notify_endpoint_failure_set", mizu_test_notify_endpoint_failure_set, 1),
  MIZU_CALL_ENTRY("mizu_test_pool_notify_state", mizu_test_pool_notify_state, 1),
  MIZU_CALL_ENTRY("mizu_test_pool_notify_conflict_path", mizu_test_pool_notify_conflict_path, 1),
  MIZU_CALL_ENTRY("mizu_codec_read_task_call", mizu_codec_read_task_call, 1),
  MIZU_CALL_ENTRY("mizu_codec_read_task_alloc_call", mizu_codec_read_task_alloc_call, 1),
  MIZU_CALL_ENTRY("mizu_test_view_walk_empty_path", mizu_test_view_walk_empty_path, 1),
  MIZU_CALL_ENTRY("mizu_test_view_path_entry_empty", mizu_test_view_path_entry_empty, 1),
  MIZU_CALL_ENTRY("mizu_test_serialize_write", mizu_test_serialize_write, 2),
  MIZU_CALL_ENTRY("mizu_test_layout_write", mizu_test_layout_write, 3),
  MIZU_CALL_ENTRY("mizu_test_layout_write_staged", mizu_test_layout_write_staged, 3),
  MIZU_CALL_ENTRY("mizu_test_layout_size", mizu_test_layout_size, 2),
  MIZU_CALL_ENTRY("mizu_test_write_bytes", mizu_test_write_bytes, 1),
  MIZU_CALL_ENTRY("mizu_test_view_fault", mizu_test_view_fault, 1),
  MIZU_CALL_ENTRY("mizu_test_view_create", mizu_test_view_create, 2),
  MIZU_CALL_ENTRY("mizu_test_weakref", mizu_test_weakref, 2),
  MIZU_CALL_ENTRY("mizu_test_view_name", mizu_test_view_name, 1),
  MIZU_CALL_ENTRY("mizu_test_view_attrs_match", mizu_test_view_attrs_match, 2),
  MIZU_CALL_ENTRY("mizu_test_view_table_state", mizu_test_view_table_state, 1),
  MIZU_CALL_ENTRY("mizu_test_view_persistent_name", mizu_test_view_persistent_name, 2),
  MIZU_CALL_ENTRY("mizu_test_view_region_alive", mizu_test_view_region_alive, 1),
  MIZU_CALL_ENTRY("mizu_test_view_geometry", mizu_test_view_geometry, 0),
#ifndef _WIN32
  MIZU_CALL_ENTRY("mizu_test_mapping_hold", mizu_test_mapping_hold, 1),
  MIZU_CALL_ENTRY("mizu_test_mapping_drop", mizu_test_mapping_drop, 0),
  MIZU_CALL_ENTRY("mizu_test_array_release_offthread", mizu_test_array_release_offthread, 1),
#endif
  MIZU_CALL_ENTRY("mizu_test_view_cache_anchor", mizu_test_view_cache_anchor, 1),
  MIZU_CALL_ENTRY("mizu_test_nil_pin", mizu_test_nil_pin, 1),
  MIZU_CALL_ENTRY("mizu_test_batch_anchor", mizu_test_batch_anchor, 2),
  MIZU_CALL_ENTRY("mizu_test_map_gather", mizu_test_map_gather, 5),
  MIZU_CALL_ENTRY("mizu_test_interop_fault", mizu_test_interop_fault, 1),
  MIZU_CALL_ENTRY("mizu_test_interop_hits", mizu_test_interop_hits, 1),
  MIZU_CALL_ENTRY("mizu_test_interop_exec_runner", mizu_test_interop_exec_runner, 1),
  MIZU_CALL_ENTRY("mizu_test_interop_fill", mizu_test_interop_fill, 3),
  MIZU_CALL_ENTRY("mizu_test_interop_geometry", mizu_test_interop_geometry, 2),
  MIZU_CALL_ENTRY("mizu_test_interop_account", mizu_test_interop_account, 2),
  MIZU_CALL_ENTRY("mizu_test_stage_bytes_fail", mizu_test_stage_bytes_fail, 1),
  MIZU_CALL_ENTRY("mizu_test_cancel_result", mizu_test_cancel_result, 1),
  MIZU_CALL_ENTRY("mizu_test_rk_fail", mizu_test_rk_fail, 1),
  MIZU_CALL_ENTRY("mizu_test_read_mutation", mizu_test_read_mutation, 1),
#endif
  {NULL, NULL, 0}
};

SEXP mizu_precious;

static void mizu_priv_init(void) {
  mizu_precious = Rf_allocVector(VECSXP, MIZU_PRIV_MAX);
  R_PreserveObject(mizu_precious);
}

void R_init_mizu(DllInfo *dll) {
  R_registerRoutines(dll, NULL, CallEntries, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);
  R_forceSymbols(dll, TRUE);
  mizu_priv_init();
  mizu_cond_init();
  mizu_wrap_init();
  mizu_payload_init();
  mizu_entity_init();
  mizu_live_init();
  mizu_channel_init();
  mizu_pool_init();
  mizu_notify_init();
  mizu_map_init();
  mizu_zc_init();
  mizu_interop_init();
  mizu_tensor_init();
  mizu_view_set_persist_check(mizu_persist_check);
  SEXP wraps = PROTECT(Rf_allocVector(VECSXP, MIZU_VIEW_CACHE_MAX));
  mizu_priv_set(MIZU_PRIV_VIEW_WRAPS, wraps);
  mizu_view_altrep_init(dll, wraps);
  UNPROTECT(1);
}

/* No R_unload_mizu, by design. A forced unload is safe only once every
   native-backed object is finalized, and then nothing is left to tear down:
   the core joins its own listener thread at dlclose where the image really
   unmaps. Where the image stays mapped (macOS, musl) surviving handles keep
   working, and a teardown here would stop their watches and release the
   singletons under them. */
