# Benchmark records

Measurements of the registered benchmark rows at the two most recent release
points, one table per recorded platform. `record` writes them; nothing else
does. A cell is the median over 20 process invocations of the median of five
samples, taken with the runner and the toolchain of the day the table was
written.

Cells are measurements, not verdicts. Whether a change regressed a row is
answered only by a paired `ab` run, never by reading two cells or two versions
of this file. The rules, the report-only workloads and the release sequence are
in `dev/design/tooling.md`.

## Commands

Run from the repository root:

```sh
python3 ../libmizu/tools/bench.py list
python3 ../libmizu/tools/bench.py ab --base <ref> [--row <id> ...] [--output <path>]
python3 ../libmizu/tools/bench.py record --minor <tag> --latest <tag> [--platform <id>]
python3 ../libmizu/tools/bench.py render
python3 ../libmizu/tools/bench.py lint
```

## Records

The tables between the `bench:` markers are generated from
`dev/bench/records/<id>.json`. Do not edit them: `lint` compares each one byte
for byte with its record, and `render` regenerates them.

<!-- bench:records -->

<!-- bench:begin m4pro-macos -->
### m4pro-macos — R 4.6.2, Apple clang 21.0.0, -falign-functions=64 -Wall -g -O2 -flto

| row | unit | minor v0.1.0 | latest v0.1.1 |
|---|---|---:|---:|
| seq.channel | us/rt | 0.702 | 0.696 |
| seq.pool | us/task | 0.933 | 0.933 |
| pipe.channel | rt/s | 1,660,000 | 1,660,000 |
| pipe.channel_batch | rt/s | 19,000,000 | 19,000,000 |
| pipe.pool | tasks/s | 626,000 | 625,000 |
| pipe.pool_batch | tasks/s | 2,850,000 | 2,830,000 |
| payload.8KB | us/task | 3.36 | 3.39 |
| payload.800KB | us/task | 44.1 | 43.7 |
| payload.8MB | us/task | 385 | 382 |
| fanout.pool | tasks/s | 347,000 | 365,000 |
| stream.channel | msg/s | 40,200,000 | 39,600,000 |
| map.plain | us/elt | 0.0987 | 0.0991 |
| map.template | us/elt | 0.0579 | 0.0577 |
| map.seed | us/elt | 0.107 | 0.107 |
| map.prepared | us/elt | 0.0932 | 0.0927 |
<!-- bench:end m4pro-macos -->

## Calibration

Facts needed to measure correctly or to read a row correctly. Each stays true
until the code or the host changes. This section is edited by hand and is never
appended to by a run; results and history live in Git.

### Measurement discipline

- Spawned workers and peers load mizu from the first library on their own
  path, not from the parent's namespace. `tools/bench-arm.sh` therefore sets
  `R_LIBS` for every runner process, and the driver's selftest checks the path
  in the parent and in one worker; a scratch-library install driven by hand
  must do the same or its workers run the other build.
- Keep the machine idle for a measurement. A single background process
  holding about a third of a core has produced a broad 35-75% false regression
  on the multi-process rows when the two builds ran one after the other; `ab`
  pairs the arms invocation by invocation so load lands on both, and a record
  run interleaves its two slots for the same reason.
- The human reports carry mizu-free anchors (the serial `lapply` row, the
  in-process fan-out row). Anchors drift 3-6% across a session and same-path
  controls move 1-3% between builds, which is the scale the default `ab`
  margin of 5% is set against.
- The sequential pool row is timed from a settled heap: a full `gc()` before
  each sample, outside the clock (a `settled` row in `mizu-bench-common.R`;
  `mark_gc_ms` and `best_gc_ms` in the two reports). Every `mizu_submit()`
  returns a handle with a finalizer, and R's cost for that garbage climbs
  sample over sample and resets only at a full collection, a sawtooth from
  about 0.85 to 1.7-1.9 us/task. The channel row makes no handles and needs no
  such treatment.
- The batched pool row is settled for the same reason. Unsettled, its samples
  ran from 1.4 to 4.2 million tasks/s in a fixed order set by where the full
  collections fell, so a change of one allocation per task moved the median by
  40% with no change in the long-run mean. Its loop count is kept at about
  20 ms a sample: twice that lets a full collection back into the clock. Cells
  recorded before the row was settled are not comparable with later ones.
- The fan-out row is settled for the same reason. Unsettled, the fastest of its
  five samples moved by several percent with the point at which a collection
  fell, while the long-run mean moved by about 1%. Its recorded values from
  before the row was settled are not comparable with later ones.
- The pipelined pool row is settled for the same reason. Unsettled, two builds
  whose long-run means agreed within 2% read up to 5% apart in either
  direction, with every pair on the same side: the build fixed where the
  collections fell. Its recorded values from before the row was settled are
  not comparable with later ones.
- Every row that is not `settled` keeps GC time inside the clock, because GC is part of the
  workload. `mizu-bench.R` reduces a row to a `bench::mark` median and
  `mizu-mirai-bench.R` to a best of three, and a median reads well below a
  best of three on the jitter-prone rows, so the two reports are not
  comparable with each other or with a recorded cell.
- `proc.time` ticks at about 1 ms on this host (it has read as coarse as 6 ms),
  so any interval timed with it must span many ticks. A rep of only a few ticks
  snaps to tick multiples and yields mirage values, such as a round trip one
  tick too short or a rate that lands on 1.0M / 909k / 833k.
  `mizu-mirai-bench.R` times short reps with that clock, so its 8 MB and map
  rows move in coarse steps.
- A send-only mark must drain the channel every iteration. Without a drain the
  ring and arena fill mid-mark, later iterations return the full sentinel
  without staging anything, and the median reads far too low.
- Gate any per-element or per-message cost on the streaming and channel batch
  rows, never on pool rows. The streaming row's whole budget is about 24 ns per
  message, so a 12 ns per-element cost is a 17-28% loss there and is invisible
  on the pool's microsecond-scale tasks.
- Rprof misattributes on the async rows: `ITIMER_PROF` counts the listener
  thread's CPU against whatever the main thread is running during a concurrent
  publish or signal. Confirm an async hot spot by removing the suspect code, not
  from the profile alone.

### Host and toolchain

- A plain local install carries `LTO = -flto` from the user `~/.R/Makevars`,
  so the human reports run an LTO build. Managed arms are LTO builds too, under
  `dev/bench/arm/Makevars`, like every arm of pymizu and libmizu, and the
  adapter fails an arm with a compile line that lacks `-flto`. A default
  `R CMD INSTALL`, as CRAN builds it, has no LTO. The Linux hosts on
  record read several times slower on every row; run them with
  `GLIBC_TUNABLES` mmap_threshold 32 MiB and trim_threshold 128 MiB on both
  arms.
- Under LTO a change can move rows that run none of the changed code: a bad
  code-layout draw has cost the channel batch and streaming rows 20-30%, and
  marking off-hot-path functions (error recorders, pin and splice helpers) cold
  restores them. Code and data placement alone also shifts the sequential pool
  row by about 0.05 us between builds with no executed-line cause, and a no-LTO
  rebuild keeps that gap.
- Background load reads straight into the rows: Positron or Zoom renderer
  processes, or an rchk container under amd64 emulation, make a run
  non-comparable. A loaded host adds about 0.15 us to the sequential pool row
  and 20-30% to the pool payload rows while keeping the relative order of
  builds. Timing under `devtools::test()` runs serial submit-collect loops about
  3x slower than a plain R session.
- On Linux the 8 MB payload row depends on the loop horizon: the first
  `MADV_COLLAPSE` of a region that has a live consumer mapping costs
  milliseconds and decays over two or three write cycles, so the collapse shows
  as about +8% over a short loop and +2-3% over a long one. Huge-folio region
  creates also grow a millisecond-scale tail on a fragmented free list after
  hours of uptime.
- The large-payload report cases in `test-benchmark.R` are sized for a 1 GB
  `/dev/shm` (the docker default): a `gc()` between reps, about 32 MiB per rep,
  suite peak about 440 MiB.

### What the rows exercise

- The sequential rows evaluate `1L` on one worker and loop tens of thousands
  of round trips per sample; the pipelined rows run several cycles of 10,000.
  Each count is fixed in the row's definition and sized for a sample of at
  least 20 ms on the primary host, so a sample is never a few timer ticks.
- The per-message channel echo peer tests `is.object(x)` before
  `inherits(x, "mizu_sentinel")`, so a classless payload never calls the R
  closure and only the classed frame rows pay it. The batch and streaming peers
  test once per burst.
- Payload rows: 8,000 B rides in-slot on sized slots, the by-value copy floor;
  800,000 B and 8,000,000 B spill on default slots as SHM_VEC views over
  recycled regions. In the full bench the 8 MB row runs after the other payload
  rows in the same process, so it does not match an isolated harness.
- The large-payload rows include collector work by design: pool collects and
  channel receives fire a minor GC once the wrapped view bytes pending release
  cross an 8 MiB gate, which is what keeps regions recycling through the spill
  free list. Each region is charged once per pending lifetime, so re-wrapping
  one region adds no collections.
- Zero-copy lending has a 256 MB budget. A mark that holds more lent regions
  than that (about 32 held 8 MB results) crosses to the copy tiers and measures
  the fallback, not the zero-copy path.
- The serialize-tier and codec-tier result rows collect an equally small closure
  result two ways: a local-environment closure the codec declines (so
  `R_Serialize`, with the per-result keeper machinery) against a
  global-environment closure the codec carries unpinned. The gap between them is
  the serialize-versus-codec byte cost plus that machinery.
- The `map ~10us` row is `sum(runif(2e3))` over 2,000 elements as one map call,
  reported as wall time; the task calibrates at about 11.5 us on this host. The
  fan-out row uses the same task, so the two rows measure the same work.
- String rows: `10k strings` is a same-language channel echo through the MIZS
  layout write; `small named char` is the declined-path no-regression row and is
  same-language only, because a named atomic has no portable foreign home. A
  UTF-8-marked variant must carry non-ASCII content: R clears encoding marks on
  pure-ASCII strings, so an ASCII vector measures the unmarked path twice.
- In `crosslang-channel-bench.R` one round trip is R stage, Python read, Python
  stage, R read, against a plain-echo and a copy-echo peer per payload; the 8 MB
  row is a REF relay. The send-only rows use an acking Python sink whose ack
  costs the NULL row, so the remainder is the R send-side stage.
- The foreign NA scan runs only on foreign SHM_VEC stages of attributed vectors
  and frame columns, and an NA-free column scans every element. Its instrument
  is the frame rows of `crosslang-channel-bench.R`; `mizu-bench.R` never reaches
  it.
- The crosslang 100k difftime row has no zero-copy home: both Python halves
  convert per element between seconds and `timedelta64[us]`, and the echo loses
  the REF relay. About a fifth of the row is the R-side NA scan of the
  attributed root.
- Crosslang map rows: `spec .seed` pays a SHA-256 per element on the Python
  side, and `spec template` writes results into the output area with no
  per-element framing. The `~10us` spec row beats the native row because numpy's
  random-plus-sum outruns R's, a language effect and not a transport one.
- Crosslang frame relay rows: the unmodified relay crosses as one whole-frame
  REF and is the regression guard; the one-computed-column row crosses as one
  layout leaf plus nine remote leaves. The REF row is microsecond-scale and is
  timed over 500-rep loops to stay above the tick.
- Submit-plan rows (`k` = 0, 1, 4, 16) run in-process on a pool pair: a
  1,000-string by-value filler plus `k` 40 KB zero-copy candidate vectors, timed
  over submit, step and collect. The plan walk is flat in `k`; the growth across
  the rows is the spill bytes themselves.
- Async regime rows: `deep FIFO` is 4,000 pending receive promises settled by
  one burst, `many waiters` is 64 concurrent collections on the submitter's one
  coalescing word, and `per-task promises` is one enrollment per task. The armed
  channel row keeps one receive promise pending for the whole run and costs one
  endpoint signal in total, so it belongs in the unarmed pipelined band. The
  batch handler drains 2,048 messages or 1 ms per callback.
- Guard rows in `test-benchmark.R`: the held 8 x 16 MiB results read 8 spills, 0
  reused, 8 fresh by design, because held views pin their regions. The 32 MiB
  named-vector row is almost entirely its names attribute blob, and the ALTREP
  `1:2^27` row is the serialize-fallback pinned path at 1,000 iterations, so it
  reads in whole microseconds.
- A compact ALTREP column takes a frame off the MIZL layout tier same-language,
  and the codec rejects ALTREP outright. Frame and string fixtures must be
  materialized, or the row silently measures a copy or serialize tier.
- Arrow rows (`arrow-bench.R`) use a 2e5-row, five-column table (double, int32,
  string, dictionary, timestamp), about 6 MB as a frame; the small-table round
  trip has an irreducible floor of about 51 us, the nanoarrow pull. A fixture
  trap: `arrow_table(as.data.frame(tab))` hands the same buffers back, so it is
  not a fresh-table control.

### Floors, gaps and dropped approaches

- The small-op floor is the R-interpreter boundary, not the transport: it is
  recorded as over 85% of a pool round trip, the closure call alone about 40%.
  The batch verbs and `mizu_map` are the answer for throughput-bound callers.
- An R closure call costs about 0.25 us in-process, and an R-level `.Call` plus
  a test per task about 0.6 us. Either is visible on a sub-microsecond row, so
  per-message R code in a bench peer or a collect loop reads as transport cost.
- `R_Serialize` allocates a 1,099-slot reference table on every call and
  `R_Unserialize` a 128-slot one: several hundred nanoseconds plus about 10 KB
  of garbage per payload per side. That fixed cost is what the compact codec
  avoids and why serialize-tier rows sit above codec-tier ones.
- A park/wake pair costs about 8 us on macOS and about 16 us on virtualized
  Linux. Waits learn the peer's gap and spin up to a uniform 64 us cap, so a row
  with a paced peer under the cap burns a core instead of parking. A 256 us cap
  was measured and dropped: the 64-256 us band bought about 4% latency for a
  full core.
- SHM_VEC loses to the copy tiers below about 8-16 KiB, which is why the
  zero-copy floors sit above that: `MIZU_ZC_FLOOR` (pool) at 32 KiB and
  `MIZU_ZC_FLOOR_RAW` (channel arena) at 256 KiB. A raw region spill never beat
  the view at 64 KiB and above.
- String staging from R has a public-API floor: libR's call-based CHARSXP
  accessors (length, bytes, ASCII bit) cost about half of a 10k-string send,
  leaving R send-only about 3x a Python sink peer. Closing it would need sxpinfo
  bit-poking, which the rchk-clean public-API rule excludes.
- The async rows sit in the promises machinery, not in mizu: `promise()` plus
  resolve is about 52 us (R6 construction), a `later()` turn about 5 us at any
  queue depth, a sequential await about 110 us per iteration and an
  already-terminal enrollment about 90 us. Microsecond-scale changes to the
  enroll or settle path do not register on those rows.
- Prepared maps in a tight loop miss the worker context cache on almost every
  run (1,999 of 2,000), at about 10-11 us per context miss; retaining prepared
  contexts is not implemented, although a no-op sweep improved the prepared
  template rows 6-14%. Memoizing parsed R source specs was dropped because the
  1.5-2.7 us parse per chunk never showed in wall time.
- A task-struct free list was assessed and rejected: task structs are about 1%
  of controller CPU, and the roughly 25% allocation and GC share is R-heap churn
  inherent to the task model.

### Known noise

- The pipelined pool row is bimodal: a low mode near 370k tasks/s and a high
  mode of roughly 600-770k, with one build drawing either. The pipelined pool
  batch row is the widest in the suite, with one-shot draws from about 1.3M to
  4.4M tasks/s. A dip on either is host jitter until an isolated re-probe of the
  row says otherwise.
- The serialize-tier and codec-tier result rows carry a band of about 1 us run
  to run on one build.
- Across full-suite runs of near-identical builds the microsecond-scale rows
  scatter 10-30%, and the crosslang frame rows can cluster at two levels between
  batches. Settle a suspect row by alternating the arms on a reduced script with
  `min_time` 1.0.
- Under settled-heap timing the sequential rows spread 0.1-0.2 us per rep and up
  to 0.2 us across runs. Rows print at 0.1 us precision, so a one-digit step
  (0.09 against 0.10 us/elt on `map trivial f`) is not a change.
- The 8 MB payload row varies about 25% within one build across runs, more on a
  busy host.
- Async rows are wide: `many waiters` has drawn 79k to 331k tasks/s and
  `per-task promises` 8.3k to 13.4k on one build. The per-task row also declines
  across consecutive rounds in a way that reads as thermal.
