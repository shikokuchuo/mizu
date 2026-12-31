#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include "mizu.h"

static SEXP mizu_pool_tag;
static SEXP mizu_task_tag;
static SEXP mizu_sig_tag;
static SEXP mizu_class_pool;
static SEXP mizu_class_task;
static SEXP mizu_cancelled_sym;
static SEXP mizu_pool_map_cap_names;

static void mizu_pool_finalizer(SEXP xp);
static void mizu_task_finalizer(SEXP xp);

void mizu_pool_init(void) {
  mizu_curpool_xp = R_NilValue;
  mizu_pool_tag = Rf_install("mizu_pool");
  mizu_task_tag = Rf_install("mizu_task");
  mizu_sig_tag = Rf_install("mizu_sig");
  mizu_cancelled_sym = Rf_install("mizu_cancelled");
  mizu_class_pool = Rf_mkString("mizu_pool");
  R_PreserveObject(mizu_class_pool);
  mizu_class_task = Rf_mkString("mizu_task");
  R_PreserveObject(mizu_class_task);
  SEXP names = PROTECT(Rf_allocVector(STRSXP, 4));
  SET_STRING_ELT(names, 0, Rf_mkChar("live"));
  SET_STRING_ELT(names, 1, Rf_mkChar("free_rs"));
  SET_STRING_ELT(names, 2, Rf_mkChar("ring"));
  SET_STRING_ELT(names, 3, Rf_mkChar("inline_entry"));
  mizu_pool_map_cap_names = names;
  R_PreserveObject(names);
  UNPROTECT(1);
}

// Handle access -------------------------------------------------------------------

static mizu_r_handle *pool_peek(SEXP xp) {
  return mizu_r_handle_peek(xp, mizu_pool_tag, "pool");
}

static mizu_r_handle *pool_get(SEXP xp) {
  return mizu_r_handle_get(xp, mizu_pool_tag, "pool");
}

static mizu_pool *pool_core(SEXP xp) {
  return (mizu_pool *) pool_get(xp)->core;
}

/* The submit family's unwrap: mizu_pool_stop leaves the controller's core
   handle allocated but released, which the core reports as a closed handle. */
static mizu_r_handle *pool_get_running(SEXP xp) {
  mizu_r_handle *h = pool_get(xp);
  if (h->stopped) mizu_stop("mizu_error_stopped", "mizu: pool stopped");
  return h;
}

static mizu_r_handle *pool_get_worker(SEXP xp) {
  mizu_r_handle *h = pool_get(xp);
  if (h->role != MIZU_ROLE_WORKER)
    Rf_error("mizu: not a worker handle");
  return h;
}

/* exec joins at worker_join (a worker always carries its evaluator hook;
   set_eval arms the env it closes over). */
static void pool_binding(mizu_r_handle *h, mizu_binding *b, int worker) {
  mizu_binding_init(b);
  b->stage = mizu_r_stage_pool;
  b->read = mizu_r_read_pool;
  b->exec = worker ? mizu_r_exec_pool : NULL;
  b->flags = worker ? MIZU_BINDING_EXEC_UNWIND : 0;
  b->check = mizu_r_check;
  b->drop = mizu_r_drop;
  b->sweep = mizu_r_sweep;
  b->ctx = h;
  b->ident = MIZU_R_IDENT;
}

/* Build the extptr around a created/joined/attached core handle: its prot
   chain and finalizer. */
static SEXP pool_wrap(mizu_r_handle *h) {
  SEXP prot = PROTECT(Rf_allocVector(VECSXP, MIZU_POOL_PROT_SIZE));
  SET_VECTOR_ELT(prot, MIZU_POOL_PROT_ZOC,
                 Rf_allocVector(VECSXP, MIZU_OPEN_CACHE_MAX));
  h->zoc.wraps = VECTOR_ELT(prot, MIZU_POOL_PROT_ZOC);
  h->prot = prot;
  h->pin_slot = MIZU_POOL_PROT_PIN;
  h->decline_slot = MIZU_POOL_PROT_DECLINE;
  SEXP xp = PROTECT(R_MakeExternalPtr(h, mizu_pool_tag, prot));
  R_RegisterCFinalizerEx(xp, mizu_pool_finalizer, TRUE);
  Rf_setAttrib(xp, R_ClassSymbol, mizu_class_pool);
  h->xp = xp;      /* the current-pool back-ref (weak: freed together) */
  UNPROTECT(2);
  return xp;
}

static void pool_release(mizu_r_handle *h) {
  if (h->core != NULL) {
    /* the notify record's watch and state refs release ahead of the destroy */
    mizu_r_notify_teardown(h);
    /* the fork guard the verbs carry: a forked child must not destroy the
       parent's pool; abandon releases only its own mapping and heap */
    if (h->self_pid == mizu_self_pid()) {
      /* a controller destroy broadcasts shutdown (no wait); a participant
         releases its slot */
      mizu_pool_destroy((mizu_pool *) h->core);
    } else {
      mizu_pool_abandon((mizu_pool *) h->core);
    }
    h->core = NULL;
  }
  if (mizu_curpool_xp == h->xp) mizu_curpool_xp = R_NilValue;
}

static void mizu_pool_finalizer(SEXP xp) {
  mizu_r_handle *h = (mizu_r_handle *) R_ExternalPtrAddr(xp);
  if (h == NULL) return;
  pool_release(h);
  free(h);
  R_ClearExternalPtr(xp);
}

// Task handles --------------------------------------------------------------------

/* A task handle: the core's 8-byte mizu_task packed into the extptr
   address itself (zero heap traffic per task), the pool extptr as its
   prot. The finalizer doubles as the release for an uncollected task. */
static SEXP mizu_task_wrap(SEXP pool_xp, const mizu_task *t) {
  SEXP txp = PROTECT(R_MakeExternalPtr((void *) (uintptr_t) t->word,
                                       mizu_task_tag, pool_xp));
  R_RegisterCFinalizerEx(txp, mizu_task_finalizer, TRUE);
  Rf_setAttrib(txp, R_ClassSymbol, mizu_class_task);
  UNPROTECT(1);
  return txp;
}

static void mizu_task_finalizer(SEXP xp) {
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  if (word == 0) return;
  SEXP pool_xp = R_ExternalPtrProtected(xp);
  mizu_r_handle *h = TYPEOF(pool_xp) == EXTPTRSXP ?
    (mizu_r_handle *) R_ExternalPtrAddr(pool_xp) : NULL;
  if (h != NULL && h->cancelled_tasks > 0 &&
      Rf_getAttrib(xp, mizu_cancelled_sym) != R_NilValue)
    h->cancelled_tasks--;
  /* the finalizer release: cancels a pending task, frees a terminal one —
     advisory and total (every edge folds to 0), so safe for a stale
     handle, a released pool, or a forked child (guarded) alike */
  if (h != NULL && h->core != NULL && h->self_pid == mizu_self_pid()) {
    mizu_task t = { (uint64_t) word };
    mizu_pool_task_release((mizu_pool *) h->core, &t);
  }
  R_ClearExternalPtr(xp);
}

/* Errors on a foreign or finalized handle; the core detects a stale
   (collected/invalidated) sequence. */
static mizu_task task_get(SEXP xp, mizu_r_handle **h_out) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_task_tag)
    Rf_error("mizu: not a task handle");
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  if (word == 0) Rf_error("mizu: task handle is closed");
  mizu_r_handle *h = pool_get(R_ExternalPtrProtected(xp));
  *h_out = h;
  mizu_task t = { (uint64_t) word };
  return t;
}

/* The worker frees a cancelled slot when it skips or finishes the task, and
   the core then reads the handle as collected: the cancel outcome has to be
   remembered here. A stopped pool's tasks are cancelled alike. */
int mizu_r_task_cancelled(const mizu_r_handle *h, SEXP xp) {
  return h->stopped ||
    (h->cancelled_tasks > 0 &&
     Rf_getAttrib(xp, mizu_cancelled_sym) != R_NilValue);
}

static R_xlen_t tasks_first_cancelled(const mizu_r_handle *h, SEXP tasks) {
  const R_xlen_t n = XLENGTH(tasks);
  if (!h->stopped && h->cancelled_tasks == 0) return n;
  for (R_xlen_t i = 0; i < n; i++)
    if (mizu_r_task_cancelled(h, VECTOR_ELT(tasks, i))) return i;
  return n;
}

NORET static void pool_raise_cancelled(R_xlen_t i) {
  SEXP cond = PROTECT(mizu_cond_make("mizu_error_cancelled",
                                     MIZU_R_MSG_CANCELLED));
  cond = PROTECT(mizu_cond_set_index(cond, (int) i + 1));
  mizu_cond_signal(cond);
  UNPROTECT(2);                  /* unreachable: mizu_cond_signal is NORET */
}

// Small helpers -------------------------------------------------------------------

/* Build a pool verb's MIZU_ERR as a classed condition with the handle's
   recorded message (the core's messages are the R contract's). Returns it
   UNPROTECTED — the caller PROTECTs at the call site (nothing allocates
   between). */
static SEXP pool_cond(mizu_pool *p) {
  mizu_errcat cat = mizu_pool_errcat(p);
  const char *msg = mizu_pool_error(p);
  switch (cat) {
  case MIZU_ERRCAT_STOPPED:
    return mizu_cond_make("mizu_error_stopped", "mizu: %s", msg);
  case MIZU_ERRCAT_EXHAUSTED:
    return mizu_cond_make("mizu_error_slots_exhausted", "mizu: %s", msg);
  default:
    return mizu_cond_make("mizu_error", "mizu: %s", msg);
  }
}

NORET static void pool_raise(mizu_pool *p) {
  SEXP cond = PROTECT(pool_cond(p));
  mizu_cond_signal(cond);
  UNPROTECT(1);                  /* unreachable: mizu_cond_signal is NORET */
}

/* The collect verbs' decline discipline (the channel recv's shape): the
   read hook's containment stashes the condition it caught on the handle's
   decline slot; on MIZU_ERR signal it in place of the core's generic
   read-failure record ("payload read failed" et al). */
NORET static void pool_collect_raise(mizu_r_handle *h, mizu_pool *p) {
  SEXP decline = VECTOR_ELT(h->prot, h->decline_slot);
  if (decline != R_NilValue) mizu_cond_signal(decline);   /* no return */
  pool_raise(p);
}

SEXP mizu_r_pool_collect_cond(mizu_r_handle *h, mizu_pool *p) {
  SEXP decline = VECTOR_ELT(h->prot, h->decline_slot);
  return decline != R_NilValue ? decline : pool_cond(p);
}

// Create (controller) ---------------------------------------------------------------

_Static_assert(MIZU_POOL_SLOT_MIN - sizeof(mizu_rs_hdr) >= MIZU_NAME_MAX,
               "the smallest result-slot budget holds a region name");

SEXP mizu_pool_create_call(SEXP maxw_sexp, SEXP maxs_sexp, SEXP inj_sexp,
                      SEXP deque_sexp, SEXP rslots_sexp, SEXP slot_sexp) {
  uint64_t maxw = (uint64_t) mizu_r_size_arg(maxw_sexp, "max_workers");
  uint64_t maxs = (uint64_t) mizu_r_size_arg(maxs_sexp, "max_submitters");
  uint64_t inj_cap = (uint64_t) mizu_r_size_arg(inj_sexp, "injection_cap");
  uint64_t deque_cap = (uint64_t) mizu_r_size_arg(deque_sexp, "per_worker_cap");
  uint64_t rslots = (uint64_t) mizu_r_size_arg(rslots_sexp, "result_slots");
  uint64_t slot = (uint64_t) mizu_r_size_arg(slot_sexp, "slot_size");
  if (maxw < 1 || maxw > MIZU_MAX_WORKERS)
    Rf_error("mizu: max_workers must be between 1 and %d", MIZU_MAX_WORKERS);
  if (maxs < 1 || maxs > MIZU_MAX_SUBMITTERS)
    Rf_error("mizu: max_submitters must be between 1 and %d",
             MIZU_MAX_SUBMITTERS);
  if (!mizu_r_pow2(inj_cap) || inj_cap < 2 || inj_cap > (1u << 24))
    Rf_error("mizu: injection_cap must be a power of two between 2 and 2^24");
  if (!mizu_r_pow2(deque_cap) || deque_cap < 2 || deque_cap > (1u << 24))
    Rf_error("mizu: per_worker_cap must be a power of two between 2 and 2^24");
  /* floor 128: a result slot's inline budget (slot - 40) must hold a
     region name (up to 27 bytes on Windows) for an SHM_RAW spill */
  if (!mizu_r_pow2(slot) || slot < MIZU_POOL_SLOT_MIN || slot > (1u << 20))
    Rf_error("mizu: slot_size must be a power of two between 128 and 2^20");
  if (rslots < maxs || rslots > MIZU_RS_SLOTS_MAX)
    Rf_error("mizu: result_slots must be between max_submitters and 2^24");
  rslots = (rslots + maxs - 1) / maxs * maxs;   /* per-submitter partition */

  mizu_r_handle *h = calloc(1, sizeof(*h));
  if (h == NULL) Rf_error("mizu: allocation failure");
  mizu_pool_opts opts;
  mizu_pool_opts_init(&opts);
  opts.max_workers = (uint32_t) maxw;
  opts.max_submitters = (uint32_t) maxs;
  opts.injection_cap = (uint32_t) inj_cap;
  opts.per_worker_cap = (uint32_t) deque_cap;
  opts.result_slots = (uint32_t) rslots;
  opts.slot_size = (uint32_t) slot;
  mizu_binding b;
  pool_binding(h, &b, 0);

  mizu_pool *p;
  if (mizu_pool_create(&p, &opts, &b) != MIZU_OK) {
    free(h);
    mizu_r_raise_tls();
  }
  h->core = (mizu_handle *) p;
  h->self_pid = mizu_self_pid();
  h->role = MIZU_ROLE_CONTROLLER;
  return pool_wrap(h);
}

SEXP mizu_pool_suffix(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  char buf[64];
  /* a released pool records thread-locally (its own record is gone) */
  if (mizu_pool_token(p, buf, sizeof(buf)) != MIZU_OK)
    mizu_r_raise_tls();
  return Rf_mkString(buf);
}

/* The pool's worker identity word, cached on the handle: the word never
   resets once a worker has joined, so a nonzero cache is final, and a
   zero one is re-read (an attach can race ahead of the first join). */
static uint64_t pool_word(mizu_r_handle *h) {
  if (h->worker_ident == 0)
    h->worker_ident = mizu_pool_worker_ident((mizu_pool *) h->core);
  return h->worker_ident;
}

SEXP mizu_pool_ready_wait_call(SEXP xp, SEXP slots_sexp, SEXP timeout) {
  mizu_r_handle *h = pool_get(xp);
  if (h->role != MIZU_ROLE_CONTROLLER)
    Rf_error("mizu: only the controller can wait for workers");
  mizu_pool *p = (mizu_pool *) h->core;
  if (TYPEOF(slots_sexp) != INTSXP)
    Rf_error("mizu: expected worker slot indices");
  R_xlen_t n = XLENGTH(slots_sexp);
  uint32_t *slots = (uint32_t *) R_alloc(n, sizeof(uint32_t));
  for (R_xlen_t i = 0; i < n; i++)
    slots[i] = (uint32_t) INTEGER(slots_sexp)[i];
  mizu_status st = mizu_pool_ready_wait(p, slots, (size_t) n,
                                      mizu_timeout_ms(mizu_r_timeout_arg(timeout)));
  if (st == MIZU_ERR) pool_raise(p);
  if (st == MIZU_OK) (void) pool_word(h);
  return Rf_ScalarLogical(st == MIZU_OK);
}

SEXP mizu_pool_retire_call(SEXP xp, SEXP slot_sexp) {
  mizu_r_handle *h = pool_get(xp);
  if (h->role != MIZU_ROLE_CONTROLLER)
    Rf_error("mizu: only the controller can retire a worker");
  mizu_pool *p = (mizu_pool *) h->core;
  uint32_t slot = (uint32_t) Rf_asInteger(slot_sexp);
  if (mizu_pool_retire(p, slot) != MIZU_OK) pool_raise(p);
  return R_NilValue;
}

SEXP mizu_pool_destroy_call(SEXP xp) {
  mizu_r_handle *h = pool_get(xp);
  if (h->role != MIZU_ROLE_CONTROLLER)
    Rf_error("mizu: only the controller can destroy a pool");
  pool_release(h);
  return R_NilValue;
}

// Worker / submitter join -----------------------------------------------------------

SEXP mizu_pool_worker_join_call(SEXP suffix_sexp, SEXP slot_sexp,
                                SEXP ident_sexp) {
  const char *suffix = mizu_r_suffix_arg(suffix_sexp);
  uint32_t slot = (uint32_t) Rf_asInteger(slot_sexp);
  /* a bad override raises — resolve it ahead of the ctx allocation */
  const uint64_t ident = mizu_r_ident_override(ident_sexp, MIZU_R_IDENT);

  mizu_r_handle *h = calloc(1, sizeof(*h));
  if (h == NULL) Rf_error("mizu: allocation failure");
  mizu_binding b;
  pool_binding(h, &b, 1);
  b.ident = ident;
  mizu_pool *p;
  if (mizu_pool_worker_join(&p, suffix, slot, &b) != MIZU_OK) {
    free(h);
    mizu_r_raise_tls();
  }
  h->core = (mizu_handle *) p;
  h->self_pid = mizu_self_pid();
  h->role = MIZU_ROLE_WORKER;
  (void) pool_word(h);
  return pool_wrap(h);
}

SEXP mizu_pool_attach_call(SEXP suffix_sexp) {
  const char *suffix = mizu_r_suffix_arg(suffix_sexp);

  mizu_r_handle *h = calloc(1, sizeof(*h));
  if (h == NULL) Rf_error("mizu: allocation failure");
  mizu_binding b;
  pool_binding(h, &b, 0);
  mizu_pool *p;
  if (mizu_pool_attach(&p, suffix, &b) != MIZU_OK) {
    free(h);
    mizu_r_raise_tls();
  }
  h->core = (mizu_handle *) p;
  h->self_pid = mizu_self_pid();
  h->role = MIZU_ROLE_SUBMITTER;
  (void) pool_word(h);
  return pool_wrap(h);
}

SEXP mizu_pool_leave_call(SEXP xp) {
  mizu_r_handle *h = pool_peek(xp);
  if (h == NULL) return R_NilValue;
  if (h->role != MIZU_ROLE_WORKER)
    Rf_error("mizu: not a worker handle");
  if (mizu_pool_leave((mizu_pool *) h->core) != MIZU_OK)
    pool_raise((mizu_pool *) h->core);
  return R_NilValue;
}

/* One lame-duck beat for a retired worker anchoring uncollected results:
   TRUE when the anchor may drop (shutdown or owner death ends the linger). */
SEXP mizu_pool_lame_duck_call(SEXP xp) {
  mizu_r_handle *h = pool_peek(xp);
  if (h == NULL) return Rf_ScalarLogical(TRUE);
  return Rf_ScalarLogical(mizu_pool_lame_duck((mizu_pool *) h->core));
}

// Eval / trace registration ---------------------------------------------------------

/* Arms a worker handle for evaluation: a base environment under globalenv(),
   the parent every per-task eval env closes over. The exec hook itself is
   registered at worker_join. The worker's own handle reaches tasks through
   the runtime-owned current-pool global (stage_r.c),
   not a binding here — nothing a task argument or local can shadow. */
SEXP mizu_pool_set_eval(SEXP xp) {
  mizu_r_handle *h = pool_get_worker(xp);
  SEXP base = PROTECT(R_NewEnv(R_GlobalEnv, 0, 0));
  SET_VECTOR_ELT(h->prot, MIZU_POOL_PROT_EVAL, base);
  UNPROTECT(1);
  return R_NilValue;
}

/* The evaluating worker's own pool handle, or NULL off-worker: reads the
   borrowed global the exec hook save/restores around each task eval
   (stage_r.c). Returns an existing SEXP — no allocation, rchk-neutral. */
SEXP mizu_current_pool_call(void) {
  return mizu_curpool_xp;
}

/* Per-handle, per-process trace hook: fn(event, id). NULL removes. */
SEXP mizu_pool_set_trace_call(SEXP xp, SEXP fn) {
  mizu_r_handle *h = pool_get(xp);
  if (fn != R_NilValue && TYPEOF(fn) != CLOSXP)
    Rf_error("mizu: expected a function or NULL");
  SET_VECTOR_ELT(h->prot, MIZU_POOL_PROT_TRACE, fn);
  mizu_pool *p = (mizu_pool *) h->core;
  if (mizu_pool_set_trace(p, fn == R_NilValue ? NULL : mizu_r_trace,
                         fn == R_NilValue ? NULL : (void *) h) != MIZU_OK)
    pool_raise(p);
  return R_NilValue;
}

// Submit -----------------------------------------------------------------------------

static void pool_check_task_args(SEXP args) {
  if (TYPEOF(args) != VECSXP)
    Rf_error("mizu: expected a list of task arguments");
  R_xlen_t n = XLENGTH(args);
  if (n > 0) {
    SEXP names = Rf_getAttrib(args, R_NamesSymbol);
    int bad = TYPEOF(names) != STRSXP || XLENGTH(names) != n;
    for (R_xlen_t i = 0; !bad && i < n; i++) {
      SEXP nm = STRING_ELT(names, i);
      if (nm == NA_STRING || LENGTH(nm) == 0) bad = 1;
    }
    if (bad)
      Rf_error("mizu: all task arguments must be named");
  }
}

/* The shared submit entry. SUBMIT_TRY: ring-full-past-timeout returns the
   mizu_timeout sentinel (unambiguous — success returns an external pointer)
   instead of raising mizu_error_submit_timeout, so the map submit loop
   needs no handler. Fatal outcomes (stopped, slots exhausted) raise in both
   modes. */
static SEXP pool_submit(SEXP xp, SEXP payload, SEXP timeout, int flags,
                        mizu_submit_mode mode) {
  mizu_pool *p = (mizu_pool *) pool_get_running(xp)->core;
  mizu_task t;
  mizu_status st = mizu_pool_submit_flags(p, (void *) payload,
                                       (uint16_t) flags, &t,
                                       mizu_timeout_ms(mizu_r_timeout_arg(timeout)));
  if (st == MIZU_OK) return mizu_task_wrap(xp, &t);
  if (st == MIZU_FULL) {
    if (mode == SUBMIT_TRY) return mizu_sent_timeout;
    mizu_stop("mizu_error_submit_timeout",
             "mizu: submission timed out (injection ring full)");
  }
  pool_raise(p);
}

SEXP mizu_pool_submit_call(SEXP xp, SEXP payload, SEXP timeout, SEXP flags_sexp) {
  return pool_submit(xp, payload, timeout, Rf_asInteger(flags_sexp), SUBMIT_RAISE);
}

/* The map path's entries take the map's one deadline absolute (mizu_now()
   timescale, Inf waits indefinitely) and convert once, at entry, to a
   relative-seconds timeout scalar. Fresh UNPROTECTED. */
static SEXP pool_deadline_arg(SEXP deadline) {
  double d = Rf_asReal(deadline);
  return Rf_ScalarReal(R_FINITE(d) ? d - mizu_now() : R_PosInf);
}

/* The private-frame guard: a pool whose joined workers are not R takes
   spec tasks only — a private frame would reach a worker that cannot
   parse it, and its ERR would publish in a format the submitter cannot
   read. A word of 0 (no worker joined yet) queues unchanged: the
   residual window is accepted. */
static void pool_check_native(mizu_r_handle *h) {
  const uint64_t word = pool_word(h);
  if (mizu_ident_foreign(word))
    Rf_error("mizu: this pool's workers are not R — submit a mizu_call() "
             "spec with mizu_submit_call() instead");
}

SEXP mizu_pool_submit_expr(SEXP xp, SEXP expr, SEXP args, SEXP timeout,
                           SEXP flags_sexp) {
  pool_check_task_args(args);
  pool_check_native(pool_get_running(xp));
  SEXP payload = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(payload, 0, expr);
  SET_VECTOR_ELT(payload, 1, args);
  SEXP out = pool_submit(xp, payload, timeout, Rf_asInteger(flags_sexp), SUBMIT_RAISE);
  UNPROTECT(1);
  return out;
}

/* The name-kind qualifier check, syntax-shaped per worker language and
   run before args staging (a bare name with non-portable args raises
   this error, never the portability one). The check exists because the
   worker's global namespace is the runner module, never the submitter's
   (pickle's importable-reference rule motivates it). An unknown language
   defers to the worker's resolution error stream. */
static int pool_name_qualified(const char *s, uint32_t lang) {
  switch (lang) {
  case MIZU_LANG_R: {
    /* pkg::fn (or pkg:::fn): a non-empty package of name characters and
       a non-empty R name */
    const char *sep = strstr(s, "::");
    if (sep == NULL || sep == s) return 0;
    for (const char *p = s; p < sep; p++)
      if (!isalnum((unsigned char) *p) && *p != '.') return 0;
    const char *fn = sep + 2;
    if (*fn == ':') fn++;
    if (*fn == '\0' || (!isalpha((unsigned char) *fn) && *fn != '.'))
      return 0;
    for (const char *p = fn + 1; *p != '\0'; p++)
      if (!isalnum((unsigned char) *p) && *p != '.' && *p != '_') return 0;
    return 1;
  }
  case MIZU_LANG_PYTHON: {
    /* mod.fn: dot-separated identifiers, at least one dot */
    if (!isalpha((unsigned char) *s) && *s != '_') return 0;
    int dots = 0, start = 0;
    for (const char *p = s + 1; ; p++) {
      if (*p == '.') {
        dots++;
        start = 1;
      } else if (*p == '\0') {
        return dots > 0 && !start;
      } else if (start) {
        if (!isalpha((unsigned char) *p) && *p != '_') return 0;
        start = 0;
      } else if (!isalnum((unsigned char) *p) && *p != '_') {
        return 0;
      }
    }
  }
  default:
    return 1;
  }
}

/* The spec seam's submit scaffolding (mizu_pool_submit_spec,
   mizu_pool_submit_map_runner): the spec rides the handle's spec field —
   the err_cond pattern — which R_ExecWithCleanup clears, not a plain
   clear-on-return: the core's full-ring wait polls the check hook (an
   interrupt longjmps) before the stage runs, and a dangling field would
   mis-frame a later stage whose object landed at that address. */
typedef struct mizu_spec_submit_s {
  mizu_r_handle *h;
  SEXP xp, timeout;
  int flags;
  mizu_submit_mode mode;
  SEXP out;
} mizu_spec_submit;

static SEXP mizu_spec_submit_do(void *data) {
  mizu_spec_submit *c = (mizu_spec_submit *) data;
  SEXP spec = c->h->spec;
  c->out = pool_submit(c->xp, spec, c->timeout, c->flags, c->mode);
  return c->out;
}

static void mizu_spec_submit_clean(void *data) {
  mizu_spec_submit *c = (mizu_spec_submit *) data;
  c->h->spec = NULL;
  c->h->spec_kind = 0;
  c->h->spec_ident = 0;
}

SEXP mizu_pool_submit_spec(SEXP xp, SEXP spec, SEXP timeout,
                           SEXP ident_sexp) {
  mizu_r_handle *h = pool_get_running(xp);
  const uint64_t word = pool_word(h);
  if (word == 0)
    Rf_error("mizu: no worker has joined this pool");
  const uint32_t target = MIZU_IDENT_LANG(word);
  if (!mizu_interop_spec_check(spec))
    Rf_error("mizu: 'spec' must be a mizu_call() specification");
  SEXP code = VECTOR_ELT(spec, MIZU_SPEC_CODE);
  const int kind = INTEGER(VECTOR_ELT(spec, MIZU_SPEC_KIND))[0];
  if (kind == MIZU_IX_TASK_NAME &&
      !pool_name_qualified(CHAR(STRING_ELT(code, 0)), target))
    Rf_error("mizu: a name-kind task needs a qualified name ('pkg::fn' "
             "for R workers, 'mod.fn' for Python workers): '%s'",
             CHAR(STRING_ELT(code, 0)));
  uint64_t ident = mizu_r_ident_override(ident_sexp, MIZU_R_IDENT);
  mizu_spec_submit c = { h, xp, timeout, 0, SUBMIT_RAISE, R_NilValue };
  h->spec = spec;
  h->spec_kind = 0;
  h->spec_ident = ident;
  R_ExecWithCleanup(mizu_spec_submit_do, &c, mizu_spec_submit_clean, &c);
  return c.out;
}

/* The pool's worker identity word as c(lang, caps), or NULL while no
   worker has joined (the map guard and the test suite read it). */
SEXP mizu_pool_ident_call(SEXP xp) {
  const uint64_t word = pool_word(pool_get_running(xp));
  if (word == 0) return R_NilValue;
  SEXP out = PROTECT(Rf_allocVector(INTSXP, 2));
  INTEGER(out)[0] = MIZU_IDENT_LANG(word);
  INTEGER(out)[1] = (int) MIZU_IDENT_CAPS(word);
  UNPROTECT(1);
  return out;
}

SEXP mizu_pool_submit_try(SEXP xp, SEXP payload, SEXP deadline,
                          SEXP flags_sexp) {
  const int flags = Rf_asInteger(flags_sexp);
  SEXP timeout = PROTECT(pool_deadline_arg(deadline));
  SEXP out = pool_submit(xp, payload, timeout, flags, SUBMIT_TRY);
  UNPROTECT(1);
  return out;
}

/* The spec map's runner submit: the C-built runner spec — (region name,
   ordinal, generation, seed pair | NULL) — rides the spec seam, flagged
   MIZU_ENTRY_RUNNER so a doorbell help beat re-homes it instead of executing
   a join ticket nested. */
SEXP mizu_pool_submit_map_runner(SEXP xp, SEXP name, SEXP ordinal,
                                 SEXP generation, SEXP seed, SEXP deadline) {
  mizu_r_handle *h = pool_get_running(xp);
  if (pool_word(h) == 0)
    Rf_error("mizu: no worker has joined this pool");
  SEXP seed2 = PROTECT(
    mizu_r_runner_validate(name, ordinal, generation, seed, NULL, NULL));
  SEXP spec = PROTECT(Rf_allocVector(VECSXP, 4));
  SET_VECTOR_ELT(spec, 0, name);
  SET_VECTOR_ELT(spec, 1, ordinal);
  SET_VECTOR_ELT(spec, 2, generation);
  SET_VECTOR_ELT(spec, 3, seed2);
  mizu_spec_submit c = { h, xp, PROTECT(pool_deadline_arg(deadline)),
                         MIZU_ENTRY_RUNNER, SUBMIT_TRY, R_NilValue };
  h->spec = spec;
  h->spec_kind = MIZU_IX_TASK_RUNNER;
  h->spec_ident = MIZU_R_IDENT;
  R_ExecWithCleanup(mizu_spec_submit_do, &c, mizu_spec_submit_clean, &c);
  UNPROTECT(3);
  return c.out;
}

/* mizu_submit_batch's entry: one crossing per burst. Each task's wire
   payload is mizu_submit's list(expr, args), staged through a FRESH pair
   per task — the stage pin anchors the pair it is handed, so one reused
   pair would anchor only the last task's expr: a swapped-out expr's
   by-reference views could finalize and sub their regions before the
   worker resolves them. The burst's pairs ride one PROTECTED container.
   Ring-full past timeout returns the handles accepted so far. An error
   after partial acceptance — a fatal core outcome, or a raise mid-burst —
   carries the accepted handles on the condition's `accepted` field, the
   tasks staying valid and collectible; an undecorated unwind (an
   interrupt) releases the prefix instead. */
typedef struct mizu_batch_supply_s {
  SEXP exprs;
  SEXP args;
  SEXP pairs;
} mizu_batch_supply;

static void *mizu_batch_supply_next(void *ctx, size_t i) {
  mizu_batch_supply *s = (mizu_batch_supply *) ctx;
  SEXP pair = Rf_allocVector(VECSXP, 2);
  SET_VECTOR_ELT(s->pairs, (R_xlen_t) i, pair);   /* anchored before use */
  SET_VECTOR_ELT(pair, 0, VECTOR_ELT(s->exprs, (R_xlen_t) i));
  SET_VECTOR_ELT(pair, 1, s->args);
  return pair;
}

/* The batch mode's wide scope (stage_r.c's guard): one verdict-cache
   generation spans the element loop — the elements stay anchored by
   exprs throughout — the cleanup voiding it on the raise path too. */
typedef struct {
  mizu_pool *p;
  SEXP xp;
  mizu_batch_supply *supply;
  size_t n;
  mizu_task *ts;
  size_t done;
  int timeout_ms;
  mizu_status st;
  int finished;
  int wrapped;
} pool_batch_s;

static SEXP pool_batch_run(void *d) {
  pool_batch_s *b = (pool_batch_s *) d;
  b->st = mizu_pool_submit_batch_fn(b->p, mizu_batch_supply_next, b->supply,
                                    b->n, b->ts, &b->done, b->timeout_ms);
  b->finished = 1;
  return R_NilValue;
}

/* The shared raise of both failure paths: the accepted prefix leaves as
   task handles on the condition's `accepted` field (non-empty prefix, list
   condition), `wrapped` recording that ownership passed to them. On the
   unwind path the longjmp skipped the core's closing wake, so the kept
   prefix is owed it here. */
NORET static void pool_batch_raise(pool_batch_s *b, SEXP cond) {
  PROTECT(cond);
  if (b->done == 0 || TYPEOF(cond) != VECSXP) {
    mizu_cond_signal(cond);
    UNPROTECT(1);                  /* unreachable: mizu_cond_signal is NORET */
  }
  SEXP accepted = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) b->done));
  for (size_t i = 0; i < b->done; i++)
    SET_VECTOR_ELT(accepted, (R_xlen_t) i, mizu_task_wrap(b->xp, &b->ts[i]));
  cond = PROTECT(mizu_cond_set_field(cond, "accepted", accepted));
  b->wrapped = 1;
  if (!b->finished) mizu_pool_submit_batch_abandon_wake(b->p, b->done);
  mizu_cond_signal(cond);
  UNPROTECT(3);                    /* unreachable: mizu_cond_signal is NORET */
}

/* The calling handler: it runs while the error is being signalled, ahead
   of the unwind, so ts and the prefix are still live. R pops it for the
   call, so the decorated signal propagates outward. Returning continues
   the original error. */
static SEXP pool_batch_error(SEXP cond, void *d) {
  pool_batch_s *b = (pool_batch_s *) d;
  if (b->done > 0 && TYPEOF(cond) == VECSXP)
    pool_batch_raise(b, cond);
  return R_NilValue;
}

static SEXP pool_batch_run_handled(void *d) {
  return R_withCallingErrorHandler(pool_batch_run, d, pool_batch_error, d);
}

/* The unwind: a raise mid-burst (a trace hook's error, a stage raise, an
   allocation failure) leaves the accepted prefix published and executing.
   The core reports the accepted count per task; the calling handler hands
   the prefix out on the condition, and what escapes undecorated (an
   interrupt, a non-list condition, a failure while decorating) is released
   here — a pending task cancels, a completed slot frees — ahead of the
   batch scope's own cleanup. */
static void pool_batch_cleanup(void *d) {
  pool_batch_s *b = (pool_batch_s *) d;
  if (!b->finished && !b->wrapped)
    for (size_t i = 0; i < b->done; i++)
      (void) mizu_pool_task_release(b->p, &b->ts[i]);
  mizu_stage_batch_clean(NULL);
}

SEXP mizu_pool_submit_batch_call(SEXP xp, SEXP exprs, SEXP args, SEXP timeout,
                            SEXP flags_sexp) {
  if (TYPEOF(exprs) != VECSXP)
    Rf_error("mizu: exprs must be a list of expressions");
  pool_check_task_args(args);
  pool_check_native(pool_get_running(xp));
  mizu_pool *p = pool_core(xp);
  R_xlen_t n = XLENGTH(exprs);
  mizu_batch_supply supply;
  supply.exprs = exprs;
  supply.args = args;
  supply.pairs = PROTECT(Rf_allocVector(VECSXP, n));
  mizu_task *ts = (mizu_task *) R_alloc(n, sizeof(mizu_task));
  pool_batch_s b = { p, xp, &supply, (size_t) n, ts, 0,
                     mizu_timeout_ms(mizu_r_timeout_arg(timeout)), MIZU_OK,
                     0, 0 };
  mizu_stage_batch_begin();
  /* under two tasks a raise leaves no accepted prefix: no handler */
  R_ExecWithCleanup(n < 2 ? pool_batch_run : pool_batch_run_handled, &b,
                    pool_batch_cleanup, &b);
  UNPROTECT(1);
  if (b.st == MIZU_ERR) {
    SEXP cond = PROTECT(pool_cond(p));
    pool_batch_raise(&b, cond);
    UNPROTECT(1);                  /* unreachable: pool_batch_raise is NORET */
  }
  SEXP out = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) b.done));
  for (size_t i = 0; i < b.done; i++)
    SET_VECTOR_ELT(out, (R_xlen_t) i, mizu_task_wrap(xp, &ts[i]));
  UNPROTECT(1);
  return out;
}

// Worker step / run ------------------------------------------------------------------

/* Single-step (the test harness's discipline) and the worker loop. The
   core's loop owns the wait cadence and the interrupt-check cadence (the
   check hook), so run's timeout is vestigial. A task error longjmps out to
   worker_main's tryCatch; an exit code maps to the integer worker_main
   dispatches on; an infrastructure failure raises (run_outcome reads it as
   outside any task eval). */
SEXP mizu_pool_step_call(SEXP xp, SEXP timeout) {
  mizu_r_handle *h = pool_get_worker(xp);
  /* exec joins at worker_join unconditionally, so the refusal keys on the
     eval env set_eval arms — up front, so a claim never outruns a missing
     evaluator */
  if (TYPEOF(VECTOR_ELT(h->prot, MIZU_POOL_PROT_EVAL)) != ENVSXP)
    Rf_error("mizu: no evaluator registered on this worker handle");
  mizu_pool *p = (mizu_pool *) h->core;
  int rc = mizu_pool_step(p, mizu_timeout_ms(mizu_r_timeout_arg(timeout)));
  if (rc == MIZU_STEP_SHUTDOWN && mizu_pool_errcat(p) != MIZU_ERRCAT_NONE)
    pool_raise(p);   /* an exec infrastructure failure, not a real shutdown */
  return Rf_ScalarInteger(rc);
}

SEXP mizu_pool_run(SEXP xp, SEXP timeout) {
  mizu_r_handle *h = pool_get_worker(xp);
  if (TYPEOF(VECTOR_ELT(h->prot, MIZU_POOL_PROT_EVAL)) != ENVSXP)
    Rf_error("mizu: no evaluator registered on this worker handle");
  (void) timeout;
  mizu_pool *p = (mizu_pool *) h->core;
  mizu_worker_exit ex = mizu_pool_worker_run(p);
  switch (ex) {
  case MIZU_EXIT_SHUTDOWN:
  case MIZU_EXIT_OWNER_GONE: return Rf_ScalarInteger(MIZU_RUN_SHUTDOWN);
  case MIZU_EXIT_RETIRED:    return Rf_ScalarInteger(MIZU_RUN_RETIRED);
  case MIZU_EXIT_ERROR:
  default:
    Rf_error("mizu: %s", mizu_pool_error(p));
  }
}

/* worker_main's dispatch on what the run produced: an exit code (INTSXP)
   passes through; a caught condition is this task's ERR result when the
   execution recovery marker is active (mizu_pool_exec_recovery_sink mints
   its sink), else infrastructure failure (1) taking the worker down. */
SEXP mizu_pool_run_outcome(SEXP xp, SEXP cond) {
  mizu_r_handle *h = pool_get_worker(xp);
  if (TYPEOF(cond) == INTSXP)
    return cond;
  /* the eval longjmp skipped the exec hook's restore: outside a task the
     current-pool binding reads NULL (a stepped task re-sets it) */
  mizu_curpool_xp = R_NilValue;
  mizu_result_sink sink;
  if (!mizu_pool_exec_recovery_sink((mizu_pool *) h->core, &sink))
    return Rf_ScalarInteger(MIZU_RUN_FATAL);
  /* the outcome sequence on the unwind path: the flatten emits no
     refs; the argument loans ride the views' ordinary release records */
  mizu_zc_ref_reset();
  const int rc = mizu_r_publish_err(&sink, cond, mizu_curpool_ident);
  mizu_zc_ref_reset();
  return Rf_ScalarInteger(rc < 0 ? MIZU_RUN_FATAL : MIZU_RUN_CONTINUE);
}

/* Test-only: claim up to n injection entries onto this worker's own deque. */
SEXP mizu_pool_deque_pull_call(SEXP xp, SEXP n_sexp) {
  mizu_r_handle *h = pool_get_worker(xp);
  mizu_pool *p = (mizu_pool *) h->core;
  int moved = mizu_pool_deque_pull(p, (uint32_t) Rf_asInteger(n_sexp));
  if (moved < 0) pool_raise(p);
  return Rf_ScalarInteger(moved);
}

/* Test-only: arm/disarm the exec fault flag — 1 fails the next task-frame
   decode as if the payload were corrupt (the decode-failure-is-the-task's-
   ERR discipline), 2 reports its region gone (the LOST publish). */
SEXP mizu_pool_exec_fail_call(SEXP xp, SEXP on) {
  mizu_r_handle *h = pool_get_worker(xp);
  const int mode = Rf_asInteger(on);
  if (mode < MIZU_EXEC_FAIL_NONE || mode > MIZU_EXEC_FAIL_GONE)
    Rf_error("mizu: invalid exec failure mode");
  h->exec_fail = (mizu_exec_fail_mode) mode;
  return R_NilValue;
}

// Collect ----------------------------------------------------------------------------

/* The shared collect entry. COLLECT_BOX_OUTCOME: a terminal non-OK outcome
   returns the mizu_caught box instead of signalling, so the map collect loop
   branches on class; COLLECT_BOX_ALL (the async settle): every failure comes back
   boxed — the transport raise too, and the timeout sentinel as the
   classed timeout — so the drain needs no handler frame. The async
   refusal (notify_r.c) runs after the unpack: a task with an enrolled
   consumer refuses the blocking collect. */
static SEXP pool_collect_impl(SEXP xp, SEXP timeout, mizu_collect_mode mode) {
  mizu_r_handle *h;
  mizu_task t = task_get(xp, &h);
  mizu_r_notify_refuse(h, &t, 1);
  if (mizu_r_task_cancelled(h, xp)) {
    /* validated ahead of the outcome, as the core call would */
    (void) mizu_r_timeout_arg(timeout);
    SEXP box = PROTECT(mizu_caught_cond("mizu_error_cancelled",
                                        MIZU_R_MSG_CANCELLED));
    if (mode == COLLECT_RAISE) mizu_cond_signal(VECTOR_ELT(box, 0));
    UNPROTECT(1);
    return box;
  }
  void *v = NULL;
  mizu_r_recv_begin(h);
  mizu_status st =
    mizu_pool_collect((mizu_pool *) h->core, &t, &v, mizu_timeout_ms(mizu_r_timeout_arg(timeout)));
  if (st == MIZU_TIMEOUT) {
    if (mode != COLLECT_BOX_ALL) return mizu_sent_timeout;
    SEXP cond = PROTECT(mizu_cond_make("mizu_timeout", "mizu: operation timed out"));
    SEXP box = mizu_caught(cond);
    UNPROTECT(1);
    return box;
  }
  if (st == MIZU_ERR) {
    if (mode != COLLECT_BOX_ALL) pool_collect_raise(h, (mizu_pool *) h->core);
    SEXP cond = PROTECT(mizu_r_pool_collect_cond(h, (mizu_pool *) h->core));
    SEXP box = mizu_caught(cond);
    UNPROTECT(1);
    return box;
  }
  SEXP val = (SEXP) v;
  if (mizu_caught_check(val)) {
    if (mode != COLLECT_RAISE) return val;
    mizu_cond_signal(VECTOR_ELT(val, 0));
  }
  return val;
}

/* The map dispatch: a mizu_map handle collects through the R-level map
   machinery, so the verb gates on the handle form here — one TYPEOF
   compare on the task path, the forms never overlapping (a task handle
   is an extptr, a map handle an environment). The closure caches lazily
   on first use (it does not exist when R_init_mizu runs — the namespace's
   R code loads after the DLL), its guard this path's own slot; the
   namespace itself rides the shared memo mizu_r_ns(). */
static SEXP map_collect_fn(void) {
  SEXP fn = mizu_priv(MIZU_PRIV_FN_MAP_COLLECT);
  if (fn != R_NilValue) return fn;
  SEXP mizu_ns = PROTECT(mizu_r_ns());
  fn = PROTECT(Rf_findFun(Rf_install("map_collect_handle"), mizu_ns));
  mizu_priv_set(MIZU_PRIV_FN_MAP_COLLECT, fn);
  UNPROTECT(2);
  return fn;
}

SEXP mizu_pool_collect_call(SEXP xp, SEXP timeout) {
  if (TYPEOF(xp) == ENVSXP && Rf_inherits(xp, "mizu_map")) {
    SEXP call = PROTECT(Rf_lang3(map_collect_fn(), xp, timeout));
    SEXP out = Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS));
    UNPROTECT(1);
    return out;
  }
  return pool_collect_impl(xp, timeout, COLLECT_RAISE);
}

/* The async drain's settle: non-blocking (the scan proved the slot
   terminal), every failure boxed. */
SEXP mizu_pool_collect_settle(SEXP xp) {
  /* protected: pool_collect_impl's entry boundary collection allocates */
  SEXP timeout = PROTECT(Rf_ScalarReal(0));
  SEXP out = pool_collect_impl(xp, timeout, COLLECT_BOX_ALL);
  UNPROTECT(1);
  return out;
}

/* absolute deadline, as mizu_pool_submit_try */
SEXP mizu_pool_collect_try(SEXP xp, SEXP deadline) {
  SEXP timeout = PROTECT(pool_deadline_arg(deadline));
  SEXP out = pool_collect_impl(xp, timeout, COLLECT_BOX_OUTCOME);
  UNPROTECT(1);
  return out;
}

static mizu_pool *tasks_get(SEXP tasks, mizu_task **ts_out,
                            mizu_r_handle **h_out, R_xlen_t *n_out) {
  if (TYPEOF(tasks) != VECSXP || XLENGTH(tasks) == 0)
    Rf_error("mizu: tasks must be a non-empty list of task handles");
  R_xlen_t n = XLENGTH(tasks);
  mizu_task *ts = (mizu_task *) R_alloc(n, sizeof(mizu_task));
  mizu_r_handle *h = NULL;
  for (R_xlen_t i = 0; i < n; i++) {
    mizu_r_handle *hi;
    ts[i] = task_get(VECTOR_ELT(tasks, i), &hi);
    if (h == NULL) h = hi;
    else if (hi != h)
      Rf_error("mizu: task handles must belong to the same pool handle");
  }
  *ts_out = ts;
  *h_out = h;
  *n_out = n;
  return (mizu_pool *) h->core;
}

/* A terminal non-OK outcome is re-signalled here with the 1-based list
   position as the condition's "index" field. */
SEXP mizu_pool_collect_any_call(SEXP tasks, SEXP timeout) {
  mizu_task *ts;
  mizu_r_handle *h;
  R_xlen_t n;
  mizu_pool *p = tasks_get(tasks, &ts, &h, &n);
  mizu_r_notify_refuse(h, ts, (size_t) n);
  double timeout_ms = mizu_timeout_ms(mizu_r_timeout_arg(timeout));
  /* a cancelled handle is terminal already: only the handles ahead of it
     can report first, and only if one is terminal now */
  const R_xlen_t live = tasks_first_cancelled(h, tasks);
  if (live < n) timeout_ms = 0;
  void *v = NULL;
  size_t idx = 0;
  mizu_status st = MIZU_TIMEOUT;
  if (live > 0) {
    mizu_r_recv_begin(h);
    st = mizu_pool_collect_any(p, ts, (size_t) live, &idx, &v, timeout_ms);
  }
  if (st == MIZU_TIMEOUT) {
    if (live < n) pool_raise_cancelled(live);
    return mizu_sent_timeout;
  }
  if (st == MIZU_ERR) pool_collect_raise(h, p);
  SEXP val = PROTECT((SEXP) v);
  int index = (int) idx + 1;   /* R 1-based */
  if (mizu_caught_check(val)) {
    SEXP cond = VECTOR_ELT(val, 0);
    if (TYPEOF(cond) == VECSXP) {
      /* a foreign map error's element index survives the position stamp */
      mizu_cond_preserve_index(cond);
      cond = mizu_cond_set_index(cond, index);
    }
    PROTECT(cond);
    mizu_cond_signal(cond);
    UNPROTECT(2);        /* unreachable: mizu_cond_signal is NORET */
  }
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 2));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, 2));
  SET_STRING_ELT(names, 0, Rf_mkChar("index"));
  SET_STRING_ELT(names, 1, Rf_mkChar("value"));
  Rf_setAttrib(out, R_NamesSymbol, names);
  SET_VECTOR_ELT(out, 0, Rf_ScalarInteger(index));
  SET_VECTOR_ELT(out, 1, val);
  UNPROTECT(3);
  return out;
}

/* The set holds a cancelled handle at `cancelled`, so it can only fail: the
   first failure by position is reported at once and nothing else is
   consumed. Ahead of the cancelled handle only an outcome that is final
   now counts — DIED is left out because a take-back can still turn it into
   a result, which a claim here would then consume. */
NORET static void pool_collect_all_cancelled(mizu_r_handle *h, mizu_pool *p,
                                             const mizu_task *ts,
                                             R_xlen_t cancelled) {
  for (R_xlen_t i = 0; i < cancelled; i++) {
    const int state = mizu_pool_task_state(p, &ts[i]);
    if (state != MIZU_RS_ERR && state != MIZU_RS_CANCEL &&
        state != MIZU_RS_LOST)
      continue;
    void *v = NULL;
    mizu_r_recv_begin(h);
    mizu_status st = mizu_pool_collect(p, &ts[i], &v, 0);
    if (st == MIZU_ERR) pool_collect_raise(h, p);
    if (st != MIZU_OK || !mizu_caught_check((SEXP) v)) continue;
    SEXP val = PROTECT((SEXP) v);
    SEXP cond = VECTOR_ELT(val, 0);
    if (TYPEOF(cond) == VECSXP) {
      mizu_cond_preserve_index(cond);
      cond = mizu_cond_set_index(cond, (int) i + 1);
    }
    PROTECT(cond);
    mizu_cond_signal(cond);
    UNPROTECT(2);                /* unreachable: mizu_cond_signal is NORET */
  }
  pool_raise_cancelled(cancelled);
}

/* On success fills in list order; on the first non-OK outcome by
   position re-signals its condition
   with the 1-based index, the rest staying collectible. A timeout
   consumes nothing. */
SEXP mizu_pool_collect_all_call(SEXP tasks, SEXP timeout) {
  mizu_task *ts;
  mizu_r_handle *h;
  R_xlen_t n;
  mizu_pool *p = tasks_get(tasks, &ts, &h, &n);
  mizu_r_notify_refuse(h, ts, (size_t) n);
  const double timeout_ms = mizu_timeout_ms(mizu_r_timeout_arg(timeout));
  const R_xlen_t cancelled = tasks_first_cancelled(h, tasks);
  if (cancelled < n) pool_collect_all_cancelled(h, p, ts, cancelled);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, n));
  size_t err_idx = 0, consumed = 0;
  mizu_r_recv_begin(h);
  mizu_status st = mizu_pool_collect_all_fn(p, ts, (size_t) n, mizu_vec_sink,
                                          out, &err_idx, &consumed,
                                          timeout_ms);
  if (st == MIZU_TIMEOUT) {
    UNPROTECT(1);
    return mizu_sent_timeout;
  }
  if (st == MIZU_ERR) {
    /* a mid-batch read failure: attach the consumed prefix and the failing
       slot's 1-based index to the raised condition — dropping them would
       lose results the core already handed to the sink (the contained
       read-hook raise's own condition rides the decline slot when set) */
    SEXP decline = VECTOR_ELT(h->prot, h->decline_slot);
    if (decline == R_NilValue && consumed == 0) pool_raise(p);
    SEXP cond = PROTECT(decline != R_NilValue ? decline : pool_cond(p));
    if (TYPEOF(cond) == VECSXP) {
      SEXP prefix = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) consumed));
      for (size_t i = 0; i < consumed; i++)
        SET_VECTOR_ELT(prefix, (R_xlen_t) i, VECTOR_ELT(out, (R_xlen_t) i));
      cond = PROTECT(mizu_cond_set_field(cond, "values", prefix));
      cond = mizu_cond_set_index(cond, (int) err_idx + 1);
      UNPROTECT(2);                /* prefix, the first build */
    }
    PROTECT(cond);
    mizu_cond_signal(cond);
    UNPROTECT(3);                  /* unreachable: mizu_cond_signal is NORET */
  }
  if (err_idx < (size_t) n) {
    SEXP val = VECTOR_ELT(out, (R_xlen_t) err_idx);
    if (mizu_caught_check(val)) {
      SEXP cond = VECTOR_ELT(val, 0);
      if (TYPEOF(cond) == VECSXP) {
        mizu_cond_preserve_index(cond);
        cond = mizu_cond_set_index(cond, (int) err_idx + 1);
      }
      PROTECT(cond);
      mizu_cond_signal(cond);
      UNPROTECT(2);      /* unreachable: mizu_cond_signal is NORET */
    }
    UNPROTECT(1);
    return val;
  }
  SEXP nms = Rf_getAttrib(tasks, R_NamesSymbol);
  if (nms != R_NilValue)
    Rf_setAttrib(out, R_NamesSymbol, nms);
  UNPROTECT(1);
  return out;
}

/* Advisory and discard-only, never preemptive; every edge of a task handle
   folds to FALSE — only a non-task argument raises. */
SEXP mizu_pool_cancel_call(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_task_tag)
    Rf_error("mizu: not a task handle");
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  if (word == 0) return Rf_ScalarLogical(FALSE);
  SEXP pool_xp = R_ExternalPtrProtected(xp);
  mizu_r_handle *h = (mizu_r_handle *) R_ExternalPtrAddr(pool_xp);
  if (h == NULL || h->core == NULL || h->self_pid != mizu_self_pid())
    return Rf_ScalarLogical(FALSE);
  mizu_task t = { (uint64_t) word };
  if (!mizu_pool_cancel((mizu_pool *) h->core, &t))
    return Rf_ScalarLogical(FALSE);
  h->cancelled_tasks++;
  SEXP mark = PROTECT(Rf_ScalarLogical(TRUE));
  Rf_setAttrib(xp, mizu_cancelled_sym, mark);
  UNPROTECT(1);
  return Rf_ScalarLogical(TRUE);
}

/* Non-consuming state probe for the print method. Total for every real
   handle — print must not error. */
SEXP mizu_pool_task_state_call(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_task_tag)
    Rf_error("mizu: not a task handle");
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  mizu_r_handle *h = (mizu_r_handle *) R_ExternalPtrAddr(R_ExternalPtrProtected(xp));
  if (word == 0 || h == NULL || h->core == NULL ||
      h->self_pid != mizu_self_pid())
    return Rf_mkString("dropped");
  if (mizu_r_task_cancelled(h, xp)) return Rf_mkString("cancel");
  mizu_task t = { (uint64_t) word };
  switch (mizu_pool_task_state((mizu_pool *) h->core, &t)) {
  case MIZU_RS_PENDING: return Rf_mkString("pending");
  case MIZU_RS_RUNNING: return Rf_mkString("running");
  case MIZU_RS_OK:      return Rf_mkString("ok");
  case MIZU_RS_ERR:     return Rf_mkString("err");
  case MIZU_RS_CANCEL:  return Rf_mkString("cancel");
  case MIZU_RS_DIED:    return Rf_mkString("died");
  case MIZU_RS_LOST:    return Rf_mkString("lost");
  default:             return Rf_mkString("collected");   /* FREE / stale */
  }
}

// Stop and introspection ---------------------------------------------------------------

SEXP mizu_pool_stop_call(SEXP xp, SEXP timeout) {
  mizu_r_handle *h = pool_peek(xp);
  if (h == NULL) return Rf_ScalarLogical(TRUE);   /* stop is idempotent */
  if (h->role != MIZU_ROLE_CONTROLLER)
    Rf_error("mizu: only the controller can stop a pool");
  mizu_pool *p = (mizu_pool *) h->core;
  mizu_status st = mizu_pool_stop(p, mizu_timeout_ms(mizu_r_timeout_arg(timeout)));
  if (st == MIZU_ERR) pool_raise(p);
  h->stopped = 1;
  /* MIZU_TIMEOUT: the workers still exit on their own */
  return Rf_ScalarLogical(st == MIZU_OK);
}

SEXP mizu_pool_info_call(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  mizu_pool_info st = { .size = sizeof(mizu_pool_info) };
  if (mizu_pool_info_get(p, &st) != MIZU_OK) mizu_r_raise_tls();
  const char *names[] = {"name", "role", "max_workers", "max_submitters",
                         "injection_cap", "result_slots", "slot_size",
                         "workers", "parked", "submitters", "injection",
                         "tasks", "deque", "shutdown", ""};
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_mkString(st.name));
  SET_VECTOR_ELT(out, 1, Rf_mkString(
    st.role == MIZU_ROLE_CONTROLLER ? "controller" :
    st.role == MIZU_ROLE_WORKER ? "worker" : "submitter"));
  SET_VECTOR_ELT(out, 2, Rf_ScalarInteger((int) st.max_workers));
  SET_VECTOR_ELT(out, 3, Rf_ScalarInteger((int) st.max_submitters));
  SET_VECTOR_ELT(out, 4, Rf_ScalarInteger((int) st.injection_cap));
  SET_VECTOR_ELT(out, 5, Rf_ScalarInteger((int) st.result_slots));
  SET_VECTOR_ELT(out, 6, Rf_ScalarInteger((int) st.slot_size));

  SEXP wk = Rf_allocVector(INTSXP, (R_xlen_t) st.max_workers);
  SET_VECTOR_ELT(out, 7, wk);
  for (uint32_t i = 0; i < st.max_workers; i++)
    INTEGER(wk)[i] = st.worker_state[i];
  int nparked = 0;
  for (uint32_t i = 0; i < 64; i++) nparked += (int) (st.parked_mask >> i) & 1;
  SET_VECTOR_ELT(out, 8, Rf_ScalarInteger(nparked));

  SEXP sub = Rf_allocVector(INTSXP, (R_xlen_t) st.max_submitters);
  SET_VECTOR_ELT(out, 9, sub);
  double queued = 0;
  for (uint32_t j = 0; j < st.max_submitters; j++) {
    INTEGER(sub)[j] = st.sub_state[j];
    queued += (double) st.inj_queued[j];
  }
  SET_VECTOR_ELT(out, 10, Rf_ScalarReal(queued));

  /* pending running ok err cancel died lost (MIZU_RS_PENDING ..
     MIZU_RS_LOST) */
  enum { MIZU_R_RS_STATES = MIZU_RS_LOST - MIZU_RS_PENDING + 1 };
  _Static_assert(MIZU_R_RS_STATES == 7, "result-state summary covers every state");
  _Static_assert(sizeof(st.tasks_by_state) / sizeof(st.tasks_by_state[0]) ==
                 MIZU_RS_LOST + 1, "result-state summary indexes the core array");
  SEXP tasks = Rf_allocVector(INTSXP, MIZU_R_RS_STATES);
  SET_VECTOR_ELT(out, 11, tasks);
  for (int s = 0; s < MIZU_R_RS_STATES; s++)
    INTEGER(tasks)[s] = (int) st.tasks_by_state[s + MIZU_RS_PENDING];

  SEXP dq = Rf_allocVector(REALSXP, (R_xlen_t) st.max_workers);
  SET_VECTOR_ELT(out, 12, dq);
  for (uint32_t i = 0; i < st.max_workers; i++)
    REAL(dq)[i] = (double) st.deque_depth[i];

  SET_VECTOR_ELT(out, 13, Rf_ScalarLogical(st.shutdown));
  UNPROTECT(1);
  return out;
}

/* Cumulative counters, read-only. Per-worker rows mirror the slots' stat
   fields; per-submitter injection totals are the ring positions themselves. */
SEXP mizu_pool_stats_call(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  mizu_pool_dump d = { .size = sizeof(mizu_pool_dump) };
  if (mizu_pool_dump_get(p, &d) != MIZU_OK) mizu_r_raise_tls();
  uint32_t mw = d.info.max_workers, ms = d.info.max_submitters;
  const char *names[] = {"workers", "submitters", ""};
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));

  const char *wnames[] = {"status", "pid", "tasks", "steals", "injections",
                          "parks", "helps", "deque", ""};
  SEXP wk = Rf_mkNamed(VECSXP, wnames);
  SET_VECTOR_ELT(out, 0, wk);
  SET_VECTOR_ELT(wk, 0, Rf_allocVector(INTSXP, (R_xlen_t) mw));
  for (int f = 1; f < 8; f++)
    SET_VECTOR_ELT(wk, f, Rf_allocVector(REALSXP, (R_xlen_t) mw));
  for (uint32_t i = 0; i < mw; i++) {
    const mizu_worker_stat *w = &d.workers[i];
    INTEGER(VECTOR_ELT(wk, 0))[i] = w->status;
    REAL(VECTOR_ELT(wk, 1))[i] = (double) w->pid;
    REAL(VECTOR_ELT(wk, 2))[i] = (double) w->tasks;
    REAL(VECTOR_ELT(wk, 3))[i] = (double) w->steals;
    REAL(VECTOR_ELT(wk, 4))[i] = (double) w->injections;
    REAL(VECTOR_ELT(wk, 5))[i] = (double) w->parks;
    REAL(VECTOR_ELT(wk, 6))[i] = (double) w->helps;
    int64_t dep = w->deque_bottom - w->deque_top;
    REAL(VECTOR_ELT(wk, 7))[i] = dep > 0 ? (double) dep : 0;
  }

  const char *snames[] = {"status", "pid", "injected", "claimed", "spills",
                          "spill_reuse", ""};
  SEXP sb = Rf_mkNamed(VECSXP, snames);
  SET_VECTOR_ELT(out, 1, sb);
  SET_VECTOR_ELT(sb, 0, Rf_allocVector(INTSXP, (R_xlen_t) ms));
  for (int f = 1; f < 6; f++)
    SET_VECTOR_ELT(sb, f, Rf_allocVector(REALSXP, (R_xlen_t) ms));
  for (uint32_t j = 0; j < ms; j++) {
    const mizu_sub_stat *s = &d.submitters[j];
    INTEGER(VECTOR_ELT(sb, 0))[j] = s->status;
    REAL(VECTOR_ELT(sb, 1))[j] = (double) s->pid;
    REAL(VECTOR_ELT(sb, 2))[j] = (double) s->injected;
    REAL(VECTOR_ELT(sb, 3))[j] = (double) s->claimed;
    REAL(VECTOR_ELT(sb, 4))[j] = (double) s->spills;
    REAL(VECTOR_ELT(sb, 5))[j] = (double) s->spill_reuse;
  }
  UNPROTECT(1);
  return out;
}

/* Read-only region snapshot for debugging distributed state. States can
   move mid-fill — a cold-path snapshot. */
SEXP mizu_pool_dump_call(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  mizu_pool_dump d = { .size = sizeof(mizu_pool_dump) };
  if (mizu_pool_dump_get(p, &d) != MIZU_OK) mizu_r_raise_tls();
  uint32_t mw = d.info.max_workers, ms = d.info.max_submitters;
  const char *names[] = {"name", "shutdown", "workers", "submitters",
                         "tasks", "local", "help", "language",
                         "capabilities", ""};
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_mkString(d.info.name));
  SET_VECTOR_ELT(out, 1, Rf_ScalarLogical(d.info.shutdown));
  SET_VECTOR_ELT(out, 6, Rf_ScalarLogical(d.help_wanted));
  /* the pool word: the workers' language and reader capabilities (0
     while no worker has joined) */
  const uint64_t word = mizu_pool_worker_ident(p);
  if (word != 0) {
    SET_VECTOR_ELT(out, 7, Rf_ScalarInteger(MIZU_IDENT_LANG(word)));
    SET_VECTOR_ELT(out, 8, Rf_ScalarInteger((int) MIZU_IDENT_CAPS(word)));
  }

  /* the spill free list and lent ledger, mapping cache, and collect park
     count are handle-local, surfacing here rather than in the
     cross-process stats */
  const char *lnames[] = {"fl_entries", "fl_bytes", "fl_hits", "open_hits",
                          "open_misses", "collect_parks", "ledger_entries",
                          "notify_sends", ""};
  SEXP lo = Rf_mkNamed(VECSXP, lnames);
  SET_VECTOR_ELT(out, 5, lo);
  SET_VECTOR_ELT(lo, 0, Rf_ScalarInteger((int) d.fl_entries));
  SET_VECTOR_ELT(lo, 1, Rf_ScalarReal((double) d.fl_bytes));
  SET_VECTOR_ELT(lo, 2, Rf_ScalarReal((double) d.fl_hits));
  SET_VECTOR_ELT(lo, 3, Rf_ScalarReal((double) d.open_hits));
  SET_VECTOR_ELT(lo, 4, Rf_ScalarReal((double) d.open_misses));
  SET_VECTOR_ELT(lo, 5, Rf_ScalarReal((double) d.collect_parks));
  SET_VECTOR_ELT(lo, 6, Rf_ScalarInteger((int) d.ledger_entries));
  SET_VECTOR_ELT(lo, 7, Rf_ScalarReal((double) d.notify_sends));

  const char *wnames[] = {"status", "pid", "park_state", "parked", "top",
                          "bottom", "in_flight", ""};
  SEXP wk = Rf_mkNamed(VECSXP, wnames);
  SET_VECTOR_ELT(out, 2, wk);
  for (int f = 0; f < 7; f++)
    SET_VECTOR_ELT(wk, f, Rf_allocVector(
      f == 1 || f == 4 || f == 5 ? REALSXP :
      f == 3 ? LGLSXP : INTSXP, (R_xlen_t) mw));
  for (uint32_t i = 0; i < mw; i++) {
    const mizu_worker_stat *w = &d.workers[i];
    INTEGER(VECTOR_ELT(wk, 0))[i] = w->status;
    REAL(VECTOR_ELT(wk, 1))[i] = (double) w->pid;
    INTEGER(VECTOR_ELT(wk, 2))[i] = w->park_state;
    LOGICAL(VECTOR_ELT(wk, 3))[i] = (int) (d.info.parked_mask >> i) & 1;
    REAL(VECTOR_ELT(wk, 4))[i] = (double) w->deque_top;
    REAL(VECTOR_ELT(wk, 5))[i] = (double) w->deque_bottom;
    INTEGER(VECTOR_ELT(wk, 6))[i] = w->in_flight_rs;
  }

  const char *snames[] = {"status", "pid", "rs_start", "rs_count", "queued",
                          "ready", "full_waiter", ""};
  SEXP sb = Rf_mkNamed(VECSXP, snames);
  SET_VECTOR_ELT(out, 3, sb);
  for (int f = 0; f < 7; f++)
    SET_VECTOR_ELT(sb, f, Rf_allocVector(
      f == 1 || f == 4 ? REALSXP :
      f == 5 || f == 6 ? LGLSXP : INTSXP, (R_xlen_t) ms));
  for (uint32_t j = 0; j < ms; j++) {
    const mizu_sub_stat *s = &d.submitters[j];
    INTEGER(VECTOR_ELT(sb, 0))[j] = s->status;
    REAL(VECTOR_ELT(sb, 1))[j] = (double) s->pid;
    INTEGER(VECTOR_ELT(sb, 2))[j] = (int) s->rs_start;
    INTEGER(VECTOR_ELT(sb, 3))[j] = (int) s->rs_count;
    REAL(VECTOR_ELT(sb, 4))[j] = (double) (s->injected - s->claimed);
    LOGICAL(VECTOR_ELT(sb, 5))[j] = s->ready;
    LOGICAL(VECTOR_ELT(sb, 6))[j] = s->full_waiter;
  }

  /* every non-FREE result slot, paged in one call (result_slots rows is
     always enough) */
  uint32_t rs_total = d.info.result_slots;
  mizu_rs_row *rows = (mizu_rs_row *) R_alloc(rs_total, sizeof(mizu_rs_row));
  uint32_t n = 0;
  if (mizu_pool_tasks_get(p, rows, rs_total, &n) != MIZU_OK)
    mizu_r_raise_tls();
  const char *tnames[] = {"slot", "status", "sequence", "worker", "waiter",
                          ""};
  SEXP tk = Rf_mkNamed(VECSXP, tnames);
  SET_VECTOR_ELT(out, 4, tk);
  for (int f = 0; f < 5; f++)
    SET_VECTOR_ELT(tk, f, Rf_allocVector(f == 2 ? REALSXP : INTSXP,
                                         (R_xlen_t) n));
  for (uint32_t m = 0; m < n; m++) {
    INTEGER(VECTOR_ELT(tk, 0))[m] = (int) rows[m].slot;
    INTEGER(VECTOR_ELT(tk, 1))[m] = rows[m].status;
    REAL(VECTOR_ELT(tk, 2))[m] = (double) rows[m].sequence;
    INTEGER(VECTOR_ELT(tk, 3))[m] = rows[m].worker_slot;
    INTEGER(VECTOR_ELT(tk, 4))[m] = rows[m].waiter_slot;
  }
  UNPROTECT(1);
  return out;
}

// mizu_map support -------------------------------------------------------------------

/* A map's batch-sizing inputs: live workers, the caller's FREE result slots,
   the injection cap, and the entry inline budget. */
SEXP mizu_pool_map_caps_call(SEXP xp) {
  mizu_pool *p = (mizu_pool *) pool_get_running(xp)->core;
  uint32_t live, free_rs, inj_cap, inline_entry;
  if (mizu_pool_map_caps(p, &free_rs, &inj_cap, &inline_entry, &live) != 0)
    pool_raise(p);
  SEXP out = PROTECT(Rf_allocVector(INTSXP, 4));
  Rf_setAttrib(out, R_NamesSymbol, mizu_pool_map_cap_names);
  INTEGER(out)[0] = (int) live;
  INTEGER(out)[1] = (int) free_rs;
  INTEGER(out)[2] = (int) inj_cap;
  INTEGER(out)[3] = (int) inline_entry;
  UNPROTECT(1);
  return out;
}

/* The pool-signal handle a map runner threads through mizu_map_next: three
   opaque word addresses (a malloc'd copy the caller frees). */
static void pool_sig_finalizer(SEXP xp) {
  free(R_ExternalPtrAddr(xp));
  R_ClearExternalPtr(xp);
}

SEXP mizu_pool_signals_call(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  mizu_pool_sig *s = mizu_pool_signals(p);
  if (s == NULL) Rf_error("mizu: allocation failure");
  SEXP sig = PROTECT(R_MakeExternalPtr(s, mizu_sig_tag, xp));
  R_RegisterCFinalizerEx(sig, pool_sig_finalizer, TRUE);
  UNPROTECT(1);
  return sig;
}

mizu_pool_sig *mizu_pool_sig_get(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_sig_tag)
    Rf_error("mizu: not a pool-signal handle");
  mizu_pool_sig *s = (mizu_pool_sig *) R_ExternalPtrAddr(xp);
  if (s == NULL) Rf_error("mizu: pool-signal handle is closed");
  return s;
}

/* One doorbell-gated help beat at a runner's batch boundary. */
SEXP mizu_pool_help_once_call(SEXP xp) {
  mizu_r_handle *h = pool_get_worker(xp);
  mizu_pool *p = (mizu_pool *) h->core;
  int got = mizu_pool_help_once(p);
  if (got < 0) pool_raise(p);   /* an exec infrastructure failure */
  return Rf_ScalarLogical(got);
}

/* The worker's map-context cache env, created lazily; the idle sweep clears
   it through the binding's sweep hook. */
SEXP mizu_pool_map_cache(SEXP xp) {
  mizu_r_handle *h = pool_get_worker(xp);
  SEXP cache = VECTOR_ELT(h->prot, MIZU_POOL_PROT_MAP);
  if (TYPEOF(cache) != ENVSXP) {
    cache = R_NewEnv(R_EmptyEnv, 0, 0);
    SET_VECTOR_ELT(h->prot, MIZU_POOL_PROT_MAP, cache);
  }
  return cache;
}

SEXP mizu_pool_map_track(SEXP xp, SEXP map) {
  mizu_map_track(map, (void *) pool_get_worker(xp));
  return R_NilValue;
}

/* Test / debug surface: c(free-list entries, lent-ledger entries). */
SEXP mizu_pool_zc_info(SEXP xp) {
  mizu_pool *p = pool_core(xp);
  mizu_pool_dump d = { .size = sizeof(mizu_pool_dump) };
  if (mizu_pool_dump_get(p, &d) != MIZU_OK) mizu_r_raise_tls();
  SEXP out = Rf_allocVector(INTSXP, 2);
  INTEGER(out)[0] = (int) d.fl_entries;
  INTEGER(out)[1] = (int) d.ledger_entries;
  return out;
}
