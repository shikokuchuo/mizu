# Direct task-decoder allocation controls for the Phase 2 decode comparison.
# Requires the separate MIZU_TEST_HOOKS build (tools/test-hooks.sh); no
# profiler or hook object belongs in the release timing builds.
#
#   Rscript dev/bench/task-decode-alloc.R
#   Rscript dev/bench/task-decode-alloc.R constant 1000
#   Rscript dev/bench/task-decode-alloc.R closure 1000
#
# Report-only: the counts are deterministic, so they are reported directly
# and never through a timing comparison. The final line is one JSON
# measurement. The no-allocation control is NULL: it decodes to R_NilValue
# immediately and its empty argument list is shared. An ordinary global
# closure is the positive control. The hook build counts the codec's direct
# allocating C calls after warm-up (first-use symbol interning and Rf_eval's
# own allocations are outside this codec-local measurement); Rprofmem cannot
# see small-node allocations.

library(mizu)

routines <- getDLLRegisteredRoutines("mizu")$.Call
if (!"mizu_codec_read_task_alloc_call" %in% names(routines)) {
  stop("install the MIZU_TEST_HOOKS build first (tools/test-hooks.sh)")
}

args <- commandArgs(trailingOnly = TRUE)
control <- if (length(args)) args[[1L]] else "all"
iterations <- if (length(args) > 1L) as.integer(args[[2L]]) else 100L
if (
  !control %in% c("all", "constant", "closure") ||
    is.na(iterations) ||
    iterations < 1L
) {
  stop(
    "usage: Rscript dev/bench/task-decode-alloc.R [all|constant|closure] [n]"
  )
}

encode <- function(expr, arguments = list()) {
  .Call(mizu:::mizu_codec_write_call, list(expr, arguments))
}

count_allocations <- function(bytes, n) {
  decode <- function() .Call(mizu:::mizu_codec_read_task_alloc_call, bytes)
  for (i in seq_len(10L)) {
    stopifnot(decode() >= 0)
  }
  total <- 0
  for (i in seq_len(n)) {
    total <- total + decode()
  }
  total / n
}

constant <- count_allocations(encode(NULL), iterations)
closure <- count_allocations(encode(function(x) x + 1, list(1L)), iterations)
stopifnot(constant == 0, closure > 0)
value <- switch(control, constant = constant, closure = closure, all = closure)
cat(sprintf("constant task: %.3f allocations/decode\n", constant))
cat(sprintf("closure task:  %.3f allocations/decode\n", closure))
cat(sprintf(
  paste0(
    '{"value":%.3f,"row":"task-decode-allocations",',
    '"unit":"allocations/decode","metadata":{"control":"%s",',
    '"constant":%.3f,"closure":%.3f,"iterations":%d}}\n'
  ),
  value,
  control,
  constant,
  closure,
  iterations
))
