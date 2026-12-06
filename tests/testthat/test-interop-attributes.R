test_that("the attribute verdict table covers every attr corpus case", {
  shapes <- ix_attribute_shapes()
  cases <- ix_cases()
  corpus <- ix_corpus()
  attr_cases <- cases[startsWith(cases$id, "attr-"), ]

  expect_identical(nrow(shapes), 47L)
  expect_identical(anyDuplicated(shapes$id), 0L)
  expect_identical(attr_cases$id, shapes$id)
  expect_setequal(names(corpus)[startsWith(names(corpus), "attr-")], shapes$id)
  expect_identical(sum(startsWith(names(corpus), "attr-")), 47L)

  asymmetric <- shapes[shapes$mizu != shapes$pymizu, ]
  row.names(asymmetric) <- NULL
  expect_identical(
    asymmetric,
    data.frame(
      id = c(
        "attr-factor-levels-duplicate",
        "attr-date-large",
        "attr-posixct-tzone-vector",
        "attr-posixct-tzone-nonstring",
        "attr-posixct-large",
        "attr-posixct-nonfinite",
        "attr-difftime-units-strv1",
        "attr-difftime-large",
        "attr-difftime-nonfinite"
      ),
      mizu = c(
        "reject",
        "accept",
        "reject",
        "reject",
        "accept",
        "accept",
        "accept",
        "accept",
        "accept"
      ),
      pymizu = c(
        "accept",
        "reject",
        "accept",
        "accept",
        "reject",
        "reject",
        "reject",
        "reject",
        "reject"
      ),
      stringsAsFactors = FALSE
    )
  )
})

test_that("every attribute table row drives its mizu read gate", {
  shapes <- ix_attribute_shapes()
  cases <- ix_cases()
  corpus <- ix_corpus()
  seen <- character()

  for (i in seq_len(nrow(shapes))) {
    id <- shapes$id[[i]]
    seen <- c(seen, id)
    expect_identical(sum(cases$id == id), 1L, info = id)
    expect_identical(sum(names(corpus) == id), 1L, info = id)
    if (shapes$mizu[[i]] == "accept") {
      value <- cases$value[[match(id, cases$id)]]
      expect_identical(ix_read(corpus[[id]]), ix_parse(value), info = id)
    } else {
      expect_error(ix_read(corpus[[id]]), info = id)
    }
  }

  expect_identical(seen, shapes$id)
})
