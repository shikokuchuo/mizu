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
so a non-REF-able view past the clearing point still rejects) — for an attribute-free STRSXP the probe's byte sum is the exact layout size, so the size walk is skipped —
and a mizu view anywhere in a list tree crosses by reference, never copied into the layout — a REF-able one (`mizu_view_refable`:
would REF top-level and unadorned) becomes a remote leaf (MIZL directory tag 33), while a materialized or locally attributed one still rejects the tree (the serialize path's wire hooks carry it).
During the same-language MIZL size pass, each serialized leaf and R-serialized attribute blob is one span. A counting persist hook tracks environments, external pointers and weak references by span;
an object seen in two spans rejects the layout, so the single-stream serialize tier preserves its identity. Repetitions within one span and distinct objects leave the layout and its bytes unchanged.
Interop-form attribute blobs are not spans, and the host `mizu_view_create()` path does not run the detector.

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
Within that size pass, `mizu_view_layout_plan` records each attribute blob's encoded size and form in pre-order;
`mizu_view_layout_write_plan` consumes them in the same order and release-checks per-blob and full consumption, so the write pays no second attribute-size walk.
Top-level, nested-task and `mizu_view_create()` writes carry the matching plan; probe-only callers pass NULL.
The string walks take one `STRING_PTR_RO` call per walk on R >= 4.5 via view.h's `mizu_view_str_base`/`mizu_view_str_elt` (ALTREP keeps STRING_ELT — a data-pointer request could materialize a view);
the residual R-vs-pymizu string-stage gap is libR's call-based CHARSXP accessors (LENGTH/R_CHAR), the public-API floor (the Calibration section of `dev/bench/notes.md`).
Top-level pairlists stay on the serialize tiers (MIZL coerces LISTSXP to VECSXP; an S4 pairlist would lose the bit in the coercion).

## Lifetime (cross-process refcount)

Lifetime is a cross-process refcount in the region header's reserved bytes [24-31] (a mizu-owned offset convention — the view layer never reads them): producer stores 1 at stage,
consumer adds 1 at wrap before its consumer-done signal, and the view's once-only release callback (the layer's embedder release hook — fires at COW materialization or finalization;
finalizer-only for list views, whose extracted element views keep referencing the region) subs 1.
The producer drops its loan at the core's retain release points; zero-count regions rejoin the spill free list, others wait in a per-handle lent-region ledger (quota-bounded sweeps on busy reap paths,
full sweeps on idle / free-list miss).
A consumer death leaks its counts; the producer's death verdict force-reclaims lent regions (REFHELD-flagged ones — regions whose identifier escaped by reference, whose holder set is wider —
leak + unlink instead).
The consumer maps page 0 RW (the refcount word) and the rest RO.

## Re-sending views: REF, remote leaves, wire hooks

A view re-sent top-level stages as REF (zero bytes move; vector/string views only while unmaterialized — data2 set means COW'd, so by value — while list views REF at any time:
their data2 is the read-only element cache); nested in a layout tree or frame, a REF-able view crosses as a remote leaf (MIZL directory tag 33 — the span is the view identifier,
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

## String-view mutation

String views have no `Set_elt` (upstream ALTSTRING limitation): in-place element assignment errors; mutating a NAMED-bumped duplicate materializes a plain copy.
