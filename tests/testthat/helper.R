skip_if_no_test_hooks <- function() {
  routines <- getDLLRegisteredRoutines("mizu")$.Call
  testthat::skip_if_not("mizu_test_notify_longjmp" %in% names(routines))
}

test_constants <- mizu:::mizu_consts

# The release cascade runs one generation per pass.
gc_cascade <- function() {
  gc()
  gc()
  gc()
  invisible()
}

skip_if_cores_below <- function(n) {
  limited <- tolower(Sys.getenv("_R_CHECK_LIMIT_CORES_", "FALSE")) %in%
    c("1", "true", "yes")
  cores <- if (limited) 2L else parallel::detectCores()
  testthat::skip_if(
    is.na(cores) || cores < n,
    sprintf("fewer than %d available cores", n)
  )
}

skip_on_cran_procs <- function(n) {
  if (n > 2L) {
    testthat::skip_on_cran()
  }
}

# The churn signal is Linux-only (spill_fl_pop).
skip_if_no_churn <- function() {
  skip_on_os(c("mac", "windows"))
}

# mori's vendored view layer may lag this layout.
skip_if_no_mori <- function() {
  skip_on_cran()
  skip_if_not_installed("mori")
}

caps <- function(...) {
  requested <- c(...)
  if (is.null(requested)) {
    return(0L)
  }
  keys <- paste0("MIZU_CAP_", requested)
  if (
    !is.character(requested) ||
      anyNA(requested) ||
      any(!keys %in% names(test_constants))
  ) {
    stop("unknown capability")
  }
  as.integer(Reduce(
    bitwOr,
    vapply(keys, function(key) test_constants[[key]], integer(1L)),
    0L
  ))
}

r_ident <- function(caps = 0L) {
  c(test_constants[["MIZU_LANG_R"]], as.integer(caps))
}

py_ident <- function(caps = 0L) {
  c(test_constants[["MIZU_LANG_PYTHON"]], as.integer(caps))
}

ident_word <- function(ident) ident[[1L]] + ident[[2L]] * 2^32

zc_floor <- function() test_constants[["MIZU_ZC_FLOOR"]]

zc_floor_raw <- function() test_constants[["MIZU_ZC_FLOOR_RAW"]]

churn_hold_n <- function(x) {
  # Churn latches on a free-list miss past the budget, not on the budget
  # crossing itself; retain the seven-allocation drain margin.
  test_constants[["MIZU_ZC_LENT_BUDGET"]] %/% (8L * length(x)) + 7L
}

gc_bytes <- function() test_constants[["MIZU_R_GC_BYTES"]]

livedir_too_long <- function() {
  paste0("/", strrep("d", test_constants[["MIZU_LIVEDIR_MAX"]]))
}

payload_kind <- function(rw, offset) {
  readBin(
    .Call(mizu:::mizu_peek, rw, offset, 4L),
    "integer",
    n = 1L,
    size = 4L,
    endian = "little"
  )
}

refheld <- function(x) {
  rc <- rc_of(x)
  length(rc) == 2L &&
    bitwAnd(rc[[2L]], test_constants[["MIZU_ZC_FLAG_REFHELD"]]) != 0L
}

collect30 <- function(pool, st) {
  mizu:::map_collect(st, deadline = mizu:::mono_time() + 30)
}

run_map <- function(p, x, f, dots = list(), ..., steps = 256L) {
  st <- mizu:::map_stage(p[["ctrl"]], x, f, dots, ...)
  mizu:::map_submit(p[["ctrl"]], st)
  for (i in seq_len(steps)) {
    if (pool_step(p) != 1L) break
  }
  collect30(p[["ctrl"]], st)
}

# Forward-slashed tempfile safe to embed in child code via deparse()
tfile <- function() gsub("\\\\", "/", tempfile())

wait_for_file <- function(path, timeout = 10) {
  t0 <- Sys.time()
  while (!file.exists(path)) {
    if (difftime(Sys.time(), t0, units = "secs") > timeout) {
      return(FALSE)
    }
    Sys.sleep(0.05)
  }
  TRUE
}

# Hard-kill a process: no handlers, no finalizers. tools::SIGKILL is NA on
# Windows (the signal is undefined there), and pskill ignores the signal
# value anyway — any non-NA signal is TerminateProcess — so SIGTERM gives
# SIGKILL semantics on Windows.
kill_hard <- function(pid) {
  valid <- is.numeric(pid) &&
    length(pid) > 0L &&
    all(is.finite(pid)) &&
    all(pid > 0) &&
    all(pid == floor(pid)) &&
    all(pid <= .Machine[["integer.max"]])
  if (!valid) {
    stop("pid must contain only positive integer process IDs", call. = FALSE)
  }
  tools::pskill(
    as.integer(pid),
    if (is.na(tools::SIGKILL)) {
      tools::SIGTERM
    } else {
      tools::SIGKILL
    }
  )
}

# Liveness probe for a raw pid. pskill(pid, 0) is the POSIX probe, but on
# Windows pskill ignores the signal value, so probing with 0 would
# terminate the process — ask tasklist instead. A zombie answers the POSIX
# probe but is dead: its PID stays taken until its parent or the system
# init reaps it, so the zombie state is checked explicitly.
pid_alive <- function(pid) {
  pid <- as.integer(pid)
  if (.Platform[["OS.type"]] == "windows") {
    out <- suppressWarnings(system2(
      "tasklist",
      c("/FI", sprintf('"PID eq %d"', pid), "/NH", "/FO", "CSV"),
      stdout = TRUE,
      stderr = FALSE
    ))
    return(any(grepl(sprintf('","%d","', pid), out, fixed = TRUE)))
  }
  if (!isTRUE(tools::pskill(pid, 0L))) {
    return(FALSE)
  }
  if (pid_zombie(pid)) {
    # Linux reports the thread-group leader's zombie state: the leader can
    # be a zombie while siblings still exit, and the process's flocks die
    # only with the last thread's fd-table teardown — still alive until
    # the whole group is gone
    return(pid_group_lingers(pid))
  }
  TRUE
}

# Linux: any threads of `pid`'s group still exiting past the zombie leader
# (/proc/<pid>/task lists each not-fully-exited thread next to the leader)
pid_group_lingers <- function(pid) {
  task <- sprintf("/proc/%d/task", pid)
  dir.exists(task) && length(list.files(task)) > 1L
}

pid_zombie <- function(pid) {
  status <- sprintf("/proc/%d/status", pid)
  if (file.exists(status)) {
    # the process can be reaped between the exists probe and the read: a
    # failed read (a warning, then an error) means gone entirely, not zombie
    state <- tryCatch(
      suppressWarnings(readLines(status)),
      error = function(e) character()
    )
    return(any(grepl("^State:\\s+Z", state)))
  }
  stat <- suppressWarnings(system2(
    "ps",
    c("-o", "stat=", "-p", pid),
    stdout = TRUE,
    stderr = FALSE
  ))
  any(startsWith(trimws(stat), "Z"))
}

wait_until <- function(expr, timeout = 10) {
  q <- substitute(expr)
  env <- parent.frame()
  t0 <- Sys.time()
  repeat {
    if (isTRUE(eval(q, env))) {
      return(TRUE)
    }
    if (difftime(Sys.time(), t0, units = "secs") > timeout) {
      return(FALSE)
    }
    Sys.sleep(0.05)
  }
}

pool_wait_parked <- function(p, n) {
  if (!wait_until(mizu_pool_info(p)[["parked"]] == n)) {
    stop("pool workers did not reach the parked state", call. = FALSE)
  }
  invisible(p)
}

parked_pool <- function(n_workers, ...) {
  p <- mizu_pool(n_workers = n_workers, ...)
  pool_wait_parked(p, n_workers)
  p
}

# A pool owned by another process, with one worker: its join token and the
# pids to kill, owner first.
orphanable_pool <- function() {
  f <- tfile()
  mizu:::mizu_spawn(sprintf(
    '
    library(mizu)
    p <- mizu_pool(n_workers = 1L, max_submitters = 2L)
    writeLines(c(mizu_pool_info(p)$token, as.character(Sys.getpid()),
                 as.character(mizu_pool_dump(p)$workers$pid[1L])), %s)
    Sys.sleep(60)
  ',
    deparse(f)
  ))
  testthat::expect_true(wait_for_file(f, timeout = 30))
  testthat::expect_true(wait_until(length(readLines(f)) == 3L))
  lines <- readLines(f)
  list(token = lines[[1L]], pids = as.integer(lines[-1L]))
}

# A background job starts with SIGINT ignored, and R keeps it that way: the
# exec shim restores the default first.
interruptible_launcher <- function(token, slot) {
  expr <- sprintf(
    ".libPaths(c(%s)); mizu:::worker_main('%s', %dL)",
    paste(sQuote(.libPaths(), FALSE), collapse = ", "),
    token,
    as.integer(slot)
  )
  system2(
    "perl",
    shQuote(c(
      "-e",
      '$SIG{INT} = "DEFAULT"; exec @ARGV',
      mizu:::rscript_path(),
      "-e",
      expr
    )),
    stdout = FALSE,
    stderr = FALSE,
    wait = FALSE
  )
}

pool_stats_parked <- function(p, n) {
  pool_wait_parked(p, n)
  mizu_pool_stats(p)
}

rdv_checkin <- function(rdv, n = 2L, bound = 10) {
  substitute(
    {
      file.create(file.path(RDV, Sys.getpid()))
      t0 <- Sys.time()
      while (
        length(list.files(RDV)) < N &&
          difftime(Sys.time(), t0, units = "secs") < BOUND
      ) {
        Sys.sleep(0.05)
      }
      if (length(list.files(RDV)) < N) {
        file.create(file.path(RDV, "gave-up"))
      }
    },
    list(RDV = rdv, N = n, BOUND = bound)
  )
}

# A corruption-loop closure over a mapped region: corrupt(off, bytes, msg)
# pokes bytes at off, expects expr (captured at creation) to error matching
# msg, then restores hdr (peeked from offset 0 before any corruption)
make_corrupt <- function(rw, hdr, expr) {
  q <- substitute(expr)
  env <- parent.frame()
  force(rw)
  force(hdr)
  function(off, bytes, msg) {
    .Call(mizu:::mizu_poke, rw, off, as.raw(bytes))
    expect_error(eval(q, env), msg)
    .Call(mizu:::mizu_poke, rw, 0, hdr)
    invisible(NULL)
  }
}

# The corruption-read idiom: a doctored payload rejects at read, and the
# raise is contained — the next send receives cleanly (no wedge)
expect_corrupt_recv <- function(p, msg = "corrupt payload slot") {
  expect_error(mizu_recv(p[["peer"]], 5), msg)
  mizu_send(p[["host"]], "tail")
  expect_identical(mizu_recv(p[["peer"]], 5), "tail")
  invisible(NULL)
}

with_corruption <- function(rw, pokes, expr) {
  olds <- lapply(
    pokes,
    function(pk) .Call(mizu:::mizu_peek, rw, pk[[1L]], length(pk[[2L]]))
  )
  for (pk in pokes) {
    .Call(mizu:::mizu_poke, rw, pk[[1L]], as.raw(pk[[2L]]))
  }
  on.exit(
    for (i in seq_along(pokes)) {
      .Call(mizu:::mizu_poke, rw, pokes[[i]][[1L]], olds[[i]])
    },
    add = TRUE
  )
  eval(substitute(expr), parent.frame())
}

# Remove a pool's liveness lock files: an owner killed before any
# participant joined has no teardown (the failed-join probe refuses, the
# reaper skips non-region names), so the test cleans up itself
pool_live_remove <- function(suffix) {
  dir <- .Call(mizu:::mizu_live_dir_call)
  file.remove(list.files(
    dir,
    sprintf("^mizu_%s[.]", suffix),
    full.names = TRUE
  ))
}

# Cross-process tests spawn fresh Rscript children that library(mizu):
# available under R CMD check (mizu is installed in the check library and
# mizu_spawn propagates its path via argv), but not under a bare load_all().
child_mizu_ok <- local({
  val <- NULL
  function() {
    if (is.null(val)) {
      f <- tfile()
      mizu:::mizu_spawn(sprintf(
        'if (requireNamespace("mizu", quietly = TRUE)) file.create(%s)',
        deparse(f)
      ))
      val <<- wait_for_file(f, 30)
      unlink(f)
    }
    val
  }
})

# Run `expr` (a string of R code) in a fresh child to completion and return
# its exit status: mizu_spawn's runner and libpath propagation, but waited
# on, so a crash at child exit is visible
child_status <- function(expr, timeout = 60) {
  root <- getNamespaceInfo(asNamespace("mizu"), "path")
  system2(
    mizu:::rscript_path(),
    c(
      shQuote(mizu:::mizu_child_script(root)),
      mizu:::to_hex(expr),
      vapply(.libPaths(), mizu:::to_hex, character(1L), USE.NAMES = FALSE)
    ),
    stdout = FALSE,
    stderr = FALSE,
    timeout = timeout
  )
}

skip_if_no_child_mizu <- function() {
  testthat::skip_on_cran()
  testthat::skip_if_not(
    child_mizu_ok(),
    "mizu not loadable from child processes"
  )
}

# The orphan-reaping tests need an init that reaps: R detaches background
# spawns, so a dead child's PID stays taken by a zombie until PID 1 reaps
# it — and the vendored reaper reclaims a region only once the creator's
# PID is free.
reaper_ok <- local({
  val <- NULL
  function() {
    if (is.null(val)) {
      f <- tfile()
      mizu:::mizu_spawn(sprintf(
        '
        tmp <- paste0(%s, ".tmp")
        writeLines(as.character(Sys.getpid()), tmp)
        file.rename(tmp, %s)
      ',
        deparse(f),
        deparse(f)
      ))
      # the probe child exits at once; its PID frees only if PID 1 reaps
      val <<- wait_for_file(f) &&
        wait_until(!isTRUE(tools::pskill(as.integer(readLines(f)), 0L)), 10)
      unlink(f)
    }
    val
  }
})

skip_if_no_reaper <- function() {
  testthat::skip_on_cran()
  testthat::skip_if_not(reaper_ok(), "PID 1 does not reap orphans")
}

# Fork is unavailable on Windows and blocked in Positron/RStudio sessions
# (their mcfork hook raises).
fork_ok <- function() {
  ok <- tryCatch(
    parallel::mccollect(parallel::mcparallel(TRUE, silent = TRUE)),
    error = function(e) NULL
  )
  isTRUE(ok[[1L]])
}

# A forked child inherits the parent's live-thread TLS blocks (cli's ticker
# thread, the death-listener thread), which valgrind reports as possibly
# lost: in-process forks are unsound under instrumentation. The maps probe
# (not VALGRIND_OPTS, which container images set globally) tells whether
# this process itself is traced.
on_valgrind <- function() {
  file.exists("/proc/self/maps") &&
    any(grepl(
      "vgpreload",
      readLines("/proc/self/maps", warn = FALSE),
      fixed = TRUE
    ))
}

skip_if_no_fork <- function() {
  testthat::skip_on_cran()
  testthat::skip_on_os("windows")
  testthat::skip_if(
    on_valgrind(),
    "forked children report inherited thread TLS as lost under valgrind"
  )
  testthat::skip_if_not(fork_ok(), "fork is unavailable in this session")
}

# The nesting depth at which R_Serialize's recursion hits the C-stack limit
# is platform-specific (frame sizes, R's stack limit): probe it and hand
# back a depth safely past the first raising one. 0 = no raise up to the
# probe cap (a very large C stack) — the caller skips.
cstack_trigger_depth <- local({
  val <- NULL
  function() {
    if (is.null(val)) {
      deep <- function(n) {
        x <- NULL
        for (i in seq_len(n)) {
          x <- list(x)
        }
        x
      }
      val <<- 0L
      for (d in c(25000L, 50000L, 100000L, 200000L)) {
        raised <- tryCatch(
          {
            serialize(deep(d), NULL)
            FALSE
          },
          error = function(e) {
            grepl("C stack", conditionMessage(e), fixed = TRUE)
          }
        )
        if (raised) {
          val <<- 2L * d
          break
        }
      }
    }
    val
  }
})

catch_cstack <- function(expr) {
  tryCatch(expr, error = identity)
}

# A read failure the C read guard catches (src/stage_r.c) is first raised
# under R_ToplevelExec, and R prints the error to stderr at that toplevel
# jump before expect_error() catches the re-raised condition. Hush the
# printer for the calling test so intentional-corruption tests stay quiet.
hush_error_print <- function() {
  old <- options(show.error.messages = FALSE)
  do.call(
    "on.exit",
    list(substitute(options(x), list(x = old)), add = TRUE),
    envir = parent.frame()
  )
  invisible(old)
}

# In-process channel pair: both ends of one region attached from this
# process — the deterministic harness for ring mechanics, with no process
# management involved. The host end produces on the same ring the peer end
# consumes, exactly as across processes.
channel_pair <- function(
  capacity = 64L,
  slot_size = 256L,
  arena_size = 4096,
  spin = FALSE,
  ident = NULL
) {
  host <- .Call(
    mizu:::mizu_channel_create,
    quote(NULL),
    capacity,
    slot_size,
    arena_size,
    spin
  )
  att <- .Call(
    mizu:::mizu_channel_attach,
    .Call(mizu:::mizu_channel_suffix, host),
    ident
  )
  peer <- att[[1L]]
  .Call(mizu:::mizu_channel_ready_set, peer, NULL)
  if (!.Call(mizu:::mizu_channel_ready_wait, host, 10)) {
    stop("channel peer not ready")
  }
  list(host = host, peer = peer)
}

# A foreign channel: the host's peer reports Python with the given
# capability mask, so the host end stages interop and the (R) peer end
# reads it back.
foreign_pair <- function(caps = 0L, ...) {
  channel_pair(ident = py_ident(caps), ...)
}

# c(refcount, flags) of the region behind a view; integer(0) otherwise.
rc_of <- function(x) .Call(mizu:::mizu_zc_refcount, x)

expect_view_identical <- function(
  x,
  want,
  view = x,
  rc = NULL,
  min_rc = NULL,
  held = NULL,
  ...
) {
  expect_true(.Call(mizu:::mizu_zc_view_check, view))
  counts <- rc_of(view)
  refheld_now <- refheld(view)
  if (!is.null(rc)) {
    actual <- if (length(rc) == 1L) counts[[1L]] else counts
    expect_identical(actual, rc)
  }
  if (!is.null(min_rc)) {
    expect_gte(counts[[1L]], min_rc)
  }
  if (!is.null(held)) {
    expect_identical(refheld_now, held)
  }
  expect_identical(x, want, ...)
}

expect_view_value <- function(view, want, ...) {
  expect_view_identical(view, want, ...)
}

# Snapshot transform for print-output tests: scrub volatile region names —
# "/mizu_<pid>_<counter>" on POSIX, "Local\mizu_<pid>_<counter>" on Windows —
# so snapshots stay byte-stable across runs and platforms.
scrub_mizu_names <- function(x) {
  gsub("(Local\\\\|/)?mizu_[0-9a-f]+_[0-9a-f]+", "mizu_…", x)
}

# The canonical peer expression: echo everything until close or host death.
# An idle timeout is not terminal — under instrumentation (valgrind) the
# producer can exceed any idle bound — so only other sentinels end the loop.
echo_expr <- quote(
  repeat {
    x <- mizu_recv(ch, timeout = 30)
    if (inherits(x, "mizu_timeout")) {
      next
    }
    if (inherits(x, "mizu_sentinel")) {
      break
    }
    mizu_send(ch, x)
  }
)

# Orderly in-process channel teardown: the peer signals its close (flush +
# bit + wake), so both ends' close rendezvous succeeds.
channel_end <- function(p) {
  .Call(mizu:::mizu_channel_close_signal, p[["peer"]])
  .Call(mizu:::mizu_channel_close, p[["host"]], 5)
  .Call(mizu:::mizu_channel_close, p[["peer"]], 5)
}

spawn_unparker <- function(xp, entity = 0L) {
  .Call(mizu:::mizu_park_call, xp, entity, 0L, TRUE)
  nm <- .Call(mizu:::mizu_region_name, xp)
  mizu:::mizu_spawn(sprintf(
    '
    library(mizu)
    rw <- .Call(mizu:::mizu_region_open, %s, TRUE)
    Sys.sleep(0.3)
    .Call(mizu:::mizu_unpark_call, rw, %dL, FALSE)
  ',
    deparse(nm),
    entity
  ))
}

# In-process pool pair: controller plus one or more worker handles joined
# from this process — the deterministic harness for the injection /
# result-slot / stealing protocols, with no process management involved.
# Workers consume via single steps driven by the test; p$wk is the first
# worker, p$wks all of them.
pool_pair <- function(
  workers = 1L,
  max_submitters = 8L,
  injection_cap = 64L,
  per_worker_cap = 64L,
  result_slots = 64L,
  slot_size = 512L,
  ident = NULL
) {
  ctrl <- .Call(
    mizu:::mizu_pool_create,
    workers,
    max_submitters,
    injection_cap,
    per_worker_cap,
    result_slots,
    slot_size
  )
  suffix <- .Call(mizu:::mizu_pool_suffix, ctrl)
  wks <- lapply(seq_len(workers) - 1L, function(slot) {
    wk <- .Call(mizu:::mizu_pool_worker_join, suffix, slot, ident)
    .Call(mizu:::mizu_pool_set_eval, wk)
    wk
  })
  list(
    ctrl = ctrl,
    wk = wks[[1L]],
    wks = wks,
    per_worker_cap = per_worker_cap
  )
}

# One worker-loop iteration: 1 = executed a task, 0 = none, -1 = shutdown.
# A task error longjmps out of the step — the eval hot path arms no
# handler — so publish it as the task's ERR result, as worker_main does.
pool_step <- function(p, timeout = 0, wk = p[["wk"]]) {
  e <- tryCatch(
    return(.Call(mizu:::mizu_pool_step, wk, timeout)),
    error = function(e) e
  )
  if (.Call(mizu:::mizu_pool_run_outcome, wk, e) != 0L) {
    stop(e)
  }
  1L
}

pool_idle_sweep <- function(p) {
  expect_identical(pool_step(p), 0L)
}

# Test-only: move up to n queued injection entries onto the worker's own
# deque (the stand-in for a nested submit)
pool_pull <- function(p, n, wk = p[["wk"]]) {
  .Call(mizu:::mizu_pool_deque_pull, wk, n)
}

# Orderly in-process teardown: the workers leave (their slots free), then
# the controller destroys (broadcast + unlink + release).
pool_end <- function(p) {
  for (wk in p[["wks"]]) {
    .Call(mizu:::mizu_pool_leave, wk)
  }
  .Call(mizu:::mizu_pool_destroy, p[["ctrl"]])
}

pool_align128 <- function(off) {
  (off + 127L) %/% 128L * 128L
}

pool_ring_bytes <- function(st) {
  test_constants[["MIZU_INJ_META_SIZE"]] +
    st[["injection_cap"]] * st[["slot_size"]]
}

pool_rings_off <- function(p) {
  st <- mizu_pool_info(p[["ctrl"]])
  off <- pool_align128(test_constants[["MIZU_POOL_HDR_SIZE"]])
  off <- pool_align128(
    off + st[["max_workers"]] * test_constants[["MIZU_WK_SLOT_SIZE"]]
  )
  off <- pool_align128(
    off + st[["max_submitters"]] * test_constants[["MIZU_SUB_SLOT_SIZE"]]
  )
  pool_align128(off + test_constants[["MIZU_TIER_SIZE"]])
}

pool_entry_off <- function(p, ring = 0L, entry = 0L) {
  st <- mizu_pool_info(p[["ctrl"]])
  pool_rings_off(p) +
    ring * pool_ring_bytes(st) +
    test_constants[["MIZU_INJ_META_SIZE"]] +
    entry * st[["slot_size"]]
}

pool_rs_off <- function(p, k = 0L) {
  st <- mizu_pool_info(p[["ctrl"]])
  off <- pool_align128(
    pool_rings_off(p) + st[["max_submitters"]] * pool_ring_bytes(st)
  )
  off <- pool_align128(
    off + st[["max_workers"]] * p[["per_worker_cap"]] * st[["slot_size"]]
  )
  off + k * st[["slot_size"]]
}

# Byte-level access to the region behind a root view, for layout tests:
# view_peek(x) opens the region read-only and returns a reader of
# (offset, n) -> raw. i64v() decodes little-endian int64 words whose high
# halves are zero (layout counts and offsets are small).
view_peek <- function(x) {
  rg <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_zc_view_name, x),
    FALSE
  )
  function(offset, n) .Call(mizu:::mizu_peek, rg, offset, n)
}

i64v <- function(r) {
  w <- readBin(r, "integer", n = length(r) / 4, size = 4, endian = "little")
  stopifnot(all(w[c(FALSE, TRUE)] == 0L))
  as.numeric(w[c(TRUE, FALSE)])
}

align64 <- function(b) .Call(mizu:::mizu_view_align64, b)

# A poke-crafted remote-leaf (tag 33) fixture for the MIZL remote-leaf
# reader: stage x (wrapped in a list by default) for region A and a
# one-element list for region B through one channel pair, with an RW
# mapping of B for poke_remote(), which rewrites B's directory entry 0 as
# a remote leaf — the identifier span over the orphaned local leaf bytes
# at offset 128 — so the consumer's lazy element extraction resolves it.
remote_leaf_pair <- function(x, wrap = TRUE) {
  p <- channel_pair(arena_size = 0)
  mizu_send(p[["host"]], if (wrap) list(x) else x)
  ya <- mizu_recv(p[["peer"]], 5)
  aname <- .Call(mizu:::mizu_zc_view_name, ya)
  mizu_send(p[["host"]], list(runif(40000)))
  yb <- mizu_recv(p[["peer"]], 5)
  rw <- .Call(
    mizu:::mizu_region_open,
    .Call(mizu:::mizu_zc_view_name, yb),
    TRUE
  )
  list(
    p = p,
    ya = ya,
    yb = yb,
    rw = rw,
    id = if (wrap) paste0(aname, "[1]") else aname
  )
}

i64raw <- function(x) {
  stopifnot(x >= 0 && x < 2^31)
  c(
    writeBin(as.integer(x), raw(), size = 4L, endian = "little"),
    as.raw(rep(0L, 4L))
  )
}

poke_remote <- function(
  fx,
  id = fx[["id"]],
  len,
  attrs = 0L,
  sxp = 33L,
  dsz = nchar(id, "bytes"),
  doff = 128L
) {
  entry <- c(
    i64raw(doff),
    i64raw(dsz),
    writeBin(as.integer(sxp), raw(), size = 4L, endian = "little"),
    writeBin(as.integer(attrs), raw(), size = 4L, endian = "little"),
    i64raw(len)
  )
  .Call(mizu:::mizu_poke, fx[["rw"]], 64, entry)
  if (dsz > 0) {
    .Call(mizu:::mizu_poke, fx[["rw"]], 128, charToRaw(id))
  }
  invisible(fx)
}
