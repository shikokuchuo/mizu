# mizu (development version)

## New features

* `mizu_send()`, `mizu_submit()` and pool results now carry CPU `torch_tensor` objects, alone or in a list, to and from R and Python. They arrive as `mizu_tensor` objects, which need no tensor package, and the new `mizu_as_torch()` converts one to a `torch_tensor` without copying. Only the values are sent, so a tensor that requires grad arrives without its autograd graph.
* Added `mizu_recv_batch_async()`, the promise counterpart of `mizu_recv_batch()`, which resolves with up to `n` messages for high-throughput asynchronous receives.
* `mizu_as_arrow()` now accepts atomic vectors as single Arrow arrays and exports matrices flat in column-major order.
* `mizu_as_arrow()` now exports map results collected with `.collect = "view"` and received raw vectors without copying.
* Named character vectors and character matrices now cross between R and Python with all labels intact.
* Factors now return from Python as factors, with levels, ordering and names intact, instead of as character vectors. Named factors cross in both directions.
* `mizu_send()` accepts whole-day Arrow `date64` arrays and columns as `Date`, rejecting non-midnight values instead of converting them to `POSIXct`.
* Received character vectors and lists now accept in-place assignment such as `x[1] <- "a"` and `x$a <- 1`, which previously raised an error.

## Improvements

* The vignettes are now articles on the [package website](https://shikokuchuo.net/mizu/) and are no longer installed with the package.
* Faster pool operations with self-contained payloads.
* Faster one-shot streaming `mizu_call()` maps over ordinary atomic vectors.
* `mizu_send()` no longer requires nanoarrow for Arrow tables and record batch readers with supported column types.
* Faster `mizu_collect_any()` when any task has finished and `mizu_collect_all()` when every task has finished.
* Faster `mizu_as_arrow()` on large received data, which it no longer copies after the process that sent the data has exited.
* Faster `mizu_as_arrow()` exports and sends of atomic vectors and data frames to Python.
* Arrow table sends and re-sends are faster. Tables with missing values or factor columns, nested tables, and by-value sends all benefit.
* Arrow conversion of numeric, temporal, logical and factor columns is faster on macOS.
* `mizu_map()` is faster on small and medium inputs, with faster collection and lower shared-memory use for non-prepared maps collected by value. Spec-map runner submission is also faster.
* Large-payload sends and first reads of large zero-copy views on Linux are faster.
* Asynchronous channel receives and pool task promise resolution are faster, especially with many pending operations.
* Zero-copy sends of attributed vectors and list trees are faster.
* Lists and data frames that hold a received vector which has since been modified in place, sorted or grouped are now sent zero-copy instead of by value.
* Subsetting received atomic vector views with `[` is faster.

## Fixes

* Collecting a task cancelled with `mizu_cancel()` now always raises `mizu_error_cancelled`. It previously raised an unclassed error once a worker had passed the task.
* After `mizu_pool_stop()`, submitting to the pool now raises `mizu_error_stopped` and collecting one of its tasks raises `mizu_error_cancelled`.
* Unclassed errors no longer list `mizu_error` twice in their class.
* `mizu_collect_async()`, `mizu_collect_all_async()`, `mizu_collect_any_async()` and map promises on a pool joined with `mizu_pool_attach()` now reject with `mizu_error_cancelled` when the process that created the pool dies and no worker is left. They previously stayed pending until the next call that used the pool.
* A pool worker started by a custom launcher now responds more reliably to an interrupt that arrives just after it finishes a task.
* Task errors now retain their causes, map indices, and function context where possible.
* Large list trees now preserve the identity of shared environments, external pointers and weak references. Peers that use wire format version 1 fail at attach.
* Queued inline and streaming `mizu_map()` calls now report worker death instead of timing out or waiting indefinitely. Promise-armed inline maps reject likewise.
* Streaming `mizu_call()` maps preserve `integer64` elements without bit64 and no longer expand the complete input while slicing compact or shared-memory vectors.
* Sending an Arrow table, record batch, reader or nanoarrow object inside an environment or a closure now raises `mizu_error_not_portable`. It previously arrived as an object that errors on first use. A function defined in the same scope as a table holds it too, even when it does not use it.
* Lists that hold Arrow tables, record batches, readers or nanoarrow objects now arrive intact between R processes whatever else they hold. A table beside a value such as a large vector, `1:10` or an environment previously arrived as an object that errors on first use.
* A worker death no longer strands queued `mizu_map()` work when another worker remains alive.
* A peer's message edits during a read no longer corrupt `mizu_recv()` or `mizu_collect()` results. Zero-copy views also reject more corrupt shared-memory layouts.
* `mizu_send()` now verifies that Python peers can read re-sent views, including their labels, ordered-factor metadata, and nested list elements. Unsupported views fail at send time or cross by value instead of failing in the peer.
* Failed payload writes no longer publish partial channel messages or pool tasks. Later sends and submissions proceed normally.
* `mizu_send()` now accepts zero-extent arrays such as `matrix(integer(), 2L, 0L)` for Python peers instead of declining them.
* An invalid task or setup error no longer leaves valid tasks uncollectible during asynchronous pool collects.
* Wait verbs consistently reject invalid timeout values. An `NA` timeout no longer parks indefinitely.
* Zero-copy views now fail to open without read-only payload pages instead of returning writable views.
* `mizu_as_arrow()` now returns the same data for shared-memory and copied columns. Copied double columns preserve `NaN`, and copied character columns use `large_string`.
* Shared memory from cancelled tasks is released at the pool's next submit or collect. Idle workers also release finished maps, and R workers release streamed `mizu_call()` chunks.
* A mid-batch `mizu_submit_batch()` error now includes accepted task handles in `accepted`. Those tasks still run and remain collectible.
* `mizu_send()` now sends Arrow tables after a `mizu_map()` collection and no longer raises "attempt to apply non-function" (#19).
* Every task exit restores `mizu_current_pool()`, whether the task succeeds or fails. Later tasks no longer depend on garbage collection.
* Native `mizu_map()` character templates now validate and flatten results per worker batch. Type or length mismatches report the element index. Spec maps retain submitter-side validation.
* `mizu_cancel()` no longer disrupts later runs of a collected prepared map. It returns `FALSE` for a map promise already rejected by pool shutdown.
* Pool task promises now retry successfully after an interruption.
* Pool shutdown no longer waits an extra 50 ms after workers exit cleanly.
* Workers and channel peers now start with an empty global environment.

# mizu 0.1.1

* Faster sends of ALTREP atomic vectors to a Python peer.

# mizu 0.1.0

Initial release.

* `mizu_channel()`: lock-free SPSC channels between R processes — or between R and a Python peer — over POSIX shared memory or Win32 file mappings, with sentinel outcomes for a full ring, timeout, close, or peer death.
* `mizu_pool()`: work-stealing task pools over spawned workers — `mizu_submit()` / `mizu_collect()`, batch submission, `mizu_collect_any()` / `mizu_collect_all()`, worker retirement and respawn, nested submission, and classed remote errors.
* `mizu_map()`: a parallel map — streaming and prepared maps, `.template` output areas with a zero-copy `.collect = "view"`, and reproducible per-element random streams (`.seed`).
* Zero-copy vectors and data frames — received as ALTREP views, and a view sent on again crosses by reference.
* Zero-copy Arrow interchange — 'arrow' tables and record batches travel without copying, converting back with `mizu_as_arrow()`.
* Python interop — channels and pools mix with Python processes running pymizu: `mizu_py_launcher()` spawns peers and workers, `mizu_call()` task specs drive them, and data frames cross with full type fidelity.
* Event-driven async — `mizu_recv_async()`, `mizu_recv_handler()`, `mizu_collect_async()`, and `as.promise()` methods for channels, tasks, and maps over later and promises, ready for Shiny.
* Agent skill — an agent skill for AI coding assistants ships in the installed package at `skills/r-mizu`, picked up automatically by `btw` and similar tools.
* Housekeeping — `mizu_prune()` reclaims shared memory orphaned by dead processes; `mizu_pool_dump()` introspects a running or hung pool.
