# NA

## This package

mizu is an R package for lock-free shared-memory IPC between R processes
on one machine: an SPSC channel (`R/channel.R`) and a work-stealing task
pool (`R/pool.R`) over POSIX shm / Win32 file mappings. The transport,
region layer, and wire formats are the vendored **libmizu** core
(`src/vendor/libmizu/`) — a standalone, language-agnostic C11 library in
its own upstream repo; this package is its R binding: a `.Call` veneer
(`src/verbs_channel.c`, `src/verbs_pool.c`, their shared helpers in
`src/verbs.c`), the SEXP staging/eval hooks (`src/stage_r.c`), and the
R-only subsystems (the compact codec,
[`mizu_map()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map.md),
the ALTREP view layer, the Arrow frame paths — `R/arrow.R`,
`src/arrow.c` + `src/arrow.h`: Arrow data stages straight off the Arrow
buffers via the core’s frame writer, and
[`mizu_as_arrow()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_arrow.md)
converts a received frame back to Arrow, zero-copy per borrowable column
— and the event-driven surface: `src/notify_r.c` bridging the core’s
notify endpoints to later’s `execLaterNative2`, with `R/promise.R`’s
promises/handlers on top). The Python binding is **pymizu** (sibling
repo `../pymizu`, normally added alongside this workspace for cross-repo
work). 64-bit only; Linux needs kernel \>= 5.3 (`pidfd_open`, no
fallback).

### Commands

``` sh
R CMD INSTALL .                       # build + install
Rscript -e 'devtools::build_readme()' # regenerate README.md from README.Rmd — edit the .Rmd, never README.md directly
Rscript dev/vignettes/precompile.R    # regenerate vignettes/{name}.qmd from dev/vignettes/_{name}.qmd — edit the _-prefixed source, never vignettes/ directly
bash tools/vendor-libmizu.sh            # re-vendor src/vendor/libmizu/ (the core)
python3 tools/verify_vendor_libmizu.py  # verify every vendored source/fixture digest, any CWD
python3 tools/check_makevars.py           # check Makevars header/object consistency
MIZU_DEBUG=1 bash tools/test-hooks.sh    # vendor tests + clean-copy debug/hook suite + release proof
```

``` r

# Executing code
devtools::load_all()

# Tests
devtools::test() # all tests
devtools::test(filter = "^{name}") # tests for files starting with {name}
devtools::test_active_file("R/{name}.R") # tests for R/{name}.R
devtools::test_active_file("R/{name}.R", desc = 'blah') # single test with exact description "blah" (no regexp)

# Test coverage
devtools::test_coverage() # all files
devtools::test_coverage_active_file("R/{name}.R") # coverage for R/{name}.R

# Documentation
devtools::document() # redocument package

# Run complete R CMD check
devtools::check()
```

`tools/test_vendor_libmizu.py` tests the vendor script’s local-ref /
dirty-tree gates and the verifier’s modified / missing / unrecorded-file
detection. `tools/verify_vendor_libmizu.py` checks every source, header
and interop fixture against `VENDOR` from the repository root without
regenerating it or needing a sibling checkout. The fixture set is
`cases.txt`, `corpus.txt`, the hand-authored per-binding read-gate table
`attribute-shapes.txt`, the hand-authored literal `layout.txt`, and the
independent binding-policy `policy-parity.txt`; all five ride the same
content-sensitive dirty-tree provenance as the core.
`tools/test-hooks.sh` copies the tree, builds with
`MIZU_DEBUG=1 MIZU_TEST_HOOKS=1` into a separate library, runs the full
suite and the allocation controls, then explicitly undefines both for a
release rebuild. It positively checks debug/hook symbols and rejects
`mizu_test_*`, `mizu_pool_stop_test_hook`, `mizu_arrow_rows` and
assertion helpers from release while requiring production
`mizu_arrow_write`. The guarded seams cover notify unwind / endpoint
failures and state, direct task decoding and allocation counts, empty
paths, byte-reservation failure/overflow and writer short/longjmp,
read-header mutation, nested outcome cancellation, and keeper-reserve
failure.
[`mizu_pool_dump()`](https://shikokuchuo.net/mizu/dev/reference/mizu_pool_dump.md)’s
per-task `waiter` word is the stale-announce oracle. Ordinary release
installs define neither `MIZU_DEBUG` nor `MIZU_TEST_HOOKS`;
`src/mizu_assert.h` provides the pure-C `MIZU_R_ASSERT` (abort with
file/line under debug, no condition evaluation otherwise), safe for
listener and unwind paths.

Cross-process tests spawn fresh `Rscript` children that
[`library(mizu)`](https://shikokuchuo.net/mizu/) from the *installed*
library. Under a bare `load_all()` they skip via
`skip_if_no_child_mizu()`; with a stale installed copy the children run
different code than the test process. **After changing `src/` or `R/`,
run `R CMD INSTALL .` before the test suite.**

All files are air-formatted — the IDE formats on save; accept its
\>80-col rewraps in test files you touch, don’t fight them.

The vignettes are pre-computed (mirai-style, but quarto instead of
litedown): `precompile.R` renders each `dev/vignettes/_{name}.qmd` to
static markdown as `vignettes/{name}.qmd` (engine `quarto::html`; no
chunks execute at build time, but the quarto CLI must be present).
Re-run it after editing a `_`-prefixed source; it needs the installed
package (it spawns children) plus bench/mirai/ggplot2 for the benchmark
chunks. The set splits along pymizu’s docs page boundaries (decided
2026-10): `mizu` (slim overview hub linking the rest), `channels`,
`pools`, `map`, `interop`, `benchmarks`, `operations`; keep the
`_pkgdown.yml` `articles:` grouping in sync when adding one (each
section needs a `navbar:` field — without one on any section, pkgdown
renders the navbar “Articles” entry as a flat link instead of a
dropdown).

### Architecture

Only worker pool bindings use `MIZU_BINDING_EXEC_UNWIND` and
`mizu_pool_exec_recovery_mark()` / `_sink()` / `_active()` for
nonlocal-exit recovery. `mizu_pool_submit_batch_abandon_wake()` wakes
workers after a binding abandons a batch but keeps its accepted tasks.
Nested execution catches evaluation and result-publication failures. A
failed publish clears recovery identity and becomes an infrastructure
error, not a second task result. `mizu_stage_spill_get_zc()` checks out
SHM_VEC regions and clears their reserved bands. Staged view writers
skip this clear, while direct writers keep the clearing contract. Task
decoding protects `expr` before decoding `args`. `notify_bridge.c` is
the R-free watch callback for any thread, `notify_r.c` owns R records
and drains, and `R/promise.R` centralizes arm/enroll ordering.
`mizu_view_data_ro()` returns read-only view pointers.

The design authority is upstream: `libmizu/include/mizu.h` (the stable
public API contract — vendored verbatim as `src/vendor/libmizu/mizu.h`),
`libmizu/include/mizu_ext.h` (the binding-author tier — version-pinned
per libmizu minor release, may change without deprecation; vendored as
`src/vendor/libmizu/mizu_ext.h`), and `libmizu/DESIGN.md` (the
invariants the implementation maintains: wire format, parker protocol,
payload tiers, binding seam, retain table, zero-copy, crash atomicity,
pool mechanics). `src/mizu.h` is the R-internal header: R-coupled
declarations only — the `mizu_r_handle` per-handle context (core
handle + prot chain + zc view cache + the `notify` record pointer; the
prot chains carry a notify state env in their last slot, channel \[3\] /
pool \[6\]), the `mizu_r_*` binding hooks, the veneer prototypes.

One vendor layer, generated — **never edit by hand**; changes go
upstream and land here by re-running the script (default: the pinned
ref):

- `src/vendor/libmizu/` — the whole core (mizu.h + mizu_ext.h +
  mizu_attr.h + internal.h + all TUs except `bytes.c` — upstream’s C
  reference binding, which this binding replaces — and `ext.c`: the
  exported FFI half of mizu_ext.h, whose dual-form inlines every TU here
  carries — nothing references either’s symbols), zero substitutions
  (`tools/vendor-libmizu.sh`; the namespaces coincide by design). The
  package’s own TUs compile against `mizu_ext.h` — never `internal.h`,
  which only the vendored core TUs, `view.c`, and `init.c`’s explicitly
  opted-in private-constants table include (`view.c` manages
  embedder-owned regions through the heap-form region API).

The flow reverses for the view layer: `src/view.h`, `src/view.c`,
`src/serialize.c` (the ALTREP consumer classes, the MIZH/MIZS/MIZL
layout oracle/writer, the exact-size serialize streams) are first-class
sources — mizu is their upstream, and mori vendors them from this repo
(`tools/vendor.sh` there), applying the reverse substitution set
(`mizu_view_` → `mori_`, the libmizu region names → mori’s vendored
names, and the class names / extptr tags / error prefix onto mori’s
namespace). The embedder-only stretches mori strips after substitution
(the hook setters, the u64 landing class, the attrs interchange
parse/match island, the exported layout wrappers, the remote-leaf
directory walk, `mizu_view_release_now`, `mizu_view_altrep_fini`, the
strict `mizu_view_is_int64`) are bracketed by paired
`/* mori-vendor: strip begin <key> */` /
`/* mori-vendor: strip end <key> */` comments: mori’s script deletes
exactly those blocks and greps the result for their symbols. These
markers are load-bearing vendoring anchors — keep them paired, keep the
key spellings, move them with their code, and give any new embedder-only
surface its own pair; never let mori anchor on code lines (code moves
under an anchor, markers move with it).

Arrow data is its own path, not the value tiers: the vendored core’s
`arrow.c` writes the Arrow C Data Interface → MIZL frame (shared with
pymizu as the byte-identity proof). The send gate lives on both stage
hooks (`mizu_r_stage_channel` and, same-language only,
`mizu_r_stage_pool` — the §4.2 foreign result policy stays
byte-identical; on the pool it serves task results, a submitted table
being always nested): `mizu_arrow_check` (two TYPEOF compares ahead of
any `inherits`) routes to `mizu_arrow_stage_r`, which pulls the ABI
structs through nanoarrow (`src/arrow.c`‘s `mizu_arrow_pull`: the
`as_nanoarrow_array_stream(x)` export at R level, then the schema probe
and every batch pull in C off the stream extptr; a stream is fully
materialized at send) and size-pre-gates: past the gate it calls the
core’s `mizu_arrow_stage`, at or under it one ’I’ stream is written
straight off the Arrow buffers (the core’s capacity-taking
`mizu_arrow_write_ix`: NULL sizing ignores capacity, each write gets the
reservation’s exact `n`, and an insufficient capacity or count mismatch
declines before publication) over the INLINE / arena / SHM_RAW tiers,
aux keeperless — no convert back, no serialize pass, the same-language
read paths dispatching the 0x49 first byte to the interop reader
(`mizu_stream_read`, as they always did the foreign form). Declines
convert the held batches to a value and re-enter through the caller’s
own stage hook. Between the open and a region stage sits the provenance
pass (`arrow_prov_match`, top-level sends only, peers with
`MIZU_CAP_MIZL_REF`, outside churn; the top-level open is the core’s
lazy one — `mizu_arrow_open_lazy`, then the pass wherever the O(1)
`mizu_arrow_size_floor` already clears the gate, then
`mizu_arrow_validate` — so a matched string column skips its O(rows)
offsets walk, and a frame under the floor matches after the exact size):
every live
[`mizu_as_arrow()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_arrow.md)
export with a depth-1, non-S4, blob-free MIZL leaf column (the u64
marker excepted) sits in a process-global registry of the export holders
themselves (capped at 256, an `atomic_flag` spinlock since the holder’s
last release runs on any thread, unregistered ahead of the unmap, reset
in a `pthread_atfork` child handler), and an outgoing column whose
batches tile one record — the recorded buffer pointers, validity
included, offsets contiguous from 0, lengths summing to the recorded
length; format-keyed, a dictionary excluded, a region-range prefilter
ahead of any compare — registers with the core’s `mizu_arrow_remote` and
crosses as a remote leaf (a recorded uint64 column additionally needs
`MIZU_CAP_MIZL_U64V`). A frame with any remote leaf is no longer
self-contained: the stage keeps the pulled batches (they own the matched
buffers, hence the export’s loan) and pins the pulled-state extptr
through `mizu_r_pin` until the consumer is done. The nested `SC_FRAME`
leaf never matches (`mizu_arrow_stage_held` is called without the pass).
The hook passes the caps word as a parameter — the channel
`rh->peer_caps`, the pool this build’s `MIZU_R_CAPS` (pymizu’s
precedent: a task frame is same-language by construction) — and the
pulled state rides an extptr finalizer on both paths (the bails’ R calls
run while batches are C-owned, so the finalizer is the longjmp backstop;
the core borrows the ArrowArray structs and the batch-pointer array
until close, so no `R_alloc` accumulates in the worker’s lifetime
`.Call`). The R-side namespace and helper lookups are cached on first
use (`arrow_ns()`). A nested ArrowTabular (a list element, a task
argument, the spliced task expression) instead rides one of the codec’s
Arrow leaves (`SC_FRAME` for a staged region or the self-contained
`SC_IX` stream; below). Conversion warnings fire after the write half;
at a pool publish they fire on the worker and are invisible to the
submitter (a documented limit). The receive is
[`mizu_as_arrow()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_arrow.md),
taking a data frame (a struct stream) or a bare atomic vector (a
one-array stream; names / dim / dimnames dropped, so a matrix exports
flat `n * m` column-major — pymizu’s `_MapOutView` form): one fused
decide-and-fill `.Call` (`mizu_arrow_export(cols, arrays, bare)` — R
pre-allocates the schema-less arrays, so the located geometry never
leaves C; `bare` relaxes the attribute gate, split across the seam: R
admits the attribute names in `arrow_bare_attrs`, C reads only the
class; the data-frame mode keeps the strict one) where every
region-backed column locates uniformly through its own view identifier —
a bare root dispatches on the magic (`mizu_mizh_check` /
`mizu_mizs_check`), a path reads the terminal directory entry through
the view layer’s `mizu_view_path_entry`, and the region mapping rides
the `mizu_view_chain_shm` accessor (no fresh open at the decision); the
materialization and attribute gates and the MIZS encoding gate run at
the decision. The kinds: 0 the nanoarrow copy (`arrow_copy()` in
`R/arrow.R`, shared by columns and the bare form — an unclassed
character vector converts as `large_string`, the type a string view
borrows as), the borrows 1 double / 2 int32 / 3 int64 / 4 string / 5
uint64 / 6 raw (uint8, no sentinel scan), and 7 the holder-owned double
copy: nanoarrow exports every `NaN` as a null, so any
attribute-gate-passing double that does not borrow (plain, materialized,
R’s wrapper ALTREP around a named view, a column whose region acquire
failed) is memcpy’d off its read-only data pointer — resolved at the
decision, the only phase that may allocate or raise — with the bitmap
from `mizu_na_build`, one null rule on both paths (a double *matrix*
held as a data-frame column still goes through nanoarrow). A
`.collect = "view"` map output has no identifier (an `MIZM` region has
no refcount word and no layout): it locates through its keeper
(`mizu_view_keeper` → `mizu_map_view_locate` in map.c, total, guarded on
the area’s wire type, length and address), borrows through an uncounted
mapping (`MIZU_OPEN_VIEW_NOCOUNT`, the holder’s per-region `nocount`
flag skipping the unref) that alone keeps the pages alive past the
owner’s unlink, records `ref_leaf = -1` so it never matches as a remote
leaf, and memoizes a clean sentinel scan on the map handle (`out_clean`
— the area is immutable from the view collect on). A named map output
reaches the export as a view only in the bare form
([`data.frame()`](https://rdrr.io/r/base/data.frame.html) wraps it). One
holder per call owns a fresh mapping + counted loan per distinct region
with an R-free idempotent release (pymizu’s `frame_export` mirrored).
Two traps: `nanoarrow_array_modify()` returns a modified copy and
rebuilds the parent’s schema unnamed — re-associate the named struct
schema before `basic_array_stream()` or the parent re-converts (broken
for C-provided columns); and the int64 gate for views is
`mizu_view_is_int64_any` (the strict `mizu_view_is_int64` rejects
ALTREP). A dead producer unlinks the region name: that region’s acquire
fails and only its own columns degrade to the copy path, values read off
the surviving consumer mappings.

The canonical constants seam is the internal zero-arg `.Call` entry
`mizu_constants` (`src/init.c`): a named list of the core
wire/binding-tier values used by R plus mizu-owned policy and
private-layout values. `MIZU_R_IDENT` is the unnamed integer pair
`c(language, capabilities)`. The wholly mizu-owned catalogue rows are
the `SC_*` codec tags/limits, `NTFY_*` waiter modes, `ARROW_PROV_MAX`,
the view/interop private limits, `MIZU_R_CAPS` / `MIZU_R_IDENT` /
`MIZU_R_GC_BYTES`, and the `MIZU_NOTIFY_*` / `MIZU_MAP_*` scheduling
policy. `R/constants.R` and `.onLoad` cache the list as `mizu_consts`
and the production scalars once; the native routine binding stays
intact, and production hot paths use the scalars, never fresh `.Call` or
named-list lookups. `tests/testthat/helper.R` exposes `mizu_consts` to
tests, with capability/identity, floor, and `refheld()` helpers;
`test-constants.R` pins the complete catalogue against independent
literal values, not values derived through the seam.

The seam: the core moves opaque `(hdr, payload)` frames and never sees a
SEXP. The binding registers callbacks per handle at create/attach/join
(`chan_binding()` / `pool_binding()` fill a `mizu_binding`):
`stage`/`read` (SEXP ↔︎ framed bytes), `exec` (pool task eval), `check`
(interrupt poll — wraps `R_CheckUserInterrupt()`), `sweep` (idle cache
drop), `drop` (pin release — the pin is a cons cell pushed on the
handle’s prot-anchored chain at stage, tombstoned in the hook: no
allocation, finalizer-safe), `park` NULL (R has no global lock), and
`flags` zero — R is one thread per session, so the submitter’s submit
and collect halves share it and `MIZU_BINDING_SPLIT_WAITER` (pymizu sets
it: its executor collects on the listener thread) stays clear. Staging
is transactional: the core mutates no shared state before `stage`
returns, so a mid-stage raise (the codec’s ALTREP rejection, an
allocation longjmp) leaves the handle consistent. The `mizu_r_*` hook
implementations live in `src/stage_r.c`.

The `.Call` veneer (`src/verbs_channel.c`, `src/verbs_pool.c`) keeps arg
validation, the extptr handle (`mizu_r_handle` wrapping the opaque core
handle), and the `mizu_status` → sentinel / classed-error mapping. The
helpers both files need — the handle unwrap and fork guard, the
create/attach/join thread-local raise, pow2, the suffix and
identity-pair validations — live once in `src/verbs.c`, declared in
`src/mizu.h`. Registration strings are plain `mizu_*`; where a core verb
already owns the name, the C function carries a `_call` suffix
(`{"mizu_channel_create", &mizu_channel_create_call, ...}`).

Cross-cutting invariants (shared by channel and pool):

- **Sentinels, not errors**: terminal states (ring full, timeout,
  orderly close, peer death) return class-tagged sentinels inheriting
  `"mizu_sentinel"` (`mizu_full`, `mizu_timeout`, `mizu_closed`,
  `mizu_peer_gone`) so hot loops stay branch-cheap.
  [`mizu_is_sentinel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_is_sentinel.md)
  is an identity test against the four interned singletons — a class
  test alone can’t distinguish a genuine sentinel from a forwarded
  look-alike payload. The complement is the classed-error hierarchy
  (`R/conditions.R`, `src/condition.c`): constructors and
  [`mizu_submit()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
  raise `mizu_error_*` subclasses with structured fields on failure. The
  split follows the shape of the call — the hot verbs that move payloads
  and wait with a bound
  (`mizu_send`/`mizu_recv`/`mizu_collect`/`mizu_map`) return sentinels
  for transport states; a raised condition means stop and deal with it.
  Misuse stays a plain error. The async surface’s rejections cross the
  same states as classed *errors* (`cond_closed()` / `cond_peer_gone()`
  / `cond_timeout()` in `R/conditions.R`): the class names match the
  sentinels’, so `inherits(x, "mizu_closed")` works on either form.
- **Liveness lock is the death verdict**: a kernel-released exclusive
  flock/LockFileEx held for the process lifetime (core-side:
  `vendor/libmizu/liveness.c`; the R-side `src/liveness.c` keeps only
  the `*_call` wrappers), fd-scoped so PID reuse can’t fake “alive”.
  Per-platform death listeners (`wait_linux.c` pidfd+epoll,
  `wait_macos.c` dispatch sources, `wait_win32.c` thread-pool waits —
  all core-side) are *wake triggers only* — the lock probe decides.
- **Parker protocol**: one epoch word per waiting entity (core-side
  `parker.c` + platform waiters: futex / `__ulock` / `WaitOnAddress` +
  named events). Every park site follows snapshot → announce → re-check
  → sleep-bounded; this handshake is the sole guarantee against lost
  wakeups — there is no watchdog behind it.
- **Payload framing tiers** (`src/payload.c`, `src/stage_r.c` — the tier
  dispatch is the R binding’s `stage` hook; the mechanics are
  core-side): 16-byte `mizu_slot_hdr` then bytes. `NIL` (`R_NilValue`
  immediate in the header — no bytes move), `STR1` (a length-1 string:
  CHARSXP bytes in the payload, cetype in aux — no serialize), `RAWVEC`
  (attribute-free — or class-only integer64 — non-ALTREP atomic vectors,
  serialization-free), `RAWSPILL` (the same vectors past the inline
  budget as bare bytes — a channel arena chunk (offset in the payload)
  or a pool spill region (name in the payload, length in aux \>\> 8); no
  serialize, no parse; retained like SHM_RAW minus the payload pin). The
  raw-tier reservation itself — the RAWVEC / arena-RAWSPILL /
  region-RAWSPILL / flat-SHM_VEC decision tree — is core-owned
  (`mizu_stage_raw`, vendored `stage_raw.c`; the inline RAWVEC stamp is
  the mizu_ext.h dual-form fast path): the channel claims the arena
  ahead of SHM_VEC up to `MIZU_ZC_FLOOR_RAW` (256 KiB — the arena copy
  has no region machinery to amortize) and at any size under churn (the
  arena is churn-immune), the pool only below `MIZU_ZC_FLOOR` (its raw
  spill is a region too, so the view’s no-copy receive wins from 32
  KiB); a declined reservation (arena full below the gate, churn, region
  failure) degrades to the serialized tiers, `INLINE` (complete
  serialized stream), `ARENA` (channel-only spill arena), `SHM_RAW` (a
  serialized stream in a spill region — the consumer copies out before
  its done signal, so surrender to the producer’s free list is
  deterministic). The serialized byte-stream reservation is likewise
  core-owned (`mizu_stage_bytes`, vendored `stage_bytes.c`; the INLINE
  stamp is the `mizu_ext.h` dual-form fast path): exact `n` on INLINE /
  channel arena / SHM_RAW (INLINE aux 0, arena offset aux, SHM_RAW
  exact-length aux), the pre-spill reap and ordinary SPILL retain, with
  hdr/payload untouched on failure. The binding writes against exact
  capacity and verifies the exact count; keeperless is applied only
  after a complete self-contained INLINE write, REF-bearing pins stay
  binding-side, and a short write or R longjmp publishes nothing,
  leaving the checkout for the next operation’s rollback. The three
  serialize tiers carry the compact codec (`src/codec.c`) ahead of
  R_Serialize: a self-describing framing (first byte `MIZU_CODEC_MAGIC`
  where an R stream carries ‘B’, so readers dispatch on it and the slot
  header is untouched) for NULL, symbols, atomic vectors (attributes
  included), strings, list/vector trees, calls, closures, S4 objects
  (slots ride the attribute pairs, the S4 bit a tag flag or the S4SXP
  node), and primitives as values (by name — a resolve flag on the
  symbol framing, reverse-looked-up against base on write) —
  R_Serialize’s per-call VECSXP(1099) ref hash table (and
  R_Unserialize’s read table) is the fixed cost it removes. The writer
  rejects ALTREP anywhere in the graph, so a codec stream carries no
  view identifier and pins no retain entry (`mizu_keeperless`, core-side
  — the collect-side keeperless-wake gate keys on it) — the exceptions
  are a data.frame’s automatic row.names (R \>= 4.6’s expanded ALTREP
  1:n writes the compact `c(NA, -n)` the reader’s `Rf_setAttrib`
  restores) and an `SC_FRAME` leaf: its stream stamps `aux = 0`, the
  checkout’s retain riding the retain table. `SC_IX` (0x29) instead
  carries a complete self-contained ‘I’ stream and no region reference.
  A nested ArrowTabular crosses as an `SC_FRAME` or `SC_IX` leaf
  (`mizu_frame_tier`, called from the two same-language codec sites once
  the plain pass declines — the channel’s and pool’s foreign branches
  return first): the `SC_FRAME` tag (0x28 = `SC_HASTAG | SC_VEC`,
  unwritable by the plain writer, loud-rejected by a stale reader’s flag
  validation), a u8 name length, the staged region’s name — at most one
  per payload, its stream always INLINE (the core’s single-checkout
  rule), sized at `MIZU_IX_ZC_RESERVE`. The record walk proves the tree
  in-subset before any pull (a RecordBatchReader is consumed by pulling,
  and duplicate occurrences of one table dedupe to one candidate);
  first-past-the-gate selection stages the `SC_FRAME` region ahead of
  any stream byte; every other frameable table crosses as a pre-encoded
  `SC_IX` leaf, while a table the core cannot open converts to its value
  (the conversion bail materializes nanoarrow’s lazy top-level columns —
  the plain codec’s framing beats R_Serialize below the gate — while a
  list column’s lazy elements still emit through `*_GET_REGION` in the
  write walk, never expanded on the sender; no path emits a partial
  stream); the resolve is `mizu_view_resolve_id` off `scr_body`, no new
  view export. A nested table in a zc-eligible tree (a sibling leaf past
  the zc floor) is claimed by `mizu_zc_eligible` ahead of the codec and
  still rides a serialized layout leaf. Closures cross with the
  environment by reference (global/base/empty by kind byte, a package
  namespace by name — base’s `..getNamespace` on read: R_Unserialize’s
  own discipline, so a namespace that will not load substitutes
  `.GlobalEnv`, it does not fail), attributes trailing formals/body so
  the reader constructs with `R_mkClosure` first; keep.source srcrefs
  are dropped on write via a stripped copy (`mizu_strip_srcref()` for
  closures, `mizu_strip_lang()` for language trees, both in map.c — the
  srcfile cannot cross processes; identical()‘s ignore.srcref
  discipline). Environments, ALTREP, closures over local environments,
  bytecode bodies, language nodes with non-srcref attributes, and
  over-deep graphs fall back to R_Serialize. The gp/LEVELS word is not
  carried (identical() never compares it); attributes travel as (name,
  value) pairs via `R_getAttributes`/`Rf_setAttrib`, class last through
  `Rf_classgets`. `SHM_VEC` (a spill region holding a view-layout object
  — atomic vector, string vector, or list tree — wrapped ALTREP at
  receive: no copy, no parse), `REF` (the `/mizu_` identifier of an
  object already in shm, resolved to a view). int64 is a native wire
  type (`MIZU_TYPE_INT64` = 32, outside SEXPTYPE space; bit64’s exact
  REALSXP + `class = "integer64"` layout, constructed without bit64 —
  bit64 stays in Suggests): class-only integer64 stages on the raw tiers
  and SHM_VEC, `mizu_raw_type()` is the single per-stage raw gate
  (`mizu_raw_eligible`’s double probe is gone), and `mizu_wire_alloc()`
  owns wire-type → SEXP allocation at receive, re-applying the class. NA
  is INT64_MIN both directions (a documented sentinel — no per-element
  scan). Attributed (names/dim) integer64 keeps the codec tier.
  `bounded.c` does a single-pass serialize that flips to count-only on
  overflow, so tier choice needs no second pass. Payload lifetime is
  explicit: a per-handle retain table in the core (region pointer +
  kind + an opaque pin — for R, a cons cell on the handle’s
  prot-anchored pin chain via `mizu_r_pin()` at stage: O(1) push, dead
  cells spliced lazily past `MIZU_SPLICE_MIN`, tombstoned through the
  binding’s `drop` hook at the core’s release points:
  reap/collect/slot-reuse/sweep/rollback/teardown; rooting is two-tier:
  read-only singletons/sentinels stay individually preserved, while
  mutable/cached package state rides the private precious root
  `mizu_precious` — the `MIZU_PRIV_*` slots, init.c). SHM_VEC regions
  instead recycle only when the view refcount hits zero — release rides
  the views’ finalizers, so it is GC-gated on every holder process — and
  a spill miss whose full ledger sweep reclaims nothing sets the
  handle’s `churn` flag once outstanding lent bytes pass
  `MIZU_ZC_LENT_BUDGET` (256 MB; Linux only — the core pre-faults fresh
  regions there, while macOS/Windows creates are lazy, so SHM_VEC stays
  cheaper than the copy tiers even under churn): staging falls back to
  the copy tiers (pool SHM_RAW; channel arena/SHM_RAW) until reclaims
  bring lent bytes back under the budget (a churn-gated quota sweep at
  the core’s `pool_submit1` lifts it on pool submitters, whose pops stop
  missing under the copy tiers). On Linux, \>= 2 MiB region mappings are
  extent-aligned (`mizu_mmap_aligned`) and creates are born huge on
  kernel \>= 6.1 (one fault per extent + MADV_COLLAPSE, the populate as
  fallback); the free-list-insert collapse remains as the heal path for
  fallback-created regions.
- **Zero-copy views** (`src/zc.c`; the protocol invariants are
  DESIGN.md’s): a layout-eligible object past
  `max(inline budget, MIZU_ZC_FLOOR)` stages as SHM_VEC — one layout
  write into a spill region (the MIZH/MIZS/MIZL layouts, written by
  `mizu_view_layout_write`), and the consumer wraps the mapped pages as
  an ALTREP view (the `view.c` classes) instead of unserializing.
  Eligibility: atomic vectors gate on the O(1) data size; strings and
  list trees gate on a cheap lower-bound probe
  (`mizu_view_layout_size`‘s per-leaf serialize counts would otherwise
  tax every small pool task payload) — the tree probe is budget-capped
  at the gate (exact within budget, partial past it; the cap shortens
  string-leaf walks only, every node still visited, so a non-REF-able
  view past the clearing point still rejects) — for an attribute-free
  STRSXP the probe’s byte sum is the exact layout size, so the size walk
  is skipped — and a mizu view anywhere in a list tree crosses by
  reference, never copied into the layout — a REF-able one
  (`mizu_view_refable`: would REF top-level and unadorned) becomes a
  remote leaf (MIZL directory tag 33, F2.5), while a materialized or
  locally attributed one still rejects the tree (the serialize path’s
  wire hooks carry it). ALTREP inputs are rejected unless
  `mizu_view_altrep_readable` (view.h) passes: R’s S4 data-part wrappers
  qualify (an atomic-vector-backed S4 object forwards to a non-ALTREP
  data1 of the same type sharing its data pointer; R \>= 4.6.1 patched /
  4.7 consolidates a shared data part in place on the pointer request,
  so the probe takes the wrapper’s pointer first and re-reads data1);
  lazy ALTREPs, compact sequences (materialized or not), and
  extptr-data1 foreign views never pass — the tier choice depends on the
  value, never its materialization history. The S4 object bit rides the
  layouts: a flags word at header offset 32 (bytes \[24-31\] stay mizu’s
  refcount/flags) on MIZH/MIZS/MIZL roots, and bit 30 of the MIZL
  directory entry’s sexptype on vector/string leaves — applied with
  `Rf_asS4` after attributes land (`mizu_view_apply_s4`;
  `mizu_view_list_wrap` applies it internally, `mizu_zc_wrap0` calls it
  on MIZH/MIZS roots). The MIZS write keeps per-element encoding marks
  same-language (the wire contract — test-zc.R pins the section
  byte-for-byte) but bulk-fills CE_UTF8 on the foreign path with NA
  bytes zeroed in the loop (validity starts all-present with NA bits
  cleared, offsets are running-pointer stores, inter-section gaps never
  written — every reader access is geometry-keyed): the gate has already
  excluded latin1/bytes, so UTF-8 marks and validated ASCII both read
  correctly as UTF-8 and the foreign reader skips its native-mark
  validation defense. The foreign gate itself
  (`mizu_interop_strings_utf8`, interop.c) fuses its verdict and the
  probe’s byte sum into one walk behind the ALTREP fence (an optional
  `size_t *bytes` out-param; R \>= 4.5 reads the ASCII bit first — R
  clears every mark on pure-ASCII CHARSXPs at creation, so the bit means
  unmarked native), and frame string columns gate like top-level vectors
  (a latin1 column takes the ’I’ copy translated, a bytes-marked one
  declines at send; REF-able view columns are never walked) — before
  that gate they reached the foreign reader marked and failed one hop
  late. The nested foreign walks are fused likewise (f21f056): the
  generic-tree caps verdicts and the tree probe are one
  `mizu_zc_tree_walk_fx` (zc.c — verdict before sum per leaf; the
  separate caps walk is gone), and the frame branch is one fused column
  loop, each string leaf’s body sum recorded in pre-order and consumed
  by `mizu_view_layout_size_sums` (view.h — a cursor threaded through
  the vendored `mizu_view_nested_size`, one per STRSXP leaf, a count
  mismatch returning 0 so the plain size pass is the fallback), retiring
  the foreign size pass’s string walks. The same-language path keeps the
  capped probe plus the plain size pass — a recording probe would have
  to walk fully, netting zero: it is already at its two-walk floor.
  Within that size pass, `mizu_view_layout_plan` records each attribute
  blob’s encoded size and form in pre-order;
  `mizu_view_layout_write_plan` consumes them in the same order and
  release-checks per-blob and full consumption, so the write pays no
  second attribute-size walk. Top-level, nested-task and
  `mizu_view_create()` writes carry the matching plan; probe-only
  callers pass NULL. The string walks take one `STRING_PTR_RO` call per
  walk on R \>= 4.5 via view.h’s
  `mizu_view_str_base`/`mizu_view_str_elt` (ALTREP keeps STRING_ELT — a
  data-pointer request could materialize a view); the residual
  R-vs-pymizu string-stage gap is libR’s call-based CHARSXP accessors
  (LENGTH/R_CHAR), the public-API floor (dev/bench/notes.md,
  2026-10-04). Top-level pairlists stay on the serialize tiers (MIZL
  coerces LISTSXP to VECSXP; an S4 pairlist would lose the bit in the
  coercion). Lifetime is a cross-process refcount in the region header’s
  reserved bytes \[24-31\] (a mizu-owned offset convention — the view
  layer never reads them): producer stores 1 at stage, consumer adds 1
  at wrap before its consumer-done signal, and the view’s once-only
  release callback (the layer’s embedder release hook — fires at COW
  materialization or finalization; finalizer-only for list views, whose
  extracted element views keep referencing the region) subs 1. The
  producer drops its loan at the core’s retain release points;
  zero-count regions rejoin the spill free list, others wait in a
  per-handle lent-region ledger (quota-bounded sweeps on busy reap
  paths, full sweeps on idle / free-list miss). A consumer death leaks
  its counts; the producer’s death verdict force-reclaims lent regions
  (REFHELD-flagged ones — regions whose identifier escaped by reference,
  whose holder set is wider — leak + unlink instead). The consumer maps
  page 0 RW (the refcount word) and the rest RO. A view re-sent
  top-level stages as REF (zero bytes move; vector/string views only
  while unmaterialized — data2 set means COW’d, so by value — while list
  views REF at any time: their data2 is the read-only element cache);
  nested in a layout tree or frame, a REF-able view crosses as a remote
  leaf (MIZL directory tag 33 — the span is the view identifier, and
  length / attrs_size / the validity claim describe the referenced
  column as resolved, re-validated at resolve by
  `mizu_view_unwrap_remote` in view.c; the writer is
  `mizu_view_nested_write`’s remote branch with REFHELD via the emit
  hook, and foreign frames gate per-frame on `MIZU_CAP_MIZL_REF` (bit 4)
  — pymizu writes and reads them per column, mizu reads them everywhere
  and writes view elements); any other view nested in a larger payload
  (e.g. a pool task’s argument list) rides the serialize-hook path, kept
  in-protocol by the layer’s wire hooks (`mizu_view_set_wire_hooks`, set
  at load): emit marks the region REFHELD, resolve does the counted add
  inside `R_Unserialize` against the view layer’s process-global
  consumer-mapping cache (name-keyed LRU, `MIZU_VIEW_CACHE_MAX` slots —
  one mapping per region, not two per reference; Linux’s
  `vm.max_map_count` forces the dedup), whose misses open through the
  embedder’s open hook — mizu registers `mizu_zc_open`
  (`mizu_view_set_open_hook`, page-0 RW / tail RO, the prep path’s
  split) — so the release record pins no mapping of its own and subs
  through the shared cached one. Eviction never unmaps (a live view pins
  the cached wrap through its keeper chain), and the sub through that
  shared mapping relies on same-cycle GC order: the mapping wrap is
  registered before every view over it, and finalizers run in reverse
  registration order. Foreign mori objects never touch the hooks (class
  identity is per-DLL) and ride mori’s own serialize-hook path. String
  views have no `Set_elt` (upstream ALTSTRING limitation): in-place
  element assignment errors; mutating a NAMED-bumped duplicate
  materializes a plain copy.
- **Crash atomicity**: all cross-process claims are copy-then-CAS
  (core-side), so a death mid-operation can’t wedge a queue; workers
  announce their claim (`in_flight_rs`) *before* CASing it, so a reaper
  (serialized by the liveness lock) fails exactly the tasks the dead
  worker had claimed.
- **rchk-clean C**: zero bcheck findings in package code is the baseline
  (the “too many states” ERRORs are R’s own `R.bc` functions); treat any
  new finding as a regression. Helpers return fresh SEXPs UNPROTECTED —
  the caller wraps the call in `PROTECT(...)`, and nothing allocates
  between. `UNPROTECT` takes a compile-time constant; a conditional
  PROTECT’s match lives in the same branch. Fresh SEXPs leave helpers as
  return values, never `SEXP *` out-params. Conditions are signalled
  through NORET helpers ending in `Rf_error` (`mizu_cond_signal()`,
  `mizu_stop*()`), never a bare `Rf_eval` of
  [`stop()`](https://rdrr.io/r/base/stop.html). Verify on a copy of the
  tree (the build litters `src/`) with `rchk.sh` from the
  `ghcr.io/r-hub/containers/rchk` image. `.github/workflows/rchk.yaml`
  runs this gate on package C changes and uploads the raw log;
  `tools/rchk_gate.py` requires a nonzero analysis summary and rejects
  every package finding block. It allows only the exact R-internal
  `strptime_internal`, `bcEval_loop` and `RunGenCollect` “too many
  states” lines — no message-only or package-wide suppression.
  `python3 tools/test_rchk_gate.py` tests the parser.

The tracked `dev/san/mizu-m1san/` lane builds pinned R-devel under clang
ASan/UBSan with `MIZU_DEBUG=1` and runs either the CRAN-mode suite or
the full `NOT_CRAN` suite with `MIZU_TEST_HOOKS=1`; its runner fails on
test failures and sanitizer diagnostics. See its README for the docker
commands and Linux-versus-CRAN coverage limits.
`.github/workflows/sanitizers.yaml` exposes both modes manually and
uploads logs. Each new memory-safety canary must also be run against the
unfixed source to prove it fails there.

Process model: children are spawned through a static `Rscript` runner
(`R/spawn.R`, `inst/scripts/mizu-child.R`); the entry expression and
host library paths cross hex-encoded in argv. Entry points:
`mizu:::peer_main(suffix)` (channel peer) and
`mizu:::worker_main(suffix, slot)` (pool worker). Handles are
process-private and do not survive `fork()`.

Python interop: a channel peer can be a Python process running pymizu —
[`mizu_channel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_channel.md)
takes the peer program as a source string plus a `launcher`.
[`mizu_py_launcher()`](https://shikokuchuo.net/mizu/dev/reference/mizu_py_launcher.md)
(`R/spawn.R`, the mirror of pymizu’s `r_launcher()`) probes the
interpreter with `import pymizu.child` (successes cached per
interpreter), so a missing interpreter or package errors before the
channel is created. Pools mix too (Tier A): a foreign submitter drives
homogeneous workers of the other language through
[`mizu_call()`](https://shikokuchuo.net/mizu/dev/reference/mizu_call.md)
/
[`mizu_submit_call()`](https://shikokuchuo.net/mizu/dev/reference/mizu_call.md)
(`R/call.R`): the spec stages as the `'I'` task stream (tag 0x12 —
target byte, kind, the submitter identity word, then
code/positional/named off the spec components), the worker’s exec hook
dispatches on it ahead of the private frame decode (a SHM_RAW entry is
opened first; the byte-3 misroute guard; a foreign private frame — `'P'`
or pickle — gets the neutral err stream), and the task stream’s
submitter identity keys the result and ERR formats (foreign → the
foreign writer policy with the capability-mask zc filter / the err
stream, stashed per-task in `mizu_curpool_ident`; same-language → the
private paths).
[`mizu_py_launcher()`](https://shikokuchuo.net/mizu/dev/reference/mizu_py_launcher.md)
is also the worker spawn (the returned launcher picks `pymizu.child` or
`pymizu.worker` by whether it gets a slot); the pool word
(`mizu_pool_worker_ident`, cached on the handle, re-read while 0) is the
worker language, and a plain
[`mizu_submit()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
on a foreign pool errors locally naming the spec verb. Only vectors and
strings cross a channel; anything else from Python is declined with a
“Python payload” error, consumed rather than wedging the ring.

Pool specifics: per-submitter SPSC injection rings + per-worker
Chase-Lev deques + result slots, no dispatcher process (“pool” always
means the worker pool; the result-slot array is “result slots”). Workers
seek work in tier order: fairness tick, own deque, random-victim steal,
injection scan. Nested `mizu_submit(mizu_current_pool(), ...)` inside a
task pushes to the worker’s own deque; a worker blocked in nested
[`mizu_collect()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
helps (executes/steals) instead of sleeping.
[`mizu_collect_any()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_any.md)
waits on a list of task handles and returns `list(index, value)` for the
first to reach a terminal state (raised outcomes gain a 1-based `index`
field; the other handles stay collectible) — it parks on the submitter’s
single parker, woken directly by any publishing worker.
[`mizu_collect_all()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all.md)
is the batch counterpart on the same mechanics: one overall deadline,
results in input order with names carried over, the first erroring
handle by position re-raising with `index` (only that handle consumed,
the rest collectible), a timeout consuming nothing.
[`mizu_pool_dump()`](https://shikokuchuo.net/mizu/dev/reference/mizu_pool_dump.md)
is the first tool when a pool hangs. The join token is the pool’s
documented identity: `mizu_pool_status()` and
[`mizu_pool_dump()`](https://shikokuchuo.net/mizu/dev/reference/mizu_pool_dump.md)
carry `$token` (`<pid hex>_<counter hex>`) alongside `$name` (the
platform region name, for debugging), and
[`mizu_pool_attach()`](https://shikokuchuo.net/mizu/dev/reference/mizu_pool_attach.md)
accepts either form. A task error never crosses as the caught condition
itself: the ERR publish flattens it to a transport condition via
`mizu_condition_flatten()` (`src/condition.c`) — original classes, the
raw `message` field (custom `conditionMessage` methods bypassed;
truncated at a UTF-8 boundary past half the budget), `call`, and every
named field the codec carries within the result slot’s inline budget,
priority message → call → fields → `dropped_fields` (which names what
was dropped) — framed INLINE so the publish cannot raise: fail the task,
never the worker. A task whose expression is a value type (eval is the
identity there) binds no arguments and skips the per-task fresh
environment on the worker. The channel’s per-verb retain reap is gated
on outstanding retains / arena bytes / lent regions — keeperless traffic
skips the cross-core head load. Handle teardown: the task finalizer
calls `mizu_pool_task_release` (the explicit
[`mizu_cancel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_cancel.md)
verb stays cancel-only — a completed-uncollected slot is freed by the
finalizer, not by cancel); `mizu_channel_destroy` signals close first,
so a peer’s clean [`quit()`](https://rdrr.io/r/base/quit.html) reads
CLOSED, not PEER_GONE (peer-death coverage uses a hard kill).
[`mizu_collect()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
also dispatches map handles (below) and, with
[`mizu_collect_any()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_any.md)
/
[`mizu_collect_all()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all.md),
refuses a task with a pending async consumer.

Event-driven surface (the async layer): the vendored core’s notify
endpoints (libmizu 65ed8c2) are named, edge-triggered wake objects per
waiting entity (a channel side, a pool submitter), signaled at the same
fenced checkpoint where the publish tests the parked announce — the
unarmed publish path is instruction-identical (the notify bit rides the
word it already loads: the channel `parked` word, the pool’s
`waiter_slot` with `MIZU_WS_NOTIFY` bit 30, coalesced per submitter on
the carved `mizu_sub_slot.notify` word). The arm is the parker protocol
transplanted (announce → fence → re-check; the publisher’s clear-on-send
owns the edge, one signal per idle→data transition, absorbed stale
signals cost one empty drain). The core’s arm-time stale-datagram drain
runs on the handle’s disarmed → armed transition only, keyed on a
process-private arm-cycle flag per handle (libmizu 5b6c968): the word’s
observed state cannot tell “disarmed” from “a publish cleared it”, and a
re-arm that drained under a standing arm ate a signal in flight — the
arm-devel CI stall (a pool enroll losing a worker’s publish; a channel
enroll losing the peer’s close). The channel arm’s `avail` is the recv’s
own verdict (ring data, or closed / peer gone), so the enroll’s
synchronous `chan_drain` surfaces a terminal already present at enroll
time. The binding’s rule per handle kind: the pool enroll calls the core
arm only on the first enrollment of an arm cycle and fences itself when
already armed (the word either stands, or a publish cleared it with its
signal in flight, whose drain re-arms and scans the whole registry); the
channel enroll re-arms on every enrollment for its `avail` report (sound
now that a re-arm never drains); both drains re-arm per scan / pass;
endpoint verbs live in the core’s `notify.c` with the watches riding the
death-listener machinery (`wait_*.c` — no new thread; the channel watch
chains the peer’s death watch onto the same callback and the close paths
signal the endpoint, so close and peer death wake an armed consumer,
never just publishes). The R half is `src/notify_r.c`: one
`mizu_r_notify` record per armed handle (created lazily, refs: create +
armed + one per scheduled callback, all decrements main-thread so they
never race the listener’s increments); the watch callback (any thread,
no R API) CASes a coalesce flag and calls later’s `execLaterNative2`
(loaded once per process via `R_GetCCallable`, nanonext’s exact pattern)
to schedule the drain; the drain evals the state env’s `.drain` closure
under `R_UnwindProtect` (cont is NULL, never R_NilValue — the epilogue
SETCARs onto the token) so the scheduled ref releases even on a longjmp;
later’s own unwind protection surfaces an escaping error at the
`run_now()` site. `R/promise.R` on top: per-handle state envs in the
prot slots;
[`mizu_recv_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_recv_async.md)
(pending FIFO, `later()` timer per promise with FIFO removal),
[`mizu_recv_batch_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_recv_async.md)
(the burst form — the waiter’s `batch_n` field makes the drain’s promise
branch receive with the batch verb when it reaches the head, resolving
with a list of up to n, short when the burst runs out; singles and
batches interleave in FIFO order),
[`mizu_recv_handler()`](https://shikokuchuo.net/mizu/dev/reference/mizu_recv_async.md)
(the stream form — `batch = TRUE` collects a burst into one VECSXP in C
for a single `fn(list)` call; terminal conditions delivered as the final
call; the two consumer forms are exclusive),
[`mizu_collect_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all_async.md)
(the single-task form — one promise stands per task: cached on the
waiter while pending, so repeated calls and `as.promise()` return the
same promise and `timeout` applies only to the arming call; a timeout
rejects and withdraws the announce, returning the task to
blocking-collectible; post-settlement a repeated call errors “already
collected”),
[`mizu_collect_all_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all_async.md)
/
[`mizu_collect_any_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all_async.md)
(exactly one promise per collection, the sync verb’s own gather once at
settle), and the `as.promise` methods for channel / task (forwards to
[`mizu_collect_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_collect_all_async.md))
/ map. The pool waiter registry is C-side (`notify_r.c`, hung off the
handle’s `mizu_r_notify` record): one entry per enrolled consumer
caching its task words (the scan never re-reads the extptrs —
`mizu_pool_task_state` is total on a stale word), the waiter envs in a
parallel preserved VECSXP, four verbs — `mizu_pool_notify_enroll` fuses
the conflict check (linear, or a throwaway open-addressing table past
the T×W crossover), the per-slot announces, the endpoint arm (once per
arm cycle; a fence when already armed) and the terminal probe,
announcing first, then probing terminal before any notify / endpoint /
registry allocation so a task that already published settles from the
call site without arming (returns TRUE, nothing registered; the post-arm
re-check is the parker transplant); `mizu_pool_notify_scan` is the
per-wake drain step (re-arm the edge the waking publish cleared, then up
to `max` settled waiters in registry order, unlinked with announces
withdrawn — the R drain loops scan → settle → scan until an empty scan
proves the re-armed word saw nothing); settled task waiters collect in
one `mizu_pool_collect_terminal` batch ahead of the unlink (the scan
proved every word terminal and enrolled, so the single collect’s unwrap
and registry conflict walk are wasted work there), each value preset as
`value` on its waiter env — a `mizu_caught` box from the handle record
on a per-item failure, and a word the batch left live (the DIED
take-back) keeps its entry enrolled; the read products root in a sized
anchor (stage_r.c’s `mizu_r_batch_anchor`, set/reset under
`R_UnwindProtect`), the single collect’s unprotected-product discipline
not surviving a batch; the pool arm is sticky: it survives the registry
emptying (a settle or a timeout detach never disarms) and drops only on
a wake that finds nothing enrolled, the scan’s `worked` flag telling
that spurious first scan from the drain’s own closing scan;
`mizu_pool_notify_remove` (a timeout) and `mizu_pool_notify_find` (the
cached-promise lookup). The map kind’s verdict is
`mizu_map_runners_done` (map.c: terminal or abandonable per runner). The
blocking collect verbs’ refusal (“one consumer per result”) is
`mizu_r_notify_refuse` inside the C veneers — one pointer test when
nothing is enrolled, so the sync rows pay nothing. The task kind settles
the scan’s preset `value` (a `mizu_caught` box rejects; the call-site
settle of an already-terminal task falls back to
`mizu_pool_collect_settle` — every failure boxed, no handler frame per
task); the collective forms keep one tryCatch per collection.
Discipline: the enroll runs ahead of `promise()`’s action (it converts
action errors into rejections, but a conflict, a spin channel or a stale
task is a call-site error), the settle of an already-terminal waiter
inside it; every drain is bounded per callback (`notify_quantum_n` =
2048 items or ~1 ms, whichever first — 256 left the batch handler 2.2x
off the sync row; the pool drain scans in batches of 64 so the clock
check between batches is honest) and re-scheduled with
`later(secs = 0)`;
[`mizu_cancel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_cancel.md)
stays allowed throughout (the cancel publishes, the drain rejects).
later and promises sit in Suggests, guarded with informative errors; the
S3 methods defer-register through `S3method(promises::as.promise, *)`
(mirai’s pattern). later’s own semantics to know: callbacks scheduled
from within a callback run on the next loop turn (the registry’s `now`
is captured once per batch), so a resolve’s fulfillment fires a tick
after the drain. The surface mirrors pymizu’s async verbs one-for-one
(`mizu_recv_async` / `mizu_recv_batch_async` / `mizu_recv_handler` ≈
`recv_async` / `recv_batch_async` / `async for`, `mizu_collect_async` ≈
`Task.collect_async` / `await task`, the collective forms, the map
await) with three deliberate idiom adaptations: terminal states reject
with classed errors where pymizu resolves sentinels as values, the
per-task promise is cached where pymizu refuses a second enrollment, and
the timeout timer is the detach where asyncio cancels the Future; the
one pymizu piece without an R analog is the `PoolExecutor`
concurrent.futures adapter.

[`mizu_map()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map.md)
(`R/map.R`, `src/map.c`, `src/rng.c`) stages f/`...`/x once per call —
into one map region (header + single descriptor stream + optional
bare-bytes RAWVEC x section + optional template output area), or
entirely inline in the chunk payloads when small — and submits one
runner task per worker (`map_runner()` worker-side), each
self-scheduling contiguous morsel batches off a shared cursor in the
region; small inline maps ride ordinary chunk tasks (`map_chunk()`)
instead. The map is handle-first (a pre-release breaking change):
[`mizu_map()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map.md) =
`map_stage` + `map_submit` returning a `mizu_map` handle immediately,
exactly as
[`mizu_submit()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
returns a task — staging errors (bad `.f`, `.template`, `.n_chunks`)
still raise at the call site, only element errors defer to collection.
[`mizu_collect()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
on the handle runs the existing `map_collect` machinery one verb deeper
(gather / `.collect = "view"` wrap, element-indexed errors, the lost-set
scan) against its own `timeout`
([`mizu_map()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map.md)’s
`.timeout` now bounds submission only);
[`mizu_cancel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_cancel.md)
on a handle sets the morsel cancel word (`map_collect`’s
all-abandoned-nothing-published + cancel-word branch raises
`mizu_error_cancelled`); `as.promise()` resolves the same gather off the
runner-slot arm (a streaming handle refuses it — the sliding window
needs the blocking turn loop, so streams are blocking-collect only);
[`mizu_map_run()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map_prepare.md)
on a prepared handle returns the same form, restoring the state for
re-arm only after a clean copy collect. A dropped uncollected handle
cancels at GC (`reg.finalizer` on the handle env — it must check `done`
first: a prepared handle’s state lives on for the next run, and a stale
finalizer firing mid-next-run would cancel it). The stages
(`map_stage`/`map_submit`/`map_collect`) stay composable so the
`pool_pair()` harness can interleave `pool_step()`. Workers cache map
contexts on their handle’s prot\[2\], cleared whole by the idle sweep.
The x section admits class-only integer64 (`map_x_attrs_ok()` gates the
attribute shape on the R side; the
[`as.list()`](https://rdrr.io/r/base/list.html) coercion keeps every
other object) — slices arrive classed, and `mizu_map_batch` re-classes
the per-element scalars it hands to f. An integer64 `.template` stamps
the output area `MIZU_TYPE_INT64`: results must be exact integer64 of
the template’s length (int64 joins no widening lattice), copy collect
routes through `mizu_wire_alloc`, view collect inherits the class from
the vec wrap, and `map_swap_x` compares the mapped wire type (int64 and
double share typeof). `.seed` derives per-element L’Ecuyer-CMRG streams
(the jump kernel is package-local `src/rng.c`, with RngStreams
attribution — see LICENSE.note) and accepts `c(seed, offset)` to shift
every element’s stream by `offset`; results are batching- and
steal-order-invariant. f is srcref-stripped at stage time by the C-level
`mizu_strip_srcref` (`src/map.c` — the package has no Imports), and
result assembly runs in C. The map region’s protocol half — the 128-byte
header, the CLAIM-word claim CAS, proportional batch sizing, reset/trim,
and the lost-set scan — is the core’s morsel module (vendored
`morsel.c`, `mizu_morsel_*`; magic `MIZM`); `src/map.c` keeps the
descriptor stream, the x-section slices, the batch eval loop, and the
gather. A view x (a received channel/pool view, a
[`mori::share()`](https://rdrr.io/pkg/mori/man/share.html)d vector)
rides the descriptor as its identifier via the wire hooks, and the batch
loop reads elements straight off the shared pages (a `DATAPTR_OR_NULL`
gate in `mizu_map_batch` — the writable accessors would COW-materialize
the whole vector per worker). `.collect = "view"` wraps the template
output area as an ALTREP view instead of the gather memcpy: the retain
entry is the map handle itself (collector and producer are one process,
so GC pinning — not the zc refcount — gates teardown), names/dim are
applied in C (R’s setters would duplicate the view, and the default
ALTREP duplicate materializes), and a view-collected prepared run
restages into a fresh region. With no mori-shm hop in its retain chain,
a re-sent map view degrades to a materializing copy. A
[`mizu_call()`](https://shikokuchuo.net/mizu/dev/reference/mizu_call.md)
spec as `f` is the cross-language map (Phase 5): it always stages a
region (the blob path’s chunk tasks are private frames), its descriptor
the `'I'` form `list[task, x | nil]` (`mizu_interop_write_map_desc`, the
spec a nested kind 0/1 task tag — `map_ctx` picks the reader on the
descriptor’s first byte, classed `"mizu_map_ix"`), and its runners
kind-2 task streams (`mizu_interop_write_runner` / the
`mizu_pool_submit_map_runner` veneer riding the `h->spec` seam with
`MIZU_ENTRY_RUNNER`: region name, ordinal and generation as separate
internal fields (packed/unpacked only in C by
`mizu_ix_runner_gen_pack()` / `_unpack()`, never as an R packed double),
seed nil or the `(seed, offset)` i64 pair from `map_seed_pair`). The
exec hook dispatches kind 2 (`pool_task_runner` → `map_runner_ix`, so
the runner is always same-language as the worker — the exec/decode path
shares `ixt_call` with kind 0/1, source kind a closure whose `...`
carries the positional args so `..N` resolves, the element its formal
`x`), and the runner result publishes under the §4.2 foreign policy
(`pool_result_gate`). A foreign collect normalizes the worker language’s
runner shape: pymizu’s (element-range, values) pairs via the C
`mizu_map_splice_ix` / `map_hist_ix` (`st[["pymap"]]`), a remote error’s
element index read off `mizu_error_remote`’s `index` field
(`map_err_index`); the err writer’s local mode stamps a runner’s
`mizu_map_index` as the err index.

### Testing

`tests/testthat/helper.R` provides the two deterministic in-process
harnesses — use them for protocol/ring mechanics instead of spawning
processes:

- `channel_pair()` — both ends of one channel attached from the test
  process.
- `pool_pair()` — controller + worker handles in one process;
  `pool_step()` drives the worker loop one claim at a time; `pool_end()`
  tears down.

Also in helper.R: `kill_hard()` / `pid_alive()` (use these —
[`tools::SIGKILL`](https://rdrr.io/r/tools/pskill.html) is NA on Windows
and `pskill(pid, 0)` *kills* there; `pid_alive()` is zombie-aware via
`pid_zombie()`), `wait_until()`, `echo_expr` (the canonical peer echo
loop) with `channel_end()` for orderly channel teardown, `pool_pull()`
(moves injection entries onto a worker’s own deque), `foreign_pair()` (a
foreign-hinted `channel_pair` — the host stages interop), `rc_of()` (a
view’s region refcount/flags), and `skip_if_no_reaper()` (the
[`mizu_prune()`](https://shikokuchuo.net/mizu/dev/reference/mizu_prune.md)
orphan-reaping tests need a PID 1 that reaps).

`test-constants.R` always consumes `policy-parity.txt` for the notify
and morsel policy and drives representative production map geometry
through the in-process harness; no sibling checkout is needed.
`test-interop-attributes.R` drives every `attribute-shapes.txt` row
exactly once through `ix_read()` and its vendored corpus stream,
compares accepted values against `ix_parse()` of the independently
authored notation, expects rejected rows to raise, and pins the
intentional mizu/pymizu verdict asymmetries separately.
`test-interop-layout.R` consumes `layout.txt` through the
interchange/layout writers and readers: frame-A is always run, the small
MIZS/MIZH writer rows use the existing hook-guarded layout entries, and
the remote-MIZL row uses the existing lazy resolver. Expected bytes come
only from the literal fixture, never from `mizu_consts` or a production
writer; keep the established golden corpus and distinct
compatibility/negative capability profiles literal where their
independence is the point. `helper-arrow.R`’s past-floor provenance
receive and map-view fixtures assert real views, while the hand-back
mismatch cases retain their negative provenance assertions.

`helper-arrow.R` has the Arrow fixtures: `arrow_matrix()` (the
mapped-type matrix past the region floor, with `want` the R-side
expectation) and `grab_warnings()`. `helper-crosslang.R` provides
`skip_if_no_pymizu()` (guards on a `python3` with pymizu and NumPy
importable), `skip_if_no_pyarrow()` (the Arrow exchange additionally
needs pyarrow), and `py_echo` (the Python echo peer); the cross-language
tests spawn real Python peers through the exported
`mizu_py_launcher(py, stdout = FALSE, stderr = FALSE)`. The probes key
on `Sys.which("python3")` — prepend the pymizu venv to `PATH` to run
them locally against the dev build. Use the absolute form
`PATH="$HOME/r/pymizu/.venv/bin:$PATH"`: testthat’s cwd during the suite
makes the relative `../pymizu/.venv/bin` fall through to the system
python3 (no pymizu), silently skipping all cross-language tests.

`helper-promise.R` backs the async tests: `skip_if_no_promises()`
(later + promises), `pump_until(cond)` (drive
[`later::run_now()`](https://later.r-lib.org/reference/run_now.html)
until a condition holds — resolutions take two loop turns: the drain
settles in one batch, the fulfillment callbacks fire in the next, later
capturing the batch’s `now` once), and `observe()` (the settling
observer). The `observe()` callbacks are built in a base-parented frame
for a reason: devtools::test sources helpers into the package env, so a
test-frame closure whose serialized graph reaches one of those callbacks
drags `package:mizu` into the stream and R_Serialize warns “may not be
available when loading” (harmless on the wire, but the suite holds WARN
0) — the quantum constant `mizu:::notify_quantum_n` (2048) sizes the
burst tests, which need ring capacity above it.

`test-benchmark.R` is report-only: it prints timings for eyeballing in
CI logs against the baselines and outcome records in
`dev/bench/notes.md` (best-known table on top — swap only on a new best,
dated per row; dated run log at the bottom — append new records there)
and asserts nothing about the numbers (CI runner timing is too variable;
oldrel-2 jobs run on slow runners). For a real regression read, drive
focused single-measurement row commands with
`python3 ../libmizu/tools/paired_ab.py` (alternating AB/BA pairs, every
raw sample plus central-tendency / spread summaries in JSON). Use
freshly installed release arms with identical compiler / LTO settings;
record real candidate results in the log only, never the best-known
table, and never add raw JSON paths or other raw-sample references to
the log. `python3 ../libmizu/tools/test_paired_ab.py` validates the
driver itself on known-neutral and known-costly experiments.
`dev/bench/task-decode-alloc.R` counts codec-local direct allocating C
calls under the `MIZU_TEST_HOOKS` build: `NULL` is the known
zero-allocation constant-task control and an ordinary global closure is
the positive control. First-use symbol interning and allocations inside
`Rf_eval` are outside this measurement. This instrumentation is for the
Phase 2 decode comparison; it never rides the release timing objects.
Local builds carry `-flto` from the user’s `~/.R/Makevars`
(`LTO = -flto`) — strip it for a no-LTO comparison with an
`R_MAKEVARS_USER` override setting `LTO =` empty.

Conventions:

- Tests for `R/{name}.R` go in `tests/testthat/test-{name}.R`.
- All new code should have an accompanying test.
- For every new wire-format, ordering, lifetime, or memory-safety
  invariant, add a test, assertion, or other executable check.
- If there are existing tests, place new tests next to similar existing
  tests.
- Strive to keep your tests minimal with few comments.
- Never put code in a `test-{name}.R` file outside of a `test_that()`
  block. Instead, use `tests/testthat/helper.R` or
  `tests/testthat/helper-{name}.R`.
- Avoid `expect_true()` and `expect_false()` in favor of specific
  expectations with better failure messages — e.g. newer
  `expect_all_true()`, `expect_all_equal()`, `expect_r6_class()`.
- For errors and warnings, prefer `expect_snapshot(error = TRUE)` /
  `expect_snapshot()` so the full text stays reviewable; use
  `expect_error()` / `expect_warning()` only when the condition has a
  known class.
- On R \< 4.6 [`identical()`](https://rdrr.io/r/base/identical.html)
  materializes ALTREP views (writable `DATAPTR`), firing the zc release
  early — assert view refcounts before deep value comparisons, never
  after. Holding live views past the 256 MB lent budget trips the Linux
  churn fallback (staging degrades to the copy tiers): tests asserting
  the fallback gate with `skip_on_os(c("mac", "windows"))`, while small
  held-view sets stay on the zero-copy tiers on every platform.
- Avoid the `.package` argument to `local_mocked_bindings()` (it
  modifies another package’s namespace); instead create a mockable
  version of the function in this package. See `?local_mocked_bindings`.

## Package development

### Running R

In rough order of desirability: `executeCode()` if available
(user-shared session); an R REPL tool such as `mcp__r__repl` (sandboxed:
no network, no file access outside the working directory) or
`btw::run_r`; otherwise `Rscript -e "code"`.

### Documentation

- Export and roxygen2-document every user-facing function; internal
  functions get no roxygen documentation.
- Wrap roxygen2 comments to 80 characters.
- Always re-document the package after changing a roxygen2 comment.
- The pkgdown site (`_pkgdown.yml`, <https://shikokuchuo.net/mizu/>) is
  the function index — keep its `reference:` grouping in sync when
  adding exported functions. The vignettes deliberately carry no
  functions-at-a-glance table (removed 2026-10; the site reference
  covers it) — don’t re-add one.

## Git

- Commit messages: a short single-line summary, no body — describe the
  change, don’t enumerate every file or edit.
- PR descriptions: brief, tidyverse-style plain English.
- Only push when the user explicitly requests it.
