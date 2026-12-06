# SPSC ring mechanics over an in-process pair: slot kinds (INLINE, the RAW
# family, ARENA, SHM_RAW), batched publication, the spill arena's FIFO
# byte-ring, back-pressure, and the keeper lifetime discipline.

test_that("the RAW fast path round-trips atomic vectors byte-identically", {
  p <- channel_pair()
  for (x in list(
    c(1.5, 2.5, NA_real_, Inf, -Inf, NaN),
    c(1L, NA_integer_, -2147483647L),
    c(TRUE, FALSE, NA),
    as.raw(0:255)[1:100],
    complex(real = c(1, NA), imaginary = c(-1, 2)),
    integer(0),
    3.14
  )) {
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
})

test_that("NULL rides the NIL immediate kind in both directions", {
  p <- channel_pair()
  mizu_send(p[["host"]], NULL)
  expect_null(mizu_recv(p[["peer"]], 5))
  mizu_send(p[["peer"]], NULL)
  expect_null(mizu_recv(p[["host"]], 5))
  mizu_send(p[["host"]], "inline")
  mizu_send(p[["host"]], NULL)
  expect_identical(mizu_recv(p[["peer"]], 5), "inline")
  expect_null(mizu_recv(p[["peer"]], 5))
  expect_identical(mizu_send_batch(p[["host"]], list(NULL, 1L, NULL)), 3L)
  expect_identical(mizu_recv_batch(p[["peer"]], 3L, 5), list(NULL, 1L, NULL))
  channel_end(p)
})

test_that("length-1 strings ride the STR1 fast path byte-identically", {
  p <- channel_pair()
  utf8 <- "héllo"
  Encoding(utf8) <- "UTF-8"
  for (x in list("hello world", "", NA_character_, utf8)) {
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
    mizu_send(p[["peer"]], x)
    expect_identical(mizu_recv(p[["host"]], 5), x)
  }
  # attributes fall through to the serialize path, value intact
  mizu_send(p[["host"]], c(a = "x"))
  expect_identical(mizu_recv(p[["peer"]], 5), c(a = "x"))
  inline_max <- mizu_channel_info(p[["host"]])[["inline_max"]]
  long <- strrep("x", inline_max + 1L)
  mizu_send(p[["host"]], long)
  expect_identical(mizu_recv(p[["peer"]], 5), long)
  expect_identical(mizu_send_batch(p[["host"]], list("a", NA_character_)), 2L)
  expect_identical(
    mizu_recv_batch(p[["peer"]], 2L, 5),
    list("a", NA_character_)
  )
  channel_end(p)
})

test_that("attributed and ALTREP payloads survive the channel round trip", {
  p <- channel_pair()
  x <- c(a = 1, b = 2) # attributes -> INLINE
  mizu_send(p[["host"]], x)
  expect_identical(mizu_recv(p[["peer"]], 5), x)

  m <- matrix(1:4, 2)
  mizu_send(p[["host"]], m)
  expect_identical(mizu_recv(p[["peer"]], 5), m)

  cs <- 1:10 # ALTREP compact sequence
  mizu_send(p[["host"]], cs)
  expect_identical(mizu_recv(p[["peer"]], 5), 1:10)
})

test_that("INLINE carries arbitrary R objects, NULL included", {
  p <- channel_pair()
  for (x in list(
    list(a = 1L, b = "two", c = list(3)),
    "a string",
    c("multi", NA, "élément"),
    quote(f(x, y)),
    NULL,
    factor(c("a", "b"))
  )) {
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
})

test_that("the compact codec carries the serialize subset across every tier", {
  p <- channel_pair(arena_size = 4096)
  # inline: attributed vectors, lists, calls
  for (x in list(
    c(a = 1, b = 2),
    list(a = 1L, b = "two", c = list(3)),
    quote(f(x, a = 1:3 + 0L)),
    factor(c("a", "b"))
  )) {
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
  inline_max <- mizu_channel_info(p[["host"]])[["inline_max"]]
  mid <- structure(
    lapply(seq_len(inline_max %/% 8L), function(i) c(i, i^2)),
    label = "arena"
  )
  mizu_send(p[["host"]], mid)
  expect_identical(mizu_recv(p[["peer"]], 5), mid)
  # past the arena: a call tree (zc-ineligible) spills as a codec SHM_RAW
  big <- as.call(c(list(quote(f)), replicate(2000, quote(x + 1))))
  mizu_send(p[["host"]], big)
  expect_identical(mizu_recv(p[["peer"]], 5), big)
  channel_end(p)
})

test_that("codec-ineligible payloads still cross by R_Serialize", {
  p <- channel_pair()
  f <- function(x) x + 1L
  mizu_send(p[["host"]], f)
  expect_identical(mizu_recv(p[["peer"]], 5)(1L), 2L)
  mizu_send(p[["host"]], list(f, 1:5)) # closure and ALTREP inside a list
  y <- mizu_recv(p[["peer"]], 5)
  expect_identical(y[[1]](2L), 3L)
  expect_identical(y[[2]], 1:5)
  channel_end(p)
})

test_that("mid-size payloads spill to the arena and wrap its byte-ring", {
  p <- channel_pair(capacity = 8L, arena_size = 4096)
  x <- raw(1000) # + attr -> ~1KB serialized
  attr(x, "label") <- "spilled"
  # 50 send/recv cycles push the alloc cursor through several wraps and
  # exercise the straddle pad + reap-driven free cursor
  for (i in 1:50) {
    expect_true(mizu_send(p[["host"]], x))
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
})

test_that("payloads past the arena fall back to fresh regions (SHM_RAW)", {
  p <- channel_pair(arena_size = 4096)
  big <- runif(10000) # ~80KB > arena
  mizu_send(p[["host"]], big)
  expect_identical(mizu_recv(p[["peer"]], 5), big)
})

test_that("mid-size atomic vectors ride the arena as bare bytes (RAWSPILL)", {
  bytes <- zc_floor_raw() %/% 64L
  p <- channel_pair(capacity = 8L, arena_size = 2L * bytes)
  expect_true(
    bytes > mizu_channel_info(p[["host"]])[["inline_max"]] &&
      bytes < zc_floor_raw()
  )
  xs <- list(
    runif(bytes %/% 8L),
    seq_len(bytes %/% 4L),
    raw(bytes),
    rep(c(TRUE, NA), length.out = bytes %/% 4L),
    complex(bytes %/% 16L, 1, 2)
  )
  mizu_send(p[["host"]], xs[[1L]])
  rw <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_channel_stat, p[["host"]])[["name"]],
    FALSE
  )
  expect_identical(
    payload_kind(rw, 512L),
    test_constants[["MIZU_KIND_RAWSPILL"]]
  )
  expect_identical(mizu_recv(p[["peer"]], 5), xs[[1L]])
  for (x in xs[-1L]) {
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
    mizu_send(p[["peer"]], x)
    expect_identical(mizu_recv(p[["host"]], 5), x)
  }
  for (i in 1:10) {
    expect_true(mizu_send(p[["host"]], xs[[1L]]))
    expect_identical(mizu_recv(p[["peer"]], 5), xs[[1L]])
  }
  channel_end(p)
})

test_that("an arena-full raw spill degrades to a region, never an error", {
  p <- channel_pair(capacity = 16L, arena_size = 4096)
  x <- runif(500) # 4 KB chunks: the second in-flight send overflows
  for (i in 1:4) {
    expect_true(mizu_send(p[["host"]], x))
  }
  for (i in 1:4) {
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
  channel_end(p)
})

test_that("a disabled arena sends every spill through a region", {
  p <- channel_pair(arena_size = 0)
  x <- as.list(1:200) # > inline budget
  mizu_send(p[["host"]], x)
  expect_identical(mizu_recv(p[["peer"]], 5), x)
})

test_that("reservation failures and overflow never publish and the next send recovers", {
  skip_if_no_test_hooks()
  p <- channel_pair(arena_size = 0)
  on.exit({
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    channel_end(p)
  })
  value <- list(structure(quote(a + b), pad = strrep("x", 2048)))
  for (mode in 1:2) {
    .Call(mizu:::mizu_test_stage_bytes_fail, mode)
    expect_error(mizu_send(p$host, value), class = "mizu_error_shm")
    expect_s3_class(mizu_recv(p$peer, 0), "mizu_timeout")
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    mizu_send(p$host, value)
    expect_identical(mizu_recv(p$peer, 5), value)
  }
})

test_that("a short serialized write never publishes and the next send recovers", {
  skip_if_no_test_hooks()
  on.exit(.Call(mizu:::mizu_test_view_fault, 0L))
  value <- list(structure(quote(a + b), pad = strrep("x", 2048)))
  check_recovery <- function(arena_size) {
    p <- channel_pair(arena_size = arena_size)
    on.exit(channel_end(p))
    .Call(mizu:::mizu_test_view_fault, 1L)
    expect_error(
      mizu_send(p$host, value),
      "payload write mismatch",
      fixed = TRUE
    )
    .Call(mizu:::mizu_test_view_fault, 0L)
    expect_s3_class(mizu_recv(p$peer, 0), "mizu_timeout")
    mizu_send(p$host, value)
    expect_identical(mizu_recv(p$peer, 5), value)
  }
  check_recovery(4096)
  check_recovery(0)
})

test_that("in-flight spill exhausting the arena degrades, never errors", {
  p <- channel_pair(capacity = 16L, arena_size = 4096)
  x <- raw(1000)
  attr(x, "pad") <- "x"
  # sends the consumer has not drained cannot be reaped: the fourth chunk
  # exhausts 4096 bytes and must fall back to a region create, not an error
  for (i in 1:8) {
    expect_true(mizu_send(p[["host"]], x))
  }
  for (i in 1:8) {
    expect_identical(mizu_recv(p[["peer"]], 5), x)
  }
})

test_that("a full ring surfaces mizu_full and frees on the consumer's drain", {
  p <- channel_pair(capacity = 4L)
  for (i in 1:4) {
    expect_true(mizu_send(p[["host"]], i))
  }
  expect_s3_class(mizu_send(p[["host"]], 5L), "mizu_full")
  # a partial drain publishes nothing (head moves every K, on drain-empty,
  # and before parking — not per message), so the ring still reads full
  expect_identical(mizu_recv(p[["peer"]], 5), 1L)
  expect_s3_class(mizu_send(p[["host"]], 5L), "mizu_full")
  # draining to empty publishes; the producer's reap then frees all slots
  for (i in 2:4) {
    expect_identical(mizu_recv(p[["peer"]], 5), i)
  }
  expect_true(mizu_send(p[["host"]], 5L))
})

test_that("a send is published the moment it returns", {
  p <- channel_pair()
  mizu_send(p[["host"]], "published")
  # a zero-timeout poll sees it: no flush step exists between send and recv
  expect_identical(mizu_recv(p[["peer"]], 0), "published")
})

test_that("batch verbs amortize the call boundary", {
  p <- channel_pair(capacity = 64L)
  expect_identical(mizu_send_batch(p[["host"]], as.list(1:50)), 50L)
  got <- mizu_recv_batch(p[["peer"]], n = 64L, timeout = 5)
  expect_identical(got, as.list(1:50))
  # a full ring stops the batch at the count accepted
  expect_identical(mizu_send_batch(p[["host"]], as.list(1:100)), 64L)
  expect_length(mizu_recv_batch(p[["peer"]], n = 32L, timeout = 5), 32L)
  expect_length(mizu_recv_batch(p[["peer"]], n = 200L, timeout = 5), 32L)
  expect_s3_class(
    mizu_recv_batch(p[["peer"]], n = 200L, timeout = 0),
    "mizu_timeout"
  )
  expect_error(mizu_recv_batch(p[["peer"]], n = 0L, timeout = 0), "at least 1")
  expect_error(mizu_send_batch(p[["host"]], "not a list"), "expected a list")
})

test_that("keepers pin sent payloads across the sender's GC", {
  p <- channel_pair(arena_size = 0)
  big <- runif(zc_floor() %/% 8 + 1L)
  csum <- sum(big)
  mizu_send(p[["host"]], big)
  rw <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_channel_stat, p[["host"]])[["name"]],
    FALSE
  )
  expect_identical(
    payload_kind(rw, 512L),
    test_constants[["MIZU_KIND_SHM_VEC"]]
  )
  rm(big)
  gc()
  y <- mizu_recv(p[["peer"]], 5)
  expect_true(is_view(y))
  expect_identical(sum(y), csum)
})

test_that("the same pinned payload crosses twice, collected one at a time", {
  p <- channel_pair()
  e <- new.env()
  e$x <- 42L
  mizu_send(p[["host"]], e) # serialize fallback: one pin per send
  mizu_send(p[["host"]], e)
  gc()
  expect_identical(mizu_recv(p[["peer"]], 5)$x, 42L)
  gc()
  expect_identical(mizu_recv(p[["peer"]], 5)$x, 42L)
  channel_end(p)
})

test_that("channel teardown releases outstanding pins to GC", {
  skip_on_cran() # finalizer-driven, polled against a wall-clock deadline
  p <- channel_pair()
  flag <- new.env()
  flag$n <- 0L
  for (i in seq_len(3)) {
    e <- new.env()
    reg.finalizer(e, function(x) flag$n <- flag$n + 1L, onexit = TRUE)
    mizu_send(p[["host"]], e)
  }
  rm(e)
  channel_end(p)
  expect_identical(
    wait_until({
      gc()
      flag$n == 3L
    }),
    TRUE
  )
})

test_that("pinned payloads cycle intact across many rounds", {
  p <- channel_pair()
  for (i in seq_len(200)) {
    e <- new.env()
    e$i <- i
    mizu_send(p[["host"]], e)
    expect_identical(mizu_recv(p[["peer"]], 5)$i, i)
  }
  channel_end(p)
})

test_that("a consumer-done pin releases the staged object to GC", {
  skip_on_cran() # finalizer-driven, polled against a wall-clock deadline
  p <- channel_pair()
  flag <- new.env()
  flag$done <- FALSE
  e <- new.env()
  reg.finalizer(e, function(x) flag$done <- TRUE, onexit = TRUE)
  mizu_send(p[["host"]], e)
  invisible(mizu_recv(p[["peer"]], 5)) # the received copy carries no finalizer
  rm(e)
  # the release fires only at the producer's next verb (the per-verb reap),
  # so poll nudge + gc(): a drop that never fires fails on timeout
  expect_identical(
    wait_until({
      mizu_send(p[["host"]], NULL)
      gc()
      flag$done
    }),
    TRUE
  )
  channel_end(p)
})

test_that("pure-spin mode moves messages without parking", {
  p <- channel_pair(spin = TRUE)
  expect_true(.Call(mizu:::mizu_channel_stat, p[["host"]])[["spin"]])
  mizu_send(p[["host"]], 42L)
  expect_identical(mizu_recv(p[["peer"]], 5), 42L)
  expect_s3_class(mizu_recv(p[["peer"]], 0.1), "mizu_timeout")
})

test_that("mori-shared payloads ride the hooks and map zero-copy", {
  skip_on_cran() # mori's vendored view layer may lag this layout
  skip_if_not_installed("mori")
  p <- channel_pair()
  x <- mori::share(runif(1000))
  mizu_send(p[["host"]], x)
  y <- mizu_recv(p[["peer"]], 5)
  expect_true(mori::is_shared(y))
  expect_identical(mori::shared_name(y), mori::shared_name(x))
  expect_identical(as.numeric(y), as.numeric(x))

  # embedded inside a larger payload, and sub-object references too
  l <- mori::share(list(a = runif(100), b = 1:10))
  mizu_send(p[["host"]], list(wrapped = l[["a"]], tag = "x"))
  z <- mizu_recv(p[["peer"]], 5)
  expect_true(mori::is_shared(z[["wrapped"]]))
  expect_identical(as.numeric(z[["wrapped"]]), as.numeric(l[["a"]]))
})

test_that("corrupt slot headers reject at read, the ring flows on", {
  hush_error_print()
  poke_hdr <- function(p, off, bytes) {
    nm <- .Call(mizu:::mizu_channel_stat, p[["host"]])[["name"]]
    rw <- .Call(mizu:::mizu_region_open, nm, TRUE)
    .Call(mizu:::mizu_poke, rw, 512L + off, bytes)
  }
  i32 <- function(x) {
    writeBin(as.integer(x), raw(), size = 4L, endian = "little")
  }
  # the trivial tiers read unguarded (wire corruption there is only ever
  # in-process sabotage): their raises stay in place, no reflow
  p <- channel_pair()
  mizu_send(p[["host"]], "abcd") # STR1: the aux word is the cetype
  poke_hdr(p, 8L, c(i32(99L), raw(4L)))
  expect_error(mizu_recv(p[["peer"]], 5), "corrupt payload slot")
  channel_end(p)

  p <- channel_pair()
  mizu_send(p[["host"]], list(1)) # INLINE: a zero length is nonsense
  poke_hdr(p, 4L, i32(0L))
  expect_corrupt_recv(p)
  channel_end(p)

  p <- channel_pair()
  mizu_send(p[["host"]], as.raw(1:8)) # RAWVEC: the aux word is the wire type
  poke_hdr(p, 8L, c(i32(0L), raw(4L)))
  expect_error(mizu_recv(p[["peer"]], 5), "corrupt payload slot")
  channel_end(p)

  p <- channel_pair()
  mizu_send(p[["host"]], 42L) # an unknown kind
  poke_hdr(p, 0L, i32(99L))
  expect_corrupt_recv(p)
  channel_end(p)

  p <- channel_pair(arena_size = 0)
  e <- new.env()
  e$x <- runif(100)
  mizu_send(p[["host"]], e) # SHM_RAW: a zero region-name length
  poke_hdr(p, 4L, i32(0L))
  expect_corrupt_recv(p)
  channel_end(p)

  p <- channel_pair(arena_size = zc_floor_raw()) # RAWSPILL: a zero wire type
  mizu_send(p[["host"]], as.raw(rep(1L, 100000)))
  poke_hdr(p, 8L, c(i32(0L), raw(4L)))
  expect_error(mizu_recv(p[["peer"]], 5), "corrupt payload slot")
  channel_end(p)
})

test_that("the arena-tier kinds bounds-check against a missing arena", {
  poke_kind <- function(p, kind) {
    nm <- .Call(mizu:::mizu_channel_stat, p[["host"]])[["name"]]
    rw <- .Call(mizu:::mizu_region_open, nm, TRUE)
    .Call(
      mizu:::mizu_poke,
      rw,
      512L,
      writeBin(as.integer(kind), raw(), size = 4L, endian = "little")
    )
  }

  p <- channel_pair(arena_size = 0)
  mizu_send(p[["host"]], 42L)
  poke_kind(p, test_constants[["MIZU_KIND_ARENA"]])
  expect_error(mizu_recv_batch(p[["peer"]], 1L), "corrupt payload slot")
  channel_end(p)

  p <- channel_pair(arena_size = 0)
  mizu_send(p[["host"]], 42L)
  poke_kind(p, test_constants[["MIZU_KIND_RAWSPILL"]])
  expect_error(mizu_recv(p[["peer"]], 5), "corrupt payload slot")
  channel_end(p)
})

test_that("a batch receive surfaces a mid-batch decline", {
  p <- channel_pair()
  mizu_send(p[["host"]], list(1))
  mizu_send(p[["host"]], list(2))
  nm <- .Call(mizu:::mizu_channel_stat, p[["host"]])[["name"]]
  rw <- .Call(mizu:::mizu_region_open, nm, TRUE)
  .Call(
    mizu:::mizu_poke,
    rw,
    512L + test_constants[["MIZU_SLOT_HDR_SIZE"]],
    charToRaw("P")
  ) # a private stream byte
  expect_error(mizu_recv_batch(p[["peer"]], 3L), "cannot interpret")
  channel_end(p)
})
