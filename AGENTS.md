# mizu

mizu is an R package for lock-free shared-memory IPC between R processes on one machine: an SPSC channel (`R/channel.R`) and a work-stealing task pool (`R/pool.R`) over POSIX shm / Win32 file mappings.
The transport, region layer and wire formats are the vendored **libmizu** core (`src/vendor/libmizu/`), a standalone, language-agnostic C11 library in its own upstream repo.
This package is its R binding: a `.Call` veneer, the SEXP staging/eval hooks, and the R-only subsystems (the compact codec, `mizu_map()`, the ALTREP view layer, the Arrow frame paths, the event-driven surface).
64-bit only; Linux needs kernel >= 5.3 (`pidfd_open`, no fallback).

Sibling repos, normally checked out alongside this one: `../libmizu` (the core, the upstream design authority) and `../pymizu` (the Python binding).
Their `AGENTS.md` files do not load from here: read the sibling's `AGENTS.md` before working in it.

## How these notes are organised

This file holds what applies to every task: commands, rules, cross-cutting invariants and conventions.
Subsystem mechanics are in `dev/design/`: read the matching file before changing the code it covers, and update it in the same change.

| Before changing | Read |
|---|---|
| `src/verbs*.c`, `src/stage_r.c`, `src/init.c`, the binding hooks, constants, vendoring, `R/spawn.R` | `dev/design/binding.md` |
| Payload tiers, `src/payload.c`, `src/codec.c`, `src/bounded.c`, retains and pins | `dev/design/payload-tiers.md` |
| `src/zc.c`, `src/view.c`, `src/view.h`, `src/serialize.c`, the MIZH/MIZS/MIZL layouts, REF and remote leaves | `dev/design/zero-copy.md` |
| `src/arrow.c`, `R/arrow.R` | `dev/design/arrow.md` |
| `R/pool.R`, `src/verbs_pool.c`, `src/condition.c` | `dev/design/pool.md` |
| `src/notify_r.c`, `src/notify_bridge.c`, `R/promise.R` | `dev/design/async.md` |
| `R/map.R`, `src/map.c`, `src/rng.c` | `dev/design/map.md` |
| `R/call.R`, `src/interop.c`, Python peers and workers | `dev/design/interop.md` |
| Fixture-driven tests, the Arrow / cross-language / promise test helpers | `dev/design/testing.md` |
| Vendor tools, the hook build, rchk, sanitizers, benchmarks, vignettes | `dev/design/tooling.md` |

Everything core-side has its design authority upstream: `../libmizu/DESIGN.md` (the invariants), `../libmizu/include/mizu.h` (the stable public API) and `../libmizu/include/mizu_ext.h` (the binding-author tier).

When adding to these notes: a rule that applies to every task goes here, a description of how a subsystem works goes in `dev/design/`, and history (commit ids, dates, what changed) goes in neither.
`python3 tools/check_agents_md.py` checks that every path and identifier the notes name still exists and that this file stays within its size budget; run it after editing them.

## Commands

```sh
R CMD INSTALL .                         # build + install
Rscript -e 'devtools::build_readme()'   # regenerate README.md from README.Rmd
Rscript dev/vignettes/precompile.R      # regenerate vignettes/{name}.qmd from dev/vignettes/_{name}.qmd
bash tools/vendor-libmizu.sh            # re-vendor src/vendor/libmizu/ (the core)
python3 tools/verify_vendor_libmizu.py  # verify every vendored source/fixture digest, any CWD
python3 tools/check_makevars.py         # check Makevars header/object consistency
MIZU_DEBUG=1 bash tools/test-hooks.sh   # vendor tests + clean-copy debug/hook suite + release proof
```

```R
# Executing code
devtools::load_all()

# Tests
devtools::test() # all tests
devtools::test(filter = "^{name}") # tests for files starting with {name}
devtools::test_active_file("R/{name}.R") # tests for R/{name}.R
devtools::test_active_file("R/{name}.R", desc = 'blah') # single test with exact description "blah" (no regexp)

# Test coverage
devtools::test_coverage() # all files
devtools::test_coverage_active_file("R/{name}.R") # coverage for R/{name}.R

# Documentation
devtools::document() # redocument package

# Run complete R CMD check
devtools::check()
```

**After changing `src/` or `R/`, run `R CMD INSTALL .` before the test suite.**
Cross-process tests spawn fresh `Rscript` children that `library(mizu)` from the *installed* library.
Under a bare `load_all()` they skip via `skip_if_no_child_mizu()`; with a stale installed copy the children run different code than the test process.

All files are air-formatted and the IDE formats on save: accept its >80-col rewraps in the test files you touch.

## Rules

- **Vendored core** — never edit `src/vendor/libmizu/` by hand; changes go upstream to libmizu and land here by re-running `tools/vendor-libmizu.sh` (default: the pinned ref).
- **Headers** — the package's own TUs compile against `mizu_ext.h`, never `internal.h` (only the vendored core TUs, `view.c` and `init.c`'s private-constants table include it).
- **View layer** — `src/view.h`, `src/view.c` and `src/serialize.c` are first-class sources that mori vendors from this repo.
  The paired `/* mori-vendor: strip begin <key> */` / `/* mori-vendor: strip end <key> */` comments are load-bearing vendoring anchors: keep them paired, keep the key spellings, move them with their code, and give any new embedder-only surface its own pair.
- **Generated docs** — edit `README.Rmd`, never `README.md`; edit `dev/vignettes/_{name}.qmd`, never `vignettes/`.
  Keep the `_pkgdown.yml` `articles:` grouping in sync when adding a vignette (each section needs a `navbar:` field).
- **Executable invariants** — for every new wire-format, ordering, lifetime, or memory-safety invariant, add a test, assertion, or other executable check.
- **Benchmarks** — the bench scripts and `test-benchmark.R` are report-only.
  A regression verdict comes only from `python3 ../libmizu/tools/bench.py ab --base <ref>`: quote its table in the pull request, and never rerun it to turn an inconclusive or regressed result into a pass.
  Never hand-edit a benchmark record file or the generated tables in `dev/bench/notes.md` (`dev/design/tooling.md`).

## Cross-cutting invariants

Shared by channel and pool.

- **Sentinels, not errors**: terminal states (ring full, timeout, orderly close, peer death) return class-tagged sentinels inheriting `"mizu_sentinel"` (`mizu_full`, `mizu_timeout`, `mizu_closed`, `mizu_peer_gone`) so hot loops stay branch-cheap.
  `mizu_is_sentinel()` is an identity test against the four interned singletons: a class test alone can't distinguish a genuine sentinel from a forwarded look-alike payload.
  The complement is the classed-error hierarchy (`R/conditions.R`, `src/condition.c`): constructors and `mizu_submit()` raise `mizu_error_*` subclasses with structured fields on failure.
  The split follows the shape of the call: the hot verbs that move payloads and wait with a bound (`mizu_send`/`mizu_recv`/`mizu_collect`/`mizu_map`) return sentinels for transport states, while a raised condition means stop and deal with it.
  Misuse stays a plain error.
  The async surface's rejections cross the same states as classed *errors* (`cond_closed()` / `cond_peer_gone()` / `cond_timeout()` in `R/conditions.R`): the class names match the sentinels', so `inherits(x, "mizu_closed")` works on either form.
- **Liveness lock is the death verdict**: a kernel-released exclusive flock/LockFileEx held for the process lifetime, fd-scoped so PID reuse can't fake "alive" (core-side: `vendor/libmizu/liveness.c`; the R-side `src/liveness.c` keeps only the `*_call` wrappers).
  The per-platform death listeners (`wait_linux.c` pidfd+epoll, `wait_macos.c` dispatch sources, `wait_win32.c` thread-pool waits, all core-side) are *wake triggers only*: the lock probe decides.
- **Parker protocol**: one epoch word per waiting entity (core-side `parker.c` + platform waiters: futex / `__ulock` / `WaitOnAddress` + named events).
  Every park site follows snapshot → announce → re-check → sleep-bounded.
  This handshake is the sole guarantee against lost wakeups: there is no watchdog behind it.
- **Crash atomicity**: all cross-process claims are copy-then-CAS (core-side), so a death mid-operation can't wedge a queue.
  Workers announce their claim (`in_flight_rs`) *before* CASing it, so a reaper (serialized by the liveness lock) fails exactly the tasks the dead worker had claimed.
- **Payload framing tiers** and **zero-copy views**: `dev/design/payload-tiers.md`, `dev/design/zero-copy.md`.
- **rchk-clean C**: zero bcheck findings in package code is the baseline (the "too many states" ERRORs are R's own `R.bc` functions); treat any new finding as a regression.
  Helpers return fresh SEXPs UNPROTECTED: the caller wraps the call in `PROTECT(...)`, and nothing allocates between.
  `UNPROTECT` takes a compile-time constant; a conditional PROTECT's match lives in the same branch.
  Fresh SEXPs leave helpers as return values, never `SEXP *` out-params.
  Conditions are signalled through NORET helpers ending in `Rf_error` (`mizu_cond_signal()`, `mizu_stop*()`), never a bare `Rf_eval` of `stop()`.
  Verification is in `dev/design/tooling.md`.

## Testing

`tests/testthat/helper.R` provides the two deterministic in-process harnesses — use them for protocol/ring mechanics instead of spawning processes:

- `channel_pair()` — both ends of one channel attached from the test process.
- `pool_pair()` — controller + worker handles in one process; `pool_step()` drives the worker loop one claim at a time; `pool_end()` tears down.

Also in `helper.R`:

- `kill_hard()` / `pid_alive()` — always use these: `tools::SIGKILL` is NA on Windows and `pskill(pid, 0)` *kills* there; `pid_alive()` is zombie-aware via `pid_zombie()`.
- `wait_until()` — polls a condition up to a timeout.
- `echo_expr` — the canonical peer echo loop; `channel_end()` — orderly channel teardown.
- `pool_pull()` — moves injection entries onto a worker's own deque.
- `foreign_pair()` — a foreign-hinted `channel_pair()`: the host stages interop.
- `rc_of()` — a view's region refcount/flags.
- `skip_if_no_reaper()` — the `mizu_prune()` orphan-reaping tests need a PID 1 that reaps.

Cross-language tests key on `Sys.which("python3")`: run them locally with the absolute form `PATH="$HOME/r/pymizu/.venv/bin:$PATH"`.
A relative venv path falls through to the system python3, and every one of them then skips silently.

Conventions:

- Tests for `R/{name}.R` go in `tests/testthat/test-{name}.R`.
- All new code should have an accompanying test.
- If there are existing tests, place new tests next to similar existing tests.
- Strive to keep your tests minimal with few comments.
- Never put code in a `test-{name}.R` file outside of a `test_that()` block. Instead, use `tests/testthat/helper.R` or `tests/testthat/helper-{name}.R`.
- Avoid `expect_true()` and `expect_false()` in favor of specific expectations with better failure messages — e.g. newer `expect_all_true()`, `expect_all_equal()`, `expect_r6_class()`.
- For errors and warnings, prefer `expect_snapshot(error = TRUE)` / `expect_snapshot()` so the full text stays reviewable; use `expect_error()` / `expect_warning()` only when the condition has a known class.
- On R < 4.6 `identical()` materializes ALTREP views (writable `DATAPTR`), firing the zc release early: assert view refcounts before deep value comparisons, never after.
- Holding live views past the 256 MB lent budget trips the Linux churn fallback (staging degrades to the copy tiers).
  A test that asserts the fallback needs `skip_on_os(c("mac", "windows"))`; small held-view sets stay on the zero-copy tiers on every platform.
- Avoid the `.package` argument to `local_mocked_bindings()` (it modifies another package's namespace); instead create a mockable version of the function in this package. See `?local_mocked_bindings`.
- When a CRAN skip is warranted for one case inside a test, put `skip_on_cran()` at the top of the parent test; never split the case into its own `test_that()`.

## Writing

- **Comments** — keep only succinct, non-obvious rationale or contracts that code cannot express; drop restatement, duplicates, history and plan ids, and test narration.
  For any invariant code can enforce, make the code authoritative with a static assertion, assertion, type, or test; do not restate the condition in a comment.
- **NEWS** — entries are user-facing: the observable symptom or behavior and its trigger, never the internal mechanism (name the verb that hung, not the lock that raced).
  Before committing, re-read every new entry without the diff: if it explains how the fix works or requires implementation knowledge, rewrite it around the affected public operation, its trigger and the observable result.
  Public API names are allowed; implementation-only vocabulary is not.
  Entries carry no performance numbers (write "Faster X on Y"; the evidence is the `ab` table in the pull request).
- **Docs prose** — plain wording in running prose (README, roxygen, vignettes), but keep the "term — gloss" em-dashes in bullets, definition lists and tables.
- **Plans** — when asked to create a plan, save it as `.posit/assistant/plans/YYYY-MM-DD-HHMM-<slug>.md` (gitignored).

## Package development

### Running R

In rough order of desirability: `executeCode()` if available (user-shared session); an R REPL tool such as `mcp__r__repl` (sandboxed: no network, no file access outside the working directory) or `btw::run_r`; otherwise `Rscript -e "code"`.

### Documentation

- Export and roxygen2-document every user-facing function; internal functions get no roxygen documentation.
- Wrap roxygen2 comments to 80 characters.
- Always re-document the package after changing a roxygen2 comment.
- The pkgdown site (`_pkgdown.yml`, https://shikokuchuo.net/mizu/) is the function index: keep its `reference:` grouping in sync when adding exported functions.
- The vignettes deliberately carry no functions-at-a-glance table (the site reference covers it): don't re-add one.

## Git

- Commit messages: a short single-line summary, no body — describe the change, don't enumerate every file or edit.
- PR descriptions: brief, tidyverse-style plain English.
- Only push when the user explicitly requests it.
