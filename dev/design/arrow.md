# Arrow frame paths

Scope: `R/arrow.R`, `src/arrow.c`, `src/arrow.h`, vendored core `arrow.c`. Core contracts: `../libmizu/DESIGN.md`. Update with behavior changes.

## Send routing and staging

- Arrow bypasses value tiers: core `arrow.c` writes Arrow C Data Interface as MIZL, byte-identical with pymizu.
- Gate `mizu_r_stage_channel` and same-language-only `mizu_r_stage_pool` with `mizu_arrow_check`; foreign result policy stays byte-identical. Pool staging serves task results; submitted tables always nest.
- `mizu_arrow_check`: two `TYPEOF` tests before `inherits()`, then `mizu_arrow_stage_r`.
- `mizu_arrow_pull` exports ArrowTabular/RecordBatchReader via `arrow::as_record_batch_reader()`/`export_to_c()` to a mizu-owned stream; nanoarrow uses `as_nanoarrow_array_stream(x)`. Probe schema/pull batches in C on stream extptr; sends materialize fully.
- Above size pre-gate call core `mizu_arrow_stage`; at/under it, `mizu_arrow_write_ix` writes one `'I'` stream directly from Arrow buffers over INLINE/arena/SHM_RAW, without aux keeper, value conversion or serialization.
- `mizu_arrow_write_ix` NULL sizing ignores capacity; writes get exact reserved `n`. Insufficient capacity/count mismatch declines pre-publication.
- Same-language reads dispatch leading `0x49` to `mizu_stream_read`, as foreign frames do.
- On decline, convert held batches to values and re-enter the caller's stage hook.

### Bare date64 exception

- Bare date64: sole non-struct exception. Wrap pulled arrays as one-column `mizu_arrow_open_vector`, skip the unused frame-size pass, and send only core per-column `'I'` Date values over INLINE, arena or SHM_RAW, not one-column frames.
- The synthetic child schema is shallow: normalizing absent names must not mutate producer-owned schema released by the finalizer.
- Core validates every valid lane as whole-day milliseconds; null-free batches skip validity dispatch.
- Non-midnight declines record `MIZU_ERRCAT_NOT_PORTABLE` and raise. Never re-enter nanoarrow POSIXct conversion, including for later nested tables or bare candidates.

## Provenance pass: remote leaves

Run `arrow_prov_match` between open and region stage only for top-level sends to `MIZU_CAP_MIZL_REF` peers, outside churn.

- Open lazily. When O(1) `mizu_arrow_size_floor` clears the gate, match before `mizu_arrow_validate`, skipping matched strings' O(rows) offsets walk. Under the floor, match only after exact sizing.
- Process-global registry holds export holders themselves for live `mizu_as_arrow()` exports with depth-1, non-S4, blob-free MIZL leaf columns, except u64 markers; cap 256.
- `atomic_flag` spinlock: last holder release may run on any thread. Unregister before unmap; reset in `pthread_atfork` child.
- Match only columns whose batches tile one record: recorded buffer pointers including validity, offsets contiguous from 0, lengths summing to recorded length. Key by format, exclude dictionaries, prefilter region ranges.
- Register matches via `mizu_arrow_remote` as remote leaves; recorded uint64 also requires `MIZU_CAP_MIZL_U64V`.
- Remote leaves make frames non-self-contained. Keep pulled batches (owners of matched buffers/export loans); pin pulled-state extptr via `mizu_r_pin` until consumer finish.
- Nested `SC_FRAME` never matches: `mizu_arrow_stage_held` has no provenance pass.

## Caps word and pulled-state lifetime

- Channels pass `rh->peer_caps`; pools pass this build's `MIZU_R_CAPS`. Pool task frames are same-language.
- Both paths attach pulled state to extptr finalizers. Bailout R calls run while C owns batches, making finalizers the longjmp backstop.
- Core borrows ArrowArray structs and batch-pointer arrays until close; never accumulate `R_alloc` in worker lifetime `.Call`.
- Cache R namespace/helper lookups on first use via `arrow_ns()`.

## Nested tables

- ArrowTabular nested in list elements, task arguments or spliced task expressions becomes a codec leaf: `SC_FRAME` for staged regions or self-contained `SC_IX` streams. `SC_IX` reader accepts frame shape and bare Date from nested date64.
- Codec walks attributes, including tables on in-subset values' attributes.
- ALTREP/environment/local-closure siblings or over-depth tables make codec decline: whole list uses layout, each table a nested frame node. Tensor/past-gate siblings preselect layout.
- Tables in environments, closures, calls or attributes reach `R_Serialize`, which writes null pointers. Before any pull, `mizu_persist_check` (`src/bounded.c`) raises `mizu_error_not_portable` for everything named by `mizu_arrow_check`.
- Other Arrow objects, including types/schemas, retain R serialization. Closure enclosing frames serialize, so refuse tables there even if unused.
- Emit conversion warnings after write half. Pool-publish warnings occur on workers, invisible to submitters; documented limit.

### List-layout leaves

Each list-layout table is a nested MIZL node:

- Directory: tag `VECSXP`, `attrs_size` 0, `length` = column count, `data_size` from `mizu_arrow_size`.
- `mizu_arrow_write` writes at its 64-byte-aligned offset. Frame attributes live inside the node; list readers need no separate attribute handling.
- `mizu_arrow_leaves` holds one state per distinct object, reached through `mizu_zc_leaves.tables` and view-layer leaf hooks (`zero-copy.md`).

Order prevents unnecessary or repeated reader consumption:

1. Size records each object as empty; all vetoes/refused siblings occur before pulls.
2. `mizu_arrow_leaves_pull` reads each distinct object once and adds frame sizes. Unframeable core data becomes values; date64 vectors use core Date form. Resize with replacements; only overflow can fail, raising.
3. Check out region, write leaves from open handles, then `mizu_arrow_leaves_finish` releases them and raises conversion warnings once per distinct object.

- Codec decline after its pull, because converted values pass the depth bound, makes `frame_stage_layout` adopt pulled state via `mizu_arrow_leaves_adopt`.
- Keep `SC_FRAME` beside layout when other list values fit codec, regardless of table size.
- Codec raises for unframeable first tables; layout converts them.
- Foreign handles never take this path; foreign writers refuse Arrow nested in lists.

## Receive: `mizu_as_arrow()`

- Accept data frames as struct streams and bare atomic vectors as one-array streams. Bare form drops names/dim/dimnames; matrices export flat as `n * m` column-major values, matching pymizu `_MapOutView`.
- Use fused decide-and-fill `.Call` `mizu_arrow_export(cols, arrays, bare)`; R pre-allocates schema-less arrays so located geometry stays in C.
- `bare` relaxes C attribute gate: `arrow_bare_attrs_ok` admits names/dim/dimnames. Data-frame mode stays strict.
- Locate region-backed columns uniformly by view identifier: bare roots dispatch on magic via `mizu_mizh_check`/`mizu_mizs_check`; paths read terminal directory entries via `mizu_view_path_entry`; mappings use `mizu_view_chain_shm`. Export opens nothing.
- Materialization/attribute gates and MIZS encoding gate run during decision.

### Export kinds

- Kind 0: nanoarrow copy `arrow_copy()` (`R/arrow.R`) for columns and bare form. Unclassed character vectors convert as `large_string`, borrowed by string views.
- Borrow kinds: 1 double, 2 int32, 3 int64, 4 string, 5 uint64, 6 raw. Raw is uint8 without sentinel scan.
- Kind 7: holder-owned double copy. Nanoarrow exports every `NaN` null, so memcpy attribute-gate-passing non-borrowed doubles—plain, materialized, or R wrapper ALTREP around named views—from read-only data pointers. Build bitmaps via `mizu_na_build`; one null rule covers both paths.
- Resolve kind 7 in decision, the only allocating/raising phase. Double matrices as data-frame columns still use nanoarrow.

### Map-view outputs

- `.collect = "view"` outputs lack identifiers: MIZM regions lack refcount words/layouts. Locate via keeper `mizu_view_keeper`, then `mizu_map_view_locate` (`map.c`); total locate guards area wire type, length and address.
- Borrow through handle mappings without region counts. Only holder per-region `nocount` keeps pages alive past handle close/owner unlink.
- `ref_leaf = -1` prevents remote-leaf matches.
- Memoize clean sentinel scans on map handles as `out_clean`; areas are immutable from view collect.
- Named map outputs reach export as views only bare; `data.frame()` wraps them.

### Holder invariants and traps

- One holder per call retains every distinct view mapping read by its columns, pointer-matched. Release is R-free, idempotent, any-thread-safe.
- While views are reachable, take `mizu_shm_retain` and `mizu_zc_ref` (`zero-copy.md`, "Two counts"); nothing may fail between those retains and holder recording.
- Exports sharing view mappings lend equal buffer addresses. Writable tensor-leaf mappings lose stray-write guards; Arrow consumers must treat buffers read-only.
- `nanoarrow_array_modify()` returns a modified copy with unnamed rebuilt parent schema. Re-associate named struct schema before `basic_array_stream()`, else parent re-conversion breaks C-provided columns.
- View int64 gate uses `mizu_view_is_int64_any`; strict `mizu_view_is_int64` rejects ALTREP.
- Dead producers unlink region names: existing exports still borrow, but peers cannot resolve references. `arrow_prov_match` therefore probes matched region names, falling back to by-value writer when gone.
