# The torch half of the tensor send path, called from src/tensor_r.c. Every `$`
# on a torch tensor is an R7 dispatch, so each asks for as little as possible,
# and a `torch_*()` function is used wherever one does the same work.

tensor_meta <- function(x) {
  list(as.character(x$dtype), dim(x), x$device$type)
}

tensor_fill <- function(x, buffer, shape, dtype) {
  dst <- torch::torch_tensor_from_buffer(buffer, shape, dtype)
  # without this a source that requires grad would keep `dst` and its graph
  if (x$requires_grad) {
    x <- x$detach()
  }
  dst$copy_(x)
  NULL
}

# The clone has storage of its own that holds exactly the elements in order,
# which is all the buffer export of released torch reads correctly.
tensor_raw <- function(x) {
  torch::buffer_from_torch_tensor(
    torch::torch_clone(x, torch::torch_contiguous_format())
  )
}

tensor_same <- function(x, alias) x$is_set_to(alias)

#' Convert a Received Tensor to torch
#'
#' A tensor crosses a channel or a pool as itself: send a CPU `torch_tensor`
#' with [mizu_send()], pass one to [mizu_submit()] or return one from a task,
#' alone or as an element of a list. It arrives as a `mizu_tensor`, which needs
#' no tensor package to receive, hold or send on. `mizu_as_torch()` makes a
#' `torch_tensor` over the same memory, without a copy.
#'
#' A Python peer receives a `torch_tensor` as a `torch.Tensor`, and imports
#' torch when the first one arrives, which can take a few seconds.
#'
#' Only the values are sent, not the autograd graph: a tensor that requires grad
#' arrives with `requires_grad` `FALSE`.
#'
#' @section Shared memory:
#' A large tensor stays in the shared memory region it arrived in. The result
#' of `mizu_as_torch()` reads and writes that region directly, so an in-place
#' operation such as `$add_()` is seen by every other process that holds the
#' same tensor. mizu does not order those accesses: let one process write at a
#' time, and pass a message to hand the tensor over. Use `$clone()` for a
#' private copy.
#'
#' The region stays in use while the `mizu_tensor` or the tensor returned by
#' `mizu_as_torch()` is alive. A slice, view, transpose or `$detach()` of the
#' returned tensor does not keep the region: keep the returned tensor for as
#' long as you use one, or `$clone()` it.
#'
#' @section Sending a tensor on:
#' Sending the `mizu_tensor` again passes on a large tensor without copying it.
#' So does sending the tensor returned by `mizu_as_torch()`, and the receiver
#' then shares its memory: use `$clone()` to send a private copy. Any other
#' `torch_tensor` is copied, including a slice, view, transpose or `$detach()`
#' of the returned tensor, and the returned tensor itself once an operation
#' such as `$t_()` has changed its shape or layout in place. A tensor sent on
#' without a copy keeps its strides, and a copied `torch_tensor` arrives
#' contiguous.
#'
#' A Python peer receives a tensor as the type it was last sent as. To keep
#' that type, a list element or a task argument is copied if Python sent the
#' tensor on as another type than it was first sent as, such as a
#' `torch.Tensor` sent on as a numpy array. The tensor returned by
#' `mizu_as_torch()` is copied there if Python last sent it as a numpy array.
#'
#' A tensor is sent only as the value itself or as a list element. One held in
#' an environment, a closure or an attribute is an error. A function run by
#' [mizu_map()] can return tensors, but tensors in `.x` or in the arguments
#' passed on to the function are also an error.
#'
#' @param x a `mizu_tensor`, as received.
#'
#' @return A CPU `torch_tensor` that shares memory with `x`. It is an error if
#'   torch has no equivalent data type (`uint16`, `uint32` and `uint64`).
#'
#' @seealso [mizu_as_arrow()] for data frames and vectors.
#'
#' @examplesIf requireNamespace("torch", quietly = TRUE) && torch::torch_is_installed()
#' p <- mizu_pool(1)
#' x <- torch::torch_randn(200, 100)
#'
#' y <- mizu_collect(mizu_submit(p, x, x = x))
#' y
#' mizu_as_torch(y)$sum()
#'
#' mizu_pool_stop(p)
#'
#' @export
mizu_as_torch <- function(x) {
  parts <- .Call(mizu_tensor_export, x)
  if (!requireNamespace("torch", quietly = TRUE)) {
    stop(
      "the 'torch' package is required to convert a <mizu_tensor>",
      call. = FALSE
    )
  }
  shape <- parts[[3L]]
  strides <- parts[[4L]]
  span <- parts[[5L]]
  out <- if (is.null(span)) {
    torch::torch_tensor_from_buffer(parts[[1L]], shape, parts[[2L]])
  } else {
    torch::torch_as_strided(
      torch::torch_tensor_from_buffer(parts[[1L]], span, parts[[2L]]),
      shape,
      strides
    )
  }
  alias <- if (parts[[6L]]) torch::torch_as_strided(out, shape, strides)
  # not an attribute: torch's `$clone()` copies those, and would keep `x` too
  .Call(mizu_tensor_keep, out, x, alias)
}
