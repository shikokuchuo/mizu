# mizu_current_pool(): the runtime-owned accessor for the evaluating
# worker's own pool handle. `NULL` outside a task is a state, not an
# error — pinned by the save/restore in the C exec hook, exercised in
# process by the pool_pair()/pool_step() harness.

test_that("mizu_current_pool() is NULL outside a task", {
  expect_null(mizu_current_pool())
})

test_that("an erroring stepped task restores the current pool", {
  p <- pool_pair()
  on.exit(pool_end(p))
  t <- mizu_submit(p[["ctrl"]], stop("task boom"))
  expect_identical(pool_step(p), 1L)
  expect_null(mizu_current_pool())
  expect_error(mizu_collect(t, timeout = 5), "task boom")
})

test_that("an infrastructure error does not strand the current pool", {
  p <- pool_pair()
  on.exit(pool_end(p))
  mizu_pool_trace(p[["wk"]], function(event, id) {
    if (event == "done") stop("hook boom")
  })
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), 42L)
    mizu_collect(s, timeout = 5)
  })
  expect_error(pool_step(p), class = "mizu_error")
  expect_null(mizu_current_pool())
  mizu_pool_trace(p[["wk"]], NULL)
})

test_that("mizu_current_pool() does not stick after a stepped task", {
  p <- pool_pair()
  t <- mizu_submit(p[["ctrl"]], 1 + 1)
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), 2)
  expect_null(mizu_current_pool())
  pool_end(p)
})

test_that("a task sees a pool handle that submits onto its worker's deque", {
  p <- pool_pair()
  t <- mizu_submit(p[["ctrl"]], {
    pool <- mizu_current_pool()
    s <- mizu_submit(pool, "nested")
    list(
      is_pool = inherits(pool, "mizu_pool"),
      deque = mizu_pool_info(pool)[["deque"]],
      value = mizu_collect(s, timeout = 5)
    )
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(
    mizu_collect(t, timeout = 5),
    list(is_pool = TRUE, deque = 1, value = "nested")
  )
  pool_end(p)
})
