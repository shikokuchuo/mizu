# Verification and build tooling

Vendor tools, the debug/hook build, rchk, sanitizers, benchmarks and the pre-computed vignettes.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Vendor verification and the hook build

`tools/test_vendor_libmizu.py` tests the vendor script's local-ref / dirty-tree gates and the verifier's modified / missing / unrecorded-file detection.
`tools/verify_vendor_libmizu.py` checks every source, header and interop fixture against `VENDOR` from the repository root without regenerating it or needing a sibling checkout.
The fixture set is `cases.txt`, `corpus.txt`, the hand-authored per-binding read-gate table `attribute-shapes.txt`, the hand-authored literal `layout.txt`,
and the independent binding-policy `policy-parity.txt`; all five ride the same content-sensitive dirty-tree provenance as the core.
`tools/test-hooks.sh` copies the tree, builds with `MIZU_DEBUG=1 MIZU_TEST_HOOKS=1` into a separate library, runs the full suite and the allocation controls,
then explicitly undefines both for a release rebuild.
It positively checks debug/hook symbols and rejects `mizu_test_*`, `mizu_pool_stop_test_hook`, `mizu_view_protect_test_hook`, `mizu_arrow_rows` and assertion helpers from release while requiring production `mizu_arrow_write`.
The guarded seams cover notify unwind / endpoint failures and state, direct task decoding and allocation counts, empty paths, byte-reservation failure/overflow and writer short/longjmp,
read-header mutation, nested outcome cancellation, and keeper-reserve failure.
`mizu_pool_dump()`'s per-task `waiter` word is the stale-announce oracle.
Ordinary release installs define neither `MIZU_DEBUG` nor `MIZU_TEST_HOOKS`; `src/mizu_assert.h` provides the pure-C `MIZU_R_ASSERT` (abort with file/line under debug,
no condition evaluation otherwise), safe for listener and unwind paths.

## rchk

The C rules are in `AGENTS.md`.
Verify on a copy of the tree (the build litters `src/`) with `rchk.sh` from the `ghcr.io/r-hub/containers/rchk` image.
`.github/workflows/rchk.yaml` runs this gate on package C changes and uploads the raw log; `tools/rchk_gate.py` requires a nonzero analysis summary and rejects every package finding block.
It allows only the exact R-internal `strptime_internal`, `bcEval_loop` and `RunGenCollect` "too many states" lines — no message-only or package-wide suppression.
`python3 tools/test_rchk_gate.py` tests the parser.

## Sanitizers

The tracked `dev/san/mizu-m1san/` lane builds pinned R-devel under clang ASan/UBSan with `MIZU_DEBUG=1` and runs either the CRAN-mode suite or the full `NOT_CRAN` suite with `MIZU_TEST_HOOKS=1`;
its runner fails on test failures and sanitizer diagnostics.
See its README for the docker commands and Linux-versus-CRAN coverage limits.
`.github/workflows/sanitizers.yaml` exposes both modes manually and uploads logs.

## Benchmarks

`test-benchmark.R` is report-only: it prints timings for eyeballing in CI logs and asserts nothing about the numbers (CI runner timing is too variable; oldrel-2 jobs run on slow runners).
`dev/bench/mizu-bench.R` and `dev/bench/mizu-mirai-bench.R` are the human-readable reports.
A regression verdict comes only from the managed driver, `../libmizu/tools/bench.py`, which is shared by mizu, pymizu and libmizu and run from this repository's root:

```sh
python3 ../libmizu/tools/bench.py list
python3 ../libmizu/tools/bench.py ab --base <ref> [--tag <tag> | --row <id> ...] [--tau <fraction>] [--timeout <seconds>] [--output <path>]
python3 ../libmizu/tools/bench.py record --minor <tag> --latest <tag> [--platform <id>] [--release-ab <path>]
python3 ../libmizu/tools/bench.py render
python3 ../libmizu/tools/bench.py lint
```

### Parts

- `dev/bench/mizu-bench-common.R` — the workloads, as rows and groups. `bench_registry()` is the row registry; the two reports reduce the same closures through their own `mark_ms`.
  A row is one loop of a fixed operation count with its own setup and teardown; a group is the rows that share a process, run in registry order, so a row may depend on the state the rows before it left (the `map` rows share one pool).
- `dev/bench/run.R` — the canonical runner: `--list`, `--group <name> --json`, `--selftest`.
  Each row takes one discarded warm-up sample and five measured ones, timed by `bench::hires_time()`; a `settled` row runs a full `gc()` before each sample, outside the clock.
  The count is never sized at run time: a faster arm given a longer batch would be measured on a different workload.
  Choose a count for a sample of at least 20 ms on the primary host. The runner only reports `min_ms`; the driver applies the 5 ms floor, and the fix for a row under it is a larger count in the row's definition.
- `tools/bench-arm.sh` — the arm adapter (`list`, `build <source-dir> <arm-dir>`, `run <arm-dir> <runner-arguments>`); the driver calls a runner only through it.
  An arm is one fresh `R CMD INSTALL` into its own library under the checked `dev/bench/arm/Makevars` (R's own optimisation level, `-O2` as CRAN builds a package, with `-flto` added on the compile and link lines), with an empty site Makevars and empty user profile and environ files.
  It removes ambient compiler, linker, make and search-path variables and the package's debug and hook switches, fails an arm with a compile line that lacks `-flto`, and puts the arm first in `R_LIBS` for every runner, followed by the libraries that hold `bench` and, when installed, `arrow` for the optional Arrow row.
  Every arm of mizu, pymizu and libmizu is a link-time-optimised build, so the three sets of records describe one build profile; a default `R CMD INSTALL`, as CRAN builds it, has no LTO.
  `bench` is declared in the Config/Needs/bench field of `DESCRIPTION`, not in Suggests: `dev/` is build-ignored and the built package never uses it.
- `dev/bench/records/<id>.json` — one record file per platform, and the generated tables in `dev/bench/notes.md`. Only the driver writes either.

### Rules

- `ab` is the only regression check. It builds the base ref and the working tree as two fresh arms, pairs their invocations group by group and judges each selected row on an exact 99% interval against `--tau` (default 0.05).
  The guarantee is per row, not family-wise across the rows of a core run.
- Its exit code is the result's `status`: 0 passed, 1 regressed, 3 inconclusive at 40 pairs, 2 any build, harness or protocol error. Progress and diagnostics are on stderr; `--output` names the versioned result JSON.
- Every revision comparison that fits the mean-per-operation protocol uses `ab`. A one-off row is registered without the `core` tag and selected with `--row`. There is no arbitrary-command comparison mode.
- The comparison rows of `mizu-mirai-bench.R`, the event-driven, serialize-tier and submit-plan sections of `mizu-bench.R`, `arrow-bench.R`, the `crosslang-*` scripts, `notify-enroll.R` and every other unregistered workload are report-only.
  Their figures may illustrate a diagnostic discussion, but support no regression verdict and no durable before/after comparison claim.
- Deterministic allocation or operation counts (`dev/bench/task-decode-alloc.R`) are reported directly, never through a timing comparison.
  That script counts codec-local direct allocating C calls under the `MIZU_TEST_HOOKS` build: `NULL` is the zero-allocation constant-task control and an ordinary global closure the positive control.
- Stored cells are never quoted as verdicts, and values from different record runs are orientation only.
- Records and generated tables are written only by the driver; raw result paths are not cited in `dev/bench/notes.md`. Its Calibration section is edited by hand.
- A row is tagged `core` only after it passes an A/A run (`ab --base HEAD` on a clean tree, 20 pairs, default `--tau`) on the primary host and is comparable with the previous release.
  A row measuring an API absent from that release stays non-core through its first release, remains in the records and can be selected explicitly against a suitable base. It always sits in a probation-only group.
- Rows of a group may depend on each other's state, so `ab` fails with a harness error when any row of a selected row's group is `na` in one arm or in some invocations only.
- A pull request that makes a performance claim quotes the `ab` stdout table in its description, with every earlier result when the run was replicated.
  The release `ab` table goes in the description of the pull request that commits the release record. NEWS entries carry no numbers; their evidence is the pull request.
- Use `list` to discover rows. `ab` results and records carry the same `protocol`, `runner` and driver provenance; record rows keep their registry tags, which are provenance, not verdicts or current eligibility.
- Never automatically rerun `ab` until an inconclusive or regressed result passes. An explicit independent replication keeps and reports the earlier results and does not inherit the single-run error budget. Fix a harness error before rerunning.
- `ab` and `record` can outlast a foreground command limit: run them in the background, monitor the stderr progress and let them finish.
  On the primary host the default core run takes about 6.5 minutes when no group needs the second stage and about 12 when every group does; a group that needs it roughly doubles its share.
- `record` runs at a pushed `main`, on an unconfined host, with a clean working tree. A later record for another platform need not have `--latest` resolve to `HEAD`.
- Every record stores the driver's HEAD and exact source digest, so the libmizu checkout that supplies the driver may be on a branch or dirty.
  A change to the sampling or reduction rules bumps the driver's protocol number; the source digest is not a substitute.

### Release sequence

1. At a clean, pushed `main`, run `ab --base <previous release tag> --output <path>` over the default core rows. This catches losses that accumulated below `--tau` across the release's changes; the verdict is advisory.
2. Submit to CRAN. `main` stays frozen from submission to the tag, so the accepted commit is still `HEAD`. If a requested fix lands in between, run step 1 again at the new `HEAD`.
3. On acceptance, tag that exact `HEAD` commit, with no source change in between.
4. Run `record --minor <tag> --latest <tag> --release-ab <path>`. A patch release (`0.x.y`) keeps `--minor` at the current `0.x.0` tag; a minor release (`0.x.0`) names its own tag in both.
   The flag is the executable pre-record check: the result must come from a clean candidate at `HEAD` over the default core set under the same protocol, and the new tag must resolve to `HEAD`.
5. Review every `na` the command prints (one for an API the release has is a harness bug), then run `lint`.
6. Commit the record and the regenerated notes together as a change of their own, quoting the step 1 table in the pull request description.

### A new platform

A platform is one host.
Its record file stores the CPU string and the OS family of the host that wrote it, and only that host can update it.
To add one from scratch:

1. **Requirements.** macOS or Linux on a 64-bit machine.
   `git`, `python3` for the driver (stdlib-only), and R with the toolchain it builds packages with.
   Install the R package `bench` (the Config/Needs/bench field of `DESCRIPTION`) into R's own library or the user library; mizu has no other dependency. The optional Arrow row additionally needs `arrow`.
   An arm is built with `R CMD INSTALL`, so mizu itself need not be installed.
   Arms and results live under the user cache (`~/Library/Caches/mizu-bench` on macOS, `$XDG_CACHE_HOME/mizu-bench` or `~/.cache/mizu-bench` on Linux; `MIZU_BENCH_CACHE` overrides it), never in the checkout.
2. **Checkout.** Clone this repository at `main` with its release tags (`git fetch --tags`), and libmizu beside it as `../libmizu`.
   The sibling only supplies the driver and may sit on any branch.
   Leave nothing modified or untracked here.
   `record` refuses a dirty tree, a `HEAD` that is not local `main`, and a `main` that is not pushed.
3. **Host.** Mains power, no low-power mode, no other workload, and no `taskpolicy`, `nice` or batch scheduler in front of the command.
   On macOS `record` refuses a confined process and `ab` warns.
   Linux has no such read, so check the CPU governor and the power profile yourself.
4. **Registry.** `python3 ../libmizu/tools/bench.py list` must print every row.
   It proves the adapter and its toolchain work.
5. **A/A run.** `python3 ../libmizu/tools/bench.py ab --base HEAD --output <path>`, in the background.
   It builds two arms of the same commit and must end without a harness error (exit 2).
   A row that comes out inconclusive or regressed here describes the host, not the code: find what else is running, and report the table with the record.
   Do not rerun until it passes, and do not retag: `core` is decided on the primary host only.
6. **Platform id.** Lower-case letters, digits and hyphens, naming the machine and the OS family, for example `m4pro-macos`.
   It becomes the record's file name and the heading of its table.
   It stays bound to this host: `record` refuses the file on a host that reports another CPU or OS family.
7. **First record.** `python3 ../libmizu/tools/bench.py record --platform <id> --minor <tag> --latest <tag>`, in the background, with the two tags the other platforms' records hold (or, for the first platform, the current `0.x.0` tag and the latest release tag).
   Leave `--release-ab` out: it belongs to the release itself, and a later platform need not have the tag at `HEAD`.
   The command creates `dev/bench/records/<id>.json` and its table in `dev/bench/notes.md`.
8. **Review and commit.** Review every `na` the command prints, run `python3 ../libmizu/tools/bench.py lint`, and commit the record and the notes together as a change of their own, quoting the A/A table in the pull request description.

From then on the platform is re-measured at each release: run the `record` step of the release sequence on that host with `--platform <id>`, which is required as soon as there is more than one record file.
A new toolchain or OS version needs no flag: the next `record` stores it.

## Vignettes

The vignettes are pre-computed (mirai-style, but quarto instead of litedown):
`precompile.R` renders each `dev/vignettes/_{name}.qmd` to static markdown as `vignettes/{name}.qmd` (engine `quarto::html`; no chunks execute at build time, but the quarto CLI must be present).
Re-run it after editing a `_`-prefixed source; it needs the installed package (it spawns children) plus bench/mirai/ggplot2 for the benchmark chunks.
The set splits along pymizu's docs page boundaries: `mizu` (slim overview hub linking the rest), `channels`, `pools`, `map`, `interop`, `benchmarks`, `operations`;
keep the `_pkgdown.yml` `articles:` grouping in sync when adding one (each section needs a `navbar:` field — without one on any section,
pkgdown renders the navbar "Articles" entry as a flat link instead of a dropdown).
