#!/usr/bin/env bash
# Run inside mizu-m1san with debug assertions. MIZU_SAN_MODE=cran keeps CRAN's
# skip set; "hooks" runs the full NOT_CRAN suite with the C fault injectors.
set -euo pipefail
mode=${MIZU_SAN_MODE:-cran}
if [[ $mode != cran && $mode != hooks ]]; then
  echo "MIZU_SAN_MODE must be cran or hooks" >&2
  exit 2
fi
rm -f /out/install.log /out/testthat.Rout
cp -r /mizu-ro /mizu
cd /mizu
rm -f src/*.o src/*.so src/vendor/libmizu/*.o
export MIZU_DEBUG=1
export UBSAN_OPTIONS="suppressions=/mizu-ro/dev/san/mizu-m1san/ubsan.supp${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
if [[ $mode == hooks ]]; then
  export MIZU_TEST_HOOKS=1 NOT_CRAN=true
fi
R CMD INSTALL --no-docs . > /out/install.log 2>&1
cd tests
status=0
Rscript testthat.R > /out/testthat.Rout 2>&1 || status=$?
if grep -E 'AddressSanitizer|UndefinedBehaviorSanitizer|runtime error|SUMMARY: .*Sanitizer' \
    /out/testthat.Rout; then
  status=1
fi
if ! grep '^\[ FAIL 0 |' /out/testthat.Rout; then
  status=1
fi
exit "$status"
