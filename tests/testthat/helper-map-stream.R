collect_stream_steps <- function(p, m) {
  st <- m[["st"]]
  while (length(st[["oi"]])) {
    if (pool_step(p) != 1L) {
      stop("stream ended with outstanding chunks")
    }
    mizu:::map_stream_turn(p[["ctrl"]], st, Inf)
  }
  mizu_collect(m)
}
