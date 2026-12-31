/* mizu.h — the R-internal header: the R binding's declarations on top of the
   vendored libmizu core. The wire format and the core verbs live in
   vendor/libmizu/mizu.h (the authority); the binding-author surface (the seam,
   the stager services, the promoted parker/liveness/preamble internals) in
   vendor/libmizu/mizu_ext.h — never vendor/libmizu/internal.h directly,
   which only the vendored core TUs, view.c and init.c's explicitly opted-in
   private-constants table include.
   The view layer itself — the ALTREP consumer classes, the MIZH/MIZS/MIZL
   layout writer, and the exact-size serialize streams — is first-class
   here: view.h, view.c, serialize.c (mizu is its upstream; mori vendors it
   from this repo). Only R-coupled declarations live here. */

#ifndef MIZU_H
#define MIZU_H

#include "vendor/libmizu/mizu.h"
#include "vendor/libmizu/mizu_ext.h"
#include "mizu_assert.h"
#include "view.h"
#include <math.h>
#include <stdatomic.h>

/* R-version backports, one copy for the package's TUs (Writing R
   Extensions, "Moving into C API compliance"): ANY_ATTRIB(), the closure
   slot accessors, and R_mkClosure() joined the C API in R 4.5.0 (the
   constructor's single definition is map.c's); R_getAttributes() in
   R 4.6.0 (the named-list form — the fallback reads the pairlist, and
   every consumer handles both forms). view.c carries its own ANY_ATTRIB
   copy: mori vendors it without this header. */
#if R_VERSION < R_Version(4, 5, 0) && !defined(ANY_ATTRIB)
#define ANY_ATTRIB(x) (ATTRIB(x) != R_NilValue)
#endif
#if R_VERSION < R_Version(4, 5, 0)
#define R_ClosureFormals(x) FORMALS(x)
#define R_ClosureBody(x)    BODY(x)
#define R_ClosureEnv(x)     CLOENV(x)
SEXP R_mkClosure(SEXP formals, SEXP body, SEXP env);
#endif
#if R_VERSION < R_Version(4, 6, 0)
#define R_getAttributes(x) ATTRIB(x)
#endif

/* Wire-relevant numeric bounds as named constants: the largest integer a
   double represents exactly (2^53), the int64 magnitude bound (2^63), the
   uint64 ceiling as a double (2^64), and R's L'Ecuyer-CMRG kind word
   (.Random.seed's first element). */
#define MIZU_DBL_SAFE_INT 0x1p53
#define MIZU_DBL_I64      0x1p63
#define MIZU_DBL_U64      0x1p64
#define MIZU_RNG_CMRG_KIND 10407
#define MIZU_R_CHANNEL_SLOT_MIN 64u
#define MIZU_NOTIFY_QUANTUM_N 2048
#define MIZU_NOTIFY_SCAN_N 64
#define MIZU_R_ROLE_CHANNEL ((mizu_role) -1)

typedef enum mizu_run_outcome {
  MIZU_RUN_RETIRED = MIZU_STEP_RETIRED,
  MIZU_RUN_SHUTDOWN = MIZU_STEP_SHUTDOWN,
  MIZU_RUN_CONTINUE = 0,
  MIZU_RUN_FATAL = 1
} mizu_run_outcome;

#define MIZU_WORKER_STATE_N (MIZU_WK_REAPING + 1)
#define MIZU_SUBMITTER_STATE_N (MIZU_SUB_REAPING + 1)
#define MIZU_SLOT_STATE_N (MIZU_RS_LOST + 1)
#define MIZU_PARK_STATE_N (MIZU_WPK_WAKING + 1)

typedef enum mizu_submit_mode {
  SUBMIT_RAISE = 0,
  SUBMIT_TRY = 1
} mizu_submit_mode;

typedef enum mizu_spec_slot {
  MIZU_SPEC_CODE = 0,
  MIZU_SPEC_KIND = 1,
  MIZU_SPEC_POSITIONAL = 2,
  MIZU_SPEC_NAMED = 3,
  MIZU_SPEC_SIZE = 4
} mizu_spec_slot;

typedef enum mizu_collect_mode {
  COLLECT_RAISE = 0,
  COLLECT_BOX_OUTCOME = 1,
  COLLECT_BOX_ALL = 2
} mizu_collect_mode;

typedef enum mizu_exec_fail_mode {
  MIZU_EXEC_FAIL_NONE = 0,
  MIZU_EXEC_FAIL_DECODE = 1,
  MIZU_EXEC_FAIL_GONE = 2
} mizu_exec_fail_mode;

/* Gate-swept map geometry: the per-runner morsel target and constant grain. */
#define MIZU_MAP_MORSEL_CAP 256
#define MIZU_MAP_MORSELS_PER_RUNNER 256

// The R binding's per-handle context ----------------------------------------------

/* The zc view cache: name -> split-mapped (page 0 RW) consumer mapping,
   wrap-pinned. Unlike the SHM_RAW cache (core-side, mizu_open_cache), eviction
   only drops the reference — a live view keeps its mapping through its own
   chain, so a cache eviction must never unmap. */
typedef struct mizu_zc_cache_s {
  SEXP wraps;                       /* VECSXP(MIZU_OPEN_CACHE_MAX), prot-pinned */
  char names[MIZU_OPEN_CACHE_MAX][MIZU_NAME_MAX];
  uint8_t name_len[MIZU_OPEN_CACHE_MAX];
  uint64_t stamp[MIZU_OPEN_CACHE_MAX];
  uint64_t tick;
  uint64_t hits, misses;
} mizu_zc_cache;

typedef enum mizu_chan_prot_slot {
  MIZU_CHAN_PROT_ZOC = 0,
  MIZU_CHAN_PROT_PIN,
  MIZU_CHAN_PROT_DECLINE,
  MIZU_CHAN_PROT_NOTIFY,
  MIZU_CHAN_PROT_NOTIFY_WS,
  MIZU_CHAN_PROT_SIZE
} mizu_chan_prot_slot;

typedef enum mizu_pool_prot_slot {
  MIZU_POOL_PROT_EVAL = 0,
  MIZU_POOL_PROT_TRACE,
  MIZU_POOL_PROT_MAP,
  MIZU_POOL_PROT_ZOC,
  MIZU_POOL_PROT_PIN,
  MIZU_POOL_PROT_DECLINE,
  MIZU_POOL_PROT_NOTIFY,
  MIZU_POOL_PROT_NOTIFY_WS,
  MIZU_POOL_PROT_SIZE
} mizu_pool_prot_slot;

/* The channel/pool extptr's address and the binding ctx. The core handle
   (a mizu_channel or mizu_pool) is opaque; everything R-side rides here: the
   prot chain (GC-visible slots) and the zc view cache — keyed on SEXP views,
   so it cannot live in the R-free core. */
typedef struct mizu_r_handle_s {
  mizu_handle *core;         /* the core handle; NULL after destroy */
  SEXP prot;                /* the extptr's prot chain */
  SEXP xp;                  /* pool: weak back-ref to the own extptr, read by
                               the current-pool accessor; NULL on channels */
  long self_pid;            /* fork guard */
  mizu_role role;           /* pool role, MIZU_R_ROLE_CHANNEL on channels */
  mizu_exec_fail_mode exec_fail; /* pool, test-only: fail the next task-frame
                               decode (mizu_pool_exec_fail) */
  int pin_slot;             /* prot slot of the pin chain */
  int decline_slot;         /* prot slot of the decline record (a stashed
                               condition, R_NilValue when empty) */
  uint32_t pins_dead;       /* tombstoned pin cells awaiting splice */
  uint32_t pins_total;      /* pin chain length (live + dead) */
  uint32_t peer_lang;       /* channel: the peer's MIZU_LANG_* byte (0 unset).
                               Pool: the foreign-result policy, set from
                               the task stream's submitter identity around
                               one publish, 0 otherwise */
  uint32_t peer_caps;       /* channel: the peer's reader-capability mask
                               (pool: the submitter's, same discipline) */
  uint64_t worker_ident;    /* pool: the cached pool word (mizu_pool_worker_ident,
                               0 until a worker joins; re-read while 0) */
  SEXP err_cond;            /* channel: the peer shim's err-send condition
                               (mizu_channel_send_error); the stage hook
                               pointer-matches it and frames the err stream.
                               NULL when idle; set and cleared within the
                               send veneer, whose argument roots it. */
  SEXP spec;                /* pool submitter: the mizu_pool_submit_spec spec
                               under staging, pointer-matched by the stage
                               hook (the err_cond pattern). NULL when idle;
                               set and cleared within the submit veneer,
                               whose argument roots it. */
  uint32_t spec_kind;       /* MIZU_IX_TASK_RUNNER for a map runner, else 0 */
  uint64_t spec_ident;      /* the submitter identity stamped on the spec's
                               task stream (this build's word, or the submit
                               veneer's test-only trailing override) */
  int stopped;              /* pool controller: mizu_pool_stop released the
                               core handle, which stays allocated */
  uint32_t cancelled_tasks; /* pool: live task handles carrying the cancel
                               mark (gates the per-task mark read) */
  struct mizu_r_notify_s *notify;  /* the notify record (notify_r.c), NULL
                               until the first arm; teardown stops its watch
                               and drops its refs */
  mizu_zc_cache zoc;
} mizu_r_handle;

/* This build's identity word, the one binding fill (channel and pool).
   MIZU_CAP_MIZL_TSN deliberately absent: R lands ns counts as double
   seconds either way (ix_tsn_landing), so the bit would only cost the
   receive-side copy and the view. */
#define MIZU_R_IDENT \
  MIZU_IDENT(MIZU_LANG_R, MIZU_CAP_MIZS | MIZU_CAP_MIZL | MIZU_CAP_ATTRS | \
             MIZU_CAP_TASKREF | MIZU_CAP_MIZL_REF | MIZU_CAP_MIZL_U64V | \
             MIZU_CAP_LABELED | MIZU_CAP_ORDERED | MIZU_CAP_LABELED_STR | \
             MIZU_CAP_LABELED_FACTOR | MIZU_CAP_MIZT)

/* A same-language stage's own capability word (pymizu's precedent: a task
   frame is same-language by construction, so this build's caps is the
   real word). The pool Arrow gate's word (stage_r.c) and the codec frame
   tier's (codec.c) — both run same-language only. */
#define MIZU_R_CAPS MIZU_IDENT_CAPS(MIZU_R_IDENT)

/* The SHM_VEC floor gate: a payload past max(inline budget,
   MIZU_ZC_FLOOR) is a zero-copy candidate; at or under it the copy tiers
   win. */
static inline size_t mizu_zc_gate(uint32_t inline_max) {
  return (size_t) inline_max > MIZU_ZC_FLOOR ?
    (size_t) inline_max : MIZU_ZC_FLOOR;
}

/* The reader-language state (one predicted branch per stage): a foreign
   handle — a channel whose peer is not R, or the foreign result
   policy armed around a pool publish — stages through the interop paths;
   same-language handles run the private tiers. */
static inline int mizu_r_peer_foreign(const mizu_r_handle *rh) {
  return rh->peer_lang != MIZU_LANG_NONE && rh->peer_lang != MIZU_LANG_R;
}

static inline int mizu_ident_foreign(uint64_t ident) {
  return ident != 0 && MIZU_IDENT_LANG(ident) != MIZU_LANG_R;
}

static inline uint32_t mizu_r_runner_u32(SEXP x, const char *field) {
  if (!Rf_isNumeric(x) || XLENGTH(x) != 1)
    Rf_error("mizu: expected a length-1 numeric %s", field);
  const double value = Rf_asReal(x);
  if (!R_FINITE(value) || value != floor(value) || value < 0 ||
      value > (double) UINT32_MAX)
    Rf_error("mizu: expected a finite whole-number %s in 0..2^32-1", field);
  return (uint32_t) value;
}

static inline SEXP mizu_r_runner_validate(SEXP name, SEXP ordinal,
                                          SEXP generation, SEXP seed,
                                          uint32_t *ord_out,
                                          uint32_t *gen_out) {
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1 ||
      STRING_ELT(name, 0) == NA_STRING)
    Rf_error("mizu: expected a length-1 non-NA region name");
  const uint32_t ord = mizu_r_runner_u32(ordinal, "ordinal");
  const uint32_t gen = mizu_r_runner_u32(generation, "generation");
  if (ord_out != NULL) *ord_out = ord;
  if (gen_out != NULL) *gen_out = gen;
  if (seed == R_NilValue) return seed;
  if (!Rf_isNumeric(seed) || XLENGTH(seed) != 2)
    Rf_error("mizu: expected NULL or a numeric (seed, offset) pair");
  SEXP out = Rf_coerceVector(seed, REALSXP);
  const double *s = REAL(out);
  if (!R_FINITE(s[0]) || s[0] != floor(s[0]) ||
      !R_FINITE(s[1]) || s[1] != floor(s[1]) ||
      s[0] <= -MIZU_DBL_I64 || s[0] >= MIZU_DBL_I64 ||
      s[1] <= -MIZU_DBL_I64 || s[1] >= MIZU_DBL_I64)
    Rf_error("mizu: expected integral (seed, offset) elements within "
             "int64 range");
  return out;
}

/* Terminal-state sentinels (the channel/pool veneer), shared across the verb
   surface. */
extern SEXP mizu_sent_full, mizu_sent_timeout, mizu_sent_closed, mizu_sent_gone;

/* The evaluating worker's own pool extptr (stage_r.c): save/restored around
   each task eval by the exec hook and cleared by the pool finalizer —
   borrowed, never precious-listed; between tasks on a live worker the
   extptr is anchored by worker_main's handle. mizu_current_pool() reads
   it. */
extern SEXP mizu_curpool_xp;

/* The outermost executing task's submitter identity word (stage_r.c): 0
   for a private frame (reads as same-language), else the task stream's
   header word, set at decode before any field is read — the ERR-format and
   result-policy key (foreign = nonzero with a non-R language
   byte). Written only through the catching = 0 exec's identp, so a nested
   exec (help mode, a nested collect) never clobbers it; read by
   mizu_pool_run_outcome's ERR publish after the catching = 0 longjmp, for
   which it stays dangling exactly like mizu_curpool_xp. */
extern uint64_t mizu_curpool_ident;

// Bounded single-pass serialize (bounded.c) ---------------------------------------

size_t mizu_serialize_bounded(unsigned char *dst, size_t limit, SEXP object);
void mizu_persist_check(SEXP x);

// Compact codec (codec.c) ---------------------------------------------------------

/* Node types (low nibble of the tag byte). */
enum {
  SC_NIL = 0, SC_SYM, SC_LGL, SC_INT, SC_REAL, SC_CPLX, SC_RAW, SC_STR,
  SC_VEC, SC_EXPR, SC_LIST, SC_LANG, SC_MISSING, SC_UNBOUND, SC_CLOS,
  SC_S4, SC_NTYPES
};
/* Tag flags (high nibble). */
#define SC_TYPE_MASK 0x0f
#define SC_HASATTR 0x10
#define SC_HASTAG  0x20
#define SC_HASS4   0x40
#define SC_PRIM    0x80
/* The frame leaf (mizu_frame_tier): SC_HASTAG | SC_VEC, a byte the plain
   writer never produces (SC_HASTAG is emitted only on SC_LIST/SC_LANG
   chain nodes) and a stale reader loud-rejects through its flag
   validation. The reader dispatches on one full-byte compare ahead of the
   nibble mask. */
#define SC_FRAME (SC_HASTAG | SC_VEC)
#define SC_IX    (SC_HASTAG | SC_EXPR)
_Static_assert(SC_NTYPES <= SC_TYPE_MASK + 1,
               "codec node types fit the low tag nibble");
_Static_assert(SC_FRAME == 0x28 && SC_IX == 0x29 &&
               (SC_FRAME & SC_TYPE_MASK) == SC_VEC &&
               (SC_IX & SC_TYPE_MASK) == SC_EXPR &&
               (SC_FRAME & SC_TYPE_MASK) != SC_LIST &&
               (SC_FRAME & SC_TYPE_MASK) != SC_LANG &&
               (SC_IX & SC_TYPE_MASK) != SC_LIST &&
               (SC_IX & SC_TYPE_MASK) != SC_LANG,
               "frame leaves keep bytes the plain writer never emits");
/* Closure environment reference kinds (the byte after an SC_CLOS tag):
   global / base / empty by kind, a package namespace by name — the
   by-reference discipline of R's own serializer, the only environments
   a closure faithfully crosses with. */
enum { SC_ENV_GLOBAL = 0, SC_ENV_BASE, SC_ENV_EMPTY, SC_ENV_NS };

/* Recursion bound on both writer and reader: CAR / attribute / element
   nesting only (CDR chains iterate). Past it the writer falls back (a
   cyclic graph walks straight into the bound) and the reader errors (a
   valid stream never approaches it). */
#define MIZU_CODEC_MAXDEPTH 500
#define MIZU_FRAME_MAX_CAND 16            /* sizes the fold's candidate arrays */

/* The mizu-native binary framing for the hot-path payload subset. Streams are
   self-describing — the first byte is MIZU_CODEC_MAGIC where an R binary
   stream carries 'B', so readers dispatch on it and the slot header is
   untouched. The writer rejects ALTREP anywhere in the graph, so a codec
   stream carries no view identifier and needs no pin. */
size_t mizu_codec_write(unsigned char *dst, size_t limit, SEXP object);
SEXP mizu_codec_read(const unsigned char *buf, size_t len);
typedef struct mizu_codec_task_read_s {
  const unsigned char *p;
  const unsigned char *end;
} mizu_codec_task_read;
SEXP mizu_codec_read_task(const unsigned char *buf, size_t len,
                          mizu_codec_task_read *task);
SEXP mizu_codec_read_task_args(mizu_codec_task_read *task);
SEXP mizu_empty_args(void);
/* The frame-aware codec tier (codec.c), called from the two same-language
   codec sites after the plain pass declined: one past-gate ArrowTabular can
   cross as a frame leaf (the tag, a u8 length, the region name) — at most one
   per payload, its stream always INLINE (the core's single-checkout rule).
   Every other frameable table crosses as a pre-encoded 'I' value leaf. A tree
   it cannot carry takes the layout (mizu_zc_stage_tables) when tables says that
   one is a list element. 1 = staged; 0 = the caller's serialize fallback runs,
   which raises for any Arrow data left. */
int mizu_frame_tier(mizu_slot_hdr *hdr, unsigned char *payload,
                    uint32_t inline_max, SEXP x, mizu_handle *h,
                    mizu_r_handle *rh, uint32_t caps, int tables);

// Interchange codec (interop.c) ----------------------------------------------------

#define MIZU_INTEROP_ATOMIC_BUF_BYTES 4096
#define MIZU_INTEROP_DATE_SCAN_CHUNK 512
#define MIZU_INTEROP_SCAN_CHUNK 8192

/* The 'I' interchange stream (DESIGN.md's Interchange codec section), R
   half over the core's cursor/emitters: the writer runs on foreign
   handles only, where a decline (0) raises mizu_error_not_portable with
   the recorded path and reason; the reader builds over the core cursor.
   The attr qualification is the inline writer's gate and the
   layout blob's; the attr builder has a validating mode (the inline
   tag's whitelisted shapes) and an apply-as-is mode (the layout blob). */
typedef struct mizu_ix_decline_s {
  int decline;
  char path[128];
  char reason[160];
  char remedy[96];         /* empty when no one-line rewrite exists */
} mizu_ix_decline;

/* The attr qualification results: 0 not encodable; the whitelisted
   shapes; MIZU_IXQ_ENCODABLE an encodable attribute set outside the
   whitelist (the layout blob's R-peer answer — the inline writer,
   foreign-only, requires a whitelisted shape). */
typedef enum mizu_ixq {
  MIZU_IXQ_NONE = 0,
  MIZU_IXQ_FACTOR,
  MIZU_IXQ_FRAME,
  MIZU_IXQ_DIM,
  MIZU_IXQ_DATE,
  MIZU_IXQ_POSIXCT,
  MIZU_IXQ_DIFFTIME,
  MIZU_IXQ_ENCODABLE,
  MIZU_IXQ_NAMES,    /* attrs exactly {names} on an atomic non-character */
  MIZU_IXQ_DIMNAMES, /* {dim, dimnames[, class = "table"]} */
  MIZU_IXQ_FRAME_EXT, /* the extended frame: class suffix + extras */
  MIZU_IXQ_ORDERED,  /* a factor classed exactly c("ordered", "factor")
                        (MIZU_CAP_ORDERED) */
  MIZU_IXQ_STR_NAMES,    /* attrs exactly {names} on character */
  MIZU_IXQ_STR_DIM,      /* attrs exactly {dim} on character */
  MIZU_IXQ_STR_DIMNAMES, /* attrs exactly {dim, dimnames} on character */
  MIZU_IXQ_FACTOR_NAMED, /* a plain factor with names
                            (MIZU_CAP_LABELED_FACTOR) */
  MIZU_IXQ_ORDERED_NAMED /* an ordered factor with names (both bits) */
} mizu_ixq;

/* The capability bits a verdict needs: MIZU_CAP_ATTRS for the baseline
   shapes, plus the shape family's labeled bit, MIZU_CAP_ORDERED for an
   ordered factor and MIZU_CAP_LABELED_FACTOR for a named one (zc.c's
   foreign filters key on it so a gated shape never stages to a peer that
   cannot read it). */
uint32_t ix_q_caps(mizu_ixq q);

size_t mizu_interop_write(unsigned char *dst, size_t limit, SEXP x,
                          mizu_ix_decline *rec, uint32_t caps);
/* The in-hook forms (payload.c, stage_r.c): the caller's stage scope
   owns the verdict-cache generation — the public entries' arm would
   reseat it, splitting the size and write passes' shared verdicts. */
size_t mizu_interop_write_scoped(unsigned char *dst, size_t limit, SEXP x,
                                 mizu_ix_decline *rec, uint32_t caps);
SEXP mizu_interop_read(const unsigned char *buf, size_t len);
typedef enum mizu_ix_refs {
  IX_REFS_DECLINE = 0,
  IX_REFS_RESOLVE = 1,
  IX_REFS_MARKER = 2
} mizu_ix_refs;

/* The value reader's 0x13 mode: resolve to a view, decline, or preserve the
   identifier as a classed string (the conformance hook). */
SEXP mizu_interop_read_mode(const unsigned char *buf, size_t len,
                            mizu_ix_refs refs);
/* The err tag (0x11) framer: cond as the bounded top-level error value —
   truncated to fit inline_max by construction, so the caller stamps INLINE
   with the keeperless claim (the writer cannot fail). A mizu_error_remote
   keeps its origin fields; any other condition writes its most-specific
   class, raw message field, and call text. */
size_t mizu_interop_write_err(unsigned char *dst, uint32_t inline_max,
                              SEXP cond);
size_t mizu_interop_write_err_scoped(unsigned char *dst,
                                     uint32_t inline_max, SEXP cond);
mizu_ixq mizu_interop_attrs_qualify(SEXP x);
/* The per-stage attr-qualification verdict cache (interop.c): a cached
   verdict is consulted only under a live armed generation whose scope
   anchors the qualified trees — the stage hooks arm per invocation
   (stage_r.c's guard; per element loop under an opted-in batch verb),
   the off-hook writer entries arm unconditionally — and every arm is
   eager, so a raise-orphaned generation is replaced before the next
   consultation. */
void mizu_interop_stage_arm(void);
void mizu_interop_stage_disarm(void);
/* A saved cache scope (the live generation and its insert budget),
   pushed/popped around a converted-temporary re-stage inside a batch
   verb (arrow.c's decline re-entries), so the temporary's verdict keys
   die with it instead of riding the batch's generation. */
typedef struct {
  uint64_t gen;
  unsigned n;
} mizu_qc_scope;
void mizu_interop_stage_push(mizu_qc_scope *s);
void mizu_interop_stage_pop(const mizu_qc_scope *s);
/* The batch verbs' wide scope (stage_r.c's guard): begin arms one
   generation for the whole element loop; end voids it (the veneer's
   unwind cleanup covers the raise path — mizu_stage_batch_clean is the
   R_ExecWithCleanup arm). The temp pair scopes a converted-temporary
   re-stage within it. */
void mizu_stage_batch_begin(void);
void mizu_stage_batch_end(void);
void mizu_stage_batch_clean(void *ignored);
void mizu_stage_temp_begin(mizu_qc_scope *s);
void mizu_stage_temp_end(const mizu_qc_scope *s);
SEXP mizu_interop_attrs_build(SEXP value, SEXP attrs, int validate);
/* The dict-key rules on a names vector (non-NA, UTF-8-writable, unique
   after translation), and the foreign MIZS string gate (every element
   ASCII, CE_UTF8, or native that validates as UTF-8) — shared with the
   zero-copy filter in zc.c. */
int mizu_interop_names_ok(SEXP names);
int mizu_interop_strings_utf8(SEXP x, size_t *bytes);
typedef enum mizu_str1_result {
  MIZU_STR1_DECLINE = -1,
  MIZU_STR1_NO = 0,
  MIZU_STR1_STAGED = 1
} mizu_str1_result;

/* The foreign STR1: the top-level length-1 string tier, normalized to
   UTF-8 (latin1 translated, CE_BYTES declined with the record filled). */
mizu_str1_result mizu_interop_str1_foreign(mizu_slot_hdr *hdr,
                                           unsigned char *payload,
                                           uint32_t inline_max, SEXP x,
                                           mizu_ix_decline *rec);
/* The zc ref leaf's conservative reservation in a plan/count walk: the
   fresh region's name length is known only at the checkout, so the fit
   decision uses the bound and the actual write never exceeds it. */
#define MIZU_IX_ZC_RESERVE (2 + (MIZU_NAME_MAX - 1))
_Static_assert(MIZU_NAME_MAX - 1 <= MIZU_VIEW_REF_SPAN_MAX &&
               MIZU_IX_ZC_RESERVE == 2 + (MIZU_NAME_MAX - 1),
               "the zc reservation covers every region ref leaf");
/* The plan record, filled by mizu_interop_write_task's record mode:
   the first 16 SHM_VEC candidates in document order, each with its
   by-value subtree size (a recorded candidate's subtree walks with
   detection suppressed — the never-nest rule), and has_ref set when a
   ref leaf emitted. zc_size is the candidate's exact
   layout size from the candidacy probe: the write pass's region size,
   sparing a second eligibility evaluation. zc_plan carries the matching
   attribute sizes into the selected write. The selection is arithmetic:
   the first candidate with total - size[i] + MIZU_IX_ZC_RESERVE <=
   inline_max is the zc node — the record walk's total is the no_zc
   stream's, REF-able views emitting ref leaves in every mode. */
#define MIZU_IX_PLAN_MAX 16
typedef struct {
  SEXP cand[MIZU_IX_PLAN_MAX];
  size_t size[MIZU_IX_PLAN_MAX];
  size_t zc_size[MIZU_IX_PLAN_MAX];
  mizu_view_layout_plan zc_plan[MIZU_IX_PLAN_MAX];
  int ncand;
  int has_ref;
  size_t zc_ref_size;  /* the selected write's actual ref-leaf size */
} mizu_ix_plan;
int mizu_interop_spec_check(SEXP spec);
/* The task stream (0x12) writer: emits off the spec's components (code,
   positional, named) — two-pass, NULL dst sizes and qualifies (0 = a
   non-portable argument, the record filled). Refs are always on: a
   REF-qualifying view in the argument trees emits a ref leaf (0x13) and
   marks the region REFHELD. With h != NULL the selected zc_node stages
   one SHM_VEC checkout mid-write (the write pass only — the count walks
   size a conservative reservation); a mid-write checkout failure returns
   IXW_ABANDON, the caller re-running with no_zc = 1. inline_max is the zc
   floor gate. plan non-NULL runs the walk in record mode (zc_node
   R_NilValue): the optimistic write flips to count-only at the first
   candidate, the plan filled for the caller's arithmetic selection.
   zc_size is the plan-recorded layout size of zc_node (0 re-probes
   eligibility). A selected write may pass the plan back: candidate
   recording stays off and zc_ref_size returns the actual ref-leaf size,
   so the caller checks base + zc_ref_size == the returned stream length. */
typedef enum mizu_ixw_status {
  IXW_OK = 0,
  IXW_DECLINE = 1,
  IXW_ABANDON = 2
} mizu_ixw_status;

mizu_ixw_status mizu_interop_write_task(
  unsigned char *dst, size_t limit, SEXP spec, uint32_t target, uint64_t ident,
  mizu_ix_decline *rec, mizu_handle *h, uint32_t caps, uint32_t inline_max,
  SEXP zc_node, size_t zc_size, int no_zc, mizu_ix_plan *plan, size_t *out_n);
mizu_ixw_status mizu_interop_write_task_scoped(
  unsigned char *dst, size_t limit, SEXP spec, uint32_t target, uint64_t ident,
  mizu_ix_decline *rec, mizu_handle *h, uint32_t caps, uint32_t inline_max,
  SEXP zc_node, size_t zc_size, int no_zc, mizu_ix_plan *plan, size_t *out_n);
/* The exec-hook decode of a task stream: validates the header and the
   per-kind shape off the cursor, returns the submitter identity through
   ident_out ahead of every field read (so even a torn stream fails the
   task in the submitter's own format), and builds in place — name kind: a
   LANGSXP (the qualified name resolved); source kind: list(closure,
   positional args), the closure's body the parsed forms, the named
   arguments bound in its fresh frame under base (the positional ones ride
   its "..."). kind_out takes the kind byte. Raises the informative shape
   errors (the exec hook contains them). */
SEXP mizu_interop_exec_task(const unsigned char *buf, size_t len, SEXP base,
                            int *kind_out, uint64_t *ident_out);
/* The map descriptor's 'I' form: one stream, list[task, x | nil]
   — the f spec nested as a kind 0/1 task tag, the list-x a bare list (nil
   when the raw section carries it). Two-pass; 0 = decline. */
size_t mizu_interop_write_map_desc(unsigned char *dst, size_t limit,
                                   SEXP spec, SEXP x, uint32_t target,
                                   uint64_t ident, mizu_ix_decline *rec);
/* The kind-2 (runner) task stream: region name, the ordinal and generation
   packed in C as one i64 bit pattern (ordinal the high 32 bits, the morsel
   generation the low 32), the seed nil or the (seed, offset) i64v[2]. */
size_t mizu_interop_runner_size(SEXP name, SEXP seed);
size_t mizu_interop_write_runner(unsigned char *dst, size_t limit,
                                 SEXP name, uint32_t ordinal,
                                 uint32_t generation, SEXP seed,
                                 uint32_t target, uint64_t ident);
/* The exec-hook kind-2 decode: list(name, ordinal, generation, seed|NULL);
   the u32 fields land as exact R numeric scalars; the submitter identity
   returns through ident_out as the call kinds'. */
SEXP mizu_interop_exec_runner(const unsigned char *buf, size_t len,
                              uint64_t *ident_out);
/* The map descriptor read: list(kind, product, x|NULL) — name kind: the
   consed LANGSXP; source kind: list(closure, positional args), the
   closure's frame parented on base. */
SEXP mizu_interop_read_map_desc(const unsigned char *buf, size_t len,
                                SEXP base);

// Payload framing (payload.c) -----------------------------------------------------

void *mizu_vec_ptr(SEXP x);
void mizu_vec_sink(void *ctx, size_t i, void *obj);
/* The single raw gate: the wire type code (0 = ineligible) and byte length;
   class-only integer64 reports MIZU_TYPE_INT64. Callers apply their own size
   gate. */
int mizu_raw_type(SEXP x, size_t *out_len);
/* Wire type -> fresh vector: MIZU_TYPE_INT64 lands as bit64's layout, every
   other code is a SEXPTYPE. */
SEXP mizu_wire_alloc(int type, R_xlen_t n);
int mizu_str1_stage(mizu_slot_hdr *hdr, unsigned char *payload,
                    uint32_t inline_max, SEXP x);
/* Service-form spill checkouts, raising mizu_error_shm on create failure
   (the stager's raise-on-failure discipline). The zc form also clears the
   root layout's reserved band for its no-clear writer. */
mizu_shm *mizu_spill_get_raise(mizu_handle *h, size_t n);
mizu_shm *mizu_spill_get_zc_raise(mizu_handle *h, size_t n);
/* Commits a zc checkout, raising when R code run since the checkout re-entered
   a staging verb and released it. */
void mizu_stage_retain_zc_raise(mizu_handle *h, mizu_shm *shm);
/* The per-handle pin (stage_r.c): one cons cell pushed on the prot-anchored
   pin chain and registered as the core's opaque token via mizu_stage_pin;
   the drop hook tombstones the cell. The cons precedes mizu_stage_pin, so a
   failed allocation abandons the stage with nothing pinned. ctx is the
   stage hook's binding ctx (the mizu_r_handle). Cold: called
   only on the pinned tiers (which already pay the serialize pass). */
void mizu_r_pin(mizu_handle *h, mizu_r_handle *ctx, SEXP x) MIZU_COLD;
/* Serialized streams over the core's mizu_stage_bytes reservation. The
   writer must produce exactly n bytes; a short write or R longjmp publishes
   nothing and leaves the core checkout for the next operation's rollback.
   R_Serialize pins x only when its emit hook fired; a self-contained INLINE
   stream claims keeperless only after its complete write. */
void mizu_payload_stage_serialize(mizu_slot_hdr *hdr, unsigned char *payload,
                                  uint32_t inline_max, SEXP x, size_t n,
                                  mizu_handle *h, mizu_r_handle *ctx,
                                  int inline_ready);
/* A self-contained byte stream over INLINE / arena / SHM_RAW. The writer
   repeats the sizing pass into each destination and must return n. Inline
   claims keeperless; the out-of-line tiers retain no pin. */
typedef size_t (*mizu_payload_write_fn)(void *ctx, unsigned char *dst,
                                        size_t limit);
void mizu_payload_stage_bytes(mizu_slot_hdr *hdr, unsigned char *payload,
                              uint32_t inline_max, size_t n, mizu_handle *h,
                              mizu_payload_write_fn write, void *ctx);
void mizu_payload_stage_codec(mizu_slot_hdr *hdr, unsigned char *payload,
                              uint32_t inline_max, SEXP x, size_t n,
                              mizu_handle *h);
void mizu_payload_stage_interop(mizu_slot_hdr *hdr, unsigned char *payload,
                                uint32_t inline_max, SEXP x, size_t n,
                                mizu_handle *h, uint32_t caps);
/* The pool framing (no arena tier): REF, RAWVEC, STR1, INLINE, SHM_VEC, or
   SHM_RAW. ctx is the stage hook's binding ctx. */
void mizu_payload_stage(mizu_slot_hdr *hdr, unsigned char *payload,
                        uint32_t inline_max, SEXP x, mizu_handle *h,
                        mizu_r_handle *ctx);
/* Materialize an INLINE / RAWVEC / SHM_RAW payload, or wrap a SHM_VEC / REF
   payload as an ALTREP view. ctx carries the handle's open cache (via
   mizu_read_region) and the R-side view cache; a vanished out-of-line region
   sets ctx->gone and the read returns NULL. A foreign (Python) stream on a
   serialize tier: with consume_foreign (the channel), stash the interned
   decline condition on the handle and fail the read with MIZU_READ_CONSUME,
   so the slot is consumed before the veneer signals it; without it (the
   pool), raise in place. */
SEXP mizu_payload_read(const mizu_slot_hdr *hdr, uint32_t kind,
                       const unsigned char *payload, uint32_t inline_max,
                       mizu_read_ctx *ctx, int consume_foreign);
/* The one first-byte dispatch of the serialize tiers (the codec registry
   in DESIGN.md): 'I' the interchange stream, 'R' the compact codec, 'B' /
   'X' / 'A' R native streams, anything else ('P', pickle, or unlisted) the
   informative decline — consumed on the channel, raised in place on the
   pool. Covers the INLINE / ARENA / SHM_RAW read sites and the task
   decode (its tag check branches ahead of the 'I' case). */
SEXP mizu_stream_read(const unsigned char *buf, size_t len,
                      mizu_read_ctx *ctx, int consume_foreign);
/* The SHM_RAW spill of a task stream (a pool has no arena): the ordinary
   SHM_RAW retain, no keeperless claim. Refs stay on (a REF leaf
   needs no checkout) with no_zc forced — the fresh values cross by
   value. */
void mizu_payload_spill_task(mizu_slot_hdr *hdr, unsigned char *payload,
                             SEXP spec, uint32_t target, uint64_t ident,
                             size_t n, mizu_handle *h, uint32_t caps,
                             uint32_t inline_max);
/* Foreign-stream detection on the serialize tiers: pymizu's private streams
   open with 'P' or 'Q', and anything past their subsets rides pickle
   (MIZU_PYMIZU_PICKLE_MAGIC then a protocol byte >= 2). No R stream opens
   with either ('B'/'X'/'A' are ASCII, MIZU_CODEC_MAGIC is 'R'). Inline: it
   sits on the serialize-tier read dispatch of both read hooks. */
static inline int mizu_is_python_payload(const unsigned char *p, size_t n) {
  return n >= 1 &&
    (p[0] == MIZU_PYMIZU_CODEC_MAGIC || p[0] == MIZU_PYMIZU_BUNDLE_MAGIC ||
     (n >= 2 && p[0] == MIZU_PYMIZU_PICKLE_MAGIC && p[1] >= 2));
}

/* The interned foreign-payload decline condition (condition.c; preserved
   at load): the general decline record a consumed read failure hands the
   veneer through the handle's prot slot. */
extern SEXP mizu_decline_python;

/* The channel's foreign-payload decline: stash the interned condition on
   the handle's decline slot (SET_VECTOR_ELT, no allocation) and consume
   the slot — the recv veneer signals the record ahead of chan_raise, and
   the core records nothing for a consumed read. */
static inline void mizu_decline_foreign(mizu_read_ctx *ctx) {
  mizu_r_handle *rh = (mizu_r_handle *) ctx->binding_ctx;
  SET_VECTOR_ELT(rh->prot, rh->decline_slot, mizu_decline_python);
  ctx->flags |= MIZU_READ_CONSUME;
}

// Zero-copy payload tiers (zc.c) ---------------------------------------------------

#define MIZU_ZC_SUMS_MAX 128

/* The boundary-collection gate (zc.c): region bytes armed since the last
   boundary collection that trigger a minor gc at the pool task boundaries
   (the worker's exec entry, the submitter's collect entry). A view is
   ~100 B of R heap over MBs of shm, so R's own gc cadence never sees the
   pin pressure. The gate sizes the reclaim drip against the spill free
   list's 2-per-class cap: a firing hands back one or two regions per class
   (they rejoin the list); a bigger gate would burst past the cap, the
   excess destroyed at insert and re-created next task. The
   mizu.gc_boundary option overrides it once at package load (0 disables,
   returning loans to R's gc cadence). */
#define MIZU_R_GC_BYTES ((size_t) 8 << 20)

void mizu_zc_init(void);
/* The by-reference emission record: the mark list holds every view a
   by-reference emission marked REFHELD since the last reset — the stage's
   pin-and-no-keeperless signal (a payload carrying a reference must pin
   and cannot claim MIZU_AUX_F_KEEPERLESS). The list rides the precious
   root's MIZU_PRIV_ZC_MARKS slot. Reset at a stage's entry and again once
   a worker's outcome write has consumed it; read after it. */
void mizu_zc_ref_reset(void);
int mizu_zc_ref_fired(void);
/* The funnel every by-reference emission goes through: mark the view's
   region REFHELD and record it on the mark list. The REF tier, the
   serialize fallback's wire hooks, and the 'I' ref gate all call it. */
void mizu_zc_ref_mark(SEXP x);
/* The consumer split open (page 0 RW, the tail RO): registered as the view
   layer's embedder open hook, so the wire-resolve cache's mappings carry the
   same protection split as the prep path's, which calls it directly. */
mizu_shm *mizu_zc_open(const char *name);
/* The staged layout write into a zc checkout of total bytes; the size used. */
size_t mizu_zc_layout_write(mizu_shm *shm, size_t total, SEXP x, int foreign,
                            mizu_view_layout_plan *plan);
/* Stage x as SHM_VEC through the handle's services: the region checkout, the
   zc producer-loan retain (mizu_stage_retain_zc performs the refcount store),
   and the pin of x. ctx is the stage hook's binding ctx. foreign is the
   peer-language signal: the layout write builds the validity-bitmap
   section and aux carries the write's actual total (the size pass's
   reservation counts clean leaves' unspent bitmap bytes). */
void mizu_zc_stage(mizu_slot_hdr *hdr, unsigned char *payload, SEXP x,
                   size_t total, mizu_handle *h, mizu_r_handle *ctx,
                   int foreign, mizu_view_layout_plan *plan);
int mizu_zc_stage_same(mizu_slot_hdr *hdr, unsigned char *payload, SEXP x,
                       uint32_t inline_max, mizu_handle *h, mizu_r_handle *ctx,
                       uint32_t caps, int reap, int *tables);
/* The layout for a tree that holds Arrow data and that no copy tier takes: at
   any size, whatever its views and the churn verdict. pulled carries what an
   earlier tier has read off the Arrow streams, or is NULL. 0 = a node vetoes
   the layout, with nothing pulled here. */
struct mizu_arrow_leaves_s;
int mizu_zc_stage_tables(mizu_slot_hdr *hdr, unsigned char *payload, SEXP x,
                         mizu_handle *h, mizu_r_handle *ctx, uint32_t caps,
                         struct mizu_arrow_leaves_s *pulled);
SEXP mizu_zc_ref_id(SEXP x, uint32_t max_len, int foreign, uint32_t caps);
int mizu_zc_ref_stage(mizu_slot_hdr *hdr, unsigned char *payload,
                      uint32_t inline_max, SEXP x, int foreign, uint32_t caps);
/* The foreign-handle SHM_VEC gate: the baseline layouts (an
   attribute-free atomic — ALTREP admitted, the layout write copying
   through *_GET_REGION — or a class-only integer64) plus whatever the
   peer's capability mask advertises. A value past the floor outside the
   peer's set takes the interop writer instead. */
int mizu_zc_eligible_foreign(SEXP x, uint32_t inline_max, size_t *out_total,
                             uint32_t caps, mizu_view_layout_plan *plan);
SEXP mizu_zc_read(const mizu_slot_hdr *hdr, const unsigned char *payload,
                  int *gone, mizu_zc_cache *oc);
SEXP mizu_zc_ref_read(const unsigned char *payload, uint32_t len,
                      uint64_t aux, int *gone, mizu_zc_cache *oc);
SEXP mizu_zc_lookup_wrap(mizu_zc_cache *oc, const unsigned char *name,
                         uint32_t len);
void mizu_zc_cache_store(mizu_zc_cache *oc, const unsigned char *name,
                         uint32_t len, SEXP wrap);
/* The byte-gated minor collection at a pool task boundary: releases the
   views the finished task left behind while they are still in New space.
   Past MIZU_R_GC_BYTES of armed view bytes only — a task that wrapped
   nothing or only small views pays one load. The gate dedups a re-arm
   of a recently armed region (zc.c), so re-wrapping one region across
   many receives cannot fire it per verb. The idle sweep hook
   deliberately never collects: at idle the previous REF result is still
   retained, and a collection there would promote it to Old[0], slipping
   its release to the level-1 cadence (the generation trap). */
void mizu_zc_gc_boundary(void);
SEXP mizu_zc_view_check_call(SEXP x);
SEXP mizu_zc_refcount_call(SEXP x);
SEXP mizu_zc_armed_bytes_call(void);
SEXP mizu_zc_gc_boundary_set_call(SEXP bytes);

// Dense tensors (tensor_r.c) -------------------------------------------------------

#define MIZU_TENSOR_NO_CAP "a tensor, which the peer cannot read"

/* A mizu_tensor descriptor or a torch tensor. */
int mizu_tensor_check(SEXP x);
/* The rest read a descriptor's own state: the release record (NULL for
   anything else), and the keeper and fresh identifier of a region-backed one
   (R_NilValue for anything else). */
mizu_view_owned *mizu_tensor_owned(SEXP x);
SEXP mizu_tensor_keeper(SEXP x);
SEXP mizu_tensor_name(SEXP x);
/* Whether a descriptor is an element of a list region, whose identifier has a
   path that only a reader of the list layout can follow. */
int mizu_tensor_is_leaf(SEXP x);
/* A descriptor's home, 0 for anything else, and a REF slot's override of it:
   0 keeps the layout's. -1 for no such home, or a home on anything else. */
uint8_t mizu_tensor_home_get(SEXP x);
int mizu_tensor_home_set(SEXP x, uint8_t home);
/* Whether x can cross as a list or call-spec reference, which has no home
   field: a region-backed descriptor whose home is its region's own. */
int mizu_tensor_by_ref(SEXP x);
/* A fresh descriptor over a mapped region, or over a copy of stream bytes. */
SEXP mizu_tensor_wrap(const mizu_mizt_geom *geom, int32_t index, SEXP keeper);
SEXP mizu_tensor_from_wire(const unsigned char *layout, size_t size);
/* Raises on failure; everything it stages is retained on h. */
void mizu_tensor_stage_r(SEXP x, mizu_slot_hdr *hdr, unsigned char *payload,
                         uint32_t inline_max, mizu_handle *h,
                         mizu_r_handle *rh, uint32_t caps, int foreign);
/* The 'I' leaf: its exact size with *out R_alloc'd for the put, or 0 with the
   reason (and remedy, or NULL) it cannot cross. */
typedef struct mizu_tensor_src_s mizu_tensor_src;
size_t mizu_tensor_ix_size(SEXP x, mizu_tensor_src **out, const char **reason,
                           const char **remedy);
void mizu_tensor_ix_put(unsigned char *dst, const mizu_tensor_src *src);
/* The leaf hooks' state behind a layout plan's embedder pointer: the by-value
   tensors its size pass recorded, in the order the write pass takes them, and
   the tree's Arrow data (arrow.h), NULL when the tree is not staged for any. */
typedef struct {
  mizu_tensor_src *tensor_at, *tensor_last;
  struct mizu_arrow_leaves_s *tables;
} mizu_zc_leaves;
static inline mizu_zc_leaves *mizu_zc_leaves_of(
    const mizu_view_layout_plan *plan) {
  return plan != NULL ? (mizu_zc_leaves *) plan->embedder : NULL;
}
/* The bytes of the recorded tensors. */
size_t mizu_tensor_leaves_size(const mizu_zc_leaves *leaves);
/* The view layer's leaf hooks for a tensor. */
SEXP mizu_tensor_leaf_value(SEXP x);
int mizu_tensor_leaf_size(SEXP x, int foreign, mizu_view_layout_plan *plan,
                          size_t *size, int *remote);
void mizu_tensor_leaf_write(unsigned char *dst, size_t capacity, SEXP x,
                            mizu_view_layout_plan *plan,
                            mizu_view_leaf_entry *leaf);
SEXP mizu_tensor_leaf_element(int32_t tag, const mizu_mizl_entry *entry,
                              const unsigned char *base, size_t size,
                              int32_t index, SEXP keeper);
SEXP mizu_tensor_leaf_root(uint32_t magic, const unsigned char *base,
                           size_t size, SEXP keeper);
int mizu_tensor_leaf_describe(uint32_t magic, const unsigned char *base,
                              size_t size, int64_t *length);
SEXP mizu_tensor_info_call(SEXP x);
SEXP mizu_tensor_bytes_call(SEXP x);
SEXP mizu_tensor_export_call(SEXP x);
SEXP mizu_tensor_keep_call(SEXP out, SEXP x, SEXP alias);

// Classed error conditions (condition.c) -------------------------------------------

#ifndef R_PRINTF_FORMAT                        /* added in R 4.4.0 */
#define R_PRINTF_FORMAT(M, N)
#endif
NORET void mizu_stop(const char *subclass, const char *fmt, ...)
  R_PRINTF_FORMAT(2, 3);
NORET void mizu_stop_shm(double bytes, const char *fmt, ...)
  R_PRINTF_FORMAT(2, 3);
NORET void mizu_stop_python_payload(void) MIZU_COLD;
NORET void mizu_stop_not_portable(const char *path, const char *reason,
                                  const char *remedy) MIZU_COLD;
SEXP mizu_cond_python_payload(void);
NORET void mizu_cond_signal(SEXP cond);
SEXP mizu_cond_make(const char *subclass, const char *fmt, ...)
  R_PRINTF_FORMAT(2, 3);
void mizu_cond_preserve_index(SEXP cond);
SEXP mizu_cond_set_field(SEXP cond, const char *field, SEXP value);
SEXP mizu_cond_set_index(SEXP cond, int index);
SEXP mizu_caught(SEXP cond);
int mizu_caught_check(SEXP x);
SEXP mizu_caught_cond(const char *subclass, const char *fmt, ...)
  R_PRINTF_FORMAT(2, 3);
SEXP mizu_caught_died(int slot, double pid, const char *fmt, ...)
  R_PRINTF_FORMAT(3, 4);
SEXP mizu_condition_flatten(SEXP cond, size_t budget);

// The R binding's seam callbacks (stage_r.c) ---------------------------------------

/* Registered on every handle at create/attach/join. stage/read/exec are the
   tier dispatch, the materialize, and the task evaluator; check polls
   R_CheckUserInterrupt; drop tombstones the staged object's pin-chain cell
   (no allocation — finalizer-safe); sweep drops the pool worker's map cache
   at idle/depart. */
int mizu_r_stage_channel(void *obj, mizu_slot_hdr *hdr,
                         unsigned char *payload, uint32_t inline_max,
                         mizu_handle *h, void *ctx);
void *mizu_r_read_channel(const mizu_slot_hdr *hdr,
                          const unsigned char *payload, size_t limit,
                          mizu_read_ctx *ctx);
int mizu_r_stage_pool(void *obj, mizu_slot_hdr *hdr,
                      unsigned char *payload, uint32_t inline_max,
                      mizu_handle *h, void *ctx);
void *mizu_r_read_pool(const mizu_slot_hdr *hdr, const unsigned char *payload,
                       size_t limit, mizu_read_ctx *ctx);
/* The pool drain's batch collect (notify_r.c): while the anchor is set,
   mizu_r_read_pool pushes each product here — the single collect's product
   is unprotected by design ("the core's claim tail allocates nothing"),
   which a batch breaks: item i's value would sit bare while item i + 1's
   read allocates. Sized to the batch — one push per collected task. */
void mizu_r_batch_anchor_set(SEXP anchor);
void mizu_r_batch_anchor_push(SEXP v);
int mizu_r_exec_pool(const mizu_slot_hdr *hdr, const unsigned char *payload,
                     size_t limit, mizu_result_sink *sink, int catching,
                     mizu_read_ctx *ctx);
int mizu_r_publish_err(mizu_result_sink *sink, SEXP cond, uint64_t ident);
void mizu_r_trace(mizu_trace_event event, uint64_t task_id, void *ctx);
int mizu_r_check(void *ctx);
void mizu_r_drop(void *ctx, void *pin);
void mizu_r_sweep(void *ctx);

// The channel/pool veneer's shared helpers (verbs.c) -----------------------

/* Raise a create/attach/join failure off the core's thread-local slot. */
NORET void mizu_r_raise_tls(void) MIZU_COLD;
int mizu_r_pow2(uint64_t v);
/* The mizu namespace memo: the single writer of MIZU_PRIV_MIZU_NS.
   Caching sites guard on their own slots and call this. */
SEXP mizu_r_ns(void);
double mizu_r_size_arg(SEXP x, const char *what);
const char *mizu_r_suffix_arg(SEXP suffix_sexp);
uint64_t mizu_r_ident_override(SEXP ident_sexp, uint64_t dflt);
/* The seconds argument of every verb's timeout: NA (from NA input or any
   non-numeric coercion) rejected — the core maps it to an indefinite wait. */
double mizu_r_timeout_arg(SEXP timeout_sexp);
/* The handle unwrap: tag check, released check (peek returns NULL), fork
   guard. `what` ("channel" / "pool") composes the messages. */
mizu_r_handle *mizu_r_handle_peek(SEXP xp, SEXP tag, const char *what);
mizu_r_handle *mizu_r_handle_get(SEXP xp, SEXP tag, const char *what);
/* The recv/collect entry discipline of both veneer's wait verbs: the
   consumer-side boundary collection (dead received views release here
   instead of piling up as lent bytes the caller's own gc cadence cannot
   see), skipped inside a pool task — a collection there would only
   promote the task's live views; then the decline slot cleared, so the
   verb's read hook stashes a fresh caught condition there on MIZU_ERR. */
void mizu_r_recv_begin(mizu_r_handle *h);

// Pool collect helpers (verbs_pool.c) ----------------------------------------

/* A pool collect's MIZU_ERR as a classed condition VALUE (the settle
   boxing; the decline stash wins over the handle's recorded error).
   UNPROTECTED — PROTECT at the call site (nothing allocates between). */
SEXP mizu_r_pool_collect_cond(mizu_r_handle *h, mizu_pool *p);
int mizu_r_task_cancelled(const mizu_r_handle *h, SEXP xp);
#define MIZU_R_MSG_CANCELLED "mizu: task cancelled or pool stopped"

// Pool-signal unwrap (verbs_pool.c; map.c's runner reads the words) -------

mizu_pool_sig *mizu_pool_sig_get(SEXP xp);

// GC extptr wrappers (wrap.c) -------------------------------------------------------

mizu_shm *mizu_region(SEXP xp);
SEXP mizu_shm_wrap_producer(mizu_shm *shm);
SEXP mizu_shm_wrap_consumer(mizu_shm *shm);
SEXP mizu_shm_wrap_host(mizu_shm *shm);
mizu_shm *mizu_shm_unwrap(SEXP x);

// The private precious root ---------------------------------------------------------

/* The private precious root (init.c): the package's one entry on R's
   precious list beyond the read-only singletons and sentinels. Every
   mutable or cached package-level SEXP rides a slot here; the root's
   identity never changes (slot contents may — the zc mark list grows, the
   view cache wraps rotate). Preserved first at load and never released. */
enum {
  MIZU_PRIV_ZC_MARKS,          /* zc.c: REFHELD mark list (growable) */
  MIZU_PRIV_VIEW_WRAPS,        /* view.c: consumer-mapping cache wraps
                                  (borrowed there) */
  MIZU_PRIV_MIZU_NS,           /* the mizu namespace memo (mizu_r_ns) */
  MIZU_PRIV_FN_ARROW_NS,
  MIZU_PRIV_FN_ARROW_STREAM,
  MIZU_PRIV_FN_ARROW_TO_VALUE,
  MIZU_PRIV_FN_BATCHES_TO_VALUE,
  MIZU_PRIV_NANO_NS,           /* arrow.c: the nanoarrow namespace */
  MIZU_PRIV_FN_AS_STREAM,
  MIZU_PRIV_FN_ALLOC_SCHEMA,
  MIZU_PRIV_FN_ALLOC_ARRAY,
  MIZU_PRIV_RUNNER_NS,         /* stage_r.c: the mizu namespace (runner path) */
  MIZU_PRIV_FN_MAP_RUNNER,
  MIZU_PRIV_GC_MINOR,          /* zc.c: the cached .Internal(gc(FALSE, FALSE,
                                  FALSE)) of the boundary collection */
  MIZU_PRIV_FN_MAP_COLLECT,    /* verbs_pool.c: the map_collect_handle
                                  closure */
  MIZU_PRIV_MORSEL_VERDICTS,   /* map.c: interned abandon verdict labels */
  MIZU_PRIV_FN_TENSOR_META,    /* tensor_r.c: the torch upcalls */
  MIZU_PRIV_FN_TENSOR_FILL,
  MIZU_PRIV_FN_TENSOR_RAW,
  MIZU_PRIV_FN_TENSOR_SAME,
  MIZU_PRIV_MAX
};

extern SEXP mizu_precious;
static inline SEXP mizu_priv(int slot) {
  return VECTOR_ELT(mizu_precious, slot);
}
static inline void mizu_priv_set(int slot, SEXP x) {
  SET_VECTOR_ELT(mizu_precious, slot, x);
}

// init / fini hooks -----------------------------------------------------------------

typedef enum ntfy_mode {
  NTFY_TASK = 0,
  NTFY_ANY = 1,
  NTFY_ALL = 2,
  NTFY_MAP = 3
} ntfy_mode;

/* The notify bridge (notify_r.c): init installs its tags/symbols, and the
   handle teardown is called by the handle finalizers and the destroy/close
   veneers ahead of the core destroy. */
void mizu_notify_init(void);
void mizu_r_notify_teardown(mizu_r_handle *h);

void mizu_cond_init(void);
void mizu_wrap_init(void);
void mizu_payload_init(void);
void mizu_entity_init(void);
void mizu_live_init(void);
void mizu_channel_init(void);
void mizu_pool_init(void);
void mizu_map_init(void);
void mizu_zc_init(void);
void mizu_interop_init(void);
void mizu_tensor_init(void);

/* map.c's srcref strip, shared with the codec's closure and task writes. */
extern SEXP mizu_srcref_sym;
SEXP mizu_strip_srcref(SEXP f);
SEXP mizu_strip_lang(SEXP x);

// The .Call entry points (registered in init.c) ---------------------------------

/* init.c */
SEXP mizu_constants(void);
/* bounded.c */
SEXP mizu_bounded_call(SEXP, SEXP);
SEXP mizu_unserialize_call(SEXP);
/* codec.c */
SEXP mizu_codec_write_call(SEXP);
SEXP mizu_codec_read_call(SEXP);
SEXP mizu_codec_cycle_call(void);
#ifdef MIZU_TEST_HOOKS
SEXP mizu_codec_read_task_call(SEXP);
SEXP mizu_codec_read_task_alloc_call(SEXP);
void mizu_test_alloc_count_reset(void);
SEXP mizu_test_alloc_vector(SEXPTYPE, R_xlen_t);
SEXP mizu_test_cons(SEXP, SEXP);
SEXP mizu_test_lcons(SEXP, SEXP);
SEXP mizu_test_mk_closure(SEXP, SEXP, SEXP);
SEXP mizu_test_mk_char_len_ce(const char *, int, cetype_t);
SEXP mizu_test_alloc_s4_object(void);
SEXP mizu_test_set_attrib(SEXP, SEXP, SEXP);
SEXP mizu_test_classgets(SEXP, SEXP);
SEXP mizu_test_scalar_string(SEXP);
SEXP mizu_test_mk_string(const char *);
SEXP mizu_test_lang3(SEXP, SEXP, SEXP);
#endif
/* interop.c */
SEXP mizu_interop_write_call(SEXP);
SEXP mizu_interop_read_call(SEXP);
SEXP mizu_interop_write_err_call(SEXP, SEXP);
SEXP mizu_interop_write_task_call(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_interop_map_desc_call(SEXP, SEXP, SEXP);
SEXP mizu_interop_runner_call(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_interop_read_task_call(SEXP);
SEXP mizu_stream_read_call(SEXP);
/* wrap.c */
SEXP mizu_region_create(SEXP);
SEXP mizu_region_open(SEXP, SEXP);
SEXP mizu_region_name(SEXP);
SEXP mizu_region_size(SEXP);
SEXP mizu_peek(SEXP, SEXP, SEXP);
SEXP mizu_poke(SEXP, SEXP, SEXP);
SEXP mizu_prune_call(void);
/* preamble.c */
SEXP mizu_preamble_write_call(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_preamble_validate_call(SEXP);
/* entity.c */
SEXP mizu_park_call(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_unpark_call(SEXP, SEXP, SEXP);
SEXP mizu_epoch_call(SEXP, SEXP);
/* liveness.c */
SEXP mizu_live_open_call(SEXP);
SEXP mizu_live_try_call(SEXP);
SEXP mizu_live_close_call(SEXP);
SEXP mizu_live_dir_call(void);
SEXP mizu_death_watch_call(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_death_fired_call(SEXP);
SEXP mizu_death_stop_call(SEXP);
/* verbs_channel.c */
SEXP mizu_channel_create_call(SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_channel_suffix(SEXP);
SEXP mizu_channel_ready_wait_call(SEXP, SEXP);
SEXP mizu_channel_destroy_call(SEXP);
SEXP mizu_channel_attach_call(SEXP, SEXP);
SEXP mizu_channel_ready_set_call(SEXP, SEXP);
SEXP mizu_channel_send_call(SEXP, SEXP);
SEXP mizu_channel_send_error_call(SEXP, SEXP);
SEXP mizu_channel_send_batch_call(SEXP, SEXP);
SEXP mizu_channel_recv_call(SEXP, SEXP);
SEXP mizu_channel_recv_batch_call(SEXP, SEXP, SEXP);
SEXP mizu_channel_recv_notify(SEXP);
SEXP mizu_channel_recv_batch_notify(SEXP, SEXP);
SEXP mizu_channel_close_call(SEXP, SEXP);
SEXP mizu_channel_close_signal_call(SEXP);
SEXP mizu_channel_alive_call(SEXP);
SEXP mizu_channel_keep_out_call(SEXP);
SEXP mizu_channel_stat(SEXP);
SEXP mizu_sentinel_check(SEXP);
SEXP mizu_decline_check(SEXP);
SEXP mizu_now_call(void);
/* verbs_pool.c */
SEXP mizu_pool_create_call(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_suffix(SEXP);
SEXP mizu_pool_ready_wait_call(SEXP, SEXP, SEXP);
SEXP mizu_pool_destroy_call(SEXP);
SEXP mizu_pool_worker_join_call(SEXP, SEXP, SEXP);
SEXP mizu_pool_leave_call(SEXP);
SEXP mizu_pool_lame_duck_call(SEXP);
SEXP mizu_pool_retire_call(SEXP, SEXP);
SEXP mizu_pool_attach_call(SEXP);
SEXP mizu_pool_ident_call(SEXP);
SEXP mizu_pool_submit_spec(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_submit_call(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_submit_batch_call(SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_submit_expr(SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_submit_try(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_submit_map_runner(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_step_call(SEXP, SEXP);
SEXP mizu_pool_run(SEXP, SEXP);
SEXP mizu_pool_run_outcome(SEXP, SEXP);
SEXP mizu_pool_set_eval(SEXP);
SEXP mizu_current_pool_call(void);
SEXP mizu_pool_set_trace_call(SEXP, SEXP);
SEXP mizu_pool_deque_pull_call(SEXP, SEXP);
SEXP mizu_pool_exec_fail_call(SEXP, SEXP);
SEXP mizu_pool_dump_call(SEXP);
SEXP mizu_pool_collect_call(SEXP, SEXP);
SEXP mizu_pool_collect_try(SEXP, SEXP);
SEXP mizu_pool_collect_settle(SEXP);
SEXP mizu_pool_collect_any_call(SEXP, SEXP);
SEXP mizu_pool_collect_all_call(SEXP, SEXP);
SEXP mizu_pool_cancel_call(SEXP);
SEXP mizu_pool_task_state_call(SEXP);
SEXP mizu_pool_stop_call(SEXP, SEXP);
SEXP mizu_pool_info_call(SEXP);
SEXP mizu_pool_stats_call(SEXP);
SEXP mizu_pool_map_caps_call(SEXP);
SEXP mizu_pool_map_cache(SEXP);
SEXP mizu_pool_map_track(SEXP, SEXP);
SEXP mizu_pool_signals_call(SEXP);
SEXP mizu_pool_help_once_call(SEXP);
SEXP mizu_pool_zc_info(SEXP);
/* notify_r.c */
SEXP mizu_chan_notify_peek(SEXP);
SEXP mizu_chan_notify_set(SEXP, SEXP);
SEXP mizu_pool_notify_peek(SEXP);
SEXP mizu_pool_notify_set(SEXP, SEXP);
SEXP mizu_task_pool_call(SEXP);
SEXP mizu_chan_notify_arm_call(SEXP, SEXP);
SEXP mizu_chan_notify_disarm_call(SEXP);
SEXP mizu_pool_notify_enroll(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_pool_notify_scan(SEXP, SEXP);
SEXP mizu_pool_notify_remove(SEXP, SEXP);
SEXP mizu_pool_notify_find(SEXP);
SEXP mizu_pool_notify_count(SEXP);
SEXP mizu_pool_notify_flush(SEXP);
#ifdef MIZU_TEST_HOOKS
SEXP mizu_test_pool_notify_conflict_path(SEXP);
#endif
void mizu_r_notify_refuse(mizu_r_handle *h, const mizu_task *ts, size_t n);
#ifdef MIZU_TEST_HOOKS
void mizu_test_notify_post_announce(void);
SEXP mizu_test_notify_longjmp(SEXP);
void mizu_test_notify_endpoint_failure(void);
SEXP mizu_test_notify_endpoint_failure_set(SEXP);
SEXP mizu_test_pool_notify_state(SEXP);
#endif
/* map.c */
SEXP mizu_map_eligible(SEXP);
SEXP mizu_map_stage(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_stage_range(SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_open(SEXP, SEXP);
SEXP mizu_map_desc(SEXP);
SEXP mizu_map_is_template(SEXP);
SEXP mizu_map_n_morsels(SEXP);
SEXP mizu_map_slice(SEXP, SEXP, SEXP);
SEXP mizu_map_xslice(SEXP, SEXP, SEXP);
SEXP mizu_map_xlist_slice(SEXP, SEXP, SEXP);
SEXP mizu_map_write(SEXP, SEXP, SEXP);
SEXP mizu_map_gather(SEXP);
SEXP mizu_map_gather_into(SEXP, SEXP, SEXP);
SEXP mizu_map_gather_view(SEXP, SEXP, SEXP);
SEXP mizu_map_dim_call(SEXP, SEXP);
SEXP mizu_map_char_assemble(SEXP, SEXP);
SEXP mizu_map_splice(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_vsplice(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_splice_ix(SEXP, SEXP, SEXP);
SEXP mizu_map_lost(SEXP, SEXP);
SEXP mizu_map_next(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_batch(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP, SEXP,
                    SEXP, SEXP);
SEXP mizu_map_abandon(SEXP, SEXP);
SEXP mizu_map_cancel_set(SEXP);
SEXP mizu_map_close(SEXP);
void mizu_map_track(SEXP, void *);
void mizu_map_sweep(void *);
SEXP mizu_map_cancel_get(SEXP);
SEXP mizu_map_reset(SEXP);
SEXP mizu_map_swap_x(SEXP, SEXP);
SEXP mizu_map_swap_x_range(SEXP, SEXP, SEXP, SEXP);
SEXP mizu_map_info(SEXP);
SEXP mizu_map_claim_state(SEXP, SEXP);
int mizu_map_runners_done(SEXP wrap, mizu_pool *p, const uint64_t *words,
                          uint32_t n);
SEXP mizu_map_timeout_call(void);
#ifdef MIZU_TEST_HOOKS
SEXP mizu_test_map_gather(SEXP, SEXP, SEXP, SEXP, SEXP);
#endif
int mizu_map_view_locate(SEXP keeper, mizu_shm **region,
                         int64_t *off, int *type, int64_t *length,
                         const void **data, int **clean);
/* rng.c */
extern SEXP mizu_rs_sym;
SEXP mizu_map_rng_base(SEXP);
SEXP mizu_map_rng_seek(SEXP, SEXP);
SEXP mizu_map_rng_install(SEXP);
void mizu_map_rng_step(int *);
/* zc.c */
SEXP mizu_zc_view_name_call(SEXP);
SEXP mizu_view_align64_call(SEXP);
/* test_hooks.c */
#ifdef MIZU_TEST_HOOKS
SEXP mizu_test_view_walk_empty_path(SEXP);
SEXP mizu_test_view_path_entry_empty(SEXP);
SEXP mizu_view_create(SEXP);
SEXP mizu_test_serialize_write(SEXP, SEXP);
SEXP mizu_test_layout_write(SEXP, SEXP, SEXP);
SEXP mizu_test_layout_write_staged(SEXP, SEXP, SEXP);
SEXP mizu_test_layout_size(SEXP, SEXP);
SEXP mizu_test_write_bytes(SEXP);
SEXP mizu_test_view_fault(SEXP);
SEXP mizu_test_view_create(SEXP, SEXP);
SEXP mizu_test_weakref(SEXP, SEXP);
SEXP mizu_test_view_name(SEXP);
SEXP mizu_test_view_attrs_match(SEXP, SEXP);
SEXP mizu_test_view_table_state(SEXP);
SEXP mizu_test_view_persistent_name(SEXP, SEXP);
SEXP mizu_test_view_region_alive(SEXP);
SEXP mizu_test_view_geometry(void);
#ifndef _WIN32
SEXP mizu_test_mapping_hold(SEXP);
SEXP mizu_test_mapping_drop(void);
SEXP mizu_test_array_release_offthread(SEXP);
#endif
SEXP mizu_test_view_cache_anchor(SEXP);
SEXP mizu_test_nil_pin(SEXP);
SEXP mizu_test_batch_anchor(SEXP, SEXP);
enum {
  MIZU_TEST_INTEROP_DECLINE = 1,
  MIZU_TEST_INTEROP_OVERFLOW,
  MIZU_TEST_INTEROP_ABANDON,
  MIZU_TEST_INTEROP_SHORT_VALUE,
  MIZU_TEST_INTEROP_SHORT_TASK,
  MIZU_TEST_INTEROP_SHORT_MAP,
  MIZU_TEST_INTEROP_SHORT_RUNNER,
  MIZU_TEST_INTEROP_SHORT_ARROW,
  MIZU_TEST_INTEROP_LONGJMP_VALUE,
  MIZU_TEST_INTEROP_ERR_BUDGET,
  MIZU_TEST_INTEROP_STALE_RETAIN,
  MIZU_TEST_INTEROP_TENSOR_RW,
  MIZU_TEST_INTEROP_SITE_N
};
int mizu_test_interop_trigger(int);
void mizu_test_interop_short_rewrite(size_t *, int);
SEXP mizu_test_interop_fault(SEXP);
SEXP mizu_test_interop_hits(SEXP);
SEXP mizu_test_interop_exec_runner(SEXP);
SEXP mizu_test_interop_fill(SEXP, SEXP, SEXP);
SEXP mizu_test_interop_geometry(SEXP, SEXP);
SEXP mizu_test_interop_account(SEXP, SEXP);
extern int mizu_stage_bytes_test_fail;
int mizu_test_stage_bytes_overflow(void);
SEXP mizu_test_stage_bytes_fail(SEXP);
void mizu_test_cancel_result_now(mizu_result_sink *);
SEXP mizu_test_cancel_result(SEXP);
SEXP mizu_test_rk_fail(SEXP);
SEXP mizu_test_read_mutation(SEXP);
void mizu_test_read_kind_mutation(const mizu_slot_hdr *);
void mizu_test_read_len_mutation(const mizu_slot_hdr *);
#endif

#if defined(MIZU_INTERNAL_H) && !defined(MIZU_R_CORE_CONSTANTS)
#error "mizu binding sources must not include libmizu internal.h"
#endif

#endif /* MIZU_H */
