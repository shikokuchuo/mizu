














































#ifndef MIZU_EXT_H
#define MIZU_EXT_H

#include <math.h>
#include <string.h>

#include "mizu.h"

#ifdef __cplusplus
extern "C" {
#endif




#if defined(__GNUC__) || defined(__clang__)
#  define MIZU_EXT_INLINE static inline __attribute__((unused))
#else
#  define MIZU_EXT_INLINE static inline
#endif



#ifdef __cplusplus
#  define MIZU_EXT_LOAD_ACQ(p) \
     std::atomic_load_explicit((p), std::memory_order_acquire)
#else
#  define MIZU_EXT_LOAD_ACQ(p) \
     atomic_load_explicit((p), memory_order_acquire)
#endif



#ifdef _WIN32
#  define MIZU_PREFIX_LITERAL "Local\\mizu_"
#else
#  define MIZU_PREFIX_LITERAL "/mizu_"
#endif

#define MIZU_ALIGN64(x) (((x) + 63) & ~(size_t) 63)

MIZU_STATIC_ASSERT(MIZU_ALIGN64(1) == 64 && MIZU_ALIGN64(64) == 64 &&
                   MIZU_ALIGN64(65) == 128,
                   "the 64-byte section round-up keeps its boundary geometry");






#define MIZU_ZC_FLOOR     ((size_t) 32768)
#define MIZU_ZC_FLOOR_RAW ((size_t) (256 << 10))

MIZU_STATIC_ASSERT(MIZU_ZC_FLOOR < MIZU_ZC_FLOOR_RAW,
                   "the channel raw floor exceeds the general zc floor");



#define MIZU_OPEN_CACHE_MAX  16

MIZU_STATIC_ASSERT(MIZU_OPEN_CACHE_MAX == 16,
                   "binding view caches share the core cache bound");


#define MIZU_POOL_SLOT_MIN 128u






#define MIZU_CODEC_MAGIC 0x52u
#define MIZU_PYMIZU_CODEC_MAGIC 0x50u
#define MIZU_PYMIZU_BUNDLE_MAGIC 0x51u

#define MIZU_PYMIZU_PICKLE_MAGIC 0x80u

#define MIZU_INTEROP_MAGIC 0x49u

#define MIZU_RSER_MAGIC_B 0x42u
#define MIZU_RSER_MAGIC_X 0x58u
#define MIZU_RSER_MAGIC_A 0x41u

MIZU_STATIC_ASSERT(MIZU_CODEC_MAGIC == 0x52u &&
                   MIZU_PYMIZU_CODEC_MAGIC == 0x50u &&
                   MIZU_PYMIZU_BUNDLE_MAGIC == 0x51u &&
                   MIZU_PYMIZU_PICKLE_MAGIC == 0x80u &&
                   MIZU_INTEROP_MAGIC == 0x49u &&
                   MIZU_RSER_MAGIC_B == 0x42u && MIZU_RSER_MAGIC_X == 0x58u &&
                   MIZU_RSER_MAGIC_A == 0x41u,
                   "the first-byte codec registry keeps its allocated magics");



MIZU_EXT_INLINE int mizu_stream_is_r_private(uint8_t b) {
  return b == MIZU_RSER_MAGIC_B || b == MIZU_RSER_MAGIC_X ||
         b == MIZU_RSER_MAGIC_A;
}











#define MIZU_LANG_NONE   0u
#define MIZU_LANG_BYTES  1u
#define MIZU_LANG_R      2u
#define MIZU_LANG_PYTHON 3u

MIZU_STATIC_ASSERT(MIZU_LANG_NONE == 0 && MIZU_LANG_BYTES == 1 &&
                   MIZU_LANG_R == 2 && MIZU_LANG_PYTHON == 3,
                   "language identifiers keep their registry values");










#define MIZU_CAP_MIZS  (1u << 0)
#define MIZU_CAP_ATTRS (1u << 1)

#define MIZU_CAP_MIZL  (1u << 2)
#define MIZU_CAP_TASKREF (1u << 3)


#define MIZU_CAP_MIZL_REF (1u << 4)

#define MIZU_CAP_MIZL_TSN (1u << 5)

#define MIZU_CAP_MIZL_U64V (1u << 6)

#define MIZU_CAP_LABELED (1u << 7)



#define MIZU_CAP_ORDERED (1u << 8)



#define MIZU_CAP_LABELED_STR (1u << 9)


#define MIZU_CAP_LABELED_FACTOR (1u << 10)


#define MIZU_CAP_MIZT (1u << 11)






#define MIZU_IDENT(lang, caps) \
  ((uint64_t) (uint8_t) (lang) | ((uint64_t) (uint32_t) (caps) << 32))
#define MIZU_IDENT_LANG(w) ((uint8_t) (w))
#define MIZU_IDENT_CAPS(w) ((uint32_t) ((uint64_t) (w) >> 32))

MIZU_STATIC_ASSERT(MIZU_CAP_MIZS == 1u && MIZU_CAP_ATTRS == 2u &&
                   MIZU_CAP_MIZL == 4u,
                   "the original capability bits keep their wire values");
MIZU_STATIC_ASSERT(MIZU_IDENT(2, 5) == (UINT64_C(2) | (UINT64_C(5) << 32)) &&
                   MIZU_IDENT_LANG(MIZU_IDENT(2, 5)) == 2 &&
                   MIZU_IDENT_CAPS(MIZU_IDENT(2, 5)) == 5,
                   "the identity word packs language low and capabilities high");






typedef struct mizu_handle_s mizu_handle;


typedef struct mizu_result_sink_s mizu_result_sink;



enum { MIZU_HTYPE_CHANNEL = 1, MIZU_HTYPE_POOL = 2 };










MIZU_API int mizu_handle_kind(const mizu_handle *);
MIZU_API int mizu_handle_churn(const mizu_handle *);



MIZU_API int64_t mizu_handle_keep_out(const mizu_handle *);



















































































































typedef int (*mizu_stage_fn)(void *obj, mizu_slot_hdr *hdr,
                            uint8_t *payload, uint32_t inline_max,
                            mizu_handle *, void *ctx);







#define MIZU_READ_CONSUME 1u

typedef struct mizu_read_ctx_s {
  uint32_t size;
  int32_t outcome;

  int32_t gone;

  int32_t died_slot;
  int64_t died_pid;
  mizu_handle *handle;
  void   *binding_ctx;
  uint32_t flags;
  void   *reserved[4];
} mizu_read_ctx;






typedef void *(*mizu_read_fn)(const mizu_slot_hdr *, const uint8_t *payload,
                             size_t limit, mizu_read_ctx *);

typedef int (*mizu_exec_fn)(const mizu_slot_hdr *hdr, const uint8_t *payload,
                           size_t limit, mizu_result_sink *, int catching,
                           mizu_read_ctx *ctx);
typedef int (*mizu_check_fn)(void *ctx);
typedef void (*mizu_park_fn)(void *ctx, int entering);
typedef void (*mizu_sweep_fn)(void *ctx);
typedef void (*mizu_drop_fn)(void *ctx, void *pin);

typedef struct mizu_binding_s {
  uint32_t     size;

  mizu_stage_fn stage;
  mizu_read_fn  read;
  mizu_exec_fn  exec;
  mizu_check_fn check;
  mizu_park_fn  park;
  mizu_sweep_fn sweep;
  mizu_drop_fn  drop;
  void        *ctx;
  uint64_t     ident;

  uint32_t     flags;

} mizu_binding;




#define MIZU_BINDING_SPLIT_WAITER 1u
#define MIZU_BINDING_EXEC_UNWIND  2u
#define MIZU_BINDING_FLAGS_ALL \
  (MIZU_BINDING_SPLIT_WAITER | MIZU_BINDING_EXEC_UNWIND)


MIZU_API void mizu_binding_init(mizu_binding *);










MIZU_API uint64_t mizu_channel_peer_ident(const mizu_channel *);
MIZU_API uint64_t mizu_pool_worker_ident(const mizu_pool *);





































MIZU_API void *mizu_stage_arena_alloc(mizu_handle *, size_t n, uint64_t *off);
MIZU_API mizu_status mizu_stage_spill_get(mizu_handle *, size_t n,
                                       mizu_shm **out);
MIZU_API mizu_status mizu_stage_spill_get_zc(mizu_handle *, size_t n,
                                          mizu_shm **out);
MIZU_API mizu_status mizu_stage_retain(mizu_handle *, mizu_shm *region);
MIZU_API mizu_status mizu_stage_retain_zc(mizu_handle *, mizu_shm *region);
MIZU_API void mizu_stage_pin(mizu_handle *, void *pin);
MIZU_API void mizu_stage_reap(mizu_handle *);
MIZU_API void mizu_stage_rollback(mizu_handle *);




















MIZU_API void *mizu_stage_bytes_spill(mizu_handle *, size_t n,
                                    mizu_slot_hdr *, uint8_t *payload,
                                    uint32_t inline_max);
MIZU_EXT_INLINE void *mizu_ext_stage_bytes_impl(mizu_handle *h, size_t n,
                                               mizu_slot_hdr *hdr,
                                               uint8_t *payload,
                                               uint32_t inline_max) {
  if (n != 0 && n <= (size_t) inline_max) {
    hdr->kind = MIZU_KIND_INLINE;
    hdr->len = (uint32_t) n;
    hdr->aux = 0;
    return payload;
  }
  return mizu_stage_bytes_spill(h, n, hdr, payload, inline_max);
}
#ifdef MIZU_EXT_NO_INLINES
MIZU_API void *mizu_stage_bytes(mizu_handle *, size_t n, mizu_slot_hdr *,
                              uint8_t *payload, uint32_t inline_max);
#else
MIZU_EXT_INLINE void *mizu_stage_bytes(mizu_handle *h, size_t n,
                                     mizu_slot_hdr *hdr, uint8_t *payload,
                                     uint32_t inline_max) {
  return mizu_ext_stage_bytes_impl(h, n, hdr, payload, inline_max);
}
#endif


















MIZU_API void *mizu_stage_raw_spill(mizu_handle *, uint64_t n, int wire_type,
                                  mizu_slot_hdr *, uint8_t *payload,
                                  uint32_t inline_max);
MIZU_EXT_INLINE void *mizu_ext_stage_raw_impl(mizu_handle *h, uint64_t n,
                                             int wire_type, mizu_slot_hdr *hdr,
                                             uint8_t *payload,
                                             uint32_t inline_max) {
  if (n <= (uint64_t) inline_max) {
    hdr->kind = MIZU_KIND_RAWVEC;
    hdr->len = (uint32_t) n;
    hdr->aux = (uint64_t) (uint32_t) wire_type;
    return payload;
  }
  return mizu_stage_raw_spill(h, n, wire_type, hdr, payload, inline_max);
}
#ifdef MIZU_EXT_NO_INLINES
MIZU_API void *mizu_stage_raw(mizu_handle *, uint64_t n, int wire_type,
                            mizu_slot_hdr *, uint8_t *payload,
                            uint32_t inline_max);
#else
MIZU_EXT_INLINE void *mizu_stage_raw(mizu_handle *h, uint64_t n, int wire_type,
                                   mizu_slot_hdr *hdr, uint8_t *payload,
                                   uint32_t inline_max) {
  return mizu_ext_stage_raw_impl(h, n, wire_type, hdr, payload, inline_max);
}
#endif








MIZU_API mizu_shm *mizu_read_region(mizu_read_ctx *, const uint8_t *name,
                                 uint32_t len);




















MIZU_API int mizu_result_publish(mizu_result_sink *, void *value);
MIZU_API int mizu_result_publish_err(mizu_result_sink *, void *flattened,
                                   uint32_t inline_n);
#ifdef MIZU_TEST_HOOKS
MIZU_API int mizu_pool_rk_test_fail_set(int on);
#endif
MIZU_API void mizu_result_publish_lost(mizu_result_sink *);









typedef struct mizu_bytes_s {
  void *data;
  size_t len;
} mizu_bytes;











MIZU_API void mizu_binding_bytes(mizu_binding *);
MIZU_API void mizu_bytes_free(mizu_bytes *);








struct mizu_shm_s {
  void *addr;
  size_t size;
  char name[MIZU_NAME_MAX];
  uint8_t name_len;
  unsigned int pid;
  uint8_t collapsed;



  uint8_t view_rw;

  MIZU_ATOMIC(uint32_t) refs;

#ifdef _WIN32
  void *handle;
#endif
};






typedef enum mizu_dl_dtype_code_e {
  MIZU_DL_INT = 0,
  MIZU_DL_UINT = 1,
  MIZU_DL_FLOAT = 2,
  MIZU_DL_BFLOAT = 4,
  MIZU_DL_COMPLEX = 5,
  MIZU_DL_BOOL = 6
} mizu_dl_dtype_code;

typedef enum mizu_dl_device_type_e {
  MIZU_DL_CPU = 1,
  MIZU_DL_CUDA = 2
} mizu_dl_device_type;

MIZU_STATIC_ASSERT(MIZU_DL_INT == 0 && MIZU_DL_UINT == 1 &&
                   MIZU_DL_FLOAT == 2 && MIZU_DL_BFLOAT == 4 &&
                   MIZU_DL_COMPLEX == 5 && MIZU_DL_BOOL == 6 &&
                   MIZU_DL_CPU == 1 && MIZU_DL_CUDA == 2,
                   "DLPack vocabulary keeps its stable numeric values");


#define MIZU_TENSOR_NDIM_MAX 64u



typedef enum mizu_tensor_home_e {
  MIZU_TENSOR_HOME_NONE = 0,
  MIZU_TENSOR_HOME_TORCH = 1,
  MIZU_TENSOR_HOME_NUMPY = 2
} mizu_tensor_home;

MIZU_STATIC_ASSERT(MIZU_TENSOR_HOME_NONE == 0 && MIZU_TENSOR_HOME_TORCH == 1 &&
                   MIZU_TENSOR_HOME_NUMPY == 2,
                   "tensor home hints keep their wire values");




typedef struct mizu_tensor_desc_s {
  uint8_t code, bits;
  uint16_t lanes;
  int32_t device_type, device_id;
  uint32_t ndim;
  uint32_t flags;
  uint8_t home;
  const int64_t *shape;
  const int64_t *strides;
} mizu_tensor_desc;




typedef struct mizu_mizt_geom_s {
  uint8_t code, bits;
  uint16_t lanes;
  int32_t device_type, device_id;
  uint32_t ndim, flags;
  uint8_t home, contig;
  int64_t shape[MIZU_TENSOR_NDIM_MAX], strides[MIZU_TENSOR_NDIM_MAX];
  const uint8_t *data;
  int64_t numel;
  int64_t data_bytes;
  size_t total;
} mizu_mizt_geom;









MIZU_API size_t mizu_mizt_size(const mizu_tensor_desc *, int64_t *data_bytes,
                               int64_t *numel);
MIZU_API void *mizu_mizt_write(void *dst, const mizu_tensor_desc *);
MIZU_API int mizu_mizt_check(const void *base, size_t size, mizu_mizt_geom *out);






MIZU_API mizu_status mizu_tensor_begin(mizu_handle *, const mizu_tensor_desc *,
                                      uint32_t peer_caps, mizu_slot_hdr *hdr,
                                      unsigned char *payload, mizu_shm **shm,
                                      void **data);












typedef struct mizu_parker_s {
  MIZU_ATOMIC(uint32_t) *epoch;
#ifdef _WIN32
  void *event;
#endif
} mizu_parker;

typedef enum mizu_park_result_e { MIZU_PARK_WOKEN = 0, MIZU_PARK_TIMEOUT,
                                 MIZU_PARK_INTR } mizu_park_result;




MIZU_API int mizu_parker_attach(mizu_parker *pk, MIZU_ATOMIC(uint32_t) *epoch,
                              const char *region_name, int entity,
                              int create);
MIZU_API void mizu_parker_detach(mizu_parker *pk);






MIZU_API int mizu_park(mizu_parker *pk, uint32_t snapshot, long timeout_ms);
MIZU_API void mizu_unpark(mizu_parker *pk);






MIZU_API void mizu_unpark_all(mizu_parker *pk);

MIZU_EXT_INLINE uint32_t mizu_ext_parker_snapshot_impl(const mizu_parker *pk) {
  return MIZU_EXT_LOAD_ACQ(pk->epoch);
}
#ifdef MIZU_EXT_NO_INLINES
MIZU_API uint32_t mizu_parker_snapshot(const mizu_parker *pk);
#else

MIZU_EXT_INLINE uint32_t mizu_parker_snapshot(const mizu_parker *pk) {
  return mizu_ext_parker_snapshot_impl(pk);
}
#endif













typedef struct mizu_death_watch_s mizu_death_watch;

MIZU_API mizu_death_watch *mizu_death_watch_start(long pid,
                                               MIZU_ATOMIC(int) *flag,
                                               const mizu_parker *pk);
MIZU_API void mizu_death_watch_stop(mizu_death_watch *w);




MIZU_API void mizu_death_listener_teardown(void);


































































MIZU_API mizu_status mizu_channel_notify_arm(mizu_channel *, int on,
                                          int *avail_out);
MIZU_API mizu_status mizu_channel_notify_watch(mizu_channel *,
                                            void (*cb)(void *), void *ctx);
MIZU_API mizu_status mizu_channel_notify_unwatch(mizu_channel *);







MIZU_API size_t mizu_channel_avail(mizu_channel *);
MIZU_API mizu_status mizu_pool_notify_arm(mizu_pool *, int on);
MIZU_API mizu_status mizu_pool_notify_watch(mizu_pool *,
                                         void (*cb)(void *), void *ctx);
MIZU_API mizu_status mizu_pool_notify_unwatch(mizu_pool *);
MIZU_API mizu_status mizu_pool_task_notify(mizu_pool *, const mizu_task *,
                                        size_t n, int on);

















MIZU_API mizu_status mizu_pool_collect_terminal(mizu_pool *,
                                             const mizu_task *, size_t n,
                                             void **values_out,
                                             size_t *count_out,
                                             size_t *fail_out);










typedef enum mizu_live_probe_e { MIZU_LIVE_ACQUIRED = 0,
                                MIZU_LIVE_HELD = 1 } mizu_live_probe;






MIZU_API const char *mizu_live_dir(void);

MIZU_API int mizu_live_open(const char *path, intptr_t *out);
MIZU_API int mizu_live_try(intptr_t h);
MIZU_API void mizu_live_close(intptr_t h);







MIZU_API void mizu_preamble_write(void *region, const mizu_preamble *p);
MIZU_API const char *mizu_preamble_validate(const void *region,
                                          size_t region_size,
                                          mizu_preamble *out);








typedef struct mizu_pool_sig_s {
  MIZU_ATOMIC(uint32_t) *help_wanted;
  MIZU_ATOMIC(uint32_t) *shutdown;
  MIZU_ATOMIC(int)      *owner_dead;
} mizu_pool_sig;



MIZU_API mizu_pool_sig *mizu_pool_signals(mizu_pool *);




MIZU_API int mizu_pool_help_once(mizu_pool *);
MIZU_API int mizu_pool_deque_pull(mizu_pool *, uint32_t n);






MIZU_API int mizu_pool_map_caps(mizu_pool *, uint32_t *free_rs,
                              uint32_t *inj_cap, uint32_t *inline_entry,
                              uint32_t *live_workers);



MIZU_API mizu_status mizu_pool_submit_flags(mizu_pool *, void *task_obj,
                                         uint16_t flags, mizu_task *out,
                                         double timeout_ms);









MIZU_API void mizu_pool_submit_batch_abandon_wake(mizu_pool *, size_t done);





















#define MIZU_MORSEL_CANCEL_OFF ((uint64_t) 0)
#define MIZU_MORSEL_GEN_OFF    ((uint64_t) 4)
#define MIZU_MORSEL_CURSOR_OFF ((uint64_t) 64)
#define MIZU_MORSEL_CLAIM_OFF  ((uint64_t) 128)


#define MIZU_MORSEL_STATE_BITS 2
#define MIZU_MORSEL_STATE_MASK ((UINT32_C(1) << MIZU_MORSEL_STATE_BITS) - 1)
#define MIZU_MORSEL_GEN_MASK   ((uint32_t) 0x3FFFFFFF)
#define MIZU_MORSEL_WORD(gen, state) \
  ((uint32_t) ((uint32_t) (gen) << MIZU_MORSEL_STATE_BITS | \
               (uint32_t) (state)))
#define MIZU_MORSEL_STATE(word) \
  ((uint32_t) (word) & MIZU_MORSEL_STATE_MASK)
#define MIZU_MORSEL_GEN(word) \
  (((uint32_t) (word) >> MIZU_MORSEL_STATE_BITS) & MIZU_MORSEL_GEN_MASK)

enum {
  MIZU_MORSEL_IDLE = 0,
  MIZU_MORSEL_RUNNING = 1,
  MIZU_MORSEL_ABANDONED = 2
};
enum { MIZU_MORSEL_X_DESC = 0, MIZU_MORSEL_X_RAW = 1 };

MIZU_STATIC_ASSERT(MIZU_MORSEL_IDLE == 0 && MIZU_MORSEL_RUNNING == 1 &&
                   MIZU_MORSEL_ABANDONED == 2 &&
                   MIZU_MORSEL_ABANDONED < (1u << MIZU_MORSEL_STATE_BITS),
                   "morsel states fit the CLAIM word's low bits");
MIZU_STATIC_ASSERT(MIZU_MORSEL_GEN_MASK == UINT32_MAX >> MIZU_MORSEL_STATE_BITS &&
                   MIZU_MORSEL_WORD(0, MIZU_MORSEL_IDLE) == 0 &&
                   MIZU_MORSEL_WORD(7, MIZU_MORSEL_RUNNING) == 29 &&
                   MIZU_MORSEL_STATE(MIZU_MORSEL_WORD(7, 2)) == 2 &&
                   MIZU_MORSEL_GEN(MIZU_MORSEL_WORD(7, 2)) == 7,
                   "CLAIM pack and decode preserve generation and state");
MIZU_STATIC_ASSERT(MIZU_MAX_WORKERS <= (1u << 16),
                   "the worker registry fits the map CLAIM array bound");





#define MIZU_MORSEL_T_TARGET  200e-6
#define MIZU_MORSEL_BATCH_CAP 64


#define MIZU_MORSEL_N_MAX      (UINT64_C(1) << 48)
#define MIZU_MORSEL_REGION_MAX (UINT64_C(1) << 46)
#define MIZU_MORSEL_OUT_M_MAX  (UINT64_C(1) << 32)
#define MIZU_MORSEL_CLAIM_MAX  (1u << 16)






#define MIZU_MORSEL_MAGIC 0x4D495A4Du

MIZU_STATIC_ASSERT(MIZU_MORSEL_MAGIC == 0x4D495A4Du,
                   "the map region magic keeps its wire value");




typedef struct mizu_morsel_hdr_s {
  uint32_t magic;
  uint32_t version;
  uint32_t flags;
  uint32_t x_kind;
  uint32_t x_type;
  uint32_t out_type;
  uint32_t out_elt;
  uint32_t claim_n;
  uint64_t n;
  uint64_t desc_off, desc_len;
  uint64_t x_off, x_len;
  uint64_t out_off;
  uint64_t out_m;
  uint64_t morsel_size;
  uint64_t n_morsels;
  uint64_t state_off;
  uint8_t  pad[16];
} mizu_morsel_hdr;
MIZU_STATIC_ASSERT(sizeof(mizu_morsel_hdr) == 128,
                  "mizu_morsel_hdr is the wire format");








MIZU_API uint64_t mizu_morsel_layout(mizu_morsel_hdr *h,
                                   uint64_t n, uint64_t morsel_size,
                                   uint64_t desc_len, uint32_t x_type,
                                   uint64_t x_len, uint32_t out_type,
                                   uint64_t out_m, uint32_t claim_n);



MIZU_API const char *mizu_morsel_hdr_check(const void *base, size_t size,
                                         mizu_morsel_hdr *out);





typedef struct mizu_morsel_sizer_s {
  int32_t  run_r;
  uint32_t run_gen;
  uint64_t k;
  uint64_t k_last;
  double   t_last;
  double   cost;
  int      skip;
} mizu_morsel_sizer;
MIZU_API void mizu_morsel_sizer_init(mizu_morsel_sizer *);












MIZU_API int mizu_morsel_next(void *base, const mizu_morsel_hdr *h,
                            mizu_morsel_sizer *sz, uint32_t r, uint32_t gen,
                            const mizu_pool_sig *sig, uint64_t pin_k,
                            double now, uint64_t *m_out, uint64_t *k_out,
                            int *help_out);








MIZU_API uint32_t mizu_morsel_reset(void *base, const mizu_morsel_hdr *h);






MIZU_API int mizu_morsel_abandon(void *base, const mizu_morsel_hdr *h,
                               uint32_t r, uint32_t gen);




MIZU_API void mizu_morsel_cancel_set(void *base, const mizu_morsel_hdr *h);
MIZU_API int mizu_morsel_cancel_get(const void *base, const mizu_morsel_hdr *h);


MIZU_API uint32_t mizu_morsel_generation(const void *base,
                                       const mizu_morsel_hdr *h);
MIZU_API uint64_t mizu_morsel_cursor(const void *base,
                                   const mizu_morsel_hdr *h);
MIZU_API uint32_t mizu_morsel_claim(const void *base, const mizu_morsel_hdr *h,
                                  uint32_t r);



MIZU_API void mizu_morsel_span_of(const mizu_morsel_hdr *h, uint64_t m,
                                uint64_t k, uint64_t *lo, uint64_t *hi);










typedef struct mizu_morsel_span_s { uint64_t lo, hi; } mizu_morsel_span;
MIZU_API size_t mizu_morsel_lost(mizu_morsel_span *spans, size_t n,
                               uint64_t bound, mizu_morsel_span *out,
                               size_t out_cap);







struct mizu_result_sink_s {
  mizu_pool     *p;
  mizu_rs_hdr   *rs;
  unsigned char *payload;
  uint32_t      rs_index;
  uint32_t      inline_max;
  uint16_t      sub_slot;
  uint64_t      seq;

  uint64_t      task_id;
};








MIZU_API void mizu_pool_exec_recovery_mark(mizu_pool *, int in_flight);






MIZU_API int mizu_pool_exec_recovery_sink(mizu_pool *, mizu_result_sink *out);




MIZU_API int mizu_pool_exec_recovery_active(const mizu_pool *);








MIZU_EXT_INLINE MIZU_ATOMIC(uint32_t) *mizu_ext_zc_rc_impl(void *base) {
  return (MIZU_ATOMIC(uint32_t) *) ((unsigned char *) base +
                                   MIZU_ZC_REFCOUNT_OFF);
}
MIZU_EXT_INLINE MIZU_ATOMIC(uint32_t) *mizu_ext_zc_flags_impl(void *base) {
  return (MIZU_ATOMIC(uint32_t) *) ((unsigned char *) base +
                                   MIZU_ZC_FLAGS_OFF);
}
#ifdef MIZU_EXT_NO_INLINES
MIZU_API MIZU_ATOMIC(uint32_t) *mizu_zc_rc(void *base);
MIZU_API MIZU_ATOMIC(uint32_t) *mizu_zc_flags_(void *base);
#else
MIZU_EXT_INLINE MIZU_ATOMIC(uint32_t) *mizu_zc_rc(void *base) {
  return mizu_ext_zc_rc_impl(base);
}
MIZU_EXT_INLINE MIZU_ATOMIC(uint32_t) *mizu_zc_flags_(void *base) {
  return mizu_ext_zc_flags_impl(base);
}
#endif





#define MIZU_MIZH_TYPE_OFF       ((size_t) 4)
#define MIZU_MIZH_COUNT_OFF      ((size_t) 8)
#define MIZU_MIZH_ATTRS_OFF      ((size_t) 16)
#define MIZU_MIZS_ATTRS_OFF      ((size_t) 4)
#define MIZU_MIZS_COUNT_OFF      ((size_t) 8)
#define MIZU_MIZS_STR_SIZE_OFF   ((size_t) 16)
#define MIZU_MIZL_COUNT_OFF      ((size_t) 4)
#define MIZU_MIZL_ATTRS_OFF      ((size_t) 8)
#define MIZU_MIZL_ATTRS_SIZE_OFF ((size_t) 16)

#define MIZU_MIZL_ENTRY_SIZE ((size_t) 32)
#define MIZU_MIZL_DATA_OFFSET_OFF ((size_t) 0)
#define MIZU_MIZL_DATA_SIZE_OFF   ((size_t) 8)
#define MIZU_MIZL_SEXPTYPE_OFF    ((size_t) 16)
#define MIZU_MIZL_ENTRY_ATTRS_SIZE_OFF ((size_t) 20)
#define MIZU_MIZL_LENGTH_OFF      ((size_t) 24)
#define MIZU_MIZL_ENTRY_OFF(i) \
  (MIZU_HEADER_SIZE + MIZU_MIZL_ENTRY_SIZE * (size_t) (i))

#define MIZU_MIZS_OFFSETS_OFF(n) \
  ((int64_t) MIZU_ALIGN64(((uint64_t) (n) + 7) / 8))
#define MIZU_MIZS_ENCODING_OFF(n) \
  (MIZU_MIZS_OFFSETS_OFF(n) + \
   (int64_t) MIZU_ALIGN64(8 * ((uint64_t) (n) + 1)))
#define MIZU_MIZS_DATA_OFF(n) \
  (MIZU_MIZS_ENCODING_OFF(n) + (int64_t) MIZU_ALIGN64((uint64_t) (n)))

MIZU_STATIC_ASSERT(MIZU_MIZH_TYPE_OFF == 4 && MIZU_MIZH_COUNT_OFF == 8 &&
                   MIZU_MIZH_ATTRS_OFF == 16,
                   "MIZH header fields keep their wire offsets");
MIZU_STATIC_ASSERT(MIZU_MIZS_ATTRS_OFF == 4 && MIZU_MIZS_COUNT_OFF == 8 &&
                   MIZU_MIZS_STR_SIZE_OFF == 16,
                   "MIZS header fields keep their wire offsets");
MIZU_STATIC_ASSERT(MIZU_MIZL_COUNT_OFF == 4 && MIZU_MIZL_ATTRS_OFF == 8 &&
                   MIZU_MIZL_ATTRS_SIZE_OFF == 16,
                   "MIZL header fields keep their wire offsets");
MIZU_STATIC_ASSERT(MIZU_MIZL_ENTRY_SIZE == 32 &&
                   MIZU_MIZL_DATA_OFFSET_OFF == 0 && MIZU_MIZL_DATA_SIZE_OFF == 8 &&
                   MIZU_MIZL_SEXPTYPE_OFF == 16 &&
                   MIZU_MIZL_ENTRY_ATTRS_SIZE_OFF == 20 &&
                   MIZU_MIZL_LENGTH_OFF == 24 && MIZU_MIZL_ENTRY_OFF(0) == 64 &&
                   MIZU_MIZL_ENTRY_OFF(1) == 96,
                   "MIZL directory entries keep their wire geometry");
MIZU_STATIC_ASSERT(MIZU_MIZS_OFFSETS_OFF(0) == 0 &&
                   MIZU_MIZS_ENCODING_OFF(0) == 64 && MIZU_MIZS_DATA_OFF(0) == 64 &&
                   MIZU_MIZS_OFFSETS_OFF(1) == 64 &&
                   MIZU_MIZS_ENCODING_OFF(1) == 128 && MIZU_MIZS_DATA_OFF(1) == 192 &&
                   MIZU_MIZS_OFFSETS_OFF(2) == 64 &&
                   MIZU_MIZS_ENCODING_OFF(2) == 128 && MIZU_MIZS_DATA_OFF(2) == 192,
                   "MIZS sections keep their 64-byte geometry");

#define MIZU_AUX_HI_SHIFT 8
#define MIZU_AUX_TYPE_MASK ((UINT64_C(1) << MIZU_AUX_HI_SHIFT) - 1)
#define MIZU_AUX_PACK(type, hi) \
  ((uint64_t) (uint32_t) (type) | ((uint64_t) (hi) << MIZU_AUX_HI_SHIFT))

MIZU_STATIC_ASSERT(MIZU_AUX_HI_SHIFT == 8 && MIZU_AUX_TYPE_MASK == UINT64_C(0xFF) &&
                   MIZU_TYPE_INT64 < (1 << MIZU_AUX_HI_SHIFT) &&
                   MIZU_TYPE_TENSOR < (1 << MIZU_AUX_HI_SHIFT) &&
                   MIZU_AUX_PACK(MIZU_TYPE_INT64, 27) ==
                     (UINT64_C(32) | (UINT64_C(27) << 8)),
                   "aux packs a wire type below the high field");





#define MIZU_AUX_REF_HOME(aux) ((uint8_t) ((aux) & MIZU_AUX_TYPE_MASK))

MIZU_STATIC_ASSERT(MIZU_TENSOR_HOME_NUMPY <= MIZU_AUX_TYPE_MASK &&
                   MIZU_AUX_REF_HOME(MIZU_TENSOR_HOME_NUMPY) ==
                     MIZU_TENSOR_HOME_NUMPY &&
                   MIZU_AUX_REF_HOME(UINT64_C(0xFFFFFFFFFFFFFF00)) == 0,
                   "a REF slot's home is the low aux byte alone");















typedef struct mizu_mizs_geom_s {
  int64_t validity;
  int64_t offsets;
  int64_t encoding;
  int64_t data;
} mizu_mizs_geom;




typedef struct mizu_mizl_entry_s {
  int64_t data_offset;
  int64_t data_size;
  int32_t sexptype;
  int32_t attrs_size;
  int64_t length;
  int64_t valid[2];

} mizu_mizl_entry;

MIZU_STATIC_ASSERT(offsetof(mizu_mizl_entry, data_offset) ==
                     MIZU_MIZL_DATA_OFFSET_OFF &&
                   offsetof(mizu_mizl_entry, data_size) == MIZU_MIZL_DATA_SIZE_OFF &&
                   offsetof(mizu_mizl_entry, sexptype) == MIZU_MIZL_SEXPTYPE_OFF &&
                   offsetof(mizu_mizl_entry, attrs_size) ==
                     MIZU_MIZL_ENTRY_ATTRS_SIZE_OFF &&
                   offsetof(mizu_mizl_entry, length) == MIZU_MIZL_LENGTH_OFF &&
                   offsetof(mizu_mizl_entry, valid) == MIZU_MIZL_ENTRY_SIZE,
                   "mizu_mizl_entry prefixes the wire directory entry");





MIZU_API int mizu_mizl_tensor(const void *base, size_t size,
                              const mizu_mizl_entry *, mizu_mizt_geom *out);

MIZU_EXT_INLINE mizu_mizs_geom mizu_ext_mizs_geometry_impl(int64_t n) {
  mizu_mizs_geom g;
  g.validity = 0;
  g.offsets  = MIZU_MIZS_OFFSETS_OFF(n);
  g.encoding = g.offsets + (int64_t) MIZU_ALIGN64(8 * ((uint64_t) n + 1));
  g.data     = g.encoding + (int64_t) MIZU_ALIGN64((uint64_t) n);
  return g;
}



#ifdef MIZU_EXT_NO_INLINES
MIZU_API mizu_mizs_geom mizu_mizs_geometry(int64_t n);
#else
MIZU_EXT_INLINE mizu_mizs_geom mizu_mizs_geometry(int64_t n) {
  return mizu_ext_mizs_geometry_impl(n);
}
#endif




MIZU_EXT_INLINE int mizu_ext_flags_known(const void *base) {
  uint32_t flags;
  memcpy(&flags, (const unsigned char *) base + MIZU_HDR_FLAGS_OFF, 4);
  return (flags & ~MIZU_HDR_FLAGS_ALL) == 0;
}

MIZU_EXT_INLINE int mizu_ext_table_absent(const void *base) {
  uint32_t flags;
  int64_t off;
  memcpy(&flags, (const unsigned char *) base + MIZU_HDR_FLAGS_OFF, 4);
  memcpy(&off, (const unsigned char *) base + MIZU_MIZL_TABLE_OFF, 8);
  return (flags & MIZU_HDR_FLAG_MIZL_TABLE) == 0 && off == 0;
}



typedef enum mizu_validity_e {
  MIZU_VALIDITY_BITMAP = 0,
  MIZU_VALIDITY_LAZY = 1,
  MIZU_VALIDITY_NA_FREE = 2
} mizu_validity;

MIZU_STATIC_ASSERT(MIZU_VALIDITY_BITMAP == 0 && MIZU_VALIDITY_LAZY == 1 &&
                   MIZU_VALIDITY_NA_FREE == 2,
                   "validity classifier states keep their source values");




MIZU_EXT_INLINE mizu_validity mizu_ext_valid_kind_impl(
    const int64_t valid[2]) {
  if (valid[0] != MIZU_VALID_ABSENT) return MIZU_VALIDITY_BITMAP;
  return valid[1] == MIZU_VALID_NA_FREE ? MIZU_VALIDITY_NA_FREE
                                         : MIZU_VALIDITY_LAZY;
}
#ifdef MIZU_EXT_NO_INLINES
MIZU_API mizu_validity mizu_valid_kind(const int64_t valid[2]);
#else
MIZU_EXT_INLINE mizu_validity mizu_valid_kind(const int64_t valid[2]) {
  return mizu_ext_valid_kind_impl(valid);
}
#endif




MIZU_EXT_INLINE int mizu_ext_valid_ok(int64_t off, int64_t count,
                                     uint64_t n, size_t size) {
  if (off == MIZU_VALID_ABSENT)
    return count == MIZU_VALID_ABSENT || count == MIZU_VALID_NA_FREE;
  if (count < 0 || (uint64_t) count > n || (off & 63) != 0) return 0;
  const uint64_t bytes = (n + 7) / 8;
  return (uint64_t) off <= (uint64_t) size &&
         bytes <= (uint64_t) size - (uint64_t) off;
}



MIZU_EXT_INLINE int mizu_ext_atomic_tag_ok(int32_t tag) {
  switch (tag) {
  case MIZU_TYPE_LGL:
  case MIZU_TYPE_INT:
  case MIZU_TYPE_REAL:
  case MIZU_TYPE_CPLX:
  case MIZU_TYPE_RAW:
  case MIZU_TYPE_INT64:
    return 1;
  default:
    return 0;
  }
}





MIZU_EXT_INLINE int mizu_ext_mizl_tag_ok(int32_t sexptype) {
  const int32_t tag = sexptype & ~(int32_t) MIZU_MIZL_S4;
  switch (tag) {
  case 0:
  case MIZU_TYPE_STR:
  case MIZU_TYPE_VEC:
  case MIZU_MIZL_TAG_REMOTE:
  case MIZU_TYPE_TENSOR:
    return 1;
  default:
    return mizu_ext_atomic_tag_ok(tag);
  }
}








MIZU_EXT_INLINE int mizu_ext_na_real_bits(uint64_t bits) {
  return (bits & UINT64_C(0x7FF00000FFFFFFFF)) ==
         UINT64_C(0x7FF00000000007A2);
}
MIZU_EXT_INLINE int mizu_ext_na_at(int type, const void *src, uint64_t i) {
  const unsigned char *p = (const unsigned char *) src;
  uint64_t bits, re, im;
  int32_t v32;
  int64_t v64;
  switch (type) {
  case MIZU_TYPE_LGL:
  case MIZU_TYPE_INT:
    memcpy(&v32, p + 4 * i, 4);
    return v32 == MIZU_NA_INT32;
  case MIZU_TYPE_REAL:
    memcpy(&bits, p + 8 * i, 8);
    return mizu_ext_na_real_bits(bits);
  case MIZU_TYPE_CPLX:
    memcpy(&re, p + 16 * i, 8);
    memcpy(&im, p + 16 * i + 8, 8);
    return mizu_ext_na_real_bits(re) || mizu_ext_na_real_bits(im);
  case MIZU_TYPE_INT64:
    memcpy(&v64, p + 8 * i, 8);
    return v64 == MIZU_NA_INT64;
  default:
    return 0;
  }
}



MIZU_EXT_INLINE void mizu_ext_na_store(int type, void *dst, uint64_t i) {
  unsigned char *p = (unsigned char *) dst;
  const int32_t na32 = MIZU_NA_INT32;
  const int64_t na64 = MIZU_NA_INT64;
  const uint64_t nabits = MIZU_NA_REAL_BITS;
  switch (type) {
  case MIZU_TYPE_LGL:
  case MIZU_TYPE_INT:
    memcpy(p + 4 * i, &na32, 4);
    break;
  case MIZU_TYPE_REAL:
    memcpy(p + 8 * i, &nabits, 8);
    break;
  case MIZU_TYPE_CPLX:
    memcpy(p + 16 * i, &nabits, 8);
    memcpy(p + 16 * i + 8, &nabits, 8);
    break;
  case MIZU_TYPE_INT64:
    memcpy(p + 8 * i, &na64, 8);
    break;
  default:
    break;
  }
}











MIZU_EXT_INLINE int mizu_ext_mizl_ent(const void *base, size_t size,
                                     int64_t i, mizu_mizl_entry *e) {
  const unsigned char *dir = (const unsigned char *) base + MIZU_MIZL_ENTRY_OFF(i);
  memcpy(e, dir, MIZU_MIZL_ENTRY_SIZE);
  if (e->data_offset < 0 || (e->data_offset & 63) != 0 ||
      e->data_size < 0 ||
      (uint64_t) e->data_offset > (uint64_t) size ||
      (uint64_t) e->data_size >
        (uint64_t) size - (uint64_t) e->data_offset ||
      e->attrs_size < 0)
    return -1;
  if (!mizu_ext_mizl_tag_ok(e->sexptype)) return -1;
  const int32_t tag = e->sexptype & ~(int32_t) MIZU_MIZL_S4;
  if (tag == MIZU_MIZL_TAG_REMOTE) {
    if ((e->sexptype & (int32_t) MIZU_MIZL_S4) != 0 || e->length < 0 ||
        e->data_size < 1 || e->data_size > MIZU_REF_ID_MAX)
      return -1;
    return 0;
  }
  if (tag == MIZU_TYPE_TENSOR) {
    if ((e->sexptype & (int32_t) MIZU_MIZL_S4) != 0 || e->attrs_size != 0 ||
        e->length < 0 || e->data_size < MIZU_HEADER_SIZE)
      return -1;
    return 0;
  }
  if ((int64_t) e->attrs_size > e->data_size) return -1;
  const int64_t body = e->data_size - (int64_t) e->attrs_size;
  const size_t elt = mizu_type_elt_size(tag);
  if (elt != 0) {
    if (e->length < 0 || e->length > body / (int64_t) elt) return -1;
  } else if (tag == MIZU_TYPE_STR) {
    if (e->length < 0 || e->length > ((int64_t) 1 << 50) ||
        MIZU_MIZS_DATA_OFF(e->length) > body)
      return -1;
  } else if (tag == MIZU_TYPE_VEC) {
    if (e->length < 0) return -1;
  }
  return 0;
}





MIZU_EXT_INLINE int mizu_ext_mizh_check_impl(const void *base, size_t size,
                                            int *wire_type, int64_t *n_elems,
                                            int64_t valid[2]) {
  if (size < MIZU_HEADER_SIZE) return -1;
  uint32_t magic;
  int32_t t32;
  int64_t len, attrs, voff, vcount;
  memcpy(&magic, base, 4);
  if (magic != MIZU_MAGIC_VEC) return -1;
  memcpy(&t32, (const unsigned char *) base + MIZU_MIZH_TYPE_OFF, 4);
  memcpy(&len, (const unsigned char *) base + MIZU_MIZH_COUNT_OFF, 8);
  memcpy(&attrs, (const unsigned char *) base + MIZU_MIZH_ATTRS_OFF, 8);
  memcpy(&voff, (const unsigned char *) base + MIZU_HDR_VALID_OFF, 8);
  memcpy(&vcount, (const unsigned char *) base + MIZU_HDR_VALID_COUNT, 8);
  const size_t elt = mizu_type_elt_size(t32);
  if (elt == 0 || len < 0 || attrs < 0 ||
      len > ((int64_t) size - (int64_t) MIZU_HEADER_SIZE) / (int64_t) elt ||
      attrs > (int64_t) size - (int64_t) MIZU_HEADER_SIZE -
              len * (int64_t) elt)
    return -1;
  if (!mizu_ext_flags_known(base) || !mizu_ext_table_absent(base) ||
      !mizu_ext_valid_ok(voff, vcount, (uint64_t) len, size))
    return -1;
  *wire_type = t32;
  *n_elems = len;
  valid[0] = voff;
  valid[1] = vcount;
  return 0;
}

MIZU_EXT_INLINE int mizu_ext_mizs_check_impl(const void *base, size_t size,
                                            int64_t *n, int64_t *str_size,
                                            int64_t *attrs_size) {
  if (size < MIZU_HEADER_SIZE) return -1;
  uint32_t magic;
  int32_t attrs;
  int64_t count, block;
  memcpy(&magic, base, 4);
  if (magic != MIZU_MAGIC_STR) return -1;
  memcpy(&attrs, (const unsigned char *) base + MIZU_MIZS_ATTRS_OFF, 4);
  memcpy(&count, (const unsigned char *) base + MIZU_MIZS_COUNT_OFF, 8);
  memcpy(&block, (const unsigned char *) base + MIZU_MIZS_STR_SIZE_OFF, 8);
  if (attrs < 0 || count < 0 || count > ((int64_t) 1 << 50) || block < 0)
    return -1;
  if (!mizu_ext_flags_known(base) || !mizu_ext_table_absent(base)) return -1;
  const int64_t fixed = MIZU_MIZS_DATA_OFF(count);
  if (fixed > block ||
      block > (int64_t) size - (int64_t) MIZU_HEADER_SIZE ||
      (int64_t) attrs >
        (int64_t) size - (int64_t) MIZU_HEADER_SIZE - block)
    return -1;
  *n = count;
  *str_size = block;
  *attrs_size = attrs;
  return 0;
}

MIZU_EXT_INLINE int mizu_ext_mizl_check_impl(const void *base, size_t size,
                                            int64_t *n, int64_t *attrs_off,
                                            int64_t *attrs_size,
                                            int64_t valid[2]) {
  if (size < MIZU_HEADER_SIZE) return -1;
  uint32_t magic;
  int32_t n32;
  int64_t aoff, asz, voff, vcount;
  memcpy(&magic, base, 4);
  if (magic != MIZU_MAGIC_LIST) return -1;
  memcpy(&n32, (const unsigned char *) base + MIZU_MIZL_COUNT_OFF, 4);
  memcpy(&aoff, (const unsigned char *) base + MIZU_MIZL_ATTRS_OFF, 8);
  memcpy(&asz, (const unsigned char *) base + MIZU_MIZL_ATTRS_SIZE_OFF, 8);
  memcpy(&voff, (const unsigned char *) base + MIZU_HDR_VALID_OFF, 8);
  memcpy(&vcount, (const unsigned char *) base + MIZU_HDR_VALID_COUNT, 8);
  if (n32 < 0 ||
      (uint64_t) (uint32_t) n32 >
        ((uint64_t) size - (uint64_t) MIZU_HEADER_SIZE) / MIZU_MIZL_ENTRY_SIZE)
    return -1;
  if (aoff < 0 || asz < 0 ||
      (uint64_t) aoff > (uint64_t) size ||
      (uint64_t) asz > (uint64_t) size - (uint64_t) aoff)
    return -1;
  if (!mizu_ext_flags_known(base)) return -1;
  uint64_t sum = 0;
  for (int64_t i = 0; i < (int64_t) n32; i++) {
    mizu_mizl_entry e;
    if (mizu_ext_mizl_ent(base, size, i, &e) != 0) return -1;
    const int32_t tag = e.sexptype & ~(int32_t) MIZU_MIZL_S4;



    if (mizu_type_elt_size(tag) != 0 && sum < (uint64_t) INT64_MAX) {
      const uint64_t len = (uint64_t) e.length;
      sum = len > (uint64_t) INT64_MAX - sum ? (uint64_t) INT64_MAX
                                             : sum + len;
    }
  }
  if (voff == MIZU_VALID_ABSENT) {
    if (vcount != MIZU_VALID_ABSENT && vcount != MIZU_VALID_NA_FREE) return -1;
  } else {
    const uint64_t bytes = (uint64_t) (uint32_t) n32 * 16;
    if (vcount < 0 || (uint64_t) vcount > sum || (voff & 63) != 0 ||
        (uint64_t) voff > (uint64_t) size ||
        bytes > (uint64_t) size - (uint64_t) voff)
      return -1;
  }
  *n = n32;
  *attrs_off = aoff;
  *attrs_size = asz;
  valid[0] = voff;
  valid[1] = vcount;
  return 0;
}


MIZU_EXT_INLINE int mizu_ext_mizl_elem_impl(const void *base, size_t size,
                                           int64_t i,
                                           mizu_mizl_entry *elem) {
  if (size < MIZU_HEADER_SIZE) return -1;
  uint32_t magic;
  int32_t n32;
  int64_t voff, vcount;
  memcpy(&magic, base, 4);
  if (magic != MIZU_MAGIC_LIST) return -1;
  memcpy(&n32, (const unsigned char *) base + MIZU_MIZL_COUNT_OFF, 4);
  if (n32 < 0 || i < 0 || i >= (int64_t) n32 ||
      (uint64_t) (uint32_t) n32 >
        ((uint64_t) size - (uint64_t) MIZU_HEADER_SIZE) / MIZU_MIZL_ENTRY_SIZE)
    return -1;
  if (!mizu_ext_flags_known(base)) return -1;
  if (mizu_ext_mizl_ent(base, size, i, elem) != 0) return -1;
  memcpy(&voff, (const unsigned char *) base + MIZU_HDR_VALID_OFF, 8);
  memcpy(&vcount, (const unsigned char *) base + MIZU_HDR_VALID_COUNT, 8);
  if (voff == MIZU_VALID_ABSENT) {
    if (vcount != MIZU_VALID_ABSENT && vcount != MIZU_VALID_NA_FREE) return -1;
    elem->valid[0] = MIZU_VALID_ABSENT;
    elem->valid[1] = vcount;
    return 0;
  }
  if ((voff & 63) != 0) return -1;
  const uint64_t bytes = (uint64_t) (uint32_t) n32 * 16;
  if ((uint64_t) voff > (uint64_t) size ||
      bytes > (uint64_t) size - (uint64_t) voff)
    return -1;
  const unsigned char *tab = (const unsigned char *) base + voff;
  int64_t loff, lcount;
  memcpy(&loff, tab + 16 * (size_t) i, 8);
  memcpy(&lcount, tab + 16 * (size_t) i + 8, 8);





  const int32_t ltag = elem->sexptype & ~(int32_t) MIZU_MIZL_S4;
  if ((ltag == MIZU_MIZL_TAG_REMOTE || !mizu_ext_atomic_tag_ok(ltag)) &&
      loff != MIZU_VALID_ABSENT)
    return -1;
  if (!mizu_ext_valid_ok(loff, lcount, (uint64_t) elem->length, size))
    return -1;
  elem->valid[0] = loff;
  elem->valid[1] = lcount;
  return 0;
}



MIZU_EXT_INLINE int mizu_ext_mizl_table_impl(const void *base, size_t size,
                                            int64_t table[2]) {
  if (size < MIZU_HEADER_SIZE) return -1;
  uint32_t magic, flags;
  int32_t n32;
  int64_t off;
  memcpy(&magic, base, 4);
  memcpy(&n32, (const unsigned char *) base + MIZU_MIZL_COUNT_OFF, 4);
  memcpy(&flags, (const unsigned char *) base + MIZU_HDR_FLAGS_OFF, 4);
  memcpy(&off, (const unsigned char *) base + MIZU_MIZL_TABLE_OFF, 8);
  if (magic != MIZU_MAGIC_LIST || n32 < 0 || !mizu_ext_flags_known(base) ||
      ((flags & MIZU_HDR_FLAG_MIZL_TABLE) != 0) != (off != 0))
    return -1;
  int64_t stream = 0;
  if (off != 0) {
    if (off < 0 || (off & 63) != 0 ||
        (uint64_t) off < MIZU_MIZL_ENTRY_OFF((uint32_t) n32) ||
        (uint64_t) off > (uint64_t) size ||
        (uint64_t) size - (uint64_t) off < MIZU_MIZL_TABLE_PREFIX_SIZE)
      return -1;
    memcpy(&stream, (const unsigned char *) base + off, 8);
    if (stream <= 0 ||
        off > INT64_MAX - (int64_t) MIZU_MIZL_TABLE_PREFIX_SIZE ||
        stream > INT64_MAX - off - (int64_t) MIZU_MIZL_TABLE_PREFIX_SIZE ||
        (uint64_t) stream >
          (uint64_t) size - (uint64_t) off - MIZU_MIZL_TABLE_PREFIX_SIZE)
      return -1;
  }
  table[0] = off;
  table[1] = stream;
  return 0;
}



MIZU_EXT_INLINE uint64_t mizu_ext_na_build_impl(int type, uint8_t *bitmap,
                                               const void *src, uint64_t n,
                                               uint64_t bit_off) {
  const unsigned char *p = (const unsigned char *) src;
  uint64_t nulls = 0, i = 0;
  for (; i < n && ((bit_off + i) & 63) != 0; i++) {
    const uint64_t bit = bit_off + i;
    if (mizu_ext_na_at(type, src, i)) {
      bitmap[bit >> 3] &= (uint8_t) ~(1u << (bit & 7));
      nulls++;
    } else {
      bitmap[bit >> 3] |= (uint8_t) (1u << (bit & 7));
    }
  }


  for (; n - i >= 64; i += 64) {
    uint64_t word = 0;
    switch (type) {
    case MIZU_TYPE_LGL:
    case MIZU_TYPE_INT:
      for (unsigned j = 0; j < 64; j++) {
        int32_t v;
        memcpy(&v, p + 4 * (i + j), 4);
        word |= (uint64_t) (v != MIZU_NA_INT32) << j;
      }
      break;
    case MIZU_TYPE_REAL:
      for (unsigned j = 0; j < 64; j++) {
        uint64_t v;
        memcpy(&v, p + 8 * (i + j), 8);
        word |= (uint64_t) !mizu_ext_na_real_bits(v) << j;
      }
      break;
    case MIZU_TYPE_CPLX:
      for (unsigned j = 0; j < 64; j++) {
        uint64_t v[2];
        memcpy(v, p + 16 * (i + j), 16);
        word |= (uint64_t) !(mizu_ext_na_real_bits(v[0]) |
                             mizu_ext_na_real_bits(v[1])) << j;
      }
      break;
    case MIZU_TYPE_INT64:
      for (unsigned j = 0; j < 64; j++) {
        int64_t v;
        memcpy(&v, p + 8 * (i + j), 8);
        word |= (uint64_t) (v != MIZU_NA_INT64) << j;
      }
      break;
    default:
      word = UINT64_MAX;
      break;
    }
    memcpy(bitmap + ((bit_off + i) >> 3), &word, 8);
    nulls += 64 - (unsigned) __builtin_popcountll(word);
  }
  for (; i < n; i++) {
    const uint64_t bit = bit_off + i;
    if (mizu_ext_na_at(type, src, i)) {
      bitmap[bit >> 3] &= (uint8_t) ~(1u << (bit & 7));
      nulls++;
    } else {
      bitmap[bit >> 3] |= (uint8_t) (1u << (bit & 7));
    }
  }
  return nulls;
}


MIZU_EXT_INLINE uint64_t mizu_ext_na_apply_impl(int type, void *dst,
                                               const void *src,
                                               const uint8_t *bitmap,
                                               uint64_t n) {
  const size_t elt = mizu_type_elt_size(type);
  if (elt == 0) return 0;
  if (dst != src) memcpy(dst, src, (size_t) n * elt);
  uint64_t nulls = 0;
  for (uint64_t i = 0; i < n; i++) {
    if (((bitmap[i >> 3] >> (i & 7)) & 1) == 0) {
      mizu_ext_na_store(type, dst, i);
      nulls++;
    }
  }
  return nulls;
}

MIZU_EXT_INLINE double mizu_ext_timeout_ms_impl(double seconds) {
  if (!isfinite(seconds)) return -1;
  if (seconds <= 0) return 0;
  const double ms = seconds * 1000;
  return isfinite(ms) ? ms : -1;
}

MIZU_EXT_INLINE void mizu_ext_store_na_real_impl(void *dst) {
  const uint64_t bits = MIZU_NA_REAL_BITS;
  memcpy(dst, &bits, 8);
}

MIZU_EXT_INLINE uint64_t mizu_ext_aux_rawspill_pool_impl(int type,
                                                        uint32_t name_len) {
  return MIZU_AUX_PACK(type, name_len);
}

MIZU_EXT_INLINE uint64_t mizu_ext_aux_shm_vec_impl(int type, uint64_t total) {
  return MIZU_AUX_PACK(type, total);
}

MIZU_EXT_INLINE int mizu_ext_aux_type_impl(uint64_t aux) {
  return (int) (aux & MIZU_AUX_TYPE_MASK);
}

MIZU_EXT_INLINE uint64_t mizu_ext_aux_hi_impl(uint64_t aux) {
  return aux >> MIZU_AUX_HI_SHIFT;
}

MIZU_EXT_INLINE void mizu_ext_mizh_write_impl(void *base, int wire_type,
                                             int64_t n_elems) {
  const uint32_t magic = MIZU_MAGIC_VEC;
  const int32_t t32 = wire_type;
  const int64_t zero64 = 0;
  memcpy(base, &magic, 4);
  memcpy((unsigned char *) base + MIZU_MIZH_TYPE_OFF, &t32, 4);
  memcpy((unsigned char *) base + MIZU_MIZH_COUNT_OFF, &n_elems, 8);
  memcpy((unsigned char *) base + MIZU_MIZH_ATTRS_OFF, &zero64, 8);
  memset((unsigned char *) base + MIZU_ZC_REFCOUNT_OFF, 0,
         MIZU_HEADER_SIZE - MIZU_ZC_REFCOUNT_OFF);
}


MIZU_EXT_INLINE void mizu_ext_mizh_validity_set_impl(void *base, int64_t off,
                                                    int64_t count) {
  memcpy((unsigned char *) base + MIZU_HDR_VALID_OFF, &off, 8);
  memcpy((unsigned char *) base + MIZU_HDR_VALID_COUNT, &count, 8);
}


#ifdef MIZU_EXT_NO_INLINES
MIZU_API double mizu_timeout_ms(double seconds);
MIZU_API void mizu_store_na_real(void *dst);
MIZU_API uint64_t mizu_aux_rawspill_pool(int type, uint32_t name_len);
MIZU_API uint64_t mizu_aux_shm_vec(int type, uint64_t total);
MIZU_API int mizu_aux_type(uint64_t aux);
MIZU_API uint64_t mizu_aux_hi(uint64_t aux);
MIZU_API void mizu_mizh_write(void *base, int wire_type, int64_t n_elems);
MIZU_API int mizu_mizh_check(const void *base, size_t size,
                           int *wire_type, int64_t *n_elems, int64_t valid[2]);
MIZU_API void mizu_mizh_validity_set(void *base, int64_t off,
                                   int64_t count);
MIZU_API int mizu_mizs_check(const void *base, size_t size, int64_t *n,
                           int64_t *str_size, int64_t *attrs_size);
MIZU_API int mizu_mizl_check(const void *base, size_t size, int64_t *n,
                           int64_t *attrs_off, int64_t *attrs_size,
                           int64_t valid[2]);
MIZU_API int mizu_mizl_elem(const void *base, size_t size, int64_t i,
                           mizu_mizl_entry *elem);
MIZU_API int mizu_mizl_table(const void *base, size_t size, int64_t table[2]);
MIZU_API uint64_t mizu_na_build(int type, uint8_t *bitmap, const void *src,
                              uint64_t n, uint64_t bit_off);
MIZU_API uint64_t mizu_na_apply(int type, void *dst, const void *src,
                              const uint8_t *bitmap, uint64_t n);
#else





MIZU_EXT_INLINE double mizu_timeout_ms(double seconds) {
  return mizu_ext_timeout_ms_impl(seconds);
}
MIZU_EXT_INLINE void mizu_store_na_real(void *dst) {
  mizu_ext_store_na_real_impl(dst);
}

MIZU_EXT_INLINE uint64_t mizu_aux_rawspill_pool(int type, uint32_t name_len) {
  return mizu_ext_aux_rawspill_pool_impl(type, name_len);
}

MIZU_EXT_INLINE uint64_t mizu_aux_shm_vec(int type, uint64_t total) {
  return mizu_ext_aux_shm_vec_impl(type, total);
}



MIZU_EXT_INLINE int mizu_aux_type(uint64_t aux) {
  return mizu_ext_aux_type_impl(aux);
}
MIZU_EXT_INLINE uint64_t mizu_aux_hi(uint64_t aux) {
  return mizu_ext_aux_hi_impl(aux);
}





MIZU_EXT_INLINE void mizu_mizh_write(void *base, int wire_type,
                                   int64_t n_elems) {
  mizu_ext_mizh_write_impl(base, wire_type, n_elems);
}






MIZU_EXT_INLINE int mizu_mizh_check(const void *base, size_t size,
                                  int *wire_type, int64_t *n_elems,
                                  int64_t valid[2]) {
  return mizu_ext_mizh_check_impl(base, size, wire_type, n_elems, valid);
}



MIZU_EXT_INLINE void mizu_mizh_validity_set(void *base, int64_t off,
                                          int64_t count) {
  mizu_ext_mizh_validity_set_impl(base, off, count);
}





MIZU_EXT_INLINE int mizu_mizs_check(const void *base, size_t size,
                                  int64_t *n, int64_t *str_size,
                                  int64_t *attrs_size) {
  return mizu_ext_mizs_check_impl(base, size, n, str_size, attrs_size);
}





MIZU_EXT_INLINE int mizu_mizl_check(const void *base, size_t size,
                                  int64_t *n, int64_t *attrs_off,
                                  int64_t *attrs_size, int64_t valid[2]) {
  return mizu_ext_mizl_check_impl(base, size, n, attrs_off, attrs_size,
                                 valid);
}







MIZU_EXT_INLINE int mizu_mizl_table(const void *base, size_t size,
                                   int64_t table[2]) {
  return mizu_ext_mizl_table_impl(base, size, table);
}





MIZU_EXT_INLINE int mizu_mizl_elem(const void *base, size_t size, int64_t i,
                                 mizu_mizl_entry *elem) {
  return mizu_ext_mizl_elem_impl(base, size, i, elem);
}




MIZU_EXT_INLINE uint64_t mizu_na_build(int type, uint8_t *bitmap,
                                     const void *src, uint64_t n,
                                     uint64_t bit_off) {
  return mizu_ext_na_build_impl(type, bitmap, src, n, bit_off);
}



MIZU_EXT_INLINE uint64_t mizu_na_apply(int type, void *dst, const void *src,
                                     const uint8_t *bitmap, uint64_t n) {
  return mizu_ext_na_apply_impl(type, dst, src, bitmap, n);
}
#endif
















#define MIZU_IX_VERSION 0x01u
#define MIZU_IX_DEPTH_MAX 64
#define MIZU_IX_TAG8_SIZE 9u

MIZU_STATIC_ASSERT(MIZU_IX_TAG8_SIZE == 1u + sizeof(uint64_t),
                   "a tag8 item is one tag byte plus one u64");


enum {
  MIZU_IX_TAG_NIL   = 0x00,
  MIZU_IX_TAG_LGL1  = 0x01,
  MIZU_IX_TAG_INT   = 0x02,
  MIZU_IX_TAG_REAL  = 0x03,
  MIZU_IX_TAG_STR   = 0x04,
  MIZU_IX_TAG_BYTES = 0x05,
  MIZU_IX_TAG_LGLV  = 0x06,
  MIZU_IX_TAG_INTV  = 0x07,
  MIZU_IX_TAG_REALV = 0x08,
  MIZU_IX_TAG_CPLXV = 0x09,
  MIZU_IX_TAG_RAWV  = 0x0a,
  MIZU_IX_TAG_STRV  = 0x0b,
  MIZU_IX_TAG_LIST  = 0x0c,
  MIZU_IX_TAG_DICT  = 0x0d,
  MIZU_IX_TAG_I64V  = 0x0e,
  MIZU_IX_TAG_ATTR  = 0x0f,
  MIZU_IX_TAG_CPLX  = 0x10,
  MIZU_IX_TAG_ERR   = 0x11,
  MIZU_IX_TAG_TASK  = 0x12,
  MIZU_IX_TAG_REF   = 0x13,
  MIZU_IX_TAG_TENSOR = 0x14
};

#define MIZU_IX_LGL_NA 2

MIZU_STATIC_ASSERT(MIZU_IX_LGL_NA == 2,
                   "the logical scalar's NA value keeps its wire byte");




#define MIZU_IX_TASK_OFF_TAG    2u
#define MIZU_IX_TASK_OFF_TARGET 3u
#define MIZU_IX_TASK_OFF_KIND   4u

enum {
  MIZU_IX_TASK_NAME = 0,
  MIZU_IX_TASK_SOURCE = 1,
  MIZU_IX_TASK_RUNNER = 2,
  MIZU_IX_TASK_KIND_N = 3
};

MIZU_STATIC_ASSERT(MIZU_IX_TASK_OFF_TAG == 2 && MIZU_IX_TASK_OFF_TARGET == 3 &&
                   MIZU_IX_TASK_OFF_KIND == 4 && MIZU_IX_TASK_NAME == 0 &&
                   MIZU_IX_TASK_SOURCE == 1 && MIZU_IX_TASK_RUNNER == 2 &&
                   MIZU_IX_TASK_KIND_N == 3,
                   "task peek offsets and kind bytes keep their wire values");

#define MIZU_IX_RUNNER_GEN_SHIFT 32

MIZU_STATIC_ASSERT(MIZU_IX_RUNNER_GEN_SHIFT == 32,
                   "runner ordinal and generation each own one u32 lane");

MIZU_EXT_INLINE int64_t mizu_ext_ix_runner_gen_pack_impl(uint32_t ordinal,
                                                         uint32_t generation) {
  const uint64_t bits = ((uint64_t) ordinal << MIZU_IX_RUNNER_GEN_SHIFT) |
                        ((uint64_t) generation & UINT32_MAX);
  int64_t word;
  memcpy(&word, &bits, sizeof word);
  return word;
}

MIZU_EXT_INLINE void mizu_ext_ix_runner_gen_unpack_impl(int64_t word,
                                                        uint32_t *ordinal,
                                                        uint32_t *generation) {
  uint64_t bits;
  memcpy(&bits, &word, sizeof bits);
  *ordinal = (uint32_t) (bits >> MIZU_IX_RUNNER_GEN_SHIFT);
  *generation = (uint32_t) (bits & UINT32_MAX);
}













enum {
  MIZU_IX_NIL = 0,
  MIZU_IX_LGL,
  MIZU_IX_INT,
  MIZU_IX_REAL,
  MIZU_IX_CPLX,
  MIZU_IX_STR1,
  MIZU_IX_STR,
  MIZU_IX_BYTES,
  MIZU_IX_VEC,
  MIZU_IX_STRV,
  MIZU_IX_LIST,
  MIZU_IX_DICT,
  MIZU_IX_ATTR,
  MIZU_IX_ERR,
  MIZU_IX_TASK,
  MIZU_IX_REF,
  MIZU_IX_TENSOR
};

typedef struct mizu_ix_item_s {
  uint32_t kind;
  uint32_t type;
  int na;
  int key;
  const unsigned char *ptr;

  uint64_t len;
  uint64_t count;

  uint64_t u64[2];

  uint32_t target;
  uint32_t task_kind;
  uint32_t err_flags;
  uint64_t err_index;
  struct { const unsigned char *ptr; uint64_t len; } err_str[3];

} mizu_ix_item;






typedef struct mizu_ix_s {
  const unsigned char *p;
  const unsigned char *end;
  uint32_t depth;
  int done;
  int err;
  struct {
    uint32_t kind;
    uint64_t remaining;
  } stack[MIZU_IX_DEPTH_MAX + 1];
} mizu_ix;






MIZU_API mizu_status mizu_ix_open(mizu_ix *cur, const void *buf, size_t len);




MIZU_API mizu_status mizu_ix_next(mizu_ix *cur, mizu_ix_item *item);


MIZU_API mizu_status mizu_ix_end(mizu_ix *cur);






MIZU_API mizu_status mizu_ix_skip(mizu_ix *cur, const unsigned char **start,
                                  size_t *len);











MIZU_API mizu_status mizu_ixt_open(mizu_ix *cur, const void *buf,
                                   size_t len, mizu_ix_item *item,
                                   int max_kind);

MIZU_API mizu_status mizu_ixt_want_code(mizu_ix *cur, mizu_ix_item *item);

MIZU_API mizu_status mizu_ixt_want_list(mizu_ix *cur, mizu_ix_item *item);

MIZU_API mizu_status mizu_ixt_want_dict(mizu_ix *cur, mizu_ix_item *item);





#define MIZU_IX_ERR_HAS_INDEX 1u
#define MIZU_IX_ERR_OVERHEAD (2u + 1u + 2u + 8u + 3u * 4u)
#define MIZU_IX_ERR_TYPE_SHARE 128u

MIZU_STATIC_ASSERT(MIZU_IX_ERR_OVERHEAD == 25u &&
                   MIZU_IX_ERR_HAS_INDEX == 1u && MIZU_POOL_SLOT_MIN == 128u,
                   "the bounded error stream keeps its fixed wire geometry");
MIZU_STATIC_ASSERT(MIZU_POOL_SLOT_MIN - sizeof(mizu_rs_hdr) >=
                     MIZU_IX_ERR_OVERHEAD &&
                   MIZU_POOL_SLOT_MIN - sizeof(mizu_entry_hdr) >=
                     MIZU_IX_ERR_OVERHEAD,
                   "the minimum pool payloads hold a bounded error stream");
MIZU_STATIC_ASSERT(MIZU_POOL_SLOT_MIN - sizeof(mizu_rs_hdr) >= MIZU_NAME_MAX &&
                   MIZU_POOL_SLOT_MIN - sizeof(mizu_entry_hdr) >= MIZU_NAME_MAX,
                   "the minimum pool payloads hold a spill region name");


#define MIZU_IX_REF_RESERVE (2u + (MIZU_NAME_MAX - 1u))






#define MIZU_IX_ATTR_LIST(X) \
  X(MIZU_IX_ATTR_NAMES, "names") \
  X(MIZU_IX_ATTR_LEVELS, "levels") \
  X(MIZU_IX_ATTR_DIM, "dim") \
  X(MIZU_IX_ATTR_DIMNAMES, "dimnames") \
  X(MIZU_IX_ATTR_CLASS, "class") \
  X(MIZU_IX_ATTR_UNITS, "units") \
  X(MIZU_IX_ATTR_ROWNAMES, "row.names") \
  X(MIZU_IX_ATTR_TZONE, "tzone") \
  X(MIZU_IX_ATTR_TSCALE, "tscale") \
  X(MIZU_IX_ATTR_U64, "u64") \
  X(MIZU_IX_ATTR_TSP, "tsp")

#define MIZU_EXT_IX_ATTR_DEFINE(key, literal) \
  static const char key[] = literal;
MIZU_IX_ATTR_LIST(MIZU_EXT_IX_ATTR_DEFINE)
#undef MIZU_EXT_IX_ATTR_DEFINE

#define MIZU_IX_ATTR_RESERVED_LIST(X) MIZU_IX_ATTR_LIST(X)

#define MIZU_EXT_IX_ATTR_SIZE_ASSERT(key, literal) \
  MIZU_STATIC_ASSERT(sizeof(key) == sizeof(literal), \
                     "reserved attribute definitions keep their spellings");
MIZU_IX_ATTR_RESERVED_LIST(MIZU_EXT_IX_ATTR_SIZE_ASSERT)
#undef MIZU_EXT_IX_ATTR_SIZE_ASSERT

#define MIZU_IX_CLASS_FACTOR    "factor"
#define MIZU_IX_CLASS_ORDERED   "ordered"
#define MIZU_IX_CLASS_DATE      "Date"
#define MIZU_IX_CLASS_POSIXCT   "POSIXct"
#define MIZU_IX_CLASS_POSIXT    "POSIXt"
#define MIZU_IX_CLASS_DIFFTIME  "difftime"
#define MIZU_IX_CLASS_DATAFRAME "data.frame"
#define MIZU_IX_CLASS_TABLE     "table"

#define MIZU_IX_UNIT_SECS  "secs"
#define MIZU_IX_UNIT_MINS  "mins"
#define MIZU_IX_UNIT_HOURS "hours"
#define MIZU_IX_UNIT_DAYS  "days"
#define MIZU_IX_UNIT_WEEKS "weeks"




MIZU_EXT_INLINE int mizu_ext_ix_utf8_valid_impl(const void *s, size_t n) {


  const unsigned char *b = (const unsigned char *) s;
  size_t i = 0;
  while (i < n) {
    const unsigned char c = b[i];
    if (c < 0x80) {
      i++;
    } else if (c < 0xC2 || c >= 0xF5) {

      return 0;
    } else if (c < 0xE0) {
      if (i + 2 > n || (b[i + 1] & 0xC0) != 0x80) return 0;
      i += 2;
    } else if (c < 0xF0) {
      if (i + 3 > n || (b[i + 1] & 0xC0) != 0x80 ||
          (b[i + 2] & 0xC0) != 0x80) return 0;
      if (c == 0xE0 && b[i + 1] < 0xA0) return 0;
      if (c == 0xED && b[i + 1] >= 0xA0) return 0;
      i += 3;
    } else {
      if (i + 4 > n || (b[i + 1] & 0xC0) != 0x80 ||
          (b[i + 2] & 0xC0) != 0x80 || (b[i + 3] & 0xC0) != 0x80)
        return 0;
      if (c == 0xF0 && b[i + 1] < 0x90) return 0;
      if (c == 0xF4 && b[i + 1] > 0x8F) return 0;
      i += 4;
    }
  }
  return 1;
}

MIZU_EXT_INLINE int mizu_ext_ix_tag_of_impl(int wire_type) {


  switch (wire_type) {
  case MIZU_TYPE_LGL:   return MIZU_IX_TAG_LGLV;
  case MIZU_TYPE_INT:   return MIZU_IX_TAG_INTV;
  case MIZU_TYPE_REAL:  return MIZU_IX_TAG_REALV;
  case MIZU_TYPE_CPLX:  return MIZU_IX_TAG_CPLXV;
  case MIZU_TYPE_RAW:   return MIZU_IX_TAG_RAWV;
  case MIZU_TYPE_INT64: return MIZU_IX_TAG_I64V;

  case MIZU_TYPE_TENSOR:
  default:              return MIZU_IX_TAG_NIL;
  }
}

MIZU_EXT_INLINE int mizu_ext_ix_attr_reserved_impl(const char *key,
                                                   size_t len) {
#define MIZU_EXT_IX_ATTR_RESERVED_ROW(key, literal) key,
  static const char *const reserved[] = {
    MIZU_IX_ATTR_RESERVED_LIST(MIZU_EXT_IX_ATTR_RESERVED_ROW)
  };
#undef MIZU_EXT_IX_ATTR_RESERVED_ROW
  for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; i++)
    if (strlen(reserved[i]) == len && memcmp(key, reserved[i], len) == 0)
      return 1;
  return 0;
}





MIZU_EXT_INLINE size_t mizu_ext_ix_put_header_impl(unsigned char *dst) {
  if (dst != NULL) {
    dst[0] = (unsigned char) MIZU_INTEROP_MAGIC;
    dst[1] = (unsigned char) MIZU_IX_VERSION;
  }
  return 2;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_tag8_impl(unsigned char *dst,
                                                uint32_t tag, uint64_t v) {

  if (dst != NULL) {
    dst[0] = (unsigned char) tag;
    memcpy(dst + 1, &v, 8);
  }
  return MIZU_IX_TAG8_SIZE;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_nil_impl(unsigned char *dst) {
  if (dst != NULL) dst[0] = MIZU_IX_TAG_NIL;
  return 1;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_lgl_impl(unsigned char *dst,
                                               int value) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_LGL1;
    dst[1] = (unsigned char) value;
  }
  return 2;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_int_impl(unsigned char *dst,
                                               int64_t value) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_INT;
    memcpy(dst + 1, &value, 8);
  }
  return MIZU_IX_TAG8_SIZE;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_real_impl(unsigned char *dst,
                                                double value) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_REAL;
    memcpy(dst + 1, &value, 8);
  }
  return MIZU_IX_TAG8_SIZE;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_cplx_impl(unsigned char *dst,
                                                double re, double im) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_CPLX;
    memcpy(dst + 1, &re, 8);
    memcpy(dst + 9, &im, 8);
  }
  return 17;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_str_impl(unsigned char *dst,
                                               const void *s, int32_t len) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_STR;
    memcpy(dst + 1, &len, 4);
    if (len > 0) memcpy(dst + 5, s, (size_t) len);
  }
  return (size_t) 5 + (len > 0 ? (size_t) len : 0);
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_bytes_impl(unsigned char *dst,
                                                 const void *data,
                                                 uint64_t count) {
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_BYTES;
    memcpy(dst + 1, &count, 8);
    if (count != 0) memcpy(dst + 9, data, (size_t) count);
  }
  return (size_t) 9 + (size_t) count;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_vec_impl(unsigned char *dst,
                                               int wire_type,
                                               const void *data,
                                               uint64_t count) {
  const int tag = mizu_ext_ix_tag_of_impl(wire_type);
  if (tag == MIZU_IX_TAG_NIL) return 0;
  const size_t elt = mizu_type_elt_size(wire_type);
  if (dst != NULL) {
    dst[0] = (unsigned char) tag;
    memcpy(dst + 1, &count, 8);
    if (count != 0) memcpy(dst + 9, data, (size_t) count * elt);
  }
  return (size_t) 9 + (size_t) count * elt;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_strv_begin_impl(unsigned char *dst,
                                                      uint64_t count) {
  return mizu_ext_ix_put_tag8_impl(dst, MIZU_IX_TAG_STRV, count);
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_strelt_impl(unsigned char *dst,
                                                  const void *s,
                                                  int32_t len) {
  if (dst != NULL) {
    memcpy(dst, &len, 4);
    if (len > 0) memcpy(dst + 4, s, (size_t) len);
  }
  return (size_t) 4 + (len > 0 ? (size_t) len : 0);
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_list_begin_impl(unsigned char *dst,
                                                      uint64_t count) {
  return mizu_ext_ix_put_tag8_impl(dst, MIZU_IX_TAG_LIST, count);
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_dict_begin_impl(unsigned char *dst,
                                                      uint64_t count) {
  return mizu_ext_ix_put_tag8_impl(dst, MIZU_IX_TAG_DICT, count);
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_key_impl(unsigned char *dst,
                                               const void *s, uint32_t len) {
  if (dst != NULL) {
    memcpy(dst, &len, 4);
    if (len != 0) memcpy(dst + 4, s, (size_t) len);
  }
  return (size_t) 4 + (size_t) len;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_attr_impl(unsigned char *dst) {
  if (dst != NULL) dst[0] = MIZU_IX_TAG_ATTR;
  return 1;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_err_impl(unsigned char *dst,
                                               int has_index, uint64_t index,
                                               const void *type,
                                               uint32_t type_len,
                                               const void *message,
                                               uint32_t message_len,
                                               const void *detail,
                                               uint32_t detail_len) {
  if (dst != NULL) {
    const uint16_t flags =
      (uint16_t) (has_index != 0 ? MIZU_IX_ERR_HAS_INDEX : 0u);
    dst[0] = MIZU_IX_TAG_ERR;
    memcpy(dst + 1, &flags, 2);
    size_t off = 3;
    if (has_index) {
      memcpy(dst + off, &index, 8);
      off += 8;
    }
    const void *strs[3] = { type, message, detail };
    const uint32_t lens[3] = { type_len, message_len, detail_len };
    for (int i = 0; i < 3; i++) {
      memcpy(dst + off, &lens[i], 4);
      off += 4;
      if (lens[i] != 0) {
        memcpy(dst + off, strs[i], (size_t) lens[i]);
        off += (size_t) lens[i];
      }
    }
    return off;
  }
  return (size_t) 3 + (has_index ? 8 : 0) +
         (size_t) 12 + (size_t) type_len + (size_t) message_len +
         (size_t) detail_len;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_task_impl(unsigned char *dst,
                                                int target, int kind,
                                                uint64_t ident) {
  if (dst != NULL) {
    const uint16_t zero = 0;
    dst[0] = MIZU_IX_TAG_TASK;
    dst[MIZU_IX_TASK_OFF_TARGET - MIZU_IX_TASK_OFF_TAG] =
      (unsigned char) target;
    dst[MIZU_IX_TASK_OFF_KIND - MIZU_IX_TASK_OFF_TAG] = (unsigned char) kind;
    memcpy(dst + 3, &zero, 2);
    memcpy(dst + 5, &ident, 8);
  }
  return 13;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_put_ref_impl(unsigned char *dst,
                                                const void *name,
                                                uint32_t name_len) {


  if (name_len == 0 || name_len > MIZU_REF_ID_MAX) return 0;
  if (dst != NULL) {
    dst[0] = MIZU_IX_TAG_REF;
    dst[1] = (unsigned char) name_len;
    memcpy(dst + 2, name, (size_t) name_len);
  }
  return (size_t) 2 + name_len;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_err_floor_impl(const void *s, size_t n,
                                                  size_t share) {


  if (n <= share) return n;
  const unsigned char *b = (const unsigned char *) s;
  size_t len = share;
  while (len > 0 && (b[len] & 0xC0) == 0x80) len--;
  return len;
}

MIZU_EXT_INLINE size_t mizu_ext_ix_write_err_impl(
    unsigned char *dst, uint32_t inline_max,
    const void *type, size_t type_n,
    const void *msg, size_t msg_n,
    const void *detail, size_t detail_n,
    int has_index, uint64_t index) {





  const size_t budget = inline_max;
  const size_t avail =
    budget > MIZU_IX_ERR_OVERHEAD ? budget - MIZU_IX_ERR_OVERHEAD : 0;
  size_t cap =
    avail < MIZU_IX_ERR_TYPE_SHARE ? avail : MIZU_IX_ERR_TYPE_SHARE;
  const size_t tn = mizu_ext_ix_err_floor_impl(type, type_n, cap);
  cap = budget / 2;
  if (cap > avail - tn) cap = avail - tn;
  const size_t mn = mizu_ext_ix_err_floor_impl(msg, msg_n, cap);
  const size_t dn =
    mizu_ext_ix_err_floor_impl(detail, detail_n, avail - tn - mn);
  size_t n = mizu_ext_ix_put_header_impl(dst);
  n += mizu_ext_ix_put_err_impl(dst != NULL ? dst + n : NULL, has_index,
                                index, type, (uint32_t) tn, msg,
                                (uint32_t) mn, detail, (uint32_t) dn);
  return n;
}

#ifdef MIZU_EXT_NO_INLINES
MIZU_API int mizu_ix_utf8_valid(const void *s, size_t n);
MIZU_API int mizu_ix_tag_of(int wire_type);
MIZU_API int mizu_ix_attr_reserved(const char *key, size_t len);
MIZU_API size_t mizu_ix_put_header(unsigned char *dst);
MIZU_API size_t mizu_ix_put_nil(unsigned char *dst);
MIZU_API size_t mizu_ix_put_lgl(unsigned char *dst, int value);
MIZU_API size_t mizu_ix_put_int(unsigned char *dst, int64_t value);
MIZU_API size_t mizu_ix_put_real(unsigned char *dst, double value);
MIZU_API size_t mizu_ix_put_cplx(unsigned char *dst, double re, double im);
MIZU_API size_t mizu_ix_put_str(unsigned char *dst, const void *s,
                              int32_t len);
MIZU_API size_t mizu_ix_put_bytes(unsigned char *dst, const void *data,
                                uint64_t count);
MIZU_API size_t mizu_ix_put_vec(unsigned char *dst, int wire_type,
                              const void *data, uint64_t count);
MIZU_API size_t mizu_ix_put_strv_begin(unsigned char *dst, uint64_t count);
MIZU_API size_t mizu_ix_put_strelt(unsigned char *dst, const void *s,
                                 int32_t len);
MIZU_API size_t mizu_ix_put_list_begin(unsigned char *dst, uint64_t count);
MIZU_API size_t mizu_ix_put_dict_begin(unsigned char *dst, uint64_t count);
MIZU_API size_t mizu_ix_put_key(unsigned char *dst, const void *s,
                              uint32_t len);
MIZU_API size_t mizu_ix_put_attr(unsigned char *dst);
MIZU_API size_t mizu_ix_put_err(unsigned char *dst, int has_index,
                              uint64_t index,
                              const void *type, uint32_t type_len,
                              const void *message, uint32_t message_len,
                              const void *detail, uint32_t detail_len);
MIZU_API size_t mizu_ix_put_task(unsigned char *dst, int target, int kind,
                               uint64_t ident);
MIZU_API int64_t mizu_ix_runner_gen_pack(uint32_t ordinal,
                                         uint32_t generation);
MIZU_API void mizu_ix_runner_gen_unpack(int64_t word, uint32_t *ordinal,
                                        uint32_t *generation);
MIZU_API size_t mizu_ix_put_ref(unsigned char *dst, const void *name,
                              uint32_t name_len);
MIZU_API size_t mizu_ix_write_err(unsigned char *dst, uint32_t inline_max,
                                  const void *type, size_t type_n,
                                  const void *msg, size_t msg_n,
                                  const void *detail, size_t detail_n,
                                  int has_index, uint64_t index);
#else










MIZU_EXT_INLINE int mizu_ix_utf8_valid(const void *s, size_t n) {
  return mizu_ext_ix_utf8_valid_impl(s, n);
}




MIZU_EXT_INLINE int mizu_ix_tag_of(int wire_type) {
  return mizu_ext_ix_tag_of_impl(wire_type);
}





MIZU_EXT_INLINE int mizu_ix_attr_reserved(const char *key, size_t len) {
  return mizu_ext_ix_attr_reserved_impl(key, len);
}
MIZU_EXT_INLINE size_t mizu_ix_put_header(unsigned char *dst) {
  return mizu_ext_ix_put_header_impl(dst);
}
MIZU_EXT_INLINE size_t mizu_ix_put_nil(unsigned char *dst) {
  return mizu_ext_ix_put_nil_impl(dst);
}

MIZU_EXT_INLINE size_t mizu_ix_put_lgl(unsigned char *dst, int value) {
  return mizu_ext_ix_put_lgl_impl(dst, value);
}
MIZU_EXT_INLINE size_t mizu_ix_put_int(unsigned char *dst, int64_t value) {
  return mizu_ext_ix_put_int_impl(dst, value);
}


MIZU_EXT_INLINE size_t mizu_ix_put_real(unsigned char *dst, double value) {
  return mizu_ext_ix_put_real_impl(dst, value);
}
MIZU_EXT_INLINE size_t mizu_ix_put_cplx(unsigned char *dst, double re,
                                      double im) {
  return mizu_ext_ix_put_cplx_impl(dst, re, im);
}

MIZU_EXT_INLINE size_t mizu_ix_put_str(unsigned char *dst, const void *s,
                                     int32_t len) {
  return mizu_ext_ix_put_str_impl(dst, s, len);
}
MIZU_EXT_INLINE size_t mizu_ix_put_bytes(unsigned char *dst,
                                       const void *data, uint64_t count) {
  return mizu_ext_ix_put_bytes_impl(dst, data, count);
}



MIZU_EXT_INLINE size_t mizu_ix_put_vec(unsigned char *dst, int wire_type,
                                     const void *data, uint64_t count) {
  return mizu_ext_ix_put_vec_impl(dst, wire_type, data, count);
}
MIZU_EXT_INLINE size_t mizu_ix_put_strv_begin(unsigned char *dst,
                                            uint64_t count) {
  return mizu_ext_ix_put_strv_begin_impl(dst, count);
}

MIZU_EXT_INLINE size_t mizu_ix_put_strelt(unsigned char *dst, const void *s,
                                        int32_t len) {
  return mizu_ext_ix_put_strelt_impl(dst, s, len);
}
MIZU_EXT_INLINE size_t mizu_ix_put_list_begin(unsigned char *dst,
                                            uint64_t count) {
  return mizu_ext_ix_put_list_begin_impl(dst, count);
}
MIZU_EXT_INLINE size_t mizu_ix_put_dict_begin(unsigned char *dst,
                                            uint64_t count) {
  return mizu_ext_ix_put_dict_begin_impl(dst, count);
}

MIZU_EXT_INLINE size_t mizu_ix_put_key(unsigned char *dst, const void *s,
                                     uint32_t len) {
  return mizu_ext_ix_put_key_impl(dst, s, len);
}
MIZU_EXT_INLINE size_t mizu_ix_put_attr(unsigned char *dst) {
  return mizu_ext_ix_put_attr_impl(dst);
}
MIZU_EXT_INLINE size_t mizu_ix_put_err(unsigned char *dst, int has_index,
                                     uint64_t index,
                                     const void *type, uint32_t type_len,
                                     const void *message,
                                     uint32_t message_len,
                                     const void *detail,
                                     uint32_t detail_len) {
  return mizu_ext_ix_put_err_impl(dst, has_index, index, type, type_len,
                                 message, message_len, detail, detail_len);
}


MIZU_EXT_INLINE size_t mizu_ix_put_task(unsigned char *dst, int target,
                                      int kind, uint64_t ident) {
  return mizu_ext_ix_put_task_impl(dst, target, kind, ident);
}

MIZU_EXT_INLINE int64_t mizu_ix_runner_gen_pack(uint32_t ordinal,
                                                uint32_t generation) {
  return mizu_ext_ix_runner_gen_pack_impl(ordinal, generation);
}
MIZU_EXT_INLINE void mizu_ix_runner_gen_unpack(int64_t word, uint32_t *ordinal,
                                               uint32_t *generation) {
  mizu_ext_ix_runner_gen_unpack_impl(word, ordinal, generation);
}

MIZU_EXT_INLINE size_t mizu_ix_put_ref(unsigned char *dst, const void *name,
                                     uint32_t name_len) {
  return mizu_ext_ix_put_ref_impl(dst, name, name_len);
}








MIZU_EXT_INLINE size_t mizu_ix_write_err(unsigned char *dst,
                                         uint32_t inline_max,
                                         const void *type, size_t type_n,
                                         const void *msg, size_t msg_n,
                                         const void *detail, size_t detail_n,
                                         int has_index, uint64_t index) {
  return mizu_ext_ix_write_err_impl(dst, inline_max, type, type_n, msg,
                                    msg_n, detail, detail_n, has_index,
                                    index);
}
#endif










#ifndef ARROW_C_DATA_INTERFACE
#define ARROW_C_DATA_INTERFACE
typedef struct ArrowSchema {
  const char *format;
  const char *name;
  const char *metadata;
  int64_t flags;
  int64_t n_children;
  struct ArrowSchema **children;
  struct ArrowSchema *dictionary;
  void (*release)(struct ArrowSchema *);
  void *private_data;
} ArrowSchema;

typedef struct ArrowArray {
  int64_t length;
  int64_t null_count;
  int64_t offset;
  int64_t n_buffers;
  int64_t n_children;
  const void **buffers;
  struct ArrowArray **children;
  struct ArrowArray *dictionary;
  void (*release)(struct ArrowArray *);
  void *private_data;
} ArrowArray;
#endif

#ifndef ARROW_C_STREAM_INTERFACE
#define ARROW_C_STREAM_INTERFACE
typedef struct ArrowArrayStream {
  int (*get_schema)(struct ArrowArrayStream *, struct ArrowSchema *out);
  int (*get_next)(struct ArrowArrayStream *, struct ArrowArray *out);
  const char *(*get_last_error)(struct ArrowArrayStream *);
  void (*release)(struct ArrowArrayStream *);
  void *private_data;
} ArrowArrayStream;
#endif

typedef enum mizu_arrow_str_form_e {
  MIZU_ARROW_STR_UTF8 = 1,
  MIZU_ARROW_STR_LARGE = 2,
  MIZU_ARROW_STR_VIEW = 3
} mizu_arrow_str_form;

MIZU_STATIC_ASSERT(MIZU_ARROW_STR_UTF8 == 1 && MIZU_ARROW_STR_LARGE == 2 &&
                   MIZU_ARROW_STR_VIEW == 3,
                   "Arrow string forms keep their accessor values");




MIZU_EXT_INLINE int mizu_ext_arrow_valid_impl(const ArrowArray *arr,
                                              int64_t k) {
  if (arr->null_count == 0 || arr->buffers[0] == NULL) return 1;
  int64_t i = arr->offset + k;
  const uint8_t *bm = (const uint8_t *) arr->buffers[0];
  return (bm[i >> 3] >> (i & 7)) & 1;
}

MIZU_EXT_INLINE int mizu_ext_arrow_str_at_impl(const ArrowArray *arr,
                                               int64_t k,
                                               mizu_arrow_str_form form,
                                               const uint8_t **ptr,
                                               int32_t *len) {
  if (!mizu_ext_arrow_valid_impl(arr, k)) return 0;
  int64_t i = arr->offset + k;
  if (form == MIZU_ARROW_STR_UTF8) {
    const uint8_t *offs = (const uint8_t *) arr->buffers[1];
    int32_t o0, o1;
    memcpy(&o0, offs + 4 * i, 4);
    memcpy(&o1, offs + 4 * (i + 1), 4);
    if (o0 < 0 || o1 < o0) return -1;
    *ptr = (const uint8_t *) arr->buffers[2] + o0;
    *len = o1 - o0;
  } else if (form == MIZU_ARROW_STR_LARGE) {
    const uint8_t *offs = (const uint8_t *) arr->buffers[1];
    int64_t o0, o1;
    memcpy(&o0, offs + 8 * i, 8);
    memcpy(&o1, offs + 8 * (i + 1), 8);
    if (o0 < 0 || o1 < o0 || o1 - o0 > INT32_MAX)
      return -1;
    *ptr = (const uint8_t *) arr->buffers[2] + o0;
    *len = (int32_t) (o1 - o0);
  } else {
    const uint8_t *vw = (const uint8_t *) arr->buffers[1] + i * 16;
    int32_t l;
    memcpy(&l, vw, 4);
    if (l < 0) return -1;
    if (l <= 12) {
      *ptr = vw + 4;
    } else {
      int32_t bi, off;
      memcpy(&bi, vw + 8, 4);
      memcpy(&off, vw + 12, 4);







      if (bi < 0 || off < 0 || 2 + (int64_t) bi >= arr->n_buffers)
        return -1;
      if (2 + bi < arr->n_buffers - 1) {
        const uint8_t *sizes =
          (const uint8_t *) arr->buffers[arr->n_buffers - 1];
        if (sizes != NULL) {
          int64_t sz;
          memcpy(&sz, sizes + 8 * (ptrdiff_t) bi, 8);
          if ((int64_t) off + l > sz) return -1;
        }
      }
      *ptr = (const uint8_t *) arr->buffers[2 + bi] + off;
    }
    *len = l;
  }
  return 1;
}

#ifdef MIZU_EXT_NO_INLINES
MIZU_API int mizu_arrow_valid(const ArrowArray *, int64_t k);
MIZU_API int mizu_arrow_str_at(const ArrowArray *, int64_t k,
                               mizu_arrow_str_form form,
                               const uint8_t **ptr, int32_t *len);
#else

MIZU_EXT_INLINE int mizu_arrow_valid(const ArrowArray *arr, int64_t k) {
  return mizu_ext_arrow_valid_impl(arr, k);
}










MIZU_EXT_INLINE int mizu_arrow_str_at(const ArrowArray *arr, int64_t k,
                                      mizu_arrow_str_form form,
                                      const uint8_t **ptr, int32_t *len) {
  return mizu_ext_arrow_str_at_impl(arr, k, form, ptr, len);
}
#endif


#define MIZU_ARROW_FLAG_DICTIONARY_ORDERED 1
#define MIZU_ARROW_FLAG_NULLABLE 2



MIZU_EXT_INLINE int mizu_arrow_dict_index(char format, int *width,
                                          int *is_signed) {
  *is_signed = format == 'c' || format == 's' || format == 'i' ||
               format == 'l';
  switch (format) {
  case 'c': case 'C': *width = 1; return 1;
  case 's': case 'S': *width = 2; return 1;
  case 'i': case 'I': *width = 4; return 1;
  case 'l': case 'L': *width = 8; return 1;
  default: *width = 0; *is_signed = 0; return 0;
  }
}



enum {
  MIZU_CVT_COPY = 0,
  MIZU_CVT_I8_INT,
  MIZU_CVT_I16_INT,
  MIZU_CVT_U16_INT,
  MIZU_CVT_U32_REAL,
  MIZU_CVT_U64_INT64,

  MIZU_CVT_F16_REAL,
  MIZU_CVT_F32_REAL,
  MIZU_CVT_BOOL8_LGL,
  MIZU_CVT_BIT_LGL,
  MIZU_CVT_C64_CPLX
};

typedef struct mizu_cvt_row_s {
  int wire;
  int cvt;
  uint8_t w_in;
  uint8_t w_out;
} mizu_cvt_row;




typedef struct mizu_arrow_warn_s {
  uint64_t n_range;
  uint64_t n_intmin;
  uint64_t n_int64;
} mizu_arrow_warn;



MIZU_API const mizu_cvt_row *mizu_cvt_for_arrow(const char *fmt);








MIZU_API void mizu_cvt_convert(uint8_t *dst, const uint8_t *src,
                               const uint8_t *valid, uint64_t off, size_t n,
                               const mizu_cvt_row *row,
                               mizu_arrow_warn *warn);






typedef struct mizu_arrow mizu_arrow;





typedef enum mizu_arrow_kind_e {
  MIZU_ARROW_CVT = 0,
  MIZU_ARROW_STR,
  MIZU_ARROW_DICT,
  MIZU_ARROW_DATE,
  MIZU_ARROW_TS,
  MIZU_ARROW_TD
} mizu_arrow_kind;

typedef struct mizu_arrow_col_s {
  mizu_arrow_kind kind;
  const mizu_cvt_row *row;
  mizu_arrow_str_form str_form;
  int u64_verbatim;

} mizu_arrow_col;
















MIZU_API mizu_status mizu_arrow_open(mizu_arrow **out,
                                     const ArrowSchema *schema,
                                     const ArrowArray *const *batches,
                                     size_t n_batches, uint32_t peer_caps);








MIZU_API mizu_status mizu_arrow_open_lazy(mizu_arrow **out,
                                          const ArrowSchema *schema,
                                          const ArrowArray *const *batches,
                                          size_t n_batches,
                                          uint32_t peer_caps);









MIZU_API mizu_status mizu_arrow_validate(mizu_arrow *);







MIZU_API size_t mizu_arrow_size_floor(const mizu_arrow *);





MIZU_API mizu_status mizu_arrow_open_vector(mizu_arrow **out,
                                            const ArrowSchema *schema,
                                            const ArrowArray *const *batches,
                                            size_t n_batches,
                                            uint32_t peer_caps);




MIZU_API void mizu_arrow_col_info(const mizu_arrow *, int64_t col,
                                  mizu_arrow_col *out);










MIZU_API size_t mizu_arrow_col_body(const mizu_arrow *, int64_t col,
                                    uint8_t *dst, mizu_arrow_warn *warn);






MIZU_API size_t mizu_arrow_col_blob(const mizu_arrow *, int64_t col,
                                    uint8_t *dst);







MIZU_API int64_t mizu_arrow_col_validity(const mizu_arrow *, int64_t col,
                                         uint8_t *dst);








MIZU_API int64_t mizu_arrow_col_utf8(const mizu_arrow *, int64_t col,
                                     int32_t *offs, uint8_t *data);










MIZU_API size_t mizu_arrow_write_ix_col(const mizu_arrow *, int64_t col,
                                        uint8_t *dst, size_t cap,
                                        mizu_arrow_warn *warn);














MIZU_API size_t mizu_arrow_write_ix(const mizu_arrow *, uint8_t *dst,
                                    size_t cap, mizu_arrow_warn *warn);









MIZU_API int mizu_arrow_remote(mizu_arrow *, int64_t col,
                               const char *ident, size_t ident_len,
                               void *ref_base, size_t ref_size,
                               int64_t ref_leaf);








MIZU_API void mizu_arrow_root_blob(mizu_arrow *, const void *blob,
                                   size_t len);




MIZU_API void mizu_arrow_tz(mizu_arrow *, int64_t col, const char *tz);




MIZU_API size_t mizu_arrow_size(mizu_arrow *);











MIZU_API void mizu_arrow_write(mizu_arrow *, void *base,
                               mizu_arrow_warn *warn);














MIZU_API mizu_status mizu_arrow_stage(mizu_handle *, mizu_arrow *,
                                      mizu_slot_hdr *hdr,
                                      unsigned char *payload,
                                      mizu_arrow_warn *warn);
MIZU_API void mizu_arrow_close(mizu_arrow *);





MIZU_API double mizu_now(void);
MIZU_API long mizu_self_pid(void);



MIZU_API void mizu_err_describe(mizu_errcat, const char **summary,
                              const char **hint);


MIZU_API void mizu_tune(void);

#ifdef __cplusplus
}
#endif

#endif
