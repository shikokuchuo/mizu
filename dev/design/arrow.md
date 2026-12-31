# Arrow frame paths

Sources: `R/arrow.R`, `src/arrow.c`, `src/arrow.h`, and the vendored core's `arrow.c`.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Send path

Arrow data is its own path, not the value tiers: the vendored core's `arrow.c` writes the Arrow C Data Interface → MIZL frame (shared with pymizu as the byte-identity proof).
The send gate lives on both stage hooks (`mizu_r_stage_channel` and, same-language only, `mizu_r_stage_pool` — the foreign result policy stays byte-identical; on the pool it serves task results,
a submitted table being always nested): `mizu_arrow_check` (two TYPEOF compares ahead of any `inherits`) routes to `mizu_arrow_stage_r`,
which pulls the ABI structs through the producer's C export (`src/arrow.c`'s `mizu_arrow_pull`: ArrowTabular / RecordBatchReader inputs export straight into a mizu-owned stream through `arrow::as_record_batch_reader()` and `export_to_c()`, nanoarrow inputs through `as_nanoarrow_array_stream(x)`; then the schema probe and every batch pull run in C off the stream extptr, and a stream is fully materialized at send) and size-pre-gates: past the gate it calls the core's `mizu_arrow_stage`,
at or under it one 'I' stream is written straight off the Arrow buffers (the core's capacity-taking `mizu_arrow_write_ix`: NULL sizing ignores capacity, each write gets the reservation's exact `n`,
and an insufficient capacity or count mismatch declines before publication) over the INLINE / arena / SHM_RAW tiers, aux keeperless — no convert back, no serialize pass,
the same-language read paths dispatching the 0x49 first byte to the interop reader (`mizu_stream_read`, as they always did the foreign form).
Declines convert the held batches to a value and re-enter through the caller's own stage hook.
A bare date64 stream is the one non-struct exception: its pulled arrays wrap as a one-column `mizu_arrow_open_vector`, skip the unused frame-size pass, and only the core's per-column 'I' Date value crosses, over the INLINE / arena / SHM_RAW tiers rather than as a one-column frame. The synthetic child schema is a shallow copy, so normalizing an absent name never mutates the producer-owned schema released by the finalizer.
The core validates every valid lane as whole-day milliseconds, with null-free batches skipping validity dispatch; a non-midnight decline records `MIZU_ERRCAT_NOT_PORTABLE` and raises rather than re-entering through nanoarrow's POSIXct conversion, including for a later nested table or bare candidate.

## Provenance pass (remote leaves)

Between the open and a region stage sits the provenance pass (`arrow_prov_match`, top-level sends only, peers with `MIZU_CAP_MIZL_REF`, outside churn; the top-level open is the core's lazy one —
`mizu_arrow_open_lazy`, then the pass wherever the O(1) `mizu_arrow_size_floor` already clears the gate, then `mizu_arrow_validate` — so a matched string column skips its O(rows) offsets walk,
and a frame under the floor matches after the exact size): every live `mizu_as_arrow()` export with a depth-1, non-S4,
blob-free MIZL leaf column (the u64 marker excepted) sits in a process-global registry of the export holders themselves (capped at 256,
an `atomic_flag` spinlock since the holder's last release runs on any thread, unregistered ahead of the unmap, reset in a `pthread_atfork` child handler),
and an outgoing column whose batches tile one record — the recorded buffer pointers, validity included, offsets contiguous from 0, lengths summing to the recorded length; format-keyed,
a dictionary excluded, a region-range prefilter ahead of any compare —
registers with the core's `mizu_arrow_remote` and crosses as a remote leaf (a recorded uint64 column additionally needs `MIZU_CAP_MIZL_U64V`).
A frame with any remote leaf is no longer self-contained: the stage keeps the pulled batches (they own the matched buffers,
hence the export's loan) and pins the pulled-state extptr through `mizu_r_pin` until the consumer is done.
The nested `SC_FRAME` leaf never matches (`mizu_arrow_stage_held` is called without the pass).

## Caps word and pulled-state lifetime

The hook passes the caps word as a parameter — the channel `rh->peer_caps`, the pool this build's `MIZU_R_CAPS` (pymizu's precedent: a task frame is same-language by construction) —
and the pulled state rides an extptr finalizer on both paths (the bails' R calls run while batches are C-owned, so the finalizer is the longjmp backstop;
the core borrows the ArrowArray structs and the batch-pointer array until close, so no `R_alloc` accumulates in the worker's lifetime `.Call`).
The R-side namespace and helper lookups are cached on first use (`arrow_ns()`).

## Nested tables

A nested ArrowTabular (a list element, a task argument, the spliced task expression) instead rides one of the codec's Arrow leaves (`SC_FRAME` for a staged region or the self-contained `SC_IX` stream;
below). The SC_IX reader accepts the frame shape or the bare Date value emitted for a nested date64 array.
The codec walks attributes too, so a table in an attribute of an in-subset value crosses the same way.
Where the codec declines the payload (an ALTREP, environment or local closure sibling, a table past the depth bound), and ahead of it for a tensor or past-gate sibling, the whole list takes the layout with each table a nested frame node ("List-layout leaves" below).
A table that an environment, closure, call or attribute holds reaches `R_Serialize`, which would write a null pointer: `mizu_persist_check` (`src/bounded.c`) raises `mizu_error_not_portable` there for everything `mizu_arrow_check` names, before anything is pulled.
Other arrow objects (types, schemas) keep R's own serialization.
A closure's enclosing frame is part of what is serialized, so a table that the closure never uses is refused too.
Conversion warnings fire after the write half; at a pool publish they fire on the worker and are invisible to the submitter (a documented limit).

### List-layout leaves

A list tree that takes the layout writes each table as a nested MIZL node: directory tag `VECSXP`, `attrs_size` 0, `length` the column count, and `data_size` from `mizu_arrow_size`, written by `mizu_arrow_write` at its 64-byte-aligned offset. The frame's attributes sit inside the node, so the list readers need nothing of their own.
`mizu_arrow_leaves` holds the state, one entry per distinct object, reached through the `tables` field of `mizu_zc_leaves` and the view layer's leaf hooks (`zero-copy.md`).
The order is what keeps a reader from being consumed for nothing, or twice:

1. The size pass records each object and counts it as empty. Every veto and every refused sibling comes out here, with nothing pulled.
2. `mizu_arrow_leaves_pull` reads each distinct object once and adds the frame sizes to the total. Anything the core cannot frame becomes its value (a date64 vector through the core's own Date form), and the tree is sized once more with that value in its place. A second pass can fail only on overflow, which raises.
3. The region is checked out, the leaves are written from the open handles, and `mizu_arrow_leaves_finish` releases them and raises the conversion warnings, once per distinct object.

The codec can also decline after its own pull, when a converted value passes the depth bound: `frame_stage_layout` then hands its pulled state to the same path (`mizu_arrow_leaves_adopt`).
`SC_FRAME` stays beside the layout: a list whose other values fit the codec costs less that way when its table is small, and the same when it is large.
The codec raises for an unframeable table that comes first in the tree, where the layout converts it.
A foreign handle never takes this path: its writers refuse Arrow data nested in a list.

## Receive: `mizu_as_arrow()`

The receive is `mizu_as_arrow()`, taking a data frame (a struct stream) or a bare atomic vector (a one-array stream; names / dim / dimnames dropped, so a matrix exports flat `n * m` column-major —
pymizu's `_MapOutView` form): one fused decide-and-fill `.Call` (`mizu_arrow_export(cols, arrays, bare)` — R pre-allocates the schema-less arrays, so the located geometry never leaves C;
`bare` relaxes the attribute gate in C — `arrow_bare_attrs_ok` also admits names / dim / dimnames;
the data-frame mode keeps the strict one) where every region-backed column locates uniformly through its own view identifier —
a bare root dispatches on the magic (`mizu_mizh_check` / `mizu_mizs_check`), a path reads the terminal directory entry through the view layer's `mizu_view_path_entry`,
and the region mapping rides the `mizu_view_chain_shm` accessor (the export opens nothing); the materialization and attribute gates and the MIZS encoding gate run at the decision.

### Export kinds

The kinds: 0 the nanoarrow copy (`arrow_copy()` in `R/arrow.R`, shared by columns and the bare form — an unclassed character vector converts as `large_string`, the type a string view borrows as),
the borrows 1 double / 2 int32 / 3 int64 / 4 string / 5 uint64 / 6 raw (uint8, no sentinel scan), and 7 the holder-owned double copy: nanoarrow exports every `NaN` as a null,
so any attribute-gate-passing double that does not borrow (plain, materialized, R's wrapper ALTREP around a named view) is memcpy'd off its read-only data pointer — resolved at the decision, the only phase that may allocate or raise — with the bitmap from `mizu_na_build`,
one null rule on both paths (a double *matrix* held as a data-frame column still goes through nanoarrow).

### Map-view outputs

A `.collect = "view"` map output has no identifier (an `MIZM` region has no refcount word and no layout): it locates through its keeper (`mizu_view_keeper` → `mizu_map_view_locate` in map.c, total,
guarded on the area's wire type, length and address), borrows through the handle's own mapping, held without a region count (the holder's per-region `nocount` flag), which alone keeps the pages alive past the handle's close and the owner's unlink, records `ref_leaf = -1` so it never matches as a remote leaf,
and memoizes a clean sentinel scan on the map handle (`out_clean` — the area is immutable from the view collect on).
A named map output reaches the export as a view only in the bare form (`data.frame()` wraps it).

### Holder and traps

One holder per call keeps each distinct view mapping its columns read, matched by pointer, with an R-free idempotent release that can run on any thread. It takes two counts (`zero-copy.md`, "Two counts"): `mizu_shm_retain` and `mizu_zc_ref`, both while the views are reachable, and nothing between them and the holder's own record can fail.
Because exports share the view's mapping, two exports of one region lend equal buffer addresses, and a tensor leaf that made the mapping writable leaves the exported buffers without the stray-write guard; Arrow consumers treat buffers as read-only.
Two traps: `nanoarrow_array_modify()` returns a modified copy and rebuilds the parent's schema unnamed —
re-associate the named struct schema before `basic_array_stream()` or the parent re-converts (broken for C-provided columns);
and the int64 gate for views is `mizu_view_is_int64_any` (the strict `mizu_view_is_int64` rejects ALTREP).
A dead producer unlinks the region name. The export still borrows, but no peer can resolve a reference to it, so `arrow_prov_match` probes the name of each matched region and leaves the column to the by-value writer when it is gone.
