













#ifndef MIZU_INTERNAL_H
#define MIZU_INTERNAL_H

#include <string.h>
#ifdef MIZU_DEBUG
#  include <stdio.h>
#  include <stdlib.h>
#endif
#if !defined(_WIN32)
#  include <sys/types.h>
#endif
#if defined(__linux__)
#  include <sys/mman.h>






#  ifndef MADV_POPULATE_READ
#    define MADV_POPULATE_READ 22
#  endif
#  ifndef MADV_POPULATE_WRITE
#    define MADV_POPULATE_WRITE 23
#  endif
#  ifndef MADV_COLLAPSE
#    define MADV_COLLAPSE 25
#  endif
#endif

#include "mizu.h"
#include "mizu_ext.h"
#include "mizu_attr.h"




#if defined(__GNUC__) || defined(__clang__)
#  define MIZU_MAYBE_UNUSED __attribute__((unused))
#else
#  define MIZU_MAYBE_UNUSED
#endif

#ifdef MIZU_DEBUG
static MIZU_COLD MIZU_MAYBE_UNUSED void mizu_assert_fail(const char *expr,
                                                         const char *file,
                                                         int line) {
  (void) fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expr);
  abort();
}
#  define MIZU_ASSERT(cond)                                                \
  do {                                                                     \
    if (!(cond)) mizu_assert_fail(#cond, __FILE__, __LINE__);              \
  } while (0)
#else
#  define MIZU_ASSERT(cond) ((void) 0)
#endif



static inline MIZU_MAYBE_UNUSED int mizu_pow2_u64(uint64_t v) {
  return v != 0 && (v & (v - 1)) == 0;
}





#define MIZU_LIVENESS_DIR_ENV "MIZU_LIVENESS_DIR"



mizu_errcat mizu_shm_create_stack(mizu_shm *shm, size_t size);
int mizu_shm_open_stack(mizu_shm *shm, const char *name);


mizu_errcat mizu_shm_create_heap(mizu_shm **out, size_t size);
mizu_shm *mizu_shm_open_heap(const char *name);


int mizu_shm_open_rw_stack(mizu_shm *shm, const char *name, int populate);
mizu_shm *mizu_shm_open_rw_heap(const char *name, int populate);



#ifndef _WIN32
int mizu_shm_os_open(const char *name, int flags, mode_t mode);



int mizu_shm_map_named(mizu_shm *shm, const char *name, int oflag, int prot,
                      int mapflags);
#endif


void mizu_shm_close_stack(mizu_shm *shm, int unlink);



mizu_shm *mizu_shm_alloc(void);
void mizu_shm_close_heap(mizu_shm *shm, int unlink);




#define MIZU_HUGE_EXTENT ((size_t) 2 << 20)






void *mizu_mmap_aligned(int fd, size_t size, int prot, int flags);







static inline MIZU_MAYBE_UNUSED int mizu_shm_set_name(mizu_shm *shm,
                                                     const char *name) {
  size_t nl = strlen(name);
  if (nl >= sizeof(shm->name)) return -1;
  memcpy(shm->name, name, nl);
  shm->name[nl] = '\0';
  shm->name_len = (uint8_t) nl;
  return 0;
}




#ifndef _WIN32
int mizu_posix_temp_dir(char *buf, size_t size);
#endif





void mizu_log_teardown(void);
#ifdef MIZU_TEST_HOOKS
long mizu_log_trunc_min(void);
#endif




mizu_errcat mizu_shm_create_populate(mizu_shm *shm, size_t size);




mizu_shm *mizu_shm_open_ro_heap(const char *name);

#define MIZU_SHM_PID_CONSUMER 0u



void mizu_shm_host_release(mizu_shm *shm);



void mizu_region_unlink(mizu_shm *shm);







MIZU_COLD void mizu_err_record(mizu_handle *h, mizu_errcat cat, const char *fmt, ...);
MIZU_COLD void mizu_err_record_tls(mizu_errcat cat, const char *fmt, ...);



MIZU_COLD void mizu_err_shadow(const void *h, uint64_t id, mizu_errcat cat,
                               const char *msg);
const char *mizu_err_shadow_get(const void *h, uint64_t id,
                                mizu_errcat *cat_out);
uint64_t mizu_handle_next_id(void);




MIZU_COLD void mizu_err_record_const(const mizu_handle *h, mizu_errcat cat,
                                     const char *fmt, ...);



MIZU_COLD void mizu_err_record_create(mizu_errcat cat, const char *what,
                                     uint64_t size);








#define MIZU_SPIN_BUDGET_NS          16000
#define MIZU_COLLECT_SPIN_BUDGET_NS  32000
#define MIZU_SPIN_FLOOR_NS           1000
#define MIZU_SPIN_CAP_NS             64000
#define MIZU_SPIN_HEADROOM_NS        8000

static inline MIZU_MAYBE_UNUSED uint64_t mizu_spin_learn(double gap_ns, uint64_t budget,
                                      uint64_t base) {
  if (gap_ns <= (double) MIZU_SPIN_CAP_NS) {
    uint64_t b = (uint64_t) (1.5 * gap_ns) + MIZU_SPIN_HEADROOM_NS;
    if (b < base) b = base;
    return b > (uint64_t) MIZU_SPIN_CAP_NS ? (uint64_t) MIZU_SPIN_CAP_NS : b;
  }
  budget = budget / 2;
  return budget < MIZU_SPIN_FLOOR_NS ? MIZU_SPIN_FLOOR_NS : budget;
}



#define MIZU_SPIN_CLOCK_EVERY        8
#define MIZU_SPIN_CLOCK_EVERY_LIGHT  64


#define MIZU_REAP_QUOTA 32
#define MIZU_CHAN_SWEEP_QUOTA 4
#define MIZU_PROBE_STREAK 16
#define MIZU_FAIRNESS_TICK 61
#define MIZU_HELP_DEPTH_LIMIT 32
#define MIZU_CLOSE_DRAIN_MS 1000.0
#define MIZU_ARROW_RANGE_CHUNK 4096

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#  define MIZU_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)




#  define MIZU_PAUSE() __asm__ __volatile__("isb sy" ::: "memory")
#else
#  define MIZU_PAUSE() do { } while (0)
#endif






#define MIZU_SPIN_WAIT(cond, until, stride, out)                         \
  do {                                                                  \
    (out) = 0;                                                          \
    for (;;) {                                                          \
      int mizu_sw_i = 0;                                                 \
      for (; mizu_sw_i < (stride); mizu_sw_i++) {                         \
        MIZU_PAUSE();                                                    \
        if (cond) { (out) = 1; break; }                                 \
      }                                                                 \
      if ((out) || mizu_now() >= (until)) break;                         \
    }                                                                   \
  } while (0)







#define MIZU_PARK_NOMINAL_MS 3600000L


#ifdef _WIN32
#  define MIZU_INTERRUPT_BOUND_MS 100L
#else
#  define MIZU_INTERRUPT_BOUND_MS 2000L
#endif


static inline MIZU_MAYBE_UNUSED double mizu_deadline(double timeout_ms) {
  return timeout_ms < 0 ? -1 : mizu_now() + timeout_ms / 1000;
}





static inline MIZU_MAYBE_UNUSED long mizu_wait_ms(double deadline) {
  if (deadline < 0) return MIZU_INTERRUPT_BOUND_MS;
  double rem = deadline - mizu_now();
  if (rem <= 0) return -1;


  if (!(rem < (double) MIZU_INTERRUPT_BOUND_MS / 1000))
    return MIZU_INTERRUPT_BOUND_MS;
  return (long) (rem * 1000) + 1;
}






#define MIZU_DW_INIT_COMMON(w, flag, pk, cb, cb_arg)                        \
  do {                                                                      \
    (w)->flag = (flag);                                                      \
    if ((pk) != NULL) {                                                      \
      (w)->pk = *(pk);                                                       \
      (w)->has_pk = 1;                                                       \
    }                                                                        \
    (w)->cb = (cb);                                                          \
    (w)->cb_arg = (cb_arg);                                                  \
  } while (0)







mizu_death_watch *mizu_death_watch_start2(long pid, _Atomic int *flag,
                                        const mizu_parker *pk,
                                        void (*cb)(void *), void *cb_arg);




void mizu_death_watch_abandon(mizu_death_watch *w);







static inline MIZU_MAYBE_UNUSED uint32_t
mizu_wait_or(_Atomic uint32_t *word, uint32_t bits, memory_order order) {
  return atomic_fetch_or_explicit(word, bits, order);
}

static inline MIZU_MAYBE_UNUSED uint32_t
mizu_wait_and(_Atomic uint32_t *word, uint32_t bits, memory_order order) {
  return atomic_fetch_and_explicit(word, bits, order);
}






typedef struct mizu_notify_ep_s mizu_notify_ep;
typedef struct mizu_notify_tx_s mizu_notify_tx;
typedef struct mizu_notify_watch_s mizu_notify_watch;



mizu_notify_ep *mizu_notify_ep_open(const char *livedir, const char *region,
                                  const char *tag, const char **err);

intptr_t mizu_notify_ep_handle(const mizu_notify_ep *ep);


void mizu_notify_ep_drain(mizu_notify_ep *ep);



void mizu_notify_arm_word(mizu_notify_ep *ep, _Atomic int *armed,
                         _Atomic uint32_t *word, int on);

void mizu_notify_ep_close(mizu_notify_ep *ep, int unlink_path);



void mizu_notify_ep_unlink(const char *livedir, const char *region,
                           const char *tag);






mizu_notify_tx *mizu_notify_tx_open(const char *livedir, const char *region,
                                  const char *tag);
void mizu_notify_tx_send(mizu_notify_tx *tx);
void mizu_notify_tx_close(mizu_notify_tx *tx);








mizu_notify_watch *mizu_notify_watch_start(intptr_t ep_handle,
                                         void (*cb)(void *), void *ctx);
void mizu_notify_watch_stop(mizu_notify_watch *w);


void mizu_notify_watch_abandon(mizu_notify_watch *w);




#define MIZU_LIVEDIR_MAX 900
#define MIZU_PATH_BUF    1024
#define MIZU_LIVE_SUFFIX_MAX (sizeof ".live.host" - 1)

MIZU_STATIC_ASSERT(MIZU_LIVEDIR_MAX + 1 + MIZU_NAME_MAX +
                     MIZU_LIVE_SUFFIX_MAX <= MIZU_PATH_BUF,
                   "the longest liveness or notify path fits its buffer");



int mizu_live_open_existing(const char *path, intptr_t *out);


void mizu_live_unlock(intptr_t h);



int mizu_live_ident(intptr_t h, uint64_t *dev, uint64_t *ino);



#define MIZU_CHANNEL_SLOT_MIN 64u
#define MIZU_QUEUE_CAP_MIN 2u
#define MIZU_QUEUE_CAP_MAX (1u << 24)
#define MIZU_SLOT_SIZE_MAX (1u << 20)
#define MIZU_CHANNEL_ARENA_MAX UINT64_C(1100000000000)
#define MIZU_REGION_SIZE_MAX (UINT64_C(1) << 46)
#define MIZU_REGION_TOKEN_MAX (2 * sizeof(uint32_t) * 2 + 1)

MIZU_STATIC_ASSERT(MIZU_CHANNEL_SLOT_MIN - sizeof(mizu_slot_hdr) >=
                     MIZU_IX_ERR_OVERHEAD,
                   "the minimum channel payload holds a bounded error stream");



int mizu_token_valid(const char *token);



int mizu_name_valid(const char *name);




int mizu_name_from_token(const char *token, char *name, size_t cap);
mizu_status mizu_token_from_name(const char *name, char *buf, size_t cap);


const char *mizu_pool_hdr_validate(const void *region, size_t region_size,
                                  mizu_pool_hdr *out);

#ifdef MIZU_TEST_HOOKS



extern void (*mizu_pool_stop_test_hook)(mizu_pool *, uint32_t, uint32_t, int);

extern void (*mizu_pool_release_test_hook)(mizu_pool *);


extern void (*mizu_pool_rehome_test_hook)(mizu_pool *, int);

extern int mizu_stage_bytes_test_fail;

extern int (*mizu_view_protect_test_hook)(void *, size_t);
#endif










static inline MIZU_MAYBE_UNUSED int mizu_keeperless(uint32_t kind,
                                 uint64_t aux) {
  return kind == MIZU_KIND_NIL || kind == MIZU_KIND_RAWVEC ||
    kind == MIZU_KIND_STR1 ||
    (kind == MIZU_KIND_INLINE && (aux & MIZU_AUX_F_KEEPERLESS) != 0);
}



#define MIZU_SPILL_FL_MAX    32
#define MIZU_SPILL_FL_CLASS  16
#define MIZU_SPILL_FL_BYTES  ((size_t) 64 << 20)
#define MIZU_SPILL_FL_FLOOR  ((size_t) 4096)
#define MIZU_LEDGER_MAX      256





#define MIZU_ZC_LENT_BUDGET  (4 * MIZU_SPILL_FL_BYTES)






typedef struct mizu_spill_fl_s {
  mizu_shm *regions[MIZU_SPILL_FL_MAX];
  size_t   size[MIZU_SPILL_FL_MAX];
  uint64_t stamp[MIZU_SPILL_FL_MAX];
  uint64_t tick;
  size_t   total;
  uint32_t n;



  mizu_shm *large;
  int      last_reused;
  uint64_t hits;
  mizu_shm *led_regions[MIZU_LEDGER_MAX];
  int32_t  led_key[MIZU_LEDGER_MAX];
  int64_t  led_pid[MIZU_LEDGER_MAX];
  uint32_t led_n;
  uint32_t sweep_next;
  size_t   lent_bytes;



  mizu_shm **dropped;
  uint32_t dropped_n;
  uint32_t dropped_cap;






  mizu_shm *staging;
  void    *staging_pin;
  uint8_t  staging_kind;








  int churn;
} mizu_spill_fl;









typedef enum mizu_keep_kind_e {
  MIZU_KEEP_FREE = 0, MIZU_KEEP_SPILL, MIZU_KEEP_ZC, MIZU_KEEP_PIN
} mizu_keep_kind;

typedef struct mizu_keeper_s {
  mizu_shm *region;
  void    *pin;
  int32_t  key;
  int64_t  pid;
  uint8_t  kind;
} mizu_keeper;








void mizu_keeper_commit(mizu_handle *h, mizu_keeper *tab, uint32_t at);
void mizu_keeper_release(mizu_handle *h, mizu_keeper *tab, uint32_t at);
void mizu_keeper_discard(mizu_handle *h);
void mizu_keepers_teardown(mizu_handle *h, mizu_keeper *tab, uint32_t n);
void mizu_spill_fl_teardown(mizu_handle *h, mizu_spill_fl *fl);






mizu_shm *mizu_spill_region_get(mizu_spill_fl *fl, size_t n);



void mizu_spill_fl_insert(mizu_spill_fl *fl, mizu_shm *shm);


void mizu_zc_release(mizu_spill_fl *fl, mizu_shm *shm, int32_t key,
                     int64_t pid);


void mizu_ledger_sweep(mizu_spill_fl *fl, uint32_t quota);




#define MIZU_LED_CHANNEL (-1)
#define MIZU_LED_SUB 1
#define MIZU_LED_WK  2
#define MIZU_LED_KEY(kind, slot) \
  ((int32_t) (((kind) << 16) | ((slot) & 0xffff)))

MIZU_STATIC_ASSERT(MIZU_MAX_WORKERS <= (1u << 16) &&
                   MIZU_MAX_SUBMITTERS <= (1u << 16),
                   "ledger consumer slots fit the key's 16-bit field");







void mizu_ledger_force(mizu_spill_fl *fl, int32_t kind, int32_t slot,
                       int64_t pid);









typedef struct mizu_open_cache_s {
  mizu_shm *maps[MIZU_OPEN_CACHE_MAX];
  char names[MIZU_OPEN_CACHE_MAX][MIZU_NAME_MAX];
  uint8_t name_len[MIZU_OPEN_CACHE_MAX];
  uint64_t stamp[MIZU_OPEN_CACHE_MAX];
  uint64_t tick;
  uint64_t hits, misses;
} mizu_open_cache;

mizu_shm *mizu_oc_lookup(mizu_open_cache *oc, const unsigned char *name,
                       uint32_t len);
void mizu_oc_store(mizu_open_cache *oc, mizu_shm *shm);
void mizu_oc_teardown(mizu_open_cache *oc);









struct mizu_handle_s {
  mizu_binding binding;

  mizu_errcat errcat;
  char errmsg[256];
  uint64_t id;



  uint8_t htype;
  mizu_spill_fl fl;
  mizu_open_cache oc;
  mizu_read_ctx read_tmpl;





};

static inline MIZU_MAYBE_UNUSED mizu_handle *mizu_handle_of(void *h) {
  return (mizu_handle *) h;
}

static inline MIZU_MAYBE_UNUSED void mizu_handle_init(mizu_handle *h,
                                                      uint8_t htype,
                                                      const mizu_binding *b) {
  h->htype = htype;
  h->binding = *b;
  h->id = mizu_handle_next_id();
  memset(&h->read_tmpl, 0, sizeof(h->read_tmpl));
  h->read_tmpl.size = (uint32_t) sizeof(h->read_tmpl);
  h->read_tmpl.died_slot = -1;
  h->read_tmpl.handle = h;
  h->read_tmpl.binding_ctx = h->binding.ctx;
}





static inline MIZU_MAYBE_UNUSED int mizu_handle_check(mizu_handle *h,
                                                   int released,
                                                   long self_pid,
                                                   const char *what) {
  if (h == NULL) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER, "%s handle is closed", what);
    return -1;
  }
  if (released) {
    mizu_err_record(h, MIZU_ERRCAT_OTHER, "%s handle is closed", what);
    return -1;
  }
  if (self_pid != mizu_self_pid()) {
    mizu_err_record(h, MIZU_ERRCAT_OTHER, "%s handles do not survive fork()",
                   what);
    return -1;
  }
  return 0;
}

static inline MIZU_MAYBE_UNUSED mizu_status mizu_handle_intr(mizu_handle *h) {
  mizu_err_record(h, MIZU_ERRCAT_INTERRUPTED, "interrupted");
  return MIZU_ERR;
}

static inline MIZU_MAYBE_UNUSED mizu_status mizu_handle_forked(mizu_handle *h,
                                                              const char *what) {
  mizu_err_record(h, MIZU_ERRCAT_OTHER, "%s handles do not survive fork()",
                 what);
  return MIZU_ERR;
}

static inline MIZU_MAYBE_UNUSED int mizu_check_interrupt(const mizu_binding *b) {
  return b->check != NULL ? b->check(b->ctx) : 0;
}

static inline MIZU_MAYBE_UNUSED void mizu_park_bracket(const mizu_binding *b, int entering) {
  if (b->park != NULL) b->park(b->ctx, entering);
}



static inline MIZU_MAYBE_UNUSED int32_t mizu_rs_st(uint64_t w) {
  return (int32_t) (w & MIZU_RS_STATE_MASK);
}
static inline MIZU_MAYBE_UNUSED int32_t mizu_rs_wk(uint64_t w) {
  return (int32_t) ((w >> MIZU_RS_WK_SHIFT) & MIZU_RS_WK_MASK) - 1;
}
static inline MIZU_MAYBE_UNUSED uint64_t mizu_rs_seq(uint64_t w) {
  return w >> MIZU_RS_SEQ_SHIFT;
}
static inline MIZU_MAYBE_UNUSED uint64_t mizu_rs_pack(uint64_t seq, int32_t wk,
                                                      int32_t st) {
  return (seq << MIZU_RS_SEQ_SHIFT) |
    (((uint64_t) (uint32_t) (wk + 1) & MIZU_RS_WK_MASK) << MIZU_RS_WK_SHIFT) |
    ((uint64_t) (uint32_t) st & MIZU_RS_STATE_MASK);
}

static inline MIZU_MAYBE_UNUSED uint64_t mizu_rs_with(uint64_t w, int32_t st) {
  return (w & ~MIZU_RS_STATE_MASK) | ((uint64_t) (uint32_t) st & MIZU_RS_STATE_MASK);
}

static inline MIZU_MAYBE_UNUSED int mizu_rs_live(int32_t st) {
  return st == MIZU_RS_PENDING || st == MIZU_RS_RUNNING;
}

static inline MIZU_MAYBE_UNUSED int mizu_rs_collectible(int32_t st) {
  return st == MIZU_RS_OK || st == MIZU_RS_ERR || st == MIZU_RS_DIED ||
    st == MIZU_RS_LOST;
}




static inline MIZU_MAYBE_UNUSED int mizu_binding_check(const mizu_binding *b,
                                                      const char *what) {
  if (b == NULL || b->stage == NULL || b->read == NULL) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "a %s binding needs stage and read callbacks", what);
    return -1;
  }
  if (b->size != sizeof(*b)) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "a %s binding must be initialized with "
                       "mizu_binding_init (size stamp mismatch)", what);
    return -1;
  }
  if (MIZU_IDENT_LANG(b->ident) == MIZU_LANG_NONE) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "a %s binding needs an identity word with a nonzero "
                       "language byte", what);
    return -1;
  }
  if ((b->flags & ~MIZU_BINDING_FLAGS_ALL) != 0) {
    mizu_err_record_tls(MIZU_ERRCAT_OTHER,
                       "a %s binding sets unknown binding flags", what);
    return -1;
  }
  return 0;
}





#ifdef MIZU_TEST_HOOKS
int64_t mizu_arrow_rows(const mizu_arrow *);
#endif

#endif
