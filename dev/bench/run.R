# The canonical row runner for the managed benchmark driver
# (../libmizu/tools/bench.py). Never run by hand for a comparison: the driver
# calls it through tools/bench-arm.sh, which pins the library, the build flags
# and the startup files. It serves the groups of mizu-bench-common.R's
# bench_registry(), the same workload closures the human reports time.
#
#   run.R --list                 the row registry, one JSON object per row
#   run.R --group <name> --json  five raw samples per row of one group
#   run.R --selftest             the paths mizu was loaded from, here and
#                                in one spawned worker
#
# A sample is a fixed number of operations, the row's `ops`, identical in
# every invocation. Each row takes one discarded warm-up sample and five
# measured ones, timed by bench::hires_time(). The runner reports the
# shortest sample as min_ms and leaves the floor to the driver. A row that
# fails emits `na` with the error message and the group carries on.

args <- commandArgs(trailingOnly = TRUE)
self <- sub("^--file=", "", grep("^--file=", commandArgs(FALSE), value = TRUE))
source(file.path(dirname(self[[1L]]), "mizu-bench-common.R"))

samples <- 5L

json_str <- function(x) {
  x <- gsub("\\", "\\\\", x, fixed = TRUE)
  x <- gsub("\"", "\\\"", x, fixed = TRUE)
  paste0("\"", gsub("[[:cntrl:]]+", " ", x), "\"")
}

emit <- function(...) {
  cat(..., "\n", sep = "")
  flush(stdout())
}

list_rows <- function() {
  for (group in bench_registry()) {
    for (row in group[["rows"]]) {
      emit(
        "{\"id\":",
        json_str(row[["id"]]),
        ",\"group\":",
        json_str(group[["name"]]),
        ",\"unit\":",
        json_str(row[["unit"]]),
        ",\"better\":",
        json_str(if (row[["rate"]]) "higher" else "lower"),
        ",\"tags\":[",
        paste(json_str(row[["tags"]]), collapse = ","),
        "],\"doc\":",
        json_str(row[["doc"]]),
        "}"
      )
    }
  }
}

emit_na <- function(row, reason) {
  emit(
    "{\"row\":",
    json_str(row[["id"]]),
    ",\"unit\":",
    json_str(row[["unit"]]),
    ",\"na\":",
    json_str(reason),
    "}"
  )
}

# A settled row runs a full gc() before each sample, outside the clock: its
# loop leaves one finalizable object per operation, and R's cost of that
# garbage climbs sample over sample until the next full collection.
sample_row <- function(row, state, now) {
  s <- row[["setup"]](state)
  on.exit(s[["teardown"]]())
  run <- s[["run"]]
  settled <- row[["settled"]]
  if (settled) {
    gc(FALSE)
  }
  run() # warm-up sample, discarded
  elapsed <- numeric(samples)
  for (i in seq_len(samples)) {
    if (settled) {
      gc(FALSE)
    }
    t0 <- now()
    run()
    elapsed[[i]] <- now() - t0
  }
  elapsed
}

measure_group <- function(name) {
  groups <- bench_registry()
  group <- Filter(function(g) identical(g[["name"]], name), groups)
  if (length(group) != 1L) {
    stop("unknown group: ", name)
  }
  group <- group[[1L]]
  suppressPackageStartupMessages(library(mizu))
  now <- bench::hires_time
  failed <- NULL
  state <- tryCatch(group[["open"]](), error = function(e) {
    failed <<- conditionMessage(e)
    NULL
  })
  if (is.null(failed)) {
    on.exit(group[["close"]](state))
  }
  for (row in group[["rows"]]) {
    if (!is.null(failed)) {
      emit_na(row, paste("group setup failed:", failed))
      next
    }
    reason <- NULL
    elapsed <- tryCatch(sample_row(row, state, now), error = function(e) {
      reason <<- conditionMessage(e)
      NULL
    })
    if (is.null(reason) && !all(is.finite(elapsed) & elapsed > 0)) {
      reason <- "the clock returned a non-positive sample"
    }
    if (!is.null(reason)) {
      emit_na(row, reason)
      next
    }
    values <- if (row[["rate"]]) {
      row[["ops"]] / elapsed
    } else {
      elapsed * 1e6 / row[["ops"]]
    }
    emit(
      "{\"row\":",
      json_str(row[["id"]]),
      ",\"unit\":",
      json_str(row[["unit"]]),
      ",\"samples\":[",
      paste(sprintf("%.9g", values), collapse = ","),
      "],\"min_ms\":",
      sprintf("%.6g", min(elapsed) * 1000),
      "}"
    )
  }
}

selftest <- function() {
  suppressPackageStartupMessages(library(mizu))
  here <- normalizePath(getNamespaceInfo("mizu", "path"))
  p <- mizu_pool(1L)
  on.exit(mizu_pool_stop(p))
  there <- mizu_collect(
    mizu_submit(p, normalizePath(getNamespaceInfo("mizu", "path"))),
    timeout = 60
  )
  if (!is.character(there) || length(there) != 1L) {
    stop("the worker did not report its mizu path")
  }
  emit(
    "{\"paths\":[",
    json_str(here),
    ",",
    json_str(there),
    "],\"version\":",
    json_str(as.character(utils::packageVersion("mizu"))),
    "}"
  )
}

if (identical(args, "--list")) {
  list_rows()
} else if (identical(args, "--selftest")) {
  selftest()
} else if (
  length(args) == 3L && identical(args[c(1L, 3L)], c("--group", "--json"))
) {
  measure_group(args[[2L]])
} else {
  message("usage: run.R --list | --group <name> --json | --selftest")
  quit(status = 2L)
}
