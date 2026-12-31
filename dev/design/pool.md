# Pool

Scope: `R/pool.R`, `src/verbs_pool.c`, `src/condition.c`. `../libmizu/DESIGN.md` owns core protocol/wire contracts. Update with behavior changes. Diagnose hangs with `mizu_pool_dump()` first.

## Scheduling and collect verbs

- Per-submitter SPSC injection rings, per-worker Chase-Lev deques and result slots; no dispatcher. “Pool” = worker pool; “result slots” = result-slot array.
- Work-seeking tiers: fairness tick, own deque, random-victim steal, injection scan.
- Nested `mizu_submit(mizu_current_pool(), ...)` pushes to own deque. Workers blocked in nested `mizu_collect()` execute/steal rather than sleep.
- `mizu_collect_any()` waits on task handles, returning `list(index, value)` for first terminal result. Raised outcomes gain 1-based `index`; other handles stay collectible. Parks on submitter's single parker; any publishing worker wakes directly.
- `mizu_collect_all()` uses same mechanics, one overall deadline, input-order named results. First erroring handle by position re-raises with `index`; consume only it, others collectible. Timeout consumes nothing.

## Cancel and stop outcomes

- A worker frees a cancelled slot (CANCEL to FREE) at its skip or publish; core then reads the handle as collected. A successful `mizu_cancel()` therefore marks the task extptr with a `mizu_cancelled` attribute. `h->cancelled_tasks` counts live marked handles (task finalizer decrements) and gates the mark read.
- `mizu_r_task_cancelled()`: marked, or `h->stopped`. Such a handle is terminal with no core call: `mizu_collect()` raises `mizu_error_cancelled`; task state reads `cancel`.
- `mizu_collect_any()` hands core only the handles ahead of the first cancelled one, timeout 0, then reports the cancel with its index.
- `mizu_collect_all()` raises at once, consuming only the reported handle: the first ERR/CANCEL/LOST ahead of the cancelled handle, else the cancel. DIED ahead is not claimed: a take-back can still make it a result.
- Cancels with no mark (owner stop or death seen by an attached submitter) can still read as collected.
- `mizu_pool_stop()` sets `h->stopped`; the core handle stays allocated, released. Submit-family and map entries unwrap through `pool_get_running()` and raise `mizu_error_stopped`. Inspection verbs keep the plain closed-handle error.

## Identity

- Join token is pool identity. `mizu_pool_info()`/`mizu_pool_dump()` carry `$token` as `<pid hex>_<counter hex>` and `$name`, platform region name for debugging.
- `mizu_pool_attach()` accepts token/name.

## Error flattening

- Never send caught conditions across task boundaries. ERR publish uses `mizu_condition_flatten()` (`src/condition.c`), preserving original classes/raw `message`, never custom `conditionMessage`.
- Truncate messages at UTF-8 boundaries.
- Spending priority: message, map index, parent, call, other fields, `dropped_fields`. Flatten parents recursively within remaining budget and codec depth bound.
- Retry over-budget calls function-only. Drop/name over-budget fields.
- Result-slot inline budget and INLINE framing make publish non-raising: fail task, never worker.

## Hot paths

- Value-type task expressions identity-eval: bind no arguments; skip fresh per-task worker environment.
- Gate channel per-verb retain reap on outstanding retains/arena bytes/lent regions. Keeperless traffic skips cross-core head load.

## Interrupts

- Core worker loop checks after task, empty spin and park. `mizu_r_check` longjmps to `worker_main()`; worker exits.
- Interrupt between park announce/kernel wait is observed at next wake.
- Immediate post-task signals reach that window. No short R test separates it from loop without pre-park check; guard is libmizu worker-loop interrupt pool unit test.
- `mizu_launcher()` workers ignore SIGINT: `system2(wait = FALSE)` background jobs inherit SIGINT ignored, preserved by R. Only custom launchers restoring default see interrupts.

## Teardown

- Task finalizer calls `mizu_pool_task_release`. `mizu_cancel()` is cancel-only: finalizer, not cancel, frees completed-uncollected slots.
- `mizu_channel_destroy` signals close first, so peer clean `quit()` reads CLOSED, not PEER_GONE. Peer-death coverage needs hard kill.
- `mizu_collect()` dispatches map handles. It, `mizu_collect_any()` and `mizu_collect_all()` refuse tasks with pending async consumers.
