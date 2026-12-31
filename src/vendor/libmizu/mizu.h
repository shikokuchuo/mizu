





































































#ifndef MIZU_MIZU_H
#define MIZU_MIZU_H

#include <stddef.h>
#include <stdint.h>




#ifdef __cplusplus
#  include <atomic>
#  define MIZU_ATOMIC(T) std::atomic<T>
#  define MIZU_STATIC_ASSERT static_assert
extern "C" {
#else
#  include <stdatomic.h>
#  define MIZU_ATOMIC(T) _Atomic T
#  define MIZU_STATIC_ASSERT _Static_assert
#endif





#if defined(MIZU_SHARED)
#  if defined(_WIN32)
#    if defined(MIZU_BUILDING)
#      define MIZU_API __declspec(dllexport)
#    else
#      define MIZU_API __declspec(dllimport)
#    endif
#  else
#    define MIZU_API __attribute__((visibility("default")))
#  endif
#else
#  define MIZU_API
#endif

#define MIZU_VERSION_MAJOR 0
#define MIZU_VERSION_MINOR 2
#define MIZU_VERSION_PATCH 0


MIZU_API const char *mizu_version(void);







typedef enum mizu_status_e {
  MIZU_OK = 0,
  MIZU_FULL,
  MIZU_TIMEOUT,
  MIZU_CLOSED,
  MIZU_PEER_GONE,
  MIZU_ERR
} mizu_status;



typedef enum mizu_errcat_e {
  MIZU_ERRCAT_NONE = 0,
  MIZU_ERRCAT_NOSPACE,
  MIZU_ERRCAT_NOMEMORY,
  MIZU_ERRCAT_EXISTS,
  MIZU_ERRCAT_EXHAUSTED,
  MIZU_ERRCAT_STOPPED,
  MIZU_ERRCAT_STAGE,
  MIZU_ERRCAT_INTERRUPTED,
  MIZU_ERRCAT_OTHER,
  MIZU_ERRCAT_NOT_PORTABLE
} mizu_errcat;













MIZU_API mizu_errcat mizu_last_error_category(void);
MIZU_API const char *mizu_last_error_message(void);



typedef struct mizu_channel_s mizu_channel;
typedef struct mizu_pool_s mizu_pool;
typedef struct mizu_shm_s mizu_shm;



typedef struct mizu_binding_s mizu_binding;






#define MIZU_MAGIC        0x4D495A43u
#define MIZU_ABI_VERSION  2u

typedef struct mizu_preamble_s {
  uint32_t magic;
  uint32_t version;
  uint32_t cap;
  uint32_t slot;
  uint64_t host_pid;
  uint64_t arena_size;
  uint64_t drop_offset;

  uint64_t drop_size;
  uint64_t livedir_offset;
  uint64_t livedir_size;
} mizu_preamble;

MIZU_STATIC_ASSERT(sizeof(mizu_preamble) == 64, "mizu_preamble is the wire format");






#define MIZU_DROP_R       0x52u
#define MIZU_DROP_SOURCE  0x53u


#define MIZU_DROP_MAX     (UINT64_C(1) << 30)






#define MIZU_ENTITY_HOST  0
#define MIZU_ENTITY_PEER  1
#define MIZU_ENTITY_OFFSET(i)  ((size_t) 128 + 64 * (size_t) (i))
#define MIZU_FIXED_LAYOUT_SIZE ((size_t) 512)

#define MIZU_OFF_READY      ((size_t) 64)
#define MIZU_OFF_CLOSED     ((size_t) 68)
#define MIZU_CLOSED_HOST    1u
#define MIZU_CLOSED_PEER    2u
#define MIZU_CLOSED_BOTH    3u
#define MIZU_OFF_PEER_PID   ((size_t) 72)
#define MIZU_OFF_FLAGS      ((size_t) 80)
#define MIZU_FLAG_SPIN      1u

#define MIZU_ENTITY_EPOCH   0
#define MIZU_ENTITY_PARKED  4
#define MIZU_ENTITY_REG     8











#define MIZU_WAIT_PARKED  1u
#define MIZU_WAIT_NOTIFY  2u





#define MIZU_ENTITY_IDENT   16

typedef struct mizu_entity_s {
  MIZU_ATOMIC(uint32_t) epoch;
  MIZU_ATOMIC(uint32_t) parked;
  MIZU_ATOMIC(uint32_t) reg;
  uint32_t pad0;
  MIZU_ATOMIC(uint64_t) ident;
  uint8_t pad1[40];
} mizu_entity;

MIZU_STATIC_ASSERT(sizeof(mizu_entity) == 64,
                   "mizu_entity is the wire format");
MIZU_STATIC_ASSERT(offsetof(mizu_entity, epoch) == MIZU_ENTITY_EPOCH &&
                   offsetof(mizu_entity, parked) == MIZU_ENTITY_PARKED &&
                   offsetof(mizu_entity, reg) == MIZU_ENTITY_REG &&
                   offsetof(mizu_entity, ident) == MIZU_ENTITY_IDENT,
                   "entity words keep their wire offsets");
MIZU_STATIC_ASSERT(MIZU_OFF_READY == sizeof(mizu_preamble) &&
                   MIZU_OFF_CLOSED == 68 && MIZU_OFF_PEER_PID == 72 &&
                   MIZU_CLOSED_HOST == 1u && MIZU_CLOSED_PEER == 2u &&
                   MIZU_CLOSED_BOTH == (MIZU_CLOSED_HOST | MIZU_CLOSED_PEER) &&
                   MIZU_OFF_FLAGS == 80 &&
                   MIZU_OFF_FLAGS + sizeof(uint32_t) < MIZU_ENTITY_OFFSET(0),
                   "the rendezvous words stay on the line after the preamble");
#define MIZU_OFF_HP_TAIL    ((size_t) 256)
#define MIZU_OFF_PH_HEAD    ((size_t) 320)
#define MIZU_OFF_PH_TAIL    ((size_t) 384)
#define MIZU_OFF_HP_HEAD    ((size_t) 448)

MIZU_STATIC_ASSERT(MIZU_ENTITY_OFFSET(MIZU_ENTITY_HOST) == 128 &&
                   MIZU_ENTITY_OFFSET(MIZU_ENTITY_PEER) == 192 &&
                   MIZU_ENTITY_OFFSET(MIZU_ENTITY_PEER) + sizeof(mizu_entity) ==
                     MIZU_OFF_HP_TAIL,
                   "the fixed entity blocks precede the ring indices");
MIZU_STATIC_ASSERT(MIZU_OFF_HP_TAIL / 128 == MIZU_OFF_PH_HEAD / 128 &&
                   MIZU_OFF_PH_TAIL / 128 == MIZU_OFF_HP_HEAD / 128 &&
                   MIZU_OFF_HP_TAIL / 128 != MIZU_OFF_PH_TAIL / 128,
                   "ring indices pair by writer on a 128-byte span");
MIZU_STATIC_ASSERT(MIZU_OFF_HP_TAIL == 256 && MIZU_OFF_PH_HEAD == 320 &&
                   MIZU_OFF_PH_TAIL == 384 && MIZU_OFF_HP_HEAD == 448 &&
                   MIZU_OFF_HP_HEAD + 64 == MIZU_FIXED_LAYOUT_SIZE,
                   "the four ring index lines complete the fixed layout");





























typedef enum mizu_kind_e {
  MIZU_KIND_INLINE = 0,
  MIZU_KIND_ARENA = 1,
  MIZU_KIND_SHM_RAW = 2,
  MIZU_KIND_RAWVEC = 3,
  MIZU_KIND_SHM_VEC = 4,
  MIZU_KIND_REF = 5,
  MIZU_KIND_NIL = 6,
  MIZU_KIND_STR1 = 7,
  MIZU_KIND_RAWSPILL = 8
} mizu_kind;







#define MIZU_AUX_F_KEEPERLESS UINT64_C(1)

#define MIZU_STR1_NA UINT64_MAX






#define MIZU_CE_NATIVE 0u
#define MIZU_CE_UTF8   1u
#define MIZU_CE_LATIN1 2u
#define MIZU_CE_BYTES  3u

MIZU_STATIC_ASSERT(MIZU_CE_NATIVE == 0 && MIZU_CE_UTF8 == 1 &&
                   MIZU_CE_LATIN1 == 2 && MIZU_CE_BYTES == 3,
                   "string encoding marks are wire values");

typedef struct mizu_slot_hdr_s {
  uint32_t kind;
  uint32_t len;
  uint64_t aux;
} mizu_slot_hdr;

MIZU_STATIC_ASSERT(sizeof(mizu_slot_hdr) == 16, "mizu_slot_hdr is the wire format");
MIZU_STATIC_ASSERT(offsetof(mizu_slot_hdr, kind) == 0 &&
                   offsetof(mizu_slot_hdr, len) == 4 &&
                   offsetof(mizu_slot_hdr, aux) == 8,
                   "slot header fields keep their wire offsets");






typedef enum mizu_type_e {
  MIZU_TYPE_LGL = 10,
  MIZU_TYPE_INT = 13,
  MIZU_TYPE_REAL = 14,
  MIZU_TYPE_CPLX = 15,
  MIZU_TYPE_STR = 16,
  MIZU_TYPE_VEC = 19,
  MIZU_TYPE_RAW = 24,
  MIZU_TYPE_INT64 = 32,
  MIZU_TYPE_TENSOR = 34

} mizu_type;

MIZU_STATIC_ASSERT(MIZU_TYPE_STR == 16 && MIZU_TYPE_VEC == 19 &&
                   MIZU_TYPE_RAW == 24 && MIZU_TYPE_INT64 == 32 &&
                   MIZU_TYPE_TENSOR == 34,
                   "wire type tags keep their allocated values");




#define MIZU_NA_INT32      INT32_MIN
#define MIZU_NA_INT64      INT64_MIN
#define MIZU_NA_REAL_R_BITS 0x7FF00000000007A2ULL
#define MIZU_NA_REAL_BITS  0x7FF80000000007A2ULL

MIZU_STATIC_ASSERT(MIZU_NA_INT32 == INT32_MIN && MIZU_NA_INT64 == INT64_MIN &&
                   MIZU_NA_REAL_R_BITS == 0x7FF00000000007A2ULL &&
                   MIZU_NA_REAL_BITS == 0x7FF80000000007A2ULL,
                   "missing-value sentinels keep their wire bit patterns");
MIZU_STATIC_ASSERT(MIZU_NA_REAL_BITS ==
                     (MIZU_NA_REAL_R_BITS ^ (UINT64_C(1) << 51)),
                   "the NA_real_ twins differ only in the quiet bit");
MIZU_STATIC_ASSERT(
  ((MIZU_NA_REAL_R_BITS >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) MIZU_NA_REAL_R_BITS == 0x7A2u &&
  ((MIZU_NA_REAL_BITS >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) MIZU_NA_REAL_BITS == 0x7A2u &&
  ((UINT64_C(0x7FF8000000000001) >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) UINT64_C(0x7FF8000000000001) != 0x7A2u,
  "the independent NA predicate accepts both twins and rejects another NaN");


MIZU_API size_t mizu_type_elt_size(int type);







#define MIZU_ZC_REFCOUNT_OFF ((size_t) 24)
#define MIZU_ZC_FLAGS_OFF    ((size_t) 28)
#define MIZU_ZC_FLAG_REFHELD 1u















#define MIZU_HDR_FLAGS_OFF      ((size_t) 32)
#define MIZU_HDR_FLAG_S4        1u
#define MIZU_HDR_FLAG_MIZL_TABLE 2u
#define MIZU_HDR_FLAGS_ALL \
  (MIZU_HDR_FLAG_S4 | MIZU_HDR_FLAG_MIZL_TABLE)

















#define MIZU_HDR_VALID_OFF   ((size_t) 40)
#define MIZU_HDR_VALID_COUNT ((size_t) 48)
#define MIZU_VALID_ABSENT    0
#define MIZU_VALID_NA_FREE   (-1)








#define MIZU_MIZL_TABLE_OFF         ((size_t) 56)
#define MIZU_MIZL_TABLE_PREFIX_SIZE ((size_t) 8)




























#define MIZU_MIZL_S4        0x40000000
#define MIZU_MIZL_TAG_REMOTE 33
#define MIZU_REF_ID_MAX      255

MIZU_STATIC_ASSERT(MIZU_MIZL_TAG_REMOTE == 33 &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_LGL &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_INT &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_REAL &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_CPLX &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_STR &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_VEC &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_RAW &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_INT64 &&
                   MIZU_MIZL_TAG_REMOTE != MIZU_TYPE_TENSOR,
                   "the remote-leaf tag collides with no mizu_type");
MIZU_STATIC_ASSERT(MIZU_REF_ID_MAX == 255 && MIZU_REF_ID_MAX <= UINT8_MAX,
                   "a reference identifier length fits its u8 wire field");

#define MIZU_MAGIC_VEC    0x4D495A48u
#define MIZU_MAGIC_STR    0x4D495A53u
#define MIZU_MAGIC_LIST   0x4D495A4Cu








#define MIZU_MAGIC_TENSOR 0x4D495A54u
#define MIZU_HEADER_SIZE  64

MIZU_STATIC_ASSERT(MIZU_ZC_REFCOUNT_OFF == 24 && MIZU_ZC_FLAGS_OFF == 28 &&
                   MIZU_HDR_FLAGS_OFF == 32 && MIZU_HDR_VALID_OFF == 40 &&
                   MIZU_HDR_VALID_COUNT == 48 && MIZU_MIZL_TABLE_OFF == 56 &&
                   MIZU_MIZL_TABLE_PREFIX_SIZE == 8 &&
                   MIZU_HDR_FLAGS_ALL == 3u && MIZU_VALID_ABSENT == 0 &&
                   MIZU_VALID_NA_FREE == -1,
                   "the common layout header word map is fixed");
MIZU_STATIC_ASSERT(MIZU_ZC_REFCOUNT_OFF + 4 == MIZU_ZC_FLAGS_OFF &&
                   MIZU_ZC_FLAGS_OFF + 4 == MIZU_HDR_FLAGS_OFF &&
                   MIZU_HDR_FLAGS_OFF + 4 <= MIZU_HDR_VALID_OFF &&
                   MIZU_HDR_VALID_OFF + 8 == MIZU_HDR_VALID_COUNT &&
                   MIZU_HDR_VALID_COUNT + 8 == MIZU_MIZL_TABLE_OFF &&
                   MIZU_MIZL_TABLE_OFF + MIZU_MIZL_TABLE_PREFIX_SIZE ==
                     MIZU_HEADER_SIZE,
                   "the common header words fit the reserved band");

#define MIZU_NAME_MAX 30

MIZU_STATIC_ASSERT(MIZU_NAME_MAX <= UINT8_MAX,
                   "the region name length fits its wire-sized byte field");



#define MIZU_POOL_MAGIC  0x4D495A50u

#define MIZU_MAX_WORKERS 64

#define MIZU_MAX_SUBMITTERS 64

MIZU_STATIC_ASSERT(MIZU_MAX_WORKERS <= 64 && MIZU_MAX_SUBMITTERS <= 64,
                   "registry slots fit their one-bit-per-slot masks");

typedef struct mizu_pool_hdr_s {
  uint32_t magic;
  uint32_t version;
  uint32_t max_workers;
  uint32_t max_submitters;
  uint32_t inj_cap;
  uint32_t deque_cap;
  uint32_t result_slots;
  uint32_t slot;
  uint64_t owner_pid;
  uint64_t livedir_offset;
  uint64_t livedir_size;






  MIZU_ATOMIC(uint64_t) worker_ident;
} mizu_pool_hdr;

MIZU_STATIC_ASSERT(sizeof(mizu_pool_hdr) == 64, "mizu_pool_hdr is the wire format");






typedef struct mizu_wk_slot_s {
  MIZU_ATOMIC(int32_t)  status;
  int32_t          id;
  int64_t          pid;
  MIZU_ATOMIC(int32_t)  park_state;
  MIZU_ATOMIC(uint32_t) park_epoch;
  int64_t          deque_buf_off;
  int32_t          deque_cap;
  MIZU_ATOMIC(int32_t)  in_flight_rs;
  MIZU_ATOMIC(uint64_t) in_flight_seq;
  MIZU_ATOMIC(int64_t)  deque_bottom;
  MIZU_ATOMIC(int32_t)  retire;
  uint8_t          pad0[4];
  uint8_t          pad1[64];
  MIZU_ATOMIC(int64_t)  deque_top;


  uint64_t         live_dev;
  uint64_t         live_ino;
  MIZU_ATOMIC(uint64_t) stat_tasks;
  MIZU_ATOMIC(uint64_t) stat_steals;
  MIZU_ATOMIC(uint64_t) stat_inj;
  MIZU_ATOMIC(uint64_t) stat_parks;
  MIZU_ATOMIC(uint64_t) stat_helps;
  uint8_t          pad2[64];
} mizu_wk_slot;

MIZU_STATIC_ASSERT(sizeof(mizu_wk_slot) == 256, "mizu_wk_slot is the wire format");
MIZU_STATIC_ASSERT(offsetof(mizu_wk_slot, deque_buf_off) == 24 &&
                   offsetof(mizu_wk_slot, pad1) == 64 &&
                   offsetof(mizu_wk_slot, deque_top) == 128,
                   "worker words stay on their assigned 128-byte spans");




typedef struct mizu_sub_slot_s {
  MIZU_ATOMIC(int32_t)  status;
  MIZU_ATOMIC(uint32_t) park_epoch;
  int64_t          pid;




  uint32_t         rs_start;
  uint32_t         rs_count;
  uint64_t         live_dev;
  uint64_t         live_ino;
  MIZU_ATOMIC(uint64_t) stat_spills;
  MIZU_ATOMIC(uint64_t) stat_spill_reuse;
  MIZU_ATOMIC(uint32_t) notify;


  uint8_t          pad[68];
} mizu_sub_slot;

MIZU_STATIC_ASSERT(sizeof(mizu_sub_slot) == 128, "mizu_sub_slot is the wire format");






#define MIZU_WS_NOTIFY  (INT32_C(1) << 30)





















#define MIZU_RS_STATE_BITS 4
#define MIZU_RS_WK_BITS    7
#define MIZU_RS_STATE_MASK UINT64_C(0xF)
#define MIZU_RS_WK_SHIFT   MIZU_RS_STATE_BITS
#define MIZU_RS_WK_MASK    UINT64_C(0x7F)
#define MIZU_RS_SEQ_SHIFT  (MIZU_RS_WK_SHIFT + MIZU_RS_WK_BITS)

MIZU_STATIC_ASSERT(MIZU_RS_STATE_BITS == 4 && MIZU_RS_WK_BITS == 7 &&
                   MIZU_RS_STATE_MASK == UINT64_C(0xF) &&
                   MIZU_RS_WK_MASK == UINT64_C(0x7F) && MIZU_RS_SEQ_SHIFT == 11,
                   "the result-slot state-word fields keep their wire geometry");
MIZU_STATIC_ASSERT(MIZU_RS_STATE_MASK ==
                     (UINT64_C(1) << MIZU_RS_STATE_BITS) - 1 &&
                   MIZU_RS_WK_MASK == (UINT64_C(1) << MIZU_RS_WK_BITS) - 1 &&
                   MIZU_MAX_WORKERS + 1 <= (1u << MIZU_RS_WK_BITS),
                   "the claimant field holds every worker plus the none value");

typedef struct mizu_rs_hdr_s {
  MIZU_ATOMIC(uint64_t) state;

  MIZU_ATOMIC(int32_t)  waiter_slot;

  uint32_t         pad0;
  MIZU_ATOMIC(int64_t)  claimant_pid;

  mizu_slot_hdr     ph;
} mizu_rs_hdr;

MIZU_STATIC_ASSERT(sizeof(mizu_rs_hdr) == 40, "mizu_rs_hdr is the wire format");
MIZU_STATIC_ASSERT(offsetof(mizu_rs_hdr, state) == 0 &&
                   offsetof(mizu_rs_hdr, waiter_slot) == 8 &&
                   offsetof(mizu_rs_hdr, claimant_pid) == 16 &&
                   offsetof(mizu_rs_hdr, ph) == 24,
                   "result-slot fields keep their wire offsets");







typedef struct mizu_entry_hdr_s {
  uint64_t task_id;
  uint64_t rs_seq;
  uint32_t rs_index;
  uint16_t submitter_slot;
  uint16_t flags;
  mizu_slot_hdr ph;
} mizu_entry_hdr;

MIZU_STATIC_ASSERT(sizeof(mizu_entry_hdr) == 40, "mizu_entry_hdr is the wire format");
MIZU_STATIC_ASSERT(offsetof(mizu_entry_hdr, task_id) == 0 &&
                   offsetof(mizu_entry_hdr, rs_seq) == 8 &&
                   offsetof(mizu_entry_hdr, rs_index) == 16 &&
                   offsetof(mizu_entry_hdr, submitter_slot) == 20 &&
                   offsetof(mizu_entry_hdr, flags) == 22 &&
                   offsetof(mizu_entry_hdr, ph) == 24,
                   "entry fields keep their wire offsets");

#define MIZU_ENTRY_RUNNER 1u

typedef enum mizu_wk_status_e {
  MIZU_WK_FREE = 0,
  MIZU_WK_CLAIMING = 1,
  MIZU_WK_LIVE = 2,
  MIZU_WK_LEAVING = 3,
  MIZU_WK_REAPING = 4
} mizu_wk_status;
typedef enum mizu_sub_status_e {
  MIZU_SUB_FREE = 0,
  MIZU_SUB_LIVE = 1,
  MIZU_SUB_REAPING = 2
} mizu_sub_status;










typedef enum mizu_rs_status_e {
  MIZU_RS_FREE = 0,
  MIZU_RS_PENDING = 1,
  MIZU_RS_RUNNING = 2,
  MIZU_RS_OK = 3,
  MIZU_RS_ERR = 4,
  MIZU_RS_CANCEL = 5,
  MIZU_RS_DIED = 6,
  MIZU_RS_LOST = 7
} mizu_rs_status;
typedef enum mizu_park_state_e {
  MIZU_WPK_RUNNING = 0,
  MIZU_WPK_IDLE = 1,
  MIZU_WPK_PARKED = 2,
  MIZU_WPK_WAKING = 3
} mizu_park_state;

MIZU_STATIC_ASSERT(MIZU_RS_LOST <= MIZU_RS_STATE_MASK,
                   "every result state fits the state-word low nibble");





#define MIZU_INJ_META_SIZE     ((size_t) 256)
#define MIZU_INJ_TAIL_OFF      ((size_t) 0)
#define MIZU_INJ_HEAD_OFF      ((size_t) 128)
#define MIZU_TIER_SIZE         ((size_t) 256)
#define MIZU_TIER_READY_OFF    ((size_t) 0)
#define MIZU_TIER_FULL_OFF     ((size_t) 128)
#define MIZU_CTRL_SIZE         ((size_t) 384)
#define MIZU_CTRL_SHUTDOWN_OFF ((size_t) 0)
#define MIZU_CTRL_PARKED_OFF   ((size_t) 128)
#define MIZU_CTRL_HELP_OFF     ((size_t) 256)

MIZU_STATIC_ASSERT(MIZU_INJ_HEAD_OFF % 128 == 0 &&
                   MIZU_TIER_FULL_OFF % 128 == 0 &&
                   MIZU_CTRL_PARKED_OFF % 128 == 0 &&
                   MIZU_CTRL_HELP_OFF % 128 == 0,
                   "cross-writer words sit on distinct 128-byte spans");





























#define MIZU_OPEN_VIEW_NOCOUNT 1u
MIZU_API mizu_status mizu_shm_create(mizu_shm **out, size_t size);
MIZU_API mizu_status mizu_shm_open(mizu_shm **out, const char *name);
MIZU_API mizu_status mizu_shm_open_rw(mizu_shm **out, const char *name,
                                   int populate);
MIZU_API mizu_status mizu_shm_open_view(mizu_shm **out, const char *name);
MIZU_API mizu_status mizu_shm_open_view_flags(mizu_shm **out, const char *name,
                                           uint32_t flags);
MIZU_API mizu_status mizu_shm_view_rw(mizu_shm *);
MIZU_API void mizu_shm_retain(mizu_shm *);
MIZU_API void mizu_shm_close(mizu_shm *, int unlink);
MIZU_API void *mizu_shm_addr(mizu_shm *);
MIZU_API size_t mizu_shm_size(const mizu_shm *);
MIZU_API const char *mizu_shm_name(const mizu_shm *);









MIZU_API char **mizu_shm_reap(int *n);






MIZU_API void mizu_zc_ref(mizu_shm *);
MIZU_API void mizu_zc_unref(mizu_shm *);
MIZU_API uint32_t mizu_zc_refcount(const mizu_shm *);
MIZU_API uint32_t mizu_zc_flags(const mizu_shm *);
MIZU_API void mizu_zc_flag_refheld(mizu_shm *);











typedef struct mizu_channel_opts_s {
  uint32_t size;
  uint32_t capacity;
  uint32_t slot_size;
  uint64_t arena_size;
  uint32_t flags;
  const uint8_t *drop;
  uint64_t drop_size;
} mizu_channel_opts;

#define MIZU_CHANNEL_SPIN MIZU_FLAG_SPIN

MIZU_API void mizu_channel_opts_init(mizu_channel_opts *);







MIZU_API mizu_status mizu_channel_create(mizu_channel **out,
                                      const mizu_channel_opts *,
                                      const mizu_binding *);
MIZU_API mizu_status mizu_channel_token(const mizu_channel *,
                                     char *buf, size_t cap);
MIZU_API mizu_status mizu_channel_attach(mizu_channel **out, const char *token,
                                      const mizu_binding *);





MIZU_API void mizu_channel_drop(const mizu_channel *, const uint8_t **bytes,
                              uint64_t *n);
MIZU_API mizu_status mizu_channel_ready_set(mizu_channel *);
MIZU_API mizu_status mizu_channel_ready_wait(mizu_channel *, double timeout_ms);




















MIZU_API mizu_status mizu_channel_send(mizu_channel *, void *obj);
MIZU_API mizu_status mizu_channel_send_batch(mizu_channel *, void **objs,
                                          size_t n, size_t *accepted_out);
MIZU_API mizu_status mizu_channel_recv(mizu_channel *, void **obj_out,
                                    double timeout_ms);
MIZU_API mizu_status mizu_channel_recv_batch(mizu_channel *, void **objs,
                                          size_t cap, size_t *n_out,
                                          double timeout_ms);






typedef void (*mizu_obj_sink)(void *ctx, size_t i, void *obj);
MIZU_API mizu_status mizu_channel_recv_batch_fn(mizu_channel *, size_t cap,
                                             size_t *n_out, mizu_obj_sink,
                                             void *ctx, double timeout_ms);





















MIZU_API mizu_status mizu_channel_close(mizu_channel *, double timeout_ms);
MIZU_API mizu_status mizu_channel_close_signal(mizu_channel *);

MIZU_API int mizu_channel_alive(const mizu_channel *);







MIZU_API void mizu_channel_destroy(mizu_channel *);







MIZU_API void mizu_channel_abandon(mizu_channel *);





typedef struct mizu_channel_info_s {
  uint32_t size;
  const char *name;
  int32_t side;
  uint32_t capacity, slot_size;
  uint64_t arena_size, inline_max;
  int32_t spin, ready, closed;
  int64_t peer_pid;
  uint64_t tx_sent, tx_published, tx_consumed, rx_consumed, rx_published;
  uint64_t fl_entries, fl_hits;
  uint64_t open_hits, open_misses;
  uint64_t ledger_entries;
  uint64_t zc_open_hits, zc_open_misses;

  uint64_t notify_sends;

} mizu_channel_info;

MIZU_API mizu_status mizu_channel_info_get(const mizu_channel *,
                                        mizu_channel_info *out);



MIZU_API mizu_errcat mizu_channel_errcat(const mizu_channel *);
MIZU_API const char *mizu_channel_error(const mizu_channel *);





typedef struct mizu_pool_opts_s {
  uint32_t size;
  uint32_t max_workers;
  uint32_t max_submitters;
  uint32_t injection_cap;
  uint32_t per_worker_cap;
  uint32_t result_slots;

  uint32_t slot_size;
} mizu_pool_opts;

MIZU_API void mizu_pool_opts_init(mizu_pool_opts *);







typedef struct mizu_task_s {
  uint64_t word;
} mizu_task;

#define MIZU_TASK_SEQ_BITS 40
#define MIZU_TASK_RS_BITS (64 - MIZU_TASK_SEQ_BITS)
#define MIZU_TASK_SEQ_MAX ((UINT64_C(1) << MIZU_TASK_SEQ_BITS) - 1)
#define MIZU_RS_SLOTS_MAX (UINT32_C(1) << MIZU_TASK_RS_BITS)

MIZU_STATIC_ASSERT(sizeof(mizu_task) == 8 && MIZU_TASK_SEQ_BITS == 40 &&
                   MIZU_TASK_RS_BITS == 24 &&
                   MIZU_TASK_SEQ_BITS + MIZU_TASK_RS_BITS == 64 &&
                   MIZU_RS_SEQ_SHIFT + MIZU_TASK_SEQ_BITS <= 64 &&
                   MIZU_RS_SLOTS_MAX == (UINT32_C(1) << 24),
                   "task and result-slot sequence fields share their geometry");

static inline uint64_t mizu_task_seq(const mizu_task *t) {
  return t->word & MIZU_TASK_SEQ_MAX;
}
static inline uint32_t mizu_task_rs_index(const mizu_task *t) {
  return (uint32_t) (t->word >> MIZU_TASK_SEQ_BITS);
}
static inline mizu_task mizu_task_make(uint64_t seq, uint32_t rs_index) {
  mizu_task t;
  t.word = (seq & MIZU_TASK_SEQ_MAX) |
           ((uint64_t) rs_index << MIZU_TASK_SEQ_BITS);
  return t;
}



MIZU_API mizu_status mizu_pool_create(mizu_pool **out, const mizu_pool_opts *,
                                   const mizu_binding *);
MIZU_API mizu_status mizu_pool_token(const mizu_pool *, char *buf, size_t cap);
MIZU_API mizu_status mizu_pool_ready_wait(mizu_pool *, const uint32_t *slots,
                                       size_t n, double timeout_ms);
MIZU_API void mizu_pool_destroy(mizu_pool *);




MIZU_API void mizu_pool_abandon(mizu_pool *);




MIZU_API mizu_status mizu_pool_attach(mizu_pool **out, const char *token,
                                   const mizu_binding *);
















typedef enum mizu_worker_exit_e { MIZU_EXIT_SHUTDOWN = 0,
                                 MIZU_EXIT_OWNER_GONE,
                                 MIZU_EXIT_RETIRED,
                                 MIZU_EXIT_ERROR } mizu_worker_exit;

MIZU_API mizu_status mizu_pool_worker_join(mizu_pool **out, const char *token,
                                        uint32_t slot, const mizu_binding *);
MIZU_API mizu_worker_exit mizu_pool_worker_run(mizu_pool *);
MIZU_API int mizu_pool_lame_duck(mizu_pool *);
MIZU_API mizu_status mizu_pool_leave(mizu_pool *);




MIZU_API mizu_status mizu_pool_retire(mizu_pool *, uint32_t slot);








typedef enum mizu_step_result_e { MIZU_STEP_IDLE = 0, MIZU_STEP_TASK = 1,
                                 MIZU_STEP_SHUTDOWN = -1,
                                 MIZU_STEP_RETIRED = -2 } mizu_step_result;
MIZU_API int mizu_pool_step(mizu_pool *, double timeout_ms);













MIZU_API mizu_status mizu_pool_submit(mizu_pool *, void *task_obj,
                                   mizu_task *out, double timeout_ms);
MIZU_API mizu_status mizu_pool_submit_batch(mizu_pool *, void **objs, size_t n,
                                         mizu_task *out, size_t *n_out,
                                         double timeout_ms);





typedef void *(*mizu_obj_supply)(void *ctx, size_t i);
MIZU_API mizu_status mizu_pool_submit_batch_fn(mizu_pool *, mizu_obj_supply,
                                            void *ctx, size_t n,
                                            mizu_task *out, size_t *n_out,
                                            double timeout_ms);






























MIZU_API mizu_status mizu_pool_collect(mizu_pool *, const mizu_task *,
                                    void **value_out, double timeout_ms);
MIZU_API mizu_status mizu_pool_collect_any(mizu_pool *, const mizu_task *,
                                        size_t n, size_t *index_out,
                                        void **value_out, double timeout_ms);
MIZU_API mizu_status mizu_pool_collect_all(mizu_pool *, const mizu_task *,
                                        size_t n, void **values_out,
                                        size_t *err_index_out,
                                        size_t *consumed_out,
                                        double timeout_ms);






MIZU_API mizu_status mizu_pool_collect_all_fn(mizu_pool *, const mizu_task *,
                                           size_t n, mizu_obj_sink,
                                           void *ctx,
                                           size_t *err_index_out,
                                           size_t *consumed_out,
                                           double timeout_ms);






typedef enum mizu_trace_event_e { MIZU_TRACE_SUBMIT = 0, MIZU_TRACE_START,
                                 MIZU_TRACE_DONE, MIZU_TRACE_ERROR,
                                 MIZU_TRACE_DROP,
                                 MIZU_TRACE_REHOME } mizu_trace_event;
typedef void (*mizu_trace_fn)(mizu_trace_event event, uint64_t task_id,
                             void *ctx);
MIZU_API mizu_status mizu_pool_set_trace(mizu_pool *, mizu_trace_fn, void *ctx);














MIZU_API int mizu_pool_cancel(mizu_pool *, const mizu_task *);






MIZU_API int mizu_pool_task_release(mizu_pool *, const mizu_task *);



MIZU_API int mizu_pool_task_state(mizu_pool *, const mizu_task *);







MIZU_API mizu_status mizu_pool_stop(mizu_pool *, double timeout_ms);









typedef struct mizu_pool_info_s {
  uint32_t size;
  const char *name;
  int32_t role;
  uint32_t max_workers, max_submitters, injection_cap, result_slots,
           slot_size;
  uint32_t n_workers, n_submitters;
  uint8_t worker_state[MIZU_MAX_WORKERS];
  uint8_t sub_state[MIZU_MAX_SUBMITTERS];
  int64_t deque_depth[MIZU_MAX_WORKERS];
  uint64_t parked_mask;
  uint32_t tasks_by_state[8];
  uint32_t inj_queued[MIZU_MAX_SUBMITTERS];
  int32_t shutdown;
} mizu_pool_info;

MIZU_STATIC_ASSERT(MIZU_RS_LOST <
                     sizeof(((mizu_pool_info *) 0)->tasks_by_state) /
                     sizeof(((mizu_pool_info *) 0)->tasks_by_state[0]),
                   "every result state has an occupancy counter");

typedef enum mizu_role_e { MIZU_ROLE_CONTROLLER = 0, MIZU_ROLE_WORKER,
                          MIZU_ROLE_SUBMITTER } mizu_role;

typedef struct mizu_worker_stat_s {
  int32_t status, park_state;
  int64_t pid;
  uint64_t tasks, steals, injections, parks, helps;
  int64_t deque_top, deque_bottom;
  int32_t in_flight_rs;
} mizu_worker_stat;

typedef struct mizu_sub_stat_s {
  int32_t status;
  int64_t pid;
  uint32_t rs_start, rs_count;
  uint64_t injected, claimed;
  uint64_t spills, spill_reuse;
  int32_t ready;
  int32_t full_waiter;
} mizu_sub_stat;

typedef struct mizu_pool_dump_s {
  uint32_t size;
  mizu_pool_info info;
  uint32_t n_workers;
  mizu_worker_stat workers[MIZU_MAX_WORKERS];
  uint32_t n_submitters;
  mizu_sub_stat submitters[MIZU_MAX_SUBMITTERS];
  uint64_t fl_entries, fl_bytes, fl_hits;
  uint64_t open_hits, open_misses;
  uint64_t collect_parks;
  uint64_t ledger_entries;
  int32_t help_wanted;
  uint64_t notify_sends;

} mizu_pool_dump;


typedef struct mizu_rs_row_s {
  uint32_t slot;
  int32_t status;
  uint64_t sequence;
  int32_t worker_slot;
  int32_t waiter_slot;
} mizu_rs_row;

MIZU_API mizu_status mizu_pool_info_get(const mizu_pool *,
                                     mizu_pool_info *out);
MIZU_API mizu_status mizu_pool_dump_get(const mizu_pool *, mizu_pool_dump *out);




MIZU_API mizu_status mizu_pool_tasks_get(const mizu_pool *, mizu_rs_row *out,
                                      uint32_t cap, uint32_t *n_out);

MIZU_API mizu_errcat mizu_pool_errcat(const mizu_pool *);
MIZU_API const char *mizu_pool_error(const mizu_pool *);

#ifdef __cplusplus
}
#endif

#endif
