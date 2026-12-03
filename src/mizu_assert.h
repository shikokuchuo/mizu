#ifndef MIZU_R_ASSERT_H
#define MIZU_R_ASSERT_H

#include "vendor/libmizu/mizu_attr.h"

#ifdef MIZU_DEBUG
#  include <stdio.h>
#  include <stdlib.h>
#  if defined(__GNUC__) || defined(__clang__)
__attribute__((unused))
#  endif
static MIZU_COLD void mizu_r_assert_fail(const char *expr, const char *file,
                                         int line) {
  (void) fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expr);
  abort();
}
#  define MIZU_R_ASSERT(cond)                                              \
  do {                                                                     \
    if (!(cond)) mizu_r_assert_fail(#cond, __FILE__, __LINE__);            \
  } while (0)
#else
#  define MIZU_R_ASSERT(cond) ((void) 0)
#endif

#endif /* MIZU_R_ASSERT_H */
