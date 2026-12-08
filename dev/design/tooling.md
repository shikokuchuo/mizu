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
Each new memory-safety canary must also be run against the unfixed source to prove it fails there.

## Benchmarks

`test-benchmark.R` is report-only: it prints timings for eyeballing in CI logs against the baselines and outcome records in `dev/bench/notes.md` (best-known table on top — swap only on a new best,
dated per row; dated run log at the bottom — append new records there) and asserts nothing about the numbers (CI runner timing is too variable; oldrel-2 jobs run on slow runners).
For a real regression read, drive focused single-measurement row commands with `python3 ../libmizu/tools/paired_ab.py` (alternating AB/BA pairs,
every raw sample plus central-tendency / spread summaries in JSON).
Use freshly installed release arms with identical compiler / LTO settings; record real candidate results in the log only, never the best-known table,
and never add raw JSON paths or other raw-sample references to the log.
`python3 ../libmizu/tools/test_paired_ab.py` validates the driver itself on known-neutral and known-costly experiments.
`dev/bench/task-decode-alloc.R` counts codec-local direct allocating C calls under the `MIZU_TEST_HOOKS` build:
`NULL` is the known zero-allocation constant-task control and an ordinary global closure is the positive control.
First-use symbol interning and allocations inside `Rf_eval` are outside this measurement.
This instrumentation is for the task-decode comparison; it never rides the release timing objects.
Local builds carry `-flto` from the user's `~/.R/Makevars` (`LTO = -flto`) — strip it for a no-LTO comparison with an `R_MAKEVARS_USER` override setting `LTO =` empty.

## Vignettes

The vignettes are pre-computed (mirai-style, but quarto instead of litedown):
`precompile.R` renders each `dev/vignettes/_{name}.qmd` to static markdown as `vignettes/{name}.qmd` (engine `quarto::html`; no chunks execute at build time, but the quarto CLI must be present).
Re-run it after editing a `_`-prefixed source; it needs the installed package (it spawns children) plus bench/mirai/ggplot2 for the benchmark chunks.
The set splits along pymizu's docs page boundaries: `mizu` (slim overview hub linking the rest), `channels`, `pools`, `map`, `interop`, `benchmarks`, `operations`;
keep the `_pkgdown.yml` `articles:` grouping in sync when adding one (each section needs a `navbar:` field — without one on any section,
pkgdown renders the navbar "Articles" entry as a flat link instead of a dropdown).
