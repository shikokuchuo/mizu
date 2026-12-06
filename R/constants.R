mizu_init_constants <- function() {
  constants <- .Call(mizu_constants)
  list(
    mizu_consts = constants,
    lang_r = constants[["MIZU_LANG_R"]],
    entry_runner = constants[["MIZU_ENTRY_RUNNER"]],
    waiter_mode = c(
      task = constants[["NTFY_TASK"]],
      any = constants[["NTFY_ANY"]],
      all = constants[["NTFY_ALL"]],
      map = constants[["NTFY_MAP"]]
    ),
    notify_quantum_n = constants[["MIZU_NOTIFY_QUANTUM_N"]],
    notify_scan_n = constants[["MIZU_NOTIFY_SCAN_N"]],
    map_morsel_cap = constants[["MIZU_MAP_MORSEL_CAP"]],
    map_morsels_per_runner = constants[["MIZU_MAP_MORSELS_PER_RUNNER"]],
    run_outcome = c(
      retired = constants[["MIZU_RUN_RETIRED"]],
      shutdown = constants[["MIZU_RUN_SHUTDOWN"]],
      continue = constants[["MIZU_RUN_CONTINUE"]],
      fatal = constants[["MIZU_RUN_FATAL"]]
    ),
    map_ctx_cache_max = 8L,
    map_stream_chunks_per_worker = 32L,
    map_stream_window_per_worker = 2L
  )
}
