is_view <- function(x) .Call(mizu:::mizu_zc_view_check, x)

test_that("`[` subsets a view straight off the region, identical to plain", {
  p <- channel_pair(arena_size = 0)
  cases <- list(
    runif(100000),
    seq_len(100000) + 0L,
    runif(100000) > 0.5,
    as.raw((seq_len(300000) - 1L) %% 256L),
    complex(real = runif(50000), imaginary = runif(50000))
  )
  for (x in cases) {
    n <- length(x)
    mizu_send(p[["host"]], x)
    y <- mizu_recv(p[["peer"]], 5)
    expect_true(is_view(y))

    # integer-path index: permutation, NA, out-of-range, fractional double
    idx <- c(sample(1000), NA_integer_, n + 1L)
    expect_identical(y[idx], x[idx])
    expect_identical(y[c(2.7, 1)], x[c(2.7, 1)])

    # real-path index: only reached with an element above INT_MAX
    ridx <- c(2.7, n + 0.5, 2^31)
    expect_identical(y[ridx], x[ridx])
    expect_identical(y[c(NA_real_, Inf, 2^31)], x[rep(NA_integer_, 3L)])

    # edge shapes that still reach the hook
    expect_identical(y[integer(0)], x[integer(0)])
    expect_identical(y[0], x[0])
    expect_identical(y[n + 1], x[n + 1])

    expect_false(is_view(y[idx]))
    expect_true(is_view(y))
    mizu_send(p[["host"]], x)
    expect_identical(mizu_recv(p[["peer"]], 5), x)
    rm(y)
    invisible(gc())
  }
  channel_end(p)
})

test_that("`[` subsets a materialized (post-COW) view, identical to plain", {
  p <- channel_pair(arena_size = 0)
  cases <- list(
    list(x = runif(100000), mut = -1),
    list(x = seq_len(100000) + 0L, mut = -1L),
    list(x = runif(100000) > 0.5, mut = FALSE),
    list(x = as.raw((seq_len(300000) - 1L) %% 256L), mut = as.raw(255L)),
    list(x = complex(real = runif(50000), imaginary = runif(50000)), mut = 0i)
  )
  for (case in cases) {
    x <- case[["x"]]
    n <- length(x)
    mizu_send(p[["host"]], x)
    y <- mizu_recv(p[["peer"]], 5)
    expect_true(is_view(y))
    y[1] <- case[["mut"]] # COW: data2 set, still a view
    expect_true(is_view(y))
    x[1] <- case[["mut"]]

    idx <- c(sample(1000), NA_integer_, n + 1L)
    expect_identical(y[idx], x[idx])
    ridx <- c(2.7, n + 0.5, 2^31)
    expect_identical(y[ridx], x[ridx])
    expect_identical(y[c(NA_real_, Inf, 2^31)], x[rep(NA_integer_, 3L)])
    expect_false(is_view(y[idx]))
    rm(y)
    invisible(gc())
  }
  channel_end(p)
})
