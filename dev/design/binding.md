# The binding seam

How the R package sits on the vendored core: design authority, vendoring in both directions, the callback seam, the `.Call` veneer, the constants seam and the process model.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Design authority

The design authority is upstream: `../libmizu/include/mizu.h` (the stable public API contract — vendored verbatim as `src/vendor/libmizu/mizu.h`),
`../libmizu/include/mizu_ext.h` (the binding-author tier — version-pinned per libmizu minor release, may change without deprecation; vendored as `src/vendor/libmizu/mizu_ext.h`),
and `../libmizu/DESIGN.md` (the invariants the implementation maintains: wire format, parker protocol, payload tiers, binding seam, retain table, zero-copy, crash atomicity, pool mechanics).
`src/mizu.h` is the R-internal header: R-coupled declarations only — the `mizu_r_handle` per-handle context (core handle + prot chain + zc view cache + the `notify` record pointer;
the prot chains carry a notify state env in their last slot, channel [3] / pool [6]), the `mizu_r_*` binding hooks, the veneer prototypes.

## Vendored core

One vendor layer, generated — **never edit by hand**; changes go upstream and land here by re-running the script (default: the pinned ref):

- `src/vendor/libmizu/` — the whole core (mizu.h + mizu_ext.h + mizu_attr.h + internal.h + all TUs except `bytes.c` — upstream's C reference binding, which this binding replaces — and `ext.c`:
  the exported FFI half of mizu_ext.h, whose dual-form inlines every TU here carries — nothing references either's symbols), zero substitutions (`tools/vendor-libmizu.sh`;
  the namespaces coincide by design).
  The package's own TUs compile against `mizu_ext.h` — never `internal.h`, which only the vendored core TUs, `view.c`,
  and `init.c`'s explicitly opted-in private-constants table include (`view.c` manages embedder-owned regions through the heap-form region API).

## View layer (mizu is upstream for mori)

The flow reverses for the view layer: `src/view.h`, `src/view.c`, `src/serialize.c` (the ALTREP consumer classes, the MIZH/MIZS/MIZL layout oracle/writer,
the exact-size serialize streams) are first-class sources — mizu is their upstream, and mori vendors them from this repo (`tools/vendor.sh` there),
applying the reverse substitution set (`mizu_view_` → `mori_`, the libmizu region names → mori's vendored names, and the class names / extptr tags / error prefix onto mori's namespace).
The embedder-only stretches mori strips after substitution (the hook setters, the u64 landing class, the attrs interchange parse/match island, the exported layout wrappers,
the remote-leaf directory walk, the leaf and persistence-check hooks with the plan fields behind them, `mizu_view_release_now`,
the strict `mizu_view_is_int64`) are bracketed by paired `/* mori-vendor: strip begin <key> */` / `/* mori-vendor: strip end <key> */` comments:
mori's script deletes exactly those blocks and greps the result for their symbols.
These markers are load-bearing vendoring anchors — keep them paired, keep the key spellings, move them with their code, and give any new embedder-only surface its own pair;
never let mori anchor on code lines (code moves under an anchor, markers move with it).

## The seam

The seam: the core moves opaque `(hdr, payload)` frames and never sees a SEXP.
The binding registers callbacks per handle at create/attach/join (`chan_binding()` / `pool_binding()` fill a `mizu_binding`): `stage`/`read` (SEXP ↔ framed bytes), `exec` (pool task eval),
`check` (interrupt poll — wraps `R_CheckUserInterrupt()`), `sweep` (idle cache drop), `drop` (pin release — the pin is a cons cell pushed on the handle's prot-anchored chain at stage,
tombstoned in the hook: no allocation, finalizer-safe), `park` NULL (R has no global lock), and `flags` zero — R is one thread per session,
so the submitter's submit and collect halves share it and `MIZU_BINDING_SPLIT_WAITER` (pymizu sets it: its executor collects on the listener thread) stays clear.
Staging is transactional: the core mutates no shared state before `stage` returns, so a mid-stage raise (the codec's ALTREP rejection, an allocation longjmp) leaves the handle consistent.
The `mizu_r_*` hook implementations live in `src/stage_r.c`.

## The `.Call` veneer

The `.Call` veneer (`src/verbs_channel.c`, `src/verbs_pool.c`) keeps arg validation, the extptr handle (`mizu_r_handle` wrapping the opaque core handle),
and the `mizu_status` → sentinel / classed-error mapping.
The helpers both files need — the handle unwrap and fork guard, the create/attach/join thread-local raise, pow2, the suffix and identity-pair validations — live once in `src/verbs.c`,
declared in `src/mizu.h`.
Registration strings are plain `mizu_*`; where a core verb already owns the name, the C function carries a `_call` suffix (`{"mizu_channel_create", &mizu_channel_create_call, ...}`).
Every row goes through `MIZU_CALL_ENTRY()`, which checks the registered arity against the C prototype at compile time.
Dynamic symbol lookup is off and symbols are forced (`R_useDynamicSymbols(dll, FALSE)`, `R_forceSymbols(dll, TRUE)`): R resolves registered routines only, and only as symbol objects.
Normal namespace unloading leaves the DLL mapped for live-handle finalizers, and there is deliberately no `R_unload_mizu()`.
A forced DLL unload requires every native-backed object to be finalized and every queued native drain to have run; nothing can make `dlclose()` safe while those code references survive.
Once they are gone there is nothing left for the package to tear down: where the image really unmaps (Linux glibc) the core's own `atexit` registration joins the listener thread at `dlclose()`.
Where it stays mapped (macOS) surviving handles keep working across the unload and a reload re-runs `R_init_mizu()` over the same statics, so a teardown would stop their notify watches and release the singletons under them.

## Constants seam

The canonical constants seam is the internal zero-arg `.Call` entry `mizu_constants` (`src/init.c`):
a named list of the core wire/binding-tier values used by R plus mizu-owned policy and private-layout values.
`src/tensor_r.c` is the tensor binding (descriptor, stage, torch upcalls); its cached closures ride the `MIZU_PRIV_FN_TENSOR_*` slots.
`MIZU_R_IDENT` is the unnamed integer pair `c(language, capabilities)`.
The wholly mizu-owned catalogue rows are the `SC_*` codec tags/limits, `NTFY_*` waiter modes, `ARROW_PROV_MAX`, the view/interop private limits, `MIZU_R_CAPS` / `MIZU_R_IDENT` / `MIZU_R_GC_BYTES`,
and the `MIZU_NOTIFY_*` / `MIZU_MAP_*` scheduling policy.
`R/constants.R` and `.onLoad` cache the list as `mizu_consts` and the production scalars once; the native routine binding stays intact, and production hot paths use the scalars,
never fresh `.Call` or named-list lookups.
`tests/testthat/helper.R` exposes `mizu_consts` to tests, with capability/identity, floor, and `refheld()` helpers; `test-constants.R` pins the complete catalogue against independent literal values,
not values derived through the seam.

## Process model

Process model: children are spawned through a static `Rscript` runner (`R/spawn.R`, `inst/scripts/mizu-child.R`); the entry expression and host library paths cross hex-encoded in argv.
Entry points: `mizu:::peer_main(suffix)` (channel peer) and `mizu:::worker_main(suffix, slot)` (pool worker).
Handles are process-private and do not survive `fork()`.

## Recovery, notify and staging notes

Only worker pool bindings use `MIZU_BINDING_EXEC_UNWIND` and `mizu_pool_exec_recovery_mark()` / `_sink()` / `_active()` for nonlocal-exit recovery.
`mizu_pool_submit_batch_abandon_wake()` wakes workers after a binding abandons a batch but keeps its accepted tasks.
Nested execution catches evaluation and result-publication failures.
A failed publish clears recovery identity and becomes an infrastructure error, not a second task result.
`mizu_stage_spill_get_zc()` checks out SHM_VEC regions and clears their reserved bands.
Staged view writers skip this clear, while direct writers keep the clearing contract.
Task decoding protects `expr` before decoding `args`.
`notify_bridge.c` is the R-free watch callback for any thread, `notify_r.c` owns R records and drains, and `R/promise.R` centralizes arm/enroll ordering.
`mizu_view_data_ro()` returns read-only view pointers.
