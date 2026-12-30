/* The R binding's half of the language seam (mizu.h's mizu_binding). The
   core owns the ring/deque mechanics, the wakes, and the retain-table
   commits; this file owns the payload framing policy and the task
   evaluation. */

#include <stdio.h>
#include <string.h>
#include "mizu.h"
#include "arrow.h"
#include <R_ext/Utils.h>

// The stage guard ----------------------------------------------------------------

/* Wraps each stage hook: arms the attr-qualification verdict cache's
   fresh generation at entry (interop.c) and voids it at exit — the
   eager arm replaces a raise-orphaned generation before the next
   consultation, so no unwind cleanup rides this per-element path (one
   R_ExecWithCleanup per staged element cost the batch verbs ~28%; the
   plain arm is three stores). Re-entrant by
   construction — the non-struct Arrow path re-enters the stage hook, whose
   arm simply starts another generation (the outer stage resumes
   disarmed, computing fresh, as it always has). Also resets the
   by-reference mark list at entry: the list is one stage's emission
   record (the pin-and-no-keeperless signal, the worker's emitted-set for
   the argument-loan release), so a view marked by an earlier send must
   not stay referenced by it — the serialize-fallback reset alone left
   every REF-tier / remote-leaf mark pinned across all later stages. */
typedef int (*mizu_stage_impl_fn)(void *, mizu_slot_hdr *, unsigned char *,
                                  uint32_t, mizu_handle *, void *);

/* Opt-in: any stage outside a batch verb self-arms per invocation below,
   so a forgotten verb degrades, never goes unsafe. */
static int stage_batch_mode;

void mizu_stage_batch_begin(void) {
  stage_batch_mode = 1;
  mizu_interop_stage_arm();
}

void mizu_stage_batch_end(void) {
  mizu_interop_stage_disarm();
  stage_batch_mode = 0;
}

void mizu_stage_batch_clean(void *ignored) {
  (void) ignored;
  mizu_stage_batch_end();
}

/* Outside batch mode the guard's per-stage arm already scopes the
   re-entry. */
void mizu_stage_temp_begin(mizu_qc_scope *s) {
  if (stage_batch_mode) {
    mizu_interop_stage_push(s);
  } else {
    s->gen = 0;
  }
}

void mizu_stage_temp_end(const mizu_qc_scope *s) {
  if (s->gen != 0) mizu_interop_stage_pop(s);
}

static int mizu_stage_guard(mizu_stage_impl_fn fn, void *obj,
                            mizu_slot_hdr *hdr, unsigned char *payload,
                            uint32_t inline_max, mizu_handle *h, void *ctx) {
  mizu_zc_ref_reset();
  if (stage_batch_mode) return fn(obj, hdr, payload, inline_max, h, ctx);
  mizu_interop_stage_arm();
  const int rc = fn(obj, hdr, payload, inline_max, h, ctx);
  mizu_interop_stage_disarm();
  return rc;
}

// Channel stage -------------------------------------------------------------------

/* The channel's tier dispatch: frame x as (hdr, payload) — payload capacity
   inline_max — retaining through the handle's services (the core commits the
   staging entry on success). Raises on failure, never returns nonzero. */
static int mizu_r_stage_channel_impl(void *obj, mizu_slot_hdr *hdr,
                                     unsigned char *payload,
                                     uint32_t inline_max,
                                     mizu_handle *h, void *ctx) {
  SEXP x = (SEXP) obj;
  mizu_r_handle *rh = (mizu_r_handle *) ctx;
  if (x == rh->err_cond) {
    /* the peer shim's err send (mizu_channel_send_error): frame the
       condition as an 'I' err stream INLINE, whatever the peer's language
       — the pointer match (one compare, cleared as it matches) bypasses
       the value codec choice below. Bounded by construction; pins
       nothing. */
    rh->err_cond = NULL;
    size_t en = mizu_interop_write_err_scoped(payload, inline_max, x);
    hdr->kind = MIZU_KIND_INLINE;
    hdr->len = (uint32_t) en;
    hdr->aux = MIZU_AUX_F_KEEPERLESS;
    return 0;
  }
  /* the reader-language state (one predicted branch per stage): foreign
     handles write interop only, filter the zero-copy tiers by the peer's
     capability mask, and stage top-level length-1 atomics as the 'I'
     scalar tags; same-language handles run the private tiers */
  const int foreign = mizu_r_peer_foreign(rh);
  /* one raw probe per stage: the returned code drives the core's raw-tier
     reservation below (0 on the NIL / REF / STR1 / codec paths) */
  size_t rawlen;
  int rawtype = mizu_raw_type(x, &rawlen);
  int tables = 0;

  /* NULL is the immediate kind — no serialize pass, no receive alloc */
  if (x == R_NilValue) {
    hdr->kind = MIZU_KIND_NIL;
    hdr->len = 0;
    hdr->aux = 0;
    return 0;
  }
  if (foreign && !ANY_ATTRIB(x) && !Rf_isS4(x) &&
      (TYPEOF(x) == LGLSXP || TYPEOF(x) == INTSXP ||
       TYPEOF(x) == REALSXP || TYPEOF(x) == CPLXSXP) && XLENGTH(x) == 1) {
    /* a top-level length-1 attribute-free atomic stages as the 'I'
       scalar tag (inline at RAWVEC's cost) — R scalars reach Python as
       scalars, top level and nested alike */
    size_t n = mizu_interop_write_scoped(payload, inline_max, x, NULL,
                                         rh->peer_caps);
    if (n == 0 || n > inline_max)
      Rf_error("mizu: interop scalar staging failed");
    hdr->kind = MIZU_KIND_INLINE;
    hdr->len = (uint32_t) n;
    hdr->aux = MIZU_AUX_F_KEEPERLESS;
    return 0;
  }
  if (rawtype == 0) {
    /* a raw-typed value is never ALTREP or an external pointer, so none of
       these probes can match one: the scalar path skips them all */
    if (mizu_tensor_check(x)) {
      mizu_tensor_stage_r(x, hdr, payload, inline_max, h, rh, rh->peer_caps,
                          foreign);
      return 0;
    }
    if (mizu_arrow_check(x)) {
      /* an Arrow frame stages off the Arrow buffers via the core writer —
         one MIZL region past the size gate, one 'I' stream at or under it;
         the frame grammar's own path, ahead of the value tiers (an
         ArrowTabular environment would otherwise serialize) */
      mizu_arrow_stage_r(x, hdr, payload, inline_max, h, rh, rh->peer_caps,
                         mizu_r_stage_channel);
      return 0;
    }
    if (mizu_zc_ref_stage(hdr, payload, inline_max, x, foreign,
                          rh->peer_caps)) {
      /* a mizu-native view crosses by reference (REF) at any size — required
         once SHM_VEC views exist: the serialize-hook fallback resolves
         uncounted, and the producer could recycle under the far side's view;
         the pin is the view itself. The foreign filter runs ahead of the
         claim (the claim marks the region REFHELD): a view whose layout the
         peer cannot wrap takes the interop writer below as a value copy
         off the shared pages. */
      mizu_r_pin(h, rh, x);
      return 0;
    }
  }
  if (rawtype != 0) {
    /* the raw tiers (mizu_stage_raw, the core's policy): RAWVEC inline, the
       arena copy, or the flat SHM_VEC layout. Bare bytes skip the serialize
       pass here and the parse at the far end, and nothing is pinned (no
       identifier can ride along). A NULL reservation falls to the
       serialized tiers below. */
    unsigned char *dst = mizu_stage_raw(h, rawlen, rawtype, hdr, payload,
                                       inline_max);
    if (dst != NULL) {
      memcpy(dst, mizu_vec_ptr(x), rawlen);
      return 0;
    }
  } else if (foreign) {
    mizu_ix_decline rec = { 0, "", "", "" };
    const mizu_str1_result s1 =
      mizu_interop_str1_foreign(hdr, payload, inline_max, x, &rec);
    switch (s1) {
    case MIZU_STR1_STAGED: return 0;
    case MIZU_STR1_DECLINE:
      mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    case MIZU_STR1_NO: break;
    }
  }
  if (!foreign && mizu_str1_stage(hdr, payload, inline_max, x)) {
    /* a length-1 string's bytes are self-contained: pin nothing */
    return 0;
  } else if (!foreign &&
             mizu_zc_stage_same(hdr, payload, x, inline_max, h, rh,
                                rh->peer_caps, 1, &tables)) {
    /* eligible objects past the budget go straight to SHM_VEC, skipping
       the arena: arena receive pays a full unserialize and a chunk can
       never hold a view (chunk lifetime tracks ring advance). The churn
       gate (Linux-only): while lent regions prove consumer views outlive
       their traffic, the copy tiers below are cheaper — the arena and
       SHM_RAW surrender deterministically, where a fresh SHM_VEC region
       per message would pile up in the ledger */
    return 0;
  }
  if (foreign) {
    size_t total;
    mizu_view_layout_plan plan = { 0 };
    if (mizu_zc_eligible_foreign(x, inline_max, &total, rh->peer_caps, &plan) &&
        (plan.leaf_tree || !mizu_handle_churn(h))) {
      /* the foreign zero-copy gate: the baseline layouts plus whatever the
         peer's capability mask advertises; the layout write builds the
         validity-bitmap section for the foreign reader's Arrow exports */
      mizu_stage_reap(h);
      mizu_zc_stage(hdr, payload, x, total, h, rh, 1, &plan);
      return 0;
    }
    /* interop only on a foreign handle: a decline raises at send with
       the walk's record (the private streams are unreadable by that
       peer by definition). Within the inline budget the stream pins
       nothing and claims keeperless; past it, the arena then a region
       retain like any codec stream. */
    mizu_ix_decline rec;
    size_t n = mizu_interop_write_scoped(payload, inline_max, x, &rec,
                                         rh->peer_caps);
    if (n == 0) mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    mizu_payload_stage_interop(hdr, payload, inline_max, x, n, h,
                               rh->peer_caps);
    return 0;
  }
  /* the compact codec ahead of R_Serialize (payload.c): a codec stream
     is self-contained — the writer rejects ALTREP, so no hook-emitted
     view identifier can ride along — and pins nothing. A serialize stream
     pins only when the emit hook fired during the pass (a nested view
     rides by reference); unpinned, it claims keeperless inline. */
  size_t n = mizu_codec_write(payload, inline_max, x);
  int self_contained = n != 0;
  if (!self_contained) {
    /* a nested ArrowTabular crosses as the codec's frame leaf (same
       language only — the foreign branch returned above) */
    if (mizu_frame_tier(hdr, payload, inline_max, x, h, rh, rh->peer_caps,
                        tables))
      return 0;
    mizu_zc_ref_reset();
    n = mizu_serialize_bounded(payload, inline_max, x);
  }
  if (self_contained) {
    mizu_payload_stage_codec(hdr, payload, inline_max, x, n, h);
    return 0;
  }
  mizu_payload_stage_serialize(hdr, payload, inline_max, x, n, h, ctx,
                               n <= (size_t) inline_max);
  return 0;
}

int mizu_r_stage_channel(void *obj, mizu_slot_hdr *hdr,
                         unsigned char *payload, uint32_t inline_max,
                         mizu_handle *h, void *ctx) {
  return mizu_stage_guard(mizu_r_stage_channel_impl, obj, hdr, payload,
                          inline_max, h, ctx);
}

/* The batch-verb sink (recv_batch_fn / collect_all_fn): anchor each read
   product in a pre-PROTECTed VECSXP as it is delivered, so no SEXP sits
   unprotected across the next read's allocations. SET_VECTOR_ELT does
   not allocate. */
void mizu_vec_sink(void *ctx, size_t i, void *obj) {
  SET_VECTOR_ELT((SEXP) ctx, (R_xlen_t) i, (SEXP) obj);
}

// Read-hook containment -----------------------------------------------------------

/* R's longjmp is the only out-of-band escape a read hook has (a corrupt-
   payload guard, an R_Unserialize resource raise): the core learns the
   consume intent only from a returned read, so an escaping raise leaves the
   slot at the ring head and every later receive re-raises — the wedge the
   foreign-decline arm already handles in-band. Contain the hook body and
   convert: the channel consumes the slot and stashes the caught condition
   on the handle's decline slot (the mizu_decline_foreign shape generalized;
   the recv veneer signals it ahead of chan_raise). The pool returns NULL
   without CONSUME — pymizu's deliberate trade-off ("a freed result slot is
   a separate decision"), the result slot staying published-but-unread for
   the task finalizer — with the same stash for the collect veneers to
   signal in place of the core's generic read-failure record. */
typedef void *(*mizu_read_impl_fn)(const mizu_slot_hdr *, uint32_t,
                                   const unsigned char *, size_t,
                                   mizu_read_ctx *);
typedef struct {
  mizu_read_impl_fn fn;
  const mizu_slot_hdr *hdr;
  uint32_t kind;
  const unsigned char *payload;
  size_t limit;
  mizu_read_ctx *ctx;
  void *out;
  int failed;
  SEXP cond;
} mizu_read_catch_s;

static SEXP mizu_read_catch_body(void *d) {
  mizu_read_catch_s *c = (mizu_read_catch_s *) d;
  c->out = c->fn(c->hdr, c->kind, c->payload, c->limit, c->ctx);
  return R_NilValue;
}

static SEXP mizu_read_catch_handler(SEXP cond, void *d) {
  mizu_read_catch_s *c = (mizu_read_catch_s *) d;
  c->failed = 1;
  c->cond = cond;
  return R_NilValue;
}

static void mizu_read_toplevel_run(void *d) {
  (void) mizu_read_catch_body(d);
}

/* The stash is a SET_VECTOR_ELT only: nothing allocates between the catch
   and the store. */
static void *mizu_read_guard(mizu_read_impl_fn fn,
                             const mizu_slot_hdr *hdr, uint32_t kind,
                             const unsigned char *payload, size_t limit,
                             mizu_read_ctx *ctx, int consume) {
  mizu_read_catch_s c = {
    fn, hdr, kind, payload, limit, ctx, NULL, 0, R_NilValue
  };
  /* the catch is R_ToplevelExec, not R_tryCatchError: it restores the
     protect stack across the jump at context cost only (~0.1 us against
     ~6-9 us for the handler form — this is a hot verb) */
  if (R_ToplevelExec(mizu_read_toplevel_run, &c)) return c.out;
  /* the cold path alone captures the condition: re-run under the handler
     form — a deterministic guard or resource raise re-raises identically
     (the read's partial side effects are idempotent: a cached open, the
     GC-balanced wire loans), a transient one simply succeeds now */
  R_tryCatchError(mizu_read_catch_body, &c, mizu_read_catch_handler, &c);
  if (!c.failed) return c.out;
  mizu_r_handle *rh = (mizu_r_handle *) ctx->binding_ctx;
  SET_VECTOR_ELT(rh->prot, rh->decline_slot, c.cond);
  if (consume) ctx->flags |= MIZU_READ_CONSUME;
  return NULL;
}

// Channel read --------------------------------------------------------------------

/* The transport has already resolved an arena-referencing frame to its byte
   range (payload, limit), so the ARENA / channel RAWSPILL kinds below read
   resolved bytes — the arena base never leaves the transport. */
static void *mizu_r_read_channel_impl(const mizu_slot_hdr *hdr, uint32_t kind,
                                      const unsigned char *payload,
                                      size_t limit,
                                      mizu_read_ctx *ctx) {
#ifdef MIZU_TEST_HOOKS
  mizu_test_read_kind_mutation(hdr);
#endif
  if (kind == MIZU_KIND_ARENA) {
    /* resolved stream bytes; limit is the arena-validated length */
    return (void *) mizu_stream_read(payload, limit, ctx, 1);
  }
  if (kind == MIZU_KIND_RAWSPILL) {
    /* resolved RAWVEC bytes (the pool's region framing of this kind is
       read in mizu_payload_read) */
    int type = (int) hdr->aux;
    size_t elt = mizu_view_sizeof_elt(type);
    const uint32_t len = hdr->len;
    if (elt == 0 || len > limit || len % elt != 0)
      Rf_error("mizu: corrupt payload slot");
    SEXP y = mizu_wire_alloc(type, (R_xlen_t) (len / elt));
    memcpy(mizu_vec_ptr(y), payload, len);
    return (void *) y;
  }
  return mizu_payload_read(hdr, kind, payload, (uint32_t) limit, ctx, 1);
}

/* The registered read_fn: the contained form of the above (CONSUME on a
   caught raise — a channel slot cannot be left to wedge the ring). The
   trivial tiers stay unguarded: NIL / STR1 / RAWVEC / RAWSPILL have no
   unserialize and no layout walk — only a catastrophic allocation failure
   could raise there, and that stays the unhandled case (pymizu's
   MemoryError carve-out alike) — so the hot verbs pay no context cost. */
void *mizu_r_read_channel(const mizu_slot_hdr *hdr,
                          const unsigned char *payload, size_t limit,
                          mizu_read_ctx *ctx) {
  const uint32_t kind = hdr->kind;
  switch (kind) {
  case MIZU_KIND_NIL:
  case MIZU_KIND_STR1:
  case MIZU_KIND_RAWVEC:
  case MIZU_KIND_RAWSPILL:
    return mizu_r_read_channel_impl(hdr, kind, payload, limit, ctx);
  default:
    return mizu_read_guard(mizu_r_read_channel_impl, hdr, kind, payload, limit,
                           ctx, 1);
  }
}

// Pool stage --------------------------------------------------------------------

/* The task stream's INLINE stamp: no keeperless claim (inert on task
   entries), and the submit-side handoff pin when the write emitted a
   by-reference leaf. */
static int pool_task_stamp_inline(mizu_slot_hdr *hdr, size_t n,
                                  mizu_handle *h, mizu_r_handle *rh,
                                  SEXP spec) {
  hdr->kind = MIZU_KIND_INLINE;
  hdr->len = (uint32_t) n;
  hdr->aux = 0;
  if (mizu_zc_ref_fired())
    mizu_r_pin(h, rh, spec);
  return 0;
}

/* Serves task payloads at submit and result payloads at publish — a pool
   has no arena, so out-of-line frames are always named regions. Raises on
   failure, never returns nonzero. */
static int mizu_r_stage_pool_impl(void *obj, mizu_slot_hdr *hdr,
                                  unsigned char *payload,
                                  uint32_t inline_max,
                                  mizu_handle *h, void *ctx) {
  mizu_r_handle *rh = (mizu_r_handle *) ctx;
  if ((SEXP) obj == rh->spec) {
    /* the spec submit (mizu_pool_submit_spec / the map's runner submit):
       frame the task stream off the spec's components — one pointer
       compare (cleared as it matches) ahead of the value framing, the
       err_cond pattern. A raise inside the write (a non-portable
       argument) leaves nothing dangling: the field is already cleared,
       and the publish path never sets it. */
    rh->spec = NULL;
    SEXP spec = (SEXP) obj;
    const uint32_t spec_kind = rh->spec_kind;
    rh->spec_kind = 0;
    uint32_t target = MIZU_IDENT_LANG(rh->worker_ident);
    size_t n;
    if (spec_kind == MIZU_IX_TASK_RUNNER) {
      /* a map runner spec (name, ordinal, generation, seed): the kind-2
         stream, bounded by MIZU_NAME_MAX — always inline */
      const size_t expected = mizu_interop_runner_size(
        VECTOR_ELT(spec, 0), VECTOR_ELT(spec, 3));
      if (expected == 0 || expected > (size_t) inline_max)
        Rf_error("mizu: map runner stream exceeds the entry budget");
      n = mizu_interop_write_runner(
        payload, expected, VECTOR_ELT(spec, 0),
        (uint32_t) Rf_asReal(VECTOR_ELT(spec, 1)),
        (uint32_t) Rf_asReal(VECTOR_ELT(spec, 2)), VECTOR_ELT(spec, 3),
        target, rh->spec_ident);
#ifdef MIZU_TEST_HOOKS
      mizu_test_interop_short_rewrite(&n, MIZU_TEST_INTEROP_SHORT_RUNNER);
#endif
      if (n != expected)
        Rf_error("mizu: map runner write mismatch");
      hdr->kind = MIZU_KIND_INLINE;
      hdr->len = (uint32_t) n;
      hdr->aux = 0;
      return 0;
    }
    mizu_ix_decline rec;
    mizu_ix_plan plan = { 0 };
    const uint32_t caps = MIZU_IDENT_CAPS(rh->worker_ident);
    /* one record walk — the optimistic write flips to
       count-only at the first SHM_VEC candidate, so a candidate-free
       inline spec completes in a single walk. Selection is arithmetic
       over the recorded subtree sizes (the first candidate
       whose remainder fits), never a size pass per candidate */
    size_t total = 0;
    const mizu_ixw_status total_rc = mizu_interop_write_task_scoped(
      payload, inline_max, spec, target, rh->spec_ident, &rec, h, caps,
      inline_max, R_NilValue, 0, 0, &plan, &total);
    if (total_rc == IXW_DECLINE)
      mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    if (total_rc != IXW_OK) Rf_error("mizu: task sizing write abandoned");
    SEXP zc_node = R_NilValue;
    size_t zc_size = 0;
    int zc_index = -1;
    for (int i = 0; i < plan.ncand; i++) {
      if (plan.size[i] <= total) {
        const size_t base = total - plan.size[i];
        if (base <= (size_t) inline_max &&
            MIZU_IX_ZC_RESERVE <= (size_t) inline_max - base) {
          zc_node = plan.cand[i];
          zc_size = plan.zc_size[i];
          zc_index = i;
          break;
        }
      }
    }
    if ((plan.has_ref || zc_node != R_NilValue) && !(caps & MIZU_CAP_TASKREF))
      /* fail locally rather than remotely — a remote failure loses
         the work to a task error stream */
      mizu_stop_not_portable(
        "args",
        "the pool's workers cannot read by-reference task arguments",
        "upgrade the workers' binding");
    if (zc_node != R_NilValue) {
      const mizu_ixw_status write_rc = mizu_interop_write_task_scoped(
        payload, inline_max, spec, target, rh->spec_ident, &rec, h, caps,
        inline_max, zc_node, zc_size, 0, &plan, &n);
#ifdef MIZU_TEST_HOOKS
      mizu_test_interop_short_rewrite(&n, MIZU_TEST_INTEROP_SHORT_TASK);
#endif
      if (write_rc == IXW_DECLINE)
        mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
      if (write_rc == IXW_OK) {
        const size_t base = total - plan.size[zc_index];
        if (plan.zc_ref_size == 0 || plan.zc_ref_size > SIZE_MAX - base ||
            n != base + plan.zc_ref_size || n > (size_t) inline_max)
          Rf_error("mizu: task write mismatch");
        return pool_task_stamp_inline(hdr, n, h, rh, spec);
      }
      /* a mid-write checkout failure (a churn race): re-run by value,
         never a partial stream */
    }
    if (plan.ncand == 0 && total <= (size_t) inline_max) {
      /* one walk: the record walk's write is the stream */
      return pool_task_stamp_inline(hdr, total, h, rh, spec);
    }
    /* candidates recorded, none fitting (or the zc write abandoned): the
       record walk counted the by-value stream — rewrite it inline, or
       spill it at the recorded size */
    if (total <= (size_t) inline_max) {
      const mizu_ixw_status write_rc = mizu_interop_write_task_scoped(
        payload, inline_max, spec, target, rh->spec_ident, &rec, h, caps,
        inline_max, R_NilValue, 0, 1, NULL, &n);
#ifdef MIZU_TEST_HOOKS
      mizu_test_interop_short_rewrite(&n, MIZU_TEST_INTEROP_SHORT_TASK);
#endif
      if (write_rc == IXW_DECLINE)
        mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
      if (write_rc != IXW_OK) Rf_error("mizu: task by-value write abandoned");
      if (n != total)
        Rf_error("mizu: task write mismatch");
      return pool_task_stamp_inline(hdr, n, h, rh, spec);
    }
    mizu_payload_spill_task(hdr, payload, spec, target, rh->spec_ident,
                            total, h, caps, inline_max);
    if (mizu_zc_ref_fired())
      mizu_r_pin(h, rh, spec);
    return 0;
  }
  /* an Arrow frame stages off the Arrow buffers via the core writer — one
     MIZL region past the size gate, one 'I' stream at or under it;
     same-language only (the foreign test mirrors payload.c's), so the
     foreign result policy and its pre-flight gate stay
     byte-identical. The capability word is this build's: a task frame is
     same-language by construction. In practice this serves results — a
     submitted table is always nested in the list(expr, args) payload and
     rides the codec's frame leaf instead */
  const int foreign = mizu_r_peer_foreign(rh);
  if (!foreign && mizu_tensor_check((SEXP) obj)) {
    mizu_tensor_stage_r((SEXP) obj, hdr, payload, inline_max, h, rh,
                        MIZU_R_CAPS, 0);
    return 0;
  }
  if (!foreign && mizu_arrow_check((SEXP) obj)) {
    mizu_arrow_stage_r((SEXP) obj, hdr, payload, inline_max, h, rh,
                       MIZU_R_CAPS, mizu_r_stage_pool);
    return 0;
  }
  mizu_payload_stage(hdr, payload, inline_max, (SEXP) obj, h, rh);
  return 0;
}

int mizu_r_stage_pool(void *obj, mizu_slot_hdr *hdr,
                      unsigned char *payload, uint32_t inline_max,
                      mizu_handle *h, void *ctx) {
  return mizu_stage_guard(mizu_r_stage_pool_impl, obj, hdr, payload,
                          inline_max, h, ctx);
}

// Pool read (collect) ------------------------------------------------------------

/* The scan sizes the anchor to the batch (one push per collected task: the
   read's product or its failure box), PROTECTs it across the batch, and
   resets the static under unwind protection. */
static SEXP mizu_r_batch_anchor;
static R_xlen_t mizu_r_batch_n;
static R_xlen_t mizu_r_batch_cap;

void mizu_r_batch_anchor_set(SEXP anchor) {
  mizu_r_batch_anchor = anchor;
  mizu_r_batch_n = 0;
  mizu_r_batch_cap = anchor == NULL ? 0 : XLENGTH(anchor);
}

void mizu_r_batch_anchor_push(SEXP v) {
  if (mizu_r_batch_n >= mizu_r_batch_cap)
    Rf_error("mizu: internal: batch anchor capacity exceeded");
  SET_VECTOR_ELT(mizu_r_batch_anchor, mizu_r_batch_n++, v);
}

/* ctx->outcome carries the terminal state: OK/ERR read the payload frame
   (ERR's is the flattened transport condition), CANCEL/DIED carry no payload
   and build the binding's error object from the claimant record. Non-OK
   outcomes come back boxed in a mizu_caught list — the marker the collect
   veneer branches on (a task value that is itself a condition stays bare).
   The product is unprotected: the core's claim tail allocates nothing before
   the verb returns it (in a batch collect the anchor above roots it). */
static void *mizu_r_read_pool_impl(const mizu_slot_hdr *hdr, uint32_t kind,
                                   const unsigned char *payload,
                                   size_t limit, mizu_read_ctx *ctx) {
#ifdef MIZU_TEST_HOOKS
  mizu_test_read_kind_mutation(hdr);
#endif
  switch (ctx->outcome) {
  case MIZU_RS_OK:
    /* no consume_foreign: a foreign worker's result is an 'I' stream the
       dispatch reads; another language's private frame is corruption
       here — raise in place rather than consume */
    return mizu_payload_read(hdr, kind, payload, (uint32_t) limit, ctx, 0);
  case MIZU_RS_ERR: {
    SEXP cond = mizu_payload_read(hdr, kind, payload, (uint32_t) limit, ctx, 0);
    if (cond == NULL) return NULL;              /* ctx->gone set */
    return mizu_caught(cond);
  }
  case MIZU_RS_DIED:
    return mizu_caught_died((int) ctx->died_slot, (double) ctx->died_pid,
                            "mizu: worker died while executing this task");
  case MIZU_RS_LOST:
    /* the claimant published LOST itself (no death verdict), so ctx
       carries no claimant record */
    return mizu_caught_cond("mizu_error_task_lost",
                            "mizu: task lost: payload region vanished");
  case MIZU_RS_CANCEL:
    return mizu_caught_cond("mizu_error_cancelled",
                            "mizu: task cancelled or pool stopped");
  }
  return NULL;
}

/* The registered read_fn: the contained form of the above (no CONSUME on a
   caught raise — the result slot stays published for the task finalizer,
   pymizu's deliberate pool choice; the stash surfaces at the collect
   veneers). The trivial tiers stay unguarded, as the channel's: a NIL
   header also stands in for the CANCEL / DIED / LOST outcomes, whose
   caught-box builds cannot raise short of allocation failure. The anchor
   push is the batch collect's rooting (above); the compare is the single
   collect's only cost. */
void *mizu_r_read_pool(const mizu_slot_hdr *hdr, const unsigned char *payload,
                       size_t limit, mizu_read_ctx *ctx) {
  void *v;
  const uint32_t kind = hdr->kind;
  switch (kind) {
  case MIZU_KIND_NIL:
  case MIZU_KIND_STR1:
  case MIZU_KIND_RAWVEC:
  case MIZU_KIND_RAWSPILL:
    v = mizu_r_read_pool_impl(hdr, kind, payload, limit, ctx);
    break;
  default:
    v = mizu_read_guard(mizu_r_read_pool_impl, hdr, kind, payload, limit,
                        ctx, 0);
  }
  if (mizu_r_batch_anchor != NULL && v != NULL)
    mizu_r_batch_anchor_push((SEXP) v);
  return v;
}

// Pool exec ---------------------------------------------------------------------

/* The task evaluator: one wire payload — list(expr, named args) — with the
   arguments bound into a fresh unhashed frame under the base environment
   (MIZU_POOL_PROT_EVAL, set by mizu_pool_set_eval). Two error disciplines,
   chosen by the caller, and both cover the frame decode as well as the eval: a
   task-frame decode failure is the task's ERR, never worker death. The
   worker loop's hot path (catching = 0) arms no handler at all: the
   execution recovery marker (mizu_pool_exec_recovery_mark) rides the whole
   exec — set at entry,
   cleared at every normal return — so a user error anywhere in the body
   longjmps out of mizu_pool_step with the task's identity recorded (the
   core's pool_execute writes the cur_* sink fields ahead of the exec
   call), and worker_main publishes the caught condition as this task's
   ERR result through mizu_pool_run_outcome; the marker is what separates
   those errors from infrastructure failure, which stays fatal. The set
   and the clear are catching = 0 only: the core defines in_eval and the
   cur_* fields as the outermost unwind-path eval's identity, so a nested
   exec must neither set nor clear — a naive clear-on-every-return would
   strip the mark from an outer task that collected a sibling handle and
   then raised, degrading its own ERR to worker death. Help mode and
   nested submit's inline execute (catching = 1) run inside a task's own
   evaluation, where an escaping error would land in the wrong task's
   frames: they contain the decode and the eval alike in R_tryCatchError
   and pay its R-closure trampoline. */
struct mizu_task_ctx {
  SEXP prot;                      /* the pool prot chain */
  const mizu_slot_hdr *hdr;
  const unsigned char *payload;
  size_t limit;
  mizu_read_ctx *ctx;
  mizu_result_sink *sink;
  uint64_t *identp;               /* this exec's submitter-identity word */
  mizu_exec_fail_mode fail;       /* test-only decode failure mode */
  int died;                       /* decode: the enqueuer's region is gone */
  int ok;                         /* 0 once the catch handler has fired */
};

static SEXP pool_task_handler(SEXP cond, void *data) {
  ((struct mizu_task_ctx *) data)->ok = 0;
  return cond;
}

uint64_t mizu_curpool_ident;

/* The entry's byte span for the task-magic dispatch: INLINE,
   RAWVEC and STR1 in place; a SHM_RAW entry opened first through the
   read ctx's open cache (a spilled task stream's offsets are stream
   offsets, not entry-payload offsets). Legit task frames are codec or
   serialize streams on INLINE / SHM_RAW, so the inline byte tiers carry
   only crafted entries; RAWSPILL is skipped (its bytes are vector data,
   not a stream). NULL for every other kind, and for a vanished region
   (ctx->gone set). */
static const unsigned char *pool_entry_bytes(const mizu_slot_hdr *hdr,
                                             const unsigned char *payload,
                                             size_t limit,
                                             mizu_read_ctx *ctx,
                                             size_t *out_len) {
  switch (hdr->kind) {
  case MIZU_KIND_INLINE:
  case MIZU_KIND_RAWVEC:
  case MIZU_KIND_STR1: {
    /* one read, bounded to the slot: a crafted entry must not over-state
       the span handed to the interop cursor */
    const uint32_t len = hdr->len;
    if (len > limit) return NULL;
    *out_len = len;
    return payload;
  }
  case MIZU_KIND_SHM_RAW: {
    /* one read of each — the slot is peer-writable */
    const uint32_t len = hdr->len;
    if (len == 0 || len >= MIZU_NAME_MAX) return NULL;
    mizu_shm *shm = mizu_read_region(ctx, payload, len);
    if (shm == NULL) return NULL;         /* ctx->gone set */
    const uint64_t aux = hdr->aux;
    *out_len = aux != 0 && aux <= (uint64_t) shm->size ?
      (size_t) aux : (size_t) shm->size;
    return (const unsigned char *) shm->addr;
  }
  default:
    return NULL;
  }
}

/* The result gate, inside the containment: a foreign result the
   publish could only decline fails the task here (an error stream), never
   the publish. The interop size pass runs first (cheap) — a writable
   value needs no layout walk. Shared by the call and runner task paths. */
static void pool_result_gate(SEXP value, mizu_result_sink *sink,
                             uint64_t ident) {
  if (mizu_ident_foreign(ident) && value != R_NilValue) {
    const uint32_t caps = MIZU_IDENT_CAPS(ident);
    size_t rawlen, total;
    mizu_ix_decline rec = { 0, "", "", "" };
    PROTECT(value);
    if (mizu_raw_type(value, &rawlen) == 0 &&
        mizu_interop_write(NULL, 0, value, &rec, caps) == 0 &&
        !mizu_zc_eligible_foreign(value, sink->inline_max, &total,
                                  caps, NULL))
      mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
    UNPROTECT(1);
  }
}

/* The task-stream path: decode (the submitter identity lands in the ctx
   word ahead of every field read) and eval. Name kind evals the consed call;
   source kind evals each parsed form in order in the fresh frame, the
   result the last form's value — R's eval semantics give the
   trailing-expression convention for free. Ends with the result gate. */
static SEXP pool_task_spec(struct mizu_task_ctx *c,
                           const unsigned char *bytes, size_t blen) {
  *c->identp = MIZU_IDENT(MIZU_LANG_BYTES, 0);
  SEXP base = VECTOR_ELT(c->prot, MIZU_POOL_PROT_EVAL);
  if (TYPEOF(base) != ENVSXP)
    Rf_error("mizu: no evaluator registered on this worker handle");
  int kind;
  SEXP task =
    PROTECT(mizu_interop_exec_task(bytes, blen, base, &kind, c->identp));
  SEXP value = R_NilValue;
  if (kind == MIZU_IX_TASK_NAME) {
    value = Rf_eval(task, R_GlobalEnv);
  } else {
    /* the source closure over its positional arguments — value types all,
       self-evaluating in the call */
    SEXP fn = VECTOR_ELT(task, 0);
    SEXP pos_args = VECTOR_ELT(task, 1);
    SEXP call = PROTECT(Rf_lcons(fn, R_NilValue));
    SEXP tail = call;
    for (R_xlen_t i = 0; i < Rf_xlength(pos_args); i++) {
      SEXP cell = PROTECT(Rf_cons(VECTOR_ELT(pos_args, i), R_NilValue));
      SETCDR(tail, cell);
      tail = cell;
      UNPROTECT(1);
    }
    value = Rf_eval(call, R_GlobalEnv);
    UNPROTECT(1);
  }
  UNPROTECT(1);
  pool_result_gate(value, c->sink, *c->identp);
  return value;
}

/* The mizu namespace and the runner entry, cached on first use on the
   precious root (the arrow_ns pattern — a worker's namespace cannot
   unload, and the lookups otherwise repeat per runner). */
static void runner_ns_cache(void) {
  if (mizu_priv(MIZU_PRIV_RUNNER_NS) != R_NilValue) return;
  SEXP runner_ns =
    PROTECT(R_FindNamespace(Rf_ScalarString(Rf_mkChar("mizu"))));
  SEXP fn_map_runner_ix =
    PROTECT(Rf_findFun(Rf_install("map_runner_ix"), runner_ns));
  mizu_priv_set(MIZU_PRIV_RUNNER_NS, runner_ns);
  mizu_priv_set(MIZU_PRIV_FN_MAP_RUNNER, fn_map_runner_ix);
  UNPROTECT(2);
}

/* The kind-2 (runner) path: decode the region reference and hand it to
   the binding's own runner loop (map_runner_ix takes the unpacked ordinal
   and generation, derives the seed state, and runs mizu:::map_runner against
   the named region). The runner is always same-language as the worker —
   a foreign submitter sends only the region reference. Ends with the
   result gate: the runner's (histories, values) publish is a
   foreign-submitter result like any task's. */
static SEXP pool_task_runner(struct mizu_task_ctx *c,
                             const unsigned char *bytes, size_t blen) {
  *c->identp = MIZU_IDENT(MIZU_LANG_BYTES, 0);
  SEXP dec = PROTECT(mizu_interop_exec_runner(bytes, blen, c->identp));
  runner_ns_cache();
  SEXP call = PROTECT(Rf_lang5(mizu_priv(MIZU_PRIV_FN_MAP_RUNNER),
                               VECTOR_ELT(dec, 0), VECTOR_ELT(dec, 1),
                               VECTOR_ELT(dec, 2), VECTOR_ELT(dec, 3)));
  SEXP value = Rf_eval(call, mizu_priv(MIZU_PRIV_RUNNER_NS));
  UNPROTECT(2);
  pool_result_gate(value, c->sink, *c->identp);
  return value;
}

static SEXP pool_eval_expr(SEXP prot, SEXP expr, SEXP args) {
  SEXP names = PROTECT(Rf_getAttrib(args, R_NamesSymbol));
  R_xlen_t n = Rf_xlength(args);
  if (n > 0 && TYPEOF(names) != STRSXP)
    Rf_error("mizu: corrupt task payload");
  /* eval is the identity on value types: a constant task (the canonical
     trivial task, and every constant result of a nested computation) binds
     no arguments and needs no fresh environment — the per-task R_NewEnv is
     the whole cost here */
  switch (TYPEOF(expr)) {
  case NILSXP: case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP:
  case STRSXP: case RAWSXP: case VECSXP:
    UNPROTECT(1);                    /* names */
    return expr;
  }
  SEXP base = VECTOR_ELT(prot, MIZU_POOL_PROT_EVAL);   /* the eval env */
  if (TYPEOF(base) != ENVSXP)
    Rf_error("mizu: no evaluator registered on this worker handle");
  SEXP env = PROTECT(R_NewEnv(base, 0, 0));
  for (R_xlen_t i = 0; i < n; i++)
    Rf_defineVar(Rf_installTrChar(STRING_ELT(names, i)),
                 VECTOR_ELT(args, i), env);
  SEXP value = Rf_eval(expr, env);
  UNPROTECT(2);                    /* names, env */
  return value;
}

/* Decode + eval as one body: catching mode runs it under R_tryCatchError,
   so a decode error there is this task's ERR, never the outer task's. An
   INLINE codec task frame stream-decodes in place — no list(expr, args)
   materialization, so a constant task allocates nothing on the worker.
   Anything else takes the generic read and its shape check over the
   exec's read ctx: the handle's open cache and the R-side view cache ride
   it. The decode products stay protected inside the body; the eval
   product crosses unprotected to the exec, which anchors it before the
   publish. */
static SEXP pool_task_body(void *data) {
  struct mizu_task_ctx *c = (struct mizu_task_ctx *) data;
  mizu_r_handle *rh = (mizu_r_handle *) c->ctx->binding_ctx;
  /* the per-task reset: non-task frames stash a 0 identity (reads as
     same-language), and a foreign-result publish that raised leaves the
     handle's policy fields set — a later task must not inherit either */
  *c->identp = 0;
  rh->peer_lang = 0;
  rh->peer_caps = 0;
  if (c->fail == MIZU_EXEC_FAIL_DECODE)
    Rf_error("mizu: corrupt task payload");
  if (c->fail == MIZU_EXEC_FAIL_GONE) {
    c->died = 1;
    return R_NilValue;
  }
  size_t blen = 0;
  const unsigned char *bytes =
    pool_entry_bytes(c->hdr, c->payload, c->limit, c->ctx, &blen);
  if (c->ctx->gone) {
    c->died = 1;
    return R_NilValue;
  }
  if (bytes != NULL) {
    if (blen >= MIZU_IX_TASK_OFF_TAG + 1 && bytes[0] == MIZU_INTEROP_MAGIC &&
        bytes[MIZU_IX_TASK_OFF_TAG] == MIZU_IX_TAG_TASK) {
      /* the misroute guard: the target byte at stream offset 3 is
         checked without a cursor — one byte compare between a torn or
         mis-stamped task stream and executing code written for another
         language. Fails with the neutral error stream, never executes */
      if (blen >= MIZU_IX_TASK_OFF_TARGET + 1 &&
          bytes[MIZU_IX_TASK_OFF_TARGET] != MIZU_LANG_R) {
        *c->identp = MIZU_IDENT(MIZU_LANG_BYTES, 0);
        Rf_error("mizu: task language mismatch (the task targets language "
                 "%u, this worker is R)",
                 (unsigned) bytes[MIZU_IX_TASK_OFF_TARGET]);
      }
      /* the kind byte at stream offset 4: kind 2 is the map runner */
      if (blen >= MIZU_IX_TASK_OFF_KIND + 1 &&
          bytes[MIZU_IX_TASK_OFF_KIND] == MIZU_IX_TASK_RUNNER) {
        return pool_task_runner(c, bytes, blen);
      }
      return pool_task_spec(c, bytes, blen);
    }
    if (mizu_is_python_payload(bytes, blen)) {
      /* a foreign private frame ('P'/'Q' or pickle at an R worker): the
         neutral error stream, never a private ERR the submitter could
         not read — the registry test the channel read hook runs */
      *c->identp = MIZU_IDENT(MIZU_LANG_BYTES, 0);
      Rf_error("mizu: task in a foreign private codec");
    }
  }
  const uint32_t kind = c->hdr->kind;
  const uint32_t entry_len = c->hdr->len;
  if (kind == MIZU_KIND_INLINE && entry_len <= c->limit) {
    mizu_codec_task_read task;
    SEXP expr = mizu_codec_read_task(c->payload, (size_t) entry_len, &task);
    if (expr != NULL) {
      PROTECT(expr);
      SEXP args = mizu_codec_read_task_args(&task);
      if (args != NULL) {
        PROTECT(args);
        SEXP value = pool_eval_expr(c->prot, expr, args);
        UNPROTECT(2);              /* expr, args */
        return value;
      }
      UNPROTECT(1);                /* expr */
    }
  }
  /* a spilled private frame reads from the bytes the dispatch already
     resolved — a second open would be a cache probe at best */
  SEXP pl = kind == MIZU_KIND_SHM_RAW && bytes != NULL ?
    mizu_stream_read(bytes, blen, c->ctx, 0) :
    mizu_payload_read(c->hdr, kind, c->payload, (uint32_t) c->limit,
                      c->ctx, 0);
  if (c->ctx->gone) {
    c->died = 1;
    return R_NilValue;
  }
  if (pl == NULL || TYPEOF(pl) != VECSXP || Rf_xlength(pl) != 2 ||
      TYPEOF(VECTOR_ELT(pl, 1)) != VECSXP)
    Rf_error("mizu: corrupt task payload");
  SEXP expr = PROTECT(VECTOR_ELT(pl, 0));
  SEXP args = PROTECT(VECTOR_ELT(pl, 1));
  SEXP value = pool_eval_expr(c->prot, expr, args);
  UNPROTECT(2);                    /* expr, args */
  return value;
}

/* The ERR envelope: the caught condition never crosses as itself — it is
   flattened to a transport condition (condition.c) and framed INLINE where
   it fits, so the publish cannot raise: fail the task, never the worker.
   Framed INLINE directly rather than through the tiered stage: flatten's
   verification pass already guarantees the fit. Below it (a tiny slot holds
   no classed condition inline) the tiered stage carries the terminal
   fallback out of line. Shared by exec's catching paths and the unwind path
   (mizu_pool_run_outcome). */
int mizu_r_publish_err(mizu_result_sink *sink, SEXP cond, uint64_t ident) {
  /* the ERR format keys on the task stream's submitter identity:
     a foreign submitter gets the neutral error stream every binding
     reads — the private flatten would be unreadable there. Bounded by
     construction, INLINE, cannot fail. A same-language submitter (a 0
     stash included) keeps the rich private flatten. The word is the
     caller's: the exec's own on the catching paths, the global on the
     unwind path. */
  if (mizu_ident_foreign(ident)) {
    size_t en = mizu_interop_write_err((unsigned char *) sink->payload,
                                       sink->inline_max, cond);
    return mizu_result_publish_err(sink, (void *) cond, (uint32_t) en);
  }
  SEXP flat =
    PROTECT(mizu_condition_flatten(cond, (size_t) sink->inline_max));
  size_t n =
    mizu_codec_write(sink->payload, (size_t) sink->inline_max, flat);
  const int rc = mizu_result_publish_err(sink, (void *) flat,
                                        n != 0 && n <= (size_t) sink->inline_max ?
                                        (uint32_t) n : 0);
  UNPROTECT(1);
  return rc;
}

/* The evaluating worker's own pool extptr: set per task by the exec hook
   below (multi-handle processes stay correct), restored on every exit,
   cleared by the pool finalizer. Borrowed — no allocation, no precious-list
   entry (R_NilValue at load, set in mizu_pool_init: no constant initializer
   exists for a file-scope SEXP). */
SEXP mizu_curpool_xp;

typedef struct {
  SEXP old_pool;
} pool_curpool_guard;

static void pool_curpool_restore(void *data, Rboolean jump) {
  (void) jump;
  pool_curpool_guard *guard = (pool_curpool_guard *) data;
  mizu_curpool_xp = guard->old_pool;
}

static SEXP pool_task_outcome(void *data);

static SEXP pool_task_caught(void *data) {
  return R_tryCatchError(pool_task_outcome, data, pool_task_handler, data);
}

/* Decode, evaluate and publish as one outcome boundary. Nested execution
   catches around this whole function, so a result-stage longjmp is contained
   by the inner task just as a decode or eval error is. */
static SEXP pool_task_outcome(void *data) {
  struct mizu_task_ctx *c = (struct mizu_task_ctx *) data;
  mizu_r_handle *rh = (mizu_r_handle *) c->ctx->binding_ctx;
  SEXP value = pool_task_body(c);
  if (c->died) {
    mizu_result_publish_lost(c->sink);
    return R_NilValue;
  }
#ifdef MIZU_TEST_HOOKS
  mizu_test_cancel_result_now(c->sink);
#endif
  SEXP v = PROTECT(value);
  mizu_zc_ref_reset();
  int rc;
  if (c->ok) {
    const uint64_t ident = *c->identp;
    if (mizu_ident_foreign(ident)) {
      rh->peer_lang = MIZU_IDENT_LANG(ident);
      rh->peer_caps = MIZU_IDENT_CAPS(ident);
      rc = mizu_result_publish(c->sink, (void *) v);
      rh->peer_lang = 0;
      rh->peer_caps = 0;
    } else {
      rc = mizu_result_publish(c->sink, (void *) v);
    }
  } else {
    rc = mizu_r_publish_err(c->sink, v, *c->identp);
  }
  if (rc < 0) c->ok = -1;
  mizu_zc_ref_reset();
  UNPROTECT(1);
  return R_NilValue;
}

typedef struct {
  mizu_result_sink *sink;
  SEXP cond;
  uint64_t ident;
  int rc;
  int done;
} pool_err_call;

static SEXP pool_err_call_run(void *data) {
  pool_err_call *call = (pool_err_call *) data;
  call->rc = mizu_r_publish_err(call->sink, call->cond, call->ident);
  call->done = 1;
  return R_NilValue;
}

static int pool_exec_infra(mizu_pool *p) {
  mizu_pool_exec_recovery_mark(p, 0);
  return 1;
}

/* The worker's task: the recovery mark rides the whole exec — set here ahead
   of the body, cleared only after the outcome write, both under
   catching = 0 only (the design comment above) — so a longjmp out of the
   body OR out of the OK publish's stage (a deep result's R_CheckStack
   error, a region-create failure), unwinds to worker_main with this
   task's sink mintable through mizu_pool_run_outcome and comes back as
   its ERR result: fail the task, never the worker. */
int mizu_r_exec_pool(const mizu_slot_hdr *hdr, const unsigned char *payload,
                     size_t limit, mizu_result_sink *sink, int catching,
                     mizu_read_ctx *ctx) {
  mizu_pool *p = sink->p;
  mizu_r_handle *rh = (mizu_r_handle *) ctx->binding_ctx;
  if (!catching) mizu_zc_gc_boundary();
  uint64_t ident_word = 0;
  struct mizu_task_ctx c =
    { rh->prot, hdr, payload, limit, ctx, sink,
      catching ? &ident_word : &mizu_curpool_ident, rh->exec_fail, 0, 1 };
  if (!catching) {
    mizu_pool_exec_recovery_mark(p, 1);
  }
  pool_curpool_guard guard = { mizu_curpool_xp };
  mizu_curpool_xp = rh->xp;
  SEXP value;
  if (catching) {
    value = R_UnwindProtect(pool_task_caught, &c, pool_curpool_restore,
                            &guard, NULL);
  } else {
    /* a continuous worker's longjmp lands in mizu_pool_run_outcome, which
       clears the binding; only its normal return restores it here */
    value = pool_task_outcome(&c);
    pool_curpool_restore(&guard, FALSE);
  }
  if (c.ok < 0) return pool_exec_infra(p);
  if (!c.ok) {
    rh->peer_lang = 0;
    rh->peer_caps = 0;
    /* A trace hook can raise after the publish CAS. Only a live claim may
       be replaced by this task's ERR; a completed slot is infrastructure. */
    mizu_task task = mizu_task_make(sink->seq, sink->rs_index);
    const int state = mizu_pool_task_state(p, &task);
    if (state != MIZU_RS_RUNNING && state != MIZU_RS_CANCEL) {
      mizu_zc_ref_reset();
      return pool_exec_infra(p);
    }
    value = PROTECT(value);
    mizu_zc_ref_reset();
    pool_err_call call = { sink, value, *c.identp, 0, 0 };
    if (catching) {
      (void) R_tryCatchError(pool_err_call_run, &call, pool_task_handler, &c);
    } else {
      pool_err_call_run(&call);
    }
    mizu_zc_ref_reset();
    UNPROTECT(1);
    if (!call.done || call.rc < 0) return pool_exec_infra(p);
  }
  if (!catching) {
    mizu_pool_exec_recovery_mark(p, 0);
  }
  return 0;
}

// Pool trace --------------------------------------------------------------------

/* The trace thunk: the core's emit sites call through the handle's
   registration; the R closure rides MIZU_POOL_PROT_TRACE. An error raised here
   longjmps like any infrastructure error at the emit site — never the in-flight
   task's own error, so the recovery mark lifts around the R call (restored on
   return; the emit sites are not the task's computation, its own "done"
   emit at the publish included). */
void mizu_r_trace(mizu_trace_event event, uint64_t task_id, void *ctx) {
  static const char *const events[] = {
    "submit", "start", "done", "error", "drop", "rehome"
  };
  mizu_r_handle *rh = (mizu_r_handle *) ctx;
  SEXP fn = VECTOR_ELT(rh->prot, MIZU_POOL_PROT_TRACE);
  if (TYPEOF(fn) != CLOSXP) return;
  char buf[32];
  snprintf(buf, sizeof(buf), "%u:%llu", (unsigned) (task_id >> 48),
           (unsigned long long) (task_id & ((1ull << 48) - 1)));
  SEXP ev = PROTECT(Rf_mkString(events[event]));
  SEXP tid = PROTECT(Rf_mkString(buf));
  SEXP call = PROTECT(Rf_lang3(fn, ev, tid));
  mizu_pool *p = (mizu_pool *) rh->core;
  const int marked = mizu_pool_exec_recovery_active(p);
  if (marked) mizu_pool_exec_recovery_mark(p, 0);
  Rf_eval(call, R_GlobalEnv);
  if (marked) mizu_pool_exec_recovery_mark(p, 1);
  UNPROTECT(3);
}

// Pin chain ---------------------------------------------------------------------

/* Package-local precious list: one cons cell per pin, chained through the
   handle's prot vector. O(1) push at stage, O(1) tombstone at drop; dead
   cells are spliced lazily at stage time. The cell is the core's opaque
   pin token. Invariant: pinned objects are never R_NilValue (the NIL tier
   pins nothing), so CAR == R_NilValue marks a dead cell. */
#define MIZU_SPLICE_MIN 64   /* dead cells before a splice is considered */

/* Live cells keep their addresses, so outstanding tokens never dangle. Runs
   only at stage time — never in the drop hook, which mutates no chain
   linkage. */
static void pins_splice(mizu_r_handle *rh) MIZU_COLD;
static void pins_splice(mizu_r_handle *rh) {
  SEXP prev = R_NilValue;   /* R_NilValue while no live head cell is seen */
  SEXP cell = VECTOR_ELT(rh->prot, rh->pin_slot);
  uint32_t live = 0;
  while (cell != R_NilValue) {
    SEXP next = CDR(cell);
    if (CAR(cell) == R_NilValue) {
      if (prev == R_NilValue)
        SET_VECTOR_ELT(rh->prot, rh->pin_slot, next);
      else
        SETCDR(prev, next);
    } else {
      prev = cell;
      live++;
    }
    cell = next;
  }
  rh->pins_total = live;
  rh->pins_dead = 0;
}

/* The cons precedes mizu_stage_pin, preserving the longjmp ordering — a
   failed cons abandons the stage with nothing pinned, and rollback pairs
   each committed pin with exactly one drop. The fresh cell is stored into
   the anchored prot slot with no allocation between creation and store. The
   splice gate (at least MIZU_SPLICE_MIN dead, and dead at least half the
   chain) bounds the chain to ~2x live pins between splices. */
void mizu_r_pin(mizu_handle *h, mizu_r_handle *rh, SEXP x) {
  if (x == R_NilValue) Rf_error("mizu: internal: nil pin");
  if (rh->pins_dead >= MIZU_SPLICE_MIN &&
      rh->pins_dead >= rh->pins_total / 2)
    pins_splice(rh);
  SEXP cell = CONS(x, VECTOR_ELT(rh->prot, rh->pin_slot));
  SET_VECTOR_ELT(rh->prot, rh->pin_slot, cell);
  rh->pins_total++;
  mizu_stage_pin(h, (void *) cell);
}

// Interrupt / GC / cache hooks ----------------------------------------------------

/* The check hook: R_CheckUserInterrupt longjmps (never returns nonzero), so
   the abandon-safe-point contract is what makes the call legal through core
   frames. */
int mizu_r_check(void *ctx) {
  (void) ctx;
  R_CheckUserInterrupt();
  return 0;
}

/* Balanced against the stager's mizu_r_pin at every release point (collect,
   the submit after a cancel, slot reuse, the worker keeper sweep, a
   cancelled publish, a rollback, teardown). No allocation and no chain mutation, so safe from extptr
   finalizers; fires only on the handle-owning thread. Dead cells the splice
   never reached die with the extptr's prot at GC. */
void mizu_r_drop(void *ctx, void *pin) {
  SETCAR((SEXP) pin, R_NilValue);
  ((mizu_r_handle *) ctx)->pins_dead++;
}

/* The sweep hook: a pool worker going idle or departing closes its cached
   map contexts' mappings (mizu_map_sweep — the references alone would pin
   each region until a later GC) and drops its map cache — the per-worker
   context env, re-created lazily by mizu_pool_map_cache on the next map. */
void mizu_r_sweep(void *ctx) {
  mizu_map_sweep(ctx);
  SET_VECTOR_ELT(((mizu_r_handle *) ctx)->prot, MIZU_POOL_PROT_MAP, R_NilValue);
}
