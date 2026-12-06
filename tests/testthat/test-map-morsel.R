# In-process morsel-protocol tests: mizu_map_next / mizu_map_abandon /
# mizu_map_cancel_* / mizu_map_reset are .Calls against a region staged from
# this process — the deterministic harness for issue order, exhaustion,
# the CLAIM handshake and generation fencing, no children needed. The
# region's producer handle maps writable, so this process can drive the
# shared state from both sides.

stage_h <- function(n, morsel = 1, x = NULL, template = NULL) {
  .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    x,
    NULL,
    n,
    template,
    morsel
  )[[2L]]
}

# pinned-k transition (the test entry bypassing the sizing policy)
nxt <- function(h, r = 0L, gen = 0, k = 1, now = NULL) {
  .Call(mizu:::mizu_map_next, h, r, gen, NULL, k, now)
}

# adaptive transition under a forced clock
anxt <- function(h, now, r = 0L, gen = 0) {
  .Call(mizu:::mizu_map_next, h, r, gen, NULL, NULL, now)
}

minfo <- function(h) .Call(mizu:::mizu_map_info, h)
claim <- function(h, r) .Call(mizu:::mizu_map_claim_state, h, r)
abandon <- function(h, r) .Call(mizu:::mizu_map_abandon, h, r)

test_that("stage lays out morsel geometry and a zeroed state section", {
  h <- stage_h(100, 8)
  i <- minfo(h)
  expect_identical(i[["n"]], 100)
  expect_identical(i[["morsel_size"]], 8)
  expect_identical(i[["n_morsels"]], 13) # ceiling(100 / 8)
  expect_identical(.Call(mizu:::mizu_map_n_morsels, h), 13)
  expect_identical(i[["claim_n"]], 64L)
  expect_identical(i[["generation"]], 0)
  expect_identical(i[["cursor"]], 0)
  expect_false(i[["cancel"]])
  expect_identical(claim(h, 0L)[["state"]], "idle")
  expect_identical(claim(h, 63L)[["state"]], "idle")
  expect_error(stage_h(5, 10), "invalid map morsel size")
})

test_that("pinned-k issue walks the cursor with a final partial grant", {
  h <- stage_h(10, 1)
  b <- nxt(h, k = 3)
  expect_identical(b[1:4], c(0, 3, 1, 3))
  b <- nxt(h, k = 4)
  expect_identical(b[1:4], c(3, 4, 4, 7))
  b <- nxt(h, k = 64) # clamps to the end
  expect_identical(b[1:4], c(7, 3, 8, 10))
  expect_null(nxt(h)) # exhausted
  expect_identical(minfo(h)[["cursor"]], 10) # clamped past the overshoot
})

test_that("element ranges track morsel geometry, last morsel partial", {
  h <- stage_h(10, 4) # morsels [1,4] [5,8] [9,10]
  b <- nxt(h, k = 2)
  expect_identical(c(b[[3L]], b[[4L]]), c(1, 8))
  b <- nxt(h, k = 2) # grant clamps to one morsel
  expect_identical(b[[2L]], 1)
  expect_identical(c(b[[3L]], b[[4L]]), c(9, 10))
  expect_null(nxt(h))
})

test_that("multiple runners issue disjoint batches off one cursor", {
  h <- stage_h(6, 1)
  a <- nxt(h, 0L, k = 2)
  b <- nxt(h, 1L, k = 2)
  c3 <- nxt(h, 0L, k = 2)
  got <- sort(c(a[[3L]]:a[[4L]], b[[3L]]:b[[4L]], c3[[3L]]:c3[[4L]]))
  expect_identical(got, 1:6)
  expect_null(nxt(h, 1L, k = 2))
  expect_identical(claim(h, 0L)[["state"]], "running")
  expect_identical(claim(h, 1L)[["state"]], "running")
})

test_that("a batch reads the RAWVEC section without an owning x slice", {
  x <- as.double(1:20) * 1.5
  h <- stage_h(20, 4, x = x)
  b <- nxt(h, k = 2)
  expect_length(b, 5L)
  expect_identical(
    .Call(
      mizu:::mizu_map_batch,
      h,
      identity,
      list(),
      NULL,
      b[[3L]] - 1,
      b[[3L]],
      b[[4L]],
      0,
      NULL,
      numeric(1L),
      environment()
    ),
    as.list(x[b[[3L]]:b[[4L]]])
  )
  b <- nxt(h, k = 64)
  expect_length(b, 5L)
  # descriptor-carried x: no slice rides the return
  h2 <- stage_h(5, 1)
  expect_length(nxt(h2), 5L)
})

test_that("the cancel word stops issue before any claim and arms the trim", {
  h <- stage_h(10, 1)
  nxt(h, k = 2)
  # refusal while morsels remain and cancel is clear reports the state
  expect_identical(abandon(h, 1L), "idle")
  expect_identical(claim(h, 1L)[["state"]], "idle")
  .Call(mizu:::mizu_map_cancel_set, h)
  expect_true(.Call(mizu:::mizu_map_cancel_get, h))
  cur <- minfo(h)[["cursor"]]
  expect_null(nxt(h, k = 2))
  expect_identical(minfo(h)[["cursor"]], cur) # NULL landed before any issue
  # the cancel arm lets teardown trim queued never-started runners
  expect_identical(abandon(h, 1L), "abandoned")
  expect_identical(claim(h, 1L)[["state"]], "abandoned")
  # an abandoned runner's first call returns NULL without issuing
  expect_null(nxt(h, 1L, k = 2))
  expect_identical(minfo(h)[["cursor"]], cur)
})

test_that("the trim fires on exhaustion and loses to a RUNNING claim", {
  h <- stage_h(4, 1)
  b <- nxt(h, 0L, k = 4) # r0 drains the cursor
  expect_identical(b[[2L]], 4)
  expect_identical(abandon(h, 0L), "running") # won CAS beats a late abandon
  expect_identical(abandon(h, 1L), "abandoned") # never started: trimmed
  expect_null(nxt(h, 1L))
  # an exhausted runner's word stays RUNNING for collect
  expect_null(nxt(h, 0L))
  expect_identical(claim(h, 0L)[["state"]], "running")
})

test_that("the lost set is the issued range minus collected histories", {
  h <- stage_h(10, 1) # 10 morsels, 1 element each
  nxt(h, 0L, k = 3) # issue morsels 0-2
  nxt(h, 1L, k = 3) # issue morsels 3-5
  # completed: morsels 0-1 and 4 — morsels 2-3 and 5 report lost
  elts <- .Call(mizu:::mizu_map_lost, h, list(list(c(0, 4), c(2, 1))))
  expect_identical(elts, cbind(lo = c(3, 6), hi = c(4, 6)))
  # no surviving history: the whole issued range, clamped to n
  h2 <- stage_h(10, 4) # morsels [1,4] [5,8] [9,10]
  nxt(h2, 0L, k = 3)
  expect_identical(
    .Call(mizu:::mizu_map_lost, h2, list()),
    cbind(lo = 1, hi = 10)
  )
  expect_error(
    .Call(mizu:::mizu_map_lost, h, list(list(1))),
    "invalid map batch history"
  )
})

test_that("reset re-arms every CLAIM word under a bumped generation", {
  h <- stage_h(6, 1)
  nxt(h, k = 6)
  abandon(h, 1L) # exhausted: trims
  .Call(mizu:::mizu_map_cancel_set, h)
  gen2 <- .Call(mizu:::mizu_map_reset, h)
  expect_identical(gen2, 1)
  i <- minfo(h)
  expect_identical(i[["generation"]], 1)
  expect_identical(i[["cursor"]], 0)
  expect_false(i[["cancel"]])
  for (r in c(0L, 1L, 5L)) {
    cs <- claim(h, r)
    expect_identical(cs[["state"]], "idle")
    expect_identical(cs[["generation"]], 1)
  }
  # a stale payload from the prior run fails its first-call CAS against
  # the re-armed word — NULL before any issue, cursor untouched
  expect_null(nxt(h, 0L, gen = 0, k = 2))
  expect_identical(minfo(h)[["cursor"]], 0)
  expect_identical(claim(h, 0L)[["state"]], "idle")
  b <- nxt(h, 0L, gen = 1, k = 2)
  expect_identical(b[[1L]], 0)
  expect_identical(claim(h, 0L)[["state"]], "running")
  # any non-current generation is fenced, not just the previous one
  expect_null(nxt(h, 1L, gen = 99, k = 2))
})

test_that("batch sizing grows <=2x toward the target and settles", {
  skip_on_cran() # the exact batch sizes ride a 1-2 ulp floating-point margin
  h <- stage_h(1e6, 1)
  t <- 0
  b <- anxt(h, t)
  expect_identical(b[[2L]], 1) # first batch k = 1
  cost <- 8e-6
  ks <- numeric(8)
  for (i in seq_along(ks)) {
    t <- t + b[[2L]] * cost
    b <- anxt(h, t)
    ks[i] <- b[[2L]]
  }
  expect_identical(
    ks,
    pmin(
      2^seq_along(ks),
      floor(test_constants[["MIZU_MORSEL_T_TARGET"]] / cost),
      test_constants[["MIZU_MORSEL_BATCH_CAP"]]
    )
  )
})

test_that("cheap morsels ramp to the batch cap; overshoot shrinks at once", {
  h <- stage_h(1e6, 1)
  t <- 0
  b <- anxt(h, t)
  cost <- 1e-7
  cap <- test_constants[["MIZU_MORSEL_BATCH_CAP"]]
  expect_gt(test_constants[["MIZU_MORSEL_T_TARGET"]] / cost, cap)
  for (i in 1:8) {
    t <- t + b[[2L]] * cost
    b <- anxt(h, t)
  }
  expect_identical(b[[2L]], as.numeric(cap))
  t <- t + b[[2L]] * 100e-3 # abrupt cost jump
  b <- anxt(h, t)
  expect_identical(b[[2L]], 1)
})

test_that("the sizing ramp resets to k = 1 at a run boundary", {
  h <- stage_h(1e6, 1)
  t <- 0
  b <- anxt(h, t)
  for (i in 1:6) {
    t <- t + b[[2L]] * 1e-6
    b <- anxt(h, t)
  }
  expect_gt(b[[2L]], 1)
  .Call(mizu:::mizu_map_reset, h)
  b <- anxt(h, t, gen = 1) # new run, same ctx: fresh ramp
  expect_identical(b[[2L]], 1)
})

test_that("an all-busy publish rings the doorbell; help_once consumes and restores", {
  p <- pool_pair()
  # no worker is ever parked in the in-process harness, so a submit's
  # wake finds an empty mask and rings the bell
  h1 <- mizu_submit(p[["ctrl"]], quote(1L))
  expect_true(mizu_pool_dump(p[["ctrl"]])[["help"]])
  h2 <- mizu_submit(p[["ctrl"]], quote(2L))
  # one help beat: claim + execute one entry, then restore the bell for
  # the entry still queued (clear -> re-check -> restore)
  expect_true(.Call(mizu:::mizu_pool_help_once, p[["wk"]]))
  expect_true(mizu_pool_dump(p[["ctrl"]])[["help"]])
  expect_identical(mizu_collect(h1), 1L)
  expect_true(.Call(mizu:::mizu_pool_help_once, p[["wk"]]))
  expect_false(mizu_pool_dump(p[["ctrl"]])[["help"]]) # nothing queued: stays clear
  expect_identical(mizu_collect(h2), 2L)
  expect_false(.Call(mizu:::mizu_pool_help_once, p[["wk"]]))
  pool_end(p)
})

test_that("mizu_map_next consumes pool signals: help flag, skip rule, shutdown", {
  p <- pool_pair()
  sig <- .Call(mizu:::mizu_pool_signals, p[["wk"]])
  h <- stage_h(1e4, 1)
  b <- .Call(mizu:::mizu_map_next, h, 0L, 0, sig, NULL, 0)
  expect_identical(b[[5L]], 0) # quiet pool: no help flag
  mizu_submit(p[["ctrl"]], quote(1L)) # all busy: bell rings
  b <- .Call(mizu:::mizu_map_next, h, 0L, 0, sig, NULL, 1e-6)
  expect_identical(b[[5L]], 1)
  expect_identical(b[[2L]], 2) # this interval still updated
  # the two intervals below contain (nominal) foreign-task time: the cost
  # estimate must not absorb them — growth continues off the old estimate
  # instead of collapsing to k = 1 against the huge elapsed times
  b <- .Call(mizu:::mizu_map_next, h, 0L, 0, sig, NULL, 0.5)
  expect_identical(b[[2L]], 4)
  b <- .Call(mizu:::mizu_map_next, h, 0L, 0, sig, NULL, 1.0)
  expect_identical(b[[2L]], 8)
  # shutdown observed at the next transition: NULL, mid-cursor
  .Call(mizu:::mizu_pool_destroy, p[["ctrl"]])
  expect_null(.Call(mizu:::mizu_map_next, h, 0L, 0, sig, NULL, 1.1))
  .Call(mizu:::mizu_pool_leave, p[["wk"]])
})

test_that("mizu_map_next validates the pool-signal handle", {
  p <- pool_pair()
  on.exit(pool_end(p))
  h <- stage_h(1e4, 1)
  expect_error(
    .Call(mizu:::mizu_map_next, h, 0L, 0, p[["wk"]], NULL, 0),
    "pool-signal"
  )
})

test_that("mizu_map_lost validates the history shapes", {
  h <- stage_h(10, 1)
  expect_error(
    .Call(mizu:::mizu_map_lost, h, 42),
    "invalid map batch history"
  )
  expect_error(
    .Call(mizu:::mizu_map_lost, h, list(list(c(0, 100), c(1, 1)))),
    "invalid map batch history"
  )
})
