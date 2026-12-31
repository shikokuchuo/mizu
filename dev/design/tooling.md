# Verification and build tooling

R-binding vendor, debug/hook, rchk, sanitizer, benchmark and article tooling. Core authority: `../libmizu/DESIGN.md`.

## Vendor verification and hook builds

From the repository root:

```sh
python3 tools/test_vendor_libmizu.py
python3 tools/verify_vendor_libmizu.py
MIZU_DEBUG=1 bash tools/test-hooks.sh
```

- `test_vendor_libmizu.py` tests vendor local-ref/dirty-tree gates, detection of modified, missing and unrecorded files, and the comment stripper: literals, line splices and line counts.
- `verify_vendor_libmizu.py` checks sources, headers and interop fixtures against `VENDOR` without regeneration or a sibling checkout.
- Fixtures: `cases.txt`, `corpus.txt`, hand-authored per-binding `attribute-shapes.txt`, hand-authored literal `layout.txt` and independent binding-policy `policy-parity.txt`; all use core content-sensitive dirty-tree provenance.
- `test-hooks.sh` copies the tree, builds with `MIZU_DEBUG=1 MIZU_TEST_HOOKS=1` into a separate library, runs the full suite and allocation controls, then undefines both for release.
- Hook builds check debug/hook symbols; release rejects `mizu_test_*`, `mizu_pool_stop_test_hook`, `mizu_view_protect_test_hook`, `mizu_arrow_rows` and assertion helpers but requires production `mizu_arrow_write`.
- Guarded seams: notify unwind, endpoint failures/state; direct task decoding and allocation counts; empty paths; byte-reservation failure/overflow and writer short/longjmp; read-header mutation; nested outcome cancellation; keeper-reserve failure.
- `mizu_pool_dump()` per-task `waiter` is the stale-announce oracle.
- Release installs define neither `MIZU_DEBUG` nor `MIZU_TEST_HOOKS`. `src/mizu_assert.h` provides pure-C `MIZU_R_ASSERT`: abort with file/line under debug, no condition evaluation otherwise, safe for listener/unwind paths.

## rchk

- Run `rchk.sh` from `ghcr.io/r-hub/containers/rchk` on a tree copy; the build litters `src/`.
- `.github/workflows/rchk.yaml` gates package C changes and uploads raw logs. `tools/rchk_gate.py` requires a nonzero analysis summary and rejects every package finding block.
- Allow only exact R-internal `strptime_internal`, `bcEval_loop` and `RunGenCollect` "too many states" lines; no message-only or package-wide suppression.
- Parser test: `python3 tools/test_rchk_gate.py`.

## Sanitizers

- Tracked `dev/san/mizu-m1san/` builds pinned R-devel under clang ASan/UBSan with `MIZU_DEBUG=1`, running CRAN mode or full `NOT_CRAN` with `MIZU_TEST_HOOKS=1`; its runner fails on test failures or sanitizer diagnostics.
- `dev/san/mizu-m1san/README.md`: Docker commands and Linux-versus-CRAN coverage limits.
- `.github/workflows/sanitizers.yaml` exposes both modes manually and uploads logs.

## Benchmarks

`test-benchmark.R` prints report-only CI timings without assertions. `dev/bench/mizu-bench.R` and `dev/bench/mizu-mirai-bench.R` are reports. Only shared `../libmizu/tools/bench.py` gives regression verdicts; run from this repository's root:

```sh
python3 ../libmizu/tools/bench.py list
python3 ../libmizu/tools/bench.py ab --base <ref> [--tag <tag> | --row <id> ...] [--tau <fraction>] [--timeout <seconds>] [--output <path>]
python3 ../libmizu/tools/bench.py record --minor <tag> --latest <tag> [--platform <id>] [--release-ab <path>]
python3 ../libmizu/tools/bench.py render
python3 ../libmizu/tools/bench.py lint
```

### Components

- `dev/bench/mizu-bench-common.R`: workload rows/groups; `bench_registry()` is the registry and both reports reduce its closures through their own `mark_ms`.
  A row is one fixed-count loop with setup/teardown. Groups share a process and run in registry order, permitting dependencies on earlier state; `map` rows share one pool.
- `dev/bench/run.R`: canonical runner with `--list`, `--group <name> --json` and `--selftest`.
  Each row takes one discarded warm-up and five `bench::hires_time()` samples. `settled` rows run full `gc()` before each sample outside the clock.
  Never size counts at run time: target at least 20 ms/sample on the primary host. The runner reports only `min_ms`; the driver's 5 ms floor requires larger defined counts for shorter rows.
- `tools/bench-arm.sh`: arm adapter with `list`, `build <source-dir> <arm-dir>` and `run <arm-dir> <runner-arguments>`; the driver invokes runners only through it.
  An arm is a fresh `R CMD INSTALL` into its own library under checked `dev/bench/arm/Makevars`: R's optimisation level, CRAN-style `-O2`, `-flto` on compile/link, and empty site Makevars, user profile and environ files.
  The adapter removes ambient compiler, linker, make, search-path, debug and hook variables; fails compile lines lacking `-flto`; and puts the arm first in `R_LIBS`, then `bench` and optional Arrow-row `arrow` libraries.
  Mizu, pymizu and libmizu arms all use LTO for one build profile; default CRAN-style `R CMD INSTALL` has no LTO.
  `bench` is in `DESCRIPTION` Config/Needs/bench, not Suggests: `dev/` is build-ignored and the built package never uses it.
- `dev/bench/records/<id>.json`: one record per platform. `dev/bench/notes.md`: generated tables. Only the driver writes either.

### Rules

- Only `ab` checks regressions: it builds base ref and working tree as fresh arms, pairs invocations by group and judges each selected row on an exact 99% interval against `--tau` (default 0.05). The guarantee is per row, not family-wise across core.
- Exit status: 0 passed, 1 regressed, 3 inconclusive at 40 pairs, 2 build/harness/protocol error. Progress/diagnostics go to stderr; `--output` names versioned result JSON.
- Use `ab` for every mean-per-operation revision comparison. Register one-offs without `core` and select with `--row`; no arbitrary-command comparison exists.
- Report-only: `mizu-mirai-bench.R` comparison rows; `mizu-bench.R` event-driven, serialize-tier and submit-plan sections; `arrow-bench.R`; `crosslang-*`; `notify-enroll.R`; every unregistered workload. None supports regression verdicts or durable before/after claims.
- Report deterministic allocation/operation counts directly, never by timing. `dev/bench/task-decode-alloc.R` counts codec-local direct allocating C calls under `MIZU_TEST_HOOKS`: `NULL` is the zero-allocation constant-task control and an ordinary global closure the positive control.
- Never quote stored cells as verdicts; values across record runs are orientation only.
- Do not cite raw result paths in `dev/bench/notes.md`; hand-edit only its Calibration section.
- Tag a row `core` only after an A/A pass (`ab --base HEAD` on a clean tree, 20 pairs, default `--tau`) on the primary host and comparability with the previous release.
  Rows measuring APIs absent from that release stay non-core through their first release, remain in records and can be selected against a suitable base. They always sit in probation-only groups.
- Shared group state means `ab` raises a harness error if any row in a selected row's group is `na` in one arm or only some invocations.
- Every PR that changes `src/` or `R/` quotes the `ab` stdout table, run before the push whatever the change is for, including every earlier replicated result. The release `ab` table goes in the PR committing the release record. NEWS carries no numbers; the PR is its evidence.
- Use `list` to discover rows. `ab` results and records share `protocol`, `runner` and driver provenance. Record registry tags are provenance, not verdicts or current eligibility.
- Never automatically rerun `ab` until inconclusive/regressed passes. Explicit independent replication retains/reports earlier results and does not inherit the single-run error budget. Fix harness errors before rerunning.
- `ab` and `record` can outlast foreground limits: run in background, monitor stderr and let finish. Primary-host core takes about 6.5 minutes without second-stage groups and about 12 when every group needs it; such a group roughly doubles its share.
- Run `record` at pushed `main`, on an unconfined host with a clean tree. A later platform record need not have `--latest` resolve to `HEAD`.
- Records store driver HEAD and exact source digest, so the libmizu driver checkout may be branchy or dirty. Sampling/reduction changes bump driver protocol; source digest is no substitute.

### Release sequence

1. At clean, pushed `main`, run `ab --base <previous release tag> --output <path>` over default core. This catches losses accumulated below `--tau`; its verdict is advisory.
2. Submit to CRAN. Freeze `main` through tagging so the accepted commit remains `HEAD`; if a fix lands, repeat step 1 at new `HEAD`.
3. On acceptance, tag that exact `HEAD` without intervening source changes.
4. Run `record --minor <tag> --latest <tag> --release-ab <path>`. A patch (`0.x.y`) keeps `--minor` at current `0.x.0`; a minor (`0.x.0`) names itself in both.
   `--release-ab` requires a clean `HEAD` candidate, default core under the same protocol, and new tag resolving to `HEAD`.
5. Review every printed `na` (one for an API the release has is a harness bug), then run `lint`.
6. Commit record and regenerated notes standalone, quoting the step 1 table in the PR description.

### New platform

A platform is one host; its record stores CPU string and OS family, and only that host can update it.

1. **Requirements:** 64-bit macOS/Linux; `git`, stdlib-only `python3`, and R with package toolchain. Install `bench` (DESCRIPTION Config/Needs/bench) into R's own/user library; mizu has no other dependency. Optional Arrow rows need `arrow`. Arms use `R CMD INSTALL`, so mizu itself need not be installed.
   Cache arms/results at `~/Library/Caches/mizu-bench` (macOS), `$XDG_CACHE_HOME/mizu-bench` or `~/.cache/mizu-bench` (Linux), overridden by `MIZU_BENCH_CACHE`; never in the checkout.
2. **Checkout:** clone this repository at `main` with release tags (`git fetch --tags`) and libmizu as `../libmizu`. The sibling supplies only the driver and may use any branch. Keep this tree clean, including untracked files.
   `record` refuses a dirty tree, `HEAD` not local `main`, or unpushed `main`.
3. **Host:** mains power; no low-power mode, other workload, `taskpolicy`, `nice` or batch scheduler. macOS `record` refuses confinement and `ab` warns. Linux has no such read; manually check CPU governor and power profile.
4. **Registry:** `python3 ../libmizu/tools/bench.py list` must print every row, validating adapter and toolchain.
5. **A/A:** run `python3 ../libmizu/tools/bench.py ab --base HEAD --output <path>` in background. Same-commit arms must finish without harness error (exit 2).
   Inconclusive/regressed rows describe the host: find competing activity and report the table with the record. Do not rerun until passing or retag; only the primary host decides `core`.
6. **Platform id:** lower-case letters, digits and hyphens naming machine/OS family, e.g. `m4pro-macos`; used as record filename and table heading.
   The id is host-bound: `record` refuses the file on a different CPU or OS family.
7. **First record:** run `python3 ../libmizu/tools/bench.py record --platform <id> --minor <tag> --latest <tag>` in background. Use other platforms' two tags, or for the first platform current `0.x.0` and latest release tags.
   Omit release-only `--release-ab`; a later platform need not have the tag at `HEAD`. This creates `dev/bench/records/<id>.json` and its table in `dev/bench/notes.md`.
8. **Review and commit:** review every printed `na`, run `python3 ../libmizu/tools/bench.py lint`, and commit record plus notes standalone, quoting the A/A table in the PR description.

At every release, re-measure each host using the release `record` step with `--platform <id>`, required once multiple record files exist. New toolchains/OS versions need no flag; the next `record` stores them.

## Articles

- The long-form docs are pkgdown articles, not package vignettes: `.Rbuildignore` leaves `vignettes/` out of the tarball, and the package has no `VignetteBuilder`. Only the site build needs Quarto, listed in the website needs of `DESCRIPTION`.
- Quarto pre-computes them: `precompile.R` renders `dev/vignettes/_{name}.qmd` to static `vignettes/{name}.qmd`, so the site build executes no chunks.
- After editing a `_`-prefixed source, re-run `precompile.R` with the installed package (for spawned children), bench, mirai and ggplot2 (for benchmark chunks).
- Following pymizu's docs boundaries: `mizu` (slim overview hub), `channels`, `pools`, `map`, `interop`, `benchmarks`, `operations`.
- Sync `_pkgdown.yml` `articles:` when adding one. Every section needs `navbar:`; otherwise pkgdown renders navbar "Articles" as a flat link, not a dropdown.
