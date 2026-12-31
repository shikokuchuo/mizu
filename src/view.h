#ifndef MIZU_VIEW_H
#define MIZU_VIEW_H

#include <Rversion.h>
#include <Rinternals.h>
#include <R_ext/Altrep.h>
#include <string.h>

#include "vendor/libmizu/mizu_ext.h"

// Identifier grammar constants ------------------------------------------------

#define MIZU_VIEW_MAX_PATH        64                /* max indices in a path */
#define MIZU_VIEW_IDENTIFIER_MAX  1024              /* parser input length cap */
#define MIZU_VIEW_FORMAT_BUFLEN   1024              /* formatter stack buffer */
#define MIZU_VIEW_REF_SPAN_MAX    255               /* tag-33 span, per the
                                                       readers and the core's
                                                       identifier grammar */
_Static_assert(MIZU_NAME_MAX + 2 + 11 * MIZU_VIEW_MAX_PATH <
               MIZU_VIEW_FORMAT_BUFLEN,
               "the longest formatted path fits its stack buffer");
_Static_assert(MIZU_VIEW_FORMAT_BUFLEN <= MIZU_VIEW_IDENTIFIER_MAX,
               "every formatted identifier fits the parser's input cap");

/* External-pointer tag strings (installed once at init). */
#define MIZU_VIEW_TAG_SHM   "mizu_view_shm"
#define MIZU_VIEW_TAG_HOST  "mizu_view_host"
#define MIZU_VIEW_TAG_OWNED "mizu_view_owned"
#define MIZU_VIEW_TAG_ROOT  "mizu_view_root"

/* Region header flags word at byte offset 32 of the 64-byte header —
   bytes [24-31] remain embedder cross-process state, [40-55] are the
   MIZH / MIZL validity pair (a foreign write sets it), the rest of
   [36-63] reserved. Bit 0 records the S4 object bit, which the layouts
   otherwise cannot carry. */
#define MIZU_VIEW_FLAGS_OFF 32
#define MIZU_VIEW_FLAG_S4 0x1u

/* S4 flag riding an MIZL directory entry's sexptype: SEXPTYPEs are small
   positive values, so bit 30 is free. Set at write, masked off at read. */
#define MIZU_VIEW_ELEM_S4 0x40000000

/* int64 wire tag: outside SEXPTYPE space. The core's MIZU_TYPE_INT64 — the
   vendored unit cannot name the enum constant (mori carries no mizu_type_e);
   the embedder _Static_asserts the pin. */
#define MIZU_VIEW_TYPE_INT64 32

/* Remote-leaf wire tag on an MIZL directory entry: the column lives in
   another region and crosses by reference — the data span is the view
   layer's identifier string, and length / attrs_size / the validity claim
   describe the referenced column as resolved (the vendored core's tag-33
   checks; DESIGN.md's remote-leaf rules). Outside SEXPTYPE space. */
#define MIZU_VIEW_TAG_REF 33

#define MIZU_VIEW_INDEX_NONE (-1)
#define MIZU_VIEW_DBL_EXACT_MAX 9007199254740992ULL

// Types -----------------------------------------------------------------------

typedef struct mizu_view_buf_s {
  unsigned char *buf;
  size_t len;
  size_t cur;
} mizu_view_buf;

/* Embedder release callback, fired exactly once per view — at COW
   materialization or at the view finalizer, whichever comes first. Embedded
   as the first member of every owned-metadata struct below, so the shared
   finalizer recovers it from any extptr addr (a struct pointer, suitably
   converted, points to its initial member). ALTLIST views fire at the
   finalizer only: extracted element views keep referencing the region, so a
   list is never fully detached before the whole view tree is finalized. */
typedef void (*mizu_view_release_fn)(void *);

typedef struct mizu_view_root_ctx_s {
  const unsigned char *stream;
  size_t size;
  int state;
  size_t decodes;
  SEXP holder;
} mizu_view_root_ctx;

typedef struct mizu_view_owned_s {
  mizu_view_release_fn release;
  void *release_arg;
  mizu_view_root_ctx *root_ctx;
} mizu_view_owned;

typedef struct mizu_view_vec_s {
  mizu_view_owned owned;
  const void *data;
  R_xlen_t length;
  int32_t index;   /* MIZU_VIEW_INDEX_NONE = standalone, else ALTLIST element */
  int32_t diverged;  /* the cached mizu_view_shm_name verdict, or unknown */
} mizu_view_vec;

/* A writable pointer request cannot tell a read from a write: it leaves
   the verdict unknown, and the next identifier request compares. */
#define MIZU_VIEW_DIVERGED_UNKNOWN (-1)

typedef struct mizu_view_list_s {
  mizu_view_owned owned;
  unsigned char *base;       /* points to child MIZL start */
  int64_t region_size;       /* bounds all reads within this region */
  int32_t n_elements;
  int32_t index;             /* MIZU_VIEW_INDEX_NONE = root, else sub-list */
  uint8_t detached;          /* data2 is the value, no longer a read cache */
} mizu_view_list;

_Static_assert(offsetof(mizu_view_vec, owned) == 0 &&
               offsetof(mizu_view_list, owned) == 0,
               "owned view metadata starts with its release record");

// serialize.c -----------------------------------------------------------------

size_t mizu_view_serialize_count(SEXP object);
typedef struct {
  SEXP key;
  size_t index;
} mizu_view_shared_ref_entry;
typedef struct {
  mizu_view_shared_ref_entry *entries;
  size_t cap, used, span, count_calls, write_calls;
  SEXP root;
  int reject, table;
} mizu_view_shared_refs;
size_t mizu_view_serialize_count_shared(SEXP object,
                                        mizu_view_shared_refs *refs);
SEXP mizu_view_shared_ref_seal(mizu_view_shared_refs *refs);
size_t mizu_view_serialize_into(unsigned char *dst, size_t capacity,
                                SEXP object);
size_t mizu_view_serialize_into_shared(unsigned char *dst, size_t capacity,
                                       SEXP object, mizu_view_shared_refs *refs);
SEXP mizu_view_unserialize_from(unsigned char *src, size_t size);
SEXP mizu_view_unserialize_shared(unsigned char *src, size_t size,
                                  mizu_view_root_ctx *root_ctx);
SEXP mizu_view_shared_read_name(SEXP name, mizu_view_root_ctx *root_ctx);

#ifdef MIZU_TEST_HOOKS
#define MIZU_TEST_VIEW_SHORT_SERIALIZE 1
#define MIZU_TEST_VIEW_SHORT_STRINGS   2
#define MIZU_TEST_VIEW_SHORT_INTEROP   3
#define MIZU_TEST_VIEW_FAIL_WRITE      4
#define MIZU_TEST_VIEW_FAIL_WRAP       5
#define MIZU_TEST_VIEW_FAIL_RESULT     6
int mizu_test_view_mode(void);
void mizu_test_view_created(const mizu_shm *shm);
#endif

static inline size_t mizu_view_sizeof_elt(int type) {
  switch (type) {
  case REALSXP:  return sizeof(double);
  case INTSXP:   return sizeof(int);
  case LGLSXP:   return sizeof(int);
  case RAWSXP:   return 1;
  case CPLXSXP:  return sizeof(Rcomplex);
  case MIZU_VIEW_TYPE_INT64: return sizeof(int64_t);  /* int64 bit patterns */
  default:       return 0;
  }
}

/* R's S4 data-part wrapper is an ALTREP that forwards every data method
   to the wrapped vector (data1): directly readable, no compression, no
   keeper chain. Recognize it by that shape — a non-ALTREP data1 of the
   same type whose data pointer the wrapper shares. Anything else foreign
   (a lazy ALTREP, a materialized compact sequence, an extptr-data1 view)
   is rejected: the layout write would materialize it or forfeit its
   compact wire form. R >= 4.6.1 patched / 4.7.0 (svn r90309): the
   wrapper's data-pointer request consolidates a shared data part in
   place (duplicate + swap into data1), so take the wrapper's pointer
   first, then re-read data1. */
static inline int mizu_view_altrep_readable(SEXP x) {
  SEXP inner = R_altrep_data1(x);
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *px = DATAPTR_OR_NULL(x);
  if (px == NULL) return 0;
  inner = R_altrep_data1(x);   /* re-read: the pointer request may swap it */
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *pi = DATAPTR_OR_NULL(inner);
  return pi != NULL && pi == px;
}

/* The core owns the [32-35] format-word check: a set bit the reader does
   not know rejects the region as corrupt or newer. */
static inline int mizu_view_flags_known(const unsigned char *base) {
  return mizu_ext_flags_known(base);
}

// view.c ----------------------------------------------------------------------

const void *mizu_view_data_ro(SEXP x);

/* mori-vendor: strip begin altrep-fini-comment */
/* The embedder roots a fresh NIL-filled VECSXP(MIZU_VIEW_CACHE_MAX) for the
   session and hands it over; the layer borrows it (no preserve). */
/* mori-vendor: strip end altrep-fini-comment */
void mizu_view_altrep_init(DllInfo *dll, SEXP cache_wraps);

/* bit64-compatible int64: the class singleton (constructed and preserved in
   mizu_view_altrep_init; its interned CHARSXP doubles as the probe's
   comparator) and the class-only gate — a REALSXP whose entire attribute
   set is class = "integer64". */
extern SEXP mizu_view_int64_class;
/* mori-vendor: strip begin strict-int64-decl */
int mizu_view_is_int64(SEXP x);
/* mori-vendor: strip end strict-int64-decl */
int mizu_view_is_int64_any(SEXP x);

static inline int mizu_view_root_type(SEXP x) {
  int type = TYPEOF(x);
  if (type == LISTSXP) return VECSXP;
  return mizu_view_is_int64_any(x) ? MIZU_VIEW_TYPE_INT64 : type;
}

/* SHM extptr finalizers, defined alongside the wrap constructors that
   register them: mizu_view_shm_finalizer drops one hold on this side's mapping only;
   mizu_view_host_finalizer releases the SHM name/handle via
   mizu_shm_host_release. */
void mizu_view_shm_finalizer(SEXP ptr);
void mizu_view_host_finalizer(SEXP ptr);

/* Wrap constructors: the returned view's data1 pins `keeper` through its
   protected slot; release/release_arg ride the owned metadata and fire
   once (materialize or finalizer). Internal callers pass NULL, NULL. */
SEXP mizu_view_vec_wrap(const void *data, R_xlen_t length, int sexptype,
                   SEXP keeper, mizu_view_release_fn release, void *release_arg);
SEXP mizu_view_str_wrap(const unsigned char *region_base, R_xlen_t n,
                   int64_t data_size, SEXP keeper,
                   mizu_view_release_fn release, void *release_arg);
SEXP mizu_view_list_wrap(unsigned char *base, int64_t region_size, int32_t index,
                    SEXP keeper, mizu_view_release_fn release, void *release_arg);
/* The one attrs-blob restore: returns the possibly-converted result — the
   embedder read hook may substitute the value (a landing conversion), so
   callers reassign. */
SEXP mizu_view_restore_attrs(SEXP result, unsigned char *buf, size_t size,
                             mizu_view_root_ctx *root_ctx);

/* The wrap tail every region root wrap shares: restore the header's attrs
   blob when present (the restore PROTECTs — the result may be a
   substituted value), the S4 flag applied last in both branches. Returns
   the possibly-converted view. */
SEXP mizu_view_restore_tail(SEXP view, unsigned char *blob, size_t attrs_size,
                            const unsigned char *base,
                            mizu_view_root_ctx *root_ctx);

/* Layout oracle and writer for embedder-managed regions: the size pass
   walks the tree and returns 0 for anything the layout writer must not
   take: an ALTREP node is rejected unless it is a view (rides the
   wire hooks) or mizu_view_altrep_readable (R's S4 data-part wrappers
   qualify; a compact 1:1e8 would materialize through DATAPTR_RO at
   write). The write emits at most capacity bytes, raises before any
   out-of-capacity contiguous write, and zeroes header reserved bytes.
   foreign: the cross-language staging mode — the oracle admits ALTREP
   atomic nodes (the write copies them through *_GET_REGION, never
   expanding the sender's vector) and the write builds the
   validity-bitmap section (mizu.h's [40-47]/[48-55] header words) fused
   after each atomic node's copy, returning the actual bytes used. */
/* mori-vendor: strip begin layout-wrapper-decls */
size_t mizu_view_layout_size(SEXP x, int foreign);
size_t mizu_view_layout_write(unsigned char *base, size_t capacity, SEXP x,
                              int foreign);
/* mori-vendor: strip end layout-wrapper-decls */
/* mori-vendor: strip begin size-sums-decl */
/* The size pass with the string leaves pre-measured: sums carries every
   STRSXP leaf's body size (the mizu_view_string_data_size the pass would
   compute) in the tree's pre-order, letting an eligibility walk that
   already visited the leaves retire this pass's string walks. One sum is
   consumed per string leaf; a count that runs out or has leftovers is a
   recording bug — the return is 0, indistinguishable from a veto, so the
   caller simply falls back to mizu_view_layout_size. The walk's own
   business (attrs blobs, serialized leaves, the validity reserve) is
   unchanged. */
size_t mizu_view_layout_size_sums(SEXP x, int foreign, const size_t *sums,
                                  size_t nsums);
/* mori-vendor: strip end size-sums-decl */

typedef struct {
  size_t size;
  int interop;
} mizu_view_attr_size;
typedef struct {
  mizu_view_attr_size *v;
  size_t n, cap, at;
  SEXP root;
  mizu_view_shared_refs refs;
  size_t table_offset, table_size;
  /* mori-vendor: strip begin leaf-plan-fields */
  int leaf_tree;     /* set by the embedder: the tree holds one of its leaves, so
                        a lazy ALTREP leaf is serialized, not a veto */
  void *embedder;    /* its leaf hooks' own state, kept by a reset */
  /* mori-vendor: strip end leaf-plan-fields */
} mizu_view_layout_plan;

static inline void mizu_view_layout_plan_reset(mizu_view_layout_plan *plan) {
  SEXP root = plan->root != NULL ? plan->root : R_NilValue;
  *plan = (mizu_view_layout_plan) {
    .root = root,
    /* mori-vendor: strip begin leaf-plan-reset */
    .leaf_tree = plan->leaf_tree,
    .embedder = plan->embedder,
    /* mori-vendor: strip end leaf-plan-reset */
    .refs = { .root = root, .table = root != R_NilValue }
  };
  if (root != R_NilValue) SET_VECTOR_ELT(root, 0, R_NilValue);
}
/* Attribute sizes recorded in pre-order by the size pass and consumed by
   the write pass. Storage uses R_alloc(), tying the plan to the calling
   R frame; the write checks both per-blob counts and full consumption. */
/* mori-vendor: strip begin size-plan-decl */
size_t mizu_view_layout_size_plan(SEXP x, int foreign, const size_t *sums,
                                  size_t nsums, mizu_view_layout_plan *plan);
/* mori-vendor: strip end size-plan-decl */
size_t mizu_view_layout_write_plan(unsigned char *base, size_t capacity,
                                   SEXP x, int foreign,
                                   mizu_view_layout_plan *plan);
/* mori-vendor: strip begin staged-layout-writers */
size_t mizu_view_layout_write_staged(unsigned char *base, size_t capacity,
                                     SEXP x, int foreign);
size_t mizu_view_layout_write_plan_staged(unsigned char *base, size_t capacity,
                                          SEXP x, int foreign,
                                          mizu_view_layout_plan *plan);
/* mori-vendor: strip end staged-layout-writers */

/* View introspection: C-level is_shared, the identifier formatter, the
   identifier parser, and a path walk over an already-open region (keeper
   flows to the returned view's chain). */
int mizu_view_check(SEXP x);
/* mori-vendor: strip begin u64-class-decls */
/* The converting uint64 class (REALSXP, registered beside the vec
   classes): the landing for a verbatim uint64 frame column (an INT64
   leaf whose blob is exactly {u64 = TRUE}, MIZU_CAP_MIZL_U64V). The
   region's u64 lanes stay authoritative — the converted doubles cache
   outside data2, so an exact-export borrow keyed on data2 survives
   read-only touches; the writable Dataptr COWs the converted values
   into data2 and releases the loan. mizu_view_u64_rewrap re-wraps an
   INT64 leaf view as the class over the same keeper and region span
   (the blob hook's marker landing), taking over its release record. */
extern R_altrep_class_t mizu_view_u64_class;
SEXP mizu_view_u64_rewrap(SEXP x);
/* mori-vendor: strip end u64-class-decls */
/* A view whose value may differ from its region's: a vector or string view
   once materialized (data2 set), a list view once detached. Such a view
   crosses by value on every tier, and keeps its identifier only while its
   value still equals the region's. Callers gate on mizu_view_check. */
int mizu_view_written(SEXP x);
/* A view that would REF top-level, unadorned — the remote-leaf writer's
   gate (the REF tier's predicate plus no local attributes: a remote leaf
   carries the referenced column's own attributes, so a locally attributed
   view keeps the serialize path's wire hooks; a written one is written by
   value). */
int mizu_view_refable(SEXP x);
SEXP mizu_view_shm_name(SEXP x);
/* The remote-leaf identifier: mizu_view_shm_name(x) bounded to the
   readers' tag-33 span. R_NilValue when the chain has no identifier OR
   its span exceeds MIZU_VIEW_REF_SPAN_MAX — the same verdict as a broken
   identifier, so every stage's broken-id fallback carries it (the tree
   probe rejects; the layout's serialize branch writes the value). */
SEXP mizu_view_remote_id(SEXP x);
/* mori-vendor: strip begin attrs-match-decl */
/* The top-level REF gates' divergence check: 1 when x's current attribute
   set and S4 bit equal the ones its identifier's resolve would apply —
   the region's own — so the REF round-trips them; 0 only on a CONFIRMED
   divergence. A locally re-attributed view must cross by value: a REF
   resolves the region's attributes and would silently drop the local
   edit. A corrupt or rewritten region and an unparseable blob keep the
   REF (1): the resolve re-validates and raises there, the house style
   for a bad region with or without the gate. id is
   mizu_view_shm_name(x)'s. */
int mizu_view_attrs_match(SEXP x, SEXP id);
/* mori-vendor: strip end attrs-match-decl */
/* The region mapping a view's keeper chain anchors at — the shm_tag
   terminus. Borrowed (the view pins it); NULL on a malformed chain or a
   finalized mapping. Callers gate on mizu_view_check: the chain and the
   identifier are the same truth, so addr/size match the parsed
   identifier's region. */
mizu_shm *mizu_view_chain_shm(SEXP x);
/* The same walk from a keeper. */
mizu_shm *mizu_view_keeper_shm(SEXP keeper);
/* mori-vendor: strip begin keeper-name-decl */
/* The identifier of element index (MIZU_VIEW_INDEX_NONE: the root) under a
   keeper, R_NilValue when the chain has none. */
SEXP mizu_view_keeper_name(SEXP keeper, int32_t index);
/* mori-vendor: strip end keeper-name-decl */
/* The keeper a vector or string view's data1 pins — the first hop of its
   chain, whatever it is (a region wrap, a parent view's record, an
   embedder's own handle). Borrowed; R_NilValue when x is not a view. */
SEXP mizu_view_keeper(SEXP x);
SEXP mizu_view_keeper_next(SEXP hop);
/* The terminal directory entry of a path over an open region, and the MIZL
   base containing it: every hop re-validated (a VEC entry with attrs_size 0,
   each span bounding the next read — a tag-33 hop fails the VEC check, so a
   resolved chain's flattened path never meets one), the terminal read
   through mizu_mizl_elem. 0 on success, -1 on any rejection; non-raising,
   so the callers shape the error — the descriptor's corrupt-or-newer raise,
   an embedder's decline. */
int mizu_view_path_entry(const unsigned char *base, int64_t region_size,
                         const int32_t *path, int path_len,
                         const unsigned char **leaf_base,
                         mizu_mizl_entry *out);
typedef enum {
  MIZU_VIEW_ID_BAD = -1,
  MIZU_VIEW_ID_ROOT = 0,
  MIZU_VIEW_ID_PATH = 1
} mizu_view_id_kind;

mizu_view_id_kind mizu_view_parse_id(const char *s, char *name_out,
                                    size_t name_out_size, int32_t *path_out,
                                    int *path_len);
SEXP mizu_view_walk_path(unsigned char *base, int64_t region_size,
                    const int32_t *path, int path_len, SEXP keeper);
/* The one resolve path behind every identifier resolve (the serialize
   consumer's Unserialize methods and the 'I' ref leaf alike): parse the
   identifier, open-or-cache the consumer mapping through the embedder
   open hook, wrap the root or walk the path, fire the resolve hook.
   keeper, when not R_NilValue, replaces the cached mapping wrap as the
   view's chain anchor — the caller's own composition, which must then
   keep the mapping alive (the default anchor pins it through the cache).
   R_NilValue on a malformed identifier; a gone region errors in the
   open. */
SEXP mizu_view_resolve_id(const char *id, SEXP keeper);
/* mori-vendor: strip begin release-now-decl */
/* Fire a view's armed release record now, ahead of the GC (once-only: a
   no-op when unarmed or already fired). For a deterministic-release
   protocol — the caller's invariant is that nothing live can still read
   the pages without its own count. */
void mizu_view_release_now(SEXP x);
/* mori-vendor: strip end release-now-decl */

/* mori-vendor: strip begin remote-walk-decl */
/* The remote-leaf directory walk: report every tag-33 identifier span in
   an MIZL tree (recursively) to fn, once per occurrence (dedupe is the
   caller's). The lazy element reader counts a remote leaf's region only
   at first access — after the consumer-done signal — so an embedder that
   wants the referenced regions held from the wrap walks here and loans
   them itself. Validates every header and span it reads, raising the
   lazy readers' corrupt-or-newer errors. */
typedef void (*mizu_view_remote_fn)(const char *id, int len, void *ctx);
void mizu_view_mizl_remote_walk(unsigned char *base, int64_t region_size,
                                mizu_view_remote_fn fn, void *ctx);
/* mori-vendor: strip end remote-walk-decl */

/* Embedder wire hooks (optional; set once at embedder load): `emit` fires
   from the Serialized_state methods when an identifier — not a
   materialization — is emitted for a view (the holder set then widens
   beyond the direct peer); `resolve` fires from the identifier resolve
   paths after the wrap, with the freshly opened consumer mapping. An
   embedder running a cross-process lifetime protocol uses the pair to
   flag regions on escape and to count remote references on arrival. */
typedef void (*mizu_view_emit_hook_fn)(SEXP view);
typedef void (*mizu_view_resolve_hook_fn)(SEXP view, mizu_shm *shm);
/* mori-vendor: strip begin wire-hooks-decl */
void mizu_view_set_wire_hooks(mizu_view_emit_hook_fn emit, mizu_view_resolve_hook_fn resolve);
/* mori-vendor: strip end wire-hooks-decl */

/* Embedder open hook (optional; set once at embedder load): the identifier
   resolve paths dedupe consumer mappings through a process-global
   name-keyed cache whose miss branch opens through this hook instead of the
   default fully-RO mizu_shm_open_heap. An embedder whose cross-process
   protocol writes the region header (a refcount word on page 0) installs a
   page-0-RW open here; the hook returns a heap mizu_shm * the layer wraps
   and owns, same as the default open. The cache size is a view-layer
   constant on purpose: a bare MIZU_OPEN_CACHE_MAX would survive vendoring
   verbatim into mori, whose region layer defines only MORI_OPEN_CACHE_MAX —
   the MIZU_VIEW_ prefix renames to MORI_CACHE_MAX and cannot collide. */
#define MIZU_VIEW_CACHE_MAX 16
typedef mizu_shm *(*mizu_view_open_hook_fn)(const char *name);
/* mori-vendor: strip begin open-hook-decl */
void mizu_view_set_open_hook(mizu_view_open_hook_fn hook);
/* mori-vendor: strip end open-hook-decl */

/* Embedder attribute-blob hooks (optional; set once at embedder load, as
   a triple). When set, the layout writer offers every non-empty
   attribute set to `size` first: a nonzero return is the blob's encoded
   size and `write` emits exactly those bytes for the same object within
   its supplied capacity (a decline or short write is a bug, never a
   fallback); a zero `size` return declines and the blob is an
   R_Serialize stream, the pre-hook form.
   Every blob read passes through mizu_view_restore_attrs, which hands
   the embedder's form to `read` (dispatched on the blob's first byte)
   and keeps R_Unserialize for anything else. `read` returns the
   possibly-converted result — `result` itself when it only applies
   attributes, a substitute value when the blob names a landing
   conversion. An embedder that leaves
   the triple unset keeps R_Serialize both ways and never meets the
   embedder form on read. */
typedef size_t (*mizu_view_attrs_size_fn)(SEXP x);
typedef size_t (*mizu_view_attrs_write_fn)(unsigned char *dst, size_t capacity,
                                           SEXP x);
typedef SEXP (*mizu_view_attrs_read_fn)(SEXP result, const unsigned char *buf,
                                        size_t size);
/* mori-vendor: strip begin attrs-hooks-decls */
void mizu_view_set_attrs_hooks(mizu_view_attrs_size_fn size,
                               mizu_view_attrs_write_fn write,
                               mizu_view_attrs_read_fn read);
/* The attrs blob's parse half, consulted by mizu_view_attrs_match: decode
   the embedder form to its attribute container (a value — no object is
   applied to, so no landing conversion or shape validation runs). Only
   the embedder form (first byte MIZU_INTEROP_MAGIC) needs it; an
   embedder that leaves it unset declines those blobs to the by-value
   paths, R-serialize blobs comparing regardless. */
typedef SEXP (*mizu_view_attrs_parse_fn)(const unsigned char *buf,
                                         size_t size);
void mizu_view_set_attrs_parse_hook(mizu_view_attrs_parse_fn parse);
/* mori-vendor: strip end attrs-hooks-decls */

/* mori-vendor: strip begin leaf-hooks-decl */
/* Embedder leaf hooks (optional; set once at embedder load), for the objects
   of a list tree and the layouts this layer does not own. `check` names the
   objects. `value` returns the leaf itself, or the ordinary value that takes
   its place, rooted by the plan. `size` fills a leaf's data span and sets
   *remote when the leaf is an identifier, or returns 0 to veto the tree;
   `write` emits exactly that span and reports the directory entry.
   The read hooks validate everything they use and raise on a corrupt layout.
   Each gets the tag or magic as dispatched on, and declines one that is not
   its own (NULL, or 0 for `describe`), which this layer then refuses.
   `element` builds a directory entry's value, holding keeper: entry is the one
   checked read, NULL when the check failed. `root` builds a region's, and
   `describe` reads the length an identifier of one claims. */
typedef struct {
  int32_t sexptype;
  int64_t data_size;
  int64_t length;
} mizu_view_leaf_entry;
typedef struct {
  int (*check)(SEXP x);
  SEXP (*value)(SEXP x, const mizu_view_layout_plan *plan);
  int (*size)(SEXP x, int foreign, mizu_view_layout_plan *plan, size_t *span,
              int *remote);
  void (*write)(unsigned char *dst, size_t capacity, SEXP x,
                mizu_view_layout_plan *plan, mizu_view_leaf_entry *leaf);
  SEXP (*element)(int32_t tag, const mizu_mizl_entry *entry,
                  const unsigned char *base, size_t size, int32_t index,
                  SEXP keeper);
  SEXP (*root)(uint32_t magic, const unsigned char *base, size_t size,
               SEXP keeper);
  int (*describe)(uint32_t magic, const unsigned char *base, size_t size,
                  int64_t *length);
} mizu_view_leaf_hooks;
void mizu_view_set_leaf_hooks(const mizu_view_leaf_hooks *hooks);
/* mori-vendor: strip end leaf-hooks-decl */

/* mori-vendor: strip begin persist-check-decl */
/* Embedder persistence check (optional; set once at embedder load): called
   with every environment, external pointer and weak reference a serialized
   stream reaches, and raises on one that must not be serialized. */
typedef void (*mizu_view_persist_check_fn)(SEXP x);
void mizu_view_set_persist_check(mizu_view_persist_check_fn check);
/* The check as an output stream's persist hook: names nothing. */
SEXP mizu_view_persist_reject(SEXP x, SEXP data);
/* mori-vendor: strip end persist-check-decl */

// Alignment macro and the MIZS string block geometry -------------------------

#define MIZU_VIEW_ALIGN64(x) (((x) + 63) & ~(size_t)63)

/* The string block: the body of an MIZS region (at byte 64) and the form of
   an MIZL STRSXP leaf (at its directory entry's data_offset). For n strings,
   four sections, each 64-byte aligned from the block start:

     validity   ceil(n / 8) bytes — a bitmap, LSB first (bit i of byte i / 8):
                set = present, clear = NA_STRING
     offsets    (n + 1) int64 — offsets[0] = 0, non-decreasing; string i is
                data[offsets[i], offsets[i + 1]) and an NA spans zero bytes
     encoding   n uint8 — the cetype_t of each string (CE_NATIVE, CE_UTF8,
                CE_LATIN1 or CE_BYTES); 0 for an NA
     data       offsets[n] bytes — the packed string bytes, no terminators

   validity, offsets and data are the three buffers of a columnar large_utf8
   array verbatim, so a consumer that has checked every encoding byte is
   UTF-8-compatible can hand the block to a columnar reader without a copy; the
   encoding section is the R addition (a per-CHARSXP mark that format has no
   home for). Every writer, reader and size oracle takes the section offsets
   from this one function. */
typedef struct mizu_view_str_geom_s {
  size_t validity;
  size_t offsets;
  size_t encoding;
  size_t data;      /* also the size of everything before the string bytes */
} mizu_view_str_geom;

/* The core's mizu_mizs_geometry owns the section arithmetic (vendored
   mizu_ext.h); this wrapper keeps the embedder-local types. */
static inline mizu_view_str_geom mizu_view_str_geometry(size_t n) {
  mizu_mizs_geom g = mizu_mizs_geometry((int64_t) n);
  mizu_view_str_geom v = {
    (size_t) g.validity, (size_t) g.offsets, (size_t) g.encoding,
    (size_t) g.data
  };
  return v;
}

static inline int mizu_view_str_valid(const unsigned char *validity, size_t i) {
  return (validity[i >> 3] >> (i & 7)) & 1;
}

/* One-call element base for the string walks: STRING_PTR_RO (R >= 4.5)
   instead of a STRING_ELT call per element. An ALTREP input gets NULL
   and keeps STRING_ELT — a data-pointer request on a view could
   materialize it. */
static inline const SEXP *mizu_view_str_base(SEXP x) {
#if R_VERSION >= R_Version(4, 5, 0)
  if (!ALTREP(x)) return STRING_PTR_RO(x);
#else
  (void) x;
#endif
  return NULL;
}

static inline SEXP mizu_view_str_elt(SEXP x, R_xlen_t i,
                                     const SEXP *base) {
  return base != NULL ? base[i] : STRING_ELT(x, i);
}

#endif /* MIZU_VIEW_H */
