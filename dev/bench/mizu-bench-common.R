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

payloads <- list(
  list(size = 1e3, n = 1000L, args = list(slot_size = 16384L)),
  list(
    size = 1e5,
    n = 200L,
    args = list(
      injection_cap = 16L,
      per_worker_cap = 16L,
      result_slots = 4L
    )
  ),
  list(size = 1e6, n = 30L, args = list())
)

payload_label <- function(size) {
  sprintf("payload %s B", formatC(8 * size, format = "d", big.mark = ","))
}

bench_sequential <- function() {
  nc <- 20000L
  with_channel(
    echo_expr,
    function(ch) {
      warmup(function() {
        mizu_send(ch, 1L)
        mizu_recv(ch, 30)
      })
      note_us(
        "sequential rt",
        "mizu channel",
        nc,
        function() {
          for (i in seq_len(nc)) {
            mizu_send(ch, 1L)
            mizu_recv(ch, 30)
          }
        },
        "us/rt"
      )
    },
    capacity = 1024L
  )

  np <- 20000L
  with_pool(1L, function(p) {
    warmup(function() mizu_collect(mizu_submit(p, 1L), timeout = 30))
    note_us(
      "sequential rt",
      "mizu pool",
      np,
      function() {
        for (i in seq_len(np)) {
          mizu_collect(mizu_submit(p, 1L), timeout = 30)
        }
      },
      mark = mark_gc_ms
    )
  })
}

bench_pipelined <- function(n = 10000L, k = 10L) {
  with_channel(echo_expr, function(ch) {
    stopifnot(n <= mizu_channel_info(ch)[["capacity"]])
    warmup(function() {
      mizu_send(ch, 1L)
      mizu_recv(ch, 30)
    })
    note_rate(
      "pipelined",
      "mizu channel",
      k * n,
      function() {
        for (j in seq_len(k)) {
          for (i in seq_len(n)) {
            mizu_send(ch, 1L)
          }
          for (i in seq_len(n)) {
            mizu_recv(ch, 30)
          }
        }
      },
      "rt/s"
    )
  })

  # The peer echoes whole batches, the host sends and drains in 4096-chunks.
  # stream() is per cycle (10 calls per rep), not per message, so it stays.
  with_channel(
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
      note_rate(
        "pipelined",
        "mizu channel batch",
        k * n,
        function() {
          for (j in seq_len(k)) {
            stream(n)
          }
        },
        "rt/s"
      )
    }
  )

  # fire-n-then-collect needs result_slots / max_submitters >= n
  with_pool(
    1L,
    function(p) {
      stopifnot(n <= result_slot_share(p))
      fire <- function() mizu_submit(p, 1L)
      reap <- function(t) mizu_collect(t, timeout = 30)
      warmup(function() reap(fire()))
      note_rate("pipelined", "mizu pool", n, function() pipeline(fire, reap, n))
    },
    list(result_slots = 20480L)
  )

  # exprs is built once outside the timed loop, as a real caller hoists it.
  with_pool(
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
      note_rate("pipelined", "mizu pool batch", k * n, function() {
        for (j in seq_len(k)) {
          invisible(mizu_collect_all(mizu_submit_batch(p, exprs), timeout = 30))
        }
      })
    },
    list(result_slots = 20480L)
  )
}

bench_payload <- function() {
  # 8 KB rides in-slot on sized slots (RAWVEC, no spill); 800 KB and 8 MB
  # spill on default slots — staged SHM_VEC (one layout write, a view at
  # receive, REF back) over regions recycled through the producer's free
  # list as the boundary collection releases consumer views.
  for (pl in payloads) {
    x <- runif(pl[["size"]])
    n <- pl[["n"]]
    with_pool(
      1L,
      function(p) {
        if (
          !identical(mizu_collect(mizu_submit(p, x, x = x), timeout = 30), x)
        ) {
          stop("pool roundtrip mismatch")
        }
        note_us(payload_label(pl[["size"]]), "mizu pool", n, function() {
          for (i in seq_len(n)) {
            mizu_collect(mizu_submit(p, x, x = x), timeout = 30)
          }
        })
      },
      pl[["args"]]
    )
  }
}

bench_fanout <- function(n = 2000L) {
  note_rate("fan-out", "in-process", n, function() {
    for (i in seq_len(n)) {
      sum(runif(2e3))
    }
  })

  with_pool(4L, function(p) {
    stopifnot(n <= result_slot_share(p))
    fire <- function() mizu_submit(p, sum(runif(2e3)))
    reap <- function(t) mizu_collect(t, timeout = 30)
    pipeline(fire, reap, n)
    note_rate("fan-out", "mizu pool", n, function() pipeline(fire, reap, n))
  })
}

bench_streaming <- function(n = 200000L, k = 10L) {
  # The peer counts arrivals and sends one receipt per n, so the same channel
  # serves the warm-up round and every rep.
  with_channel(
    quote({
      total <- 0L
      repeat {
        xs <- mizu_recv_batch(ch, n = 4096L, timeout = 30)
        if (inherits(xs, "mizu_sentinel")) {
          break
        }
        total <- total + length(xs)
        if (total >= 200000L) {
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
        if (!identical(mizu_recv(ch, 60), n)) stop("stream count mismatch")
      }
      stream_round()
      note_rate(
        "streaming",
        "mizu channel",
        k * n,
        function() {
          for (j in seq_len(k)) {
            stream_round()
          }
        },
        "msg/s"
      )
    }
  )
}

bench_map_trivial <- function(
  extra_template = NULL,
  extra_after = NULL,
  n = 10000L,
  k = 10L
) {
  x <- runif(n)
  f <- function(v) v + 1
  environment(f) <- .GlobalEnv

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

  with_pool(4L, function(p) {
    invisible(mizu_collect(mizu_map(p, x, f)))
    note_us(
      "map trivial f",
      "mizu_map",
      k * n,
      function() {
        for (j in seq_len(k)) {
          mizu_collect(mizu_map(p, x, f))
        }
      },
      "us/elt"
    )
    note_us(
      "map trivial f",
      "mizu_map template",
      k * n,
      function() {
        for (j in seq_len(k)) {
          mizu_collect(mizu_map(p, x, f, .template = numeric(1)))
        }
      },
      "us/elt"
    )
    if (!is.null(extra_template)) {
      extra_template(p, x, f, n, k)
    }
    # per-element L'Ecuyer-CMRG streams: the price of reproducibility
    note_us(
      "map trivial f",
      "mizu_map .seed",
      k * n,
      function() {
        for (j in seq_len(k)) {
          mizu_collect(mizu_map(p, x, f, .seed = 42L))
        }
      },
      "us/elt"
    )
    # prepared: stage once, run many — per-run cost is submit + collect,
    # and back-to-back runs hit the workers' cached map contexts
    pmap <- mizu_map_prepare(p, x, f)
    invisible(mizu_collect(mizu_map_run(pmap)))
    note_us(
      "map trivial f",
      "mizu_map_run prepared",
      k * n,
      function() {
        for (j in seq_len(k)) {
          mizu_collect(mizu_map_run(pmap))
        }
      },
      "us/elt"
    )
    if (!is.null(extra_after)) {
      extra_after(p, x, f, n, k)
    }
  })

  invisible(list(x = x, f = f))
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
