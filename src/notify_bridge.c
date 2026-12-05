#include "notify_bridge.h"

#include <stdatomic.h>

#include "mizu_assert.h"

static size_t mizu_notify_scheduled_offset;
static size_t mizu_notify_refs_offset;
static mizu_notify_schedule_fn mizu_notify_schedule;
static void (*mizu_notify_drain)(void *);

void mizu_notify_bridge_register(size_t scheduled_offset, size_t refs_offset,
                                 mizu_notify_schedule_fn schedule,
                                 void (*drain)(void *)) {
  MIZU_R_ASSERT(schedule != NULL && drain != NULL);
  mizu_notify_scheduled_offset = scheduled_offset;
  mizu_notify_refs_offset = refs_offset;
  mizu_notify_schedule = schedule;
  mizu_notify_drain = drain;
}

/* Any thread: coalesce the burst and hold one scheduled-callback reference
   until the main-thread drain releases it. No R API is reachable here. */
void mizu_notify_watch_callback(void *ctx) {
  unsigned char *rec = (unsigned char *) ctx;
  _Atomic int *scheduled =
    (_Atomic int *) (void *) (rec + mizu_notify_scheduled_offset);
  _Atomic int *refs = (_Atomic int *) (void *) (rec + mizu_notify_refs_offset);
  int expected = 0;
  if (atomic_compare_exchange_strong_explicit(scheduled, &expected, 1,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    MIZU_R_ASSERT(atomic_load_explicit(refs, memory_order_acquire) > 0);
    atomic_fetch_add_explicit(refs, 1, memory_order_relaxed);
    mizu_notify_schedule(mizu_notify_drain, ctx, 0.0, 0);
  }
}
