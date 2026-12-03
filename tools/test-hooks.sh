#!/usr/bin/env bash
# Build the deterministic test hooks in a clean copy, run the full suite and
# allocation controls, then prove a separate release build has no hook code.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
base=${PA_SCRATCH_DIR:-${TMPDIR:-/tmp}}
work=$(mktemp -d "$base/mizu-test-hooks.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/source" "$work/lib-hooks" "$work/lib-release"

python3 "$root/tools/test_vendor_libmizu.py"

tar --exclude=.git --exclude=.posit --exclude='*.o' --exclude='*.so' \
  --exclude='*.dll' -C "$root" -cf - . | tar -C "$work/source" -xf -

MIZU_TEST_HOOKS=1 R CMD INSTALL --preclean --clean \
  --library="$work/lib-hooks" "$work/source"
export R_LIBS="$work/lib-hooks${R_LIBS:+:$R_LIBS}"
export NOT_CRAN=true
(
  cd "$work/source/tests"
  Rscript testthat.R
)
Rscript "$work/source/dev/bench/task-decode-alloc.R"

hook_so=$(find "$work/lib-hooks/mizu/libs" -maxdepth 1 -type f \
  \( -name 'mizu.so' -o -name 'mizu.dll' \) | head -1)
nm "$hook_so" | grep 'mizu_test_notify_post_announce' >/dev/null

# --preclean and the separate source objects prevent a flag-only stale build.
R CMD INSTALL --preclean --clean --library="$work/lib-release" "$work/source"
release_so=$(find "$work/lib-release/mizu/libs" -maxdepth 1 -type f \
  \( -name 'mizu.so' -o -name 'mizu.dll' \) | head -1)
if nm "$release_so" | grep 'mizu_test_' >/dev/null; then
  echo 'release library contains mizu_test_* hook symbols' >&2
  exit 1
fi
R_LIBS="$work/lib-release${R_LIBS:+:$R_LIBS}" Rscript -e \
  'library(mizu); stopifnot(!is.loaded("mizu_test_notify_longjmp", PACKAGE = "mizu"), !is.loaded("mizu_codec_read_task_call", PACKAGE = "mizu"), !is.loaded("mizu_codec_read_task_alloc_call", PACKAGE = "mizu"))'
echo 'test hooks: suite and allocation controls passed; release objects are hook-free'
