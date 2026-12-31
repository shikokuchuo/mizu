#!/usr/bin/env bash
# Build debug + deterministic test hooks in a clean copy, run the full suite
# and allocation controls, then prove a separate release build has neither.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
base=${PA_SCRATCH_DIR:-${TMPDIR:-/tmp}}
work=$(mktemp -d "$base/mizu-test-hooks.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/source" "$work/lib-hooks" "$work/lib-release"

python3 "$root/tools/test_vendor_libmizu.py"

tar --exclude=.git --exclude=.posit --exclude='*.o' --exclude='*.so' \
  --exclude='*.dll' -C "$root" -cf - . | tar -C "$work/source" -xf -

if grep -nE '(Rinternals|Rdefines|Rversion)\.h|R_ext/|\bSEXP\b|\bRf_[[:alnum:]_]+|\bR_[[:alnum:]_]+' \
    "$work/source/src/notify_bridge.c" "$work/source/src/notify_bridge.h"; then
  echo 'notify bridge contains R API dependencies' >&2
  exit 1
fi

if grep -niE 'mizt|tensor|arrow' \
    "$work/source/src/view.c" "$work/source/src/view.h"; then
  echo 'the view layer names a leaf kind that belongs to the embedder' >&2
  exit 1
fi

MIZU_DEBUG=1 MIZU_TEST_HOOKS=1 R CMD INSTALL --preclean --clean \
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
nm "$hook_so" | grep 'mizu_pool_stop_test_hook' >/dev/null
nm "$hook_so" | grep 'mizu_pool_rehome_test_hook' >/dev/null
nm "$hook_so" | grep 'mizu_arrow_rows' >/dev/null
strings "$hook_so" | grep -F 'assertion failed:' >/dev/null

# --preclean, separate objects and unset opt-ins prevent a stale flag build.
env -u MIZU_DEBUG -u MIZU_TEST_HOOKS \
  R CMD INSTALL --preclean --clean --library="$work/lib-release" "$work/source"
release_so=$(find "$work/lib-release/mizu/libs" -maxdepth 1 -type f \
  \( -name 'mizu.so' -o -name 'mizu.dll' \) | head -1)
if nm "$release_so" | grep -E \
    'mizu_test_|mizu_pool_stop_test_hook|mizu_pool_release_test_hook|mizu_pool_rehome_test_hook|mizu_view_protect_test_hook|mizu_arrow_rows|mizu_(r_)?assert' \
    >/dev/null || \
    strings "$release_so" | grep -F 'assertion failed:' >/dev/null; then
  echo 'release library contains hook or assertion code' >&2
  exit 1
fi
nm "$release_so" | grep -E '[[:space:]]_?mizu_arrow_write$' >/dev/null
R_LIBS="$work/lib-release${R_LIBS:+:$R_LIBS}" Rscript -e \
  'library(mizu); routines <- names(getDLLRegisteredRoutines("mizu")$.Call); stopifnot(!any(c("mizu_test_notify_longjmp", "mizu_codec_read_task_call", "mizu_codec_read_task_alloc_call") %in% routines))'
echo 'debug + test hooks: suite and allocation controls passed; release objects are clean'
