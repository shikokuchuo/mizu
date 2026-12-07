# a REF slot with len past inline_max is rejected before reading

    Code
      mizu_recv(p[["host"]], 5)
    Condition
      Error:
      ! mizu: corrupt payload slot

# remote-leaf declines are corrupt-or-newer shaped

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — referenced region not found: '/mizu_dead_beef'

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — claims do not match the referenced region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — claims do not match the referenced region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — claims do not match the referenced region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

# remote-leaf header NA-claim rejections are corrupt-or-newer

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

# remote-leaf extraction revalidates the MIZL header and entry

    Code
      invisible(fx[["yb"]][[1L]])
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      invisible(fx[["yb"]][[1L]])
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

# remote-leaf identifier parse failures are corrupt-or-newer

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

---

    Code
      fx[["yb"]][[1L]]
    Condition
      Error:
      ! mizu: invalid MIZL remote leaf — corrupt or newer region

