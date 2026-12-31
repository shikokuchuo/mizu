/* Shared payload framing over the mizu_slot_hdr wire form — the staging and
   materializing code common to channel slots and pool entries
   / result slots. The channel adds its arena tier around these; the pool has
   no arena (its payloads release at collect or slot reuse — unordered — so a
   producer-local FIFO allocator does not apply) and stages through
   mizu_payload_stage directly. */

#include "mizu.h"

/* The view layer owns the macro spellings (mori renames them); pin
   them to the core's wire-format numbers here, where both are visible. */
_Static_assert(MIZU_VIEW_TYPE_INT64 == MIZU_TYPE_INT64,
               "view/core int64 tag drift");
_Static_assert(MIZU_VIEW_FLAGS_OFF == MIZU_HDR_FLAGS_OFF,
               "view/core flags-word offset drift");
_Static_assert(MIZU_VIEW_FLAG_S4 == MIZU_HDR_FLAG_S4,
               "view/core S4 flag drift");
_Static_assert(MIZU_VIEW_ELEM_S4 == MIZU_MIZL_S4,
               "view/core directory S4 bit drift");
_Static_assert(MIZU_VIEW_TAG_REF == MIZU_MIZL_TAG_REMOTE,
               "view/core remote-leaf tag drift");
_Static_assert(MIZU_VIEW_REF_SPAN_MAX == MIZU_REF_ID_MAX,
               "view/core remote identifier span drift");
_Static_assert(MIZU_VIEW_CACHE_MAX == MIZU_OPEN_CACHE_MAX,
               "view/core consumer cache bound drift");
_Static_assert(MIZU_TYPE_LGL == LGLSXP && MIZU_TYPE_INT == INTSXP &&
               MIZU_TYPE_REAL == REALSXP && MIZU_TYPE_CPLX == CPLXSXP &&
               MIZU_TYPE_STR == STRSXP && MIZU_TYPE_VEC == VECSXP &&
               MIZU_TYPE_RAW == RAWSXP,
               "R SEXPTYPEs keep their wire tags");
/* The MIZU_CE_* encoding constants are R's cetype_t, hoisted to the wire
   contract. */
_Static_assert(MIZU_CE_NATIVE == CE_NATIVE, "CE_NATIVE drift");
_Static_assert(MIZU_CE_UTF8 == CE_UTF8, "CE_UTF8 drift");
_Static_assert(MIZU_CE_LATIN1 == CE_LATIN1, "CE_LATIN1 drift");
_Static_assert(MIZU_CE_BYTES == CE_BYTES, "CE_BYTES drift");

void *mizu_vec_ptr(SEXP x) {
  switch (TYPEOF(x)) {
  case LGLSXP:  return LOGICAL(x);
  case INTSXP:  return INTEGER(x);
  case REALSXP: return REAL(x);
  case CPLXSXP: return COMPLEX(x);
  case RAWSXP:  return RAW(x);
  }
  return NULL;
}

/* Ordering keeps the hot path free — only an attributed REALSXP pays the
   mizu_view_is_int64 probe: a class-only integer64's class is consumed by
   the wire tag. */
int mizu_raw_type(SEXP x, size_t *out_len) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    return 0;
  }
  /* The ALTREP exclusion is the linkage-free gate keeping shared
     vectors on the hook path; the S4 bit is recorded by serialize, so it
     disqualifies alongside attributes. */
  if (ALTREP(x) || Rf_isS4(x)) return 0;
  int code = TYPEOF(x);
  if (ANY_ATTRIB(x)) {
    if (!mizu_view_is_int64(x)) return 0;
    code = MIZU_TYPE_INT64;
  }
  *out_len = (size_t) XLENGTH(x) * mizu_view_sizeof_elt(code);
  return code;
}

/* Wire type -> fresh vector for the raw read paths: an int64 payload lands
   as bit64's exact layout (REALSXP + class "integer64", constructed
   directly — bit64 stays in Suggests); every other code is a SEXPTYPE. */
SEXP mizu_wire_alloc(int type, R_xlen_t n) {
  if (type == MIZU_TYPE_INT64) {
    SEXP y = PROTECT(Rf_allocVector(REALSXP, n));
    Rf_classgets(y, mizu_view_int64_class);
    UNPROTECT(1);
    return y;
  }
  return Rf_allocVector((SEXPTYPE) type, n);
}

int mizu_str1_stage(mizu_slot_hdr *hdr, unsigned char *payload,
                   uint32_t inline_max, SEXP x) {
  /* The ALTREP exclusion keeps foreign ALTSTRINGs on the serialize path
     (their Elt may materialize); mizu's own string views never reach here
     (the REF check upstream claims them first) */
  if (TYPEOF(x) != STRSXP || XLENGTH(x) != 1 || ALTREP(x) ||
      ANY_ATTRIB(x) || Rf_isS4(x))
    return 0;
  SEXP s = STRING_ELT(x, 0);
  if (s == NA_STRING) {
    hdr->kind = MIZU_KIND_STR1;
    hdr->len = 0;
    hdr->aux = MIZU_STR1_NA;
    return 1;
  }
  size_t n = (size_t) LENGTH(s);
  if (n > (size_t) inline_max) return 0;
  hdr->kind = MIZU_KIND_STR1;
  hdr->len = (uint32_t) n;
  hdr->aux = (uint64_t) Rf_getCharCE(s);
  memcpy(payload, CHAR(s), n);
  return 1;
}

/* The shared empty args list of a no-argument task: one preserved vector
   serves both the submitter (mizu_submit's capture) and the worker (the
   task-frame read), so a constant task allocates no VECSXP(0) on either
   side. Read-only everywhere it appears — marked not-mutable, so a stray
   R-level write duplicates instead of corrupting every task. */
static SEXP empty_args;

SEXP mizu_empty_args(void) {
  return empty_args;
}

void mizu_payload_init(void) {
  empty_args = Rf_allocVector(VECSXP, 0);
  R_PreserveObject(empty_args);
#if R_VERSION >= R_Version(4, 5, 0)
  MARK_NOT_MUTABLE(empty_args);
#endif
}

// Spill staging ------------------------------------------------------------

NORET static void payload_reservation_raise(size_t n) {
  const char *summary, *hint;
  mizu_err_describe(mizu_last_error_category(), &summary, &hint);
  mizu_stop_shm((double) n,
               "mizu: cannot create payload region (%llu bytes): %s%s%s",
               (unsigned long long) n, summary,
               hint[0] != '\0' ? ". " : "", hint);
}

mizu_shm *mizu_spill_get_raise(mizu_handle *h, size_t n) {
  mizu_shm *shm;
  if (mizu_stage_spill_get(h, n, &shm) != MIZU_OK)
    payload_reservation_raise(n);
  return shm;
}

mizu_shm *mizu_spill_get_zc_raise(mizu_handle *h, size_t n) {
  mizu_shm *shm;
  if (mizu_stage_spill_get_zc(h, n, &shm) != MIZU_OK)
    payload_reservation_raise(n);
  return shm;
}

void mizu_stage_retain_zc_raise(mizu_handle *h, mizu_shm *shm) {
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_STALE_RETAIN))
    mizu_stage_rollback(h);
#endif
  if (mizu_stage_retain_zc(h, shm) != MIZU_OK)
    Rf_error("mizu: the staged region was released before its commit");
}

static unsigned char *payload_reserve(mizu_slot_hdr *hdr,
                                      unsigned char *payload,
                                      uint32_t inline_max, size_t n,
                                      mizu_handle *h) {
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_stage_bytes_overflow()) n = SIZE_MAX;
#endif
  unsigned char *dst = mizu_stage_bytes(h, n, hdr, payload, inline_max);
  if (dst == NULL) payload_reservation_raise(n);
  return dst;
}

/* The codec/interop sizing pass has already written a fitting inline
   payload; the other callers use the writer for inline too. The core owns
   the reservation and its rollback; the complete write owns keeperless. */
static void payload_stage_bytes(mizu_slot_hdr *hdr, unsigned char *payload,
                                uint32_t inline_max, size_t n, mizu_handle *h,
                                mizu_payload_write_fn write, void *ctx,
                                int inline_ready) {
  unsigned char *dst = payload_reserve(hdr, payload, inline_max, n, h);
  if (!(inline_ready && hdr->kind == MIZU_KIND_INLINE) &&
      write(ctx, dst, n) != n)
    Rf_error("mizu: payload write mismatch");
  if (hdr->kind == MIZU_KIND_INLINE) hdr->aux = MIZU_AUX_F_KEEPERLESS;
}

void mizu_payload_stage_bytes(mizu_slot_hdr *hdr, unsigned char *payload,
                              uint32_t inline_max, size_t n, mizu_handle *h,
                              mizu_payload_write_fn write, void *ctx) {
  payload_stage_bytes(hdr, payload, inline_max, n, h, write, ctx, 0);
}

static size_t payload_codec_write(void *ctx, unsigned char *dst, size_t limit) {
  return mizu_codec_write(dst, limit, (SEXP) ctx);
}

void mizu_payload_stage_codec(mizu_slot_hdr *hdr, unsigned char *payload,
                              uint32_t inline_max, SEXP x, size_t n,
                              mizu_handle *h) {
  payload_stage_bytes(hdr, payload, inline_max, n, h, payload_codec_write, x, 1);
}

void mizu_payload_stage_serialize(mizu_slot_hdr *hdr, unsigned char *payload,
                                  uint32_t inline_max, SEXP x, size_t n,
                                  mizu_handle *h, mizu_r_handle *ctx,
                                  int inline_ready) {
  unsigned char *dst = payload_reserve(hdr, payload, inline_max, n, h);
  if (!inline_ready && mizu_view_serialize_into(dst, n, x) != n)
    Rf_error("mizu: payload write mismatch");
  if (mizu_zc_ref_fired()) {
    mizu_r_pin(h, ctx, x);
  } else if (hdr->kind == MIZU_KIND_INLINE) {
    hdr->aux = MIZU_AUX_F_KEEPERLESS;
  }
}

typedef struct {
  SEXP x;
  uint32_t caps;
} payload_interop_write;

static size_t payload_interop_write_bytes(void *ctx, unsigned char *dst,
                                          size_t limit) {
  payload_interop_write *w = (payload_interop_write *) ctx;
  size_t n = mizu_interop_write_scoped(dst, limit, w->x, NULL, w->caps);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&n, MIZU_TEST_INTEROP_SHORT_VALUE);
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_LONGJMP_VALUE))
    Rf_error("mizu test: payload writer longjmp");
#endif
  return n;
}

void mizu_payload_stage_interop(mizu_slot_hdr *hdr, unsigned char *payload,
                                uint32_t inline_max, SEXP x, size_t n,
                                mizu_handle *h, uint32_t caps) {
  payload_interop_write w = { x, caps };
  payload_stage_bytes(hdr, payload, inline_max, n, h,
                      payload_interop_write_bytes, &w, 1);
}

/* The SHM_RAW spill of a task stream past the inline budget (n from the
   counting first pass): no keeperless claim — a task entry pins nothing the
   collect-side gate would read. Refs stay on with no_zc forced (a REF leaf
   needs no checkout, and the single-checkout rule keeps a spilled stream
   free of SHM_VEC checkouts). */
void mizu_payload_spill_task(mizu_slot_hdr *hdr, unsigned char *payload,
                             SEXP spec, uint32_t target, uint64_t ident,
                             size_t n, mizu_handle *h, uint32_t caps,
                             uint32_t inline_max) {
  unsigned char *dst = payload_reserve(hdr, payload, inline_max, n, h);
  size_t wrote = 0;
  const mizu_ixw_status status = mizu_interop_write_task_scoped(
    dst, n, spec, target, ident, NULL, h, caps, inline_max, R_NilValue, 0, 1,
    NULL, &wrote);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&wrote, MIZU_TEST_INTEROP_SHORT_TASK);
#endif
  if (status != IXW_OK || wrote != n)
    Rf_error("mizu: task write mismatch");   /* the walk is deterministic */
}

/* The NIL, RAWVEC, and STR1 kinds retain nothing: their slot bytes are
   self-contained (RAWVEC and STR1 exclude ALTREP, attributes, and S4, so
   no hook-emitted identifier can ride along), unlike the serialize tiers,
   where a stream may carry view identifiers whose views the pin keeps
   alive until consumer-done. */
void mizu_payload_stage(mizu_slot_hdr *hdr, unsigned char *payload,
                        uint32_t inline_max, SEXP x, mizu_handle *h,
                        mizu_r_handle *rh) {
  /* the reader-language state (one predicted branch per stage): a foreign
     pool handle is the foreign result, its zero-copy admission the
     submitter's capability mask; same-language handles run unchanged */
  const int foreign = mizu_r_peer_foreign(rh);
  size_t rawlen, total;
  int tables = 0;
  mizu_view_layout_plan plan = { 0 };
  /* NULL stages as the immediate kind: the canonical empty result / ACK
     pays no serialize pass and no receive-side allocation */
  if (x == R_NilValue) {
    hdr->kind = MIZU_KIND_NIL;
    hdr->len = 0;
    hdr->aux = 0;
    return;
  }
  /* one raw probe per stage: the code drives the core's raw-tier
     reservation below (0 on the STR1 / SHM_VEC-layout / codec paths) */
  int rawtype = mizu_raw_type(x, &rawlen);
  /* a mizu-native view crosses by reference (REF) at any size — required
     once SHM_VEC views exist: the serialize-hook fallback resolves
     uncounted, and the producer could recycle under the far side's view.
     The pin keeps the view (and with it the region) until consumer-done.
     The foreign filter runs ahead of the claim: a view whose layout the
     submitter cannot wrap takes the interop writer below as a value copy
     off the shared pages. */
  if (rawtype == 0 &&
      mizu_zc_ref_stage(hdr, payload, inline_max, x, foreign,
                        rh->peer_caps)) {
    mizu_r_pin(h, rh, x);
    return;
  }
  if (rawtype != 0) {
    /* the raw tiers (mizu_stage_raw, the core's policy): RAWVEC inline, the
       flat SHM_VEC layout past the zc floor, else a RAWSPILL region — bare
       bytes skip both the serialize pass here and the parse at the far
       end, and nothing is pinned (no identifier can ride along). A NULL
       reservation falls to the serialized tiers below. */
    unsigned char *dst = mizu_stage_raw(h, rawlen, rawtype, hdr, payload,
                                       inline_max);
    if (dst != NULL) {
      memcpy(dst, mizu_vec_ptr(x), rawlen);
      return;
    }
  } else if (foreign) {
    mizu_ix_decline rec = { 0, "", "", "" };
    const mizu_str1_result s1 =
      mizu_interop_str1_foreign(hdr, payload, inline_max, x, &rec);
    switch (s1) {
    case MIZU_STR1_STAGED: return;
    case MIZU_STR1_DECLINE:
      mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    case MIZU_STR1_NO: break;
    }
  } else if (mizu_str1_stage(hdr, payload, inline_max, x)) {
    return;
  } else if (mizu_zc_stage_same(hdr, payload, x, inline_max, h, rh,
                                MIZU_R_CAPS, 0, &tables)) {
    /* SHM_VEC: view-layout-eligible objects (strings, list trees) past
       the budget and the zc floor — cheap probes keep the layout-size
       walk off the inline path (zc.c). Under churn (the last spill miss
       swept the lent ledger and reclaimed nothing — a Linux-only signal)
       the fresh region per SHM_VEC payload is dearer than the serialize
       copy: fall to SHM_RAW, whose region surrenders deterministically at
       consumer-done. */
    return;
  }
  /* the reader-language branch: a foreign result writes interop only, the
     zero-copy admission gated on the submitter's capability mask — a
     decline raises at publish, preflighted by the exec's gate */
  if (foreign) {
    if (rawtype == 0 &&
        mizu_zc_eligible_foreign(x, inline_max, &total, rh->peer_caps, &plan) &&
        (plan.leaf_tree || !mizu_handle_churn(h))) {
      /* the foreign zero-copy gate: the baseline layouts plus whatever
         the submitter's mask advertises; the layout write builds the
         validity-bitmap section for the foreign reader */
      mizu_zc_stage(hdr, payload, x, total, h, rh, 1, &plan);
      return;
    }
    mizu_ix_decline rec;
    size_t n = mizu_interop_write_scoped(payload, inline_max, x, &rec,
                                         rh->peer_caps);
    if (n == 0) mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    mizu_payload_stage_interop(hdr, payload, inline_max, x, n, h,
                               rh->peer_caps);
    return;
  }
  /* the compact codec ahead of R_Serialize: no per-call ref-table
     allocation on either side, and a self-contained stream (the writer
     rejects ALTREP, so no view identifier can ride along) that pins
     nothing — the NIL/RAWVEC/STR1 discipline, claimed on the wire */
  size_t n = mizu_codec_write(payload, inline_max, x);
  if (n != 0) {
    mizu_payload_stage_codec(hdr, payload, inline_max, x, n, h);
    return;
  }
  /* a nested ArrowTabular crosses as the codec's frame leaf (same
     language only — the foreign branch returned above) */
  if (mizu_frame_tier(hdr, payload, inline_max, x, h, rh, MIZU_R_CAPS, tables))
    return;
  /* R_Serialize: the stream may carry a view by reference, so pin only
     when the emit hook fired during the pass — an unpinned stream is
     self-contained and claims keeperless. The flag stays live for the
     spill path's pin decision below. */
  mizu_zc_ref_reset();
  n = mizu_serialize_bounded(payload, inline_max, x);
  mizu_payload_stage_serialize(hdr, payload, inline_max, x, n, h, rh,
                               n <= (size_t) inline_max);
}

// Read -----------------------------------------------------------------------

SEXP mizu_payload_read(const mizu_slot_hdr *hdr, uint32_t kind,
                       const unsigned char *payload, uint32_t inline_max,
                       mizu_read_ctx *ctx, int consume_foreign) {
  mizu_zc_cache *zoc = &((mizu_r_handle *) ctx->binding_ctx)->zoc;
  switch (kind) {
  case MIZU_KIND_NIL:
    return R_NilValue;
  case MIZU_KIND_STR1: {
    const uint64_t aux = hdr->aux;
    const uint32_t len = hdr->len;
    if (aux == MIZU_STR1_NA) {
      if (len != 0) Rf_error("mizu: corrupt payload slot");
      SEXP y = Rf_allocVector(STRSXP, 1);
      SET_STRING_ELT(y, 0, NA_STRING);
      return y;
    }
    if (len > inline_max || aux > CE_BYTES)
      Rf_error("mizu: corrupt payload slot");
    SEXP y = PROTECT(Rf_allocVector(STRSXP, 1));
    SET_STRING_ELT(y, 0, Rf_mkCharLenCE((const char *) payload,
                                        (int) len,
                                        (cetype_t) aux));
    UNPROTECT(1);
    return y;
  }
  case MIZU_KIND_INLINE: {
    const uint32_t len = hdr->len;
    if (len > inline_max || len == 0)
      Rf_error("mizu: corrupt payload slot");
    return mizu_stream_read(payload, len, ctx, consume_foreign);
  }
  case MIZU_KIND_RAWVEC: {
    int type = (int) hdr->aux;
    size_t elt = mizu_view_sizeof_elt(type);
    const uint32_t len = hdr->len;
    if (elt == 0 || len > inline_max || len % elt != 0)
      Rf_error("mizu: corrupt payload slot");
    SEXP y = mizu_wire_alloc(type, (R_xlen_t) (len / elt));
    memcpy(mizu_vec_ptr(y), payload, len);
    return y;
  }
  case MIZU_KIND_SHM_VEC: {
    SEXP v = mizu_zc_read(hdr, payload, &ctx->gone, zoc);
    return ctx->gone ? NULL : v;
  }
  case MIZU_KIND_REF: {
    const uint32_t len = hdr->len;
    if (len == 0 || len > inline_max || len >= MIZU_VIEW_IDENTIFIER_MAX)
      Rf_error("mizu: corrupt payload slot");
#ifdef MIZU_TEST_HOOKS
    mizu_test_read_len_mutation(hdr);
#endif
    SEXP v = mizu_zc_ref_read(payload, len, hdr->aux, &ctx->gone, zoc);
    return ctx->gone ? NULL : v;
  }
  case MIZU_KIND_RAWSPILL: {
    /* pool framing: the region name in the payload, its length and the
       SEXPTYPE packed in aux (the channel's arena framing of the same
       kind is resolved by the transport, never reaching here) */
    const uint64_t aux = hdr->aux;
    const uint32_t len = hdr->len;
    int type = mizu_aux_type(aux);
    uint32_t name_len = (uint32_t) mizu_aux_hi(aux);
    size_t elt = mizu_view_sizeof_elt(type);
    if (elt == 0 || len % elt != 0 ||
        name_len == 0 || name_len >= MIZU_NAME_MAX)
      Rf_error("mizu: corrupt payload slot");
    mizu_shm *shm = mizu_read_region(ctx, payload, name_len);
    if (shm == NULL) return NULL;         /* ctx->gone set */
    if (len > shm->size) Rf_error("mizu: corrupt payload slot");
    SEXP y = mizu_wire_alloc(type, (R_xlen_t) (len / elt));
    memcpy(mizu_vec_ptr(y), shm->addr, len);
    return y;
  }
  case MIZU_KIND_SHM_RAW: {
    const uint32_t name_len = hdr->len;
    const uint64_t aux = hdr->aux;
    if (name_len == 0 || name_len >= MIZU_NAME_MAX)
      Rf_error("mizu: corrupt payload slot");
    mizu_shm *shm = mizu_read_region(ctx, payload, name_len);
    if (shm == NULL) return NULL;         /* ctx->gone set */
    if (aux > (uint64_t) shm->size) Rf_error("mizu: corrupt payload slot");
    size_t len = aux != 0 ? (size_t) aux : shm->size;
    return mizu_stream_read((unsigned char *) shm->addr, len, ctx,
                            consume_foreign);
  }
  }
  Rf_error("mizu: corrupt payload slot");
}

// The stream dispatch ---------------------------------------------------------------

SEXP mizu_stream_read(const unsigned char *buf, size_t len,
                      mizu_read_ctx *ctx, int consume_foreign) {
  if (len == 0) Rf_error("mizu: corrupt payload stream");
  switch (buf[0]) {
  case MIZU_INTEROP_MAGIC:
    /* the pool's collect-side result reader resolves a 0x13 leaf (a
       foreign result may carry one); the channel value reader declines */
    return mizu_interop_read_mode(
      buf, len, consume_foreign ? IX_REFS_DECLINE : IX_REFS_RESOLVE
    );
  case MIZU_CODEC_MAGIC:
    return mizu_codec_read(buf, len);
  default:
    if (mizu_stream_is_r_private(buf[0]))
      return mizu_view_unserialize_from((unsigned char *) buf, len);
    if (consume_foreign) {
      mizu_decline_foreign(ctx);
      return NULL;
    }
    mizu_stop_python_payload();
  }
}
