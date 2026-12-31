# The binding seam

Scope: R/C boundary, vendoring, callbacks, `.Call`, constants, and child processes. Core contracts: `../libmizu/DESIGN.md`. Update this note with behavior changes.

## Authorities and internal declarations

- `mizu.h`: stable public API, vendored as `src/vendor/libmizu/mizu.h`.
- `mizu_ext.h`: binding-author API, pinned per libmizu minor release, without deprecation guarantees. Vendored as `src/vendor/libmizu/mizu_ext.h`.
- `src/mizu.h`: only `mizu_r_handle`, `mizu_r_*` hooks, and veneer prototypes. `mizu_r_handle` combines core handle, protection chain, zero-copy view cache, and `notify` record pointer. Last protection-chain slot holds notify state environment: channel 3, pool 6.

## Vendored core

`tools/vendor-libmizu.sh` generates `src/vendor/libmizu/` from the pinned ref by default, without substitutions. Never edit it directly. Change upstream and re-vendor.

The vendored files carry no comments, to keep the source tarball small: `tools/strip_c_comments.py` replaces each comment with its newlines, so line numbers match the pinned commit. Read the commented source and the header contracts in `../libmizu`.

All core headers and translation units are vendored except:

- `bytes.c`: upstream C reference binding replaced here.
- `ext.c`: exported FFI half of `mizu_ext.h`, unused because every translation unit carries dual-form inlines.

Package translation units include `mizu_ext.h`, never `internal.h`. Exceptions: vendored core, `view.c`, and `init.c`'s private-constants table. `view.c` needs heap-form regions for embedder-owned regions.

## View layer vendored by mori

Mizu is upstream for `src/view.h`, `src/view.c`, `src/serialize.c`: ALTREP classes, MIZH/MIZS/MIZL layout oracle/writer, exact-size serialize streams. Mori vendors them with its `tools/vendor.sh`.

Reverse substitutions rename `mizu_view_` to `mori_`, map libmizu regions to mori's vendored names, and namespace class names, external-pointer tags, and error prefixes.

Paired `/* mori-vendor: strip begin <key> */` / `/* mori-vendor: strip end <key> */` anchors bracket embedder-only code. Surfaces: hook setters, u64 landing class, attrs interchange parse/match island, exported layout wrappers, remote-leaf directory walk. Also leaf/persistence hooks and plan fields, `mizu_view_release_now`, strict `mizu_view_is_int64`.

Mori deletes exactly those blocks and greps for their symbols. Preserve pairs and keys. Move anchors with code. Add a pair for each new embedder-only surface. Never anchor on unmarked code.

## Core callbacks

`chan_binding()` / `pool_binding()` fill `mizu_binding` at create/attach/join. Core moves opaque `(hdr, payload)` frames, never SEXPs.

- `stage` / `read`: SEXP ↔ framed bytes.
- `exec`: pool task evaluation.
- `check`: `R_CheckUserInterrupt()`.
- `sweep`: drop idle caches.
- `drop`: release pin. `mizu_r_pin()` pushes a cons cell onto the handle's protection-anchored chain at stage. Allocation-free tombstone is finalizer-safe.
- `park`: `NULL` because R has no global lock.
- `flags`: zero. One R thread per session shares submit/collect, keeping `MIZU_BINDING_SPLIT_WAITER` clear. Pymizu sets it for listener-thread collection.

Hooks live in `src/stage_r.c`. Codec ALTREP rejection or allocation can longjmp in `stage`. Core transactional staging/rollback preserves the handle.

## `.Call` veneer

`src/verbs_channel.c` / `src/verbs_pool.c` own argument validation, `mizu_r_handle` external pointer around opaque core handle, and `mizu_status` → sentinel/classed-error mapping. Shared `src/verbs.c` helpers declared in `src/mizu.h`: handle unwrap/fork guard, create/attach/join thread-local raise, power-of-two, suffix, identity-pair validation.

Registration strings are `mizu_*`. Core-name collisions get C `_call` suffix. `MIZU_CALL_ENTRY()` checks registered arity against C prototype at compile time. `R_useDynamicSymbols(dll, FALSE)` and `R_forceSymbols(dll, TRUE)` allow only registered routines as symbol objects.

Normal namespace unload leaves DLL mapped for live-handle finalizers. No `R_unload_mizu()` deliberately. Forced unload requires all native-backed objects finalized and queued native drains run. `dlclose()` is unsafe while those code references survive.

Afterward no package teardown remains. Linux glibc unmap runs core `atexit`, joining listener at `dlclose()`. macOS image stays mapped and surviving handles work. Reload reruns `R_init_mizu()` over same statics. Teardown would stop notify watches and release singletons under them.

## Constants seam

Zero-argument `.Call` `mizu_constants` (`src/init.c`) returns core wire/binding-tier values used by R plus mizu policy/private layouts. `R/constants.R` and `.onLoad` cache list `mizu_consts` and production scalars once. Hot paths use scalars, never fresh `.Call` or list lookups. Native routine bindings stay intact.

`src/tensor_r.c` owns tensor descriptor, staging, torch upcalls. Cached closures use `MIZU_PRIV_FN_TENSOR_*`. `MIZU_R_IDENT` is unnamed integer pair `c(language, capabilities)`.

Mizu-owned rows: `SC_*` codec tags/limits, `NTFY_*` waiter modes, `ARROW_PROV_MAX`, view/interop private limits, `MIZU_R_CAPS`, `MIZU_R_IDENT`, `MIZU_R_GC_BYTES`, `MIZU_NOTIFY_*` / `MIZU_MAP_*` scheduling policy.

`tests/testthat/helper.R` exposes `mizu_consts`, capability/identity/floor helpers, `refheld()`. `test-constants.R` pins full catalogue against independent literals, never seam-derived values.

## Process model

`R/spawn.R` launches children through static `Rscript` runner `inst/scripts/mizu-child.R`. Entry expression and host library paths are hex-encoded argv. Entries: `mizu:::peer_main(suffix)` (channel), `mizu:::worker_main(suffix, slot)` (pool). Handles are process-private and do not survive `fork()`.

## Recovery, notify, and decode contracts

- Only worker pool bindings use `MIZU_BINDING_EXEC_UNWIND`, `mizu_pool_exec_recovery_mark()` / `_sink()` / `_active()` for nonlocal-exit recovery. Follow core outermost-execution and exactly-once sink rules.
- `mizu_pool_submit_batch_abandon_wake()` wakes workers after binding abandons a batch but retains accepted tasks.
- Nested execution catches evaluation/publication failures. Failed publish clears recovery identity and becomes infrastructure error, not second task result.
- Protect task `expr` before decoding `args`.
- `notify_bridge.c`: R-free watch callback on any thread. `notify_r.c`: R records/drains. `R/promise.R`: arm/enroll ordering.
- `mizu_view_data_ro()` returns read-only view pointers.
