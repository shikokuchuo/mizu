#' Create a Channel and Spawn Its Peer
#'
#' Creates a shared-memory single-producer single-consumer channel, with one
#' lock-free ring per direction, and spawns a child R process connected to the
#' other end. The returned handle sends on the host-to-peer ring and receives on
#' the peer-to-host ring. Only a short join token (the suffix of the region
#' name) is passed to the child, as a command-line argument.
#'
#' `expr` is a quoted expression, not a closure. It captures nothing, and unlike
#' [mizu_submit()], mizu does not quote it for you. The peer evaluates it in a
#' fresh environment whose parent is the child's global environment, with `ch`
#' (the peer-side channel handle) as the only binding that mizu provides. The
#' expression must load any packages it needs. When the expression returns or
#' errors, the peer signals an orderly close and exits. An error message goes to
#' the child's standard error.
#'
#' Payloads interoperate with mori. A `mori::share()`d object anywhere inside a
#' payload is serialized as its short identifier through the mori hooks, and is
#' mapped zero-copy on the other side.
#'
#' The channel's two liveness lock files, which detect the death of either side,
#' are created in a per-platform directory: `/dev/shm` on Linux, and the
#' per-user temporary directory on macOS and Windows. The path is recorded in
#' the region, so both sides use the same files. The environment variable
#' `MIZU_LIVENESS_DIR`, read in the creating process, overrides the default.
#'
#' @param expr a quoted expression (for example `quote({ ... })`), evaluated
#'   in the peer process with `ch` bound to the peer-side channel handle.
#'   A single character string is instead UTF-8 source text in the peer's
#'   language, for a non-R peer spawned by a custom `launcher` (an R peer
#'   parses and evaluates it as R source).
#' @param ... These dots are for future extensions and must be empty.
#' @param capacity slots per ring. A power of two between 2 and 2^24.
#' @param slot_size bytes per slot. A power of two between 64 and 2^20. The
#'   inline payload budget is `slot_size - 16`. Payloads that serialize
#'   larger spill to the arena, and past it to a fresh region.
#' @param arena_size spill-arena bytes per direction. A multiple of 128, or 0 to
#'   disable (every spill then creates a region). This bounds the in-flight
#'   spill. An undersized arena falls back to creating a region per payload, and
#'   never errors.
#' @param spin `TRUE` makes the channel spin-wait: consumers never park and
#'   producers skip the wake check on publish. Use this only when the consumer
#'   never yields, because a spin-mode consumer that parks is never woken.
#' @param startup_timeout seconds to wait for the peer to attach and signal
#'   ready. On expiry, mizu releases the channel and raises
#'   `mizu_error_startup` (see [mizu_error]).
#' @param launcher a `function(token)` that spawns the peer process. For an R
#'   peer, it arranges for a process to call `mizu:::peer_main(token)`. The
#'   default [mizu_launcher()] spawns `Rscript` and propagates the `.libPaths()`
#'   of the host. Its `stdout` and `stderr` arguments direct the peer output,
#'   including the error message. A custom launcher must arrange the library
#'   paths itself. For a peer in another language (a source-string `expr`), it
#'   spawns a program that attaches with `token` and speaks the wire protocol,
#'   such as `python3 -m pymizu.child` for a Python peer. [mizu_py_launcher()]
#'   is the ready-made launcher for that case.
#'
#' @return A channel handle (class `"mizu_channel"`). Handles are
#'   process-private and do not survive `fork()`.
#'
#' @examples
#' ch <- mizu_channel(quote(
#'   repeat {
#'     x <- mizu_recv(ch, timeout = 30)
#'     if (inherits(x, "mizu_sentinel")) break
#'     mizu_send(ch, x)
#'   }
#' ))
#' mizu_send(ch, 42L)
#' mizu_recv(ch, timeout = 5)
#' mizu_close(ch)
#'
#' @export
mizu_channel <- function(
  expr,
  ...,
  capacity = 16384L,
  slot_size = 256L,
  arena_size = 4194304,
  spin = FALSE,
  startup_timeout = 30,
  launcher = mizu_launcher()
) {
  check_dots_empty(...)
  if (!is.language(expr) && !is_scalar_string(expr)) {
    stop(
      "mizu: expr must be a quoted expression (wrap it in quote()) or a ",
      "single source string (for a peer in another language)",
      call. = FALSE
    )
  }
  ch <- .Call(mizu_channel_create, expr, capacity, slot_size, arena_size, spin)
  # a channel that never came up is destroyed, not left to its finalizer —
  # on any error exit (launcher failure, interrupt), not just a timeout
  ok <- FALSE
  on.exit(if (!ok) .Call(mizu_channel_destroy, ch))
  token <- .Call(mizu_channel_suffix, ch)
  launcher(token)
  if (!.Call(mizu_channel_ready_wait, ch, startup_timeout)) {
    stop_startup("child", startup_timeout)
  }
  ok <- TRUE
  ch
}

#' Send and Receive over a Channel
#'
#' `mizu_send()` publishes a message to the peer. The message is visible as soon
#' as the call returns, with no separate flush step. `mizu_recv()` returns the
#' next message, and waits up to `timeout` seconds for it.
#'
#' Sends never block for ring space. Receives report every terminal state
#' as a class-tagged sentinel, not an error. Test for them with
#' `inherits(x, "mizu_sentinel")`, or with the specific classes:
#'
#' * `mizu_full` — the ring is full (send). Back off until the peer drains,
#'   or drop the message.
#' * `mizu_timeout` — no message arrived within `timeout` (recv).
#' * `mizu_closed` — the other side closed the channel. A receive drains all
#'   published messages before it reports this.
#' * `mizu_peer_gone` — the peer died without closing. Death is detected through
#'   the liveness lock that the kernel releases, as soon as the OS reports it. A
#'   receive drains first here too, since the published messages of a dead peer
#'   are complete and valid. Sticky once returned.
#'
#' `NULL` is a legal payload. Sentinels are ordinary values identified by their
#' class, never signalled conditions. [mizu_is_sentinel()] checks identity where
#' payloads are untrusted.
#'
#' `NULL` crosses as an immediate, with no serialization and no allocation on
#' receive. A length-1 character vector that fits the inline budget crosses with
#' a single byte copy, encoding mark preserved. Attribute-free non-ALTREP atomic
#' vectors, and `integer64` vectors whose only attribute is the class, take a
#' serialization-free path with a byte-identical round trip: inline within the
#' budget, and past it as bare bytes in the arena or a spill region. Other plain
#' values (attributed vectors, strings, lists, calls) cross as a compact binary
#' stream written and read without R's serializer. Anything else is
#' R-serialized. Mori-shared objects reduce to their identifiers through the
#' mori hooks.
#'
#' A pairlist sent on its own arrives as a pairlist. One nested in a list can
#' arrive as a plain list, depending on the size of the whole value. Use
#' [as.pairlist()] on the received element if the type matters.
#'
#' A NumPy or Arrow `int64` array from a Python peer arrives as an `integer64`
#' vector in bit64's layout, constructed without bit64. With bit64 loaded the
#' result is fully functional, and without it the bits round-trip but print as
#' raw doubles. The missing-value sentinel is shared in both directions: a
#' genuine `INT64_MIN` reads as `NA_integer64_` in R, and an `NA_integer64_`
#' arrives as `INT64_MIN` in Python.
#'
#' From a non-R peer, scalars, vectors, strings, lists, dictionaries, and
#' supported attributed values cross through the interchange format. A
#' pymizu-private codec or pickle stream is declined, and the receive raises a
#' classed `mizu_error_python_payload` error (see [mizu_error]). The declined
#' message is consumed, so the channel keeps flowing.
#'
#' Large payloads can arrive as zero-copy views over shared memory. A view is a
#' small R object that pins memory the garbage collector cannot see. To return
#' that memory promptly, the receive functions (and worker task boundaries) run
#' a minor garbage collection once 8 MiB of released view memory has
#' accumulated. Re-receiving the same region does not re-trigger it. This
#' is an occasional
#' pause of about 0.2 ms, the largest latency outlier in the system. Set
#' `options(mizu.gc_boundary)` (in bytes; `0` disables it) before loading the
#' package to tune the threshold.
#'
#' @param ch a channel handle from [mizu_channel()] (or the `ch` binding
#'   inside a peer expression).
#' @param x the payload: any R object.
#' @param timeout seconds to wait for a message before returning the
#'   `mizu_timeout` sentinel. `Inf` (the default) waits indefinitely;
#'   `0` does not wait.
#'
#' @return `mizu_send()` returns `TRUE` (invisibly) on success, or a
#'   sentinel otherwise. `mizu_recv()` returns the received payload or a
#'   sentinel.
#'
#' @examples
#' ch <- mizu_channel(quote(mizu_send(ch, mizu_recv(ch))))
#' mizu_send(ch, list(1, "a"))
#' mizu_recv(ch, timeout = 5)
#' mizu_close(ch)
#'
#' @export
mizu_send <- function(ch, x) invisible(.Call(mizu_channel_send, ch, x))

#' @rdname mizu_send
#' @export
mizu_recv <- function(ch, timeout = Inf) .Call(mizu_channel_recv, ch, timeout)

#' Batched Send and Receive
#'
#' At high message rates the cost of each R call matters.
#' `mizu_send_batch()` moves a list of payloads in a single `.Call` and
#' publishes them to the peer in one batched tail store.
#' `mizu_recv_batch()` drains up to `n` messages in a single park cycle and
#' a single batched head publication.
#'
#' @inheritParams mizu_send
#' @param xs a list of payloads.
#' @param n maximum number of messages to return.
#'
#' @return `mizu_send_batch()` returns the number of messages accepted. This is
#'   less than `length(xs)` when the ring filled or the channel closed midway.
#'   Send the next element with [mizu_send()] to learn which.
#'   `mizu_recv_batch()` waits for the first message like [mizu_recv()] and
#'   returns its sentinels on timeout, close, or peer death. It then returns a
#'   list of 1 to `n` already-published messages without waiting further. A
#'   batch that reaches a message it cannot read (a foreign Python payload)
#'   returns what it read before it, and the failure surfaces on the next
#'   receive, which raises as [mizu_recv()] does. The batch itself raises when
#'   the first message is the one declined.
#'
#' @examples
#' ch <- mizu_channel(quote(mizu_send_batch(ch, mizu_recv_batch(ch, 3L))))
#' mizu_send_batch(ch, list(1, 2, 3))
#' mizu_recv_batch(ch, 3L, timeout = 5)
#' mizu_close(ch)
#'
#' @export
mizu_send_batch <- function(ch, xs) .Call(mizu_channel_send_batch, ch, xs)

#' @rdname mizu_send_batch
#' @export
mizu_recv_batch <- function(ch, n = 256L, timeout = Inf) {
  .Call(mizu_channel_recv_batch, ch, n, timeout)
}

#' Close a Channel
#'
#' Signals close to the peer, then waits up to `timeout` seconds for the peer to
#' close (or die). The peer confirms only after it has finished reading its
#' messages, which is what makes it safe to release the resources held by sent
#' payloads. On that confirmation, all resources are released and the region
#' name is deleted. The handle is dead afterwards, and closing it again does
#' nothing. On timeout the handle stays usable, and the resources are released
#' at garbage collection, which runs the same check again.
#'
#' After either side signals close, sends on both sides return the
#' `mizu_closed` sentinel, and receives drain the remaining messages before
#' they return the same.
#'
#' @inheritParams mizu_send
#' @param timeout seconds to wait for the close of the peer.
#'
#' @return Invisibly, `TRUE` on a clean mutual close, `FALSE` on timeout
#'   (with a warning).
#'
#' @examples
#' ch <- mizu_channel(quote(mizu_send(ch, "done")))
#' mizu_recv(ch, timeout = 5)
#' mizu_close(ch)
#'
#' @export
mizu_close <- function(ch, timeout = 5) {
  ok <- .Call(mizu_channel_close, ch, timeout)
  if (ok) {
    # the rendezvous tears the handle down C-side; pending promises and a
    # handler get their terminal delivery here, once, in order
    notify_chan_flush_closed(ch)
  }
  if (!ok) {
    warning(
      "mizu: close timed out waiting for the peer; resources release ",
      "when the handle is garbage collected",
      call. = FALSE
    )
  }
  invisible(ok)
}

#' Check Whether the Channel Peer Is Alive
#'
#' Reports whether the peer process still holds its liveness lock, in
#' about a microsecond, without touching the rings. [mizu_recv()] and
#' [mizu_send()] report peer death automatically as `mizu_peer_gone`.
#' This function asks directly. A peer that closed the channel but still
#' runs counts as alive.
#'
#' @inheritParams mizu_send
#'
#' @return `TRUE` while the peer process is alive, `FALSE` after it dies.
#'   By then the survivor has deleted the channel's shared memory.
#'
#' @examples
#' ch <- mizu_channel(quote(mizu_recv(ch)))
#' mizu_alive(ch)
#' mizu_close(ch)
#'
#' @export
mizu_alive <- function(ch) .Call(mizu_channel_alive, ch)

#' Inspect a Channel
#'
#' A read-only snapshot of the channel region and the handle-local
#' counters: ring geometry and watermarks, the free-list and open
#' caches, and the notify signals sent to an armed async consumer.
#'
#' @inheritParams mizu_send
#'
#' @return A list with elements `name` (the platform region name, kept
#'   for debugging), `side`, `capacity`, `slot_size`, `arena_size`,
#'   `inline_max`, `spin`, `ready`, `closed`, `peer_pid`, `tx_sent`,
#'   `tx_published`, `tx_consumed`, `rx_consumed`, `rx_published`,
#'   `fl_entries`, `fl_hits`, `open_hits`, `open_misses`,
#'   `ledger_entries`, `zc_open_hits`, `zc_open_misses`, and
#'   `notify_sends`.
#'
#' @examples
#' ch <- mizu_channel(quote(mizu_recv(ch)))
#' mizu_channel_info(ch)
#' mizu_close(ch)
#'
#' @export
mizu_channel_info <- function(ch) .Call(mizu_channel_stat, ch)

# Rebuilds the region name from the compiled-in prefix plus the token (the
# name's suffix), attaches writable, validates the preamble, takes its liveness
# lock, points its death listener at the host, and materializes the staged
# expression *before* signalling ready — the host's mizu_channel frame holds
# the expression (and every region its identifiers name) alive exactly until
# then. The epilogue is the peer half of the close protocol.
peer_main <- function(token) {
  child_prologue()
  att <- .Call(mizu_channel_attach, token, NULL)
  ch <- att[[1L]]
  expr <- att[[2L]]
  # quit() runs no exit actions: the normal path signals close explicitly
  # below — this fires only on an abnormal unwinding (e.g. the err send in
  # the error handler itself failing), so the host still reads CLOSED
  on.exit(.Call(mizu_channel_close_signal, ch))
  .Call(mizu_channel_ready_set, ch, expr)
  env <- new.env(parent = globalenv())
  env[["ch"]] <- ch
  status <- 0L
  tryCatch(
    # a character drop is UTF-8 source text (MIZU_DROP_SOURCE); parse errors
    # are peer errors, an orderly close like an eval error
    eval(if (is.character(expr)) parse(text = expr) else expr, envir = env),
    error = function(e) {
      cat(
        "mizu peer error: ",
        conditionMessage(e),
        "\n",
        sep = "",
        file = stderr()
      )
      # the err stream crosses ahead of the close signal, whatever the
      # peer's language; a full ring drops it (the stderr line stands)
      .Call(mizu_channel_send_error, ch, e)
      status <<- 1L
    },
    interrupt = function(e) status <<- 2L
  )
  .Call(mizu_channel_close_signal, ch)
  quit(save = "no", status = status)
}
