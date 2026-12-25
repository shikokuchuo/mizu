#include "view.h"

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
                   3, NULL, mizu_view_count_bytes, NULL, R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

/* mori-vendor: strip begin shared-ref-count */
#ifdef MIZU_VIEW_SHARED_REF_COUNT
#define MIZU_VIEW_SHARED_REF_INITIAL_CAP 16

static size_t mizu_view_shared_ref_at(SEXP key, size_t cap) {
  return ((uintptr_t) key >> 4) & (cap - 1);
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

static SEXP mizu_view_shared_ref_hook(SEXP object, SEXP data) {
  mizu_view_shared_refs *refs =
    (mizu_view_shared_refs *) R_ExternalPtrAddr(data);
  if (refs->reject) return R_BlankScalarString;
  if (refs->cap == 0) mizu_view_shared_ref_grow(refs);
  size_t at = mizu_view_shared_ref_at(object, refs->cap);
  while (refs->entries[at].key != NULL) {
    if (refs->entries[at].key == object) {
      if (refs->entries[at].span != refs->span) {
        refs->reject = 1;
        return R_BlankScalarString;
      }
      return R_NilValue;
    }
    at = (at + 1) & (refs->cap - 1);
  }
  if (refs->used >= refs->cap / 2) {
    mizu_view_shared_ref_grow(refs);
    at = mizu_view_shared_ref_at(object, refs->cap);
    while (refs->entries[at].key != NULL) at = (at + 1) & (refs->cap - 1);
  }
  refs->entries[at].key = object;
  refs->entries[at].span = refs->span;
  refs->used++;
  return R_NilValue;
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

#undef MIZU_VIEW_SHARED_REF_INITIAL_CAP
#endif
/* mori-vendor: strip end shared-ref-count */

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
                   3, NULL, mizu_view_write_fixed, NULL, R_NilValue);
  R_Serialize(object, &out);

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

