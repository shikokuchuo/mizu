# Pool

Sources: `R/pool.R`, `src/verbs_pool.c`, `src/condition.c`. `mizu_pool_dump()` is the first tool when a pool hangs.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Scheduling and collect verbs

Per-submitter SPSC injection rings + per-worker Chase-Lev deques + result slots, no dispatcher process ("pool" always means the worker pool; the result-slot array is "result slots").
Workers seek work in tier order: fairness tick, own deque, random-victim steal, injection scan.
Nested `mizu_submit(mizu_current_pool(), ...)` inside a task pushes to the worker's own deque; a worker blocked in nested `mizu_collect()` helps (executes/steals) instead of sleeping.
`mizu_collect_any()` waits on a list of task handles and returns `list(index, value)` for the first to reach a terminal state (raised outcomes gain a 1-based `index` field;
the other handles stay collectible) — it parks on the submitter's single parker, woken directly by any publishing worker.
`mizu_collect_all()` is the batch counterpart on the same mechanics: one overall deadline, results in input order with names carried over,
the first erroring handle by position re-raising with `index` (only that handle consumed, the rest collectible), a timeout consuming nothing.
`mizu_pool_dump()` is the first tool when a pool hangs.

## Identity

The join token is the pool's documented identity: `mizu_pool_info()` and `mizu_pool_dump()` carry `$token` (`<pid hex>_<counter hex>`) alongside `$name` (the platform region name, for debugging),
and `mizu_pool_attach()` accepts either form.

## Error flattening

A task error never crosses as the caught condition itself. The ERR publish flattens it via `mizu_condition_flatten()` (`src/condition.c`), preserving the original classes and raw `message` field without calling custom `conditionMessage` methods. Long messages are truncated at a UTF-8 boundary.
The priority is message → map index → parent → call → other fields → `dropped_fields`. Parent conditions are flattened recursively within the remaining budget, sharing the codec depth bound. Calls that do not fit are retried function-only. Fields that do not fit are dropped and named.
Everything spends the result slot's inline budget and is framed INLINE so the publish cannot raise: fail the task, never the worker.

## Hot-path notes

A task whose expression is a value type (eval is the identity there) binds no arguments and skips the per-task fresh environment on the worker.
The channel's per-verb retain reap is gated on outstanding retains / arena bytes / lent regions — keeperless traffic skips the cross-core head load.

## Interrupts

The core's worker loop runs the check hook after each task, after an empty spin and after each park; `mizu_r_check` longjmps out of it to `worker_main()`, and the worker exits.
An interrupt that lands between the park announce and the kernel wait is seen only at the next wake.
That window is wide enough to hit in practice with a signal sent right after a task, and no short R test separates it from the loop without the pre-park check, so the guard is the worker-loop interrupt case in libmizu's pool unit tests.
Workers from `mizu_launcher()` ignore SIGINT: `system2(wait = FALSE)` starts a background job, which inherits it ignored, and R keeps that. Only a custom launcher that restores the default sees an interrupt.

## Teardown

Handle teardown: the task finalizer calls `mizu_pool_task_release` (the explicit `mizu_cancel()` verb stays cancel-only — a completed-uncollected slot is freed by the finalizer, not by cancel);
`mizu_channel_destroy` signals close first, so a peer's clean `quit()` reads CLOSED, not PEER_GONE (peer-death coverage uses a hard kill).
`mizu_collect()` also dispatches map handles (below) and, with `mizu_collect_any()` / `mizu_collect_all()`, refuses a task with a pending async consumer.
