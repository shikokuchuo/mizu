# Zero-copy views

Sources: `src/zc.c`, `src/view.c`, `src/view.h`, `src/interop.c`. Core layout, transport, retain, and refcount contracts: `../libmizu/DESIGN.md`. Update with behavior changes.

## Staging and eligibility

Eligible objects past `max(inline budget, MIZU_ZC_FLOOR)` stage as SHM_VEC. `mizu_view_layout_write` writes one MIZH/MIZS/MIZL layout to a spill region. Consumer `view.c` ALTREP classes wrap the mapped pages.

Probes:

- Atomic vectors: O(1) data size.
- Strings/list trees: `mizu_view_layout_size` lower bound, without per-leaf serialize counts at the gate.
- Tree probe: exact within budget, partial past it. Cap shortens string-leaf walks only. Every node is visited, so a rejecting view past the clearing point still rejects.
- Attribute-free STRSXP: probe byte sum is exact layout size. Skip separate size walk.

Unmaterialized mizu views in list trees cross by reference, never layout copy:

- REF-able (`mizu_view_refable`: top-level REF-able, unadorned): remote leaf, MIZL tag 33.
- Locally attributed: reject tree. Serialize wire hooks carry it.
- Materialized vector/string: ordinary leaf in list tree or foreign frame column. Private copy crosses by value on every tier.

### Shared-reference tables

Same-language MIZL size pass: each serialized leaf and R-serialized attribute blob is one span.

- Persist hook assigns each distinct environment, external pointer, weak reference a canonical 1-based index. Write persistent name in its place.
- Serialize distinct objects into one hook-free VECSXP table in root region.
- Write pass consumes recorded indices without new assignments and preserves names and exact sizes.
- Protected holder roots objects from discovery through table write.
- Nested MIZL headers inherit root table. MIZH/MIZS/foreign writes emit none.
- Append table after all sections. Root locator: header byte 56. Set header flag bit 1 only after complete successful write.
- No hooked objects: no table.

Core owns record geometry and `mizu_mizl_table` validation. Root open validates once in constant time before attributes or elements are exposed. Directory reads and plain-leaf reference resolves skip decode.

Each wrapped root has independent lazy decode context:

- Plain vectors, strings, nested lists: no table decode.
- First persistent name in serialized leaf/attribute blob: one hook-free decode with exact stream consumption.
- Nested views share root cache. Separate wraps share no identities. Failed decode poisons only that wrap.
- Context external pointer protects holder joining original region keeper and decoded table. Identifier walks, mapping discovery, REFHELD marking follow that chain.

Plan-less probes keep cross-span decline detector for unsupported shapes. Interop attribute blobs are not spans and never join the table.

## Tensors (MIZT, tag 34)

### Descriptor and view hooks

`src/tensor_r.c` owns `mizu_tensor`: external pointer over malloc'd record. First member is view-layer release record. Record holds validated geometry and region keeper or owning raw vector in protected field.

Receive calls no tensor package. `mizu_tensor_wrap()` is sole region-backed builder for `mizu_zc_wrap0` and view `element`/`root` hooks. Successful `mizu_shm_view_rw()` must precede counted add, so failure leaks no count.

`src/view.c`/`src/view.h` name no tensor or Arrow type. `tools/test-hooks.sh` checks this. Unknown leaf kinds use `mizu_view_leaf_hooks`, registered by `src/zc.c`.

- Send hooks `check`/`value`/`size`/`write`: shared with Arrow (`arrow.md`).
- Tensor read hooks: `element` for directory tag, `root`/`describe` for region magic. Own all tensor validation.
- Other tag/magic: read hook declines, view layer raises its error.
- `element` gets dispatched tag and entry read once by `mizu_view_mizl_elem_read()`. Refuse peer tag change between operations.
- Hooks unset: both kinds are serialized leaves. Tag 34 is unsupported.

Per-send state `mizu_zc_leaves` (`src/mizu.h`) sits behind plan `embedder` pointer and holds by-value tensor queue and Arrow leaves. Reset preserves pointer. `mizu_zc_layout_size()` clears queue before size pass. `mizu_zc_layout_write()` checks full consumption.

`value` can replace a leaf with ordinary value. Replacement takes ordinary path in both passes. Used by Arrow and converted torch tensors.

### Top-level tensors and torch

`mizu_tensor_stage_r` gates ahead of Arrow: region-backed descriptor → REF. Otherwise MIZT past zero-copy gate. Otherwise 0x14 `'I'` stream.

Torch crosses by value unless `tensor_origin()` recognizes unchanged `mizu_as_torch()` result and substitutes descriptor. Torch exposes no storage offset. Compare `$is_set_to()` with `torch_as_strided()` alias made at conversion. Storage, offset, shape, strides must match.

That REF has home 1. List `value` hook substitutes only for region and descriptor homes both equal to 1. Remote leaf cannot carry another home. Copy uses descriptor home.

Send upcalls: `tensor_meta`, then `tensor_raw` or `tensor_fill` (`R/tensor.R`). Dtype crosses R/C by name through one table.

- Through `TENSOR_RAW_MAX`: `tensor_raw` returns contiguous clone as one whole raw vector. C copies elements at any alignment.
- Clone makes export exact on released torch. `buffer_from_torch_tensor()` reads storage from start and counts bytes in `int`.
- Past limit: `tensor_fill` writes destination. Temporary raw vector prevents unaligned stream position.
- Prefer `torch_*()` over tensor `$` wherever available.

`mizu_as_torch()` ties descriptor and region alias to torch tensor through external-pointer protected field `mizu_tensor_keep`, never an attribute. Torch `$clone()`/`$detach()` copy attributes, so a private clone would pin the region.

### Tensor-containing trees

List-tree tensor is a leaf without serialized form. `mizu_zc_probe` sets `plan->leaf_tree`.

- Flagged same-language tree: layout at any size, regardless of views or churn.
- Lazy ALTREP sibling: serialized leaf in flagged same-language tree. Vetoes any other layout tree.
- Region-backed descriptor: remote leaf only while it has region home.
- Size pass records by-value tensors in `mizu_zc_leaves`. Write pass makes no second metadata upcall.

Arrow flags separately. Without tensor sibling, size gate and churn check apply, then copy tiers. Only their decline forces layout with `leaf_tree` as for tensor.

Foreign tensor tree requires `MIZU_CAP_MIZT`, plus `MIZU_CAP_MIZL_REF` for region-backed leaf. Containing lists allow only names attributes. Otherwise use `'I'` writer.

Foreign tree keeps size gate including tensor bytes unless region-backed. Small tree uses `'I'`: scalars reach Python as scalars, while layout leaf is length-1 array. `ix_names_encodable` makes names-only list attribute blob portable regardless of elements.

### Tensor references and persistence

Tensor REF aux low byte carries descriptor home (`mizu_tensor_home_get`). `mizu_zc_ref_read` stores nonzero home in new descriptor (`mizu_tensor_home_set`). R relay keeps sender type regardless of region home. Home past last value or on non-tensor target: corrupt slot.

`'I'` ref leaf 0x13 and remote leaf lack home field. Tensor takes region home in either. For differing homes, mizu and pymizu copy with descriptor home instead of using those forms.

`mizu_tensor_by_ref()` is sole predicate for layout capability probe, size/write passes, interchange ref gate. Region home 0 differs from every descriptor home except 0 because each reader chooses its type for region home 0.

List-element identifier path (`name[1]`) follows list layout. `mizu_zc_ref_id()`, shared by top-level REF and interchange ref, requires:

- Leaf tensor (`mizu_tensor_is_leaf()`): `MIZU_CAP_MIZL` + `MIZU_CAP_MIZT`.
- Root of own region: `MIZU_CAP_MIZT` only.

Missing bit: copy. `MIZU_CAP_MIZL_REF` does not participate. It covers list-directory remote leaves.

Nested-pairlist tensor crosses like list element because layout walks pairlist as list. Any other route meets `mizu_view_persist_reject`: environments, closures, attributes, pairlist attributes.

Persist hook runs on every output stream. `mizu_persist_check` (`src/bounded.c`) raises `mizu_error_not_portable`, also for Arrow. `mizu_map()` descriptor is such a stream: map returns but does not accept tensors.

## ALTREP inputs

Reject ALTREP unless `mizu_view_altrep_readable` (`view.h`) accepts it.

S4 data-part wrappers qualify only for atomic-vector-backed S4 forwarding to non-ALTREP data1 of the same type and data pointer. Patched R 4.6.1 and R >= 4.7 consolidate shared data part in place on pointer request. Probe takes wrapper pointer first, then rereads data1.

Lazy ALTREPs, compact sequences materialized or not, extptr-data1 foreign views never pass. Tier choice depends on value, not materialization history.

## S4 bit

S4 bit: header offset 32 flags word on MIZH/MIZS/MIZL roots. Bytes [24-31] remain mizu refcount/flags. MIZL vector/string leaves: bit 30 of directory-entry sexptype.

Apply after attributes with `mizu_view_apply_s4`/`Rf_asS4`. `mizu_view_list_wrap` applies internally. `mizu_zc_wrap0` calls it on MIZH/MIZS roots.

## String layout (MIZS) and foreign walks

Same-language MIZS preserves per-element encoding marks. `test-zc.R` pins section bytes exactly.

Foreign writes:

- Bulk-fill CE_UTF8. Zero NA bytes in loop.
- Validity starts all-present with NA bits cleared.
- Store offsets through running pointers.
- Leave inter-section gaps unwritten. Reader access is geometry-keyed.
- Read validated ASCII/UTF-8 as UTF-8. Gate excludes latin1/bytes.
- Foreign reader skips native-mark validation.

`mizu_interop_strings_utf8` (`interop.c`) fuses verdict and probe byte sum behind ALTREP fence, with optional `size_t *bytes`. On R >= 4.5 read ASCII bit first. Pure-ASCII CHARSXP creation clears all marks, so the bit means unmarked native.

Frame string columns gate like top-level vectors. Latin1: translated `'I'` copy. Bytes-marked: send decline. Never walk REF-able view columns.

Attributed MIZS root or generic MIZL string leaf admits exactly `{names}`, `{dim}`, `{dim, dimnames}`. Dimnames list allows exactly `names` for axes. Requires `MIZU_CAP_LABELED_STR` + `MIZU_CAP_ATTRS` + layout bits, independently of numeric `MIZU_CAP_LABELED`.

Named factor: attributes exactly `{names, levels, class}`, `MIZU_IXQ_FACTOR_NAMED` or `MIZU_IXQ_ORDERED_NAMED`. Requires `MIZU_CAP_LABELED_FACTOR` as MIZH root, MIZL leaf, inline, REF. Ordered also requires `MIZU_CAP_ORDERED`. Frame columns never admit names.

Inline `'I'` uses same verdicts and keeps attributed length-1 string vector on `strv`. Every foreign emission, including REF, declines at send without required peer bit. Never copy or drop metadata instead.

REF filter recursively applies shape, string-encoding, dict-key verdicts through MIZL. Remote leaves require `MIZU_CAP_MIZL_REF`. Non-view/S4 leaves fall back to value write. R restore applies attribute blob as-is. Frame-column admission unchanged.

Generic VECSXP with attributes beyond names rejects attributed string child. Invalid frame with labeled string column therefore gets inline send-time decline, not an incompatible frame reader.

### Fused walks and layout plans

Generic foreign tree: `mizu_zc_tree_walk_fx` (`zc.c`) fuses capability verdicts and probe. Verdict precedes sum per leaf.

Frame: one fused column loop records string-leaf body sums pre-order for `mizu_view_layout_size_sums` (`view.h`). Cursor threads through vendored `mizu_view_nested_size`, once per STRSXP leaf. Count mismatch returns 0 for plain size-pass fallback.

Same-language path keeps capped probe plus plain size pass.

`mizu_view_layout_plan` records attribute-blob encoded size/form pre-order, shared-reference indices, root table geometry. `mizu_view_layout_write_plan` consumes in that order. Release builds check per-blob/full consumption. Top-level, nested-task, `mizu_view_create()` writes carry matching plan. Probe-only callers pass NULL.

R >= 4.5 string walks make one `STRING_PTR_RO` call via `mizu_view_str_base`/`mizu_view_str_elt` (`view.h`). ALTREP keeps `STRING_ELT` because data-pointer request can materialize view.

Top-level pairlists use serialize tiers. MIZL coerces LISTSXP to VECSXP, losing S4 pairlist bit. Nested pairlist is coerced: list under MIZL, pairlist on serialize tiers. Preserving MIZL type requires serialized leaf, which copies vectors and refuses tensor/Arrow members because they lack serialized forms.

## Lifetime and stale retains

Core owns cross-process region refcount and process-local `mizu_shm.refs` mapping count. R's once-only release fires at COW materialization/finalization. Lists release only at finalization because extracted element views retain region references.

Consumer mapping: page 0 RW for refcount, tail RO. MIZT: RW. Reading tensor leaf makes entire list-region mapping RW for in-place tensor operations.

Serialized-leaf layout writes can run R code between checkout and `mizu_stage_retain_zc`. `mizu_zc_stage` and interop zero-copy leaf check retain status. Released checkout: raise without publishing. `MIZU_TEST_INTEROP_STALE_RETAIN` forces this.

## Standalone views and keeper chains

View shm external pointer holds one local mapping reference. Finalizer drops it via `mizu_shm_close_heap`. C retaining memory past view takes mapping + region counts while view is reachable. Page 0 must be writable, as on counted view/creator mappings. Release region count only in acquiring process.

Producer `memcpy` host copies hold no reference and never reach counted close.

`mizu_view_create()` producer owns region name only through `view -> shm extptr -> host extptr`. Host finalizer unlinks it.

Reference-emitted view in new region: tag-33 remote leaf, or `Serialized_state` identifier in attribute blob/closure/environment. `mizu_view_emit` conses data1 keeper onto list anchored in new host external pointer's protected slot. Referenced name lives exactly as long as referring producer, recursively.

Arm collector only around write pass. Size pass runs same methods. Save/restore collector across unwinds. Transport never arms it because transport loans are authoritative. Views obtained by name, including remote-leaf elements, do not own their region names.

REFHELD mark list also pins emitted views until next stage. Mori has no emit hook. `mizu_test_view_create` resets list for observable release.

## Re-sending views: REF, remote leaves, and wire hooks

Unwritten top-level view re-sends as zero-payload REF. `mizu_view_written()` is sole test:

- Vector/string with data2: value.
- Detached list: value.
- List data2 before detach is read cache. Reads do not disable REF.

Nested REF-able view in layout tree/frame: remote leaf tag 33. Span is view identifier. Length/attrs_size/validity describe resolved referenced column. `mizu_view_unwrap_remote` (`view.c`) revalidates at resolve.

`mizu_view_nested_write` remote branch writes leaf and marks REFHELD via emit hook. Foreign frames gate per frame on `MIZU_CAP_MIZL_REF` bit 4. Pymizu reads/writes per column. Mizu reads everywhere and writes view elements.

Other nested views use serialize hooks installed at load by `mizu_view_set_wire_hooks`:

- Emit: mark region REFHELD.
- Resolve: counted add inside `R_Unserialize` against process-global consumer-mapping cache.
- Name-keyed LRU: `MIZU_VIEW_CACHE_MAX` slots, one mapping per region, not per reference. Linux `vm.max_map_count` requires deduplication.
- Miss: mizu's `mizu_zc_open` (`mizu_view_set_open_hook`), page 0 RW, tail RO.
- Release record owns no mapping. Subtract through shared cached mapping.

Eviction never unmaps: live view pins cached wrap through keeper chain. Shared-mapping subtraction requires same-cycle GC order. Register mapping wrap before every view over it. Finalizers run reverse registration order.

Foreign mori objects never use these hooks because class identity is per-DLL. They use mori's serialize hooks.

## In-place writes on string and list views

`mizu_view_string_Set_elt`/`mizu_view_list_Set_elt`: unshared assignment writes in place and stays view. Shared NAMED-bumped view duplicates to plain copy first.

R < 4.6 list `[<-` with character subscript copies. `[[<-`, `$<-`, integer/logical `[<-` write in place on all supported versions.

### String writes

First write materializes through writable `Dataptr`, sets data2, releases once, stores into data2. Sort leaves same state.

### List writes

First write fills all cached elements, sets `mizu_view_list` `detached`, stores into data2. Then data2 is value. `Elt` returns slot as-is, including NULL, never region fallback.

Set `detached` only after complete fill. Raised partial fill stays attached and reading the region. Writable `Dataptr` detaches identically, even without write. Release remains finalizer-only because extracted elements read region.

Detached list: `mizu_view_refable()`, `mizu_zc_ref_id()`, list `Serialized_state` decline. Cross by value. Containing tree probe selects serialize tiers.

### Nested writes and identifiers

Testing written root list suffices: nested writes reach root. ALTREP list elements are read-only to R's mutation rules. Nested write copies child, writes copy, stores through root `mizu_view_list_Set_elt`. Never write cached child view in place. Repeated nested writes copy child each time.

Name follows value:

- Value differs from region: no identifier. `mizu_view_shm_name()` returns `R_NilValue`.
- `mizu_view_create()` writes current value to new region, not returning its argument.
- Detached list always differs.
- Materialized vector/string differs only after a write.

Writable pointer cannot distinguish read/write, so cache `MIZU_VIEW_DIVERGED_UNKNOWN`.

Next identifier request calls `mizu_view_diverged()` once: vector `memcmp`, interned CHARSXP pointer comparison for strings. Cache until next writable request. Never compare without identifier. Restoring region value regains identifier.

Post-release comparison is safe: keeper chain still maps region. Transport does not compare. Materialized views still cross by value under `mizu_view_written()`.

Materialized uint64 always differs: doubles differ from region bits. Keeper chain retains region. Unwritten element of written list keeps identifier, so new region references it and copies only changes.

In-place attribute edits are invisible to `mizu_view_written()`. Identifier stays unchanged. Only transport `mizu_view_attrs_match()` distinguishes values.
