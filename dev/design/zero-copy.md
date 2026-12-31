# Zero-copy views

Sources: `src/zc.c`, `src/view.c`, `src/view.h`, `src/interop.c`.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Staging and eligibility

A layout-eligible object past `max(inline budget, MIZU_ZC_FLOOR)` stages as SHM_VEC — one layout write into a spill region (the MIZH/MIZS/MIZL layouts, written by `mizu_view_layout_write`),
and the consumer wraps the mapped pages as an ALTREP view (the `view.c` classes) instead of unserializing.
Eligibility: atomic vectors gate on the O(1) data size;
strings and list trees gate on a cheap lower-bound probe (`mizu_view_layout_size`'s per-leaf serialize counts would otherwise tax every small pool task payload) —
the tree probe is budget-capped at the gate (exact within budget, partial past it; the cap shortens string-leaf walks only, every node still visited,
so a rejecting view past the clearing point still rejects) — for an attribute-free STRSXP the probe's byte sum is the exact layout size, so the size walk is skipped —
and an unmaterialized mizu view anywhere in a list tree crosses by reference, never copied into the layout — a REF-able one (`mizu_view_refable`:
would REF top-level and unadorned) becomes a remote leaf (MIZL directory tag 33), while a locally attributed one still rejects the tree (the serialize path's wire hooks carry it).
A materialized vector or string view is an ordinary leaf, in a list tree and as a foreign frame column alike: its private copy crosses by value on every tier, so rejecting it would only cost its siblings the layout.
During a same-language MIZL size pass, each serialized leaf and R-serialized attribute blob is one span. A persist hook assigns every distinct environment, external pointer and weak reference a canonical 1-based index and writes a persistent name in its place; the distinct objects form one hook-free serialized `VECSXP` table in the root region.
The write pass consumes those recorded indices without assigning anew, so both passes produce the same names and exact sizes. A protected holder roots the objects from discovery through the table write. Nested MIZL headers inherit the root table, while MIZH, MIZS and foreign writes never emit one.
The writer appends the table after every other section: `{i64 stream_size, byte stream[stream_size]}` at the root locator in header byte 56, with header flag bit 1 set only after the complete table write succeeds. No hooked objects means no table and byte-for-byte the old layout.
A root open validates the table once in constant time through `mizu_mizl_table`: the flag and locator agree, the record is aligned at or past the directory, and its prefix and stream fit the region.
The directory readers ignore the table, so a path resolve costs the same on a table-bearing root, and its plain leaves still cross to a foreign peer by reference.
Old readers reject the new flag through their known-flags mask; the wire-format change advances `MIZU_ABI_VERSION` to 2, so mixed-version peers also fail at attach.
Each wrapped root owns an independent lazy decode context. Accessing plain vectors, strings and nested lists does not decode the table; the first persistent name in a serialized leaf or attribute blob decodes it once, hook-free and with exact stream consumption.
Nested views share their root's cache, separate wraps of one region do not share identities, and a failed decode poisons only the affected wrap. The context's external pointer protects a holder joining the original region keeper and decoded table, so identifier walks, mapping discovery and `REFHELD` marking follow the same chain as other views.
Plan-less probes retain the old cross-span decline detector as the fallback for shapes the table cannot carry. Interop-form attribute blobs are not spans and never join the table.

### Tensors (MIZT, tag 34)

`src/tensor_r.c` owns the `mizu_tensor` descriptor: an external pointer over a malloc'd record whose first member is the view layer's release record, with the validated geometry, and the keeper (region-backed) or the owning raw vector (stream-backed) in its protected field.
No tensor package is called at receive. `mizu_tensor_wrap()` is the one region-backed builder, used by `mizu_zc_wrap0` and the view layer's `element` and `root` hooks (a list element, an identifier's region); it requires `mizu_shm_view_rw()` before any counted add, so a failure leaks no count.
`src/view.c` and `src/view.h` name no tensor and no Arrow type (`tools/test-hooks.sh` checks this): a leaf kind the layer does not own goes through `mizu_view_leaf_hooks`, one embedder-only surface that `src/zc.c` registers.
The send hooks (`check`, `value`, `size`, `write`) are shared with Arrow data (`arrow.md`). The read hooks (`element` for a directory tag, `root` and `describe` for a region magic) are the tensor's, and hold all its validation.
A read hook declines a tag or magic that is not its own, and the layer raises its own error. `element` gets the tag as dispatched on and the entry as `mizu_view_mizl_elem_read()` read it once, so a peer that changes the tag in between is refused.
With the hooks unset both kinds are serialized leaves and tag 34 an unsupported type.
The hooks' state for one send is `mizu_zc_leaves` in `src/mizu.h` (the by-value tensor queue and the Arrow leaves), behind the plan's `embedder` pointer, which a plan reset keeps.
`mizu_zc_layout_size()` clears the queue before each size pass, and `mizu_zc_layout_write()` checks that the write pass consumed it.
`value` lets a leaf be replaced by an ordinary value, which then takes the ordinary path in both passes. Arrow data uses it, and a converted torch tensor (below).

A top-level tensor has its own gate (`mizu_tensor_stage_r`, ahead of Arrow): REF for a region-backed descriptor, else a MIZT region past the zc gate, else the 0x14 `'I'` stream. A torch tensor goes by value unless it is an unchanged `mizu_as_torch()` result, which `tensor_origin()` replaces with its descriptor.
torch for R exposes no storage offset, so the test is `$is_set_to()` against an alias (a `torch_as_strided()` view made at conversion): same storage, offset, shape and strides.
Such a REF carries home 1, and in a list tree the leaf `value` hook makes the replacement only when the region's own home and the descriptor's are both 1: a remote leaf cannot carry another, and a copy would take the descriptor's.
A torch send makes two upcalls (`tensor_meta`, then `tensor_raw` or `tensor_fill` in `R/tensor.R`); the dtype crosses between R and C by name through one table.
Up to `TENSOR_RAW_MAX` the elements come back as a raw vector (`tensor_raw`: a contiguous clone, exported whole) and C copies them, at any alignment: a `$` on a torch tensor costs more than the two extra copies, and the adapter calls `torch_*()` functions wherever one exists for the same reason.
The clone is what makes the export exact on released torch, whose `buffer_from_torch_tensor()` reads a storage from its start and counts bytes in an `int`.
Past it torch writes into the destination (`tensor_fill`), and never sees an unaligned stream position: that path fills a temporary raw vector.
`mizu_as_torch()` ties the descriptor and, for a region, the alias to the torch tensor through that external pointer's protected field (`mizu_tensor_keep`), not an attribute: torch's `$clone()` and `$detach()` copy attributes, so a private clone would pin the region.

In a list tree a tensor is a leaf of its own. It has no serialized form, so `mizu_zc_probe` flags a tree that holds one, and a flagged tree (`plan->leaf_tree`) takes the layout at any size on a same-language handle, whatever its views, and without the churn check.
In a flagged same-language tree a lazy ALTREP sibling is a serialized leaf, where it vetoes any other tree. A region-backed descriptor is a remote leaf when it still has its region's home; the size pass records each by-value tensor in the plan's `mizu_zc_leaves`, so the write pass makes no second metadata upcall.
Arrow data flags a tree separately: with no tensor beside it the size gate and the churn check still apply, and the copy tiers come next. Only when they decline does it force the layout, with `leaf_tree` set as for a tensor.
A foreign tree needs `MIZU_CAP_MIZT`, plus `MIZU_CAP_MIZL_REF` for a region-backed leaf, and only name attributes on the lists that hold a tensor; otherwise the `'I'` writer takes it.
It also keeps the size gate, its tensors' bytes included, unless one is region-backed: a small tree takes the `'I'` stream, whose scalars reach Python as scalars, where a layout leaf is a length-1 array.
A list whose names are its only attribute has a portable attribute blob whatever its elements are (`ix_names_encodable`).

A tensor REF carries the descriptor's home in the low byte of its aux (`mizu_tensor_home_get`), and `mizu_zc_ref_read` stores a nonzero one in the new descriptor (`mizu_tensor_home_set`), so a relay through R keeps the type its sender held, whatever home the region records. A home past the last, or one on a target that is not a tensor, is a corrupt slot. The `'I'` ref leaf (0x13) and a remote leaf have no home field: a tensor that crosses in either one takes the region's home.
So mizu, like pymizu, uses neither form for a descriptor whose home differs from its region's, and copies it with its own home. `mizu_tensor_by_ref()` is the one predicate: the layout probe's capability need, the size and write passes and the interchange ref gate all ask it. A region with home 0 differs from every descriptor home but 0, because each reader picks its own type for it.

The identifier of a list element has a path (`name[1]`), which its reader follows through the list layout. `mizu_zc_ref_id()`, shared by the top-level REF and the interchange ref gate, therefore needs `MIZU_CAP_MIZL` as well as `MIZU_CAP_MIZT` for such a tensor (`mizu_tensor_is_leaf()`), and `MIZU_CAP_MIZT` alone for the root of its own region. Without the bit the tensor is copied. `MIZU_CAP_MIZL_REF` has no part in this: it covers the remote leaves of a list directory.

A tensor that is an element of a nested pairlist crosses as the same list element does, since the layout walks the pairlist as a list. A tensor reached any other way (environment, closure, attribute, including a pairlist's own attribute) meets `mizu_view_persist_reject`, the persist hook on every output stream, whose check (`mizu_persist_check` in `src/bounded.c`) raises `mizu_error_not_portable`.
The same check refuses Arrow data (`arrow.md`).
The `mizu_map()` descriptor is such a stream, so a map returns tensors but does not take them.

### ALTREP inputs

ALTREP inputs are rejected unless `mizu_view_altrep_readable` (view.h) passes:
R's S4 data-part wrappers qualify (an atomic-vector-backed S4 object forwards to a non-ALTREP data1 of the same type sharing its data pointer;
R >= 4.6.1 patched / 4.7 consolidates a shared data part in place on the pointer request, so the probe takes the wrapper's pointer first and re-reads data1); lazy ALTREPs,
compact sequences (materialized or not), and extptr-data1 foreign views never pass — the tier choice depends on the value, never its materialization history.

### S4 bit

The S4 object bit rides the layouts: a flags word at header offset 32 (bytes [24-31] stay mizu's refcount/flags) on MIZH/MIZS/MIZL roots,
and bit 30 of the MIZL directory entry's sexptype on vector/string leaves — applied with `Rf_asS4` after attributes land (`mizu_view_apply_s4`; `mizu_view_list_wrap` applies it internally,
`mizu_zc_wrap0` calls it on MIZH/MIZS roots).

## String layout (MIZS) and the fused foreign walks

The MIZS write keeps per-element encoding marks same-language (the wire contract —
test-zc.R pins the section byte-for-byte) but bulk-fills CE_UTF8 on the foreign path with NA bytes zeroed in the loop (validity starts all-present with NA bits cleared,
offsets are running-pointer stores, inter-section gaps never written — every reader access is geometry-keyed): the gate has already excluded latin1/bytes,
so UTF-8 marks and validated ASCII both read correctly as UTF-8 and the foreign reader skips its native-mark validation defense.
The foreign gate itself (`mizu_interop_strings_utf8`, interop.c) fuses its verdict and the probe's byte sum into one walk behind the ALTREP fence (an optional `size_t *bytes` out-param;
R >= 4.5 reads the ASCII bit first — R clears every mark on pure-ASCII CHARSXPs at creation, so the bit means unmarked native),
and frame string columns gate like top-level vectors (a latin1 column takes the 'I' copy translated, a bytes-marked one declines at send; REF-able view columns are never walked) —
before that gate they reached the foreign reader marked and failed one hop late.
An attributed MIZS root or generic MIZL string leaf admits exactly `{names}`, `{dim}`, or `{dim, dimnames}`; the dimnames list may carry exactly `names` for its axes.
These shapes require `MIZU_CAP_LABELED_STR` in addition to `MIZU_CAP_ATTRS` (and the layout's own bits), independently of the numeric labeled shapes' `MIZU_CAP_LABELED` gate.
A named factor (`MIZU_IXQ_FACTOR_NAMED` / `MIZU_IXQ_ORDERED_NAMED`: attributes exactly `{names, levels, class}`) is gated the same way on `MIZU_CAP_LABELED_FACTOR`, plus `MIZU_CAP_ORDERED` when ordered, as an MIZH root, an MIZL leaf, the inline form and a REF; a frame column never admits names.
The inline 'I' writer uses the same verdicts and keeps an attributed length-1 string vector on the `strv` tag; every foreign emission, including REF, declines at send when the peer lacks the bit rather than copying or dropping metadata.
The REF filter applies the shape, string-encoding and dict-key verdicts recursively through MIZL trees, requires `MIZU_CAP_MIZL_REF` for remote leaves, and falls back to a value write for non-view or S4 leaves.
R view restore continues to apply the attribute blob as-is, and frame-column admission is unchanged.
A generic VECSXP node with attributes beyond names rejects an attributed string child, so an invalid frame with a labeled string column takes the inline writer's send-time decline instead of reaching a frame reader that cannot home it.
The nested foreign walks are fused likewise: the generic-tree caps verdicts and the tree probe are one `mizu_zc_tree_walk_fx` (zc.c — verdict before sum per leaf),
and the frame branch is one fused column loop, each string leaf's body sum recorded in pre-order and consumed by `mizu_view_layout_size_sums` (view.h —
a cursor threaded through the vendored `mizu_view_nested_size`, one per STRSXP leaf, a count mismatch returning 0 so the plain size pass is the fallback),
retiring the foreign size pass's string walks.
The same-language path keeps the capped probe plus the plain size pass — a recording probe would have to walk fully, netting zero: it is already at its two-walk floor.
Within that size pass, `mizu_view_layout_plan` records each attribute blob's encoded size and form in pre-order, plus the shared-reference indices and root table geometry;
`mizu_view_layout_write_plan` consumes them in the same order and release-checks per-blob and full consumption, so the write pays no second attribute-size walk.
Top-level, nested-task and `mizu_view_create()` writes carry the matching plan; probe-only callers pass NULL.
The string walks take one `STRING_PTR_RO` call per walk on R >= 4.5 via view.h's `mizu_view_str_base`/`mizu_view_str_elt` (ALTREP keeps STRING_ELT — a data-pointer request could materialize a view);
the residual R-vs-pymizu string-stage gap is libR's call-based CHARSXP accessors (LENGTH/R_CHAR), the public-API floor (the Calibration section of `dev/bench/notes.md`).
Top-level pairlists stay on the serialize tiers (MIZL coerces LISTSXP to VECSXP; an S4 pairlist would lose the bit in the coercion).
A pairlist nested in a list is coerced: it arrives as a list when the whole value rides MIZL, and as a pairlist on the serialize tiers.
Keeping its type would make it a serialized leaf, which copies its vectors instead of viewing them and refuses the tensors and Arrow data in it, as neither has a serialized form.

## Lifetime (cross-process refcount)

Lifetime is a cross-process refcount in the region header's reserved bytes [24-31] (a mizu-owned offset convention — the view layer never reads them): producer stores 1 at stage,
consumer adds 1 at wrap before its consumer-done signal, and the view's once-only release callback (the layer's embedder release hook — fires at COW materialization or finalization;
finalizer-only for list views, whose extracted element views keep referencing the region) subs 1.
The producer drops its loan at the core's retain release points; zero-count regions rejoin the spill free list, others wait in a per-handle lent-region ledger (quota-bounded sweeps on busy reap paths,
full sweeps on idle / free-list miss).
A consumer death leaks its counts; the producer's death verdict force-reclaims lent regions (REFHELD-flagged ones — regions whose identifier escaped by reference, whose holder set is wider —
leak + unlink instead).
The consumer maps page 0 RW (the refcount word) and the rest RO. A tensor's pages are the exception: a MIZT region, and the whole mapping of a list region once one of its tensor leaves is read, become RW for in-place tensor operations.
The layout write runs R code (serialized leaves) between the checkout and `mizu_stage_retain_zc`, so both layout stagers (`mizu_zc_stage`, and the interop writer's zero-copy leaf) check the retain's status and raise without publishing when the checkout was released in between; the `MIZU_TEST_INTEROP_STALE_RETAIN` hook site forces that case.

## Standalone views: the keeper chain

Two counts: the region refcount in the shared header stops the producer from recycling the region, and `mizu_shm.refs`, local to the process, stops the mapping from being unmapped.
A view's shm extptr is one holder of the mapping, and its finalizer drops that hold (`mizu_shm_close_heap`). C code that keeps the memory past the view takes both counts while the view is reachable, on a mapping whose page 0 is writable (every counted view or creator mapping), and drops the region count only in the process that took it.
The host copies that the producer wraps `memcpy` hold no reference and never reach a counted close.
A `mizu_view_create()` producer owns its region name through R objects only: `view -> shm extptr -> host extptr`, the host finalizer unlinking the name.
A view emitted by reference into the region being written (a tag-33 remote leaf, or an identifier from a `Serialized_state` method inside an attribute blob, closure or environment) has its data1 keeper consed onto a list anchored in the new host extptr's protected slot (`mizu_view_emit`),
so the referenced name lives exactly as long as the referring producer, recursively.
The collector is armed around the write pass alone (the size pass runs the same methods), saved and restored across unwinds; transport staging never arms it, its loans being authoritative.
A view obtained by name, including an element read from a remote leaf, does not own its region's name.
mizu's REFHELD mark list additionally pins every emitted view until the next stage (mori has no emit hook), so `mizu_test_view_create` resets it to keep release observable.

## Re-sending views: REF, remote leaves, wire hooks

A view re-sent top-level stages as REF (zero bytes move; only while unwritten — `mizu_view_written()` is the one test: a vector or string view with data2 set, or a detached list view, crosses by value.
A list view's data2 is a read cache until the view is detached, so reads never take it off the REF); nested in a layout tree or frame, a REF-able view crosses as a remote leaf (MIZL directory tag 33 — the span is the view identifier,
and length / attrs_size / the validity claim describe the referenced column as resolved, re-validated at resolve by `mizu_view_unwrap_remote` in view.c;
the writer is `mizu_view_nested_write`'s remote branch with REFHELD via the emit hook, and foreign frames gate per-frame on `MIZU_CAP_MIZL_REF` (bit 4) — pymizu writes and reads them per column,
mizu reads them everywhere and writes view elements); any other view nested in a larger payload (e.g. a pool task's argument list) rides the serialize-hook path,
kept in-protocol by the layer's wire hooks (`mizu_view_set_wire_hooks`, set at load): emit marks the region REFHELD,
resolve does the counted add inside `R_Unserialize` against the view layer's process-global consumer-mapping cache (name-keyed LRU, `MIZU_VIEW_CACHE_MAX` slots — one mapping per region,
not two per reference; Linux's `vm.max_map_count` forces the dedup), whose misses open through the embedder's open hook — mizu registers `mizu_zc_open` (`mizu_view_set_open_hook`, page-0 RW / tail RO,
the prep path's split) — so the release record pins no mapping of its own and subs through the shared cached one.
Eviction never unmaps (a live view pins the cached wrap through its keeper chain), and the sub through that shared mapping relies on same-cycle GC order:
the mapping wrap is registered before every view over it, and finalizers run in reverse registration order.
Foreign mori objects never touch the hooks (class identity is per-DLL) and ride mori's own serialize-hook path.

## In-place writes on string and list views

Both classes have an ALTREP element-assignment method (`mizu_view_string_Set_elt`, `mizu_view_list_Set_elt`), so an element assignment on an unshared view writes in place and the object stays a view; a shared (NAMED-bumped) view duplicates to a plain copy first, as before.
On R before 4.6, `[<-` with a character subscript on a list view also takes the copy (`y["a"] <- list(v)` gives a plain list); `[[<-`, `$<-` and `[<-` with an integer or logical subscript write in place on every supported version.

- String — the first write materializes through the writable `Dataptr` path (data2 set, the release fired once) and stores into data2: the same state a sort leaves.
- List — the first write fills the cache with every element, sets `detached` on the `mizu_view_list`, and stores into data2. From then on data2 is the value: `Elt` returns the slot as is, a `NULL` slot included, and never falls back to the region.
  The flag is set only after the fill completes, so a fill that raises part-way leaves the view attached and reading the region.
  A writable `Dataptr` request detaches the same way, written or not.
  The release still fires at the finalizer only: the extracted element views keep reading the region.

A detached list is written (`mizu_view_written()`): `mizu_view_refable()`, `mizu_zc_ref_id()` and the list `Serialized_state` method all decline it, so it crosses by value; the tree probe sends a tree that holds one to the serialize tiers.
The rule tests the list that was written, which is enough because a nested write always reaches the root: R marks an element read from an ALTREP list not mutable, so `y$sub$k <- v` copies the child, writes the copy and stores it through the root's `mizu_view_list_Set_elt`. A child view in the cache is never written in place.
The same marking makes repeated nested writes on a written view copy the child each time (`y$a[i] <- v` copies `y$a` on every call), where a plain list writes in place after the first copy.
The name follows the value: a view whose value differs from its region's has no identifier (`mizu_view_shm_name()` returns `R_NilValue`), and `mizu_view_create()` of it writes the current value to a new region and does not return its argument.
A detached list always differs. A materialized vector or string view differs only if it was written: a writable pointer request cannot tell a read from a write (`identical()` before R 4.6, `order()`, a package's `REAL()`), so it only marks the cached verdict unknown (`MIZU_VIEW_DIVERGED_UNKNOWN`).
The next identifier request compares data2 with the region once (`mizu_view_diverged()`: `memcmp` for a vector, interned `CHARSXP` pointers for strings) and caches the result until the next writable request.
The pointer path pays one store, a view that has no identifier is never compared, and a value written back to the region's regains the identifier.
The compare reads the region after the release has fired, which is safe because the keeper chain still maps it; the transport does not use it, and a materialized view still crosses by value (`mizu_view_written()`).
A materialized uint64 view always differs: its doubles are not the region's bits.
The view still holds its region through the keeper chain, and an unwritten element of a written list keeps its own identifier, so the new region refers to it and copies only what changed.
An attribute edit in place is not covered: `mizu_view_written()` does not see it, the identifier is unchanged, and only the transport's `mizu_view_attrs_match()` gate tells the two apart.
