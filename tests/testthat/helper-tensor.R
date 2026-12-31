tensor_info <- function(x) .Call(mizu:::mizu_tensor_info, x)
tensor_bytes <- function(x) .Call(mizu:::mizu_tensor_bytes, x)
tensor_id <- function(x) .Call(mizu:::mizu_zc_view_name, x)

tensor_i64 <- function(x) {
  unlist(lapply(x, i64raw))
}

# One MIZT layout, written by hand: the tests need no tensor package.
tensor_layout <- function(
  bytes,
  shape = length(bytes) / (bits / 8),
  strides = rev(cumprod(c(1, rev(pmax(shape, 1)[-1L])))),
  code = 2L,
  bits = 32L,
  home = 2L
) {
  if (length(shape) == 0L) {
    strides <- numeric()
  }
  head <- c(
    charToRaw("TZIM"),
    as.raw(c(code, bits, 1L, 0L)),
    writeBin(c(1L, 0L, length(shape), 0L), raw(), endian = "little"),
    raw(8L),
    tensor_i64(length(bytes)),
    as.raw(home),
    raw(23L)
  )
  body <- c(head, tensor_i64(shape), tensor_i64(strides))
  c(body, raw(-length(body) %% 64L), bytes)
}

# A stream-backed descriptor.
tensor_make <- function(...) {
  .Call(
    mizu:::mizu_interop_read_call,
    c(ix_hex_to_raw("490114"), tensor_layout(...))
  )
}

tensor_floats <- function(x) {
  writeBin(as.double(x), raw(), size = 4L, endian = "little")
}
tensor_f32 <- function(n) tensor_floats(seq_len(n))

expect_tensor <- function(x, bytes, shape, dtype = "float32") {
  expect_s3_class(x, "mizu_tensor")
  info <- tensor_info(x)
  expect_identical(info[["dtype"]], dtype)
  expect_identical(info[["shape"]], as.double(shape))
  expect_identical(tensor_bytes(x), bytes)
}

tensor_relay <- function(p, x) {
  mizu_send(p[["host"]], x)
  mizu_recv(p[["peer"]], 5)
}

# x sent as the first message of a fresh channel, its slot's home rewritten: the
# REF a peer writes to send its tensor on as another type.
tensor_sent_as <- function(x, home, read = function(p) mizu_recv(p$peer, 5)) {
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, x)
  nm <- .Call(mizu:::mizu_channel_stat, p$host)[["name"]]
  rw <- .Call(mizu:::mizu_region_open, nm, TRUE)
  .Call(mizu:::mizu_poke, rw, 512 + 8, as.raw(home))
  read(p)
}

skip_if_no_torch <- function() {
  testthat::skip_if_not_installed("torch")
  testthat::skip_if_not(torch::torch_is_installed(), "libtorch is missing")
}
