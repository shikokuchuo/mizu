# Writes <arm-dir>/toolchain.json for tools/bench-arm.sh: the R, compiler,
# flags and dependency identities the driver stores with every result. Run
# with the arm's environment pinned, so `R CMD config` reads the same
# Makevars the build did.
arm <- commandArgs(trailingOnly = TRUE)[[1L]]
r <- file.path(R.home("bin"), "R")
config <- function(name) {
  paste(system2(r, c("CMD", "config", name), stdout = TRUE), collapse = " ")
}
cc <- strsplit(config("CC"), " ", fixed = TRUE)[[1L]][[1L]]
banner <- system2(cc, "--version", stdout = TRUE, stderr = TRUE)[[1L]]
# "Apple clang version 21.0.0 (clang-2100)" and "gcc (Ubuntu 13.3.0) 13.3.0"
compiler <- gsub(" *[(][^)]*[)]", "", sub(" version", "", banner, fixed = TRUE))
lto <- config("LTO")
flags <- paste(config("CFLAGS"), if (nzchar(lto)) lto else "(no LTO)")
q <- function(x) encodeString(x, quote = "\"")
writeLines(
  sprintf(
    paste0(
      "{\"language\":%s,\"compiler\":%s,\"flags\":%s,",
      "\"dependencies\":{\"bench\":%s},",
      "\"r_home\":%s,\"dependency_library\":%s,\"mizu\":%s}"
    ),
    q(paste("R", getRversion())),
    q(compiler),
    q(flags),
    q(as.character(utils::packageVersion("bench"))),
    q(R.home()),
    q(dirname(find.package("bench"))),
    q(as.character(utils::packageVersion(
      "mizu",
      lib.loc = file.path(arm, "lib")
    )))
  ),
  file.path(arm, "toolchain.json")
)
