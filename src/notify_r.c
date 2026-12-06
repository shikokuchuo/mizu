/* The R half of the notify endpoints (R/promise.R's engine room): per
   armed handle one mizu_r_notify record bridging the core's persistent
   pure-C watch and later's main-thread queue. The record's refs: 1
   from create to handle teardown, +1 while armed
   (state env borrowed from the handle prot slot), +1 per
   scheduled callback (released by the drain). All decrements are
   main-thread (the unwatch synchronizes with any in-flight callback
   first), so the count never races; the listener thread only increments. */

#include <stdlib.h>
#include <string.h>
#include "mizu.h"
#include "notify_bridge.h"

#ifdef MIZU_DEBUG
# ifdef _WIN32
# include <windows.h>
static DWORD mizu_notify_main_thread;
# else
# include <pthread.h>
static pthread_t mizu_notify_main_thread;
# endif
static int mizu_notify_on_main(void) {
# ifdef _WIN32
  return GetCurrentThreadId() == mizu_notify_main_thread;
# else
  return pthread_equal(pthread_self(), mizu_notify_main_thread);
# endif
}
#endif

typedef struct mizu_r_notify_s {
  struct mizu_r_notify_s *next;   /* the live-record registry (unload fini) */
  mizu_r_handle *rh;              /* back-pointer, NULL after teardown */
  _Atomic int scheduled;          /* coalescing flag: one drain per burst */
  _Atomic int refs;               /* create + armed + scheduled callbacks */
  int is_pool;
  int watching;                   /* the core watch is active */
  int armed;                      /* the core arm and the armed ref are held */
  int worked;                     /* pool: the last scan settled entries — the
                                     sticky arm drops only on a wake that
                                     finds nothing enrolled */
  SEXP state;                     /* the R state env, borrowed while armed
                                     (rooted in the handle prot slot) */
  /* the pool waiter registry (main thread only): one entry per enrolled
     async consumer, the waiter envs in a parallel VECSXP rooted in the
     handle prot slot */
  struct ntfy_ent_s *ents;
  SEXP ws;                        /* VECSXP of waiter envs (prot-rooted);
                                     NULL until the first enrollment */
  R_xlen_t n;                     /* live entries */
  R_xlen_t cap;
  size_t nwords;                  /* task words across every entry */
#ifdef MIZU_TEST_HOOKS
  int conflict_path;
#endif
} mizu_r_notify;

/* One registry entry: the waiter's task words cached at enrollment (the
   scan never touches the extptrs again — mizu_pool_task_state is total on
   a stale word), the single word inline. A map entry keeps one word per
   runner slot (0 for a never-submitted runner, so the ordinal the morsel
   abandon takes is the slot's position) and the morsel wrap extptr, which
   the waiter env's map state keeps alive. */
typedef struct ntfy_ent_s {
  ntfy_mode mode;
  uint32_t n;                     /* word count */
  uint64_t w1;                    /* the single word (words == NULL) */
  uint64_t *words;                /* malloc'd when n > 1 */
  SEXP wrap;                      /* map: the morsel wrap; else R_NilValue */
} ntfy_ent;

static const char *const ntfy_labels[] = {
  [NTFY_TASK] = "mizu_collect_async()",
  [NTFY_ANY] = "mizu_collect_any_async()",
  [NTFY_ALL] = "mizu_collect_all_async()",
  [NTFY_MAP] = "a map promise"
};
_Static_assert(sizeof ntfy_labels / sizeof ntfy_labels[0] == NTFY_MAP + 1,
               "notify labels cover every waiter mode");

static void ntfy_reg_free(mizu_r_notify *rec);

static mizu_notify_schedule_fn mizu_eln2;
static mizu_r_notify *mizu_notify_registry;
static SEXP mizu_ntfy_chan_tag;
static SEXP mizu_ntfy_pool_tag;
static SEXP mizu_ntfy_task_tag;
static SEXP mizu_ntfy_drain_sym;
static SEXP mizu_ntfy_value_sym;

static void mizu_notify_drain(void *);

void mizu_notify_init(void) {
#ifdef MIZU_DEBUG
# ifdef _WIN32
  mizu_notify_main_thread = GetCurrentThreadId();
# else
  mizu_notify_main_thread = pthread_self();
# endif
#endif
  mizu_ntfy_chan_tag = Rf_install("mizu_channel");
  mizu_ntfy_pool_tag = Rf_install("mizu_pool");
  mizu_ntfy_task_tag = Rf_install("mizu_task");
  mizu_ntfy_drain_sym = Rf_install(".drain");
  mizu_ntfy_value_sym = Rf_install("value");
}

/* later's execLaterNative2, loaded once (nanonext's nano_load_later
   pattern). Raises if the later namespace cannot be loaded — the R-side
   requireNamespace guard composes the friendlier message first. */
static void mizu_load_later(void) {
  if (mizu_eln2 != NULL) return;
  SEXP str = PROTECT(Rf_mkString("later"));
  SEXP call = PROTECT(Rf_lang2(Rf_install("loadNamespace"), str));
  Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
  mizu_eln2 = (mizu_notify_schedule_fn) R_GetCCallable("later",
                                                       "execLaterNative2");
  mizu_notify_bridge_register(offsetof(mizu_r_notify, scheduled),
                              offsetof(mizu_r_notify, refs), mizu_eln2,
                              mizu_notify_drain);
}

// The record registry (R_unload_mizu stops every live watch) -------------------

static void mizu_r_notify_free(mizu_r_notify *rec) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  MIZU_R_ASSERT(rec->rh == NULL && !rec->armed && !rec->watching);
  MIZU_R_ASSERT(rec->n == 0 && rec->ents == NULL);
  MIZU_R_ASSERT(atomic_load_explicit(&rec->refs, memory_order_acquire) == 0);
  if (mizu_notify_registry == rec) {
    mizu_notify_registry = rec->next;
  } else {
    for (mizu_r_notify *r = mizu_notify_registry; r != NULL; r = r->next) {
      if (r->next == rec) {
        r->next = rec->next;
        break;
      }
    }
  }
  free(rec);
}

static void mizu_r_notify_unref(mizu_r_notify *rec) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  const int refs = atomic_fetch_sub_explicit(&rec->refs, 1, memory_order_acq_rel);
  MIZU_R_ASSERT(refs > 0);
  if (refs == 1) mizu_r_notify_free(rec);
}

/* Records stay; their handles' teardown unrefs as usual. */
void mizu_notify_fini(void) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  for (mizu_r_notify *rec = mizu_notify_registry; rec != NULL;
       rec = rec->next) {
    if (rec->watching) {
      rec->watching = 0;
      if (rec->is_pool) {
        (void) mizu_pool_notify_unwatch((mizu_pool *) rec->rh->core);
      } else {
        (void) mizu_channel_notify_unwatch((mizu_channel *) rec->rh->core);
      }
    }
  }
}

/* Handle teardown (the finalizers and the destroy/close veneers): tombstone
   the record so a queued drain no-ops, stop the watch (synchronizes with
   any in-flight callback), release the state env and the held refs. Runs
   ahead of the core destroy, which is the backstop stop for everything
   here. A queued drain past this point sees rh NULL and frees the record
   when its own ref releases. */
void mizu_r_notify_teardown(mizu_r_handle *h) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_notify *rec = h->notify;
  if (rec == NULL) return;
  MIZU_R_ASSERT(rec->rh == h);
  h->notify = NULL;
  ntfy_reg_free(rec);
  rec->rh = NULL;
  if (rec->watching) {
    rec->watching = 0;
    if (rec->is_pool) {
      (void) mizu_pool_notify_unwatch((mizu_pool *) h->core);
    } else {
      (void) mizu_channel_notify_unwatch((mizu_channel *) h->core);
    }
  }
  if (rec->armed) {
    rec->armed = 0;
    rec->state = NULL;
    mizu_r_notify_unref(rec);
  }
  mizu_r_notify_unref(rec);   /* the create ref */
}

// The watch -> later bridge -----------------------------------------------------

/* The main-thread drain (later's queue): clear the coalescing flag first —
   a signal landing mid-drain schedules a fresh callback, which finds the
   state disarmed or empty and simply no-ops or re-arms. The R call is
   unwind-protected so the scheduled ref releases on a longjmp; later's
   own protection surfaces the escaping error at its run_now site. */
static SEXP mizu_notify_drain_run(void *d) {
  mizu_r_notify *rec = (mizu_r_notify *) d;
  if (rec->state != NULL) {
    /* the symbol eval is the C-API-compliant frame lookup (Rf_findVarInFrame
       is legacy non-API); a torn state's "not found" raise unwinds into
       later's own protection */
    SEXP fn = PROTECT(Rf_eval(mizu_ntfy_drain_sym, rec->state));
    if (TYPEOF(fn) == CLOSXP) {
      SEXP call = PROTECT(Rf_lang1(fn));
      Rf_eval(call, R_BaseEnv);
      UNPROTECT(1);
    }
    UNPROTECT(1);
  }
  return R_NilValue;
}

static void mizu_notify_drain_clean(void *d, Rboolean jump) {
  mizu_r_notify_unref((mizu_r_notify *) d);
}

static void mizu_notify_drain(void *data) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_notify *rec = (mizu_r_notify *) data;
  MIZU_R_ASSERT(atomic_load_explicit(&rec->refs, memory_order_acquire) > 0);
  atomic_store_explicit(&rec->scheduled, 0, memory_order_release);
  /* the cont contract: NULL (R makes the token), never R_NilValue — the
     epilogue SETCARs the result onto the token */
  R_UnwindProtect(mizu_notify_drain_run, rec, mizu_notify_drain_clean, rec,
                  NULL);
}

// Shared record plumbing ----------------------------------------------------------

/* First-arm record create: later loaded (raises), the record on the
   registry, the create ref held until teardown. */
static mizu_r_notify *mizu_r_notify_alloc(mizu_r_handle *h, int is_pool) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  MIZU_R_ASSERT(h->notify == NULL);
  mizu_load_later();
  mizu_r_notify *rec = calloc(1, sizeof(*rec));
  if (rec == NULL) Rf_error("mizu: allocation failure");
  rec->rh = h;
  rec->is_pool = is_pool;
  atomic_init(&rec->scheduled, 0);
  atomic_init(&rec->refs, 1);
  rec->next = mizu_notify_registry;
  mizu_notify_registry = rec;
  h->notify = rec;
  MIZU_R_ASSERT(atomic_load_explicit(&rec->refs, memory_order_relaxed) == 1);
  return rec;
}

NORET static void ntfy_chan_raise(mizu_channel *c) {
  mizu_stop("mizu_error", "mizu: %s", mizu_channel_error(c));
}

NORET static void ntfy_pool_raise(mizu_pool *p) {
  mizu_errcat cat = mizu_pool_errcat(p);
  const char *msg = mizu_pool_error(p);
  SEXP cond = PROTECT(
    cat == MIZU_ERRCAT_STOPPED ?
      mizu_cond_make("mizu_error_stopped", "mizu: %s", msg) :
    cat == MIZU_ERRCAT_EXHAUSTED ?
      mizu_cond_make("mizu_error_slots_exhausted", "mizu: %s", msg) :
      mizu_cond_make("mizu_error", "mizu: %s", msg)
  );
  mizu_cond_signal(cond);
  UNPROTECT(1);                 /* unreachable: mizu_cond_signal is NORET */
}

/* The arm half shared by both handle kinds: ensure the record and the
   watch (watch first — its failure leaves the core unarmed), then hold
   the state env and the armed ref once per arm cycle. The core arm
   itself runs at the caller (its availability report differs). */
static void mizu_r_notify_ensure_armed(mizu_r_handle *h, SEXP state,
                                       int is_pool) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  if (TYPEOF(state) != ENVSXP) Rf_error("mizu: expected a notify state env");
  mizu_r_notify *rec = h->notify;
  if (rec == NULL) rec = mizu_r_notify_alloc(h, is_pool);
  MIZU_R_ASSERT(rec->rh == h && rec->is_pool == is_pool);
  if (!rec->watching) {
    mizu_status st = is_pool ?
      mizu_pool_notify_watch((mizu_pool *) h->core, mizu_notify_watch_callback,
                             rec) :
      mizu_channel_notify_watch((mizu_channel *) h->core,
                                mizu_notify_watch_callback, rec);
    if (st != MIZU_OK) {
      if (is_pool) ntfy_pool_raise((mizu_pool *) h->core);
      ntfy_chan_raise((mizu_channel *) h->core);
    }
    rec->watching = 1;
  }
  if (!rec->armed) {
    /* borrowed: the state env lives in the handle's prot slot for the
       handle's lifetime, so the armed window needs no root of its own. */
    rec->state = state;
    rec->armed = 1;
    atomic_fetch_add_explicit(&rec->refs, 1, memory_order_relaxed);
  } else {
    MIZU_R_ASSERT(rec->state == state);
  }
}

static void mizu_r_notify_disarm(mizu_r_handle *h) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_notify *rec = h->notify;
  if (rec == NULL || !rec->armed) return;
  MIZU_R_ASSERT(rec->rh == h && rec->state != NULL);
  MIZU_R_ASSERT(atomic_load_explicit(&rec->refs, memory_order_acquire) >= 2);
  if (rec->is_pool) {
    (void) mizu_pool_notify_arm((mizu_pool *) h->core, 0);
  } else {
    (void) mizu_channel_notify_arm((mizu_channel *) h->core, 0, NULL);
  }
  rec->armed = 0;
  rec->state = NULL;
  mizu_r_notify_unref(rec);
}

// .Call entries: the state envs and the channel arm ------------------------------

/* The notify state env of a handle (prot slot), NULL when never armed.
   Lenient on purpose (no core access): the close/destroy flush paths read
   it after the core handle is gone. */
SEXP mizu_chan_notify_peek(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_chan_tag)
    Rf_error("mizu: not a channel handle");
  SEXP prot = R_ExternalPtrProtected(xp);
  return VECTOR_ELT(prot, MIZU_CHAN_PROT_NOTIFY);
}

SEXP mizu_chan_notify_set(SEXP xp, SEXP state) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_chan_tag)
    Rf_error("mizu: not a channel handle");
  mizu_r_handle *h = (mizu_r_handle *) R_ExternalPtrAddr(xp);
  /* the record borrows the slot env while armed: swapping it then would
     dangle the record's pointer */
  if (h != NULL && h->notify != NULL && h->notify->armed)
    Rf_error("mizu: the notify state env is fixed while armed");
  SET_VECTOR_ELT(R_ExternalPtrProtected(xp), MIZU_CHAN_PROT_NOTIFY, state);
  return state;
}

SEXP mizu_pool_notify_peek(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_pool_tag)
    Rf_error("mizu: not a pool handle");
  SEXP prot = R_ExternalPtrProtected(xp);
  return VECTOR_ELT(prot, MIZU_POOL_PROT_NOTIFY);
}

SEXP mizu_pool_notify_set(SEXP xp, SEXP state) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_pool_tag)
    Rf_error("mizu: not a pool handle");
  mizu_r_handle *h = (mizu_r_handle *) R_ExternalPtrAddr(xp);
  /* the record borrows the slot env while armed: swapping it then would
     dangle the record's pointer */
  if (h != NULL && h->notify != NULL && h->notify->armed)
    Rf_error("mizu: the notify state env is fixed while armed");
  SET_VECTOR_ELT(R_ExternalPtrProtected(xp), MIZU_POOL_PROT_NOTIFY, state);
  return state;
}

/* A task's pool extptr (its prot), for the pool's notify state lookup. */
SEXP mizu_task_pool_call(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_task_tag)
    Rf_error("mizu: not a task handle");
  return R_ExternalPtrProtected(xp);
}

SEXP mizu_chan_notify_arm_call(SEXP xp, SEXP state) {
  mizu_r_handle *h =
    mizu_r_handle_get(xp, mizu_ntfy_chan_tag, "channel");
  mizu_channel *c = (mizu_channel *) h->core;
  const int was_armed = h->notify != NULL && h->notify->armed;
  mizu_r_notify_ensure_armed(h, state, 0);
  int avail = 0;
  if (mizu_channel_notify_arm(c, 1, &avail) != MIZU_OK) {
    /* the same rollback as the pool enroll: a fresh arm cycle does not
       outlive the raise */
    if (!was_armed) mizu_r_notify_disarm(h);
    ntfy_chan_raise(c);
  }
  return Rf_ScalarLogical(avail != 0);
}

SEXP mizu_chan_notify_disarm_call(SEXP xp) {
  mizu_r_handle *h =
    mizu_r_handle_peek(xp, mizu_ntfy_chan_tag, "channel");
  if (h == NULL) return R_NilValue;
  mizu_r_notify_disarm(h);
  return R_NilValue;
}

// The pool waiter registry -------------------------------------------------------

static const uint64_t *ent_words(const ntfy_ent *e) {
  return e->words == NULL ? &e->w1 : e->words;
}

static void ntfy_reg_free(mizu_r_notify *rec) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  MIZU_R_ASSERT(rec->rh != NULL);
  for (R_xlen_t i = 0; i < rec->n; i++) free(rec->ents[i].words);
  free(rec->ents);
  rec->ents = NULL;
  rec->n = rec->cap = 0;
  rec->nwords = 0;
  if (rec->ws != NULL) {
    SET_VECTOR_ELT(rec->rh->prot, rec->is_pool ? MIZU_POOL_PROT_NOTIFY_WS :
                    MIZU_CHAN_PROT_NOTIFY_WS, R_NilValue);
    rec->ws = NULL;
  }
}

/* Room for one more entry: an allocating step of an enrollment, run
   after the announces and ahead of the arm. */
static void ntfy_reg_reserve(mizu_r_notify *rec) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  MIZU_R_ASSERT(rec->rh != NULL && rec->n <= rec->cap);
  if (rec->n < rec->cap) return;
  R_xlen_t cap = rec->cap == 0 ? 8 : rec->cap * 2;
  ntfy_ent *ents = realloc(rec->ents, (size_t) cap * sizeof(*ents));
  if (ents == NULL) Rf_error("mizu: allocation failure");
  rec->ents = ents;
  SEXP ws = PROTECT(Rf_allocVector(VECSXP, cap));
  for (R_xlen_t i = 0; i < rec->n; i++)
    SET_VECTOR_ELT(ws, i, VECTOR_ELT(rec->ws, i));
  SET_VECTOR_ELT(rec->rh->prot, rec->is_pool ? MIZU_POOL_PROT_NOTIFY_WS :
                  MIZU_CHAN_PROT_NOTIFY_WS, ws);
  rec->ws = ws;
  rec->cap = cap;
  UNPROTECT(1);
}

static int task_term(mizu_pool *p, uint64_t word) {
  mizu_task t = { word };
  int st = mizu_pool_task_state(p, &t);
  return st != MIZU_RS_PENDING && st != MIZU_RS_RUNNING;
}

/* The settle verdict: mode 0 the task, 1 any terminal, 2 all terminal
   (early exit), 3 every runner terminal or abandonable (map.c). */
static int ent_done(mizu_pool *p, const ntfy_ent *e) {
  const uint64_t *w = ent_words(e);
  switch (e->mode) {
  case NTFY_TASK:
    return task_term(p, w[0]);
  case NTFY_ANY:
    for (uint32_t i = 0; i < e->n; i++)
      if (task_term(p, w[i])) return 1;
    return 0;
  case NTFY_ALL:
    for (uint32_t i = 0; i < e->n; i++)
      if (!task_term(p, w[i])) return 0;
    return 1;
  default:
    return mizu_map_runners_done(e->wrap, p, w, e->n);
  }
}

static int ent_pre_done(mizu_pool *p, const ntfy_ent *e) {
  const uint64_t *w = ent_words(e);
  int any = 0;
  for (uint32_t i = 0; i < e->n; i++) {
    if (w[i] == 0) continue;
    mizu_task t = { w[i] };
    const int st = mizu_pool_task_state(p, &t);
    if (st == MIZU_RS_FREE) {
      if (mizu_pool_task_notify(p, &t, 1, 1) != MIZU_OK) ntfy_pool_raise(p);
      mizu_stop("mizu_error", "mizu: task handle already collected or invalidated");
    }
    const int terminal = st != MIZU_RS_PENDING && st != MIZU_RS_RUNNING;
    if (e->mode == NTFY_ALL && !terminal) return 0;
    any |= terminal;
  }
  switch (e->mode) {
  case NTFY_TASK:
  case NTFY_ANY:
    return any;
  case NTFY_ALL:
    return 1;
  default:
    return mizu_map_runners_done(e->wrap, p, w, e->n);
  }
}

/* Withdraw the entry's announces. Total: a slot already consumed or
   recycled (FREE / an advanced sequence) is skipped, so a settle after a
   cancel never raises out of the drain. */
static void ent_withdraw(mizu_pool *p, const ntfy_ent *e) {
  const uint64_t *w = ent_words(e);
  for (uint32_t i = 0; i < e->n; i++) {
    if (w[i] == 0) continue;
    mizu_task t = { w[i] };
    if (mizu_pool_task_state(p, &t) != MIZU_RS_FREE)
      (void) mizu_pool_task_notify(p, &t, 1, 0);
  }
}

/* Error handlers can reenter enrollment before the outer unwind cleanup.
   Leave any announce a newer registered entry still needs; skip identifies
   the unwinding entry itself, not another consumer of the same word. */
static void ent_withdraw_shared(mizu_pool *p, const ntfy_ent *e,
                                mizu_r_notify *rec, const ntfy_ent *skip) {
  const uint64_t *w = ent_words(e);
  for (uint32_t i = 0; i < e->n; i++) {
    if (w[i] == 0) continue;
    int held = 0;
    for (R_xlen_t j = 0; rec != NULL && j < rec->n && !held; j++) {
      if (&rec->ents[j] == skip) continue;
      const uint64_t *other = ent_words(&rec->ents[j]);
      for (uint32_t k = 0; k < rec->ents[j].n; k++) {
        if (other[k] == w[i]) {
          held = 1;
          break;
        }
      }
    }
    if (held) continue;
    mizu_task t = { w[i] };
    if (mizu_pool_task_state(p, &t) != MIZU_RS_FREE)
      (void) mizu_pool_task_notify(p, &t, 1, 0);
  }
}

/* Unlink entry i: words freed, the tail shifted down. The arm stands on
   empty (a settle or a timeout detach never disarms) — only the scan's
   empty-entry branch drops it, on a wake that finds nothing enrolled. */
static void ntfy_reg_drop(mizu_r_handle *h, R_xlen_t i) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_notify *rec = h->notify;
  MIZU_R_ASSERT(rec != NULL && rec->rh == h && i >= 0 && i < rec->n);
  ntfy_ent *e = &rec->ents[i];
  rec->nwords -= e->n;
  free(e->words);
  for (R_xlen_t j = i + 1; j < rec->n; j++) {
    rec->ents[j - 1] = rec->ents[j];
    SET_VECTOR_ELT(rec->ws, j - 1, VECTOR_ELT(rec->ws, j));
  }
  rec->n--;
  SET_VECTOR_ELT(rec->ws, rec->n, R_NilValue);
}

static R_xlen_t ntfy_reg_find(const mizu_r_notify *rec, uint64_t word) {
  for (R_xlen_t i = 0; i < rec->n; i++) {
    const ntfy_ent *e = &rec->ents[i];
    const uint64_t *w = ent_words(e);
    for (uint32_t j = 0; j < e->n; j++)
      if (w[j] == word) return i;
  }
  return -1;
}

/* The first registry entry holding any of nw[0..T): -1 when none. Linear
   for the common shapes (one task against the registry, a few tasks
   against a few); past the crossover a throwaway open-addressing table
   over the registry's words makes a bulk check O(W + T) — the
   back-to-back 10k collections case — with no index to maintain. */
static R_xlen_t ntfy_reg_conflict(mizu_r_notify *rec,
                                  const uint64_t *nw, R_xlen_t T) {
  if (rec == NULL || rec->n == 0) return -1;
  const double W = (double) rec->nwords;
  if ((double) T * W <= 20.0 * ((double) T + W)) {
#ifdef MIZU_TEST_HOOKS
    rec->conflict_path = 1;
#endif
    for (R_xlen_t k = 0; k < T; k++) {
      if (nw[k] == 0) continue;
      R_xlen_t i = ntfy_reg_find(rec, nw[k]);
      if (i >= 0) return i;
    }
    return -1;
  }
#ifdef MIZU_TEST_HOOKS
  rec->conflict_path = 2;
#endif
  int bits = 1;
  while ((UINT64_C(1) << bits) < 2 * rec->nwords) bits++;
  size_t size = (size_t) 1 << bits;
  uint64_t *keys = (uint64_t *) R_alloc(size, sizeof(uint64_t));
  R_xlen_t *vals = (R_xlen_t *) R_alloc(size, sizeof(R_xlen_t));
  memset(keys, 0, size * sizeof(uint64_t));
  const size_t mask = size - 1;
#define NTFY_HASH(x) ((size_t) (((x) * UINT64_C(0x9E3779B97F4A7C15)) >> (64 - bits)))
  for (R_xlen_t i = 0; i < rec->n; i++) {
    const ntfy_ent *e = &rec->ents[i];
    const uint64_t *w = ent_words(e);
    for (uint32_t j = 0; j < e->n; j++) {
      if (w[j] == 0) continue;
      size_t s = NTFY_HASH(w[j]);
      while (keys[s] != 0) s = (s + 1) & mask;
      keys[s] = w[j];
      vals[s] = i;
    }
  }
  for (R_xlen_t k = 0; k < T; k++) {
    if (nw[k] == 0) continue;
    size_t s = NTFY_HASH(nw[k]);
    while (keys[s] != 0) {
      if (keys[s] == nw[k]) return vals[s];
      s = (s + 1) & mask;
    }
  }
#undef NTFY_HASH
  return -1;
}

#ifdef MIZU_TEST_HOOKS
SEXP mizu_test_pool_notify_conflict_path(SEXP xp) {
  mizu_r_handle *h = mizu_r_handle_get(xp, mizu_ntfy_pool_tag, "pool");
  return Rf_ScalarInteger(h->notify == NULL ? 0 : h->notify->conflict_path);
}
#endif

static uint64_t ntfy_task_word(SEXP xp, const mizu_r_handle *h) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_task_tag)
    Rf_error("mizu: not a task handle");
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  if (word == 0) Rf_error("mizu: task handle is closed");
  if ((mizu_r_handle *) R_ExternalPtrAddr(R_ExternalPtrProtected(xp)) != h)
    Rf_error("mizu: task handles must belong to the same pool handle");
  return (uint64_t) word;
}

NORET static void ntfy_refuse_enroll(ntfy_mode mode, ntfy_mode held) {
  if (mode == NTFY_TASK)
    Rf_error("mizu: task is enrolled in a pending %s and refuses a second "
             "promise — one consumer per result", ntfy_labels[held]);
  Rf_error("mizu: %s refuses a task with a pending consumer (%s) — one "
           "consumer per result", ntfy_labels[mode], ntfy_labels[held]);
}

/* The blocking collect verbs' refusal (verbs_pool.c, after the unpack): a
   task enrolled with an async consumer refuses, naming it. Free when
   nothing is enrolled — the common case costs one pointer test. */
void mizu_r_notify_refuse(mizu_r_handle *h, const mizu_task *ts, size_t n) {
  mizu_r_notify *rec = h->notify;
  if (rec == NULL || rec->n == 0) return;
  R_xlen_t i = ntfy_reg_conflict(rec, (const uint64_t *) ts, (R_xlen_t) n);
  if (i >= 0)
    Rf_error("mizu: task has a pending consumer (%s) and refuses a blocking "
             "collect — one consumer per result",
             ntfy_labels[rec->ents[i].mode]);
}

/* Enroll a waiter env on its pool's registry: tasks the handle list (a
   map passes its runner handles, NULL for a never-submitted slot, and
   the morsel wrap), mode NTFY_*. Call-site errors (a conflict, a stale
   or foreign handle, an unarmable submitter) raise here, ahead of the
   promise action. Returns TRUE when the waiter is terminal already and
   was NOT registered — the caller settles it directly — else FALSE with
   the waiter registered, announced, and the endpoint armed.
   A pre-announce probe validates every live word before returning an
   already-terminal verdict, without a notify record, endpoint or registry
   entry. The pending order is announce -> terminal probe (a publish that
   already landed: no arm, no entry) -> arm -> register -> re-check (the
   parker transplant: a publish between the probe and the arm saw the word
   unarmed and signalled nothing, so it is found here and the entry popped
   again). The core arm runs once per arm
   cycle, on the first enrollment; while armed the enroll fences instead
   (the word either stands, or a publish cleared it with its signal in
   flight, and that signal's drain re-arms and scans the whole
   registry). The arm is sticky — it survives the registry emptying and
   drops only on a wake that finds nothing enrolled — so the fence path
   is the common one. Any unwind after the first announce withdraws it,
   removes a partially registered entry and rolls back a fresh arm cycle. */
typedef struct {
  mizu_r_handle *h;
  mizu_pool *p;
  SEXP state;
  SEXP w;
  uint64_t *words;
  uint64_t *announce;
  R_xlen_t live;
  ntfy_ent ent;
  int was_armed;
  int announced;
  int registered;
  int words_owned;
} ntfy_enroll_ctx;

static SEXP ntfy_enroll_run(void *d) {
  ntfy_enroll_ctx *c = (ntfy_enroll_ctx *) d;
  mizu_r_handle *h = c->h;
  mizu_pool *p = c->p;
  ntfy_ent *ent = &c->ent;
  const R_xlen_t n = (R_xlen_t) ent->n;
  c->announced = 1;
  if (mizu_pool_task_notify(p, (const mizu_task *) c->announce,
                            (size_t) c->live, 1) != MIZU_OK)
    ntfy_pool_raise(p);
#ifdef MIZU_TEST_HOOKS
  mizu_test_notify_post_announce();
#endif
  if (ent_done(p, ent)) {
    ent_withdraw(p, ent);
    c->announced = 0;
    return Rf_ScalarLogical(1);
  }
  /* the reserve is the allocating step, ahead of the R-side arm: a raise
     here leaves the record as found — never marked armed with the core
     arm still to run, a mismatch the once-per-cycle arm below would not
     heal */
  mizu_r_notify *rec = h->notify != NULL ? h->notify :
    mizu_r_notify_alloc(h, 1);
  ntfy_reg_reserve(rec);
  mizu_r_notify_ensure_armed(h, c->state, 1);
  if (!c->was_armed) {
#ifdef MIZU_TEST_HOOKS
    mizu_test_notify_endpoint_failure();
#endif
    if (mizu_pool_notify_arm(p, 1) != MIZU_OK) ntfy_pool_raise(p);
  } else {
    /* already armed: the word either stands, or a publish cleared it with
       its signal in flight, and that signal's drain re-arms and scans the
       whole registry (only the new entry is re-checked below). The fence
       keeps the announce -> re-check pairing the core arm provided: the
       announce stores above must order before the re-check's state loads
       against the publisher's CAS -> waiter_slot load. */
    atomic_thread_fence(memory_order_seq_cst);
  }
  if (n > 1) {
    ent->words = malloc((size_t) n * sizeof(uint64_t));
    if (ent->words == NULL) {
      ent->words = c->words;
      Rf_error("mizu: allocation failure");
    }
    c->words_owned = 1;
    memcpy(ent->words, c->words, (size_t) n * sizeof(uint64_t));
  }
  rec->ents[rec->n] = *ent;
  SET_VECTOR_ELT(rec->ws, rec->n, c->w);
  rec->n++;
  rec->nwords += (size_t) n;
  c->registered = 1;
  c->words_owned = 0;
  if (ent_done(p, &rec->ents[rec->n - 1])) {
    ent_withdraw(p, &rec->ents[rec->n - 1]);
    c->announced = 0;
    ntfy_reg_drop(h, rec->n - 1);
    c->registered = 0;
    return Rf_ScalarLogical(1);
  }
  return Rf_ScalarLogical(0);
}

static void ntfy_enroll_clean(void *d, Rboolean jump) {
  if (!jump) return;
  ntfy_enroll_ctx *c = (ntfy_enroll_ctx *) d;
  mizu_r_notify *rec = c->h->notify;
  ntfy_ent *ent = &c->ent;
  ntfy_ent *skip = NULL;
  R_xlen_t index = -1;
  if (c->registered && rec != NULL) {
    for (R_xlen_t i = 0; i < rec->n; i++) {
      if (VECTOR_ELT(rec->ws, i) != c->w) continue;
      index = i;
      ent = skip = &rec->ents[i];
      break;
    }
    /* A reentrant detach already withdrew and freed the entry. */
    if (index < 0) c->announced = 0;
  }
  if (c->announced) ent_withdraw_shared(c->p, ent, rec, skip);
  if (index >= 0) {
    ntfy_reg_drop(c->h, index);
  } else if (c->words_owned) {
    free(c->ent.words);
  }
  if (!c->was_armed && (rec == NULL || rec->n == 0))
    mizu_r_notify_disarm(c->h);
}

SEXP mizu_pool_notify_enroll(SEXP pool_xp, SEXP state, SEXP w, SEXP tasks,
                             SEXP mode_sexp, SEXP wrap) {
  mizu_r_handle *h = mizu_r_handle_get(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_pool *p = (mizu_pool *) h->core;
  if (TYPEOF(state) != ENVSXP || TYPEOF(w) != ENVSXP)
    Rf_error("mizu: expected a notify state env and a waiter env");
  const ntfy_mode mode = (ntfy_mode) Rf_asInteger(mode_sexp);
  if (mode < NTFY_TASK || mode > NTFY_MAP) Rf_error("mizu: invalid waiter mode");
  if (TYPEOF(tasks) != VECSXP || XLENGTH(tasks) == 0)
    Rf_error("mizu: tasks must be a non-empty list of task handles");
  const R_xlen_t n = XLENGTH(tasks);
  if (n > UINT32_MAX) Rf_error("mizu: too many task handles");
  uint64_t *words = (uint64_t *) R_alloc((size_t) n, sizeof(uint64_t));
  R_xlen_t live = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP xp = VECTOR_ELT(tasks, i);
    if (mode == NTFY_MAP && xp == R_NilValue) {
      words[i] = 0;
      continue;
    }
    words[i] = ntfy_task_word(xp, h);
    live++;
  }
  R_xlen_t held = ntfy_reg_conflict(h->notify, words, n);
  if (held >= 0) ntfy_refuse_enroll(mode, h->notify->ents[held].mode);
  /* a map whose runners were all dropped: nothing can publish */
  if (live == 0) return Rf_ScalarLogical(1);
  ntfy_ent ent = { mode, (uint32_t) n, words[0], n > 1 ? words : NULL,
                   mode == NTFY_MAP ? wrap : R_NilValue };
  if (ent_pre_done(p, &ent)) return Rf_ScalarLogical(1);
  uint64_t *announce = words;
  if (live < n) {
    announce = (uint64_t *) R_alloc(live, sizeof(uint64_t));
    R_xlen_t j = 0;
    for (R_xlen_t i = 0; i < n; i++)
      if (words[i] != 0) announce[j++] = words[i];
  }
  ntfy_enroll_ctx c = {
    .h = h, .p = p, .state = state, .w = w, .words = words,
    .announce = announce, .live = live, .ent = ent,
    .was_armed = h->notify != NULL && h->notify->armed
  };
  return R_UnwindProtect(ntfy_enroll_run, &c, ntfy_enroll_clean, &c, NULL);
}

/* The task waiters' batch collect: claim every word in one core call,
   values into vals (the anchor roots the read products — set and reset by
   the caller under this unwind protection). A per-item failure stops the
   core verb at fail_out: box it from the handle record as mizu_caught (the
   single settle's tryflag = 2 discipline — decline stash first, the read
   hook's own box products ride the batch untouched) and resume the batch
   at the next index. A hoisted failure names no item (fail_out unset —
   unreachable here: the scan armed the pool on this thread), and the
   initialized zero degrades to boxing every remaining item with the
   recorded condition. */
struct ntfy_batch {
  mizu_r_handle *h;
  mizu_pool *p;
  mizu_task *ts;
  void **vals;
  R_xlen_t n;
};

static SEXP ntfy_batch_run(void *d) {
  struct ntfy_batch *b = (struct ntfy_batch *) d;
  R_xlen_t i0 = 0;
  while (i0 < b->n) {
    size_t fail = 0;
    if (mizu_pool_collect_terminal(b->p, b->ts + i0, (size_t) (b->n - i0),
                                   b->vals + i0, NULL, &fail) == MIZU_OK)
      break;
    const R_xlen_t fi = i0 + (R_xlen_t) fail;
    if (fi >= b->n) break;
    SEXP cond = PROTECT(mizu_r_pool_collect_cond(b->h, b->p));
    SEXP box = PROTECT(mizu_caught(cond));
    mizu_r_batch_anchor_push(box);
    b->vals[fi] = (void *) box;
    UNPROTECT(2);
    /* the decline slot holds this item's stash: a later item's plain
       failure must not re-read it */
    SET_VECTOR_ELT(b->h->prot, b->h->decline_slot, R_NilValue);
    i0 = fi + 1;
  }
  return R_NilValue;
}

static void ntfy_batch_clean(void *d, Rboolean jump) {
  (void) d;
  (void) jump;
  mizu_r_batch_anchor_set(NULL);
}

/* The per-wake scan (the drain): re-arm the edge the waking publish
   cleared, then collect up to max settled waiters in registry order —
   unlinked, their announces withdrawn. A re-arm of a continuously armed
   word is a load and a fence, so the drain's loop of scan-settle-scan ends
   on the empty scan that proves the re-armed word saw nothing. The arm is
   sticky: a drain that worked leaves it standing for the next enrollment
   (pymizu measured an arm+disarm pair at a quarter of its sequential
   collect_async row); only a wake that finds nothing enrolled at all
   disarms — the worked flag tells that spurious first scan from the
   drain's own closing scan. Lenient on a released pool (the empty list):
   a queued drain may outlive its handle.
   Settled task waiters collect in one batch ahead of the unlink: the
   single collect's per-task ceremony (the extptr unwrap, the conflict
   walk over the registry) is wasted work here — the scan proved every
   word terminal and enrolled. Each value attaches to its waiter env as
   `value` (a mizu_caught box on failure), so R settles without a collect
   of its own; a word the batch left live (the DIED take-back: the slot
   runs again) keeps its entry enrolled. Collective and map waiters settle
   R-side — one gather per collection already. */
SEXP mizu_pool_notify_scan(SEXP pool_xp, SEXP max_sexp) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_handle *h = mizu_r_handle_peek(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_r_notify *rec = h == NULL ? NULL : h->notify;
  const int max = Rf_asInteger(max_sexp);
  if (rec == NULL || max <= 0) return Rf_allocVector(VECSXP, 0);
  if (rec->n == 0) {
    if (!rec->worked) mizu_r_notify_disarm(h);
    rec->worked = 0;
    return Rf_allocVector(VECSXP, 0);
  }
  mizu_pool *p = (mizu_pool *) h->core;
  if (mizu_pool_notify_arm(p, 1) != MIZU_OK) {
    /* a released pool (a stop landed behind a queued drain): disarm and
       report nothing, as the empty-registry branch does — the stop's own
       flush is what settles the waiters */
    mizu_r_notify_disarm(h);
    return Rf_allocVector(VECSXP, 0);
  }
  const R_xlen_t lim = max < rec->n ? max : rec->n;
  R_xlen_t *sel = (R_xlen_t *) R_alloc(rec->n, sizeof(R_xlen_t));
  R_xlen_t nsel = 0, ntask = 0;
  for (R_xlen_t i = 0; i < rec->n && nsel < lim; i++) {
    if (!ent_done(p, &rec->ents[i])) continue;
    if (rec->ents[i].mode == NTFY_TASK) ntask++;
    sel[nsel++] = i;
  }
  if (nsel == 0) return Rf_allocVector(VECSXP, 0);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, nsel));
  SEXP anchor = PROTECT(Rf_allocVector(VECSXP, ntask));
  SEXP vvals = PROTECT(Rf_allocVector(VECSXP, ntask));
  if (ntask > 0) {
    mizu_task *ts = (mizu_task *) R_alloc(ntask, sizeof(mizu_task));
    void **vals = (void **) R_alloc(ntask, sizeof(void *));
    R_xlen_t c = 0;
    for (R_xlen_t k = 0; k < nsel; k++) {
      const ntfy_ent *e = &rec->ents[sel[k]];
      if (e->mode != NTFY_TASK) continue;
      mizu_task t = { ent_words(e)[0] };
      ts[c++] = t;
    }
    mizu_r_recv_begin(h);
    mizu_r_batch_anchor_set(anchor);
    struct ntfy_batch b = { h, p, ts, vals, ntask };
    R_UnwindProtect(ntfy_batch_run, &b, ntfy_batch_clean, &b, NULL);
    /* root the products in vvals past the anchor's reset: R_UnboundValue
       marks a word the batch left live (the DIED take-back — its waiter
       stays enrolled) */
    for (R_xlen_t t = 0; t < ntask; t++)
      SET_VECTOR_ELT(vvals, t,
                     vals[t] == NULL ? R_UnboundValue : (SEXP) vals[t]);
  }
  R_xlen_t s = 0, c = 0, j = 0, nout = 0;
  for (R_xlen_t i = 0; i < rec->n; i++) {
    ntfy_ent *e = &rec->ents[i];
    if (s < nsel && i == sel[s]) {
      s++;
      int keep = 0;
      if (e->mode == NTFY_TASK) {
        SEXP v = VECTOR_ELT(vvals, c++);
        if (v == R_UnboundValue) {
          keep = 1;
        } else {
          Rf_defineVar(mizu_ntfy_value_sym, v, VECTOR_ELT(rec->ws, i));
        }
      }
      if (!keep) {
        SET_VECTOR_ELT(out, nout++, VECTOR_ELT(rec->ws, i));
        ent_withdraw(p, e);
        rec->nwords -= e->n;
        free(e->words);
        continue;
      }
    }
    if (j != i) {
      rec->ents[j] = *e;
      SET_VECTOR_ELT(rec->ws, j, VECTOR_ELT(rec->ws, i));
    }
    j++;
  }
  for (R_xlen_t i = j; i < rec->n; i++) SET_VECTOR_ELT(rec->ws, i, R_NilValue);
  rec->n = j;
  if (nout > 0) rec->worked = 1;
  if (nout < nsel) out = Rf_lengthgets(out, (R_len_t) nout);
  UNPROTECT(3);
  return out;
}

/* The stop-time flush: every enrolled waiter unlinked in registry order,
   announces withdrawn, the registry disarmed — the R half rejects them
   with the stopped condition. Total on a released pool: ent_withdraw's
   probes read FREE and skip. */
SEXP mizu_pool_notify_flush(SEXP pool_xp) {
  MIZU_R_ASSERT(mizu_notify_on_main());
  mizu_r_handle *h = mizu_r_handle_peek(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_r_notify *rec = h == NULL ? NULL : h->notify;
  if (rec == NULL || rec->n == 0) return Rf_allocVector(VECSXP, 0);
  mizu_pool *p = (mizu_pool *) h->core;
  const R_xlen_t n = rec->n;
  SEXP out = PROTECT(Rf_allocVector(VECSXP, n));
  for (R_xlen_t i = 0; i < n; i++) {
    SET_VECTOR_ELT(out, i, VECTOR_ELT(rec->ws, i));
    SET_VECTOR_ELT(rec->ws, i, R_NilValue);
    ent_withdraw(p, &rec->ents[i]);
    free(rec->ents[i].words);
  }
  rec->n = 0;
  rec->nwords = 0;
  mizu_r_notify_disarm(h);
  UNPROTECT(1);
  return out;
}

/* Unlink a waiter by identity (its timeout fired): announces withdrawn,
   TRUE; FALSE when it already settled. */
SEXP mizu_pool_notify_remove(SEXP pool_xp, SEXP w) {
  mizu_r_handle *h = mizu_r_handle_peek(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_r_notify *rec = h == NULL ? NULL : h->notify;
  if (rec == NULL) return Rf_ScalarLogical(0);
  for (R_xlen_t i = 0; i < rec->n; i++) {
    if (VECTOR_ELT(rec->ws, i) != w) continue;
    ent_withdraw((mizu_pool *) h->core, &rec->ents[i]);
    ntfy_reg_drop(h, i);
    return Rf_ScalarLogical(1);
  }
  return Rf_ScalarLogical(0);
}

/* The waiter env enrolled on a task, or NULL (as.promise's cached-promise
   lookup). Lenient: a closed task or pool has no waiter. */
SEXP mizu_pool_notify_find(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_ntfy_task_tag)
    Rf_error("mizu: not a task handle");
  uintptr_t word = (uintptr_t) R_ExternalPtrAddr(xp);
  mizu_r_handle *h =
    (mizu_r_handle *) R_ExternalPtrAddr(R_ExternalPtrProtected(xp));
  if (word == 0 || h == NULL || h->notify == NULL) return R_NilValue;
  R_xlen_t i = ntfy_reg_find(h->notify, (uint64_t) word);
  return i < 0 ? R_NilValue : VECTOR_ELT(h->notify->ws, i);
}

/* The registry size (tests). */
SEXP mizu_pool_notify_count(SEXP pool_xp) {
  mizu_r_handle *h = mizu_r_handle_peek(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_r_notify *rec = h == NULL ? NULL : h->notify;
  return Rf_ScalarInteger(rec == NULL ? 0 : (int) rec->n);
}

#ifdef MIZU_TEST_HOOKS
SEXP mizu_test_pool_notify_state(SEXP pool_xp) {
  mizu_r_handle *h = mizu_r_handle_peek(pool_xp, mizu_ntfy_pool_tag, "pool");
  mizu_r_notify *rec = h == NULL ? NULL : h->notify;
  return Rf_ScalarInteger(rec == NULL ? 0 : rec->armed ? 2 : 1);
}
#endif
