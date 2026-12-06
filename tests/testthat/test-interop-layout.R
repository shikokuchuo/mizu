test_that("the literal frame interchange fixture drives writer and reader", {
  fixture <- ix_layout()[["frame-a-ix"]]
  frame <- data.frame(x = c(1L, NA, 999L), s = c("a", NA, "bc"))
  expect_identical(ix_read(fixture), frame)
  expect_identical(ix_write(frame), unname(fixture))
})

test_that("literal MIZS and attributed MIZH fixtures drive layout I/O", {
  skip_if_no_test_hooks()
  layout <- ix_layout()
  write_layout <- function(x, foreign) {
    size <- .Call(mizu:::mizu_test_layout_size, x, foreign)
    used <- .Call(mizu:::mizu_test_layout_write, x, size, foreign)
    expect_identical(used, size)
    .Call(mizu:::mizu_test_write_bytes, as.integer(size) + 128L)[
      65L:(64L + as.integer(size))
    ]
  }
  read_fixture <- function(x, id, expected) {
    view <- .Call(mizu:::mizu_test_view_create, x, 0L)
    rw <- .Call(
      mizu:::mizu_region_open,
      .Call(mizu:::mizu_zc_view_name, view),
      TRUE
    )
    .Call(mizu:::mizu_poke, rw, 0L, ix_hex_to_raw(layout[[id]]))
    expect_identical(view[], expected)
  }

  strings <- c("a", "bc")
  got <- write_layout(strings, TRUE)
  want <- ix_hex_to_raw(layout[["mizs-two-utf8"]])
  expect_identical(length(got), length(want))
  defined <- c(1:64, 129:152, 193:194, 257:259)
  expect_identical(got[defined], want[defined])
  # Unused high validity bits stay set in the foreign writer's all-present fill.
  expect_identical(
    as.raw(bitwAnd(as.integer(got[[65L]]), as.integer(want[[65L]]))),
    want[[65L]]
  )
  read_fixture(c("zz", "yy"), "mizs-two-utf8", strings)

  integers <- setNames(c(7L, 9L), c("a", "b"))
  got <- write_layout(integers, FALSE)
  want <- ix_hex_to_raw(layout[["mizh-int-named"]])
  expect_identical(got, want)
  read_fixture(
    setNames(c(1L, 2L), c("a", "b")),
    "mizh-int-named",
    integers
  )
})

test_that("the literal remote MIZL fixture reaches resolver validation", {
  fx <- remote_leaf_pair(runif(50000L))
  on.exit(channel_end(fx[["p"]]))
  .Call(
    mizu:::mizu_poke,
    fx[["rw"]],
    0L,
    ix_hex_to_raw(ix_layout()[["mizl-remote-leaf"]])
  )
  expect_error(fx[["yb"]][[1L]], "corrupt or newer region")
})
