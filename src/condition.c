/* Classed error conditions. Terminal failures a dependent can act on
   programmatically are signalled as structured R conditions — class
   c(<subclass>, "mizu_error", "error", "condition"), NULL call, fields over
   message parsing — via base::stop(cond), which longjmps out of the
   Rf_eval. R-level errors join the hierarchy through stop_mizu() in
   R/conditions.R; the class vectors are API. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "mizu.h"

/* Returns the condition with nf field slots after message / call left
   NULL for the caller to fill, UNPROTECTED — the caller PROTECTs at the
   call site (nothing allocates between). */
static SEXP mizu_cond_msg(const char *subclass, const char **fnames, int nf,
                         const char *msg) {
  SEXP cond = PROTECT(Rf_allocVector(VECSXP, 2 + nf));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, 2 + nf));
  SET_VECTOR_ELT(cond, 0, Rf_mkString(msg));
  SET_STRING_ELT(names, 0, Rf_mkChar("message"));
  SET_STRING_ELT(names, 1, Rf_mkChar("call"));
  for (int i = 0; i < nf; i++)
    SET_STRING_ELT(names, 2 + i, Rf_mkChar(fnames[i]));
  Rf_setAttrib(cond, R_NamesSymbol, names);
  const int sub = strcmp(subclass, "mizu_error") != 0;
  SEXP klass = PROTECT(Rf_allocVector(STRSXP, 3 + sub));
  if (sub) SET_STRING_ELT(klass, 0, Rf_mkChar(subclass));
  SET_STRING_ELT(klass, sub, Rf_mkChar("mizu_error"));
  SET_STRING_ELT(klass, sub + 1, Rf_mkChar("error"));
  SET_STRING_ELT(klass, sub + 2, Rf_mkChar("condition"));
  Rf_setAttrib(cond, R_ClassSymbol, klass);
  UNPROTECT(3);                    /* cond, names, klass */
  return cond;
}

static SEXP mizu_cond(const char *subclass, const char **fnames, int nf,
                     const char *fmt, va_list ap) {
  char msg[1024];
  vsnprintf(msg, sizeof(msg), fmt, ap);
  return mizu_cond_msg(subclass, fnames, nf, msg);
}

NORET void mizu_cond_signal(SEXP cond) {
  SEXP call = PROTECT(Rf_lang2(Rf_install("stop"), cond));
  Rf_eval(call, R_BaseEnv);        /* no return */
  Rf_error("mizu: condition not signalled");
}

/* Preserve a pre-existing "index" field as "mizu_map_index" ahead of
   mizu_cond_set_index's replace-in-place (the collect_any / collect_all
   position stamp): a foreign map error's element index rides "index" and
   would otherwise be silently overwritten. The condition is a fresh
   collect-time build, so the rename mutates in place. */
void mizu_cond_preserve_index(SEXP cond) {
  SEXP names = Rf_getAttrib(cond, R_NamesSymbol);
  if (TYPEOF(names) != STRSXP) return;
  R_xlen_t n = XLENGTH(cond), nn = XLENGTH(names);
  R_xlen_t m = n < nn ? n : nn;
  R_xlen_t idx = -1;
  for (R_xlen_t i = 0; i < m; i++) {
    SEXP nm = STRING_ELT(names, i);
    if (nm == NA_STRING) continue;
    if (strcmp(CHAR(nm), "mizu_map_index") == 0) return;
    if (strcmp(CHAR(nm), "index") == 0) idx = i;
  }
  if (idx < 0) return;
  SET_STRING_ELT(names, idx, Rf_mkChar("mizu_map_index"));
}

/* Set a named field on a condition list with `$<-` semantics: replace in
   place when the name is present, else append one element (attributes,
   class included, carried over). Returns the condition UNPROTECTED — the
   caller PROTECTs at the call site (nothing allocates between). */
SEXP mizu_cond_set_field(SEXP cond, const char *field, SEXP value) {
  PROTECT(cond);
  PROTECT(value);
  SEXP names = Rf_getAttrib(cond, R_NamesSymbol);
  R_xlen_t n = XLENGTH(cond);
  R_xlen_t nn = TYPEOF(names) == STRSXP ? XLENGTH(names) : 0;
  R_xlen_t m = n < nn ? n : nn;
  for (R_xlen_t i = 0; i < m; i++) {
    SEXP nm = STRING_ELT(names, i);
    if (nm != NA_STRING && strcmp(CHAR(nm), field) == 0) {
      SET_VECTOR_ELT(cond, i, value);
      UNPROTECT(2);
      return cond;
    }
  }
  PROTECT(names);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, n + 1));
  SEXP onames = PROTECT(Rf_allocVector(STRSXP, n + 1));
  for (R_xlen_t i = 0; i < n; i++) {
    SET_VECTOR_ELT(out, i, VECTOR_ELT(cond, i));
    SET_STRING_ELT(onames, i, i < nn ? STRING_ELT(names, i) : R_BlankString);
  }
  SET_VECTOR_ELT(out, n, value);
  SET_STRING_ELT(onames, n, Rf_mkChar(field));
  Rf_setAttrib(out, R_NamesSymbol, onames);
  Rf_copyMostAttrib(cond, out);
  UNPROTECT(5);                  /* cond, value, names, out, onames */
  return out;
}

/* Returns the condition UNPROTECTED — the caller PROTECTs at the call site
   (nothing allocates between). */
SEXP mizu_cond_set_index(SEXP cond, int index) {
  SEXP value = PROTECT(Rf_ScalarInteger(index));
  SEXP out = mizu_cond_set_field(cond, "index", value);
  UNPROTECT(1);
  return out;
}

/* The building half of mizu_stop: the condition, UNPROTECTED — the caller
   PROTECTs at the call site (nothing allocates between). */
SEXP mizu_cond_make(const char *subclass, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  SEXP cond = mizu_cond(subclass, NULL, 0, fmt, ap);
  va_end(ap);
  return cond;
}

NORET void mizu_stop(const char *subclass, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  SEXP cond = PROTECT(mizu_cond(subclass, NULL, 0, fmt, ap));
  va_end(ap);
  mizu_cond_signal(cond);
  UNPROTECT(1);                  /* unreachable: mizu_cond_signal is NORET */
}

/* The box's class vector, interned at load: the collect veneer branches on
   identity with it (mizu_caught_check), so a task value merely carrying
   the "mizu_caught" class — its class vector rebuilt by the payload read —
   collects verbatim instead of being mistaken for a caught outcome. */
static SEXP mizu_caught_class;

void mizu_cond_init(void) {
  mizu_caught_class = Rf_mkString("mizu_caught");
  R_PreserveObject(mizu_caught_class);
}

/* Provenance, not class (the mizu_sentinel_check discipline): TRUE only for
   a box this file built. */
int mizu_caught_check(SEXP x) {
  return Rf_getAttrib(x, R_ClassSymbol) == mizu_caught_class;
}

/* Sentinel-mode wrap: the condition boxed in a length-1 list of class
   "mizu_caught", so a collect loop branches on class instead of arming a
   tryCatch handler. Only C wraps — a task value that is itself a
   condition comes back bare and is never mistaken for one. */
SEXP mizu_caught(SEXP cond) {
  PROTECT(cond);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 1));
  SET_VECTOR_ELT(out, 0, cond);
  Rf_setAttrib(out, R_ClassSymbol, mizu_caught_class);
  UNPROTECT(2);
  return out;
}

SEXP mizu_caught_cond(const char *subclass, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  SEXP cond = PROTECT(mizu_cond(subclass, NULL, 0, fmt, ap));
  va_end(ap);
  SEXP out = mizu_caught(cond);
  UNPROTECT(1);
  return out;
}

NORET void mizu_stop_shm(double bytes, const char *fmt, ...) {
  static const char *fnames[] = { "bytes" };
  va_list ap;
  va_start(ap, fmt);
  SEXP cond = PROTECT(mizu_cond("mizu_error_shm", fnames, 1, fmt, ap));
  va_end(ap);
  SET_VECTOR_ELT(cond, 2, Rf_ScalarReal(bytes));
  mizu_cond_signal(cond);
  UNPROTECT(1);                  /* unreachable: mizu_cond_signal is NORET */
}

static SEXP mizu_cond_died(int slot, double pid, const char *fmt,
                          va_list ap) {
  static const char *fnames[] = { "slot", "pid" };
  SEXP cond = PROTECT(mizu_cond("mizu_error_worker_died", fnames, 2, fmt,
                                ap));
  SET_VECTOR_ELT(cond, 2, Rf_ScalarInteger(slot < 0 ? NA_INTEGER : slot));
  SET_VECTOR_ELT(cond, 3, Rf_ScalarReal(pid <= 0 ? NA_REAL : pid));
  UNPROTECT(1);
  return cond;   /* UNPROTECTED: the caller PROTECTs at the call site */
}

/* The channel's foreign-payload decline record: one message, built once at
   load and interned (mizu_channel_init) — a constructor call per decline
   would allocate inside the read hook for a message that never changes.
   Returns the condition UNPROTECTED for the init caller to preserve. */
SEXP mizu_cond_python_payload(void) {
  return mizu_cond_msg(
    "mizu_error_python_payload", NULL, 0,
    "mizu: a payload an R reader cannot interpret (a language-private stream) - send values from the portable interchange subset"
  );
}

/* A plain error, not a classed one: a foreign payload is misuse of the
   channel, not a transport state. */
NORET void mizu_stop_python_payload(void) {
  Rf_error(
    "mizu: a payload an R reader cannot interpret (a language-private stream) - send values from the portable interchange subset"
  );
}

/* The foreign-handle send-time decline: the interop writer's size pass
   found the first non-portable node, and a private stream would be
   unreadable by that peer by definition, so the value cannot cross —
   named with the walk's path, the reason, and where a one-line rewrite
   exists the remedy. */
NORET void mizu_stop_not_portable(const char *path, const char *reason,
                                  const char *remedy) {
  static const char *fnames[] = { "path", "reason", "remedy" };
  char msg[1024];
  snprintf(msg, sizeof msg, "mizu: value is not portable to the peer "
           "(%s at %s)", reason, path);
  SEXP cond = PROTECT(mizu_cond_msg("mizu_error_not_portable", fnames, 3,
                                    msg));
  SET_VECTOR_ELT(cond, 2, Rf_mkString(path));
  SET_VECTOR_ELT(cond, 3, Rf_mkString(reason));
  SET_VECTOR_ELT(cond, 4,
                 remedy != NULL && remedy[0] != '\0' ?
                   Rf_mkString(remedy) : Rf_allocVector(STRSXP, 0));
  mizu_cond_signal(cond);
  UNPROTECT(1);                  /* unreachable: mizu_cond_signal is NORET */
}

SEXP mizu_caught_died(int slot, double pid, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  SEXP cond = PROTECT(mizu_cond_died(slot, pid, fmt, ap));
  va_end(ap);
  SEXP out = mizu_caught(cond);
  UNPROTECT(1);
  return out;
}

/* Task-error transport conditions (the pool's ERR publish path). The caught
   condition never crosses itself: a hostile field — an environment whose
   graph holds a connection, an external pointer, a pathologically deep
   tree — would raise or zombie inside staging, and a raise at publish is
   infrastructure failure (the worker exits; the collector misattributes
   the cause as mizu_error_worker_died). Flatten instead, into a condition
   that is safe by construction:

   - Fields are read directly off the condition: message, call, the named
     elements. No conditionMessage / conditionCall — user methods can
     raise, and no user code runs on this path (what makes R_UnwindProtect
     unnecessary).
   - The message crosses when it is a length-1 string — translated to
     UTF-8, truncated at a character boundary past its budget share (half
     the whole-condition budget, so call and fields keep room) — else a
     fixed fallback. The class attribute crosses verbatim. A caught
     condition that is not a VECSXP (stop can signal any classed object)
     flattens to the fallback message with its class carried and no fields.
   - a map element index crosses first, then a condition-valued parent is
     recursively flattened, then call, then the other named fields. A call
     that does not fit is retried as a function-only call. The codec writer
     is total — it emits a stream or fails cleanly — so the codec attempt is
     the safety check, with no separate walker.
     Retention priority: message, map index, parent, call, fields in order,
     dropped_fields. Parent recursion shares the codec's depth bound. No
     per-field cap: one field may use the whole remaining budget; later
     fields drop-and-name on overflow. Elements without a name cannot be
     named there and drop silently.
   - Everything spends from the one budget — the target result slot's
     inline budget — so the transport condition stages INLINE and the
     publish cannot fail. One verification pass closes assembly; on
     overflow the terminal fallback (fallback message, no call, no fields,
     dropped_fields retained) is a handful of bytes and fits wherever a
     classed condition fits at all. */

#define MIZU_COND_FALLBACK "mizu: task error (untransportable condition)"

enum { COND_SKIP, COND_CANDIDATE, COND_KEPT, COND_PARENT };

/* Returns a CHARSXP. */
static SEXP mizu_cond_message(SEXP cond, size_t share) {
  SEXP msg = R_NilValue;
  if (TYPEOF(cond) == VECSXP) {
    SEXP names = Rf_getAttrib(cond, R_NamesSymbol);
    if (TYPEOF(names) == STRSXP) {
      R_xlen_t n = XLENGTH(cond);
      if (n > XLENGTH(names)) n = XLENGTH(names);
      for (R_xlen_t i = 0; i < n; i++) {
        SEXP nm = STRING_ELT(names, i);
        if (nm != NA_STRING && strcmp(CHAR(nm), "message") == 0) {
          SEXP m = VECTOR_ELT(cond, i);
          if (TYPEOF(m) == STRSXP && XLENGTH(m) == 1 &&
              STRING_ELT(m, 0) != NA_STRING)
            msg = STRING_ELT(m, 0);
          break;
        }
      }
    }
  }
  if (msg == R_NilValue) return Rf_mkChar(MIZU_COND_FALLBACK);
  cetype_t ce = Rf_getCharCE(msg);
  if (ce != CE_BYTES) {
    /* translate to UTF-8 so the boundary truncation below is valid; the
       translated bytes are re-interned before any allocation */
    msg = Rf_mkCharCE(Rf_translateCharUTF8(msg), CE_UTF8);
    ce = CE_UTF8;
  }
  if ((size_t) LENGTH(msg) <= share) return msg;
  PROTECT(msg);                           /* pins CHAR(msg) over the copy */
  int len = (int) share;
  const char *p = CHAR(msg);
  if (ce != CE_BYTES)
    while (len > 0 && (p[len] & 0xC0) == 0x80) len--;   /* UTF-8 boundary */
  SEXP out = Rf_mkCharLenCE(p, len, ce);
  UNPROTECT(1);
  return out;
}

/* COND_PARENT substitutes the recursively flattened parent for the original
   field. Returns the condition UNPROTECTED — the caller PROTECTs at the call
   site (nothing allocates between). */
static SEXP mizu_cond_build(SEXP msg, SEXP cond, SEXP names,
                            const unsigned char *mark, R_xlen_t n,
                            R_xlen_t call_idx, SEXP call, SEXP dropped,
                            R_xlen_t ndrop, SEXP parent, SEXP klass) {
  R_xlen_t nkeep = 0;
  for (R_xlen_t i = 0; i < n; i++)
    if (mark[i] >= COND_KEPT) nkeep++;
  R_xlen_t outn = 1 + (call_idx >= 0 ? 1 : 0) + nkeep + (ndrop > 0 ? 1 : 0);
  SEXP flat = PROTECT(Rf_allocVector(VECSXP, outn));
  SEXP fnames = PROTECT(Rf_allocVector(STRSXP, outn));
  R_xlen_t k = 0;
  SEXP msgs = Rf_allocVector(STRSXP, 1);
  SET_STRING_ELT(msgs, 0, msg);
  SET_VECTOR_ELT(flat, k, msgs);
  SET_STRING_ELT(fnames, k, Rf_mkChar("message"));
  k++;
  if (call_idx >= 0) {
    SET_VECTOR_ELT(flat, k, call);
    SET_STRING_ELT(fnames, k, Rf_mkChar("call"));
    k++;
  }
  for (R_xlen_t i = 0; i < n; i++) {
    if (mark[i] < COND_KEPT) continue;
    SET_VECTOR_ELT(
      flat, k, mark[i] == COND_PARENT ? parent : VECTOR_ELT(cond, i)
    );
    SET_STRING_ELT(fnames, k, STRING_ELT(names, i));
    k++;
  }
  if (ndrop > 0) {
    SEXP df = Rf_allocVector(STRSXP, ndrop);
    for (R_xlen_t i = 0; i < ndrop; i++)
      SET_STRING_ELT(df, i, STRING_ELT(dropped, i));
    SET_VECTOR_ELT(flat, k, df);
    SET_STRING_ELT(fnames, k, Rf_mkChar("dropped_fields"));
    k++;
  }
  Rf_setAttrib(flat, R_NamesSymbol, fnames);
  Rf_classgets(flat, klass);
  UNPROTECT(2);                    /* flat, fnames */
  return flat;
}

/* The exact codec-framing base cost of a flattened condition: magic(1) +
   tag(1) + length(8) + attribute count(4) = 14; each attribute its name
   string (13) + STRSXP scaffold (9); each condition element its name
   (8 + bytes) + node (its stream size less the magic byte). The class
   vector's two strings and the message element are unconditional. */
static size_t cond_budget_base(SEXP klass, SEXP msg) {
  size_t spent = 14 + 22 + 22;
  for (R_xlen_t i = 0; i < XLENGTH(klass); i++)
    spent += 8 + (size_t) LENGTH(STRING_ELT(klass, i));
  return spent + (8 + 7) + (9 + 8 + (size_t) LENGTH(msg));   /* message */
}

/* The dropped_fields fit: the element name (8 + 14) + STRSXP scaffold (9),
   then as many dropped names in order as the remaining budget admits,
   each its element cost (8 + bytes). */
static R_xlen_t cond_fit_dropped(SEXP dropped, R_xlen_t ndrop, size_t spent,
                                 size_t budget) {
  size_t dcost = (8 + 14) + 9;
  R_xlen_t dfit = 0;
  for (R_xlen_t i = 0; i < ndrop; i++) {
    size_t c = 8 + (size_t) LENGTH(STRING_ELT(dropped, i));
    if (spent + dcost + c > budget) break;
    dcost += c;
    dfit++;
  }
  return dfit;
}

/* Flatten a caught task condition for the ERR publish; budget is the
   target result slot's inline budget. Returns the transport condition
   UNPROTECTED — nothing allocates between the last internal allocation
   and return, so the caller's immediate PROTECT is safe. */
static SEXP mizu_condition_flatten_depth(SEXP cond, size_t budget,
                                         unsigned depth) {
  R_CheckStack();
  SEXP msg = PROTECT(mizu_cond_message(cond, budget / 2));
  SEXP klass = Rf_getAttrib(cond, R_ClassSymbol);
  if (TYPEOF(klass) != STRSXP || XLENGTH(klass) == 0) {
    klass = PROTECT(Rf_allocVector(STRSXP, 2));
    SET_STRING_ELT(klass, 0, Rf_mkChar("error"));
    SET_STRING_ELT(klass, 1, Rf_mkChar("condition"));
  } else {
    PROTECT(klass);
  }

  /* the named elements of a VECSXP condition; anything else carries none */
  SEXP names = R_NilValue;
  R_xlen_t n = 0;
  if (TYPEOF(cond) == VECSXP) {
    SEXP nm = Rf_getAttrib(cond, R_NamesSymbol);
    if (TYPEOF(nm) == STRSXP) {
      names = nm;
      n = XLENGTH(cond);
      if (n > XLENGTH(names)) n = XLENGTH(names);
    }
  }

  SEXP mark = PROTECT(Rf_allocVector(RAWSXP, n > 0 ? n : 1));
  unsigned char *mk = RAW(mark);
  memset(mk, COND_SKIP, (size_t) (n > 0 ? n : 1));
  SEXP dropped = PROTECT(Rf_allocVector(STRSXP, n + 1));
  R_xlen_t ndrop = 0;
  PROTECT_INDEX parent_ipx;
  SEXP parent = R_NilValue;
  PROTECT_WITH_INDEX(parent, &parent_ipx);
  PROTECT_INDEX call_ipx;
  SEXP call = R_NilValue;
  PROTECT_WITH_INDEX(call, &call_ipx);

  /* classify: the first "message" feeds the message element; map index,
     "call" and a condition-valued "parent" are vetted ahead of the fields */
  R_xlen_t call_idx = -1;
  R_xlen_t parent_idx = -1;
  R_xlen_t map_index_idx = -1;
  int msg_seen = 0;
  int parent_seen = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP nm = STRING_ELT(names, i);
    if (nm == NA_STRING || LENGTH(nm) == 0) continue;
    const char *s = CHAR(nm);
    if (!msg_seen && strcmp(s, "message") == 0) {
      msg_seen = 1;
    } else if (call_idx < 0 && strcmp(s, "call") == 0) {
      call_idx = i;
    } else if (map_index_idx < 0 && strcmp(s, "mizu_map_index") == 0) {
      map_index_idx = i;
    } else if (!parent_seen && strcmp(s, "parent") == 0) {
      parent_seen = 1;
      if (Rf_inherits(VECTOR_ELT(cond, i), "condition")) {
        parent_idx = i;
      } else {
        mk[i] = COND_CANDIDATE;
      }
    } else {
      mk[i] = COND_CANDIDATE;
    }
  }

  size_t spent = cond_budget_base(klass, msg);

  if (map_index_idx >= 0) {
    SEXP nm = STRING_ELT(names, map_index_idx);
    size_t ns = mizu_codec_write(NULL, 0, VECTOR_ELT(cond, map_index_idx));
    size_t cost = (8 + (size_t) LENGTH(nm)) + (ns != 0 ? ns - 1 : 0);
    if (ns != 0 && spent + cost <= budget) {
      spent += cost;
      mk[map_index_idx] = COND_KEPT;
    } else {
      SET_STRING_ELT(dropped, ndrop++, nm);
    }
  }
  if (parent_idx >= 0) {
    const size_t overhead = (8 + 6) - 1;
    if (depth + 1 < MIZU_CODEC_MAXDEPTH && spent < budget &&
        budget - spent > overhead) {
      REPROTECT(
        parent = mizu_condition_flatten_depth(
          VECTOR_ELT(cond, parent_idx), budget - spent - overhead, depth + 1
        ),
        parent_ipx
      );
    }
    size_t ns = parent == R_NilValue ? 0 : mizu_codec_write(NULL, 0, parent);
    size_t cost = (8 + 6) + (ns != 0 ? ns - 1 : 0);
    if (ns != 0 && spent + cost <= budget) {
      spent += cost;
      mk[parent_idx] = COND_PARENT;
    } else {
      SET_STRING_ELT(dropped, ndrop++, Rf_mkChar("parent"));
    }
  }
  int have_call = 0;
  if (call_idx >= 0) {
    SEXP original = VECTOR_ELT(cond, call_idx);
    size_t ns = mizu_codec_write(NULL, 0, original);
    size_t cost = (8 + 4) + (ns != 0 ? ns - 1 : 0);
    if (ns != 0 && spent + cost <= budget) {
      call = original;
      spent += cost;
      have_call = 1;
    } else if (TYPEOF(original) == LANGSXP && TYPEOF(CAR(original)) == SYMSXP) {
      REPROTECT(call = Rf_lang1(CAR(original)), call_ipx);
      ns = mizu_codec_write(NULL, 0, call);
      cost = (8 + 4) + (ns != 0 ? ns - 1 : 0);
      if (ns != 0 && spent + cost <= budget) {
        spent += cost;
        have_call = 1;
      }
    }
    if (!have_call) {
      SET_STRING_ELT(dropped, ndrop++, Rf_mkChar("call"));
    }
  }
  for (R_xlen_t i = 0; i < n; i++) {
    if (mk[i] != COND_CANDIDATE) continue;
    SEXP nm = STRING_ELT(names, i);
    size_t ns = mizu_codec_write(NULL, 0, VECTOR_ELT(cond, i));
    size_t cost = (8 + (size_t) LENGTH(nm)) + (ns != 0 ? ns - 1 : 0);
    if (ns != 0 && spent + cost <= budget) {
      spent += cost;
      mk[i] = COND_KEPT;
    } else {
      SET_STRING_ELT(dropped, ndrop++, nm);
    }
  }

  R_xlen_t dfit = cond_fit_dropped(dropped, ndrop, spent, budget);

  SEXP flat = PROTECT(mizu_cond_build(msg, cond, names, mk, n,
                                      have_call ? call_idx : (R_xlen_t) -1,
                                      call, dropped, dfit, parent, klass));

  /* the verification pass: the exact whole-condition size against the
     budget. */
  size_t total = mizu_codec_write(NULL, 0, flat);
  if (total == 0 || total > budget) {
    UNPROTECT(1);                /* flat */
    SEXP fmsg = PROTECT(Rf_mkChar(MIZU_COND_FALLBACK));
    size_t fspent = cond_budget_base(klass, fmsg);
    R_xlen_t fdfit = cond_fit_dropped(dropped, ndrop, fspent, budget);
    flat = PROTECT(mizu_cond_build(fmsg, cond, names, mk, 0, -1, call,
                                   dropped, fdfit, parent, klass));
    UNPROTECT(8); /* msg, klass, mark, dropped, parent, call, fmsg, flat */
    return flat;
  }
  UNPROTECT(7);       /* msg, klass, mark, dropped, parent, call, flat */
  return flat;
}

SEXP mizu_condition_flatten(SEXP cond, size_t budget) {
  return mizu_condition_flatten_depth(cond, budget, 0);
}
