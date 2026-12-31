# Python interop

Sources: `R/spawn.R`, `R/call.R`, `src/interop.c`. The cross-language map is in `map.md`; Arrow exchange is in `arrow.md`.
This file covers the R binding.
Core protocol facts (wire format, parker, notify endpoints, payload tiers, the 'I' interchange codec, retain table, zero-copy, pool mechanics, morsel protocol) are normative in `../libmizu/DESIGN.md`.
Keep this file current in the same change that alters the behaviour it describes.

## Channel peers

A channel peer can be a Python process running pymizu — `mizu_channel()` takes the peer program as a source string plus a `launcher`.
`mizu_py_launcher()` (`R/spawn.R`, the mirror of pymizu's `r_launcher()`) probes the interpreter with `import pymizu.child` (successes cached per interpreter),
so a missing interpreter or package errors before the channel is created.

## Mixed-language pools (Tier A)

Pools mix too (Tier A): a foreign submitter drives homogeneous workers of the other language through `mizu_call()` / `mizu_submit_call()` (`R/call.R`):
the spec stages as the `'I'` task stream (tag 0x12 — target byte, kind, the submitter identity word, then code/positional/named off the spec components),
the worker's exec hook dispatches on it ahead of the private frame decode (a SHM_RAW entry is opened first; the byte-3 misroute guard; a foreign private frame — `'P'`/`'Q'` or pickle —
gets the neutral err stream), and the task stream's submitter identity keys the result and ERR formats (foreign → the foreign writer policy with the capability-mask zc filter / the err stream,
stashed per-task in `mizu_curpool_ident`; same-language → the private paths).
`mizu_py_launcher()` is also the worker spawn (the returned launcher picks `pymizu.child` or `pymizu.worker` by whether it gets a slot); the pool word (`mizu_pool_worker_ident`, cached on the handle,
re-read while 0) is the worker language, and a plain `mizu_submit()` on a foreign pool errors locally naming the spec verb.

## Channel payload limits

A tensor crosses as a MIZT region or as the 0x14 leaf, gated on `MIZU_CAP_MIZT`; either arrives in R as a `mizu_tensor` (`zero-copy.md`). The home byte R writes for a torch tensor is 1, so a Python peer returns a `torch.Tensor`; a relayed descriptor keeps the home it came with.
Foreign channel values use the `'I'` grammar: scalars, atomic vectors and strings, lists/dicts, and the whitelisted attribute shapes cross; a channel REF leaf declines informatively. A pymizu-private codec or pickle stream raises a "Python payload" error on receive and is consumed rather than wedging the ring.
