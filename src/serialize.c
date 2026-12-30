#include <R_ext/Utils.h>
#include "view.h"

#define MIZU_VIEW_PERSIST_HOOK NULL
/* mori-vendor: strip begin persist-check */
static mizu_view_persist_check_fn mizu_view_persist_check;

void mizu_view_set_persist_check(mizu_view_persist_check_fn check) {
  mizu_view_persist_check = check;
}

SEXP mizu_view_persist_reject(SEXP x, SEXP data) {
  (void) data;
  if (mizu_view_persist_check != NULL) mizu_view_persist_check(x);
  return R_NilValue;
}
#undef MIZU_VIEW_PERSIST_HOOK
#define MIZU_VIEW_PERSIST_HOOK mizu_view_persist_reject
/* mori-vendor: strip end persist-check */

// Counting pass: compute exact serialized size -------------------------------

static void mizu_view_count_bytes(R_outpstream_t stream, void *src, int len) {
  mizu_view_buf *buf = (mizu_view_buf *) stream->data;
  if (len < 0 || (size_t) len > SIZE_MAX - buf->cur)
    Rf_error("mizu: serialized stream is too large");
  buf->cur += (size_t) len;
}

size_t mizu_view_serialize_count(SEXP object) {

  mizu_view_buf buf = {.buf = NULL, .len = 0, .cur = 0};
  struct R_outpstream_st out;

  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mizu_view_count_bytes, MIZU_VIEW_PERSIST_HOOK,
                   R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

#define MIZU_VIEW_SHARED_REF_INITIAL_CAP 16

static size_t mizu_view_shared_ref_at(SEXP key, size_t cap) {
  return ((uintptr_t) key >> 4) & (cap - 1);
}

static mizu_view_shared_ref_entry *mizu_view_shared_ref_find(
    mizu_view_shared_refs *refs, SEXP object) {
  if (refs->cap == 0) return NULL;
  size_t at = mizu_view_shared_ref_at(object, refs->cap);
  while (refs->entries[at].key != NULL) {
    if (refs->entries[at].key == object) return &refs->entries[at];
    at = (at + 1) & (refs->cap - 1);
  }
  return NULL;
}

static void mizu_view_shared_ref_grow(mizu_view_shared_refs *refs) {
  const size_t old_cap = refs->cap;
  if (old_cap > SIZE_MAX / 2)
    Rf_error("mizu: shared reference table is too large");
  const size_t cap = old_cap == 0 ? MIZU_VIEW_SHARED_REF_INITIAL_CAP : old_cap * 2;
  if (cap > SIZE_MAX / sizeof(*refs->entries))
    Rf_error("mizu: shared reference table is too large");
  mizu_view_shared_ref_entry *entries =
    (mizu_view_shared_ref_entry *) R_alloc(cap, sizeof(*entries));
  memset(entries, 0, cap * sizeof(*entries));
  for (size_t i = 0; i < old_cap; i++) {
    if (refs->entries[i].key == NULL) continue;
    size_t at = mizu_view_shared_ref_at(refs->entries[i].key, cap);
    while (entries[at].key != NULL) at = (at + 1) & (cap - 1);
    entries[at] = refs->entries[i];
  }
  refs->entries = entries;
  refs->cap = cap;
}

static SEXP mizu_view_shared_ref_name(size_t index) {
  char name[32];
  snprintf(name, sizeof name, "%llu", (unsigned long long) index);
  return Rf_mkString(name);
}

static void mizu_view_shared_ref_root(mizu_view_shared_refs *refs, SEXP object) {
  SEXP objects = VECTOR_ELT(refs->root, 0);
  if (objects != R_NilValue && refs->used < (size_t) XLENGTH(objects)) {
    SET_VECTOR_ELT(objects, (R_xlen_t) refs->used, object);
    return;
  }
  if (refs->used == (size_t) R_XLEN_T_MAX || refs->used > R_XLEN_T_MAX / 2)
    Rf_error("mizu: shared reference table is too large");
  R_xlen_t cap = refs->used < MIZU_VIEW_SHARED_REF_INITIAL_CAP ?
    MIZU_VIEW_SHARED_REF_INITIAL_CAP : (R_xlen_t) refs->used * 2;
  PROTECT(object);
  SEXP next = PROTECT(Rf_allocVector(VECSXP, cap));
  for (size_t i = 0; i < refs->used; i++)
    SET_VECTOR_ELT(next, (R_xlen_t) i, VECTOR_ELT(objects, (R_xlen_t) i));
  SET_VECTOR_ELT(next, (R_xlen_t) refs->used, object);
  SET_VECTOR_ELT(refs->root, 0, next);
  UNPROTECT(2);
}

static SEXP mizu_view_shared_ref_hook(SEXP object, SEXP data) {
  /* mori-vendor: strip begin persist-check-shared */
  mizu_view_persist_reject(object, data);
  /* mori-vendor: strip end persist-check-shared */
  mizu_view_shared_refs *refs =
    (mizu_view_shared_refs *) R_ExternalPtrAddr(data);
  if (refs->table) refs->count_calls++;
  if (refs->reject) return R_BlankScalarString;
  mizu_view_shared_ref_entry *found = mizu_view_shared_ref_find(refs, object);
  if (found != NULL) {
    if (refs->table) return mizu_view_shared_ref_name(found->index);
    if (found->index != refs->span) {
      refs->reject = 1;
      return R_BlankScalarString;
    }
    return R_NilValue;
  }
  if (refs->table) mizu_view_shared_ref_root(refs, object);
  if (refs->cap == 0 || refs->used >= refs->cap / 2)
    mizu_view_shared_ref_grow(refs);
  size_t at = mizu_view_shared_ref_at(object, refs->cap);
  while (refs->entries[at].key != NULL) at = (at + 1) & (refs->cap - 1);
  refs->entries[at].key = object;
  refs->entries[at].index = refs->table ? refs->used + 1 : refs->span;
  refs->used++;
  return refs->table ? mizu_view_shared_ref_name(refs->used) : R_NilValue;
}

static SEXP mizu_view_shared_ref_write_hook(SEXP object, SEXP data) {
  mizu_view_shared_refs *refs =
    (mizu_view_shared_refs *) R_ExternalPtrAddr(data);
  refs->write_calls++;
  mizu_view_shared_ref_entry *found = mizu_view_shared_ref_find(refs, object);
  if (found == NULL || found->index == 0 || found->index > refs->used)
    Rf_error("mizu: layout write disagrees with its size pass");
  return mizu_view_shared_ref_name(found->index);
}

size_t mizu_view_serialize_count_shared(SEXP object,
                                        mizu_view_shared_refs *refs) {
  if (refs->span == SIZE_MAX)
    Rf_error("mizu: too many serialized layout spans");
  refs->span++;
  mizu_view_buf buf = {.buf = NULL, .len = 0, .cur = 0};
  struct R_outpstream_st out;
  SEXP data = PROTECT(R_MakeExternalPtr(refs, R_NilValue, R_NilValue));
  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mizu_view_count_bytes, mizu_view_shared_ref_hook,
                   data);
  R_Serialize(object, &out);
  UNPROTECT(1);
  return refs->reject ? 0 : buf.cur;
}

SEXP mizu_view_shared_ref_seal(mizu_view_shared_refs *refs) {
  SEXP objects = VECTOR_ELT(refs->root, 0);
  SEXP sealed = Rf_allocVector(VECSXP, (R_xlen_t) refs->used);
  for (size_t i = 0; i < refs->used; i++)
    SET_VECTOR_ELT(sealed, (R_xlen_t) i, VECTOR_ELT(objects, (R_xlen_t) i));
  SET_VECTOR_ELT(refs->root, 0, sealed);
  return sealed;
}

#undef MIZU_VIEW_SHARED_REF_INITIAL_CAP

// Fixed-buffer counted write ---------------------------------------------------

static void mizu_view_write_fixed(R_outpstream_t stream, void *src, int len) {
  mizu_view_buf *buf = (mizu_view_buf *) stream->data;
  size_t n = len < 0 ? SIZE_MAX : (size_t) len;
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_view_mode() == MIZU_TEST_VIEW_SHORT_SERIALIZE && n > 0) n--;
#endif
  if (buf->cur > buf->len || n > buf->len - buf->cur)
    Rf_error("mizu: serialized stream exceeds destination capacity");
  memcpy(buf->buf + buf->cur, src, n);
  buf->cur += n;
}

size_t mizu_view_serialize_into(unsigned char *dst, size_t capacity,
                                SEXP object) {

  mizu_view_buf buf = {.buf = dst, .len = capacity, .cur = 0};
  struct R_outpstream_st out;

  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mizu_view_write_fixed, MIZU_VIEW_PERSIST_HOOK,
                   R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

size_t mizu_view_serialize_into_shared(unsigned char *dst, size_t capacity,
                                       SEXP object, mizu_view_shared_refs *refs) {
  mizu_view_buf buf = {.buf = dst, .len = capacity, .cur = 0};
  struct R_outpstream_st out;
  SEXP data = PROTECT(R_MakeExternalPtr(refs, R_NilValue, R_NilValue));
  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mizu_view_write_fixed, mizu_view_shared_ref_write_hook,
                   data);
  R_Serialize(object, &out);
  UNPROTECT(1);
  return buf.cur;
}

// Read callbacks for unserialize-from-buffer ---------------------------------

static void mizu_view_read_bytes(R_inpstream_t stream, void *dst, int len) {
  mizu_view_buf *buf = (mizu_view_buf *) stream->data;
  size_t n = (size_t) len;
  /* a truncated stream fails the read: clamping would pad R_Unserialize's
     destination with uninitialized bytes, parsed as lengths and offsets */
  if (buf->cur > buf->len || n > buf->len - buf->cur)
    Rf_error("mizu: corrupt payload stream");
  memcpy(dst, buf->buf + buf->cur, n);
  buf->cur += n;
}

SEXP mizu_view_unserialize_from(unsigned char *src, size_t size) {

  mizu_view_buf buf = {.buf = src, .len = size, .cur = 0};
  struct R_inpstream_st in;

  R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                  NULL, mizu_view_read_bytes, NULL, R_NilValue);
  return R_Unserialize(&in);
}

static SEXP mizu_view_unserialize_table(const unsigned char *src, size_t size) {
  mizu_view_buf buf = {.buf = (unsigned char *) src, .len = size, .cur = 0};
  struct R_inpstream_st in;
  R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                  NULL, mizu_view_read_bytes, NULL, R_NilValue);
  SEXP table = R_Unserialize(&in);
  if (buf.cur != buf.len || TYPEOF(table) != VECSXP)
    Rf_error("mizu: invalid shared reference table");
  return table;
}

enum {
  MIZU_VIEW_TABLE_UNDECODED = 0,
  MIZU_VIEW_TABLE_DECODING = 1,
  MIZU_VIEW_TABLE_READY = 2,
  MIZU_VIEW_TABLE_POISONED = 3
};

static SEXP mizu_view_root_decode_run(void *data) {
  mizu_view_root_ctx *ctx = (mizu_view_root_ctx *) data;
  return mizu_view_unserialize_table(ctx->stream, ctx->size);
}

static void mizu_view_root_decode_cleanup(void *data, Rboolean jump) {
  if (jump) ((mizu_view_root_ctx *) data)->state = MIZU_VIEW_TABLE_POISONED;
}

static SEXP mizu_view_root_table(mizu_view_root_ctx *ctx) {
  if (ctx->state == MIZU_VIEW_TABLE_READY)
    return VECTOR_ELT(ctx->holder, 1);
  if (ctx->state != MIZU_VIEW_TABLE_UNDECODED)
    Rf_error("mizu: invalid or unavailable shared reference table");
  ctx->state = MIZU_VIEW_TABLE_DECODING;
  ctx->decodes++;
  SEXP cont = PROTECT(R_MakeUnwindCont());
  SEXP table = R_UnwindProtect(mizu_view_root_decode_run, ctx,
                               mizu_view_root_decode_cleanup, ctx, cont);
  if (ctx->state == MIZU_VIEW_TABLE_POISONED) {
    UNPROTECT(1);
    Rf_error("mizu: invalid shared reference table");
  }
  PROTECT(table);
  SET_VECTOR_ELT(ctx->holder, 1, table);
  ctx->state = MIZU_VIEW_TABLE_READY;
  UNPROTECT(2);
  return VECTOR_ELT(ctx->holder, 1);
}

SEXP mizu_view_shared_read_name(SEXP name, mizu_view_root_ctx *ctx) {
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1)
    Rf_error("mizu: invalid persistent name in serialized layout");
  SEXP chars = STRING_ELT(name, 0);
  if (chars == NA_STRING || LENGTH(chars) < 1 || CHAR(chars)[0] < '1' ||
      CHAR(chars)[0] > '9')
    Rf_error("mizu: invalid persistent name in serialized layout");
  uint64_t index = 0;
  const int n = LENGTH(chars);
  const char *s = CHAR(chars);
  for (int i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9')
      Rf_error("mizu: invalid persistent name in serialized layout");
    const unsigned int digit = (unsigned int) (s[i] - '0');
    if (index > (UINT64_MAX - digit) / 10)
      Rf_error("mizu: persistent name overflows its table index");
    index = index * 10 + digit;
  }
  if (ctx == NULL || index == 0) Rf_error("mizu: missing shared reference table");
  SEXP table = mizu_view_root_table(ctx);
  if (index > (uint64_t) XLENGTH(table))
    Rf_error("mizu: persistent name is past the shared reference table");
  return VECTOR_ELT(table, (R_xlen_t) index - 1);
}

static SEXP mizu_view_shared_read_hook(SEXP name, SEXP data) {
  return mizu_view_shared_read_name(
    name, (mizu_view_root_ctx *) R_ExternalPtrAddr(data)
  );
}

SEXP mizu_view_unserialize_shared(unsigned char *src, size_t size,
                                  mizu_view_root_ctx *root_ctx) {
  mizu_view_buf buf = {.buf = src, .len = size, .cur = 0};
  struct R_inpstream_st in;
  if (root_ctx == NULL)
    R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                    NULL, mizu_view_read_bytes, NULL, R_NilValue);
  else {
    SEXP data = PROTECT(R_MakeExternalPtr(root_ctx, R_NilValue, R_NilValue));
    R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                    NULL, mizu_view_read_bytes, mizu_view_shared_read_hook, data);
    SEXP result = R_Unserialize(&in);
    UNPROTECT(1);
    return result;
  }
  return R_Unserialize(&in);
}

