#!/usr/bin/env bash
# Vendors the libmizu core into src/vendor/libmizu/: the public header, the
# binding-author header (mizu_ext.h — the package's own TUs compile against
# it, never internal.h), the internal header (the vendored core TUs still
# include it), and all core TUs, flattened. No substitutions — the
# package's namespace is mizu's own, so the core vendors natively. Comments
# are stripped to keep the source tarball small; they stay upstream.
#
# Usage: tools/vendor-libmizu.sh [ref]
#   ref         tag, branch, or full commit SHA to vendor (default: the pin)
#   LIBMIZU_SRC  use a local libmizu checkout instead of cloning (must be at ref)
#   LIBMIZU_ALLOW_DIRTY=1  permit a dirty LIBMIZU_SRC (recorded as -dirty-<digest>)
#   LIBMIZU_REPO override the upstream clone URL
#
# Vendored files are never edited by hand (see AGENTS.md): changes go
# upstream to libmizu and are pulled by re-running this script. Idempotent.

set -euo pipefail

PIN="ec568e384980796e0a72a17b8444c32387bcd36a"  # libmizu: Settle event-driven tasks after owner death (#58)
REF="${1:-$PIN}"
REPO="${LIBMIZU_REPO:-https://github.com/shikokuchuo/libmizu}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/src/vendor/libmizu"

workdir=""
cleanup() { if [ -n "$workdir" ]; then rm -rf "$workdir"; fi; }
trap cleanup EXIT

local_src=0
if [ -n "${LIBMIZU_SRC:-}" ]; then
  src_root="$LIBMIZU_SRC"
  local_src=1
else
  workdir="$(mktemp -d)"
  if printf '%s' "$REF" | grep -qE '^[0-9a-f]{40}$'; then
    # A commit SHA is not a ref: fetch it directly (GitHub serves reachable
    # SHAs) — clone --branch only takes branch/tag names.
    git init -q "$workdir/libmizu"
    git -C "$workdir/libmizu" remote add origin "$REPO"
    git -C "$workdir/libmizu" fetch -q --depth 1 origin "$REF"
    git -C "$workdir/libmizu" -c advice.detachedHead=false checkout -q FETCH_HEAD
  else
    git clone -q --depth 1 --branch "$REF" "$REPO" "$workdir/libmizu"
  fi
  src_root="$workdir/libmizu"
fi

commit="$(git -C "$src_root" rev-parse HEAD)"
commit_date="$(git -C "$src_root" log -1 --format=%cI HEAD)"
dirty=0
dirty_record=""
if [ "$local_src" = 1 ]; then
  if ! requested="$(git -C "$src_root" rev-parse --verify \
      "${REF}^{commit}" 2>/dev/null)"; then
    echo "vendor-libmizu: requested ref '$REF' not found in LIBMIZU_SRC" >&2
    exit 1
  fi
  if [ "$commit" != "$requested" ]; then
    echo "vendor-libmizu: LIBMIZU_SRC HEAD $commit does not match requested ref $REF ($requested)" \
      >&2
    exit 1
  fi
  if [ -n "$(git -C "$src_root" status --porcelain)" ]; then
    if [ "${LIBMIZU_ALLOW_DIRTY:-0}" != 1 ]; then
      echo "vendor-libmizu: LIBMIZU_SRC is dirty; set LIBMIZU_ALLOW_DIRTY=1 to opt in" \
        >&2
      exit 1
    fi
    dirty=1
    dirty_record="dirty-tree: allowed (LIBMIZU_ALLOW_DIRTY=1)"
  fi
fi

# The directory is fully generated: clear stale files before repopulating.
mkdir -p "$DEST"
rm -f "$DEST"/*.c "$DEST"/*.h "$DEST"/VENDOR

cp "$src_root/include/mizu.h" "$DEST/mizu.h"
cp "$src_root/include/mizu_ext.h" "$DEST/mizu_ext.h"
cp "$src_root/src/internal.h" "$DEST/internal.h"
cp "$src_root/src/mizu_attr.h" "$DEST/mizu_attr.h"
for f in "$src_root"/src/*.c; do
  # bytes.c and ext.c stay upstream: bytes.c is the C reference binding
  # this binding replaces outright, and ext.c the exported FFI half of
  # mizu_ext.h — TUs inline their own copies from the header (the upstream
  # amalgamation excludes ext.c likewise); nothing references their symbols.
  [ "$f" = "$src_root/src/bytes.c" ] && continue
  [ "$f" = "$src_root/src/ext.c" ] && continue
  cp "$f" "$DEST/"
done

# The golden interop corpus rides the same pin as the core: a spec change
# and its fixtures arrive in one re-vendor.
FIXDEST="$ROOT/tests/testthat/interop-corpus"
mkdir -p "$FIXDEST"
find "$FIXDEST" -type f -delete
cp "$src_root/tests/interop/cases.txt" "$FIXDEST/cases.txt"
cp "$src_root/tests/interop/corpus.txt" "$FIXDEST/corpus.txt"
cp "$src_root/tests/interop/attribute-shapes.txt" "$FIXDEST/attribute-shapes.txt"
cp "$src_root/tests/interop/layout.txt" "$FIXDEST/layout.txt"
cp "$src_root/tests/interop/policy-parity.txt" "$FIXDEST/policy-parity.txt"

# The gate: the core is language-agnostic — no binding-side or old-name
# remnants.
if grep -rnE 'sora|SORA|mori_|MORI_|MORH|MORS[^E]|MORL|rei_|REI_|\brei\b|0x524549' "$DEST"; then
  echo "vendor-libmizu: FAIL — stray sora/mori/rei remnants above" >&2
  exit 1
fi

# Each comment leaves its newlines behind, so line numbers in diagnostics
# still match the pinned upstream commit.
python3 "$ROOT/tools/strip_c_comments.py" "$DEST"/*.c "$DEST"/*.h

if command -v sha256sum >/dev/null 2>&1; then
  sha256=(sha256sum --text)
else
  sha256=(shasum -a 256)
fi

digests="$(cd "$ROOT" && "${sha256[@]}" \
  src/vendor/libmizu/*.c src/vendor/libmizu/*.h \
  tests/testthat/interop-corpus/cases.txt tests/testthat/interop-corpus/corpus.txt \
  tests/testthat/interop-corpus/attribute-shapes.txt \
  tests/testthat/interop-corpus/layout.txt tests/testthat/interop-corpus/policy-parity.txt)"
if [ "$dirty" = 1 ]; then
  content_digest="$(printf '%s\n' "$digests" | "${sha256[@]}" | awk '{print $1}')"
  commit="$commit-dirty-$content_digest"
fi

{
  echo "Vendored libmizu core — generated by tools/vendor-libmizu.sh; do not edit."
  echo
  echo "upstream: $REPO"
  echo "ref: $REF"
  echo "commit: $commit"
  echo "commit-date: $commit_date"
  echo "base: ../../.."
  echo "form: comments stripped, line numbers as upstream"
  if [ -n "$dirty_record" ]; then echo "$dirty_record"; fi
  echo "license: MIT (same author) — see upstream LICENSE"
  echo
  printf '%s\n' "$digests"
} > "$DEST/VENDOR"

echo "vendored libmizu @ $REF ($commit) into $DEST"
