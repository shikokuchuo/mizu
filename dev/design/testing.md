# Test fixtures and helpers

R-binding fixtures supplement `AGENTS.md`; core protocol authority is `../libmizu/DESIGN.md`.

## Fixture-driven conformance

- `test-constants.R` always consumes `policy-parity.txt` for notify/morsel policy and representative production map geometry through the in-process harness; no sibling checkout is needed.
- `test-interop-attributes.R` drives every `attribute-shapes.txt` row once through `ix_read()` and its vendored corpus stream. Compare accepted values with `ix_parse()` of the independent notation, expect rejected rows to raise, and pin intentional mizu/pymizu verdict asymmetries separately.
- `test-interop-layout.R` consumes `layout.txt` through interchange/layout writers/readers. Always run frame-A; small MIZS/MIZH writer rows use hook-guarded layout entries and remote-MIZL the lazy resolver.
- Expected bytes come only from literal fixtures, never `mizu_consts` or production writers. Keep the golden corpus and distinct compatibility/negative capability profiles literal where independence is required.
- `helper-arrow.R` past-floor provenance receive and map-view fixtures assert real views; hand-back mismatches retain negative provenance assertions.

## Arrow and cross-language helpers

- `helper-arrow.R`: `arrow_matrix()` (mapped-type matrix past the region floor; `want` is the R expectation) and `grab_warnings()`.
- `helper-crosslang.R`: `skip_if_no_pymizu()` (`python3` with pymizu and NumPy), `skip_if_no_pyarrow()` (Arrow exchange also needs pyarrow) and `py_echo` (Python echo peer). Tests spawn real Python peers through exported `mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)`.
- Probes key on `Sys.which("python3")`. Use `PATH="$HOME/r/pymizu/.venv/bin:$PATH"` locally. During testthat, relative `../pymizu/.venv/bin` selects system Python without pymizu and silently skips all cross-language tests.

## Tensor helpers

- `helper-tensor.R` hand-writes MIZT layouts with `tensor_layout()`/`tensor_make()`, testing everything except the adapter without torch.
- Torch cases require `skip_if_no_torch()`, which also requires libtorch: CRAN may have the package alone. The `torch` CI job runs them.
- Cross-language tensors require `skip_if_no_pytorch()`; only that job has PyTorch beside pymizu. The by-reference relay needs neither torch package.
- Descriptor `home = 1` reaches Python as `torch.Tensor`; default `home = 2` as NumPy, returning to R as a tensor only when re-sent whole from its region.

## Promise helpers

- `helper-promise.R`: `skip_if_no_promises()` (later plus promises), `pump_until(cond)` and `observe()` (settling observer).
- `pump_until()` drives `later::run_now()` until true. Resolution takes two turns: drain settles in one batch, fulfillment callbacks in the next; later captures the batch's `now` once.
- Build `observe()` callbacks in a base-parented frame. `devtools::test` sources helpers into the package environment; a test-frame closure reaching those callbacks otherwise serializes `package:mizu`, making `R_Serialize` warn "may not be available when loading". The wire warning is harmless, but the suite requires WARN 0.
- `mizu:::notify_quantum_n` is 2048 and sizes burst tests; ring capacity must exceed it.
