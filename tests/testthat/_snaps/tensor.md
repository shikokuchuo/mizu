# a tensor outside a list is an error, not a null pointer

    Code
      mizu_send(p$host, env)
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor in an environment, closure, pairlist or attribute at x)

# a peer that cannot read tensors is refused at send

    Code
      mizu_send(same$host, x)
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor, which the peer cannot read at x)

---

    Code
      mizu_send(same$host, list(x))
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor, which the peer cannot read at a list element)

---

    Code
      mizu_send(foreign$host, x)
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor, which the peer cannot read at x)

---

    Code
      mizu_send(foreign$host, list(a = 1, b = x))
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor, which the peer cannot read at x$b)

# a tensor that outlived its process is reported

    Code
      mizu_as_torch(x)
    Condition
      Error in `mizu_as_torch()`:
      ! `x` is a <mizu_tensor> whose memory is gone

---

    Code
      mizu_send(p$host, x)
    Condition
      Error:
      ! mizu: value is not portable to the peer (a tensor whose memory is gone at x)

---

    Code
      x
    Output
      <mizu_tensor: released>

---

    Code
      mizu_as_torch(1)
    Condition
      Error in `mizu_as_torch()`:
      ! `x` must be a <mizu_tensor>

# unsigned types torch lacks are refused by name

    Code
      mizu_as_torch(x)
    Condition
      Error in `mizu_as_torch()`:
      ! torch for R has no uint16 dtype

