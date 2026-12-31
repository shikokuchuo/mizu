# `mizu_map()`

Sources: `R/map.R`, `src/map.c`, `src/rng.c`, vendored `morsel.c`. Core authority: `../libmizu/DESIGN.md`.

## Staging and runners

- `mizu_map()` stages `f`, `...` and `x` once: small maps inline in chunk payloads; larger maps in one region with header, single descriptor stream, optional bare-bytes RAWVEC x section and optional template output area.
- Region maps submit one `map_runner()` per worker to self-schedule contiguous morsel batches from the shared cursor; inline maps use `map_chunk()` tasks.

## Handle-first API

- `mizu_map()` = `map_stage` + `map_submit`, immediately returning a `mizu_map` handle. Bad `.f`, `.template` or `.n_chunks` raises immediately; element errors defer to collection.
- `mizu_collect()` runs `map_collect`: gather or `.collect = "view"` wrap, element-indexed errors and lost-set scan. Its `timeout` is independent of submission-only `.timeout`.
- `mizu_cancel()` sets the morsel cancel word; all-abandoned/nothing-published plus cancellation raises `mizu_error_cancelled` in `map_collect`.
- `as.promise()` resolves the gather from the runner-slot arm. Streaming handles refuse it: their sliding window requires blocking collection.
- `mizu_map_run()` returns the same form from a prepared handle, restoring re-arm state only after clean copy collection.
- GC cancels a dropped uncollected handle via `reg.finalizer` on its environment. Check `done` first: prepared state survives for the next run, which a stale finalizer must not cancel.

## Composition, contexts and x slices

- `map_stage`/`map_submit`/`map_collect` stay composable for `pool_pair()` to interleave `pool_step()`.
- Workers cache contexts on handle `prot[2]`; idle sweep clears the cache.
- The x section admits class-only integer64, gated by `map_x_attrs_ok()`; `as.list()` retains other objects. Slices arrive classed and `mizu_map_batch` re-classes element scalars for `f`.
- One-shot spec streams retain descriptor-x as its original vector/list, materializing only chunk `VECSXP` slices via `mizu_map_xlist_slice`. Element reads avoid compact-ALTREP expansion and view COW; class-only integer64 scalars need no bit64.

## Templates and RNG

- Integer64 `.template` stamps output `MIZU_TYPE_INT64`; results must be exact integer64 of its length, with no widening lattice.
- Copy collection uses `mizu_wire_alloc`; views inherit the vector wrapper's class. `map_swap_x` compares wire type because int64 and double share `typeof`.
- `.seed` derives per-element L'Ecuyer-CMRG streams in `src/rng.c` (RngStreams attribution: LICENSE.note). `c(seed, offset)` shifts every stream by `offset`; results are batching/steal-order invariant.
- C `mizu_strip_srcref` strips `f` srcrefs at staging because the package has no Imports. Results assemble in C.

## Collection death verdicts

- Each run records workers live at submission. Region maps retain pending-runner registry fallback. Fixed-chunk inline and streaming collectors park in 50 ms slices, running the same no-progress registry check at most once per second.
- A verdict cancels outstanding work and raises `mizu_error_worker_died` with `NA` claimant fields and only pending/running/died ranges, excluding successful chunks. Zero-live-worker submission retains future-join wait.
- Inline promise watchdogs detach waiters and settle through the collector with the verdict seeded; region promises cancel and drain.

## Core morsel protocol

Vendored `morsel.c` (`mizu_morsel_*`, magic `MIZM`) owns the 128-byte header, CLAIM-word CAS, AIMD batch sizing, reset/trim and lost-set scan. `src/map.c` owns descriptor stream, x slices, batch evaluation and gather.

## Views in and out

- View x (received channel/pool view or `mori::share()`d vector) rides the descriptor as its identifier through wire hooks. `mizu_map_batch` reads shared pages behind `DATAPTR_OR_NULL`; writable accessors COW-materialize the vector per worker.
- `.collect = "view"` wraps template output as ALTREP instead of memcpy. The map handle is the retain entry: collector/producer share a process, so GC pinning, not zc refcount, gates teardown.
- Apply names/dim in C: R setters duplicate the view and default ALTREP duplicate materializes it. View-collected prepared runs restage into a fresh region.
- Re-sent map views without a mori-shm retain-chain hop degrade to materializing copies.

## Cross-language maps

- A `mizu_call()` spec as `f` always stages a region; blob-path chunks are private frames. `mizu_interop_write_map_desc` writes `'I'` `list[task, x | nil]` with the spec as nested kind 0/1 task tag. `map_ctx` selects the reader from the first byte and classes it `"mizu_map_ix"`.
- `mizu_interop_write_runner` writes kind-2 task streams through `mizu_pool_submit_map_runner` over the `h->spec` seam with `MIZU_ENTRY_RUNNER`. Region name, ordinal and generation are separate fields, packed only by C `mizu_ix_runner_gen_pack()`/`_unpack()`, never an R double. Seed is nil or `map_seed_pair`'s `(seed, offset)` i64 pair.
- Exec dispatches kind 2 through `pool_task_runner` to `map_runner_ix`, keeping runners in the worker language. Exec/decode shares `ixt_call` with kind 0/1: source kind is a closure whose `...` carries positional args for `..N`, with element formal `x`. Results publish under `pool_result_gate`'s foreign-result policy.
- Foreign collection normalizes runner shape. Pymizu (element-range, values) pairs use C `mizu_map_splice_ix` and `map_hist_ix` (`st[["pymap"]]`). `map_err_index` reads `mizu_error_remote$index`; local err-writer mode stamps runner `mizu_map_index` as error index.

## Prepared streaming spec maps and worker contexts

- Generation selects kind-2 context policy. Descriptor-x one-shot chunks and each raw slot's initial submission use generation 0: a one-morsel miss is private and closes at runner exit. Reused/prepared slots reset before submission; generation > 0 misses use the 8-entry name-keyed cache.
- Overflow clears the cache. Idle sweep closes cached mappings, leaving parked workers without map regions or view-x loans; later runs re-attach. Native runner policy and pymizu's immutable source-artifact cache are independent.
- Prepared streaming spec maps require raw-section x and stage W slot regions with the first window at prepare time, fixing W from prepare-time caps. Empty handles stage nothing and latch W at first non-empty staging.
- Refill resets the freed slot, swaps a same-shape raw slice into live x and submits its generation. A shorter chunk restages under a fresh monotonic name and resets before submission. The per-run window only narrows from W against current caps.
- Clean runs retain slots; cancellation, unclean runs and wire-type/length replacement drop them.
- One-shot raw-x streams lazily stage W slots with the same reset/swap/restage machinery, closing all slots on clean collection, cancellation or error. Worker contexts still close at idle sweep, not the submitter's clean return.
- Descriptor-x chunks retain per-turn generation-0 close because slices cannot be replaced independently of cached context.
