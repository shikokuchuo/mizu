results <- list()

note <- function(scenario, framework, value, unit) {
  cat(sprintf(
    "  %-20s %12s %s\n",
    framework,
    formatC(value, format = "f", digits = 1, big.mark = ","),
    unit
  ))
  results[[length(results) + 1L]] <<-
    data.frame(
      scenario = scenario,
      framework = framework,
      value = value,
      unit = unit
    )
}

# f() is one rep of `ops` operations, reported per operation or as a rate.
# Keep the measured loop inline in f — one closure call is 0.04 us, not
# nothing against a 1 us row, so there is deliberately no helper for it.
note_us <- function(
  scenario,
  framework,
  ops,
  f,
  unit = "us/task",
  mark = mark_ms
) {
  note(scenario, framework, mark(f) * 1000 / ops, unit)
}

note_rate <- function(scenario, framework, ops, f, unit = "tasks/s") {
  note(scenario, framework, ops / mark_ms(f) * 1000, unit)
}

warmup <- function(f, n = 200L) {
  for (i in seq_len(n)) {
    f()
  }
}

pipeline <- function(fire, reap, n) {
  ts <- vector("list", n)
  for (i in seq_len(n)) {
    ts[[i]] <- fire()
  }
  for (i in seq_len(n)) {
    reap(ts[[i]])
  }
}

result_slot_share <- function(p) {
  info <- mizu_pool_info(p)
  info[["result_slots"]] %/% info[["max_submitters"]]
}

# args reaches mizu_pool, for the rows that size slots to the payload
with_pool <- function(workers, f, args = list()) {
  p <- do.call(mizu_pool, c(list(workers, max_submitters = 2L), args))
  on.exit(mizu_pool_stop(p))
  f(p)
}

with_channel <- function(expr, f, ...) {
  ch <- mizu_channel(expr, ...)
  on.exit(mizu_close(ch, timeout = 10))
  f(ch)
}

# The sentinel test sits behind the primitive is.object(): inherits() is an R
# closure costing ~0.25 us a call, which the per-message rows would otherwise
# carry as transport cost (a pool worker's loop is C). A classless payload
# never reaches it; a classed one (the frame rows) does.
echo_expr <- quote(
  repeat {
    x <- mizu_recv(ch, timeout = 30)
    if (is.object(x) && inherits(x, "mizu_sentinel")) {
      break
    }
    mizu_send(ch, x)
  }
)

# n is each payload's operation count per sample: enough for a sample of
# about 20 ms on the primary host
payloads <- list(
  list(size = 1e3, n = 8000L, args = list(slot_size = 16384L)),
  list(
    size = 1e5,
    n = 500L,
    args = list(
      injection_cap = 16L,
      per_worker_cap = 16L,
      result_slots = 4L
    )
  ),
  list(size = 1e6, n = 60L, args = list())
)

payload_label <- function(size) {
  sprintf("payload %s B", formatC(8 * size, format = "d", big.mark = ","))
}

# Rows and groups ---------------------------------------------------------------
#
# A row is one measured loop with its own setup and teardown. setup(state)
# returns list(run =, teardown =): run() is one sample of `ops` operations,
# always the same count, so every sample of a row measures the same workload.
# Keep the measured loop inline in run() — see note_us() above.
#
# A group is the rows that share process setup. open() builds the state its
# rows share (a pool, the input vector) and close() releases it; the rows run
# in order, so a row may depend on the state the rows before it left.
#
# The human reports (mizu-bench.R, mizu-mirai-bench.R) reduce a row through
# their own mark_ms(); dev/bench/run.R takes raw samples of the same closures
# for tools/bench.py. `rate` rows report ops per second, the rest us per op.
# `settled` rows are timed from a settled heap (mark_gc_ms).
#
# A row is tagged "core", the default `ab` set, only once an A/A run on the
# primary host has passed it at 20 pairs and the previous release has the API
# it measures (dev/design/tooling.md).

bench_row <- function(
  id,
  scenario,
  framework,
  unit,
  ops,
  setup,
  doc,
  tags = character(),
  rate = FALSE,
  settled = FALSE
) {
  list(
    id = id,
    scenario = scenario,
    framework = framework,
    unit = unit,
    ops = ops,
    setup = setup,
    doc = doc,
    tags = tags,
    rate = rate,
    settled = settled
  )
}

bench_group <- function(
  name,
  rows,
  open = function() NULL,
  close = function(state) NULL
) {
  list(name = name, rows = rows, open = open, close = close)
}

# a row's resource must not leak when the rest of its setup fails
guard <- function(teardown, expr) {
  tryCatch(expr, error = function(e) {
    teardown()
    stop(e)
  })
}

channel_row <- function(expr, body, ...) {
  function(state) {
    ch <- mizu_channel(expr, ...)
    teardown <- function() invisible(mizu_close(ch, timeout = 10))
    list(run = guard(teardown, body(ch)), teardown = teardown)
  }
}

foreign_channel_pair <- function(caps = 0L) {
  host <- .Call(
    mizu:::mizu_channel_create,
    quote(NULL),
    64L,
    256L,
    4096,
    FALSE
  )
  att <- .Call(
    mizu:::mizu_channel_attach,
    .Call(mizu:::mizu_channel_suffix, host),
    c(mizu:::mizu_consts[["MIZU_LANG_PYTHON"]], as.integer(caps))
  )
  peer <- att[[1L]]
  .Call(mizu:::mizu_channel_ready_set, peer, NULL)
  if (!.Call(mizu:::mizu_channel_ready_wait, host, 10)) {
    stop("channel peer not ready")
  }
  list(host = host, peer = peer)
}

foreign_channel_row <- function(caps, body) {
  function(state) {
    p <- foreign_channel_pair(caps)
    teardown <- function() {
      .Call(mizu:::mizu_channel_close_signal, p[["peer"]])
      on.exit(.Call(mizu:::mizu_channel_close, p[["peer"]], 5))
      invisible(.Call(mizu:::mizu_channel_close, p[["host"]], 5))
    }
    list(run = guard(teardown, body(p)), teardown = teardown)
  }
}

pool_row <- function(workers, body, args = list()) {
  function(state) {
    p <- do.call(mizu_pool, c(list(workers, max_submitters = 2L), args))
    teardown <- function() invisible(mizu_pool_stop(p))
    list(run = guard(teardown, body(p)), teardown = teardown)
  }
}

report_row <- function(row, state) {
  s <- row[["setup"]](state)
  on.exit(s[["teardown"]]())
  ms <- if (row[["settled"]]) mark_gc_ms(s[["run"]]) else mark_ms(s[["run"]])
  value <- if (row[["rate"]]) {
    row[["ops"]] / ms * 1000
  } else {
    ms * 1000 / row[["ops"]]
  }
  note(row[["scenario"]], row[["framework"]], value, row[["unit"]])
}

# after: named by row id, a function(state) run once that row has reported
report_group <- function(group, after = list()) {
  state <- group[["open"]]()
  on.exit(group[["close"]](state))
  for (row in group[["rows"]]) {
    report_row(row, state)
    hook <- after[[row[["id"]]]]
    if (!is.null(hook)) {
      hook(state)
    }
  }
  invisible(state)
}

group_sequential <- function(n = 40000L) {
  bench_group(
    "sequential",
    list(
      bench_row(
        "seq.channel",
        "sequential rt",
        "mizu channel",
        "us/rt",
        n,
        channel_row(
          echo_expr,
          function(ch) {
            warmup(function() {
              mizu_send(ch, 1L)
              mizu_recv(ch, 30)
            })
            function() {
              for (i in seq_len(n)) {
                mizu_send(ch, 1L)
                mizu_recv(ch, 30)
              }
            }
          },
          capacity = 1024L
        ),
        "send 1L to an echo peer and receive it back",
        c("core", "channel")
      ),
      bench_row(
        "seq.pool",
        "sequential rt",
        "mizu pool",
        "us/task",
        n,
        pool_row(1L, function(p) {
          warmup(function() mizu_collect(mizu_submit(p, 1L), timeout = 30))
          function() {
            for (i in seq_len(n)) {
              mizu_collect(mizu_submit(p, 1L), timeout = 30)
            }
          }
        }),
        "one worker, submit and collect of 1L",
        c("core", "pool"),
        settled = TRUE
      )
    )
  )
}

bench_sequential <- function() {
  report_group(group_sequential())
}

group_pipelined <- function(n = 10000L, k = 10L) {
  kb <- 4L * k
  bench_group(
    "pipelined",
    list(
      bench_row(
        "pipe.channel",
        "pipelined",
        "mizu channel",
        "rt/s",
        k * n,
        channel_row(echo_expr, function(ch) {
          stopifnot(n <= mizu_channel_info(ch)[["capacity"]])
          warmup(function() {
            mizu_send(ch, 1L)
            mizu_recv(ch, 30)
          })
          function() {
            for (j in seq_len(k)) {
              for (i in seq_len(n)) {
                mizu_send(ch, 1L)
              }
              for (i in seq_len(n)) {
                mizu_recv(ch, 30)
              }
            }
          }
        }),
        "send n of 1L to an echo peer, then receive n",
        c("core", "channel"),
        rate = TRUE
      ),
      # The peer echoes whole batches, the host sends and drains in
      # 4096-chunks. stream() is per cycle, not per message, so it stays.
      # A batched round trip is several times cheaper: more cycles a sample.
      bench_row(
        "pipe.channel_batch",
        "pipelined",
        "mizu channel batch",
        "rt/s",
        kb * n,
        channel_row(
          quote(
            repeat {
              xs <- mizu_recv_batch(ch, n = 4096L, timeout = 30)
              if (inherits(xs, "mizu_sentinel")) {
                break
              }
              mizu_send_batch(ch, xs)
            }
          ),
          function(ch) {
            batch <- as.list(rep(1L, 4096L))
            stream <- function(m) {
              sent <- 0L
              while (sent < m) {
                want <- min(4096L, m - sent)
                sent <- sent + mizu_send_batch(ch, batch[seq_len(want)])
              }
              got <- 0L
              while (got < m) {
                xs <- mizu_recv_batch(ch, 4096L, 30)
                if (inherits(xs, "mizu_sentinel")) {
                  stop("mizu channel batch: peer stopped echoing")
                }
                got <- got + length(xs)
              }
            }
            warmup(function() stream(100L))
            function() {
              for (j in seq_len(kb)) {
                stream(n)
              }
            }
          }
        ),
        "send_batch and recv_batch of 1L against a batch echo peer",
        c("core", "channel"),
        rate = TRUE
      ),
      # fire-n-then-collect needs result_slots / max_submitters >= n
      bench_row(
        "pipe.pool",
        "pipelined",
        "mizu pool",
        "tasks/s",
        k * n,
        pool_row(
          1L,
          function(p) {
            stopifnot(n <= result_slot_share(p))
            fire <- function() mizu_submit(p, 1L)
            reap <- function(t) mizu_collect(t, timeout = 30)
            warmup(function() reap(fire()))
            function() {
              for (j in seq_len(k)) {
                pipeline(fire, reap, n)
              }
            }
          },
          list(result_slots = 20480L)
        ),
        "one worker, submit n tasks of 1L then collect n",
        c("core", "pool"),
        rate = TRUE,
        settled = TRUE
      ),
      # exprs is built once outside the timed loop, as a real caller hoists it.
      bench_row(
        "pipe.pool_batch",
        "pipelined",
        "mizu pool batch",
        "tasks/s",
        k * n,
        pool_row(
          1L,
          function(p) {
            stopifnot(n <= result_slot_share(p))
            exprs <- as.list(rep(1L, n))
            warmup(function() {
              invisible(mizu_collect_all(
                mizu_submit_batch(p, exprs[seq_len(100L)]),
                timeout = 30
              ))
            })
            function() {
              for (j in seq_len(k)) {
                invisible(mizu_collect_all(
                  mizu_submit_batch(p, exprs),
                  timeout = 30
                ))
              }
            }
          },
          list(result_slots = 20480L)
        ),
        "one worker, submit_batch and collect_all of n tasks of 1L",
        c("core", "pool"),
        rate = TRUE,
        settled = TRUE
      )
    )
  )
}

bench_pipelined <- function(n = 10000L, k = 10L) {
  report_group(group_pipelined(n, k))
}

settle <- function(env, n) {
  while (env[["n"]] < n) {
    later::run_now(1)
  }
}

# Probation: neither row is core until it has passed its A/A run.
group_async <- function(n = 4000L, k = 10L) {
  tick <- function(env) {
    force(env)
    function(x) env[["n"]] <- env[["n"]] + 1L
  }
  bench_group(
    "async",
    list(
      bench_row(
        "async.pool",
        "event-driven",
        "mizu collect_async",
        "us/task",
        n,
        pool_row(1L, function(p) {
          got <- new.env()
          one <- function() {
            got[["n"]] <- 0L
            promises::then(mizu_collect_async(mizu_submit(p, 1L)), tick(got))
            settle(got, 1L)
          }
          warmup(one)
          function() {
            for (i in seq_len(n)) {
              one()
            }
          }
        }),
        "one worker, submit 1L and run the loop until its promise resolves",
        "pool",
        settled = TRUE
      ),
      bench_row(
        "async.pool_many",
        "event-driven",
        "mizu collect_async, many outstanding",
        "tasks/s",
        k * 1000L,
        pool_row(
          1L,
          function(p) {
            got <- new.env()
            burst <- function(m) {
              got[["n"]] <- 0L
              done <- tick(got)
              for (t in lapply(seq_len(m), function(i) mizu_submit(p, 1L))) {
                promises::then(mizu_collect_async(t), done)
              }
              settle(got, m)
            }
            warmup(function() burst(10L))
            function() {
              for (j in seq_len(k)) {
                burst(1000L)
              }
            }
          },
          list(result_slots = 2048L)
        ),
        "one worker, 1000 tasks of 1L with one pending promise each",
        "pool",
        rate = TRUE,
        settled = TRUE
      )
    )
  )
}

payload_ids <- c("payload.8KB", "payload.800KB", "payload.8MB")

# 8 KB rides in-slot on sized slots (RAWVEC, no spill); 800 KB and 8 MB
# spill on default slots — staged SHM_VEC (one layout write, a view at
# receive, REF back) over regions recycled through the producer's free
# list as the boundary collection releases consumer views.
group_payload <- function() {
  bench_group(
    "payload",
    unname(Map(
      function(pl, id) {
        size <- pl[["size"]]
        n <- pl[["n"]]
        bench_row(
          id,
          payload_label(size),
          "mizu pool",
          "us/task",
          n,
          pool_row(
            1L,
            function(p) {
              x <- runif(size)
              if (
                !identical(
                  mizu_collect(mizu_submit(p, x, x = x), timeout = 30),
                  x
                )
              ) {
                stop("pool roundtrip mismatch")
              }
              function() {
                for (i in seq_len(n)) {
                  mizu_collect(mizu_submit(p, x, x = x), timeout = 30)
                }
              }
            },
            pl[["args"]]
          ),
          sprintf(
            "one worker, identity task on a numeric vector of %s bytes",
            formatC(8 * size, format = "d", big.mark = ",")
          ),
          c("core", "pool", "payload")
        )
      },
      payloads,
      payload_ids
    ))
  )
}

bench_payload <- function() {
  report_group(group_payload())
}

group_fanout <- function(n = 2000L, k = 5L) {
  bench_group(
    "fanout",
    list(
      bench_row(
        "fanout.pool",
        "fan-out",
        "mizu pool",
        "tasks/s",
        k * n,
        pool_row(4L, function(p) {
          stopifnot(n <= result_slot_share(p))
          fire <- function() mizu_submit(p, sum(runif(2e3)))
          reap <- function(t) mizu_collect(t, timeout = 30)
          pipeline(fire, reap, n)
          function() {
            for (j in seq_len(k)) {
              pipeline(fire, reap, n)
            }
          }
        }),
        "four workers, submit n tasks of sum(runif(2e3)) then collect n",
        c("core", "pool"),
        rate = TRUE,
        settled = TRUE
      )
    )
  )
}

bench_fanout <- function(n = 2000L, k = 5L) {
  note_rate("fan-out", "in-process", n, function() {
    for (i in seq_len(n)) {
      sum(runif(2e3))
    }
  })
  report_group(group_fanout(n, k))
}

group_streaming <- function(n = 200000L, k = 10L) {
  bench_group(
    "streaming",
    list(
      bench_row(
        "stream.channel",
        "streaming",
        "mizu channel",
        "msg/s",
        k * n,
        # The peer counts arrivals and sends one receipt per n, so the same
        # channel serves the warm-up round and every sample.
        channel_row(
          bquote({
            total <- 0L
            repeat {
              xs <- mizu_recv_batch(ch, n = 4096L, timeout = 30)
              if (inherits(xs, "mizu_sentinel")) {
                break
              }
              total <- total + length(xs)
              if (total >= .(n)) {
                mizu_send(ch, total)
                total <- 0L
              }
            }
          }),
          function(ch) {
            batch <- as.list(rep(1L, 4096L))
            stream_round <- function() {
              sent <- 0L
              while (sent < n) {
                want <- min(4096L, n - sent)
                sent <- sent + mizu_send_batch(ch, batch[seq_len(want)])
              }
              if (!identical(mizu_recv(ch, 60), n)) {
                stop("stream count mismatch")
              }
            }
            stream_round()
            function() {
              for (j in seq_len(k)) {
                stream_round()
              }
            }
          }
        ),
        "one-way send_batch of 1L, one receipt per n messages",
        c("core", "channel"),
        rate = TRUE
      )
    )
  )
}

bench_streaming <- function(n = 200000L, k = 10L) {
  report_group(group_streaming(n, k))
}

group_arrow <- function(n = 1000L, k = 120L) {
  bench_group(
    "arrow",
    list(
      bench_row(
        "arrow.table_send",
        "Arrow table 100 x 3",
        "mizu channel",
        "us/send",
        n,
        channel_row(
          quote(
            repeat {
              x <- mizu_recv(ch, timeout = 30)
              if (inherits(x, "mizu_sentinel")) {
                break
              }
            }
          ),
          function(ch) {
            tab <- arrow::arrow_table(data.frame(
              x = runif(100),
              i = seq_len(100),
              s = rep(c("alpha", "beta", NA), length.out = 100)
            ))
            warmup(function() mizu_send(ch, tab))
            function() {
              for (i in seq_len(n)) {
                mizu_send(ch, tab)
              }
            }
          }
        ),
        "one-way send of a 100-row, three-column Arrow table",
        c("channel", "arrow"),
        settled = TRUE
      ),
      bench_row(
        "arrow.export_view_16m",
        "Arrow export 16 MiB",
        "mizu channel",
        "us/export",
        k,
        channel_row(
          quote({
            mizu_send(ch, runif(2^21))
            mizu_recv(ch, timeout = 600)
          }),
          function(ch) {
            view <- mizu_recv(ch, 60)
            export <- function() {
              nanoarrow::nanoarrow_pointer_release(mizu_as_arrow(view))
            }
            warmup(export)
            function() {
              for (i in seq_len(k)) {
                export()
              }
            }
          }
        ),
        "mizu_as_arrow() of a received 16 MiB double vector, released at once",
        c("channel", "arrow")
      )
    )
  )
}

foreign_string_row <- function(id, framework, caps, named = FALSE) {
  size <- 2000000L
  bench_row(
    id,
    "foreign string 2M",
    framework,
    "us/send",
    1L,
    foreign_channel_row(caps, function(p) {
      x <- sprintf("str-%08d", seq_len(size))
      if (named) {
        names(x) <- sprintf("name-%08d", seq_len(size))
      }
      mizu_send(p[["host"]], x)
      out <- mizu_recv(p[["peer"]], 60)
      view <- .Call(mizu:::mizu_zc_view_check, out)
      if (!identical(view, named || caps != 0L)) {
        stop("foreign string tier mismatch")
      }
      if (!identical(out, x)) {
        stop("foreign string roundtrip mismatch")
      }
      function() {
        mizu_send(p[["host"]], x)
        out <- mizu_recv(p[["peer"]], 60)
        if (
          !identical(out[[size]], x[[size]]) ||
            (named && !identical(names(out)[[size]], names(x)[[size]]))
        ) {
          stop("foreign string roundtrip mismatch")
        }
      }
    }),
    sprintf(
      "one-way send of a%s 2M-string character vector to a foreign peer",
      if (named) " named" else ""
    ),
    c("channel", "foreign", "string"),
    settled = TRUE
  )
}

group_foreign_string <- function() {
  caps <- mizu:::mizu_consts
  bench_group(
    "foreign_string",
    list(
      foreign_string_row(
        "foreign.string_inline",
        "mizu channel (foreign inline)",
        0L
      ),
      foreign_string_row(
        "foreign.string_mizs",
        "mizu channel (foreign MIZS)",
        caps[["MIZU_CAP_MIZS"]]
      )
    )
  )
}

# Probation: an older base declines the named shape at send time.
group_foreign_string_labeled <- function() {
  caps <- mizu:::mizu_consts
  bench_group(
    "foreign_string_labeled",
    list(
      foreign_string_row(
        "foreign.string_mizs_named",
        "mizu channel (foreign labeled MIZS)",
        bitwOr(
          caps[["MIZU_CAP_MIZS"]],
          bitwOr(caps[["MIZU_CAP_ATTRS"]], caps[["MIZU_CAP_LABELED_STR"]])
        ),
        named = TRUE
      )
    )
  )
}

# The four rows share one four-worker pool and run in this order: back-to-back
# maps hit the workers' cached map contexts, which is part of what they measure.
group_map <- function(n = 10000L, k = 50L) {
  map_row <- function(id, framework, body, doc) {
    bench_row(
      id,
      "map trivial f",
      framework,
      "us/elt",
      k * n,
      function(state) list(run = body(state), teardown = function() NULL),
      doc,
      c("core", "map")
    )
  }
  bench_group(
    "map",
    list(
      map_row(
        "map.plain",
        "mizu_map",
        function(state) {
          p <- state[["p"]]
          x <- state[["x"]]
          f <- state[["f"]]
          invisible(mizu_collect(mizu_map(p, x, f)))
          function() {
            for (j in seq_len(k)) {
              mizu_collect(mizu_map(p, x, f))
            }
          }
        },
        "four workers, mizu_map of v + 1 over n doubles"
      ),
      map_row(
        "map.template",
        "mizu_map template",
        function(state) {
          p <- state[["p"]]
          x <- state[["x"]]
          f <- state[["f"]]
          function() {
            for (j in seq_len(k)) {
              mizu_collect(mizu_map(p, x, f, .template = numeric(1)))
            }
          }
        },
        "the same map with .template = numeric(1)"
      ),
      # per-element L'Ecuyer-CMRG streams: the price of reproducibility
      map_row(
        "map.seed",
        "mizu_map .seed",
        function(state) {
          p <- state[["p"]]
          x <- state[["x"]]
          f <- state[["f"]]
          function() {
            for (j in seq_len(k)) {
              mizu_collect(mizu_map(p, x, f, .seed = 42L))
            }
          }
        },
        "the same map with .seed = 42L"
      ),
      # prepared: stage once, run many — per-run cost is submit + collect,
      # and back-to-back runs hit the workers' cached map contexts
      map_row(
        "map.prepared",
        "mizu_map_run prepared",
        function(state) {
          pmap <- mizu_map_prepare(state[["p"]], state[["x"]], state[["f"]])
          invisible(mizu_collect(mizu_map_run(pmap)))
          function() {
            for (j in seq_len(k)) {
              mizu_collect(mizu_map_run(pmap))
            }
          }
        },
        "mizu_map_run of the same map prepared once"
      )
    ),
    open = function() {
      f <- function(v) v + 1
      environment(f) <- .GlobalEnv
      list(
        p = mizu_pool(4L, max_submitters = 2L),
        x = runif(n),
        f = f
      )
    },
    close = function(state) invisible(mizu_pool_stop(state[["p"]]))
  )
}

group_map_spec_stream <- function(k = 16L) {
  bench_group(
    "mapspecstream",
    list(
      bench_row(
        "map.spec_stream_prepared",
        "map spec stream 256",
        "mizu_map prepared / one-shot",
        "us/map",
        k,
        function(state) {
          p <- state[["p"]]
          x <- state[["x"]]
          fn <- mizu_call("base::abs")
          pm <- tryCatch(
            mizu_map_prepare(
              p,
              x,
              fn,
              .stream = TRUE,
              .n_chunks = 256L
            ),
            error = function(e) {
              if (!grepl("cannot stream", conditionMessage(e), fixed = TRUE)) {
                stop(e)
              }
              NULL
            }
          )
          if (is.null(pm)) {
            invisible(mizu_collect(mizu_map(
              p,
              x,
              fn,
              .stream = TRUE,
              .n_chunks = 256L
            )))
            run <- function() {
              for (j in seq_len(k)) {
                invisible(mizu_collect(mizu_map(
                  p,
                  x,
                  fn,
                  .stream = TRUE,
                  .n_chunks = 256L
                )))
              }
            }
          } else {
            invisible(mizu_collect(mizu_map_run(pm)))
            run <- function() {
              for (j in seq_len(k)) {
                invisible(mizu_collect(mizu_map_run(pm)))
              }
            }
          }
          list(run = run, teardown = function() NULL)
        },
        "four workers, repeated raw-x spec streams; prepared when supported, one-shot on older bases",
        c("map", "spec", "stream")
      ),
      bench_row(
        "map.spec_stream_oneshot",
        "map spec stream 256 one-shot",
        "mizu_map one-shot",
        "us/map",
        k,
        function(state) {
          p <- state[["p"]]
          x <- state[["x"]]
          fn <- mizu_call("base::abs")
          invisible(mizu_collect(mizu_map(
            p,
            x,
            fn,
            .stream = TRUE,
            .n_chunks = 256L
          )))
          run <- function() {
            for (j in seq_len(k)) {
              invisible(mizu_collect(mizu_map(
                p,
                x,
                fn,
                .stream = TRUE,
                .n_chunks = 256L
              )))
            }
          }
          list(run = run, teardown = function() NULL)
        },
        "four workers, one-shot raw-x spec streams with transient slot reuse",
        c("map", "spec", "stream")
      )
    ),
    open = function() {
      x <- numeric(2048L)
      x[] <- seq_len(2048L)
      list(p = mizu_pool(4L, max_submitters = 2L), x = x)
    },
    close = function(state) invisible(mizu_pool_stop(state[["p"]]))
  )
}

bench_map_trivial <- function(
  extra_template = NULL,
  extra_after = NULL,
  n = 10000L,
  k = 50L
) {
  group <- group_map(n, k)
  open <- group[["open"]]
  group[["open"]] <- function() {
    state <- open()
    x <- state[["x"]]
    f <- state[["f"]]
    note_us(
      "map trivial f",
      "serial lapply",
      k * n,
      function() {
        for (j in seq_len(k)) {
          lapply(x, f)
        }
      },
      "us/elt"
    )
    state
  }
  hook <- function(extra) {
    if (is.null(extra)) {
      return(NULL)
    }
    function(state) extra(state[["p"]], state[["x"]], state[["f"]], n, k)
  }
  state <- report_group(
    group,
    after = list(
      map.template = hook(extra_template),
      map.prepared = hook(extra_after)
    )
  )
  invisible(list(x = state[["x"]], f = state[["f"]]))
}

# The registry dev/bench/run.R serves: the groups above at their default
# operation counts. A row joins it only when a batched sample of it estimates
# a mean per operation.
bench_registry <- function() {
  list(
    group_sequential(),
    group_pipelined(),
    group_async(),
    group_payload(),
    group_fanout(),
    group_streaming(),
    group_arrow(),
    group_foreign_string(),
    group_foreign_string_labeled(),
    group_map(),
    group_map_spec_stream()
  )
}

bench_map_compute <- function(n = 2000L) {
  g <- function(i) sum(runif(2e3))
  environment(g) <- .GlobalEnv

  note(
    "map ~10us tasks",
    "serial lapply",
    mark_ms(function() invisible(lapply(seq_len(n), g))),
    "ms wall"
  )

  with_pool(4L, function(p) {
    invisible(mizu_collect(mizu_map(p, seq_len(n), g)))
    note(
      "map ~10us tasks",
      "mizu_map",
      mark_ms(function() invisible(mizu_collect(mizu_map(p, seq_len(n), g)))),
      "ms wall"
    )
  })

  invisible(list(n = n, g = g))
}

bench_map_skewed <- function(n = 4000L) {
  # 1% of elements cost ~100x the rest, clustered at the head — fine
  # self-scheduled claims keep the workers level where a coarse static split
  # concentrates the heavy heads on one worker.
  xs <- seq_len(n) + 0
  h <- function(i) sum(runif(if (i <= 40) 2e5 else 200L))
  environment(h) <- .GlobalEnv

  with_pool(4L, function(p) {
    invisible(mizu_collect(mizu_map(p, xs, h)))
    note(
      "map skewed f",
      "mizu_map",
      mark_ms(function() mizu_collect(mizu_map(p, xs, h))),
      "ms wall"
    )
  })

  invisible(list(xs = xs, h = h))
}

print_summary <- function() {
  cat("\n== summary ==\n")
  df <- do.call(rbind, results)
  df <- df[order(match(df[["scenario"]], unique(df[["scenario"]]))), ]
  cat(
    sprintf(
      "  %-20s %-20s %12s %s\n",
      df[["scenario"]],
      df[["framework"]],
      formatC(df[["value"]], format = "f", digits = 1, big.mark = ","),
      df[["unit"]]
    ),
    sep = ""
  )
}
