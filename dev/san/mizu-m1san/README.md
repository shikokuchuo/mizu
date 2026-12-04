# mizu-m1san

`Dockerfile` builds pinned R-devel r90804 with clang ASan+UBSan, the Linux
stand-in for CRAN's M1-SAN check (Apple clang on macOS). Both modes compile
with `MIZU_DEBUG=1`. Unlike the old local scaffold, the runner propagates test
failures and fails on sanitizer diagnostics instead of merely counting them.

```sh
docker build -t mizu-m1san dev/san/mizu-m1san  # about 30 min, once
mkdir -p dev/san/out
# CRAN-mode suite
docker run --rm --shm-size=2g -v "$PWD:/mizu-ro:ro" \
  -v "$PWD/dev/san/out:/out" mizu-m1san \
  bash /mizu-ro/dev/san/mizu-m1san/run-in-container.sh
# Full NOT_CRAN suite with the deterministic hook objects
docker run --rm --shm-size=2g -e MIZU_SAN_MODE=hooks \
  -v "$PWD:/mizu-ro:ro" -v "$PWD/dev/san/out:/out" mizu-m1san \
  bash /mizu-ro/dev/san/mizu-m1san/run-in-container.sh
```

Read `dev/san/out/testthat.Rout`; `install.log` is beside it. The script copies
the read-only mount and removes host objects before building. Use the hooks
mode for Phase 0A/1 fault-injection canaries and run each new canary against
the unfixed source first: its expected failure must be observed, not inferred
from a clean fixed run.

## Deviations from CRAN's run

- Compiler: clang 18 on Ubuntu 24.04 rather than Apple clang on macOS, with
  the same ASan+UBSan set. The R revision is pinned; there is no current-
  R-devel fallback.
- R-devel's exported typed `*_GET_REGION` loops have narrower UBSan coverage
  here. Linux clang 18 reliably reports the `double` loop and compact integer
  sequence, but not every `int`/`Rcomplex` site CRAN's macOS run reports.
  Keep CRAN M1-SAN as the complementary lane.
- Locale defaults to `C.UTF-8`. For CRAN's C-locale encoding paths, add
  `-e LANG=C -e LC_ALL=C` to the docker run.
- `ubsan.supp` suppresses only `float-cast-overflow` in R-devel r90804's
  `memory.c` and `subset.c`: its GC growth estimate and real-NA
  `ExtractSubset` conversions are R-internal. Package and all other
  diagnostics remain fatal.

The workflow `.github/workflows/sanitizers.yaml` exposes both modes through
`workflow_dispatch` and uploads the install and test logs.
