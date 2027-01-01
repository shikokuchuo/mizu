# Channels

The main function is
[`mizu_channel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_channel.md).
It creates a two-way shared-memory channel, with one lock-free ring per
direction, and spawns a child R process connected to the other end. The
child evaluates a quoted expression with `ch` bound to its side of the
channel. Only a short join token is passed to the child on its command
line; all data crosses through the rings.

``` r

library(mizu)

ch <- mizu_channel(quote(
  repeat {
    x <- mizu_recv(ch, timeout = 30)
    if (inherits(x, "mizu_sentinel")) break
    mizu_send(ch, x * 2)
  }
))

mizu_send(ch, 21)
mizu_recv(ch, timeout = 5)
#> [1] 42
```

[`mizu_send()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send.md)
publishes a message to the peer, and it is visible as soon as the call
returns.
[`mizu_recv()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send.md)
returns the next message.
[`mizu_send_batch()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send_batch.md)
and
[`mizu_recv_batch()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send_batch.md)
move a whole list of messages in one call. Use them at rates where the
per-call overhead of R itself starts to matter.

A full ring, a timeout, an orderly close, and peer death are returned as
class-tagged sentinel values, not errors. A receive loop tests for them
with `inherits(x, "mizu_sentinel")`, or with the specific classes
`mizu_full`, `mizu_timeout`, `mizu_closed`, `mizu_peer_gone`.
[`mizu_is_sentinel()`](https://shikokuchuo.net/mizu/dev/reference/mizu_is_sentinel.md)
is the stricter test. It returns `TRUE` only for the sentinel objects
that mizu itself returned, since a class test cannot tell a terminal
state from a look-alike payload (a sentinel forwarded as a message
arrives as an ordinary copy). No call needs an error handler. If the
process at the other end dies, receives first drain the messages that it
already published, then report `mizu_peer_gone`. `mizu_alive(ch)`
reports at any time whether the peer still runs, without touching the
rings. `mizu_channel_info(ch)` returns a read-only snapshot of the
channel’s state: ring geometry and watermarks, the free-list and open
caches, and the notify signals sent.

[`mizu_close()`](https://shikokuchuo.net/mizu/dev/reference/mizu_close.md)
performs an orderly shutdown. It waits for the peer to finish reading
its messages before it releases the shared resources:

``` r

mizu_close(ch)
```

If the peer’s code raises an error, the error crosses as data: a receive
returns a `mizu_error_remote` condition object rather than signalling
it.
[`mizu_is_remote_error()`](https://shikokuchuo.net/mizu/dev/reference/mizu_is_remote_error.md)
tests for one,
[`conditionMessage()`](https://rdrr.io/r/base/conditions.html) leads
with the remote type, and `stop(x)` signals it in your own session:

``` r

ch <- mizu_channel(quote(stop("boom")))
x <- mizu_recv(ch, timeout = 5)
mizu_is_remote_error(x)
#> [1] TRUE
conditionMessage(x)
#> [1] "simpleError: boom"
mizu_close(ch)
```

The peer also prints the error to its standard error, which appears on
your console by default. The `launcher` argument controls how the peer
is spawned. The default
[`mizu_launcher()`](https://shikokuchuo.net/mizu/dev/reference/mizu_launcher.md)
takes `stdout` and `stderr` arguments, so
`launcher = mizu_launcher(stderr = "peer.log")` writes the error to a
file instead. The same launcher spawns the R workers of
[`mizu_pool()`](https://shikokuchuo.net/mizu/dev/reference/mizu_pool.md).

## Torch tensors

A CPU `torch_tensor` crosses a channel as itself, alone or as an element
of a list. It arrives as a backend-neutral `mizu_tensor`, so the
receiving process does not need torch.
[`mizu_as_torch()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_torch.md)
converts that descriptor to a `torch_tensor` over the same memory,
without copying:

``` r

ch <- mizu_channel(quote(mizu_send(ch, mizu_recv(ch))))

x <- torch::torch_ones(200, 100)
mizu_send(ch, x)
y <- mizu_recv(ch, timeout = 30)
y
#> <mizu_tensor: float32 [200, 100]>
mizu_as_torch(y)$sum()$item()
#> [1] 20000

mizu_close(ch)
```

Sent on its own, a tensor of 32 KB or more is written into shared memory
once and read in place; a smaller one crosses as one copy. Sending a
received `mizu_tensor` on unchanged moves no data. Neither does sending
the unchanged `torch_tensor` returned by
[`mizu_as_torch()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_torch.md).
Any other torch tensor is copied into a new region or message.

A large received tensor is writable shared memory, not a private copy.
Let one process write at a time and pass a message to hand it over, or
use `$clone()` for a private copy. Only the values cross, not the
autograd graph.

Tensors also cross as task arguments and results. The [Python
interop](https://shikokuchuo.net/mizu/dev/articles/interop.html#tensors)
article covers cross-language exchange, supported dtypes, strides, and
the tensors that do not cross.

## Promises and handlers

In an event-driven program (a Shiny app, an `httpuv` server, anything
built around an event loop), the channel can wait on a notify endpoint
instead of blocking. When the peer publishes, the endpoint wakes the
event loop, and `later` delivers the message on the main thread. There
is no polling and no extra thread. This needs the `later` package, and
`promises` for the promise forms.

[`mizu_recv_async()`](https://shikokuchuo.net/mizu/dev/reference/mizu_recv_async.md)
returns a promise without blocking. It resolves with the next message,
the same object a blocking
[`mizu_recv()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send.md)
would return, and rejects on close, peer death, or its own `timeout`
with a classed error that carries the sentinel’s class name.
[`mizu_recv_handler()`](https://shikokuchuo.net/mizu/dev/reference/mizu_recv_async.md)
is the stream form. It installs a function that the event loop calls
with each burst of messages, and `batch = TRUE` delivers each burst as
one list. Delivery is per burst, not per message. A promise costs tens
of microseconds of R work against about a microsecond of transport, so
use the batch handler for high message volumes. Every main-thread drain
is bounded per event-loop turn and re-scheduled, so a saturated ring
cannot starve the loop.

``` r

library(promises)
ch <- mizu_channel(quote(mizu_send(ch, mizu_recv(ch))))
mizu_recv_async(ch) %...>% print()
mizu_send(ch, 42L)
while (!later::loop_empty()) later::run_now(1) # pump the loop until the resolution lands
#> [1] 42
mizu_close(ch)
```

A channel can have only one of the two consumer forms at a time.
Installing a handler while promises are pending, or requesting a promise
while a handler is installed, is an error.
