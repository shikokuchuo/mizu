# Test fixtures and helpers

The harnesses and conventions every test needs are in `AGENTS.md`; this file covers the fixture-driven conformance tests and the Arrow, cross-language and promise helpers.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Fixture-driven conformance tests

`test-constants.R` always consumes `policy-parity.txt` for the notify and morsel policy and drives representative production map geometry through the in-process harness; no sibling checkout is needed.
`test-interop-attributes.R` drives every `attribute-shapes.txt` row exactly once through `ix_read()` and its vendored corpus stream,
compares accepted values against `ix_parse()` of the independently authored notation, expects rejected rows to raise, and pins the intentional mizu/pymizu verdict asymmetries separately.
`test-interop-layout.R` consumes `layout.txt` through the interchange/layout writers and readers: frame-A is always run, the small MIZS/MIZH writer rows use the existing hook-guarded layout entries,
and the remote-MIZL row uses the existing lazy resolver.
Expected bytes come only from the literal fixture, never from `mizu_consts` or a production writer;
keep the established golden corpus and distinct compatibility/negative capability profiles literal where their independence is the point.
`helper-arrow.R`'s past-floor provenance receive and map-view fixtures assert real views, while the hand-back mismatch cases retain their negative provenance assertions.

## Arrow and cross-language helpers

`helper-arrow.R` has the Arrow fixtures: `arrow_matrix()` (the mapped-type matrix past the region floor, with `want` the R-side expectation) and `grab_warnings()`.
`helper-crosslang.R` provides `skip_if_no_pymizu()` (guards on a `python3` with pymizu and NumPy importable), `skip_if_no_pyarrow()` (the Arrow exchange additionally needs pyarrow),
and `py_echo` (the Python echo peer); the cross-language tests spawn real Python peers through the exported `mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)`.
The probes key on `Sys.which("python3")` — prepend the pymizu venv to `PATH` to run them locally against the dev build.
Use the absolute form `PATH="$HOME/r/pymizu/.venv/bin:$PATH"`: testthat's cwd during the suite makes the relative `../pymizu/.venv/bin` fall through to the system python3 (no pymizu),
silently skipping all cross-language tests.

## Tensor helpers

`helper-tensor.R` writes MIZT layouts by hand (`tensor_layout()`, `tensor_make()`), so everything but the adapter is tested without torch.
The torch cases sit behind `skip_if_no_torch()`, which also needs libtorch: CRAN machines can have the package alone. The `torch` CI job runs them.
The cross-language tensor tests sit behind `skip_if_no_pytorch()` (`helper-crosslang.R`), and only that job has PyTorch beside pymizu. The by-reference relay test needs neither torch package.
A descriptor made with `home = 1` reaches Python as a `torch.Tensor`; the default, 2, reaches it as a numpy array, which returns to R as a tensor only when re-sent whole from its region.

## Promise helpers

`helper-promise.R` backs the async tests: `skip_if_no_promises()` (later + promises), `pump_until(cond)` (drive `later::run_now()` until a condition holds — resolutions take two loop turns:
the drain settles in one batch, the fulfillment callbacks fire in the next, later capturing the batch's `now` once), and `observe()` (the settling observer).
The `observe()` callbacks are built in a base-parented frame for a reason: devtools::test sources helpers into the package env,
so a test-frame closure whose serialized graph reaches one of those callbacks drags `package:mizu` into the stream and R_Serialize warns "may not be available when loading" (harmless on the wire,
but the suite holds WARN 0) — the quantum constant `mizu:::notify_quantum_n` (2048) sizes the burst tests, which need ring capacity above it.
