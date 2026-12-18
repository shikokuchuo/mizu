# Cross-language maps: an R submitter mapping mizu_call() specs
# over a Python worker pool.

test_that("name and source kinds return elements in order", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  x <- c(1, 4, 9, 16)
  expect_equal(
    unlist(mizu_collect(mizu_map(p, x, mizu_call("numpy.sqrt")))),
    sqrt(x)
  )
  expect_identical(
    unlist(mizu_collect(mizu_map(p, 1:5, mizu_call(.source = "x * 2")))),
    1:5 * 2L
  )
  # the element binds as x; named constants as names; positional as _1
  expect_identical(
    unlist(mizu_collect(mizu_map(
      p,
      as.list(1:5),
      mizu_call(.source = "x + k", k = 10L)
    ))),
    1:5 + 10L
  )
  expect_identical(
    unlist(mizu_collect(mizu_map(
      p,
      1:3,
      mizu_call(.name = NULL, 10L, .source = "x * _1")
    ))),
    1:3 * 10L
  )
  # a statement prefix runs per element; the trailing expression's value
  src <- paste("import math", "math.floor(x)", sep = "\n")
  expect_equal(
    unlist(mizu_collect(mizu_map(p, c(1.7, 2.3), mizu_call(.source = src)))),
    c(1, 2)
  )
})

test_that("template and view collect work across languages", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  x <- runif(8, 1, 10)
  expect_equal(
    mizu_collect(mizu_map(
      p,
      x,
      mizu_call("numpy.log"),
      .template = numeric(1)
    )),
    log(x)
  )
  v <- mizu_collect(mizu_map(
    p,
    x,
    mizu_call("numpy.log"),
    .template = numeric(1),
    .collect = "view"
  ))
  expect_equal(as.numeric(v), log(x))
  expect_identical(
    mizu_collect(mizu_map(
      p,
      1:4,
      mizu_call("builtins.int"),
      .template = integer(1)
    )),
    1:4
  )
})

test_that("character templates on Python-worker spec maps retain list assembly", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))
  st <- mizu:::map_stage(
    p,
    1:4,
    mizu_call(.source = "str(x)"),
    list(),
    template = character(1)
  )
  expect_true(st[["pymap"]])
  expect_false(st[["char_flat"]])
  mizu:::map_submit(p, st)
  expect_identical(
    mizu:::map_collect(st, mizu:::mono_time() + 30),
    as.character(1:4)
  )
  stm <- mizu:::map_stage(
    p,
    1:4,
    mizu_call(.source = "[str(x), str(-x)]"),
    list(),
    template = c(lo = "", hi = "")
  )
  mizu:::map_submit(p, stm)
  expect_identical(
    mizu:::map_collect(stm, mizu:::mono_time() + 30),
    vapply(
      1:4,
      function(i) c(as.character(i), as.character(-i)),
      c(lo = "", hi = "")
    )
  )
  e <- tryCatch(
    mizu_collect(mizu_map(
      p,
      1:4,
      mizu_call("builtins.int"),
      .template = character(1)
    )),
    error = identity
  )
  expect_match(conditionMessage(e), "must be type 'character'")
  expect_null(e[["mizu_map_index"]])
  expect_null(e[["index"]])
})

test_that("a per-element error crosses with its element index", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  src <- paste("if x == 5:", "    raise ValueError('boom')", "x", sep = "\n")
  cnd <- tryCatch(
    mizu_collect(mizu_map(p, 1:10, mizu_call(.source = src))),
    mizu_error_remote = function(c) c
  )
  expect_s3_class(cnd, "mizu_error_remote")
  expect_identical(cnd[["index"]], 5L) # 1-based here, 0-based on the Python side
  expect_match(conditionMessage(cnd), "boom")
})

test_that("seed invariance holds within a worker language", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  f <- mizu_call(.source = "import random\nrandom.random()")
  a <- mizu_collect(mizu_map(p, 1:30, f, .seed = 42))
  b <- mizu_collect(mizu_map(p, 1:30, f, .seed = 42, .n_chunks = 7))
  expect_identical(a, b)
  # the split-map contract across the neutral (seed, offset) pair
  whole <- mizu_collect(mizu_map(p, 1:40, f, .seed = 7))
  split <- c(
    mizu_collect(mizu_map(p, 1:20, f, .seed = 7)),
    mizu_collect(mizu_map(p, 21:40, f, .seed = c(7, 20)))
  )
  expect_identical(unlist(split), unlist(whole))
})

test_that("a prepared spec map re-runs under fresh seeds without restaging", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  pm <- mizu_map_prepare(
    p,
    1:12,
    mizu_call(.source = "import random\nrandom.random()")
  )
  name <- pm[["st"]][["name"]]
  r1 <- mizu_collect(mizu_map_run(pm, .seed = 1))
  expect_identical(pm[["st"]][["name"]], name)
  r2 <- mizu_collect(mizu_map_run(pm, .seed = 2))
  expect_identical(pm[["st"]][["name"]], name)
  expect_false(identical(unlist(r1), unlist(r2)))
  expect_identical(mizu_collect(mizu_map_run(pm, .seed = 1)), r1)
})

test_that("a killed Python worker's lost-set scan reports the elements", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(1L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  pid <- mizu_pool_dump(p)[["workers"]][["pid"]][1L]
  src <- "import time\ntime.sleep(0.2)\nx"
  st <- mizu:::map_stage(p, 1:40, mizu_call(.source = src), list(), chunks = 8)
  mizu:::map_submit(p, st)
  # the kill must land after the runner's first issue: the lost set is
  # issued-minus-published, and an unissued runner loses nothing
  expect_true(
    wait_until(.Call(mizu:::mizu_map_info, st[["wrap"]])[["cursor"]] > 0)
  )
  kill_hard(pid)
  cnd <- tryCatch(
    mizu:::map_collect(st, deadline = mizu:::mono_time() + 30),
    mizu_error_worker_died = function(c) c
  )
  expect_s3_class(cnd, "mizu_error_worker_died")
  elts <- cnd[["lost"]]
  expect_gte(nrow(elts), 1)
  expect_gte(min(elts[, "lo"]), 1)
  expect_lte(max(elts[, "hi"]), 40)
})

test_that("a spec map streams over foreign workers", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  f <- mizu_call(.source = "x * 2")
  want <- mizu_collect(mizu_map(p, 1:60, f))
  for (chunks in list(NULL, 1, 7, 60)) {
    expect_identical(
      mizu_collect(mizu_map(p, 1:60, f, .stream = TRUE, .n_chunks = chunks)),
      want
    )
  }
  # a bare atomic x slices through the per-chunk raw x sections
  x <- numeric(100L)
  x[] <- seq_len(100L)
  expect_gte(.Call(mizu:::mizu_map_eligible, x), 0)
  wx <- mizu_collect(mizu_map(p, x, f))
  for (chunks in list(NULL, 8)) {
    expect_identical(
      mizu_collect(mizu_map(p, x, f, .stream = TRUE, .n_chunks = chunks)),
      wx
    )
  }
})

test_that("foreign spec streams match whole descriptor-carried inputs", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))
  cp <- channel_pair()
  on.exit(channel_end(cp), add = TRUE)

  f <- mizu_call(.source = "x")
  i64 <- structure(
    rep(c(1, -2, 2^53 + 2, 42), length.out = 10000L),
    class = "integer64"
  )
  mizu_send(cp[["host"]], i64)
  v <- mizu_recv(cp[["peer"]], 5)
  whole <- mizu_collect(mizu_map(p, v, f))
  plain <- function(x) {
    lapply(x, function(elt) {
      if (inherits(elt, "integer64")) unclass(elt) else elt
    })
  }
  for (chunks in c(1L, 7L, 100L)) {
    got <- mizu_collect(mizu_map(
      p,
      v,
      f,
      .stream = TRUE,
      .n_chunks = chunks
    ))
    expect_identical(plain(got), plain(whole))
    expect_identical(lapply(got, class), lapply(whole, class))
  }

  x <- setNames(as.list(letters[1:20]), letters[1:20])
  whole <- mizu_collect(mizu_map(p, x, mizu_call("builtins.str")))
  expect_identical(
    mizu_collect(mizu_map(
      p,
      x,
      mizu_call("builtins.str"),
      .stream = TRUE,
      .n_chunks = 7L
    )),
    whole
  )
})

test_that("a streaming spec map keeps seed invariance across chunkings", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  f <- mizu_call(.source = "import random\nrandom.random()")
  want <- mizu_collect(mizu_map(p, 1:40, f, .seed = 42))
  for (chunks in list(NULL, 1, 7, 40)) {
    expect_identical(
      mizu_collect(mizu_map(
        p,
        1:40,
        f,
        .seed = 42,
        .stream = TRUE,
        .n_chunks = chunks
      )),
      want
    )
  }
})

test_that("a streaming spec map reports the global element index", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  src <- paste("if x == 3:", "    raise ValueError('boom')", "x", sep = "\n")
  cnd <- tryCatch(
    mizu_collect(mizu_map(
      p,
      1:10,
      mizu_call(.source = src),
      .stream = TRUE,
      .n_chunks = 5
    )),
    mizu_error_remote = function(c) c
  )
  expect_s3_class(cnd, "mizu_error_remote")
  # the collect_any position stamp re-homed the chunk-local element index
  expect_identical(cnd[["index"]], 3L)
  expect_identical(cnd[["mizu_map_index"]], 3L)
  expect_match(conditionMessage(cnd), "boom")
})

test_that("a streaming spec map raises the minimum element index", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(1L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  src <- paste(
    "if x in (3, 5):",
    "    raise ValueError('boom')",
    "x",
    sep = "\n"
  )
  cnd <- tryCatch(
    mizu_collect(mizu_map(
      p,
      1:8,
      mizu_call(.source = src),
      .stream = TRUE,
      .n_chunks = 4
    )),
    mizu_error_remote = function(c) c
  )
  # chunk 1 fails at 3 strictly before chunk 2 at 5; the drained sibling's
  # index offsets by its own chunk base either way
  expect_identical(cnd[["mizu_map_index"]], 3L)
})

test_that("a streaming spec map gathers per-chunk output areas", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(2L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  f <- mizu_call(.source = "x * 2")
  want <- mizu_collect(mizu_map(p, 1:50, f, .template = numeric(1)))
  expect_identical(
    mizu_collect(mizu_map(
      p,
      1:50,
      f,
      .template = numeric(1),
      .stream = TRUE,
      .n_chunks = 7
    )),
    want
  )
  src <- paste(
    "import numpy as np",
    "np.array([x, x * 2], dtype=float)",
    sep = "\n"
  )
  m <- mizu_collect(mizu_map(
    p,
    1:6,
    mizu_call(.source = src),
    .template = numeric(2),
    .stream = TRUE,
    .n_chunks = 3
  ))
  expect_identical(dim(m), c(2L, 6L))
  expect_identical(m[1L, ], as.double(1:6))
  expect_identical(m[2L, ], as.double(1:6) * 2)
  expect_error(
    mizu_collect(mizu_map(
      p,
      1:4,
      f,
      .template = numeric(1),
      .collect = "view",
      .stream = TRUE
    )),
    "cannot compose"
  )
  expect_error(
    mizu_map_prepare(p, list(1, 2), f, .stream = TRUE),
    "raw-section"
  )
})

test_that("prepared spec streams reuse raw slots over Python workers", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(1L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  x <- runif(12, -5, 5)
  pm <- mizu_map_prepare(
    p,
    x,
    mizu_call(.source = "abs(x)"),
    .stream = TRUE,
    .n_chunks = 4L
  )
  st <- pm[["st"]]
  names <- st[["names"]]
  gens <- st[["gens"]]
  expect_all_equal(gens, 1)
  expect_identical(mizu_collect(mizu_map_run(pm)), as.list(abs(x)))
  expect_identical(st[["names"]], names)
  expect_true(all(st[["gens"]] > gens))

  expect_identical(
    mizu_collect(mizu_map_run(pm, .x = rev(x))),
    as.list(abs(rev(x)))
  )
  expect_identical(st[["names"]], names)
  expect_true(wait_until(mizu_pool_info(p)[["parked"]] == 1L))
  cached <- mizu_collect(mizu_submit_call(
    p,
    mizu_call(.source = "from pymizu import _map\nlist(_map._ctx_cache)")
  ))
  expect_length(cached, 0L)
  expect_identical(mizu_collect(mizu_map_run(pm)), as.list(abs(rev(x))))
  expect_identical(st[["names"]], names)

  m <- mizu_map_run(pm, .x = as.integer(rev(x)))
  expect_length(intersect(names, m[["st"]][["names"]]), 0L)
  expect_identical(
    mizu_collect(m),
    as.list(abs(as.integer(rev(x))))
  )
})

test_that("an unclean prepared spec stream restages over Python workers", {
  py <- skip_if_no_pymizu()
  launcher <- mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)
  p <- mizu_pool(1L, launcher = launcher)
  on.exit(mizu_pool_stop(p))

  src <- "if x == 2:\n    raise ValueError('boom')\nx"
  pm <- mizu_map_prepare(
    p,
    c(1, 2, 3, 4),
    mizu_call(.source = src),
    .stream = TRUE,
    .n_chunks = 1L
  )
  old_st <- pm[["st"]]
  old_wrap <- old_st[["wraps"]][[1L]]
  cnd <- tryCatch(
    mizu_collect(mizu_map_run(pm)),
    mizu_error_remote = function(c) c
  )
  expect_s3_class(cnd, "mizu_error_remote")
  expect_identical(cnd[["index"]], 2L)
  expect_null(pm[["st"]])
  expect_error(
    .Call(mizu:::mizu_map_info, old_wrap),
    "map handle is closed"
  )

  m <- mizu_map_run(pm, .x = c(1, 3, 4, 5))
  expect_length(intersect(old_st[["names"]], m[["st"]][["names"]]), 0L)
  expect_identical(mizu_collect(m), list(1, 3, 4, 5))
})
