# Report-only diagnostic: it drives internal routines the managed benchmark
# registry cannot reach, so its figure supports no regression verdict and no
# durable before/after claim. The final line is one JSON measurement.

library(mizu)

args <- commandArgs(trailingOnly = TRUE)
row <- if (length(args)) args[[1L]] else "single"
iterations <- if (length(args) > 1L) as.integer(args[[2L]]) else 5000L
shapes <- c("single", "dense", "sparse")
terminal <- startsWith(row, "terminal-")
shape <- sub("^terminal-", "", row)
if (!shape %in% shapes || is.na(iterations) || iterations < 1L) {
  stop(
    "usage: Rscript dev/bench/notify-enroll.R [terminal-]{single|dense|sparse} [n]"
  )
}
phase <- if (terminal) "terminal" else "pending"

live <- switch(shape, single = 1L, dense = 64L, sparse = 32L)
slots <- if (shape == "sparse") 2L * live else live
ctrl <- .Call(mizu:::mizu_pool_create, 1L, 1L, 64L, 64L, 64L, 512L)
suffix <- .Call(mizu:::mizu_pool_suffix, ctrl)
wk <- .Call(mizu:::mizu_pool_worker_join, suffix, 0L, NULL)
invisible(.Call(mizu:::mizu_pool_set_eval, wk))
on.exit({
  .Call(mizu:::mizu_pool_leave, wk)
  .Call(mizu:::mizu_pool_destroy, ctrl)
  invisible(NULL)
})

submitted <- lapply(seq_len(live), function(i) mizu_submit(ctrl, i))
tasks <- if (shape == "sparse") {
  out <- rep(list(NULL), slots)
  out[seq(1L, slots, by = 2L)] <- submitted
  out
} else {
  submitted
}
mode <- switch(shape, single = 0L, dense = 2L, sparse = 3L)
state <- mizu:::notify_pool_state(ctrl)
enroll <- mizu:::mizu_pool_notify_enroll
remove <- mizu:::mizu_pool_notify_remove
w <- new.env()
if (terminal) {
  for (i in seq_len(live)) {
    stopifnot(.Call(mizu:::mizu_pool_step, wk, 0L) == 1L)
  }
}

measure <- function(n) {
  elapsed <- 0
  for (i in seq_len(n)) {
    t0 <- bench::hires_time()
    ready <- .Call(enroll, ctrl, state, w, tasks, mode, NULL)
    elapsed <- elapsed + bench::hires_time() - t0
    if (!terminal) .Call(remove, ctrl, w)
  }
  stopifnot(ready == terminal)
  elapsed / n
}

invisible(measure(200L))
invisible(gc(FALSE))
elapsed <- measure(iterations)
stopifnot(.Call(mizu:::mizu_pool_notify_count, ctrl) == 0L)
cat(sprintf("%s %s: %.3f us per enrollment\n", phase, shape, elapsed * 1e6))
cat(sprintf(
  paste0(
    '{"value":%.12g,"row":"%s_enroll_%s","unit":"s",',
    '"metadata":{"iterations":%d,"live":%d,"slots":%d}}\n'
  ),
  elapsed,
  phase,
  shape,
  iterations,
  live,
  slots
))
