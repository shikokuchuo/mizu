










#include <stdlib.h>
#include <stdio.h>
#include <stddef.h>
#include "internal.h"






typedef struct {
  mizu_pool_hdr hdr;
  unsigned char *base;
  mizu_wk_slot *wk;
  mizu_sub_slot *sub;
  unsigned char *results;
  _Atomic uint64_t *parked_workers;
  mizu_parker *pks;
  intptr_t *live_all;
  _Atomic int *reap_owner;
  _Atomic uint64_t force_pending;
  _Atomic int64_t force_pid[MIZU_MAX_WORKERS];
  _Atomic uint64_t sub_force_pending;
  _Atomic int64_t sub_force_pid[MIZU_MAX_SUBMITTERS];
  int split_waiter;
  const char *region_name;
  const char *livedir;
  _Atomic(mizu_notify_tx *) *_Atomic ntfy_tx;
  _Atomic int ntfy_lock;
  _Atomic uint64_t stat_notify_sends;
} pool_reap_view;



struct mizu_reap_ctx_s {
  pool_reap_view *view;
  uint32_t slot;
};

#ifdef MIZU_DEBUG
typedef struct {
  uint32_t depth;
  uint32_t rs_index;
  uint64_t seq;
  uint64_t task_id;
  uint16_t sub_slot;
  int published;
  int recovery;
} pool_exec_state;
#endif

struct mizu_pool_s {
  struct mizu_handle_s h;
  mizu_shm shm;
  mizu_pool_hdr hdr;
  unsigned char *base;
  mizu_role role;
  int released;
  long self_pid;
  int wk_slot;
  int sub_slot;
  uint32_t inline_entry;
  uint32_t inline_rs;
  mizu_trace_fn trace;
  void *trace_ctx;

  mizu_wk_slot *wk;
  mizu_sub_slot *sub;
  _Atomic uint64_t *inj_ready;
  _Atomic uint64_t *full_waiters;
  _Atomic uint32_t *shutdown;
  _Atomic uint64_t *parked_workers;
  _Atomic uint32_t *help_wanted;
  unsigned char *rings;
  unsigned char *deques;
  unsigned char *results;

  mizu_parker *pks;
  int pk_ok;

  intptr_t live_self;
  intptr_t live_sub;
  intptr_t live_owner;
  intptr_t *live_all;
  char livedir[MIZU_PATH_BUF];






  mizu_death_watch **wk_watch;
  _Atomic int *wk_dead;
  struct mizu_reap_ctx_s *reap_ctx;
  _Atomic int *reap_owner;


  uint32_t rs_cursor;
  uint64_t task_counter;
  int64_t inj_ltail;
  int64_t inj_cached_head;







  mizu_keeper *keepers;
  mizu_keeper *sub_keepers;
  uint32_t keepers_n;
  uint32_t sub_keepers_n;




  _Atomic uint64_t *rel_pending;
  uint32_t rel_words;
  _Atomic uint32_t rel_dirty;


  unsigned char *scratch;
  uint32_t scan_start;
  uint64_t claims;
  uint64_t rng;
  int announced;

  int help_depth;
#ifdef MIZU_DEBUG
  pool_exec_state exec;
#endif




  int in_eval;
  uint32_t cur_rs_index;
  uint64_t cur_seq, cur_task_id;
  uint16_t cur_sub_slot;
  uint32_t probe_streak;
  uint32_t probe_victim;
  struct mizu_rk_s { uint32_t idx; uint64_t seq; } *rk;
  uint32_t *rk_pos;
  uint32_t rk_n, rk_cursor;


  uint64_t st_tasks, st_steals, st_inj, st_parks, st_helps;



  uint64_t scan_budget_ns;
  uint64_t collect_budget_ns;
  uint64_t st_collect_parks;

  _Atomic int owner_dead;
  mizu_death_watch *watch;






  mizu_notify_ep *ntfy_ep;
  mizu_notify_watch *ntfy_watch;
  mizu_death_watch *ntfy_dwatch;
  _Atomic int ntfy_armed;



  pool_reap_view rv;
};

MIZU_STATIC_ASSERT(offsetof(struct mizu_pool_s, h) == 0,
                   "the generic handle view prefixes a pool handle");



static uint64_t pool_ring_bytes(const mizu_pool_hdr *h) {
  return MIZU_INJ_META_SIZE + (uint64_t) h->inj_cap * h->slot;
}





static uint64_t pool_align128(uint64_t off) {
  return (off + 127) & ~(uint64_t) 127;
}

MIZU_STATIC_ASSERT(sizeof(mizu_wk_slot) % 128 == 0 &&
                   sizeof(mizu_sub_slot) % 128 == 0,
                   "registry slots preserve 128-byte alignment");
MIZU_STATIC_ASSERT(MIZU_TIER_SIZE % 128 == 0,
                   "the pool tier preserves 128-byte alignment");
MIZU_STATIC_ASSERT(MIZU_INJ_META_SIZE % 128 == 0,
                   "injection metadata preserves 128-byte alignment");
MIZU_STATIC_ASSERT(MIZU_CTRL_SIZE % 128 == 0,
                   "the pool control block preserves 128-byte alignment");



static uint64_t pool_fixed_size(const mizu_pool_hdr *h) {
  uint64_t off = pool_align128(sizeof(mizu_pool_hdr));
  off += (uint64_t) h->max_workers * sizeof(mizu_wk_slot);
  off = pool_align128(off);
  off += (uint64_t) h->max_submitters * sizeof(mizu_sub_slot);
  off = pool_align128(off);
  off += MIZU_TIER_SIZE;
  off = pool_align128(off);
  off += (uint64_t) h->max_submitters * pool_ring_bytes(h);
  off = pool_align128(off);
  off += (uint64_t) h->max_workers * ((uint64_t) h->deque_cap * h->slot);
  off = pool_align128(off);
  off += (uint64_t) h->result_slots * h->slot;
  off = pool_align128(off);
  off += MIZU_CTRL_SIZE;
  return off;
}

static void pool_wire(mizu_pool *p) {
  unsigned char *b = (unsigned char *) p->shm.addr;
  const mizu_pool_hdr *h = &p->hdr;
  p->base = b;
  p->inline_entry = h->slot - (uint32_t) sizeof(mizu_entry_hdr);
  p->inline_rs = h->slot - (uint32_t) sizeof(mizu_rs_hdr);

  size_t off = (size_t) pool_align128(sizeof(mizu_pool_hdr));
  p->wk = (mizu_wk_slot *) (b + off);
  off = (size_t) pool_align128(
    (uint64_t) off + (uint64_t) h->max_workers * sizeof(mizu_wk_slot));
  p->sub = (mizu_sub_slot *) (b + off);
  off = (size_t) pool_align128(
    (uint64_t) off + (uint64_t) h->max_submitters * sizeof(mizu_sub_slot));
  p->inj_ready = (_Atomic uint64_t *) (b + off + MIZU_TIER_READY_OFF);
  p->full_waiters = (_Atomic uint64_t *) (b + off + MIZU_TIER_FULL_OFF);
  off = (size_t) pool_align128((uint64_t) off + MIZU_TIER_SIZE);
  p->rings = b + off;
  off = (size_t) pool_align128(
    (uint64_t) off + (uint64_t) h->max_submitters * pool_ring_bytes(h));
  p->deques = b + off;
  off = (size_t) pool_align128(
    (uint64_t) off +
    (uint64_t) h->max_workers * ((uint64_t) h->deque_cap * h->slot));
  p->results = b + off;
  off = (size_t) pool_align128(
    (uint64_t) off + (uint64_t) h->result_slots * h->slot);
  p->shutdown = (_Atomic uint32_t *) (b + off + MIZU_CTRL_SHUTDOWN_OFF);
  p->parked_workers = (_Atomic uint64_t *) (b + off + MIZU_CTRL_PARKED_OFF);
  p->help_wanted = (_Atomic uint32_t *) (b + off + MIZU_CTRL_HELP_OFF);

  p->rv.hdr = p->hdr;
  p->rv.base = p->base;
  p->rv.wk = p->wk;
  p->rv.sub = p->sub;
  p->rv.results = p->results;
  p->rv.parked_workers = p->parked_workers;
  p->rv.live_all = p->live_all;
  p->rv.reap_owner = p->reap_owner;
  p->rv.region_name = p->shm.name;
  p->rv.livedir = p->livedir;
}



static unsigned char *pool_ring(const mizu_pool *p, uint32_t s) {
  return p->rings + (size_t) s * pool_ring_bytes(&p->hdr);
}

static _Atomic int64_t *ring_tail(unsigned char *r) {
  return (_Atomic int64_t *) (r + MIZU_INJ_TAIL_OFF);
}

static _Atomic int64_t *ring_head(unsigned char *r) {
  return (_Atomic int64_t *) (r + MIZU_INJ_HEAD_OFF);
}

static unsigned char *ring_entry(mizu_pool *p, unsigned char *r, uint64_t i) {
  return r + MIZU_INJ_META_SIZE +
    (i & ((uint64_t) p->hdr.inj_cap - 1)) * p->hdr.slot;
}

static mizu_rs_hdr *pool_rs(const mizu_pool *p, uint32_t idx) {
  return (mizu_rs_hdr *) (p->results + (size_t) idx * p->hdr.slot);
}

static unsigned char *deque_entry_at(mizu_pool *p, mizu_wk_slot *w, int64_t i) {
  return p->base + w->deque_buf_off +
    ((uint64_t) i & ((uint64_t) w->deque_cap - 1)) * p->hdr.slot;
}

static int deque_nonempty(mizu_wk_slot *w) {
  return atomic_load_explicit(&w->deque_top, memory_order_acquire) <
    atomic_load_explicit(&w->deque_bottom, memory_order_acquire);
}

const char *mizu_pool_hdr_validate(const void *region, size_t region_size,
                                  mizu_pool_hdr *out) {
  if (region_size < 64)
    return "region is smaller than a pool header";
  if (region_size > MIZU_REGION_SIZE_MAX)
    return "pool region exceeds the 2^46-byte layout bound";
  mizu_pool_hdr h;
  memcpy(&h, region, sizeof(h));

  h.worker_ident = 0;
  if (h.magic != MIZU_POOL_MAGIC)
    return "bad magic: not a mizu pool region";
  if (h.version != MIZU_ABI_VERSION)
    return "ABI version mismatch: participant and controller were built "
           "against different mizu wire formats";
  if (h.max_workers == 0 || h.max_workers > MIZU_MAX_WORKERS ||
      h.max_submitters == 0 || h.max_submitters > MIZU_MAX_SUBMITTERS)
    return "registry capacities out of range";
  if ((h.inj_cap & (h.inj_cap - 1)) != 0 || h.inj_cap < MIZU_QUEUE_CAP_MIN ||
      h.inj_cap > MIZU_QUEUE_CAP_MAX ||
      (h.deque_cap & (h.deque_cap - 1)) != 0 ||
      h.deque_cap < MIZU_QUEUE_CAP_MIN || h.deque_cap > MIZU_QUEUE_CAP_MAX ||
      (h.slot & (h.slot - 1)) != 0 || h.slot < MIZU_POOL_SLOT_MIN ||
      h.slot > MIZU_SLOT_SIZE_MAX)
    return "queue capacities or slot size are not valid powers of two";
  if (h.result_slots == 0 || h.result_slots > MIZU_RS_SLOTS_MAX ||
      h.result_slots % h.max_submitters != 0)
    return "result slots are out of range or not a multiple of the "
           "submitter capacity";
  if (pool_fixed_size(&h) > region_size)
    return "pool sections exceed the mapped region";
  if (h.livedir_offset > region_size ||
      h.livedir_size > region_size - h.livedir_offset ||
      h.livedir_size == 0 || h.livedir_size > MIZU_LIVEDIR_MAX)
    return "liveness-dir string is missing or lies outside the region";
  if (out != NULL) *out = h;
  return NULL;
}



static mizu_parker *pool_wk_pk(mizu_pool *p, uint32_t i) {
  return &p->pks[i];
}

static mizu_parker *pool_sub_pk(mizu_pool *p, uint32_t j) {
  return &p->pks[p->hdr.max_workers + j];
}





static int pool_parkers_attach(mizu_pool *p, int create) {
  uint32_t mw = p->hdr.max_workers, ms = p->hdr.max_submitters;
  p->pks = calloc(mw + ms, sizeof(mizu_parker));
  if (p->pks == NULL) return -1;
  for (uint32_t i = 0; i < mw + ms; i++) {
    _Atomic uint32_t *epoch = i < mw ? &p->wk[i].park_epoch
                                     : &p->sub[i - mw].park_epoch;
    if (mizu_parker_attach(&p->pks[i], epoch, p->shm.name, (int) i,
                          create) != 0) {
      for (uint32_t k = 0; k < i; k++) mizu_parker_detach(&p->pks[k]);
      free(p->pks);
      p->pks = NULL;
      return -1;
    }
  }
  p->pk_ok = 1;
  p->rv.pks = p->pks;
  return 0;
}

typedef enum { POOL_LIVE_WK, POOL_LIVE_SUB, POOL_LIVE_OWNER } pool_live_kind;



static int pool_live_path(mizu_pool *p, char *buf, size_t size,
                          pool_live_kind kind, uint32_t idx) {
  const char *suffix = p->shm.name + strlen(MIZU_PREFIX_LITERAL);
  int n = -1;
  switch (kind) {
  case POOL_LIVE_WK:
    n = snprintf(buf, size, "%s/mizu_%s.wk.%u", p->livedir, suffix, idx);
    break;
  case POOL_LIVE_SUB:
    n = snprintf(buf, size, "%s/mizu_%s.sub.%u", p->livedir, suffix, idx);
    break;
  case POOL_LIVE_OWNER:
    n = snprintf(buf, size, "%s/mizu_%s.owner", p->livedir, suffix);
    break;
  }
  return (n > 0 && (size_t) n < size) ? 0 : -1;
}






static int pool_probe_dead(const char *path, uint64_t dev, uint64_t ino,
                          intptr_t *h_out) {
  if (mizu_live_open_existing(path, h_out) != 0) return 0;
  uint64_t d, i;
  if (mizu_live_ident(*h_out, &d, &i) != 0 || d != dev || i != ino ||
      mizu_live_try(*h_out) != MIZU_LIVE_ACQUIRED) {
    mizu_live_close(*h_out);
    return 0;
  }
  return 1;
}





typedef struct {
  pool_reap_view *view;
  uint32_t slot;
  intptr_t lock;
  _Atomic int *owner;
  int close_on_release;
  int held;
} pool_reap;

static void pool_reap_init(pool_reap *r, pool_reap_view *view, uint32_t slot,
                           intptr_t lock, _Atomic int *owner,
                           int close_on_release) {
  r->view = view;
  r->slot = slot;
  r->lock = lock;
  r->owner = owner;
  r->close_on_release = close_on_release;
  r->held = 0;
}

static void pool_reap_adopt(pool_reap *r) {
  MIZU_ASSERT(!r->held);
  r->held = 1;
}

static int pool_reap_acquire(pool_reap *r) {
  MIZU_ASSERT(!r->held);
  if (mizu_live_try(r->lock) != MIZU_LIVE_ACQUIRED) return 0;
  r->held = 1;
  return 1;
}

static void pool_reap_unlock(pool_reap *r) {
  if (!r->held) return;
  if (r->close_on_release) mizu_live_close(r->lock);
  else mizu_live_unlock(r->lock);
  r->held = 0;
}

static void pool_reap_release(pool_reap *r) {
  pool_reap_unlock(r);
  if (r->owner != NULL) {
    atomic_store_explicit(r->owner, 0, memory_order_release);
    r->owner = NULL;
  }
}

static intptr_t pool_reap_transfer(pool_reap *r) {
  MIZU_ASSERT(r->held && r->owner == NULL);
  r->held = 0;
  return r->lock;
}



static void pool_unpark_sub(mizu_pool *p, uint32_t j);
static void pool_unpark_result_waiter(mizu_pool *p, mizu_rs_hdr *rs);
static void pool_unpark_keeper_drop(mizu_pool *p, int32_t w);
static void pool_unpark_one_worker(mizu_pool *p);
static void pool_fail_in_flight(mizu_pool *p, mizu_wk_slot *w);
static void pool_fail_executing(mizu_pool *p, uint32_t slot);
static int pool_reaping_free(mizu_wk_slot *w);
static void pool_reaping_sweep(mizu_pool *p);
static int pool_probe_worker(mizu_pool *p, uint32_t slot);
static void pool_reap_submitter(pool_reap *r);
static void pool_probe_submitter(mizu_pool *p, uint32_t j);
static int pool_split_waiter(const mizu_pool *p);
static int pool_rel_alloc(mizu_pool *p, uint32_t n);
static void pool_rel_defer(mizu_pool *p, uint32_t idx);
static void pool_force_defer(mizu_pool *p, uint32_t slot, int64_t pid);
static void pool_sub_force_defer(mizu_pool *p, uint32_t slot, int64_t pid);
static void pool_force_drain(mizu_pool *p);
static void pool_deferred_drain(mizu_pool *p);
static void pool_orphan_teardown_try(mizu_pool *p);
static void pool_idle_sweep(mizu_pool *p);
static int pool_execute(mizu_pool *p, int catching);
static void pool_announce(mizu_pool *p);
static void pool_stats_publish(mizu_pool *p);
static int pool_watch_workers(mizu_pool *p, const uint32_t *slots, size_t n);
static int pool_watch_owner(mizu_pool *p, mizu_parker *own_pk);








static inline int rs_cas(mizu_rs_hdr *rs, uint64_t *expected,
                         uint64_t desired) {
  return atomic_compare_exchange_strong_explicit(&rs->state, expected,
                                                 desired,
                                                 memory_order_seq_cst,
                                                 memory_order_acquire);
}

static inline uint64_t rs_load(const mizu_rs_hdr *rs) {
  return atomic_load_explicit(&rs->state, memory_order_acquire);
}









static inline void rs_stamp_pid(mizu_rs_hdr *rs, int64_t seen,
                                int64_t pid) {
  (void) atomic_compare_exchange_strong_explicit(&rs->claimant_pid, &seen,
                                                 pid, memory_order_release,
                                                 memory_order_relaxed);
}









static void pool_release_sub(mizu_pool *p) {
  if (p->sub_slot < 0 || p->base == NULL) return;
  mizu_sub_slot *s = &p->sub[p->sub_slot];
  if (atomic_load_explicit(&s->status, memory_order_acquire) !=
      MIZU_SUB_LIVE)
    return;
  for (uint32_t k = 0; k < s->rs_count; k++)
    if (mizu_rs_live(mizu_rs_st(rs_load(pool_rs(p, s->rs_start + k)))))
      return;
  for (uint32_t k = 0; k < s->rs_count; k++) {
    mizu_rs_hdr *rs = pool_rs(p, s->rs_start + k);
    for (;;) {
      uint64_t cur = rs_load(rs);
      if (mizu_rs_collectible(mizu_rs_st(cur))) {
        if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE)))
          continue;
        pool_unpark_keeper_drop(p, mizu_rs_wk(cur));
      }
      break;
    }
  }
  int32_t expected = MIZU_SUB_LIVE;
  atomic_compare_exchange_strong_explicit(&s->status, &expected,
                                          MIZU_SUB_FREE,
                                          memory_order_seq_cst,
                                          memory_order_relaxed);
}





static void pool_release(mizu_pool *p) {
  if (p->released) return;
  p->released = 1;
  if (p->watch != NULL) {
    mizu_death_watch_stop(p->watch);
    p->watch = NULL;
  }
  if (p->wk_watch != NULL) {


    for (uint32_t i = 0; i < p->hdr.max_workers; i++)
      if (p->wk_watch[i] != NULL) {
        mizu_death_watch_stop(p->wk_watch[i]);
        p->wk_watch[i] = NULL;
      }
  }


  if (p->ntfy_watch != NULL) {
    mizu_notify_watch_stop(p->ntfy_watch);
    p->ntfy_watch = NULL;
  }
  if (p->ntfy_dwatch != NULL) {
    mizu_death_watch_stop(p->ntfy_dwatch);
    p->ntfy_dwatch = NULL;
  }
  if (p->ntfy_ep != NULL) {
    mizu_notify_ep_close(p->ntfy_ep, 1);
    p->ntfy_ep = NULL;
  }
  if (p->rv.ntfy_tx != NULL) {
    for (uint32_t j = 0; j < p->hdr.max_submitters; j++)
      if (p->rv.ntfy_tx[j] != NULL) mizu_notify_tx_close(p->rv.ntfy_tx[j]);
    free(p->rv.ntfy_tx);
    p->rv.ntfy_tx = NULL;
  }



  pool_release_sub(p);
  if (p->pk_ok) {
    uint32_t n = p->hdr.max_workers + p->hdr.max_submitters;
    for (uint32_t i = 0; i < n; i++) mizu_parker_detach(&p->pks[i]);
    p->pk_ok = 0;
  }
  free(p->pks);
  p->pks = NULL;


  mizu_stage_rollback(&p->h);
  mizu_keepers_teardown(&p->h, p->keepers, p->keepers_n);
  mizu_keepers_teardown(&p->h, p->sub_keepers, p->sub_keepers_n);
  mizu_spill_fl_teardown(&p->h, &p->h.fl);
  mizu_oc_teardown(&p->h.oc);
  if (p->shm.addr != NULL) mizu_shm_close_stack(&p->shm, 0);
  p->base = NULL;
  if (p->live_self != 0) {



    if (p->live_all != NULL) {
      uint32_t n = p->hdr.max_workers + p->hdr.max_submitters;
      for (uint32_t i = 0; i < n; i++)
        if (p->live_all[i] == p->live_self) p->live_all[i] = 0;
    }
    mizu_live_close(p->live_self);
    p->live_self = 0;
  }
  if (p->live_sub != 0) {
    mizu_live_close(p->live_sub);
    p->live_sub = 0;
  }
  if (p->live_owner != 0) {
    mizu_live_close(p->live_owner);
    p->live_owner = 0;
  }
  if (p->live_all != NULL) {
    uint32_t n = p->hdr.max_workers + p->hdr.max_submitters;
    for (uint32_t i = 0; i < n; i++)
      if (p->live_all[i] != 0) mizu_live_close(p->live_all[i]);
    free(p->live_all);
    p->live_all = NULL;
  }
  free(p->reap_owner);
  p->reap_owner = NULL;
}


static void pool_shutdown_broadcast(mizu_pool *p) {


  if (p->shutdown == NULL) return;
  atomic_store_explicit(p->shutdown, 1u, memory_order_seq_cst);


  if (!p->pk_ok) return;
  for (uint32_t i = 0; i < p->hdr.max_workers; i++)
    mizu_unpark(pool_wk_pk(p, i));
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++)
    if (atomic_load_explicit(p->full_waiters, memory_order_acquire) &
        (1ull << j))
      pool_unpark_sub(p, j);
  for (uint32_t r = 0; r < p->hdr.result_slots; r++) {
    mizu_rs_hdr *rs = pool_rs(p, r);
    uint64_t cur = rs_load(rs);
    while (mizu_rs_live(mizu_rs_st(cur))) {
      if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_CANCEL))) {


        pool_unpark_result_waiter(p, rs);
        break;
      }
    }
  }
}

static void pool_remove_live_files(mizu_pool *p);

static void pool_unlink_names(mizu_pool *p) {
  mizu_region_unlink(&p->shm);
  pool_remove_live_files(p);
}




static void pool_failed(mizu_pool *p, int created) {
  mizu_err_record_tls(p->h.errcat, "%s", p->h.errmsg);
  if (created) {
    pool_shutdown_broadcast(p);
    pool_unlink_names(p);
  }
  pool_release(p);
  free(p->scratch);
  free(p->keepers);
  free((void *) p->rel_pending);
  free(p->live_all);
  free(p);
}



static mizu_pool *pool_get(mizu_pool *p) {
  if (mizu_handle_check(p != NULL ? &p->h : NULL, p != NULL && p->released,
                        p != NULL ? p->self_pid : 0, "pool") != 0)
    return NULL;
  return p;
}

static mizu_status pool_intr(mizu_pool *p) {
  return mizu_handle_intr(&p->h);
}

static void pool_trace_emit(mizu_pool *p, mizu_trace_event event,
                            uint64_t id) {
  if (p->trace != NULL) p->trace(event, id, p->trace_ctx);
}

mizu_status mizu_pool_set_trace(mizu_pool *p, mizu_trace_fn fn, void *ctx) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  p->trace = fn;
  p->trace_ctx = ctx;
  return MIZU_OK;
}

static int pool_sub_go_live(mizu_pool *p, uint32_t j, uint32_t per) {
  mizu_sub_slot *s = &p->sub[j];
  s->rs_start = j * per;
  s->rs_count = per;
  int32_t expected = MIZU_SUB_FREE;
  return atomic_compare_exchange_strong_explicit(&s->status, &expected,
                                                 MIZU_SUB_LIVE,
                                                 memory_order_seq_cst,
                                                 memory_order_relaxed);
}



static void pool_role_init(mizu_pool *p, int role) {
  p->role = role;
  p->rv.split_waiter = role != MIZU_ROLE_WORKER &&
    (p->h.binding.flags & MIZU_BINDING_SPLIT_WAITER) != 0;
}

static void pool_handle_init(mizu_pool *p, const mizu_binding *b) {
  mizu_handle_init(&p->h, MIZU_HTYPE_POOL, b);
  p->self_pid = mizu_self_pid();
  p->wk_slot = -1;
  p->sub_slot = -1;
  p->scan_budget_ns = MIZU_SPIN_BUDGET_NS;
  p->collect_budget_ns = MIZU_COLLECT_SPIN_BUDGET_NS;
}

mizu_status mizu_pool_create(mizu_pool **out, const mizu_pool_opts *opts,
                           const mizu_binding *b) {
  *out = NULL;
  if (mizu_binding_check(b, "pool") != 0) return MIZU_ERR;
  if (opts == NULL || opts->size != sizeof(*opts)) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "pool options must be initialized with "
                       "mizu_pool_opts_init (size stamp mismatch)");
    return MIZU_ERR;
  }
  uint64_t maxw = opts->max_workers;
  uint64_t maxs = opts->max_submitters;
  uint64_t inj_cap = opts->injection_cap;
  uint64_t deque_cap = opts->per_worker_cap;
  uint64_t rslots = opts->result_slots;
  uint64_t slot = opts->slot_size;
  if (maxw < 1 || maxw > MIZU_MAX_WORKERS) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "max_workers must be between 1 and %d",
                       MIZU_MAX_WORKERS);
    return MIZU_ERR;
  }
  if (maxs < 1 || maxs > MIZU_MAX_SUBMITTERS) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "max_submitters must be between 1 and %d",
                       MIZU_MAX_SUBMITTERS);
    return MIZU_ERR;
  }
  if (!mizu_pow2_u64(inj_cap) || inj_cap < MIZU_QUEUE_CAP_MIN ||
      inj_cap > MIZU_QUEUE_CAP_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "injection_cap must be a power of two between 2 and 2^24");
    return MIZU_ERR;
  }
  if (!mizu_pow2_u64(deque_cap) || deque_cap < MIZU_QUEUE_CAP_MIN ||
      deque_cap > MIZU_QUEUE_CAP_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "per_worker_cap must be a power of two between 2 and 2^24");
    return MIZU_ERR;
  }
  if (!mizu_pow2_u64(slot) || slot < MIZU_POOL_SLOT_MIN ||
      slot > MIZU_SLOT_SIZE_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "slot_size must be a power of two between 128 and 2^20");
    return MIZU_ERR;
  }
  if (rslots < maxs || rslots > MIZU_RS_SLOTS_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "result_slots must be between max_submitters and 2^%d",
                       MIZU_TASK_RS_BITS);
    return MIZU_ERR;
  }
  rslots = (rslots + maxs - 1) / maxs * maxs;



  if (rslots > MIZU_RS_SLOTS_MAX)
    rslots = MIZU_RS_SLOTS_MAX / maxs * maxs;
  const char *livedir = mizu_live_dir();
  if (livedir == NULL) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "cannot resolve liveness lock directory");
    return MIZU_ERR;
  }
  size_t livedir_len = strlen(livedir);
  if (livedir_len > MIZU_LIVEDIR_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER, "liveness directory path too long");
    return MIZU_ERR;
  }

  mizu_pool_hdr h = {
    .magic = MIZU_POOL_MAGIC,
    .version = MIZU_ABI_VERSION,
    .max_workers = (uint32_t) maxw,
    .max_submitters = (uint32_t) maxs,
    .inj_cap = (uint32_t) inj_cap,
    .deque_cap = (uint32_t) deque_cap,
    .result_slots = (uint32_t) rslots,
    .slot = (uint32_t) slot,
    .owner_pid = (uint64_t) mizu_self_pid(),
  };
  uint64_t fixed = pool_fixed_size(&h);
  h.livedir_offset = MIZU_ALIGN64(fixed);
  h.livedir_size = livedir_len;
  uint64_t total = h.livedir_offset + livedir_len;
  if (total > MIZU_REGION_SIZE_MAX) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER, "pool region too large");
    return MIZU_ERR;
  }

  mizu_pool *p = calloc(1, sizeof(*p));
  if (p == NULL) {
    mizu_err_record_tls(MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return MIZU_ERR;
  }
  mizu_errcat rc = mizu_shm_create_populate(&p->shm, (size_t) total);
  if (rc != MIZU_ERRCAT_NONE) {
    mizu_err_record_create((mizu_errcat) rc, "pool region", total);
    free(p);
    return MIZU_ERR;
  }
  pool_handle_init(p, b);
  pool_role_init(p, MIZU_ROLE_CONTROLLER);
  p->sub_slot = 0;
  p->hdr = h;
  memcpy(p->livedir, livedir, livedir_len + 1);

  p->keepers = calloc((size_t) (rslots / maxs), sizeof(mizu_keeper));
  p->live_all = calloc(maxw + maxs, sizeof(intptr_t));
  p->reap_owner = calloc(maxw, sizeof(*p->reap_owner));
  if (p->keepers == NULL || p->live_all == NULL || p->reap_owner == NULL ||
      pool_rel_alloc(p, (uint32_t) (rslots / maxs)) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    pool_failed(p, 1);
    return MIZU_ERR;
  }
  p->keepers_n = (uint32_t) (rslots / maxs);

  unsigned char *base = (unsigned char *) p->shm.addr;
  memcpy(base, &h, sizeof(h));
  memcpy(base + h.livedir_offset, livedir, livedir_len);
  pool_wire(p);




  size_t deques_off = (size_t) (p->deques - base);
  for (uint32_t i = 0; i < h.max_workers; i++) {
    p->wk[i].id = (int32_t) i;
    p->wk[i].deque_buf_off = (int64_t) deques_off +
      (int64_t) i * (int64_t) h.deque_cap * h.slot;
    p->wk[i].deque_cap = (int32_t) h.deque_cap;
    atomic_store_explicit(&p->wk[i].in_flight_rs, -1, memory_order_relaxed);
  }




  char path[MIZU_PATH_BUF];
  for (uint32_t i = 0; i < h.max_workers + h.max_submitters; i++) {
    int is_wk = i < h.max_workers;
    if (pool_live_path(p, path, sizeof(path), is_wk ? POOL_LIVE_WK : POOL_LIVE_SUB,
                       is_wk ? i : i - h.max_workers) != 0) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "liveness file path too long");
      pool_failed(p, 1);
      return MIZU_ERR;
    }
    if (mizu_live_open(path, &p->live_all[i]) != 0) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "cannot create liveness file '%s'", path);
      pool_failed(p, 1);
      return MIZU_ERR;
    }
  }
  if (pool_live_path(p, path, sizeof(path), POOL_LIVE_OWNER, 0) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "liveness file path too long");
    pool_failed(p, 1);
    return MIZU_ERR;
  }
  if (mizu_live_open(path, &p->live_owner) != 0 ||
      mizu_live_try(p->live_owner) != MIZU_LIVE_ACQUIRED) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "cannot lock owner liveness file '%s'", path);
    pool_failed(p, 1);
    return MIZU_ERR;
  }


  if (pool_parkers_attach(p, 1) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "cannot attach pool parkers");
    pool_failed(p, 1);
    return MIZU_ERR;
  }



  p->live_self = p->live_all[h.max_workers + 0];
  if (mizu_live_try(p->live_self) != MIZU_LIVE_ACQUIRED) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "cannot lock submitter liveness file");
    pool_failed(p, 1);
    return MIZU_ERR;
  }
  mizu_sub_slot *s0 = &p->sub[0];
  if (!pool_sub_go_live(p, 0, (uint32_t) (rslots / maxs))) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "submitter slot 0 is not free in a fresh region");
    pool_failed(p, 1);
    return MIZU_ERR;
  }
  s0->pid = (int64_t) p->self_pid;
  mizu_live_ident(p->live_self, &s0->live_dev, &s0->live_ino);
  p->rs_cursor = 0;

  *out = p;
  return MIZU_OK;
}

mizu_status mizu_pool_token(const mizu_pool *p, char *buf, size_t cap) {
  if (p == NULL || p->released) {
    mizu_err_record_const(p != NULL ? &p->h : NULL, MIZU_ERRCAT_OTHER,
                          "pool handle is closed");
    return MIZU_ERR;
  }
  return mizu_token_from_name(p->shm.name, buf, cap);
}

mizu_status mizu_pool_ready_wait(mizu_pool *p, const uint32_t *slots,
                               size_t n, double timeout_ms) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->role != MIZU_ROLE_CONTROLLER) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "only the controller can wait for workers");
    return MIZU_ERR;
  }
  if (n > 0 && slots == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "expected worker slot indices");
    return MIZU_ERR;
  }
  for (size_t i = 0; i < n; i++)
    if (slots[i] >= p->hdr.max_workers) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "worker slot index out of range");
      return MIZU_ERR;
    }
  double deadline = mizu_deadline(timeout_ms);
  int timed_out = 0;
  for (;;) {
    uint32_t e = mizu_parker_snapshot(pool_sub_pk(p, 0));
    size_t live = 0;
    for (size_t i = 0; i < n; i++)
      live += atomic_load_explicit(&p->wk[slots[i]].status,
                                   memory_order_acquire) == MIZU_WK_LIVE;
    if (live == n) break;
    long ms = mizu_wait_ms(deadline);
    if (ms < 0) {
      timed_out = 1;
      break;
    }
    mizu_park_bracket(&p->h.binding, 1);
    mizu_park(pool_sub_pk(p, 0), e, ms);
    mizu_park_bracket(&p->h.binding, 0);
    if (mizu_check_interrupt(&p->h.binding)) return pool_intr(p);
  }




  if (pool_watch_workers(p, slots, n) != 0) return MIZU_ERR;
  return timed_out ? MIZU_TIMEOUT : MIZU_OK;
}

mizu_status mizu_pool_retire(mizu_pool *p, uint32_t slot) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->role != MIZU_ROLE_CONTROLLER) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "only the controller can retire workers");
    return MIZU_ERR;
  }
  if (slot >= p->hdr.max_workers) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "worker slot index out of range");
    return MIZU_ERR;
  }
  if (atomic_load_explicit(&p->wk[slot].status, memory_order_acquire) !=
      MIZU_WK_LIVE) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "worker slot %u is not live",
                   slot);
    return MIZU_ERR;
  }
  atomic_store_explicit(&p->wk[slot].retire, 1, memory_order_seq_cst);
  mizu_unpark(pool_wk_pk(p, slot));
  return MIZU_OK;
}




void mizu_pool_destroy(mizu_pool *p) {
  if (p == NULL) return;
  MIZU_ASSERT(p->self_pid == mizu_self_pid());
  if (!p->released && p->role == MIZU_ROLE_CONTROLLER && p->base != NULL) {
    pool_shutdown_broadcast(p);
    pool_unlink_names(p);
  }
  pool_release(p);
  free(p->scratch);
  free(p->rk);
  free(p->rk_pos);
  free(p->keepers);
  free(p->sub_keepers);
  free((void *) p->rel_pending);
  free(p->wk_watch);
  free((void *) p->wk_dead);
  free(p->reap_ctx);
  free(p);
}




void mizu_pool_abandon(mizu_pool *p) {
  if (p == NULL) return;
  MIZU_ASSERT(p->self_pid != mizu_self_pid());
  if (!p->released) {
    p->released = 1;
    if (p->watch != NULL) {
      mizu_death_watch_abandon(p->watch);
      p->watch = NULL;
    }
    if (p->wk_watch != NULL)
      for (uint32_t i = 0; i < p->hdr.max_workers; i++)
        if (p->wk_watch[i] != NULL) {
          mizu_death_watch_abandon(p->wk_watch[i]);
          p->wk_watch[i] = NULL;
        }


    if (p->ntfy_watch != NULL) {
      mizu_notify_watch_abandon(p->ntfy_watch);
      p->ntfy_watch = NULL;
    }
    if (p->ntfy_dwatch != NULL) {
      mizu_death_watch_abandon(p->ntfy_dwatch);
      p->ntfy_dwatch = NULL;
    }
    if (p->ntfy_ep != NULL) {
      mizu_notify_ep_close(p->ntfy_ep, 0);
      p->ntfy_ep = NULL;
    }
    if (p->rv.ntfy_tx != NULL) {
      for (uint32_t j = 0; j < p->hdr.max_submitters; j++)
        if (p->rv.ntfy_tx[j] != NULL) mizu_notify_tx_close(p->rv.ntfy_tx[j]);
      free(p->rv.ntfy_tx);
      p->rv.ntfy_tx = NULL;
    }
    mizu_stage_rollback(&p->h);
    mizu_keepers_teardown(&p->h, p->keepers, p->keepers_n);
    mizu_keepers_teardown(&p->h, p->sub_keepers, p->sub_keepers_n);
    mizu_spill_fl_teardown(&p->h, &p->h.fl);
    mizu_oc_teardown(&p->h.oc);
    if (p->shm.addr != NULL) mizu_shm_close_stack(&p->shm, 0);
    p->base = NULL;
    free(p->pks);
    p->pks = NULL;
    free(p->live_all);
    p->live_all = NULL;
  }
  free(p->reap_owner);
  free(p->scratch);
  free(p->rk);
  free(p->rk_pos);
  free(p->keepers);
  free(p->sub_keepers);
  free((void *) p->rel_pending);
  free(p->wk_watch);
  free((void *) p->wk_dead);
  free(p->reap_ctx);
  free(p);
}






static mizu_pool *pool_open_common(const char *token, const mizu_binding *b,
                                  int keeper_len_is_rs) {
  char name[MIZU_NAME_MAX];
  if (mizu_name_from_token(token, name, sizeof(name)) != 0) return NULL;

  mizu_pool *p = calloc(1, sizeof(*p));
  if (p == NULL) {
    mizu_err_record_tls(MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return NULL;
  }
  if (mizu_shm_open_rw_stack(&p->shm, name, 1) != 0) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER, "cannot open pool region '%s'",
                       name);
    free(p);
    return NULL;
  }
  pool_handle_init(p, b);


  const char *err = mizu_pool_hdr_validate(p->shm.addr, p->shm.size, &p->hdr);
  if (err != NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid pool region: %s", err);
    pool_failed(p, 0);
    return NULL;
  }

  uint32_t klen = keeper_len_is_rs ?
    p->hdr.result_slots : p->hdr.result_slots / p->hdr.max_submitters;
  p->keepers = calloc((size_t) klen, sizeof(mizu_keeper));
  if (p->keepers == NULL ||
      (!keeper_len_is_rs && pool_rel_alloc(p, klen) != 0)) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    pool_failed(p, 0);
    return NULL;
  }
  p->keepers_n = klen;

  pool_wire(p);







  size_t deques_off = (size_t) (p->deques - p->base);
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    int64_t want = (int64_t) deques_off +
      (int64_t) i * (int64_t) p->hdr.deque_cap * (int64_t) p->hdr.slot;
    if (p->wk[i].deque_buf_off != want ||
        p->wk[i].deque_cap != (int32_t) p->hdr.deque_cap) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "invalid pool region: worker slot geometry mismatch");
      pool_failed(p, 0);
      return NULL;
    }
  }
  uint32_t per = p->hdr.result_slots / p->hdr.max_submitters;
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++) {
    if (atomic_load_explicit(&p->sub[j].status, memory_order_acquire) ==
        MIZU_SUB_FREE)
      continue;
    if (p->sub[j].rs_start != j * per || p->sub[j].rs_count != per) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "invalid pool region: submitter slot geometry mismatch");
      pool_failed(p, 0);
      return NULL;
    }
  }

  memcpy(p->livedir, p->base + p->hdr.livedir_offset,
         (size_t) p->hdr.livedir_size);
  p->livedir[p->hdr.livedir_size] = '\0';
  return p;
}




static mizu_status pool_owner_check(mizu_pool *p) {
  char path[MIZU_PATH_BUF];
  if (pool_live_path(p, path, sizeof(path), POOL_LIVE_OWNER, 0) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "liveness file path too long");
    return MIZU_ERR;
  }
  if (mizu_live_open(path, &p->live_owner) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "cannot open owner liveness file '%s'", path);
    return MIZU_ERR;
  }
  if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0 ||
      mizu_live_try(p->live_owner) == MIZU_LIVE_ACQUIRED) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped or owner dead");
    return MIZU_ERR;
  }
  return MIZU_OK;
}





static mizu_status pool_claim_sub_slot(mizu_pool *p, intptr_t *lock_out) {
  char path[MIZU_PATH_BUF];
  const uint32_t per = p->hdr.result_slots / p->hdr.max_submitters;
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++) {
    if (pool_live_path(p, path, sizeof(path), POOL_LIVE_SUB, j) != 0) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "liveness file path too long");
      return MIZU_ERR;
    }
    intptr_t h;
    pool_reap r;
    if (atomic_load_explicit(&p->sub[j].status, memory_order_acquire) !=
        MIZU_SUB_FREE) {



      mizu_sub_slot *s = &p->sub[j];
      if (!pool_probe_dead(path, s->live_dev, s->live_ino, &h)) continue;
      pool_reap_init(&r, &p->rv, j, h, NULL, 1);
      pool_reap_adopt(&r);
      int64_t dead_pid = s->pid;
      pool_reap_submitter(&r);



      pool_sub_force_defer(p, j, dead_pid);
      if (!pool_sub_go_live(p, j, per)) {
        mizu_live_unlock(r.lock);
        pool_reap_release(&r);
        continue;
      }
    } else {
      if (mizu_live_open(path, &h) != 0) continue;
      if (mizu_live_try(h) != MIZU_LIVE_ACQUIRED) {
        mizu_live_close(h);
        continue;
      }
      pool_reap_init(&r, &p->rv, j, h, NULL, 1);
      pool_reap_adopt(&r);


      if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
        pool_reap_release(&r);
        (void) remove(path);
        mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED,
                       "pool stopped or owner dead");
        return MIZU_ERR;
      }
      if (!pool_sub_go_live(p, j, per)) {
        pool_reap_release(&r);
        continue;
      }
    }
    *lock_out = pool_reap_transfer(&r);
    p->sub_slot = (int) j;
    break;
  }
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "submitter registry full");
    return MIZU_ERR;
  }

  mizu_sub_slot *me = &p->sub[p->sub_slot];
  me->pid = (int64_t) p->self_pid;
  atomic_store_explicit(&me->stat_spills, 0, memory_order_relaxed);
  atomic_store_explicit(&me->stat_spill_reuse, 0, memory_order_relaxed);


  atomic_store_explicit(&me->notify, 0, memory_order_relaxed);
  mizu_live_ident(*lock_out, &me->live_dev, &me->live_ino);
  return MIZU_OK;
}




static mizu_status pool_sub_keepers_claim(mizu_pool *p) {



  if (p->sub_slot < 0 && pool_claim_sub_slot(p, &p->live_sub) != 0)
    return MIZU_ERR;
  if (p->sub_keepers != NULL) return MIZU_OK;
  uint32_t n = p->sub[p->sub_slot].rs_count;
  p->sub_keepers = calloc((size_t) n, sizeof(mizu_keeper));
  if (p->sub_keepers == NULL || pool_rel_alloc(p, n) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return MIZU_ERR;
  }
  p->sub_keepers_n = n;
  return MIZU_OK;
}



mizu_status mizu_pool_worker_join(mizu_pool **out, const char *token,
                                uint32_t slot, const mizu_binding *b) {
  *out = NULL;
  if (mizu_binding_check(b, "pool") != 0) return MIZU_ERR;
  mizu_pool *p = pool_open_common(token, b, 1);
  if (p == NULL) return MIZU_ERR;
  pool_role_init(p, MIZU_ROLE_WORKER);

  if (slot >= p->hdr.max_workers) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "worker slot index out of range");
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  if (pool_owner_check(p) != 0) {
    pool_failed(p, 0);
    return MIZU_ERR;
  }




  char path[MIZU_PATH_BUF];
  if (pool_live_path(p, path, sizeof(path), POOL_LIVE_WK, slot) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "liveness file path too long");
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  if (mizu_live_open(path, &p->live_self) != 0 ||
      mizu_live_try(p->live_self) != MIZU_LIVE_ACQUIRED) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "worker slot %u already held — stale spawn?", slot);
    pool_failed(p, 0);
    return MIZU_ERR;
  }




  if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
    (void) remove(path);
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED,
                   "pool stopped or owner dead");
    pool_failed(p, 0);
    return MIZU_ERR;
  }












  _Atomic uint64_t *wid = (_Atomic uint64_t *)
    (p->base + offsetof(mizu_pool_hdr, worker_ident));
  uint64_t word = 0;
  if (!atomic_compare_exchange_strong_explicit(wid, &word, b->ident,
                                               memory_order_acq_rel,
                                               memory_order_acquire) &&
      word != b->ident) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "pool workers are language %u — a language %u worker "
                   "cannot join",
                   (unsigned) MIZU_IDENT_LANG(word),
                   (unsigned) MIZU_IDENT_LANG(b->ident));
    pool_failed(p, 0);
    return MIZU_ERR;
  }

  mizu_wk_slot *me = &p->wk[slot];
  int32_t expected = MIZU_WK_FREE;
  if (!atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                               MIZU_WK_CLAIMING,
                                               memory_order_seq_cst,
                                               memory_order_relaxed)) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "worker slot %u not free — stale spawn?", slot);
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  p->wk_slot = (int) slot;

  me->pid = (int64_t) p->self_pid;
  mizu_live_ident(p->live_self, &me->live_dev, &me->live_ino);
  atomic_store_explicit(&me->in_flight_rs, -1, memory_order_relaxed);
  atomic_store_explicit(&me->retire, 0, memory_order_relaxed);
  atomic_store_explicit(&me->park_state, MIZU_WPK_RUNNING,
                        memory_order_relaxed);
  pool_stats_publish(p);

  if (pool_parkers_attach(p, 0) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "cannot attach pool parkers");
    goto join_failed;
  }
  p->scratch = malloc(p->hdr.slot);
  if (p->scratch == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    goto join_failed;
  }
  p->rng = ((uint64_t) p->self_pid * 0x9E3779B97F4A7C15ull) ^
    ((uint64_t) (mizu_now() * 1e9)) ^ ((uint64_t) slot << 32);
  if (p->rng == 0) p->rng = 1;
  if (pool_watch_owner(p, pool_wk_pk(p, slot)) != 0)
    goto join_failed;

  expected = MIZU_WK_CLAIMING;
  atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                          MIZU_WK_LIVE,
                                          memory_order_seq_cst,
                                          memory_order_relaxed);
  mizu_unpark(pool_sub_pk(p, 0));

  *out = p;
  return MIZU_OK;

join_failed:


  expected = MIZU_WK_CLAIMING;
  atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                          MIZU_WK_FREE,
                                          memory_order_seq_cst,
                                          memory_order_relaxed);
  pool_failed(p, 0);
  return MIZU_ERR;
}






mizu_status mizu_pool_leave(mizu_pool *p) {
  if (p == NULL || p->released) return MIZU_OK;
  if (p->self_pid != mizu_self_pid()) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "pool handles do not survive fork()");
    return MIZU_ERR;
  }
  if (p->role != MIZU_ROLE_WORKER || p->wk_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a worker handle");
    return MIZU_ERR;
  }



  if (p->live_self == 0) return MIZU_OK;
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  pool_fail_in_flight(p, me);



  pool_fail_executing(p, (uint32_t) p->wk_slot);
  pool_stats_publish(p);
  atomic_fetch_and_explicit(p->parked_workers, ~(1ull << p->wk_slot),
                            memory_order_seq_cst);
  int32_t expected = MIZU_WK_LIVE;
  if (atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                              MIZU_WK_LEAVING,
                                              memory_order_seq_cst,
                                              memory_order_relaxed)) {



    int64_t t = atomic_load_explicit(&me->deque_top, memory_order_acquire);
    int64_t b = atomic_load_explicit(&me->deque_bottom,
                                     memory_order_acquire);
    for (int64_t i = t; i < b; i++) {
      mizu_entry_hdr *eh = (mizu_entry_hdr *) deque_entry_at(p, me, i);
      if (eh->rs_index < p->hdr.result_slots)
        pool_unpark_result_waiter(p, pool_rs(p, eh->rs_index));
    }
    if (atomic_load_explicit(&me->deque_top, memory_order_acquire) >= b) {
      expected = MIZU_WK_LEAVING;
      atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                              MIZU_WK_FREE,
                                              memory_order_seq_cst,
                                              memory_order_relaxed);
    } else {
      expected = MIZU_WK_LEAVING;
      atomic_compare_exchange_strong_explicit(&me->status, &expected,
                                              MIZU_WK_REAPING,
                                              memory_order_seq_cst,
                                              memory_order_relaxed);


      if (!pool_reaping_free(me))
        pool_unpark_one_worker(p);
    }
  }


  pool_reaping_sweep(p);
  mizu_unpark(pool_sub_pk(p, 0));





  if (p->live_self != 0) {
    mizu_live_close(p->live_self);
    p->live_self = 0;
  }
  pool_idle_sweep(p);
  if (p->rk_n == 0) pool_release(p);
  return MIZU_OK;
}

int mizu_pool_lame_duck(mizu_pool *p) {
  if (p == NULL || p->released) return 1;





  if (p->role != MIZU_ROLE_WORKER || p->self_pid != mizu_self_pid())
    return 1;
  pool_idle_sweep(p);
  if (p->rk_n == 0 ||
      atomic_load_explicit(p->shutdown, memory_order_acquire) != 0 ||
      atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
    pool_release(p);
    return 1;
  }
  return 0;
}



uint64_t mizu_pool_worker_ident(const mizu_pool *p) {
  if (p == NULL || p->released) return 0;
  const _Atomic uint64_t *w = (const _Atomic uint64_t *)
    (p->base + offsetof(mizu_pool_hdr, worker_ident));
  return atomic_load_explicit(w, memory_order_acquire);
}

mizu_status mizu_pool_attach(mizu_pool **out, const char *token,
                           const mizu_binding *b) {
  *out = NULL;
  if (mizu_binding_check(b, "pool") != 0) return MIZU_ERR;
  mizu_pool *p = pool_open_common(token, b, 0);
  if (p == NULL) return MIZU_ERR;
  pool_role_init(p, MIZU_ROLE_SUBMITTER);
  if (pool_owner_check(p) != 0) {
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  if (pool_claim_sub_slot(p, &p->live_self) != 0) {
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  if (pool_parkers_attach(p, 0) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "cannot attach pool parkers");
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  if (pool_watch_owner(p, pool_sub_pk(p, (uint32_t) p->sub_slot)) != 0) {
    pool_failed(p, 0);
    return MIZU_ERR;
  }
  unsigned char *ring = pool_ring(p, (uint32_t) p->sub_slot);
  p->inj_ltail = atomic_load_explicit(ring_tail(ring), memory_order_acquire);
  p->inj_cached_head = atomic_load_explicit(ring_head(ring),
                                            memory_order_acquire);

  *out = p;
  return MIZU_OK;
}














static mizu_parker *pool_view_wk_pk(pool_reap_view *v, uint32_t i) {
  return &v->pks[i];
}

static mizu_parker *pool_view_sub_pk(pool_reap_view *v, uint32_t j) {
  return &v->pks[v->hdr.max_workers + j];
}

static int pool_view_unpark_workers_from(pool_reap_view *v, uint32_t start,
                                         uint32_t want, uint64_t *woke) {



  atomic_thread_fence(memory_order_seq_cst);
  uint64_t w = atomic_load_explicit(v->parked_workers, memory_order_relaxed);
  if (w == 0) return 0;
  uint32_t mw = v->hdr.max_workers;
  uint32_t i = start % mw;
  for (uint32_t k = 0; k < mw && want > 0; k++, i = i + 1 == mw ? 0 : i + 1) {
    uint64_t bit = 1ull << i;
    if (!(w & bit)) continue;
    int32_t expected = MIZU_WPK_PARKED;
    if (atomic_compare_exchange_strong_explicit(&v->wk[i].park_state,
                                                &expected, MIZU_WPK_WAKING,
                                                memory_order_seq_cst,
                                                memory_order_relaxed)) {
      mizu_unpark(pool_view_wk_pk(v, i));
      if (woke != NULL) *woke |= bit;
      want--;
      continue;
    }
    if (expected == MIZU_WPK_IDLE) {




      mizu_unpark(pool_view_wk_pk(v, i));
      want--;
      continue;
    }
    if (expected == MIZU_WPK_WAKING) {







      if (woke == NULL || !(*woke & bit)) mizu_unpark(pool_view_wk_pk(v, i));
      want--;
      continue;
    }

  }
  return 1;
}

static int pool_view_unpark_worker_from(pool_reap_view *v, uint32_t start) {
  return pool_view_unpark_workers_from(v, start, 1, NULL);
}

static int pool_unpark_workers_from(mizu_pool *p, uint32_t start,
                                    uint32_t want, uint64_t *woke) {
  return pool_view_unpark_workers_from(&p->rv, start, want, woke);
}

static int pool_unpark_worker_from(mizu_pool *p, uint32_t start) {
  return pool_view_unpark_worker_from(&p->rv, start);
}





static void pool_wake_one_worker_from(mizu_pool *p, uint32_t start) {
  if (!pool_unpark_worker_from(p, start))
    atomic_store_explicit(p->help_wanted, 1u, memory_order_seq_cst);
}

static void pool_wake_one_worker(mizu_pool *p) {
  pool_wake_one_worker_from(p, p->scan_start++);
}

static void pool_unpark_one_worker(mizu_pool *p) {
  (void) pool_unpark_worker_from(p, p->scan_start++);
}







static void pool_wake_workers_from(mizu_pool *p, uint32_t start, size_t want,
                                   uint64_t *woke) {
  uint32_t mw = p->hdr.max_workers;
  uint32_t n = want < (size_t) mw ? (uint32_t) want : mw;
  if (n == 0) return;
  if (!pool_unpark_workers_from(p, start, n, woke))
    atomic_store_explicit(p->help_wanted, 1u, memory_order_seq_cst);
}





static mizu_status pool_ring_space_wait(mizu_pool *p, _Atomic int64_t *head,
                                       double timeout_ms) {
  if (p->inj_ltail - p->inj_cached_head < (int64_t) p->hdr.inj_cap)
    return MIZU_OK;
  p->inj_cached_head = atomic_load_explicit(head, memory_order_acquire);
  if (p->inj_ltail - p->inj_cached_head < (int64_t) p->hdr.inj_cap)
    return MIZU_OK;
  uint64_t bit = 1ull << p->sub_slot;
  double deadline = mizu_deadline(timeout_ms);
  for (;;) {
    uint32_t e = mizu_parker_snapshot(pool_sub_pk(p, (uint32_t) p->sub_slot));
    atomic_fetch_or_explicit(p->full_waiters, bit, memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);
    p->inj_cached_head = atomic_load_explicit(head, memory_order_acquire);
    if (p->inj_ltail - p->inj_cached_head < (int64_t) p->hdr.inj_cap) {
      atomic_fetch_and_explicit(p->full_waiters, ~bit, memory_order_seq_cst);
      return MIZU_OK;
    }
    if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
      atomic_fetch_and_explicit(p->full_waiters, ~bit, memory_order_seq_cst);
      mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped");
      return MIZU_ERR;
    }
    if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
      atomic_fetch_and_explicit(p->full_waiters, ~bit, memory_order_seq_cst);
      pool_orphan_teardown_try(p);
      mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped or owner dead");
      return MIZU_ERR;
    }
    long ms = mizu_wait_ms(deadline);
    if (ms < 0) {
      atomic_fetch_and_explicit(p->full_waiters, ~bit,
                                memory_order_seq_cst);
      return MIZU_FULL;
    }
    mizu_park_bracket(&p->h.binding, 1);
    mizu_park(pool_sub_pk(p, (uint32_t) p->sub_slot), e, ms);
    mizu_park_bracket(&p->h.binding, 0);
    atomic_fetch_and_explicit(p->full_waiters, ~bit, memory_order_seq_cst);
    if (mizu_check_interrupt(&p->h.binding)) return pool_intr(p);
  }
}


static int pool_seq_match(const mizu_rs_hdr *rs, uint64_t seq) {
  return (mizu_rs_seq(rs_load(rs)) & MIZU_TASK_SEQ_MAX) == seq;
}


static int pool_word_match(uint64_t w, uint64_t seq) {
  return (mizu_rs_seq(w) & MIZU_TASK_SEQ_MAX) == seq;
}



static mizu_notify_ep *pool_notify_ep(mizu_pool *p) {
  if (p->ntfy_ep != NULL) return p->ntfy_ep;
  char tag[16];
  snprintf(tag, sizeof(tag), "sub%d", p->sub_slot);
  const char *err = NULL;
  p->ntfy_ep = mizu_notify_ep_open(p->livedir, p->shm.name, tag, &err);
  if (p->ntfy_ep == NULL)
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "%s", err);
  return p->ntfy_ep;
}








static void pool_view_notify_send(pool_reap_view *v, uint32_t j) {
  _Atomic(mizu_notify_tx *) *txs =
    atomic_load_explicit(&v->ntfy_tx, memory_order_acquire);
  mizu_notify_tx *tx = txs != NULL ?
    atomic_load_explicit(&txs[j], memory_order_acquire) : NULL;
  if (tx == NULL) {
    while (atomic_exchange_explicit(&v->ntfy_lock, 1, memory_order_acquire))
      { }
    txs = atomic_load_explicit(&v->ntfy_tx, memory_order_relaxed);
    if (txs == NULL) {
      txs = calloc(v->hdr.max_submitters, sizeof(*txs));
      if (txs != NULL) {
        for (uint32_t k = 0; k < v->hdr.max_submitters; k++)
          atomic_init(&txs[k], NULL);
        atomic_store_explicit(&v->ntfy_tx, txs, memory_order_release);
      }
    }
    if (txs != NULL) {
      tx = atomic_load_explicit(&txs[j], memory_order_relaxed);
      if (tx == NULL) {
        char tag[16];
        snprintf(tag, sizeof(tag), "sub%u", j);
        tx = mizu_notify_tx_open(v->livedir, v->region_name, tag);
        atomic_store_explicit(&txs[j], tx, memory_order_release);
      }
    }
    atomic_store_explicit(&v->ntfy_lock, 0, memory_order_release);
    if (tx == NULL) return;
  }
  if ((mizu_wait_and(&v->sub[j].notify, ~MIZU_WAIT_NOTIFY,
                     memory_order_acq_rel) & MIZU_WAIT_NOTIFY) == 0)
    return;
  mizu_notify_tx_send(tx);
  atomic_fetch_add_explicit(&v->stat_notify_sends, 1, memory_order_relaxed);
}





static void pool_view_unpark_sub(pool_reap_view *v, uint32_t j) {
  if (v->split_waiter)
    mizu_unpark_all(pool_view_sub_pk(v, j));
  else
    mizu_unpark(pool_view_sub_pk(v, j));
}

static void pool_view_unpark_result_waiter(pool_reap_view *v, mizu_rs_hdr *rs) {






  int32_t ws = atomic_load_explicit(&rs->waiter_slot, memory_order_seq_cst);
  if (ws < 0) return;
  uint32_t j = (uint32_t) (ws & ~MIZU_WS_NOTIFY);
  if (j >= v->hdr.max_submitters) return;



  if ((ws & MIZU_WS_NOTIFY) == 0) {
    pool_view_unpark_sub(v, j);
  } else if ((atomic_load_explicit(&v->sub[j].notify, memory_order_acquire) &
              MIZU_WAIT_NOTIFY) != 0) {



    pool_view_notify_send(v, j);
  }
}

static void pool_unpark_sub(mizu_pool *p, uint32_t j) {
  pool_view_unpark_sub(&p->rv, j);
}

static void pool_unpark_result_waiter(mizu_pool *p, mizu_rs_hdr *rs) {
  pool_view_unpark_result_waiter(&p->rv, rs);
}








static void pool_view_unpark_keeper_drop(pool_reap_view *v, int32_t w) {
  if (w < 0 || (uint32_t) w >= v->hdr.max_workers ||
      (uint32_t) w >= MIZU_MAX_WORKERS)

    return;
  atomic_thread_fence(memory_order_seq_cst);
  if (atomic_load_explicit(v->parked_workers, memory_order_relaxed) &
      (1ull << (uint32_t) w))
    mizu_unpark(pool_view_wk_pk(v, (uint32_t) w));
}

static void pool_unpark_keeper_drop(mizu_pool *p, int32_t w) {
  pool_view_unpark_keeper_drop(&p->rv, w);
}







static void pool_count_spill(mizu_pool *p, uint32_t sub_slot,
                             const mizu_slot_hdr *ph) {
  if ((ph->kind == MIZU_KIND_SHM_RAW || ph->kind == MIZU_KIND_SHM_VEC ||
       ph->kind == MIZU_KIND_RAWSPILL) &&
      sub_slot < p->hdr.max_submitters) {
    atomic_fetch_add_explicit(&p->sub[sub_slot].stat_spills, 1,
                              memory_order_relaxed);
    if (p->h.fl.last_reused)
      atomic_fetch_add_explicit(&p->sub[sub_slot].stat_spill_reuse, 1,
                                memory_order_relaxed);
  }
}








static mizu_status pool_alloc_rs(mizu_pool *p, mizu_keeper *keepers,
                                uint32_t *out) {
  mizu_sub_slot *me = &p->sub[p->sub_slot];
  for (uint32_t k = 0; k < me->rs_count; k++) {
    uint32_t cand = (p->rs_cursor + k) % me->rs_count;
    mizu_rs_hdr *rs = pool_rs(p, me->rs_start + cand);
    uint64_t cur = rs_load(rs);
    if (mizu_rs_st(cur) == MIZU_RS_FREE) {




      mizu_keeper *old = &keepers[cand];
      if (old->kind == MIZU_KEEP_ZC) {
        int32_t w = mizu_rs_wk(cur);
        old->key = w >= 0 ? MIZU_LED_KEY(MIZU_LED_WK, w) : MIZU_LED_CHANNEL;
        old->pid = atomic_load_explicit(&rs->claimant_pid,
                                        memory_order_relaxed);
      }
      mizu_keeper_release(&p->h, keepers, cand);
      *out = cand;
      return MIZU_OK;
    }
  }
  mizu_err_record(&p->h, MIZU_ERRCAT_EXHAUSTED,
                 "result slots exhausted — collect or cancel outstanding "
                 "tasks first");
  return MIZU_ERR;
}



#ifdef MIZU_TEST_HOOKS
void (*mizu_pool_release_test_hook)(mizu_pool *) = NULL;
#endif






static int pool_split_waiter(const mizu_pool *p) {
  return p->rv.split_waiter;
}

static int pool_rel_alloc(mizu_pool *p, uint32_t n) {
  free((void *) p->rel_pending);
  p->rel_words = (n + 63) / 64;
  p->rel_pending = calloc(p->rel_words, sizeof(*p->rel_pending));
  return p->rel_pending != NULL ? 0 : -1;
}





static void pool_rel_defer(mizu_pool *p, uint32_t idx) {
  if (p->sub_slot < 0 || p->rel_pending == NULL) return;
  mizu_sub_slot *me = &p->sub[p->sub_slot];
  if (idx < me->rs_start || idx >= me->rs_start + me->rs_count) return;
  uint32_t local = idx - me->rs_start;
  if (local >= p->rel_words * 64) return;
  atomic_fetch_or_explicit(&p->rel_pending[local >> 6],
                           (uint64_t) 1 << (local & 63),
                           memory_order_release);
  atomic_fetch_add_explicit(&p->rel_dirty, 1, memory_order_release);
}








static void pool_rel_drain(mizu_pool *p) {
  if (p->rel_pending == NULL || p->sub_slot < 0 ||
      atomic_load_explicit(&p->rel_dirty, memory_order_acquire) == 0)
    return;
  atomic_exchange_explicit(&p->rel_dirty, 0, memory_order_acq_rel);
  mizu_keeper *keepers =
    p->role == MIZU_ROLE_WORKER ? p->sub_keepers : p->keepers;
  if (keepers == NULL) return;
  uint32_t base = p->sub[p->sub_slot].rs_start;
  uint32_t count = p->sub[p->sub_slot].rs_count;
  uint32_t table = p->role == MIZU_ROLE_WORKER ? p->sub_keepers_n
                                               : p->keepers_n;
  if (count > table) count = table;
  for (uint32_t wi = 0; wi < p->rel_words; wi++) {
    uint64_t w = atomic_exchange_explicit(&p->rel_pending[wi], 0,
                                          memory_order_acq_rel);
    for (unsigned bit = 0; w != 0; bit++) {
      if (!(w & ((uint64_t) 1 << bit))) continue;
      w &= ~((uint64_t) 1 << bit);
      uint32_t local = wi * 64 + bit;
      if (local >= count) continue;
      mizu_rs_hdr *rs = pool_rs(p, base + local);
      uint64_t cur = rs_load(rs);
      int32_t st = mizu_rs_st(cur), wk = mizu_rs_wk(cur);
      if (st == MIZU_RS_CANCEL && wk >= 0) {
        pool_rel_defer(p, base + local);
        continue;
      }
      if (st != MIZU_RS_FREE && st != MIZU_RS_CANCEL)
        continue;
      if (keepers[local].kind == MIZU_KEEP_ZC) {
        keepers[local].key = wk >= 0 ? MIZU_LED_KEY(MIZU_LED_WK, wk) : MIZU_LED_CHANNEL;
        keepers[local].pid = atomic_load_explicit(&rs->claimant_pid,
                                                  memory_order_relaxed);
      }
      mizu_keeper_release(&p->h, keepers, local);
    }
  }
}




static void pool_view_force_defer(pool_reap_view *v, uint32_t slot,
                                  int64_t pid) {
  if (slot < MIZU_MAX_WORKERS) {
    atomic_store_explicit(&v->force_pid[slot], pid, memory_order_relaxed);
    atomic_fetch_or_explicit(&v->force_pending, (uint64_t) 1 << slot,
                             memory_order_release);
  }
}

static void pool_force_defer(mizu_pool *p, uint32_t slot, int64_t pid) {
  pool_view_force_defer(&p->rv, slot, pid);
}

static void pool_sub_force_defer(mizu_pool *p, uint32_t slot, int64_t pid) {
  if (slot < MIZU_MAX_SUBMITTERS) {
    atomic_store_explicit(&p->rv.sub_force_pid[slot], pid, memory_order_relaxed);
    atomic_fetch_or_explicit(&p->rv.sub_force_pending, (uint64_t) 1 << slot,
                             memory_order_release);
  }
}

static void pool_force_drain(mizu_pool *p) {
  if (atomic_load_explicit(&p->rv.force_pending, memory_order_acquire) == 0)
    return;
  uint64_t m = atomic_exchange_explicit(&p->rv.force_pending, 0,
                                        memory_order_acq_rel);
  for (uint32_t s = 0; m != 0 && s < MIZU_MAX_WORKERS; s++) {
    if (!(m & ((uint64_t) 1 << s))) continue;
    m &= ~((uint64_t) 1 << s);
    mizu_ledger_force(&p->h.fl, MIZU_LED_WK, (int32_t) s,
                      atomic_load_explicit(&p->rv.force_pid[s],
                                           memory_order_relaxed));
  }
}

static void pool_sub_force_drain(mizu_pool *p) {
  if (atomic_load_explicit(&p->rv.sub_force_pending, memory_order_acquire) == 0)
    return;
  uint64_t m = atomic_exchange_explicit(&p->rv.sub_force_pending, 0,
                                        memory_order_acq_rel);
  for (uint32_t s = 0; m != 0 && s < MIZU_MAX_SUBMITTERS; s++) {
    if (!(m & ((uint64_t) 1 << s))) continue;
    m &= ~((uint64_t) 1 << s);
    mizu_ledger_force(&p->h.fl, MIZU_LED_SUB, (int32_t) s,
                      atomic_load_explicit(&p->rv.sub_force_pid[s],
                                           memory_order_relaxed));
  }
}


static void pool_deferred_drain(mizu_pool *p) {
  pool_rel_drain(p);
  pool_force_drain(p);
  pool_sub_force_drain(p);
}



static uint64_t pool_mint_task(mizu_pool *p, uint32_t rs_index, mizu_task *out) {
  uint64_t seq = mizu_rs_seq(rs_load(pool_rs(p, rs_index))) + 1;
  *out = mizu_task_make(seq, rs_index);
  return seq;
}



static uint64_t pool_next_task_id(const mizu_pool *p) {
  return ((uint64_t) p->sub_slot << 48) | (p->task_counter + 1);
}






static void pool_commit_entry(mizu_pool *p, mizu_keeper *keepers,
                              uint32_t local, mizu_rs_hdr *rs,
                              mizu_entry_hdr *eh, uint32_t rs_index,
                              uint64_t seq, uint16_t flags) {
  MIZU_ASSERT(p->h.fl.staging_kind != MIZU_KEEP_FREE ||
              (p->h.fl.staging == NULL && p->h.fl.staging_pin == NULL));
  if (p->h.fl.staging_kind != MIZU_KEEP_FREE)
    mizu_keeper_commit(&p->h, keepers, local);
  p->rs_cursor = local + 1;
  atomic_store_explicit(&rs->waiter_slot, -1, memory_order_relaxed);
  MIZU_ASSERT(mizu_rs_st(rs_load(rs)) == MIZU_RS_FREE);
  atomic_store_explicit(&rs->state, mizu_rs_pack(seq, -1, MIZU_RS_PENDING),
                        memory_order_release);
  eh->task_id = pool_next_task_id(p);
  p->task_counter++;
  eh->rs_seq = seq;
  eh->rs_index = rs_index;
  eh->submitter_slot = (uint16_t) p->sub_slot;
  eh->flags = flags;
}




static mizu_status pool_submit_nested(mizu_pool *p, void *task_obj,
                                     uint16_t flags, mizu_task *out) {
  if (p->wk_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a worker handle");
    return MIZU_ERR;
  }
  if (p->live_self == 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "worker has left the pool");
    return MIZU_ERR;
  }
  if (pool_sub_keepers_claim(p) != 0) return MIZU_ERR;
  mizu_keeper *keepers = p->sub_keepers;
  mizu_stage_rollback(&p->h);
  pool_deferred_drain(p);
  uint32_t local;
  if (pool_alloc_rs(p, keepers, &local) != 0) return MIZU_ERR;
  uint32_t rs_index = p->sub[p->sub_slot].rs_start + local;
  mizu_rs_hdr *rs = pool_rs(p, rs_index);

  mizu_wk_slot *w = &p->wk[p->wk_slot];
  int64_t b = atomic_load_explicit(&w->deque_bottom, memory_order_relaxed);
  int64_t t = atomic_load_explicit(&w->deque_top, memory_order_acquire);
  int inline_exec = b - t >= (int64_t) w->deque_cap;
  unsigned char *e = inline_exec ? p->scratch : deque_entry_at(p, w, b);
  mizu_entry_hdr *eh = (mizu_entry_hdr *) e;




  if (inline_exec && p->h.binding.exec == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "no evaluator registered on this worker handle");
    return MIZU_ERR;
  }
  if (p->h.binding.stage(task_obj, &eh->ph, e + sizeof(mizu_entry_hdr),
                         p->inline_entry, &p->h, p->h.binding.ctx) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STAGE, "staging failed");
    return MIZU_ERR;
  }
  pool_count_spill(p, (uint32_t) p->sub_slot, &eh->ph);
  pool_trace_emit(p, MIZU_TRACE_SUBMIT, pool_next_task_id(p));

  const uint64_t seq = pool_mint_task(p, rs_index, out);
  pool_commit_entry(p, keepers, local, rs, eh, rs_index, seq, flags);
  if (!inline_exec) {
    atomic_store_explicit(&w->deque_bottom, b + 1, memory_order_release);
    if (b <= t) pool_unpark_one_worker(p);
  } else {
    pool_announce(p);
    if (pool_execute(p, 1) != 0) return MIZU_ERR;
  }
  return MIZU_OK;
}





static mizu_status pool_submit1(mizu_pool *p, mizu_keeper *keepers,
                               unsigned char *ring, void *task_obj,
                               uint16_t flags, mizu_task *out) {
  mizu_stage_rollback(&p->h);
  pool_deferred_drain(p);





  if (p->h.fl.churn) mizu_ledger_sweep(&p->h.fl, MIZU_REAP_QUOTA);
  uint32_t local;
  if (pool_alloc_rs(p, keepers, &local) != 0) return MIZU_ERR;
  uint32_t rs_index = p->sub[p->sub_slot].rs_start + local;
  mizu_rs_hdr *rs = pool_rs(p, rs_index);


  unsigned char *e = ring_entry(p, ring, (uint64_t) p->inj_ltail);
  mizu_entry_hdr *eh = (mizu_entry_hdr *) e;
  if (p->h.binding.stage(task_obj, &eh->ph, e + sizeof(mizu_entry_hdr),
                         p->inline_entry, &p->h, p->h.binding.ctx) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STAGE, "staging failed");
    return MIZU_ERR;
  }
  pool_count_spill(p, (uint32_t) p->sub_slot, &eh->ph);





  pool_trace_emit(p, MIZU_TRACE_SUBMIT, pool_next_task_id(p));
  const uint64_t seq = pool_mint_task(p, rs_index, out);
  pool_commit_entry(p, keepers, local, rs, eh, rs_index, seq, flags);
  p->inj_ltail++;
  return MIZU_OK;
}


static void pool_inj_publish(mizu_pool *p, unsigned char *ring) {
  atomic_store_explicit(ring_tail(ring), p->inj_ltail, memory_order_release);
  uint64_t bit = 1ull << p->sub_slot;
  if (!(atomic_load_explicit(p->inj_ready, memory_order_relaxed) & bit))
    atomic_fetch_or_explicit(p->inj_ready, bit, memory_order_seq_cst);
}

static mizu_status pool_submit(mizu_pool *p, void *task_obj, uint16_t flags,
                              mizu_task *out, double timeout_ms) {
  if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped");
    return MIZU_ERR;
  }
  if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
    pool_orphan_teardown_try(p);
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped or owner dead");
    return MIZU_ERR;
  }
  if (p->role == MIZU_ROLE_WORKER)
    return pool_submit_nested(p, task_obj, flags, out);
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter handle");
    return MIZU_ERR;
  }

  unsigned char *ring = pool_ring(p, (uint32_t) p->sub_slot);
  mizu_status st = pool_ring_space_wait(p, ring_head(ring), timeout_ms);
  if (st != MIZU_OK) return st;

  st = pool_submit1(p, p->keepers, ring, task_obj, flags, out);
  if (st != MIZU_OK) return st;
  pool_inj_publish(p, ring);
  pool_wake_one_worker(p);
  return MIZU_OK;
}

mizu_status mizu_pool_submit(mizu_pool *p, void *task_obj, mizu_task *out,
                           double timeout_ms) {
  return mizu_pool_submit_flags(p, task_obj, 0, out, timeout_ms);
}



void mizu_pool_submit_batch_abandon_wake(mizu_pool *p, size_t done) {
  if (p == NULL || p->released || p->role == MIZU_ROLE_WORKER ||
      p->sub_slot < 0)
    return;
  uint32_t start = p->scan_start;
  p->scan_start += done < (size_t) p->hdr.max_workers ?
    (uint32_t) done : p->hdr.max_workers;
  pool_wake_workers_from(p, start, done, NULL);
}











mizu_status mizu_pool_submit_batch_fn(mizu_pool *p, mizu_obj_supply supply,
                                    void *ctx, size_t n,
                                    mizu_task *out, size_t *n_out,
                                    double timeout_ms) {
  *n_out = 0;
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (n > 0 && (supply == NULL || out == NULL)) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "expected task objects and handle out-params");
    return MIZU_ERR;
  }
  if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped");
    return MIZU_ERR;
  }
  if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
    pool_orphan_teardown_try(p);
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped or owner dead");
    return MIZU_ERR;
  }

  if (p->role == MIZU_ROLE_WORKER) {
    for (size_t i = 0; i < n; i++) {
      if (pool_submit_nested(p, supply(ctx, i), 0, &out[i]) != 0)
        return MIZU_ERR;
      *n_out = i + 1;
    }
    return MIZU_OK;
  }
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter handle");
    return MIZU_ERR;
  }
  unsigned char *ring = pool_ring(p, (uint32_t) p->sub_slot);

  double deadline = mizu_deadline(timeout_ms);


  int64_t cad = (int64_t) p->hdr.inj_cap < 64 ? (int64_t) p->hdr.inj_cap : 64;
  size_t done = 0;
  mizu_status rc = MIZU_OK;


  uint32_t start = p->scan_start;
  uint64_t woke = 0;
  p->scan_start += n < (size_t) p->hdr.max_workers ?
    (uint32_t) n : p->hdr.max_workers;
  for (size_t i = 0; i < n; i++) {
    double rem_ms = -1;
    if (deadline >= 0) {
      double rem = deadline - mizu_now();
      rem_ms = rem > 0 ? rem * 1000 : 0;
    }
    mizu_status st = pool_ring_space_wait(p, ring_head(ring), rem_ms);
    if (st == MIZU_FULL) break;
    if (st == MIZU_OK)
      st = pool_submit1(p, p->keepers, ring, supply(ctx, i), 0, &out[i]);
    if (st != MIZU_OK) {
      rc = st;
      break;
    }
    done++;
    *n_out = done;





    pool_inj_publish(p, ring);


    if ((i & (size_t) (cad - 1)) == 0 && i + 1 < n)
      pool_wake_workers_from(p, start, n - i, &woke);
  }

  pool_wake_workers_from(p, start, done, &woke);

  *n_out = done;
  return rc;
}

static void *pool_batch_array_supply(void *ctx, size_t i) {
  return ((void **) ctx)[i];
}

mizu_status mizu_pool_submit_batch(mizu_pool *p, void **objs, size_t n,
                                 mizu_task *out, size_t *n_out,
                                 double timeout_ms) {
  return mizu_pool_submit_batch_fn(p, pool_batch_array_supply, objs, n, out,
                                  n_out, timeout_ms);
}













static int pool_rk_visit(mizu_pool *p, uint32_t i) {
  uint64_t cur = rs_load(pool_rs(p, p->rk[i].idx));
  int32_t st = mizu_rs_st(cur);
  if ((st == MIZU_RS_OK || st == MIZU_RS_ERR) &&
      mizu_rs_seq(cur) == p->rk[i].seq)
    return 1;
  mizu_keeper_release(&p->h, p->keepers, p->rk[i].idx);
  p->rk_pos[p->rk[i].idx] = 0;
  p->rk_n--;
  if (i < p->rk_n) {
    p->rk[i] = p->rk[p->rk_n];
    p->rk_pos[p->rk[i].idx] = i + 1;
  }
  return 0;
}





static void pool_reap_result_keepers(mizu_pool *p) {
  uint32_t i = 0;
  while (i < p->rk_n) i += (uint32_t) pool_rk_visit(p, i);
  p->rk_cursor = 0;
  pool_deferred_drain(p);
  mizu_ledger_sweep(&p->h.fl, MIZU_LEDGER_MAX);
}


static void pool_idle_sweep(mizu_pool *p) {
  pool_reap_result_keepers(p);
  if (p->h.binding.sweep != NULL) p->h.binding.sweep(p->h.binding.ctx);
}







static void pool_reap_quota(mizu_pool *p) {
  uint32_t lim = p->rk_n < MIZU_REAP_QUOTA ? p->rk_n : MIZU_REAP_QUOTA;
  for (uint32_t k = 0; k < lim && p->rk_n > 0; k++) {
    if (p->rk_cursor >= p->rk_n) p->rk_cursor = 0;
    p->rk_cursor += (uint32_t) pool_rk_visit(p, p->rk_cursor);
  }
  pool_deferred_drain(p);
  mizu_ledger_sweep(&p->h.fl, MIZU_REAP_QUOTA);
}






#ifdef MIZU_TEST_HOOKS
static int rk_fail;

int mizu_pool_rk_test_fail_set(int on) {
  const int old = rk_fail;
  rk_fail = on;
  return old;
}
#endif

static int pool_rk_reserve(mizu_pool *p) {
#ifdef MIZU_TEST_HOOKS
  if (rk_fail) {
    rk_fail = 0;
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "injected keeper reserve failure");
    return -1;
  }
#endif
  if (p->rk != NULL) return 0;
  p->rk = calloc(p->hdr.result_slots, sizeof(*p->rk));
  p->rk_pos = calloc(p->hdr.result_slots, sizeof(*p->rk_pos));
  if (p->rk == NULL || p->rk_pos == NULL) {


    free(p->rk);
    free(p->rk_pos);
    p->rk = NULL;
    p->rk_pos = NULL;
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return -1;
  }
  return 0;
}

static void pool_rk_add(mizu_pool *p, uint32_t idx, uint64_t seq) {
  MIZU_ASSERT(p->rk != NULL && p->rk_pos != NULL);
  MIZU_ASSERT(idx < p->hdr.result_slots);
  uint32_t pos = p->rk_pos[idx];
  if (pos != 0) {

    p->rk[pos - 1].seq = seq;
    return;
  }
  MIZU_ASSERT(p->rk_n < p->hdr.result_slots);
  p->rk[p->rk_n].idx = idx;
  p->rk[p->rk_n].seq = seq;
  p->rk_pos[idx] = ++p->rk_n;
}















static void pool_announce(mizu_pool *p) {
  mizu_entry_hdr *eh = (mizu_entry_hdr *) p->scratch;
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  atomic_store_explicit(&me->in_flight_seq, eh->rs_seq,
                        memory_order_relaxed);
  atomic_store_explicit(&me->in_flight_rs, (int32_t) eh->rs_index,
                        memory_order_relaxed);
}

static void pool_announce_clear(mizu_pool *p) {
  atomic_store_explicit(&p->wk[p->wk_slot].in_flight_rs, -1,
                        memory_order_relaxed);
}








static size_t pool_entry_copy_bytes(mizu_pool *p, const mizu_entry_hdr *eh) {
  switch (eh->ph.kind) {
  case MIZU_KIND_NIL:
    return sizeof(*eh);
  case MIZU_KIND_INLINE:
  case MIZU_KIND_RAWVEC:
  case MIZU_KIND_STR1:
  case MIZU_KIND_SHM_RAW:
  case MIZU_KIND_SHM_VEC:
  case MIZU_KIND_REF:
    if (eh->ph.len <= p->inline_entry) return sizeof(*eh) + eh->ph.len;
    break;
  case MIZU_KIND_RAWSPILL:

    if (mizu_aux_hi(eh->ph.aux) < MIZU_NAME_MAX)
      return sizeof(*eh) + (uint32_t) mizu_aux_hi(eh->ph.aux);
    break;
  default:
    break;
  }
  return p->hdr.slot;
}

static void pool_copy_entry(mizu_pool *p, unsigned char *dst,
                            const unsigned char *src) {
  mizu_entry_hdr hdr;
  memcpy(&hdr, src, sizeof(hdr));
  size_t n = pool_entry_copy_bytes(p, &hdr);
  memcpy(dst, src, n);
}







static void pool_stats_publish(mizu_pool *p) {
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  atomic_store_explicit(&me->stat_tasks, p->st_tasks, memory_order_relaxed);
  atomic_store_explicit(&me->stat_steals, p->st_steals,
                        memory_order_relaxed);
  atomic_store_explicit(&me->stat_inj, p->st_inj, memory_order_relaxed);
  atomic_store_explicit(&me->stat_parks, p->st_parks, memory_order_relaxed);
  atomic_store_explicit(&me->stat_helps, p->st_helps, memory_order_relaxed);
}





static int pool_claim_rings(mizu_pool *p, int use_mask) {
  uint64_t ready = ~0ull;
  if (use_mask) {
    ready = atomic_load_explicit(p->inj_ready, memory_order_acquire);
    if (ready == 0) return 0;
  }
  uint32_t ms = p->hdr.max_submitters;
  uint32_t start = p->scan_start;
  for (uint32_t k = 0; k < ms; k++) {
    uint32_t s = (start + k) % ms;
    if (!(ready & (1ull << s))) continue;
    unsigned char *ring = pool_ring(p, s);
    _Atomic int64_t *hd = ring_head(ring), *tl = ring_tail(ring);
    for (;;) {
      int64_t head = atomic_load_explicit(hd, memory_order_acquire);
      int64_t tail = atomic_load_explicit(tl, memory_order_acquire);
      if (head >= tail) {


        if (use_mask) {
          atomic_fetch_and_explicit(p->inj_ready, ~(1ull << s),
                                    memory_order_seq_cst);
          if (atomic_load_explicit(tl, memory_order_acquire) >
              atomic_load_explicit(hd, memory_order_acquire))
            atomic_fetch_or_explicit(p->inj_ready, 1ull << s,
                                     memory_order_seq_cst);
        }
        break;
      }
      pool_copy_entry(p, p->scratch, ring_entry(p, ring, (uint64_t) head));
      mizu_entry_hdr *eh = (mizu_entry_hdr *) p->scratch;
      if (eh->rs_index >= p->hdr.result_slots) {


        mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "corrupt pool entry");
        break;
      }
      pool_announce(p);
      if (atomic_compare_exchange_strong_explicit(hd, &head, head + 1,
                                                  memory_order_seq_cst,
                                                  memory_order_relaxed)) {
        p->scan_start = s + 1;
        p->st_inj++;




        atomic_thread_fence(memory_order_seq_cst);
        uint64_t bit = 1ull << s;
        if (atomic_load_explicit(p->full_waiters, memory_order_relaxed) &
            bit) {
          uint64_t w = atomic_fetch_and_explicit(p->full_waiters, ~bit,
                                                 memory_order_seq_cst);
          if (w & bit) pool_unpark_sub(p, s);
        }
        return 1;
      }
      pool_announce_clear(p);

    }
  }
  return 0;
}









static int pool_deque_push(mizu_pool *p, const unsigned char *entry) {
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  int64_t b = atomic_load_explicit(&me->deque_bottom, memory_order_relaxed);
  int64_t t = atomic_load_explicit(&me->deque_top, memory_order_acquire);
  if (b - t >= (int64_t) me->deque_cap) return 0;
  pool_copy_entry(p, deque_entry_at(p, me, b), entry);
  atomic_store_explicit(&me->deque_bottom, b + 1, memory_order_release);
  return 1;
}






static int pool_deque_pop(mizu_pool *p) {
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  int64_t b = atomic_load_explicit(&me->deque_bottom, memory_order_relaxed);
  int64_t t = atomic_load_explicit(&me->deque_top, memory_order_acquire);
  if (t >= b) return 0;
  b--;
  pool_copy_entry(p, p->scratch, deque_entry_at(p, me, b));
  if (((mizu_entry_hdr *) p->scratch)->rs_index >= p->hdr.result_slots) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "corrupt pool entry");
    return 0;
  }
  pool_announce(p);
  atomic_store_explicit(&me->deque_bottom, b, memory_order_relaxed);
  atomic_thread_fence(memory_order_seq_cst);
  t = atomic_load_explicit(&me->deque_top, memory_order_relaxed);
  if (t < b) return 1;
  int got = 0;
  if (t == b)
    got = atomic_compare_exchange_strong_explicit(&me->deque_top, &t, t + 1,
                                                  memory_order_seq_cst,
                                                  memory_order_relaxed);
  atomic_store_explicit(&me->deque_bottom, b + 1, memory_order_relaxed);
  if (!got) pool_announce_clear(p);
  return got;
}

enum { MIZU_STEAL_EMPTY = 0, MIZU_STEAL_GOT, MIZU_STEAL_ABORT };







static int pool_reaping_free(mizu_wk_slot *w) {
  if (deque_nonempty(w)) return 0;
  int32_t expected = MIZU_WK_REAPING;
  atomic_compare_exchange_strong_explicit(&w->status, &expected, MIZU_WK_FREE,
                                          memory_order_seq_cst,
                                          memory_order_relaxed);
  return 1;
}






static int pool_steal_from(mizu_pool *p, uint32_t v) {
  mizu_wk_slot *w = &p->wk[v];
  int64_t t = atomic_load_explicit(&w->deque_top, memory_order_acquire);
  atomic_thread_fence(memory_order_seq_cst);
  int64_t b = atomic_load_explicit(&w->deque_bottom, memory_order_acquire);
  if (t >= b) {
    if (atomic_load_explicit(&w->status, memory_order_acquire) ==
        MIZU_WK_REAPING && !pool_reaping_free(w))
      return MIZU_STEAL_ABORT;
    return MIZU_STEAL_EMPTY;
  }
  pool_copy_entry(p, p->scratch, deque_entry_at(p, w, t));
  if (((mizu_entry_hdr *) p->scratch)->rs_index >= p->hdr.result_slots) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "corrupt pool entry");
    return MIZU_STEAL_ABORT;
  }
  pool_announce(p);
  if (!atomic_compare_exchange_strong_explicit(&w->deque_top, &t, t + 1,
                                               memory_order_seq_cst,
                                               memory_order_relaxed)) {
    pool_announce_clear(p);
    return MIZU_STEAL_ABORT;
  }
  if (atomic_load_explicit(&w->status, memory_order_acquire) ==
      MIZU_WK_REAPING)
    pool_reaping_free(w);
  p->st_steals++;
  return MIZU_STEAL_GOT;
}

static uint64_t pool_rng(mizu_pool *p) {
  uint64_t x = p->rng;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return p->rng = x;
}

#define MIZU_STEAL_ROUNDS 4








static int pool_steal_any(mizu_pool *p, int reaping_only) {
  uint32_t mw = p->hdr.max_workers;
  if (mw <= 1) return 0;
  for (int r = 0; r < MIZU_STEAL_ROUNDS; r++) {
    uint32_t start = (uint32_t) (pool_rng(p) % mw);
    for (uint32_t k = 0; k < mw; k++) {
      uint32_t i = (start + k) % mw;
      if ((int) i == p->wk_slot) continue;
      int32_t st = atomic_load_explicit(&p->wk[i].status,
                                        memory_order_acquire);
      if (st != MIZU_WK_REAPING && (reaping_only || st != MIZU_WK_LIVE))
        continue;
      if (pool_steal_from(p, i) == MIZU_STEAL_GOT) return 1;
      if (st == MIZU_WK_LIVE && deque_nonempty(&p->wk[i]))
        p->probe_victim = i;
    }
  }
  return 0;
}


static int pool_steal(mizu_pool *p) {
  p->probe_victim = UINT32_MAX;
  if (pool_steal_any(p, 0)) {
    p->probe_streak = 0;
    return 1;
  }



  if (p->probe_victim != UINT32_MAX &&
      ++p->probe_streak >= MIZU_PROBE_STREAK) {
    p->probe_streak = 0;
    if (pool_probe_worker(p, p->probe_victim)) pool_force_drain(p);
  }
  return 0;
}





static int pool_fairness_scan(mizu_pool *p) {
  if (pool_claim_rings(p, 0)) return 1;
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    if ((int) i == p->wk_slot) continue;
    if (atomic_load_explicit(&p->wk[i].status, memory_order_acquire) ==
        MIZU_WK_REAPING && pool_steal_from(p, i) == MIZU_STEAL_GOT)
      return 1;
  }
  return 0;
}





static int pool_next_task(mizu_pool *p) {
  if (++p->claims % MIZU_FAIRNESS_TICK == 0) {
    pool_stats_publish(p);
    if (pool_fairness_scan(p)) return 1;
  }
  if (pool_deque_pop(p)) return 1;
  if (pool_steal(p)) return 1;
  return pool_claim_rings(p, 1);
}



static int pool_work_hint(mizu_pool *p) {
  if (atomic_load_explicit(p->inj_ready, memory_order_acquire) != 0)
    return 1;
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    int32_t st = atomic_load_explicit(&p->wk[i].status,
                                      memory_order_acquire);
    if ((st == MIZU_WK_LIVE || st == MIZU_WK_REAPING) &&
        deque_nonempty(&p->wk[i]))
      return 1;
  }
  return 0;
}




static int pool_any_work(mizu_pool *p) {
  int any = 0;
  for (uint32_t s = 0; s < p->hdr.max_submitters; s++) {
    unsigned char *ring = pool_ring(p, s);
    if (atomic_load_explicit(ring_head(ring), memory_order_acquire) <
        atomic_load_explicit(ring_tail(ring), memory_order_acquire)) {
      atomic_fetch_or_explicit(p->inj_ready, 1ull << s,
                               memory_order_seq_cst);
      any = 1;
    }
  }
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    int32_t st = atomic_load_explicit(&p->wk[i].status,
                                      memory_order_acquire);
    if ((st == MIZU_WK_LIVE || st == MIZU_WK_REAPING) &&
        deque_nonempty(&p->wk[i]))
      any = 1;
  }
  return any;
}



static mizu_rs_hdr *pool_view_rs(pool_reap_view *v, uint32_t idx) {
  return (mizu_rs_hdr *) (v->results + (size_t) idx * v->hdr.slot);
}

static unsigned char *pool_view_deque_entry_at(pool_reap_view *v,
                                               mizu_wk_slot *w, int64_t i) {
  return v->base + w->deque_buf_off +
    ((uint64_t) i & ((uint64_t) w->deque_cap - 1)) * v->hdr.slot;
}

static int pool_view_deque_has(pool_reap_view *v, mizu_wk_slot *w,
                               uint32_t rs_index, uint64_t rs_seq) {
  int64_t b = atomic_load_explicit(&w->deque_bottom, memory_order_acquire);
  for (int64_t i = atomic_load_explicit(&w->deque_top, memory_order_acquire);
       i < b; i++) {
    mizu_entry_hdr *eh =
      (mizu_entry_hdr *) pool_view_deque_entry_at(v, w, i);
    if (eh->rs_index == rs_index && eh->rs_seq == rs_seq) return 1;
  }
  return 0;
}












static void pool_view_fail_in_flight(pool_reap_view *v, mizu_wk_slot *w) {
  int32_t inf = atomic_load_explicit(&w->in_flight_rs, memory_order_acquire);
  if (inf >= 0 && (uint32_t) inf < v->hdr.result_slots) {
    uint64_t seq = atomic_load_explicit(&w->in_flight_seq,
                                        memory_order_relaxed);


    if (pool_view_deque_has(v, w, (uint32_t) inf, seq)) {
      atomic_store_explicit(&w->in_flight_rs, -1, memory_order_relaxed);
      return;
    }
    mizu_rs_hdr *rs = pool_view_rs(v, (uint32_t) inf);
    int32_t self = (int32_t) (w - v->wk);










    for (;;) {
      int64_t seen = atomic_load_explicit(&rs->claimant_pid,
                                          memory_order_acquire);
      uint64_t cur = rs_load(rs);
      if (mizu_rs_seq(cur) != seq) break;
      int32_t st = mizu_rs_st(cur), wk = mizu_rs_wk(cur);
      if (st == MIZU_RS_PENDING || (st == MIZU_RS_RUNNING && wk == self)) {
        rs_stamp_pid(rs, seen, w->pid);
        if (rs_cas(rs, &cur, mizu_rs_pack(seq, self, MIZU_RS_DIED))) {
          pool_view_unpark_result_waiter(v, rs);
          break;
        }
      } else if (st == MIZU_RS_CANCEL && (wk < 0 || wk == self)) {

        if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) break;
      } else {
        break;
      }
    }
    atomic_store_explicit(&w->in_flight_rs, -1, memory_order_relaxed);
  }
}

static void pool_fail_in_flight(mizu_pool *p, mizu_wk_slot *w) {
  pool_view_fail_in_flight(&p->rv, w);
}








static void pool_view_fail_executing(pool_reap_view *v, uint32_t slot) {
  for (uint32_t i = 0; i < v->hdr.result_slots; i++) {
    mizu_rs_hdr *rs = pool_view_rs(v, i);
    for (;;) {
      int64_t seen = atomic_load_explicit(&rs->claimant_pid,
                                          memory_order_acquire);
      uint64_t cur = rs_load(rs);
      if (mizu_rs_wk(cur) != (int32_t) slot) break;
      int32_t st = mizu_rs_st(cur);
      if (st == MIZU_RS_RUNNING) {
        rs_stamp_pid(rs, seen, v->wk[slot].pid);
        if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_DIED))) {
          pool_view_unpark_result_waiter(v, rs);
          break;
        }
      } else if (st == MIZU_RS_CANCEL) {

        if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) break;
      } else {
        break;
      }
    }
  }
}

static void pool_fail_executing(mizu_pool *p, uint32_t slot) {
  pool_view_fail_executing(&p->rv, slot);
}





static void pool_view_orphan_and_finalize(pool_reap_view *v, mizu_wk_slot *w,
                                          uint32_t slot) {






  atomic_fetch_and_explicit(v->parked_workers, ~(1ull << slot),
                            memory_order_seq_cst);
  atomic_store_explicit(&w->park_state, MIZU_WPK_RUNNING,
                        memory_order_release);
  pool_view_fail_in_flight(v, w);


  pool_view_fail_executing(v, slot);
  int64_t b = atomic_load_explicit(&w->deque_bottom, memory_order_acquire);
  for (int64_t i = atomic_load_explicit(&w->deque_top, memory_order_acquire);
       i < b; i++) {
    mizu_entry_hdr *eh = (mizu_entry_hdr *) pool_view_deque_entry_at(v, w, i);
    if (eh->rs_index < v->hdr.result_slots)
      pool_view_unpark_result_waiter(v, pool_view_rs(v, eh->rs_index));
  }








  (void) pool_view_unpark_worker_from(v, slot);
  if (atomic_load_explicit(&w->deque_top, memory_order_acquire) >= b) {
    int32_t expected = MIZU_WK_REAPING;
    atomic_compare_exchange_strong_explicit(&w->status, &expected,
                                            MIZU_WK_FREE,
                                            memory_order_seq_cst,
                                            memory_order_relaxed);
  }
}













static void pool_view_reaping_sweep(pool_reap_view *v) {
  uint32_t mw = v->hdr.max_workers;
  for (uint32_t i = 0; i < mw; i++) {
    int32_t st = atomic_load_explicit(&v->wk[i].status,
                                      memory_order_acquire);
    if (st == MIZU_WK_LIVE || st == MIZU_WK_LEAVING ||
        st == MIZU_WK_CLAIMING)
      return;
  }
  for (uint32_t i = 0; i < mw; i++) {
    mizu_wk_slot *w = &v->wk[i];
    if (atomic_load_explicit(&w->status, memory_order_acquire) !=
        MIZU_WK_REAPING)
      continue;
    int64_t b = atomic_load_explicit(&w->deque_bottom,
                                     memory_order_acquire);
    for (int64_t k = atomic_load_explicit(&w->deque_top,
                                          memory_order_acquire);
         k < b; k++) {
      mizu_entry_hdr *eh = (mizu_entry_hdr *) pool_view_deque_entry_at(v, w, k);
      if (eh->rs_index >= v->hdr.result_slots) continue;
      mizu_rs_hdr *rs = pool_view_rs(v, eh->rs_index);




      for (;;) {
        int64_t seen = atomic_load_explicit(&rs->claimant_pid,
                                            memory_order_acquire);
        uint64_t cur = rs_load(rs);
        if (mizu_rs_seq(cur) != eh->rs_seq) break;
        int32_t st = mizu_rs_st(cur);
        if (st == MIZU_RS_PENDING) {
          rs_stamp_pid(rs, seen, w->pid);
          if (rs_cas(rs, &cur, mizu_rs_pack(eh->rs_seq, (int32_t) i,
                                            MIZU_RS_DIED))) {
            pool_view_unpark_result_waiter(v, rs);
            break;
          }
        } else if (st == MIZU_RS_CANCEL && mizu_rs_wk(cur) < 0) {

          if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) break;
        } else {
          break;
        }
      }
    }
    atomic_store_explicit(&w->deque_top, b, memory_order_release);
    int32_t expected = MIZU_WK_REAPING;
    atomic_compare_exchange_strong_explicit(&w->status, &expected,
                                            MIZU_WK_FREE,
                                            memory_order_seq_cst,
                                            memory_order_relaxed);
  }
}

static void pool_reaping_sweep(mizu_pool *p) {
  pool_view_reaping_sweep(&p->rv);
}

static void pool_reap_worker(pool_reap *r) {
  MIZU_ASSERT(r->held);
  if (!r->held) return;
  pool_reap_view *v = r->view;
  uint32_t slot = r->slot;
  mizu_wk_slot *w = &v->wk[slot];
  for (;;) {
    int32_t expected = atomic_load_explicit(&w->status,
                                            memory_order_acquire);
    if (expected == MIZU_WK_LIVE || expected == MIZU_WK_LEAVING) {
      if (!atomic_compare_exchange_strong_explicit(&w->status, &expected,
                                                   MIZU_WK_REAPING,
                                                   memory_order_seq_cst,
                                                   memory_order_relaxed))
        continue;
      pool_view_orphan_and_finalize(v, w, slot);
    } else if (expected == MIZU_WK_REAPING) {

      pool_view_orphan_and_finalize(v, w, slot);
    } else if (expected == MIZU_WK_CLAIMING) {



      if (!atomic_compare_exchange_strong_explicit(&w->status, &expected,
                                                   MIZU_WK_FREE,
                                                   memory_order_seq_cst,
                                                   memory_order_relaxed))
        continue;
    }


    pool_view_reaping_sweep(v);
    return;
  }
}







static int pool_probe_worker(mizu_pool *p, uint32_t slot) {
  mizu_wk_slot *w = &p->wk[slot];
  if (atomic_load_explicit(&w->status, memory_order_acquire) == MIZU_WK_FREE)
    return 0;


  int64_t dead_pid = w->pid;
  int dead = 0;
  if (p->live_all != NULL) {







    for (;;) {
      int expected = 0;
      if (atomic_compare_exchange_weak_explicit(&p->reap_owner[slot],
                                                &expected, 1,
                                                memory_order_acq_rel,
                                                memory_order_relaxed))
        break;
      if (atomic_load_explicit(&w->status, memory_order_acquire) ==
          MIZU_WK_FREE)
        return 0;
    }
    pool_reap r;
    pool_reap_init(&r, &p->rv, slot, p->live_all[slot], &p->reap_owner[slot], 0);
    if (!pool_reap_acquire(&r)) {
      pool_reap_release(&r);
      return 0;
    }
    pool_reap_worker(&r);
    pool_reap_release(&r);
    dead = 1;
  } else {
    char path[MIZU_PATH_BUF];
    intptr_t h;
    if (pool_live_path(p, path, sizeof(path), POOL_LIVE_WK, slot) != 0) return 0;
    dead = pool_probe_dead(path, w->live_dev, w->live_ino, &h);
    if (dead) {
      pool_reap r;
      pool_reap_init(&r, &p->rv, slot, h, NULL, 1);
      pool_reap_adopt(&r);
      pool_reap_worker(&r);
      pool_reap_release(&r);
    }
  }






  if (dead) pool_force_defer(p, slot, dead_pid);
  return dead;
}






static void pool_reap_submitter(pool_reap *r) {
  MIZU_ASSERT(r->held);
  if (!r->held) return;
  pool_reap_view *v = r->view;
  uint32_t j = r->slot;
  mizu_sub_slot *s = &v->sub[j];
  int32_t expected = MIZU_SUB_LIVE;
  if (!atomic_compare_exchange_strong_explicit(&s->status, &expected,
                                               MIZU_SUB_REAPING,
                                               memory_order_seq_cst,
                                               memory_order_acquire) &&
      expected != MIZU_SUB_REAPING)
    return;
  for (uint32_t k = 0; k < s->rs_count; k++) {
    mizu_rs_hdr *rs = pool_view_rs(v, s->rs_start + k);
    for (;;) {
      uint64_t cur = rs_load(rs);
      int32_t st = mizu_rs_st(cur);
      if (mizu_rs_live(st)) {
        if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_CANCEL)))
          continue;
        pool_view_unpark_result_waiter(v, rs);
      } else if (mizu_rs_collectible(st)) {
        if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE)))
          continue;
        pool_view_unpark_keeper_drop(v, mizu_rs_wk(cur));
      }
      break;
    }
  }
  atomic_store_explicit(&s->status, MIZU_SUB_FREE, memory_order_seq_cst);
}

static void pool_probe_submitter(mizu_pool *p, uint32_t j) {
  if ((int) j == p->sub_slot) return;
  mizu_sub_slot *s = &p->sub[j];
  if (atomic_load_explicit(&s->status, memory_order_acquire) ==
      MIZU_SUB_FREE)
    return;
  int reaped = 0;
  int64_t dead_pid = s->pid;
  if (p->live_all != NULL) {
    intptr_t h = p->live_all[p->hdr.max_workers + j];
    pool_reap r;
    pool_reap_init(&r, &p->rv, j, h, NULL, 0);
    if (!pool_reap_acquire(&r)) return;
    pool_reap_submitter(&r);
    pool_reap_release(&r);
    reaped = 1;
  } else {
    char path[MIZU_PATH_BUF];
    intptr_t h;
    if (pool_live_path(p, path, sizeof(path), POOL_LIVE_SUB, j) != 0) return;
    if (pool_probe_dead(path, s->live_dev, s->live_ino, &h)) {
      pool_reap r;
      pool_reap_init(&r, &p->rv, j, h, NULL, 1);
      pool_reap_adopt(&r);
      pool_reap_submitter(&r);
      reaped = 1;
      pool_reap_release(&r);
    }
  }



  if (reaped)
    pool_sub_force_defer(p, j, dead_pid);
}






static void pool_wk_death_cb(void *arg) {
  struct mizu_reap_ctx_s *c = arg;
  pool_reap_view *v = c->view;



  int expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&v->reap_owner[c->slot],
                                               &expected, 1,
                                               memory_order_acq_rel,
                                               memory_order_relaxed))
    return;
  pool_reap r;
  pool_reap_init(&r, v, c->slot, v->live_all[c->slot],
                 &v->reap_owner[c->slot], 0);
  if (pool_reap_acquire(&r)) {
    int64_t dead_pid = v->wk[c->slot].pid;
    pool_reap_worker(&r);
    pool_reap_unlock(&r);


    pool_view_force_defer(v, c->slot, dead_pid);
  }
  pool_reap_release(&r);
}






static int pool_watch_workers(mizu_pool *p, const uint32_t *slots, size_t n) {
  if (p->wk_watch == NULL) {
    p->wk_watch = calloc(p->hdr.max_workers, sizeof(*p->wk_watch));
    p->wk_dead = calloc(p->hdr.max_workers, sizeof(*p->wk_dead));
    p->reap_ctx = calloc(p->hdr.max_workers, sizeof(*p->reap_ctx));
    if (p->wk_watch == NULL || p->wk_dead == NULL || p->reap_ctx == NULL) {


      free(p->wk_watch);
      free(p->wk_dead);
      free(p->reap_ctx);
      p->wk_watch = NULL;
      p->wk_dead = NULL;
      p->reap_ctx = NULL;
      mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
      return -1;
    }
  }
  for (size_t i = 0; i < n; i++) {
    uint32_t s = slots[i];
    mizu_wk_slot *w = &p->wk[s];
    if (atomic_load_explicit(&w->status, memory_order_acquire) !=
        MIZU_WK_LIVE)
      continue;
    if (w->pid == (int64_t) p->self_pid) continue;
    if (p->wk_watch[s] != NULL) {
      mizu_death_watch_stop(p->wk_watch[s]);
      p->wk_watch[s] = NULL;
    }
    atomic_store_explicit(&p->wk_dead[s], 0, memory_order_relaxed);
    p->reap_ctx[s].view = &p->rv;
    p->reap_ctx[s].slot = s;

    p->wk_watch[s] = mizu_death_watch_start2((long) w->pid, &p->wk_dead[s],
                                            NULL, pool_wk_death_cb,
                                            &p->reap_ctx[s]);
  }
  return 0;
}






static int pool_watch_owner(mizu_pool *p, mizu_parker *own_pk) {
  if ((long) p->hdr.owner_pid == p->self_pid) return 0;
  p->watch = mizu_death_watch_start((long) p->hdr.owner_pid, &p->owner_dead,
                                   own_pk);
  if (p->watch == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "cannot watch owner process %llu",
                   (unsigned long long) p->hdr.owner_pid);
    return -1;
  }
  return 0;
}

static void pool_remove_live_files(mizu_pool *p) {
  char path[MIZU_PATH_BUF];
  for (uint32_t i = 0; i < p->hdr.max_workers; i++)
    if (pool_live_path(p, path, sizeof(path), POOL_LIVE_WK, i) == 0)
      (void) remove(path);
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++) {
    if (pool_live_path(p, path, sizeof(path), POOL_LIVE_SUB, j) == 0)
      (void) remove(path);


    char tag[16];
    snprintf(tag, sizeof(tag), "sub%u", j);
    mizu_notify_ep_unlink(p->livedir, p->shm.name, tag);
  }
  if (pool_live_path(p, path, sizeof(path), POOL_LIVE_OWNER, 0) == 0)
    (void) remove(path);
}







static void pool_orphan_teardown_try(mizu_pool *p) {
  if (p->live_owner == 0 ||
      mizu_live_try(p->live_owner) != MIZU_LIVE_ACQUIRED)
    return;
  pool_shutdown_broadcast(p);
  pool_remove_live_files(p);
  int n = 0;
  char **list = mizu_shm_reap(&n);
  for (int i = 0; i < n; i++) free(list[i]);
  free(list);
}



static mizu_result_sink pool_make_sink(mizu_pool *p, uint32_t rs_index,
                                      uint16_t sub_slot, uint64_t seq,
                                      uint64_t task_id) {
  mizu_rs_hdr *rs = pool_rs(p, rs_index);
  mizu_result_sink sink = {
    .p = p,
    .rs = rs,
    .payload = (unsigned char *) rs + sizeof(mizu_rs_hdr),
    .rs_index = rs_index,
    .inline_max = p->inline_rs,
    .sub_slot = sub_slot,
    .seq = seq,
    .task_id = task_id
  };
  return sink;
}

#ifdef MIZU_DEBUG
static void pool_exec_publish_assert(const mizu_result_sink *sink) {
  const mizu_pool *p = sink->p;
  MIZU_ASSERT(p->exec.depth != 0 || p->exec.recovery);
  MIZU_ASSERT(!p->exec.published);
  MIZU_ASSERT(sink->rs_index == p->exec.rs_index &&
              sink->seq == p->exec.seq &&
              sink->task_id == p->exec.task_id &&
              sink->sub_slot == p->exec.sub_slot);
  MIZU_ASSERT(sink->rs == pool_rs(p, sink->rs_index));
  MIZU_ASSERT(sink->payload == (unsigned char *) sink->rs + sizeof(mizu_rs_hdr));
  MIZU_ASSERT(sink->inline_max == p->inline_rs);
}

static void pool_exec_publish_done(mizu_pool *p) {
  p->exec.published = 1;
  p->exec.recovery = 0;
}
#  define MIZU_POOL_EXEC_PUBLISH_ASSERT(sink) pool_exec_publish_assert(sink)
#  define MIZU_POOL_EXEC_PUBLISH_DONE(p) pool_exec_publish_done(p)
#else
#  define MIZU_POOL_EXEC_PUBLISH_ASSERT(sink) ((void) 0)
#  define MIZU_POOL_EXEC_PUBLISH_DONE(p) ((void) 0)
#endif




static int pool_publish_tail(mizu_result_sink *sink, int ok) {
  MIZU_POOL_EXEC_PUBLISH_DONE(sink->p);
  mizu_pool *p = sink->p;
  mizu_rs_hdr *rs = sink->rs;
  uint8_t kind = p->h.fl.staging_kind;
  MIZU_ASSERT(kind != MIZU_KEEP_FREE ||
              (p->h.fl.staging == NULL && p->h.fl.staging_pin == NULL));
  pool_count_spill(p, (uint32_t) sink->sub_slot, &rs->ph);
  p->st_tasks++;




  uint64_t cur = mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_RUNNING);
  int published =
    rs_cas(rs, &cur, mizu_rs_pack(sink->seq, p->wk_slot,
                                  ok ? MIZU_RS_OK : MIZU_RS_ERR));
  if (published) {



    mizu_keeper_release(&p->h, p->keepers, sink->rs_index);
    if (kind != MIZU_KEEP_FREE) {
      mizu_keeper_commit(&p->h, p->keepers, sink->rs_index);


      if (p->keepers[sink->rs_index].kind == MIZU_KEEP_ZC) {
        p->keepers[sink->rs_index].key =
          MIZU_LED_KEY(MIZU_LED_SUB, sink->sub_slot);
        p->keepers[sink->rs_index].pid =
          sink->sub_slot < p->hdr.max_submitters ? p->sub[sink->sub_slot].pid
                                                 : 0;
      }
      pool_rk_add(p, sink->rs_index, sink->seq);
    }
    pool_unpark_result_waiter(p, rs);
  } else {


    mizu_keeper_discard(&p->h);
    if (cur == mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_CANCEL)) {
      rs_cas(rs, &cur, mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_FREE));



      if (sink->sub_slot < p->hdr.max_submitters)
        pool_probe_submitter(p, sink->sub_slot);
    }
  }
  atomic_store_explicit(&p->wk[p->wk_slot].in_flight_rs, -1,
                        memory_order_relaxed);
  pool_trace_emit(p,
                  published ? (ok ? MIZU_TRACE_DONE : MIZU_TRACE_ERROR)
                            : MIZU_TRACE_DROP,
                  sink->task_id);
  return published;
}






static int pool_publish_stale(mizu_result_sink *sink) {
  mizu_pool *p = sink->p;
  if (mizu_rs_seq(rs_load(sink->rs)) == sink->seq)
    return 0;
  atomic_store_explicit(&p->wk[p->wk_slot].in_flight_rs, -1,
                        memory_order_relaxed);
  pool_trace_emit(p, MIZU_TRACE_DROP, sink->task_id);
  return 1;
}






int mizu_result_publish(mizu_result_sink *sink, void *value) {
  MIZU_POOL_EXEC_PUBLISH_ASSERT(sink);
  mizu_pool *p = sink->p;
  mizu_stage_rollback(&p->h);
  if (pool_publish_stale(sink)) {
    MIZU_POOL_EXEC_PUBLISH_DONE(p);
    return 0;
  }
  if (p->h.binding.stage(value, &sink->rs->ph, sink->payload,
                         sink->inline_max, &p->h, p->h.binding.ctx) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STAGE, "staging failed");
    return -1;
  }
  if (p->h.fl.staging_kind != MIZU_KEEP_FREE &&
      pool_rk_reserve(p) != 0)
    return -1;
  return pool_publish_tail(sink, 1);
}

int mizu_result_publish_err(mizu_result_sink *sink, void *flattened,
                           uint32_t inline_n) {
  MIZU_POOL_EXEC_PUBLISH_ASSERT(sink);
  mizu_pool *p = sink->p;
  mizu_stage_rollback(&p->h);
  if (pool_publish_stale(sink)) {
    MIZU_POOL_EXEC_PUBLISH_DONE(p);
    return 0;
  }
  if (inline_n != 0) {



    if (inline_n > sink->inline_max) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "inline error envelope exceeds the slot budget");
      return -1;
    }
    sink->rs->ph.kind = MIZU_KIND_INLINE;
    sink->rs->ph.len = inline_n;
    sink->rs->ph.aux = MIZU_AUX_F_KEEPERLESS;
  } else {



    if (p->h.binding.stage(flattened, &sink->rs->ph, sink->payload,
                           sink->inline_max, &p->h, p->h.binding.ctx) != 0) {
      mizu_err_record(&p->h, MIZU_ERRCAT_STAGE, "staging failed");
      return -1;
    }
  }
  if (p->h.fl.staging_kind != MIZU_KEEP_FREE &&
      pool_rk_reserve(p) != 0)
    return -1;
  return pool_publish_tail(sink, 0);
}







void mizu_result_publish_lost(mizu_result_sink *sink) {
  MIZU_POOL_EXEC_PUBLISH_ASSERT(sink);
  MIZU_POOL_EXEC_PUBLISH_DONE(sink->p);
  mizu_pool *p = sink->p;
  mizu_rs_hdr *rs = sink->rs;
  uint64_t cur = mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_RUNNING);
  if (rs_cas(rs, &cur, mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_LOST))) {
    pool_unpark_result_waiter(p, rs);
  } else if (cur == mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_CANCEL)) {
    rs_cas(rs, &cur, mizu_rs_pack(sink->seq, p->wk_slot, MIZU_RS_FREE));
    if (sink->sub_slot < p->hdr.max_submitters)
      pool_probe_submitter(p, sink->sub_slot);
  }
  atomic_store_explicit(&p->wk[p->wk_slot].in_flight_rs, -1,
                        memory_order_relaxed);
  pool_trace_emit(p, MIZU_TRACE_DROP, sink->task_id);
}








static int pool_execute(mizu_pool *p, int catching) {
  if (p->h.binding.exec == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "no evaluator registered on this worker handle");
    return 1;
  }
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  mizu_entry_hdr *eh = (mizu_entry_hdr *) p->scratch;
  uint32_t rs_index = eh->rs_index;
  uint16_t sub_slot = eh->submitter_slot;
  uint64_t task_id = eh->task_id;
  mizu_rs_hdr *rs = pool_rs(p, rs_index);
  uint64_t seq = eh->rs_seq;












  uint64_t owned = mizu_rs_pack(seq, p->wk_slot, MIZU_RS_RUNNING);
  uint64_t cur = mizu_rs_pack(seq, -1, MIZU_RS_PENDING);
  if (!rs_cas(rs, &cur, owned)) {
    int claimed = 0;
    if (mizu_rs_seq(cur) == seq) {
      if (mizu_rs_st(cur) == MIZU_RS_CANCEL && mizu_rs_wk(cur) < 0) {





        if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE)) &&
            sub_slot < p->hdr.max_submitters)
          pool_probe_submitter(p, sub_slot);
      } else if (mizu_rs_st(cur) == MIZU_RS_DIED) {
        claimed = rs_cas(rs, &cur, owned);
      }
    }
    if (!claimed) {
      atomic_store_explicit(&me->in_flight_rs, -1, memory_order_relaxed);
      pool_trace_emit(p, MIZU_TRACE_DROP, task_id);
      return 0;
    }
  }



  atomic_store_explicit(&rs->claimant_pid, (int64_t) p->self_pid,
                        memory_order_relaxed);
  if (!catching &&
      (p->h.binding.flags & MIZU_BINDING_EXEC_UNWIND) != 0) {
    p->cur_rs_index = rs_index;
    p->cur_seq = seq;
    p->cur_task_id = task_id;
    p->cur_sub_slot = sub_slot;
  }




  cur = mizu_rs_pack(seq, p->wk_slot, MIZU_RS_CANCEL);
  if (rs_load(rs) == cur) {
    rs_cas(rs, &cur, mizu_rs_pack(seq, p->wk_slot, MIZU_RS_FREE));
    if (sub_slot < p->hdr.max_submitters)
      pool_probe_submitter(p, sub_slot);
    atomic_store_explicit(&me->in_flight_rs, -1, memory_order_relaxed);
    pool_trace_emit(p, MIZU_TRACE_DROP, task_id);
    return 0;
  }

  mizu_result_sink sink = pool_make_sink(p, rs_index, sub_slot, seq,
                                        task_id);
  pool_trace_emit(p, MIZU_TRACE_START, task_id);




  mizu_read_ctx rctx = p->h.read_tmpl;
  rctx.outcome = MIZU_RS_OK;
#ifdef MIZU_DEBUG
  pool_exec_state saved = p->exec;
  MIZU_ASSERT(catching || saved.depth == 0);
  MIZU_ASSERT(!saved.recovery);
  p->exec.depth++;
  p->exec.rs_index = rs_index;
  p->exec.seq = seq;
  p->exec.task_id = task_id;
  p->exec.sub_slot = sub_slot;
  p->exec.published = 0;
  p->exec.recovery = 0;
#endif
  int exec_rc = p->h.binding.exec(&eh->ph, p->scratch + sizeof(mizu_entry_hdr),
                                  (size_t) p->inline_entry, &sink, catching,
                                  &rctx);
#ifdef MIZU_DEBUG
  p->exec = saved;
#endif
  if (exec_rc != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "the binding's exec_fn failed (infrastructure failure)");
    return 1;
  }
  return 0;
}

void mizu_pool_exec_recovery_mark(mizu_pool *p, int in_flight) {
  if (p != NULL && (p->h.binding.flags & MIZU_BINDING_EXEC_UNWIND) != 0)
    p->in_eval = in_flight;
}

int mizu_pool_exec_recovery_sink(mizu_pool *p, mizu_result_sink *out) {
  if (p == NULL || (p->h.binding.flags & MIZU_BINDING_EXEC_UNWIND) == 0 ||
      !p->in_eval)
    return 0;
  p->in_eval = 0;
#ifdef MIZU_DEBUG
  MIZU_ASSERT(p->exec.depth == 1 && !p->exec.published);
  MIZU_ASSERT(p->exec.rs_index == p->cur_rs_index &&
              p->exec.seq == p->cur_seq &&
              p->exec.task_id == p->cur_task_id &&
              p->exec.sub_slot == p->cur_sub_slot);
  p->exec.depth = 0;
  p->exec.recovery = 1;
#endif
  *out = pool_make_sink(p, p->cur_rs_index, p->cur_sub_slot, p->cur_seq,
                        p->cur_task_id);
  return 1;
}

int mizu_pool_exec_recovery_active(const mizu_pool *p) {
  return p != NULL && (p->h.binding.flags & MIZU_BINDING_EXEC_UNWIND) != 0 &&
    p->in_eval;
}





typedef enum pool_run_result_e {
  POOL_RUN_TASK = 1,
  POOL_RUN_IDLE = 0,
  POOL_RUN_SHUTDOWN = -1,
  POOL_RUN_RETIRED = -2,
  POOL_RUN_OWNER_GONE = -3,
  POOL_RUN_ERROR = -4
} pool_run_result;










static pool_run_result pool_step_impl(mizu_pool *p, double timeout_ms,
                                      int single) {
  MIZU_ASSERT(single || timeout_ms < 0);
  if (p->h.binding.exec == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "no evaluator registered on this worker handle");
    return POOL_RUN_ERROR;
  }
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  uint64_t my_bit = 1ull << p->wk_slot;
  double deadline = mizu_deadline(timeout_ms);







  MIZU_ASSERT(!p->in_eval);
  p->in_eval = 0;
  if (p->announced) {
    atomic_store_explicit(&me->park_state, MIZU_WPK_RUNNING,
                          memory_order_relaxed);
    atomic_fetch_and_explicit(p->parked_workers, ~my_bit,
                              memory_order_seq_cst);
    p->announced = 0;
  }

  for (;;) {
    pool_reap_quota(p);
    if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
      pool_stats_publish(p);
      return POOL_RUN_SHUTDOWN;
    }
    if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {


      pool_orphan_teardown_try(p);
      pool_stats_publish(p);
      return POOL_RUN_OWNER_GONE;
    }
    if (atomic_load_explicit(&me->retire, memory_order_acquire) != 0) {
      pool_stats_publish(p);
      return POOL_RUN_RETIRED;
    }

    if (pool_next_task(p)) {



      p->scan_budget_ns = MIZU_SPIN_BUDGET_NS;
      if (pool_execute(p, 0) != 0) return POOL_RUN_ERROR;
      if (single) return POOL_RUN_TASK;
      if (mizu_check_interrupt(&p->h.binding)) {
        pool_intr(p);
        return POOL_RUN_ERROR;
      }
      continue;
    }

    if (timeout_ms == 0) {
      pool_idle_sweep(p);
      pool_stats_publish(p);
      return POOL_RUN_IDLE;
    }






    double until = mizu_now() + (double) p->scan_budget_ns / 1e9;
    if (deadline >= 0 && deadline < until) until = deadline;
    int caught;
    MIZU_SPIN_WAIT(pool_work_hint(p), until,
                  p->hdr.max_workers <= 4 ? MIZU_SPIN_CLOCK_EVERY_LIGHT / 2
                                          : MIZU_SPIN_CLOCK_EVERY,
                  caught);
    if (caught) {
      p->scan_budget_ns = MIZU_SPIN_BUDGET_NS;
      continue;
    }
    p->scan_budget_ns = p->scan_budget_ns / 2 < MIZU_SPIN_FLOOR_NS ?
      MIZU_SPIN_FLOOR_NS : p->scan_budget_ns / 2;



    if (mizu_check_interrupt(&p->h.binding)) {
      pool_intr(p);
      return POOL_RUN_ERROR;
    }



    uint32_t e = mizu_parker_snapshot(pool_wk_pk(p, (uint32_t) p->wk_slot));
    p->announced = 1;
    atomic_store_explicit(&me->park_state, MIZU_WPK_IDLE,
                          memory_order_relaxed);
    pool_stats_publish(p);
    atomic_fetch_or_explicit(p->parked_workers, my_bit,
                             memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);






    pool_idle_sweep(p);




    if (pool_any_work(p) ||
        atomic_load_explicit(&me->retire, memory_order_acquire) != 0 ||
        atomic_load_explicit(p->shutdown, memory_order_acquire) != 0 ||
        atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
      atomic_fetch_and_explicit(p->parked_workers, ~my_bit,
                                memory_order_seq_cst);
      atomic_store_explicit(&me->park_state, MIZU_WPK_RUNNING,
                            memory_order_relaxed);
      p->announced = 0;
      continue;
    }
    int32_t expected = MIZU_WPK_IDLE;
    if (atomic_compare_exchange_strong_explicit(&me->park_state, &expected,
                                                MIZU_WPK_PARKED,
                                                memory_order_seq_cst,
                                                memory_order_relaxed)) {
      long ms = -1;
      if (deadline >= 0) {
        double rem = deadline - mizu_now();


        ms = rem <= 0 ? 0
           : rem * 1000 < 0x1p63 ? (long) (rem * 1000) + 1
           : MIZU_PARK_NOMINAL_MS;
      }
      mizu_park_bracket(&p->h.binding, 1);
      mizu_park(pool_wk_pk(p, (uint32_t) p->wk_slot), e, ms);
      mizu_park_bracket(&p->h.binding, 0);
      p->st_parks++;
    }
    atomic_fetch_and_explicit(p->parked_workers, ~my_bit,
                              memory_order_seq_cst);
    atomic_store_explicit(&me->park_state, MIZU_WPK_RUNNING,
                          memory_order_relaxed);
    p->announced = 0;
    pool_stats_publish(p);
    if (mizu_check_interrupt(&p->h.binding)) {
      pool_intr(p);
      return POOL_RUN_ERROR;
    }
    if (deadline >= 0 && mizu_now() >= deadline) {
      pool_idle_sweep(p);
      return POOL_RUN_IDLE;
    }
  }
}





static int pool_worker_live(mizu_pool *p) {
  if (p->role != MIZU_ROLE_WORKER || p->wk_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a worker handle");
    return 0;
  }
  if (p->live_self == 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "worker has left the pool");
    return 0;
  }
  return 1;
}

int mizu_pool_step(mizu_pool *p, double timeout_ms) {
  if (pool_get(p) == NULL) return MIZU_STEP_SHUTDOWN;
  if (!pool_worker_live(p)) return MIZU_STEP_SHUTDOWN;
  switch (pool_step_impl(p, timeout_ms, 1)) {
  case POOL_RUN_TASK: return MIZU_STEP_TASK;
  case POOL_RUN_IDLE: return MIZU_STEP_IDLE;
  case POOL_RUN_RETIRED: return MIZU_STEP_RETIRED;
  case POOL_RUN_SHUTDOWN:
  case POOL_RUN_OWNER_GONE:
  case POOL_RUN_ERROR:
    return MIZU_STEP_SHUTDOWN;
  }
  return MIZU_STEP_SHUTDOWN;
}

mizu_worker_exit mizu_pool_worker_run(mizu_pool *p) {
  if (pool_get(p) == NULL) return MIZU_EXIT_ERROR;
  if (!pool_worker_live(p)) return MIZU_EXIT_ERROR;
  switch (pool_step_impl(p, -1, 0)) {
  case POOL_RUN_SHUTDOWN: return MIZU_EXIT_SHUTDOWN;
  case POOL_RUN_RETIRED: return MIZU_EXIT_RETIRED;
  case POOL_RUN_OWNER_GONE: return MIZU_EXIT_OWNER_GONE;
  case POOL_RUN_TASK:
  case POOL_RUN_IDLE:
  case POOL_RUN_ERROR:
    return MIZU_EXIT_ERROR;
  }
  return MIZU_EXIT_ERROR;
}








static void pool_task_keeper_drop(mizu_pool *p, uint32_t idx, int32_t key,
                                  int64_t pid) {
  if (pool_split_waiter(p)) {
    pool_rel_defer(p, idx);
    return;
  }
  mizu_sub_slot *me = &p->sub[p->sub_slot];
  if (idx < me->rs_start || idx >= me->rs_start + me->rs_count) return;
  mizu_keeper *keepers =
    p->role == MIZU_ROLE_WORKER ? p->sub_keepers : p->keepers;
  uint32_t local = idx - me->rs_start;
  if (keepers[local].kind == MIZU_KEEP_ZC) {
    keepers[local].key = key >= 0 ? MIZU_LED_KEY(MIZU_LED_WK, key) : MIZU_LED_CHANNEL;
    keepers[local].pid = pid;
  }
  mizu_keeper_release(&p->h, keepers, local);
}



static void pool_collect_learn(mizu_pool *p, double t_wait,
                               uint64_t budget) {
  if (t_wait < 0) return;
  p->collect_budget_ns =
    mizu_spin_learn((mizu_now() - t_wait) * 1e9, budget,
                   (uint64_t) MIZU_COLLECT_SPIN_BUDGET_NS);
}









static void *pool_read_outcome(mizu_pool *p, mizu_rs_hdr *rs, int32_t st,
                               int32_t died_slot, int64_t died_pid,
                               uint32_t *rflags_out,
                               const mizu_slot_hdr *snapshot) {
  mizu_read_ctx ctx = p->h.read_tmpl;
  ctx.outcome = st;
  ctx.died_slot = died_slot;
  ctx.died_pid = died_pid;
  const mizu_slot_hdr nil = { MIZU_KIND_NIL, 0, 0 };
  const mizu_slot_hdr *hdr = snapshot != NULL ? snapshot : &nil;
  if (snapshot != NULL) {
    uint64_t span = hdr->kind == MIZU_KIND_RAWSPILL ?
      mizu_aux_hi(hdr->aux) : hdr->len;
    if (span > p->inline_rs ||
        (hdr->kind == MIZU_KIND_RAWSPILL && span >= MIZU_NAME_MAX)) {
      *rflags_out = MIZU_READ_CONSUME;
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "corrupt payload slot");
      return NULL;
    }
  }
  void *v = p->h.binding.read(hdr, (unsigned char *) rs + sizeof(mizu_rs_hdr),
                              p->inline_rs, &ctx);
  *rflags_out = ctx.flags;
  if (v == NULL && !(ctx.flags & MIZU_READ_CONSUME)) {
    const char *what =
      ctx.gone ? "payload region vanished" :
      st == MIZU_RS_OK ? "payload read failed" :
      st == MIZU_RS_ERR ? "task failed" :
      st == MIZU_RS_DIED ? "worker died while executing this task" :
      st == MIZU_RS_LOST ? "task lost: payload region vanished" :
      "task cancelled or pool stopped";
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "%s", what);
  }
  return v;
}























static void *pool_rs_claim(mizu_pool *p, mizu_rs_hdr *rs, uint32_t idx,
                           uint64_t seq, int *taken_back) {
  *taken_back = 0;





  uint64_t cur = rs_load(rs);
  if (!pool_word_match(cur, seq)) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "task handle already collected or invalidated");
    return NULL;
  }
  int32_t st = mizu_rs_st(cur);
  int32_t w = mizu_rs_wk(cur);



  int64_t cpid = atomic_load_explicit(&rs->claimant_pid,
                                      memory_order_relaxed);
  switch (st) {
  case MIZU_RS_OK:
  case MIZU_RS_ERR: {
    uint32_t rflags = 0;
    const mizu_slot_hdr hdr = rs->ph;
    void *v = pool_read_outcome(p, rs, st, -1, 0, &rflags, &hdr);
    if (v == NULL && !(rflags & MIZU_READ_CONSUME)) return NULL;
#ifdef MIZU_TEST_HOOKS
    if (mizu_pool_release_test_hook != NULL)
      mizu_pool_release_test_hook(p);
#endif
    if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) {


      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected");
      return NULL;
    }
    pool_task_keeper_drop(p, idx, w, cpid);
    if (!mizu_keeperless(hdr.kind, hdr.aux))
      pool_unpark_keeper_drop(p, w);
    return v;
  }
  case MIZU_RS_DIED: {
    uint32_t rflags = 0;
#ifdef MIZU_TEST_HOOKS
    if (mizu_pool_release_test_hook != NULL)
      mizu_pool_release_test_hook(p);
#endif
    if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) {
      if (pool_word_match(cur, seq) && mizu_rs_live(mizu_rs_st(cur))) {
        *taken_back = 1;
        return NULL;
      }
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected");
      return NULL;
    }
    pool_task_keeper_drop(p, idx, w, cpid);
    if (w >= 0 && (uint32_t) w < p->hdr.max_workers) {
      if (pool_split_waiter(p)) pool_force_defer(p, (uint32_t) w, cpid);
      else mizu_ledger_force(&p->h.fl, MIZU_LED_WK, w, cpid);
    }
    return pool_read_outcome(p, rs, st, w, cpid, &rflags, NULL);
  }
  case MIZU_RS_LOST: {



    uint32_t rflags = 0;
#ifdef MIZU_TEST_HOOKS
    if (mizu_pool_release_test_hook != NULL)
      mizu_pool_release_test_hook(p);
#endif
    if (!rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected");
      return NULL;
    }
    pool_task_keeper_drop(p, idx, w, cpid);
    return pool_read_outcome(p, rs, st, -1, 0, &rflags, NULL);
  }
  case MIZU_RS_CANCEL: {
    uint32_t rflags = 0;
    return pool_read_outcome(p, rs, st, -1, 0, &rflags, NULL);
  }
  case MIZU_RS_FREE:
  default:
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "task handle already collected");
    return NULL;
  }
}

typedef enum {
  POOL_HELP_FAILED = -1, POOL_HELP_NONE = 0, POOL_HELP_RAN = 1
} pool_help_result;



static pool_help_result pool_help_beat(mizu_pool *p) {
  int got = pool_deque_pop(p);
  if (!got) got = pool_steal_any(p, p->help_depth >= MIZU_HELP_DEPTH_LIMIT);
  if (!got) return POOL_HELP_NONE;
  p->st_helps++;
  p->help_depth++;
  int rc = pool_execute(p, 1);
  p->help_depth--;
  return rc != 0 ? POOL_HELP_FAILED : POOL_HELP_RAN;
}

mizu_status mizu_pool_collect(mizu_pool *p, const mizu_task *t,
                            void **value_out, double timeout_ms) {
  if (value_out != NULL) *value_out = NULL;
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (!pool_split_waiter(p)) pool_deferred_drain(p);
  if (t == NULL || mizu_task_rs_index(t) >= p->hdr.result_slots) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid task handle");
    return MIZU_ERR;
  }
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's task handle");
    return MIZU_ERR;
  }
  mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(t));
  double deadline = -1;
  double t_wait = -1;

  int32_t st;
  int taken_back;
again:
  for (;;) {
    if (!pool_seq_match(rs, mizu_task_seq(t))) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected or invalidated");
      return MIZU_ERR;
    }
    if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0)
      pool_orphan_teardown_try(p);
    st = mizu_rs_st(rs_load(rs));
    if (!mizu_rs_live(st)) break;











    if (p->role == MIZU_ROLE_WORKER && p->wk_slot >= 0 &&
        p->h.binding.exec != NULL) {
      switch (pool_help_beat(p)) {
      case POOL_HELP_FAILED: return MIZU_ERR;
      case POOL_HELP_RAN: continue;
      case POOL_HELP_NONE: break;
      }
    }

    if (timeout_ms == 0) return MIZU_TIMEOUT;






    double now = mizu_now();
    if (t_wait < 0) t_wait = now;
    if (deadline < 0 && timeout_ms > 0)
      deadline = now + timeout_ms / 1000;






    uint64_t budget = p->collect_budget_ns;
    double until = now + (double) budget / 1e9;
    if (deadline >= 0 && deadline < until) until = deadline;
    int caught;

    MIZU_SPIN_WAIT(!mizu_rs_live(st = mizu_rs_st(rs_load(rs))), until,
                  MIZU_SPIN_CLOCK_EVERY_LIGHT, caught);
    if (caught) {
      pool_collect_learn(p, t_wait, budget);
      break;
    }



    uint32_t e = mizu_parker_snapshot(pool_sub_pk(p, (uint32_t) p->sub_slot));
    atomic_store_explicit(&rs->waiter_slot, p->sub_slot,
                          memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    if (!mizu_rs_live(mizu_rs_st(rs_load(rs)))) {
      pool_collect_learn(p, t_wait, budget);
      continue;
    }
    long ms = mizu_wait_ms(deadline);
    if (ms < 0) return MIZU_TIMEOUT;
    mizu_park_bracket(&p->h.binding, 1);
    mizu_park(pool_sub_pk(p, (uint32_t) p->sub_slot), e, ms);
    mizu_park_bracket(&p->h.binding, 0);
    p->st_collect_parks++;
    if (mizu_check_interrupt(&p->h.binding)) return pool_intr(p);
    uint64_t cur = rs_load(rs);
    st = mizu_rs_st(cur);
    if (!mizu_rs_live(st)) {
      pool_collect_learn(p, t_wait, budget);
      break;
    }


    {
      int32_t claimant = mizu_rs_wk(cur);
      if (claimant >= 0 && (uint32_t) claimant < p->hdr.max_workers &&
          pool_probe_worker(p, (uint32_t) claimant) &&
          !pool_split_waiter(p))
        pool_force_drain(p);
      if (deadline >= 0 && mizu_now() >= deadline &&
          mizu_rs_live(mizu_rs_st(rs_load(rs))))
        return MIZU_TIMEOUT;
    }
  }

  void *v = pool_rs_claim(p, rs, mizu_task_rs_index(t), mizu_task_seq(t),
                          &taken_back);
  if (v == NULL) {
    if (taken_back) goto again;
    return MIZU_ERR;
  }
  if (value_out != NULL) *value_out = v;
  return MIZU_OK;
}

mizu_status mizu_pool_collect_terminal(mizu_pool *p, const mizu_task *tasks,
                                       size_t n, void **values_out,
                                       size_t *count_out, size_t *fail_out) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (!pool_split_waiter(p)) pool_deferred_drain(p);
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's task handle");
    return MIZU_ERR;
  }
  if (n > 0 && (tasks == NULL || values_out == NULL)) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "expected a task array and a values array");
    return MIZU_ERR;
  }
  if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0)
    pool_orphan_teardown_try(p);
  size_t count = 0, i = 0;
  if (n > 0) memset(values_out, 0, n * sizeof *values_out);
  for (i = 0; i < n; i++) {
    const uint32_t idx = mizu_task_rs_index(&tasks[i]);
    if (idx >= p->hdr.result_slots) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid task handle");
      goto fail;
    }
    mizu_rs_hdr *rs = pool_rs(p, idx);


    const uint64_t cur = rs_load(rs);
    if (!pool_word_match(cur, mizu_task_seq(&tasks[i]))) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected or invalidated");
      goto fail;
    }
    if (mizu_rs_live(mizu_rs_st(cur))) continue;
    int taken_back;
    void *v = pool_rs_claim(p, rs, idx, mizu_task_seq(&tasks[i]),
                            &taken_back);
    if (v == NULL) {
      if (taken_back) continue;
      goto fail;
    }
    values_out[i] = v;
    count++;
  }
  if (count_out != NULL) *count_out = count;
  return MIZU_OK;
fail:
  if (count_out != NULL) *count_out = count;
  if (fail_out != NULL) *fail_out = i;
  return MIZU_ERR;
}




static int pool_any_terminal(mizu_rs_hdr **rss, size_t n, size_t *found,
                             int32_t *st) {
  for (size_t i = 0; i < n; i++) {
    int32_t si = mizu_rs_st(rs_load(rss[i]));
    if (!mizu_rs_live(si)) {
      *found = i;
      *st = si;
      return 1;
    }
  }
  return 0;
}

static int pool_all_terminal(mizu_rs_hdr **rss, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (mizu_rs_live(mizu_rs_st(rs_load(rss[i]))))
      return 0;
  return 1;
}






static void pool_any_unannounce(mizu_rs_hdr **rss, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (mizu_rs_live(mizu_rs_st(rs_load(rss[i]))))
      atomic_store_explicit(&rss[i]->waiter_slot, -1, memory_order_relaxed);
}

static mizu_status pool_collect_resolve(mizu_pool *p, const mizu_task *tasks,
                                       size_t n, const int all,
                                       mizu_rs_hdr ***rss_out, int *resolved,
                                       size_t *found, int32_t *st) {
  if (tasks == NULL || n == 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "expected a non-empty task array");
    return MIZU_ERR;
  }
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's task handle");
    return MIZU_ERR;
  }
  mizu_rs_hdr **rss = malloc(n * sizeof(*rss));
  if (rss == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return MIZU_ERR;
  }
  size_t live = 0, first = n;
  int32_t first_st = MIZU_RS_PENDING;
  for (size_t i = 0; i < n; i++) {
    if (mizu_task_rs_index(&tasks[i]) >= p->hdr.result_slots) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid task handle");
      free(rss);
      return MIZU_ERR;
    }
    mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(&tasks[i]));
    uint64_t cur = rs_load(rs);
    if (!pool_word_match(cur, mizu_task_seq(&tasks[i]))) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected or invalidated");
      free(rss);
      return MIZU_ERR;
    }
    rss[i] = rs;
    int32_t si = mizu_rs_st(cur);
    if (mizu_rs_live(si)) {
      live++;
    } else if (first == n) {
      first = i;
      first_st = si;
    }
  }
  if (found != NULL) *found = first;
  if (st != NULL) *st = first_st;
  *resolved = all ? live == 0 : first < n;
  *rss_out = rss;
  return MIZU_OK;
}










#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline mizu_status pool_wait_set(mizu_pool *p, mizu_rs_hdr **rss,
                                       size_t n, const int all, int *resolved,
                                       double timeout_ms, double *deadline,
                                       double *t_wait, size_t *found,
                                       int32_t *st) {
#define POOL_SET_DONE() \
  (all ? pool_all_terminal(rss, n) : pool_any_terminal(rss, n, found, st))
  for (;;) {
    if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0) {
      pool_orphan_teardown_try(p);
      *resolved = -1;
    }
    if (*resolved >= 0) {
      int done = *resolved;
      *resolved = -1;
      if (done) break;
    } else if (POOL_SET_DONE()) {
      break;
    }

    if (p->role == MIZU_ROLE_WORKER && p->wk_slot >= 0 &&
        p->h.binding.exec != NULL) {
      switch (pool_help_beat(p)) {
      case POOL_HELP_FAILED:
        pool_any_unannounce(rss, n);
        return MIZU_ERR;
      case POOL_HELP_RAN:
        continue;
      case POOL_HELP_NONE:
        break;
      }
    }

    if (timeout_ms == 0) return MIZU_TIMEOUT;

    double now = mizu_now();
    if (*t_wait < 0) *t_wait = now;
    if (*deadline < 0 && timeout_ms > 0)
      *deadline = now + timeout_ms / 1000;



    uint64_t budget = p->collect_budget_ns;
    double until = now + (double) budget / 1e9;
    if (*deadline >= 0 && *deadline < until) until = *deadline;
    int caught;
    MIZU_SPIN_WAIT(POOL_SET_DONE(), until,
                  n <= 4 ? MIZU_SPIN_CLOCK_EVERY_LIGHT :
                           MIZU_SPIN_CLOCK_EVERY, caught);
    if (caught) {
      pool_collect_learn(p, *t_wait, budget);
      break;
    }





    uint32_t e = mizu_parker_snapshot(pool_sub_pk(p, (uint32_t) p->sub_slot));
    for (size_t i = 0; i < n; i++)
      if (!all || mizu_rs_live(mizu_rs_st(rs_load(rss[i]))))
        atomic_store_explicit(&rss[i]->waiter_slot, p->sub_slot,
                              memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    if (POOL_SET_DONE()) {
      pool_collect_learn(p, *t_wait, budget);
      break;
    }
    long ms = mizu_wait_ms(*deadline);
    if (ms < 0) {
      pool_any_unannounce(rss, n);
      return MIZU_TIMEOUT;
    }
    mizu_park_bracket(&p->h.binding, 1);
    mizu_park(pool_sub_pk(p, (uint32_t) p->sub_slot), e, ms);
    mizu_park_bracket(&p->h.binding, 0);
    p->st_collect_parks++;
    if (mizu_check_interrupt(&p->h.binding)) {
      pool_any_unannounce(rss, n);
      return pool_intr(p);
    }
    if (POOL_SET_DONE()) {
      pool_collect_learn(p, *t_wait, budget);
      break;
    }
    for (size_t i = 0; i < n; i++) {
      int32_t claimant = mizu_rs_wk(rs_load(rss[i]));
      if (claimant >= 0 && (uint32_t) claimant < p->hdr.max_workers &&
          pool_probe_worker(p, (uint32_t) claimant) &&
          !pool_split_waiter(p))
        pool_force_drain(p);
    }
    if (*deadline >= 0 && mizu_now() >= *deadline &&
        !POOL_SET_DONE()) {
      pool_any_unannounce(rss, n);
      return MIZU_TIMEOUT;
    }
  }
#undef POOL_SET_DONE
  return MIZU_OK;
}

mizu_status mizu_pool_collect_any(mizu_pool *p, const mizu_task *tasks,
                                size_t n, size_t *index_out,
                                void **value_out, double timeout_ms) {
  if (value_out != NULL) *value_out = NULL;
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (!pool_split_waiter(p)) pool_deferred_drain(p);
  if (index_out == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "expected an index out-param");
    return MIZU_ERR;
  }
  mizu_rs_hdr **rss;
  double deadline = -1;
  double t_wait = -1;
  size_t found;
  int32_t st;
  int resolved;
  if (pool_collect_resolve(p, tasks, n, 0, &rss, &resolved, &found, &st) !=
      MIZU_OK)
    return MIZU_ERR;
  int taken_back;

again:
  {
    mizu_status ws = pool_wait_set(p, rss, n, 0, &resolved, timeout_ms,
                                  &deadline, &t_wait, &found, &st);
    if (ws != MIZU_OK) {
      free(rss);
      return ws;
    }
  }

  pool_any_unannounce(rss, n);
  *index_out = found;
  void *v = pool_rs_claim(p, rss[found], mizu_task_rs_index(&tasks[found]),
                          mizu_task_seq(&tasks[found]), &taken_back);
  if (v == NULL && taken_back) goto again;
  free(rss);
  if (v == NULL) return MIZU_ERR;
  if (value_out != NULL) *value_out = v;
  return MIZU_OK;
}






static mizu_status pool_collect_all_impl(mizu_pool *p, const mizu_task *tasks,
                                        size_t n, mizu_obj_sink sink,
                                        void *ctx, size_t *err_index_out,
                                        size_t *consumed_out,
                                        double timeout_ms) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (!pool_split_waiter(p)) pool_deferred_drain(p);
  if (consumed_out != NULL) *consumed_out = 0;


  if (err_index_out != NULL) *err_index_out = n;
  mizu_rs_hdr **rss;
  double deadline = -1;
  double t_wait = -1;
  int resolved;
  if (pool_collect_resolve(p, tasks, n, 1, &rss, &resolved, NULL, NULL) !=
      MIZU_OK)
    return MIZU_ERR;
  int taken_back;

again:
  {
    mizu_status ws = pool_wait_set(p, rss, n, 1, &resolved, timeout_ms,
                                  &deadline, &t_wait, NULL, NULL);
    if (ws != MIZU_OK) {
      free(rss);
      return ws;
    }
  }

  pool_any_unannounce(rss, n);







  size_t err = n;
  for (size_t i = 0; i < n; i++)
    if (mizu_rs_st(rs_load(rss[i])) != MIZU_RS_OK) {
      err = i;
      break;
    }
  mizu_status rc = MIZU_OK;
  if (err < n) {
    void *v = pool_rs_claim(p, rss[err], mizu_task_rs_index(&tasks[err]),
                            mizu_task_seq(&tasks[err]), &taken_back);
    if (v == NULL) {
      if (taken_back) goto again;
      rc = MIZU_ERR;

    } else if (sink != NULL) {
      sink(ctx, err, v);
    }
  } else {
    for (size_t i = 0; i < n; i++) {
      void *v = pool_rs_claim(p, rss[i], mizu_task_rs_index(&tasks[i]),
                              mizu_task_seq(&tasks[i]), &taken_back);
      if (v == NULL) {
        err = i;
        rc = MIZU_ERR;
        break;
      }
      if (sink != NULL) sink(ctx, i, v);

      if (consumed_out != NULL)
        *consumed_out = i + 1;

    }
  }
  free(rss);
  if (err_index_out != NULL) *err_index_out = err;
  return rc;
}

static void pool_array_sink(void *ctx, size_t i, void *obj) {
  ((void **) ctx)[i] = obj;
}

mizu_status mizu_pool_collect_all_fn(mizu_pool *p, const mizu_task *tasks,
                                   size_t n, mizu_obj_sink sink, void *ctx,
                                   size_t *err_index_out,
                                   size_t *consumed_out, double timeout_ms) {
  return pool_collect_all_impl(p, tasks, n, sink, ctx, err_index_out,
                               consumed_out, timeout_ms);
}

mizu_status mizu_pool_collect_all(mizu_pool *p, const mizu_task *tasks,
                                size_t n, void **values_out,
                                size_t *err_index_out, size_t *consumed_out,
                                double timeout_ms) {
  if (values_out != NULL)
    for (size_t i = 0; i < n; i++) values_out[i] = NULL;
  return pool_collect_all_impl(p, tasks, n,
                               values_out != NULL ? pool_array_sink : NULL,
                               values_out, err_index_out, consumed_out,
                               timeout_ms);
}





static void pool_notify_orphan_check(mizu_pool *p) {
  if (atomic_load_explicit(&p->owner_dead, memory_order_acquire) != 0)
    pool_orphan_teardown_try(p);
}

mizu_status mizu_pool_notify_arm(mizu_pool *p, int on) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's handle");
    return MIZU_ERR;
  }
  if (on) pool_notify_orphan_check(p);
  mizu_sub_slot *s = &p->sub[p->sub_slot];



  if (on && pool_notify_ep(p) == NULL) return MIZU_ERR;
  mizu_notify_arm_word(p->ntfy_ep, &p->ntfy_armed, &s->notify, on);
  return MIZU_OK;
}

static mizu_rs_hdr *pool_task_notify_rs(mizu_pool *p, const mizu_task *t) {
  if (mizu_task_rs_index(t) >= p->hdr.result_slots) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid task handle");
    return NULL;
  }
  mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(t));
  const uint64_t cur = rs_load(rs);
  if (!pool_word_match(cur, mizu_task_seq(t)) ||
      mizu_rs_st(cur) == MIZU_RS_FREE) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "task handle already collected or invalidated");
    return NULL;
  }
  return rs;
}

mizu_status mizu_pool_task_notify(mizu_pool *p, const mizu_task *tasks,
                                 size_t n, int on) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's handle");
    return MIZU_ERR;
  }
  if (tasks == NULL && n > 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "expected a non-empty task array");
    return MIZU_ERR;
  }
  const int32_t announce = (int32_t) p->sub_slot | MIZU_WS_NOTIFY;
  if (on) {
    pool_notify_orphan_check(p);
    if (n == 1) {
      mizu_rs_hdr *rs = pool_task_notify_rs(p, &tasks[0]);
      if (rs == NULL) return MIZU_ERR;
      atomic_store_explicit(&rs->waiter_slot, announce, memory_order_relaxed);
    } else {
      for (size_t i = 0; i < n; i++)
        if (pool_task_notify_rs(p, &tasks[i]) == NULL) return MIZU_ERR;
      for (size_t i = 0; i < n; i++) {
        mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(&tasks[i]));


        atomic_store_explicit(&rs->waiter_slot, announce, memory_order_relaxed);
      }
    }





    atomic_thread_fence(memory_order_seq_cst);
    return MIZU_OK;
  }
  for (size_t i = 0; i < n; i++) {
    if (mizu_task_rs_index(&tasks[i]) >= p->hdr.result_slots) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "invalid task handle");
      return MIZU_ERR;
    }
    mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(&tasks[i]));
    if (!pool_seq_match(rs, mizu_task_seq(&tasks[i]))) {
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "task handle already collected or invalidated");
      return MIZU_ERR;
    }


    if (atomic_load_explicit(&rs->waiter_slot, memory_order_relaxed) ==
        announce)
      atomic_store_explicit(&rs->waiter_slot, -1, memory_order_relaxed);
  }
  return MIZU_OK;
}

mizu_status mizu_pool_notify_watch(mizu_pool *p, void (*cb)(void *),
                                  void *ctx) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter's handle");
    return MIZU_ERR;
  }
  if (cb == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "expected a notify callback");
    return MIZU_ERR;
  }
  if (p->ntfy_watch != NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "pool already has a notify watch");
    return MIZU_ERR;
  }
  if (pool_notify_ep(p) == NULL) return MIZU_ERR;
  p->ntfy_watch =
    mizu_notify_watch_start(mizu_notify_ep_handle(p->ntfy_ep), cb, ctx);
  if (p->ntfy_watch == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "cannot start notify watch");
    return MIZU_ERR;
  }





  if ((long) p->hdr.owner_pid != p->self_pid) {
    p->ntfy_dwatch = mizu_death_watch_start2((long) p->hdr.owner_pid,
                                            &p->owner_dead, NULL, cb, ctx);
    if (p->ntfy_dwatch == NULL) {
      mizu_notify_watch_stop(p->ntfy_watch);
      p->ntfy_watch = NULL;
      mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                     "cannot watch owner process %llu",
                     (unsigned long long) p->hdr.owner_pid);
      return MIZU_ERR;
    }
  }
  return MIZU_OK;
}

mizu_status mizu_pool_notify_unwatch(mizu_pool *p) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (p->ntfy_watch != NULL) {
    mizu_notify_watch_stop(p->ntfy_watch);
    p->ntfy_watch = NULL;
  }
  if (p->ntfy_dwatch != NULL) {
    mizu_death_watch_stop(p->ntfy_dwatch);
    p->ntfy_dwatch = NULL;
  }
  return MIZU_OK;
}



int mizu_pool_cancel(mizu_pool *p, const mizu_task *t) {
  if (p == NULL || p->released || t == NULL || p->base == NULL ||
      p->self_pid != mizu_self_pid())
    return 0;
  if (mizu_task_rs_index(t) >= p->hdr.result_slots) return 0;
  mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(t));
  uint64_t cur = rs_load(rs);
  while (pool_word_match(cur, mizu_task_seq(t)) &&
         mizu_rs_live(mizu_rs_st(cur))) {
    if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_CANCEL))) {
      pool_rel_defer(p, mizu_task_rs_index(t));
      pool_unpark_result_waiter(p, rs);
      return 1;
    }
  }
  return 0;
}



int mizu_pool_task_release(mizu_pool *p, const mizu_task *t) {
  if (p == NULL || p->released || t == NULL || p->base == NULL ||
      p->self_pid != mizu_self_pid())
    return 0;
  if (mizu_task_rs_index(t) >= p->hdr.result_slots) return 0;
  mizu_rs_hdr *rs = pool_rs(p, mizu_task_rs_index(t));
  uint64_t cur = rs_load(rs);
  for (;;) {
    if (!pool_word_match(cur, mizu_task_seq(t))) return 0;
    int32_t st = mizu_rs_st(cur);
    if (mizu_rs_live(st)) {
      if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_CANCEL))) {
        pool_rel_defer(p, mizu_task_rs_index(t));
        pool_unpark_result_waiter(p, rs);
        return 1;
      }
    } else if (mizu_rs_collectible(st)) {
      int32_t w = mizu_rs_wk(cur);
      int64_t cpid = atomic_load_explicit(&rs->claimant_pid,
                                          memory_order_relaxed);
#ifdef MIZU_TEST_HOOKS
      if (mizu_pool_release_test_hook != NULL)
        mizu_pool_release_test_hook(p);
#endif
      if (rs_cas(rs, &cur, mizu_rs_with(cur, MIZU_RS_FREE))) {
        pool_rel_defer(p, mizu_task_rs_index(t));
        if (st == MIZU_RS_DIED && w >= 0 &&
            (uint32_t) w < p->hdr.max_workers)
          pool_force_defer(p, (uint32_t) w, cpid);
        pool_unpark_keeper_drop(p, w);
        return 0;
      }
    } else {
      return 0;
    }
  }
}




int mizu_pool_task_state(mizu_pool *p, const mizu_task *t) {
  if (p == NULL || p->released || t == NULL || p->base == NULL ||
      p->self_pid != mizu_self_pid())
    return MIZU_RS_FREE;
  if (mizu_task_rs_index(t) >= p->hdr.result_slots) return MIZU_RS_FREE;
  uint64_t cur = rs_load(pool_rs(p, mizu_task_rs_index(t)));
  if (!pool_word_match(cur, mizu_task_seq(t))) return MIZU_RS_FREE;
  return mizu_rs_st(cur);
}





mizu_pool_sig *mizu_pool_signals(mizu_pool *p) {
  if (pool_get(p) == NULL) return NULL;
  mizu_pool_sig *s = malloc(sizeof(*s));
  if (s == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_NOMEMORY, "allocation failure");
    return NULL;
  }
  s->help_wanted = p->help_wanted;
  s->shutdown = p->shutdown;
  s->owner_dead = &p->owner_dead;
  return s;
}








int mizu_pool_map_caps(mizu_pool *p, uint32_t *free_rs, uint32_t *inj_cap,
                      uint32_t *inline_entry, uint32_t *live_workers) {
  if (pool_get(p) == NULL) return -1;
  if (atomic_load_explicit(p->shutdown, memory_order_acquire) != 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_STOPPED, "pool stopped");
    return -1;
  }
  if (p->role == MIZU_ROLE_WORKER && p->wk_slot >= 0 && p->sub_slot < 0 &&
      pool_sub_keepers_claim(p) != MIZU_OK)
    return -1;
  if (p->sub_slot < 0) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "not a submitter handle");
    return -1;
  }
  mizu_sub_slot *me = &p->sub[p->sub_slot];
  uint32_t n = 0;
  for (uint32_t k = 0; k < me->rs_count; k++)
    n += mizu_rs_st(rs_load(pool_rs(p, me->rs_start + k))) == MIZU_RS_FREE;
  if (free_rs != NULL) *free_rs = n;
  if (inj_cap != NULL) *inj_cap = p->hdr.inj_cap;
  if (inline_entry != NULL) *inline_entry = p->inline_entry;
  if (live_workers != NULL) {
    uint32_t live = 0;
    for (uint32_t i = 0; i < p->hdr.max_workers; i++)
      live += atomic_load_explicit(&p->wk[i].status,
                                   memory_order_acquire) == MIZU_WK_LIVE;
    *live_workers = live;
  }
  return 0;
}

mizu_status mizu_pool_submit_flags(mizu_pool *p, void *task_obj, uint16_t flags,
                                 mizu_task *out, double timeout_ms) {
  if (pool_get(p) == NULL) return MIZU_ERR;
  if (out == NULL) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER, "expected a task handle out-param");
    return MIZU_ERR;
  }
  return pool_submit(p, task_obj, flags, out, timeout_ms);
}






























#ifdef MIZU_TEST_HOOKS
void (*mizu_pool_rehome_test_hook)(mizu_pool *, int) = NULL;
#endif

int mizu_pool_help_once(mizu_pool *p) {
  if (pool_get(p) == NULL) return POOL_HELP_FAILED;
  if (!pool_worker_live(p)) return POOL_HELP_FAILED;
  int got = 0;
  if (p->help_depth < MIZU_HELP_DEPTH_LIMIT) {
    atomic_store_explicit(p->help_wanted, 0u, memory_order_seq_cst);
    got = pool_claim_rings(p, 0);
    if (got) {
      mizu_entry_hdr *eh = (mizu_entry_hdr *) p->scratch;
      mizu_wk_slot *me = &p->wk[p->wk_slot];
      int64_t b = atomic_load_explicit(&me->deque_bottom,
                                       memory_order_relaxed);
      int64_t t = atomic_load_explicit(&me->deque_top,
                                       memory_order_acquire);
      if ((eh->flags & MIZU_ENTRY_RUNNER) &&
          b - t < (int64_t) me->deque_cap) {



        uint64_t tid = eh->task_id;
#ifdef MIZU_TEST_HOOKS
        if (mizu_pool_rehome_test_hook != NULL)
          mizu_pool_rehome_test_hook(p, 0);
#endif
        int ok = pool_deque_push(p, p->scratch);
        (void) ok;
        MIZU_ASSERT(ok);
#ifdef MIZU_TEST_HOOKS
        if (mizu_pool_rehome_test_hook != NULL)
          mizu_pool_rehome_test_hook(p, 1);
#endif
        pool_announce_clear(p);
        if (b <= t) pool_unpark_one_worker(p);
        pool_trace_emit(p, MIZU_TRACE_REHOME, tid);
      } else {
        p->st_helps++;
        p->help_depth++;
        int rc = pool_execute(p, 1);
        p->help_depth--;
        if (rc != 0) return POOL_HELP_FAILED;
      }
    }
    for (uint32_t s = 0; s < p->hdr.max_submitters; s++) {
      unsigned char *ring = pool_ring(p, s);
      if (atomic_load_explicit(ring_head(ring), memory_order_acquire) <
          atomic_load_explicit(ring_tail(ring), memory_order_acquire)) {
        atomic_store_explicit(p->help_wanted, 1u, memory_order_seq_cst);
        break;
      }
    }
  }
  return got ? POOL_HELP_RAN : POOL_HELP_NONE;
}





int mizu_pool_deque_pull(mizu_pool *p, uint32_t n) {
  if (pool_get(p) == NULL) return -1;
  if (!pool_worker_live(p)) return -1;
  mizu_wk_slot *me = &p->wk[p->wk_slot];
  int was_empty = !deque_nonempty(me);
  uint32_t moved = 0;
  while (moved < n) {
    if (atomic_load_explicit(&me->deque_bottom, memory_order_relaxed) -
        atomic_load_explicit(&me->deque_top, memory_order_acquire) >=
        (int64_t) me->deque_cap)
      break;
    if (!pool_claim_rings(p, 1)) break;
    int ok = pool_deque_push(p, p->scratch);
    (void) ok;
    MIZU_ASSERT(ok);
    pool_announce_clear(p);
    moved++;
  }


  if (moved > 0 && was_empty) pool_unpark_one_worker(p);
  return (int) moved;
}



#ifdef MIZU_TEST_HOOKS
void (*mizu_pool_stop_test_hook)(mizu_pool *, uint32_t, uint32_t, int) = NULL;
#endif

mizu_status mizu_pool_stop(mizu_pool *p, double timeout_ms) {
  if (p == NULL || p->released) return MIZU_OK;
  if (p->self_pid != mizu_self_pid()) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "pool handles do not survive fork()");
    return MIZU_ERR;
  }
  if (p->role != MIZU_ROLE_CONTROLLER) {
    mizu_err_record(&p->h, MIZU_ERRCAT_OTHER,
                   "only the controller can stop a pool");
    return MIZU_ERR;
  }

  pool_shutdown_broadcast(p);



  double deadline = mizu_deadline(timeout_ms);
  int clean;
  int interrupted = 0;
  for (;;) {
    uint32_t e = mizu_parker_snapshot(pool_sub_pk(p, 0));
    clean = 1;
    for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
      int32_t st = atomic_load_explicit(&p->wk[i].status,
                                        memory_order_acquire);
      if (st == MIZU_WK_LIVE || st == MIZU_WK_LEAVING ||
          st == MIZU_WK_CLAIMING)
        clean = 0;
    }
#ifdef MIZU_TEST_HOOKS
    if (!clean && mizu_pool_stop_test_hook != NULL)
      mizu_pool_stop_test_hook(p, 0, 0, 0);
#endif
    if (clean || (deadline >= 0 && mizu_now() >= deadline)) break;
    for (uint32_t i = 0; i < p->hdr.max_workers; i++)
      mizu_unpark(pool_wk_pk(p, i));
#ifdef MIZU_TEST_HOOKS
    if (mizu_pool_stop_test_hook != NULL)
      mizu_pool_stop_test_hook(p, e,
                               mizu_parker_snapshot(pool_sub_pk(p, 0)), 1);
#endif
    mizu_park_bracket(&p->h.binding, 1);
    mizu_park(pool_sub_pk(p, 0), e, 50);
    mizu_park_bracket(&p->h.binding, 0);
    if (mizu_check_interrupt(&p->h.binding)) {


      interrupted = 1;
      break;
    }
  }





  for (uint32_t i = 0; i < p->hdr.max_workers; i++)
    pool_probe_worker(p, i);
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++)
    pool_probe_submitter(p, j);

  pool_unlink_names(p);
  pool_release(p);
  if (interrupted) return pool_intr(p);
  return clean ? MIZU_OK : MIZU_TIMEOUT;
}



static void pool_info_fill(const mizu_pool *p, mizu_pool_info *out) {
  memset(out, 0, sizeof(*out));
  out->size = (uint32_t) sizeof(*out);
  out->name = p->shm.name;
  out->role = p->role;
  out->max_workers = p->hdr.max_workers;
  out->max_submitters = p->hdr.max_submitters;
  out->injection_cap = p->hdr.inj_cap;
  out->result_slots = p->hdr.result_slots;
  out->slot_size = p->hdr.slot;
  uint32_t nw = 0, ns = 0;
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    int32_t st = atomic_load_explicit(&p->wk[i].status,
                                      memory_order_acquire);
    out->worker_state[i] = (uint8_t) st;
    nw += st == MIZU_WK_LIVE;
    int64_t d =
      atomic_load_explicit(&p->wk[i].deque_bottom, memory_order_acquire) -
      atomic_load_explicit(&p->wk[i].deque_top, memory_order_acquire);
    out->deque_depth[i] = d > 0 ? d : 0;
  }
  out->n_workers = nw;
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++) {
    int32_t st = atomic_load_explicit(&p->sub[j].status,
                                      memory_order_acquire);
    out->sub_state[j] = (uint8_t) st;
    ns += st == MIZU_SUB_LIVE;
    unsigned char *ring = pool_ring(p, j);
    int64_t q =
      atomic_load_explicit(ring_tail(ring), memory_order_acquire) -
      atomic_load_explicit(ring_head(ring), memory_order_acquire);
    out->inj_queued[j] = q > 0 ? (uint32_t) q : 0;
  }
  out->n_submitters = ns;
  out->parked_mask =
    atomic_load_explicit(p->parked_workers, memory_order_acquire);
  for (uint32_t r = 0; r < p->hdr.result_slots; r++) {
    int32_t st = mizu_rs_st(rs_load(pool_rs(p, r)));
    if (st >= MIZU_RS_FREE && st <= MIZU_RS_LOST) out->tasks_by_state[st]++;
  }
  out->shutdown =
    (int32_t) atomic_load_explicit(p->shutdown, memory_order_acquire);
}

mizu_status mizu_pool_info_get(const mizu_pool *p, mizu_pool_info *out) {
  if (p == NULL || p->released) {
    mizu_err_record_const(p != NULL ? &p->h : NULL, MIZU_ERRCAT_OTHER,
                          "pool handle is closed");
    return MIZU_ERR;
  }
  if (out == NULL || out->size != sizeof(*out)) {
    mizu_err_record_const(&p->h, MIZU_ERRCAT_OTHER,
                          "info struct must be size-stamped by the caller "
                          "(size = sizeof(mizu_pool_info))");
    return MIZU_ERR;
  }
  pool_info_fill(p, out);
  return MIZU_OK;
}

mizu_status mizu_pool_dump_get(const mizu_pool *p, mizu_pool_dump *out) {
  if (p == NULL || p->released) {
    mizu_err_record_const(p != NULL ? &p->h : NULL, MIZU_ERRCAT_OTHER,
                          "pool handle is closed");
    return MIZU_ERR;
  }
  if (out == NULL || out->size != sizeof(*out)) {
    mizu_err_record_const(&p->h, MIZU_ERRCAT_OTHER,
                          "dump struct must be size-stamped by the caller "
                          "(size = sizeof(mizu_pool_dump))");
    return MIZU_ERR;
  }
  memset(out, 0, sizeof(*out));
  out->size = (uint32_t) sizeof(*out);
  pool_info_fill(p, &out->info);
  out->n_workers = p->hdr.max_workers;
  for (uint32_t i = 0; i < p->hdr.max_workers; i++) {
    const mizu_wk_slot *w = &p->wk[i];
    mizu_worker_stat *ws = &out->workers[i];
    ws->status = atomic_load_explicit(&w->status, memory_order_acquire);
    ws->park_state =
      atomic_load_explicit(&w->park_state, memory_order_acquire);
    ws->pid = w->pid;
    ws->tasks = atomic_load_explicit(&w->stat_tasks, memory_order_relaxed);
    ws->steals = atomic_load_explicit(&w->stat_steals, memory_order_relaxed);
    ws->injections = atomic_load_explicit(&w->stat_inj, memory_order_relaxed);
    ws->parks = atomic_load_explicit(&w->stat_parks, memory_order_relaxed);
    ws->helps = atomic_load_explicit(&w->stat_helps, memory_order_relaxed);
    ws->deque_top =
      atomic_load_explicit(&w->deque_top, memory_order_acquire);
    ws->deque_bottom =
      atomic_load_explicit(&w->deque_bottom, memory_order_acquire);
    ws->in_flight_rs =
      atomic_load_explicit(&w->in_flight_rs, memory_order_acquire);
  }
  out->n_submitters = p->hdr.max_submitters;
  uint64_t ready = atomic_load_explicit(p->inj_ready, memory_order_acquire);
  uint64_t full = atomic_load_explicit(p->full_waiters,
                                       memory_order_acquire);
  for (uint32_t j = 0; j < p->hdr.max_submitters; j++) {
    const mizu_sub_slot *s = &p->sub[j];
    mizu_sub_stat *ss = &out->submitters[j];
    unsigned char *ring = pool_ring(p, j);
    ss->status = atomic_load_explicit(&s->status, memory_order_acquire);
    ss->pid = s->pid;
    ss->rs_start = s->rs_start;
    ss->rs_count = s->rs_count;
    ss->injected =
      (uint64_t) atomic_load_explicit(ring_tail(ring), memory_order_acquire);
    ss->claimed =
      (uint64_t) atomic_load_explicit(ring_head(ring), memory_order_acquire);
    ss->spills = atomic_load_explicit(&s->stat_spills, memory_order_relaxed);
    ss->spill_reuse =
      atomic_load_explicit(&s->stat_spill_reuse, memory_order_relaxed);
    ss->ready = (int32_t) ((ready >> j) & 1);
    ss->full_waiter = (int32_t) ((full >> j) & 1);
  }



  out->fl_entries = p->h.fl.n;
  out->fl_bytes = p->h.fl.total;
  out->fl_hits = p->h.fl.hits;
  out->open_hits = p->h.oc.hits;
  out->open_misses = p->h.oc.misses;
  out->collect_parks = p->st_collect_parks;
  out->ledger_entries = p->h.fl.led_n;
  out->help_wanted =
    (int32_t) atomic_load_explicit(p->help_wanted, memory_order_acquire);
  out->notify_sends =
    atomic_load_explicit(&p->rv.stat_notify_sends, memory_order_relaxed);
  return MIZU_OK;
}

mizu_status mizu_pool_tasks_get(const mizu_pool *p, mizu_rs_row *out,
                              uint32_t cap, uint32_t *n_out) {
  if (p == NULL || p->released) {
    mizu_err_record_const(p != NULL ? &p->h : NULL, MIZU_ERRCAT_OTHER,
                          "pool handle is closed");
    return MIZU_ERR;
  }
  if (n_out == NULL || (cap > 0 && out == NULL)) {
    mizu_err_record_const(&p->h, MIZU_ERRCAT_OTHER,
                          "expected a row buffer and a count out-param");
    return MIZU_ERR;
  }
  uint32_t total = 0, m = 0;
  for (uint32_t r = 0; r < p->hdr.result_slots; r++) {
    mizu_rs_hdr *rs = pool_rs(p, r);
    uint64_t cur = rs_load(rs);
    int32_t st = mizu_rs_st(cur);
    if (st == MIZU_RS_FREE) continue;
    if (m < cap) {
      out[m].slot = r;
      out[m].status = st;
      out[m].sequence = mizu_rs_seq(cur);
      out[m].worker_slot = mizu_rs_wk(cur);
      int32_t ws = atomic_load_explicit(&rs->waiter_slot,
                                        memory_order_acquire);
      out[m].waiter_slot = ws < 0 ? ws : (ws & ~MIZU_WS_NOTIFY);
      m++;
    }
    total++;
  }
  *n_out = total;
  return MIZU_OK;
}





mizu_errcat mizu_pool_errcat(const mizu_pool *p) {
  if (p == NULL) return mizu_last_error_category();
  mizu_errcat cat;
  return mizu_err_shadow_get(&p->h, p->h.id, &cat) != NULL ? cat
                                                           : p->h.errcat;
}

const char *mizu_pool_error(const mizu_pool *p) {
  if (p == NULL) return mizu_last_error_message();
  mizu_errcat cat;
  const char *msg = mizu_err_shadow_get(&p->h, p->h.id, &cat);
  return msg != NULL ? msg : p->h.errmsg;
}
