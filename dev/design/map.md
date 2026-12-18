# `mizu_map()`

Sources: `R/map.R`, `src/map.c`, `src/rng.c`, and the vendored core's `morsel.c`.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Staging and runners

`mizu_map()` (`R/map.R`, `src/map.c`, `src/rng.c`) stages f/`...`/x once per call —
into one map region (header + single descriptor stream + optional bare-bytes RAWVEC x section + optional template output area), or entirely inline in the chunk payloads when small —
and submits one runner task per worker (`map_runner()` worker-side), each self-scheduling contiguous morsel batches off a shared cursor in the region;
small inline maps ride ordinary chunk tasks (`map_chunk()`) instead.

## Handle-first API

The map is handle-first: `mizu_map()` = `map_stage` + `map_submit` returning a `mizu_map` handle immediately, exactly as `mizu_submit()` returns a task — staging errors (bad `.f`, `.template`,
`.n_chunks`) still raise at the call site, only element errors defer to collection.
`mizu_collect()` on the handle runs the existing `map_collect` machinery one verb deeper (gather / `.collect = "view"` wrap, element-indexed errors,
the lost-set scan) against its own `timeout` (`mizu_map()`'s `.timeout` bounds submission only);
`mizu_cancel()` on a handle sets the morsel cancel word (`map_collect`'s all-abandoned-nothing-published + cancel-word branch raises `mizu_error_cancelled`);
`as.promise()` resolves the same gather off the runner-slot arm (a streaming handle refuses it — the sliding window needs the blocking turn loop, so streams are blocking-collect only);
`mizu_map_run()` on a prepared handle returns the same form, restoring the state for re-arm only after a clean copy collect.
A dropped uncollected handle cancels at GC (`reg.finalizer` on the handle env — it must check `done` first: a prepared handle's state lives on for the next run,
and a stale finalizer firing mid-next-run would cancel it).

## Composition, caches, x section, templates and seeds

The stages (`map_stage`/`map_submit`/`map_collect`) stay composable so the `pool_pair()` harness can interleave `pool_step()`.
Workers cache map contexts on their handle's prot[2], cleared whole by the idle sweep.
The x section admits class-only integer64 (`map_x_attrs_ok()` gates the attribute shape on the R side; the `as.list()` coercion keeps every other object) — slices arrive classed,
and `mizu_map_batch` re-classes the per-element scalars it hands to f.
A one-shot spec stream retains descriptor-carried x in its original vector or list form and materializes only each chunk's `VECSXP` slice (`mizu_map_xlist_slice`): per-element reads avoid compact-ALTREP expansion and view COW, and class-only integer64 scalars keep their class without bit64.
An integer64 `.template` stamps the output area `MIZU_TYPE_INT64`: results must be exact integer64 of the template's length (int64 joins no widening lattice),
copy collect routes through `mizu_wire_alloc`, view collect inherits the class from the vec wrap, and `map_swap_x` compares the mapped wire type (int64 and double share typeof).
`.seed` derives per-element L'Ecuyer-CMRG streams (the jump kernel is package-local `src/rng.c`, with RngStreams attribution —
see LICENSE.note) and accepts `c(seed, offset)` to shift every element's stream by `offset`;
results are batching- and steal-order-invariant. f is srcref-stripped at stage time by the C-level `mizu_strip_srcref` (`src/map.c` — the package has no Imports), and result assembly runs in C.

## Collection death verdicts

Every staged run records the workers live at submission. Region maps keep the pending-runner registry fallback; fixed-chunk inline and streaming collectors park in 50 ms slices and apply the same no-progress registry check at most once a second. A registry verdict cancels outstanding work and raises `mizu_error_worker_died` with `NA` claimant fields and only the pending/running/died ranges, excluding already-successful chunks. A zero-live-worker submission retains the future-join wait.
An inline map promise's watchdog detaches its waiter and settles through the same collector with the verdict seeded; region promises retain the cancel-and-drain path.

## Core morsel protocol

The map region's protocol half — the 128-byte header, the CLAIM-word claim CAS, AIMD batch sizing, reset/trim, and the lost-set scan — is the core's morsel module (vendored `morsel.c`,
`mizu_morsel_*`; magic `MIZM`); `src/map.c` keeps the descriptor stream, the x-section slices, the batch eval loop, and the gather.

## Views in and out

A view x (a received channel/pool view, a `mori::share()`d vector) rides the descriptor as its identifier via the wire hooks,
and the batch loop reads elements straight off the shared pages (a `DATAPTR_OR_NULL` gate in `mizu_map_batch` — the writable accessors would COW-materialize the whole vector per worker).
`.collect = "view"` wraps the template output area as an ALTREP view instead of the gather memcpy: the retain entry is the map handle itself (collector and producer are one process, so GC pinning —
not the zc refcount — gates teardown), names/dim are applied in C (R's setters would duplicate the view, and the default ALTREP duplicate materializes),
and a view-collected prepared run restages into a fresh region.
With no mori-shm hop in its retain chain, a re-sent map view degrades to a materializing copy.

## Cross-language maps

A `mizu_call()` spec as `f` is the cross-language map: it always stages a region (the blob path's chunk tasks are private frames),
its descriptor the `'I'` form `list[task, x | nil]` (`mizu_interop_write_map_desc`, the spec a nested kind 0/1 task tag — `map_ctx` picks the reader on the descriptor's first byte,
classed `"mizu_map_ix"`), and its runners kind-2 task streams (`mizu_interop_write_runner` / the `mizu_pool_submit_map_runner` veneer riding the `h->spec` seam with `MIZU_ENTRY_RUNNER`: region name,
ordinal and generation as separate internal fields (packed/unpacked only in C by `mizu_ix_runner_gen_pack()` / `_unpack()`, never as an R packed double),
seed nil or the `(seed, offset)` i64 pair from `map_seed_pair`).
The exec hook dispatches kind 2 (`pool_task_runner` → `map_runner_ix`, so the runner is always same-language as the worker — the exec/decode path shares `ixt_call` with kind 0/1,
source kind a closure whose `...` carries the positional args so `..N` resolves, the element its formal `x`), and the runner result publishes under the foreign result policy (`pool_result_gate`).
A foreign collect normalizes the worker language's runner shape: pymizu's (element-range, values) pairs via the C `mizu_map_splice_ix` / `map_hist_ix` (`st[["pymap"]]`),
a remote error's element index read off `mizu_error_remote`'s `index` field (`map_err_index`); the err writer's local mode stamps a runner's `mizu_map_index` as the err index.

## Prepared streaming spec maps and worker contexts

Generation selects the kind-2 worker-context policy: a descriptor-x one-shot chunk and each raw slot's initial submission use generation 0, so its one-morsel miss is private and closes at runner exit; a reused or prepared slot is reset before submission and its generation > 0 miss uses the existing 8-entry name-keyed cache.
Cache overflow still clears the whole cache, and the worker idle sweep still closes every tracked cached mapping, so a parked worker retains no map regions or view-x loans; a later run re-attaches.
Native runner policy and pymizu's immutable source-artifact cache are independent of this selection.

A prepared streaming spec map requires a raw-section x and stages W slot regions with the first window at prepare time, W fixed from the prepare-time caps. An empty prepared handle stages nothing and latches W at its first non-empty staging instead.
Each refill resets the freed slot, swaps a same-shape raw slice into its live x section and submits the slot generation; a shorter chunk restages that slot under a fresh monotonic name and resets it before submission.
The per-run window only narrows from W against current caps.
Clean runs retain the slots; cancellation, unclean runs and replacement with a different wire type or length drop them.
One-shot raw-x streams lazily stage W slots and use the same reset/swap/restage machinery within the call, closing every slot on clean collection as well as cancellation or error. Worker-cached contexts still close at the idle sweep, not synchronously with the submitter's clean return.
Descriptor-x chunks keep their per-turn generation-0 close because the slice cannot be replaced independently of the cached context.
