---
name: r-mizu
description: >
  Write correct R code for async and parallel computing with mizu: task pools,
  parallel map, channels and promises over shared memory on one machine. Use
  when running R code in parallel or in the background, speeding up a loop or
  lapply, using promises or Shiny ExtendedTask, sharing data with R or Python
  processes, or converting from future, parallel or mirai. Defer to the r-mirai
  skill for work spanning more than one machine (SSH, HPC).
metadata:
  author: Charlie Gao (@shikokuchuo)
  version: "1.1"
license: MIT
---

# mizu: async and parallel R over shared memory

mizu runs R code on worker processes on the same machine and moves data between
them through shared memory. A task round trip costs about a microsecond, so
divide work as finely as it naturally divides, and large vectors and data
frames arrive as zero-copy views instead of copies.

Needs R >= 4.3, 64-bit (Linux: kernel >= 5.3). The API is experimental: where
an installed help page disagrees with this skill, follow the help page.

**One machine only.** Shared memory stops at the machine boundary and mizu has
no remote launcher. For SSH workers, Slurm/SGE/PBS/LSF clusters, cloud
launchers or anything distributed, use mirai (the **r-mirai** skill). The two
combine: mirai fans out across nodes, and each mirai daemon can run its own
mizu pool.

```r
library(mizu)

p <- mizu_pool(n_workers = 4L)                       # spawns 4 R workers

t <- mizu_submit(p, sum(x) + y, x = 1:10, y = 100)   # returns a handle at once
mizu_collect(t)                                      # 155; blocks until done

m <- mizu_map(p, 1:5, \(i) i * 2L, .template = integer(1))
mizu_collect(m)                                      # 2 4 6 8 10

mizu_pool_stop(p)                                    # stops workers, frees memory
```

Create one pool and reuse it: starting workers takes a few tenths of a second,
a task on a running pool about a microsecond. Size it to the cores available
(`parallel::detectCores()`), fewer on a shared server. Stop every pool you
create: `on.exit(mizu_pool_stop(p))` in a function,
`onStop(function() mizu_pool_stop(p))` in a Shiny app.

## A task carries everything it needs

`mizu_submit()` captures its expression unevaluated. A worker evaluates it in a
fresh environment holding only the named arguments from `...`, on top of an
empty global environment with the base packages and mizu attached. Nothing from
your session is visible and no globals are detected for you. A missing object
errors on the worker and surfaces at `mizu_collect()`, not at submit.

### Rule 1: pass every object by name, under the name the expression uses

```r
# WRONG: fit and df live in your session, not on the worker
t <- mizu_submit(p, predict(fit, df))

# CORRECT
t <- mizu_submit(p, predict(fit, df), fit = fit, df = df)
```

An unnamed argument is an error.

### Rule 2: qualify package functions, or load the package in the expression

Any worker may run any task, so a `library()` call in one task does not prepare
the worker that runs the next. There is no `everywhere()`.

```r
# WRONG
t <- mizu_submit(p, filter(df, x > 5), df = df)

# CORRECT
t <- mizu_submit(p, dplyr::filter(df, x > 5), df = df)
t <- mizu_submit(p, { library(dplyr); filter(df, x > 5) }, df = df)
```

### Rule 3: a function sees its own environment, not the task's arguments

Task arguments are bound in the task's environment. A function looks names up
in the environment it was *defined* in, and what that is on the worker depends
on where the definition sits:

- **Top level of a script or the console**: a reference to the global
  environment, which on the worker is the worker's own empty one. A helper the
  function calls is not found there, even when the helper was also passed.
- **Inside a function or `local()`**: that environment, by value. Helpers
  defined beside the function travel with it, and so does everything else
  there, on every submit. Shiny sources app.R into such an environment.
- **A package**: its namespace, which the worker loads from the installed
  package.

```r
helper <- function(x) x * 2
g <- function(x) helper(x)

# WRONG: could not find function "helper"
t <- mizu_submit(p, g(1), g = g, helper = helper)

# CORRECT: make the dependency a parameter
g <- function(x, helper) helper(x)
t <- mizu_submit(p, g(1, helper), g = g, helper = helper)

# CORRECT: define what the task needs inside the expression
t <- mizu_submit(p, {
  helper <- function(x) x * 2
  helper(1)
})
```

When a self-contained function drags a large environment, give it a clean one
before passing it: `environment(f) <- globalenv()`.

The same rules hold for `.f` in `mizu_map()`: constants and helpers go through
`...` and arrive as extra arguments to `.f`.

## Tasks

```r
t <- mizu_submit(p, slow(x), x = x)
r <- mizu_collect(t, timeout = 30)    # mizu_timeout sentinel on expiry
if (mizu_is_sentinel(r)) ...          # the task keeps running; collect again later

ts <- list(a = mizu_submit(p, f(1), f = f), b = mizu_submit(p, g(2), g = g))
mizu_collect_all(ts, timeout = 60)    # list in input order, names kept
mizu_collect_any(ts, timeout = 60)    # list(index =, value =) of the first done
```

- A result is collected exactly once; a second `mizu_collect()` is an error.
- A task that errors re-raises its original condition, classes intact, at
  collect. From `mizu_collect_all()` / `mizu_collect_any()` it carries an
  `index` field and consumes only that handle; a timeout consumes nothing.
- `mizu_cancel(t)` skips a queued task and discards the result of a running
  one; a later collect raises `mizu_error_cancelled`.
- For many small tasks use `mizu_map()`, not a loop of `mizu_submit()`.
- A submitter may hold 4096 uncollected tasks (`result_slots`); past that
  `mizu_submit()` raises `mizu_error_slots_exhausted`. Collect as you go.
- Inside a task, `mizu_current_pool()` is the pool it runs on. Nested submits
  and maps cannot deadlock: a worker waiting on a nested collect runs other
  tasks meanwhile.

`?mizu_pool` covers sizing and growing a pool, `?mizu_submit_batch` submitting
pre-quoted expressions in one call, and `?mizu_default_pool` the idiom for
package code that should use the caller's pool.

## Parallel map

`mizu_map()` shares `.f`, its constants and `.x` with the workers once and
balances the elements across them, so the cost per element approaches
`lapply()` and there is no need to chunk by hand.

```r
m <- mizu_map(p, 1:100, \(i, k) i * k, k = 3)                  # constants via ...
mizu_collect(m)                                                # list; names of .x kept

m <- mizu_map(p, rnorm(1e5), abs, .template = numeric(1))      # numeric vector
m <- mizu_map(p, 1:3, \(i) c(i, i^2), .template = numeric(2))  # a 2 x 3 matrix

m <- mizu_map(p, 1:4, \(i) rnorm(i), .seed = 123L)             # reproducible
```

- `.template` works like `vapply()`'s `FUN.VALUE`. Use it whenever every result
  has one type and length: results skip serialization.
- `.seed` gives each element its own L'Ecuyer-CMRG stream, so results are
  identical for any worker count. `set.seed()` in your session does not reach
  the workers.
- `.x` is indexed with `[[`, so a data frame maps over its columns. For rows,
  or for several parallel inputs, map over `seq_len(n)` and pass the data as
  constants.
- An error in `.f` re-raises at collect with a `mizu_map_index` field naming
  the element, and stops the rest of the map.
- Unlike a task, a map whose `mizu_collect(m, timeout = )` expires is cancelled
  and its handle is spent.
- To rerun one map many times, stage it once with
  `pm <- mizu_map_prepare(p, x, f, ...)` and call `mizu_map_run(pm, .seed = s)`
  per run.
- `?mizu_map` covers `.n_chunks` (very uneven element times), `.stream` (an
  `.x` too large to share whole) and `.collect = "view"` (a zero-copy result).

## Outcomes: sentinels for waiting states, conditions for failures

`mizu_send()`, `mizu_recv()` and `mizu_collect()` *return* a sentinel for the
ordinary states of a loop: `mizu_timeout` (nothing yet), `mizu_full` (channel
full), `mizu_closed` (orderly close), `mizu_peer_gone` (peer died). Nothing is
signalled, so `tryCatch()` cannot see them; test the value with
`mizu_is_sentinel(x)` or `inherits(x, "mizu_timeout")`.

Failures raise classed conditions inheriting `mizu_error`, listed in
`?mizu_error`. A task's own error keeps its original classes and fields.
Dispatch on class, not on message text:

```r
r <- tryCatch(
  mizu_collect(t),
  mizu_error_worker_died = \(e) retry(),   # only that worker's tasks fail
  mizu_error_cancelled = \(e) NULL,
  error = \(e) e                           # the task's own error
)
```

## Promises and Shiny

Task and map handles work as promises: `then(t, fn)`, `as.promise(t)` and the
promise pipes resolve with the value `mizu_collect()` would return and reject
with the condition it would raise. This needs the later and promises packages.

```r
library(promises)
then(mizu_submit(p, slow(x), x = x), onFulfilled = print, onRejected = warning)
as.promise(mizu_map(p, 1:100, f, .template = numeric(1))) %...>% sum() %...>% print()
```

Shiny runs the event loop for you; in a script, drive it with
`later::run_now()`. A handle with a pending promise refuses a blocking
`mizu_collect()`, but `mizu_cancel()` still works and rejects the promise.
`mizu_collect_async(t, timeout = )`, `mizu_collect_all_async()` and
`mizu_collect_any_async()` are the promise forms of the collect functions.

```r
library(shiny)
library(bslib)
library(mizu)

p <- mizu_pool(n_workers = 4L)         # one pool serves every session
onStop(function() mizu_pool_stop(p))

ui <- page_fluid(
  numericInput("n", "n", 1e6),
  input_task_button("run", "Run"),
  verbatimTextOutput("result")
)

server <- function(input, output, session) {
  task <- ExtendedTask$new(
    function(n) mizu_submit(p, mean(rnorm(n)), n = n)   # invoke args, by name
  ) |> bind_task_button("run")
  observeEvent(input$run, task$invoke(input$n))
  output$result <- renderPrint(task$result())
}

shinyApp(ui, server)
```

A helper defined in app.R carries the whole app environment under Rule 3
(`ui`, `server`, about 2 MB per click for a bslib page). Inline its body as
above, define it inside the expression, or set
`environment(f) <- globalenv()` before passing it.

## Channels

A channel is a two-way link to one child process: use it for streaming or
request/response with a long-lived process, and a pool for computation.
`mizu_channel()` spawns the child, evaluates a *quoted* expression there with
`ch` bound to the child's end, and returns your end.

```r
ch <- mizu_channel(quote(repeat {
  x <- mizu_recv(ch, timeout = 30)
  if (mizu_is_sentinel(x)) break
  mizu_send(ch, x * 2)
}))
mizu_send(ch, 21)
mizu_recv(ch, timeout = 5)      # 42
mizu_close(ch)
```

- An error in the child arrives as a *value*: test with
  `mizu_is_remote_error(x)`, raise with `stop(x)`.
- `mizu_send_batch()` / `mizu_recv_batch()` move a list of messages in one
  call.
- In an event loop: `mizu_recv_async(ch)` for the next message,
  `mizu_recv_batch_async(ch, n)` for a burst,
  `mizu_recv_handler(ch, fn, batch = TRUE)` for a stream.
- Large payloads arrive as views that hold shared memory until
  garbage-collected, so do not accumulate them.

## Python

Workers and channel peers can be Python processes running pymizu.
`mizu_py_launcher()` spawns them from `python3` on the `PATH`; pass `python =`
for a virtual environment. A Python pool refuses `mizu_submit()`: build a
language-neutral task with `mizu_call()` and submit it with
`mizu_submit_call()`, or map with a `mizu_call()` spec as `.f`.

```r
p <- mizu_pool(2L, launcher = mizu_py_launcher())
t <- mizu_submit_call(p, mizu_call("numpy.quantile", faithful$eruptions, q = 0.5))
mizu_collect(t)
m <- mizu_map(p, faithful$eruptions, mizu_call("numpy.log"), .template = numeric(1))
```

Vectors, strings, lists (a dict), data frames (a `pymizu.Frame`), factors,
matrices, dates, Arrow tables and CPU torch tensors cross, large ones without
copying. `POSIXlt`, S4 objects and data.tables raise `mizu_error_not_portable`
(fields `path`, `reason`, `remedy`). A Python exception raises
`mizu_error_remote` at collect. `mizu_as_arrow()` and `mizu_as_torch()` convert
received data without copying. See
<https://shikokuchuo.net/mizu/articles/interop.html>.

## Converting from other frameworks

List every object the expression uses from the calling environment and pass it
by name. Nothing is inferred.

| Elsewhere | mizu |
|---|---|
| `plan(multisession, workers = 4)` / `makeCluster(4)` / `daemons(4)` | `p <- mizu_pool(4L)` |
| `future(expr)` / `mirai(expr, x = x)` / `future_promise(expr)` | `mizu_submit(p, expr, x = x)` |
| `value(f)` / `m[]` | `mizu_collect(t)` |
| `future_lapply()` / `parLapply()` / `mirai_map()[]` | `mizu_collect(mizu_map(p, X, FUN))` |
| `clusterExport()` / `everywhere()` | pass by name per task; `pkg::fn` for packages |
| `future.seed = TRUE` / `clusterSetRNGStream()` / `daemons(seed = )` | `.seed = 123L` on `mizu_map()` |
| `plan(sequential)` / `stopCluster()` / `daemons(0)` | `mizu_pool_stop(p)` |

To pass a whole environment, as `mirai(expr, environment())` does:
`do.call(mizu_submit, c(list(p, quote(expr)), as.list(environment())))`.

## Debugging

- `object 'x' not found` or `could not find function` at collect means a rule
  above was missed: the name was not passed (1), a package function was not
  qualified (2), or a passed function calls a helper it cannot see (3).
- Worker output reaches your console; send it to files with
  `mizu_pool(4L, launcher = mizu_launcher(stdout = "out.log", stderr = "err.log"))`.
- `mizu_pool_dump(p)` is the first tool for a pool that hangs;
  `mizu_pool_info(p)` and `mizu_pool_stats(p)` give state and counters. See
  <https://shikokuchuo.net/mizu/articles/operations.html>.
- Linux containers need `/dev/shm` sized for the data in flight
  (`docker run --shm-size=4g`).
- Pool and channel handles do not survive `fork()`: keep them out of
  `mclapply()` children.

Rendered documentation: https://shikokuchuo.net/mizu/.
