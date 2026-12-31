# Event-driven surface (the async layer)

Sources: `src/notify_bridge.c`, `src/notify_r.c`, `R/promise.R`, and the vendored core's `notify.c`. later and promises sit in Suggests.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Core notify endpoints

The vendored core's notify endpoints are named, edge-triggered wake objects per waiting entity (a channel side, a pool submitter),
signaled at the same fenced checkpoint where the publish tests the parked announce — the unarmed publish path is instruction-identical (the notify bit rides the word it already loads:
the channel `parked` word, the pool's `waiter_slot` with `MIZU_WS_NOTIFY` bit 30, coalesced per submitter on the carved `mizu_sub_slot.notify` word).
The arm is the parker protocol transplanted (announce → fence → re-check; the publisher's clear-on-send owns the edge, one signal per idle→data transition,
absorbed stale signals cost one empty drain).
The core's arm-time stale-datagram drain runs on the handle's disarmed → armed transition only, keyed on a process-private arm-cycle flag per handle:
the word's observed state cannot tell "disarmed" from "a publish cleared it", and a re-arm that drained under a standing arm ate a signal in flight —
the arm-devel CI stall (a pool enroll losing a worker's publish; a channel enroll losing the peer's close).
The channel arm's `avail` is the recv's own verdict (ring data, or closed / peer gone), so the enroll's synchronous `chan_drain` surfaces a terminal already present at enroll time.

## Arm rule per handle kind

The binding's rule per handle kind: the pool enroll calls the core arm only on the first enrollment of an arm cycle and fences itself when already armed (the word either stands,
or a publish cleared it with its signal in flight, whose drain re-arms and scans the whole registry);
the channel enroll re-arms on every enrollment for its `avail` report (sound now that a re-arm never drains); both drains re-arm per scan / pass;
endpoint verbs live in the core's `notify.c` with the watches riding the death-listener machinery (`wait_*.c` — no new thread;
the channel watch chains the peer's death watch onto the same callback and the close paths signal the endpoint, so close and peer death wake an armed consumer, never just publishes).

## R bridge (`src/notify_r.c`)

The R half is `src/notify_r.c`: one `mizu_r_notify` record per armed handle (created lazily, refs: create + armed + one per scheduled callback,
all decrements main-thread so they never race the listener's increments); the watch callback (any thread,
no R API) CASes a coalesce flag and calls later's `execLaterNative2` (loaded once per process via `R_GetCCallable`, nanonext's exact pattern) to schedule the drain;
the drain evals the state env's `.drain` closure under `R_UnwindProtect` (cont is NULL, never R_NilValue — the epilogue SETCARs onto the token) so the scheduled ref releases even on a longjmp;
later's own unwind protection surfaces an escaping error at the `run_now()` site.

## Promise surface (`R/promise.R`)

`R/promise.R` on top: per-handle state envs in the prot slots; `mizu_recv_async()` (pending FIFO, `later()` timer per promise with FIFO removal), `mizu_recv_batch_async()` (the burst form —
the waiter's `batch_n` field makes the drain's promise branch receive with the batch verb when it reaches the head, resolving with a list of up to n, short when the burst runs out;
singles and batches interleave in FIFO order), `mizu_recv_handler()` (the stream form — `batch = TRUE` collects a burst into one VECSXP in C for a single `fn(list)` call;
terminal conditions delivered as the final call; the two consumer forms are exclusive), `mizu_collect_async()` (the single-task form — one promise stands per task: cached on the waiter while pending,
so repeated calls and `as.promise()` return the same promise and `timeout` applies only to the arming call; a timeout rejects and withdraws the announce, returning the task to blocking-collectible;
post-settlement a repeated call errors "already collected"), `mizu_collect_all_async()` / `mizu_collect_any_async()` (exactly one promise per collection, the sync verb's own gather once at settle),
and the `as.promise` methods for channel / task (forwards to `mizu_collect_async()`) / map.

## Pool waiter registry

The pool waiter registry is C-side (`notify_r.c`, hung off the handle's `mizu_r_notify` record): one entry per enrolled consumer caching its task words (the scan never re-reads the extptrs —
`mizu_pool_task_state` is total on a stale word), the waiter envs in a parallel preserved VECSXP, four verbs — `mizu_pool_notify_enroll` fuses the conflict check (linear,
or a throwaway open-addressing table past the T×W crossover), the per-slot announces, the endpoint arm (once per arm cycle; a fence when already armed) and the terminal probe, announcing first,
then probing terminal before any notify / endpoint / registry allocation so a task that already published settles from the call site without arming (returns TRUE, nothing registered;
the post-arm re-check is the parker transplant); `mizu_pool_notify_scan` is the per-wake drain step (re-arm the edge the waking publish cleared, then up to `max` settled waiters in registry order,
unlinked with announces withdrawn — the R drain loops scan → settle → scan until an empty scan proves the re-armed word saw nothing);
settled task waiters collect in one `mizu_pool_collect_terminal` batch ahead of the unlink (the scan proved every word terminal and enrolled,
so the single collect's unwrap and registry conflict walk are wasted work there), each value preset as `value` on its waiter env — a `mizu_caught` box from the handle record on a per-item failure,
and a word the batch left live (the DIED take-back) keeps its entry enrolled; the read products root in a sized anchor (stage_r.c's `mizu_r_batch_anchor`, set/reset under `R_UnwindProtect`),
the single collect's unprotected-product discipline not surviving a batch; the pool arm is sticky:
it survives the registry emptying (a settle or a timeout detach never disarms) and drops only on a wake that finds nothing enrolled,
the scan's `worked` flag telling that spurious first scan from the drain's own closing scan; `mizu_pool_notify_remove` (a timeout) and `mizu_pool_notify_find` (the cached-promise lookup).
The map kind's verdict is `mizu_map_runners_done` (map.c: terminal or abandonable per runner). Its all-workers-gone watchdog cancels and drains a region map; for an inline map, whose pending chunks cannot be abandoned through a region, it removes the waiter and settles directly through the fixed-chunk collector's death verdict.
The blocking collect verbs' refusal ("one consumer per result") is `mizu_r_notify_refuse` inside the C veneers — one pointer test when nothing is enrolled, so the sync rows pay nothing.
The task kind settles the scan's preset `value` (a `mizu_caught` box rejects; the call-site settle of an already-terminal task falls back to `mizu_pool_collect_settle` — every failure boxed,
no handler frame per task); the collective forms keep one tryCatch per collection.

## Owner death

The core arm and the task announce cancel an orphaned pool's live tasks before the re-check that follows them, so a drain the owner's death woke finds every waiter terminal and rejects it with `mizu_error_cancelled`, as does an enroll after the death.
A submit that races that cancel can publish after it, and its promise may then never settle.

## Discipline

Discipline: the enroll runs ahead of `promise()`'s action (it converts action errors into rejections, but a conflict, a spin channel or a stale task is a call-site error),
the settle of an already-terminal waiter inside it; every drain is bounded per callback (`notify_quantum_n` = 2048 items or ~1 ms, whichever first — 256 left the batch handler 2.2x off the sync row;
the pool drain scans in batches of 64 so the clock check between batches is honest) and re-scheduled with `later(secs = 0)`; `mizu_cancel()` stays allowed throughout (the cancel publishes,
the drain rejects). later and promises sit in Suggests, guarded with informative errors;
the S3 methods defer-register through `S3method(promises::as.promise, *)` (mirai's pattern). later's own semantics to know:
callbacks scheduled from within a callback run on the next loop turn (the registry's `now` is captured once per batch), so a resolve's fulfillment fires a tick after the drain.

## Parity with pymizu

The surface mirrors pymizu's async verbs one-for-one (`mizu_recv_async` / `mizu_recv_batch_async` / `mizu_recv_handler` ≈ `recv_async` / `recv_batch_async` / `async for`,
`mizu_collect_async` ≈ `Task.collect_async` / `await task`, the collective forms, the map await) with three deliberate idiom adaptations:
terminal states reject with classed errors where pymizu resolves sentinels as values, the per-task promise is cached where pymizu refuses a second enrollment,
and the timeout timer is the detach where asyncio cancels the Future; the one pymizu piece without an R analog is the `PoolExecutor` concurrent.futures adapter.
