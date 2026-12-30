/* The Arrow frame paths (arrow.c): the send side a thin gate over the
   core's Arrow frame writer (the vendored mizu_arrow_* ext surface), with
   Arrow's direct C export or nanoarrow supplying the ABI structs (R/arrow.R's
   helpers); the receive side the fused decide-and-fill behind
   mizu_as_arrow(). Channels and pools. */

#ifndef MIZU_ARROW_H
#define MIZU_ARROW_H

#include "mizu.h"

#define ARROW_PROV_MAX 256

typedef enum arrow_open_rc {
  ARROW_OPEN_NOMEM = -2,
  ARROW_OPEN_DECLINED = -1,
  ARROW_OPEN_OK = 0
} arrow_open_rc;

typedef enum arrow_export_kind {
  ARROW_COPY = 0,
  ARROW_BORROW_REAL = 1,
  ARROW_BORROW_INT = 2,
  ARROW_BORROW_INT64 = 3,
  ARROW_BORROW_STR = 4,
  ARROW_BORROW_UINT64 = 5,
  ARROW_BORROW_RAW = 6,
  ARROW_COPY_REAL = 7
} arrow_export_kind;

/* The stage-dispatch gate: an ArrowTabular / RecordBatchReader environment
   or a nanoarrow_array_stream / nanoarrow_array external pointer. The two
   TYPEOF compares run ahead of any inherits call, so the vector hot path
   pays nothing. */
int mizu_arrow_check(SEXP x);

/* Stage x as one MIZL frame region through the core's mizu_arrow_stage,
   or — at or under the size pre-gate (the region-span proxy) — as one 'I'
   stream written straight off the Arrow buffers (the core's
   mizu_arrow_write_ix) over the INLINE / arena / SHM_RAW tiers. A region-stage
   decline takes the same by-value form; other non-struct streams convert to
   an R value and re-enter through the stage-fn parameter, while a bare date64
   stream writes the core's bare Date value directly. The writer's open
   declines raise mizu_error_not_portable. caps is the capability word the core's
   conjunction gates on: the channel passes the peer's (rh->peer_caps),
   the pool this build's (MIZU_R_CAPS — a task frame is same-language by
   construction). Ahead of a region stage the provenance pass runs (peers
   with MIZU_CAP_MIZL_REF, outside churn; ahead of the string walks too
   wherever the core's size floor clears the gate — the open is lazy): a column that is a whole
   mizu_as_arrow() export handed back unchanged — buffer identity against
   the export's record, in any position and any batching — crosses as a
   remote leaf into its source region instead of a copy, and the pulled
   batches are then pinned through ctx until the consumer is done. The
   nested frame leaf (mizu_arrow_stage_held) stays self-contained. */
void mizu_arrow_stage_r(SEXP x, mizu_slot_hdr *hdr, unsigned char *payload,
                        uint32_t inline_max, mizu_handle *h,
                        mizu_r_handle *ctx, uint32_t caps,
                        mizu_stage_fn reenter);

/* A fresh empty ArrowArrayStream behind an extptr finalizer. */
SEXP mizu_arrow_stream_alloc(void);

/* The pull: Arrow's direct C export for ArrowTabular / RecordBatchReader,
   as_nanoarrow_array_stream(x) for nanoarrow objects (one R call), then the
   schema probe and every batch pull in C off the stream extptr. The pulled
   structs are
   owned behind a fresh extptr whose finalizer releases them (the bails' R
   calls run while batches are C-owned); a non-struct schema other than
   date64 marks the extptr instead and keeps the unconsumed stream on its
   prot. The extptr is returned UNPROTECTED. */
SEXP mizu_arrow_pull(SEXP x);
/* 1 when the pull's schema probe declined a struct: the bail converts on
   the prot's unconsumed stream. */
int mizu_arrow_nonstruct(SEXP xp);
/* The open + size over a pulled candidate at caps: the core handle and the
   batch-pointer array it borrows join the extptr's held struct. *fsize =
   the frame span (mizu_arrow_size, memoized in the core), or 0 for a bare
   vector, which never selects the frame tier. An open failure raises
   not-portable with the core's decline text, as the channel does. */
void mizu_arrow_open_r(SEXP xp, uint32_t caps, size_t *fsize);
/* The non-raising form for a nested non-selected candidate: the caller can
   still convert an unsupported core decline by value. Allocation failure,
   bare-vector declines and MIZU_ERRCAT_NOT_PORTABLE raise. */
arrow_open_rc mizu_arrow_try_open_r(SEXP xp, uint32_t caps, size_t *fsize);
/* The by-value form of a pulled candidate: arrow_to_value on a non-struct
   stream; a struct the core cannot frame moves its held schema and batches
   into fresh nanoarrow extptrs and re-streams through
   arrow_batches_to_value — R calls, fresh, UNPROTECTED. */
SEXP mizu_arrow_value(SEXP xp);
/* One complete 'I' stream off an open struct candidate, as a fresh RAWSXP
   returned UNPROTECTED. The core handle and pulled batches are released. */
SEXP mizu_arrow_ix_value(SEXP xp, mizu_arrow_warn *warn);
/* The stage of an open handle into the stage's single checkout (pure C:
   mizu_arrow_stage, then close; a successful stage releases the pulled
   structs — the frame is self-contained). ARROW_OPEN_OK = staged,
   name/name_len filled, warn the conversion counts, the checkout held;
   ARROW_OPEN_DECLINED (the caps gate, a churn race, a region failure) with nothing
   claimed — the handle and pull stay open for the caller's by-value write.
   The core's mizu_arrow_stage takes hdr/payload: the extptr
   struct carries a scratch slot header and name buffer for the call — a
   top-level caller copies the SHM_VEC stamp onto its own hdr/payload, the
   codec's frame leaf reads name/name_len off the scratch and the
   surrounding stream's header stays the codec tier's. name / name_len may
   be NULL (the top-level form reads the struct directly). */
arrow_open_rc mizu_arrow_stage_held(SEXP xp, mizu_handle *h,
                                    unsigned char *name, uint32_t *name_len,
                                    mizu_arrow_warn *warn);
/* The conversion counts raise after the write half completed: a handler
   longjmp abandons the stage here with the unpublished reservation
   reclaimed by the next send's rollback. */
void mizu_arrow_warn_raise(const mizu_arrow_warn *warn);

/* The Arrow data of one list tree staged as a layout. The size pass finds each
   distinct object without reading it, mizu_arrow_leaves_pull then reads each
   exactly once, and the write pass takes the leaves from here. leaf is NULL
   until the pull, then the pulled-state extptr (size != 0) or the ordinary
   value of one the core cannot frame. Entries are R_alloc'd; root is a
   protected VECSXP(1) that anchors what the pull creates. */
typedef struct mizu_arrow_leaf_s {
  SEXP x;
  SEXP leaf;
  size_t size;       /* the frame span */
  size_t count;      /* occurrences the size pass counted without a size */
  mizu_arrow_warn warn;
  struct mizu_arrow_leaf_s *next;
} mizu_arrow_leaf;
typedef struct mizu_arrow_leaves_s {
  SEXP root;
  mizu_arrow_leaf *first, *last, *at;
  mizu_arrow_warn warn;
} mizu_arrow_leaves;

mizu_arrow_leaf *mizu_arrow_leaves_add(mizu_arrow_leaves *leaves, SEXP x);
/* Adopt an object that another tier has already pulled: its pulled state with
   the core handle open, or its value. The caller roots leaf. */
void mizu_arrow_leaves_adopt(mizu_arrow_leaves *leaves, SEXP x, SEXP leaf);
/* Reads every leaf not yet read. *added is what their frames add to a size
   pass that counted them as empty. 1 = some became ordinary values, so the
   caller sizes the tree again. */
int mizu_arrow_leaves_pull(mizu_arrow_leaves *leaves, uint32_t caps,
                           size_t *added);
/* After the write: releases the pulled structs and raises the warnings. */
void mizu_arrow_leaves_finish(mizu_arrow_leaves *leaves);
/* The view layer's leaf hooks for Arrow data. */
SEXP mizu_arrow_leaf_value(SEXP x, const mizu_view_layout_plan *plan);
int mizu_arrow_leaf_size(SEXP x, int foreign, mizu_view_layout_plan *plan,
                         size_t *size, int *remote);
void mizu_arrow_leaf_write(unsigned char *dst, size_t capacity, SEXP x,
                           mizu_view_layout_plan *plan,
                           mizu_view_leaf_entry *leaf);

/* The receive side (mizu_as_arrow): one fused decide-and-fill call over
   the column list (a data frame, or list(vector) with bare TRUE — the
   bare form's gate admits names / dim / dimnames, which the export drops,
   and the class-only integer64 mark). Every region-backed column locates
   uniformly through its own view identifier (a bare root by magic, a path
   through mizu_view_path_entry); a `.collect = "view"` map output locates
   through its keeper, the map handle, and borrows through an uncounted
   mapping of the map region. Returns the per-column arrow_export_kind codes
   and fills every nonzero column's pre-allocated ArrowArray in place, one counted
   loan per distinct layout region. An export with a column that is a
   depth-1 leaf of an MIZL root joins the provenance registry
   (process-global, capped, unregistered at the holder's last release) for
   the send side's remote-leaf match; a map output area and a copy never
   match. */
SEXP mizu_arrow_export_call(SEXP x, SEXP arrays, SEXP bare);

#endif /* MIZU_ARROW_H */
