/* The R binding's dense tensors: the package-neutral mizu_tensor descriptor,
   the torch adapter's two upcalls, and the MIZT arms the view, zero-copy and
   interchange layers call into. */

#include <stdlib.h>
#include <limits.h>
#include "mizu.h"

static SEXP tensor_tag;
static SEXP tensor_class;

typedef struct {
  mizu_view_owned owned;
  mizu_mizt_geom geom;
  int32_t index;
  int region;
  uint8_t region_home;   /* geom.home until a REF overrides that */
} mizu_tensor;

_Static_assert(offsetof(mizu_tensor, owned) == 0,
               "tensor metadata starts with its release record");

typedef struct {
  const char *name;
  const char *torch;     /* NULL: torch for R has no such dtype */
  const char *torch_as;  /* as.character() of the torch dtype */
  uint8_t code, bits;
} tensor_dtype;

static const tensor_dtype tensor_dtypes[] = {
  { "float32", "float", "Float", MIZU_DL_FLOAT, 32 },
  { "float64", "double", "Double", MIZU_DL_FLOAT, 64 },
  { "float16", "half", "Half", MIZU_DL_FLOAT, 16 },
  { "bfloat16", "bfloat16", "BFloat16", MIZU_DL_BFLOAT, 16 },
  { "int64", "long", "Long", MIZU_DL_INT, 64 },
  { "int32", "int", "Int", MIZU_DL_INT, 32 },
  { "int16", "short", "Short", MIZU_DL_INT, 16 },
  { "int8", "int8", "Char", MIZU_DL_INT, 8 },
  { "uint8", "uint8", "Byte", MIZU_DL_UINT, 8 },
  { "bool", "bool", "Bool", MIZU_DL_BOOL, 8 },
  { "complex64", "cfloat", "ComplexFloat", MIZU_DL_COMPLEX, 64 },
  { "complex128", "cdouble", "ComplexDouble", MIZU_DL_COMPLEX, 128 },
  { "uint16", NULL, NULL, MIZU_DL_UINT, 16 },
  { "uint32", NULL, NULL, MIZU_DL_UINT, 32 },
  { "uint64", NULL, NULL, MIZU_DL_UINT, 64 }
};
#define TENSOR_NDTYPE (sizeof tensor_dtypes / sizeof tensor_dtypes[0])

/* Up to here a torch tensor is cheaper cloned and exported whole than copied
   in place: `$copy_()` costs more in dispatch than the two extra copies. */
#define TENSOR_RAW_MAX ((int64_t) 128 << 10)

_Static_assert(TENSOR_RAW_MAX <= INT_MAX,
               "torch's buffer export counts its bytes in an int");

static const tensor_dtype *tensor_dtype_of(uint8_t code, uint8_t bits) {
  for (size_t i = 0; i < TENSOR_NDTYPE; i++)
    if (tensor_dtypes[i].code == code && tensor_dtypes[i].bits == bits)
      return &tensor_dtypes[i];
  Rf_error("mizu: unsupported tensor dtype");
}

// The descriptor ------------------------------------------------------------------

static mizu_tensor *tensor_get(SEXP x) {
  return TYPEOF(x) == EXTPTRSXP && R_ExternalPtrTag(x) == tensor_tag ?
    (mizu_tensor *) R_ExternalPtrAddr(x) : NULL;
}

int mizu_tensor_check(SEXP x) {
  return TYPEOF(x) == EXTPTRSXP &&
    (R_ExternalPtrTag(x) == tensor_tag || Rf_inherits(x, "torch_tensor"));
}

mizu_view_owned *mizu_tensor_owned(SEXP x) {
  mizu_tensor *t = tensor_get(x);
  return t != NULL ? &t->owned : NULL;
}

SEXP mizu_tensor_keeper(SEXP x) {
  mizu_tensor *t = tensor_get(x);
  return t != NULL && t->region ? R_ExternalPtrProtected(x) : R_NilValue;
}

SEXP mizu_tensor_name(SEXP x) {
  mizu_tensor *t = tensor_get(x);
  return t != NULL && t->region ?
    mizu_view_keeper_name(R_ExternalPtrProtected(x), t->index) : R_NilValue;
}

int mizu_tensor_is_leaf(SEXP x) {
  const mizu_tensor *t = tensor_get(x);
  return t != NULL && t->index != MIZU_VIEW_INDEX_NONE;
}

uint8_t mizu_tensor_home_get(SEXP x) {
  const mizu_tensor *t = tensor_get(x);
  return t != NULL ? t->geom.home : MIZU_TENSOR_HOME_NONE;
}

int mizu_tensor_by_ref(SEXP x) {
  const mizu_tensor *t = tensor_get(x);
  return t != NULL && t->region && t->geom.home == t->region_home;
}

int mizu_tensor_home_set(SEXP x, uint8_t home) {
  if (home == MIZU_TENSOR_HOME_NONE) return 0;
  mizu_tensor *t = tensor_get(x);
  if (t == NULL || home > MIZU_TENSOR_HOME_NUMPY) return -1;
  t->geom.home = home;
  return 0;
}

static void tensor_finalizer(SEXP ptr) {
  mizu_tensor *t = (mizu_tensor *) R_ExternalPtrAddr(ptr);
  if (t == NULL) return;
  if (t->owned.release != NULL) t->owned.release(t->owned.release_arg);
  free(t);
  R_ClearExternalPtr(ptr);
}

static SEXP tensor_new(const mizu_mizt_geom *geom, int32_t index, int region,
                       SEXP keeper) {
  SEXP out = PROTECT(R_MakeExternalPtr(NULL, tensor_tag, keeper));
  R_RegisterCFinalizerEx(out, tensor_finalizer, TRUE);
  Rf_classgets(out, tensor_class);
  mizu_tensor *t = calloc(1, sizeof *t);
  if (t == NULL) Rf_error("mizu: allocation failure");
  t->geom = *geom;
  t->index = index;
  t->region = region;
  t->region_home = geom->home;
  R_SetExternalPtrAddr(out, t);
  UNPROTECT(1);
  return out;
}

/* The one region-backed builder: a root, a list leaf, and every identifier
   resolve. The keeper chain ends at the mapping geom->data points into. */
SEXP mizu_tensor_wrap(const mizu_mizt_geom *geom, int32_t index, SEXP keeper) {
  mizu_shm *shm = mizu_view_keeper_shm(keeper);
  int writable = shm != NULL && mizu_shm_view_rw(shm) == MIZU_OK;
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_TENSOR_RW)) writable = 0;
#endif
  if (!writable) Rf_error("mizu: cannot map the tensor region read-write");
  return tensor_new(geom, index, 1, keeper);
}

SEXP mizu_tensor_from_wire(const unsigned char *layout, size_t size) {
  mizu_mizt_geom geom;
  if (mizu_mizt_check(layout, size, &geom) != 0)
    Rf_error("mizu: corrupt tensor layout");
  const size_t n = (size_t) geom.data_bytes;
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) (n != 0 ? n : 1)));
  if (n != 0) memcpy(RAW(bytes), geom.data, n);
  geom.data = RAW(bytes);
  SEXP out = tensor_new(&geom, MIZU_VIEW_INDEX_NONE, 0, bytes);
  UNPROTECT(1);
  return out;
}

// The send source -----------------------------------------------------------------

struct mizu_tensor_src_s {
  mizu_tensor_desc desc;       /* shape and strides point below, or into the
                                  descriptor's geometry */
  SEXP x;
  const char *torch;           /* the from-buffer dtype; NULL for a descriptor */
  const unsigned char *data;   /* a descriptor's bytes; NULL for torch */
  size_t total;
  int64_t data_bytes;
  int64_t numel;
  int64_t shape[MIZU_TENSOR_NDIM_MAX];
  struct mizu_tensor_src_s *next;
};

/* The torch helpers do not exist when R_init_mizu runs. */
static void tensor_ns(void) {
  if (mizu_priv(MIZU_PRIV_FN_TENSOR_FILL) != R_NilValue) return;
  SEXP ns = PROTECT(mizu_r_ns());
  SEXP meta = PROTECT(Rf_findFun(Rf_install("tensor_meta"), ns));
  SEXP fill = PROTECT(Rf_findFun(Rf_install("tensor_fill"), ns));
  SEXP raw = PROTECT(Rf_findFun(Rf_install("tensor_raw"), ns));
  SEXP same = PROTECT(Rf_findFun(Rf_install("tensor_same"), ns));
  mizu_priv_set(MIZU_PRIV_FN_TENSOR_META, meta);
  mizu_priv_set(MIZU_PRIV_FN_TENSOR_FILL, fill);
  mizu_priv_set(MIZU_PRIV_FN_TENSOR_RAW, raw);
  mizu_priv_set(MIZU_PRIV_FN_TENSOR_SAME, same);
  UNPROTECT(5);
}

/* The region descriptor a mizu_as_torch() result still names exactly, or x.
   In-place operations can change what x names: the alias kept beside the
   descriptor holds the original storage, offset, shape and strides. */
static SEXP tensor_origin(SEXP x) {
  if (R_ExternalPtrTag(x) == tensor_tag || R_ExternalPtrAddr(x) == NULL)
    return x;
  SEXP keep = R_ExternalPtrProtected(x);
  if (TYPEOF(keep) != VECSXP || XLENGTH(keep) != 2) return x;
  SEXP from = VECTOR_ELT(keep, 0);
  const mizu_tensor *t = tensor_get(from);
  if (t == NULL || !t->region) return x;
  tensor_ns();
  SEXP call = PROTECT(Rf_lang3(mizu_priv(MIZU_PRIV_FN_TENSOR_SAME), x,
                               VECTOR_ELT(keep, 1)));
  SEXP same = PROTECT(Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS)));
  const int unchanged = Rf_asLogical(same) == TRUE;
  UNPROTECT(2);
  return unchanged ? from : x;
}

static const char *tensor_torch_meta(SEXP x, mizu_tensor_src *src,
                                     const char **remedy) {
  if (R_ExternalPtrAddr(x) == NULL)
    return "a torch tensor whose memory is gone";
  tensor_ns();
  SEXP call = PROTECT(Rf_lang2(mizu_priv(MIZU_PRIV_FN_TENSOR_META), x));
  SEXP meta = PROTECT(Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS)));
  const char *dtype = CHAR(STRING_ELT(VECTOR_ELT(meta, 0), 0));
  SEXP dim = VECTOR_ELT(meta, 1);
  const int cpu = strcmp(CHAR(STRING_ELT(VECTOR_ELT(meta, 2), 0)), "cpu") == 0;
  const tensor_dtype *d = NULL;
  for (size_t i = 0; i < TENSOR_NDTYPE && d == NULL; i++)
    if (tensor_dtypes[i].torch_as != NULL &&
        strcmp(tensor_dtypes[i].torch_as, dtype) == 0)
      d = &tensor_dtypes[i];
  const R_xlen_t ndim = XLENGTH(dim);
  const char *reason = NULL;
  if (!cpu) {
    reason = "a tensor on a non-CPU device, which needs `$cpu()`";
    *remedy = "x$cpu()";
  } else if (d == NULL) {
    reason = "a tensor of an unsupported dtype";
  } else if (ndim > (R_xlen_t) MIZU_TENSOR_NDIM_MAX) {
    reason = "a tensor with more than 64 dimensions";
  } else {
    dim = PROTECT(Rf_coerceVector(dim, REALSXP));
    for (R_xlen_t i = 0; i < ndim && reason == NULL; i++) {
      const double v = REAL(dim)[i];
      if (!(v >= 0 && v <= INT_MAX))
        reason = "a tensor dimension past 2^31 - 1";
      else
        src->shape[i] = (int64_t) v;
    }
    UNPROTECT(1);
    src->desc.code = d->code;
    src->desc.bits = d->bits;
    src->desc.lanes = 1;
    src->desc.device_type = MIZU_DL_CPU;
    src->desc.ndim = (uint32_t) ndim;
    src->desc.home = MIZU_TENSOR_HOME_TORCH;
    src->desc.shape = src->shape;
    src->torch = d->torch;
  }
  UNPROTECT(2);
  return reason;
}

/* Describe x for a by-value write; the reason it cannot cross, or NULL. */
static const char *tensor_describe(SEXP x, mizu_tensor_src *src,
                                   const char **remedy) {
  memset(src, 0, sizeof *src);
  *remedy = NULL;
  src->x = x;
  if (R_ExternalPtrTag(x) == tensor_tag) {
    const mizu_tensor *t = tensor_get(x);
    if (t == NULL) return "a tensor whose memory is gone";
    const mizu_mizt_geom *g = &t->geom;
    src->desc = (mizu_tensor_desc) {
      .code = g->code, .bits = g->bits, .lanes = g->lanes,
      .device_type = g->device_type, .device_id = g->device_id,
      .ndim = g->ndim, .flags = g->flags, .home = g->home,
      .shape = g->shape, .strides = g->strides
    };
    src->data = g->data;
  } else {
    const char *reason = tensor_torch_meta(x, src, remedy);
    if (reason != NULL) return reason;
  }
  src->total = mizu_mizt_size(&src->desc, &src->data_bytes, &src->numel);
  if (src->total == 0) return "a tensor too large to describe";
  return NULL;
}

static int tensor_by_raw(const mizu_tensor_src *src) {
  return src->data == NULL && src->data_bytes <= TENSOR_RAW_MAX;
}

/* Copy the elements to data. torch writes there itself past TENSOR_RAW_MAX,
   and then needs data aligned for the dtype. */
static void tensor_fill(const mizu_tensor_src *src, void *data) {
  if (src->data_bytes == 0) return;
  if (src->data != NULL) {
    memcpy(data, src->data, (size_t) src->data_bytes);
    return;
  }
  tensor_ns();
  if (tensor_by_raw(src)) {
    SEXP call = PROTECT(Rf_lang2(mizu_priv(MIZU_PRIV_FN_TENSOR_RAW), src->x));
    SEXP bytes = PROTECT(Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS)));
    if (TYPEOF(bytes) != RAWSXP || XLENGTH(bytes) != (R_xlen_t) src->data_bytes)
      Rf_error("mizu: torch exported a tensor of another size");
    memcpy(data, RAW(bytes), (size_t) src->data_bytes);
    UNPROTECT(2);
    return;
  }
  SEXP loan = PROTECT(R_MakeExternalPtr(data, R_NilValue, R_NilValue));
  SEXP shape = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) src->desc.ndim));
  for (uint32_t i = 0; i < src->desc.ndim; i++)
    INTEGER(shape)[i] = (int) src->desc.shape[i];
  SEXP dtype = PROTECT(Rf_mkString(src->torch));
  SEXP call = PROTECT(Rf_lang5(mizu_priv(MIZU_PRIV_FN_TENSOR_FILL), src->x,
                               loan, shape, dtype));
  Rf_eval(call, mizu_priv(MIZU_PRIV_MIZU_NS));
  UNPROTECT(4);
}

static void tensor_put(unsigned char *dst, const mizu_tensor_src *src) {
  void *data = mizu_mizt_write(dst, &src->desc);
  if (data == NULL) Rf_error("mizu: invalid tensor geometry");
  if (src->data != NULL || tensor_by_raw(src) ||
      ((uintptr_t) data & 63) == 0) {
    tensor_fill(src, data);
    return;
  }
  /* torch needs element alignment, which a stream position does not have */
  SEXP tmp = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) src->data_bytes));
  tensor_fill(src, RAW(tmp));
  if (src->data_bytes != 0)
    memcpy(data, RAW(tmp), (size_t) src->data_bytes);
  UNPROTECT(1);
}

// The interchange leaf ------------------------------------------------------------

size_t mizu_tensor_ix_size(SEXP x, mizu_tensor_src **out, const char **reason,
                           const char **remedy) {
  mizu_tensor_src *src = (mizu_tensor_src *) R_alloc(1, sizeof *src);
  *reason = tensor_describe(x, src, remedy);
  if (*reason != NULL) return 0;
  *out = src;
  return 1 + src->total;
}

void mizu_tensor_ix_put(unsigned char *dst, const mizu_tensor_src *src) {
  dst[0] = MIZU_IX_TAG_TENSOR;
  tensor_put(dst + 1, src);
}

// The top-level stage -------------------------------------------------------------

static size_t tensor_stream_write(void *ctx, unsigned char *dst, size_t limit) {
  const mizu_tensor_src *src = (const mizu_tensor_src *) ctx;
  const size_t head = mizu_ix_put_header(NULL);
  if (limit < head + 1 + src->total) return 0;
  mizu_ix_put_header(dst);
  mizu_tensor_ix_put(dst + head, src);
  return head + 1 + src->total;
}

void mizu_tensor_stage_r(SEXP x, mizu_slot_hdr *hdr, unsigned char *payload,
                         uint32_t inline_max, mizu_handle *h,
                         mizu_r_handle *rh, uint32_t caps, int foreign) {
  if (!(caps & MIZU_CAP_MIZT))
    mizu_stop_not_portable("x", MIZU_TENSOR_NO_CAP, NULL);
  SEXP from = tensor_origin(x);
  if (mizu_zc_ref_stage(hdr, payload, inline_max, from, foreign, caps)) {
    if (from != x) hdr->aux = MIZU_TENSOR_HOME_TORCH;
    mizu_r_pin(h, rh, from);
    return;
  }
  mizu_tensor_src src;
  const char *remedy;
  const char *reason = tensor_describe(x, &src, &remedy);
  if (reason != NULL) mizu_stop_not_portable("x", reason, remedy);
  mizu_shm *shm;
  void *data;
  if (src.total > mizu_zc_gate(inline_max) &&
      mizu_tensor_begin(h, &src.desc, caps, hdr, payload, &shm, &data) ==
        MIZU_OK) {
    tensor_fill(&src, data);
    mizu_stage_retain_zc_raise(h, shm);
    return;
  }
  mizu_payload_stage_bytes(hdr, payload, inline_max,
                           mizu_ix_put_header(NULL) + 1 + src.total, h,
                           tensor_stream_write, &src);
}

// The list-layout leaf ------------------------------------------------------------

static SEXP tensor_remote_id(SEXP x) {
  if (!mizu_tensor_by_ref(x)) return R_NilValue;
  SEXP id = mizu_tensor_name(x);
  return id != R_NilValue &&
    LENGTH(STRING_ELT(id, 0)) <= MIZU_VIEW_REF_SPAN_MAX ? id : R_NilValue;
}

/* A converted torch tensor crosses as torch whatever its descriptor's home, so
   the descriptor replaces it only when it says the same. */
SEXP mizu_tensor_leaf_value(SEXP x) {
  if (TYPEOF(x) != EXTPTRSXP) return x;
  SEXP from = tensor_origin(x);
  return from != x && mizu_tensor_by_ref(from) &&
    mizu_tensor_home_get(from) == MIZU_TENSOR_HOME_TORCH ? from : x;
}

int mizu_tensor_leaf_size(SEXP x, int foreign, mizu_view_layout_plan *plan,
                          size_t *size, int *remote) {
  SEXP id = PROTECT(tensor_remote_id(x));
  const size_t span = id != R_NilValue ? (size_t) LENGTH(STRING_ELT(id, 0)) : 0;
  UNPROTECT(1);
  *remote = span != 0;
  *size = span;
  if (span != 0) return 1;
  mizu_tensor_src *src = (mizu_tensor_src *) R_alloc(1, sizeof *src);
  const char *remedy;
  const char *reason = tensor_describe(x, src, &remedy);
  if (reason != NULL) {
    /* a foreign tree falls to the interchange writer, which names the path */
    if (foreign) return 0;
    mizu_stop_not_portable("a list element", reason, remedy);
  }
  mizu_zc_leaves *leaves = mizu_zc_leaves_of(plan);
  if (leaves != NULL) {
    if (leaves->tensor_last != NULL) leaves->tensor_last->next = src;
    else leaves->tensor_at = src;
    leaves->tensor_last = src;
  }
  *size = src->total;
  return 1;
}

size_t mizu_tensor_leaves_size(const mizu_zc_leaves *leaves) {
  size_t total = 0;
  for (const mizu_tensor_src *s = leaves->tensor_at; s != NULL; s = s->next)
    total += s->total;
  return total;
}

void mizu_tensor_leaf_write(unsigned char *dst, size_t capacity, SEXP x,
                            mizu_view_layout_plan *plan,
                            mizu_view_leaf_entry *leaf) {
  SEXP id = PROTECT(tensor_remote_id(x));
  if (id != R_NilValue) {
    SEXP cs = STRING_ELT(id, 0);
    const size_t span = (size_t) LENGTH(cs);
    if (span > capacity)
      Rf_error("mizu: layout write exceeds destination capacity");
    memcpy(dst, CHAR(cs), span);
    *leaf = (mizu_view_leaf_entry) {
      MIZU_VIEW_TAG_REF, (int64_t) span, tensor_get(x)->geom.numel
    };
    UNPROTECT(1);
    return;
  }
  UNPROTECT(1);
  mizu_tensor_src local;
  const mizu_tensor_src *src = &local;
  mizu_zc_leaves *leaves = mizu_zc_leaves_of(plan);
  if (leaves != NULL) {
    src = leaves->tensor_at;
    if (src == NULL || src->x != x)
      Rf_error("mizu: layout write disagrees with its size pass");
    leaves->tensor_at = src->next;
  } else {
    const char *remedy;
    const char *reason = tensor_describe(x, &local, &remedy);
    if (reason != NULL)
      mizu_stop_not_portable("a list element", reason, remedy);
  }
  if (src->total > capacity)
    Rf_error("mizu: layout write exceeds destination capacity");
  tensor_put(dst, src);
  *leaf = (mizu_view_leaf_entry) {
    MIZU_TYPE_TENSOR, (int64_t) src->total, src->numel
  };
}

SEXP mizu_tensor_leaf_element(int32_t tag, const mizu_mizl_entry *entry,
                              const unsigned char *base, size_t size,
                              int32_t index, SEXP keeper) {
  if (tag != MIZU_TYPE_TENSOR) return NULL;
  mizu_mizt_geom geom;
  if (entry == NULL || mizu_mizl_tensor(base, size, entry, &geom) != 0)
    Rf_error("mizu: invalid element data");
  return mizu_tensor_wrap(&geom, index, keeper);
}

SEXP mizu_tensor_leaf_root(uint32_t magic, const unsigned char *base,
                           size_t size, SEXP keeper) {
  if (magic != MIZU_MAGIC_TENSOR) return NULL;
  mizu_mizt_geom geom;
  if (mizu_mizt_check(base, size, &geom) != 0)
    Rf_error("mizu: invalid or corrupted shared memory region");
  return mizu_tensor_wrap(&geom, MIZU_VIEW_INDEX_NONE, keeper);
}

int mizu_tensor_leaf_describe(uint32_t magic, const unsigned char *base,
                              size_t size, int64_t *length) {
  if (magic != MIZU_MAGIC_TENSOR) return 0;
  mizu_mizt_geom geom;
  if (mizu_mizt_check(base, size, &geom) != 0)
    Rf_error("mizu: invalid or corrupted shared memory region");
  *length = geom.numel;
  return 1;
}

// .Call surface -------------------------------------------------------------------

static const mizu_tensor *tensor_arg(SEXP x) {
  if (TYPEOF(x) != EXTPTRSXP || R_ExternalPtrTag(x) != tensor_tag)
    Rf_error("`x` must be a <mizu_tensor>");
  const mizu_tensor *t = tensor_get(x);
  if (t == NULL) Rf_error("`x` is a <mizu_tensor> whose memory is gone");
  return t;
}

static SEXP tensor_i64s(const int64_t *v, uint32_t n) {
  SEXP out = Rf_allocVector(REALSXP, (R_xlen_t) n);
  for (uint32_t i = 0; i < n; i++) REAL(out)[i] = (double) v[i];
  return out;
}

SEXP mizu_tensor_info_call(SEXP x) {
  const mizu_mizt_geom *g = &tensor_arg(x)->geom;
  const char *names[] = { "dtype", "shape", "strides", "home", "" };
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_mkString(tensor_dtype_of(g->code, g->bits)->name));
  SET_VECTOR_ELT(out, 1, tensor_i64s(g->shape, g->ndim));
  SET_VECTOR_ELT(out, 2, tensor_i64s(g->strides, g->ndim));
  SET_VECTOR_ELT(out, 3, Rf_ScalarInteger(g->home));
  UNPROTECT(1);
  return out;
}

SEXP mizu_tensor_bytes_call(SEXP x) {
  const mizu_mizt_geom *g = &tensor_arg(x)->geom;
  SEXP out = Rf_allocVector(RAWSXP, (R_xlen_t) g->data_bytes);
  if (g->data_bytes != 0) memcpy(RAW(out), g->data, (size_t) g->data_bytes);
  return out;
}

static SEXP tensor_i32s(const int64_t *v, uint32_t n) {
  SEXP out = Rf_allocVector(INTSXP, (R_xlen_t) n);
  for (uint32_t i = 0; i < n; i++) INTEGER(out)[i] = (int) v[i];
  return out;
}

/* torch gives a dimension of 0 a stride as if it were 1, where the layout's
   contiguous strides multiply the 0 through. */
static SEXP tensor_torch_strides(const mizu_mizt_geom *g) {
  SEXP out = tensor_i64s(g->strides, g->ndim);
  if (!g->contig) return out;
  double run = 1;
  for (uint32_t i = g->ndim; i-- > 0;) {
    REAL(out)[i] = run;
    run *= g->shape[i] > 1 ? (double) g->shape[i] : 1;
  }
  return out;
}

/* list(buffer, dtype, shape, strides, elements spanned or NULL when contiguous,
   region-backed) */
SEXP mizu_tensor_export_call(SEXP x) {
  const mizu_tensor *t = tensor_arg(x);
  const mizu_mizt_geom *g = &t->geom;
  const tensor_dtype *d = tensor_dtype_of(g->code, g->bits);
  if (d->torch == NULL)
    Rf_error("torch for R has no %s dtype", d->name);
  const int64_t span = g->data_bytes / (g->bits / 8);
  int fits = g->contig || span <= INT_MAX;
  for (uint32_t i = 0; i < g->ndim; i++)
    fits = fits && g->shape[i] <= INT_MAX &&
      (g->contig || g->strides[i] <= INT_MAX);
  if (!fits)
    Rf_error("torch for R cannot address a dimension, stride or strided "
             "extent past 2^31 - 1");
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 6));
  SET_VECTOR_ELT(out, 0, R_MakeExternalPtr((void *) g->data, R_NilValue, x));
  SET_VECTOR_ELT(out, 1, Rf_mkString(d->torch));
  SET_VECTOR_ELT(out, 2, tensor_i32s(g->shape, g->ndim));
  SET_VECTOR_ELT(out, 3, tensor_torch_strides(g));
  if (!g->contig) SET_VECTOR_ELT(out, 4, Rf_ScalarInteger((int) span));
  SET_VECTOR_ELT(out, 5, Rf_ScalarLogical(t->region));
  UNPROTECT(1);
  return out;
}

/* Tie x to the life of out, a torch tensor over its memory; alias is a second
   tensor over the same elements for tensor_origin(), or NULL. */
SEXP mizu_tensor_keep_call(SEXP out, SEXP x, SEXP alias) {
  if (TYPEOF(out) != EXTPTRSXP) Rf_error("`out` must be a torch tensor");
  tensor_arg(x);
  SEXP keep = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(keep, 0, x);
  SET_VECTOR_ELT(keep, 1, alias);
  R_SetExternalPtrProtected(out, keep);
  UNPROTECT(1);
  return out;
}

// Init ----------------------------------------------------------------------------

void mizu_tensor_init(void) {
  tensor_tag = Rf_install("mizu_tensor");
  tensor_class = Rf_mkString("mizu_tensor");
  R_PreserveObject(tensor_class);
}
