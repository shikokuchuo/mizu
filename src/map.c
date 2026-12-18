/* mizu_map staging and worker-side context — one fresh mizu region per map
   call, holding a 128-byte header, ONE serialized descriptor stream
   (list(f, dots, x), or list(f, dots) when x rides the RAWVEC section), an
   optional RAWVEC x section (bare bytes of a names-tolerant raw-eligible x,
   read from the live mapping per element so x is never deserialized and
   never fully materialized per worker), and an optional output area for the
   template path (vapply semantics: n × m results written at disjoint
   element offsets by the chunk loops — the result-slot OK publish ordered
   before the collector's read is the happens-before — then gathered
   submitter-side in one memcpy). */

#include <stdlib.h>
#include <R_ext/Utils.h>
#include "mizu.h"

static SEXP mizu_map_tag;
SEXP mizu_rs_sym;
SEXP mizu_srcref_sym;
static SEXP mizu_srcfile_sym;
static SEXP mizu_wholesrcref_sym;
static SEXP mizu_function_sym;

void mizu_map_init(void) {
  mizu_map_tag = Rf_install("mizu_map");
  mizu_rs_sym = Rf_install(".Random.seed");
  mizu_srcref_sym = Rf_install("srcref");
  mizu_srcfile_sym = Rf_install("srcfile");
  mizu_wholesrcref_sym = Rf_install("wholeSrcref");
  mizu_function_sym = Rf_install("function");
  SEXP labels = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(labels, MIZU_MORSEL_IDLE, Rf_ScalarString(Rf_mkChar("idle")));
  SET_VECTOR_ELT(labels, MIZU_MORSEL_RUNNING,
                 Rf_ScalarString(Rf_mkChar("running")));
  SET_VECTOR_ELT(labels, MIZU_MORSEL_ABANDONED,
                 Rf_ScalarString(Rf_mkChar("abandoned")));
  mizu_priv_set(MIZU_PRIV_MORSEL_VERDICTS, labels);
  UNPROTECT(1);
}

/* The map-local RAWVEC gate, deliberately looser than mizu_raw_type: no
   size cap, and attributes are the R side's to check (names-only is
   admissible there — names stay submitter-side for assembly and the chunk
   loop's [[ drops them anyway; class-only integer64 is admitted there and
   stamped at the section write). ALTREP still disqualifies — a
   mori::share()d x must reduce to its identifier inside the descriptor
   stream via the hooks, not be copied wholesale into a second region — as
   does S4. Returns the section byte length, or -1 when x must ride the
   descriptor. */
SEXP mizu_map_eligible(SEXP x) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    return Rf_ScalarReal(-1);
  }
  if (ALTREP(x) || Rf_isS4(x)) return Rf_ScalarReal(-1);
  return Rf_ScalarReal((double) XLENGTH(x) *
                       (double) mizu_view_sizeof_elt(TYPEOF(x)));
}

/* The batch element class test for SEXP-backed x: a REALSXP chunk whose
   class is exactly "integer64" (a codec blob slice or a resolved view)
   hands f classed integer64 scalars. A raw section uses its wire type
   instead. The interned CHARSXP compare is exact; class-only is not
   required — per-element scalars drop other attributes either way. */
static int map_is_int64_classed(SEXP x) {
  SEXP cls = Rf_getAttrib(x, R_ClassSymbol);
  return TYPEOF(cls) == STRSXP && XLENGTH(cls) == 1 &&
    STRING_ELT(cls, 0) == STRING_ELT(mizu_view_int64_class, 0);
}

static inline const void *map_ro_ptr(SEXP x) {
  return ALTREP(x) ? DATAPTR_OR_NULL(x) : mizu_vec_ptr(x);
}

static const char *map_type_name(int type) {
  switch (type) {
  case LGLSXP:  return "logical";
  case INTSXP:  return "integer";
  case REALSXP: return "double";
  case CPLXSXP: return "complex";
  case RAWSXP:  return "raw";
  case STRSXP:  return "character";
  case MIZU_TYPE_INT64: return "integer64";
  }
  return "?";
}

// Map handle -------------------------------------------------------------------

/* The header is validated exactly once per mapping — at open, or authored
   at stage — and cached process-local behind this external pointer, so the
   per-call primitives pay a tag check + bounds instead of a 128-byte
   memcpy + full re-validation (per element on the template write path).
   Strictly safer, too: the local copy is immune to concurrent scribbling
   over shm that per-call re-reads would re-trust. prot pins the region
   wrap, so the mapping outlives the handle. */
typedef struct mizu_map_h_s {
  mizu_shm *shm;
  mizu_morsel_hdr h;
  mizu_morsel_sizer sizer;
  /* The tracked list (worker context cache entries only): owner is the
     worker handle whose idle sweep closes this mapping, NULL when
     untracked; self is the handle's own extptr, valid while linked — the
     finalizer and the explicit close both unlink first. */
  struct mizu_map_h_s *prev, *next;
  void *owner;
  SEXP self;
#ifdef MIZU_DEBUG
  uint32_t in_use;
#endif
  /* The Arrow export's memo: 1 once a sentinel scan of the view-collected
     output area found no NA. The area is immutable from the view collect
     on (the state is consumed, a re-run restages), so a repeat export
     skips the scan. */
  int out_clean;
} mizu_map_h;

static mizu_map_h *map_tracked;

static void map_h_untrack(mizu_map_h *mh) {
  if (mh->owner == NULL) return;
  MIZU_R_ASSERT(R_ExternalPtrAddr(mh->self) == mh);
  if (mh->prev != NULL) mh->prev->next = mh->next;
  else map_tracked = mh->next;
  if (mh->next != NULL) mh->next->prev = mh->prev;
  mh->prev = mh->next = NULL;
  mh->owner = NULL;
  mh->self = NULL;
}

static void map_h_finalizer(SEXP xp) {
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(xp);
  if (mh != NULL) {
    map_h_untrack(mh);
    free(mh);
  }
  R_ClearExternalPtr(xp);
}

static SEXP map_h_make(mizu_shm *shm, const mizu_morsel_hdr *h, SEXP wrap) {
  mizu_map_h *mh = calloc(1, sizeof(*mh));
  if (mh == NULL) Rf_error("mizu: allocation failure");
  mh->shm = shm;
  mh->h = *h;
  mizu_morsel_sizer_init(&mh->sizer);
  SEXP xp = PROTECT(R_MakeExternalPtr(mh, mizu_map_tag, wrap));
  R_RegisterCFinalizerEx(xp, map_h_finalizer, TRUE);
  UNPROTECT(1);
  return xp;
}

static mizu_map_h *map_h_get(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_map_tag)
    Rf_error("mizu: not a map handle");
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(xp);
  if (mh == NULL) Rf_error("mizu: map handle is closed");
  return mh;
}

#ifdef MIZU_DEBUG
typedef struct map_use_call {
  SEXP (*fn)(void *);
  void *data;
} map_use_call;

static SEXP map_use_run(void *data) {
  map_use_call *call = (map_use_call *) data;
  return call->fn(call->data);
}

static void map_use_clean(void *data, Rboolean jump) {
  (void) jump;
  mizu_map_h *mh = (mizu_map_h *) data;
  MIZU_R_ASSERT(mh->in_use > 0);
  mh->in_use--;
}

static SEXP map_use_protect(mizu_map_h *mh, SEXP (*fn)(void *), void *data) {
  MIZU_R_ASSERT(mh->in_use < UINT32_MAX);
  mh->in_use++;
  map_use_call call = { fn, data };
  return R_UnwindProtect(map_use_run, &call, map_use_clean, mh, NULL);
}
#endif

static uint32_t map_ordinal(mizu_map_h *mh, SEXP r_sexp) {
  int r = Rf_asInteger(r_sexp);
  if (r < 0 || (uint32_t) r >= mh->h.claim_n)
    Rf_error("mizu: runner ordinal out of range");
  return (uint32_t) r;
}

/* desc is the single descriptor stream's object; x the RAWVEC-section
   vector or NULL; desc_len the exact
   stream size when the R side already counted it (the region-less probe's
   bounded pass), or NULL to count here — so the descriptor costs one count
   pass and one write pass total, never two counts. msd fixes the
   region's morsel geometry (the R side derives it; prepared re-runs
   inherit it). A ranged stage copies n elements from x0 instead of requiring
   x itself to have exactly n elements. Returns list(name, map handle pinning
   the producer wrap); the caller pins the handle for the map's duration. */
static SEXP map_stage_impl(SEXP desc, SEXP x, SEXP desc_len_sexp, double nd,
                           SEXP template_sexp, double msd, R_xlen_t x0,
                           int ranged) {
  if (!(nd >= 1) || nd > MIZU_DBL_SAFE_INT)
    Rf_error("mizu: invalid map length");
  uint64_t n = (uint64_t) nd;
  if (!(msd >= 1) || msd > nd)
    Rf_error("mizu: invalid map morsel size");
  uint64_t morsel_size = (uint64_t) msd;
  /* a RAWSXP descriptor is already framed bytes (the 'I' interchange form
     of a spec map's descriptor) — memcpy, no serialize pass */
  const int desc_raw = TYPEOF(desc) == RAWSXP;
  size_t desc_len = desc_raw ? (size_t) XLENGTH(desc) :
    desc_len_sexp == R_NilValue ?
    mizu_view_serialize_count(desc) : (size_t) Rf_asReal(desc_len_sexp);
  if (desc_len == 0)
    Rf_error("mizu: invalid map descriptor size");

  uint32_t x_type = 0, out_type = 0;
  uint64_t x_len = 0, out_m = 0;
  size_t x_elt = 0;
  void *x_ptr = NULL;
  if (x != R_NilValue) {
    /* class-only integer64 rides the x section as bare int64 bytes — the
       wire tag carries the class; slices re-apply it (mizu_wire_alloc) */
    int wtype = mizu_view_is_int64(x) ? MIZU_TYPE_INT64 : (int) TYPEOF(x);
    x_elt = mizu_view_sizeof_elt(wtype);
    uint64_t xn = (uint64_t) XLENGTH(x);
    /* the pointer request stays last: the ALTREP/S4 rejections must
       short-circuit ahead of a writable accessor's materialization */
    if (x_elt == 0 || ALTREP(x) || Rf_isS4(x) ||
        (!ranged && xn != n) ||
        (ranged && (x0 < 0 || (uint64_t) x0 > xn ||
                    n > xn - (uint64_t) x0)) ||
        (x_ptr = mizu_vec_ptr(x)) == NULL)
      Rf_error("mizu: x is not eligible for the map raw section");
    x_type = (uint32_t) wtype;
    x_len = n * x_elt;
  }
  if (template_sexp != R_NilValue) {
    /* an integer64 template stamps the output area int64 — the wire tag
       carries the class; collect re-applies it (mizu_wire_alloc / the vec
       wrap) */
    int ot = TYPEOF(template_sexp) == REALSXP &&
      map_is_int64_classed(template_sexp) ?
      MIZU_TYPE_INT64 : (int) TYPEOF(template_sexp);
    out_m = (uint64_t) XLENGTH(template_sexp);
    if (mizu_view_sizeof_elt(ot) == 0 || out_m == 0)
      Rf_error("mizu: invalid map template");
    out_type = (uint32_t) ot;
  }

  mizu_morsel_hdr h;
  uint64_t size = mizu_morsel_layout(&h, n, morsel_size,
                                    desc_len, x_type, x_len, out_type, out_m,
                                    MIZU_MAX_WORKERS);
  /* the R-facing checks above pre-validate the geometry, so a layout
     refusal is always a size overflow (incl. n past the header's 2^48) */
  if (size == 0)
    Rf_error("mizu: map region too large");

  mizu_shm *shm;
  if (mizu_shm_create(&shm, (size_t) size) != MIZU_OK) {
    const char *summary, *hint;
    mizu_err_describe(mizu_last_error_category(), &summary, &hint);
    mizu_stop_shm((double) size,
                 "mizu: cannot create map region (%llu bytes): %s%s%s",
                 (unsigned long long) size, summary,
                 hint[0] != '\0' ? ". " : "", hint);
  }
  SEXP wrap = PROTECT(mizu_shm_wrap_producer(shm));
  unsigned char *b = (unsigned char *) shm->addr;
  memcpy(b, &h, sizeof(h));
  if (desc_raw) {
    if ((size_t) XLENGTH(desc) != desc_len)
      Rf_error("mizu: invalid map descriptor size");
    memcpy(b + h.desc_off, RAW(desc), desc_len);
  } else if (mizu_serialize_bounded(b + h.desc_off, desc_len, desc) !=
             desc_len) {
    Rf_error("mizu: map descriptor size changed between count and write");
  }
  if (x != R_NilValue)
    memcpy(b + h.x_off,
           (const unsigned char *) x_ptr + (size_t) x0 * x_elt,
           (size_t) h.x_len);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(out, 0, Rf_mkString(shm->name));
  SET_VECTOR_ELT(out, 1, map_h_make(shm, &h, wrap));
  UNPROTECT(2);
  return out;
}

SEXP mizu_map_stage(SEXP desc, SEXP x, SEXP desc_len_sexp, SEXP n_sexp,
                   SEXP template_sexp, SEXP morsel_sexp) {
  return map_stage_impl(desc, x, desc_len_sexp, Rf_asReal(n_sexp),
                        template_sexp, Rf_asReal(morsel_sexp), 0, 0);
}

static R_xlen_t map_stream_range(SEXP x, SEXP lo_sexp, SEXP hi_sexp,
                                 uint64_t *n) {
  double lo = Rf_asReal(lo_sexp), hi = Rf_asReal(hi_sexp);
  if (!(lo >= 1) || !(hi >= lo) || lo != floor(lo) || hi != floor(hi) ||
      hi > (double) XLENGTH(x))
    Rf_error("mizu: invalid stream slice range");
  *n = (uint64_t) (hi - lo + 1);
  return (R_xlen_t) lo - 1;
}

/* A spec stream's raw-x chunk: stage [lo, hi] straight from the original
   vector, without the owning slice the general xslice helper would allocate.
   ALTREP inputs stay on the descriptor path selected by mizu_map_eligible. */
SEXP mizu_map_stage_range(SEXP desc, SEXP x, SEXP lo_sexp, SEXP hi_sexp,
                          SEXP template_sexp) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    Rf_error("mizu: x is not eligible for the map raw section");
  }
  uint64_t n;
  R_xlen_t x0 = map_stream_range(x, lo_sexp, hi_sexp, &n);
  return map_stage_impl(desc, x, R_NilValue, (double) n, template_sexp,
                        (double) n, x0, 1);
}

// Worker-side context -----------------------------------------------------------

/* Runners attach writable — every runner CASes the shared morsel
   state, not just the template path's output-area stores —
   and no-populate, so a large RAWVEC x still demand-pages per worker; the
   read-only consumer open remains for passive readers. Both failure modes
   raise ordinary R errors — they happen inside the task eval, so they
   publish as the runner's ERR result (or the CANCEL drop absorbs them on
   the timeout path, where the submitter unlinked the region under a
   straggler) — never the fatal infrastructure path. */
SEXP mizu_map_open(SEXP name_sexp, SEXP writable_sexp) {
  if (TYPEOF(name_sexp) != STRSXP || XLENGTH(name_sexp) != 1)
    Rf_error("mizu: expected a map region name");
  const char *name = CHAR(STRING_ELT(name_sexp, 0));
  mizu_shm *shm;
  mizu_status st = Rf_asLogical(writable_sexp) == TRUE ?
    mizu_shm_open_rw(&shm, name, 0) : mizu_shm_open(&shm, name);
  if (st != MIZU_OK)
    mizu_stop_shm(NA_REAL, "mizu: cannot open map region '%s' — its "
                 "submitter died or the map ended", name);
  mizu_morsel_hdr h;
  const char *err = mizu_morsel_hdr_check(shm->addr, shm->size, &h);
  if (err != NULL) {
    mizu_shm_close(shm, 0);
    Rf_error("mizu: invalid map region: %s", err);
  }
  SEXP wrap = PROTECT(mizu_shm_wrap_consumer(shm));
  SEXP out = map_h_make(shm, &h, wrap);
  UNPROTECT(1);
  return out;
}

SEXP mizu_map_desc(SEXP xp) {
  mizu_map_h *mh = map_h_get(xp);
  unsigned char *desc = (unsigned char *) mh->shm->addr + mh->h.desc_off;
  /* the descriptor's codec identity rides its first byte: the 'I'
     interchange form (a spec map) or this binding's private stream — the
     one branch the reader dispatch needs */
  if (mh->h.desc_len >= 1 && desc[0] == MIZU_INTEROP_MAGIC)
    return mizu_interop_read_map_desc(desc, (size_t) mh->h.desc_len,
                                      R_GlobalEnv);
  return mizu_view_unserialize_from(desc, (size_t) mh->h.desc_len);
}

/* The template-path flag off the cached header (a spec map's runner reads
   it here — the kind-2 stream carries no per-runner flag). */
SEXP mizu_map_is_template(SEXP xp) {
  return Rf_ScalarLogical(map_h_get(xp)->h.out_type != 0);
}

/* Runner misses use the geometry to distinguish private single-morsel
   contexts from reusable multi-morsel contexts. */
SEXP mizu_map_n_morsels(SEXP xp) {
  return Rf_ScalarReal((double) map_h_get(xp)->h.n_morsels);
}

static SEXP map_slice_copy(mizu_map_h *mh, uint64_t lo, uint64_t hi) {
  size_t elt = mizu_view_sizeof_elt((int) mh->h.x_type);
  R_xlen_t len = (R_xlen_t) (hi - lo + 1);
  SEXP out = mizu_wire_alloc((int) mh->h.x_type, len);
  memcpy(mizu_vec_ptr(out),
         (unsigned char *) mh->shm->addr + mh->h.x_off +
         (size_t) (lo - 1) * elt,
         (size_t) len * elt);
  return out;
}

SEXP mizu_map_slice(SEXP xp, SEXP lo_sexp, SEXP hi_sexp) {
  mizu_map_h *mh = map_h_get(xp);
  if (mh->h.x_kind != MIZU_MORSEL_X_RAW)
    Rf_error("mizu: map region has no x section");
  double lo = Rf_asReal(lo_sexp), hi = Rf_asReal(hi_sexp);
  if (!(lo >= 1) || !(hi >= lo) || lo != floor(lo) || hi != floor(hi) ||
      hi > (double) mh->h.n)
    Rf_error("mizu: map slice out of range");
  return map_slice_copy(mh, (uint64_t) lo, (uint64_t) hi);
}

/* Submitter-side x slice [lo, hi] for a streaming map's chunk payload:
   one owning vector, names dropped (they stay submitter-side for
   assembly). The element-read discipline mirrors mizu_map_batch: an
   atomic non-ALTREP x is one allocVector + memcpy; an ALTREP with a data
   block behind it (a received mizu/mori view) memcpy's the shared pages
   through DATAPTR_OR_NULL — never the writable accessors, so no COW
   materialization of the whole vector and no early zc release; an ALTREP
   without data slices per element for the compact sequences (base R's
   only no-data atomic ALTREPs — a DATAPTR request would materialize
   wholesale), while any other — a foreign class — materializes through
   its own DATAPTR method into the memcpy path. Class-only integer64
   re-applies the class through the wire allocator (the MIZU_TYPE_INT64
   discipline). STRSXP / VECSXP / EXPRSXP slice per element (shallow). */
SEXP mizu_map_xslice(SEXP x, SEXP lo_sexp, SEXP hi_sexp) {
  const SEXPTYPE xt = TYPEOF(x);
  /* the type gate ahead of the range gate: a wrong type reports itself,
     not XLENGTH's generic error */
  switch (xt) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
  case STRSXP: case VECSXP: case EXPRSXP:
    break;
  default:
    Rf_error("mizu: unsupported stream slice type");
  }
  uint64_t nr;
  const R_xlen_t l0 = map_stream_range(x, lo_sexp, hi_sexp, &nr);
  const R_xlen_t len = (R_xlen_t) nr;
  switch (xt) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP: {
    /* the slice is a fresh owning vector either way, so the ALTREP-
       tolerant gate covers int64 views (the strict gate would drop the
       class and hand f bare doubles holding int64 bit patterns) */
    const int i64 = xt == REALSXP && mizu_view_is_int64_any(x);
    const int wt = i64 ? MIZU_TYPE_INT64 : (int) xt;
    const size_t elt = mizu_view_sizeof_elt(wt);
    const void *src = map_ro_ptr(x);
    /* a no-data ALTREP outside the compact sequences is a foreign class:
       materialize through its own DATAPTR method */
    if (src == NULL && xt != INTSXP && xt != REALSXP) src = DATAPTR_RO(x);
    if (src != NULL) {
      SEXP out = PROTECT(mizu_wire_alloc(wt, len));
      memcpy(mizu_vec_ptr(out),
             (const unsigned char *) src + (size_t) l0 * elt,
             (size_t) len * elt);
      UNPROTECT(1);
      return out;
    }
    SEXP out = PROTECT(Rf_allocVector(xt, len));
    if (xt == INTSXP) {
      for (R_xlen_t i = 0; i < len; i++)
        INTEGER(out)[i] = INTEGER_ELT(x, l0 + i);
    } else {
      for (R_xlen_t i = 0; i < len; i++)
        REAL(out)[i] = REAL_ELT(x, l0 + i);
    }
    UNPROTECT(1);
    return out;
  }
  case STRSXP: {
    SEXP out = PROTECT(Rf_allocVector(STRSXP, len));
    for (R_xlen_t i = 0; i < len; i++)
      SET_STRING_ELT(out, i, STRING_ELT(x, l0 + i));
    UNPROTECT(1);
    return out;
  }
  case VECSXP: case EXPRSXP: {
    SEXP out = PROTECT(Rf_allocVector(xt, len));
    for (R_xlen_t i = 0; i < len; i++)
      SET_VECTOR_ELT(out, i, VECTOR_ELT(x, l0 + i));
    UNPROTECT(1);
    return out;
  }
  default:
    Rf_error("mizu: unsupported stream slice type");
  }
}

SEXP mizu_map_xlist_slice(SEXP x, SEXP lo_sexp, SEXP hi_sexp) {
  const SEXPTYPE xt = TYPEOF(x);
  switch (xt) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
  case STRSXP: case VECSXP: case EXPRSXP:
    break;
  default:
    Rf_error("mizu: unsupported stream slice type");
  }
  uint64_t nr;
  const R_xlen_t l0 = map_stream_range(x, lo_sexp, hi_sexp, &nr);
  const R_xlen_t len = (R_xlen_t) nr;
  const int i64 = xt == REALSXP && mizu_view_is_int64_any(x);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, len));
  for (R_xlen_t i = 0; i < len; i++) {
    const R_xlen_t idx = l0 + i;
    SEXP elt;
    switch (xt) {
    case VECSXP: case EXPRSXP:
      elt = VECTOR_ELT(x, idx);
      break;
    case LGLSXP:  elt = Rf_ScalarLogical(LOGICAL_ELT(x, idx)); break;
    case INTSXP:  elt = Rf_ScalarInteger(INTEGER_ELT(x, idx)); break;
    case REALSXP: elt = Rf_ScalarReal(REAL_ELT(x, idx)); break;
    case CPLXSXP: elt = Rf_ScalarComplex(COMPLEX_ELT(x, idx)); break;
    case RAWSXP:  elt = Rf_ScalarRaw(RAW_ELT(x, idx)); break;
    case STRSXP:  elt = Rf_ScalarString(STRING_ELT(x, idx)); break;
    default:      Rf_error("mizu: unsupported stream slice type");
    }
    SET_VECTOR_ELT(out, i, elt);
    if (i64) Rf_classgets(elt, mizu_view_int64_class);
  }
  UNPROTECT(1);
  return out;
}

/* Template-path write of element e's value at its disjoint output-area
   offset. "Like vapply" means exactly vapply, coercions included: exact
   type memcpys, an upward coercion (logical -> integer -> double ->
   complex) goes through R's own coerceVector so NA semantics match.
   Shared by mizu_map_write and the batch loop; protects value itself, so
   an unprotected Rf_eval result can ride in. */
static void map_write_value(mizu_map_h *mh, double e, SEXP value) {
  if (!(e >= 1) || e > (double) mh->h.n)
    Rf_error("mizu: map element index out of range");
  int vt = TYPEOF(value), ot = (int) mh->h.out_type;
  /* int64 joins no coercion lattice: the value must be integer64 already,
     and the write stays a memcpy (a coerceVector to tag 32 is not a
     thing) */
  int widens = ot == MIZU_TYPE_INT64 ?
    (vt == REALSXP && map_is_int64_classed(value)) :
    vt == ot ||
    (ot == INTSXP  && vt == LGLSXP) ||
    (ot == REALSXP && (vt == LGLSXP || vt == INTSXP)) ||
    (ot == CPLXSXP && (vt == LGLSXP || vt == INTSXP || vt == REALSXP));
  if (!widens || Rf_xlength(value) != (R_xlen_t) mh->h.out_m)
    Rf_error("mizu: map values must be type '%s' and length %llu",
             map_type_name(ot), (unsigned long long) mh->h.out_m);
  unsigned char *dst = (unsigned char *) mh->shm->addr + mh->h.out_off +
    (size_t) (e - 1) * (mh->h.out_m * mh->h.out_elt);
  size_t nbytes = (size_t) (mh->h.out_m * mh->h.out_elt);
  if (vt != ot && ot != MIZU_TYPE_INT64) {
    PROTECT(value);
    value = PROTECT(Rf_coerceVector(value, (SEXPTYPE) ot));
    memcpy(dst, mizu_vec_ptr(value), nbytes);
    UNPROTECT(2);
  } else {
    memcpy(dst, mizu_vec_ptr(value), nbytes);
  }
}

SEXP mizu_map_write(SEXP xp, SEXP e_sexp, SEXP value) {
  mizu_map_h *mh = map_h_get(xp);
  if (mh->h.out_type == 0)
    Rf_error("mizu: map region has no output area");
  map_write_value(mh, Rf_asReal(e_sexp), value);
  return R_NilValue;
}

/* One batch's whole element loop, in C — what lapply does: the call
   f(elt, ...) is built once with the constant dots spliced in (names
   preserved), and only the element cell's CAR is swapped per iteration
   under Rf_eval in the caller's frame (rho), matching do.call's
   parent.frame() semantics. Absorbs the two other per-element .Calls:
   template writes go straight to the output area (xp NULL — the blob
   path — is always generic), and the seeded path shares
   mizu_map_rng_install's install-and-jump step.
   ei_sexp is an R-allocated REALSXP(1) cell, zeroed at entry, that the
   loop stamps with the in-flight element index before each eval, so the
   R side's error handler annotates an escaping error with the failing
   element — the "first by element index" contract. x is the descriptor or
   stream source vector, or NULL to read xp's RAWVEC section directly; base
   is the 0-based offset of element lo. char_m is zero for generic results,
   or the template length for one flattened character vector per batch.
   Returns the batch's value list or character vector, or NULL on the direct
   template path. */
static SEXP map_batch_impl(mizu_map_h *mh, SEXP f, SEXP dots, SEXP x,
                           SEXP base_sexp, SEXP lo_sexp, SEXP hi_sexp,
                           SEXP char_m_sexp, SEXP sr, double *ei, SEXP rho) {
  int tmpl = mh != NULL && mh->h.out_type != 0;
  const int raw_x = mh != NULL && x == R_NilValue &&
    mh->h.x_kind == MIZU_MORSEL_X_RAW;
  double lo = Rf_asReal(lo_sexp), hi = Rf_asReal(hi_sexp);
  double base = Rf_asReal(base_sexp);
  if (!(lo >= 1) || !(hi >= lo) || !(base >= 0) ||
      base + (hi - lo + 1) >
        (raw_x ? (double) mh->h.n : (double) XLENGTH(x)) ||
      (tmpl && hi > (double) mh->h.n))
    Rf_error("mizu: invalid map batch range");
  if (dots != R_NilValue && TYPEOF(dots) != VECSXP)
    Rf_error("mizu: invalid map dots");
  if (TYPEOF(rho) != ENVSXP)
    Rf_error("mizu: invalid evaluation environment");
  R_xlen_t len = (R_xlen_t) (hi - lo + 1);
  R_xlen_t base0 = (R_xlen_t) base;
  double cm = Rf_asReal(char_m_sexp);
  if (!(cm >= 0) || cm != floor(cm) || cm > (double) R_XLEN_T_MAX ||
      (tmpl && cm != 0) ||
      (cm > 0 && len > R_XLEN_T_MAX / (R_xlen_t) cm))
    Rf_error("mizu: invalid character template length");
  const R_xlen_t char_m = (R_xlen_t) cm;

  int state[6];
  int seeded = sr != R_NilValue;
  if (seeded) {
    if (TYPEOF(sr) != INTSXP || XLENGTH(sr) != 6)
      Rf_error("mizu: invalid RNG stream state");
    memcpy(state, INTEGER(sr), 6 * sizeof(int));
  }

  R_xlen_t ndots = dots == R_NilValue ? 0 : XLENGTH(dots);
  SEXP args = PROTECT(Rf_allocList((int) (1 + ndots)));
  SEXP elt_cell = args;
  SEXP tail = elt_cell;
  SEXP dnames = ndots > 0 ? Rf_getAttrib(dots, R_NamesSymbol) : R_NilValue;
  for (R_xlen_t j = 0; j < ndots; j++) {
    tail = CDR(tail);
    SEXP dv = VECTOR_ELT(dots, j);
    /* language values reach f as values, not as argument expressions to
       re-evaluate (the lapply discipline: FUN(X[[i]], ...) extracts, so a
       symbol / call / promise constant crosses unevaluated) */
    switch (TYPEOF(dv)) {
    case SYMSXP: case LANGSXP: case PROMSXP:
      SETCAR(tail, Rf_lang2(R_QuoteSymbol, dv));
      break;
    default:
      SETCAR(tail, dv);
      break;
    }
    if (dnames != R_NilValue) {
      SEXP nm = STRING_ELT(dnames, j);
      if (nm != NA_STRING && CHAR(nm)[0] != '\0')
        SET_TAG(tail, Rf_install(CHAR(nm)));
    }
  }
  SEXP call = PROTECT(Rf_lcons(f, args));
  /* one shared quote(.) cell for language elements, its argument swapped
     per element (the dots' discipline above, without per-element churn) */
  SEXP elt_quote = PROTECT(Rf_lang2(R_QuoteSymbol, R_NilValue));

  SEXP out = R_NilValue;
  int np = 3;
  if (!tmpl) {
    out = PROTECT(Rf_allocVector(char_m > 0 ? STRSXP : VECSXP,
                                 char_m > 0 ? len * char_m : len));
    np++;
  }
  const int xt = raw_x ?
    (mh->h.x_type == MIZU_TYPE_INT64 ? REALSXP : (int) mh->h.x_type) :
    TYPEOF(x);
  /* A raw section's wire type identifies integer64 without an SEXP class;
     other int64 sources (a codec blob slice or resolved view) carry it on x.
     Class each scalar — a bare double would reinterpret the bit pattern. */
  const int xi64 = raw_x ? mh->h.x_type == MIZU_TYPE_INT64 :
    xt == REALSXP && map_is_int64_classed(x);
  /* A raw section reads the live mapping directly. Other atomic element
     reads hoist one data pointer: for a non-ALTREP x its own block; for an
     ALTREP with data behind it (a mizu view, a foreign shared vector, a
     materialized one) the shared pages — the per-element writable accessors
     would COW-materialize the whole vector per worker. NULL when an ALTREP
     has no data block (a compact 1:n), where the element accessors stand
     (never DATAPTR: a writable request would expand the whole sequence per
     chunk task). */
  const void *xd = NULL;
  if (raw_x) {
    xd = (unsigned char *) mh->shm->addr + mh->h.x_off;
  } else if (mizu_view_sizeof_elt(xt) != 0) {
    xd = map_ro_ptr(x);
  }
  for (R_xlen_t i = 0; i < len; i++) {
    if ((i & 63) == 0) R_CheckUserInterrupt();
    double e = lo + (double) i;
    *ei = e;
    if (seeded) mizu_map_rng_step(state);
    R_xlen_t idx = base0 + i;
    SEXP elt;
    switch (xt) {
    case VECSXP: case EXPRSXP:
      elt = VECTOR_ELT(x, idx);
      break;
    case LGLSXP:
      elt = Rf_ScalarLogical(xd == NULL ? LOGICAL_ELT(x, idx)
                                        : ((const int *) xd)[idx]);
      break;
    case INTSXP:
      elt = Rf_ScalarInteger(xd == NULL ? INTEGER_ELT(x, idx)
                                        : ((const int *) xd)[idx]);
      break;
    case REALSXP:
      elt = Rf_ScalarReal(xd == NULL ? REAL_ELT(x, idx)
                                     : ((const double *) xd)[idx]);
      break;
    case CPLXSXP:
      elt = Rf_ScalarComplex(xd == NULL ? COMPLEX_ELT(x, idx)
                                        : ((const Rcomplex *) xd)[idx]);
      break;
    case RAWSXP:
      elt = Rf_ScalarRaw(xd == NULL ? RAW_ELT(x, idx)
                                    : ((const Rbyte *) xd)[idx]);
      break;
    case STRSXP:  elt = Rf_ScalarString(STRING_ELT(x, idx)); break;
    default:      Rf_error("mizu: unsupported map element type");
    }
    switch (TYPEOF(elt)) {
    case SYMSXP: case LANGSXP: case PROMSXP:
      SETCADR(elt_quote, elt);
      SETCAR(elt_cell, elt_quote);
      break;
    default:
      SETCAR(elt_cell, elt);
      break;
    }
    if (xi64) {
      /* anchored by the SETCAR above: classgets allocates */
      Rf_classgets(elt, mizu_view_int64_class);
    }
    SEXP v = PROTECT(Rf_eval(call, rho));
    if (tmpl) {
      map_write_value(mh, e, v);
    } else if (char_m > 0) {
      if (TYPEOF(v) != STRSXP || XLENGTH(v) != char_m)
        Rf_error("mizu: map values must be type 'character' and length %llu",
                 (unsigned long long) char_m);
      for (R_xlen_t j = 0; j < char_m; j++)
        SET_STRING_ELT(out, i * char_m + j, STRING_ELT(v, j));
    } else {
      SET_VECTOR_ELT(out, i, v);
    }
    UNPROTECT(1);
  }
  UNPROTECT(np);
  return out;
}

#ifdef MIZU_DEBUG
typedef struct map_batch_call {
  mizu_map_h *mh;
  SEXP f, dots, x, base_sexp, lo_sexp, hi_sexp, char_m_sexp, sr, rho;
  double *ei;
} map_batch_call;

static SEXP map_batch_run(void *data) {
  map_batch_call *call = (map_batch_call *) data;
  return map_batch_impl(call->mh, call->f, call->dots, call->x,
                        call->base_sexp, call->lo_sexp, call->hi_sexp,
                        call->char_m_sexp, call->sr, call->ei, call->rho);
}
#endif

SEXP mizu_map_batch(SEXP xp, SEXP f, SEXP dots, SEXP x, SEXP base_sexp,
                    SEXP lo_sexp, SEXP hi_sexp, SEXP char_m_sexp, SEXP sr,
                    SEXP ei_sexp, SEXP rho) {
  /* first, so every error below leaves the cell at zero: the runner
     reuses one cell across batches and reads it in its error handler */
  if (TYPEOF(ei_sexp) != REALSXP || XLENGTH(ei_sexp) != 1)
    Rf_error("mizu: invalid element-index cell");
  double *ei = REAL(ei_sexp);
  *ei = 0;
  mizu_map_h *mh = xp == R_NilValue ? NULL : map_h_get(xp);
#ifdef MIZU_DEBUG
  if (mh != NULL) {
    map_batch_call call = { mh, f, dots, x, base_sexp, lo_sexp, hi_sexp,
                            char_m_sexp, sr, rho, ei };
    return map_use_protect(mh, map_batch_run, &call);
  }
#endif
  return map_batch_impl(mh, f, dots, x, base_sexp, lo_sexp, hi_sexp,
                        char_m_sexp, sr, ei, rho);
}

/* The output area's gather storage type: an int64 area reads as unclassed
   double storage — the wire alloc or the stream's assembly re-applies the
   class. */
static SEXPTYPE map_gather_dt(const mizu_map_h *mh) {
  return mh->h.out_type == MIZU_TYPE_INT64 ?
    REALSXP : (SEXPTYPE) mh->h.out_type;
}

static int map_gather_count(const mizu_map_h *mh, R_xlen_t *out) {
  const uint64_t n = mh->h.n, m = mh->h.out_m;
  if (m == 0 || n > (uint64_t) R_XLEN_T_MAX / m) return 0;
  *out = (R_xlen_t) (n * m);
  return 1;
}

static int map_gather_geometry(const mizu_map_h *mh, R_xlen_t cap,
                               R_xlen_t off, size_t *byte_off,
                               size_t *nbytes) {
  R_xlen_t count;
  const size_t elt = (size_t) mh->h.out_elt;
  if (!map_gather_count(mh, &count) || elt == 0 || cap < 0 || off < 0 ||
      off > cap || count > cap - off ||
      (uint64_t) count > SIZE_MAX / elt ||
      (uint64_t) off > SIZE_MAX / elt)
    return 0;
  *byte_off = (size_t) off * elt;
  *nbytes = (size_t) count * elt;
  return 1;
}

/* The gather's one memcpy: the whole output area into dst at flat element
   offset off, bounded by dst's element capacity. */
static void map_gather_memcpy(const mizu_map_h *mh, unsigned char *dst,
                              R_xlen_t cap, R_xlen_t off) {
  size_t byte_off, nbytes;
  if (!map_gather_geometry(mh, cap, off, &byte_off, &nbytes))
    Rf_error("mizu: invalid map gather range");
  memcpy(dst + byte_off,
         (const unsigned char *) mh->shm->addr + mh->h.out_off, nbytes);
}

/* Submitter-side assembly: n × m results move cross-process exactly once,
   unserialized — one mizu_wire_alloc + one memcpy (an int64 area arrives
   classed). Names and dim are the R side's. */
SEXP mizu_map_gather(SEXP xp) {
  mizu_map_h *mh = map_h_get(xp);
  if (mh->h.out_type == 0)
    Rf_error("mizu: map region has no output area");
  R_xlen_t len;
  if (!map_gather_count(mh, &len))
    Rf_error("mizu: map output is too large");
  SEXP out = mizu_wire_alloc((int) mh->h.out_type, len);
  map_gather_memcpy(mh, mizu_vec_ptr(out), len, 0);
  return out;
}

/* A spec stream's chunk gather: copy its whole output area into the final
   accumulator at a zero-based flat element offset, without a temporary
   gathered vector and splice. The accumulator is unclassed integer64 storage
   until map_assemble re-applies the template's class. (pymizu's
   _map_gather_into takes the same offset in bytes, not elements.) */
SEXP mizu_map_gather_into(SEXP xp, SEXP out, SEXP offset_sexp) {
  mizu_map_h *mh = map_h_get(xp);
  if (mh->h.out_type == 0)
    Rf_error("mizu: map region has no output area");
  unsigned char *dst = TYPEOF(out) == map_gather_dt(mh) ?
    (unsigned char *) mizu_vec_ptr(out) : NULL;
  if (dst == NULL)
    Rf_error("mizu: invalid map gather arguments");
  R_xlen_t len;
  if (!map_gather_count(mh, &len))
    Rf_error("mizu: map output is too large");
  double offset = Rf_asReal(offset_sexp);
  if (!(offset >= 0) || offset != floor(offset) ||
      offset > (double) XLENGTH(out) ||
      (double) len > (double) XLENGTH(out) - offset)
    Rf_error("mizu: invalid map gather range");
  map_gather_memcpy(mh, dst, XLENGTH(out), (R_xlen_t) offset);
  return R_NilValue;
}

#ifdef MIZU_TEST_HOOKS
static uint64_t test_map_u64(SEXP x) {
  const double v = Rf_asReal(x);
  if (!(v >= 0) || v != floor(v) || v >= MIZU_DBL_U64)
    Rf_error("mizu test: invalid unsigned fixture geometry");
  return (uint64_t) v;
}

SEXP mizu_test_map_gather(SEXP n_sexp, SEXP m_sexp, SEXP elt_sexp,
                          SEXP cap_sexp, SEXP off_sexp) {
  enum { SRC_N = 64, CANARY = 8, DST_N = SRC_N + 2 * CANARY };
  const uint64_t n = test_map_u64(n_sexp), m = test_map_u64(m_sexp);
  const uint64_t elt = test_map_u64(elt_sexp);
  const double capd = Rf_asReal(cap_sexp), offd = Rf_asReal(off_sexp);
  if (elt == 0 || elt > UINT32_MAX || !(capd >= 0) || !(offd >= 0) ||
      capd != floor(capd) || offd != floor(offd) ||
      capd > (double) R_XLEN_T_MAX || offd > (double) R_XLEN_T_MAX)
    Rf_error("mizu test: invalid gather fixture");
  unsigned char src[SRC_N], dst[DST_N];
  for (size_t i = 0; i < sizeof src; i++) src[i] = (unsigned char) i;
  memset(dst, 0xA5, sizeof dst);
  mizu_shm shm = {0};
  shm.addr = src;
  shm.size = sizeof src;
  mizu_map_h mh = {0};
  mh.shm = &shm;
  mh.h.n = n;
  mh.h.out_m = m;
  mh.h.out_elt = (uint32_t) elt;
  size_t byte_off = 0, nbytes = 0;
  const int ok = map_gather_geometry(&mh, (R_xlen_t) capd, (R_xlen_t) offd,
                                     &byte_off, &nbytes);
  if (ok) {
    if (byte_off > sizeof src || nbytes > sizeof src - byte_off)
      Rf_error("mizu test: gather exceeds the fixture buffer");
    map_gather_memcpy(&mh, dst + CANARY, (R_xlen_t) capd, (R_xlen_t) offd);
  }
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(out, 0, Rf_ScalarLogical(ok));
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, sizeof dst));
  memcpy(RAW(bytes), dst, sizeof dst);
  SET_VECTOR_ELT(out, 1, bytes);
  UNPROTECT(2);
  return out;
}
#endif

/* The view collect's matrix dim: R's dim<- coerces every entry to integer
   range, so a header geometry with a dimension past INT_MAX declines
   rather than fabricating a matrix from a wrapped (int) cast. Fresh
   UNPROTECTED. */
static SEXP map_dim_build(uint64_t n, uint64_t m) {
  if (n > (uint64_t) INT_MAX || m > (uint64_t) INT_MAX)
    Rf_error("mizu: map output dimensions (%llu x %llu) exceed what R's "
             "dim attribute represents (max %d per dimension)",
             (unsigned long long) m, (unsigned long long) n, INT_MAX);
  SEXP dim = Rf_allocVector(INTSXP, 2);
  INTEGER(dim)[0] = (int) m;
  INTEGER(dim)[1] = (int) n;
  return dim;
}

/* The dim gate as a test hook (a geometry that trips it is impractical to
   stage): the dim the view collect would build, or its error. */
SEXP mizu_map_dim_call(SEXP n_sexp, SEXP m_sexp) {
  double nd = Rf_asReal(n_sexp), md = Rf_asReal(m_sexp);
  if (!(nd >= 0) || !(md >= 0) || nd != floor(nd) || md != floor(md) ||
      nd >= MIZU_DBL_I64 || md >= MIZU_DBL_I64)
    Rf_error("mizu: invalid map dimensions");
  return map_dim_build((uint64_t) nd, (uint64_t) md);
}

/* `.collect = "view"`: the output area wrapped as an ALTREP view over the
   map region's own pages — no gather memcpy. Names / dim / dimnames are
   applied here, not R-side: the R setters see a shared object and
   duplicate, and the default ALTREP duplicate materializes (the vec
   classes register no Duplicate method). The keeper is the map handle
   itself: its prot chain pins the producer wrap, so the region lives
   until the view is released (the R side marks the map state consumed, so
   a prepared re-run restages instead of overwriting the pages). With no
   mori-shm hop in that chain the view never crosses by reference — a
   re-send degrades to a materializing copy, as the region is not an MIZH
   layout and REF resolution would misread it. */
SEXP mizu_map_gather_view(SEXP xp, SEXP nms, SEXP tn) {
  mizu_map_h *mh = map_h_get(xp);
  if (mh->h.out_type == 0)
    Rf_error("mizu: map region has no output area");
  uint64_t n = mh->h.n, m = mh->h.out_m;
  SEXP view = PROTECT(mizu_view_vec_wrap(
    (unsigned char *) mh->shm->addr + mh->h.out_off, (R_xlen_t) (n * m),
    (int) mh->h.out_type, xp, NULL, NULL));
  if (m == 1) {
    if (nms != R_NilValue) Rf_setAttrib(view, R_NamesSymbol, nms);
    UNPROTECT(1);
    return view;
  }
  SEXP dim = PROTECT(map_dim_build(n, m));
  Rf_setAttrib(view, R_DimSymbol, dim);
  if (tn != R_NilValue || nms != R_NilValue) {
    SEXP dn = PROTECT(Rf_allocVector(VECSXP, 2));
    SET_VECTOR_ELT(dn, 0, tn);
    SET_VECTOR_ELT(dn, 1, nms);
    Rf_setAttrib(view, R_DimNamesSymbol, dn);
    UNPROTECT(1);
  }
  UNPROTECT(2);
  return view;
}

/* The Arrow export's locate for a `.collect = "view"` output view: when
   keeper (the view's first chain hop) is a live map handle with an output
   area, fills the region name, the area's offset and wire type, its
   element count, its address in this process and the handle's NA-free
   memo (valid while keeper is), and returns 1. Total — a foreign keeper,
   a closed handle or a template-less region returns 0 and the column
   takes the copy path. */
int mizu_map_view_locate(SEXP keeper, char *name, size_t name_cap,
                         int64_t *off, int *type, int64_t *length,
                         const void **data, int **clean) {
  if (TYPEOF(keeper) != EXTPTRSXP ||
      R_ExternalPtrTag(keeper) != mizu_map_tag)
    return 0;
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(keeper);
  if (mh == NULL || mh->shm == NULL || mh->shm->addr == NULL ||
      mh->h.out_type == 0)
    return 0;
  const size_t len = strlen(mh->shm->name);
  if (len == 0 || len >= name_cap) return 0;
  memcpy(name, mh->shm->name, len + 1);
  *off = (int64_t) mh->h.out_off;
  *type = (int) mh->h.out_type;
  *length = (int64_t) (mh->h.n * mh->h.out_m);
  *data = (const unsigned char *) mh->shm->addr + mh->h.out_off;
  *clean = &mh->out_clean;
  return 1;
}

/* Character-template assembly: one allocation and one CHARSXP pointer copy
   per result element, replacing vapply's per-element R identity call. Every
   collected value is checked before it lands, with the direct output area's
   type/length error wording. Fresh result UNPROTECTED at return. */
SEXP mizu_map_char_assemble(SEXP out, SEXP template) {
  if (TYPEOF(out) != VECSXP || TYPEOF(template) != STRSXP)
    Rf_error("mizu: invalid map assembly arguments");
  const R_xlen_t n = XLENGTH(out), m = XLENGTH(template);
  if (m < 1)
    Rf_error("mizu: invalid map assembly arguments");
  if (n > R_XLEN_T_MAX / m)
    Rf_error("mizu: map output is too large");
  SEXP res = PROTECT(Rf_allocVector(STRSXP, n * m));
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP value = VECTOR_ELT(out, i);
    if (TYPEOF(value) != STRSXP || XLENGTH(value) != m)
      Rf_error("mizu: map values must be type 'character' and length %llu",
               (unsigned long long) m);
    for (R_xlen_t j = 0; j < m; j++)
      SET_STRING_ELT(res, i * m + j, STRING_ELT(value, j));
  }
  UNPROTECT(1);
  return res;
}

/* Collected-runner assembly: one pass splices batch values into out by
   element position. Histories and ms are chunk-local; base shifts the output
   element offset and n bounds the chunk independently of the full output.
   Generic lists have mult = 1; flattened character results carry mult CHARSXPs
   per element. A range or length mismatch is protocol corruption. */
SEXP mizu_map_splice(SEXP out, SEXP results, SEXP ms_sexp, SEXP base_sexp,
                     SEXP n_sexp, SEXP mult_sexp) {
  SEXPTYPE type = TYPEOF(out);
  if ((type != VECSXP && type != STRSXP) || TYPEOF(results) != VECSXP)
    Rf_error("mizu: invalid map splice arguments");
  double ms = Rf_asReal(ms_sexp);
  if (!(ms >= 1))
    Rf_error("mizu: invalid morsel size");
  double base = Rf_asReal(base_sexp), n = Rf_asReal(n_sexp),
         mult = Rf_asReal(mult_sexp);
  if (!(base >= 0) || !(n >= 0) || !(mult >= 1) ||
      base != floor(base) || n != floor(n) || mult != floor(mult) ||
      mult > (double) R_XLEN_T_MAX ||
      base + n > (double) XLENGTH(out) / mult)
    Rf_error("mizu: invalid map splice range");
  const R_xlen_t mult0 = (R_xlen_t) mult, base0 = (R_xlen_t) base;
  for (R_xlen_t r = 0; r < XLENGTH(results); r++) {
    SEXP res = VECTOR_ELT(results, r);
    if (TYPEOF(res) != VECSXP || XLENGTH(res) < 3)
      Rf_error("mizu: invalid map runner result");
    SEXP hm = VECTOR_ELT(res, 0), hk = VECTOR_ELT(res, 1),
         vals = VECTOR_ELT(res, 2);
    if (TYPEOF(hm) != REALSXP || TYPEOF(hk) != REALSXP ||
        TYPEOF(vals) != VECSXP || XLENGTH(hk) != XLENGTH(hm) ||
        XLENGTH(vals) != XLENGTH(hm))
      Rf_error("mizu: invalid map runner result");
    const double *mh = REAL(hm), *kh = REAL(hk);
    for (R_xlen_t b = 0; b < XLENGTH(hm); b++) {
      if (!(mh[b] >= 0) || !(kh[b] >= 1))
        Rf_error("mizu: invalid map batch range");
      double lo_d = mh[b] * ms + 1, hi_d = (mh[b] + kh[b]) * ms;
      if (hi_d > n) hi_d = n;
      if (!(lo_d >= 1) || lo_d > n || hi_d < lo_d)
        Rf_error("mizu: invalid map batch range");
      R_xlen_t lo = (R_xlen_t) lo_d;
      R_xlen_t len = (R_xlen_t) (hi_d - lo_d + 1) * mult0;
      SEXP bv = VECTOR_ELT(vals, b);
      if (TYPEOF(bv) != type || XLENGTH(bv) != len)
        Rf_error("mizu: map batch result length mismatch");
      R_xlen_t at = (base0 + lo - 1) * mult0;
      for (R_xlen_t i = 0; i < len; i++) {
        if (type == VECSXP)
          SET_VECTOR_ELT(out, at + i, VECTOR_ELT(bv, i));
        else
          SET_STRING_ELT(out, at + i, STRING_ELT(bv, i));
      }
    }
  }
  return R_NilValue;
}

/* Streaming-path assembly: one chunk's generic list or flattened character
   vector into out at its logical element offset. */
SEXP mizu_map_vsplice(SEXP out, SEXP lo_sexp, SEXP vals, SEXP mult_sexp) {
  SEXPTYPE type = TYPEOF(out);
  if ((type != VECSXP && type != STRSXP) || TYPEOF(vals) != type)
    Rf_error("mizu: invalid map splice arguments");
  double mult = Rf_asReal(mult_sexp);
  if (!(mult >= 1) || mult != floor(mult) ||
      mult > (double) R_XLEN_T_MAX)
    Rf_error("mizu: invalid map splice arguments");
  const R_xlen_t mult0 = (R_xlen_t) mult;
  double lo = Rf_asReal(lo_sexp);
  if (!(lo >= 1) || lo != floor(lo) || XLENGTH(vals) % mult0 != 0)
    Rf_error("mizu: invalid map splice range");
  R_xlen_t len = XLENGTH(vals) / mult0;
  if (lo - 1 + (double) len > (double) XLENGTH(out) / mult0)
    Rf_error("mizu: invalid map splice range");
  R_xlen_t base = ((R_xlen_t) lo - 1) * mult0;
  for (R_xlen_t i = 0; i < XLENGTH(vals); i++) {
    if (type == VECSXP)
      SET_VECTOR_ELT(out, base + i, VECTOR_ELT(vals, i));
    else
      SET_STRING_ELT(out, base + i, STRING_ELT(vals, i));
  }
  return R_NilValue;
}

/* Foreign-collect assembly (a spec map on pymizu workers): their runners
   publish (hist, vals) with 0-based half-open element ranges in place of
   this binding's (morsel start, morsel count) pairs — the same positional
   splice as mizu_map_splice over the other history shape. base shifts
   every range (a streaming spec map's chunk-local histories shift by the
   chunk's 0-based base); a run publishing no values (the template path)
   is skipped. The corruption discipline is mizu_map_splice's: a range or
   length mismatch raises, never recycles. */
SEXP mizu_map_splice_ix(SEXP out, SEXP runs, SEXP base_sexp) {
  if (TYPEOF(out) != VECSXP || TYPEOF(runs) != VECSXP)
    Rf_error("mizu: invalid map splice arguments");
  double base = Rf_asReal(base_sexp);
  if (!(base >= 0))
    Rf_error("mizu: invalid map splice range");
  const R_xlen_t n = XLENGTH(out);
  for (R_xlen_t r = 0; r < XLENGTH(runs); r++) {
    SEXP run = VECTOR_ELT(runs, r);
    if (TYPEOF(run) != VECSXP || XLENGTH(run) < 2)
      Rf_error("mizu: invalid map runner result");
    SEXP vals = VECTOR_ELT(run, 1);
    if (vals == R_NilValue)
      continue;
    SEXP hist = VECTOR_ELT(run, 0);
    if (TYPEOF(hist) != VECSXP || TYPEOF(vals) != VECSXP ||
        XLENGTH(hist) != XLENGTH(vals))
      Rf_error("mizu: invalid map runner result");
    for (R_xlen_t j = 0; j < XLENGTH(hist); j++) {
      SEXP rg = VECTOR_ELT(hist, j);
      double rlo, rhi;
      if (TYPEOF(rg) == VECSXP && XLENGTH(rg) == 2) {
        rlo = Rf_asReal(VECTOR_ELT(rg, 0));
        rhi = Rf_asReal(VECTOR_ELT(rg, 1));
      } else if (TYPEOF(rg) == REALSXP && XLENGTH(rg) == 2) {
        rlo = REAL(rg)[0];
        rhi = REAL(rg)[1];
      } else if (TYPEOF(rg) == INTSXP && XLENGTH(rg) == 2) {
        rlo = (double) INTEGER(rg)[0];
        rhi = (double) INTEGER(rg)[1];
      } else {
        Rf_error("mizu: invalid map batch range");
      }
      if (!(rlo >= 0) || !(rhi > rlo) || rhi + base > (double) n)
        Rf_error("mizu: invalid map batch range");
      SEXP bv = VECTOR_ELT(vals, j);
      R_xlen_t len = (R_xlen_t) (rhi - rlo);
      if ((TYPEOF(bv) != VECSXP && TYPEOF(bv) != STRSXP) ||
          XLENGTH(bv) != len)
        Rf_error("mizu: map batch result length mismatch");
      R_xlen_t at = (R_xlen_t) (rlo + base);
      if (TYPEOF(bv) == STRSXP) {
        /* pymizu's scalar-string batches arrive as one STRSXP; spec assembly
           still consumes a list of length-one character values */
        for (R_xlen_t i = 0; i < len; i++) {
          SEXP elt = PROTECT(Rf_ScalarString(STRING_ELT(bv, i)));
          SET_VECTOR_ELT(out, at + i, elt);
          UNPROTECT(1);
        }
      } else {
        for (R_xlen_t i = 0; i < len; i++)
          SET_VECTOR_ELT(out, at + i, VECTOR_ELT(bv, i));
      }
    }
  }
  return R_NilValue;
}

/* Durably written template elements report conservatively as lost,
   never wrong. runs is the R side's list
   of runner results and error-carried history pairs; only the first two
   elements of each (batch starts, batch sizes, in morsels) are read.
   Returns the lost element ranges as a two-column double matrix of
   inclusive 1-based [lo, hi]. */
SEXP mizu_map_lost(SEXP xp, SEXP runs) {
  mizu_map_h *mh = map_h_get(xp);
  const uint64_t msz = mh->h.morsel_size, n = mh->h.n;
  /* the issued bound, in elements */
  uint64_t bound = mizu_morsel_cursor(mh->shm->addr, &mh->h) * msz;
  if (bound > n) bound = n;
  if (TYPEOF(runs) != VECSXP)
    Rf_error("mizu: invalid map batch history");
  R_xlen_t nh = XLENGTH(runs), total = 0;
  for (R_xlen_t i = 0; i < nh; i++) {
    SEXP pr = VECTOR_ELT(runs, i);
    if (TYPEOF(pr) != VECSXP || XLENGTH(pr) < 2 ||
        TYPEOF(VECTOR_ELT(pr, 0)) != REALSXP ||
        TYPEOF(VECTOR_ELT(pr, 1)) != REALSXP ||
        XLENGTH(VECTOR_ELT(pr, 0)) != XLENGTH(VECTOR_ELT(pr, 1)))
      Rf_error("mizu: invalid map batch history");
    total += XLENGTH(VECTOR_ELT(pr, 0));
  }
  mizu_morsel_span *b =
    (mizu_morsel_span *) R_alloc((size_t) (total > 0 ? total : 1),
                                 sizeof(*b));
  R_xlen_t at = 0;
  for (R_xlen_t i = 0; i < nh; i++) {
    SEXP pr = VECTOR_ELT(runs, i);
    SEXP hm = VECTOR_ELT(pr, 0), hk = VECTOR_ELT(pr, 1);
    const double *m = REAL(hm), *k = REAL(hk);
    for (R_xlen_t j = 0; j < XLENGTH(hm); j++, at++) {
      if (!(m[j] >= 0) || !(k[j] >= 1) ||
          m[j] > (double) mh->h.n_morsels ||
          k[j] > (double) mh->h.n_morsels)
        Rf_error("mizu: invalid map batch history");
      uint64_t lo = (uint64_t) m[j] * msz;
      uint64_t hi = ((uint64_t) m[j] + (uint64_t) k[j]) * msz;
      b[at].lo = lo > n ? n : lo;
      b[at].hi = hi > n ? n : hi;
    }
  }
  mizu_morsel_span *gaps =
    (mizu_morsel_span *) R_alloc((size_t) total + 1, sizeof(*gaps));
  size_t ngap = mizu_morsel_lost(b, (size_t) total, bound, gaps,
                                 (size_t) total + 1);
  SEXP out = PROTECT(Rf_allocMatrix(REALSXP, (R_xlen_t) ngap, 2));
  double *lo = REAL(out), *hi = lo + ngap;
  for (size_t g = 0; g < ngap; g++) {
    lo[g] = (double) gaps[g].lo + 1;   /* 0-based half-open -> 1-based incl. */
    hi[g] = (double) gaps[g].hi;
  }
  SEXP cn = PROTECT(Rf_allocVector(STRSXP, 2));
  SET_STRING_ELT(cn, 0, Rf_mkChar("lo"));
  SET_STRING_ELT(cn, 1, Rf_mkChar("hi"));
  SEXP dn = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(dn, 1, cn);
  Rf_setAttrib(out, R_DimNamesSymbol, dn);
  UNPROTECT(3);
  return out;
}

// Morsel protocol ---------------------------------------------------------------

/* One whole batch transition — generation-fenced lane claim, cancel and
   pool-signal checks, sized cursor issue — in a single .Call against the
   cached-header handle. NULL means stop: the lane was lost to the trim or a
   reset re-armed it (before any issue), the cancel word fired, the pool is
   stopping, the owner died, or the cursor is exhausted. Otherwise
   c(m, k, lo, hi, help): m the 0-based first morsel of the batch, k its
   morsel count after the final partial grant, [lo, hi] its 1-based element
   range, help the doorbell flag as 0 or 1.

   sig is the opaque address trio from mizu_pool_signals (NULL skips the
   loads — the in-process protocol tests). pin bypasses the sizing policy
   with a fixed k; now overrides the mizu_now() read — both test entries,
   NULL in production. */
static SEXP map_next_impl(mizu_map_h *mh, SEXP r_sexp, SEXP gen_sexp,
                          SEXP sig, SEXP pin_sexp, SEXP now_sexp) {
  uint32_t r = map_ordinal(mh, r_sexp);
  uint32_t gen = (uint32_t) Rf_asReal(gen_sexp);
  mizu_pool_sig *s = sig == R_NilValue ? NULL : mizu_pool_sig_get(sig);
  uint64_t pin_k = 0;
  if (pin_sexp != R_NilValue) {
    double pk = Rf_asReal(pin_sexp);
    if (!(pk >= 1)) Rf_error("mizu: invalid pinned batch size");
    pin_k = (uint64_t) pk;
  }
  double now = now_sexp == R_NilValue ? mizu_now() : Rf_asReal(now_sexp);

  uint64_t m, k;
  int help;
  if (!mizu_morsel_next(mh->shm->addr, &mh->h, &mh->sizer, r, gen, s, pin_k,
                       now, &m, &k, &help))
    return R_NilValue;

  uint64_t lo, hi;
  mizu_morsel_span_of(&mh->h, m, k, &lo, &hi);
  lo++;   /* 0-based half-open to 1-based inclusive */
  SEXP out = Rf_allocVector(REALSXP, 5);
  double *v = REAL(out);
  v[0] = (double) m;
  v[1] = (double) k;
  v[2] = (double) lo;
  v[3] = (double) hi;
  v[4] = help;
  return out;
}

#ifdef MIZU_DEBUG
typedef struct map_next_call {
  mizu_map_h *mh;
  SEXP r_sexp, gen_sexp, sig, pin_sexp, now_sexp;
} map_next_call;

static SEXP map_next_run(void *data) {
  map_next_call *call = (map_next_call *) data;
  return map_next_impl(call->mh, call->r_sexp, call->gen_sexp, call->sig,
                       call->pin_sexp, call->now_sexp);
}
#endif

SEXP mizu_map_next(SEXP xp, SEXP r_sexp, SEXP gen_sexp, SEXP sig,
                   SEXP pin_sexp, SEXP now_sexp) {
  mizu_map_h *mh = map_h_get(xp);
#ifdef MIZU_DEBUG
  map_next_call call = { mh, r_sexp, gen_sexp, sig, pin_sexp, now_sexp };
  return map_use_protect(mh, map_next_run, &call);
#else
  return map_next_impl(mh, r_sexp, gen_sexp, sig, pin_sexp, now_sexp);
#endif
}

/* The exhausted-runner trim's CAS, folding its own trigger: a no-op
   ("idle" refusal) unless the cursor is exhausted or the cancel word is
   set. A won IDLE -> ABANDONED CAS at the current generation proves that
   runner never started and never will do work — mizu_pool_cancel alone
   cannot carry the trim, being advisory and discard-only while the
   trigger condition is the routine end state of every map. Returns the
   corresponding interned verdict label. */
SEXP mizu_map_abandon(SEXP xp, SEXP r_sexp) {
  mizu_map_h *mh = map_h_get(xp);
  uint32_t r = map_ordinal(mh, r_sexp);
  uint32_t gen = mizu_morsel_generation(mh->shm->addr, &mh->h);
  int verdict = mizu_morsel_abandon(mh->shm->addr, &mh->h, r, gen);
  if (verdict < 0 || verdict > MIZU_MORSEL_ABANDONED) return R_NilValue;
  return VECTOR_ELT(mizu_priv(MIZU_PRIV_MORSEL_VERDICTS), verdict);
}

/* The map waiter's verdict for the notify scan (notify_r.c): every runner
   terminal, or pending with its morsel claim abandonable (the abandon CAS
   takes a runner no worker ever claimed — the death verdict no publish
   carries). words is one word per runner slot, 0 for a never-submitted
   one; a closed wrap (the map released) skips the abandon probe, its
   runners reading terminal through the cancel anyway. Total: no raise. */
int mizu_map_runners_done(SEXP wrap, mizu_pool *p, const uint64_t *words,
                          uint32_t n) {
  mizu_map_h *mh = NULL;
  uint32_t gen = 0;
  if (TYPEOF(wrap) == EXTPTRSXP && R_ExternalPtrTag(wrap) == mizu_map_tag) {
    mh = (mizu_map_h *) R_ExternalPtrAddr(wrap);
    if (mh != NULL) gen = mizu_morsel_generation(mh->shm->addr, &mh->h);
  }
  for (uint32_t i = 0; i < n; i++) {
    if (words[i] == 0) continue;
    mizu_task t = { words[i] };
    int st = mizu_pool_task_state(p, &t);
    if (st != MIZU_RS_PENDING && st != MIZU_RS_RUNNING) continue;
    if (mh != NULL &&
        mizu_morsel_abandon(mh->shm->addr, &mh->h, i, gen) ==
          MIZU_MORSEL_ABANDONED)
      continue;
    return 0;
  }
  return 1;
}

/* Idempotent, and total — it runs from unwind paths (map_cancel under
   on.exit, a runner's error handler), so a closed or foreign handle
   no-ops. */
SEXP mizu_map_cancel_set(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_map_tag)
    return R_NilValue;
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(xp);
  if (mh == NULL) return R_NilValue;
  mizu_morsel_cancel_set(mh->shm->addr, &mh->h);
  return R_NilValue;
}

/* The close proper, shared by the explicit verb and the idle sweep. */
static void map_h_close(SEXP xp, mizu_map_h *mh) {
  MIZU_R_ASSERT(mh->in_use == 0);
  MIZU_R_ASSERT(mh->owner == NULL || mh->self == xp);
  map_h_untrack(mh);
  SEXP wrap = R_ExternalPtrProtected(xp);
  if (wrap != R_NilValue && TYPEOF(wrap) == EXTPTRSXP) {
    SEXP host = R_ExternalPtrProtected(wrap);
    mizu_view_shm_finalizer(wrap);   /* this side's mapping */
    if (host != R_NilValue && TYPEOF(host) == EXTPTRSXP)
      mizu_view_host_finalizer(host);   /* the name (producer side) */
  }
  free(mh);
  R_ClearExternalPtr(xp);
}

/* Explicit, idempotent region teardown — a streaming spec map's per-chunk
   regions unlink at their own turns, and a one-shot non-view region at its
   clean collect; prepared and view regions keep their existing ownership.
   Runs the wrap's chained
   finalizers by hand (each clears its extptr, so the GC pass is a no-op —
   wrap.c's discipline), then frees the handle and clears the map extptr.
   A consumer-side (worker) context closes too: its wrap carries no host
   link, so only the mapping releases. */
SEXP mizu_map_close(SEXP xp) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_map_tag)
    Rf_error("mizu: not a map handle");
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(xp);
  if (mh == NULL) return R_NilValue;
  map_h_close(xp, mh);
  return R_NilValue;
}

/* Hand a worker-cached context's mapping to its worker handle's idle
   sweep. Idempotent; a closed handle no-ops. */
void mizu_map_track(SEXP xp, void *owner) {
  if (TYPEOF(xp) != EXTPTRSXP || R_ExternalPtrTag(xp) != mizu_map_tag)
    Rf_error("mizu: not a map handle");
  mizu_map_h *mh = (mizu_map_h *) R_ExternalPtrAddr(xp);
  if (mh == NULL || mh->owner != NULL) return;
  mh->owner = owner;
  mh->self = xp;
  mh->prev = NULL;
  mh->next = map_tracked;
  if (map_tracked != NULL) map_tracked->prev = mh;
  map_tracked = mh;
}

/* The idle sweep's half: close every mapping tracked for this worker
   handle. Dropping the cache reference releases nothing in R — the
   mapping would unmap in the extptr finalizer, at a GC an idle worker
   does not run. No R allocation (frees and extptr clears only), so it is
   safe from the core's sweep hook. The sweep fires only from the worker's
   top-level step loop and its departure paths, never under a runner (a
   help beat executes its task directly), so no context is in use here. */
void mizu_map_sweep(void *owner) {
  mizu_map_h *mh = map_tracked;
  while (mh != NULL) {
    mizu_map_h *next = mh->next;
    if (mh->owner == owner) map_h_close(mh->self, mh);
    mh = next;
  }
}

SEXP mizu_map_cancel_get(SEXP xp) {
  mizu_map_h *mh = map_h_get(xp);
  return Rf_ScalarLogical(mizu_morsel_cancel_get(mh->shm->addr, &mh->h));
}

SEXP mizu_map_reset(SEXP xp) {
  mizu_map_h *mh = map_h_get(xp);
  return Rf_ScalarReal((double) mizu_morsel_reset(mh->shm->addr, &mh->h));
}

SEXP mizu_map_info(SEXP xp) {
  mizu_map_h *mh = map_h_get(xp);
  const char *names[] = {"n", "morsel_size", "n_morsels", "claim_n",
                         "generation", "cursor", "cancel", ""};
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_ScalarReal((double) mh->h.n));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal((double) mh->h.morsel_size));
  SET_VECTOR_ELT(out, 2, Rf_ScalarReal((double) mh->h.n_morsels));
  SET_VECTOR_ELT(out, 3, Rf_ScalarInteger((int) mh->h.claim_n));
  SET_VECTOR_ELT(out, 4, Rf_ScalarReal((double)
    mizu_morsel_generation(mh->shm->addr, &mh->h)));
  SET_VECTOR_ELT(out, 5, Rf_ScalarReal((double)
    mizu_morsel_cursor(mh->shm->addr, &mh->h)));
  SET_VECTOR_ELT(out, 6, Rf_ScalarLogical(
    mizu_morsel_cancel_get(mh->shm->addr, &mh->h)));
  UNPROTECT(1);
  return out;
}

/* Prepared-map in-place x swap: memcpy a RAWVEC-eligible replacement of
   identical type and length over the region's x section (the producer
   mapping is writable). Safe because a RAWVEC x is read from the live
   mapping per element and never cached worker-side. Errors on any
   mismatch — the R side restages instead of swapping. */
static void map_swap_x_impl(mizu_map_h *mh, SEXP x, R_xlen_t x0, uint64_t n) {
  if (mh->h.x_kind != MIZU_MORSEL_X_RAW)
    Rf_error("mizu: map region has no x section");
  /* the staged code is a wire type: class-only integer64 compares as
     MIZU_TYPE_INT64, not REALSXP */
  uint32_t wtype =
    (uint32_t) (mizu_view_is_int64(x) ? MIZU_TYPE_INT64 : (int) TYPEOF(x));
  size_t elt = mizu_view_sizeof_elt((int) wtype);
  if (wtype != mh->h.x_type || elt == 0 || ALTREP(x) || Rf_isS4(x))
    Rf_error("mizu: replacement x must match the staged type and length");
  uint64_t xn = (uint64_t) XLENGTH(x);
  void *x_ptr;
  if (n != mh->h.n || x0 < 0 || (uint64_t) x0 > xn ||
      n > xn - (uint64_t) x0 || (x_ptr = mizu_vec_ptr(x)) == NULL)
    Rf_error("mizu: replacement x must match the staged type and length");
  memcpy((unsigned char *) mh->shm->addr + mh->h.x_off,
         (unsigned char *) x_ptr + (size_t) x0 * elt,
         (size_t) mh->h.x_len);
}

SEXP mizu_map_swap_x(SEXP xp, SEXP x) {
  map_swap_x_impl(map_h_get(xp), x, 0, (uint64_t) XLENGTH(x));
  return R_NilValue;
}

SEXP mizu_map_swap_x_range(SEXP xp, SEXP x, SEXP lo_sexp, SEXP hi_sexp) {
  mizu_map_h *mh = map_h_get(xp);
  uint64_t n;
  R_xlen_t x0 = map_stream_range(x, lo_sexp, hi_sexp, &n);
  map_swap_x_impl(mh, x, x0, n);
  return R_NilValue;
}

/* One CLAIM word decoded — the protocol tests' view of the handshake. */
SEXP mizu_map_claim_state(SEXP xp, SEXP r_sexp) {
  mizu_map_h *mh = map_h_get(xp);
  uint32_t r = map_ordinal(mh, r_sexp);
  uint32_t w = mizu_morsel_claim(mh->shm->addr, &mh->h, r);
  const char *names[] = {"state", "generation", ""};
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_mkString(
    MIZU_MORSEL_STATE(w) == MIZU_MORSEL_IDLE ? "idle" :
    MIZU_MORSEL_STATE(w) == MIZU_MORSEL_RUNNING ? "running" : "abandoned"));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal((double) MIZU_MORSEL_GEN(w)));
  UNPROTECT(1);
  return out;
}

/* The shared timeout sentinel, for mizu_map's own deadline returns —
   `.timeout` follows the sentinel discipline (returned, never raised). */
SEXP mizu_map_timeout_call(void) {
  return mizu_sent_timeout;
}

/* R_mkClosure() joined the C API in R 4.5.0; the package's one backport
   definition for earlier R (the allocSExp + setters idiom — no mkClosure
   entry point existed before 4.5.0), declared for every TU in mizu.h. */
#if R_VERSION < R_Version(4, 5, 0)
SEXP R_mkClosure(SEXP formals, SEXP body, SEXP env) {
  SEXP fun = Rf_allocSExp(CLOSXP);
  SET_FORMALS(fun, formals);
  SET_BODY(fun, body);
  SET_CLOENV(fun, env);
  return fun;
}
#endif

/* In-place strip of a private tree: the three source-reference attributes
   on every call / pairlist / expression node, plus the srcref object the
   parser stores as the fourth element of a `function` call literal — the
   nested-closure case. The literal keeps its canonical four-cell spine
   with the srcref CAR nil-ed (the parser's own keep.source = FALSE form,
   utils::removeSource's form): a truncated spine breaks rlang's trace
   capture on the worker — its call_zap_fn assumes the four-cell shape and
   pokes past the list end ("bad value" from SETCAR on nil). Backbone cells
   are walked iteratively; only child recursion grows the stack, so depth
   stays the expression nesting the parser already bounded. */
static void mizu_strip_walk(SEXP x) {
  R_CheckStack();   /* a programmatically deep call must raise, not segfault */
  switch (TYPEOF(x)) {
  case LANGSXP:
  case LISTSXP:
    if (ANY_ATTRIB(x)) {
      Rf_setAttrib(x, mizu_srcref_sym, R_NilValue);
      Rf_setAttrib(x, mizu_srcfile_sym, R_NilValue);
      Rf_setAttrib(x, mizu_wholesrcref_sym, R_NilValue);
    }
    if (CAR(x) == mizu_function_sym && CDDR(x) != R_NilValue &&
        CDR(CDDR(x)) != R_NilValue) {
      SETCAR(CDR(CDDR(x)), R_NilValue);
    }
    mizu_strip_walk(CAR(x));
    for (SEXP node = CDR(x); node != R_NilValue; node = CDR(node)) {
      mizu_strip_walk(CAR(node));
    }
    break;
  case EXPRSXP:
    if (ANY_ATTRIB(x)) {
      Rf_setAttrib(x, mizu_srcref_sym, R_NilValue);
      Rf_setAttrib(x, mizu_srcfile_sym, R_NilValue);
      Rf_setAttrib(x, mizu_wholesrcref_sym, R_NilValue);
    }
    for (R_xlen_t i = 0; i < XLENGTH(x); i++) {
      mizu_strip_walk(VECTOR_ELT(x, i));
    }
    break;
  default:
    break;
  }
}

/* removeSource for the staging path: deep-duplicate formals (and a
   language body — pairlist/language duplicates are deep), strip the
   private trees in place, and rebuild the closure with R_mkClosure (the
   slots have no public setters), cloning the original's attributes and
   zapping srcref. Constants, symbols and bytecode bodies are shared
   untouched. Non-closures pass through. */
SEXP mizu_strip_srcref(SEXP f) {
  if (TYPEOF(f) != CLOSXP) {
    return f;
  }
  SEXP formals = PROTECT(Rf_duplicate(R_ClosureFormals(f)));
  mizu_strip_walk(formals);
  SEXP body = R_ClosureBody(f);
  if (TYPEOF(body) == LANGSXP || TYPEOF(body) == LISTSXP ||
      TYPEOF(body) == EXPRSXP) {
    body = PROTECT(Rf_duplicate(body));
    mizu_strip_walk(body);
  } else {
    PROTECT(body);
  }
  SEXP out = PROTECT(R_mkClosure(formals, body, R_ClosureEnv(f)));
  DUPLICATE_ATTRIB(out, f);
  Rf_setAttrib(out, mizu_srcref_sym, R_NilValue);
  UNPROTECT(3);
  return out;
}

/* removeSource for a language tree (a task expression): deep-duplicate —
   pairlist/language duplicates are deep — and strip the private copy in
   place. LANGSXP/LISTSXP only: an EXPRSXP duplicate is shallow and the
   walk would strip shared elements in place. */
SEXP mizu_strip_lang(SEXP x) {
  if (TYPEOF(x) != LANGSXP && TYPEOF(x) != LISTSXP)
    Rf_error("mizu: expected a call or pairlist");
  SEXP out = PROTECT(Rf_duplicate(x));
  mizu_strip_walk(out);
  UNPROTECT(1);
  return out;
}
