/* The R binding's Arrow paths. The R helpers eval inside the transactional
   guarantee — they complete before any shared-state mutation; the core
   stage's capability conjunction is the only caps home, and the size
   pre-gate (the region-span proxy) the binding's one tier choice. */

#include "arrow.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#endif

/* The attributes, if any: the (name, value) pairs, class last through
   Rf_classgets — the object bit follows the class as R's own setAttrib
   maintains it (view.c's apply discipline). */
static void arrow_copy_attrs(SEXP out, SEXP x) {
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP classv = R_NilValue;
  if (TYPEOF(attrs) == VECSXP) {
    SEXP names = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
    for (R_xlen_t i = 0, n = XLENGTH(attrs); i < n; i++) {
      SEXP sym = Rf_installChar(STRING_ELT(names, i));
      if (sym == R_ClassSymbol) { classv = VECTOR_ELT(attrs, i); continue; }
      Rf_setAttrib(out, sym, VECTOR_ELT(attrs, i));
    }
    UNPROTECT(1);                /* names */
  } else {
    for (SEXP a = attrs; a != R_NilValue; a = CDR(a)) {
      if (TAG(a) == R_ClassSymbol) { classv = CAR(a); continue; }
      Rf_setAttrib(out, TAG(a), CAR(a));
    }
  }
  if (classv != R_NilValue) Rf_classgets(out, classv);
  UNPROTECT(1);
}

int mizu_arrow_check(SEXP x) {
  switch (TYPEOF(x)) {
  case ENVSXP:
    return Rf_inherits(x, "ArrowTabular") ||
      Rf_inherits(x, "RecordBatchReader");
  case EXTPTRSXP:
    return Rf_inherits(x, "nanoarrow_array_stream") ||
      Rf_inherits(x, "nanoarrow_array");
  }
  return 0;
}

/* The R helpers, cached on first use on the precious root (they do not
   exist when R_init_mizu runs — the namespace's R code loads after the
   DLL — and the lookups otherwise repeat per send); the namespace itself
   rides the shared memo mizu_r_ns(). Nanoarrow's namespace and entry
   points sit behind its requireNamespace gate, cached by nano_gate only
   for nanoarrow-native inputs. */
static void arrow_ns(void) {
  /* The guard is this path's own slot: verbs_pool.c's map_collect_fn
     populates the namespace memo without the Arrow helpers. */
  if (mizu_priv(MIZU_PRIV_FN_ARROW_NS) != R_NilValue) return;
  SEXP mizu_ns = PROTECT(mizu_r_ns());
  SEXP fn_arrow_ns = PROTECT(Rf_findFun(Rf_install("arrow_ns"), mizu_ns));
  SEXP fn_arrow_stream =
    PROTECT(Rf_findFun(Rf_install("arrow_producer_stream"), mizu_ns));
  SEXP fn_arrow_to_value =
    PROTECT(Rf_findFun(Rf_install("arrow_to_value"), mizu_ns));
  SEXP fn_batches_to_value =
    PROTECT(Rf_findFun(Rf_install("arrow_batches_to_value"), mizu_ns));
  mizu_priv_set(MIZU_PRIV_FN_ARROW_NS, fn_arrow_ns);
  mizu_priv_set(MIZU_PRIV_FN_ARROW_STREAM, fn_arrow_stream);
  mizu_priv_set(MIZU_PRIV_FN_ARROW_TO_VALUE, fn_arrow_to_value);
  mizu_priv_set(MIZU_PRIV_FN_BATCHES_TO_VALUE, fn_batches_to_value);
  UNPROTECT(5);
}

/* fn() in the mizu namespace, the fresh result returned UNPROTECTED. */
static SEXP arrow_call0(SEXP fn) {
  SEXP call = PROTECT(Rf_lang1(fn));
  SEXP out = Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS));
  UNPROTECT(1);
  return out;
}

/* fn(arg) in the mizu namespace, the fresh result returned UNPROTECTED. */
static SEXP arrow_call1(SEXP fn, SEXP arg) {
  SEXP call = PROTECT(Rf_lang2(fn, arg));
  SEXP out = Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS));
  UNPROTECT(1);
  return out;
}

/* fn(arg1, arg2) in the mizu namespace, the fresh result UNPROTECTED. */
static SEXP arrow_call2(SEXP fn, SEXP arg1, SEXP arg2) {
  SEXP call = PROTECT(Rf_lang3(fn, arg1, arg2));
  SEXP out = Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS));
  UNPROTECT(1);
  return out;
}

/* Nanoarrow-native inputs: the first pull evals mizu:::arrow_ns() (its
   error is the "nanoarrow required" text) and caches the namespace and
   entry points it returns. */
static void nano_gate(void) {
  if (mizu_priv(MIZU_PRIV_NANO_NS) != R_NilValue) return;
  arrow_ns();
  SEXP nano_ns = PROTECT(arrow_call0(mizu_priv(MIZU_PRIV_FN_ARROW_NS)));
  SEXP fn_as_stream =
    PROTECT(Rf_findFun(Rf_install("as_nanoarrow_array_stream"), nano_ns));
  SEXP fn_alloc_schema =
    PROTECT(Rf_findFun(Rf_install("nanoarrow_allocate_schema"), nano_ns));
  SEXP fn_alloc_array =
    PROTECT(Rf_findFun(Rf_install("nanoarrow_allocate_array"), nano_ns));
  mizu_priv_set(MIZU_PRIV_NANO_NS, nano_ns);
  mizu_priv_set(MIZU_PRIV_FN_AS_STREAM, fn_as_stream);
  mizu_priv_set(MIZU_PRIV_FN_ALLOC_SCHEMA, fn_alloc_schema);
  mizu_priv_set(MIZU_PRIV_FN_ALLOC_ARRAY, fn_alloc_array);
  UNPROTECT(4);
}

// The held pulled state ------------------------------------------------------

/* A send candidate, pulled: the schema and every batch owned as bare ABI
   structs (pymizu's ixs ownership model), the core handle and the
   batch-pointer array it borrows joining at the open. Behind an extptr
   whose finalizer releases everything — the longjmp backstop for every R
   call that may run while the structs are held (the conversion bails). The
   prot is the unconsumed stream on a non-struct pull, the only state its
   bail needs. The scratch slot header and name buffer serve
   mizu_arrow_stage's (hdr, payload) form — a top-level stage copies the
   SHM_VEC stamp off them, the codec's frame leaf reads only the name. */
typedef struct {
  mizu_arrow *a;              /* NULL until open / once closed */
  ArrowSchema schema;         /* owned; released at the probe on a
                                 non-struct pull (only its format gates) */
  ArrowArray *batches;        /* owned pulled batches */
  size_t nbatches;
  int nonstruct;              /* the schema probe declined a struct */
  int vector;                 /* a bare date64 stream, wrapped for the core */
  ArrowSchema vector_schema;
  ArrowSchema vector_child;
  ArrowSchema *vector_children[1];
  ArrowArray *vector_batches;
  ArrowArray **vector_batch_children;
#ifdef MIZU_DEBUG
  int consumed;
#endif
  const ArrowArray **bp;      /* the pointer array the core reads (at open) */
  mizu_slot_hdr hdr;
  unsigned char name[MIZU_NAME_MAX];
} mizu_arrow_held;

/* The pulled structs released (idempotent): every batch through its own
   release, the schema likewise. A successful self-contained stage reclaims
   them early; one carrying remote leaves leaves them to the finalizer (the
   pin holds the extptr until the consumer is done); the bail's ABI move
   marks its structs with a NULL release; the finalizer takes the rest. */
static void arrow_release_pulled(mizu_arrow_held *hd) {
  for (size_t i = 0; i < hd->nbatches; i++)
    if (hd->batches[i].release != NULL) {
      hd->batches[i].release(&hd->batches[i]);
      hd->batches[i].release = NULL;
    }
  free(hd->batches);
  hd->batches = NULL;
  hd->nbatches = 0;
  free(hd->vector_batches);
  hd->vector_batches = NULL;
  free(hd->vector_batch_children);
  hd->vector_batch_children = NULL;
  if (hd->schema.release != NULL) {
    hd->schema.release(&hd->schema);
    hd->schema.release = NULL;
  }
}

static void arrow_close_core(mizu_arrow_held *hd) {
  if (hd->a != NULL) {
    mizu_arrow_close(hd->a);
    hd->a = NULL;
  }
  free(hd->bp);
  hd->bp = NULL;
}

static void arrow_finish_held(mizu_arrow_held *hd) {
  arrow_close_core(hd);
  arrow_release_pulled(hd);
}

static void mizu_arrow_held_finalize(SEXP xp) {
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(xp);
  if (hd == NULL) return;
  arrow_finish_held(hd);
  free(hd);
  R_ClearExternalPtr(xp);
}

NORET static void arrow_stream_raise(ArrowArrayStream *st) {
  const char *e = st->get_last_error != NULL ? st->get_last_error(st) : NULL;
  Rf_error(
    "mizu: the Arrow stream failed: %s", e != NULL ? e : "unknown error"
  );
}

static void arrow_stream_finalize(SEXP xp) {
  ArrowArrayStream *st = (ArrowArrayStream *) R_ExternalPtrAddr(xp);
  if (st == NULL) return;
  if (st->release != NULL) st->release(st);
  free(st);
  R_ClearExternalPtr(xp);
}

SEXP mizu_arrow_stream_alloc(void) {
  SEXP xp = PROTECT(
    R_MakeExternalPtr(NULL, Rf_install("mizu_arrow_stream"), R_NilValue)
  );
  ArrowArrayStream *st = (ArrowArrayStream *) calloc(1, sizeof *st);
  if (st == NULL) Rf_error("mizu: allocation failure");
  R_SetExternalPtrAddr(xp, st);
  R_RegisterCFinalizerEx(xp, arrow_stream_finalize, TRUE);
  UNPROTECT(1);
  return xp;
}

static SEXP arrow_source_stream(SEXP x) {
  if (TYPEOF(x) == ENVSXP) {
    arrow_ns();
    return arrow_call1(mizu_priv(MIZU_PRIV_FN_ARROW_STREAM), x);
  }
  nano_gate();
  return arrow_call1(mizu_priv(MIZU_PRIV_FN_AS_STREAM), x);
}

/* Sending a stream consumes it: a streaming RecordBatchReader is fully
   materialized at send, source bytes and region resident at once (inherent
   to the one-region design). */
SEXP mizu_arrow_pull(SEXP x) {
  SEXP stream = PROTECT(arrow_source_stream(x));
  ArrowArrayStream *st = (ArrowArrayStream *) R_ExternalPtrAddr(stream);
  SEXP xp = PROTECT(
    R_MakeExternalPtr(NULL, Rf_install("mizu_arrow_held"), stream)
  );
  mizu_arrow_held *hd = (mizu_arrow_held *) calloc(1, sizeof *hd);
  if (hd == NULL) Rf_error("mizu: allocation failure");
  R_SetExternalPtrAddr(xp, hd);
  R_RegisterCFinalizerEx(xp, mizu_arrow_held_finalize, TRUE);
  if (st->get_schema(st, &hd->schema) != 0) arrow_stream_raise(st);
  if (hd->schema.format == NULL || strcmp(hd->schema.format, "+s") != 0) {
    hd->vector = hd->schema.format != NULL &&
      strcmp(hd->schema.format, "tdm") == 0;
    if (!hd->vector) {
      /* a non-struct stream: the bail converts on the unconsumed stream */
      if (hd->schema.release != NULL) {
        hd->schema.release(&hd->schema);
        hd->schema.release = NULL;
      }
      hd->nonstruct = 1;
      UNPROTECT(2);
      return xp;
    }
  }
  size_t cap = 0;
  for (;;) {
    if (hd->nbatches == cap) {
      const size_t ncap = cap != 0 ? 2 * cap : 4;
      ArrowArray *nb =
        (ArrowArray *) realloc(hd->batches, ncap * sizeof(ArrowArray));
      if (nb == NULL) Rf_error("mizu: allocation failure");
      hd->batches = nb;
      cap = ncap;
    }
    ArrowArray *a = &hd->batches[hd->nbatches];
    memset(a, 0, sizeof *a);
    if (st->get_next(st, a) != 0) arrow_stream_raise(st);
    if (a->release == NULL) break;    /* the end of the stream */
    hd->nbatches++;
  }
  /* the stream is consumed: release it C-side (its finalizer no-ops on a
     NULL release) and drop the husk from the prot */
  if (st->release != NULL) {
    st->release(st);
    st->release = NULL;
  }
  R_SetExternalPtrProtected(xp, R_NilValue);
  UNPROTECT(2);
  return xp;
}

int mizu_arrow_nonstruct(SEXP xp) {
  return ((mizu_arrow_held *) R_ExternalPtrAddr(xp))->nonstruct;
}

/* A plain copy of an atomic ALTREP vector, filled through the read-only
   accessors — nanoarrow's string conversions are lazy ALTREP, which the
   codec's plain walk declines; below the frame gate the data is small,
   so the conversion bail trades one bounded copy for the codec's framing.
   The CHARSXP conversions themselves are paid either way (the write walk
   would force them element by element); the copy adds the pointer array. */
static SEXP arrow_plain(SEXP x) {
  const SEXPTYPE ty = TYPEOF(x);
  const R_xlen_t n = XLENGTH(x);
  SEXP out = PROTECT(Rf_allocVector(ty, n));
  if (ty == STRSXP) {
    for (R_xlen_t i = 0; i < n; i++)
      SET_STRING_ELT(out, i, STRING_ELT(x, i));
  } else {
    const size_t elt = mizu_view_sizeof_elt((int) ty);
    unsigned char *dst = (unsigned char *) mizu_vec_ptr(out);
    _Alignas(Rcomplex) unsigned char buf[8192];
    for (R_xlen_t i = 0; i < n; ) {
      R_xlen_t m = (R_xlen_t) (sizeof buf / elt);
      if (m > n - i) m = n - i;
      switch (ty) {
      case LGLSXP: LOGICAL_GET_REGION(x, i, m, (int *) buf); break;
      case INTSXP: INTEGER_GET_REGION(x, i, m, (int *) buf); break;
      case REALSXP: REAL_GET_REGION(x, i, m, (double *) buf); break;
      case CPLXSXP: COMPLEX_GET_REGION(x, i, m, (Rcomplex *) buf); break;
      default:     RAW_GET_REGION(x, i, m, (Rbyte *) buf); break;
      }
      memcpy(dst + (size_t) i * elt, buf, (size_t) m * elt);
      i += m;
    }
  }
  if (ANY_ATTRIB(x)) arrow_copy_attrs(out, x);
  UNPROTECT(1);
  return out;
}

/* The unsupported-struct bail's lazy top-level columns materialized. A list
   column's elements can still arrive lazy — the codec's frame-tier write walk
   serves them through the region accessors. */
static SEXP arrow_materialize(SEXP x) {
  for (R_xlen_t i = 0, n = XLENGTH(x); i < n; i++) {
    SEXP col = VECTOR_ELT(x, i);
    const SEXPTYPE cty = TYPEOF(col);
    if (ALTREP(col) &&
        (cty == STRSXP || cty == LGLSXP || cty == INTSXP ||
         cty == REALSXP || cty == CPLXSXP || cty == RAWSXP)) {
      SEXP plain = PROTECT(arrow_plain(col));
      SET_VECTOR_ELT(x, i, plain);
      UNPROTECT(1);
    }
  }
  return x;
}

SEXP mizu_arrow_value(SEXP xp) {
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(xp);
  MIZU_R_ASSERT(hd != NULL);
  MIZU_R_ASSERT(!hd->consumed);
  MIZU_R_ASSERT(hd->a == NULL);
#ifdef MIZU_DEBUG
  hd->consumed = 1;
#endif
  nano_gate();
  if (hd->nonstruct)
    return arrow_call1(mizu_priv(MIZU_PRIV_FN_ARROW_TO_VALUE),
                       R_ExternalPtrProtected(xp));
  SEXP schema = PROTECT(arrow_call0(mizu_priv(MIZU_PRIV_FN_ALLOC_SCHEMA)));
  memcpy(R_ExternalPtrAddr(schema), &hd->schema, sizeof(ArrowSchema));
  hd->schema.release = NULL;
  SEXP batches = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) hd->nbatches));
  for (size_t i = 0; i < hd->nbatches; i++) {
    SEXP arr = PROTECT(arrow_call0(mizu_priv(MIZU_PRIV_FN_ALLOC_ARRAY)));
    memcpy(R_ExternalPtrAddr(arr), &hd->batches[i], sizeof(ArrowArray));
    hd->batches[i].release = NULL;
    SET_VECTOR_ELT(batches, (R_xlen_t) i, arr);
    UNPROTECT(1);
  }
  SEXP out = PROTECT(
    arrow_call2(mizu_priv(MIZU_PRIV_FN_BATCHES_TO_VALUE), schema, batches));
  SEXP plain = arrow_materialize(out);
  UNPROTECT(3);
  return plain;
}

// The open over a pulled candidate ----------------------------------------------

/* The open: the core borrows the schema, the batch structs, and the
   pointer array — all owned by the held struct, outliving the handle.
   fsize NULL is the lazy open: the string walks and the size pass wait for
   the caller's mizu_arrow_validate, past its remote overrides. */
static arrow_open_rc arrow_open_into(mizu_arrow_held *hd, uint32_t caps,
                                     size_t *fsize) {
  const size_t nb = hd->nbatches;
  hd->a = NULL;
  hd->bp = (const ArrowArray **)
    malloc((nb > 0 ? nb : 1) * sizeof(ArrowArray *));
  if (hd->bp == NULL) return ARROW_OPEN_NOMEM;
  const ArrowSchema *schema = &hd->schema;
  if (hd->vector) {
    if (hd->vector_batches == NULL)
      hd->vector_batches = calloc(nb > 0 ? nb : 1, sizeof(ArrowArray));
    if (hd->vector_batch_children == NULL)
      hd->vector_batch_children =
        malloc((nb > 0 ? nb : 1) * sizeof(ArrowArray *));
    if (hd->vector_batches == NULL || hd->vector_batch_children == NULL) {
      free(hd->bp);
      hd->bp = NULL;
      return ARROW_OPEN_NOMEM;
    }
    memset(&hd->vector_schema, 0, sizeof(hd->vector_schema));
    hd->vector_schema.format = "+s";
    hd->vector_schema.name = "";
    hd->vector_schema.n_children = 1;
    hd->vector_schema.children = hd->vector_children;
    hd->vector_child = hd->schema;
    if (hd->vector_child.name == NULL) hd->vector_child.name = "";
    hd->vector_children[0] = &hd->vector_child;
    schema = &hd->vector_schema;
  }
  for (size_t i = 0; i < nb; i++) {
    if (!hd->vector) {
      hd->bp[i] = &hd->batches[i];
      continue;
    }
    ArrowArray *root = &hd->vector_batches[i];
    root->length = hd->batches[i].length;
    root->n_buffers = 1;
    root->n_children = 1;
    hd->vector_batch_children[i] = &hd->batches[i];
    root->children = &hd->vector_batch_children[i];
    hd->bp[i] = root;
  }
  const mizu_status st = hd->vector
    ? mizu_arrow_open_vector(&hd->a, schema, hd->bp, nb, caps)
    : fsize != NULL
      ? mizu_arrow_open(&hd->a, schema, hd->bp, nb, caps)
      : mizu_arrow_open_lazy(&hd->a, schema, hd->bp, nb, caps);
  if (st != MIZU_OK) {
    free(hd->bp);
    hd->bp = NULL;
    return ARROW_OPEN_DECLINED;
  }
  if (fsize != NULL) *fsize = hd->vector ? 0 : mizu_arrow_size(hd->a);
  return ARROW_OPEN_OK;
}

NORET static void arrow_open_raise(arrow_open_rc rc) {
  if (rc == ARROW_OPEN_NOMEM) Rf_error("mizu: allocation failure");
  mizu_stop_not_portable("the Arrow frame", mizu_last_error_message(), "");
}

arrow_open_rc mizu_arrow_try_open_r(SEXP xp, uint32_t caps, size_t *fsize) {
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(xp);
  const arrow_open_rc rc = arrow_open_into(hd, caps, fsize);
  if (rc == ARROW_OPEN_NOMEM) Rf_error("mizu: allocation failure");
  if (rc != ARROW_OPEN_OK &&
      (hd->vector || mizu_last_error_category() == MIZU_ERRCAT_NOT_PORTABLE))
    arrow_open_raise(rc);
  return rc;
}

void mizu_arrow_open_r(SEXP xp, uint32_t caps, size_t *fsize) {
  const arrow_open_rc rc =
    arrow_open_into((mizu_arrow_held *) R_ExternalPtrAddr(xp), caps, fsize);
  if (rc != ARROW_OPEN_OK) arrow_open_raise(rc);
}

static size_t arrow_ix_value_write(mizu_arrow *a, int vector, uint8_t *dst,
                                   size_t cap, mizu_arrow_warn *warn) {
  if (!vector) return mizu_arrow_write_ix(a, dst, cap, warn);
  const size_t head = mizu_ix_put_header(NULL);
  const size_t col = mizu_arrow_write_ix_col(a, 0, NULL, 0, warn);
  if (col == 0 || col == SIZE_MAX || col > SIZE_MAX - head) return SIZE_MAX;
  const size_t n = head + col;
  if (dst == NULL) return n;
  if (cap < n) return SIZE_MAX;
  const size_t off = mizu_ix_put_header(dst);
  if (mizu_arrow_write_ix_col(a, 0, dst + off, cap - off, warn) != col)
    return SIZE_MAX;
  return n;
}

SEXP mizu_arrow_ix_value(SEXP xp, mizu_arrow_warn *warn) {
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(xp);
  const size_t n = arrow_ix_value_write(hd->a, hd->vector, NULL, 0, warn);
  if (n == SIZE_MAX || n > (size_t) R_XLEN_T_MAX)
    Rf_error("mizu: Arrow stream is too large");
  SEXP out = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  size_t wrote = arrow_ix_value_write(hd->a, hd->vector, RAW(out), n, warn);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&wrote, MIZU_TEST_INTEROP_SHORT_ARROW);
#endif
  if (wrote != n) {
    UNPROTECT(1);
    Rf_error("mizu: Arrow write mismatch");
  }
  arrow_finish_held(hd);
  UNPROTECT(1);
  return out;
}

/* The stage over a held handle: ARROW_OPEN_OK staged, the core handle closed
   and the (hdr, payload) stamp left in the struct's scratch;
   ARROW_OPEN_DECLINED (the gate or the reservation), handle and pull kept for
   the caller's direct by-value
   write. A self-contained frame releases the pulled structs here; keep != 0
   (the frame carries remote leaves into the batches' source regions) leaves
   them held for the caller's pin. */
static arrow_open_rc arrow_stage_held(mizu_arrow_held *hd, mizu_handle *h,
                                      unsigned char *name, uint32_t *name_len,
                                      mizu_arrow_warn *warn, int keep) {
  const int staged =
    mizu_arrow_stage(h, hd->a, &hd->hdr, hd->name, warn) == MIZU_OK;
  if (!staged) return ARROW_OPEN_DECLINED;
  arrow_close_core(hd);
  if (!keep) arrow_release_pulled(hd);
  if (name != NULL) memcpy(name, hd->name, hd->hdr.len);
  if (name_len != NULL) *name_len = (uint32_t) hd->hdr.len;
  return ARROW_OPEN_OK;
}

arrow_open_rc mizu_arrow_stage_held(SEXP xp, mizu_handle *h,
                                    unsigned char *name, uint32_t *name_len,
                                    mizu_arrow_warn *warn) {
  return arrow_stage_held(
    (mizu_arrow_held *) R_ExternalPtrAddr(xp), h, name, name_len, warn, 0
  );
}

void mizu_arrow_warn_raise(const mizu_arrow_warn *warn) {
  if (warn->n_range != 0)
    Rf_warning(
      "mizu: %llu uint64 value(s) beyond 2^63 - 1 convert to NA",
      (unsigned long long) warn->n_range
    );
  if (warn->n_intmin != 0)
    Rf_warning(
      "mizu: %llu int32 value(s) of -2147483648 read as NA_integer_ in R",
      (unsigned long long) warn->n_intmin
    );
  if (warn->n_int64 != 0)
    Rf_warning(
      "mizu: %llu int64 value(s) of -9223372036854775808 read as NA_integer64_ in R",
      (unsigned long long) warn->n_int64
    );
}

// List-layout leaves ------------------------------------------------------------

mizu_arrow_leaf *mizu_arrow_leaves_add(mizu_arrow_leaves *leaves, SEXP x) {
  mizu_arrow_leaf *l = (mizu_arrow_leaf *) R_alloc(1, sizeof *l);
  *l = (mizu_arrow_leaf) { .x = x };
  if (leaves->last != NULL) leaves->last->next = l;
  else leaves->first = l;
  leaves->last = l;
  leaves->at = l;
  return l;
}

/* The search resumes at the last hit: the write pass meets the leaves in the
   order the size pass added them. */
static mizu_arrow_leaf *arrow_leaf_find(mizu_arrow_leaves *leaves, SEXP x) {
  for (mizu_arrow_leaf *l = leaves->at; l != NULL; l = l->next)
    if (l->x == x) return leaves->at = l;
  for (mizu_arrow_leaf *l = leaves->first; l != leaves->at; l = l->next)
    if (l->x == x) return leaves->at = l;
  return NULL;
}

void mizu_arrow_leaves_adopt(mizu_arrow_leaves *leaves, SEXP x, SEXP leaf) {
  mizu_arrow_leaf *l = mizu_arrow_leaves_add(leaves, x);
  l->leaf = leaf;
  if (TYPEOF(leaf) != EXTPTRSXP) return;
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(leaf);
  MIZU_R_ASSERT(hd != NULL && hd->a != NULL && !hd->vector);
  l->size = mizu_arrow_size(hd->a);
}

/* The value of a pulled object the core does not frame. A date64 vector takes
   the core's own conversion, which keeps it a Date. */
static SEXP arrow_leaf_convert(SEXP xp, mizu_arrow_warn *warn) {
  if (((mizu_arrow_held *) R_ExternalPtrAddr(xp))->a == NULL)
    return mizu_arrow_value(xp);
  SEXP ix = PROTECT(mizu_arrow_ix_value(xp, warn));
  SEXP out = mizu_interop_read(RAW(ix), (size_t) XLENGTH(ix));
  UNPROTECT(1);
  return out;
}

int mizu_arrow_leaves_pull(mizu_arrow_leaves *leaves, uint32_t caps,
                           size_t *added) {
  int converted = 0;
  *added = 0;
  for (mizu_arrow_leaf *l = leaves->first; l != NULL; l = l->next) {
    if (l->leaf != NULL) continue;
    SEXP xp = PROTECT(mizu_arrow_pull(l->x));
    size_t size = 0;
    if (!mizu_arrow_nonstruct(xp) &&
        mizu_arrow_try_open_r(xp, caps, &size) != ARROW_OPEN_OK)
      size = 0;
    SEXP leaf = PROTECT(size != 0 ? xp : arrow_leaf_convert(xp, &l->warn));
    SET_VECTOR_ELT(leaves->root, 0,
                   Rf_cons(leaf, VECTOR_ELT(leaves->root, 0)));
    UNPROTECT(2);
    l->leaf = leaf;
    l->size = size;
    converted |= size == 0;
    if (size > (size_t) INT64_MAX - 63 ||
        (l->count != 0 &&
         MIZU_VIEW_ALIGN64(size) > ((size_t) INT64_MAX - *added) / l->count))
      Rf_error("mizu: a list of Arrow data is too large to send");
    *added += l->count * MIZU_VIEW_ALIGN64(size);
  }
  return converted;
}

void mizu_arrow_leaves_finish(mizu_arrow_leaves *leaves) {
  mizu_arrow_warn warn = leaves->warn;
  for (mizu_arrow_leaf *l = leaves->first; l != NULL; l = l->next) {
    if (l->size != 0)
      arrow_finish_held((mizu_arrow_held *) R_ExternalPtrAddr(l->leaf));
    warn.n_range += l->warn.n_range;
    warn.n_intmin += l->warn.n_intmin;
    warn.n_int64 += l->warn.n_int64;
  }
  mizu_arrow_warn_raise(&warn);
}

static mizu_arrow_leaves *arrow_plan_tables(const mizu_view_layout_plan *plan) {
  const mizu_zc_leaves *leaves = mizu_zc_leaves_of(plan);
  return leaves != NULL ? leaves->tables : NULL;
}

SEXP mizu_arrow_leaf_value(SEXP x, const mizu_view_layout_plan *plan) {
  mizu_arrow_leaves *tables = arrow_plan_tables(plan);
  if (tables == NULL) return x;
  const mizu_arrow_leaf *l = arrow_leaf_find(tables, x);
  return l != NULL && l->leaf != NULL && l->size == 0 ? l->leaf : x;
}

int mizu_arrow_leaf_size(SEXP x, int foreign, mizu_view_layout_plan *plan,
                         size_t *size, int *remote) {
  *size = 0;
  *remote = 0;
  if (foreign) return 0;
  mizu_arrow_leaves *tables = arrow_plan_tables(plan);
  if (tables == NULL) {
    mizu_persist_check(x);
    return 0;
  }
  mizu_arrow_leaf *l = arrow_leaf_find(tables, x);
  if (l == NULL) l = mizu_arrow_leaves_add(tables, x);
  if (l->leaf == NULL) l->count++;
  *size = l->size;
  return 1;
}

void mizu_arrow_leaf_write(unsigned char *dst, size_t capacity, SEXP x,
                           mizu_view_layout_plan *plan,
                           mizu_view_leaf_entry *leaf) {
  mizu_arrow_leaves *tables = arrow_plan_tables(plan);
  mizu_arrow_leaf *l = tables != NULL ? arrow_leaf_find(tables, x) : NULL;
  if (l == NULL || l->size == 0)
    Rf_error("mizu: layout write disagrees with its size pass");
  if (l->size > capacity)
    Rf_error("mizu: layout write exceeds destination capacity");
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(l->leaf);
  mizu_arrow_write(hd->a, dst, &l->warn);
  *leaf = (mizu_view_leaf_entry) {
    VECSXP, (int64_t) l->size, hd->schema.n_children
  };
}

// The top-level stage -----------------------------------------------------------

typedef struct {
  mizu_arrow *a;
  int vector;
  mizu_arrow_warn *warn;
} arrow_ix_writer;

static size_t arrow_ix_write(void *ctx, unsigned char *dst, size_t limit) {
  arrow_ix_writer *w = (arrow_ix_writer *) ctx;
  size_t wrote = arrow_ix_value_write(w->a, w->vector, dst, limit, w->warn);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&wrote, MIZU_TEST_INTEROP_SHORT_ARROW);
#endif
  return wrote;
}

/* The self-contained by-value form, straight off the held Arrow buffers. */
static void arrow_stage_ix(mizu_arrow_held *hd, mizu_slot_hdr *hdr,
                           unsigned char *payload, uint32_t inline_max,
                           mizu_handle *h, mizu_arrow_warn *warn) {
  const size_t n = arrow_ix_value_write(hd->a, hd->vector, NULL, 0, warn);
  arrow_ix_writer writer = { hd->a, hd->vector, warn };
  mizu_payload_stage_bytes(hdr, payload, inline_max, n, h, arrow_ix_write,
                           &writer);
  arrow_finish_held(hd);
}

static int arrow_prov_match(mizu_arrow_held *hd, uint32_t caps);

void mizu_arrow_stage_r(SEXP x, mizu_slot_hdr *hdr, unsigned char *payload,
                        uint32_t inline_max, mizu_handle *h,
                        mizu_r_handle *ctx, uint32_t caps,
                        mizu_stage_fn reenter) {
  SEXP xp = PROTECT(mizu_arrow_pull(x));
  mizu_arrow_held *hd = (mizu_arrow_held *) R_ExternalPtrAddr(xp);
  if (hd->nonstruct) {
    SEXP value = PROTECT(mizu_arrow_value(xp));
    mizu_qc_scope temp;
    mizu_stage_temp_begin(&temp);
    reenter((void *) value, hdr, payload, inline_max, h, ctx);
    mizu_stage_temp_end(&temp);
    UNPROTECT(2);
    return;
  }
  const size_t gate = mizu_zc_gate(inline_max);
  const arrow_open_rc orc = arrow_open_into(hd, caps, NULL);
  if (orc != ARROW_OPEN_OK) arrow_open_raise(orc);
  mizu_arrow_warn warn = { 0, 0, 0 };
  if (hd->vector) {
    arrow_stage_ix(hd, hdr, payload, inline_max, h, &warn);
    UNPROTECT(1);
    mizu_arrow_warn_raise(&warn);
    return;
  }
  /* the provenance match runs only where a region stage is on the table
     (the local span past the gate, no churn) and the peer reads remote
     leaves. The open was lazy so that the match comes first wherever the
     O(1) floor already proves the gate: a matched string column then
     skips its O(rows) offsets walk. Under the floor the walk is small,
     and the match waits for the exact span. An override shrinks the span,
     which no longer gates. */
  const int prov = (caps & MIZU_CAP_MIZL_REF) != 0 && !mizu_handle_churn(h);
  const int early = prov && mizu_arrow_size_floor(hd->a) > gate;
  int nremote = 0, staged = 0;
  if (early) nremote = arrow_prov_match(hd, caps);
  if (mizu_arrow_validate(hd->a) != MIZU_OK)
    arrow_open_raise(ARROW_OPEN_DECLINED);
  if (early || mizu_arrow_size(hd->a) > gate) {
    if (prov && !early) nremote = arrow_prov_match(hd, caps);
    staged =
      arrow_stage_held(hd, h, NULL, NULL, &warn, nremote != 0) == ARROW_OPEN_OK;
  }
  if (staged) {
    *hdr = hd->hdr;
    memcpy(payload, hd->name, hd->hdr.len);
    /* the remote leaves point into regions the pulled batches keep on
       loan: the pin holds them until the consumer has resolved (the drop
       hook at consumer-done / rollback / teardown, then the finalizer) */
    if (nremote != 0) mizu_r_pin(h, ctx, xp);
  } else {
    /* below the region gate, or declined by its caps/churn/reservation:
       one complete 'I' stream over the shared copy-tier ladder (by value
       off the batches whatever matched; an unwalked matched string column
       reads per element, each record checked) */
    arrow_stage_ix(hd, hdr, payload, inline_max, h, &warn);
  }
  UNPROTECT(1);
  mizu_arrow_warn_raise(&warn);
}

// The receive-side export (mizu_as_arrow) -----------------------------------------

/* ARROW_COPY_REAL is built here (values and the sentinel bitmap owned by
   the holder): nanoarrow exports every NaN as a null, so a double that does
   not borrow never converts through it — the copy and the borrow share one
   null rule (mizu_na_build: NA by payload, a genuine NaN a value). */

/* The MIZS leaf's encoding gate for the verbatim export, fused with span
   bounds: 0 when any element's mark cannot cross to Arrow (latin1 /
   bytes, or a native mark failing UTF-8 validation). Runs off the
   directory block — no per-element CHARSXP walk. */
static int arrow_str_enc_ok(const unsigned char *block, int64_t n,
                            int64_t body) {
  mizu_mizs_geom g = mizu_mizs_geometry(n);
  if (g.data > body) return 0;
  const int64_t str_bytes = body - g.data;
  const uint8_t *validity = block + g.validity;
  const int64_t *offs = (const int64_t *) (block + g.offsets);
  const uint8_t *enc = block + g.encoding;
  const uint8_t *data = block + g.data;
  if (offs[0] != 0 || offs[n] < 0 || offs[n] > str_bytes) return 0;
  for (int64_t i = 0; i < n; i++) {
    if ((validity[i >> 3] & (1u << (i & 7))) == 0) continue;
    const int64_t lo = offs[i], hi = offs[i + 1];
    if (hi < lo) return 0;
    const uint8_t m = enc[i];
    if (m == MIZU_CE_LATIN1 || m == MIZU_CE_BYTES) return 0;
    if (m == MIZU_CE_NATIVE &&
        !mizu_ix_utf8_valid(data + lo, (size_t) (hi - lo)))
      return 0;
  }
  return 1;
}

/* One borrowed column's located geometry: the decision records
   region-relative offsets (the regions are immutable post-publish, so the
   holder's fresh mapping at the acquire reads them byte-for-byte); the
   pre-fill resolves the validity pointer and the null count. */
typedef struct {
  R_xlen_t i;              /* the column index in x */
  mizu_shm *region;        /* resolved at the acquire; NULL = declined */
  struct ArrowArray *array;
  char name[MIZU_NAME_MAX];
  arrow_export_kind kind;  /* a failed acquire zeroes it, or turns a double
                              into the copy kind */
  int nocount;             /* a map output area: the open takes no loan */
  int *clean;              /* its handle's NA-free memo, else NULL */
  const void *src;         /* doubles only: the column's own read-only
                              data pointer — the copy kind's source, then
                              (pre-fill) its owned values */
  int64_t data_off;        /* region-relative: element data / the MIZS block */
  int64_t length;
  int64_t voff, vcount;    /* the flattened validity pair (fixed width) */
  const void *valid;       /* resolved at the pre-fill */
  int64_t nulls;
  int32_t ref_leaf;        /* the provenance target: the 0-based depth-1
                              leaf of an MIZL root, -1 when ineligible */
} arrow_col_plan;

static int arrow_attr_int64(SEXP col, SEXP cls) {
  return TYPEOF(col) == REALSXP && TYPEOF(cls) == STRSXP &&
    XLENGTH(cls) == 1 &&
    STRING_ELT(cls, 0) == STRING_ELT(mizu_view_int64_class, 0);
}

static int arrow_bare_attr_name(SEXP sym) {
  return sym == R_NamesSymbol || sym == R_DimSymbol ||
    sym == R_DimNamesSymbol || sym == R_ClassSymbol;
}

static int arrow_bare_attrs_ok(SEXP col, int *is64) {
  *is64 = 0;
  if (!ANY_ATTRIB(col)) return !Rf_isS4(col);
  int ok = 1;
  SEXP cls = R_NilValue;
  SEXP attrs = PROTECT(R_getAttributes(col));
  if (TYPEOF(attrs) == VECSXP) {
    SEXP names = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
    for (R_xlen_t i = 0, n = XLENGTH(attrs); i < n; i++) {
      SEXP sym = Rf_installChar(STRING_ELT(names, i));
      if (!arrow_bare_attr_name(sym)) {
        ok = 0;
        break;
      }
      if (sym == R_ClassSymbol && cls == R_NilValue)
        cls = VECTOR_ELT(attrs, i);
    }
    UNPROTECT(1);
  } else {
    for (SEXP a = attrs; a != R_NilValue; a = CDR(a)) {
      if (!arrow_bare_attr_name(TAG(a))) {
        ok = 0;
        break;
      }
      if (TAG(a) == R_ClassSymbol && cls == R_NilValue) cls = CAR(a);
    }
  }
  if (ok) {
    *is64 = arrow_attr_int64(col, cls);
    if (!*is64 && (cls != R_NilValue || Rf_isS4(col))) ok = 0;
  }
  UNPROTECT(1);
  return ok;
}

/* The candidate kind off the column alone: the attr gate, then TYPEOF —
   no wire tag, no region read. A data-frame column admits no attribute
   but the class-only integer64 mark. The bare form also admits names /
   dim / dimnames (none of which an Arrow array carries — the export drops
   them). A live view of the kind borrows when it locates; a double that
   does not takes the copy kind; the rest convert through nanoarrow. The
   u64 class identity keeps its own kind: the view is an attribute-free
   REALSXP, so it would otherwise classify REAL and fail locate's tag
   cross-check against the entry's INT64. */
static arrow_export_kind arrow_col_kind(SEXP col, int bare) {
  int is64;
  if (bare) {
    if (!arrow_bare_attrs_ok(col, &is64)) return ARROW_COPY;
  } else {
    is64 = mizu_view_is_int64_any(col);
    if (!is64 && ANY_ATTRIB(col)) return ARROW_COPY;
  }
  switch (TYPEOF(col)) {
  case REALSXP:
    if (is64) return ARROW_BORROW_INT64;
    if (ALTREP(col) && R_altrep_inherits(col, mizu_view_u64_class))
      return ARROW_BORROW_UINT64;
    return ARROW_BORROW_REAL;
  case INTSXP:
    return ARROW_BORROW_INT;
  case STRSXP:
    return ARROW_BORROW_STR;
  case RAWSXP:
    return ARROW_BORROW_RAW;
  }
  return ARROW_COPY;
}

static int32_t arrow_kind_tag(arrow_export_kind kind) {
  switch (kind) {
  case ARROW_COPY:
  case ARROW_COPY_REAL:
  case ARROW_BORROW_REAL:   return MIZU_TYPE_REAL;
  case ARROW_BORROW_INT:    return MIZU_TYPE_INT;
  case ARROW_BORROW_INT64:  return MIZU_TYPE_INT64;
  case ARROW_BORROW_UINT64: return MIZU_TYPE_INT64;
  case ARROW_BORROW_RAW:    return MIZU_TYPE_RAW;
  case ARROW_BORROW_STR:    return MIZU_TYPE_STR;
  }
  return MIZU_TYPE_STR;
}

/* The uniform locate: a parsed identifier (rc/path) over an open mapping
   → the leaf's region-relative geometry in pl. rc 0 dispatches on the
   magic the way mizu_view_root_descriptor does (MIZH: the tag off the
   wire type, data at MIZU_HEADER_SIZE, the valid pair; MIZS: the block at
   MIZU_HEADER_SIZE, str_size the enc-gate body; MIZL declines — a list
   target wraps as VECSXP and never reaches here). rc 1 reads the terminal
   directory entry through mizu_view_path_entry, the offsets flattened to
   region-relative by the leaf-base delta (data_offset, and valid[0] when
   nonzero). The tag cross-checks against the kind; strings run the
   encoding gate on the located block. 0 on any rejection. ref_leaf is
   the provenance eligibility: a depth-1 leaf whose entry is exactly what
   the Arrow export says of it — no S4 bit and no attribute blob (the u64
   marker excepted, which the kind itself stands for), neither of which an
   Arrow array carries back. */
static int arrow_locate(const unsigned char *base, size_t size, int rc,
                        const int32_t *path, int plen, arrow_export_kind kind,
                        arrow_col_plan *pl) {
  const int32_t want = arrow_kind_tag(kind);
  if (rc == 0) {
    if (size < MIZU_HEADER_SIZE) return 0;
    uint32_t magic;
    memcpy(&magic, base, 4);
    if (magic == MIZU_MAGIC_VEC) {
      int wire;
      int64_t n, valid[2];
      if (mizu_mizh_check(base, size, &wire, &n, valid) != 0 ||
          wire != want)
        return 0;
      pl->data_off = MIZU_HEADER_SIZE;
      pl->length = n;
      pl->voff = valid[0];
      pl->vcount = valid[1];
      return 1;
    }
    if (magic == MIZU_MAGIC_STR) {
      int64_t n, str_size, attrs;
      if (mizu_mizs_check(base, size, &n, &str_size, &attrs) != 0 ||
          want != MIZU_TYPE_STR ||
          !arrow_str_enc_ok(base + MIZU_HEADER_SIZE, n, str_size))
        return 0;
      pl->data_off = MIZU_HEADER_SIZE;
      pl->length = n;
      pl->voff = 0;
      pl->vcount = 0;
      return 1;
    }
    return 0;
  }
  const unsigned char *leaf;
  mizu_mizl_entry e;
  if (mizu_view_path_entry(base, (int64_t) size, path, plen, &leaf,
                           &e) != 0)
    return 0;
  const int32_t tag = e.sexptype & ~(int32_t) MIZU_MIZL_S4;
  if (tag != want) return 0;
  const int64_t delta = leaf - base;
  if (kind == ARROW_BORROW_STR &&
      !arrow_str_enc_ok(leaf + e.data_offset, e.length,
                        e.data_size - e.attrs_size))
    return 0;
  pl->data_off = delta + e.data_offset;
  pl->length = e.length;
  pl->voff = e.valid[0] != 0 ? delta + e.valid[0] : 0;
  pl->vcount = e.valid[1];
  if (plen == 1 && (e.sexptype & (int32_t) MIZU_MIZL_S4) == 0 &&
      (e.attrs_size == 0 || kind == ARROW_BORROW_UINT64))
    pl->ref_leaf = path[0];
  return 1;
}

// The export holder ---------------------------------------------------------------

/* One fresh view mapping + counted loan per distinct region backing a
   borrowed column (mizu_shm_open_view counts), shared by every column
   locating into that region; each filled ArrowArray takes one reference
   (private_data + the idempotent release below). The last release subs
   the loans and unmaps — pure C, callable from any thread (Arrow C++ may
   drop its last buffer reference off the R thread). A map output area's
   region is the one exception to the loan: an MIZM region has no refcount
   word (the header's out_elt sits at that offset), so its mapping opens
   uncounted and alone keeps the pages alive past the owner's unlink. */
typedef struct mizu_arrow_owned_s {
  void *p;
  struct mizu_arrow_owned_s *next;
} mizu_arrow_owned;

/* One borrowed column's provenance record, beside its 3 buffer pointers
   in the holder's bufs. */
typedef struct {
  arrow_export_kind kind;
  int32_t ref_leaf;          /* -1: never matched (a map output area, the
                                copy kind) */
  int64_t length;
  mizu_shm *region;          /* borrowed: one of the holder's; NULL for
                                the copy kind */
} arrow_prov_col;

typedef struct mizu_arrow_holder_s {
  mizu_shm **regions;        /* open_view mappings + counted loans */
  uint8_t *nocount;          /* per region: a map region, no loan to sub */
  size_t nregions;
  long pid;
  _Atomic size_t refs;
  mizu_arrow_owned *owned;   /* sentinel-derived validity bitmaps and the
                                copy kind's values */
  const void **bufs;         /* 3 pointers per filled column */
  int ncols;                 /* filled columns: the bufs / prov extent */
  arrow_prov_col *prov;      /* NULL: no provenance (never registered) */
  struct mizu_arrow_holder_s *next;   /* the registry link */
} mizu_arrow_holder;

// The export provenance registry ------------------------------------------------

/* Every live export with at least one eligible column, so a send can tell
   a column an Arrow consumer handed back unchanged from one it computed:
   the match is buffer identity against the exact arrays lent out. A
   process-global list of the holders themselves, capped (a dropped record
   costs one layout write, never data). The holder's last release runs in
   pure C on any thread, so the list takes a spinlock; it is held for the
   bounded scan and never across a region reservation or a payload write.
   An unregister precedes its holder's unmap and free, so every recorded
   pointer read under the lock is live. */
static mizu_arrow_holder *arrow_prov_head;
static int arrow_prov_count;
static atomic_flag arrow_prov_flag = ATOMIC_FLAG_INIT;

static inline void arrow_prov_lock(void) {
  while (atomic_flag_test_and_set_explicit(&arrow_prov_flag,
                                           memory_order_acquire)) { }
}

static inline void arrow_prov_unlock(void) {
  atomic_flag_clear_explicit(&arrow_prov_flag, memory_order_release);
}

#ifndef _WIN32
/* A forked child starts with an empty registry: it is single-threaded
   here, so the reset cannot race, and a lock another thread held at the
   fork is dropped with the list it guarded. The inherited holders stay
   with their arrays; their releases find nothing to unlink. */
static void arrow_prov_atfork_child(void) {
  arrow_prov_head = NULL;
  arrow_prov_count = 0;
  atomic_flag_clear(&arrow_prov_flag);
}
#endif

/* Best-effort: past the cap the export simply carries no provenance. */
static void arrow_prov_register(mizu_arrow_holder *hd) {
#ifndef _WIN32
  static int installed;       /* registration is main-thread only */
  if (!installed) {
    installed = 1;
    (void) pthread_atfork(NULL, NULL, arrow_prov_atfork_child);
  }
#endif
  arrow_prov_lock();
  if (arrow_prov_count < ARROW_PROV_MAX) {
    hd->next = arrow_prov_head;
    arrow_prov_head = hd;
    arrow_prov_count++;
  }
  arrow_prov_unlock();
}

/* Unlink by search: a holder past the cap, one a forked child's reset
   dropped, and one never registered all miss harmlessly. */
static void arrow_prov_unregister(mizu_arrow_holder *hd) {
  arrow_prov_lock();
  for (mizu_arrow_holder **pp = &arrow_prov_head; *pp != NULL;
       pp = &(*pp)->next)
    if (*pp == hd) {
      *pp = hd->next;
      arrow_prov_count--;
      break;
    }
  arrow_prov_unlock();
}

/* The borrow kind an outgoing column's format can only have come from. */
static arrow_export_kind arrow_prov_kind(const ArrowSchema *sch) {
  const char *f = sch->format;
  if (f == NULL || f[0] == '\0' || f[1] != '\0' || sch->dictionary != NULL)
    return ARROW_COPY;
  switch (f[0]) {
  case 'g': return ARROW_BORROW_REAL;
  case 'i': return ARROW_BORROW_INT;
  case 'l': return ARROW_BORROW_INT64;
  case 'U': return ARROW_BORROW_STR;
  case 'L': return ARROW_BORROW_UINT64;
  }
  return ARROW_COPY;
}

/* The record an outgoing column tiles, or NULL: every batch carries the
   recorded buffer pointers (the validity pointer included — a kernel may
   keep the data buffer and swap the bitmap), the offsets run contiguously
   from 0 in batch order, and the lengths sum to the recorded length. So a
   whole column matches in any position and under any re-batching; a
   partial slice, a gapped or reordered tiling and a converted or fresh
   column all miss. The null count is no key (it differs per slice and may
   be unknown; identical buffers, offset and length imply it). Called
   under the lock. */
static const arrow_prov_col *arrow_prov_find(const mizu_arrow_held *hd,
                                             int64_t col,
                                             arrow_export_kind kind,
                                             const mizu_arrow_holder *ex) {
  const int nbuf = kind == ARROW_BORROW_STR ? 3 : 2;
  const ArrowArray *c0 = hd->batches[0].children[col];
  if (c0->n_buffers != nbuf) return NULL;
  /* the region-range prefilter: a fresh buffer never reaches a compare */
  const unsigned char *data = (const unsigned char *) c0->buffers[1];
  size_t k = 0;
  for (; k < ex->nregions; k++) {
    const unsigned char *base =
      (const unsigned char *) mizu_shm_addr(ex->regions[k]);
    if (data >= base && data < base + mizu_shm_size(ex->regions[k])) break;
  }
  if (k == ex->nregions) return NULL;
  for (int j = 0; j < ex->ncols; j++) {
    const arrow_prov_col *pc = &ex->prov[j];
    if (pc->ref_leaf < 0 || pc->kind != kind) continue;
    const void **bufs = ex->bufs + 3 * j;
    if (bufs[1] != (const void *) data) continue;
    int64_t run = 0;
    size_t b = 0;
    for (; b < hd->nbatches; b++) {
      const ArrowArray *c = hd->batches[b].children[col];
      if (c->n_buffers != nbuf || c->offset != run ||
          memcmp(c->buffers, bufs, (size_t) nbuf * sizeof(void *)) != 0)
        break;
      run += c->length;
    }
    if (b == hd->nbatches && run == pc->length) return pc;
  }
  return NULL;
}

/* The provenance pass over an open candidate: every column that is a
   whole recorded export, unchanged, registers as a remote leaf with the
   core. Returns the count registered. The caller has checked the peer
   reads remote leaves; a recorded uint64 column additionally needs the
   verbatim-lane bit, without which it stays on the converting local
   writer. The core's override validates geometry and row count only, so
   the format and eligibility checks here are load-bearing. A hit's
   export outlives the unlock: the pulled batches own the very buffers
   that matched, which keeps their holder — record, mapping and loan —
   alive for the write and, once pinned, until the consumer is done. */
static int arrow_prov_match(mizu_arrow_held *hd, uint32_t caps) {
  if (hd->nbatches == 0) return 0;
  int nremote = 0;
  arrow_prov_lock();
  if (arrow_prov_head != NULL) {
    for (int64_t col = 0; col < hd->schema.n_children; col++) {
      const arrow_export_kind kind = arrow_prov_kind(hd->schema.children[col]);
      if (kind == ARROW_COPY ||
          (kind == ARROW_BORROW_UINT64 && (caps & MIZU_CAP_MIZL_U64V) == 0))
        continue;
      for (const mizu_arrow_holder *ex = arrow_prov_head; ex != NULL;
           ex = ex->next) {
        const arrow_prov_col *pc = arrow_prov_find(hd, col, kind, ex);
        if (pc == NULL) continue;
        const char *name = mizu_shm_name(pc->region);
        /* a torn referenced tree declines: the column stays local */
        if (mizu_arrow_remote(hd->a, col, name, strlen(name),
                              mizu_shm_addr(pc->region),
                              mizu_shm_size(pc->region), pc->ref_leaf) == 0)
          nremote++;
        break;
      }
    }
  }
  arrow_prov_unlock();
  return nremote;
}

/* The region named `name`, acquired once per holder: a scan of the
   acquired set, else a fresh open_view (the counted loan; nocount, a map
   region, takes the flags form — no add, and no layout-magic gate). NULL
   when the name went away (an orderly producer exit unlinked it). */
static mizu_shm *holder_acquire(mizu_arrow_holder *hd, const char *name,
                                int nocount) {
  for (size_t k = 0; k < hd->nregions; k++)
    if (strcmp(mizu_shm_name(hd->regions[k]), name) == 0)
      return hd->regions[k];
  mizu_shm *reg = NULL;
  if (mizu_shm_open_view_flags(
        &reg, name, nocount ? MIZU_OPEN_VIEW_NOCOUNT : 0
      ) != MIZU_OK)
    return NULL;
  hd->nocount[hd->nregions] = (uint8_t) (nocount != 0);
  hd->regions[hd->nregions++] = reg;
  return reg;
}

/* Hand p to the holder's owned list; 0 (p freed) on allocation failure. */
static int holder_own(mizu_arrow_holder *hd, void *p) {
  mizu_arrow_owned *ow = (mizu_arrow_owned *) malloc(sizeof *ow);
  if (ow == NULL) {
    free(p);
    return 0;
  }
  ow->p = p;
  ow->next = hd->owned;
  hd->owned = ow;
  return 1;
}

/* The sentinel-derived validity of a fixed-width column with no tail
   bitmap: an owned bitmap (0xFF-prefilled — the unused high bits read
   valid) when any element is NA, NULL when none is. 0 on allocation failure. */
static int holder_sentinel_valid(mizu_arrow_holder *hd, int32_t tag,
                                 const void *data, int64_t length,
                                 const void **valid, int64_t *nulls) {
  const size_t nbytes = ((size_t) length + 7) / 8;
  uint8_t *bmp = (uint8_t *) malloc(nbytes != 0 ? nbytes : 1);
  if (bmp == NULL) return 0;
  memset(bmp, 0xFF, nbytes);
  *nulls = (int64_t) mizu_na_build(
    tag, bmp, data, (uint64_t) length, 0
  );
  if (*nulls == 0) {
    free(bmp);
    *valid = NULL;
    return 1;
  }
  *valid = bmp;
  return holder_own(hd, bmp);
}

static void mizu_arrow_holder_free(mizu_arrow_holder *hd) {
  /* ahead of any unmap or free: a match in flight reads the record and
     the mappings under the registry lock */
  if (hd->prov != NULL) arrow_prov_unregister(hd);
  for (size_t k = 0; k < hd->nregions; k++) {
    if (!hd->nocount[k] && hd->pid == mizu_self_pid())
      mizu_zc_unref(hd->regions[k]); /* a forked child's sub would corrupt it */
    mizu_shm_close(hd->regions[k], 0);
  }
  while (hd->owned != NULL) {
    mizu_arrow_owned *nx = hd->owned->next;
    free(hd->owned->p);
    free(hd->owned);
    hd->owned = nx;
  }
  free(hd->prov);
  free(hd->bufs);
  free(hd->nocount);
  free(hd->regions);
  free(hd);
}

static void mizu_arrow_array_release(struct ArrowArray *a) {
  a->release = NULL;                     /* idempotent */
  mizu_arrow_holder *hd = (mizu_arrow_holder *) a->private_data;
  if (atomic_fetch_sub_explicit(&hd->refs, 1, memory_order_acq_rel) != 1)
    return;
  mizu_arrow_holder_free(hd);
}

typedef enum arrow_export_status {
  ARROW_EXPORT_OK = 0,
  ARROW_EXPORT_CORRUPT,
  ARROW_EXPORT_NOMEM
} arrow_export_status;

static arrow_export_status arrow_export_fill(mizu_arrow_holder *hd,
                                             arrow_col_plan *plans, int nb,
                                             int *kinds, int need_regions) {
  if (need_regions) {
    hd->regions = (mizu_shm **) calloc((size_t) nb, sizeof(mizu_shm *));
    hd->nocount = (uint8_t *) calloc((size_t) nb, 1);
  }
  hd->bufs = (const void **) calloc((size_t) nb * 3, sizeof(void *));
  if (hd->bufs == NULL ||
      (need_regions && (hd->regions == NULL || hd->nocount == NULL)))
    return ARROW_EXPORT_NOMEM;

  int eligible = 0;
  size_t live = 0;
  for (int j = 0; j < nb; j++) {
    if (plans[j].kind == ARROW_COPY || plans[j].kind == ARROW_COPY_REAL)
      continue;
    mizu_shm *reg = holder_acquire(hd, plans[j].name, plans[j].nocount);
    if (reg != NULL) {
      plans[j].region = reg;
      if (plans[j].ref_leaf >= 0) eligible = 1;
      continue;
    }
    for (int k = j; k < nb; k++)
      if (plans[k].kind != ARROW_COPY && plans[k].kind != ARROW_COPY_REAL &&
          strcmp(plans[k].name, plans[j].name) == 0) {
        plans[k].kind =
          plans[k].kind == ARROW_BORROW_REAL && plans[k].src != NULL
            ? ARROW_COPY_REAL
            : 0;
        plans[k].ref_leaf = -1;
        kinds[plans[k].i] = plans[k].kind;
      }
  }

  for (int j = 0; j < nb; j++) {
    arrow_col_plan *pl = &plans[j];
    if (pl->kind == ARROW_COPY) continue;
    live++;
    if (pl->array == NULL) return ARROW_EXPORT_CORRUPT;
    if (pl->kind == ARROW_COPY_REAL) {
      const size_t nbytes = (size_t) pl->length * sizeof(double);
      void *vals = malloc(nbytes != 0 ? nbytes : 1);
      if (vals == NULL || !holder_own(hd, vals)) return ARROW_EXPORT_NOMEM;
      if (nbytes != 0) memcpy(vals, pl->src, nbytes);
      pl->src = vals;
      if (!holder_sentinel_valid(hd, MIZU_TYPE_REAL, vals, pl->length,
                                 &pl->valid, &pl->nulls))
        return ARROW_EXPORT_NOMEM;
      continue;
    }
    const unsigned char *base =
      (const unsigned char *) mizu_shm_addr(pl->region);
    if (pl->kind == ARROW_BORROW_STR) {
      const unsigned char *block = base + pl->data_off;
      const mizu_mizs_geom g = mizu_mizs_geometry(pl->length);
      const uint8_t *validity = block + g.validity;
      int64_t ones = 0;
      const int64_t nfull = pl->length / 8;
      for (int64_t k = 0; k < nfull; k++)
        ones += __builtin_popcount(validity[k]);
      if ((pl->length & 7) != 0)
        ones += __builtin_popcount(
          validity[nfull] & (0xFFu >> (8 - (pl->length & 7)))
        );
      const int64_t nn = pl->length - ones;
      pl->valid = nn != 0 ? (const void *) validity : NULL;
      pl->nulls = nn;
      continue;
    }
    if (pl->voff != 0) {
      pl->valid = base + pl->voff;
      pl->nulls = pl->vcount;
    } else if (pl->kind == ARROW_BORROW_RAW) {
      pl->valid = NULL;
      pl->nulls = 0;
    } else if (pl->clean != NULL && *pl->clean) {
      pl->valid = NULL;
      pl->nulls = 0;
    } else if (pl->vcount == 0) {
      if (!holder_sentinel_valid(hd, arrow_kind_tag(pl->kind),
                                 base + pl->data_off, pl->length,
                                 &pl->valid, &pl->nulls))
        return ARROW_EXPORT_NOMEM;
      if (pl->clean != NULL && pl->nulls == 0) *pl->clean = 1;
    } else {
      pl->valid = NULL;
      pl->nulls = 0;
    }
  }

  /* No array can escape before the fill completes and this call returns. */
  atomic_store_explicit(&hd->refs, live, memory_order_relaxed);
  for (int j = 0; j < nb; j++) {
    arrow_col_plan *pl = &plans[j];
    if (pl->kind == ARROW_COPY) continue;
    struct ArrowArray *a = pl->array;
    const void **bufs = hd->bufs + 3 * j;
    a->length = pl->length;
    a->null_count = pl->nulls;
    a->offset = 0;
    a->n_buffers = pl->kind == ARROW_BORROW_STR ? 3 : 2;
    a->n_children = 0;
    bufs[0] = pl->valid;
    if (pl->kind == ARROW_COPY_REAL) {
      bufs[1] = pl->src;
    } else {
      const unsigned char *base =
        (const unsigned char *) mizu_shm_addr(pl->region);
      if (pl->kind == ARROW_BORROW_STR) {
        const mizu_mizs_geom g = mizu_mizs_geometry(pl->length);
        const unsigned char *block = base + pl->data_off;
        bufs[1] = block + g.offsets;
        bufs[2] = block + g.data;
      } else {
        bufs[1] = base + pl->data_off;
      }
    }
    a->buffers = bufs;
    a->children = NULL;
    a->dictionary = NULL;
    a->private_data = hd;
    a->release = mizu_arrow_array_release;
  }
  if (eligible &&
      (hd->prov = (arrow_prov_col *)
         calloc((size_t) nb, sizeof(arrow_prov_col))) != NULL) {
    for (int j = 0; j < nb; j++) {
      hd->prov[j].kind = plans[j].kind;
      hd->prov[j].ref_leaf =
        plans[j].kind != ARROW_COPY ? plans[j].ref_leaf : -1;
      hd->prov[j].length = plans[j].length;
      hd->prov[j].region = plans[j].region;
    }
    arrow_prov_register(hd);
  }
  return ARROW_EXPORT_OK;
}

/* Every region-backed column locates uniformly through its own view
   identifier — a local frame leaf and a remote leaf alike ({validity,
   data} for fixed width: the tail bitmap when the region carries one,
   NULL when known-NA-free or raw, else a sentinel-derived owned bitmap;
   {validity, offsets, data} for MIZS verbatim, the encoding gate at the
   decision). */
SEXP mizu_arrow_export_call(SEXP x, SEXP arrays, SEXP bare_sexp) {
  if (TYPEOF(x) != VECSXP || TYPEOF(arrays) != VECSXP ||
      XLENGTH(x) != XLENGTH(arrays) || TYPEOF(bare_sexp) != LGLSXP ||
      XLENGTH(bare_sexp) != 1)
    Rf_error("mizu: corrupt arrow export call");
  const int bare = LOGICAL(bare_sexp)[0] == TRUE;
  const R_xlen_t n = XLENGTH(x);
  SEXP kinds = PROTECT(Rf_allocVector(INTSXP, n));
  memset(INTEGER(kinds), 0, (size_t) n * sizeof(int));
  arrow_col_plan *plans =
    (arrow_col_plan *) R_alloc(n != 0 ? n : 1, sizeof(arrow_col_plan));
  int nb = 0;
  int need_regions = 0;

  /* Phase 1 — the decision (the only phase that allocates SEXPs or asks
     a column for its data pointer — an ALTREP may allocate or raise
     there; the holder does not exist yet, so a raise leaks nothing). The
     pointer requests are the read-only ones: a writable request would
     COW-materialize a view. */
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP col = PROTECT(VECTOR_ELT(x, i));
    const arrow_export_kind cand = arrow_col_kind(col, bare);
    if (cand == ARROW_COPY) {
      UNPROTECT(1);
      continue;
    }
    arrow_col_plan *pl = &plans[nb];
    arrow_export_kind kind = ARROW_COPY;
    pl->nocount = 0;
    pl->clean = NULL;
    pl->src = NULL;
    pl->ref_leaf = -1;
    pl->name[0] = '\0';
    if (mizu_view_check(col) && R_altrep_data2(col) == R_NilValue) {
      SEXP id = PROTECT(mizu_view_shm_name(col));
      if (id != R_NilValue) {
        char name[MIZU_NAME_MAX];
        int32_t path[MIZU_VIEW_MAX_PATH];
        int plen = 0;
        const int rc = mizu_view_parse_id(CHAR(STRING_ELT(id, 0)), name,
                                          sizeof name, path, &plen);
        mizu_shm *chain = rc >= 0 ? mizu_view_chain_shm(col) : NULL;
        if (chain != NULL &&
            arrow_locate((const unsigned char *) mizu_shm_addr(chain),
                         mizu_shm_size(chain), rc, path, plen, cand, pl)) {
          memcpy(pl->name, name, sizeof name);
          kind = cand;
        }
      } else if (cand != ARROW_BORROW_STR && cand != ARROW_BORROW_UINT64) {
        int type = 0;
        int64_t off = 0, len = 0;
        const void *area = NULL;
        int *clean = NULL;
        if (mizu_map_view_locate(mizu_view_keeper(col), pl->name,
                                 sizeof pl->name, &off, &type, &len,
                                 &area, &clean) &&
            (int32_t) type == arrow_kind_tag(cand) &&
            len == (int64_t) XLENGTH(col) &&
            DATAPTR_OR_NULL(col) == area) {
          pl->data_off = off;
          pl->length = len;
          pl->voff = 0;
          pl->vcount = 0;                /* sentinel-derived validity */
          pl->nocount = 1;
          pl->clean = clean;
          kind = cand;
        }
      }
      UNPROTECT(1);
    }
    if (cand == ARROW_BORROW_REAL) {
      if (kind != ARROW_COPY) {
        /* the fallback should the acquire fail: the view's own mapping */
        pl->src = DATAPTR_OR_NULL(col);
      } else {
        pl->src = DATAPTR_RO(col);
        pl->length = (int64_t) XLENGTH(col);
        kind = ARROW_COPY_REAL;
      }
    }
    UNPROTECT(1);
    if (kind == ARROW_COPY) continue;
    pl->i = i;
    pl->region = NULL;
    pl->kind = kind;
    pl->array =
      (struct ArrowArray *) R_ExternalPtrAddr(VECTOR_ELT(arrays, i));
    if (kind != ARROW_COPY_REAL) need_regions = 1;
    INTEGER(kinds)[i] = kind;
    nb++;
  }
  if (nb == 0) {
    UNPROTECT(1);
    return kinds;
  }

  mizu_arrow_holder *hd = (mizu_arrow_holder *) calloc(1, sizeof *hd);
  if (hd == NULL) Rf_error("mizu: allocation failure");
  atomic_init(&hd->refs, 0);
  hd->pid = mizu_self_pid();
  hd->ncols = nb;
  const arrow_export_status st =
    arrow_export_fill(hd, plans, nb, INTEGER(kinds), need_regions);
  if (st != ARROW_EXPORT_OK) {
    mizu_arrow_holder_free(hd);
    Rf_error(st == ARROW_EXPORT_CORRUPT ? "mizu: corrupt arrow export call"
                                       : "mizu: allocation failure");
  }
  if (atomic_load_explicit(&hd->refs, memory_order_acquire) == 0)
    mizu_arrow_holder_free(hd);
  UNPROTECT(1);
  return kinds;
}
