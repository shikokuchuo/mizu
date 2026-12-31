test_that("a tensor crosses in the slot, the arena, a spill and a region", {
  p <- channel_pair(arena_size = 4096)
  on.exit(channel_end(p))
  for (n in c(1, 10, 200, 20000)) {
    bytes <- tensor_f32(n)
    y <- tensor_relay(p, tensor_make(bytes, shape = c(n, 1)))
    expect_length(rc_of(y), if (n == 20000) 2L else 0L)
    expect_tensor(y, bytes, c(n, 1))
  }
  p0 <- channel_pair(arena_size = 0)
  on.exit(channel_end(p0), add = TRUE)
  bytes <- tensor_f32(500)
  expect_tensor(tensor_relay(p0, tensor_make(bytes)), bytes, 500)
})

test_that("a tensor keeps its data type, shape, strides and home", {
  p <- channel_pair()
  on.exit(channel_end(p))
  dtypes <- list(
    float16 = c(2L, 16L),
    float32 = c(2L, 32L),
    float64 = c(2L, 64L),
    bfloat16 = c(4L, 16L),
    int8 = c(0L, 8L),
    int16 = c(0L, 16L),
    int32 = c(0L, 32L),
    int64 = c(0L, 64L),
    uint8 = c(1L, 8L),
    uint16 = c(1L, 16L),
    uint32 = c(1L, 32L),
    uint64 = c(1L, 64L),
    complex64 = c(5L, 64L),
    complex128 = c(5L, 128L),
    bool = c(6L, 8L)
  )
  for (dtype in names(dtypes)) {
    d <- dtypes[[dtype]]
    bytes <- as.raw(rep(1L, 6L * d[[2L]] / 8L))
    x <- tensor_make(bytes, shape = c(2, 3), code = d[[1L]], bits = d[[2L]])
    expect_tensor(tensor_relay(p, x), bytes, c(2, 3), dtype)
  }

  x <- tensor_make(tensor_f32(11), shape = c(2, 3), strides = c(6, 2), home = 1)
  y <- tensor_relay(p, x)
  expect_identical(tensor_info(y), tensor_info(x))
  expect_identical(tensor_bytes(y), tensor_f32(11))

  expect_tensor(
    tensor_relay(p, tensor_make(tensor_f32(1), shape = numeric())),
    tensor_f32(1),
    numeric()
  )
  empty <- tensor_make(raw(), shape = c(0, 3))
  expect_tensor(tensor_relay(p, empty), raw(), c(0, 3))
  # the leading extents alone overflow int64
  huge <- c(2^30, 2^30, 2^30, 0)
  empty <- tensor_make(raw(), shape = huge, strides = c(1, 1, 1, 1))
  expect_tensor(tensor_relay(p, empty), raw(), huge)
  expect_tensor(tensor_relay(p, list(empty))[[1L]], raw(), huge)
})

test_that("a region tensor is counted, and re-sent by reference", {
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  bytes <- tensor_f32(20000)
  y <- tensor_relay(p, tensor_make(bytes))
  expect_identical(rc_of(y), c(2L, 0L))

  mizu_send(p$host, y)
  id <- tensor_id(y)
  rm(y)
  gc_cascade()
  z <- mizu_recv(p$peer, 5)
  expect_identical(rc_of(z)[[2L]], test_constants[["MIZU_ZC_FLAG_REFHELD"]])
  expect_identical(tensor_id(z), id)
  expect_tensor(z, bytes, 20000)

  rw <- .Call(mizu:::mizu_region_open, id, TRUE)
  before <- rc_of(z)[[1L]]
  rm(z)
  gc_cascade()
  after <- .Call(mizu:::mizu_peek, rw, 24, 4L)
  expect_lt(readBin(after, "integer", endian = "little"), before)
})

test_that("list tensors share one region, freed after the last", {
  p <- channel_pair()
  on.exit(channel_end(p))
  y <- tensor_relay(
    p,
    list(tensor_make(tensor_f32(3)), tensor_make(tensor_f32(20000)))
  )
  id <- tensor_id(y)
  ya <- y[[1L]]
  yb <- y[[2L]]
  expect_identical(tensor_id(ya), paste0(id, "[1]"))
  expect_identical(tensor_id(yb), paste0(id, "[2]"))
  count <- rc_of(y)[[1L]]
  rm(y, ya)
  gc_cascade()
  expect_identical(rc_of(yb)[[1L]], count)
  expect_tensor(yb, tensor_f32(20000), 20000)
  rw <- .Call(mizu:::mizu_region_open, id, TRUE)
  rm(yb)
  gc_cascade()
  left <- .Call(mizu:::mizu_peek, rw, 24, 4L)
  expect_identical(readBin(left, "integer", endian = "little"), count - 1L)
})

test_that("a tensor's siblings cross whatever they are", {
  bytes <- tensor_f32(5)
  env <- new.env(parent = emptyenv())
  env$k <- 3
  x <- list(
    t = tensor_make(bytes),
    v = as.double(1:20000) + 0,
    s = 1:10,
    f = local(
      {
        k <- 2
        function() k
      },
      new.env(parent = baseenv())
    ),
    e = env,
    n = list(tensor_make(bytes), "a")
  )
  check <- function(y) {
    expect_true(.Call(mizu:::mizu_zc_view_check, y))
    expect_true(.Call(mizu:::mizu_zc_view_check, y$v))
    expect_tensor(y$t, bytes, 5)
    expect_identical(y$v, as.double(1:20000))
    expect_identical(y$s, 1:10)
    expect_identical(y$f(), 2)
    expect_identical(y$e$k, 3)
    expect_tensor(y$n[[1L]], bytes, 5)
    expect_identical(y$n[[2L]], "a")
  }
  p <- channel_pair()
  on.exit(channel_end(p))
  check(tensor_relay(p, x))
  q <- pool_pair()
  on.exit(pool_end(q), add = TRUE)
  t <- mizu_submit(q$ctrl, x, x = x)
  pool_step(q)
  check(mizu_collect(t, 5))
})

test_that("a list of many small tensors crosses", {
  p <- channel_pair()
  on.exit(channel_end(p))
  y <- tensor_relay(p, lapply(1:40, function(i) tensor_make(tensor_f32(i))))
  expect_identical(
    lapply(y, tensor_bytes),
    lapply(1:40, tensor_f32)
  )
})

test_that("a list tensor is re-sent by reference, nested and alone", {
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  bytes <- tensor_f32(20000)
  y <- tensor_relay(p, list(1, list(tensor_make(bytes))))
  leaf <- y[[2L]][[1L]]
  id <- paste0(tensor_id(y), "[2,1]")
  expect_identical(tensor_id(leaf), id)

  mizu_send(p$host, leaf)
  mizu_send(p$host, list(leaf))
  rm(y, leaf)
  gc_cascade()
  alone <- mizu_recv(p$peer, 5)
  nested <- mizu_recv(p$peer, 5)[[1L]]
  expect_identical(tensor_id(alone), id)
  expect_identical(tensor_id(nested), id)
  expect_identical(
    rc_of(alone)[[2L]],
    test_constants[["MIZU_ZC_FLAG_REFHELD"]]
  )
  expect_tensor(alone, bytes, 20000)
  expect_tensor(nested, bytes, 20000)
})

test_that("a tensor beside a modified or attributed view crosses", {
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  inner <- tensor_relay(p, list(1, as.double(1:20000)))
  inner[[1L]] <- tensor_make(tensor_f32(2))
  view <- tensor_relay(p, as.double(1:20000))
  attr(view, "note") <- "a"
  y <- tensor_relay(p, list(view, inner))
  expect_identical(attr(y[[1L]], "note"), "a")
  expect_tensor(y[[2L]][[1L]], tensor_f32(2), 2)
  expect_identical(y[[2L]][[2L]], as.double(1:20000))
})

test_that("a reference carries its sender's home", {
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  home <- function(x) tensor_info(x)[["home"]]
  bytes <- tensor_f32(20000)
  root <- tensor_relay(p, tensor_make(bytes))
  leaf <- tensor_relay(p, list(1, tensor_make(bytes)))[[2L]]
  for (y in list(root, leaf)) {
    z <- tensor_sent_as(y, 1L)
    expect_identical(home(z), 1L)
    expect_identical(tensor_id(z), tensor_id(y))
    # a relay passes it on, and the region keeps its own
    again <- tensor_relay(p, z)
    expect_identical(home(again), 1L)
    expect_tensor(again, bytes, 20000)
    expect_identical(home(y), 2L)
    # a list element's reference has no home, so only the region's own fits
    copied <- tensor_relay(p, list(z))[[1L]]
    expect_identical(home(copied), 1L)
    expect_false(tensor_id(copied) == tensor_id(y))
    expect_tensor(copied, bytes, 20000)
    kept <- tensor_relay(p, list(y))[[1L]]
    expect_identical(home(kept), 2L)
    expect_identical(tensor_id(kept), tensor_id(y))
    tensor_sent_as(y, 3L, expect_corrupt_recv)
  }
  x <- tensor_relay(p, runif(20000))
  tensor_sent_as(x, 1L, expect_corrupt_recv)
})

test_that("a tensor in a nested pairlist crosses", {
  p <- channel_pair()
  on.exit(channel_end(p))
  bytes <- tensor_f32(5)
  for (pad in list(1, runif(1e5))) {
    y <- tensor_relay(p, list(pairlist(tensor_make(bytes)), pad))
    expect_tensor(y[[1L]][[1L]], bytes, 5)
    expect_equal(y[[2L]], pad)
  }
})

test_that("a tensor outside a list is an error, not a null pointer", {
  p <- channel_pair(slot_size = 256L)
  on.exit(channel_end(p))
  x <- tensor_make(tensor_f32(4))
  env <- new.env()
  env$x <- x
  closure <- local({
    y <- x
    function() y
  })
  pairs <- as.pairlist(list(1))
  attr(pairs, "a") <- x
  holders <- list(
    env = env,
    closure = closure,
    attribute = structure(1, a = x),
    pairlist = pairs,
    pointer = methods::new("externalptr")
  )
  attr(holders$pointer, "a") <- x
  for (id in names(holders)) {
    for (pad in list(NULL, raw(100), as.double(1:20000))) {
      expect_error(
        mizu_send(p$host, list(holders[[id]], pad)),
        class = "mizu_error_not_portable",
        info = id
      )
    }
    expect_error(
      mizu_send(p$host, holders[[id]]),
      class = "mizu_error_not_portable",
      info = id
    )
  }
  expect_snapshot(mizu_send(p$host, env), error = TRUE)
  mizu_send(p$host, "next")
  expect_identical(mizu_recv(p$peer, 5), "next")
})

test_that("a peer that cannot read tensors is refused at send", {
  x <- tensor_make(tensor_f32(4))
  caps <- bitwAnd(
    test_constants[["MIZU_R_CAPS"]],
    bitwNot(test_constants[["MIZU_CAP_MIZT"]])
  )
  same <- channel_pair(ident = c(test_constants[["MIZU_LANG_R"]], caps))
  on.exit(channel_end(same))
  foreign <- foreign_pair(caps)
  on.exit(channel_end(foreign), add = TRUE)
  expect_snapshot(error = TRUE, {
    mizu_send(same$host, x)
  })
  expect_snapshot(error = TRUE, {
    mizu_send(same$host, list(x))
  })
  expect_snapshot(error = TRUE, {
    mizu_send(foreign$host, x)
  })
  expect_snapshot(error = TRUE, {
    mizu_send(foreign$host, list(a = 1, b = x))
  })
})

test_that("a foreign list tensor needs the peer's list layout bits", {
  mizt <- test_constants[["MIZU_CAP_MIZT"]]
  mizl <- test_constants[["MIZU_CAP_MIZL"]]
  ref <- test_constants[["MIZU_CAP_MIZL_REF"]]
  bytes <- tensor_f32(20000)
  x <- tensor_make(bytes)

  stream <- foreign_pair(mizt)
  on.exit(channel_end(stream))
  y <- tensor_relay(stream, list(x, 1))
  expect_false(.Call(mizu:::mizu_zc_view_check, y))
  expect_tensor(y[[1L]], bytes, 20000)

  layout <- foreign_pair(bitwOr(mizt, mizl), arena_size = 0)
  on.exit(channel_end(layout), add = TRUE)
  y <- tensor_relay(layout, list(x, 1))
  expect_true(.Call(mizu:::mizu_zc_view_check, y))
  leaf <- y[[1L]]
  expect_tensor(leaf, bytes, 20000)
  copied <- tensor_relay(layout, list(leaf, 1))
  expect_false(identical(tensor_id(copied[[1L]]), tensor_id(leaf)))
  expect_tensor(copied[[1L]], bytes, 20000)

  remote <- foreign_pair(bitwOr(bitwOr(mizt, mizl), ref), arena_size = 0)
  on.exit(channel_end(remote), add = TRUE)
  y <- tensor_relay(remote, list(leaf, 1))
  expect_identical(tensor_id(y[[1L]]), tensor_id(leaf))

  whole <- tensor_relay(layout, list(x, as.double(1:9)))
  again <- tensor_relay(layout, whole)
  expect_identical(tensor_id(again), tensor_id(whole))
  expect_tensor(again[[1L]], bytes, 20000)
})

test_that("a list tensor goes by reference only to a peer that reads layouts", {
  layout <- foreign_pair(caps("MIZT", "MIZL"), arena_size = 0)
  on.exit(channel_end(layout))
  mizt <- foreign_pair(caps("MIZT"), arena_size = 0)
  on.exit(channel_end(mizt), add = TRUE)
  pool <- pool_pair()
  on.exit(pool_end(pool), add = TRUE)
  run <- function(x, ...) {
    spec <- mizu_call("base::identity", x)
    ident <- py_ident(caps(..., "TASKREF"))
    t <- .Call(mizu:::mizu_pool_submit_spec, pool$ctrl, spec, Inf, ident)
    pool_step(pool)
    mizu_collect(t, 5)
  }
  bytes <- tensor_f32(20000)
  leaf <- tensor_relay(layout, list(tensor_make(bytes), 1))[[1L]]
  root <- tensor_relay(layout, tensor_make(bytes))
  expect_match(tensor_id(leaf), "[1]", fixed = TRUE)

  for (x in list(tensor_relay(mizt, leaf), run(leaf, "MIZT"))) {
    expect_tensor(x, bytes, 20000)
    expect_false(identical(tensor_id(x), tensor_id(leaf)))
  }
  for (x in list(tensor_relay(layout, leaf), run(leaf, "MIZT", "MIZL"))) {
    expect_identical(tensor_id(x), tensor_id(leaf))
  }
  for (x in list(tensor_relay(mizt, root), run(root, "MIZT"))) {
    expect_identical(tensor_id(x), tensor_id(root))
  }
})

test_that("a small foreign list tensor crosses in the stream", {
  p <- foreign_pair(caps("MIZT", "MIZL", "MIZL_REF"), arena_size = 0)
  on.exit(channel_end(p))
  is_view <- function(x) .Call(mizu:::mizu_zc_view_check, x)
  small <- tensor_f32(1000)
  y <- tensor_relay(p, list(tensor_make(small), 1.5))
  expect_false(is_view(y))
  expect_tensor(y[[1L]], small, 1000)

  # small alone, past the gate together
  y <- tensor_relay(p, rep(list(tensor_make(small)), 10))
  expect_true(is_view(y))
  y <- tensor_relay(p, list(tensor_make(small), rep(1.5, 4000)))
  expect_true(is_view(y))

  region <- tensor_relay(p, tensor_make(tensor_f32(20000)))
  y <- tensor_relay(p, list(region, 1.5))
  expect_identical(tensor_id(y[[1L]]), tensor_id(region))
})

test_that("a named list tensor keeps its names portable", {
  p <- foreign_pair(caps("MIZT", "MIZL", "ATTRS"), arena_size = 0)
  on.exit(channel_end(p))
  x <- tensor_make(tensor_f32(20000))
  y <- tensor_relay(p, list(a = x, b = list(c = x)))
  expect_named(y, c("a", "b"))
  expect_named(y$b, "c")
  rw <- .Call(mizu:::mizu_region_open, tensor_id(y), TRUE)
  offset <- readBin(.Call(mizu:::mizu_peek, rw, 8, 8L), "integer")
  expect_identical(
    .Call(mizu:::mizu_peek, rw, as.double(offset), 1L),
    as.raw(IX_MAGIC)
  )
  expect_error(
    mizu_send(p$host, structure(list(x), class = "custom")),
    class = "mizu_error_not_portable"
  )
})

test_that("a foreign pool task takes and returns tensors", {
  p <- pool_pair()
  on.exit(pool_end(p))
  bytes <- tensor_f32(20000)
  run <- function(x, ...) {
    spec <- mizu_call("base::identity", x)
    ident <- py_ident(caps(...))
    t <- .Call(mizu:::mizu_pool_submit_spec, p$ctrl, spec, Inf, ident)
    pool_step(p)
    mizu_collect(t, 5)
  }
  y <- run(tensor_make(bytes), "MIZT", "TASKREF")
  expect_tensor(y, bytes, 20000)
  expect_tensor(run(list(y), "MIZT", "MIZL", "TASKREF")[[1L]], bytes, 20000)
  expect_error(run(tensor_make(bytes)), "a tensor, which the peer cannot read")
})

test_that("a foreign call or list keeps the sender's home", {
  pool <- pool_pair()
  on.exit(pool_end(pool))
  run <- function(x) {
    ident <- py_ident(caps("MIZT", "MIZL", "MIZL_REF", "TASKREF"))
    spec <- mizu_call("base::identity", x)
    t <- .Call(mizu:::mizu_pool_submit_spec, pool$ctrl, spec, Inf, ident)
    pool_step(pool)
    mizu_collect(t, 5)
  }
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p), add = TRUE)
  # the last peer reads no remote leaf, which a copy does not need
  full <- foreign_pair(caps("MIZT", "MIZL", "MIZL_REF"), arena_size = 0)
  on.exit(channel_end(full), add = TRUE)
  layout <- foreign_pair(caps("MIZT", "MIZL"), arena_size = 0)
  on.exit(channel_end(layout), add = TRUE)
  # an element of a list region has an identifier at either size
  for (n in c(16, 20000)) {
    bytes <- tensor_f32(n)
    y <- tensor_relay(p, list(1, tensor_make(bytes)))[[2L]]
    z <- tensor_sent_as(y, 1L)
    expect_identical(tensor_id(z), tensor_id(y))
    copies <- list(
      run(z),
      run(list(z, 1))[[1L]],
      tensor_relay(full, list(z, 1))[[1L]],
      tensor_relay(layout, list(z, 1))[[1L]]
    )
    for (x in copies) {
      expect_tensor(x, bytes, n)
      expect_identical(tensor_info(x)[["home"]], 1L)
      expect_false(identical(tensor_id(x), tensor_id(y)))
    }
    kept <- list(run(y), run(list(y, 1))[[1L]])
    for (x in kept) {
      expect_identical(tensor_info(x)[["home"]], 2L)
      expect_identical(tensor_id(x), tensor_id(y))
    }
  }
})

test_that("a hostile tensor leaf is refused", {
  x <- tensor_make(tensor_f32(2000))
  corrupt <- function(offset, bytes) {
    p <- channel_pair(arena_size = 0)
    on.exit(channel_end(p))
    y <- tensor_relay(p, list(x))
    rw <- .Call(mizu:::mizu_region_open, tensor_id(y), TRUE)
    .Call(mizu:::mizu_poke, rw, offset, bytes)
    y[[1L]]
  }
  i32 <- function(v) writeBin(as.integer(v), raw(), endian = "little")
  expect_tensor(corrupt(80, i32(34L)), tensor_f32(2000), 2000)
  expect_error(corrupt(80, i32(bitwOr(34L, 0x40000000L))), "mizu")
  expect_error(corrupt(84, i32(8L)), "mizu")
  expect_error(corrupt(72, i64raw(8000)), "mizu")
  expect_error(corrupt(88, i64raw(1999)), "mizu")
  expect_error(corrupt(128 + 4, as.raw(9)), "mizu")
  expect_error(corrupt(80, i32(99L)), "unsupported ALTREP type 99")
})

test_that("a remote leaf that claims a tensor's length must reach one", {
  fx <- remote_leaf_pair(as.double(1:20000))
  on.exit(channel_end(fx$p))
  poke_remote(fx, len = 19999)
  expect_error(fx$yb[[1L]], "mizu")
})

test_that("a tensor region mapped read-only is refused without a count", {
  skip_if_no_test_hooks()
  p <- channel_pair(arena_size = 0)
  on.exit({
    .Call(mizu:::mizu_test_interop_fault, 0L)
    channel_end(p)
  })
  y <- tensor_relay(p, list(tensor_make(tensor_f32(3))))
  .Call(mizu:::mizu_test_interop_fault, 12L)
  expect_error(y[[1L]], "read-write")
  expect_tensor(y[[1L]], tensor_f32(3), 3)

  # the read guard runs a failed read again: only the second one may count
  x <- tensor_relay(p, tensor_make(tensor_f32(20000)))
  mizu_send(p$host, x)
  before <- rc_of(x)[[1L]]
  .Call(mizu:::mizu_test_interop_fault, 12L)
  z <- mizu_recv(p$peer, 5)
  expect_identical(rc_of(z)[[1L]], before + 1L)
  expect_tensor(z, tensor_f32(20000), 20000)
})

test_that("a tensor that outlived its process is reported", {
  x <- unserialize(serialize(tensor_make(tensor_f32(1)), NULL))
  p <- channel_pair()
  on.exit(channel_end(p))
  expect_snapshot(mizu_as_torch(x), error = TRUE)
  expect_snapshot(mizu_send(p$host, x), error = TRUE)
  expect_snapshot(x)
  expect_snapshot(mizu_as_torch(1), error = TRUE)
})

test_that("unsigned types torch lacks are refused by name", {
  x <- tensor_make(as.raw(1:4), code = 1L, bits = 16L)
  expect_snapshot(mizu_as_torch(x), error = TRUE)
})

# torch ------------------------------------------------------------------------

test_that("torch tensors of every data type cross by value", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  dtypes <- list(
    torch::torch_float(),
    torch::torch_double(),
    torch::torch_half(),
    torch::torch_bfloat16(),
    torch::torch_long(),
    torch::torch_int(),
    torch::torch_short(),
    torch::torch_int8(),
    torch::torch_uint8(),
    torch::torch_bool(),
    torch::torch_cfloat(),
    torch::torch_cdouble()
  )
  for (dtype in dtypes) {
    for (n in c(3L, 5000L, 70000L)) {
      x <- torch::torch_ones(n, 2L, dtype = dtype)
      for (y in list(tensor_relay(p, x), tensor_relay(p, list(x))[[1L]])) {
        z <- mizu_as_torch(y)
        expect_identical(as.character(z$dtype), as.character(dtype))
        expect_identical(dim(z), c(n, 2L))
        expect_true(torch::torch_equal(z, x))
      }
    }
  }
})

test_that("transposed, sliced, scalar, empty and grad tensors cross", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  cases <- list(torch::torch_randn(60, 50)$sum(), torch::torch_empty(0, 3))
  for (rows in c(60L, 600L)) {
    x <- torch::torch_randn(rows, 100)
    z <- torch::torch_complex(x, x + 1)
    cases <- c(
      cases,
      x$t(),
      x[2:(rows - 20L), 3:98],
      x[, c(1L, 50L, 99L)],
      x[1L, ]$expand(c(rows, 100L)),
      torch::torch_conj(z),
      torch::torch_imag(torch::torch_conj(z)),
      torch::torch_randn(rows, 100, requires_grad = TRUE)
    )
  }
  for (case in cases) {
    contiguous <- rev(cumprod(c(1, rev(dim(case)))))[-1L]
    for (y in list(tensor_relay(p, case), tensor_relay(p, list(case))[[1L]])) {
      expect_identical(tensor_info(y)[["strides"]], contiguous)
      y <- mizu_as_torch(y)
      expect_identical(dim(y), dim(case))
      expect_true(torch::torch_equal(y, case$detach()))
      expect_false(y$requires_grad)
    }
  }
})

test_that("a strided tensor converts through its strides", {
  skip_on_cran()
  skip_if_no_torch()
  x <- tensor_make(tensor_f32(11), shape = c(2, 3), strides = c(6, 2))
  expect_identical(
    as.matrix(mizu_as_torch(x)),
    matrix(c(1, 7, 3, 9, 5, 11), 2L)
  )
})

test_that("in-place changes reach every holder of a region tensor", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  a <- tensor_relay(p, torch::torch_zeros(100, 100))
  b <- tensor_relay(p, a)
  mizu_as_torch(a)$add_(1)
  expect_identical(mizu_as_torch(b)$sum()$item(), 10000)
})

test_that("a region reused after a vector is writable as a tensor", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  ids <- character()
  for (i in 1:6) {
    v <- tensor_relay(p, as.double(1:5000))
    ids <- c(ids, tensor_id(v))
    rm(v)
    gc_cascade()
    y <- tensor_relay(
      p,
      torch::torch_zeros(5000, dtype = torch::torch_double())
    )
    ids <- c(ids, tensor_id(y))
    z <- mizu_as_torch(y)$add_(1)
    expect_identical(z$sum()$item(), 5000)
    rm(y, z)
    gc_cascade()
  }
  expect_lt(length(unique(ids)), length(ids))
})

test_that("the converted tensor keeps the region", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  y <- tensor_relay(p, torch::torch_arange(1, 10000))
  id <- tensor_id(y)
  rw <- .Call(mizu:::mizu_region_open, id, TRUE)
  count <- rc_of(y)[[1L]]
  z <- mizu_as_torch(y)
  rm(y)
  gc_cascade()
  left <- .Call(mizu:::mizu_peek, rw, 24, 4L)
  expect_identical(readBin(left, "integer", endian = "little"), count)
  expect_identical(tensor_id(tensor_relay(p, z)), id)
})

test_that("a converted tensor is sent on by reference", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  x <- torch::torch_randn(100, 200)
  root <- tensor_relay(p, x)
  leaf <- tensor_relay(p, list(1, x))[[2L]]
  strided <- tensor_relay(
    p,
    tensor_make(
      tensor_f32(20000),
      shape = c(100, 200),
      strides = c(1, 100),
      home = 1L
    )
  )
  empty <- tensor_relay(p, list(x, torch::torch_empty(3, 0)))[[2L]]
  for (y in list(root, leaf, strided, empty)) {
    z <- mizu_as_torch(y)
    z$add_(1)$requires_grad_(TRUE)
    for (s in list(tensor_relay(p, z), tensor_relay(p, list(1, z))[[2L]])) {
      expect_identical(tensor_id(s), tensor_id(y))
      expect_true(refheld(s))
      expect_true(torch::torch_equal(mizu_as_torch(s), z$detach()))
    }
  }
})

test_that("a converted tensor that names other elements is sent by value", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  y <- tensor_relay(p, torch::torch_randn(200, 200))
  changes <- list(
    function(z) z$as_strided_(c(100L, 200L), c(200L, 1L), 200L),
    function(z) z$t_(),
    function(z) z$unsqueeze_(1L),
    function(z) z$set_data(torch::torch_ones(200, 200)),
    function(z) z$detach(),
    function(z) z[1:100, ]
  )
  for (change in changes) {
    z <- mizu_as_torch(y)
    out <- change(z)
    z <- if (inherits(out, "torch_tensor")) out else z
    for (s in list(tensor_relay(p, z), tensor_relay(p, list(z))[[1L]])) {
      expect_false(identical(tensor_id(s), tensor_id(y)))
      expect_true(torch::torch_equal(mizu_as_torch(s), z))
    }
  }
})

test_that("a converted tensor is sent as a torch tensor, whatever it was", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  y <- tensor_relay(p, tensor_make(tensor_f32(20000), home = 2L))
  z <- mizu_as_torch(y)
  root <- tensor_relay(p, z)
  leaf <- tensor_relay(p, list(z))[[1L]]
  expect_identical(tensor_id(root), tensor_id(y))
  expect_false(identical(tensor_id(leaf), tensor_id(y)))
  expect_identical(tensor_info(root)[["home"]], 1L)
  expect_identical(tensor_info(leaf)[["home"]], 1L)

  # a torch region last sent as a numpy array
  y <- tensor_relay(p, tensor_make(tensor_f32(20000), home = 1L))
  z <- mizu_as_torch(tensor_sent_as(y, 2L))
  expect_identical(tensor_info(tensor_relay(p, z))[["home"]], 1L)
  leaf <- tensor_relay(p, list(z))[[1L]]
  expect_identical(tensor_info(leaf)[["home"]], 1L)
  expect_tensor(leaf, tensor_f32(20000), 20000)
})

test_that("a clone of the converted tensor does not keep the region", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  y <- tensor_relay(p, torch::torch_ones(10000))
  rw <- .Call(mizu:::mizu_region_open, tensor_id(y), TRUE)
  count <- rc_of(y)[[1L]]
  z <- mizu_as_torch(y)$clone()
  rm(y)
  gc_cascade()
  left <- .Call(mizu:::mizu_peek, rw, 24, 4L)
  expect_identical(readBin(left, "integer", endian = "little"), count - 1L)
  expect_identical(z$sum()$item(), 10000)
})

test_that("a failed copy publishes nothing and the next send succeeds", {
  skip_on_cran()
  skip_if_no_torch()
  p <- channel_pair(arena_size = 0)
  on.exit(channel_end(p))
  for (n in c(5000L, 50000L)) {
    x <- torch::torch_ones(n)
    sparse <- torch::torch_sparse_coo_tensor(
      matrix(1:2, 1L),
      c(1, 2),
      size = n
    )
    expect_error(mizu_send(p$host, sparse))
    expect_error(mizu_send(p$host, list(x, sparse)))
    expect_s3_class(mizu_recv(p$peer, 0), "mizu_timeout")
    y <- tensor_relay(p, list(x, x))
    expect_true(torch::torch_equal(mizu_as_torch(y[[2L]]), x))
  }
})

test_that("pool tasks take and return torch tensors", {
  skip_on_cran()
  skip_if_no_torch()
  p <- pool_pair()
  on.exit(pool_end(p))
  x <- torch::torch_randn(100, 100)
  t <- mizu_submit(p$ctrl, mizu_as_torch(x)$add(i), x = x, i = 1:1)
  pool_step(p)
  y <- mizu_as_torch(mizu_collect(t, 5))
  expect_true(torch::torch_equal(y, x$add(1)))
})

test_that("a process without torch receives and relays tensors", {
  skip_on_cran()
  skip_if_no_torch()
  skip_if_no_child_mizu()
  pool <- mizu_pool(1L)
  on.exit(mizu_pool_stop(pool))
  x <- torch::torch_randn(100, 100)
  t <- mizu_submit(
    pool,
    list(x, "torch" %in% loadedNamespaces(), class(x)),
    x = x
  )
  y <- mizu_collect(t, 30)
  expect_true(torch::torch_equal(mizu_as_torch(y[[1L]]), x))
  expect_false(y[[2L]])
  expect_identical(y[[3L]], "mizu_tensor")
})
