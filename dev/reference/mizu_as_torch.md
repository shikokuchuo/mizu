# Convert a Received Tensor to torch

A tensor crosses a channel or a pool as itself: send a CPU
`torch_tensor` with
[`mizu_send()`](https://shikokuchuo.net/mizu/dev/reference/mizu_send.md),
pass one to
[`mizu_submit()`](https://shikokuchuo.net/mizu/dev/reference/mizu_submit.md)
or return one from a task, alone or as an element of a list. It arrives
as a `mizu_tensor`, which needs no tensor package to receive, hold or
send on. `mizu_as_torch()` makes a `torch_tensor` over the same memory,
without a copy.

## Usage

``` r
mizu_as_torch(x)
```

## Arguments

- x:

  a `mizu_tensor`, as received.

## Value

A CPU `torch_tensor` that shares memory with `x`. It is an error if
torch has no equivalent data type (`uint16`, `uint32` and `uint64`).

## Details

A Python peer receives a `torch_tensor` as a `torch.Tensor`, and imports
torch when the first one arrives, which can take a few seconds.

Only the values are sent, not the autograd graph: a tensor that requires
grad arrives with `requires_grad` `FALSE`.

## Shared memory

A large tensor stays in the shared memory region it arrived in. The
result of `mizu_as_torch()` reads and writes that region directly, so an
in-place operation such as `$add_()` is seen by every other process that
holds the same tensor. mizu does not order those accesses: let one
process write at a time, and pass a message to hand the tensor over. Use
`$clone()` for a private copy.

The region stays in use while the `mizu_tensor` or the tensor returned
by `mizu_as_torch()` is alive. A slice, view, transpose or `$detach()`
of the returned tensor does not keep the region: keep the returned
tensor for as long as you use one, or `$clone()` it.

## Sending a tensor on

Sending the `mizu_tensor` again passes on a large tensor without copying
it. So does sending the tensor returned by `mizu_as_torch()`, and the
receiver then shares its memory: use `$clone()` to send a private copy.
Any other `torch_tensor` is copied, including a slice, view, transpose
or `$detach()` of the returned tensor, and the returned tensor itself
once an operation such as `$t_()` has changed its shape or layout in
place. A tensor sent on without a copy keeps its strides, and a copied
`torch_tensor` arrives contiguous.

A Python peer receives a tensor as the type it was last sent as. To keep
that type, a list element or a task argument is copied if Python sent
the tensor on as another type than it was first sent as, such as a
`torch.Tensor` sent on as a numpy array. The tensor returned by
`mizu_as_torch()` is copied there if Python last sent it as a numpy
array.

A tensor is sent only as the value itself or as a list element. One held
in an environment, a closure or an attribute is an error. A function run
by
[`mizu_map()`](https://shikokuchuo.net/mizu/dev/reference/mizu_map.md)
can return tensors, but tensors in `.x` or in the arguments passed on to
the function are also an error.

## See also

[`mizu_as_arrow()`](https://shikokuchuo.net/mizu/dev/reference/mizu_as_arrow.md)
for data frames and vectors.

## Examples

``` r
p <- mizu_pool(1)
x <- torch::torch_randn(200, 100)

y <- mizu_collect(mizu_submit(p, x, x = x))
y
#> <mizu_tensor: float32 [200, 100]>
mizu_as_torch(y)$sum()
#> torch_tensor
#> 1.1646013259887695
#> [ CPUFloatType{} ]

mizu_pool_stop(p)
```
