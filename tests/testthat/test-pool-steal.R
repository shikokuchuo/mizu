# The work-seeking tiers over the in-process harness: Chase-Lev deque mechanics
# (owner LIFO pop, thief FIFO steal), REAPING consumption of an orphaned
# deque, and the fairness tick. Deques are populated with pool_pull — the
# test stand-in for a nested submit — so every claim here is
# deterministic: a worker runs only when the test steps it.

test_that("the owner pops its deque LIFO down to the last-element CAS", {
  p <- pool_pair(workers = 1L, max_submitters = 1L)
  ta <- mizu_submit(p[["ctrl"]], "a")
  tb <- mizu_submit(p[["ctrl"]], "b")
  tc <- mizu_submit(p[["ctrl"]], "c")
  expect_identical(pool_pull(p, 3L), 3L)
  st <- mizu_pool_info(p[["ctrl"]])
  expect_identical(st[["injection"]], 0)
  expect_identical(st[["deque"]], 3)

  # bottom order is claim order a, b, c: pops surface c first
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(tc, timeout = 5), "c")
  expect_s3_class(mizu_collect(ta, timeout = 0), "mizu_timeout")
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(tb, timeout = 5), "b")
  # the final pop is the last element: the owner wins the top CAS
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(ta, timeout = 5), "a")
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 0)
  pool_end(p)
})

test_that("an idle worker steals from a peer's deque top", {
  p <- pool_pair(workers = 2L, max_submitters = 1L)
  ta <- mizu_submit(p[["ctrl"]], "a")
  tb <- mizu_submit(p[["ctrl"]], "b")
  expect_identical(pool_pull(p, 2L), 2L)

  # the thief takes the top — the FIFO end — while the owner keeps b
  expect_identical(pool_step(p, wk = p[["wks"]][[2L]]), 1L)
  expect_identical(mizu_collect(ta, timeout = 5), "a")
  expect_s3_class(mizu_collect(tb, timeout = 0), "mizu_timeout")
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], c(1, 0))
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(tb, timeout = 5), "b")
  pool_end(p)
})

test_that("a leaving worker's deque is consumed in place: REAPING to FREE", {
  p <- pool_pair(workers = 2L, max_submitters = 1L)
  ta <- mizu_submit(p[["ctrl"]], "a")
  tb <- mizu_submit(p[["ctrl"]], "b")
  expect_identical(pool_pull(p, 2L), 2L)
  .Call(mizu:::mizu_pool_leave, p[["wk"]])
  expect_identical(
    mizu_pool_info(p[["ctrl"]])[["workers"]],
    c("reaping", "live")
  )

  # the survivor drains the orphaned deque through the ordinary steal path;
  # observing it drained returns the slot to FREE
  expect_identical(pool_step(p, wk = p[["wks"]][[2L]]), 1L)
  expect_identical(pool_step(p, wk = p[["wks"]][[2L]]), 1L)
  expect_identical(mizu_collect(ta, timeout = 5), "a")
  expect_identical(mizu_collect(tb, timeout = 5), "b")
  expect_identical(mizu_pool_info(p[["ctrl"]])[["workers"]], c("free", "live"))
  pool_end(p)
})

test_that("a leaving worker with an empty deque frees its slot directly", {
  p <- pool_pair(workers = 2L, max_submitters = 1L)
  .Call(mizu:::mizu_pool_leave, p[["wk"]])
  expect_identical(mizu_pool_info(p[["ctrl"]])[["workers"]], c("free", "live"))
  pool_end(p)
})

test_that("the fairness tick claims injection ahead of local work", {
  p <- pool_pair(
    workers = 1L,
    max_submitters = 1L,
    injection_cap = 128L,
    per_worker_cap = 128L,
    result_slots = 128L
  )
  tick <- test_constants[["MIZU_FAIRNESS_TICK"]]
  local <- lapply(seq_len(tick), function(i) mizu_submit(p[["ctrl"]], i, i = i))
  expect_identical(pool_pull(p, tick), tick)
  ext <- mizu_submit(p[["ctrl"]], "external")

  # the tick's full scan takes the ring entry ahead of the last local entry
  for (i in seq_len(tick - 1L)) {
    expect_identical(pool_step(p), 1L)
  }
  expect_s3_class(mizu_collect(ext, timeout = 0), "mizu_timeout")
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(ext, timeout = 5), "external")
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 1)
  while (pool_step(p) == 1L) {
    NULL
  }
  pool_end(p)
})

test_that("pull stops at deque capacity and leaves the rest queued", {
  p <- pool_pair(
    workers = 1L,
    max_submitters = 1L,
    injection_cap = 128L,
    per_worker_cap = 4L,
    result_slots = 128L
  )
  tasks <- lapply(1:6, function(i) mizu_submit(p[["ctrl"]], i, i = i))
  expect_identical(pool_pull(p, 6L), 4L)
  st <- mizu_pool_info(p[["ctrl"]])
  expect_identical(st[["deque"]], 4)
  expect_identical(st[["injection"]], 2)
  while (pool_step(p) == 1L) {
    NULL
  }
  for (i in 1:6) {
    expect_identical(mizu_collect(tasks[[i]], timeout = 5), i)
  }
  pool_end(p)
})
