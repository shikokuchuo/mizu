# Payload framing tiers and the compact codec

Sources: `src/payload.c`, `src/stage_r.c`, `src/codec.c`, `src/bounded.c`. R's `stage` hook selects tiers. Core owns reservation and transport. Framing, retain, and zero-copy contracts are normative in `../libmizu/DESIGN.md`. Update this note with behavior changes.

## R tier contents

- `NIL`: immediate `R_NilValue` in the header, no payload bytes.
- `STR1`: length-1 string as CHARSXP bytes in payload and cetype in aux, without serialization.
- `RAWVEC`: non-ALTREP atomic vector without serialization. Must be attribute-free or class-only integer64.
- `RAWSPILL`: those vectors past the inline budget as bare bytes. Channel arena chunk: offset in payload. Pool spill region: name in payload, length in `aux >> 8`. No serialization or parsing. Retained like `SHM_RAW`, without a payload pin.

Tensors use a top-level gate and list-layout leaf, never this codec or `R_Serialize` (`zero-copy.md`).

## Raw-tier reservation

Core's `mizu_stage_raw` (vendored `stage_raw.c`) owns the RAWVEC, arena-RAWSPILL, region-RAWSPILL, and flat-SHM_VEC decision tree. The inline RAWVEC stamp is the `mizu_ext.h` dual-form fast path.

- Channel claims arena instead of SHM_VEC through `MIZU_ZC_FLOOR_RAW` (256 KiB), and at any size while churned.
- Pool claims raw spill only below `MIZU_ZC_FLOOR` (32 KiB). Raw spill also uses a region.
- A declined reservation, including arena-full below the gate, churn, or region failure, degrades to `INLINE`, channel-only `ARENA`, or `SHM_RAW` serialization.

## Serialized-stream reservation

Core's `mizu_stage_bytes` and vendored `stage_bytes.c` slow path own exact lengths, aux stamps, spill retain, and rollback. The binding writes exactly the returned capacity and verifies the exact count.

Set `mizu_keeperless` only after a complete, self-contained INLINE write. REF-bearing pins stay binding-side. Short writes and R longjmps publish nothing. The next operation rolls back the checkout.

## Compact codec

`src/codec.c` precedes `R_Serialize` on all three serialized tiers. `MIZU_CODEC_MAGIC` starts the stream, so readers dispatch on its first byte without changing the slot header.

Supported values:

- NULL, symbols, attributed atomic vectors, strings, list/vector trees, calls, and closures.
- S4 objects: slots in attribute pairs, S4 bit in a tag flag or S4SXP node.
- Primitives as values: symbol framing's resolve flag carries the name, reverse-looked-up against base on write.

The writer rejects ALTREP anywhere, so streams have no view identifier or retain entry. Core's collect-side keeperless-wake gate keys on `mizu_keeperless`. Exceptions:

- Automatic data.frame row names: on R >= 4.6, expanded ALTREP `1:n` writes compact `c(NA, -n)`, restored by reader `Rf_setAttrib`.
- `SC_FRAME`: stream stamps `aux = 0`. Checkout retain rides the retain table.
- `SC_IX` (0x29): complete self-contained `'I'` stream, no region reference.

### Arrow leaves (`SC_FRAME`, `SC_IX`)

After the plain codec declines, two same-language codec sites call `mizu_frame_tier` for nested ArrowTabular. Channel and pool foreign branches return before this path.

`SC_FRAME` rules:

- Tag 0x28 is `SC_HASTAG | SC_VEC`. Plain writer cannot emit it. Reader flag validation rejects it without support.
- Leaf carries u8 name length and staged region name.
- At most one region per payload. Stream is always INLINE under core's single-checkout rule and sized at `MIZU_IX_ZC_RESERVE`.
- Record walk proves the tree in-subset before any pull. Pull consumes a RecordBatchReader. Duplicate occurrences of one table deduplicate to one candidate.
- First table past the gate stages its region before any stream byte. Every other frameable table crosses as pre-encoded `SC_IX`.

If core cannot open a table, the binding converts it to its value, materializing nanoarrow's lazy top-level columns. Lazy elements in a list column still emit through `*_GET_REGION` during the write walk, never sender-side expansion. No path emits a partial stream. Resolve `SC_FRAME` with `mizu_view_resolve_id` on `scr_body`, without a new view export.

`mizu_zc_stage_same` claims a nested table in a zero-copy-eligible tree before the codec, including one with a sibling leaf past the zero-copy floor. If codec declines, `mizu_zc_stage_tables` claims the table at any size inside `mizu_frame_tier`. Both write a nested node in one region (`arrow.md`).

### Closures and serialization fallback

Closures carry environments by reference:

- Global, base, and empty environments use a kind byte.
- Package namespaces use their name and base's `..getNamespace` on read. Unloadable namespaces substitute `.GlobalEnv`, not an error.
- Attributes follow formals and body. Reader constructs with `R_mkClosure` before applying attributes.

Drop keep.source srcrefs on write through `mizu_strip_srcref()` for closures and `mizu_strip_lang()` for language trees, both in `map.c`. Srcfiles cannot cross processes. This follows `identical()`'s `ignore.srcref` discipline.

Environments, other ALTREP, closures over local environments, bytecode bodies, language nodes with non-srcref attributes, and over-deep graphs fall back to `R_Serialize`.

The gp/LEVELS word is not carried because `identical()` ignores it. Attributes travel as `(name, value)` pairs through `R_getAttributes` and `Rf_setAttrib`. Apply class last through `Rf_classgets`.

## View tiers and integer64

`SHM_VEC` wraps a region-backed MIZH/MIZS/MIZL object as ALTREP at receive. `REF` resolves a `/mizu_` identifier to a view. Tensor layouts are in `zero-copy.md`.

Integer64 uses native `MIZU_TYPE_INT64` wire type 32, outside SEXPTYPE space. Representation is bit64's exact REALSXP plus `class = "integer64"`, constructed without bit64, which remains in Suggests. `NA` is `INT64_MIN` both directions, with no per-element scan.

- Class-only integer64 stages on raw tiers and SHM_VEC.
- `mizu_raw_type()` is the single per-stage raw gate.
- `mizu_wire_alloc()` owns wire-type to SEXP allocation at receive and reapplies class.
- Names or dim attributes keep integer64 on the codec tier.

`bounded.c` serializes in one pass and switches to count-only on overflow, so tier selection needs no second pass.

## R payload lifetime

Core owns the retain table and release points. `mizu_r_pin()` pushes R's cons-cell pin onto the handle's protection-anchored chain at stage in O(1). Splice dead cells lazily past `MIZU_SPLICE_MIN`. Binding's allocation-free `drop` hook tombstones cells on core release.

Rooting in `init.c`:

- Individually preserve read-only singletons and sentinels.
- Mutable or cached package state, including `MIZU_PRIV_*` slots, rides private precious root `mizu_precious`.

SHM_VEC regions recycle only at view refcount zero. R view finalizers drive release, so reclamation is GC-gated in every holder process.

On Linux, core sets `churn` on a full spill-miss sweep with no reclaim and outstanding lent bytes above `MIZU_ZC_LENT_BUDGET` (256 MB). While churned, R stages pool payloads as SHM_RAW and channel payloads as arena or SHM_RAW copies. Core sweeps clear churn after reclaims bring lent bytes below budget. Pool submitters use core's churn-gated quota sweep at `pool_submit1`, because their pops stop missing under copy tiers.
