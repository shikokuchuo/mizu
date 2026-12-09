# The load-time platform gate (64-bit pointer width, then the pidfd probe
# on Linux) lives in mizu_onload_probe.

test_that(".onLoad's platform probe passes on this platform", {
  expect_null(.Call(mizu:::mizu_onload_probe))
})

test_that("a forced DLL unload of a quiescent package leaves a clean exit", {
  skip_if_no_child_mizu()
  # The exit status is the assertion: a finalizer or thread left pointing
  # into the unmapped DLL crashes the child at exit.
  status <- child_status(
    '
    library(mizu)
    p <- mizu_pool(n_workers = 1L)
    t <- mizu_submit(p, 40 + 2)
    stopifnot(identical(mizu_collect(t, 10), 42))
    mizu_pool_stop(p)
    ch <- mizu_channel(quote(mizu_send(ch, mizu_recv(ch, 5))))
    mizu_send(ch, 1:10)
    stopifnot(identical(mizu_recv(ch, 10), 1:10))
    mizu_close(ch, 10)
    # Native-backed wrappers must finalize before dlclose.
    rm(p, t, ch)
    invisible(gc())
    dyn.unload(getLoadedDLLs()[["mizu"]][["path"]])
    stopifnot(is.null(getLoadedDLLs()[["mizu"]]))
  '
  )
  expect_identical(status, 0L)
})
