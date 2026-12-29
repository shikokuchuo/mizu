# Child-spawn helper: a static Rscript runner with the expression and the
# host's .libPaths() carried hex-encoded in argv — no host state mutated.

test_that("mizu_spawn propagates the host library paths via argv", {
  skip_on_cran()
  f <- tfile()
  old <- Sys.getenv("R_LIBS", unset = NA)

  mizu:::mizu_spawn(sprintf(
    '
    tmp <- paste0(%s, ".tmp")
    writeLines(.libPaths(), tmp)
    file.rename(tmp, %s)
  ',
    deparse(f),
    deparse(f)
  ))

  expect_identical(Sys.getenv("R_LIBS", unset = NA), old)
  expect_true(wait_for_file(f))
  child_libs <- normalizePath(readLines(f), mustWork = FALSE)
  host_libs <- normalizePath(.libPaths(), mustWork = FALSE)
  expect_true(all(host_libs %in% child_libs))
})

test_that("a path separator in a library path survives the child spawn", {
  skip_on_cran()
  lib <- tempfile(paste0("lib", .Platform[["path.sep"]], "dir"))
  dir.create(lib)
  old <- .libPaths()
  .libPaths(c(lib, old))
  on.exit(.libPaths(old), add = TRUE)
  f <- tfile()

  mizu:::mizu_spawn(sprintf(
    '
    tmp <- paste0(%s, ".tmp")
    writeLines(.libPaths(), tmp)
    file.rename(tmp, %s)
  ',
    deparse(f),
    deparse(f)
  ))

  expect_true(wait_for_file(f))
  child_libs <- normalizePath(readLines(f), mustWork = FALSE)
  expect_true(normalizePath(lib) %in% child_libs)
})

test_that("mizu_spawn runs a static script instead of Rscript -e", {
  skip_on_cran()
  f <- tfile()
  mizu:::mizu_spawn(sprintf("writeLines(commandArgs(FALSE), %s)", deparse(f)))
  expect_true(wait_for_file(f))
  args <- readLines(f)
  expect_false("-e" %in% args)
  expect_true(any(startsWith(args, "--file=")))
})

test_that("mizu_spawn round-trips expressions with quoting hazards", {
  skip_on_cran()
  f <- tfile()
  payload <- "a'b\"c\\d e\tf $PATH `id` %x% é"
  mizu:::mizu_spawn(sprintf("writeLines(%s, %s)", deparse(payload), deparse(f)))
  expect_true(wait_for_file(f))
  expect_identical(readLines(f, encoding = "UTF-8"), payload)
})

test_that("the child runner leaves the global environment empty", {
  skip_on_cran()
  f <- tfile()
  mizu:::mizu_spawn(sprintf(
    "
    tmp <- paste0(%s, '.tmp')
    writeLines(c('names:', ls(globalenv(), all.names = TRUE)), tmp)
    file.rename(tmp, %s)
  ",
    deparse(f),
    deparse(f)
  ))
  expect_true(wait_for_file(f))
  expect_identical(readLines(f), c("names:", "tmp"))
})

test_that("mizu_spawn validates its input", {
  expect_error(mizu:::mizu_spawn(42))
  expect_error(mizu:::mizu_spawn(c("a", "b")))
  expect_error(mizu:::mizu_spawn(NA_character_))
  expect_error(mizu:::mizu_spawn(""))
})

test_that("spawn_peer admits only prefix-stripped region-name suffixes", {
  expect_error(mizu:::spawn_peer("evil'; echo pwned"))
  expect_error(mizu:::spawn_peer("/mizu_1a2b_3c4d")) # full name, not suffix
  expect_error(mizu:::spawn_peer("1A2B_3C4D")) # uppercase hex
})

test_that("the child runner resolves to inst/ in a source layout", {
  root <- tempfile()
  dir.create(file.path(root, "inst", "scripts"), recursive = TRUE)
  file.create(file.path(root, "inst", "scripts", "mizu-child.R"))
  expect_identical(
    mizu:::mizu_child_script(root),
    file.path(root, "inst", "scripts", "mizu-child.R")
  )
  dir.create(file.path(root, "scripts"))
  file.create(file.path(root, "scripts", "mizu-child.R"))
  expect_identical(
    mizu:::mizu_child_script(root),
    file.path(root, "scripts", "mizu-child.R")
  )
})

test_that("a cached pymizu probe revalidates against the package file", {
  skip_on_cran()
  skip_on_os("windows")
  python3 <- unname(Sys.which("python3"))
  skip_if_not(nzchar(python3), "python3 unavailable")
  # a private interpreter path: the probe cache keys on it, so no earlier
  # cache entry (e.g. a venv python with real pymizu) can leak in. The
  # wrapper's -S hides site-packages, so a real pymizu installed for
  # python3 (CI's cross-language setup) stays invisible after the removal
  bindir <- tempfile()
  dir.create(bindir)
  python <- file.path(bindir, "python3")
  writeLines(c("#!/bin/sh", sprintf('exec "%s" -S "$@"', python3)), python)
  Sys.chmod(python, "755")
  root <- tempfile()
  dir.create(file.path(root, "pymizu"), recursive = TRUE)
  file.create(file.path(root, "pymizu", "__init__.py"))
  file.create(file.path(root, "pymizu", "child.py"))
  old <- Sys.getenv("PYTHONPATH", unset = NA)
  Sys.setenv(PYTHONPATH = root)
  on.exit(
    if (is.na(old)) {
      Sys.unsetenv("PYTHONPATH")
    } else {
      Sys.setenv(PYTHONPATH = old)
    },
    add = TRUE
  )
  expect_true(mizu:::pymizu_prober(python, "child")) # caches the init file
  unlink(root, recursive = TRUE)
  expect_false(mizu:::pymizu_prober(python, "child")) # stale entry re-probed
  err <- expect_error(
    mizu_py_launcher(python = python),
    "needs the Python package 'pymizu'"
  )
  # the probe's exit status and stderr tail ride the error: the
  # interpreter's import failure, and the search path it printed first
  msg <- conditionMessage(err)
  expect_match(msg, "exit status 1", fixed = TRUE)
  expect_match(msg, "ModuleNotFoundError", fixed = TRUE)
  expect_match(msg, "python3", fixed = TRUE)
})

test_that("an interpreter path containing a space still spawns", {
  skip_on_cran()
  skip_on_os("windows")
  python3 <- unname(Sys.which("python3"))
  skip_if_not(nzchar(python3), "python3 unavailable")
  # system2 quotes the command itself; a pre-quoted path would fail here
  bindir <- tempfile("bin with space")
  dir.create(bindir)
  python <- file.path(bindir, "python3")
  writeLines(c("#!/bin/sh", sprintf('exec "%s" "$@"', python3)), python)
  Sys.chmod(python, "755")
  root <- tempfile()
  dir.create(file.path(root, "pymizu"), recursive = TRUE)
  file.create(file.path(root, "pymizu", "__init__.py"))
  file.create(file.path(root, "pymizu", "child.py"))
  old <- Sys.getenv("PYTHONPATH", unset = NA)
  Sys.setenv(PYTHONPATH = root)
  on.exit(
    if (is.na(old)) {
      Sys.unsetenv("PYTHONPATH")
    } else {
      Sys.setenv(PYTHONPATH = old)
    },
    add = TRUE
  )
  expect_true(mizu:::pymizu_prober(python, "child"))
})

test_that("mizu_py_launcher probes the interpreter for pymizu", {
  expect_snapshot(
    mizu_py_launcher(python = "/nonexistent/python3"),
    error = TRUE
  )
})

test_that("mizu_py_launcher needs a python3 on the PATH by default", {
  skip_on_cran() # swaps PATH process-wide; the snapshot is CRAN-skipped anyway
  old <- Sys.getenv("PATH")
  Sys.setenv(PATH = tempdir())
  out <- tryCatch(mizu_py_launcher(), error = conditionMessage)
  Sys.setenv(PATH = old)
  expect_snapshot(out)
})

test_that("spawn_worker validates the join token and slot", {
  expect_error(
    mizu:::spawn_worker("evil'; echo pwned", 0L),
    "malformed join token"
  )
  expect_error(mizu:::spawn_worker("1a2b_3c4d", -1L), "malformed join token")
})
