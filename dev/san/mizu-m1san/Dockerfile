# R-devel under clang ASan+UBSan: a Linux stand-in for CRAN's M1-SAN check.
# The R revision is pinned so a fallback cannot silently change the toolchain.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
ARG R_REVISION=90804
RUN apt-get update && apt-get install -y --no-install-recommends \
      clang libclang-rt-18-dev gfortran make perl python3 subversion curl \
      ca-certificates xz-utils pkg-config cmake libssl-dev \
      libpcre2-dev zlib1g-dev libbz2-dev liblzma-dev libreadline-dev \
      libcurl4-openssl-dev libicu-dev libxml2-dev libtirpc-dev libzstd-dev \
    && rm -rf /var/lib/apt/lists/*
RUN test -n "$R_REVISION" && \
    svn export -q -r"$R_REVISION" https://svn.r-project.org/R/trunk /R-devel
RUN printf '%s\n' \
      'CC="clang -fsanitize=address,undefined -shared-libasan"' \
      'CXX="clang++ -fsanitize=address,undefined -shared-libasan"' \
      > /R-devel/config.site
RUN arch=$(uname -m) && \
    runtime=$(clang -print-file-name="libclang_rt.asan-$arch.so") && \
    test -f "$runtime" && dirname "$runtime" \
      > /etc/ld.so.conf.d/clang-rt.conf && ldconfig
RUN printf '%s\n' "Revision: $R_REVISION" \
      'Last Changed Date: 2026-10-30 00:00:00 +0000 (Fri, 30 Oct 2026)' \
      > /R-devel/SVNINFO
WORKDIR /R-devel
RUN ./configure --without-x --without-recommended-packages && \
    make -j"$(nproc)" && make install
RUN apt-get update && apt-get install -y --no-install-recommends libuv1-dev llvm-18 \
    && ln -sf /usr/bin/llvm-symbolizer-18 /usr/local/bin/llvm-symbolizer \
    && rm -rf /var/lib/apt/lists/*
ENV LANG=C.UTF-8 LC_ALL=C.UTF-8 ASAN_SYMBOLIZER_PATH=/usr/local/bin/llvm-symbolizer
# clang 18's SVE backend fails on Arrow's runtime-dispatched kernels.
RUN EXTRA_CMAKE_FLAGS="-DARROW_RUNTIME_SIMD_LEVEL=NONE" R -q -e 'options(repos = c(CRAN = "https://cloud.r-project.org"), \
      Ncpus = max(1L, parallel::detectCores() - 2L)); \
      pkgs <- c("testthat", "bit64", "rlang", "later", "promises", "nanoarrow", "arrow", "quarto"); \
      install.packages(pkgs); \
      stopifnot(all(vapply(pkgs, requireNamespace, logical(1), quietly = TRUE))); \
      try(install.packages("mori"))'
