# Python interop

Scope: `R/spawn.R`, `R/call.R`, `src/interop.c`; map in `map.md`, Arrow in `arrow.md`. `../libmizu/DESIGN.md` owns core protocol/wire contracts. Update with behavior changes.

## Channel peers

- Peers may run pymizu. `mizu_channel()` accepts peer program source plus `launcher`.
- `mizu_py_launcher()`, mirroring pymizu `r_launcher()`, probes `import pymizu.child` and caches successes/interpreter. Missing interpreter/package errors before channel creation.

## Mixed-language pools (Tier A)

- Foreign submitters drive homogeneous other-language workers via `mizu_call()`/`mizu_submit_call()`.
- Specs stage as `'I'` task streams, tag `0x12`: target byte, kind, submitter identity word, code, positional and named components.
- Worker exec hooks dispatch task streams before private-frame decode. Open SHM_RAW first; apply byte-3 misroute guard. Foreign private frames (`'P'`/`'Q'`/pickle) get neutral ERR streams.
- Submitter identity selects result/ERR formats. Foreign tasks use foreign writer policy, capability-mask zero-copy filtering and ERR streams; stash identity/task in `mizu_curpool_ident`. Same-language tasks use private paths.
- `mizu_py_launcher()` also spawns workers, selecting `pymizu.child`/`pymizu.worker` by slot presence.
- Pool word `mizu_pool_worker_ident`, cached on handle and re-read while 0, identifies worker language. Plain `mizu_submit()` on foreign pools errors locally, naming spec verb.

## Channel payload limits

- Tensors cross as MIZT regions/`0x14` leaves under `MIZU_CAP_MIZT`; either arrives in R as `mizu_tensor` (`zero-copy.md`).
- R writes home byte 1 for torch tensors, making Python peers return `torch.Tensor`; relayed descriptors retain original home bytes.
- Foreign channel values use `'I'` grammar: scalars, atomic vectors/strings, lists/dicts, whitelisted attribute shapes. Channel REF leaves decline informatively.
- Pymizu-private codec/pickle streams raise `"Python payload"` on receive and are consumed, not wedging the ring.
