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

