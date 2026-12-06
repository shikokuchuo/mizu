# kill_hard rejects invalid process IDs

    Code
      kill_hard(c(0L, -1L))
    Condition
      Error:
      ! pid must contain only positive integer process IDs

---

    Code
      kill_hard(NA_real_)
    Condition
      Error:
      ! pid must contain only positive integer process IDs

---

    Code
      kill_hard(1.5)
    Condition
      Error:
      ! pid must contain only positive integer process IDs

---

    Code
      kill_hard("1")
    Condition
      Error:
      ! pid must contain only positive integer process IDs

