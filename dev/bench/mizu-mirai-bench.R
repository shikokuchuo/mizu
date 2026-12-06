# Report-only benchmark: mizu's task pool against mirai, matched
# scenario-for-scenario on one machine. Prints each number as it lands and
# a summary table at the end; asserts nothing. (dev/bench/mizu-bench.R runs
# the same mizu rows without mirai, as the standalone counterpart of
# pymizu's benchmarks/mizu-bench.py.)
#
#   1. sequential round-trip  evaluate 1L, 1 worker: submit + collect loop
#   2. pipelined throughput   evaluate 1L, 1 worker: fire n, collect n;
#                             channel and pool each carry a batched row —
#                             one crossing per burst instead of per op
#   3. payload round-trip     identity task on numeric vectors of 8 KB /
#                             800 KB / 8 MB, 1 worker: data both ways.
#                             8 KB rides in-slot on sized slots (the
#                             by-value copy floor); 800 KB and 8 MB
#                             take the spill tier on default slots
#                             (SHM_VEC views over recycled regions)
#   4. parallel fan-out       ~10 us compute tasks, 4 workers: fire all,
#                             collect all (in-process loop as the anchor);
#                             scenario 6 maps the same work in one call
#   5. streaming              one-way 1L messages: channel send_batch /
#                             recv_batch against one mirai task per message
#   6. parallel map           mizu_map against mirai_map, 4 workers: trivial
#                             f per-element overhead (serial lapply as the
#                             anchor, plus mizu_map's .template and .seed
#                             variants), then ~10 us tasks as one map call
#                             (the README table's last row). The models
#                             differ by design: mirai_map submits one mirai
#                             per element, so its per-task cost is its
#                             per-element cost; mizu_map stages f/x once and
#                             submits ~8 chunk tasks per worker — that
#                             amortization is what the scenario measures
#
# Scenarios 1 and 2 carry a raw-transport floor row: a mizu channel echoing
# 1L, no task model on top. Scenarios 1 and 5 also carry the socket-stack
# floor — a nanonext ipc:// pair moving the same 1L serialization-free
# (raw out, integer back), the transport under mirai. mirai's smallest
# unit is the task, so its task rows are also its floor. No nanonext row
# in scenario 2: one thread pumping 10k unacknowledged echoes through
# bounded socket buffers can deadlock — the pattern needs a sized ring.
#
# mirai runs every scenario both ways: dispatcher = TRUE and FALSE. Timings
# are best-of-3 after warm-up; single runs on a busy machine still jitter.
#
# Run:  Rscript dev/bench/mizu-mirai-bench.R

library(mizu)
library(mirai)
library(nanonext)
source("dev/bench/mizu-bench-common.R")

REPS <- 3L

timed <- function(expr) {
  t0 <- mclock()
  expr
  mclock() - t0 # ms
}

best_ms <- function(f) min(vapply(seq_len(REPS), function(i) f(), 0))

# the settled-heap variant: a full gc() ahead of each rep, outside the
# clock. For the sequential pool row, whose loop leaves one finalizable
# task handle per operation: R's cost of that garbage climbs rep over rep
# and resets only at a full collection, so an unsettled rep reads anywhere
# from 0.8 to 1.7 us (mizu-bench.R's mark_gc_ms, same reason)
best_gc_ms <- function(f) {
  min(vapply(
    seq_len(REPS),
    function(i) {
      gc(FALSE)
      f()
    },
    0
  ))
}

mark_ms <- function(f) best_ms(function() timed(f()))
mark_gc_ms <- function(f) best_gc_ms(function() timed(f()))

new_child <- function(code) {
  system2(
    file.path(R.home("bin"), "Rscript"),
    c("-e", shQuote(code)),
    wait = FALSE,
    stdout = FALSE,
    stderr = FALSE
  )
}

# an ipc:// pair with `body` looping in a child peer, f(socket) driving it
# from here; a 1-byte message is the poison pill that stops the peer
with_nn_pair <- function(tag, body, f) {
  url <- sprintf("ipc://%s/mizu-bench-%s-%d", tempdir(), tag, Sys.getpid())
  s <- socket("pair", listen = url)
  new_child(sprintf(
    '
library(nanonext)
s <- socket("pair", dial = "%s")
%s
close(s)
',
    url,
    body
  ))
  on.exit({
    invisible(send(s, as.raw(0xff), mode = "raw", block = TRUE))
    close(s)
  })
  f(s)
}

# every mirai row runs both ways, dispatcher and direct, on a daemon pool
# torn down after: f gets the framework label to hand note()
each_daemons <- function(n, prefix, f) {
  for (disp in c(TRUE, FALSE)) {
    daemons(n, dispatcher = disp)
    f(paste(prefix, if (disp) "dispatcher" else "direct"))
    daemons(0L)
  }
}

cat(sprintf(
  "mizu %s | mirai %s | R %s | %s\n",
  packageVersion("mizu"),
  packageVersion("mirai"),
  getRversion(),
  R.version[["platform"]]
))

# 1. sequential round-trip -----------------------------------------------------

cat("\n== 1. sequential round-trip (evaluate 1L, 1 worker) ==\n")
n <- 2000L

with_nn_pair(
  "s1",
  '
repeat {
m <- recv(s, mode = "raw", block = TRUE)
if (length(m) == 1L) break
send(s, m, mode = "raw", block = TRUE)
}',
  function(s) {
    warmup(function() {
      send(s, 1L, mode = "raw", block = TRUE)
      recv(s, mode = "integer", block = TRUE)
    })
    note_us(
      "sequential rt",
      "nanonext pair",
      n,
      function() {
        for (i in seq_len(n)) {
          send(s, 1L, mode = "raw", block = TRUE)
          recv(s, mode = "integer", block = TRUE)
        }
      },
      "us/rt"
    )
  }
)

# channel and pool rt are µs-scale and mclock ticks whole ms: run long
bench_sequential()

each_daemons(1L, "mirai", function(fw) {
  warmup(function() mirai(1L)[])
  note_us("sequential rt", fw, n, function() {
    for (i in seq_len(n)) {
      mirai(1L)[]
    }
  })
})

# 2. pipelined throughput ------------------------------------------------------

cat("\n== 2. pipelined throughput (evaluate 1L, 1 worker) ==\n")
n <- 10000L
k <- 10L # cycles per rep, again outrunning mclock's ms granularity
bench_pipelined(n, k)

each_daemons(1L, "mirai", function(fw) {
  warmup(function() mirai(1L)[])
  note_rate("pipelined", fw, n, function() {
    pipeline(function() mirai(1L), function(m) m[], n)
  })
})

# 3. payload round-trip --------------------------------------------------------

cat("\n== 3. payload round-trip (identity task on a numeric vector) ==\n")
bench_payload()

each_daemons(1L, "mirai", function(fw) {
  mirai(NULL)[]
  for (pl in payloads) {
    x <- runif(pl[["size"]])
    n <- pl[["n"]]
    if (!identical(mirai(x, .args = list(x = x))[], x)) {
      stop("mirai roundtrip mismatch")
    }
    note_us(payload_label(pl[["size"]]), fw, n, function() {
      for (i in seq_len(n)) {
        mirai(x, .args = list(x = x))[]
      }
    })
  }
})

# 4. parallel fan-out ----------------------------------------------------------

cat("\n== 4. parallel fan-out (sum(runif(2e3)) x 2000, 4 workers) ==\n")
n <- 2000L
bench_fanout(n)

each_daemons(4L, "mirai", function(fw) {
  pipeline(function() mirai(NULL), function(m) m[], n)
  note_rate("fan-out", fw, n, function() {
    pipeline(function() mirai(sum(runif(2e3))), function(m) m[], n)
  })
})

# 5. streaming -----------------------------------------------------------------

cat("\n== 5. streaming (one-way 1L messages, batched) ==\n")
n <- 200000L
k <- 10L # rounds per rep: one round outruns mclock's ms granularity
bench_streaming(n, k)

# the socket has no batch lever: one send per message is its real cost
with_nn_pair(
  "s5",
  '
total <- 0L
repeat {
m <- recv(s, mode = "raw", block = TRUE)
if (length(m) == 1L) break
total <- total + 1L
if (total >= 200000L) {
  send(s, total, mode = "raw", block = TRUE)
  total <- 0L
}
}',
  function(s) {
    nn_round <- function() {
      for (i in seq_len(n)) {
        send(s, 1L, mode = "raw", block = TRUE)
      }
      if (!identical(recv(s, mode = "integer", block = TRUE), n)) {
        stop("stream count mismatch")
      }
    }
    nn_round()
    note_rate("streaming", "nanonext pair", n, nn_round, "msg/s")
  }
)

n <- 20000L # a message costs mirai a whole task: 10x fewer keeps the
# run short, and the rate is the comparison either way
each_daemons(1L, "mirai", function(fw) {
  warmup(function() mirai(1L)[])
  note_rate(
    "streaming",
    fw,
    n,
    function() pipeline(function() mirai(1L), function(m) m[], n),
    "msg/s"
  )
})

# 6. parallel map ---------------------------------------------------------------

cat("\n== 6. parallel map (f over n elements, 4 workers) ==\n")

# overhead regime: trivial f, where per-element cost is the whole story
n <- 10000L
k <- 10L # map calls per rep: a trivial map outruns mclock's ms ticks
trivial <- bench_map_trivial(n = n, k = k)

each_daemons(4L, "mirai_map", function(fw) {
  invisible(mirai_map(trivial$x[seq_len(200L)], trivial$f)[])
  note_us(
    "map trivial f",
    fw,
    n,
    function() invisible(mirai_map(trivial$x, trivial$f)[]),
    "us/elt"
  )
})

# compute regime: scenario 4's task work as a single map call —
# sum(runif(2e3)), ~10 us (calibrated 11.5 on the M4 Pro); the README
# table's last row (the task size of the vignette's winsum benchmark)
compute <- bench_map_compute()

each_daemons(4L, "mirai_map", function(fw) {
  invisible(mirai_map(seq_len(200L), compute$g)[])
  note(
    "map ~10us tasks",
    fw,
    mark_ms(function() {
      invisible(mirai_map(seq_len(compute$n), compute$g)[])
    }),
    "ms wall"
  )
})

# skew regime: 1% of elements cost ~100x the rest, clustered at the head —
# fine self-scheduled claims keep the workers level where a coarse static
# split concentrates the heavy heads on one worker
skewed <- bench_map_skewed()

each_daemons(4L, "mirai_map", function(fw) {
  invisible(mirai_map(skewed$xs[seq_len(200L)], skewed$h)[])
  note(
    "map skewed f",
    fw,
    mark_ms(function() invisible(mirai_map(skewed$xs, skewed$h)[])),
    "ms wall"
  )
})

print_summary()
