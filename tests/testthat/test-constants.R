test_that("the canonical constants keep their independent literal values", {
  expected <- list(
    MIZU_ABI_VERSION = 2L,
    MIZU_SLOT_HDR_SIZE = 16L,
    MIZU_RS_HDR_SIZE = 40L,
    MIZU_ENTRY_HDR_SIZE = 40L,
    MIZU_POOL_HDR_SIZE = 64L,
    MIZU_WK_SLOT_SIZE = 256L,
    MIZU_SUB_SLOT_SIZE = 128L,
    MIZU_INJ_META_SIZE = 256L,
    MIZU_TIER_SIZE = 256L,
    MIZU_KIND_INLINE = 0L,
    MIZU_KIND_ARENA = 1L,
    MIZU_KIND_SHM_RAW = 2L,
    MIZU_KIND_RAWVEC = 3L,
    MIZU_KIND_SHM_VEC = 4L,
    MIZU_KIND_REF = 5L,
    MIZU_KIND_NIL = 6L,
    MIZU_KIND_STR1 = 7L,
    MIZU_KIND_RAWSPILL = 8L,
    MIZU_TYPE_LGL = 10L,
    MIZU_TYPE_INT = 13L,
    MIZU_TYPE_REAL = 14L,
    MIZU_TYPE_CPLX = 15L,
    MIZU_TYPE_STR = 16L,
    MIZU_TYPE_VEC = 19L,
    MIZU_TYPE_RAW = 24L,
    MIZU_TYPE_INT64 = 32L,
    MIZU_TYPE_TENSOR = 34L,
    MIZU_CAP_MIZS = 1L,
    MIZU_CAP_ATTRS = 2L,
    MIZU_CAP_MIZL = 4L,
    MIZU_CAP_TASKREF = 8L,
    MIZU_CAP_MIZL_REF = 16L,
    MIZU_CAP_MIZL_TSN = 32L,
    MIZU_CAP_MIZL_U64V = 64L,
    MIZU_CAP_LABELED = 128L,
    MIZU_CAP_ORDERED = 256L,
    MIZU_CAP_LABELED_STR = 512L,
    MIZU_CAP_LABELED_FACTOR = 1024L,
    MIZU_CAP_MIZT = 2048L,
    MIZU_LANG_NONE = 0L,
    MIZU_LANG_BYTES = 1L,
    MIZU_LANG_R = 2L,
    MIZU_LANG_PYTHON = 3L,
    MIZU_LIVE_ACQUIRED = 0L,
    MIZU_LIVE_HELD = 1L,
    MIZU_R_CAPS = 4063L,
    MIZU_R_IDENT = c(2L, 4063L),
    MIZU_ZC_FLOOR = 32768L,
    MIZU_ZC_FLOOR_RAW = 262144L,
    MIZU_SPIN_BUDGET_NS = 16000L,
    MIZU_LIVEDIR_MAX = 900L,
    MIZU_FAIRNESS_TICK = 61L,
    MIZU_HELP_DEPTH_LIMIT = 32L,
    MIZU_SPILL_FL_BYTES = 67108864L,
    MIZU_SPILL_FL_MAX = 32L,
    MIZU_SPILL_FL_CLASS = 16L,
    MIZU_SPILL_FL_FLOOR = 4096L,
    MIZU_ZC_LENT_BUDGET = 268435456L,
    MIZU_NAME_MAX = 30L,
    MIZU_OPEN_CACHE_MAX = 16L,
    MIZU_DROP_SOURCE = 83L,
    MIZU_CODEC_MAGIC = 82L,
    MIZU_PYMIZU_CODEC_MAGIC = 80L,
    MIZU_PYMIZU_BUNDLE_MAGIC = 81L,
    MIZU_PYMIZU_PICKLE_MAGIC = 128L,
    MIZU_INTEROP_MAGIC = 73L,
    MIZU_ZC_FLAG_REFHELD = 1L,
    MIZU_MIZL_TAG_REMOTE = 33L,
    MIZU_REF_ID_MAX = 255L,
    MIZU_ENTRY_RUNNER = 1L,
    MIZU_MORSEL_X_DESC = 0L,
    MIZU_MORSEL_X_RAW = 1L,
    MIZU_MORSEL_IDLE = 0L,
    MIZU_MORSEL_RUNNING = 1L,
    MIZU_MORSEL_ABANDONED = 2L,
    MIZU_MORSEL_T_TARGET = 0.0002,
    MIZU_MORSEL_BATCH_CAP = 64L,
    MIZU_IX_DEPTH_MAX = 64L,
    MIZU_IX_TAG_NIL = 0L,
    MIZU_IX_TAG_LGL1 = 1L,
    MIZU_IX_TAG_INT = 2L,
    MIZU_IX_TAG_REAL = 3L,
    MIZU_IX_TAG_STR = 4L,
    MIZU_IX_TAG_BYTES = 5L,
    MIZU_IX_TAG_LGLV = 6L,
    MIZU_IX_TAG_INTV = 7L,
    MIZU_IX_TAG_REALV = 8L,
    MIZU_IX_TAG_CPLXV = 9L,
    MIZU_IX_TAG_RAWV = 10L,
    MIZU_IX_TAG_STRV = 11L,
    MIZU_IX_TAG_LIST = 12L,
    MIZU_IX_TAG_DICT = 13L,
    MIZU_IX_TAG_I64V = 14L,
    MIZU_IX_TAG_ATTR = 15L,
    MIZU_IX_TAG_CPLX = 16L,
    MIZU_IX_TAG_ERR = 17L,
    MIZU_IX_TAG_TASK = 18L,
    MIZU_IX_TAG_REF = 19L,
    MIZU_IX_TAG_TENSOR = 20L,
    MIZU_IX_TASK_OFF_TAG = 2L,
    MIZU_IX_TASK_OFF_TARGET = 3L,
    MIZU_IX_TASK_OFF_KIND = 4L,
    MIZU_IX_TASK_NAME = 0L,
    MIZU_IX_TASK_SOURCE = 1L,
    MIZU_IX_TASK_RUNNER = 2L,
    MIZU_IX_TASK_KIND_N = 3L,
    MIZU_IX_RUNNER_GEN_SHIFT = 32L,
    MIZU_IX_ERR_HAS_INDEX = 1L,
    MIZU_VIEW_CACHE_MAX = 16L,
    MIZU_VIEW_MAX_PATH = 64L,
    MIZU_VIEW_REF_SPAN_MAX = 255L,
    MIZU_CODEC_MAXDEPTH = 500L,
    MIZU_FRAME_MAX_CAND = 16L,
    MIZU_INTEROP_ATOMIC_BUF_BYTES = 4096L,
    MIZU_INTEROP_DATE_SCAN_CHUNK = 512L,
    MIZU_INTEROP_SCAN_CHUNK = 8192L,
    MIZU_ZC_SUMS_MAX = 128L,
    MIZU_IX_PLAN_MAX = 16L,
    MIZU_IX_ZC_RESERVE = 31L,
    SC_NIL = 0L,
    SC_SYM = 1L,
    SC_LGL = 2L,
    SC_INT = 3L,
    SC_REAL = 4L,
    SC_CPLX = 5L,
    SC_RAW = 6L,
    SC_STR = 7L,
    SC_VEC = 8L,
    SC_EXPR = 9L,
    SC_LIST = 10L,
    SC_LANG = 11L,
    SC_MISSING = 12L,
    SC_UNBOUND = 13L,
    SC_CLOS = 14L,
    SC_S4 = 15L,
    SC_NTYPES = 16L,
    SC_TYPE_MASK = 15L,
    SC_HASATTR = 16L,
    SC_HASTAG = 32L,
    SC_HASS4 = 64L,
    SC_PRIM = 128L,
    SC_FRAME = 40L,
    SC_IX = 41L,
    SC_ENV_GLOBAL = 0L,
    SC_ENV_BASE = 1L,
    SC_ENV_EMPTY = 2L,
    SC_ENV_NS = 3L,
    ARROW_PROV_MAX = 256L,
    NTFY_TASK = 0L,
    NTFY_ANY = 1L,
    NTFY_ALL = 2L,
    NTFY_MAP = 3L,
    MIZU_NOTIFY_QUANTUM_N = 2048L,
    MIZU_NOTIFY_SCAN_N = 64L,
    MIZU_MAP_MORSEL_CAP = 256L,
    MIZU_MAP_MORSELS_PER_RUNNER = 256L,
    MIZU_RUN_RETIRED = -2L,
    MIZU_RUN_SHUTDOWN = -1L,
    MIZU_RUN_CONTINUE = 0L,
    MIZU_RUN_FATAL = 1L,
    MIZU_WORKER_STATE_N = 5L,
    MIZU_SUBMITTER_STATE_N = 3L,
    MIZU_SLOT_STATE_N = 8L,
    MIZU_PARK_STATE_N = 4L,
    MIZU_R_GC_BYTES = 8388608L
  )
  expect_identical(.Call(mizu:::mizu_constants), expected)
  expect_identical(mizu_consts, expected)
  expect_identical(names(expected[["MIZU_R_IDENT"]]), NULL)
})

test_that("production policy scalars are cached at namespace initialization", {
  expect_identical(
    mizu:::waiter_mode,
    c(task = 0L, any = 1L, all = 2L, map = 3L)
  )
  expect_identical(mizu:::notify_quantum_n, 2048L)
  expect_identical(mizu:::notify_scan_n, 64L)
  expect_identical(mizu:::map_morsel_cap, 256L)
  expect_identical(mizu:::map_morsels_per_runner, 256L)
  expect_identical(mizu:::map_ctx_cache_max, 8L)
  expect_identical(mizu:::map_stream_chunks_per_worker, 32L)
  expect_identical(mizu:::map_stream_window_per_worker, 2L)
  expect_identical(mizu:::lang_r, 2L)
  expect_identical(mizu:::entry_runner, 1L)
  expect_identical(
    mizu:::run_outcome,
    c(retired = -2L, shutdown = -1L, continue = 0L, fatal = 1L)
  )
})

test_that("standalone policy parity and production morsel geometry agree", {
  parity <- ix_policy()
  expect_identical(
    mizu:::notify_quantum_n,
    as.integer(parity[["notify-quantum"]])
  )
  expect_identical(mizu:::map_morsel_cap, as.integer(parity[["morsel-cap"]]))
  expect_identical(
    mizu:::map_morsels_per_runner,
    as.integer(parity[["morsels-per-runner"]])
  )

  p <- pool_pair(workers = 4L)
  on.exit(pool_end(p))
  per <- as.integer(parity[["morsels-per-runner"]])
  cap <- as.integer(parity[["morsel-cap"]])
  st <- mizu:::map_stage(
    p[["ctrl"]],
    integer(4L * per * 100L),
    identity,
    list(),
    template = integer(1L)
  )
  expect_identical(st[["ms"]], 100)
  expect_identical(st[["nm"]], 1024)
  expect_identical(st[["R"]], 4L)

  st <- mizu:::map_stage(
    p[["ctrl"]],
    integer(4L * per * (cap + 1L)),
    identity,
    list(),
    template = integer(1L)
  )
  expect_identical(st[["ms"]], 256)
  expect_identical(st[["nm"]], 1028)
  expect_identical(st[["R"]], 4L)
})
