# Event-driven surface (async layer)

Scope: `src/notify_bridge.c`, `src/notify_r.c`, `R/promise.R`, vendored core `notify.c`; `later`/`promises` are Suggests. `../libmizu/DESIGN.md` owns core protocol/wire contracts. Update with behavior changes.

## Core notify endpoints

- Named, edge-triggered wake objects per waiting entity (channel side or pool submitter). Signal at the fenced checkpoint where publish tests parked announce.
- Unarmed publish stays instruction-identical. Notify bit rides the loaded word: channel `parked`, pool `waiter_slot` with `MIZU_WS_NOTIFY` at bit 30. Coalesce per submitter on carved `mizu_sub_slot.notify`.
- Arm = announce, fence, re-check. Publisher clear-on-send owns the edge, signaling once per idle-to-data transition; stale signals cost an empty drain.
- Drain stale datagrams at arm only on disarmed-to-armed transition, keyed by process-private per-handle arm-cycle flag. Observed words cannot distinguish disarmed from publish-cleared; draining under standing arm can consume in-flight signals, losing worker publish or peer close.
- Channel arm `avail` is receiver verdict: ring data, closed or peer gone. Enroll's synchronous `chan_drain` thus surfaces existing terminal states.

## Arm rule by handle kind

- Pool enroll arms only first enrollment per arm cycle. If armed, self-fence: word stands, or publish cleared it with signal in flight; that drain re-arms and scans whole registry.
- Channel enroll re-arms every enrollment for `avail`, never draining. Both drain kinds re-arm per scan/pass.
- Endpoint verbs: core `notify.c`. Watches use `wait_*.c` death listeners, no extra thread.
- Channel watch chains peer-death watch onto its callback. Close paths also signal, so close/peer death wake armed consumers, not just publishes.

## R bridge: `src/notify_r.c`

- One lazy `mizu_r_notify` per armed handle. References: create, armed, one per scheduled callback. Decrement all on main thread, avoiding races with listener increments.
- Any-thread watch callbacks must not call R. CAS coalesce flag; schedule drain via later `execLaterNative2`, loaded once/process with `R_GetCCallable`.
- Evaluate state environment `.drain` under `R_UnwindProtect`, `cont = NULL` (never `R_NilValue`: epilogue `SETCAR`s token). Release scheduled reference even on longjmp.
- later unwind protection surfaces escaping errors at `run_now()`.

## Promise surface: `R/promise.R`

Per-handle state environments live in prot slots.

- `mizu_recv_async()`: pending FIFO; one `later()` timer/promise; timeout removes FIFO entry.
- `mizu_recv_batch_async()`: waiter `batch_n` selects batch verb when drain's promise branch reaches head. Resolve up to `n` in a list, short at burst end. Singles/batches interleave FIFO.
- `mizu_recv_handler()`: stream form. `batch = TRUE` collects burst into one C VECSXP for one `fn(list)`. Final call delivers terminal conditions. Consumer forms are exclusive.
- `mizu_collect_async()`: cache one pending promise/task on waiter; repeats and `as.promise()` return it. `timeout` applies only to arming call. Timeout rejects and withdraws announce, restoring blocking-collectible state. Post-settlement repeats error `"already collected"`.
- `mizu_collect_all_async()`/`mizu_collect_any_async()`: one promise/collection; run sync gather once at settlement.
- `as.promise` methods cover channel/task/map; task forwards to `mizu_collect_async()`.

## Pool waiter registry

C registry in `notify_r.c` hangs off handle `mizu_r_notify`.

- One entry/consumer caches task words, avoiding extptr reads in scans; `mizu_pool_task_state` is total on stale words. Parallel VECSXP preserves waiter environments.
- `mizu_pool_notify_enroll` fuses conflict check, per-slot announces, endpoint arm, terminal probe. Conflict check is linear, or throwaway open addressing past T×W crossover. Arm once/cycle; fence if armed.
- Task/any/all sets holding a binding-cancelled handle (`mizu_r_task_cancelled`, see `pool.md`) return terminal after the conflict check, registering nothing: the freed slot cannot be probed, and the settle collect reports `mizu_error_cancelled`.
- Announce, then probe terminal before notify/endpoint/registry allocation. Published tasks settle at call site without arm: return `TRUE`, register nothing. Re-check after arm.
- `mizu_pool_notify_scan` per wake: re-arm waking publish's cleared edge, return up to `max` settled waiters in registry order, unlinked with announces withdrawn. R drain loops scan/settle/scan until empty scan proves re-armed word saw nothing.
- Batch settled task waiters through `mizu_pool_collect_terminal` before unlink. Preset waiter `value`; box item failures as handle-record `mizu_caught`. Batch-live words (DIED take-back) stay enrolled.
- Root read products in sized `mizu_r_batch_anchor` (`stage_r.c`), set/reset under `R_UnwindProtect`; single-collect unprotected-product discipline is insufficient for batches.
- Pool arm stays sticky when registry empties. Settlement/timeout detach never disarm; only empty-enrollment wake drops arm. Scan `worked` distinguishes spurious first scan from drain's closing scan.
- `mizu_pool_notify_remove`: timeout; `mizu_pool_notify_find`: cached-promise lookup.
- Map verdict `mizu_map_runners_done` (`map.c`) is terminal/abandonable per runner. All-workers-gone watchdog cancels/drains region maps. Inline pending chunks cannot be region-abandoned: remove waiter, settle directly via fixed-chunk collector death verdict.
- Blocking collects refuse `"one consumer per result"` via C-veneer `mizu_r_notify_refuse`; no enrollments means one pointer test.
- Task kind settles scan-preset `value`; `mizu_caught` rejects. Already-terminal call-site settlement falls back to `mizu_pool_collect_settle`. Box failures without per-task handler frames; collectives use one `tryCatch`/collection.

## Owner death

- Core arm/task announce cancels orphaned pools' live tasks before next re-check. Owner-death wake finds all waiters terminal, rejecting `mizu_error_cancelled`; post-death enroll does likewise.
- Racing submit may publish after cancellation; its promise may never settle.

## Scheduling and error discipline

- Enroll before `promise()` action. Promise rejects action errors, but conflict, spin channel or stale task errors at call site. Settle already-terminal waiters inside action.
- Bound drain callbacks by `notify_quantum_n` = 2048 items or ~1 ms, first. Pool scans batches of 64 between clock checks. Re-schedule `later(secs = 0)`.
- `mizu_cancel()` remains allowed: cancel publishes; drain rejects.
- Guard Suggested `later`/`promises` with informative errors. Defer-register via `S3method(promises::as.promise, *)`.
- later defers callbacks scheduled within callbacks to next loop turn and captures registry `now` once/batch. Resolve fulfillment fires a tick after drain.

## Parity with pymizu

Mirror `recv_async`/`recv_batch_async`/`async for` with `mizu_recv_async()`/`mizu_recv_batch_async()`/`mizu_recv_handler()`; `Task.collect_async`/`await task` with `mizu_collect_async()`; plus collectives and map await, except:

- Terminal states reject classed errors; pymizu resolves sentinel values.
- Cache per-task promises; pymizu refuses second enrollment.
- Timeout timers detach; asyncio cancels Future.

pymizu's `PoolExecutor` `concurrent.futures` adapter has no R analog.
