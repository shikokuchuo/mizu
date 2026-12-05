#ifndef MIZU_NOTIFY_BRIDGE_H
#define MIZU_NOTIFY_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

typedef uint64_t (*mizu_notify_schedule_fn)(void (*)(void *), void *, double,
                                            int);

/* Field offsets keep the embedder's record layout private to its own TU.
   Registration completes before any watch can invoke the callback. */
void mizu_notify_bridge_register(size_t scheduled_offset, size_t refs_offset,
                                 mizu_notify_schedule_fn schedule,
                                 void (*drain)(void *));
void mizu_notify_watch_callback(void *ctx);

#endif /* MIZU_NOTIFY_BRIDGE_H */
