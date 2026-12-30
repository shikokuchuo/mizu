# Payload framing tiers and the compact codec

Sources: `src/payload.c`, `src/stage_r.c`, `src/codec.c`, `src/bounded.c`. The tier dispatch is the R binding's `stage` hook; the mechanics are core-side.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Tiers

The frame is a 16-byte `mizu_slot_hdr` then bytes.
`NIL` (`R_NilValue` immediate in the header — no bytes move), `STR1` (a length-1 string: CHARSXP bytes in the payload, cetype in aux — no serialize), `RAWVEC` (attribute-free —
or class-only integer64 — non-ALTREP atomic vectors, serialization-free), `RAWSPILL` (the same vectors past the inline budget as bare bytes —
a channel arena chunk (offset in the payload) or a pool spill region (name in the payload, length in aux >> 8); no serialize, no parse; retained like SHM_RAW minus the payload pin).

A tensor never reaches the codec or `R_Serialize`: it has its own top-level gate and list-layout leaf (`zero-copy.md`).

## Raw-tier reservation

The raw-tier reservation itself — the RAWVEC / arena-RAWSPILL / region-RAWSPILL / flat-SHM_VEC decision tree — is core-owned (`mizu_stage_raw`, vendored `stage_raw.c`;
the inline RAWVEC stamp is the mizu_ext.h dual-form fast path): the channel claims the arena ahead of SHM_VEC up to `MIZU_ZC_FLOOR_RAW` (256 KiB —
the arena copy has no region machinery to amortize) and at any size under churn (the arena is churn-immune), the pool only below `MIZU_ZC_FLOOR` (its raw spill is a region too,
so the view's no-copy receive wins from 32 KiB); a declined reservation (arena full below the gate, churn, region failure) degrades to the serialized tiers, `INLINE` (complete serialized stream),
`ARENA` (channel-only spill arena), `SHM_RAW` (a serialized stream in a spill region — the consumer copies out before its done signal, so surrender to the producer's free list is deterministic).

## Serialized-stream reservation

The serialized byte-stream reservation is likewise core-owned (`mizu_stage_bytes`, vendored `stage_bytes.c`; the INLINE stamp is the `mizu_ext.h` dual-form fast path):
exact `n` on INLINE / channel arena / SHM_RAW (INLINE aux 0, arena offset aux, SHM_RAW exact-length aux), the pre-spill reap and ordinary SPILL retain, with hdr/payload untouched on failure.
The binding writes against exact capacity and verifies the exact count; keeperless is applied only after a complete self-contained INLINE write, REF-bearing pins stay binding-side,
and a short write or R longjmp publishes nothing, leaving the checkout for the next operation's rollback.

## Compact codec

The three serialize tiers carry the compact codec (`src/codec.c`) ahead of R_Serialize: a self-describing framing (first byte `MIZU_CODEC_MAGIC` where an R stream carries 'B',
so readers dispatch on it and the slot header is untouched) for NULL, symbols, atomic vectors (attributes included), strings, list/vector trees, calls, closures,
S4 objects (slots ride the attribute pairs, the S4 bit a tag flag or the S4SXP node), and primitives as values (by name — a resolve flag on the symbol framing,
reverse-looked-up against base on write) — R_Serialize's per-call VECSXP(1099) ref hash table (and R_Unserialize's read table) is the fixed cost it removes.
The writer rejects ALTREP anywhere in the graph, so a codec stream carries no view identifier and pins no retain entry (`mizu_keeperless`, core-side —
the collect-side keeperless-wake gate keys on it) —
the exceptions are a data.frame's automatic row.names (R >= 4.6's expanded ALTREP 1:n writes the compact `c(NA, -n)` the reader's `Rf_setAttrib` restores) and an `SC_FRAME` leaf:
its stream stamps `aux = 0`, the checkout's retain riding the retain table.
`SC_IX` (0x29) instead carries a complete self-contained 'I' stream and no region reference.

### Arrow leaves (`SC_FRAME`, `SC_IX`)

A nested ArrowTabular crosses as an `SC_FRAME` or `SC_IX` leaf (`mizu_frame_tier`, called from the two same-language codec sites once the plain pass declines —
the channel's and pool's foreign branches return first): the `SC_FRAME` tag (0x28 = `SC_HASTAG | SC_VEC`, unwritable by the plain writer, loud-rejected by a stale reader's flag validation),
a u8 name length, the staged region's name — at most one per payload, its stream always INLINE (the core's single-checkout rule), sized at `MIZU_IX_ZC_RESERVE`.
The record walk proves the tree in-subset before any pull (a RecordBatchReader is consumed by pulling, and duplicate occurrences of one table dedupe to one candidate);
first-past-the-gate selection stages the `SC_FRAME` region ahead of any stream byte; every other frameable table crosses as a pre-encoded `SC_IX` leaf,
while a table the core cannot open converts to its value (the conversion bail materializes nanoarrow's lazy top-level columns — the plain codec's framing beats R_Serialize below the gate —
while a list column's lazy elements still emit through `*_GET_REGION` in the write walk, never expanded on the sender; no path emits a partial stream);
the resolve is `mizu_view_resolve_id` off `scr_body`, no new view export.
A nested table in a zc-eligible tree (a sibling leaf past the zc floor) is claimed by `mizu_zc_stage_same` ahead of the codec, and one in a tree the codec declines takes the layout at any size (`mizu_zc_stage_tables`, from inside `mizu_frame_tier`): both write it as a nested node of one region (`arrow.md`).

### Closures and fallbacks

Closures cross with the environment by reference (global/base/empty by kind byte, a package namespace by name — base's `..getNamespace` on read: R_Unserialize's own discipline,
so a namespace that will not load substitutes `.GlobalEnv`, it does not fail), attributes trailing formals/body so the reader constructs with `R_mkClosure` first;
keep.source srcrefs are dropped on write via a stripped copy (`mizu_strip_srcref()` for closures, `mizu_strip_lang()` for language trees, both in map.c — the srcfile cannot cross processes;
identical()'s ignore.srcref discipline).
Environments, ALTREP, closures over local environments, bytecode bodies, language nodes with non-srcref attributes, and over-deep graphs fall back to R_Serialize.
The gp/LEVELS word is not carried (identical() never compares it); attributes travel as (name, value) pairs via `R_getAttributes`/`Rf_setAttrib`, class last through `Rf_classgets`.

## View tiers and int64

`SHM_VEC` (a spill region holding a view-layout object — atomic vector, string vector, or list tree — wrapped ALTREP at receive: no copy, no parse),
`REF` (the `/mizu_` identifier of an object already in shm, resolved to a view). int64 is a native wire type (`MIZU_TYPE_INT64` = 32, outside SEXPTYPE space;
bit64's exact REALSXP + `class = "integer64"` layout, constructed without bit64 — bit64 stays in Suggests): class-only integer64 stages on the raw tiers and SHM_VEC,
`mizu_raw_type()` is the single per-stage raw gate, and `mizu_wire_alloc()` owns wire-type → SEXP allocation at receive, re-applying the class.
NA is INT64_MIN both directions (a documented sentinel — no per-element scan).
Attributed (names/dim) integer64 keeps the codec tier.
`bounded.c` does a single-pass serialize that flips to count-only on overflow, so tier choice needs no second pass.

## Payload lifetime (retain table and pins)

Payload lifetime is explicit: a per-handle retain table in the core (region pointer + kind + an opaque pin — for R, a cons cell on the handle's prot-anchored pin chain via `mizu_r_pin()` at stage:
O(1) push, dead cells spliced lazily past `MIZU_SPLICE_MIN`, tombstoned through the binding's `drop` hook at the core's release points: reap/collect/the submit after a cancel/slot-reuse/sweep/rollback/teardown;
rooting is two-tier: read-only singletons/sentinels stay individually preserved, while mutable/cached package state rides the private precious root `mizu_precious` — the `MIZU_PRIV_*` slots, init.c).
SHM_VEC regions instead recycle only when the view refcount hits zero — release rides the views' finalizers, so it is GC-gated on every holder process —
and a spill miss whose full ledger sweep reclaims nothing sets the handle's `churn` flag once outstanding lent bytes pass `MIZU_ZC_LENT_BUDGET` (256 MB; Linux only —
the core pre-faults fresh regions there, while macOS/Windows creates are lazy, so SHM_VEC stays cheaper than the copy tiers even under churn): staging falls back to the copy tiers (pool SHM_RAW;
channel arena/SHM_RAW) until reclaims bring lent bytes back under the budget (a churn-gated quota sweep at the core's `pool_submit1` lifts it on pool submitters,
whose pops stop missing under the copy tiers).
On Linux, >= 2 MiB region mappings are extent-aligned (`mizu_mmap_aligned`) and creates are born huge on kernel >= 6.1 (one fault per extent + MADV_COLLAPSE, the populate as fallback);
the free-list-insert collapse remains as the heal path for fallback-created regions.
