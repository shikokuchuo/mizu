# The map region .Call surface: staging validation, the worker-side header
# validator (checked at attach, before any shared word is touched), and the
# slice / write / gather / swap guards. Corruption uses the region peek /
# poke test surface, as test-preamble.R does for channel regions.

test_that("staging validates geometry before creating anything", {
  skip_on_cran() # asserts an OS resource limit (a 2^45-byte region create)
  desc <- list(identity, list())
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 0, NULL, 1),
    "invalid map length"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 4, NULL, 8),
    "invalid map morsel size"
  )
  # a character template has no fixed element size
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 4, "chr", 1),
    "invalid map template"
  )
  # sizes past the 2^46 budget refuse before any allocation
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 9e15, numeric(1), 1),
    "map region too large"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, 2^47, 4, NULL, 1),
    "map region too large"
  )
  # an in-budget size no platform can back fails at create — or, where a
  # sparse filesystem accepts it, at the descriptor write-back check
  expect_error(
    .Call(mizu:::mizu_map_stage, desc, NULL, 2^45, 4, NULL, 1),
    "cannot create map region|descriptor size changed"
  )
})

test_that("range staging copies only the requested raw x section", {
  desc <- list(identity, list())
  x <- c(1.5, 2.5, 3.5, 4.5)
  st <- .Call(mizu:::mizu_map_stage_range, desc, x, 2, 4, NULL)
  h <- st[[2L]]
  expect_identical(.Call(mizu:::mizu_map_info, h)[["n"]], 3)
  expect_identical(.Call(mizu:::mizu_map_slice, h, 1, 3), x[2:4])
  .Call(mizu:::mizu_map_close, h)

  i64 <- structure(c(1, 2, 3, 4), class = "integer64")
  si <- .Call(mizu:::mizu_map_stage_range, desc, i64, 2, 3, NULL)
  expect_identical(
    .Call(mizu:::mizu_map_slice, si[[2L]], 1, 2),
    structure(c(2, 3), class = "integer64")
  )
  .Call(mizu:::mizu_map_close, si[[2L]])

  expect_error(
    .Call(mizu:::mizu_map_stage_range, desc, x, 0, 2, NULL),
    "invalid stream slice range"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage_range, desc, x, 3, 5, NULL),
    "invalid stream slice range"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage_range, desc, x, 1.5, 3, NULL),
    "invalid stream slice range"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage_range, desc, letters, 1, 2, NULL),
    "not eligible for the map raw section"
  )
  expect_error(
    .Call(mizu:::mizu_map_stage_range, desc, 1:10, 1, 2, NULL),
    "not eligible for the map raw section"
  )
})

test_that("gather_into writes at a flat offset and guards its destination", {
  desc <- list(identity, list())
  st <- .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 2, numeric(2), 2)
  h <- st[[2L]]
  .Call(mizu:::mizu_map_write, h, 1, c(1, 2))
  .Call(mizu:::mizu_map_write, h, 2, c(3, 4))
  out <- double(10)
  expect_null(.Call(mizu:::mizu_map_gather_into, h, out, 4))
  expect_identical(out, c(0, 0, 0, 0, 1, 2, 3, 4, 0, 0))
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, out, 7),
    "invalid map gather range"
  )
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, double(), 0),
    "invalid map gather range"
  )
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, out, 1.5),
    "invalid map gather range"
  )
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, integer(10), 0),
    "invalid map gather arguments"
  )
  .Call(mizu:::mizu_map_close, h)
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, out, 0),
    "map handle is closed"
  )

  i64 <- structure(0, class = "integer64")
  si <- .Call(mizu:::mizu_map_stage, desc, NULL, NULL, 2, i64, 2)
  .Call(mizu:::mizu_map_write, si[[2L]], 1, structure(11, class = "integer64"))
  .Call(mizu:::mizu_map_write, si[[2L]], 2, structure(12, class = "integer64"))
  out64 <- double(4)
  .Call(mizu:::mizu_map_gather_into, si[[2L]], out64, 1)
  expect_identical(out64, c(0, 11, 12, 0))
  .Call(mizu:::mizu_map_close, si[[2L]])
})

test_that("gather geometry rejects short destinations before copying", {
  skip_if_no_test_hooks()
  gather <- function(n, m, elt, cap, off) {
    .Call(mizu:::mizu_test_map_gather, n, m, elt, cap, off)
  }
  canary <- as.raw(rep(0xA5, 80L))

  exact <- gather(2, 2, 2, 4, 0)
  want <- canary
  want[9:16] <- as.raw(0:7)
  expect_identical(exact[[1L]], TRUE)
  expect_identical(exact[[2L]], want)

  shifted <- gather(2, 2, 2, 6, 2)
  want <- canary
  want[13:20] <- as.raw(0:7)
  expect_identical(shifted[[1L]], TRUE)
  expect_identical(shifted[[2L]], want)

  for (args in list(
    list(2, 2, 2, 3, 0),
    list(1, 1, 1, 0, 0),
    list(2^32, 2^32, 8, 0, 0)
  )) {
    rejected <- do.call(gather, args)
    expect_identical(rejected[[1L]], FALSE)
    expect_identical(rejected[[2L]], canary)
  }
})

test_that("mizu_map_close unlinks explicitly and idempotently", {
  st <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    NULL,
    NULL,
    4,
    NULL,
    1
  )
  xp <- st[[2L]]
  nm <- st[[1L]]
  expect_identical(.Call(mizu:::mizu_map_info, xp)[["n"]], 4)
  .Call(mizu:::mizu_map_close, xp)
  expect_error(.Call(mizu:::mizu_map_info, xp), "map handle is closed")
  # idempotent, and the closed-handle entries no-op
  expect_null(.Call(mizu:::mizu_map_close, xp))
  expect_null(.Call(mizu:::mizu_map_cancel_set, xp))
  expect_error(.Call(mizu:::mizu_map_open, nm, TRUE), "cannot open map region")
  expect_error(.Call(mizu:::mizu_map_close, NULL), "not a map handle")
})

test_that("attach validates each corrupted map header field", {
  st <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    seq_len(8) + 0,
    NULL,
    8,
    1.0,
    2
  )
  nm <- st[[1L]]
  rw <- .Call(mizu:::mizu_region_open, nm, TRUE)
  hdr <- .Call(mizu:::mizu_peek, rw, 0, 128)
  corrupt <- make_corrupt(rw, hdr, .Call(mizu:::mizu_map_open, nm, TRUE))
  corrupt(0, 0, "bad magic")
  corrupt(4, 99, "ABI version mismatch")
  corrupt(32, 0, "element count out of range") # n -> 0
  corrupt(40, 0, "descriptor lies outside") # desc_off -> 0
  corrupt(88, 0, "morsel geometry is inconsistent") # morsel_size -> 0
  corrupt(28, 0, "morsel state section") # claim_n -> 0
  corrupt(64, 1, "x section lies outside") # x_len mismatch
  corrupt(12, 7, "unknown x section kind")
  corrupt(80, 0, "output area lies outside") # out_m -> 0
  # the intact header still admits the passive read-only attach
  ro <- .Call(mizu:::mizu_map_open, nm, FALSE)
  expect_identical(.Call(mizu:::mizu_map_info, ro)[["cursor"]], 0)
  expect_error(
    .Call(mizu:::mizu_map_open, "/mizu_nonexistent_0", TRUE),
    "cannot open map region"
  )
})

test_that("slice, write, gather and swap guard their preconditions", {
  desc <- list(identity, list())
  # an x-section region: slice works, output-area verbs refuse
  stx <- .Call(
    mizu:::mizu_map_stage,
    desc,
    c(1.5, 2.5, 3.5, 4.5),
    NULL,
    4,
    NULL,
    2
  )
  h <- stx[[2L]]
  expect_identical(.Call(mizu:::mizu_map_slice, h, 2, 3), c(2.5, 3.5))
  expect_error(.Call(mizu:::mizu_map_slice, h, 0, 2), "slice out of range")
  expect_error(.Call(mizu:::mizu_map_slice, h, 2, 5), "slice out of range")
  expect_error(.Call(mizu:::mizu_map_slice, h, 1.5, 2), "slice out of range")
  expect_error(.Call(mizu:::mizu_map_write, h, 1, 1.0), "no output area")
  expect_error(.Call(mizu:::mizu_map_gather, h), "no output area")
  expect_error(
    .Call(mizu:::mizu_map_gather_into, h, double(4), 0),
    "no output area"
  )
  expect_error(
    .Call(mizu:::mizu_map_swap_x, h, c(1, 2)),
    "must match the staged type and length"
  )
  # a descriptor-carried x has no x section to slice or swap
  std <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list(), as.list(1:4)),
    NULL,
    NULL,
    4,
    as.raw(0),
    2
  )
  h2 <- std[[2L]]
  expect_error(.Call(mizu:::mizu_map_slice, h2, 1, 2), "no x section")
  expect_error(.Call(mizu:::mizu_map_swap_x, h2, c(1, 2)), "no x section")
  expect_error(
    .Call(mizu:::mizu_map_write, h2, 9, as.raw(1)),
    "element index out of range"
  )
  expect_error(.Call(mizu:::mizu_map_write, h2, 1, 1L), "type 'raw'")
  expect_error(.Call(mizu:::mizu_map_info, new.env()), "not a map handle")
  expect_error(
    .Call(mizu:::mizu_map_claim_state, h2, 99L),
    "runner ordinal out of range"
  )
  # cancel-set is total: a non-handle no-ops instead of raising
  expect_null(.Call(mizu:::mizu_map_cancel_set, new.env()))
})

test_that("an armed trim reads a flipped claim as abandoned thereafter", {
  st <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    NULL,
    NULL,
    4,
    NULL,
    2
  )
  h <- st[[2L]]
  .Call(mizu:::mizu_map_cancel_set, h) # arms the trim trigger
  expect_identical(.Call(mizu:::mizu_map_abandon, h, 0L), "abandoned")
  # the second read finds the word already flipped
  expect_identical(.Call(mizu:::mizu_map_abandon, h, 0L), "abandoned")
  expect_identical(
    .Call(mizu:::mizu_map_claim_state, h, 0L)[["state"]],
    "abandoned"
  )
})

test_that("the map batch entry zeroes the element-index cell", {
  # the runner reuses one cell across batches: a failure before the first
  # element must not read as the previous batch's last index
  eic <- c(7)
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      0,
      5,
      0,
      NULL,
      eic,
      new.env()
    ),
    "invalid map batch range"
  )
  expect_identical(eic, 0)

  st <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    NULL,
    NULL,
    4,
    NULL,
    1
  )
  h <- st[[2L]]
  .Call(mizu:::mizu_map_close, h)
  eic <- c(7)
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      h,
      identity,
      NULL,
      1:4,
      0,
      1,
      1,
      0,
      NULL,
      eic,
      new.env()
    ),
    "map handle is closed"
  )
  expect_identical(eic, 0)
})

test_that("the map batch entry validates its arguments", {
  eic <- numeric(1)
  env <- new.env()
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      0,
      5,
      0,
      NULL,
      eic,
      env
    ),
    "invalid map batch range"
  )
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      1,
      1:10,
      0,
      1,
      5,
      0,
      NULL,
      eic,
      env
    ),
    "invalid map dots"
  )
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      1,
      5,
      0,
      NULL,
      "x",
      env
    ),
    "invalid element-index cell"
  )
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      1,
      5,
      0,
      NULL,
      eic,
      NULL
    ),
    "invalid evaluation environment"
  )
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      1,
      5,
      1.5,
      NULL,
      eic,
      env
    ),
    "invalid character template length"
  )
  expect_error(
    .Call(
      mizu:::mizu_map_batch,
      NULL,
      identity,
      NULL,
      1:10,
      0,
      1,
      5,
      0,
      1L,
      eic,
      env
    ),
    "invalid RNG stream state"
  )
})

test_that("map_open and gather_view validate their inputs", {
  expect_error(
    .Call(mizu:::mizu_map_open, 1L, TRUE),
    "expected a map region name"
  )
  st <- .Call(
    mizu:::mizu_map_stage,
    list(identity, list()),
    seq_len(8) + 0,
    NULL,
    8,
    NULL,
    2
  )
  h <- .Call(mizu:::mizu_map_open, st[[1L]], TRUE)
  expect_error(
    .Call(mizu:::mizu_map_gather_view, h, NULL, NULL),
    "no output area"
  )
})

test_that("splice places batch values by element position", {
  out <- vector("list", 10L)
  results <- list(
    list(c(0, 2), c(1, 1), list(list("a", "b"), list("c", "d"))),
    list(1, 1, list(list("x", "y")))
  )
  .Call(mizu:::mizu_map_splice, out, results, 2, 0, 10, 1)
  expect_identical(
    out,
    c(list("a", "b", "x", "y", "c", "d"), rep(list(NULL), 4L))
  )
  # a batch range or length that disagrees with the geometry is corruption
  expect_error(
    .Call(
      mizu:::mizu_map_splice,
      out,
      list(list(0, 2, list(list("a")))),
      2,
      0,
      10,
      1
    ),
    "map batch result length mismatch"
  )
  expect_error(
    .Call(mizu:::mizu_map_splice, out, list(list("a")), 2, 0, 10, 1),
    "invalid map runner result"
  )
})
