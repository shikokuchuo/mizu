# Worker-side nested submit and collect-time help mode over the in-process
# harness. Tasks read their worker's handle from mizu_current_pool();
# nested submits land on the worker's own deque (or run inline when it is
# full) and allocate result slots from a lazily claimed submitter slot. A
# worker blocked in collect helps — pops its own bottom, steals — instead
# of parking, which is what makes every wait here deterministic and
# single-stepped.

test_that("a direct nested submit lands on the deque and help-collects", {
  p <- pool_pair()
  sub <- mizu_submit(p[["wk"]], "direct")
  st <- mizu_pool_info(p[["ctrl"]])
  expect_identical(st[["deque"]], 1)
  # the worker claimed a submitter slot on first nested use
  expect_identical(sum(st[["submitters"]] == "live"), 2L)
  # a poll collect makes progress through help mode: pop, execute, return
  expect_identical(mizu_collect(sub, timeout = 0), "direct")
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 0)
  pool_end(p)
})

test_that("help mode runs non-awaited work queued above the awaited entry", {
  p <- pool_pair()
  a <- mizu_submit(p[["wk"]], "a")
  b <- mizu_submit(p[["wk"]], "b")
  # collecting a pops LIFO: b executes first, then a publishes
  expect_identical(mizu_collect(a, timeout = 0), "a")
  expect_identical(mizu_collect(b, timeout = 0), "b")
  pool_end(p)
})

test_that("a task submits and collects a nested subtask in one step", {
  p <- pool_pair()
  t <- mizu_submit(
    p[["ctrl"]],
    {
      s <- mizu_submit(mizu_current_pool(), x + 1L, x = x)
      mizu_collect(s, timeout = 5) * 2L
    },
    x = 20L
  )
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), 42L)
  pool_end(p)
})

test_that("a nested collect leaves the outer task's result policy intact", {
  p <- pool_pair()
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), x * 2, x = 21L)
    mizu_collect(s, timeout = 5)
    list(a = 1, b = "x")
  })
  expect_identical(pool_step(p), 1L)
  # the codec-tier list crosses privately: the nested exec kept its own
  # identity word off the outer task's
  expect_identical(mizu_collect(t, timeout = 5), list(a = 1, b = "x"))
  pool_end(p)
})

test_that("a task batch-submits nested subtasks in one step", {
  p <- pool_pair()
  t <- mizu_submit(
    p[["ctrl"]],
    {
      ts <- mizu_submit_batch(
        mizu_current_pool(),
        list(quote(x + 1L), quote(x * 2L)),
        x = x
      )
      unlist(mizu_collect_all(ts, timeout = 5))
    },
    x = 10L
  )
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), c(11L, 20L))
  pool_end(p)
})

test_that("a full deque runs nested subtasks inline (work-first)", {
  p <- pool_pair(per_worker_cap = 2L, max_submitters = 2L, result_slots = 64L)
  t <- mizu_submit(p[["ctrl"]], {
    subs <- lapply(1:4, function(i) {
      mizu_submit(mizu_current_pool(), i * 10L, i = i)
    })
    sum(vapply(subs, function(s) mizu_collect(s, timeout = 5), integer(1)))
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), 100L)
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  pool_end(p)
})

test_that("help mode contains an erroring subtask at its own boundary", {
  p <- pool_pair()
  # the subtask's error must publish as the subtask's ERR result and
  # re-signal at the nested collect — never escape into the outer task's
  # frames, whose own result stays OK
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), stop("sub boom"))
    paste(
      "caught:",
      tryCatch(mizu_collect(s, timeout = 5), error = conditionMessage)
    )
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), "caught: sub boom")
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  pool_end(p)
})

test_that("a full deque's inline execution contains subtask errors", {
  p <- pool_pair(per_worker_cap = 2L, max_submitters = 2L, result_slots = 64L)
  # the first two subtasks queue, the rest run inline at submit: both
  # execution paths contain the error at the subtask boundary
  t <- mizu_submit(p[["ctrl"]], {
    subs <- lapply(
      1:4,
      function(i) mizu_submit(mizu_current_pool(), stop("boom ", i), i = i)
    )
    vapply(
      subs,
      function(s) {
        tryCatch(mizu_collect(s, timeout = 5), error = conditionMessage)
      },
      ""
    )
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), paste("boom", 1:4))
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  pool_end(p)
})

test_that("a task error after nested activity publishes to its own slot", {
  p <- pool_pair()
  # the inner execute retires the worker's shm announce: the unwind path
  # must publish from the process-local claim identity, not the announce
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), "inner ok")
    if (!identical(mizu_collect(s, timeout = 5), "inner ok")) {
      stop("inner collect mismatch")
    }
    stop("outer boom")
  })
  expect_identical(pool_step(p), 1L)
  err <- tryCatch(mizu_collect(t, timeout = 5), error = identity)
  expect_s3_class(err, "simpleError")
  expect_identical(conditionMessage(err), "outer boom")
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  pool_end(p)
})

test_that("nested result publication stays inside its task boundary", {
  skip_if_no_test_hooks()
  p <- pool_pair()
  on.exit({
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    pool_end(p)
  })
  value <- list(structure(quote(a + b), pad = strrep("x", 2048)))
  t <- mizu_submit(
    p[["ctrl"]],
    {
      s <- mizu_submit(mizu_current_pool(), identity(value), value = value)
      .Call(mizu:::mizu_test_stage_bytes_fail, 1L)
      tryCatch(mizu_collect(s, timeout = 5), error = conditionMessage)
    },
    value = value
  )
  expect_identical(pool_step(p), 1L)
  result <- mizu_collect(t, timeout = 5)
  expect_match(result, "cannot create payload region", fixed = TRUE)
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
  t2 <- mizu_submit(p[["ctrl"]], 42L)
  pool_step(p)
  expect_identical(mizu_collect(t2, timeout = 5), 42L)
})

test_that("a nested ERR fallback stays within its boundary", {
  skip_if_no_test_hooks()
  p <- pool_pair(slot_size = 128L)
  on.exit({
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    tryCatch(pool_end(p), error = function(e) NULL)
  })
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), stop("inner boom"))
    .Call(mizu:::mizu_test_stage_bytes_fail, 1L)
    mizu_collect(s, timeout = 5)
  })
  expect_error(pool_step(p))
  .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
  tryCatch(pool_end(p), error = function(e) NULL)
})

test_that("keeper reservation is deferred to retained results", {
  skip_if_no_test_hooks()
  p <- pool_pair()
  on.exit({
    .Call(mizu:::mizu_test_rk_fail, FALSE)
    tryCatch(pool_end(p), error = function(e) NULL)
  })
  t <- mizu_submit(p[["ctrl"]], 42L)
  .Call(mizu:::mizu_test_rk_fail, TRUE)
  expect_identical(pool_step(p), 1L)
  expect_identical(.Call(mizu:::mizu_test_rk_fail, FALSE), TRUE)
  expect_identical(mizu_collect(t, timeout = 5), 42L)
  t2 <- mizu_submit(p[["ctrl"]], numeric(100000))
  .Call(mizu:::mizu_test_rk_fail, TRUE)
  expect_error(pool_step(p))
  .Call(mizu:::mizu_test_rk_fail, FALSE)
  tryCatch(pool_end(p), error = function(e) NULL)
})

test_that("a nested ERR reserve failure is infrastructure", {
  skip_if_no_test_hooks()
  p <- pool_pair(slot_size = 128L)
  on.exit({
    .Call(mizu:::mizu_test_rk_fail, FALSE)
    tryCatch(pool_end(p), error = function(e) NULL)
  })
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), stop("inner boom"))
    .Call(mizu:::mizu_test_rk_fail, TRUE)
    mizu_collect(s, timeout = 5)
  })
  expect_error(pool_step(p))
  .Call(mizu:::mizu_test_rk_fail, FALSE)
  tryCatch(pool_end(p), error = function(e) NULL)
})

test_that("a post-publish nested trace error is infrastructure", {
  p <- pool_pair()
  mizu_pool_trace(p[["wk"]], function(event, id) {
    if (event == "done") stop("hook boom")
  })
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), 42L)
    mizu_collect(s, timeout = 5)
  })
  expect_error(pool_step(p))
  mizu_pool_trace(p[["wk"]], NULL)
  pool_end(p)
})

test_that("a contained foreign result failure clears the result policy", {
  skip_if_no_test_hooks()
  p <- pool_pair()
  on.exit({
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    pool_end(p)
  })
  spec <- mizu_call("base::identity", as.list(seq_len(100L)))
  t <- mizu_submit(
    p[["ctrl"]],
    {
      s <- .Call(
        mizu:::mizu_pool_submit_spec,
        mizu_current_pool(),
        spec,
        Inf,
        c(3L, 0L)
      )
      .Call(mizu:::mizu_test_stage_bytes_fail, 1L)
      tryCatch(mizu_collect(s, timeout = 5), error = function(e) quote(a + b))
    },
    spec = spec
  )
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), quote(a + b))
  .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
  t2 <- mizu_submit(p[["ctrl"]], 42L)
  pool_step(p)
  expect_identical(mizu_collect(t2, timeout = 5), 42L)
})

test_that("a cancelled nested error consumes its claim", {
  skip_if_no_test_hooks()
  p <- pool_pair()
  on.exit({
    .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
    .Call(mizu:::mizu_test_cancel_result, FALSE)
    pool_end(p)
  })
  value <- list(structure(quote(a + b), pad = strrep("x", 2048)))
  t <- mizu_submit(
    p[["ctrl"]],
    {
      s <- mizu_submit(mizu_current_pool(), identity(value), value = value)
      .Call(mizu:::mizu_test_cancel_result, TRUE)
      .Call(mizu:::mizu_test_stage_bytes_fail, 1L)
      tryCatch(mizu_collect(s, timeout = 5), error = conditionMessage)
    },
    value = value
  )
  expect_identical(pool_step(p), 1L)
  result <- mizu_collect(t, timeout = 5)
  expect_match(result, "cancelled|already collected", perl = TRUE)
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  .Call(mizu:::mizu_test_stage_bytes_fail, 0L)
  .Call(mizu:::mizu_test_cancel_result, FALSE)
  t2 <- mizu_submit(p[["ctrl"]], 42L)
  pool_step(p)
  expect_identical(mizu_collect(t2, timeout = 5), 42L)
})

test_that("classed conditions survive help-mode containment", {
  p <- pool_pair()
  cond <- structure(
    list(message = "typed sub", call = NULL),
    class = c("mizu_test_error", "error", "condition")
  )
  t <- mizu_submit(
    p[["ctrl"]],
    {
      s <- mizu_submit(mizu_current_pool(), stop(cond), cond = cond)
      tryCatch(mizu_collect(s, timeout = 5), mizu_test_error = function(e) {
        paste("typed:", conditionMessage(e))
      })
    },
    cond = cond
  )
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), "typed: typed sub")
  pool_end(p)
})

test_that("help mode flattens a hostile condition at the in-band publish", {
  p <- pool_pair()
  # the subtask errors with a field that cannot cross (an environment):
  # executed by the outer task's own collect in help mode, its ERR publish
  # is the in-band site — the field is dropped and named, never staged
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), {
      stop(structure(
        list(message = "typed sub", call = NULL, payload = new.env()),
        class = c("mizu_test_error", "error", "condition")
      ))
    })
    tryCatch(
      mizu_collect(s, timeout = 5),
      mizu_test_error = function(e) {
        paste(conditionMessage(e), e[["dropped_fields"]])
      }
    )
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), "typed sub payload")
  pool_end(p)
})

test_that("nested collect helps through recursion past the depth limit", {
  skip_on_cran() # deep nested help-collect levels on one C stack
  depth <- test_constants[["MIZU_HELP_DEPTH_LIMIT"]]
  p <- pool_pair(max_submitters = 2L, result_slots = 128L)
  # each level nested-submits the next and collects it: help depth climbs
  # past the limit, where only ownerless work — here the own deque bottom
  # holding the child — remains eligible
  countdown <- function(m, f, p) {
    if (m <= 0L) {
      return(0L)
    }
    s <- mizu_submit(p, f(m, f, mizu_current_pool()), m = m - 1L, f = f)
    mizu_collect(s, timeout = 5) + 1L
  }
  environment(countdown) <- globalenv()
  t <- mizu_submit(
    p[["ctrl"]],
    f(m, f, mizu_current_pool()),
    m = depth + 8L,
    f = countdown
  )
  expect_identical(pool_step(p), 1L)
  expect_identical(mizu_collect(t, timeout = 5), depth + 8L)
  pool_end(p)
})

test_that("a cancelled nested entry frees at its later pop", {
  p <- pool_pair()
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), "never runs")
    mizu_cancel(s)
    tryCatch(mizu_collect(s, timeout = 5), error = conditionMessage)
  })
  expect_identical(pool_step(p), 1L)
  expect_identical(
    mizu_collect(t, timeout = 5),
    "mizu: task cancelled or pool stopped"
  )
  # the cancelled entry still queues on the deque; the next pop frees it
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 1)
  expect_identical(pool_step(p), 1L)
  expect_identical(
    unname(mizu_pool_info(p[["ctrl"]])[["tasks"]]),
    rep(0L, 7L)
  )
  pool_end(p)
})

test_that("a full submitter registry surfaces as the nested task's error", {
  p <- pool_pair(max_submitters = 1L) # the controller holds the only slot
  t <- mizu_submit(p[["ctrl"]], {
    s <- mizu_submit(mizu_current_pool(), 1L)
    mizu_collect(s, timeout = 5)
  })
  expect_identical(pool_step(p), 1L)
  err <- tryCatch(mizu_collect(t, timeout = 5), error = identity)
  expect_s3_class(err, "error")
  expect_match(conditionMessage(err), "submitter registry full")
  pool_end(p)
})

test_that("mizu_pool_dump snapshots registries, deques, and result slots", {
  p <- pool_pair(workers = 2L, max_submitters = 2L)
  t1 <- mizu_submit(p[["ctrl"]], "queued")
  s1 <- mizu_submit(p[["wk"]], "nested")
  d <- mizu_pool_dump(p[["ctrl"]])
  prefix <- if (.Platform[["OS.type"]] == "windows") {
    "Local\\mizu_"
  } else {
    "/mizu_"
  }
  expect_true(startsWith(d[["name"]], prefix))
  expect_false(d[["shutdown"]])
  expect_identical(d[["workers"]][["slot"]], 0:1)
  expect_identical(d[["workers"]][["status"]], c("live", "live"))
  expect_identical(d[["workers"]][["park_state"]], c("running", "running"))
  expect_identical(d[["workers"]][["parked"]], c(FALSE, FALSE))
  expect_identical(
    d[["workers"]][["bottom"]] - d[["workers"]][["top"]],
    c(1, 0)
  )
  expect_identical(d[["workers"]][["in_flight"]], c(-1L, -1L))
  expect_identical(d[["submitters"]][["status"]], c("live", "live"))
  expect_identical(d[["submitters"]][["queued"]], c(1, 0))
  expect_identical(d[["submitters"]][["rs_start"]], c(0L, 32L))
  expect_identical(nrow(d[["tasks"]]), 2L)
  expect_identical(d[["tasks"]][["status"]], c("pending", "pending"))
  expect_identical(d[["tasks"]][["worker"]], c(-1L, -1L))
  while (pool_step(p) == 1L) {
    NULL
  }
  expect_identical(mizu_collect(t1, timeout = 5), "queued")
  expect_identical(mizu_collect(s1, timeout = 0), "nested")
  expect_identical(nrow(mizu_pool_dump(p[["ctrl"]])[["tasks"]]), 0L)
  pool_end(p)
})

test_that("a worker's nested batch attaches accepted handles to a mid-batch raise", {
  p <- pool_pair()
  on.exit(pool_end(p))
  n <- 0L
  mizu_pool_trace(p[["wk"]], function(event, id) {
    n <<- n + 1L
    if (n == 2L) stop("trace boom")
  })
  err <- expect_error(
    mizu_submit_batch(p[["wk"]], list(quote(1 + 1), quote(2 + 2))),
    "trace boom"
  )
  mizu_pool_trace(p[["wk"]])
  expect_s3_class(err, "simpleError")
  expect_length(err$accepted, 1L)
  expect_s3_class(err$accepted[[1L]], "mizu_task")
  # the accepted task sits on the worker's own deque: no wake is owed to
  # anyone, and the worker's help-mode collect runs it
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 1)
  expect_identical(mizu_collect(err$accepted[[1L]], timeout = 0), 2)
  expect_identical(mizu_pool_info(p[["ctrl"]])[["deque"]], 0)
  # the worker's handle still batches after the raise
  ts <- mizu_submit_batch(p[["wk"]], list(quote(3 + 3), quote(4 + 4)))
  expect_identical(mizu_collect_all(ts, timeout = 0), list(6, 8))
})
