test_that("arrow staging works after a map collect caches the namespace", {
  # Issue 19: map_collect_fn() sets MIZU_PRIV_MIZU_NS without the Arrow
  # helpers; the arrow_ns() guard must not treat that slot as its own.
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_no_child_mizu()
  f <- tfile()
  on.exit(unlink(f))
  expr <- sprintf(
    paste(
      "library(mizu);",
      "fake <- structure(new.env(), class = 'mizu_map');",
      "try(mizu_collect(fake, 0), silent = TRUE);",
      "ch <- mizu_channel(quote(mizu_send(ch, mizu_recv(ch))));",
      "df <- data.frame(x = 1:3);",
      "mizu_send(ch, nanoarrow::as_nanoarrow_array_stream(df));",
      "out <- mizu_recv(ch, 30);",
      "mizu_close(ch, 30);",
      "writeLines(if (identical(out, df)) 'OK' else 'MISMATCH', %s)"
    ),
    deparse(f)
  )
  mizu:::mizu_spawn(expr)
  expect_true(wait_for_file(f, 30))
  expect_identical(readLines(f), "OK")
})

test_that("a frame stages as one region past the gate, views at receive", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    x = runif(6000),
    s = rep(c("alpha", "beta", NA), length.out = 6000)
  )
  mizu_send(p$host, nanoarrow::as_nanoarrow_array_stream(df))
  out <- mizu_recv(p$peer, 5)
  expect_s3_class(out, "data.frame")
  expect_true(is_view(out))
  expect_true(is_view(out$x))
  expect_true(is_view(out$s))
  expect_identical(out, df)
})

test_that("the nanoarrow conversion gate errors plainly without nanoarrow", {
  skip_on_covr()
  skip_if_no_child_mizu()
  # Real absence, not a mock: the child prunes every library carrying
  # nanoarrow off its path, site libraries included (include.site = FALSE —
  # .libPaths() would otherwise re-add them). .Library always stays, so a
  # nanoarrow there can't go.
  skip_if(
    file.exists(file.path(.Library, "nanoarrow", "DESCRIPTION")),
    "nanoarrow in the system library"
  )
  libs <- .libPaths()
  site <- if (length(.Library.site)) normalizePath(.Library.site)
  drop <- file.exists(file.path(libs, "nanoarrow", "DESCRIPTION")) |
    normalizePath(libs) %in% site
  skip_if_not(
    any(file.exists(file.path(libs[!drop], "mizu", "DESCRIPTION"))),
    "mizu only in nanoarrow's or a site library"
  )
  f <- tfile()
  on.exit(unlink(f))
  expr <- paste0(
    ".libPaths(Filter(function(l) ",
    "!file.exists(file.path(l, 'nanoarrow', 'DESCRIPTION')), .libPaths()), ",
    "include.site = FALSE);",
    "msg <- tryCatch({mizu:::arrow_ns(); 'OK'}, error = conditionMessage);",
    sprintf("writeLines(msg, %s)", deparse(f))
  )
  mizu:::mizu_spawn(expr)
  expect_true(wait_for_file(f))
  expect_match(
    readLines(f),
    "the 'nanoarrow' package is required to send Arrow data",
    fixed = TRUE
  )
})

test_that("Arrow producers send without a loadable nanoarrow", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_no_child_mizu()
  lib <- tempfile("mizu-arrow-only-")
  shadow <- file.path(lib, "nanoarrow")
  dir.create(shadow, recursive = TRUE)
  on.exit(unlink(lib, recursive = TRUE), add = TRUE)
  # An unsatisfied import masks every later nanoarrow, including .Library.
  writeLines(
    c(
      "Package: nanoarrow",
      "Version: 0.0.0",
      "Imports: mizu.definitely.not.installed"
    ),
    file.path(shadow, "DESCRIPTION")
  )
  f <- tfile()
  on.exit(unlink(f), add = TRUE)
  expr <- sprintf(
    paste0(
      ".libPaths(c(%s, .libPaths()));",
      "library(mizu);",
      "run <- function() {",
      "stopifnot(!requireNamespace('nanoarrow', quietly = TRUE));",
      "df <- data.frame(x = runif(6000), ",
      "s = rep(c('alpha', 'beta', NA), length.out = 6000));",
      "small <- data.frame(x = 1:3);",
      "ch <- mizu_channel(quote(repeat {",
      "x <- mizu_recv(ch, timeout = 30);",
      "if (inherits(x, 'mizu_sentinel')) break;",
      "mizu_send(ch, x)",
      "}));",
      "on.exit(mizu_close(ch, 30));",
      "mizu_send(ch, arrow::arrow_table(df));",
      "large <- mizu_recv(ch, timeout = 30);",
      "mizu_send(ch, arrow::arrow_table(small));",
      "small_table <- mizu_recv(ch, timeout = 30);",
      "reader <- arrow::RecordBatchReader$create(arrow::record_batch(small));",
      "mizu_send(ch, reader);",
      "small_reader <- mizu_recv(ch, timeout = 30);",
      "identical(large, df) && identical(small_table, small) && ",
      "identical(small_reader, small)",
      "};",
      "result <- tryCatch(run(), error = conditionMessage);",
      "writeLines(if (isTRUE(result)) 'OK' else if (is.character(result)) ",
      "result else 'MISMATCH', %s)"
    ),
    deparse(lib),
    deparse(f)
  )
  mizu:::mizu_spawn(expr)
  expect_all_true(wait_for_file(f, 60))
  expect_identical(readLines(f), "OK")
})

test_that("the mapped families round-trip with NAs", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  m <- arrow_matrix()
  mizu_send(p$host, m$tab)
  expect_identical(mizu_recv(p$peer, 5), m$want)
})

test_that("a small table crosses below the gate, claiming no region", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  df <- data.frame(a = 1:3, b = c("x", "y", NA))
  p <- channel_pair()
  on.exit(channel_end(p))
  rdr <- arrow::RecordBatchReader$create(arrow::record_batch(df))
  mizu_send(p$host, rdr)
  out <- mizu_recv(p$peer, 5)
  expect_identical(out, df)
  expect_false(is_view(out$a))
  p2 <- channel_pair()
  on.exit(channel_end(p2), add = TRUE)
  mizu_send(p2$host, nanoarrow::as_nanoarrow_array_stream(df))
  out2 <- mizu_recv(p2$peer, 5)
  expect_identical(out2, df)
  expect_false(is_view(out2$a))
})

test_that("a below-gate frame round-trips per column kind", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    str = rep(c("alpha", NA, "γ"), 3),
    fct = factor(rep(c("b", "a", NA), 3), levels = c("a", "b", "zzz")),
    dat = as.Date("2024-01-01") + c(0, NA, 1, 2, 3, 4, 5, 6, 7),
    tms = as.POSIXct("2024-01-01 00:00:00.5", tz = "UTC") + 0:8,
    dur = as.difftime(rep(c(1, NA, 300), 3), units = "secs"),
    i64 = bit64::as.integer64(c(1, NA, -3, 4, 5, 6, 7, 8, 9))
  )
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out, df)
  expect_false(is_view(out$str))
})

test_that("a below-gate frame claims keeperless inline", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  ko <- function() .Call(mizu:::mizu_channel_keep_out, p$host)
  n0 <- ko()
  df <- data.frame(a = 1:3, b = c("x", "y", NA))
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(ko(), n0)
  expect_identical(mizu_recv(p$peer, 5), df)
})

test_that("a below-gate frame crosses the arena and spill tiers", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # the 'I' stream past the 256-byte slot but within the 4 KiB arena
  df <- data.frame(s = paste(rep("a", 500), collapse = ""), x = 1.5)
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(mizu_recv(p$peer, 5), df)
  # past the arena but below the zc floor: the SHM_RAW spill
  big <- data.frame(s = paste(rep("b", 6000), collapse = ""), x = 2.5)
  mizu_send(p$host, arrow::arrow_table(big))
  expect_identical(mizu_recv(p$peer, 5), big)
})

test_that("a short Arrow stream never publishes and the next send recovers", {
  skip_on_cran_arrow()
  skip_if_no_test_hooks()
  skip_if_not_installed("arrow")
  p <- channel_pair(arena_size = 0)
  on.exit({
    .Call(mizu:::mizu_test_interop_fault, 0L)
    channel_end(p)
  })
  df <- data.frame(s = strrep("b", 6000), x = 2.5)
  before <- .Call(mizu:::mizu_test_interop_hits, 8L)
  .Call(mizu:::mizu_test_interop_fault, 8L)
  expect_error(
    mizu_send(p$host, arrow::arrow_table(df)),
    "payload write mismatch",
    fixed = TRUE
  )
  expect_identical(.Call(mizu:::mizu_test_interop_hits, 8L), before + 1L)
  expect_s3_class(mizu_recv(p$peer, 0), "mizu_timeout")
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(mizu_recv(p$peer, 5), df)
})

test_that("a non-struct nanoarrow_array arrives as a vector", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(c(1L, NA, 3L)))
  expect_identical(mizu_recv(p$peer, 5), c(1L, NA, 3L))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(c("a", NA, "z")))
  expect_identical(mizu_recv(p$peer, 5), c("a", NA, "z"))
  f <- factor(c("b", "a", NA), levels = c("a", "b"))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(f))
  expect_identical(mizu_recv(p$peer, 5), f)
})

test_that("date64 columns and bare arrays land as Date", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  want <- as.Date(c("2024-01-01", NA, "1969-12-31"))
  x <- arrow::Array$create(want)$cast(arrow::date64())
  mizu_send(p$host, arrow::Table$create(d = x))
  expect_identical(mizu_recv(p$peer, 5), data.frame(d = want))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(x))
  expect_identical(mizu_recv(p$peer, 5), want)
  bare <- nanoarrow::as_nanoarrow_array(x)
  unnamed <- nanoarrow::nanoarrow_schema_modify(
    nanoarrow::na_date64(),
    list(name = NULL)
  )
  nanoarrow::nanoarrow_array_set_schema(bare, unnamed, validate = FALSE)
  mizu_send(p$host, bare)
  expect_identical(mizu_recv(p$peer, 5), want)

  big <- as.Date(seq_len(9000), origin = "1970-01-01")
  x <- arrow::Array$create(big)$cast(arrow::date64())
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(x))
  expect_identical(mizu_recv(p$peer, 5), big)
  frame <- arrow::arrow_table(data.frame(x = seq_len(9000)))
  mizu_send(p$host, list(frame, nanoarrow::as_nanoarrow_array(x)))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out[[2]], big)
})

test_that("non-midnight date64 never falls back to POSIXct", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("bit64")
  bad_date64 <- function() {
    x <- nanoarrow::as_nanoarrow_array(bit64::as.integer64(500))
    nanoarrow::nanoarrow_array_set_schema(
      x,
      nanoarrow::na_date64(),
      validate = FALSE
    )
    x
  }
  p <- channel_pair()
  on.exit(channel_end(p))
  expect_error(
    mizu_send(p$host, bad_date64()),
    "non-midnight date64",
    class = "mizu_error_not_portable"
  )
  frame <- arrow::arrow_table(data.frame(x = runif(9000)))
  expect_error(
    mizu_send(p$host, list(frame, bad_date64())),
    "non-midnight date64",
    class = "mizu_error_not_portable"
  )
  bad_table <- arrow::Table$create(
    d = arrow::Array$create(bit64::as.integer64(500))$cast(arrow::date64())
  )
  expect_error(
    mizu_send(p$host, list(frame, bad_table)),
    "non-midnight date64",
    class = "mizu_error_not_portable"
  )
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("non-struct nanoarrow payloads re-enter inside a send batch", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  n <- mizu_send_batch(
    p$host,
    list(
      nanoarrow::as_nanoarrow_array(1:5),
      nanoarrow::as_nanoarrow_array(c("a", "b", NA)),
      42L
    )
  )
  expect_identical(n, 3L)
  expect_identical(
    mizu_recv_batch(p$peer, 3L),
    list(1:5, c("a", "b", NA_character_), 42L)
  )
})

test_that("a bare integer64 array keeps its class", {
  skip_on_cran_arrow()
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- bit64::as.integer64(c(1, 2, NA))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(x))
  expect_identical(mizu_recv(p$peer, 5), x)
  big <- bit64::as.integer64(seq_len(40000))
  mizu_send(p$host, arrow::arrow_table(v = big))
  out <- mizu_recv(p$peer, 5)
  expect_true(is_view(out$v))
  expect_identical(out, data.frame(v = big))
})

test_that("an ordered dictionary array keeps its class", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  of <- ordered(c("b", "a"), levels = c("a", "b"))
  mizu_send(p$host, nanoarrow::as_nanoarrow_array(arrow::Array$create(of)))
  expect_identical(mizu_recv(p$peer, 5), of)
})

test_that("an ordered dictionary array arrives ordered at every index width", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  of <- ordered(c("b", "a", NA, "b"), levels = c("a", "b"))
  types <- list(
    arrow::int8(),
    arrow::uint8(),
    arrow::int16(),
    arrow::uint16(),
    arrow::int32(),
    arrow::uint32(),
    arrow::int64(),
    arrow::uint64()
  )
  for (type in types) {
    a <- arrow::Array$create(of)$cast(
      arrow::dictionary(type, arrow::utf8(), ordered = TRUE)
    )
    mizu_send(p$host, nanoarrow::as_nanoarrow_array(a))
    expect_identical(mizu_recv(p$peer, 5), of, info = type$ToString())
  }
})

test_that("dictionary indices under null slots are never read", {
  skip_on_cran_arrow()
  p <- channel_pair()
  on.exit(channel_end(p))
  sch <- nanoarrow::na_dictionary(nanoarrow::na_string(), nanoarrow::na_int32())
  for (n in c(4L, 20000L)) {
    a <- nanoarrow::nanoarrow_array_modify(
      nanoarrow::nanoarrow_array_init(sch),
      list(
        length = n,
        null_count = n %/% 2L,
        buffers = list(
          as.raw(rep(0x55, ceiling(n / 8))),
          rep_len(c(1L, 99L, 0L, -7L), n)
        ),
        dictionary = nanoarrow::as_nanoarrow_array(c("a", "b"))
      ),
      validate = FALSE
    )
    mizu_send(p$host, arrow_one_col_stream(sch, a))
    expect_identical(
      mizu_recv(p$peer, 5)$v,
      factor(rep_len(c("b", NA, "a", NA), n), levels = c("a", "b"))
    )
  }
})

test_that("a zero-row table arrives empty", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  z <- data.frame(
    f = factor(character(0), levels = c("a", "b")),
    x = integer(0),
    d = as.Date(character(0))
  )
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(z))
  out <- mizu_recv(p$peer, 5)
  expect_identical(nrow(out), 0L)
  expect_identical(levels(out$f), character(0)) # arrow exports no dictionary
  expect_s3_class(out$d, "Date")
  p2 <- channel_pair()
  on.exit(channel_end(p2), add = TRUE)
  mizu_send(p2$host, nanoarrow::as_nanoarrow_array_stream(z))
  expect_identical(mizu_recv(p2$peer, 5), z)
})

test_that("NaN stays NaN across the frame", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(x = c(NaN, NA, 1.5), p = runif(6000))
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  expect_true(is.nan(out$x[1]))
  expect_true(is.na(out$x[2]) && !is.nan(out$x[2]))
})

test_that("the conversion counts warn at send", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  uv <- bit64::as.integer64(rep(1, 6000))
  uv[2] <- bit64::as.integer64("9223372036854775807")
  tab <- arrow::arrow_table(u = arrow::Array$create(uv, type = arrow::uint64()))
  p <- channel_pair()
  on.exit(channel_end(p))
  # a current peer reads verbatim uint64: no send warning — the landing
  # warns at the value's first touch instead
  expect_identical(grab_warnings(mizu_send(p$host, tab)), character())
  out <- mizu_recv(p$peer, 5)
  ws <- grab_warnings(out$u + 0)
  expect_match(ws, "beyond ...9007199254740992 convert to NA", all = FALSE)
  expect_identical(as.numeric(out$u)[1:3], c(1, NA_real_, 1))
  # held views pin their spill regions: release each received frame before
  # the next send
  rm(out)
  invisible(gc())
  # an older-version peer (bits 0-5) gets the conversion: exact integer64
  # in range, the sentinel and the send warning past INT64_MAX
  fp <- foreign_pair(
    caps = caps("MIZS", "ATTRS", "MIZL", "TASKREF", "MIZL_REF", "MIZL_TSN")
  )
  on.exit(channel_end(fp), add = TRUE)
  expect_identical(
    grab_warnings(mizu_send(fp$host, tab)),
    character()
  )
  expect_identical(
    mizu_recv(fp$peer, 5)$u[1:3],
    bit64::as.integer64(c(1, "9223372036854775807", 1))
  )
  tab_u63 <- arrow::arrow_table(
    u = arrow::Array$create(
      rep(c(1, 2^63, 1), 2000),
      type = arrow::float64()
    )$cast(arrow::uint64(), safe = FALSE)
  )
  ws <- grab_warnings(mizu_send(fp$host, tab_u63))
  expect_match(ws, "beyond 2\\^63", all = FALSE)
  expect_identical(
    mizu_recv(fp$peer, 5)$u[1:3],
    bit64::as.integer64(c(1, NA, 1))
  )
  iv <- rep(1, 6000)
  iv[2] <- -2147483648
  iv[3] <- NA_real_
  tab2 <- arrow::arrow_table(
    i = arrow::Array$create(iv, type = arrow::int32()),
    p = runif(6000)
  )
  ws2 <- grab_warnings(mizu_send(p$host, tab2))
  expect_match(ws2, "-2147483648 read as NA_integer_", all = FALSE)
  expect_identical(
    mizu_recv(p$peer, 5)$i[1:3],
    c(1L, NA_integer_, NA_integer_)
  )
  invisible(gc())
  # a genuine INT64_MIN on a masked int64 column
  lv <- c(1, -9.2233720368547758e18, NA, 3, runif(5996))
  tab3 <- arrow::arrow_table(
    l = arrow::Array$create(lv)$cast(arrow::int64(), safe = FALSE)
  )
  ws3 <- grab_warnings(mizu_send(p$host, tab3))
  expect_match(ws3, "-9223372036854775808 read as NA_integer64_", all = FALSE)
  expect_identical(
    mizu_recv(p$peer, 5)$l[1:4],
    bit64::as.integer64(c(1, NA, NA, 3))
  )
})

test_that("an int64 column's nulls and valid INT64_MIN cross exact", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  lv <- c(1, -9.2233720368547758e18, NA, 3, runif(5996))
  orig <- arrow::Array$create(lv)$cast(arrow::int64(), safe = FALSE)
  p <- channel_pair()
  on.exit(channel_end(p))
  grab_warnings(mizu_send(p$host, arrow::arrow_table(l = orig)))
  df <- mizu_recv(p$peer, 5)
  s <- mizu_as_arrow(df)
  fmt <- s$get_schema()$children$l$format
  out <- arrow::as_arrow_table(s)$l
  expect_identical(fmt, "l")
  expect_identical(out$null_count, 1L)
  expect_identical(
    out$cast(arrow::utf8())$as_vector(),
    orig$cast(arrow::utf8())$as_vector()
  )
})

test_that("the uint64 view exports exact past reads; a write degrades it", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  uv <- bit64::as.integer64(rep(1, 6000))
  uv[2] <- bit64::as.integer64("9223372036854775807")
  orig <- arrow::Array$create(uv, type = arrow::uint64())
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(u = orig))
  df <- mizu_recv(p$peer, 5)
  expect_true(is_view(df$u))
  # a read-only touch builds the conversion cache outside data2 — the
  # exact borrow still fires
  grab_warnings(df$u + 0)
  s <- mizu_as_arrow(df)
  fmt <- s$get_schema()$children$u$format
  back <- arrow::as_arrow_table(s)$u
  expect_identical(fmt, "L")
  expect_identical(
    back$cast(arrow::utf8())$as_vector(),
    orig$cast(arrow::utf8())$as_vector()
  )
  # a write COWs the column — the export degrades to the converted doubles
  df$u[1] <- 0
  expect_identical(mizu_as_arrow(df)$get_schema()$children$u$format, "g")
})

test_that("a uint64 view has a name exactly while it exports its bits", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  u <- arrow::Array$create(bit64::as.integer64(1:6000), type = arrow::uint64())
  df <- prov_recv(p, arrow::arrow_table(u = u))
  exact <- function() {
    mizu_as_arrow(df)$get_schema()$children$u$format == "L"
  }
  named <- function() !is.null(view_name(df$u))
  expect_identical(c(exact(), named()), c(TRUE, TRUE))
  # a comparison requests a writable pointer up to R 4.6: the only way to
  # reach the view's own copy-on-write, a column write copies the column
  same <- all(df$u == df$u)
  expect_identical(same, TRUE)
  expect_identical(is_view(df$u), TRUE)
  expect_identical(named(), exact())
})

test_that("declines name the column", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  dec <- arrow::arrow_table(
    d = arrow::Array$create(1.25, type = arrow::decimal(5, 2))
  )
  expect_snapshot(mizu_send(p$host, dec), error = TRUE)
  u8 <- arrow::arrow_table(
    u = arrow::Array$create(c(1L, NA))$cast(arrow::uint8())
  )
  expect_error(
    mizu_send(p$host, u8),
    class = "mizu_error_not_portable"
  )
  expect_snapshot(mizu_send(p$host, u8), error = TRUE)
})

test_that("an ordered arrow table crosses; the caps gate declines loudly", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  ord <- arrow::arrow_table(data.frame(o = ordered(c("b", "a")), n = 1:2))
  mizu_send(p$host, ord)
  expect_identical(
    mizu_recv(p$peer, 5),
    data.frame(o = ordered(c("b", "a")), n = 1:2)
  )
  # a peer without the ordered capability: the frame gate declines, never
  # a stripped plain factor
  p2 <- foreign_pair(caps = caps("ATTRS", "MIZL"))
  on.exit(channel_end(p2), add = TRUE)
  expect_error(mizu_send(p2$host, ord), class = "mizu_error_not_portable")
})

test_that("the conversion bail keeps the ordered class", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  # a peer with the ordered bit but short of the frame conjunction bails
  # to the value conversion: the rebuilt factor column re-marks ordered
  p <- foreign_pair(caps = caps("ATTRS", "ORDERED")) # ATTRS + ORDERED, no MIZL
  on.exit(channel_end(p))
  df <- data.frame(o = ordered(c("b", "a")), n = 1:2)
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(mizu_recv(p$peer, 5), df)
})

test_that("mizu_as_arrow exports an ordered factor with the flag", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(o = ordered(c("b", "a", "b")), n = 1:3)
  mizu_send(p$host, arrow::arrow_table(df))
  got <- mizu_recv(p$peer, 5)
  st <- mizu_as_arrow(got)
  sch <- st$get_schema()
  expect_identical(sch$children$o$flags, 3L)
  out <- arrow::as_arrow_table(st)
  expect_true(out$schema$o$type$ordered)
  expect_identical(out$o$as_vector(), df$o)
})

test_that("a decline leaves the handle consistent", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  tab <- arrow::arrow_table(
    d = arrow::Array$create(1.25, type = arrow::decimal(5, 2))
  )
  expect_error(mizu_send(p$host, tab), class = "mizu_error_not_portable")
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("chunked batches round-trip", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    x = as.double(seq_len(6000)),
    s = rep(c("a", "b", NA), length.out = 6000)
  )
  rbs <- lapply(0:3, function(k) {
    arrow::record_batch(df[(k * 1500 + 1):((k + 1) * 1500), ])
  })
  mizu_send(p$host, do.call(arrow::RecordBatchReader$create, rbs))
  expect_identical(mizu_recv(p$peer, 5), df)
})

test_that("a capable foreign peer takes the frame region; view_peek smoke", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- foreign_pair(caps = caps("MIZS", "ATTRS", "MIZL"))
  on.exit(channel_end(p))
  df <- data.frame(x = runif(6000), s = rep(c("a", "b", NA), length.out = 6000))
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  expect_true(is_view(out))
  expect_identical(out, df)
  peek <- view_peek(out)
  expect_identical(
    readBin(peek(0, 4), "integer", endian = "little"),
    0x4D495A4CL
  )
})

test_that("a caps-less foreign peer takes the conversion bail", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- foreign_pair(caps = 0L)
  on.exit(channel_end(p))
  df <- data.frame(
    x = runif(6000),
    s = rep(c("a", "b", NA), length.out = 6000),
    f = factor(rep(c("a", "b", NA), length.out = 6000))
  )
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out, df)
  expect_false(is_view(out$x))
})

test_that("the conversion bail re-marks an ordered dictionary column", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  # past the region gate with a peer short of the frame conjunction: the
  # held batches convert — the ordered column's flag strips for the
  # nanoarrow conversion and the rebuilt factor re-marks ordered
  p <- foreign_pair(caps = caps("ATTRS", "ORDERED")) # ATTRS + ORDERED, no MIZL
  on.exit(channel_end(p))
  df <- data.frame(
    o = ordered(rep(c("a", "b", "c"), length.out = 10000)),
    n = seq_len(10000)
  )
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(mizu_recv(p$peer, 5), df)
})

test_that("mizu_as_arrow borrows the borrowable columns", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    x = runif(6000),
    i = seq_len(6000) + 0L,
    s = rep(c("alpha", "beta", NA), length.out = 6000)
  )
  df$x[2] <- NA
  df$i[3] <- NA
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  st <- mizu_as_arrow(out)
  expect_s3_class(st, "nanoarrow_array_stream")
  tab <- arrow::as_arrow_table(st)
  types <- vapply(tab$schema$fields, function(f) f$type$ToString(), "")
  expect_identical(unname(types), c("double", "int32", "large_string"))
  back <- as.data.frame(tab)
  expect_identical(back, df)
})

test_that("mizu_as_arrow holds the region past the frame", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(x = runif(6000), s = rep(c("a", "b", NA), length.out = 6000))
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  v <- out$x # a second view on the same region: keeps the root alive
  base <- rc_of(v)[1L]
  st <- mizu_as_arrow(out)
  expect_identical(rc_of(v)[1L], base + 1L)
  rm(out, st)
  gc_cascade()
  expect_identical(rc_of(v)[1L], base)
})

test_that("an export keeps its values while the region's producer sends on", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- runif(6000)
  s <- rep(c("a", "b", NA), 2000)
  mizu_send(p$host, data.frame(x = x, s = s))
  out <- mizu_recv(p$peer, 5)
  src <- view_name(out)
  ex <- arrow_export(list(out$x, out$s))
  expect_identical(ex$kinds, arrow_kinds("double", "string"))
  reused <- function() {
    names <- character()
    for (i in 1:20) {
      mizu_send(p$host, data.frame(x = -x, s = rep("z", 6000)))
      got <- mizu_recv(p$peer, 5)
      names <- c(names, view_name(got))
      rm(got)
      gc()
    }
    src %in% names
  }
  rm(out)
  gc_cascade()
  expect_identical(reused(), FALSE)
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), x)
  expect_identical(
    array_value(ex$arrays[[2L]], nanoarrow::na_large_string()),
    s
  )
  rm(ex)
  gc_cascade()
  expect_identical(reused(), TRUE)
})

test_that("exports of one region release independently, in either order", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  v <- out$x
  base <- rc_of(v)[1L]
  for (first in 1:2) {
    tabs <- lapply(1:2, function(i) arrow::as_arrow_table(mizu_as_arrow(out)))
    expect_identical(rc_of(v)[1L], base + 2L)
    tabs[[first]] <- NULL
    gc_cascade()
    expect_identical(rc_of(v)[1L], base + 1L)
    back <- prov_back(p, tabs[[1L]])
    expect_identical(col_regions(back), rep(src, 3L))
    expect_identical(as.data.frame(tabs[[1L]]), df)
    rm(tabs, back)
    gc_cascade()
    expect_identical(rc_of(v)[1L], base)
  }
})

test_that("an export releases its region off the R thread", {
  skip_if_no_test_hooks()
  skip_on_os("windows")
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- runif(6000)
  mizu_send(p$host, x)
  v <- mizu_recv(p$peer, 5)
  base <- rc_of(v)[1L]
  ex <- arrow_export(list(v))
  expect_identical(rc_of(v)[1L], base + 1L)
  .Call(mizu:::mizu_test_array_release_offthread, ex$arrays[[1L]])
  expect_identical(rc_of(v)[1L], base)
  expect_identical(v[], x)
})

test_that("mizu_as_arrow converts the copy-path classes", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  n <- 6000
  df <- data.frame(
    f = factor(rep(c("a", "b", NA), length.out = n)),
    d = as.Date("2024-01-01") + seq_len(n) %% 100,
    t = as.POSIXct("2024-01-01", tz = "UTC") + seq_len(n),
    dt = as.difftime(seq_len(n) %% 60, units = "secs"),
    l = rep(c(TRUE, FALSE, NA), length.out = n),
    x = runif(n)
  )
  df$d[4] <- NA
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  types <- vapply(tab$schema$fields, function(f) f$type$ToString(), "")
  expect_identical(
    unname(types),
    c(
      "dictionary<values=string, indices=int32>",
      "date32[day]",
      "timestamp[us, tz=UTC]",
      "duration[us]",
      "bool",
      "double"
    )
  )
  back <- as.data.frame(tab)
  expect_identical(back, df)
})

test_that("a timestamp[ns] column lands as POSIXct double seconds", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  na <- asNamespace("nanoarrow")
  n <- 9000L
  counts <- bit64::as.integer64(
    c("1700000000123456789", NA, "-3600000000001", seq_len(n))
  )
  sch <- na$na_struct(
    list(t = na$na_timestamp("ns", timezone = "UTC"), x = na$na_int32())
  )
  parent <- na$nanoarrow_array_init(sch)
  parent <- na$nanoarrow_array_modify(
    parent,
    list(
      children = list(
        na$as_nanoarrow_array(counts),
        na$as_nanoarrow_array(seq_len(n + 3L))
      ),
      length = n + 3L
    ),
    validate = FALSE
  )
  na$nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  stream <- na$basic_array_stream(list(parent), schema = sch, validate = FALSE)
  mizu_send(p$host, stream)
  df <- mizu_recv(p$peer, 5)
  expect_identical(length(rc_of(df$x)), 2L)
  expect_identical(length(rc_of(df$t)), 2L)
  expect_identical(class(df$t), c("POSIXct", "POSIXt"))
  expect_identical(attr(df$t, "tzone"), "UTC")
  expect_null(attr(df$t, "tscale"))
  expect_type(df$t, "double")
  want <- suppressWarnings(as.double(counts)) * 1e-9
  expect_identical(as.double(df$t), want)
  st <- mizu_as_arrow(df)
  expect_identical(st$get_schema()$children$t$format, "tsu:UTC")
})

test_that("a duration[ns] column lands as difftime seconds", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  na <- asNamespace("nanoarrow")
  n <- 9000L
  counts <- bit64::as.integer64(c("90", NA, "86400000000000", seq_len(n)))
  sch <- na$na_struct(list(u = na$na_duration("ns"), x = na$na_int32()))
  parent <- na$nanoarrow_array_init(sch)
  parent <- na$nanoarrow_array_modify(
    parent,
    list(
      children = list(
        na$as_nanoarrow_array(counts),
        na$as_nanoarrow_array(seq_len(n + 3L))
      ),
      length = n + 3L
    ),
    validate = FALSE
  )
  na$nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  stream <- na$basic_array_stream(list(parent), schema = sch, validate = FALSE)
  mizu_send(p$host, stream)
  df <- mizu_recv(p$peer, 5)
  expect_identical(length(rc_of(df$x)), 2L)
  expect_identical(length(rc_of(df$u)), 2L)
  expect_identical(class(df$u), "difftime")
  expect_identical(attr(df$u, "units"), "secs")
  expect_null(attr(df$u, "tscale"))
  want <- suppressWarnings(as.double(counts)) * 1e-9
  expect_identical(as.double(df$u), want)
})

test_that("mizu_as_arrow exports integer64 as int64", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    i64 = bit64::as.integer64(c(1:3, NA, seq_len(6000))),
    x = 1:6004
  )
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  expect_identical(tab$schema$fields[[1]]$type$ToString(), "int64")
  expect_identical(as.numeric(tab$i64), as.numeric(df$i64))
})

test_that("mizu_as_arrow falls back for a plain data frame", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  df <- data.frame(x = 1:5, s = c("a", "b", "c", "d", "e"))
  st <- mizu_as_arrow(df)
  expect_s3_class(st, "nanoarrow_array_stream")
  expect_identical(nanoarrow::convert_array_stream(st), df)
})

test_that("mizu_as_arrow declines are informative", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  expect_error(
    mizu_as_arrow(list(1:5)),
    "expected a data frame or an atomic vector"
  )
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(z = complex(6000, 1, 2), x = runif(6000))
  mizu_send(p$host, df) # complex has no Arrow type; a plain send frames it
  out <- mizu_recv(p$peer, 5)
  expect_error(mizu_as_arrow(out), "column 'z'")
})

test_that("a latin1 string column takes the copy path", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  s <- rep(c("héllo", "plain"), length.out = 6000)
  Encoding(s) <- ifelse(s == "héllo", "latin1", "unknown")
  df <- data.frame(s = s, x = runif(6000))
  mizu_send(p$host, arrow::arrow_table(df))
  out <- mizu_recv(p$peer, 5)
  st <- mizu_as_arrow(out)
  expect_s3_class(st, "nanoarrow_array_stream")
  back <- arrow::as_arrow_table(st)
  expect_identical(as.data.frame(back)$s, df$s)
})

test_that("a relayed frame borrows remote and local columns uniformly", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x1 <- runif(20000)
  x2 <- seq_len(20000) + 0L
  mizu_send(p$host, list(x1, x2))
  ya <- mizu_recv(p$peer, 5)
  b <- runif(20000)
  # both views nest as remote leaves; b crosses as the frame's own leaf
  mizu_send(p$peer, data.frame(a = ya[[1L]], a2 = ya[[2L]], b = b))
  out <- mizu_recv(p$host, 5)
  invisible(out$a) # resolve + cache the remote views before the base read
  invisible(out$a2)
  base <- rc_of(ya[[1L]])[1L]
  st <- mizu_as_arrow(out)
  expect_identical(rc_of(ya[[1L]])[1L], base + 1L) # one loan for two remotes
  tab <- arrow::as_arrow_table(st)
  expect_identical(as.data.frame(tab), data.frame(a = x1, a2 = x2, b = b))
  rm(st, tab)
  gc_cascade()
  expect_identical(rc_of(ya[[1L]])[1L], base)
  ex <- arrow_export(out)
  expect_identical(ex$kinds, arrow_kinds("double", "int32", "double"))
})

test_that("relayed root views borrow through the rc-0 arms", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  # the MIZS arm: an unadorned string view crosses as a remote leaf
  v <- rep(c("alpha", "beta", NA, "héllo ✓"), length.out = 40000)
  mizu_send(p$host, v)
  sv <- mizu_recv(p$peer, 5)
  b <- runif(40000)
  mizu_send(p$peer, data.frame(s = sv, b = b))
  out <- mizu_recv(p$host, 5)
  ex <- arrow_export(out)
  expect_identical(ex$kinds, arrow_kinds("string", "double"))
  expect_identical(
    array_value(ex$arrays[[1L]], nanoarrow::na_large_string()),
    v
  )
  expect_identical(array_value(ex$arrays[[2L]], nanoarrow::na_double()), b)
  rm(ex)
  # the MIZH arm: a classed (never REF-able) integer64 view rides the
  # serialize path and resolves as a bare root view
  i64 <- bit64::as.integer64(c(1, 2, NA, seq_len(40000)))
  mizu_send(p$host, i64)
  iv <- mizu_recv(p$peer, 5)
  b <- runif(40003)
  mizu_send(p$peer, data.frame(l = iv, b = b))
  out <- mizu_recv(p$host, 5)
  ex <- arrow_export(out)
  expect_identical(ex$kinds, arrow_kinds("int64", "double_copy"))
  back <- array_value(ex$arrays[[1L]], nanoarrow::na_int64())
  expect_identical(sum(is.na(back)), 1L) # the sentinel scan's owned bitmap
  expect_identical(bit64::as.integer64(back), i64)
})

test_that("the export borrows a crafted remote column (path target)", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- runif(50000)
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("double"))
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), x)
})

test_that("the export borrows a crafted remote int64 column with NA", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  x <- bit64::as.integer64(c(1, 2, NA, seq_len(50000)))
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("int64"))
  back <- array_value(ex$arrays[[1L]], nanoarrow::na_int64())
  expect_identical(sum(is.na(back)), 1L) # a same-language region: sentinel scan
  expect_identical(bit64::as.integer64(back), x)
})

test_that("the export borrows a crafted remote string column with NA", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- rep(c("alpha", NA, "héllo ✓"), length.out = 50000)
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("string"))
  back <- array_value(ex$arrays[[1L]], nanoarrow::na_large_string())
  expect_identical(sum(is.na(back)), sum(is.na(x))) # the block-validity count
  expect_identical(back, x)
})

test_that("the string export's null count masks the tail byte", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- rep(c("alpha", "beta", "héllo ✓"), length.out = 20001)
  x[c(2L, 1000L, 20001L)] <- NA_character_ # a null in the tail byte's used bit
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("string"))
  back <- array_value(ex$arrays[[1L]], nanoarrow::na_large_string())
  expect_identical(sum(is.na(back)), 3L)
  expect_identical(back, x)
})

test_that("a depth-2 remote borrow flattens to the final region", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- runif(50000)
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x)) # B's entry 0 -> aname[1]
  bname <- .Call(mizu:::mizu_zc_view_name, fx[["yb"]])
  # a second pair for region C
  p2 <- channel_pair(arena_size = 0)
  on.exit(channel_end(p2), add = TRUE)
  mizu_send(p2[["host"]], list(runif(40000)))
  yc <- mizu_recv(p2[["peer"]], 5)
  rwc <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_zc_view_name, yc),
    TRUE
  )
  poke_remote(list(rw = rwc), id = paste0(bname, "[1]"), len = length(x))
  col <- yc[[1L]] # C -> bname[1] -> aname[1]: the resolve recursion flattens
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("double"))
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), x)
})

test_that("a mixed-region frame borrows each view column off its region", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- runif(6000)
  mizu_send(p$host, data.frame(x = x, s = rep(c("a", "b", NA), 2000)))
  f1 <- mizu_recv(p$peer, 5)
  y <- seq_len(6000) + 0
  mizu_send(p$host, data.frame(y = y, s = rep(c("a", "b", NA), 2000)))
  f2 <- mizu_recv(p$peer, 5)
  r1 <- rc_of(f1$x)[1L]
  r2 <- rc_of(f2$y)[1L]
  ex <- arrow_export(data.frame(a = f1$x, b = f2$y, c = y))
  expect_identical(ex$kinds, arrow_kinds("double", "double", "double_copy"))
  expect_identical(rc_of(f1$x)[1L], r1 + 1L) # one loan per region
  expect_identical(rc_of(f2$y)[1L], r2 + 1L)
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), x)
  expect_identical(array_value(ex$arrays[[2L]], nanoarrow::na_double()), y)
})

test_that("a subset frame borrows its live view columns", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    x = runif(6000),
    s = rep(c("a", "b", NA), length.out = 6000),
    z = seq_len(6000) + 0L
  )
  mizu_send(p$host, df)
  f <- mizu_recv(p$peer, 5)
  ex <- arrow_export(f[1:2]) # a materialized frame of live views
  expect_identical(ex$kinds, arrow_kinds("double", "string"))
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), df$x)
  expect_identical(
    array_value(ex$arrays[[2L]], nanoarrow::na_large_string()),
    df$s
  )
})

test_that("a received vector assembled into a data.frame borrows", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  v <- rep(c("alpha", NA, "héllo"), length.out = 40000)
  mizu_send(p$host, v)
  sv <- mizu_recv(p$peer, 5)
  ex <- arrow_export(data.frame(s = sv))
  expect_identical(ex$kinds, arrow_kinds("string"))
  expect_identical(
    array_value(ex$arrays[[1L]], nanoarrow::na_large_string()),
    v
  )
})

test_that("duplicated columns borrow off one loan", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- runif(6000)
  mizu_send(p$host, data.frame(x = x, s = rep(c("a", "b", NA), 2000)))
  f <- mizu_recv(p$peer, 5)
  base <- rc_of(f$x)[1L]
  ex <- arrow_export(data.frame(a = f$x, a2 = f$x))
  expect_identical(ex$kinds, arrow_kinds("double", "double"))
  expect_identical(rc_of(f$x)[1L], base + 1L)
})

test_that("a latin1-marked remote string column copies", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  x <- rep(c("héllo", "plain"), length.out = 50000)
  Encoding(x) <- ifelse(x == "héllo", "latin1", "unknown")
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("copy"))
  back <- arrow::as_arrow_table(mizu_as_arrow(data.frame(s = col)))
  expect_identical(as.data.frame(back)$s, x)
})

test_that("a materialized remote column copies", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- runif(50000)
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  col[1L] <- -col[1L] # COW: no longer the SHM-backed view
  x[1L] <- -x[1L]
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("double_copy"))
  expect_identical(col, x)
})

test_that("a frame keeps its values after a referenced region's end closes", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p1 <- channel_pair()
  x <- runif(50000)
  mizu_send(p1[["host"]], list(x))
  ya <- mizu_recv(p1[["peer"]], 5)
  p2 <- channel_pair()
  on.exit(channel_end(p2))
  b <- runif(50000)
  mizu_send(p2[["host"]], data.frame(a = ya[[1L]], b = b))
  frame <- mizu_recv(p2[["peer"]], 5)
  col <- frame$a # resolve before the teardown (the cache carries it)
  expect_true(is_view(col))
  channel_end(p1) # A unlinks; the received views' own mappings survive
  back <- as.data.frame(arrow::as_arrow_table(mizu_as_arrow(frame)))
  expect_identical(back$a, x) # values intact — assert values, never the locus
  expect_identical(back$b, b)
})

test_that("an orphaned referenced region still borrows", {
  skip_if_no_child_mizu()
  skip_if_not_installed("nanoarrow")
  ch <- mizu_channel(
    quote({
      mizu_send(ch, list(runif(100000)))
      Sys.sleep(30)
    }),
    arena_size = 0
  )
  ya <- mizu_recv(ch, 30)
  col <- ya[[1L]]
  expect_true(is_view(col))
  expected <- as.numeric(col)
  nm <- .Call(mizu:::mizu_zc_view_name, col)
  kill_hard(.Call(mizu:::mizu_channel_stat, ch)[["peer_pid"]])
  # the killed peer staged the region: reap it once its PID frees, so the
  # orphan (and the macOS registry log) does not outlive the test run
  if (.Platform[["OS.type"]] != "windows" && reaper_ok()) {
    on.exit(
      {
        reaped <- character()
        wait_until({
          reaped <- c(reaped, .Call(mizu:::mizu_prune_call))
          nm %in% reaped
        })
      },
      add = TRUE
    )
  }
  expect_s3_class(mizu_recv(ch, 30), "mizu_peer_gone")
  ex <- arrow_export(list(col)) # the name survives a hard kill: the borrow
  expect_identical(ex$kinds, arrow_kinds("double"))
  expect_identical(
    array_value(ex$arrays[[1L]], nanoarrow::na_double()),
    expected
  )
  expect_true(mizu_close(ch, 10))
})

test_that("an Arrow consumer hands back the exported buffers", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  out <- prov_recv(p, arrow::arrow_table(prov_frame()))
  arr <- mizu_as_arrow(out)$get_next()
  back <- nanoarrow::as_nanoarrow_array(arrow::as_record_batch(arr))
  expect_identical(buffer_addrs(back), buffer_addrs(arr))
  fmt <- vapply(
    nanoarrow::infer_nanoarrow_schema(back)$children,
    function(s) s$format,
    ""
  )
  expect_identical(unname(fmt), c("g", "i", "U"))
})

test_that("an unchanged Arrow round trip re-sends its columns by reference", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  v <- out$x
  base <- rc_of(v)[1L]
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  mizu_send(p$peer, tab)
  # the staged frame pins the pulled batches: the source loan outlives
  # the frame, the consumer and the stream
  rm(out, tab)
  gc_cascade()
  expect_identical(rc_of(v)[1L], base + 1L)
  back <- mizu_recv(p$host, 5)
  expect_identical(col_regions(back), rep(src, 3L))
  expect_false(identical(view_name(back), src))
  expect_all_true(refheld(v))
  expect_identical(back, df)
  rm(back)
  # the consumer is done: the pin drops at the producer's next reaps
  for (k in 1:2) {
    mizu_send(p$peer, k)
    mizu_recv(p$host, 5)
  }
  gc_cascade()
  expect_identical(rc_of(v)[1L], 1L) # v's own: the export's loan is back
})

test_that("a matched column crosses by reference in any position", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  y <- df$x * 2
  # dropped, reordered, renamed, and a computed column inserted in front
  t2 <- tab$SelectColumns(c(2L, 0L))$RenameColumns(c("s2", "x2"))
  t2 <- t2$AddColumn(
    0L,
    arrow::field("y", arrow::float64()),
    arrow::chunked_array(y)
  )
  back <- prov_back(p, t2)
  regions <- col_regions(back)
  expect_identical(regions[2:3], c(src, src))
  expect_identical(regions[1L], view_name(back))
  expect_identical(back, data.frame(y = y, s2 = df$s, x2 = df$x))
})

test_that("a re-batched column matches only as a contiguous whole", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  rb <- arrow::as_record_batch(mizu_as_arrow(out)$get_next())
  batches <- function(...) {
    sl <- list(...)
    do.call(
      arrow::RecordBatchReader$create,
      lapply(sl, function(s) rb$Slice(s[1L], s[2L]))
    )
  }
  rows <- function(i) {
    d <- df[i, ]
    rownames(d) <- NULL
    d
  }
  back <- prov_back(p, batches(c(0, 2500), c(2500, 1000), c(3500, 2500)))
  expect_identical(col_regions(back), rep(src, 3L))
  expect_identical(back, df)
  back <- prov_back(p, batches(c(0, 3000))) # a partial slice
  expect_false(src %in% col_regions(back))
  expect_identical(back, rows(1:3000))
  back <- prov_back(p, batches(c(3000, 3000), c(0, 3000))) # out of order
  expect_false(src %in% col_regions(back))
  expect_identical(back, rows(c(3001:6000, 1:3000)))
  back <- prov_back(p, batches(c(0, 2500), c(3000, 3000))) # gapped
  expect_false(src %in% col_regions(back))
  expect_identical(back, rows(c(1:2500, 3001:6000)))
})

test_that("a re-typed or re-masked borrowed buffer copies", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  arr <- mizu_as_arrow(out)$get_next()
  tab <- arrow::as_arrow_table(arrow::as_record_batch(arr))
  # the same buffers under another type: only the untouched column matches
  back <- prov_back(
    p,
    arrow::arrow_table(x = tab$x$View(arrow::int64()), i = tab$i)
  )
  expect_identical(col_regions(back) == src, c(FALSE, TRUE))
  expect_s3_class(back$x, "integer64")
  # a dictionary over the borrowed index buffer
  f <- arrow::DictionaryArray$create(tab$i$chunk(0L), c("a", "b", "c"))
  back <- prov_back(p, arrow::arrow_table(f = f, x = tab$x))
  expect_identical(col_regions(back) == src, c(FALSE, TRUE))
  expect_identical(back$f, factor(c("a", "b", "c")[df$i + 1L]))
  # the borrowed data buffer under a fresh validity bitmap
  ch <- arr$children$i
  masked <- nanoarrow::nanoarrow_array_modify(
    ch,
    list(
      buffers = list(as.raw(rep(c(0xFE, 0xFF), c(1, 749))), ch$buffers[[2L]]),
      null_count = 1L
    ),
    validate = FALSE
  )
  back <- prov_back(
    p,
    arrow_one_col_batches(nanoarrow::na_int32(), list(masked), "i")
  )
  expect_false(src %in% col_regions(back))
  expect_identical(back$i, replace(df$i, 1L, NA))
})

test_that("only a depth-1 non-S4 leaf carries provenance", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  a <- runif(40000)
  ya <- prov_recv(p, list(asS4(a), list(a), a))
  yv <- prov_recv(p, a)
  # an S4 leaf, a depth-2 leaf, a bare root and a never-shared column all
  # borrow at the export but re-stage locally; the plain leaf crosses
  d <- data.frame(
    s4 = ya[[1L]],
    deep = ya[[2L]][[1L]],
    root = yv,
    ok = ya[[3L]]
  )
  d$f <- factor(rep(c("u", "v"), 20000))
  expect_identical(
    arrow_export(d)$kinds,
    arrow_kinds("double", "double", "double", "double", "copy")
  )
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(d)))
  own <- view_name(back)
  expect_identical(col_regions(back), c(own, own, own, view_name(ya), own))
  expect_identical(back$ok, a)
  expect_identical(back$deep, a)
  expect_identical(back$f, d$f)
})

test_that("mixed source regions cross as remote leaves of one frame", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  a <- runif(20000)
  b <- seq_len(20000) + 0L
  ya <- prov_recv(p, list(a))
  yb <- prov_recv(p, list(b))
  d <- data.frame(a = ya[[1L]], b = yb[[1L]])
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(d)))
  expect_identical(col_regions(back), c(view_name(ya), view_name(yb)))
  expect_identical(back, data.frame(a = a, b = b))
})

test_that("few rows of long strings match past the exact span", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(
    s = strrep(letters[rep(1:5, 100L)], 400L),
    x = as.double(1:500)
  )
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(out)))
  expect_identical(col_regions(back), rep(src, 2L))
  expect_identical(back, df)
})

test_that("int64 and uint64 columns re-send by reference", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  l <- bit64::as.integer64(1:6000)
  tab <- arrow::arrow_table(
    l = arrow::Array$create(l, type = arrow::int64()),
    u = arrow::Array$create(l, type = arrow::uint64())
  )
  out <- prov_recv(p, tab)
  src <- view_name(out)
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(out)))
  expect_identical(col_regions(back), rep(src, 2L))
  expect_identical(back$l, l)
  expect_equal(as.numeric(back$u), as.numeric(l))
})

test_that("the remote-leaf capability gates the provenance match", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  q <- channel_pair()
  on.exit(channel_end(q))
  u <- arrow::Array$create(bit64::as.integer64(1:6000), type = arrow::uint64())
  x <- runif(6000)
  out <- prov_recv(q, arrow::arrow_table(u = u, x = x))
  src <- view_name(out)
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  remote <- function(caps) {
    p <- foreign_pair(caps = caps)
    on.exit(channel_end(p))
    back <- prov_recv(p, tab)
    regions <- col_regions(back)
    expect_identical(back$x, x)
    expect_equal(as.numeric(back$u), as.numeric(1:6000))
    regions == src
  }
  expect_identical(
    remote(caps("MIZS", "ATTRS", "MIZL")),
    c(FALSE, FALSE)
  )
  expect_identical(
    remote(caps("MIZS", "ATTRS", "MIZL", "MIZL_REF")),
    c(FALSE, TRUE)
  )
  expect_identical(
    remote(caps("MIZS", "ATTRS", "MIZL", "MIZL_REF", "MIZL_U64V")),
    c(TRUE, TRUE)
  )
})

test_that("the provenance registry caps admission and unregisters", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  out <- prov_recv(p, arrow::arrow_table(prov_frame()))
  src <- view_name(out)
  held <- lapply(seq_len(test_constants[["ARROW_PROV_MAX"]]), function(i) {
    mizu_as_arrow(out)
  })
  # past the cap an export carries no provenance: its columns copy
  late <- prov_recv(p, arrow::arrow_table(prov_frame()))
  late_src <- view_name(late)
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(late)))
  expect_false(late_src %in% col_regions(back))
  back <- prov_back(p, arrow::as_arrow_table(held[[1L]]))
  expect_identical(col_regions(back), rep(src, 3L))
  rm(held, back)
  gc_cascade()
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(late)))
  expect_identical(col_regions(back), rep(late_src, 3L))
})

test_that("a forked child starts with an empty provenance registry", {
  skip_on_cran_arrow()
  skip_on_os("windows") # no fork
  skip_if_no_fork() # Positron/RStudio sessions block mcfork
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- prov_frame()
  out <- prov_recv(p, arrow::arrow_table(df))
  src <- view_name(out)
  v <- out$x
  tab <- arrow::as_arrow_table(mizu_as_arrow(out))
  base <- rc_of(v)
  res <- parallel::mcparallel(
    {
      # the inherited export is unknown here: its columns re-stage locally
      q <- channel_pair()
      back <- prov_recv(q, tab)
      hit <- src %in% col_regions(back)
      same <- identical(back, df)
      rm(tab, back)
      invisible(gc()) # the inherited holder's release: no unref, no unlink
      channel_end(q) # the child exits without finalizers
      c(hit, same)
    },
    silent = TRUE
  )
  expect_identical(parallel::mccollect(res)[[1L]], c(FALSE, TRUE))
  expect_identical(rc_of(v), base)
  back <- prov_back(p, tab)
  expect_identical(col_regions(back), rep(src, 3L))
})

test_that("a pool result re-sends borrowed columns by reference", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  df <- prov_frame()
  t <- mizu_submit(
    p$ctrl,
    arrow::as_arrow_table(mizu_as_arrow(d))$AddColumn(
      0L,
      arrow::field("n", arrow::int32()),
      arrow::chunked_array(seq_len(nrow(d)))
    ),
    d = arrow::arrow_table(df)
  )
  pool_step(p)
  gc() # the worker's frame, consumer and stream are gone before the collect
  out <- mizu_collect(t, 5)
  regions <- col_regions(out)
  # n is the result frame's own leaf, the rest the submitted frame leaf's
  expect_identical(regions[1L], view_name(out))
  expect_identical(length(unique(regions[-1L])), 1L)
  expect_false(regions[2L] == regions[1L])
  expect_identical(out, cbind(n = seq_len(nrow(df)), df))
})

test_that("a pool result past the gate stages as one frame region", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  m <- arrow_matrix()
  t <- mizu_submit(p$ctrl, arrow::arrow_table(w), w = m$want)
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_true(is_view(out))
  expect_true(is_view(out$f64))
  expect_identical(out, m$want)
  back <- as.data.frame(arrow::as_arrow_table(mizu_as_arrow(out)))
  # u8 (raw) reads back as integer on the Arrow side, as over channels
  expect_identical(back[names(back) != "u8"], m$want[names(m$want) != "u8"])
  expect_identical(back$u8, as.integer(m$want$u8))
})

test_that("a below-gate pool result crosses as a data.frame", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  df <- data.frame(a = 1:3, b = c("x", "y", NA))
  t <- mizu_submit(p$ctrl, arrow::arrow_table(df), df = df)
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_identical(out, df)
  expect_false(is_view(out$a))
  # a result stream past the result-slot budget spills SHM_RAW
  big <- data.frame(s = paste(rep("b", 2000), collapse = ""), x = 2.5)
  t2 <- mizu_submit(p$ctrl, arrow::arrow_table(big), big = big)
  pool_step(p)
  expect_identical(mizu_collect(t2, 5), big)
})

test_that("a non-struct nanoarrow payload re-enters the pool tiers", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  t <- mizu_submit(
    p$ctrl,
    identity(nanoarrow::as_nanoarrow_array(c(1L, NA, 3L)))
  )
  pool_step(p)
  expect_identical(mizu_collect(t, 5), c(1L, NA, 3L))
  t <- mizu_submit(
    p$ctrl,
    identity(x),
    x = nanoarrow::as_nanoarrow_array_stream(
      nanoarrow::as_nanoarrow_array(c("a", NA, "z"))
    )
  )
  pool_step(p)
  expect_identical(mizu_collect(t, 5), c("a", NA, "z"))
})

test_that("a table spliced as the task expression round-trips by reference", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  m <- arrow_matrix()
  t <- do.call(mizu_submit, list(p$ctrl, m$tab))
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_true(is_view(out))
  expect_identical(out, m$want)
  expect_all_true(refheld(out))
})

test_that("a nested table arg crosses as a frame leaf; a second is pre-encoded", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair(slot_size = 1024L)
  on.exit(pool_end(p))
  m <- arrow_matrix()
  small <- data.frame(a = 1:3, b = c("x", "y", NA))
  t <- mizu_submit(
    p$ctrl,
    list(
      .Call(mizu:::mizu_zc_view_check, a),
      .Call(mizu:::mizu_zc_view_check, b),
      a,
      b
    ),
    a = m$tab,
    b = arrow::arrow_table(small)
  )
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_true(out[[1L]])
  expect_false(out[[2L]])
  expect_true(is_view(out[[3L]]))
  expect_identical(out[[3L]], m$want)
  expect_identical(out[[4L]], small)
})

test_that("a converting table's lazy list-column elements cross by value", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  big <- data.frame(v = runif(6000))
  # the frame takes a; b converts: the conversion's lazy string column
  # materializes at the bail, the list column's elements cross by value
  t <- mizu_submit(
    p$ctrl,
    list(a, b),
    a = arrow::arrow_table(big),
    b = arrow::arrow_table(
      s = c("x", "y", NA),
      x = arrow::Array$create(list(1:2, 3L, 4:6))
    )
  )
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_true(is_view(out[[1L]]))
  expect_identical(out[[2L]][["s"]], c("x", "y", NA))
  expect_identical(as.list(out[[2L]][["x"]]), list(1:2, 3L, 4:6))
})

test_that("a RecordBatchReader nested as an arg crosses as a frame leaf", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  df <- data.frame(
    x = as.double(seq_len(6000)),
    s = rep(c("a", "b", NA), length.out = 6000)
  )
  rbs <- lapply(0:3, function(k) {
    arrow::record_batch(df[(k * 1500 + 1):((k + 1) * 1500), ])
  })
  rdr <- do.call(arrow::RecordBatchReader$create, rbs)
  t <- mizu_submit(
    p$ctrl,
    list(.Call(mizu:::mizu_zc_view_check, a), a),
    a = rdr
  )
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_true(out[[1L]])
  expect_identical(out[[2L]], df)
  # the pull materializes the reader at send: nothing left to read
  expect_null(rdr$read_next_batch())
})

test_that("an over-budget stream writes the table directly by value", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  m <- arrow_matrix()
  # past the slot's inline budget but below the zc floor, so the payload
  # reaches the codec tier (a bigger vector stages SHM_VEC ahead of it)
  v <- runif(200)
  b <- arrow::arrow_table(
    x = arrow::Array$create(list(1:2, 3L, 4:6)),
    o = ordered(c("a", "b", "a"), levels = c("a", "b"))
  )
  t <- mizu_submit(
    p$ctrl,
    list(.Call(mizu:::mizu_zc_view_check, a), a, b, v),
    a = m$tab,
    b = b,
    v = v
  )
  pool_step(p)
  out <- mizu_collect(t, 5)
  expect_false(out[[1L]])
  expect_identical(out[[2L]], m$want)
  expect_identical(as.list(out[[3L]]$x), list(1:2, 3L, 4:6))
  expect_identical(out[[3L]]$o, ordered(c("a", "b", "a"), levels = c("a", "b")))
  expect_identical(out[[4L]], v)
})

test_that("a nested table crosses a channel as a frame leaf", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  m <- arrow_matrix()
  mizu_send(p$host, list(m$tab, 1L))
  out <- mizu_recv(p$peer, 5)
  expect_true(is_view(out[[1L]]))
  expect_identical(out[[1L]], m$want)
  expect_identical(out[[2L]], 1L)
})

test_that("a table in a nested pairlist crosses", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  m <- arrow_matrix()
  for (pad in list(1, runif(1e5))) {
    mizu_send(p$host, list(pairlist(m$tab), pad))
    out <- mizu_recv(p$peer, 5)
    expect_identical(out[[1L]][[1L]], m$want)
    expect_equal(out[[2L]], pad)
  }
})

test_that("a refused list leaves its reader unread", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  fp <- foreign_pair()
  on.exit(channel_end(fp), add = TRUE)
  df <- data.frame(x = 1:3)
  rdr <- arrow::RecordBatchReader$create(arrow::record_batch(df))
  bad <- list2env(list(tab = arrow::arrow_table(df)), parent = baseenv())
  class <- "mizu_error_not_portable"
  expect_error(mizu_send(p$host, list(rdr, bad)), class = class)
  expect_error(mizu_send(p$host, list(rdr, runif(1e5), bad)), class = class)
  expect_error(mizu_send(fp$host, list(rdr, runif(1e5))), class = class)
  expect_identical(
    nanoarrow::convert_array_stream(nanoarrow::as_nanoarrow_array_stream(rdr)),
    df
  )
})

test_that("conversion counts fire at a pool publish after the write half", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  iv <- rep(1, 6000)
  iv[2] <- -2147483648
  iv[3] <- NA_real_
  expr <- quote(arrow::arrow_table(
    i = arrow::Array$create(iv, type = arrow::int32()),
    p = runif(6000)
  ))
  t <- do.call(mizu_submit, list(p$ctrl, expr, iv = iv))
  ws <- grab_warnings(pool_step(p))
  expect_match(ws, "-2147483648 read as NA_integer_", all = FALSE)
  out <- mizu_collect(t, 5)
  expect_true(is_view(out))
  expect_identical(out$i[1:3], c(1L, NA_integer_, NA_integer_))
})

test_that("a table crosses beside values the codec declines", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  pp <- pool_pair()
  on.exit(pool_end(pp), add = TRUE)
  small <- data.frame(a = 1:3, b = c("x", NA, "z"))
  big <- data.frame(a = runif(6000), b = rep(c("x", NA), 3000))
  siblings <- list(
    vector = runif(1e5),
    altrep = 1:10,
    environment = list2env(list(k = 1), parent = baseenv()),
    closure = local(function() k, list2env(list(k = 1), parent = baseenv()))
  )
  for (df in list(small, big)) {
    tab <- arrow::arrow_table(df)
    for (id in names(siblings)) {
      x <- list(tab = tab, sib = siblings[[id]], deep = list(tab))
      mizu_send(p$host, x)
      t <- mizu_submit(pp$ctrl, list(x$tab, x$sib, x$deep), x = x)
      pool_step(pp)
      for (out in list(mizu_recv(p$peer, 5), mizu_collect(t, 5))) {
        expect_identical(out[[1L]], df, info = id)
        expect_equal(out[[2L]], siblings[[id]], info = id)
        expect_identical(out[[3L]], list(df), info = id)
      }
    }
  }
})

test_that("a table crosses beside a tensor", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(a = 1:3, b = c("x", NA, "z"))
  x <- tensor_make(tensor_f32(4))
  for (v in list(
    list(x, arrow::arrow_table(df)),
    list(x, arrow::arrow_table(df), runif(1e5))
  )) {
    mizu_send(p$host, v)
    out <- mizu_recv(p$peer, 5)
    expect_identical(tensor_bytes(out[[1L]]), tensor_bytes(x))
    expect_identical(out[[2L]], df)
  }
})

test_that("two large tables share one region with their list", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  a <- data.frame(x = runif(6000), s = rep(c("a", "b", NA), 2000))
  b <- data.frame(y = seq_len(9000L))
  mizu_send(p$host, list(arrow::arrow_table(a), arrow::arrow_table(b), 1:10))
  out <- mizu_recv(p$peer, 5)
  expect_all_true(vapply(out[1:2], is_view, NA))
  expect_identical(
    sub("\\[.*", "", c(view_name(out[[1L]]), view_name(out[[2L]]))),
    rep(view_name(out), 2L)
  )
  expect_identical(out, list(a, b, 1:10))
  # the received list goes back by reference
  mizu_send(p$host, out)
  expect_identical(mizu_recv(p$peer, 5), list(a, b, 1:10))
})

test_that("a reader beside a codec-declined value is read once", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(x = runif(4000))
  half <- arrow::record_batch(df[1:2000, , drop = FALSE])
  rest <- arrow::record_batch(df[2001:4000, , drop = FALSE])
  rdr <- arrow::RecordBatchReader$create(half, rest)
  mizu_send(p$host, list(rdr, 1:10, rdr))
  expect_identical(mizu_recv(p$peer, 5), list(df, 1:10, df))
  expect_null(rdr$read_next_batch())
})

test_that("unframeable Arrow data in a layout crosses as its value", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(a = 1:3)
  env <- list2env(list(k = 1), parent = baseenv())
  dates <- as.Date("2026-01-01") + 0:1
  mizu_send(
    p$host,
    list(
      structure(list(1), note = "n"),
      arrow::arrow_table(
        d = arrow::Array$create(c(1.25, NA), type = arrow::decimal(5, 2)),
        s = c("x", NA)
      ),
      env,
      arrow::arrow_table(df),
      nanoarrow::as_nanoarrow_array(c("a", NA)),
      nanoarrow::as_nanoarrow_array(dates, schema = nanoarrow::na_date64()),
      structure(list(env), note = "m")
    )
  )
  out <- mizu_recv(p$peer, 5)
  expect_identical(out[[1L]], structure(list(1), note = "n"))
  expect_identical(out[[2L]], data.frame(d = c(1.25, NA), s = c("x", NA)))
  expect_identical(out[[4L]], df)
  expect_identical(out[[5L]], c("a", NA))
  expect_identical(out[[6L]], dates)
  expect_identical(out[[7L]][[1L]], out[[3L]])
})

test_that("a pull failure inside a list leaves the channel usable", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  bad <- nanoarrow::as_nanoarrow_array_stream(data.frame(a = 1:3))
  nanoarrow::nanoarrow_pointer_release(bad)
  good <- nanoarrow::as_nanoarrow_array(data.frame(a = 1:3))
  expect_error(mizu_send(p$host, list(good, bad, 1:10)))
  mizu_send(p$host, list(good, 1:10))
  expect_identical(mizu_recv(p$peer, 5), list(data.frame(a = 1:3), 1:10))
})

test_that("a table that R would serialize is an error, not a null pointer", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  pp <- pool_pair()
  on.exit(pool_end(pp), add = TRUE)
  tab <- arrow::arrow_table(a = 1:3)
  holder <- function(...) list2env(list(...), parent = baseenv())
  refused <- function(x, id) {
    class <- "mizu_error_not_portable"
    expect_error(mizu_send(p$host, x), class = class, info = id)
    expect_error(mizu_submit(pp$ctrl, x, x = x), class = class, info = id)
  }
  holders <- list(
    environment = holder(x = tab),
    closure = local(function() 1, holder(x = tab)),
    attribute = structure(list(1:10), a = tab)
  )
  for (id in names(holders)) {
    refused(holders[[id]], id)
    refused(list(holders[[id]], runif(1e5)), id)
    refused(list(holders[[id]], tab), id)
  }
  expect_snapshot(mizu_send(p$host, holders$environment), error = TRUE)
  mizu_send(p$host, list(tab, "next"))
  expect_identical(mizu_recv(p$peer, 5), list(data.frame(a = 1:3), "next"))
})

test_that("every Arrow class that R cannot serialize is refused", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  tab <- arrow::arrow_table(a = 1:3)
  for (x in list(
    arrow::record_batch(a = 1:3),
    arrow::as_record_batch_reader(tab),
    nanoarrow::as_nanoarrow_array(1:3),
    nanoarrow::as_nanoarrow_array_stream(data.frame(a = 1:3))
  )) {
    expect_error(
      mizu_send(p$host, list2env(list(a = x), parent = baseenv())),
      class = "mizu_error_not_portable"
    )
  }
  # a type keeps R's own serialization
  mizu_send(p$host, list(arrow::int32(), 1:10))
  expect_identical(mizu_recv(p$peer, 5)[[2L]], 1:10)
})

test_that("a nested table at or under the gate crosses by value", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("bit64")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(a = 1:3, b = bit64::as.integer64(c(4, 5, NA)))
  mizu_send(p$host, list(arrow::arrow_table(df), "x"))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out, list(df, "x"))
  expect_false(is_view(out[[1L]]))
})

test_that("a nested below-gate table crosses as a pre-encoded value", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  i <- c(0L, 1L, 255L)
  tab <- arrow::arrow_table(
    u8 = arrow::Array$create(i)$cast(arrow::uint8()),
    s = paste(rep("a", 6000L), collapse = "")
  )
  mizu_send(p$host, list(tab, "x"))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out[[1L]]$u8, as.raw(i))
  expect_false(is_view(out[[1L]]))
  expect_identical(out[[2L]], "x")
})

test_that("a duplicated pre-encoded table warns once", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  tab <- arrow::arrow_table(
    i = arrow::Array$create(
      c(-2147483648, 1),
      type = arrow::int32()
    )
  )
  df <- data.frame(i = c(NA, 1L))
  # the codec, then the layout
  for (sib in list("x", 1:10)) {
    ws <- grab_warnings(mizu_send(p$host, list(tab, tab, sib)))
    expect_length(ws, 1L)
    expect_match(ws, "-2147483648 read as NA_integer_")
    expect_identical(mizu_recv(p$peer, 5), list(df, df, sib))
  }
})

test_that("a table occurring twice dedupes to one frame leaf", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  m <- arrow_matrix()
  mizu_send(p$host, list(m$tab, m$tab))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out[[1L]], m$want)
  expect_identical(out[[2L]], m$want)
})

test_that("a table past the codec depth bound takes the layout", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  bound <- test_constants[["MIZU_CODEC_MAXDEPTH"]]
  df <- data.frame(x = 1:3)
  big <- data.frame(b = runif(6000))
  # at the bound the leaf fits the codec, but the decimal table's converted
  # columns do not: the layout then takes over what the codec has pulled
  for (depth in c(bound - 1L, bound, bound + 1L)) {
    rdr <- arrow::RecordBatchReader$create(arrow::record_batch(df))
    x <- list(
      rdr,
      arrow::arrow_table(big),
      arrow::arrow_table(
        d = arrow::Array$create(1.25)$cast(arrow::decimal(5, 2))
      )
    )
    for (i in seq_len(depth - 1L)) {
      x <- list(x)
    }
    mizu_send(p$host, x)
    out <- mizu_recv(p$peer, 5)
    for (i in seq_len(depth - 1L)) {
      out <- out[[1L]]
    }
    expect_identical(out, list(df, big, data.frame(d = 1.25)))
  }
})

test_that("a frame declined at the stage writes Arrow values directly", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair(ident = r_ident()) # an R peer with no capabilities
  on.exit(channel_end(p))
  df <- data.frame(
    x = runif(6000),
    s = rep(c("alpha", "beta", NA), length.out = 6000)
  )
  mizu_send(p$host, nanoarrow::as_nanoarrow_array_stream(df))
  out <- mizu_recv(p$peer, 5)
  expect_identical(out[], df)
  expect_false(is_view(out$x))
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("a stage-declined uint8 column keeps the direct Arrow landing", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair(ident = r_ident()) # an R peer with no capabilities
  on.exit(channel_end(p))
  i <- rep(c(0L, 1L, 255L), length.out = 6000L)
  tab <- arrow::arrow_table(
    u8 = arrow::Array$create(i)$cast(arrow::uint8()),
    x = runif(6000L)
  )
  mizu_send(p$host, tab)
  out <- mizu_recv(p$peer, 5)
  expect_identical(out$u8, as.raw(i))
  expect_identical(out$x, as.data.frame(tab)$x)
})

test_that("a stage-declined frame crosses without views", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair(ident = r_ident()) # an R peer with no capabilities
  on.exit(channel_end(p))
  df <- data.frame(
    s = rep(c("alpha", "beta", NA), length.out = 6000),
    x = runif(6000)
  )
  mizu_send(p$host, arrow::arrow_table(df))
  expect_identical(mizu_recv(p$peer, 5)[], df)
})

test_that("a released stream raises the pull failure", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  st <- nanoarrow::as_nanoarrow_array_stream(data.frame(x = 1:3))
  st$release()
  expect_error(mizu_send(p$host, st), "the Arrow stream failed")
})

test_that("a map output view exports zero-copy", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  p <- pool_pair()
  on.exit(pool_end(p))
  x <- as.double(1:200)
  vd <- map_view(p, x, function(i) i / 4, numeric(1))
  vi <- map_view(
    p,
    x,
    function(i) if (i %in% c(1, 2, 8, 9, 200)) NA else as.integer(i),
    1L
  )
  vl <- map_view(
    p,
    x,
    function(i) {
      bit64::as.integer64(if (i %in% c(1, 8, 9, 200)) NA else i)
    },
    bit64::integer64(1)
  )
  vr <- map_view(p, x, function(i) as.raw(i), raw(1))
  views <- list(vd, vi, vl, vr)
  kinds <- arrow_kinds("double", "int32", "int64", "raw")
  for (k in 1:4) {
    expect_identical(arrow_export(views[k], bare = TRUE)$kinds, kinds[k])
    expect_identical(arrow_export(data.frame(v = views[[k]]))$kinds, kinds[k])
  }
  expect_identical(
    arrow_read(mizu_as_arrow(vd)),
    list(format = "g", length = 200L, nulls = 0L, value = x / 4)
  )
  want <- 1:200
  want[c(1L, 2L, 8L, 9L, 200L)] <- NA
  got <- arrow_read(mizu_as_arrow(vi))
  expect_identical(got[c("format", "nulls")], list(format = "i", nulls = 5L))
  expect_identical(got$value, want)
  want64 <- x
  want64[c(1L, 8L, 9L, 200L)] <- NA
  expect_identical(
    arrow_read(mizu_as_arrow(vl))[c("format", "nulls", "value")],
    list(format = "l", nulls = 4L, value = want64)
  )
  st <- mizu_as_arrow(vr)
  expect_identical(st$get_schema()$format, "C")
  arr <- st$get_next()
  expect_identical(arr$null_count, 0L)
  expect_identical(buffer_addrs(list(children = list(arr)))[[1L]][[1L]], "0")
  expect_identical(nanoarrow::convert_array(arr), 1:200)
  expect_identical(
    nanoarrow::convert_array_stream(mizu_as_arrow(data.frame(v = vd))),
    data.frame(v = x / 4)
  )
})

test_that("a named or matrix map output borrows in the bare form, flat", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  p <- pool_pair()
  on.exit(pool_end(p))
  x <- c(a = 1, b = 2, c = 3)
  vn <- map_view(p, x, function(i) i * 2, numeric(1))
  vl <- map_view(
    p,
    x,
    function(i) bit64::as.integer64(i),
    bit64::integer64(1)
  )
  expect_named(vn, names(x))
  expect_identical(
    arrow_export(list(vn), bare = TRUE)$kinds,
    arrow_kinds("double")
  )
  expect_identical(
    arrow_export(list(vl), bare = TRUE)$kinds,
    arrow_kinds("int64")
  )
  expect_identical(arrow_read(mizu_as_arrow(vn))$value, c(2, 4, 6))
  expect_identical(arrow_read(mizu_as_arrow(vl))$value, c(1, 2, 3))
  # as a column the names move to the row names and R wraps the view
  expect_identical(
    arrow_export(data.frame(v = vn))$kinds,
    arrow_kinds("double_copy")
  )
  # a length-m template: n * m elements in column-major order
  vm <- map_view(p, x, function(i) c(i, -i), numeric(2))
  vi <- map_view(p, x, function(i) c(NA, as.integer(i)), integer(2))
  expect_identical(dim(vm), c(2L, 3L))
  expect_identical(
    arrow_export(list(vm), bare = TRUE)$kinds,
    arrow_kinds("double")
  )
  expect_identical(
    arrow_export(list(vi), bare = TRUE)$kinds,
    arrow_kinds("int32")
  )
  flat <- list(
    format = "g",
    length = 6L,
    nulls = 0L,
    value = c(1, -1, 2, -2, 3, -3)
  )
  expect_identical(arrow_read(mizu_as_arrow(vm)), flat)
  # the same plain matrix: one schema whatever the materialization history
  pm <- matrix(flat$value, 2L, dimnames = list(NULL, names(x)))
  expect_identical(
    arrow_export(list(pm), bare = TRUE)$kinds,
    arrow_kinds("double_copy")
  )
  expect_identical(arrow_read(mizu_as_arrow(pm)), flat)
  flat <- list(
    format = "i",
    length = 6L,
    nulls = 3L,
    value = c(NA, 1L, NA, 2L, NA, 3L)
  )
  expect_identical(arrow_read(mizu_as_arrow(vi)), flat)
  expect_identical(arrow_read(mizu_as_arrow(matrix(flat$value, 2L))), flat)
})

test_that("the copy-path map output types convert or decline", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  vb <- map_view(p, 1:6, function(i) if (i == 3L) NA else i > 4L, NA)
  expect_identical(
    arrow_export(list(vb), bare = TRUE)$kinds,
    arrow_kinds("copy")
  )
  expect_identical(
    arrow_read(mizu_as_arrow(vb)),
    list(
      format = "b",
      length = 6L,
      nulls = 1L,
      value = c(FALSE, FALSE, NA, FALSE, TRUE, TRUE)
    )
  )
  vc <- map_view(p, 1:6, function(i) complex(1, i, 1), complex(1))
  expect_error(mizu_as_arrow(vc), "the vector has no Arrow conversion")
  f <- factor(c("lo", "hi", "lo"), levels = c("lo", "hi"), ordered = TRUE)
  sch <- mizu_as_arrow(f)$get_schema()
  expect_identical(bitwAnd(sch$flags, 1L), 1L)
  expect_identical(sch$dictionary$format, "u")
  # outside the bare form's attribute gate: the nanoarrow conversion
  expect_identical(
    mizu_as_arrow(as.Date("2024-01-01"))$get_schema()$format,
    "tdD"
  )
  expect_identical(
    arrow_read(mizu_as_arrow(structure(NaN, unit = "m")))$nulls,
    1L
  )
})

test_that("a double keeps NaN as a value on the borrow and the copy", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  f <- function(i) {
    if (i == 2) {
      NaN
    } else if (i == 3) {
      NA_real_
    } else {
      i
    }
  }
  v <- map_view(p, as.double(1:5), f, numeric(1))
  want <- list(
    format = "g",
    length = 5L,
    nulls = 1L,
    value = c(1, NaN, NA, 4, 5)
  )
  expect_identical(arrow_read(mizu_as_arrow(v)), want)
  expect_identical(arrow_read(mizu_as_arrow(v)), want) # no stale clean memo
  expect_identical(arrow_read(mizu_as_arrow(want$value)), want)
  boundary <- c(NA_real_, NaN, 1:5, NA_real_, NA_real_, NaN, 11:20, NA_real_)
  expect_identical(
    arrow_read(mizu_as_arrow(boundary)),
    list(format = "g", length = 21L, nulls = 4L, value = boundary)
  )
  back <- nanoarrow::convert_array_stream(
    mizu_as_arrow(data.frame(v = want$value))
  )
  expect_identical(back$v, want$value)
  expect_identical(
    arrow_read(mizu_as_arrow(numeric()))[c("format", "length")],
    list(format = "g", length = 0L)
  )
})

test_that("an export outlives its map view and a prepared re-run", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- pool_pair()
  on.exit(pool_end(p))
  pm <- mizu_map_prepare(
    p[["ctrl"]],
    1:100,
    function(i) i * 2.5,
    .template = numeric(1)
  )
  st <- pm[["st"]]
  mizu:::map_rearm(p[["ctrl"]], st, NULL)
  pm[["st"]] <- NULL
  mizu:::map_submit(p[["ctrl"]], st)
  while (pool_step(p) == 1L) {
    NULL
  }
  v <- mizu:::map_collect(st, mizu:::mono_time() + 30, "view")
  out <- mizu_as_arrow(v)
  st2 <- mizu:::map_stage(
    p[["ctrl"]],
    pm[["x"]],
    local(function(i) i * 100, baseenv()), # `out` cannot be serialized
    pm[["dots"]],
    pm[["template"]],
    pm[["chunks"]]
  )
  mizu:::map_submit(p[["ctrl"]], st2)
  while (pool_step(p) == 1L) {
    NULL
  }
  v2 <- mizu:::map_collect(st2, mizu:::mono_time() + 30, "view")
  rm(v, st, pm)
  invisible(gc())
  invisible(gc())
  expect_identical(arrow_read(out)$value, 1:100 * 2.5)
  expect_identical(as.numeric(v2), 1:100 * 100)
})

test_that("a received bare vector view borrows in the bare form", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- runif(40000)
  x[7L] <- NA
  v <- prov_recv(p, x)
  expect_identical(
    arrow_export(list(v), bare = TRUE)$kinds,
    arrow_kinds("double")
  )
  got <- arrow_read(mizu_as_arrow(v))
  expect_identical(got$nulls, 1L)
  expect_identical(got$value, x)
  r <- as.raw(rep(0:255, 2000L))
  rv <- prov_recv(p, r)
  expect_identical(arrow_export(data.frame(r = rv))$kinds, arrow_kinds("raw"))
  expect_identical(
    arrow_read(mizu_as_arrow(rv))[c("format", "nulls", "value")],
    list(format = "C", nulls = 0L, value = as.integer(r))
  )
  # the same raw vector off the copy path: one schema
  expect_identical(
    arrow_export(list(r), bare = TRUE)$kinds,
    arrow_kinds("copy")
  )
  expect_identical(mizu_as_arrow(r)$get_schema()$format, "C")
})

test_that("a character vector exports as large_string on every path", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  s <- rep(c("alpha", NA, "héllo"), 20000L)
  v <- prov_recv(p, s)
  expect_identical(
    arrow_export(list(v), bare = TRUE)$kinds,
    arrow_kinds("string")
  )
  for (col in list(v, s)) {
    got <- arrow_read(mizu_as_arrow(col))
    expect_identical(got$format, "U")
    expect_identical(got$value, s)
    sch <- mizu_as_arrow(data.frame(s = col))$get_schema()
    expect_identical(sch$children$s$format, "U")
  }
  sch <- mizu_as_arrow(data.frame(f = factor(s)))$get_schema()
  expect_identical(sch$children$f$dictionary$format, "u")
})

test_that("a map view column re-sends by value beside a remote leaf", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  q <- pool_pair()
  on.exit(pool_end(q), add = TRUE)
  a <- runif(20000)
  ya <- prov_recv(p, list(a))
  m <- map_view(q, a, function(i) i + 1, numeric(1))
  d <- data.frame(a = ya[[1L]], m = m)
  expect_identical(arrow_export(d)$kinds, arrow_kinds("double", "double"))
  back <- prov_back(p, arrow::as_arrow_table(mizu_as_arrow(d)))
  expect_identical(col_regions(back), c(view_name(ya), view_name(back)))
  expect_identical(back, data.frame(a = a, m = a + 1))
})

test_that("the export call validates its arguments", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  arr <- nanoarrow::nanoarrow_allocate_array()
  expect_error(
    .Call(mizu:::mizu_arrow_export, 1:3, list(arr), FALSE),
    "corrupt arrow export call"
  )
  expect_error(
    .Call(mizu:::mizu_arrow_export, data.frame(a = 1), list(arr, arr), FALSE),
    "corrupt arrow export call"
  )
})

test_that("a cleared array extptr fails the export pre-fill", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, runif(40000))
  v <- mizu_recv(p$peer, 5)
  base <- rc_of(v)[1L]
  dud <- unserialize(serialize(nanoarrow::nanoarrow_allocate_array(), NULL))
  expect_error(
    .Call(mizu:::mizu_arrow_export, data.frame(x = v), list(dud), FALSE),
    "corrupt arrow export call"
  )
  expect_identical(rc_of(v)[1L], base)
})

test_that("the export borrows fixed-width views across the NA forms", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # sentinel-derived bitmap: the NAs scanned off the data
  x <- c(runif(39999), NA_real_)
  mizu_send(p$host, x)
  vx <- mizu_recv(p$peer, 5)
  ex <- arrow_export(data.frame(x = vx))
  expect_true(ex$kinds[[1L]] != arrow_kinds("copy"))
  expect_identical(array_value(ex$arrays[[1L]], nanoarrow::na_double()), x)
  # no NAs: the scan allocates no bitmap
  y <- runif(40000)
  mizu_send(p$host, y)
  vy <- mizu_recv(p$peer, 5)
  ey <- arrow_export(data.frame(y = vy))
  expect_true(ey$kinds[[1L]] != arrow_kinds("copy"))
  expect_identical(array_value(ey$arrays[[1L]], nanoarrow::na_double()), y)
})

test_that("a frame column's export borrows its tail bitmap verbatim", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  df <- data.frame(x = runif(6000))
  df$x[[13]] <- NA
  mizu_send(p$host, nanoarrow::as_nanoarrow_array_stream(df))
  vf <- mizu_recv(p$peer, 5)
  ef <- arrow_export(vf)
  expect_true(ef$kinds[[1L]] != arrow_kinds("copy"))
  expect_identical(array_value(ef$arrays[[1L]], nanoarrow::na_double()), df$x)
})

test_that("the string borrow gates on the wire encodings", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # latin1 marks cross same-language but decline the Arrow borrow
  s <- iconv(
    rep(c("héllo", "wörld"), length.out = 70000),
    from = "UTF-8",
    to = "latin1"
  )
  mizu_send(p$host, s)
  v <- mizu_recv(p$peer, 5)
  expect_true(is_view(v))
  expect_identical(
    arrow_export(data.frame(s = v))$kinds[[1L]],
    arrow_kinds("copy")
  )
  # a native mark failing UTF-8 validation declines likewise
  mizu_send(p$host, rep(rawToChar(as.raw(c(0x41, 0x80))), 70000))
  v2 <- mizu_recv(p$peer, 5)
  expect_true(is_view(v2))
  expect_identical(
    arrow_export(data.frame(s = v2))$kinds[[1L]],
    arrow_kinds("copy")
  )
})

test_that("a view nested past the path cap takes the copy path", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  x <- c(runif(40000), NaN)
  mizu_send(p$host, Reduce(function(v, i) list(v), 1:65, x))
  v <- Reduce(function(v, i) v[[1L]], 1:65, mizu_recv(p$peer, 5))
  expect_true(is_view(v))
  expect_identical(
    arrow_export(list(v), bare = TRUE)$kinds,
    arrow_kinds("double_copy")
  )
  expect_identical(
    arrow_read(mizu_as_arrow(v))[c("nulls", "value")],
    list(nulls = 0L, value = x)
  )
})

test_that("a list-view column takes the copy path", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, list(runif(30000), runif(30000), runif(30000)))
  lv <- mizu_recv(p$peer, 5)
  expect_true(is_view(lv))
  df <- data.frame(a = 1:3)
  df$b <- lv
  expect_identical(arrow_export(df)$kinds[[2L]], arrow_kinds("copy"))
})

test_that("an export still borrows after its producer exits", {
  skip_on_os("windows") # kernel objects have no unlink step to observe
  skip_if_not_installed("nanoarrow")
  skip_if_no_child_mizu()
  ch <- mizu_channel(quote({
    set.seed(42)
    mizu_send(ch, runif(40000))
    set.seed(43)
    mizu_send(ch, data.frame(b = runif(40000)))
    # hold until the host has both views — exiting earlier unlinks the
    # regions ahead of a slow host's recv (valgrind CI gate)
    mizu_recv(ch, 30)
  }))
  on.exit(mizu_close(ch))
  v1 <- mizu_recv(ch, 30)
  frame <- mizu_recv(ch, 30)
  v2 <- frame$b
  expect_true(is_view(v1))
  mizu_send(ch, NULL)
  # the peer quits after its sends; its region names unlink at exit
  expect_true(wait_until(
    inherits(
      tryCatch(
        .Call(
          mizu:::mizu_region_open,
          view_name(frame),
          FALSE
        ),
        error = function(e) e
      ),
      "error"
    )
  ))
  df <- data.frame(a = v1, b = v2)
  ex <- arrow_export(df)
  expect_identical(ex$kinds, arrow_kinds("double", "double"))
  set.seed(42)
  a <- runif(40000)
  set.seed(43)
  b <- runif(40000)
  skip_if_not_installed("arrow")
  tab <- arrow::as_arrow_table(mizu_as_arrow(frame))
  rm(df, v1, v2, frame)
  gc_cascade()
  dbl <- nanoarrow::na_double()
  expect_identical(array_value(ex$arrays[[1L]], dbl), a)
  expect_identical(array_value(ex$arrays[[2L]], dbl), b)
  # no peer can open the region by name now, so the column crosses by value
  p <- channel_pair()
  on.exit(channel_end(p), add = TRUE)
  expect_identical(prov_back(p, tab)$b[], b)
})

test_that("arrow_ptype keeps dictionary and int64 column forms", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  sch <- nanoarrow::infer_nanoarrow_schema(
    data.frame(f = factor("a"), i = bit64::as.integer64(1))
  )
  expect_identical(mizu:::arrow_ptype(sch, TRUE)[[1L]], factor())
  expect_identical(
    mizu:::arrow_ptype(sch, FALSE)[[2L]],
    bit64::integer64()
  )
})

test_that("a clean large_string column crosses past the gate", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  x <- paste0("s", seq_len(6000))
  tab <- arrow::arrow_table(
    l = arrow::Array$create(x)$cast(arrow::large_utf8())
  )
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, tab)
  expect_identical(mizu_recv(p$peer, 5), data.frame(l = x))
})

test_that("a clean bool column crosses past the gate", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  x <- rep(c(TRUE, FALSE), 2500)
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(b = x))
  expect_identical(mizu_recv(p$peer, 5), data.frame(b = x))
})

test_that("a column with a run of 64+ nulls crosses", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  x <- rep(c(2.5, rep(NA_real_, 65)), 80)
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(x = x))
  expect_identical(mizu_recv(p$peer, 5), data.frame(x = x))
})

test_that("a sliced table crosses with its column offsets", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  df <- data.frame(
    x = c(1.5, rep(c(2.5, NA), 4000)),
    s = c("skip", rep(c("a", "b", NA), length.out = 8000))
  )
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(df)$Slice(1))
  expect_identical(
    mizu_recv(p$peer, 5),
    data.frame(x = df$x[-1L], s = df$s[-1L])
  )
})

test_that("a factor with a single level crosses", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  f <- factor(rep("a", 8000), levels = "a")
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, arrow::arrow_table(f = f))
  expect_identical(mizu_recv(p$peer, 5), data.frame(f = f))
})

test_that("dictionary index widths round-trip", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  f <- factor(rep(c("a", "b", NA), 3000), levels = c("a", "b"))
  p <- channel_pair()
  on.exit(channel_end(p))
  for (ty in list(
    arrow::int8(),
    arrow::uint8(),
    arrow::int16(),
    arrow::uint16(),
    arrow::uint32(),
    arrow::int64(),
    arrow::uint64()
  )) {
    da <- arrow::Array$create(f)$cast(
      arrow::dictionary(index_type = ty, value_type = arrow::utf8())
    )
    mizu_send(p$host, arrow::arrow_table(v = da))
    expect_identical(mizu_recv(p$peer, 5), data.frame(v = f))
  }
})

test_that("dictionary declines name the reason", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  iv <- arrow::arrow_table(
    v = arrow::DictionaryArray$create(rep(c(0L, 1L), 4000), c(10L, 20L))
  )
  expect_snapshot(mizu_send(p$host, iv), error = TRUE)
  nl <- arrow::arrow_table(
    v = arrow::DictionaryArray$create(rep(c(0L, 1L), 4000), c("a", NA))
  )
  expect_snapshot(mizu_send(p$host, nl), error = TRUE)
  rb1 <- arrow::record_batch(
    data.frame(f = factor(rep(c("a", "b"), 2500), levels = c("a", "b")))
  )
  rb2 <- arrow::record_batch(
    data.frame(f = factor(rep(c("c", "d"), 2500), levels = c("c", "d")))
  )
  expect_snapshot(
    mizu_send(p$host, arrow::RecordBatchReader$create(rb1, rb2)),
    error = TRUE
  )
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("a binary column declines", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  sch <- nanoarrow::na_struct(list(v = nanoarrow::na_binary()))
  parent <- nanoarrow::nanoarrow_array_init(sch)
  parent <- nanoarrow::nanoarrow_array_modify(
    parent,
    list(
      children = list(nanoarrow::as_nanoarrow_array(
        rep(list(as.raw(1:9)), 3000),
        nanoarrow::na_binary()
      )),
      length = 3000
    ),
    validate = FALSE
  )
  nanoarrow::nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  s <- nanoarrow::basic_array_stream(
    list(parent),
    schema = sch,
    validate = FALSE
  )
  p <- channel_pair()
  on.exit(channel_end(p))
  expect_snapshot(mizu_send(p$host, s), error = TRUE)
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("a nested table below the gate crosses directly", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  df <- data.frame(s = rep(c("alpha", "beta"), 50), n = runif(100))
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p[["host"]], list(nanoarrow::as_nanoarrow_array_stream(df), 42L))
  expect_identical(mizu_recv(p[["peer"]], 5), list(df, 42L))
})

test_that("a zero-column table declines", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  mk <- function() {
    sch <- nanoarrow::na_struct(list())
    parent <- nanoarrow::nanoarrow_array_init(sch)
    parent <- nanoarrow::nanoarrow_array_modify(
      parent,
      list(length = 5),
      validate = FALSE
    )
    nanoarrow::nanoarrow_array_set_schema(parent, sch, validate = FALSE)
    nanoarrow::basic_array_stream(list(parent), schema = sch, validate = FALSE)
  }
  p <- channel_pair()
  on.exit(channel_end(p))
  expect_error(mizu_send(p$host, mk()), class = "mizu_error_not_portable")
  expect_snapshot(mizu_send(p$host, mk()), error = TRUE)
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("frame schema declines name the reason", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # a timezone name past the frame's budget
  sch <- nanoarrow::na_timestamp("us", timezone = strrep("Z", 100))
  expect_snapshot(
    mizu_send(
      p$host,
      arrow_one_col_stream(sch, nanoarrow::nanoarrow_array_init(sch))
    ),
    error = TRUE
  )
  # a dictionary with a non-integer index
  sch <- nanoarrow::na_dictionary(
    nanoarrow::na_string(),
    nanoarrow::na_date32()
  )
  expect_snapshot(
    mizu_send(
      p$host,
      arrow_one_col_stream(sch, nanoarrow::nanoarrow_array_init(sch))
    ),
    error = TRUE
  )
  # duplicate column names
  sch <- nanoarrow::na_struct(list(
    v = nanoarrow::na_int32(),
    v = nanoarrow::na_int32()
  ))
  a <- nanoarrow::as_nanoarrow_array(1:3, schema = nanoarrow::na_int32())
  parent <- nanoarrow::nanoarrow_array_init(sch)
  parent <- nanoarrow::nanoarrow_array_modify(
    parent,
    list(children = list(a, a), length = 3),
    validate = FALSE
  )
  nanoarrow::nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  expect_snapshot(
    mizu_send(
      p$host,
      nanoarrow::basic_array_stream(
        list(parent),
        schema = sch,
        validate = FALSE
      )
    ),
    error = TRUE
  )
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("frame batch declines name the reason", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # a struct batch with an offset
  sch <- nanoarrow::na_struct(list(v = nanoarrow::na_int32()))
  parent <- nanoarrow::nanoarrow_array_init(sch)
  parent <- nanoarrow::nanoarrow_array_modify(
    parent,
    list(
      children = list(nanoarrow::as_nanoarrow_array(
        1:5,
        schema = nanoarrow::na_int32()
      )),
      length = 4,
      offset = 1
    ),
    validate = FALSE
  )
  nanoarrow::nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  expect_snapshot(
    mizu_send(
      p$host,
      nanoarrow::basic_array_stream(
        list(parent),
        schema = sch,
        validate = FALSE
      )
    ),
    error = TRUE
  )
  # columns differing in length
  sch <- nanoarrow::na_struct(list(
    a = nanoarrow::na_int32(),
    b = nanoarrow::na_int32()
  ))
  parent <- nanoarrow::nanoarrow_array_init(sch)
  parent <- nanoarrow::nanoarrow_array_modify(
    parent,
    list(
      children = list(
        nanoarrow::as_nanoarrow_array(1:5, schema = nanoarrow::na_int32()),
        nanoarrow::as_nanoarrow_array(1:3, schema = nanoarrow::na_int32())
      ),
      length = 5
    ),
    validate = FALSE
  )
  nanoarrow::nanoarrow_array_set_schema(parent, sch, validate = FALSE)
  expect_snapshot(
    mizu_send(
      p$host,
      nanoarrow::basic_array_stream(
        list(parent),
        schema = sch,
        validate = FALSE
      )
    ),
    error = TRUE
  )
  # a null count past the length
  a <- nanoarrow::nanoarrow_array_modify(
    nanoarrow::as_nanoarrow_array(1:5, schema = nanoarrow::na_int32()),
    list(null_count = 10),
    validate = FALSE
  )
  expect_error(
    mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_int32(), a)),
    class = "mizu_error_not_portable"
  )
  # a string column with no data buffer
  s <- nanoarrow::as_nanoarrow_array(
    c("aa", "bb"),
    schema = nanoarrow::na_string()
  )
  s <- nanoarrow::nanoarrow_array_modify(
    s,
    list(buffers = list(NULL, s$buffers[[2L]], NULL)),
    validate = FALSE
  )
  expect_error(
    mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_string(), s)),
    class = "mizu_error_not_portable"
  )
  # a dictionary column with no dictionary
  sch <- nanoarrow::na_dictionary(nanoarrow::na_string(), nanoarrow::na_int32())
  a <- nanoarrow::nanoarrow_array_modify(
    nanoarrow::nanoarrow_array_init(sch),
    list(dictionary = NULL),
    validate = FALSE
  )
  expect_error(
    mizu_send(p$host, arrow_one_col_stream(sch, a)),
    class = "mizu_error_not_portable"
  )
  # malformed string offsets
  s <- nanoarrow::nanoarrow_array_modify(
    nanoarrow::nanoarrow_array_init(nanoarrow::na_string()),
    list(
      buffers = list(
        NULL,
        writeBin(c(0L, 5L, 2L), raw(), size = 4L),
        charToRaw("alpha")
      ),
      length = 2
    ),
    validate = FALSE
  )
  expect_snapshot(
    mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_string(), s)),
    error = TRUE
  )
  # a dictionary index outside the levels
  sch <- nanoarrow::na_dictionary(nanoarrow::na_string(), nanoarrow::na_int32())
  a <- nanoarrow::nanoarrow_array_modify(
    nanoarrow::nanoarrow_array_init(sch),
    list(
      buffers = list(NULL, writeBin(c(0L, 5L), raw(), size = 4L)),
      dictionary = nanoarrow::as_nanoarrow_array(c("a", "b")),
      length = 2
    ),
    validate = FALSE
  )
  expect_snapshot(
    mizu_send(p$host, arrow_one_col_stream(sch, a)),
    error = TRUE
  )
  mizu_send(p$host, 1:5)
  expect_identical(mizu_recv(p$peer, 5), 1:5)
})

test_that("unknown null counts and string-view columns cross", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # an Arrow "not computed" null count: the nulls are walked off the bitmap
  x <- rep(c(1L, NA, 3L), 2000)
  a <- nanoarrow::nanoarrow_array_modify(
    nanoarrow::as_nanoarrow_array(x, schema = nanoarrow::na_int32()),
    list(null_count = -1),
    validate = FALSE
  )
  mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_int32(), a))
  expect_identical(mizu_recv(p$peer, 5)[[1L]], x)
  s <- rep(c("alpha", NA, "héllo ✓"), 3000)
  a <- nanoarrow::as_nanoarrow_array(s, schema = nanoarrow::na_string_view())
  mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_string_view(), a))
  expect_identical(mizu_recv(p$peer, 5)[[1L]], s)
  # out-of-line views: a nanoarrow nested export carries no sizes array
  s <- rep(c("alpha alpha alpha alpha", NA, "beta beta beta beta beta"), 2000)
  a <- nanoarrow::as_nanoarrow_array(s, schema = nanoarrow::na_string_view())
  mizu_send(p$host, arrow_one_col_stream(nanoarrow::na_string_view(), a))
  expect_identical(mizu_recv(p$peer, 5)[[1L]], s)
})

test_that("sliced multi-batch validity and unknown null counts cross exact", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  check <- function(lens, offs) {
    batches <- vector("list", 4L)
    want <- integer()
    for (b in seq_len(3L)) {
      x <- seq_len(offs[b] + lens[b])
      if (b == 2L) {
        a <- nanoarrow::as_nanoarrow_array(x, schema = nanoarrow::na_int32())
        a$buffers[[1L]] <- rep(as.raw(0xff), ceiling(length(x) / 8))
      } else {
        x[seq(offs[b] + 1L, offs[b] + lens[b], by = 2L)] <- NA_integer_
        a <- nanoarrow::as_nanoarrow_array(x, schema = nanoarrow::na_int32())
      }
      batches[[b]] <- nanoarrow::nanoarrow_array_modify(
        a,
        list(offset = offs[b], length = lens[b], null_count = -1),
        validate = FALSE
      )
      want <- c(want, x[offs[b] + seq_len(lens[b])])
    }
    x <- rep(NA_integer_, 9000L)
    batches[[4L]] <- nanoarrow::nanoarrow_array_modify(
      nanoarrow::as_nanoarrow_array(x, schema = nanoarrow::na_int32()),
      list(null_count = -1),
      validate = FALSE
    )
    want <- c(want, x)
    p <- channel_pair()
    on.exit(channel_end(p))
    mizu_send(p$host, arrow_one_col_batches(nanoarrow::na_int32(), batches))
    out <- mizu_recv(p$peer, 5)
    back <- arrow::as_arrow_table(mizu_as_arrow(out))$v
    expect_identical(back$null_count, sum(is.na(want)))
    expect_identical(
      back$cast(arrow::utf8())$as_vector(),
      as.character(want)
    )
    expect_identical(out$v, want)
    rm(out, back)
    invisible(gc())
  }
  check(c(131L, 64L, 197L), c(3L, 0L, 13L))
  check(c(131L, 64L, 197L), c(8L, 11L, 3L))
  check(c(63L, 2L, 300L), c(3L, 6L, 9L))
})

test_that("float16 specials cross exactly", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  # signed zero, a subnormal, the minimum normal, infinites, NaN
  x <- c(0, -0.0, 1e-7, 6.104e-5, 1.5, -2.5, Inf, -Inf, NaN)
  arr <- arrow::Array$create(x)$cast(arrow::float16())
  mizu_send(p$host, arrow::arrow_table(v = arr))
  expect_identical(
    mizu_recv(p$peer, 5)$v,
    arr$cast(arrow::float64())$as_vector()
  )
})

test_that("matching dictionaries across batches cross", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  p <- channel_pair()
  on.exit(channel_end(p))
  rb <- function() {
    arrow::record_batch(
      data.frame(
        f = factor(rep(c("a", "b"), 2500), levels = c("a", "b", "zzz"))
      )
    )
  }
  mizu_send(p$host, arrow::RecordBatchReader$create(rb(), rb()))
  expect_identical(
    mizu_recv(p$peer, 5),
    data.frame(f = factor(rep(c("a", "b"), 5000), levels = c("a", "b", "zzz")))
  )
})

test_that("the export degrades a column whose root header changed", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- runif(50000)
  p <- channel_pair()
  on.exit(channel_end(p))
  mizu_send(p$host, x)
  v <- mizu_recv(p$peer, 5)
  rw <- .Call(mizu:::mizu_region_open, .Call(mizu:::mizu_zc_view_name, v), TRUE)
  .Call(
    # the wire type word no longer matches
    mizu:::mizu_poke,
    rw,
    4L,
    writeBin(13L, raw(), size = 4L, endian = "little")
  )
  df <- data.frame(a = v)
  ex <- arrow_export(df)
  expect_identical(ex$kinds, arrow_kinds("double_copy"))
  rm(df, ex)
  channel_end(p)
  p <- channel_pair()
  on.exit(channel_end(p), add = TRUE)
  mizu_send(p$host, x)
  v <- mizu_recv(p$peer, 5)
  rw <- .Call(mizu:::mizu_region_open, .Call(mizu:::mizu_zc_view_name, v), TRUE)
  .Call(mizu:::mizu_poke, rw, 0L, as.raw(0L)) # unknown magic
  df <- data.frame(a = v)
  ex <- arrow_export(df)
  expect_identical(ex$kinds, arrow_kinds("double_copy"))
  expect_identical(df$a[], x) # the values still read off the consumer mapping
})

test_that("the export degrades a remote column whose path has no entry", {
  skip_on_cran_arrow()
  skip_if_not_installed("nanoarrow")
  x <- runif(50000)
  fx <- remote_leaf_pair(x)
  on.exit(channel_end(fx[["p"]]))
  poke_remote(fx, len = length(x))
  col <- fx[["yb"]][[1L]]
  rw <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_zc_view_name, fx[["ya"]]),
    TRUE
  )
  # the referenced region's directory no longer reaches the column's leaf
  .Call(mizu:::mizu_poke, rw, 4L, raw(4L))
  ex <- arrow_export(list(col))
  expect_identical(ex$kinds, arrow_kinds("double_copy"))
  expect_identical(col[], x) # the extraction's own mapping still reads
})

test_that("the bail converts int64- and uint64-index dictionary tables", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  skip_if_not_installed("bit64")
  f <- factor(rep(c("a", "b", NA), 3000), levels = c("a", "b"))
  tab_of <- function(ty) {
    da <- arrow::Array$create(f)$cast(
      arrow::dictionary(index_type = ty, value_type = arrow::utf8())
    )
    arrow::arrow_table(v = da, w = bit64::as.integer64(1:9000))
  }
  # a dictionary child never takes the index's int64 ptype
  st <- nanoarrow::as_nanoarrow_array_stream(tab_of(arrow::int64()))
  sch <- st$get_schema()
  expect_identical(class(mizu:::arrow_ptype(sch, FALSE)[[1L]]), "character")
  expect_identical(
    mizu:::arrow_ptype(sch, FALSE)[[2L]],
    bit64::integer64()
  )
  for (ty in list(arrow::int64(), arrow::uint64())) {
    st <- nanoarrow::as_nanoarrow_array_stream(tab_of(ty))
    out <- mizu:::arrow_batches_to_value(
      st$get_schema(),
      nanoarrow::collect_array_stream(st)
    )
    expect_identical(out, data.frame(v = f, w = bit64::as.integer64(1:9000)))
  }
})

test_that("delta dictionary batches rebuild factors on the union of levels", {
  skip_on_cran_arrow()
  skip_if_not_installed("arrow")
  skip_if_not_installed("nanoarrow")
  b1 <- arrow::record_batch(data.frame(v = factor(c("a", "b"))))
  b2 <- arrow::record_batch(data.frame(v = factor(c("b", "c")))) # delta
  st <- nanoarrow::as_nanoarrow_array_stream(
    arrow::RecordBatchReader$create(b1, b2)
  )
  out <- mizu:::arrow_batches_to_value(
    st$get_schema(),
    nanoarrow::collect_array_stream(st)
  )
  expect_identical(
    out$v,
    factor(c("a", "b", "b", "c"), levels = c("a", "b", "c"))
  )

  # the non-struct ordered bail keys on the union too
  ca <- arrow::ChunkedArray$create(
    arrow::Array$create(ordered(c("a", "b"))),
    arrow::Array$create(ordered(c("b", "c")))
  )
  st2 <- nanoarrow::as_nanoarrow_array_stream(ca)
  out2 <- mizu:::arrow_to_value(st2)
  expect_identical(
    out2,
    ordered(c("a", "b", "b", "c"), levels = c("a", "b", "c"))
  )
})
