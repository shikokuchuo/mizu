# Report-only benchmark: the mizu channel and pool on their own, the R
# counterpart of pymizu's benchmarks/mizu-bench.py (the mirai/nanonext
# comparison rows live in dev/bench/mizu-mirai-bench.R). Prints each number as
# it lands and a summary table at the end; asserts nothing.
#
#   1. sequential round-trip  evaluate 1L, 1 worker: submit + collect loop
#   2. pipelined throughput   evaluate 1L, 1 worker: fire n, collect n;
#                             channel and pool each carry a batched row —
#                             one crossing per burst instead of per op
#  2b. event-driven consumers the same traffic under later / promises: an
#                             armed recv promise pending the whole run, a
#                             batch handler draining bursts under
#                             run_now(), and one collect_all_async
#                             promise per collection
#   3. payload round-trip     identity task on numeric vectors of 8 KB /
#                             800 KB / 8 MB, 1 worker: data both ways.
#                             8 KB rides in-slot on sized slots (the
#                             by-value copy floor); 800 KB and 8 MB
#                             take the spill tier on default slots
#                             (SHM_VEC views over recycled regions); plus a
#                             same-language 10k-string channel echo (the
#                             MIZS layout write; the cross-language
#                             counterpart is crosslang-channel-bench.R)
#   4. parallel fan-out       ~10 us compute tasks, 4 workers: fire all,
#                             collect all (in-process loop as the anchor);
#                             scenario 6 maps the same work in one call
#   5. streaming              one-way 1L messages: channel send_batch /
#                             recv_batch
#   6. parallel map           mizu_map, 4 workers: trivial f per-element
#                             overhead (serial lapply as the anchor, plus
#                             mizu_map's .template and .seed variants),
#                             then ~10 us tasks as one map call (the README
#                             table's last row), then a skewed-f regime
#                             exercising the self-scheduled morsel claims
#   7. serialize-tier results closure results the codec declines (a
#                             local-env closure rides R_Serialize) against
#                             one it carries (a global-env closure, the
#                             kind byte): sequential rt isolates the
#                             per-result keeper machinery — the stage pin,
#                             its retain entry, and the collect-time
#                             keeper-sweep wake on the parked worker
#   8. submit-plan cost       a call spec's submit + collect with k
#                             zero-copy candidate arguments (k = 0, 1, 4,
#                             16): the plan's walk count is the measured
#                             term
#
# Timings are bench::mark medians over its auto-calibrated iteration
# counts, after warm-up, with GC time kept in (filter_gc = FALSE) — the
# streaming row's iterations double as a receive-path stress run. The
# sequential pool row alone times from a settled heap (mark_gc_ms).
#
# Run:  Rscript dev/bench/mizu-bench.R

library(mizu)

# helpers ----------------------------------------------------------------------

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

# one rep of f() timed by bench::mark: auto-calibrated iterations, the
# median in ms. check = FALSE (reps return large or no values), memory =
# FALSE (no profmem), filter_gc = FALSE (GC is part of the workload)
mark_ms <- function(f) {
  bm <- bench::mark(
    f(),
    min_time = 0.5,
    check = FALSE,
    memory = FALSE,
    filter_gc = FALSE
  )
  as.numeric(bm[["median"]]) * 1000
}

# the settled-heap variant: a full gc() ahead of each of `reps` timed reps,
# the median in ms. For a row whose loop leaves one finalizable object per
# operation (a pool task handle): R's cost of that garbage climbs rep over
# rep and resets only at a full collection, so bench::mark's median reads
# anywhere from 0.8 to 1.7 us on the sequential pool row depending on where
# its window lands. Collecting first times every rep from the same heap
# state — the reclaim itself falls outside the clock, which is also what
# pymizu's row measures (CPython frees the handle by refcount)
mark_gc_ms <- function(f, reps = 15L) {
  t <- numeric(reps)
  for (k in seq_len(reps)) {
    gc(FALSE)
    t0 <- bench::hires_time()
    f()
    t[k] <- bench::hires_time() - t0
  }
  stats::median(t) * 1000
}

# the two reporting shapes: f() is one rep of `ops` operations, reported
# per operation or as a rate. Keep the measured loop inline in f — one
# closure call is 0.04 us, not nothing against a 1 us row, so there is
# deliberately no helper for it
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

# the canonical echo peer: the raw-transport counterpart of a 1L task. The
# sentinel test sits behind the primitive is.object(): inherits() is an R
# closure costing ~0.25 us a call, which the per-message rows would
# otherwise carry as transport cost (a pool worker's loop is C). A
# classless payload never reaches it; a classed one (the frame rows) does
echo_expr <- quote(
  repeat {
    x <- mizu_recv(ch, timeout = 30)
    if (is.object(x) && inherits(x, "mizu_sentinel")) {
      break
    }
    mizu_send(ch, x)
  }
)

cat(sprintf(
  "mizu %s | R %s | %s\n",
  packageVersion("mizu"),
  getRversion(),
  R.version[["platform"]]
))

# 1. sequential round-trip -----------------------------------------------------

cat("\n== 1. sequential round-trip (evaluate 1L, 1 worker) ==\n")
n <- 2000L

nc <- 20000L # channel rt is µs-scale: run long to average out jitter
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

np <- 20000L # pool rt is as µs-scale as the channel's: same whole-ms tick,
# same remedy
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

# 2. pipelined throughput ------------------------------------------------------

cat("\n== 2. pipelined throughput (evaluate 1L, 1 worker) ==\n")
n <- 10000L
k <- 10L # cycles per rep, again averaging out jitter

with_channel(echo_expr, function(ch) {
  # default capacity holds n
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

# the channel's batch pair: the peer echoes whole batches, the host sends
# and drains in 4096-chunks — one crossing per chunk each way. stream() is
# per cycle (10 calls per rep), not per message, so the helper stays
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

# a submitter's outstanding tasks are bounded by its result-slot share, so
# fire-n-then-collect needs result_slots / max_submitters >= n
with_pool(
  1L,
  function(p) {
    fire <- function() mizu_submit(p, 1L)
    reap <- function(t) mizu_collect(t, timeout = 30)
    warmup(function() reap(fire()))
    note_rate("pipelined", "mizu pool", n, function() pipeline(fire, reap, n))
  },
  list(result_slots = 20480L)
)

# the batch pair: one submit crossing + one collect crossing per burst.
# exprs is built once outside the timed loop, as a real caller hoists it.
# k bursts per rep: one 10k burst is sub-ms and would quantize against
# any clock's resolution
with_pool(
  1L,
  function(p) {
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

# 2b. event-driven consumers (notify endpoints) ---------------------------------

cat("\n== 2b. event-driven consumers (later/promises) ==\n")

# the armed row: a recv promise pending the whole run. The publish path is
# instruction-identical when unarmed, and an armed consumer costs the
# producer one endpoint signal per idle->busy transition — exactly one
# here (the edge-triggered bit is cleared by the first publish). The row
# must sit within the band of the unarmed pipelined row above.
with_channel(echo_expr, function(ch) {
  warmup(function() {
    mizu_send(ch, 1L)
    mizu_recv(ch, 30)
  })
  note_rate(
    "event-driven",
    "mizu channel armed",
    k * n,
    function() {
      pr <- mizu_recv_async(ch)
      for (j in seq_len(k)) {
        for (i in seq_len(n)) {
          mizu_send(ch, 1L)
        }
        for (i in seq_len(n)) {
          mizu_recv(ch, 30)
        }
      }
      mizu_send(ch, 1L)
      later::run_now(0) # settle the pending promise, disarming for the next rep
    },
    "rt/s"
  )
})

# the handler row: a batch handler drains bursts under run_now() — one R
# call per burst, per-message cost back to ~1x transport. The pump is part
# of the form: resolution happens at the loop turn, not at the send.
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
    got <- new.env()
    got$n <- 0L
    mizu_recv_handler(
      ch,
      function(xs) got$n <- got$n + length(xs),
      batch = TRUE
    )
    batch <- as.list(rep(1L, 4096L))
    warmup(
      function() {
        base <- got$n
        mizu_send_batch(ch, batch[seq_len(100L)])
        while (got$n - base < 100L) {
          later::run_now(1)
        }
      },
      2L
    )
    note_rate(
      "event-driven",
      "mizu channel handler",
      k * n,
      function() {
        base <- got$n
        for (j in seq_len(k)) {
          sent <- 0L
          want_all <- j * n
          while (sent < n) {
            want <- min(4096L, n - sent)
            sent <- sent + mizu_send_batch(ch, batch[seq_len(want)])
          }
          while (got$n - base < want_all) {
            later::run_now(1)
          }
        }
      },
      "rt/s"
    )
    mizu_recv_handler(ch, NULL)
  }
)

# the collective row: one promise per collection — the async counterpart
# of the sync collect_all row above, over the same 10k bursts
with_pool(
  1L,
  function(p) {
    exprs <- as.list(rep(1L, n))
    v <- NULL
    warmup(function() {
      pr <- mizu_collect_all_async(
        mizu_submit_batch(p, exprs[seq_len(100L)])
      )
      promises::then(pr, function(x) v <<- x)
      while (is.null(v)) {
        later::run_now(1)
      }
      v <<- NULL
    })
    note_rate("event-driven", "mizu collect_all_async", k * n, function() {
      for (j in seq_len(k)) {
        # local flag ahead of the callback, as test-benchmark.R's row
        v <- NULL
        pr <- mizu_collect_all_async(mizu_submit_batch(p, exprs))
        promises::then(pr, function(x) v <<- x)
        while (is.null(v)) {
          later::run_now(1)
        }
      }
    })
  },
  list(result_slots = 20480L)
)

# 3. payload round-trip --------------------------------------------------------

cat("\n== 3. payload round-trip (identity task on a numeric vector) ==\n")

# 8 KB rides in-slot on sized slots (RAWVEC, no spill); 800 KB and 8 MB
# spill on default slots — staged SHM_VEC (one layout write, a view at
# receive, REF back) over regions recycled through the producer's free
# list as the boundary collection releases consumer views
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

for (pl in payloads) {
  x <- runif(pl[["size"]])
  n <- pl[["n"]]
  with_pool(
    1L,
    function(p) {
      if (!identical(mizu_collect(mizu_submit(p, x, x = x), timeout = 30), x)) {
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

# same-language string staging: the plain echo relays the received view by
# reference, so each crossing pays one MIZS layout write and one wrap. The
# small named vector is the declined-path row: the zero-copy probe turns
# it away ahead of any layout walk, so its cost must stay the copy tier's
# (a named atomic has no foreign home — this row exists same-language only)
xs <- sprintf("value-%05d", seq_len(10000L))
small_named <- c(a = "alpha", b = "beta", g = "gamma")
with_channel(echo_expr, function(ch) {
  mizu_send(ch, xs)
  invisible(mizu_recv(ch, 30))
  note_us(
    "10k strings",
    "mizu channel",
    1L,
    function() {
      mizu_send(ch, xs)
      invisible(mizu_recv(ch, 30))
    },
    "us/rt"
  )
  note_us(
    "small named char",
    "mizu channel",
    100L,
    function() {
      for (i in seq_len(100L)) {
        mizu_send(ch, small_named)
        invisible(mizu_recv(ch, 30))
      }
    },
    "us/rt"
  )
})

# the attr-qualification regime: the dict-key uniqueness walk is O(levels)
# and each node qualifies once per stage, so the factor column must track
# its character-column neighbour — four quadratic walks over the levels
# per round trip put the 5000-level row at ~0.4 s/rt
n <- 1e5
nlev <- 5000L
lab <- sprintf("lvl%06d", seq_len(nlev))
codes <- sample(nlev, n, replace = TRUE)
df_factor <- data.frame(
  x = runif(n),
  g = factor(codes, levels = seq_len(nlev), labels = lab)
)
df_char <- data.frame(x = runif(n), g = lab[codes])
with_channel(echo_expr, function(ch) {
  mizu_send(ch, df_factor)
  invisible(mizu_recv(ch, 30))
  note_us(
    "100k frame, 5k-level col",
    "factor column",
    3L,
    function() {
      for (i in 1:3) {
        mizu_send(ch, df_factor)
        invisible(mizu_recv(ch, 30))
      }
    },
    "us/rt"
  )
  note_us(
    "100k frame, 5k-level col",
    "character column",
    3L,
    function() {
      for (i in 1:3) {
        mizu_send(ch, df_char)
        invisible(mizu_recv(ch, 30))
      }
    },
    "us/rt"
  )
})

# 4. parallel fan-out ----------------------------------------------------------

cat("\n== 4. parallel fan-out (sum(runif(2e3)) x 2000, 4 workers) ==\n")
n <- 2000L

note_rate("fan-out", "in-process", n, function() {
  for (i in seq_len(n)) {
    sum(runif(2e3))
  }
})

with_pool(4L, function(p) {
  # 2048 default slots for us
  fire <- function() mizu_submit(p, sum(runif(2e3)))
  reap <- function(t) mizu_collect(t, timeout = 30)
  pipeline(fire, reap, n)
  note_rate("fan-out", "mizu pool", n, function() pipeline(fire, reap, n))
})

# 5. streaming -----------------------------------------------------------------

cat("\n== 5. streaming (one-way 1L messages, batched) ==\n")
n <- 200000L
k <- 10L # rounds per rep: one round is short enough to jitter

# the peer counts arrivals and sends one receipt per n, so the same channel
# serves the warm-up round and every rep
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

# 6. parallel map ---------------------------------------------------------------

cat("\n== 6. parallel map (f over n elements, 4 workers) ==\n")

# overhead regime: trivial f, where per-element cost is the whole story
n <- 10000L
x <- runif(n)
f <- function(v) v + 1

k <- 10L # map calls per rep: a trivial map is sub-ms, so loop to average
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
  fc <- function(v) "x"
  note_us(
    "map trivial f",
    "mizu_map character template",
    k * n,
    function() {
      for (j in seq_len(k)) {
        mizu_collect(mizu_map(p, x, fc, .template = character(1)))
      }
    },
    "us/elt"
  )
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
  # clean-collect overhead: tiny prepared re-runs and many-chunk spec streams
  pm32 <- mizu_map_prepare(p, seq_len(32L), f)
  invisible(mizu_collect(mizu_map_run(pm32)))
  note(
    "map clean collect",
    "mizu_map_run prepared32",
    mark_ms(function() invisible(mizu_collect(mizu_map_run(pm32)))),
    "ms wall"
  )
  pm_single <- mizu_map_prepare(
    p,
    seq_len(32L) + 0,
    f,
    .template = numeric(1),
    .n_chunks = 1L
  )
  invisible(mizu_collect(mizu_map_run(pm_single)))
  note(
    "map context lifetime",
    "mizu_map_run prepared single-morsel",
    mark_ms(function() invisible(mizu_collect(mizu_map_run(pm_single)))),
    "ms wall"
  )
  spec_x <- seq_len(2048L)
  spec_stream <- function() {
    invisible(mizu_collect(mizu_map(
      p,
      spec_x,
      mizu_call("base::abs"),
      .stream = TRUE,
      .n_chunks = 256L
    )))
  }
  spec_stream()
  note(
    "map clean collect",
    "mizu_map spec stream 256",
    mark_ms(spec_stream),
    "ms wall"
  )
  spec_template <- function() {
    invisible(mizu_collect(mizu_map(
      p,
      spec_x,
      mizu_call("base::abs"),
      .template = numeric(1),
      .stream = TRUE,
      .n_chunks = 256L
    )))
  }
  spec_template()
  note(
    "map clean collect",
    "mizu_map spec stream 256 template",
    mark_ms(spec_template),
    "ms wall"
  )
  # raw-x range staging: no compact-sequence descriptor fallback
  spec_raw <- as.double(spec_x)
  spec_raw_stream <- function() {
    invisible(mizu_collect(mizu_map(
      p,
      spec_raw,
      mizu_call("base::abs"),
      .stream = TRUE,
      .n_chunks = 256L
    )))
  }
  spec_raw_stream()
  note(
    "map clean collect",
    "mizu_map spec stream 256 raw",
    mark_ms(spec_raw_stream),
    "ms wall"
  )
})

# compute regime: scenario 4's task work as a single map call —
# sum(runif(2e3)), ~10 us (calibrated 11.5 on the M4 Pro); the README
# table's last row
n <- 2000L
g <- function(i) sum(runif(2e3))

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

# skew regime: 1% of elements cost ~100x the rest, clustered at the head —
# fine self-scheduled claims keep the workers level where a coarse static
# split concentrates the heavy heads on one worker
n <- 4000L
xs <- seq_len(n) + 0
h <- function(i) sum(runif(if (i <= 40) 2e5 else 200L))

with_pool(4L, function(p) {
  invisible(mizu_collect(mizu_map(p, xs, h)))
  note(
    "map skewed f",
    "mizu_map",
    mark_ms(function() mizu_collect(mizu_map(p, xs, h))),
    "ms wall"
  )
})

# 7. serialize-tier results -----------------------------------------------------

cat("\n== 7. serialize-tier results (closure results, 1 worker) ==\n")
n <- 10000L

# top-level definitions: addg closes over .GlobalEnv and crosses as the
# codec's by-reference kind byte; mk's results close over mk's execution
# frame — a local environment the codec declines, so they ride R_Serialize
addg <- function(x) x + 1.5
mk <- function() {
  y <- 1.5
  function(x) x + y
}

with_pool(1L, function(p) {
  call2 <- function(t) mizu_collect(t, timeout = 30)(2)
  stopifnot(
    identical(call2(mizu_submit(p, mk(), mk = mk)), 3.5),
    identical(call2(mizu_submit(p, addg, addg = addg)), 3.5)
  )
  # R_Serialize tier: pinned at stage, keeper-ful at collect — the
  # keeper-drop record and the worker's sweep wake fire per result
  warmup(function() mizu_collect(mizu_submit(p, mk(), mk = mk), timeout = 30))
  note_us("serialize result", "mizu pool", n, function() {
    for (i in seq_len(n)) {
      mizu_collect(mizu_submit(p, mk(), mk = mk), timeout = 30)
    }
  })
  # codec tier: unpinned, keeperless at collect — the A/B against the row
  # above is the keeper machinery plus the serialize/codec byte cost
  warmup(function() {
    mizu_collect(mizu_submit(p, addg, addg = addg), timeout = 30)
  })
  note_us("codec result", "mizu pool", n, function() {
    for (i in seq_len(n)) {
      mizu_collect(mizu_submit(p, addg, addg = addg), timeout = 30)
    }
  })
})

# 8. submit-plan cost vs candidate count ---------------------------------------

cat("\n== 8. submit-plan cost vs candidate count (W2: flat in k) ==\n")

# a spec's k zc candidates (40 KB vectors, each past the floor): the
# plan walks once where a size pass per candidate would be k+2 walks.
# The by-value filler keeps the whole argument tree on the
# walk, so the plan's walk count is the measured term (k = 0 is the
# no-candidate baseline)
with_pool(2L, function(p) {
  cands <- lapply(seq_len(16L), function(i) runif(5120L))
  filler <- sprintf("%08d", seq_len(1000L))
  n <- 24L
  for (k in c(0L, 1L, 4L, 16L)) {
    spec <- do.call(
      mizu_call,
      c(list(NULL), list(filler), cands[seq_len(k)], list(.source = "0L"))
    )
    invisible(mizu_collect(mizu_submit_call(p, spec), timeout = 30))
    note_us(sprintf("plan k = %2d", k), "mizu pool", n, function() {
      for (i in seq_len(n)) {
        mizu_collect(mizu_submit_call(p, spec), timeout = 30)
      }
    })
  }
})

# summary ----------------------------------------------------------------------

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
