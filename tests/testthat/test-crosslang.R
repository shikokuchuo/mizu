test_that("a Python peer echoes vectors and strings across the tiers", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- c(1.5, 2.5, 3.5)
  mizu_send(ch, x)
  expect_identical(mizu_recv(ch, 30), x)
  big <- as.numeric(seq_len(200000)) + 0
  mizu_send(ch, big)
  expect_identical(mizu_recv(ch, 30), big)
  i <- seq_len(100L) + 0L
  mizu_send(ch, i)
  expect_identical(mizu_recv(ch, 30), i)
  r <- as.raw(0:255)
  mizu_send(ch, r)
  expect_identical(mizu_recv(ch, 30), r)
  mizu_send(ch, "hello")
  expect_identical(mizu_recv(ch, 30), "hello")
  mizu_send(ch, NA_character_)
  expect_null(mizu_recv(ch, 30))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python peer echoes a view by reference", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- runif(2e5)
  mizu_send(ch, x)
  y <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, y))
  expect_all_true(refheld(y))
  expect_identical(y, x)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a C-order numpy matrix arrives as a zero-copy dim view", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
ch.send(np.arange(600 * 800, dtype=np.float64).reshape(600, 800))
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, x))
  expect_identical(x, t(matrix((1:(600 * 800)) * 1.0 - 1, 800, 600)))
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a nested Python tree arrives as an ALTLIST view", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
ch.send({'a': list(range(10000)), 'b': ['x', 'y', None, ''],
         'm': np.arange(60000, dtype=np.float64).reshape(200, 300)})
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, x))
  expect_true(.Call(mizu:::mizu_zc_view_check, x[["b"]]))
  expect_identical(refheld(x[["b"]]), FALSE)
  expect_identical(
    x,
    list(
      a = as.list(0:9999),
      b = c("x", "y", NA, ""),
      m = t(matrix((1:60000) * 1.0 - 1, 300, 200))
    )
  )
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a datetime64 array arrives as a POSIXct view, NaT as NA", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
p = np.arange(np.datetime64(1700000000, 's'), np.datetime64(1700100000, 's'))
p[7::13] = 'NaT'
ch.send(p)
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, x))
  expect_identical(x, {
    v <- as.double(1700000000:1700099999)
    v[seq(8, 100000, 13)] <- NA
    .POSIXct(v, tz = "UTC")
  })
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a view nested in a Python tree returns as a remote leaf", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
x = ch.recv(30)
ch.send({'k': x, 'v': list(range(10000))})
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- as.numeric(seq_len(200000))
  mizu_send(ch, x)
  y <- mizu_recv(ch, 30)
  el <- y[["k"]]
  expect_true(.Call(mizu:::mizu_zc_view_check, y))
  expect_true(.Call(mizu:::mizu_zc_view_check, el))
  expect_all_true(refheld(el))
  expect_identical(el, x)
  expect_identical(y[["v"]], as.list(0:9999))
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python decline raises at the Python send, the channel usable", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import pymizu
try:
    ch.send({1, 2, 3})
except pymizu.DeclinedError:
    ch.send('declined set')
ch.send(42)
ch.send(1.5)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv(ch, 30), "declined set")
  expect_identical(mizu_recv(ch, 30), 42L)
  expect_identical(mizu_recv(ch, 30), 1.5)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a batch receive of interop values arrives whole", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import pymizu, numpy as np
ch.send(42)
ch.recv(30)
ch.send(np.array([2.0]))
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv_batch(ch, 2L, 30), list(42L))
  mizu_send(ch, 0)
  expect_identical(mizu_recv(ch, 30), 2.0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("Python-side declines skip nothing the peer can send", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import pymizu
ch.send('a')
try:
    ch.send({1, 2})
except pymizu.DeclinedError:
    ch.send('b')
ch.send('c')
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv(ch, 30), "a")
  expect_identical(mizu_recv(ch, 30), "b")
  expect_identical(mizu_recv(ch, 30), "c")
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("R -> Python -> R relay exactness across the tag families", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  rt <- function(x, expect = x) {
    mizu_send(ch, x)
    expect_identical(mizu_recv(ch, 30), expect)
  }
  rt(NULL)
  rt(TRUE)
  rt(1L)
  rt(1.5)
  rt(1 + 2i)
  rt("héllo ✓")
  rt(as.raw(c(0x00, 0xff)))
  rt(c(1.5, 2.5))
  rt(c(1L, 2L, 3L))
  rt(c(1 + 2i, -3 + 0.5i))
  rt(list(1L, "a", list(TRUE, 2.5)))
  rt(list(a = 1L, b = list(z = NULL)))
  rt(matrix(1:6, 2, 3))
  rt(matrix(c(1 + 1i, 2 + 2i, 3 + 3i, 4 + 4i), 2))
  rt(matrix(as.raw(1:6), 2, 3))
  rt(array(1:8, c(2, 2, 2)))
  rt(list(b = c(TRUE, FALSE)))
  rt(as.Date("2022-03-21") + 0:2)
  rt(.POSIXct(c(1700000000, 1700000000.5), tz = "UTC"))
  rt(as.difftime(c(1.5, 2), units = "secs"))
  rt(as.difftime(c(1, NA), units = "secs"))
  skip_if_not_installed("bit64")
  rt(bit64::as.integer64(c(1, -1, 2^53 + 1)))
  rt(bit64::as.integer64(5))
  im <- bit64::as.integer64(1:6)
  dim(im) <- c(2L, 3L)
  rt(im)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("R -> Python -> R documented shifts", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  rt <- function(x, expect) {
    mizu_send(ch, x)
    expect_identical(mizu_recv(ch, 30), expect)
  }
  rt(c("a", "bc"), c("a", "bc"))
  rt(
    factor(c("b", "a"), levels = c("a", "b")),
    factor(c("b", "a"), levels = c("a", "b"))
  )
  rt(NA, NULL)
  rt(NA_integer_, NULL)
  rt(NA_character_, NULL)
  rt(array(1:2, 2), 1:2)
  rt(.POSIXct(1700000000, tz = ""), .POSIXct(1700000000, tz = "UTC"))
  rt(
    .POSIXct(1700000000, tz = "Europe/Paris"),
    .POSIXct(1700000000, tz = "UTC")
  )
  rt(c(TRUE, NA), c(1L, NA))
  rt(
    as.difftime(c(1.5, 2.25), units = "mins"),
    as.difftime(c(90, 135), units = "secs")
  )
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a matrix nested in a list echoes identical via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  # the Python echo sees the matrix as an F-order view nested in the
  # dict: it re-stages strided, gathered F-order
  x <- list(m = matrix(1:6, 2, 3), v = 1:3)
  mizu_send(ch, x)
  expect_identical(mizu_recv(ch, 30), x)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a data.frame relays through the received Frame's own export", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- data.frame(
    n = c(1.5, 2.5, 3.5),
    f = factor(c("a", "b", "a")),
    s = c("x", "y", "z"),
    i = 1:3,
    row.names = c("r1", "r2", "r3")
  )
  mizu_send(ch, df)
  expect_identical(mizu_recv(ch, 30), df)
  dfd <- data.frame(
    d = as.Date("2020-01-01") + 0:2,
    t = .POSIXct(c(1700000000, 1700000001, 1700000002), tz = "UTC")
  )
  mizu_send(ch, dfd)
  expect_identical(mizu_recv(ch, 30), dfd)
  dft <- data.frame(
    d = as.difftime(c(1.5, 2.25, NA), units = "mins"),
    x = 1:3
  )
  mizu_send(ch, dft)
  expect_identical(
    mizu_recv(ch, 30),
    data.frame(
      d = as.difftime(c(90, 135, NA), units = "secs"),
      x = 1:3
    )
  )
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a mutated frame relays hop-by-hop: unmodified columns as remote leaves", {
  py <- skip_if_no_pymizu()
  testthat::skip_if_not(
    system2(
      py,
      c("-c", shQuote("import polars")),
      stdout = FALSE,
      stderr = FALSE
    ) ==
      0L,
    "polars not available"
  )
  ch <- mizu_channel(
    "
import polars as pl
f = ch.recv(60)
df = pl.DataFrame(f).with_columns((pl.col('x') * 2).alias('x'))
ch.send(df)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- data.frame(i = 1:300000, x = runif(300000), l = 1:300000)
  mizu_send(ch, df)
  y <- mizu_recv(ch, 60)
  # the unmodified columns: views over the sent frame's own region
  nmi <- .Call(mizu:::mizu_zc_view_name, y[["i"]])
  nml <- .Call(mizu:::mizu_zc_view_name, y[["l"]])
  expect_true(grepl("[", nmi, fixed = TRUE))
  expect_identical(sub("\\[.*", "", nmi), sub("\\[.*", "", nml)) # one source
  yroot <- .Call(mizu:::mizu_zc_view_name, y)
  expect_false(identical(sub("\\[.*", "", nmi), yroot)) # not y's own region
  expect_view_identical(y[["i"]], df[["i"]], min_rc = 2L, held = TRUE)
  expect_view_identical(y[["l"]], df[["l"]], min_rc = 2L, held = TRUE)
  expect_identical(y[["x"]], 2 * df[["x"]]) # the computed column, laid out
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a frame with a view column crosses to Python as a remote leaf (F2.5)", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- runif(300000)
  mizu_send(ch, x)
  v <- mizu_recv(ch, 30) # the echo: a view of x's own region (REF)
  df <- data.frame(a = runif(300000), b = seq_len(300000) + 0)
  df[["b"]] <- v
  mizu_send(ch, df)
  z <- mizu_recv(ch, 30) # the echoed frame: the remote leaf chained back
  zb <- z[["b"]]
  expect_identical(
    .Call(mizu:::mizu_zc_view_name, zb),
    .Call(mizu:::mizu_zc_view_name, v)
  )
  expect_view_identical(zb, x, min_rc = 2L, held = TRUE)
  expect_identical(z[["a"]], df[["a"]])
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a plain leaf of a shared-reference list forwards to Python by REF", {
  py <- skip_if_no_pymizu()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  e <- new.env()
  x <- list(big = runif(300000), f = function() 1, g = function() 2)
  environment(x$f) <- environment(x$g) <- e
  mizu_send(p[["host"]], x)
  got <- mizu_recv(p[["peer"]], 30)
  expect_identical(environment(got$f), environment(got$g))
  leaf <- got$big
  expect_identical(refheld(leaf), FALSE)
  mizu_send(ch, leaf)
  back <- mizu_recv(ch, 30)
  expect_identical(refheld(leaf), TRUE)
  expect_identical(as.numeric(back), x$big)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a foreign MIZS write bulk-fills UTF-8 marks, zero at NAs", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- rep(c("alpha", "beta", NA_character_), length.out = 20000)
  mizu_send(ch, x)
  y <- mizu_recv(ch, 30)

  n <- length(x)
  peek <- view_peek(y)
  off_enc <- 64 + align64(ceiling(n / 8)) + align64(8 * (n + 1))
  expect_identical(as.integer(peek(off_enc, n)), as.integer(!is.na(x)))
  expect_view_identical(y, x, min_rc = 1L, held = TRUE)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("the identity exchange: both ends report foreign", {
  py <- skip_if_no_pymizu()
  ident <- test_constants[["MIZU_R_IDENT"]]
  ch <- mizu_channel(
    sprintf(
      "assert ch._h._peer_ident() == (%d, %d)\nch.send('ok')",
      ident[[1L]],
      ident[[2L]]
    ),
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv(ch, 30), "ok")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python peer error reaches R as a mizu_error_remote value", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
ch.send(1.5)
raise ValueError('boom')
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv(ch, 30), 1.5)
  e <- mizu_recv(ch, 30)
  expect_s3_class(e, "mizu_error_remote")
  expect_identical(e[["remote_type"]], "ValueError")
  expect_identical(e[["message"]], "boom")
  expect_true(nzchar(e[["detail"]])) # the Python traceback text
  expect_s3_class(mizu_recv(ch, 30), "mizu_closed")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python peer's sys.exit is an orderly close, no error value", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import sys
ch.send(1.5)
sys.exit(3)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(mizu_recv(ch, 30), 1.5)
  expect_s3_class(mizu_recv(ch, 30), "mizu_closed")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("an Arrow table crosses to Python as a Frame and echoes back", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pymizu
import pyarrow as pa
f = ch.recv(30)
t = pa.table(f)
ok = (
    t.num_rows == 3
    and t.column_names == ['i', 's']
    and t.column('i').type == pa.int32()
    and t.column('s').type == pa.large_string()
    and t.column('i').to_pylist() == [1, None, 3]
    and t.column('s').to_pylist() == ['x', 'y', None]
)
ch.send(ok)
ch.send(t)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- data.frame(i = c(1L, NA, 3L), s = c("x", "y", NA))
  mizu_send(ch, arrow::arrow_table(df))
  expect_true(mizu_recv(ch, 30))
  expect_identical(mizu_recv(ch, 30), df)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("date64 crosses as Date in both directions", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import numpy as np
import pyarrow as pa
day = 86400000
values = [0, None, day, 2000000001 * day]
days = [0, -(2**63), 1, 2000000001]
x = pa.array(values, type=pa.date64())
ch.send(x)
ch.send(pa.table({'d': x}))
v = ch.recv(30)
ch.send(v.dtype == np.dtype('datetime64[D]') and
        v.view(np.int64).tolist() == days)
f = ch.recv(30)
t = pa.table(f)
ch.send(t.column('d').type == pa.date64() and
        t.column('d').cast(pa.int64()).to_pylist() == values)
ch.send(t)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  want <- structure(c(0, NA_real_, 1, 2000000001), class = "Date")
  df <- data.frame(d = want)
  expect_identical(mizu_recv(ch, 30), want)
  expect_identical(mizu_recv(ch, 30), df)
  x <- arrow::Array$create(want)$cast(arrow::date64())
  mizu_send(ch, nanoarrow::as_nanoarrow_array(x))
  expect_true(mizu_recv(ch, 30))
  mizu_send(ch, arrow::Table$create(d = x))
  expect_true(mizu_recv(ch, 30))
  expect_identical(mizu_recv(ch, 30), df)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("the built-in ordered-factor datasets echo exactly via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  mizu_send(ch, esoph)
  expect_identical(mizu_recv(ch, 30), esoph)
  # the groupedData frames: the language and reserved extras stay declined
  # (formula/outer language, units reserved); the labels extra rides along
  plain <- function(x) {
    attr(x, "formula") <- NULL
    attr(x, "outer") <- NULL
    attr(x, "units") <- NULL
    x
  }
  mizu_send(ch, plain(CO2))
  expect_identical(mizu_recv(ch, 30), plain(CO2))
  mizu_send(ch, plain(ChickWeight))
  expect_identical(mizu_recv(ch, 30), plain(ChickWeight))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a logical-with-NA frame column is exact both directions", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
t = pa.table({'x': pa.array([True, None, False] * 6667),
              'p': pa.array(range(20001))})
ch.send(t)
df = ch.recv(30)
t2 = pa.table(df)
ch.send(t2.column('x').type == pa.bool_() and t2.column('x').null_count == 6667)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- mizu_recv(ch, 30)
  expect_identical(df$x, rep(c(TRUE, NA, FALSE), length.out = 20001L))
  x <- rep(c(TRUE, NA, FALSE), length.out = 20001L)
  mizu_send(ch, arrow::arrow_table(data.frame(x = x, p = seq_len(20001L))))
  expect_true(mizu_recv(ch, 30))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a numpy uint64 array converts to integer64 exactly in range", {
  skip_if_not_installed("bit64")
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
ch.send(np.array([9007199254740993, 9223372036854775807], dtype=np.uint64))
ch.send(np.array([9223372036854775808], dtype=np.uint64))
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(
    mizu_recv(ch, 30),
    bit64::as.integer64(c("9007199254740993", "9223372036854775807"))
  )
  expect_identical(mizu_recv(ch, 30), bit64::as.integer64(NA))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python peer's Arrow import masks sign-flipped NAs (C1)", {
  # -x flips every NA's sign bit; the MIZL column verdict must still map
  # them, or the Arrow export reads those lanes as values (null_count 0)
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  ch <- mizu_channel(
    "
import pyarrow as pa
f = ch.recv(30)
t = pa.table(f)
ch.send((t.column('a').null_count, t.column('b').null_count))
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  a <- runif(20000)
  a[c(2L, 4L, 19999L)] <- NA
  a <- -a
  mizu_send(ch, data.frame(a = a, b = runif(20000)))
  expect_identical(mizu_recv(ch, 30), list(3L, 0L))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("R -> Python -> R REAL relay via Arrow is exact", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
v = ch.recv(60)
base = getattr(v, 'base', None)
while base is not None and not hasattr(base, 'refcount'):
    base = getattr(base, 'base', None)
ch.send(pa.table({'x': pa.array(base)}))
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- as.numeric(seq_len(100000)) + 0
  x[2] <- NA_real_
  x[3] <- NaN
  mizu_send(ch, x)
  df <- mizu_recv(ch, 60)
  expect_true(is.data.frame(df) && is.double(df$x))
  expect_identical(length(df$x), length(x))
  expect_true(is.na(df$x[2]) && !is.nan(df$x[2]))
  expect_true(is.nan(df$x[3]))
  expect_identical(df$x[-(2:3)], x[-(2:3)])
  mizu_send(ch, 0L)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("uint64 frames cross verbatim both directions", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
f = ch.recv(60)
t = pa.table(f)
ok = t.column('u').type == pa.uint64() and t.column('u').to_pylist()[:6] == [
    0, 2**63, None, 2**53 + 2, 1, 1,
]
ch.send(ok)
ch.send(t)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  iv <- c(0, -9.2233720368547758e18, NA, 9007199254740994, rep(1, 9996))
  orig <- arrow::Array$create(iv)$cast(
    arrow::int64(),
    safe = FALSE
  )$cast(arrow::uint64(), safe = FALSE)
  mizu_send(ch, arrow::arrow_table(u = orig))
  expect_true(mizu_recv(ch, 60))
  df <- mizu_recv(ch, 60)
  # the value landing stays double + NA past 2^53, warned at the read
  ws <- grab_warnings(df$u + 0)
  expect_match(ws, "beyond ...9007199254740992 convert to NA", all = FALSE)
  s <- mizu_as_arrow(df)
  fmt <- s$get_schema()$children$u$format
  back <- arrow::as_arrow_table(s)$u
  expect_identical(fmt, "L")
  expect_identical(
    back$cast(arrow::utf8())$as_vector(),
    orig$cast(arrow::utf8())$as_vector()
  )
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a uint64 view COWs on write, the copy diverging from the bits", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
f = ch.recv(60)
t = pa.table(f)
ch.send(t)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  iv <- c(0, -9.2233720368547758e18, NA, 9007199254740994, rep(1, 9996))
  orig <- arrow::Array$create(iv)$cast(
    arrow::int64(),
    safe = FALSE
  )$cast(arrow::uint64(), safe = FALSE)
  mizu_send(ch, arrow::arrow_table(u = orig))
  df <- mizu_recv(ch, 60)
  v <- df$u
  expect_true(is_view(v))
  ws <- grab_warnings(v[1] <- 5)
  expect_match(ws, "beyond ...9007199254740992 convert to NA", all = FALSE)
  expect_false(is_view(v))
  expect_identical(length(v), 10000L)
  expect_identical(v[1], 5)
  expect_true(is.na(v[2]))
  expect_identical(v[5], 1)
  expect_true(is.na(sum(v)))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a Python peer mutates the frame and returns it", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pymizu
import pyarrow as pa
import numpy as np
f = ch.recv(30)
t = pa.table(f)
t = t.append_column('y', pa.array(np.asarray(t['x']) * 2))
ch.send(t)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- data.frame(x = c(1.5, 2.5, 3.5))
  mizu_send(ch, arrow::arrow_table(df))
  expect_identical(mizu_recv(ch, 30), cbind(df, y = df$x * 2))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("Python Arrow sends read as data.frames (front-end and Frame)", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  ch <- mizu_channel(
    "
import pymizu
import pyarrow as pa
ch.send(pa.table({'x': [1.5, 2.5], 's': ['a', None]}))
t = pa.table({'t': pa.array([1704067200500000, None], type=pa.timestamp('us'))})
ch.send(pymizu.Frame.from_arrow(t))
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  expect_identical(
    mizu_recv(ch, 30),
    data.frame(x = c(1.5, 2.5), s = c("a", NA))
  )
  expect_identical(
    mizu_recv(ch, 30),
    data.frame(
      t = as.POSIXct(
        c(1704067200.5, NA_real_),
        origin = "1970-01-01",
        tz = "UTC"
      )
    )
  )
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("Python Arrow ns columns land as POSIXct and difftime", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("bit64")
  ch <- mizu_channel(
    "
import pyarrow as pa
ch.send(pa.table({'t': pa.array([1700000000123456789, None, -3600000000001] * 3000,
                                type=pa.timestamp('ns', tz='America/New_York'))}))
ch.send(pa.table({'u': pa.array([90, None, 86400000000000] * 3000,
                                type=pa.duration('ns'))}))
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  sec <- suppressWarnings(
    as.double(bit64::as.integer64("1700000000123456789")) * 1e-9
  )
  df <- mizu_recv(ch, 30)
  expect_identical(class(df$t), c("POSIXct", "POSIXt"))
  expect_identical(attr(df$t, "tzone"), "America/New_York")
  expect_null(attr(df$t, "tscale"))
  expect_identical(
    as.double(df$t),
    rep(c(sec, NA_real_, -3600000000001 * 1e-9), 3000)
  )
  df <- mizu_recv(ch, 30)
  expect_identical(class(df$u), "difftime")
  expect_identical(attr(df$u, "units"), "secs")
  expect_null(attr(df$u, "tscale"))
  expect_identical(
    as.double(df$u),
    rep(c(90 * 1e-9, NA_real_, 86400000000000 * 1e-9), 3000)
  )
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a received Python frame exports to Arrow zero-copy", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
t = pa.table({
    'x': [1.5, None, 3.5] * 3000,
    'i': pa.array([1, None, 3] * 3000, type=pa.int32()),
    's': ['a', 'b', None] * 3000,
    't': pa.array([1704067200500000, None, 1704067200500002] * 3000,
                  type=pa.timestamp('us')),
})
ch.send(t)
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- mizu_recv(ch, 30)
  st <- mizu_as_arrow(df)
  tab <- arrow::as_arrow_table(st)
  types <- vapply(tab$schema$fields, function(f) f$type$ToString(), "")
  expect_identical(
    unname(types),
    c("double", "int32", "large_string", "timestamp[us, tz=UTC]")
  )
  back <- as.data.frame(tab)
  expect_identical(nrow(back), 9000L)
  expect_identical(sum(is.na(back$x)), 3000L)
  expect_identical(sum(is.na(back$t)), 3000L)
  expect_identical(
    back$t[1],
    as.POSIXct(1704067200.5, origin = "1970-01-01", tz = "UTC")
  )
  mizu_send(ch, 0L)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("mizu_as_arrow borrows pymizu's matched remote columns", {
  py <- skip_if_no_pymizu()
  skip_if_no_pyarrow(py)
  skip_if_not_installed("arrow")
  ch <- mizu_channel(
    "
import pyarrow as pa
import pyarrow.compute as pc
f = ch.recv(60)
t = pa.table(f)                    # the registered export
x2 = pc.multiply(t.column('x'), 2)
t2 = t.set_column(t.schema.get_field_index('x'), 'x', x2)
ch.send(t2)                        # i and l cross as remote leaves
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  df <- data.frame(i = 1:300000, x = runif(300000), l = 1:300000)
  mizu_send(ch, arrow::arrow_table(df))
  y <- mizu_recv(ch, 60)
  expect_true(.Call(mizu:::mizu_zc_view_check, y[["i"]]))
  expect_true(.Call(mizu:::mizu_zc_view_check, y[["l"]]))
  invisible(y[["x"]]) # resolve + cache before the base read
  base <- rc_of(y[["i"]])[1L]
  st <- mizu_as_arrow(y)
  # one export loan on the sent frame's region across both matched columns
  expect_identical(rc_of(y[["i"]])[1L], base + 1L)
  tab <- arrow::as_arrow_table(st)
  back <- as.data.frame(tab)
  expect_identical(back[["i"]], df[["i"]])
  expect_identical(back[["l"]], df[["l"]])
  expect_identical(back[["x"]], 2 * df[["x"]])
  rm(st, tab, back)
  expect_true(mizu_close(ch, timeout = 10))
})


test_that("numpy ns temporals land as POSIXct and difftime", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
import pymizu
ch.send(np.arange('2024-01-01', '2024-02-01', dtype='datetime64[D]').astype('datetime64[ns]'))
ch.send(np.arange(70000).astype('timedelta64[ns]'))
while True:
    x = ch.recv(30)
    if pymizu.is_sentinel(x):
        break
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  pt <- mizu_recv(ch, 30)
  expect_s3_class(pt, "POSIXct")
  expect_identical(
    pt,
    as.POSIXct("2024-01-01", tz = "UTC") + (0:30) * 86400
  )
  td <- mizu_recv(ch, 30)
  expect_s3_class(td, "difftime")
  expect_identical(td, as.difftime(0:69999 * 1e-9, units = "secs"))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a remote leaf of a Python known-NA-free region claims -1", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
ch.send(np.arange(40000, dtype=np.float64) + 0.5)
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  v <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, v))
  p <- foreign_pair(caps = caps("ATTRS", "MIZL", "MIZL_REF"))
  on.exit(channel_end(p))
  df <- data.frame(a = runif(40000))
  df$v <- v
  mizu_send(p$host, df)
  out <- mizu_recv(p$peer, 5)
  expect_true(is_view(out[["v"]]))
  expect_identical(
    .Call(mizu:::mizu_zc_view_name, out[["v"]]),
    .Call(mizu:::mizu_zc_view_name, v)
  )
  expect_identical(out[["v"]][], seq_len(40000) - 1 + 0.5)
  expect_identical(out[["a"]], df[["a"]])
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("labeled vectors and arrays round-trip identical via Python", {
  skip_if_not_installed("bit64")
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  nv <- c(a = 1.5, b = 2.5, c = 3.5)
  mizu_send(ch, nv)
  expect_identical(mizu_recv(ch, 30), nv)
  ni <- c(x = 1L, z = 3L)
  mizu_send(ch, ni)
  expect_identical(mizu_recv(ch, 30), ni)
  nd <- c(a = 1, NA, c = 3)
  mizu_send(ch, nd)
  expect_identical(mizu_recv(ch, 30), nd)
  ni64 <- structure(bit64::as.integer64(c(1, 2)), names = c("a", "b"))
  mizu_send(ch, ni64)
  expect_identical(mizu_recv(ch, 30), ni64)
  dup <- c(a = 1, a = 2)
  mizu_send(ch, dup)
  expect_identical(mizu_recv(ch, 30), dup)
  nna <- structure(1, names = NA_character_)
  mizu_send(ch, nna)
  expect_identical(mizu_recv(ch, 30), nna)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("dimnames, axis names, and tables round-trip identical via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  m <- matrix(1:6, 2, dimnames = list(c("r1", "r2"), c("c1", "c2", "c3")))
  mizu_send(ch, m)
  expect_identical(mizu_recv(ch, 30), m)
  a <- array(
    1:8,
    c(2, 2, 2),
    dimnames = list(c("a", "b"), NULL, c("x", "y"))
  )
  mizu_send(ch, a)
  expect_identical(mizu_recv(ch, 30), a)
  mm <- matrix(1:4, 2, dimnames = list(c("a", NA), c("c", "d")))
  mizu_send(ch, mm)
  expect_identical(mizu_recv(ch, 30), mm)
  mixed <- structure(
    1:6,
    dim = c(2L, 3L),
    dimnames = structure(
      list(c("r1", "r2"), c("c1", "c2", "c3")),
      names = c("row", "")
    )
  )
  mizu_send(ch, mixed)
  expect_identical(mizu_recv(ch, 30), mixed)
  t1 <- table(c("x", "y", "x"))
  mizu_send(ch, t1)
  expect_identical(mizu_recv(ch, 30), t1)
  t2 <- table(a = c("x", "y", "x"), b = c("p", "q", "p"))
  names(dimnames(t2)) <- c("", "")
  mizu_send(ch, t2)
  expect_identical(mizu_recv(ch, 30), t2)
  hec <- HairEyeColor[,, 1]
  mizu_send(ch, hec)
  expect_identical(mizu_recv(ch, 30), hec)
  mizu_send(ch, HairEyeColor)
  expect_identical(mizu_recv(ch, 30), HairEyeColor)
  # extent-1 label positions (the 0x04 collapse would break these)
  t0 <- table("a")
  mizu_send(ch, t0)
  expect_identical(mizu_recv(ch, 30), t0)
  e1 <- array(1, 1L, list(NA_character_))
  mizu_send(ch, e1)
  expect_identical(mizu_recv(ch, 30), e1)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("labeled strings echo identical inline, in trees, and by REF via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  x <- c(first = "a", second = NA, third = "c")
  names(x)[2L] <- NA_character_
  mizu_send(ch, x)
  expect_identical(mizu_recv(ch, 30), x)
  one <- c(name = "value")
  mizu_send(ch, one)
  expect_identical(mizu_recv(ch, 30), one)
  m <- matrix(letters[1:6], 2L)
  mizu_send(ch, m)
  expect_identical(mizu_recv(ch, 30), m)
  dimnames(m) <- list(c("r1", NA_character_), c("c1", "c2", "c3"))
  names(dimnames(m)) <- c("row", "column")
  mizu_send(ch, m)
  expect_identical(mizu_recv(ch, 30), m)

  n <- zc_floor() %/% 8L + 1L
  big <- rep("x", n)
  names(big) <- paste0("n", seq_along(big))
  mizu_send(ch, big)
  echoed <- mizu_recv(ch, 30)
  expect_true(is_view(echoed))
  expect_all_true(refheld(echoed))
  expect_identical(echoed[], big)

  bm <- matrix(big, nrow = 1L)
  dimnames(bm) <- list("row", names(big))
  names(dimnames(bm)) <- c("axis", "column")
  nested <- list(labels = big, matrix = bm, tail = runif(70000))
  mizu_send(ch, nested)
  expect_identical(mizu_recv(ch, 30), nested)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("factors echo identical inline, in trees, and by REF via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  named <- factor(c(first = "x", second = NA, third = "y"))
  names(named)[2L] <- NA_character_
  small <- list(
    factor(c("b", "a", NA, "b"), levels = c("a", "b", "unused")),
    ordered(c("lo", "hi", NA), levels = c("lo", "hi")),
    named,
    ordered(c(p = "lo", p = "hi"), levels = c("lo", "hi")),
    factor(character()),
    factor(c(only = "x")),
    factor(c(NA, NA))
  )
  for (x in small) {
    mizu_send(ch, x)
    expect_identical(mizu_recv(ch, 30), x)
  }

  n <- zc_floor() %/% 4L + 1L
  big <- factor(rep(c("b", NA, "a"), length.out = n), levels = c("a", "b"))
  large <- list(
    big,
    setNames(big, paste0("n", seq_len(n))),
    setNames(as.ordered(big), paste0("n", seq_len(n)))
  )
  for (x in large) {
    mizu_send(ch, x)
    echoed <- mizu_recv(ch, 30)
    expect_true(is_view(echoed))
    expect_all_true(refheld(echoed))
    expect_identical(echoed[], x)
  }

  nested <- list(f = large[[2L]], small = named, tail = runif(70000))
  mizu_send(ch, nested)
  expect_identical(mizu_recv(ch, 30), nested)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("invalid frames with labeled string columns decline at send", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  n <- zc_floor() %/% 8L + 1L
  named <- structure(
    list(x = setNames(rep("x", n), paste0("n", seq_len(n)))),
    class = "data.frame",
    row.names = seq_len(n)
  )
  mat <- data.frame(x = seq_len(n))
  mat$x <- matrix(rep("x", n), ncol = 1L)
  expect_error(mizu_send(ch, named), class = "mizu_error_not_portable")
  expect_error(mizu_send(ch, mat), class = "mizu_error_not_portable")
  mizu_send(ch, "open")
  expect_identical(mizu_recv(ch, 30), "open")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("an ability.cov-shaped list echoes identical via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  # a dimnames matrix leaf and a named vector leaf: both arrive in
  # Python as labeled F-order views and re-stage strided on the echo
  mizu_send(ch, ability.cov)
  expect_identical(mizu_recv(ch, 30), ability.cov)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("extended frames round-trip identical via Python", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  bod <- data.frame(
    Time = c(1, 2, 3, 5, 7),
    demand = c(8.3, 10.3, 19, 16, 15.6)
  )
  attr(bod, "reference") <- "A1.4, p. 270"
  mizu_send(ch, bod)
  expect_identical(mizu_recv(ch, 30), bod)
  tbl <- structure(
    data.frame(x = 1:2, y = c("a", "b")),
    class = c("tbl_df", "tbl", "data.frame")
  )
  mizu_send(ch, tbl)
  expect_identical(mizu_recv(ch, 30), tbl)
  ext <- data.frame(x = 1:3)
  attr(ext, "labels_vec") <- c("p", "q")
  attr(ext, "scores") <- c(0.5, NA, 2.5)
  attr(ext, "nested") <- list(a = 1L, b = list("s", TRUE))
  attr(ext, "spec") <- structure(
    list(cols = c("x", "y"), skip = 1L),
    class = "col_spec",
    names = c("cols", "skip")
  )
  attr(ext, "comment") <- "a comment"
  mizu_send(ch, ext)
  expect_identical(mizu_recv(ch, 30), ext)
  big <- data.frame(x = rnorm(70000))
  attr(big, "spec") <- structure(list(a = "x", b = 1:3), class = "col_spec")
  mizu_send(ch, big)
  expect_identical(mizu_recv(ch, 30), big) # the SHM_VEC/blob tier
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a rebuilt Python frame arrives as a plain data.frame", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import pymizu
f = ch.recv(30)
ch.send(pymizu.Frame.from_arrow(f))  # a rebuild drops the stash
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  tbl <- structure(
    data.frame(x = 1:3),
    class = c("tbl_df", "tbl", "data.frame")
  )
  attr(tbl, "reference") <- "A1.4"
  mizu_send(ch, tbl)
  got <- mizu_recv(ch, 30)
  expect_identical(class(got), "data.frame")
  expect_null(attr(got, "reference"))
  expect_identical(got, data.frame(x = 1:3))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("Python-attached labels restore and relabels cross by value", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import pymizu
x = ch.recv(30).view(pymizu.DimArray)
x.names = ('u', 'v', 'w')  # re-attached labels ride back
ch.send(x)
y = ch.recv(30).view(pymizu.DimArray)
y.dimnames = (('lo', 'hi'), tuple('c%d' % i for i in range(1, 5001)))  # changed
ch.send(y)
ch.recv(30)  # wait for the ack: the region must outlive the receive
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  mizu_send(ch, c(1.5, 2.5, 3.5))
  got <- mizu_recv(ch, 30)
  expect_identical(got, c(u = 1.5, v = 2.5, w = 3.5))
  big <- matrix(runif(10000), 2, 5000)
  mizu_send(ch, big)
  got2 <- mizu_recv(ch, 30)
  want <- big
  dimnames(want) <- list(c("lo", "hi"), paste0("c", 1:5000))
  # the region's (absent) labels never resurrect: the new ones arrive
  expect_identical(got2, want)
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a malformed DimArray stash declines on the Python side", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    "
import numpy as np
import pymizu
a = np.arange(3, dtype=np.float64).view(pymizu.DimArray)
a.names = ('x', 'y')  # short
try:
    ch.send(a)
except pymizu.DeclinedError as e:
    ch.send(str(e))
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  e <- mizu_recv(ch, 30)
  expect_match(e, "names")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("reserved-collision and tsp frame dicts no-home on the Python side", {
  py <- skip_if_no_pymizu()
  cases <- ix_cases()
  corpus <- ix_corpus()
  ch <- mizu_channel(
    sprintf(
      "
from pymizu import _pymizu
for h in ('%s', '%s'):
    try:
        _pymizu._read_stream(bytes.fromhex(h))
        ch.send('no error')
    except Exception as e:
        ch.send(str(e))
",
      corpus[["err-frame-reserved"]],
      corpus[["err-frame-tsp"]]
    ),
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  e1 <- mizu_recv(ch, 30)
  expect_match(e1, "no portable home")
  e2 <- mizu_recv(ch, 30)
  expect_match(e2, "unexpected type")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("groupedData-style frames still decline; ordered-factor frames cross", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  gd <- data.frame(x = 1:3)
  attr(gd, "formula") <- y ~ x
  expect_error(mizu_send(ch, gd), class = "mizu_error_not_portable")
  df <- data.frame(f = ordered(c("a", "b")))
  mizu_send(ch, df)
  expect_identical(mizu_recv(ch, 30), df)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a region-backed labeled array REFs on the pristine echo", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  m <- matrix(runif(20000), 200, 100)
  dimnames(m) <- list(paste0("r", 1:200), paste0("c", 1:100))
  mizu_send(ch, m)
  y <- mizu_recv(ch, 30)
  expect_true(.Call(mizu:::mizu_zc_view_check, y))
  expect_all_true(refheld(y))
  expect_identical(y, m)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("the labeled shapes decline on a caps-less peer but still REF", {
  p <- foreign_pair(
    caps = caps("MIZS", "ATTRS", "MIZL", "TASKREF", "MIZL_REF", "MIZL_U64V")
  )
  on.exit(channel_end(p))
  e <- tryCatch(
    mizu_send(p$host, c(a = 1)),
    error = function(e) e
  )
  expect_s3_class(e, "mizu_error_not_portable")
  expect_match(e$reason, "labeled")
  expect_error(
    mizu_send(
      p$host,
      matrix(1:4, 2, dimnames = list(c("a", "b"), c("c", "d")))
    ),
    class = "mizu_error_not_portable"
  )
  big <- matrix(runif(20000), 200, 100)
  dimnames(big) <- list(paste0("r", 1:200), paste0("c", 1:100))
  expect_error(mizu_send(p$host, big), class = "mizu_error_not_portable") # SHM_VEC
  es <- tryCatch(mizu_send(p$host, c(a = "x")), error = function(e) e)
  expect_s3_class(es, "mizu_error_not_portable")
  expect_match(es$reason, "labeled string")
  expect_error(
    mizu_send(p$host, matrix(letters[1:4], 2L)),
    class = "mizu_error_not_portable"
  )
  sbig <- rep("x", zc_floor() %/% 8L + 1L)
  names(sbig) <- paste0("n", seq_along(sbig))
  expect_error(mizu_send(p$host, sbig), class = "mizu_error_not_portable")
  dfr <- data.frame(x = 1:2)
  attr(dfr, "reference") <- "A1.4"
  expect_error(mizu_send(p$host, dfr), class = "mizu_error_not_portable")

  # a received labeled view re-sent still REFs: the REF gate is exempt
  # (the resolver is the labeled blob's creator)
  q <- foreign_pair(
    caps = caps(
      "MIZS",
      "ATTRS",
      "MIZL",
      "TASKREF",
      "MIZL_REF",
      "MIZL_U64V",
      "LABELED"
    )
  )
  on.exit(channel_end(q), add = TRUE)
  mizu_send(q$host, big)
  z <- mizu_recv(q$peer, 5)
  expect_true(is_view(z))
  mizu_send(q$peer, z)
  z2 <- mizu_recv(q$host, 5)
  expect_all_true(refheld(z2))
  expect_identical(z2, big)
  expect_error(mizu_send(q$host, sbig), class = "mizu_error_not_portable")
})

test_that("a tensor relays through Python by reference, both ways", {
  py <- skip_if_no_pymizu()
  ch <- mizu_channel(
    py_echo,
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  bytes <- tensor_f32(20000)
  mizu_send(ch, tensor_make(bytes, shape = c(100, 200)))
  y <- mizu_recv(ch, 30)
  expect_true(refheld(y))
  mizu_send(ch, y)
  z <- mizu_recv(ch, 30)
  expect_identical(tensor_id(z), tensor_id(y))
  expect_tensor(z, bytes, c(100, 200))
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("a tensor Python sends on returns as the type it was sent as", {
  py <- skip_if_no_pymizu()
  skip_if_no_pytorch(py)
  ch <- mizu_channel(
    "
import numpy as np
import torch
x = torch.arange(40000, dtype=torch.float32).reshape(2, 20000)
ch.send(x)
t = ch.recv(30)
assert type(t) is torch.Tensor, type(t)
ch.send(t.numpy())
a = ch.recv(30)
assert type(a) is np.ndarray, type(a)
ch.send(torch.from_numpy(a))
b = ch.recv(30)
assert type(b) is torch.Tensor and torch.equal(b, x), type(b)
ch.send('ok')
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  ids <- character()
  for (home in c(1L, 2L, 1L)) {
    x <- mizu_recv(ch, 30)
    ids <- c(ids, tensor_id(x))
    expect_identical(tensor_info(x)[["home"]], home)
    mizu_send(ch, x)
  }
  expect_length(unique(ids), 1L)
  expect_identical(mizu_recv(ch, 30), "ok")
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("PyTorch tensors arrive with their type, shape and strides", {
  py <- skip_if_no_pymizu()
  skip_if_no_pytorch(py)
  ch <- mizu_channel(
    "
import torch
x = torch.arange(1, 40001, dtype=torch.float32).reshape(200, 200)
ch.send(x)
ch.send(x.t())
ch.send(x[:, ::2])
ch.send(x[:2, :3].t())
ch.send(torch.tensor(2.5))
ch.send(torch.zeros(0, 3))
ch.send(torch.tensor([1, 65535], dtype=torch.uint16))
y = ch.recv(30)
assert type(y) is torch.Tensor and torch.equal(y, x)
ch.send(y)
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  big <- mizu_recv(ch, 30)
  expect_length(rc_of(big), 2L)
  expect_tensor(big, tensor_f32(40000), c(200, 200))

  flipped <- mizu_recv(ch, 30)
  expect_tensor(flipped, tensor_f32(40000), c(200, 200))
  expect_identical(tensor_info(flipped)[["strides"]], c(1, 200))

  # a slice that skips elements is gathered at send
  stepped <- mizu_recv(ch, 30)
  expect_tensor(stepped, tensor_floats(seq(1, 40000, 2)), c(200, 100))
  expect_identical(tensor_info(stepped)[["strides"]], c(100, 1))

  small <- mizu_recv(ch, 30)
  expect_length(rc_of(small), 0L)
  expect_identical(tensor_info(small)[["shape"]], c(3, 2))

  expect_tensor(mizu_recv(ch, 30), tensor_floats(2.5), numeric())
  expect_tensor(mizu_recv(ch, 30), raw(), c(0, 3))
  expect_tensor(
    mizu_recv(ch, 30),
    as.raw(c(1, 0, 255, 255)),
    2,
    dtype = "uint16"
  )

  mizu_send(ch, big)
  back <- mizu_recv(ch, 30)
  expect_identical(tensor_id(back), tensor_id(big))
  expect_true(refheld(back))
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("tensors nested in lists and dicts cross to Python and back", {
  py <- skip_if_no_pymizu()
  skip_if_no_pytorch(py)
  ch <- mizu_channel(
    "
import torch
x = ch.recv(30)
assert type(x['big']) is torch.Tensor and x['big'].shape == (100, 200)
assert type(x['rest'][0]) is torch.Tensor and x['rest'][0].tolist() == [1, 2, 3]
ch.send({'t': x['big'] * 2, 'rest': [torch.tensor(7.0), x['rest'][1]]})
ch.send([x['big']])
x = ch.recv(30)
assert [type(v).__name__ for v in x] == ['Tensor', 'float', 'str', 'bool']
ch.recv(30)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  bytes <- tensor_f32(20000)
  v <- as.double(1:20000)
  mizu_send(
    ch,
    list(
      big = tensor_make(bytes, shape = c(100, 200), home = 1),
      rest = list(tensor_make(tensor_f32(3), home = 1), v)
    )
  )
  y <- mizu_recv(ch, 30)
  expect_named(y, c("t", "rest"))
  expect_tensor(y$t, tensor_floats(2 * 1:20000), c(100, 200))
  expect_tensor(y$rest[[1L]], tensor_floats(7), numeric())
  expect_identical(y$rest[[2L]], v)
  expect_tensor(mizu_recv(ch, 30)[[1L]], bytes, c(100, 200))
  mizu_send(ch, list(tensor_make(tensor_f32(3), home = 1), 1.5, "x", TRUE))
  mizu_send(ch, 0)
  expect_true(mizu_close(ch, timeout = 10))
})

test_that("R torch tensors reach PyTorch, and convert back", {
  skip_if_no_torch()
  py <- skip_if_no_pymizu()
  skip_if_no_pytorch(py)
  ch <- mizu_channel(
    "
import pymizu, torch
while True:
    x = ch.recv(30)
    if pymizu.is_sentinel(x):
        break
    assert type(x) is torch.Tensor
    ch.send(x.t() + 1 if x.dim() == 2 else x + 1)
",
    launcher = mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  )
  echo <- function(x) {
    mizu_send(ch, x)
    mizu_as_torch(mizu_recv(ch, 30))
  }
  small <- torch::torch_tensor(matrix(1:6, 2L))
  expect_true(torch::torch_equal(echo(small), small$t() + 1L))
  big <- torch::torch_randn(100, 200, dtype = torch::torch_float64())
  expect_true(torch::torch_equal(echo(big), big$t() + 1))
  expect_true(torch::torch_equal(echo(big[, 2:9]), big[, 2:9]$t() + 1))
  scalar <- torch::torch_tensor(2.5)$squeeze()
  expect_identical(dim(echo(scalar)), integer())
  expect_equal(echo(scalar)$item(), 3.5)
  expect_true(mizu_close(ch, timeout = 10))
})
