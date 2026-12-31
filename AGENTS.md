# mizu

R binding for libmizu: lock-free shared-memory IPC between R processes, with SPSC channels and work-stealing pools. The vendored core owns transport, regions and wire formats; this repo owns the R/C binding and R-only subsystems. 64-bit only; Linux requires kernel >= 5.3 (`pidfd_open`, no fallback).

Sibling repos: `../libmizu` (core and design authority) and `../pymizu` (Python binding). Their instructions do not load from here: read a sibling's `AGENTS.md` before working there.

## Read before editing

Read the matching design note before changing its subsystem, and update it in the same change. Keep subsystem mechanics there, not here; keep history out of both.

| Before changing | Read |
|---|---|
| `src/verbs*.c`, `src/stage_r.c`, `src/init.c`, binding hooks, constants, vendoring, `R/spawn.R` | `dev/design/binding.md` |
| Payload tiers, `src/payload.c`, `src/codec.c`, `src/bounded.c`, retains and pins | `dev/design/payload-tiers.md` |
| `src/zc.c`, `src/view.c`, `src/view.h`, `src/serialize.c`, MIZH/MIZS/MIZL, REF and remote leaves | `dev/design/zero-copy.md` |
| `src/arrow.c`, `R/arrow.R` | `dev/design/arrow.md` |
| `R/pool.R`, `src/verbs_pool.c`, `src/condition.c` | `dev/design/pool.md` |
| `src/notify_r.c`, `src/notify_bridge.c`, `R/promise.R` | `dev/design/async.md` |
| `R/map.R`, `src/map.c`, `src/rng.c` | `dev/design/map.md` |
| `R/call.R`, `src/interop.c`, Python peers and workers | `dev/design/interop.md` |
| Fixture-driven, Arrow, cross-language and promise tests | `dev/design/testing.md` |
| Vendor tools, hooks, rchk, sanitizers, benchmarks, vignettes | `dev/design/tooling.md` |

Core-side design authority is `../libmizu/DESIGN.md`; its public contracts are `../libmizu/include/mizu.h` and `../libmizu/include/mizu_ext.h`.
After editing these notes, run `python3 tools/check_agents_md.py`.

## Build and test

```sh
R CMD INSTALL .
bash tools/vendor-libmizu.sh
python3 tools/verify_vendor_libmizu.py
MIZU_DEBUG=1 bash tools/test-hooks.sh
```

```R
devtools::load_all()
devtools::test()
devtools::test(filter = "^{name}")
devtools::test_active_file("R/{name}.R")
devtools::document()
devtools::check()
```

**After changing `src/` or `R/`, run `R CMD INSTALL .` before testing.** Cross-process tests load the installed package in fresh `Rscript` children; otherwise they skip or run stale code.
Prefer `executeCode()`, then `mcp__r__repl` or `btw::run_r`, otherwise `Rscript`.
Files are air-formatted; accept the IDE's >80-column rewraps in touched test files.

## Rules

- Never edit `src/vendor/libmizu/` directly. Change libmizu upstream and re-vendor with `tools/vendor-libmizu.sh`.
- Package TUs include `mizu_ext.h`, never `internal.h`; only vendored core TUs, `view.c` and `init.c`'s private-constants table may include the latter.
- `src/view.h`, `src/view.c` and `src/serialize.c` are vendored by mori. Preserve paired `mori-vendor: strip` anchors and their keys, move them with their code, and add a pair for each new embedder-only surface.
- Edit `README.Rmd`, not `README.md`; edit `dev/vignettes/_{name}.qmd`, not generated `vignettes/`. Sync `_pkgdown.yml` article and reference groups when adding content.
- Add an executable check for every new wire-format, ordering, lifetime or memory-safety invariant.
- Benchmarks are report-only except `python3 ../libmizu/tools/bench.py ab --base <ref>`. Run `ab` against the merge base before every push that changes `src/` or `R/`, whatever the change is for, and quote its table in the PR. Never judge a change too small to measure: only the user waives the run or a regressed/inconclusive verdict. Never rerun to convert such a verdict into a pass, or hand-edit records and generated tables.
- Transport states from `mizu_send()`, `mizu_recv()`, `mizu_collect()` and `mizu_map()` are interned sentinels (`mizu_full`, `mizu_timeout`, `mizu_closed`, `mizu_peer_gone`); constructors and `mizu_submit()` raise `mizu_error_*` conditions, while misuse is a plain error. Async rejections use errors with matching class names. Use `mizu_is_sentinel()`, an identity test, rather than a class test that accepts look-alike payloads.
- Keep package C rchk-clean. Helpers return fresh SEXPs UNPROTECTED as return values, never through `SEXP *` out-params; callers immediately `PROTECT()` with no intervening allocation. `UNPROTECT()` takes a compile-time constant, and conditional protection is matched in the same branch. Signal conditions through NORET helpers ending in `Rf_error`, never bare `Rf_eval()` of `stop()`.

## Testing

- Prefer the in-process `channel_pair()` and `pool_pair()` harnesses from `tests/testthat/helper.R` for protocol/ring mechanics; use `pool_step()` and `pool_end()` to drive and tear down pools.
- Always use `kill_hard()` and `pid_alive()` for process tests: Windows makes the obvious alternatives unsafe, and `pid_alive()` is zombie-aware.
- Put tests for `R/{name}.R` in `tests/testthat/test-{name}.R`, next to similar cases. Add tests with new code, and keep all code in `test_that()` blocks or a helper file.
- Prefer specific expectations over `expect_true()`/`expect_false()`. Snapshot errors/warnings unless the condition has a known class.
- Run cross-language tests with `PATH="$HOME/r/pymizu/.venv/bin:$PATH"`; a relative venv path selects system Python and silently skips them.
- On R < 4.6, assert ALTREP view refcounts before deep value comparisons: `identical()` can materialize the view and release it early.
- Linux staging falls back to copies past the 256 MB lent-view budget. Tests asserting this need `skip_on_os(c("mac", "windows"))`.
- Do not use `.package` with `local_mocked_bindings()`; create a mockable function in this package instead.
- If one case needs a CRAN skip, put `skip_on_cran()` at the top of its parent test rather than splitting the test.

## Writing and collaboration

- Export and roxygen2-document user-facing functions only; wrap roxygen comments to 80 columns and re-document after editing them.
- Keep comments limited to non-obvious rationale or contracts; enforce invariants in code or tests instead.
- NEWS entries are succinct. State the public operation, trigger and observable result, not internal mechanisms or performance numbers.
- Save requested plans to `.posit/assistant/plans/YYYY-MM-DD-HHMM-<slug>.md`.
- Push only when the user explicitly requests it, and only after the `ab` run above when the push changes `src/` or `R/`.
