







#include "internal.h"

#ifdef __GLIBC__
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#endif

void mizu_tune(void) {
#ifdef __GLIBC__
  const char *gt = getenv("GLIBC_TUNABLES");
  if (gt != NULL && strstr(gt, "glibc.malloc") != NULL)
    return;
  mallopt(M_MMAP_THRESHOLD, 32 << 20);
  mallopt(M_TRIM_THRESHOLD, 128 << 20);
#endif
}
