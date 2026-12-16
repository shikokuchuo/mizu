#!/bin/sh
# The arm adapter for the managed benchmark driver (../libmizu/tools/bench.py).
# The driver never runs a runner path itself: every call comes through here,
# so this file owns the installation and the environment of each runner.
#
#   tools/bench-arm.sh list
#   tools/bench-arm.sh build <source-dir> <arm-dir>
#   tools/bench-arm.sh run <arm-dir> <runner-arguments...>
#
# An arm is one fresh `R CMD INSTALL` of <source-dir> into <arm-dir>/lib,
# built at R's own optimisation level with LTO added, under the checked
# Makevars in dev/bench/arm/. The runner (dev/bench/run.R) always comes
# from this working tree, never from the arm.

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
bench=$root/dev/bench
jobs=4

usage() {
  echo "usage: bench-arm.sh list | build <source-dir> <arm-dir> |" \
    "run <arm-dir> <runner-arguments...>" >&2
  exit 2
}

# Nothing ambient may alter an arm or a runner: compiler and linker
# overrides, search paths, make flags, the package's debug and hook
# switches, library paths and user startup files.
pin_environment() {
  unset CC CFLAGS CPPFLAGS CXXFLAGS LDFLAGS LIBS MAKEFLAGS MFLAGS MAKELEVEL \
    CPATH C_INCLUDE_PATH LIBRARY_PATH PKG_CFLAGS PKG_CPPFLAGS PKG_LIBS \
    MIZU_DEBUG MIZU_TEST_HOOKS R_LIBS R_LIBS_SITE R_DEFAULT_PACKAGES \
    R_PROFILE R_ENVIRON
  export R_MAKEVARS_USER="$bench/arm/Makevars"
  export R_MAKEVARS_SITE="$bench/arm/Makevars.site"
  export R_PROFILE_USER="$bench/arm/Rprofile"
  export R_ENVIRON_USER="$bench/arm/Renviron"
  # no user library: only the arm and the benchmark dependency library
  export R_LIBS_USER="$bench/arm/no-user-library"
}

[ $# -ge 1 ] || usage
verb=$1
shift

case $verb in
list)
  [ $# -eq 0 ] || usage
  exec Rscript --vanilla "$bench/run.R" --list
  ;;

build)
  [ $# -eq 2 ] || usage
  src=$1
  arm=$2
  # The dependency libraries are wherever this R finds `bench` and the
  # optional Arrow row's producer, read before the user library is pinned away.
  deps=$(Rscript --vanilla -e \
    'bench <- find.package("bench", quiet = TRUE)
    if (!length(bench)) quit(status = 1)
    arrow <- find.package("arrow", quiet = TRUE)
    cat(paste(unique(dirname(c(bench, arrow))), collapse = ":"))') || deps=
  if [ -z "$deps" ]; then
    echo "bench-arm.sh: the R package 'bench' is not installed" \
      "(Config/Needs/bench in DESCRIPTION)" >&2
    exit 1
  fi
  pin_environment
  mkdir -p "$arm/lib"
  printf '%s\n' "$deps" > "$arm/deps"
  export MAKEFLAGS="-j$jobs"
  R CMD INSTALL --no-docs --no-html --no-multiarch \
    --library="$arm/lib" "$src" > "$arm/build.log" 2>&1 || {
    cat "$arm/build.log" >&2
    exit 1
  }
  if grep -e ' -c ' "$arm/build.log" | grep -q -v -e ' -flto '; then
    echo "bench-arm.sh: a compile line lacks -flto despite the pinned" \
      "Makevars" >&2
    exit 1
  fi
  unset MAKEFLAGS
  R_LIBS="$arm/lib:$deps" Rscript "$bench/arm/toolchain.R" "$arm"
  ;;

run)
  [ $# -ge 2 ] || usage
  arm=$1
  shift
  pin_environment
  R_LIBS="$arm/lib:$(cat "$arm/deps")"
  export R_LIBS
  exec Rscript "$bench/run.R" "$@"
  ;;

*)
  usage
  ;;
esac
