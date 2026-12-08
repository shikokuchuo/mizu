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
  MIZU_CONST_INT(MIZU_CAP_MIZS),
  MIZU_CONST_INT(MIZU_CAP_ATTRS),
  MIZU_CONST_INT(MIZU_CAP_MIZL),
  MIZU_CONST_INT(MIZU_CAP_TASKREF),
  MIZU_CONST_INT(MIZU_CAP_MIZL_REF),
  MIZU_CONST_INT(MIZU_CAP_MIZL_TSN),
  MIZU_CONST_INT(MIZU_CAP_MIZL_U64V),
  MIZU_CONST_INT(MIZU_CAP_LABELED),
  MIZU_CONST_INT(MIZU_CAP_ORDERED),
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

static const R_CallMethodDef CallEntries[] = {
  {"mizu_onload_probe",           (DL_FUNC) &mizu_onload_probe,              0},
  {"mizu_tune_malloc",            (DL_FUNC) &mizu_tune_malloc,               0},
  {"mizu_constants",              (DL_FUNC) &mizu_constants,                 0},
  {"mizu_bounded_call",           (DL_FUNC) &mizu_bounded_call,              2},
  {"mizu_unserialize_call",       (DL_FUNC) &mizu_unserialize_call,          1},
  {"mizu_codec_write_call",       (DL_FUNC) &mizu_codec_write_call,          1},
  {"mizu_interop_write_call",     (DL_FUNC) &mizu_interop_write_call,        1},
  {"mizu_interop_read_call",      (DL_FUNC) &mizu_interop_read_call,         1},
  {"mizu_interop_write_err_call", (DL_FUNC) &mizu_interop_write_err_call,    2},
  {"mizu_interop_write_task_call", (DL_FUNC) &mizu_interop_write_task_call,  4},
  {"mizu_interop_map_desc_call",  (DL_FUNC) &mizu_interop_map_desc_call,     3},
  {"mizu_interop_runner_call",    (DL_FUNC) &mizu_interop_runner_call,       6},
  {"mizu_interop_read_task_call", (DL_FUNC) &mizu_interop_read_task_call,    1},
  {"mizu_stream_read_call",       (DL_FUNC) &mizu_stream_read_call,          1},
  {"mizu_codec_read_call",        (DL_FUNC) &mizu_codec_read_call,           1},
  {"mizu_codec_cycle_call",       (DL_FUNC) &mizu_codec_cycle_call,          0},
  {"mizu_region_create",          (DL_FUNC) &mizu_region_create,             1},
  {"mizu_region_open",            (DL_FUNC) &mizu_region_open,               2},
  {"mizu_region_name",            (DL_FUNC) &mizu_region_name,               1},
  {"mizu_region_size",            (DL_FUNC) &mizu_region_size,               1},
  {"mizu_peek",                   (DL_FUNC) &mizu_peek,                      3},
  {"mizu_poke",                   (DL_FUNC) &mizu_poke,                      3},
  {"mizu_prune_call",             (DL_FUNC) &mizu_prune_call,                0},
  {"mizu_preamble_write_call",    (DL_FUNC) &mizu_preamble_write_call,       6},
  {"mizu_preamble_validate_call", (DL_FUNC) &mizu_preamble_validate_call,    1},
  {"mizu_park_call",              (DL_FUNC) &mizu_park_call,                 4},
  {"mizu_unpark_call",            (DL_FUNC) &mizu_unpark_call,               3},
  {"mizu_epoch_call",             (DL_FUNC) &mizu_epoch_call,                2},
  {"mizu_live_open_call",         (DL_FUNC) &mizu_live_open_call,            1},
  {"mizu_live_try_call",          (DL_FUNC) &mizu_live_try_call,             1},
  {"mizu_live_close_call",        (DL_FUNC) &mizu_live_close_call,           1},
  {"mizu_live_dir_call",          (DL_FUNC) &mizu_live_dir_call,             0},
  {"mizu_death_watch_call",       (DL_FUNC) &mizu_death_watch_call,          4},
  {"mizu_death_fired_call",       (DL_FUNC) &mizu_death_fired_call,          1},
  {"mizu_death_stop_call",        (DL_FUNC) &mizu_death_stop_call,           1},
  {"mizu_channel_create",         (DL_FUNC) &mizu_channel_create_call,       5},
  {"mizu_channel_suffix",         (DL_FUNC) &mizu_channel_suffix,            1},
  {"mizu_channel_ready_wait",     (DL_FUNC) &mizu_channel_ready_wait_call,   2},
  {"mizu_channel_destroy",        (DL_FUNC) &mizu_channel_destroy_call,      1},
  {"mizu_channel_attach",         (DL_FUNC) &mizu_channel_attach_call,       2},
  {"mizu_channel_ready_set",      (DL_FUNC) &mizu_channel_ready_set_call,    2},
  {"mizu_channel_send",           (DL_FUNC) &mizu_channel_send_call,         2},
  {"mizu_channel_send_error",     (DL_FUNC) &mizu_channel_send_error_call,   2},
  {"mizu_channel_send_batch",     (DL_FUNC) &mizu_channel_send_batch_call,   2},
  {"mizu_channel_recv",           (DL_FUNC) &mizu_channel_recv_call,         2},
  {"mizu_channel_recv_batch",     (DL_FUNC) &mizu_channel_recv_batch_call,   3},
  {"mizu_channel_recv_notify",    (DL_FUNC) &mizu_channel_recv_notify,       1},
  {"mizu_channel_recv_batch_notify", (DL_FUNC) &mizu_channel_recv_batch_notify, 2},
  {"mizu_channel_close",          (DL_FUNC) &mizu_channel_close_call,        2},
  {"mizu_channel_close_signal",   (DL_FUNC) &mizu_channel_close_signal_call, 1},
  {"mizu_channel_alive",          (DL_FUNC) &mizu_channel_alive_call,        1},
  {"mizu_channel_keep_out",       (DL_FUNC) &mizu_channel_keep_out_call,   1},
  {"mizu_channel_stat",           (DL_FUNC) &mizu_channel_stat,              1},
  {"mizu_sentinel_check",         (DL_FUNC) &mizu_sentinel_check,            1},
  {"mizu_decline_check",          (DL_FUNC) &mizu_decline_check,             1},
  {"mizu_now_call",               (DL_FUNC) &mizu_now_call,                  0},
  {"mizu_pool_create",            (DL_FUNC) &mizu_pool_create_call,          6},
  {"mizu_pool_suffix",            (DL_FUNC) &mizu_pool_suffix,               1},
  {"mizu_pool_ready_wait",        (DL_FUNC) &mizu_pool_ready_wait_call,      3},
  {"mizu_pool_destroy",           (DL_FUNC) &mizu_pool_destroy_call,         1},
  {"mizu_pool_worker_join",       (DL_FUNC) &mizu_pool_worker_join_call,     3},
  {"mizu_pool_leave",             (DL_FUNC) &mizu_pool_leave_call,           1},
  {"mizu_pool_lame_duck",         (DL_FUNC) &mizu_pool_lame_duck_call,       1},
  {"mizu_pool_retire",            (DL_FUNC) &mizu_pool_retire_call,          2},
  {"mizu_pool_attach_call",       (DL_FUNC) &mizu_pool_attach_call,          1},
  {"mizu_pool_submit",            (DL_FUNC) &mizu_pool_submit_call,          4},
  {"mizu_pool_submit_batch",      (DL_FUNC) &mizu_pool_submit_batch_call,    5},
  {"mizu_pool_submit_expr",       (DL_FUNC) &mizu_pool_submit_expr,          5},
  {"mizu_pool_submit_spec",       (DL_FUNC) &mizu_pool_submit_spec,          4},
  {"mizu_pool_ident",             (DL_FUNC) &mizu_pool_ident_call,           1},
  {"mizu_pool_submit_try",        (DL_FUNC) &mizu_pool_submit_try,           4},
  {"mizu_pool_submit_map_runner", (DL_FUNC) &mizu_pool_submit_map_runner,    6},
  {"mizu_pool_step",              (DL_FUNC) &mizu_pool_step_call,            2},
  {"mizu_pool_run",               (DL_FUNC) &mizu_pool_run,                  2},
  {"mizu_pool_run_outcome",       (DL_FUNC) &mizu_pool_run_outcome,          2},
  {"mizu_pool_set_eval",          (DL_FUNC) &mizu_pool_set_eval,             1},
  {"mizu_current_pool_call",      (DL_FUNC) &mizu_current_pool_call,         0},
  {"mizu_pool_set_trace",         (DL_FUNC) &mizu_pool_set_trace_call,       2},
  {"mizu_pool_deque_pull",        (DL_FUNC) &mizu_pool_deque_pull_call,      2},
  {"mizu_pool_exec_fail",         (DL_FUNC) &mizu_pool_exec_fail_call,       2},
  {"mizu_pool_dump_call",         (DL_FUNC) &mizu_pool_dump_call,            1},
  {"mizu_pool_collect",           (DL_FUNC) &mizu_pool_collect_call,         2},
  {"mizu_pool_collect_try",       (DL_FUNC) &mizu_pool_collect_try,          2},
  {"mizu_pool_collect_settle",    (DL_FUNC) &mizu_pool_collect_settle,       1},
  {"mizu_pool_collect_any",       (DL_FUNC) &mizu_pool_collect_any_call,     2},
  {"mizu_pool_collect_all",       (DL_FUNC) &mizu_pool_collect_all_call,     2},
  {"mizu_pool_cancel",            (DL_FUNC) &mizu_pool_cancel_call,          1},
  {"mizu_pool_task_state",        (DL_FUNC) &mizu_pool_task_state_call,      1},
  {"mizu_pool_stop_call",         (DL_FUNC) &mizu_pool_stop_call,            2},
  {"mizu_pool_info_call",       (DL_FUNC) &mizu_pool_info_call,          1},
  {"mizu_pool_stats_call",        (DL_FUNC) &mizu_pool_stats_call,           1},
  {"mizu_pool_map_caps",          (DL_FUNC) &mizu_pool_map_caps_call,        1},
  {"mizu_pool_map_cache",         (DL_FUNC) &mizu_pool_map_cache,            1},
  {"mizu_pool_map_track",         (DL_FUNC) &mizu_pool_map_track,            2},
  {"mizu_pool_signals",           (DL_FUNC) &mizu_pool_signals_call,         1},
  {"mizu_pool_help_once",         (DL_FUNC) &mizu_pool_help_once_call,       1},
  {"mizu_chan_notify_peek",       (DL_FUNC) &mizu_chan_notify_peek,          1},
  {"mizu_chan_notify_set",        (DL_FUNC) &mizu_chan_notify_set,           2},
  {"mizu_pool_notify_peek",       (DL_FUNC) &mizu_pool_notify_peek,          1},
  {"mizu_pool_notify_set",        (DL_FUNC) &mizu_pool_notify_set,           2},
  {"mizu_task_pool",              (DL_FUNC) &mizu_task_pool_call,            1},
  {"mizu_chan_notify_arm",        (DL_FUNC) &mizu_chan_notify_arm_call,      2},
  {"mizu_chan_notify_disarm",     (DL_FUNC) &mizu_chan_notify_disarm_call,   1},
  {"mizu_pool_notify_enroll",     (DL_FUNC) &mizu_pool_notify_enroll,        6},
  {"mizu_pool_notify_scan",       (DL_FUNC) &mizu_pool_notify_scan,          2},
  {"mizu_pool_notify_remove",     (DL_FUNC) &mizu_pool_notify_remove,        2},
  {"mizu_pool_notify_find",       (DL_FUNC) &mizu_pool_notify_find,          1},
  {"mizu_pool_notify_count",      (DL_FUNC) &mizu_pool_notify_count,         1},
  {"mizu_pool_notify_flush",      (DL_FUNC) &mizu_pool_notify_flush,         1},
  {"mizu_map_eligible",           (DL_FUNC) &mizu_map_eligible,              1},
  {"mizu_map_stage",              (DL_FUNC) &mizu_map_stage,                 6},
  {"mizu_map_stage_range",        (DL_FUNC) &mizu_map_stage_range,           5},
  {"mizu_map_open",               (DL_FUNC) &mizu_map_open,                  2},
  {"mizu_map_desc",               (DL_FUNC) &mizu_map_desc,                  1},
  {"mizu_map_is_template",        (DL_FUNC) &mizu_map_is_template,           1},
  {"mizu_map_n_morsels",          (DL_FUNC) &mizu_map_n_morsels,             1},
  {"mizu_map_slice",              (DL_FUNC) &mizu_map_slice,                 3},
  {"mizu_map_xslice",             (DL_FUNC) &mizu_map_xslice,                3},
  {"mizu_map_write",              (DL_FUNC) &mizu_map_write,                 3},
  {"mizu_map_gather",             (DL_FUNC) &mizu_map_gather,                1},
  {"mizu_map_gather_into",        (DL_FUNC) &mizu_map_gather_into,           3},
  {"mizu_map_gather_view",        (DL_FUNC) &mizu_map_gather_view,           3},
  {"mizu_map_dim_call",           (DL_FUNC) &mizu_map_dim_call,              2},
  {"mizu_map_char_assemble",      (DL_FUNC) &mizu_map_char_assemble,         2},
  {"mizu_map_splice",             (DL_FUNC) &mizu_map_splice,                6},
  {"mizu_map_vsplice",            (DL_FUNC) &mizu_map_vsplice,               4},
  {"mizu_map_splice_ix",          (DL_FUNC) &mizu_map_splice_ix,             3},
  {"mizu_map_lost",               (DL_FUNC) &mizu_map_lost,                  2},
  {"mizu_map_next",               (DL_FUNC) &mizu_map_next,                  6},
  {"mizu_map_batch",              (DL_FUNC) &mizu_map_batch,                 11},
  {"mizu_map_abandon",            (DL_FUNC) &mizu_map_abandon,               2},
  {"mizu_map_cancel_set",         (DL_FUNC) &mizu_map_cancel_set,            1},
  {"mizu_map_close",              (DL_FUNC) &mizu_map_close,                 1},
  {"mizu_map_cancel_get",         (DL_FUNC) &mizu_map_cancel_get,            1},
  {"mizu_map_reset",              (DL_FUNC) &mizu_map_reset,                 1},
  {"mizu_map_swap_x",             (DL_FUNC) &mizu_map_swap_x,                2},
  {"mizu_map_info",               (DL_FUNC) &mizu_map_info,                  1},
  {"mizu_map_claim_state",        (DL_FUNC) &mizu_map_claim_state,           2},
  {"mizu_map_timeout_call",       (DL_FUNC) &mizu_map_timeout_call,          0},
  {"mizu_map_rng_base",           (DL_FUNC) &mizu_map_rng_base,              1},
  {"mizu_map_rng_seek",           (DL_FUNC) &mizu_map_rng_seek,              2},
  {"mizu_map_rng_install",        (DL_FUNC) &mizu_map_rng_install,           1},
  {"mizu_strip_srcref",           (DL_FUNC) &mizu_strip_srcref,              1},
  {"mizu_view_align64",           (DL_FUNC) &mizu_view_align64_call,         1},
  {"mizu_zc_view_check",          (DL_FUNC) &mizu_zc_view_check_call,        1},
  {"mizu_zc_refcount",            (DL_FUNC) &mizu_zc_refcount_call,          1},
  {"mizu_zc_view_name",           (DL_FUNC) &mizu_zc_view_name_call,         1},
  {"mizu_zc_armed_bytes",         (DL_FUNC) &mizu_zc_armed_bytes_call,       0},
  {"mizu_zc_gc_boundary_set",     (DL_FUNC) &mizu_zc_gc_boundary_set_call,   1},
  {"mizu_pool_zc_info",           (DL_FUNC) &mizu_pool_zc_info,              1},
  {"mizu_arrow_export",           (DL_FUNC) &mizu_arrow_export_call,         3},
#ifdef MIZU_TEST_HOOKS
  {"mizu_test_notify_longjmp",    (DL_FUNC) &mizu_test_notify_longjmp,       1},
  {"mizu_test_notify_endpoint_failure_set", (DL_FUNC) &mizu_test_notify_endpoint_failure_set, 1},
  {"mizu_test_pool_notify_state", (DL_FUNC) &mizu_test_pool_notify_state,    1},
  {"mizu_test_pool_notify_conflict_path", (DL_FUNC) &mizu_test_pool_notify_conflict_path, 1},
  {"mizu_codec_read_task_call",   (DL_FUNC) &mizu_codec_read_task_call,      1},
  {"mizu_codec_read_task_alloc_call", (DL_FUNC) &mizu_codec_read_task_alloc_call, 1},
  {"mizu_test_view_walk_empty_path", (DL_FUNC) &mizu_test_view_walk_empty_path, 1},
  {"mizu_test_view_path_entry_empty", (DL_FUNC) &mizu_test_view_path_entry_empty, 1},
  {"mizu_test_serialize_write",   (DL_FUNC) &mizu_test_serialize_write,       2},
  {"mizu_test_layout_write",      (DL_FUNC) &mizu_test_layout_write,          3},
  {"mizu_test_layout_write_staged", (DL_FUNC) &mizu_test_layout_write_staged, 3},
  {"mizu_test_layout_size",       (DL_FUNC) &mizu_test_layout_size,           2},
  {"mizu_test_write_bytes",       (DL_FUNC) &mizu_test_write_bytes,           1},
  {"mizu_test_view_fault",        (DL_FUNC) &mizu_test_view_fault,            1},
  {"mizu_test_view_create",       (DL_FUNC) &mizu_test_view_create,           2},
  {"mizu_test_view_region_alive", (DL_FUNC) &mizu_test_view_region_alive,     0},
  {"mizu_test_view_geometry",     (DL_FUNC) &mizu_test_view_geometry,         0},
  {"mizu_test_view_cache_anchor", (DL_FUNC) &mizu_test_view_cache_anchor,     1},
  {"mizu_test_nil_pin",           (DL_FUNC) &mizu_test_nil_pin,                1},
  {"mizu_test_batch_anchor",      (DL_FUNC) &mizu_test_batch_anchor,           2},
  {"mizu_test_map_gather",        (DL_FUNC) &mizu_test_map_gather,             5},
  {"mizu_test_interop_fault",     (DL_FUNC) &mizu_test_interop_fault,         1},
  {"mizu_test_interop_hits",      (DL_FUNC) &mizu_test_interop_hits,          1},
  {"mizu_test_interop_exec_runner", (DL_FUNC) &mizu_test_interop_exec_runner, 1},
  {"mizu_test_interop_fill",      (DL_FUNC) &mizu_test_interop_fill,          3},
  {"mizu_test_interop_geometry",  (DL_FUNC) &mizu_test_interop_geometry,      2},
  {"mizu_test_interop_account",   (DL_FUNC) &mizu_test_interop_account,       2},
  {"mizu_test_stage_bytes_fail",  (DL_FUNC) &mizu_test_stage_bytes_fail,      1},
  {"mizu_test_cancel_result",     (DL_FUNC) &mizu_test_cancel_result,         1},
  {"mizu_test_rk_fail",           (DL_FUNC) &mizu_test_rk_fail,               1},
  {"mizu_test_read_mutation",     (DL_FUNC) &mizu_test_read_mutation,         1},
#endif
  {NULL, NULL, 0}
};

SEXP mizu_precious;

static void mizu_priv_init(void) {
  mizu_precious = Rf_allocVector(VECSXP, MIZU_PRIV_MAX);
  R_PreserveObject(mizu_precious);
}

static void mizu_priv_fini(void) {
  R_ReleaseObject(mizu_precious);
  mizu_precious = R_NilValue;
}

void R_init_mizu(DllInfo *dll) {
  R_registerRoutines(dll, NULL, CallEntries, NULL, NULL);
  /* R resolves R_unload_mizu through the dynamic-symbol gate; forced symbols
     still reject string-based native calls. */
  R_useDynamicSymbols(dll, TRUE);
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
  SEXP wraps = PROTECT(Rf_allocVector(VECSXP, MIZU_VIEW_CACHE_MAX));
  mizu_priv_set(MIZU_PRIV_VIEW_WRAPS, wraps);
  mizu_view_altrep_init(dll, wraps);
  UNPROTECT(1);
}

/* Called by R if the DLL is ever unloaded (the package deliberately has no
   .onUnload — see R/mizu-package.R — so this is dev-tooling territory):
   death-listener teardown, then the singleton releases in reverse init
   order, then the precious root. The ALTREP class registrations stay — R
   has no unregister. */
void R_unload_mizu(DllInfo *dll) {
  /* the notify watches ride the death-listener machinery: stop them first */
  mizu_notify_fini();
  mizu_death_listener_teardown();
  mizu_view_altrep_fini();
  mizu_interop_fini();
  mizu_zc_fini();
  mizu_pool_fini();
  mizu_channel_fini();
  mizu_payload_fini();
  mizu_cond_fini();
  mizu_priv_fini();
}
