/* The 'I' interchange codec, R half: the value walk (what qualifies, in
   what order) and the builder (native allocation per item) over the
   core's byte-level half — the validating pull cursor (mizu_ix_*) and
   the dual-form emit helpers (mizu_ix_put_*), so the wire grammar itself
   has exactly one implementation. DESIGN.md's Interchange codec section
   is the byte authority.

   The size and write passes are deterministic; a decline, arithmetic
   overflow or short write rejects rather than publishing a partial stream.
   ALTREP values cross by value (compact sequences are never expanded on
   the sender — *_GET_REGION computes them in place), and strings cross as
   UTF-8 (ASCII and CE_UTF8 as-is, unmarked native after a validity check,
   latin1 translated, CE_BYTES declined).

   The reader is a builder over the cursor: bounds, depth, UTF-8
   validity, and the unknown-tag text are the core's; the builder only
   allocates SEXPs (PROTECT discipline: fresh SEXPs leave builders as
   return values, the caller PROTECTs at the call site) and owns the two
   allocation-level checks the cursor is specified not to — duplicate
   dict keys and the attr shape whitelist. integer64 construction is
   mizu_wire_alloc's (one int64 site). */

#include "mizu.h"
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <R_ext/Parse.h>

static SEXP ix_tzone_sym, ix_units_sym;
static SEXP ix_date_class, ix_posixct_class, ix_posixlt_class,
  ix_factor_class, ix_frame_class, ix_ordered_class, ix_ref_marker_class,
  ix_difftime_class;

/* The attr vocabulary single-sources through the core's MIZU_IX_ATTR_* /
   MIZU_IX_CLASS_* / MIZU_IX_UNIT_* macros (the byte-shape helper
   registry); a key crosses with its length as sizeof - 1. */
#define IX_KEYLEN(s) ((uint32_t) (sizeof(s) - 1))
#define IX_DICT_COUNT_MAX (UINT64_C(1) << 30)

static int ix_int_is_seq1n(SEXP rn, R_xlen_t n);

/* The UTF-8 byte form of one CHARSXP, or a decline (CE_BYTES always;
   unmarked native when not valid UTF-8). latin1 translates through
   Rf_translateCharUTF8 (total for latin1; the translation cache lives on
   the CHARSXP, so the returned pointer needs no protection). */
static const char *ix_char_utf8(SEXP cs, int *ok, int32_t *out_len) {
  *ok = 1;
#if R_VERSION >= R_Version(4, 5, 0)
  /* R clears every mark on pure-ASCII CHARSXPs at creation, so the bit
     means unmarked native; pure ASCII is valid UTF-8 by construction. */
  if (Rf_charIsASCII(cs)) {
    *out_len = (int32_t) LENGTH(cs);
    return CHAR(cs);
  }
#endif
  switch (Rf_getCharCE(cs)) {
  case CE_UTF8:
    *out_len = (int32_t) LENGTH(cs);
    return CHAR(cs);
  case CE_LATIN1: {
    const char *tr = Rf_translateCharUTF8(cs);
    *out_len = (int32_t) strlen(tr);
    return tr;
  }
  case CE_BYTES:
    *ok = 0;
    return NULL;
  default:
    break;
  }
  /* unmarked native: as-is on the UTF-8-native supported platforms,
     after a validity check */
  if (!mizu_ix_utf8_valid(CHAR(cs), (size_t) LENGTH(cs))) {
    *ok = 0;
    return NULL;
  }
  *out_len = (int32_t) LENGTH(cs);
  return CHAR(cs);
}

/* class(x) is exactly cls (built with mkChar, so CHARSXP identity
   holds). */
static int ix_class_is(SEXP x, SEXP cls) {
  SEXP klass = Rf_getAttrib(x, R_ClassSymbol);
  if (TYPEOF(klass) != STRSXP || XLENGTH(klass) != XLENGTH(cls))
    return 0;
  for (R_xlen_t i = 0; i < XLENGTH(cls); i++)
    if (STRING_ELT(klass, i) != STRING_ELT(cls, i)) return 0;
  return 1;
}

static int ix_strv_is(SEXP v, const char *s) {
  return TYPEOF(v) == STRSXP && XLENGTH(v) == 1 &&
    strcmp(CHAR(STRING_ELT(v, 0)), s) == 0;
}

static int ix_strv_is2(SEXP v, const char *a, const char *b) {
  return TYPEOF(v) == STRSXP && XLENGTH(v) == 2 &&
    strcmp(CHAR(STRING_ELT(v, 0)), a) == 0 &&
    strcmp(CHAR(STRING_ELT(v, 1)), b) == 0;
}

/* x carries the integer64 class (a REALSXP classed exactly "integer64",
   however many attributes) — the dim shape's value, whose class the 0x0e
   tag consumes. mizu_view_is_int64 is the class-only probe (exactly one
   attribute), a different question. */
static int ix_is_int64(SEXP x) {
  return TYPEOF(x) == REALSXP && ix_class_is(x, mizu_view_int64_class);
}

static R_xlen_t ix_attr_count(SEXP x) {
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  R_xlen_t n = XLENGTH(attrs);
  UNPROTECT(1);
  return n;
#else
  R_xlen_t n = 0;
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a)) n++;
  return n;
#endif
}

/* A dict value by key (the dict is a named VECSXP; getAttrib's
   special-cased symbols never reach the pair values). */
static SEXP ix_dict_get(SEXP dict, const char *key) {
  SEXP keys = Rf_getAttrib(dict, R_NamesSymbol);
  if (TYPEOF(keys) != STRSXP) return R_NilValue;
  for (R_xlen_t i = 0; i < XLENGTH(dict); i++)
    if (strcmp(CHAR(STRING_ELT(keys, i)), key) == 0)
      return VECTOR_ELT(dict, i);
  return R_NilValue;
}

/* Uniqueness rides an open-addressed set keyed on each element's
   translated UTF-8 form (ix_char_utf8's output — the bytes the pairwise
   rule compared), so the one validity walk per element also settles
   uniqueness; a stack set keeps small name lists allocation-free. */
int mizu_interop_names_ok(SEXP names) {
  const R_xlen_t n = XLENGTH(names);
  typedef struct { const char *p; uint32_t h; int32_t len; } ix_keyent;
  ix_keyent stack_set[128];
  ix_keyent *slots = stack_set;
  uint32_t cap = 128;
  if (n > 64) {
    const uint64_t need = (uint64_t) n * 2;
    if (need >= IX_DICT_COUNT_MAX) return 0;
    cap = 128;
    while (cap < need) cap *= 2;
    slots = (ix_keyent *) R_alloc((size_t) cap, sizeof(ix_keyent));
  }
  memset(slots, 0, (size_t) cap * sizeof(ix_keyent));
  for (R_xlen_t i = 0; i < n; i++) {
    int ok;
    int32_t len;
    const char *u = ix_char_utf8(STRING_ELT(names, i), &ok, &len);
    if (!ok) return 0;
    uint32_t h = 2166136261u;
    for (int32_t k = 0; k < len; k++)
      h = (h ^ (uint8_t) u[k]) * 16777619u;
    uint32_t m = h & (cap - 1);
    while (slots[m].p != NULL) {
      if (slots[m].h == h && slots[m].len == len &&
          memcmp(slots[m].p, u, (size_t) len) == 0)
        return 0;
      m = (m + 1) & (cap - 1);
    }
    slots[m].p = u;
    slots[m].h = h;
    slots[m].len = len;
  }
  return 1;
}

/* The foreign MIZS gate's string walk: every element ASCII, CE_UTF8, or
   native that validates as UTF-8 — a latin1 vector takes the 'I' copy
   (which translates it), a bytes-marked one declines there. bytes, when
   non-NULL, takes the packed byte total (NAs span nothing) so the
   caller's size gate rides the same walk. */
int mizu_interop_strings_utf8(SEXP x, size_t *bytes) {
  const R_xlen_t n = XLENGTH(x);
  const SEXP *base = mizu_view_str_base(x);
  size_t total = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP cs = mizu_view_str_elt(x, i, base);
    if (cs == NA_STRING) continue;
#if R_VERSION >= R_Version(4, 5, 0)
    if (Rf_charIsASCII(cs)) {
      if ((size_t) LENGTH(cs) > SIZE_MAX - total) return 0;
      total += (size_t) LENGTH(cs);
      continue;
    }
#endif
    switch (Rf_getCharCE(cs)) {
    case CE_UTF8:
      break;
    case CE_LATIN1:
    case CE_BYTES:
      return 0;
    default:
      if (!mizu_ix_utf8_valid(CHAR(cs), (size_t) LENGTH(cs)))
        return 0;
    }
    if ((size_t) LENGTH(cs) > SIZE_MAX - total) return 0;
    total += (size_t) LENGTH(cs);
  }
  if (bytes != NULL) *bytes = total;
  return 1;
}

// The attr qualification ------------------------------------------------------------

/* One value is encodable: an attribute-free atomic or string vector, a
   class-only integer64, a plain list tree with dict-key-ok names, or a
   whitelisted shape (recursively — strictly smaller values, so the walk
   terminates). The layout blob's R-peer gate: an attribute set is
   encodable when its names pass the dict-key rules and every attribute
   value is encodable. ALTREP is admitted and crosses by value (the write
   copies through *_GET_REGION). */
static int ix_encodable(SEXP x, unsigned depth) {
  if (depth > MIZU_IX_DEPTH_MAX || Rf_isS4(x)) return 0;
  if (x == R_NilValue) return 1;
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
  case STRSXP:
    break;
  case VECSXP:
    for (R_xlen_t i = 0; i < XLENGTH(x); i++)
      if (!ix_encodable(VECTOR_ELT(x, i), depth + 1)) return 0;
    break;
  default:
    return 0;
  }
  if (!ANY_ATTRIB(x)) return 1;
  if (mizu_view_is_int64_any(x)) return ix_attr_count(x) == 1;
  /* the attribute set itself: names under the dict-key rules, every
     value encodable (a whitelisted shape's values always pass, so this
     alone answers both questions without consulting the whitelist) */
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP keys = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  int ok = mizu_interop_names_ok(keys);
  for (R_xlen_t i = 0; ok && i < XLENGTH(attrs); i++)
    ok = ix_encodable(VECTOR_ELT(attrs, i), depth + 1);
  UNPROTECT(2);
  return ok;
#else
  SEXP keys = PROTECT(Rf_allocVector(STRSXP, ix_attr_count(x)));
  R_xlen_t i = 0;
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a), i++)
    SET_STRING_ELT(keys, i, TAG(a) == R_NilValue ? R_BlankString :
                   PRINTNAME(TAG(a)));
  int ok = mizu_interop_names_ok(keys);
  UNPROTECT(1);
  for (SEXP a = ATTRIB(x); ok && a != R_NilValue; a = CDR(a))
    ok = ix_encodable(CAR(a), depth + 1);
  return ok;
#endif
}

uint32_t ix_q_caps(mizu_ixq q) {
  switch (q) {
  case MIZU_IXQ_FACTOR:
  case MIZU_IXQ_DIM:
  case MIZU_IXQ_DATE:
  case MIZU_IXQ_POSIXCT:
  case MIZU_IXQ_DIFFTIME:
  case MIZU_IXQ_FRAME:
    return MIZU_CAP_ATTRS;
  case MIZU_IXQ_NAMES:
  case MIZU_IXQ_DIMNAMES:
  case MIZU_IXQ_FRAME_EXT:
    return MIZU_CAP_ATTRS | MIZU_CAP_LABELED;
  case MIZU_IXQ_ORDERED:
    return MIZU_CAP_ATTRS | MIZU_CAP_ORDERED;
  case MIZU_IXQ_STR_NAMES:
  case MIZU_IXQ_STR_DIM:
  case MIZU_IXQ_STR_DIMNAMES:
    return MIZU_CAP_ATTRS | MIZU_CAP_LABELED_STR;
  case MIZU_IXQ_FACTOR_NAMED:
    return MIZU_CAP_ATTRS | MIZU_CAP_LABELED_FACTOR;
  case MIZU_IXQ_ORDERED_NAMED:
    return MIZU_CAP_ATTRS | MIZU_CAP_ORDERED | MIZU_CAP_LABELED_FACTOR;
  case MIZU_IXQ_NONE:
  case MIZU_IXQ_ENCODABLE:
  default:
    return 0;
  }
}

/* The dim attribute's own rules (writer and reader alike): an integer
   vector of length >= 1 with no NA, every element >= 0, product == n. */
static int ix_dim_ok(SEXP dim, R_xlen_t n) {
  if (TYPEOF(dim) != INTSXP || XLENGTH(dim) < 1 || ALTREP(dim)) return 0;
  const R_xlen_t nd = XLENGTH(dim);
  const int *d = INTEGER(dim);
  int zero = 0;
  for (R_xlen_t i = 0; i < nd; i++) {
    if (d[i] == NA_INTEGER || d[i] < 0) return 0;
    zero |= d[i] == 0;
  }
  if (zero) return n == 0;
  R_xlen_t prod = 1;
  for (R_xlen_t i = 0; i < nd; i++) {
    if (prod > n / (R_xlen_t) d[i]) return 0;
    prod *= d[i];
  }
  return prod == n;
}

static int ix_str_dim_ok(SEXP dim, R_xlen_t n) {
  return TYPEOF(dim) == INTSXP && XLENGTH(dim) <= 32 && ix_dim_ok(dim, n);
}

/* A labels strv (the {names} shape, the dimnames entries and the axis
   names): attribute-free STRSXP of length n, every element NA or
   UTF-8-writable — duplicates and "" are legal, NA is NA_character_. */
static int ix_names_ok(SEXP names, R_xlen_t n) {
  if (TYPEOF(names) != STRSXP || XLENGTH(names) != n || ANY_ATTRIB(names))
    return 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP cs = STRING_ELT(names, i);
    if (cs == NA_STRING) continue;
    int ok;
    int32_t len;
    ix_char_utf8(cs, &ok, &len);
    if (!ok) return 0;
  }
  return 1;
}

/* The dimnames value's rules (both wire forms): a VECSXP of length(dim)
   entries, each NULL or an attribute-free STRSXP of that axis's extent
   (NA allowed), itself attribute-free or carrying exactly names (the
   axis names, a labels strv of length(dim)). */
static int ix_dimnames_ok(SEXP dn, SEXP dim) {
  if (TYPEOF(dn) != VECSXP) return 0;
  const R_xlen_t nd = XLENGTH(dim);
  if (XLENGTH(dn) != nd) return 0;
  const int *d = INTEGER(dim);
  for (R_xlen_t i = 0; i < nd; i++) {
    SEXP e = VECTOR_ELT(dn, i);
    if (e != R_NilValue && !ix_names_ok(e, (R_xlen_t) d[i])) return 0;
  }
  if (!ANY_ATTRIB(dn)) return 1;
  if (ix_attr_count(dn) != 1) return 0;
  SEXP names = PROTECT(Rf_getAttrib(dn, R_NamesSymbol));
  const int ok = ix_names_ok(names, nd);
  UNPROTECT(1);
  return ok;
}

/* A plain factor: class exactly "factor", attributes exactly levels and
   class, levels unique, non-NA, UTF-8-writable. An ordered factor: the
   same rules with class exactly c("ordered", "factor") — the verdict the
   MIZU_CAP_ORDERED tier gates. A named factor: either, with names the
   one added attribute — the MIZU_CAP_LABELED_FACTOR tier. */
static mizu_ixq ix_qualify_factor(SEXP x) {
  if (TYPEOF(x) != INTSXP) return MIZU_IXQ_NONE;
  const R_xlen_t na = ix_attr_count(x);
  if (na != 2 && na != 3) return MIZU_IXQ_NONE;
  SEXP levels = PROTECT(Rf_getAttrib(x, R_LevelsSymbol));
  mizu_ixq q = MIZU_IXQ_NONE;
  if (TYPEOF(levels) == STRSXP) {
    if (ix_class_is(x, ix_factor_class)) {
      q = na == 2 ? MIZU_IXQ_FACTOR : MIZU_IXQ_FACTOR_NAMED;
    } else if (ix_class_is(x, ix_ordered_class)) {
      q = na == 2 ? MIZU_IXQ_ORDERED : MIZU_IXQ_ORDERED_NAMED;
    }
  }
  if (q != MIZU_IXQ_NONE) {
    SEXP names = PROTECT(na == 3 ? Rf_getAttrib(x, R_NamesSymbol) :
                         R_NilValue);
    if (!mizu_interop_names_ok(levels) ||
        (na == 3 && !ix_names_ok(names, XLENGTH(x))))
      q = MIZU_IXQ_NONE;
    UNPROTECT(1);
  }
  UNPROTECT(1);
  return q;
}

/* A plain Date: class exactly "Date", attributes exactly class, every
   value integral (a fractional Date has no datetime64[D] home — the
   check fuses the size pass's scan). */
static int ix_date_integral(const double *d, R_xlen_t n) {
  for (R_xlen_t i = 0; i < n; i++)
    if (!ISNA(d[i]) && (d[i] != floor(d[i]) || !R_FINITE(d[i])))
      return 0;
  return 1;
}

static int ix_qualify_date(SEXP x) {
  if (TYPEOF(x) != REALSXP || !ix_class_is(x, ix_date_class) ||
      ix_attr_count(x) != 1)
    return 0;
  const R_xlen_t n = XLENGTH(x);
  if (ALTREP(x)) {
    double buf[MIZU_INTEROP_DATE_SCAN_CHUNK];
    for (R_xlen_t i = 0; i < n; ) {
      const R_xlen_t m = n - i < MIZU_INTEROP_DATE_SCAN_CHUNK ?
        n - i : MIZU_INTEROP_DATE_SCAN_CHUNK;
      REAL_GET_REGION(x, i, m, buf);
      if (!ix_date_integral(buf, m)) return 0;
      i += m;
    }
    return 1;
  }
  return ix_date_integral((const double *) mizu_view_data_ro(x), n);
}

/* A plain POSIXct: class exactly c("POSIXct", "POSIXt"), attributes
   class plus an optional length-1 non-NA tzone. */
static int ix_qualify_posixct(SEXP x) {
  if (TYPEOF(x) != REALSXP || !ix_class_is(x, ix_posixct_class))
    return 0;
  const R_xlen_t na = ix_attr_count(x);
  if (na == 1) return 1;
  if (na != 2) return 0;
  SEXP tz = PROTECT(Rf_getAttrib(x, ix_tzone_sym));
  int ok = TYPEOF(tz) == STRSXP && XLENGTH(tz) == 1 &&
    STRING_ELT(tz, 0) != NA_STRING;
  UNPROTECT(1);
  return ok;
}

/* A units string the wire admits (R's five difftime units). */
static int ix_units_known(SEXP units) {
  if (TYPEOF(units) != STRSXP || XLENGTH(units) != 1 ||
      STRING_ELT(units, 0) == NA_STRING)
    return 0;
  const char *u = CHAR(STRING_ELT(units, 0));
  return !strcmp(u, MIZU_IX_UNIT_SECS) || !strcmp(u, MIZU_IX_UNIT_MINS) ||
    !strcmp(u, MIZU_IX_UNIT_HOURS) || !strcmp(u, MIZU_IX_UNIT_DAYS) ||
    !strcmp(u, MIZU_IX_UNIT_WEEKS);
}

/* A plain difftime: class exactly "difftime", attributes exactly class
   and a known length-1 units. The value crosses in its declared units
   (the reader homes it), so no conversion pass runs here. */
static int ix_qualify_difftime(SEXP x) {
  if (TYPEOF(x) != REALSXP || !ix_class_is(x, ix_difftime_class) ||
      ix_attr_count(x) != 2)
    return 0;
  SEXP units = PROTECT(Rf_getAttrib(x, ix_units_sym));
  const int ok = ix_units_known(units);
  UNPROTECT(1);
  return ok;
}

/* A plain dim array: no class (or the integer64 class the 0x0e value tag
   consumes), attributes exactly dim (+ class), dim an integer vector of
   length >= 1 with no NA, every element >= 0, product == length(x). The
   value is any atomic vector but character. */
static int ix_qualify_dim(SEXP x) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    return 0;
  }
  if (ix_is_int64(x)) {
    if (ix_attr_count(x) != 2) return 0;
  } else if (Rf_getAttrib(x, R_ClassSymbol) != R_NilValue ||
             ix_attr_count(x) != 1) {
    return 0;
  }
  return ix_dim_ok(Rf_getAttrib(x, R_DimSymbol), XLENGTH(x));
}

/* A named vector (MIZU_CAP_LABELED): attributes exactly names (the
   integer64 class riding the 0x0e tag alongside), names a labels strv of
   length(x). The value is any atomic vector but character. */
static int ix_qualify_names(SEXP x) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    return 0;
  }
  if (ix_is_int64(x)) {
    if (ix_attr_count(x) != 2) return 0;
  } else if (Rf_getAttrib(x, R_ClassSymbol) != R_NilValue ||
             ix_attr_count(x) != 1) {
    return 0;
  }
  SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
  const int ok = ix_names_ok(names, XLENGTH(x));
  UNPROTECT(1);
  return ok;
}

/* A dim array with dimnames (MIZU_CAP_LABELED): the plain dim rules plus
   attributes exactly dim, dimnames, and optionally class exactly "table"
   (the integer64 class still riding the 0x0e tag — its dict is
   {dim, dimnames} either way). */
static int ix_qualify_dimnames(SEXP x) {
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    break;
  default:
    return 0;
  }
  const int i64 = ix_is_int64(x);
  SEXP klass = PROTECT(Rf_getAttrib(x, R_ClassSymbol));
  if (klass != R_NilValue && !i64 &&
      !ix_strv_is(klass, MIZU_IX_CLASS_TABLE)) {
    UNPROTECT(1);
    return 0;
  }
  if (ix_attr_count(x) != (klass != R_NilValue ? 3 : 2)) {
    UNPROTECT(1);
    return 0;
  }
  SEXP dim = PROTECT(Rf_getAttrib(x, R_DimSymbol));
  SEXP dn = PROTECT(Rf_getAttrib(x, R_DimNamesSymbol));
  const int ok = dn != R_NilValue && ix_dim_ok(dim, XLENGTH(x)) &&
    ix_dimnames_ok(dn, dim);
  UNPROTECT(3);
  return ok;
}

static int ix_qualify_str_names(SEXP x) {
  if (TYPEOF(x) != STRSXP || ix_attr_count(x) != 1) return 0;
  SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
  const int ok = ix_names_ok(names, XLENGTH(x));
  UNPROTECT(1);
  return ok;
}

static int ix_qualify_str_dim(SEXP x) {
  return TYPEOF(x) == STRSXP && ix_attr_count(x) == 1 &&
    ix_str_dim_ok(Rf_getAttrib(x, R_DimSymbol), XLENGTH(x));
}

static int ix_qualify_str_dimnames(SEXP x) {
  if (TYPEOF(x) != STRSXP || ix_attr_count(x) != 2) return 0;
  SEXP dim = PROTECT(Rf_getAttrib(x, R_DimSymbol));
  SEXP dn = PROTECT(Rf_getAttrib(x, R_DimNamesSymbol));
  const int ok = dn != R_NilValue && ix_str_dim_ok(dim, XLENGTH(x)) &&
    ix_dimnames_ok(dn, dim);
  UNPROTECT(2);
  return ok;
}

/* One frame column: an attribute-free atomic vector, a class-only
   integer64, a plain or ordered factor, a Date, a POSIXct, or a
   difftime. */
static int ix_frame_col_ok(SEXP col) {
  switch (TYPEOF(col)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
  case STRSXP:
    break;
  default:
    return 0;
  }
  if (ANY_ATTRIB(col)) {
    if (mizu_view_is_int64_any(col)) {
      if (ix_attr_count(col) != 1) return 0;
    } else {
      const mizu_ixq q = mizu_interop_attrs_qualify(col);
      if (q != MIZU_IXQ_FACTOR && q != MIZU_IXQ_ORDERED &&
          q != MIZU_IXQ_DATE && q != MIZU_IXQ_POSIXCT &&
          q != MIZU_IXQ_DIFFTIME)
        return 0;
    }
  }
  return 1;
}

static int ix_frame_cols_ok(SEXP x, R_xlen_t *n_out) {
  const R_xlen_t ncols = XLENGTH(x);
  if (ncols < 1) return 0;
  R_xlen_t n = -1;
  for (R_xlen_t j = 0; j < ncols; j++) {
    SEXP col = VECTOR_ELT(x, j);
    if (!ix_frame_col_ok(col)) return 0;
    if (n < 0) {
      n = XLENGTH(col);
    } else if (XLENGTH(col) != n) {
      return 0;
    }
  }
  *n_out = n;
  return 1;
}

/* The frame shape's row.names half: an integer or character vector of
   length n with no NA (the compact automatic c(NA, ±n) included); the
   seq test doubles as the NA check (1:n carries no NA). */
static int ix_frame_rn_ok(SEXP rn, R_xlen_t n) {
  int ok = 0;
  switch (TYPEOF(rn)) {
  case INTSXP:
    if (XLENGTH(rn) == 2 && !ALTREP(rn) && INTEGER(rn)[0] == NA_INTEGER) {
      ok = INTEGER(rn)[1] == n || INTEGER(rn)[1] == -n;  /* compact */
    } else if (XLENGTH(rn) != n) {
      ok = 0;
    } else {
      int seq = ix_int_is_seq1n(rn, n);
      if (seq) {
        ok = 1;
      } else if (ALTREP(rn)) {
        ok = 1;
        int buf[512];
        for (R_xlen_t i = 0; ok && i < n; ) {
          const R_xlen_t m = n - i < 512 ? n - i : 512;
          INTEGER_GET_REGION(rn, i, m, buf);
          for (R_xlen_t j = 0; j < m; j++)
            if (buf[j] == NA_INTEGER) ok = 0;
          i += m;
        }
      } else {
        ok = 1;
        for (R_xlen_t i = 0; i < n; i++)
          if (INTEGER(rn)[i] == NA_INTEGER) ok = 0;
      }
    }
    break;
  case STRSXP:
    ok = XLENGTH(rn) == n;
    for (R_xlen_t i = 0; ok && i < n; i++)
      if (STRING_ELT(rn, i) == NA_STRING) ok = 0;
    break;
  default:
    ok = 0;
  }
  return ok;
}

static int ix_frame_names_ok(SEXP x) {
  SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
  const int ok = TYPEOF(names) == STRSXP && XLENGTH(names) == XLENGTH(x) &&
    mizu_interop_names_ok(names);
  UNPROTECT(1);
  return ok;
}

/* A plain data.frame: class exactly "data.frame", attributes exactly
   names, class and row.names; the column and row.names rules ride the
   shared halves above. */
static int ix_qualify_frame(SEXP x) {
  if (TYPEOF(x) != VECSXP || !ix_class_is(x, ix_frame_class) ||
      ix_attr_count(x) != 3 || !ix_frame_names_ok(x))
    return 0;
  R_xlen_t n = -1;
  return ix_frame_cols_ok(x, &n) &&
    ix_frame_rn_ok(Rf_getAttrib(x, R_RowNamesSymbol), n);
}

/* An extended data.frame (MIZU_CAP_LABELED): class a STRSXP whose last
   element is "data.frame" (prefix classes ride along — tibble, user
   classes); attributes ⊇ names, class, row.names (the plain frame's
   column and row.names rules unchanged); every other key outside the
   reserved set (mizu_ix_attr_reserved — the vocabulary plus tsp), a
   comment NULL or character, and every extra's value encodable. */
static int ix_qualify_frame_ext(SEXP x) {
  if (TYPEOF(x) != VECSXP) return 0;
  SEXP klass = Rf_getAttrib(x, R_ClassSymbol);
  if (TYPEOF(klass) != STRSXP || XLENGTH(klass) < 1 ||
      strcmp(CHAR(STRING_ELT(klass, XLENGTH(klass) - 1)),
             MIZU_IX_CLASS_DATAFRAME) != 0)
    return 0;
  if (Rf_getAttrib(x, R_RowNamesSymbol) == R_NilValue ||
      !ix_frame_names_ok(x))
    return 0;
  int ok = 1;
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP keys = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  for (R_xlen_t i = 0; ok && i < XLENGTH(attrs); i++) {
    const char *nm = CHAR(STRING_ELT(keys, i));
    if (!strcmp(nm, MIZU_IX_ATTR_NAMES) ||
        !strcmp(nm, MIZU_IX_ATTR_CLASS) ||
        !strcmp(nm, MIZU_IX_ATTR_ROWNAMES))
      continue;
    if (mizu_ix_attr_reserved(nm, strlen(nm))) {
      ok = 0;
      break;
    }
    SEXP v = VECTOR_ELT(attrs, i);
    if (!strcmp(nm, "comment") && v != R_NilValue && TYPEOF(v) != STRSXP) {
      ok = 0;
      break;
    }
    if (!ix_encodable(v, 0)) ok = 0;
  }
  UNPROTECT(2);
#else
  for (SEXP a = ATTRIB(x); ok && a != R_NilValue; a = CDR(a)) {
    if (TAG(a) == R_NilValue) {
      ok = 0;
      break;
    }
    const char *nm = CHAR(PRINTNAME(TAG(a)));
    if (!strcmp(nm, MIZU_IX_ATTR_NAMES) ||
        !strcmp(nm, MIZU_IX_ATTR_CLASS) ||
        !strcmp(nm, MIZU_IX_ATTR_ROWNAMES))
      continue;
    if (mizu_ix_attr_reserved(nm, strlen(nm))) {
      ok = 0;
      break;
    }
    SEXP v = CAR(a);
    if (!strcmp(nm, "comment") && v != R_NilValue && TYPEOF(v) != STRSXP) {
      ok = 0;
      break;
    }
    if (!ix_encodable(v, 0)) ok = 0;
  }
#endif
  if (!ok) return 0;
  R_xlen_t n = -1;
  return ix_frame_cols_ok(x, &n) &&
    ix_frame_rn_ok(Rf_getAttrib(x, R_RowNamesSymbol), n);
}

/* A list whose names are its only attribute: the set is encodable whatever
   the elements are (a tensor or a closure is a leaf of its own). */
static int ix_names_encodable(SEXP x) {
  if (TYPEOF(x) != VECSXP || ix_attr_count(x) != 1) return 0;
  SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
  const int ok = TYPEOF(names) == STRSXP && mizu_interop_names_ok(names);
  UNPROTECT(1);
  return ok;
}

/* The one qualification chain (the attrs form the inline writer's
   foreign gate consumes — whitelisted required; MIZU_IXQ_ENCODABLE is
   the layout blob's R-peer answer): a (class, attribute set) pair
   is a shape the foreign reader homes, or the attribute set is at least
   encodable. The baseline verdicts keep their order (the frame column
   gates and the zero-copy filters enumerate them); labeled shapes try
   after their plain counterparts. */
static mizu_ixq ix_qualify_full(SEXP x) {
  if (Rf_isS4(x) || !ANY_ATTRIB(x)) return MIZU_IXQ_NONE;
  const mizu_ixq fq = ix_qualify_factor(x);
  if (fq) return fq;
  if (ix_qualify_frame(x)) return MIZU_IXQ_FRAME;
  if (ix_qualify_dim(x)) return MIZU_IXQ_DIM;
  if (ix_qualify_date(x)) return MIZU_IXQ_DATE;
  if (ix_qualify_posixct(x)) return MIZU_IXQ_POSIXCT;
  if (ix_qualify_difftime(x)) return MIZU_IXQ_DIFFTIME;
  if (ix_qualify_names(x)) return MIZU_IXQ_NAMES;
  if (ix_qualify_dimnames(x)) return MIZU_IXQ_DIMNAMES;
  if (ix_qualify_str_names(x)) return MIZU_IXQ_STR_NAMES;
  if (ix_qualify_str_dim(x)) return MIZU_IXQ_STR_DIM;
  if (ix_qualify_str_dimnames(x)) return MIZU_IXQ_STR_DIMNAMES;
  if (ix_qualify_frame_ext(x)) return MIZU_IXQ_FRAME_EXT;
  return ix_names_encodable(x) || ix_encodable(x, 0) ? MIZU_IXQ_ENCODABLE :
    MIZU_IXQ_NONE;
}

/* The per-stage verdict cache. One stage qualifies the same nodes
   repeatedly — the zc gates, the 'I' writer's two passes, and the
   layout layer's size/write blob hooks — so verdicts ride an
   open-addressed pointer table stamped with the live generation. The
   mint never reissues a generation — a disarmed 0 rearmed to 1 would let
   entries accumulate across stages until the probe cycle closes — and
   IX_QC_MAX < IX_QC_CAP keeps a full table of one generation impossible,
   so the probe always terminates. A full table stops inserting (the
   stage computes fresh past it — a wide frame's one expensive verdict,
   the root's, is still cached); disarmed callers always compute fresh. */
#define IX_QC_CAP 256u
#define IX_QC_MAX 192u
_Static_assert(IX_QC_CAP > 0 && (IX_QC_CAP & (IX_QC_CAP - 1)) == 0 &&
               IX_QC_MAX < IX_QC_CAP,
               "qualification cache probes always have a free slot");
static struct {
  SEXP node;
  uint64_t gen;
  mizu_ixq q;
} ix_qc[IX_QC_CAP];
static uint64_t ix_qc_gen;        /* 0: disarmed */
static uint64_t ix_qc_mint;
static unsigned ix_qc_n;

void mizu_interop_stage_arm(void) {
  ix_qc_gen = ++ix_qc_mint;
  ix_qc_n = 0;
}

void mizu_interop_stage_disarm(void) {
  ix_qc_gen = 0;
}

void mizu_interop_stage_push(mizu_qc_scope *s) {
  s->gen = ix_qc_gen;
  s->n = ix_qc_n;
  mizu_interop_stage_arm();
}

void mizu_interop_stage_pop(const mizu_qc_scope *s) {
  ix_qc_gen = s->gen;
  ix_qc_n = s->n;
}

/* The off-hook writer entries' exit: disarm the generation armed at
   entry — unconditional, so an orphan is always replaced, never
   consulted. */
static size_t ix_armed_exit(size_t n) {
  mizu_interop_stage_disarm();
  return n;
}

static mizu_ixq ix_qualify_cached(SEXP x) {
  uint32_t m = 0;
  if (ix_qc_gen != 0) {
    m = (uint32_t) ((uintptr_t) x >> 4) & (IX_QC_CAP - 1u);
    while (ix_qc[m].gen == ix_qc_gen) {
      if (ix_qc[m].node == x) {
        return ix_qc[m].q;
      }
      m = (m + 1u) & (IX_QC_CAP - 1u);
    }
  }
  const mizu_ixq q = ix_qualify_full(x);
  if (ix_qc_gen != 0 && ix_qc_n < IX_QC_MAX) {
    ix_qc[m].node = x;
    ix_qc[m].gen = ix_qc_gen;
    ix_qc[m].q = q;
    ix_qc_n++;
  }
  return q;
}

mizu_ixq mizu_interop_attrs_qualify(SEXP x) {
  return ix_qualify_cached(x);
}

/* The blob hooks' half: the verdict in the blob chain's form (that
   chain carries no difftime check, so DIFFTIME reads as its own
   answer there, ENCODABLE). */
static mizu_ixq ix_qualify_blob(SEXP x) {
  const mizu_ixq q = ix_qualify_cached(x);
  return q == MIZU_IXQ_DIFFTIME ? MIZU_IXQ_ENCODABLE : q;
}

// Writer ------------------------------------------------------------------------

typedef struct mizu_ixw_s {
  unsigned char *dst;
  size_t limit;
  size_t total;
  int overflow;          /* the write exceeded limit; the count runs on */
  int depth;
  int failed;
  mizu_ix_decline *rec;  /* the send-time decline record, or NULL */
  char path[128];        /* the walk's current path (for the record) */
  size_t path_len;
  /* the refs state: with refs, a REF-qualifying view emits a 0x13
     leaf (the caps filter read off h's pool word, skipped when h is
     NULL); zc_node records the plan's SHM_VEC candidate (first encounter
     stages the stream's one checkout; a mid-write checkout failure sets
     abandon and unwinds — the caller re-runs with no_zc = 1) */
  mizu_handle *h;
  uint32_t caps;
  uint32_t inline_max;
  int refs;
  int no_zc;
  SEXP zc_node;
  size_t zc_size_hint;   /* zc_node's plan-recorded layout size, 0 re-probes */
  mizu_view_layout_plan *zc_plan;
  int zc_spent;
  int abandon;
  /* the plan record: non-NULL runs the walk in record mode — the
     optimistic write flips to count-only at the first SHM_VEC candidate,
     the first 16 candidates recording with their by-value subtree sizes
     (detection inside a recorded candidate's subtree suppressed, the
     never-nest rule) and ref leaves setting has_ref as they emit */
  mizu_ix_plan *plan;
  int plan_suppress;
  int plan_nocand;         /* churn or no handle: no candidates */
  /* the opaque-subtree mode: set while an extended frame's extra value
     emits — an attributed value bypasses the shape whitelist for the
     apply-as-is attr form (ixw_opaque_attr), a named list staying the
     0x0d dict */
  int opaque;
} mizu_ixw;

static void ixw_decline(mizu_ixw *w, const char *reason,
                        const char *remedy);

/* SIZE_MAX stays reserved for the task checkout retry, including when the
   arithmetic itself reaches that value. */
static void ixw_account(mizu_ixw *w, size_t n) {
  if (w->failed) return;
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_DECLINE)) {
    ixw_decline(w, "injected interop decline", NULL);
    return;
  }
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_OVERFLOW)) {
    w->total = SIZE_MAX - 1;
    n = 2;
  }
#endif
  if (n >= SIZE_MAX - w->total) {
    w->total = SIZE_MAX;
    w->overflow = 1;
    w->dst = NULL;
    ixw_decline(w, "the interchange stream size overflows size_t", NULL);
    return;
  }
  w->total += n;
}

/* A contiguous reservation: NULL means count-only, past the limit, or an
   earlier failure. The caller accounts for the bytes whether it writes or
   not, so a limited write still returns the exact required size. */
static unsigned char *ixw_reserve(mizu_ixw *w, size_t n) {
  if (w->failed || w->dst == NULL) return NULL;
  if (w->total > w->limit || n > w->limit - w->total) {
    w->overflow = 1;
    w->dst = NULL;
    return NULL;
  }
  return w->dst + w->total;
}

/* One emit: the put helpers count with a NULL dst; past the limit the
   count runs on but the writes stop (the codec.c overflow discipline).
   IXW_PUT0 is the no-extra-arguments form (the comma paste an empty
   __VA_ARGS__ needs is a GNU extension). */
#define IXW_PUT(w, fn, ...)                              \
  do {                                                   \
    if ((w)->failed) break;                           \
    size_t n_ = fn(NULL, __VA_ARGS__);                   \
    if (n_ == 0) {                                       \
      ixw_decline((w), "invalid interchange vector geometry", NULL); \
      break;                                             \
    }                                                    \
    unsigned char *dst_ = ixw_reserve((w), n_);           \
    if (dst_ != NULL && fn(dst_, __VA_ARGS__) != n_) {    \
      (w)->overflow = 1;                                 \
      (w)->dst = NULL;                                   \
      ixw_decline((w), "an interop write returned a short count", NULL); \
    }                                                    \
    ixw_account((w), n_);                                \
  } while (0)

#define IXW_PUT0(w, fn)                                  \
  do {                                                   \
    if ((w)->failed) break;                           \
    size_t n_ = fn(NULL);                                \
    if (n_ == 0) {                                       \
      ixw_decline((w), "invalid interchange vector geometry", NULL); \
      break;                                             \
    }                                                    \
    unsigned char *dst_ = ixw_reserve((w), n_);           \
    if (dst_ != NULL && fn(dst_) != n_) {                 \
      (w)->overflow = 1;                                 \
      (w)->dst = NULL;                                   \
      ixw_decline((w), "an interop write returned a short count", NULL); \
    }                                                    \
    ixw_account((w), n_);                                \
  } while (0)

static size_t ixw_finish(mizu_ixw *w) {
  if (w->abandon) return SIZE_MAX;
  if (w->failed || w->total == 0) return 0;
  return w->total;
}

static void ixw_decline(mizu_ixw *w, const char *reason,
                        const char *remedy) {
  if (w->rec != NULL && !w->rec->decline) {
    w->rec->decline = 1;
    snprintf(w->rec->path, sizeof w->rec->path, "%s", w->path);
    snprintf(w->rec->reason, sizeof w->rec->reason, "%s", reason);
    snprintf(w->rec->remedy, sizeof w->rec->remedy, "%s",
             remedy != NULL ? remedy : "");
  }
  w->failed = 1;
}

static void ixw_path_push(mizu_ixw *w, R_xlen_t i) {
  size_t room = sizeof w->path - w->path_len;
  if (room < 8) return;
  /* clamp like ixw_path_key: snprintf reports the would-be length, so an
     unclamped add can run path_len past the buffer */
  int n = snprintf(w->path + w->path_len, room, "[[%ld]]", (long) i);
  w->path_len += (size_t) n < room ? (size_t) n : room - 1;
}

static void ixw_path_key(mizu_ixw *w, const char *key) {
  size_t room = sizeof w->path - w->path_len;
  if (room < 2) return;
  int n = snprintf(w->path + w->path_len, room, "$%s", key);
  w->path_len += (size_t) n < room ? (size_t) n : room - 1;
}

static void ixw_path_pop(mizu_ixw *w, size_t saved) {
  w->path[saved] = '\0';
  w->path_len = saved;
}

static void ixw_node(mizu_ixw *w, SEXP x);
static void ixw_value(mizu_ixw *w, SEXP x);

/* One CHARSXP's wire form: the UTF-8 bytes through out_p (NULL = NA), the
   byte length through out_len (-1 = NA), 0 on a decline. */
static int ixw_str_size(SEXP cs, int32_t *out_len, const char **out_p) {
  if (cs == NA_STRING) {
    *out_len = -1;
    *out_p = NULL;
    return 1;
  }
  int ok;
  *out_p = ix_char_utf8(cs, &ok, out_len);
  return ok;
}

/* The emit half of ixw_str_size: bare (strv element / dict key) or the
   0x04 scalar. The pointer is the size call's — the size pass validated
   it, so the write pass encodes nothing again. */
static void ixw_str_put(mizu_ixw *w, const char *u, int32_t len, int bare) {
  if (bare) {
    IXW_PUT(w, mizu_ix_put_strelt, u, len);
  } else {
    IXW_PUT(w, mizu_ix_put_str, u, len);
  }
}

/* An atomic vector tag: resident data — and an ALTREP whose data
   pointer answers (a wrapper over a bound vector, an unmaterialized
   view) — rides mizu_ix_put_vec's one call; a pointer-less ALTREP
   crosses by value — a manual header, then *_GET_REGION in bounded
   chunks (a compact sequence is never expanded on the sender). The tag
   byte is the core's mizu_ix_tag_of table (only the six atomic wire
   types reach here). */
static int ixw_vector_geometry(mizu_ixw *w, int wire_type, uint64_t n,
                               size_t *bytes) {
  const int type = wire_type == MIZU_TYPE_INT64 ? REALSXP : wire_type;
  const size_t elt = mizu_view_sizeof_elt(type);
  if (elt == 0 || n > (SIZE_MAX - MIZU_IX_TAG8_SIZE) / elt) {
    ixw_decline(w, "the interchange vector size overflows size_t", NULL);
    return 0;
  }
  if (bytes != NULL) *bytes = (size_t) n * elt;
  return 1;
}

static void ixw_atomic_put(mizu_ixw *w, int wire_type, SEXP x) {
  const R_xlen_t n = XLENGTH(x);
  if (!ixw_vector_geometry(w, wire_type, (uint64_t) n, NULL)) return;
  const void *p = ALTREP(x) ? DATAPTR_OR_NULL(x) : mizu_view_data_ro(x);
  if (p != NULL) {
    IXW_PUT(w, mizu_ix_put_vec, wire_type, p, (uint64_t) n);
    return;
  }
  unsigned char *head = ixw_reserve(w, MIZU_IX_TAG8_SIZE);
  if (head != NULL) {
    const uint32_t tag = (uint32_t) mizu_ix_tag_of(wire_type);
    const uint64_t n64 = (uint64_t) n;
    head[0] = (unsigned char) tag;
    memcpy(head + 1, &n64, sizeof n64);
  }
  ixw_account(w, MIZU_IX_TAG8_SIZE);
  /* The element bytes start at a packed offset (the 1-byte tag and
     8-byte length ahead of them), so the destination is misaligned
     for every element type and the class's Get_region stores typed
     elements: fill an explicitly aligned scratch buffer and land the
     bytes by memcpy — the stream is unchanged. */
  const size_t elt = mizu_view_sizeof_elt(TYPEOF(x));
  _Alignas(Rcomplex) unsigned char buf[MIZU_INTEROP_ATOMIC_BUF_BYTES];
  const R_xlen_t chunk = (R_xlen_t) (sizeof buf / elt);
  for (R_xlen_t i = 0; i < n && !w->failed; i += chunk) {
    const R_xlen_t m = n - i < chunk ? n - i : chunk;
    const size_t nb = (size_t) m * elt;
    unsigned char *dst = ixw_reserve(w, nb);
    if (dst != NULL) {
      switch (TYPEOF(x)) {
      case LGLSXP: LOGICAL_GET_REGION(x, i, m, (int *) buf); break;
      case INTSXP: INTEGER_GET_REGION(x, i, m, (int *) buf); break;
      case REALSXP: REAL_GET_REGION(x, i, m, (double *) buf); break;
      case CPLXSXP: COMPLEX_GET_REGION(x, i, m, (Rcomplex *) buf); break;
      default: RAW_GET_REGION(x, i, m, (Rbyte *) buf); break;
      }
      memcpy(dst, buf, nb);
    }
    ixw_account(w, nb);
  }
}

/* One string vector's elements (the strv begin was emitted by the
   caller): ALTREP admitted — STRING_ELT walks it in place. */
static void ixw_strv_elts(mizu_ixw *w, SEXP x) {
  const R_xlen_t n = XLENGTH(x);
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP cs = STRING_ELT(x, i);
    int32_t len;
    const char *u;
    if (!ixw_str_size(cs, &len, &u)) {
      ixw_decline(w, "a string is not writable as UTF-8 (CE_BYTES or "
                     "invalid native bytes)", NULL);
      return;
    }
    ixw_str_put(w, u, len, 1);
    if (w->failed) return;
  }
}

/* A labels strv, always the vector tag — never the length-1 scalar
   collapse: names, dimnames entries and axis names. A scalar reads back
   as a Python scalar (an extent-1 dimnames entry arrives a bare str, an
   NA one as None — indistinguishable from a nil axis). */
static void ixw_strv_vec(mizu_ixw *w, SEXP x) {
  IXW_PUT(w, mizu_ix_put_strv_begin, (uint64_t) XLENGTH(x));
  ixw_strv_elts(w, x);
}

static void ixw_dict_pairs(mizu_ixw *w, SEXP names, SEXP values) {
  const R_xlen_t n = XLENGTH(values);
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP cs = STRING_ELT(names, i);
    int32_t len;
    const char *u;
    if (!ixw_str_size(cs, &len, &u) || len < 0) {
      ixw_decline(w, "a name is NA or not writable as UTF-8", NULL);
      return;
    }
    ixw_str_put(w, u, len, 1);
    size_t saved = w->path_len;
    ixw_path_key(w, CHAR(STRING_ELT(names, i)));
    ixw_node(w, VECTOR_ELT(values, i));
    ixw_path_pop(w, saved);
    if (w->failed) return;
  }
}

/* row.names on the wire: the automatic form (the compact c(NA, ±n) the
   raw ATTRIB pair carries before R 4.6, or an integer vector equal to
   1:n by value on later R) writes intv[na, ∓n]; a zero-row frame's
   integer(0) writes intv[na, 0]; any other integer or character vector
   writes as-is. */
static int ix_int_is_seq1n_chunked(SEXP rn, R_xlen_t n) {
  int buf[MIZU_INTEROP_SCAN_CHUNK];
  for (R_xlen_t i = 0; i < n; ) {
    const R_xlen_t m = n - i < MIZU_INTEROP_SCAN_CHUNK ?
      n - i : MIZU_INTEROP_SCAN_CHUNK;
    INTEGER_GET_REGION(rn, i, m, buf);
    for (R_xlen_t j = 0; j < m; j++)
      if (buf[j] != (int) (i + j + 1)) return 0;
    i += m;
  }
  return 1;
}

/* A warm scratch for the big-vector scan: the per-call malloc's
   first-touch page faults are the cost at 1e6 rows, so the buffer grows
   on demand and stays. Single-threaded staging (the core's contract —
   the stage hook runs on the verb's thread). */
static int *ix_seq_buf;
static size_t ix_seq_buf_n;

static int ix_int_is_seq1n(SEXP rn, R_xlen_t n) {
  if (XLENGTH(rn) != n || n <= 0) return 0;
  if (ALTREP(rn)) {
    /* R's compact integer sequence: the info is REALSXP c(length, first,
       incr) (R >= 4.4; R >= 4.6's automatic row.names ride it), so the
       1:n verdict is three reads. Shape-gated — a mismatch is some other
       ALTREP class and falls to the scan, never a wrong verdict. */
    SEXP info = R_altrep_data1(rn);
    if (TYPEOF(info) == REALSXP && !ALTREP(info) && XLENGTH(info) == 3) {
      const double *d = REAL(info);
      if (d[0] == (double) n && d[1] == 1 && d[2] == 1) return 1;
    }
  }
  if (n <= MIZU_INTEROP_SCAN_CHUNK || n > (R_xlen_t) 1 << 28)
    return ix_int_is_seq1n_chunked(rn, n);
  /* one flat pass: the GET_REGION fill and the compare are both
     memory-bandwidth work (a compact sequence computes its fill; the
     compare vectorizes) */
  if (ix_seq_buf_n < (size_t) n) {
    int *nb = (int *) realloc(ix_seq_buf, (size_t) n * sizeof(int));
    if (nb == NULL) {
      free(ix_seq_buf);
      ix_seq_buf = NULL;
      ix_seq_buf_n = 0;
      return ix_int_is_seq1n_chunked(rn, n);
    }
    ix_seq_buf = nb;
    ix_seq_buf_n = (size_t) n;
  }
  INTEGER_GET_REGION(rn, 0, n, ix_seq_buf);
  for (R_xlen_t j = 0; j < n; j++)
    if (ix_seq_buf[j] != (int) (j + 1)) return 0;
  return 1;
}

static void ixw_rownames(mizu_ixw *w, SEXP rn, R_xlen_t n) {
  const int compact = TYPEOF(rn) == INTSXP && XLENGTH(rn) == 2 &&
    !ALTREP(rn) && INTEGER(rn)[0] == NA_INTEGER;
  if (compact || (TYPEOF(rn) == INTSXP && XLENGTH(rn) == 0) ||
      (TYPEOF(rn) == INTSXP && ix_int_is_seq1n(rn, n))) {
    /* the compact automatic form, rebuilt at the one wire size */
    int32_t v[2];
    v[0] = NA_INTEGER;
    v[1] = compact ? INTEGER(rn)[1] : (int32_t) -n;
    IXW_PUT(w, mizu_ix_put_vec, MIZU_TYPE_INT, v, 2);
    return;
  }
  ixw_node(w, rn);
}

/* The dimnames value's wire form: the plain list (nil / strv entries)
   when its names are NULL, else attr(list, {names}) — the one site a
   names-attributed list writes the attr form rather than the 0x0d dict
   (repeated axis names are legal data, so the dict's key uniqueness
   rules it out). */
static void ixw_dimnames_put(mizu_ixw *w, SEXP dn) {
  SEXP dn_names = PROTECT(Rf_getAttrib(dn, R_NamesSymbol));
  if (dn_names != R_NilValue) {
    IXW_PUT0(w, mizu_ix_put_attr);
  }
  IXW_PUT(w, mizu_ix_put_list_begin, (uint64_t) XLENGTH(dn));
  w->depth++;
  for (R_xlen_t i = 0; i < XLENGTH(dn); i++) {
    SEXP e = VECTOR_ELT(dn, i);
    /* the entries are label positions: strv always, nil for an
       unnamed axis (ix_dimnames_ok admitted nothing else) */
    if (e == R_NilValue) {
      ixw_node(w, e);
    } else {
      ixw_strv_vec(w, e);
    }
    if (w->failed) {
      UNPROTECT(1);
      return;
    }
  }
  w->depth--;
  if (dn_names == R_NilValue) {
    UNPROTECT(1);
    return;
  }
  IXW_PUT(w, mizu_ix_put_dict_begin, 1);
  IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_NAMES,
          IX_KEYLEN(MIZU_IX_ATTR_NAMES));
  ixw_strv_vec(w, dn_names);
  UNPROTECT(1);
}

/* x's attribute pairs, keys translated to their emitted UTF-8 form and
   byte-sorted (the deterministic order of the extended frame's extras
   and the opaque subtree). keys / lens / vals are caller R_alloc'd with
   ix_attr_count(x) slots; the pair count is returned. skip_canon
   excludes the frame's canonical keys (names, class, row.names) — the
   extras collection. */
static R_xlen_t ix_pairs_sorted(SEXP x, const char **keys, int32_t *lens,
                                SEXP *vals, int skip_canon) {
  const R_xlen_t na = ix_attr_count(x);
  R_xlen_t n = 0;
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP knames = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  for (R_xlen_t i = 0; i < na; i++) {
    SEXP cs = STRING_ELT(knames, i);
    int ok;
    int32_t len;
    const char *u = ix_char_utf8(cs, &ok, &len);
    if (!ok) continue;   /* the encodable gate passed every key */
    if (skip_canon &&
        (!strcmp(u, MIZU_IX_ATTR_NAMES) ||
         !strcmp(u, MIZU_IX_ATTR_CLASS) ||
         !strcmp(u, MIZU_IX_ATTR_ROWNAMES)))
      continue;
    keys[n] = u;
    lens[n] = len;
    vals[n] = VECTOR_ELT(attrs, i);
    n++;
  }
  UNPROTECT(2);
#else
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a)) {
    if (TAG(a) == R_NilValue) continue;
    SEXP cs = PRINTNAME(TAG(a));
    int ok;
    int32_t len;
    const char *u = ix_char_utf8(cs, &ok, &len);
    if (!ok) continue;
    if (skip_canon &&
        (!strcmp(u, MIZU_IX_ATTR_NAMES) ||
         !strcmp(u, MIZU_IX_ATTR_CLASS) ||
         !strcmp(u, MIZU_IX_ATTR_ROWNAMES)))
      continue;
    keys[n] = u;
    lens[n] = len;
    vals[n] = CAR(a);
    n++;
  }
#endif
  /* insertion sort in UTF-8 byte order (memcmp to the common length, a
     prefix ahead of its extension) — attribute sets are small */
  for (R_xlen_t i = 1; i < n; i++) {
    const char *k = keys[i];
    int32_t l = lens[i];
    SEXP v = vals[i];
    R_xlen_t j = i;
    while (j > 0) {
      const int32_t m = lens[j - 1] < l ? lens[j - 1] : l;
      const int c = memcmp(keys[j - 1], k, (size_t) m);
      if (c < 0 || (c == 0 && lens[j - 1] <= l)) break;
      keys[j] = keys[j - 1];
      lens[j] = lens[j - 1];
      vals[j] = vals[j - 1];
      j--;
    }
    keys[j] = k;
    lens[j] = l;
    vals[j] = v;
  }
  return n;
}

/* The attribute dict for a whitelisted shape: pairs in the canonical
   stored order (the corpus's order — names, levels, dim, dimnames,
   class, units, row.names, tzone), each value an ordinary value. The
   extended frame's extras follow in UTF-8 byte order, each value written
   under the opaque flag (an attributed one emits the apply-as-is attr
   form, never the shape dispatch). */
static void ixw_attr_dict(mizu_ixw *w, SEXP x, mizu_ixq q, int blob) {
  SEXP names_attr = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
  SEXP klass = PROTECT(Rf_getAttrib(x, R_ClassSymbol));
  SEXP levels = PROTECT(Rf_getAttrib(x, R_LevelsSymbol));
  SEXP dim = PROTECT(Rf_getAttrib(x, R_DimSymbol));
  SEXP dn = PROTECT(Rf_getAttrib(x, R_DimNamesSymbol));
  SEXP rn = PROTECT(Rf_getAttrib(x, R_RowNamesSymbol));
  SEXP tz = PROTECT(Rf_getAttrib(x, ix_tzone_sym));
  SEXP units = PROTECT(q == MIZU_IXQ_DIFFTIME ?
    Rf_getAttrib(x, ix_units_sym) : R_NilValue);
  /* the integer64 class rides the 0x0e value tag inline (the dict skips
     the key); a blob has no value tag — the attr-shape MIZH leaf is
     REAL-typed, so the class is a pair like any other */
  const int skip_class = ix_is_int64(x) && !blob;

  R_xlen_t nex = 0;
  const char **ekeys = NULL;
  int32_t *elens = NULL;
  SEXP *evals = NULL;
  if (q == MIZU_IXQ_FRAME_EXT) {
    const R_xlen_t na = ix_attr_count(x);
    ekeys = (const char **) R_alloc((size_t) na, sizeof(char *));
    elens = (int32_t *) R_alloc((size_t) na, sizeof(int32_t));
    evals = (SEXP *) R_alloc((size_t) na, sizeof(SEXP));
    nex = ix_pairs_sorted(x, ekeys, elens, evals, 1);
  }

  /* getAttrib synthesizes a 1-D array's names from its dimnames[[1]] —
   the DIMNAMES dict carries the labels once, inside dimnames */
  const int emit_names = names_attr != R_NilValue &&
    q != MIZU_IXQ_DIMNAMES && q != MIZU_IXQ_STR_DIMNAMES;
  uint64_t count = (uint64_t) nex;
  if (emit_names) count++;
  if (levels != R_NilValue) count++;
  if (dim != R_NilValue) count++;
  if (dn != R_NilValue) count++;
  if (klass != R_NilValue && !skip_class) count++;
  if (units != R_NilValue) count++;
  if (rn != R_NilValue) count++;
  if (tz != R_NilValue) count++;
  IXW_PUT(w, mizu_ix_put_dict_begin, count);

  if (emit_names) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_NAMES,
            IX_KEYLEN(MIZU_IX_ATTR_NAMES));
    /* a label position on the {names} shape (a length-1 NA would cross
       as an NA scalar and decline one hop late); the frame's names keep
       the scalar rule (the wire's established form) */
    if (q == MIZU_IXQ_NAMES || q == MIZU_IXQ_STR_NAMES ||
        q == MIZU_IXQ_FACTOR_NAMED || q == MIZU_IXQ_ORDERED_NAMED) {
      ixw_strv_vec(w, names_attr);
    } else {
      ixw_node(w, names_attr);
    }
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (levels != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_LEVELS,
            IX_KEYLEN(MIZU_IX_ATTR_LEVELS));
    ixw_node(w, levels);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (dim != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_DIM, IX_KEYLEN(MIZU_IX_ATTR_DIM));
    ixw_node(w, dim);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (dn != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_DIMNAMES,
            IX_KEYLEN(MIZU_IX_ATTR_DIMNAMES));
    ixw_dimnames_put(w, dn);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (klass != R_NilValue && !skip_class) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_CLASS,
            IX_KEYLEN(MIZU_IX_ATTR_CLASS));
    ixw_node(w, klass);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (units != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_UNITS,
            IX_KEYLEN(MIZU_IX_ATTR_UNITS));
    ixw_node(w, units);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (rn != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_ROWNAMES,
            IX_KEYLEN(MIZU_IX_ATTR_ROWNAMES));
    ixw_rownames(w, rn,
                 TYPEOF(x) == VECSXP && XLENGTH(x) > 0 ?
                   XLENGTH(VECTOR_ELT(x, 0)) : 0);
    if (w->failed) { UNPROTECT(8); return; }
  }
  if (tz != R_NilValue) {
    IXW_PUT(w, mizu_ix_put_key, MIZU_IX_ATTR_TZONE,
            IX_KEYLEN(MIZU_IX_ATTR_TZONE));
    ixw_node(w, tz);
    if (w->failed) { UNPROTECT(8); return; }
  }
  for (R_xlen_t i = 0; i < nex; i++) {
    IXW_PUT(w, mizu_ix_put_key, ekeys[i], (uint32_t) elens[i]);
    size_t saved = w->path_len;
    ixw_path_key(w, ekeys[i]);
    w->opaque = 1;
    ixw_node(w, evals[i]);
    w->opaque = 0;
    ixw_path_pop(w, saved);
    if (w->failed) { UNPROTECT(8); return; }
  }
  UNPROTECT(8);
}

/* One attribute name the whitelisted shapes admit (the union over the
   shapes: levels+class, the frame's names/class/row.names, dim,
   dimnames, tzone, units). */
static int ix_attr_name_admitted(const char *nm) {
  return mizu_ix_attr_reserved(nm, strlen(nm)) &&
    strcmp(nm, MIZU_IX_ATTR_TSP) != 0 &&
    strcmp(nm, MIZU_IX_ATTR_TSCALE) != 0 &&
    strcmp(nm, MIZU_IX_ATTR_U64) != 0;
}

/* The catch-all attr decline names the offenders generically: the value's
   attribute names minus those the whitelisted shapes admit — a ts's tsp,
   a frame's reference, an array's dimnames. A whitelisted-name set in a
   wrong combination (a Date with a tzone) names nothing and keeps the
   bare reason. */
static void ixw_decline_attrs(mizu_ixw *w, SEXP x) {
  char names[101];
  size_t len = 0;
  int n = 0;
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP keys = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  for (R_xlen_t i = 0; i < XLENGTH(attrs); i++) {
    const char *nm = CHAR(STRING_ELT(keys, i));
    if (ix_attr_name_admitted(nm)) continue;
    int m = snprintf(names + len, sizeof names - len, "%s%s",
                     n ? ", " : "", nm);
    if ((size_t) m >= sizeof names - len) { len = sizeof names - 1; break; }
    len += (size_t) m;
    n++;
  }
  UNPROTECT(2);
#else
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a)) {
    if (TAG(a) == R_NilValue) continue;
    const char *nm = CHAR(PRINTNAME(TAG(a)));
    if (ix_attr_name_admitted(nm)) continue;
    int m = snprintf(names + len, sizeof names - len, "%s%s",
                     n ? ", " : "", nm);
    if ((size_t) m >= sizeof names - len) { len = sizeof names - 1; break; }
    len += (size_t) m;
    n++;
  }
#endif
  if (n == 0) {
    ixw_decline(w, "an attribute set outside the portable whitelist", NULL);
    return;
  }
  char reason[160];
  snprintf(reason, sizeof reason,
           "an attribute set (%s) outside the portable whitelist", names);
  ixw_decline(w, reason, NULL);
}

/* One failing frame column's cause (the caller pushed the column's path
   key): the ix_frame_col_ok checklist read as messages. The named atomic
   names no remedy — as.list(x) is the top-level advice, wrong at a
   column. An attr-set failure names the offenders at the column. */
static void ixw_diagnose_col(mizu_ixw *w, SEXP col) {
  switch (TYPEOF(col)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
  case STRSXP: {
    SEXP names = PROTECT(Rf_getAttrib(col, R_NamesSymbol));
    if (TYPEOF(col) == STRSXP &&
        Rf_getAttrib(col, R_DimSymbol) != R_NilValue) {
      ixw_decline(w, "a character matrix has no portable home", NULL);
    } else if (names != R_NilValue && TYPEOF(names) == STRSXP &&
               ix_attr_count(col) == 1) {
      ixw_decline(w, "a named atomic vector has no portable home", NULL);
    } else if (Rf_isS4(col)) {
      ixw_decline(w, "an S4 object has no portable home", NULL);
    } else {
      ixw_decline_attrs(w, col);
    }
    UNPROTECT(1);
    return;
  }
  default:
    break;
  }
  if (Rf_isS4(col)) {
    ixw_decline(w, "an S4 object has no portable home", NULL);
    return;
  }
  if (ix_class_is(col, ix_posixlt_class)) {
    ixw_decline(w, "a POSIXlt column has no portable home", NULL);
    return;
  }
  char reason[96];
  snprintf(reason, sizeof reason, "a %s column has no portable home",
           Rf_type2char(TYPEOF(col)));
  ixw_decline(w, reason, NULL);
}

/* The cold half of a NONE/ENCODABLE decline: name the cause the bare
   attr-set generic hides, reusing the qualification gates — the frame
   rules mirror ix_qualify_frame's class → names → columns → row.names
   order — so diagnosis cannot drift from qualification. A frame-classed
   value is one whose class vector ends in "data.frame"; a data.frame
   anywhere else in the vector is the misordered shape, a top-level
   POSIXlt names its POSIXct rewrite, anything else keeps the attr-set
   naming. Returns 1 when it declined. */
static int ixw_diagnose(mizu_ixw *w, SEXP x) {
  if (TYPEOF(x) == STRSXP && Rf_getAttrib(x, R_DimSymbol) != R_NilValue) {
    ixw_decline(w, "a character matrix has no portable home", NULL);
    return 1;
  }
  if (TYPEOF(x) != VECSXP) return 0;
  if (ix_class_is(x, ix_posixlt_class)) {
    ixw_decline(w, "a POSIXlt has no portable home", "as.POSIXct(x)");
    return 1;
  }
  SEXP klass = Rf_getAttrib(x, R_ClassSymbol);
  if (TYPEOF(klass) != STRSXP || XLENGTH(klass) < 1) return 0;
  SEXP last = STRING_ELT(klass, XLENGTH(klass) - 1);
  if (last == NA_STRING ||
      strcmp(CHAR(last), MIZU_IX_CLASS_DATAFRAME) != 0) {
    for (R_xlen_t i = 0; i < XLENGTH(klass); i++) {
      SEXP cl = STRING_ELT(klass, i);
      if (cl != NA_STRING &&
          strcmp(CHAR(cl), MIZU_IX_CLASS_DATAFRAME) == 0) {
        ixw_decline(w, "a data frame's class vector must end in "
                       "\"data.frame\"", NULL);
        return 1;
      }
    }
    return 0;
  }
  if (!ix_frame_names_ok(x)) {
    ixw_decline(w, "frame names must be unique, non-NA and UTF-8-writable",
                NULL);
    return 1;
  }
  R_xlen_t n = -1;
  for (R_xlen_t j = 0; j < XLENGTH(x); j++) {
    SEXP col = VECTOR_ELT(x, j);
    if (!ix_frame_col_ok(col)) {
      size_t saved = w->path_len;
      SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
      ixw_path_key(w, CHAR(STRING_ELT(names, j)));
      ixw_diagnose_col(w, col);
      ixw_path_pop(w, saved);
      UNPROTECT(1);
      return 1;
    }
    if (n < 0) n = XLENGTH(col);
  }
  if (n >= 0 && !ix_frame_rn_ok(Rf_getAttrib(x, R_RowNamesSymbol), n)) {
    ixw_decline(w, "row.names must be an integer or character vector of "
                   "the frame's length with no NA", NULL);
    return 1;
  }
  return 0;
}

static void ixw_attr(mizu_ixw *w, SEXP x, mizu_ixq q) {
  /* the ref gate never fires inside an attr shape: the whitelisted
     shapes are value-exact byte contracts (a frame's columns, a factor's
     levels), and the readers home no views there — a view in an
     attribute crosses by value (GET_REGION) */
  const int saved_refs = w->refs;
  w->refs = 0;
  if (q == MIZU_IXQ_NONE || q == MIZU_IXQ_ENCODABLE) {
    SEXP names = Rf_getAttrib(x, R_NamesSymbol);
    if (names != R_NilValue && TYPEOF(names) == STRSXP &&
        ix_attr_count(x) == 1) {
      /* the case data work hits most names its one-line rewrite */
      ixw_decline(w, "a named atomic vector has no portable home",
                  "as.list(x)");
    } else if (!ixw_diagnose(w, x)) {
      ixw_decline_attrs(w, x);
    }
    w->refs = saved_refs;
    return;
  }
  /* the gated shapes' send gate: the peer's mask must carry the bit —
     decline, never strip (metadata is data). The zero-copy filters gate
     the same verdicts for the layout tiers; the blob path routes around
     this function, its admission the filter's upstream. */
  const uint32_t need = ix_q_caps(q) &
    (MIZU_CAP_LABELED | MIZU_CAP_LABELED_STR | MIZU_CAP_ORDERED |
     MIZU_CAP_LABELED_FACTOR) & ~w->caps;
  if (need) {
    ixw_decline(w, need & MIZU_CAP_ORDERED ?
                "the peer predates the ordered factor capability" :
                need & MIZU_CAP_LABELED_FACTOR ?
                "the peer predates the named factor capability" :
                need & MIZU_CAP_LABELED_STR ?
                "the peer predates the labeled string attribute capability" :
                "the peer predates the labeled attribute capability", NULL);
    w->refs = saved_refs;
    return;
  }
  IXW_PUT0(w, mizu_ix_put_attr);
  switch (q) {
  case MIZU_IXQ_FACTOR:
  case MIZU_IXQ_ORDERED:
  case MIZU_IXQ_FACTOR_NAMED:
  case MIZU_IXQ_ORDERED_NAMED:
    ixw_atomic_put(w, MIZU_TYPE_INT, x);
    ixw_attr_dict(w, x, q, 0);
    break;
  case MIZU_IXQ_FRAME:
  case MIZU_IXQ_FRAME_EXT: {
    const R_xlen_t nc = XLENGTH(x);
    IXW_PUT(w, mizu_ix_put_list_begin, (uint64_t) nc);
    w->depth++;
    for (R_xlen_t j = 0; j < nc; j++) {
      size_t saved = w->path_len;
      ixw_path_push(w, j + 1);
      ixw_node(w, VECTOR_ELT(x, j));
      ixw_path_pop(w, saved);
      if (w->failed) break;
    }
    w->depth--;
    if (!w->failed) ixw_attr_dict(w, x, q, 0);
    break;
  }
  case MIZU_IXQ_STR_NAMES:
  case MIZU_IXQ_STR_DIM:
  case MIZU_IXQ_STR_DIMNAMES:
    ixw_strv_vec(w, x);
    ixw_attr_dict(w, x, q, 0);
    break;
  case MIZU_IXQ_NAMES:
  case MIZU_IXQ_DIM:
  case MIZU_IXQ_DIMNAMES: {
    const int code = ix_is_int64(x) ? MIZU_TYPE_INT64 :
      TYPEOF(x) == LGLSXP ? MIZU_TYPE_LGL :
      TYPEOF(x) == INTSXP ? MIZU_TYPE_INT :
      TYPEOF(x) == REALSXP ? MIZU_TYPE_REAL :
      TYPEOF(x) == CPLXSXP ? MIZU_TYPE_CPLX : MIZU_TYPE_RAW;
    ixw_atomic_put(w, code, x);
    ixw_attr_dict(w, x, q, 0);
    break;
  }
  case MIZU_IXQ_DATE:
  case MIZU_IXQ_POSIXCT:
  case MIZU_IXQ_DIFFTIME:
    ixw_atomic_put(w, MIZU_TYPE_REAL, x);
    ixw_attr_dict(w, x, q, 0);
    break;
  default:
    ixw_decline(w, "unrecognized attribute shape", NULL);
    break;
  }
  w->refs = saved_refs;
}

// The value walk ---------------------------------------------------------------------

/* The plan's SHM_VEC candidate: one layout write into the stream's single
   spill checkout, the producer-loan retain, and the ref leaf carrying the
   fresh region's name (the one tag serves both by-reference
   cases). A checkout failure (a churn race) abandons: nothing is retained
   yet, the caller re-runs with no_zc = 1. */
static void ixw_zc_leaf(mizu_ixw *w, SEXP x) {
  if (w->dst == NULL) {
    ixw_account(w, MIZU_IX_ZC_RESERVE);
    return;
  }
  size_t total = w->zc_size_hint;
  mizu_view_layout_plan probe = { 0 };
  mizu_view_layout_plan *plan = w->zc_plan;
  if (total == 0) {
    plan = &probe;
    if (!mizu_zc_eligible_foreign(x, w->inline_max, &total, w->caps, plan)) {
      /* the plan and the write cannot disagree (eligibility is a pure
         function and no verbs run between the passes) — treat as a caller
         bug, never a wrong stream */
      ixw_decline(w, "the recorded zero-copy node is no longer eligible",
                  NULL);
      return;
    }
  }
  mizu_shm *shm = NULL;
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_ABANDON)) {
    w->abandon = 1;
    w->failed = 1;
    return;
  }
#endif
  if (mizu_stage_spill_get_zc(w->h, total, &shm) != MIZU_OK) {
    w->abandon = 1;
    w->failed = 1;
    return;
  }
  size_t used = plan != NULL ?
    mizu_view_layout_write_plan_staged((unsigned char *) shm->addr, total, x,
                                       1, plan) :
    mizu_view_layout_write_staged((unsigned char *) shm->addr, total, x, 1);
  if (used > total || (TYPEOF(x) == STRSXP && used != total))
    Rf_error("mizu: layout write disagrees with its size pass");
  const size_t ref_size = 2 + shm->name_len;
  if (ref_size > MIZU_IX_ZC_RESERVE) {
    ixw_decline(w, "the zero-copy ref exceeds its reservation", NULL);
    return;
  }
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_STALE_RETAIN))
    mizu_stage_rollback(w->h);
#endif
  if (mizu_stage_retain_zc(w->h, shm) != MIZU_OK)
    Rf_error("mizu: the staged region was released before its commit");
  if (w->plan != NULL) w->plan->zc_ref_size = ref_size;
  IXW_PUT(w, mizu_ix_put_ref, shm->name, (uint32_t) shm->name_len);
}

static void ixw_node(mizu_ixw *w, SEXP x) {
  if (w->failed) return;
  if (w->depth > MIZU_IX_DEPTH_MAX) {
    ixw_decline(w, "the value nests past the depth cap (64)", NULL);
    return;
  }
  R_CheckStack();

  if (w->refs && x != R_NilValue) {
    /* the ref gate: the plan's zc node first (first encounter only —
       one checkout per stream), then a re-referenceable view. A
       materialized vector view (data2 set — the copy may hold mutations)
       or a view whose layout the peer cannot wrap falls through to the
       value write, the filter behavior. */
    if (x == w->zc_node && !w->zc_spent && w->h != NULL && !w->no_zc) {
      w->zc_spent = 1;
      ixw_zc_leaf(w, x);
      return;
    }
    /* the corpus's marker (the hook writer, never a live stage): a
       classed string stands in for a view so synthetic identifiers
       round-trip through the conformance loop */
    if (w->h == NULL && TYPEOF(x) == STRSXP && XLENGTH(x) == 1 &&
        ix_class_is(x, ix_ref_marker_class)) {
      SEXP cs = STRING_ELT(x, 0);
      IXW_PUT(w, mizu_ix_put_ref, CHAR(cs), (uint32_t) LENGTH(cs));
      return;
    }
    SEXP id = PROTECT(mizu_zc_ref_id(x, MIZU_VIEW_REF_SPAN_MAX,
                                    w->h != NULL, w->caps));
    if (id != R_NilValue) {
      SEXP cs = STRING_ELT(id, 0);
      IXW_PUT(w, mizu_ix_put_ref, CHAR(cs), (uint32_t) LENGTH(cs));
      mizu_zc_ref_mark(x);
      if (w->plan != NULL) w->plan->has_ref = 1;
      UNPROTECT(1);
      return;
    }
    UNPROTECT(1);
    /* the plan's candidate record lives in the walk itself
       (the pre-scan's predicates are the gate's own, a REF-able view
       never a candidate — the branch above returned). A layout-eligible
       node records and walks by value for its subtree size, nested
       detection suppressed; the optimistic write's tail past the first
       candidate is abandoned (selection follows the walk). */
    if (w->plan != NULL && !w->plan_suppress && !w->plan_nocand &&
        w->plan->ncand < MIZU_IX_PLAN_MAX) {
      size_t zc_total;
      if (mizu_zc_eligible_foreign(
            x, w->inline_max, &zc_total, w->caps,
            &w->plan->zc_plan[w->plan->ncand])) {
        w->dst = NULL;
        const size_t start = w->total;
        w->plan_suppress = 1;
        ixw_value(w, x);
        w->plan_suppress = 0;
        if (!w->failed) {
          w->plan->cand[w->plan->ncand] = x;
          w->plan->size[w->plan->ncand] = w->total - start;
          w->plan->zc_size[w->plan->ncand] = zc_total;
          w->plan->ncand++;
        }
        return;
      }
    }
  }

  ixw_value(w, x);
}

/* The bare atomic emission: a class-only integer64 as 0x0e; any other
   (attribute-free) atomic as the scalar form at length 1, else the
   vector tag. The opaque form's value half rides this too — an int64's
   class still rides the tag there, the dict carrying every pair. */
static void ixw_atomic_bare(mizu_ixw *w, SEXP x) {
  const SEXPTYPE ty = TYPEOF(x);
  if (mizu_view_is_int64_any(x)) {
    ixw_atomic_put(w, MIZU_TYPE_INT64, x);
    return;
  }
  const R_xlen_t n = XLENGTH(x);
  if (n == 1 && ty != RAWSXP) {
    /* GET_REGION is total (a non-ALTREP copy is its default), so the
       resident and ALTREP forms share one switch */
    switch (ty) {
    case LGLSXP: {
      int v;
      INTEGER_GET_REGION(x, 0, 1, &v);
      IXW_PUT(w, mizu_ix_put_lgl, v == NA_LOGICAL ? MIZU_IX_LGL_NA : v);
      break;
    }
    case INTSXP: {
      int v;
      INTEGER_GET_REGION(x, 0, 1, &v);
      IXW_PUT(w, mizu_ix_put_int,
              v == NA_INTEGER ? INT64_MIN : (int64_t) v);
      break;
    }
    case REALSXP: {
      double v;
      REAL_GET_REGION(x, 0, 1, &v);
      IXW_PUT(w, mizu_ix_put_real, v);
      break;
    }
    default: {
      Rcomplex v;
      COMPLEX_GET_REGION(x, 0, 1, &v);
      IXW_PUT(w, mizu_ix_put_cplx, v.r, v.i);
      break;
    }
    }
    return;
  }
  const int code = ty == LGLSXP ? MIZU_TYPE_LGL :
    ty == INTSXP ? MIZU_TYPE_INT : ty == REALSXP ? MIZU_TYPE_REAL :
    ty == CPLXSXP ? MIZU_TYPE_CPLX : MIZU_TYPE_RAW;
  ixw_atomic_put(w, code, x);
}

/* The bare string vector emission: the scalar form at length 1, else
   the strv tag (attribute-free — the opaque form's value half). */
static void ixw_strv_bare(mizu_ixw *w, SEXP x) {
  if (XLENGTH(x) != 1) {
    ixw_strv_vec(w, x);
    return;
  }
  SEXP cs = STRING_ELT(x, 0);
  int32_t len;
  const char *u;
  if (!ixw_str_size(cs, &len, &u)) {
    ixw_decline(w, "a string is not writable as UTF-8 (CE_BYTES or "
                   "invalid native bytes)", NULL);
    return;
  }
  ixw_str_put(w, u, len, 0);
}

/* The opaque-subtree attr form (an extended frame's extras): any
   encodable attribute set emits as attr(value, dict) with the pairs
   byte-sorted, class a pair like any other — the shape whitelist does
   not apply here; R reads it apply-as-is, Python never decodes it. A
   non-encodable set declines naming the path (unreachable past
   qualification: the extended frame's gate walked every extra). */
static void ixw_opaque_attr(mizu_ixw *w, SEXP x) {
  if (!ix_encodable(x, 0)) {
    ixw_decline(w, "an attribute set inside a frame extra is not "
                   "encodable", NULL);
    return;
  }
  IXW_PUT0(w, mizu_ix_put_attr);
  switch (TYPEOF(x)) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    ixw_atomic_bare(w, x);
    break;
  case STRSXP:
    ixw_strv_bare(w, x);
    break;
  default: {
    /* VECSXP (ix_encodable admitted nothing else): the bare list */
    const R_xlen_t n = XLENGTH(x);
    IXW_PUT(w, mizu_ix_put_list_begin, (uint64_t) n);
    w->depth++;
    for (R_xlen_t i = 0; i < n; i++) {
      size_t saved = w->path_len;
      ixw_path_push(w, i + 1);
      ixw_node(w, VECTOR_ELT(x, i));
      ixw_path_pop(w, saved);
      if (w->failed) return;
    }
    w->depth--;
    break;
  }
  }
  if (w->failed) return;
  const R_xlen_t na = ix_attr_count(x);
  const char **keys = (const char **) R_alloc((size_t) na, sizeof(char *));
  int32_t *lens = (int32_t *) R_alloc((size_t) na, sizeof(int32_t));
  SEXP *vals = (SEXP *) R_alloc((size_t) na, sizeof(SEXP));
  const R_xlen_t np = ix_pairs_sorted(x, keys, lens, vals, 0);
  IXW_PUT(w, mizu_ix_put_dict_begin, (uint64_t) np);
  for (R_xlen_t i = 0; i < np; i++) {
    IXW_PUT(w, mizu_ix_put_key, keys[i], (uint32_t) lens[i]);
    ixw_node(w, vals[i]);
    if (w->failed) return;
  }
}

static void ixw_tensor(mizu_ixw *w, SEXP x) {
  if (!(w->caps & MIZU_CAP_MIZT)) {
    ixw_decline(w, MIZU_TENSOR_NO_CAP, NULL);
    return;
  }
  mizu_tensor_src *src;
  const char *reason, *remedy;
  const size_t n = mizu_tensor_ix_size(x, &src, &reason, &remedy);
  if (n == 0) {
    ixw_decline(w, reason, remedy);
    return;
  }
  unsigned char *dst = ixw_reserve(w, n);
  if (dst != NULL) mizu_tensor_ix_put(dst, src);
  ixw_account(w, n);
}

/* The value dispatch (the ref gate's fall-through): every position the
   gate covers reaches here — the gate itself, or a recorded candidate's
   by-value subtree walk. */
static void ixw_value(mizu_ixw *w, SEXP x) {
  if (x == R_NilValue) {
    IXW_PUT0(w, mizu_ix_put_nil);
    return;
  }

  const SEXPTYPE ty = TYPEOF(x);
  switch (ty) {
  case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP: {
    if (Rf_isS4(x)) {
      ixw_decline(w, "an S4 object has no portable home", NULL);
      return;
    }
    if (!ANY_ATTRIB(x) ||
        (!w->opaque && mizu_view_is_int64_any(x) &&
         ix_attr_count(x) == 1)) {
      /* attribute-free (resident or ALTREP, which crosses by value), or
         the class-only integer64's 0x0e */
      ixw_atomic_bare(w, x);
      return;
    }
    if (w->opaque) {
      w->depth++;
      ixw_opaque_attr(w, x);
      w->depth--;
      return;
    }
    w->depth++;
    ixw_attr(w, x, mizu_interop_attrs_qualify(x));
    w->depth--;
    return;
  }
  case STRSXP: {
    if (Rf_isS4(x)) {
      ixw_decline(w, "an S4 object has no portable home", NULL);
      return;
    }
    if (ANY_ATTRIB(x)) {
      if (w->opaque) {
        w->depth++;
        ixw_opaque_attr(w, x);
        w->depth--;
        return;
      }
      w->depth++;
      ixw_attr(w, x, mizu_interop_attrs_qualify(x));
      w->depth--;
      return;
    }
    ixw_strv_bare(w, x);
    return;
  }
  case VECSXP: {
    if (Rf_isS4(x)) {
      ixw_decline(w, "an S4 object has no portable home", NULL);
      return;
    }
    SEXP names = PROTECT(Rf_getAttrib(x, R_NamesSymbol));
    const R_xlen_t n = XLENGTH(x);
    if (names != R_NilValue && TYPEOF(names) == STRSXP &&
        ix_attr_count(x) == 1) {
      /* a named list: the dict, names under the dict-key rules (also
         inside an opaque subtree — list order is data, and the
         names-attributed list's attr form is the dimnames value's
         alone) */
      if (!mizu_interop_names_ok(names)) {
        UNPROTECT(1);
        ixw_decline(w, "a named list has duplicate, NA, or non-UTF-8 "
                       "names", NULL);
        return;
      }
      IXW_PUT(w, mizu_ix_put_dict_begin, (uint64_t) n);
      w->depth++;
      ixw_dict_pairs(w, names, x);
      w->depth--;
      UNPROTECT(1);
      return;
    }
    UNPROTECT(1);
    if (ANY_ATTRIB(x)) {
      if (w->opaque) {
        w->depth++;
        ixw_opaque_attr(w, x);
        w->depth--;
        return;
      }
      w->depth++;
      ixw_attr(w, x, mizu_interop_attrs_qualify(x));
      w->depth--;
      return;
    }
    IXW_PUT(w, mizu_ix_put_list_begin, (uint64_t) n);
    w->depth++;
    for (R_xlen_t i = 0; i < n; i++) {
      size_t saved = w->path_len;
      ixw_path_push(w, i + 1);
      ixw_node(w, VECTOR_ELT(x, i));
      ixw_path_pop(w, saved);
      if (w->failed) return;
    }
    w->depth--;
    return;
  }
  case EXTPTRSXP:
    if (mizu_tensor_check(x)) {
      ixw_tensor(w, x);
      return;
    }
    /* fall through */
  default:
    ixw_decline(w, ty == LISTSXP ? "a pairlist has no portable home" :
                ty == SYMSXP ? "a symbol has no portable home" :
                ty == CLOSXP ? "a closure has no portable home" :
                ty == ENVSXP ? "an environment has no portable home" :
                "a value of this type has no portable home", NULL);
    return;
  }
}

/* The two-pass entry: NULL dst sizes and qualifies (0 = decline, the
   record filled); a real dst writes behind the size pass's total. A limit
   shortfall still returns the required total; arithmetic or an emitter's
   short count returns 0. caps is the peer's capability word (the labeled
   shapes' send gate; this build's own word on peer-less paths — the layout
   blob, the test hook). */
size_t mizu_interop_write(unsigned char *dst, size_t limit, SEXP x,
                          mizu_ix_decline *rec, uint32_t caps) {
  mizu_interop_stage_arm();
  const size_t n = mizu_interop_write_scoped(dst, limit, x, rec, caps);
  mizu_interop_stage_disarm();
  return n;
}

size_t mizu_interop_write_scoped(unsigned char *dst, size_t limit, SEXP x,
                                 mizu_ix_decline *rec, uint32_t caps) {
  /* the value entry is the channel mode: refs off — a view nested in a
     channel payload keeps the materialize behavior (the channel readers
     decline 0x13), and nested attribute blobs inherit this bit */
  mizu_ixw w = { .dst = dst, .limit = limit, .rec = rec,
                 .path = "x", .path_len = 1, .caps = caps };
  if (rec != NULL) {
    rec->decline = 0;
    rec->path[0] = '\0';
    rec->reason[0] = '\0';
    rec->remedy[0] = '\0';
  }
  IXW_PUT0(&w, mizu_ix_put_header);
  ixw_node(&w, x);
  return ixw_finish(&w);
}

// Task streams ----------------------------------------------------------------

/* The spec shape: the constructor's and the submit veneer's contract —
   (code, kind, positional, named). */
int mizu_interop_spec_check(SEXP spec) {
  if (TYPEOF(spec) != VECSXP || XLENGTH(spec) != MIZU_SPEC_SIZE ||
      TYPEOF(VECTOR_ELT(spec, MIZU_SPEC_CODE)) != STRSXP ||
      XLENGTH(VECTOR_ELT(spec, MIZU_SPEC_CODE)) != 1 ||
      TYPEOF(VECTOR_ELT(spec, MIZU_SPEC_KIND)) != INTSXP ||
      XLENGTH(VECTOR_ELT(spec, MIZU_SPEC_KIND)) != 1 ||
      TYPEOF(VECTOR_ELT(spec, MIZU_SPEC_POSITIONAL)) != VECSXP ||
      TYPEOF(VECTOR_ELT(spec, MIZU_SPEC_NAMED)) != VECSXP)
    return 0;
  const int kind = INTEGER(VECTOR_ELT(spec, MIZU_SPEC_KIND))[0];
  return kind >= 0 && kind <= 255;
}

/* The task fields' emission, shared by the task writer and the map
   descriptor writer: the code string, the positional list and the named
   dict directly off the spec's components — the elements through the
   generic writer, never an intermediate object. A decline (a non-portable
   argument, bad names) fills the record and marks the walk failed. */
static void ixw_task_fields(mizu_ixw *w, SEXP spec) {
  SEXP cs = STRING_ELT(VECTOR_ELT(spec, MIZU_SPEC_CODE), 0);
  int32_t clen;
  const char *cu;
  if (!ixw_str_size(cs, &clen, &cu)) {
    ixw_decline(w, "the task code is not writable as UTF-8 (CE_BYTES or "
                   "invalid native bytes)", NULL);
    return;
  }
  ixw_str_put(w, cu, clen, 0);
  if (w->failed) return;

  SEXP positional = VECTOR_ELT(spec, MIZU_SPEC_POSITIONAL);
  const R_xlen_t np = XLENGTH(positional);
  IXW_PUT(w, mizu_ix_put_list_begin, (uint64_t) np);
  for (R_xlen_t i = 0; i < np; i++) {
    size_t saved = w->path_len;
    ixw_path_push(w, i + 1);
    ixw_node(w, VECTOR_ELT(positional, i));
    ixw_path_pop(w, saved);
    if (w->failed) return;
  }

  SEXP named = VECTOR_ELT(spec, MIZU_SPEC_NAMED);
  const R_xlen_t nn = XLENGTH(named);
  SEXP names = PROTECT(Rf_getAttrib(named, R_NamesSymbol));
  if (nn > 0 &&
      (TYPEOF(names) != STRSXP || XLENGTH(names) != nn ||
       !mizu_interop_names_ok(names))) {
    UNPROTECT(1);
    ixw_decline(w, "named arguments have duplicate, NA, or non-UTF-8 "
                   "names", NULL);
    return;
  }
  IXW_PUT(w, mizu_ix_put_dict_begin, (uint64_t) nn);
  if (nn > 0) ixw_dict_pairs(w, names, named);
  UNPROTECT(1);
}

/* A foreign task with non-portable args can never run, so a decline has no
   fallback. A mid-write checkout failure abandons for a no_zc retry, never a
   partial stream (the core rolls an uncommitted checkout back at the next
   verb entry). */
mizu_ixw_status mizu_interop_write_task(
  unsigned char *dst, size_t limit, SEXP spec, uint32_t target, uint64_t ident,
  mizu_ix_decline *rec, mizu_handle *h, uint32_t caps, uint32_t inline_max,
  SEXP zc_node, size_t zc_size, int no_zc, mizu_ix_plan *plan, size_t *out_n) {
  mizu_interop_stage_arm();
  const mizu_ixw_status status = mizu_interop_write_task_scoped(
    dst, limit, spec, target, ident, rec, h, caps, inline_max, zc_node,
    zc_size, no_zc, plan, out_n);
  mizu_interop_stage_disarm();
  return status;
}

mizu_ixw_status mizu_interop_write_task_scoped(
  unsigned char *dst, size_t limit, SEXP spec, uint32_t target, uint64_t ident,
  mizu_ix_decline *rec, mizu_handle *h, uint32_t caps, uint32_t inline_max,
  SEXP zc_node, size_t zc_size, int no_zc, mizu_ix_plan *plan, size_t *out_n) {
  if (rec != NULL) {
    rec->decline = 0;
    rec->path[0] = '\0';
    rec->reason[0] = '\0';
    rec->remedy[0] = '\0';
  }
  if (!mizu_interop_spec_check(spec))
    Rf_error("mizu: a malformed mizu_call spec");
  const int kind = INTEGER(VECTOR_ELT(spec, MIZU_SPEC_KIND))[0];
  mizu_view_layout_plan *zc_plan = NULL;
  if (zc_node != R_NilValue && plan != NULL) {
    for (int i = 0; i < plan->ncand; i++) {
      if (plan->cand[i] == zc_node) {
        zc_plan = &plan->zc_plan[i];
        break;
      }
    }
  }
  if (plan != NULL) {
    plan->ncand = 0;
    plan->has_ref = 0;
    plan->zc_ref_size = 0;
  }
  const int nocand = plan == NULL || zc_node != R_NilValue || h == NULL ||
    mizu_handle_churn(h);

  mizu_ixw w = { .dst = dst, .limit = limit, .rec = rec,
                 .path = "args", .path_len = 4, .h = h, .caps = caps,
                 .inline_max = inline_max, .refs = 1, .no_zc = no_zc,
                 .zc_node = zc_node, .zc_size_hint = zc_size,
                 .zc_plan = zc_plan, .plan = plan, .plan_nocand = nocand };
  IXW_PUT0(&w, mizu_ix_put_header);
  IXW_PUT(&w, mizu_ix_put_task, (int) target, kind, ident);
  ixw_task_fields(&w, spec);
  *out_n = 0;
  if (w.abandon) return IXW_ABANDON;
  if (w.failed || w.total == 0) return IXW_DECLINE;
  *out_n = w.total;
  return IXW_OK;
}

// Map descriptors and runner tasks --------------------------------------------

/* The map descriptor's 'I' form: one complete stream, list[task, x | nil]
   — the f spec nested as a kind 0/1 task tag (target byte and submitter
   identity included, as the exec tasks'), then the list-x values as a
   bare 0x0c list (names stay submitter-side for assembly), or nil when x
   rides the raw section. */
size_t mizu_interop_write_map_desc(unsigned char *dst, size_t limit,
                                   SEXP spec, SEXP x, uint32_t target,
                                   uint64_t ident, mizu_ix_decline *rec) {
  if (rec != NULL) {
    rec->decline = 0;
    rec->path[0] = '\0';
    rec->reason[0] = '\0';
    rec->remedy[0] = '\0';
  }
  if (!mizu_interop_spec_check(spec))
    Rf_error("mizu: a malformed mizu_call spec");
  const int kind = INTEGER(VECTOR_ELT(spec, MIZU_SPEC_KIND))[0];
  if (x != R_NilValue && TYPEOF(x) != VECSXP && !mizu_view_check(x))
    Rf_error("mizu: a malformed map descriptor x");

  /* refs on: the descriptor shares the value grammar, so a
     view x crosses to foreign workers as a ref — the worker's map
     context holds the resolved view between morsels and the idle sweep
     releases it. No handle: no checkout (x rides its identifier) and no
     caps filter — a layout the workers cannot wrap declines at the
     descriptor read */
  mizu_ixw w = { .dst = dst, .limit = limit, .rec = rec,
                 .path = "args", .path_len = 4, .refs = 1 };
  /* veneer-only entry: the unconditional arm replaces any orphan */
  mizu_interop_stage_arm();
  IXW_PUT0(&w, mizu_ix_put_header);
  IXW_PUT(&w, mizu_ix_put_list_begin, 2);
  IXW_PUT(&w, mizu_ix_put_task, (int) target, kind, ident);
  ixw_task_fields(&w, spec);
  if (w.failed) return ix_armed_exit(ixw_finish(&w));
  if (x == R_NilValue) {
    IXW_PUT0(&w, mizu_ix_put_nil);
  } else if (mizu_view_check(x)) {
    /* a view x: one ref leaf, never an element walk — the worker's batch
       loop reads the resolved view off the shared pages */
    memcpy(w.path, "x", 2);
    w.path_len = 1;
    ixw_node(&w, x);
    if (w.failed) return ix_armed_exit(ixw_finish(&w));
  } else {
    const R_xlen_t n = XLENGTH(x);
    IXW_PUT(&w, mizu_ix_put_list_begin, (uint64_t) n);
    w.depth++;
    memcpy(w.path, "x", 2);
    w.path_len = 1;
    for (R_xlen_t i = 0; i < n; i++) {
      size_t saved = w.path_len;
      ixw_path_push(&w, i + 1);
      ixw_node(&w, VECTOR_ELT(x, i));
      ixw_path_pop(&w, saved);
      if (w.failed) return ix_armed_exit(ixw_finish(&w));
    }
    w.depth--;
  }
  return ix_armed_exit(ixw_finish(&w));
}

/* Bounded by the region name's MIZU_NAME_MAX, so it always fits an
   entry's inline budget; the inputs are the submit veneer's, already
   validated. Arithmetic or a short emitter still returns 0. */
_Static_assert(2 + 13 + 5 + (MIZU_NAME_MAX - 1) + MIZU_IX_TAG8_SIZE +
               MIZU_IX_TAG8_SIZE + 2 * sizeof(int64_t) <=
               MIZU_POOL_SLOT_MIN - sizeof(mizu_entry_hdr),
               "the largest runner stream fits the smallest entry budget");
size_t mizu_interop_runner_size(SEXP name, SEXP seed) {
  const size_t len = (size_t) LENGTH(STRING_ELT(name, 0));
  return 2 + 13 + 5 + len + MIZU_IX_TAG8_SIZE +
    (seed == R_NilValue ? 1 : MIZU_IX_TAG8_SIZE + 2 * sizeof(int64_t));
}

size_t mizu_interop_write_runner(unsigned char *dst, size_t limit,
                                 SEXP name, uint32_t ordinal,
                                 uint32_t generation, SEXP seed,
                                 uint32_t target, uint64_t ident) {
  mizu_ixw w = { .dst = dst, .limit = limit, .path = "x", .path_len = 1 };
  mizu_interop_stage_arm();
  IXW_PUT0(&w, mizu_ix_put_header);
  IXW_PUT(&w, mizu_ix_put_task, (int) target, MIZU_IX_TASK_RUNNER, ident);
  SEXP cs = STRING_ELT(name, 0);
  IXW_PUT(&w, mizu_ix_put_str, CHAR(cs), (int32_t) LENGTH(cs));
  IXW_PUT(&w, mizu_ix_put_int,
          mizu_ix_runner_gen_pack(ordinal, generation));
  if (seed == R_NilValue) {
    IXW_PUT0(&w, mizu_ix_put_nil);
  } else {
    int64_t pair[2];
    pair[0] = (int64_t) REAL(seed)[0];
    pair[1] = (int64_t) REAL(seed)[1];
    IXW_PUT(&w, mizu_ix_put_vec, MIZU_TYPE_INT64, pair, 2);
  }
  const size_t n = ix_armed_exit(ixw_finish(&w));
  MIZU_R_ASSERT(n == 0 || n == mizu_interop_runner_size(name, seed));
  return n;
}

// Err streams ----------------------------------------------------------------------

/* Bounded by truncation — type past 128 bytes, message past half the
   inline budget (the task flatten's share), detail past what remains, each
   cut at a UTF-8 boundary — so the frame fits the slot by construction and
   stamps INLINE with the keeperless claim: the writer cannot fail. */

static SEXP ix_cond_field(SEXP cond, const char *name) {
  if (TYPEOF(cond) != VECSXP) return R_NilValue;
  SEXP names = Rf_getAttrib(cond, R_NamesSymbol);
  if (TYPEOF(names) != STRSXP) return R_NilValue;
  R_xlen_t n = XLENGTH(cond);
  if (n > XLENGTH(names)) n = XLENGTH(names);
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP nm = STRING_ELT(names, i);
    if (nm != NA_STRING && strcmp(CHAR(nm), name) == 0)
      return VECTOR_ELT(cond, i);
  }
  return R_NilValue;
}

/* A length-1 string field's UTF-8 bytes, or NULL (absent, NA, or not
   writable as UTF-8). */
static const char *ix_cond_str(SEXP cond, const char *name, int32_t *n) {
  SEXP f = ix_cond_field(cond, name);
  if (TYPEOF(f) != STRSXP || XLENGTH(f) != 1 || STRING_ELT(f, 0) == NA_STRING)
    return NULL;
  int ok;
  const char *s = ix_char_utf8(STRING_ELT(f, 0), &ok, n);
  return ok ? s : NULL;
}

/* The call element as the detail text: deparse1 (a language or symbol
   call only — anything else is no detail). Returns a CHARSXP. */
static SEXP ix_err_call_text(SEXP call) {
  if (TYPEOF(call) != LANGSXP && TYPEOF(call) != SYMSXP)
    return Rf_mkChar("");
  SEXP q = PROTECT(Rf_lang2(Rf_install("quote"), call));
  SEXP d = PROTECT(Rf_lang2(Rf_install("deparse1"), q));
  SEXP s = PROTECT(Rf_eval(d, R_BaseEnv));
  SEXP out = Rf_mkChar("");
  if (TYPEOF(s) == STRSXP && XLENGTH(s) == 1 && STRING_ELT(s, 0) != NA_STRING)
    out = STRING_ELT(s, 0);
  UNPROTECT(3);
  return out;
}

/* A condition's numeric index field as the wire's 0-based u64: 1 when the
   field is a usable scalar (>= 1 and exactly representable in a double),
   the converted value through out. */
static int ix_err_index(SEXP cond, const char *name, uint64_t *out) {
  SEXP ix = ix_cond_field(cond, name);
  if ((TYPEOF(ix) == INTSXP || TYPEOF(ix) == REALSXP) &&
      XLENGTH(ix) == 1) {
    const double v = Rf_asReal(ix);
    if (!ISNA(v) && v >= 1 && v <= MIZU_DBL_SAFE_INT) {
      *out = (uint64_t) v - 1;             /* wire is 0-based */
      return 1;
    }
  }
  return 0;
}

/* Frame cond as an 'I' err stream: the mode logic resolves the spans
   here; the bounded framer is the core's mizu_ix_write_err (the
   byte-shape helper registry) — dst has inline_max bytes; the return is
   the stream size, always within inline_max (the budget guarantees it),
   so the caller stamps INLINE with the keeperless claim. NULL dst sizes
   only (the test hook's two-pass). */
size_t mizu_interop_write_err(unsigned char *dst, uint32_t inline_max,
                              SEXP cond) {
  mizu_interop_stage_arm();
  const size_t n = mizu_interop_write_err_scoped(dst, inline_max, cond);
  mizu_interop_stage_disarm();
  return n;
}

size_t mizu_interop_write_err_scoped(unsigned char *dst,
                                     uint32_t inline_max, SEXP cond) {
  _Static_assert(MIZU_R_CHANNEL_SLOT_MIN - sizeof(mizu_slot_hdr) >=
                 MIZU_IX_ERR_OVERHEAD &&
                 MIZU_POOL_SLOT_MIN - sizeof(mizu_rs_hdr) >=
                 MIZU_IX_ERR_OVERHEAD &&
                 MIZU_POOL_SLOT_MIN - sizeof(mizu_entry_hdr) >=
                 MIZU_IX_ERR_OVERHEAD,
                 "every production inline budget fits an error stream");
  const char *type = "", *msg = "", *detail = "";
  int32_t type_n = 0, msg_n = 0, detail_n = 0;
  int has_index = 0;
  uint64_t index = 0;

  /* remote mode: a mizu_error_remote keeps its origin fields (a relay
     preserves the original error's type) */
  SEXP klass = PROTECT(Rf_getAttrib(cond, R_ClassSymbol));
  int remote = 0;
  if (TYPEOF(klass) == STRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(klass); i++) {
      SEXP cs = STRING_ELT(klass, i);
      if (cs != NA_STRING && strcmp(CHAR(cs), "mizu_error_remote") == 0) {
        remote = 1;
        break;
      }
    }
  }
  if (remote) {
    const char *t = ix_cond_str(cond, "remote_type", &type_n);
    const char *m = ix_cond_str(cond, "message", &msg_n);
    const char *d = ix_cond_str(cond, "detail", &detail_n);
    if (t != NULL && m != NULL && d != NULL) {
      type = t;
      msg = m;
      detail = d;
      has_index = ix_err_index(cond, "index", &index);
    } else {
      remote = 0;    /* a malformed hand-built one falls to local mode */
    }
  }
  if (!remote) {
    if (TYPEOF(klass) == STRSXP && XLENGTH(klass) > 0 &&
        STRING_ELT(klass, 0) != NA_STRING) {
      int ok;
      const char *t = ix_char_utf8(STRING_ELT(klass, 0), &ok, &type_n);
      if (ok) {
        type = t;
      } else {
        type = "error";
        type_n = 5;
      }
    } else {
      type = "error";
      type_n = 5;
    }
    const char *m = ix_cond_str(cond, "message", &msg_n);
    if (m != NULL) msg = m;
    SEXP call = ix_cond_field(cond, "call");
    if (call != R_NilValue) {
      int ok;
      const char *d = ix_char_utf8(ix_err_call_text(call), &ok, &detail_n);
      if (ok) detail = d;
    }
    /* a map runner's per-element failure crosses with the in-flight
       element index (the runner's 1-based annotation; the wire is
       0-based) — flags bit 0 */
    has_index = ix_err_index(cond, "mizu_map_index", &index);
  }

  size_t n = mizu_ix_write_err(dst, inline_max,
                               type, (size_t) type_n,
                               msg, (size_t) msg_n,
                               detail, (size_t) detail_n,
                               has_index, index);
#ifdef MIZU_TEST_HOOKS
  if (mizu_test_interop_trigger(MIZU_TEST_INTEROP_ERR_BUDGET))
    n = (size_t) inline_max + 1;
#endif
  UNPROTECT(1);                    /* klass */
  if (n > (size_t) inline_max)
    Rf_error("mizu: interop error stream exceeds its inline budget");
  return n;
}

// Reader ---------------------------------------------------------------------------

NORET static void mizu_stop_interop(const char *fmt, ...)
  R_PRINTF_FORMAT(1, 2);
NORET static void mizu_stop_interop(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  Rf_error("mizu: %s", buf);
}

/* The cursor's error as the R error: the informative text rides the
   core's TLS record. */
NORET static void ixr_stop_tls(void) {
  Rf_error("mizu: %s", mizu_last_error_message());
}

static SEXP ixr_value(mizu_ix *cur, mizu_ix_refs refs, int opaque);

static void ixr_expect_str(mizu_ix *cur, mizu_ix_item *it) {
  if (mizu_ix_next(cur, it) != MIZU_OK) ixr_stop_tls();
  if (it->kind != MIZU_IX_STR)
    mizu_stop_interop("malformed interop stream: a bare string was "
                      "expected");
}

static SEXP ixr_charsxp(const mizu_ix_item *it) {
  return it->na ? NA_STRING :
    Rf_mkCharLenCE((const char *) it->ptr, (int) it->len, CE_UTF8);
}

/* Duplicate dict keys are the builder's check (the cursor holds no key
   set): interned CHARSXPs are pointer-unique, so an open-addressed
   pointer set settles it in O(n). */
typedef struct {
  SEXP *slots;
  uint32_t cap;
} ix_keyset;

static int ix_keyset_add(ix_keyset *s, SEXP key) {
  uint32_t h = (uint32_t) ((uintptr_t) key >> 4) & (s->cap - 1);
  while (s->slots[h] != NULL) {
    if (s->slots[h] == key) return 0;
    h = (h + 1) & (s->cap - 1);
  }
  s->slots[h] = key;
  return 1;
}

static void ixr_keyset_init(ix_keyset *ks, uint64_t count) {
  if (count > IX_DICT_COUNT_MAX)
    mizu_stop_interop("malformed interop stream: an implausible dict count");
  uint32_t cap = 16;
  while (cap < count * 2) cap *= 2;
  ks->slots = (SEXP *) R_alloc((size_t) cap, sizeof(SEXP));
  memset(ks->slots, 0, (size_t) cap * sizeof(SEXP));
  ks->cap = cap;
}

/* The dict pairs' read: attr_mode marks the attr tag's dict — a
   non-reserved key's value is an extended frame's extra and reads
   opaque (its subtree homes no shape checks: apply-as-is). */
static void ixr_dict_into(mizu_ix *cur, SEXP out, SEXP names, uint64_t n,
                          ix_keyset *ks, mizu_ix_refs refs, int opaque,
                          int attr_mode) {
  mizu_ix_item it;
  for (uint64_t i = 0; i < n; i++) {
    ixr_expect_str(cur, &it);
    SEXP key = PROTECT(ixr_charsxp(&it));
    if (ks != NULL && !ix_keyset_add(ks, key)) {
      UNPROTECT(1);
      mizu_stop_interop("malformed interop stream: a duplicate dict key");
    }
    SET_STRING_ELT(names, (R_xlen_t) i, key);
    const int vopaque = opaque ||
      (attr_mode &&
       !mizu_ix_attr_reserved(CHAR(key), (size_t) LENGTH(key)));
    UNPROTECT(1);
    SET_VECTOR_ELT(out, (R_xlen_t) i, ixr_value(cur, refs, vopaque));
  }
}

// The attr shape builder ------------------------------------------------------------

/* The class and attribute names for the no-home error. off tracks the
   would-be length clamped to the buffer: snprintf reports what it wanted
   to write, so a long key must not carry off past the end (the next
   call's size argument would wrap). */
NORET static void ixr_stop_no_home(SEXP attrs) {
  SEXP keys = Rf_getAttrib(attrs, R_NamesSymbol);
  char msg[512];
  size_t off = (size_t) snprintf(msg, sizeof msg,
    "no portable home for an attributed value (attributes: ");
  for (R_xlen_t i = 0; i < XLENGTH(attrs); i++) {
    off += (size_t) snprintf(msg + off, sizeof msg - off, "%s\"%s\"",
                             i == 0 ? "" : ", ",
                             CHAR(STRING_ELT(keys, i)));
    if (off >= sizeof msg) off = sizeof msg - 1;
  }
  SEXP klass = ix_dict_get(attrs, MIZU_IX_ATTR_CLASS);
  if (TYPEOF(klass) == STRSXP && XLENGTH(klass) > 0) {
    off += (size_t) snprintf(msg + off, sizeof msg - off, "; class: ");
    if (off >= sizeof msg) off = sizeof msg - 1;
    for (R_xlen_t i = 0; i < XLENGTH(klass); i++) {
      off += (size_t) snprintf(msg + off, sizeof msg - off, "%s\"%s\"",
                               i == 0 ? "" : ", ",
                               CHAR(STRING_ELT(klass, i)));
      if (off >= sizeof msg) off = sizeof msg - 1;
    }
  }
  snprintf(msg + off, sizeof msg - off, ")");
  mizu_stop_interop("%s", msg);
}

/* Apply the dict as attributes, class last (the
   mizu_view_set_attrs_from discipline). */
static void ixr_attrs_apply(SEXP value, SEXP attrs) {
  SEXP keys = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  SEXP klass = R_NilValue;
  for (R_xlen_t i = 0; i < XLENGTH(attrs); i++) {
    SEXP nm = Rf_installChar(STRING_ELT(keys, i));
    if (nm == R_ClassSymbol) {
      klass = VECTOR_ELT(attrs, i);
      continue;
    }
    Rf_setAttrib(value, nm, VECTOR_ELT(attrs, i));
  }
  if (klass != R_NilValue) Rf_classgets(value, klass);
  UNPROTECT(1);
}

/* The frame shape's shared reader validation: the column names, the
   columns' types and one length, and the row.names forms — the plain
   and extended frames enforce these identically. */
static void ixr_frame_body_check(SEXP value, SEXP attrs, SEXP cnames,
                                 SEXP rn) {
  const R_xlen_t nc = XLENGTH(value);
  if (nc < 1 || TYPEOF(cnames) != STRSXP || XLENGTH(cnames) != nc ||
      !mizu_interop_names_ok(cnames))
    ixr_stop_no_home(attrs);
  R_xlen_t n = -1;
  for (R_xlen_t j = 0; j < nc; j++) {
    SEXP col = VECTOR_ELT(value, j);
    switch (TYPEOF(col)) {
    case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    case STRSXP:
      break;
    default:
      ixr_stop_no_home(attrs);
    }
    if (ANY_ATTRIB(col)) {
      if (mizu_view_is_int64(col)) {
        if (ix_attr_count(col) != 1) ixr_stop_no_home(attrs);
      } else {
        const mizu_ixq q = mizu_interop_attrs_qualify(col);
        if (q != MIZU_IXQ_FACTOR && q != MIZU_IXQ_ORDERED &&
            q != MIZU_IXQ_DATE && q != MIZU_IXQ_POSIXCT &&
            q != MIZU_IXQ_DIFFTIME)
          ixr_stop_no_home(attrs);
      }
    }
    if (n < 0) {
      n = XLENGTH(col);
    } else if (XLENGTH(col) != n) {
      ixr_stop_no_home(attrs);
    }
  }
  switch (TYPEOF(rn)) {
  case INTSXP:
    if (XLENGTH(rn) == 2 && INTEGER(rn)[0] == NA_INTEGER) {
      if (INTEGER(rn)[1] != n && INTEGER(rn)[1] != -n)
        ixr_stop_no_home(attrs);
    } else {
      if (XLENGTH(rn) != n) ixr_stop_no_home(attrs);
      for (R_xlen_t i = 0; i < n; i++)
        if (INTEGER(rn)[i] == NA_INTEGER) ixr_stop_no_home(attrs);
    }
    break;
  case STRSXP:
    if (XLENGTH(rn) != n) ixr_stop_no_home(attrs);
    for (R_xlen_t i = 0; i < n; i++)
      if (STRING_ELT(rn, i) == NA_STRING) ixr_stop_no_home(attrs);
    break;
  default:
    ixr_stop_no_home(attrs);
  }
}

/* The apply-as-is guard for the opaque subtree (an extended frame's
   extras): the rules R's special setters enforce, checked ahead — a bad
   names length, dim product or dimnames shape longjmps mid-read at
   Rf_setAttrib, and a short names pads with NA *silently*, so a corrupt
   nested extra becomes the no-home error here instead. tsp is barred
   (reserved: R validates it at apply), comment character or NULL. */
static int ixr_special_ok(SEXP value, SEXP dict) {
  SEXP names = ix_dict_get(dict, MIZU_IX_ATTR_NAMES);
  if (names != R_NilValue &&
      (TYPEOF(names) != STRSXP || XLENGTH(names) != XLENGTH(value)))
    return 0;
  SEXP dim = ix_dict_get(dict, MIZU_IX_ATTR_DIM);
  if (dim != R_NilValue && !ix_dim_ok(dim, XLENGTH(value))) return 0;
  SEXP dn = ix_dict_get(dict, MIZU_IX_ATTR_DIMNAMES);
  if (dn != R_NilValue &&
      (dim == R_NilValue || !ix_dimnames_ok(dn, dim)))
    return 0;
  if (ix_dict_get(dict, MIZU_IX_ATTR_TSP) != R_NilValue) return 0;
  SEXP comment = ix_dict_get(dict, "comment");
  return comment == R_NilValue || TYPEOF(comment) == STRSXP;
}

/* The whitelisted shape check, then the application (validating mode:
   only foreign writers emit the inline attr tag, so the shape is
   checked before anything applies; a dict outside the whitelist is the
   informative no-home error). */
static SEXP ixr_attrs_validated(SEXP value, SEXP attrs) {
  SEXP klass = ix_dict_get(attrs, MIZU_IX_ATTR_CLASS);
  SEXP levels = ix_dict_get(attrs, MIZU_IX_ATTR_LEVELS);
  SEXP dim = ix_dict_get(attrs, MIZU_IX_ATTR_DIM);
  SEXP dn = ix_dict_get(attrs, MIZU_IX_ATTR_DIMNAMES);
  SEXP rn = ix_dict_get(attrs, MIZU_IX_ATTR_ROWNAMES);
  SEXP tz = ix_dict_get(attrs, MIZU_IX_ATTR_TZONE);
  SEXP units = ix_dict_get(attrs, MIZU_IX_ATTR_UNITS);
  SEXP fnames = ix_dict_get(attrs, MIZU_IX_ATTR_NAMES);
  const R_xlen_t na = XLENGTH(attrs);

  /* factor: value intv; attrs exactly levels, class — the plain scalar
     class or the ordered tier's two-element form (apply-as-is constructs
     the ordered factor off the class vector) — plus names on the named
     tier. The writer's contract the cursor does not cover — levels unique
     and non-NA, codes 1..k or NA — enforced here: a malformed factor gets
     the no-home decline like every other out-of-whitelist shape. */
  if (TYPEOF(value) == INTSXP && TYPEOF(levels) == STRSXP &&
      (na == 2 || (na == 3 && fnames != R_NilValue)) &&
      (ix_strv_is(klass, MIZU_IX_CLASS_FACTOR) ||
       ix_strv_is2(klass, MIZU_IX_CLASS_ORDERED, MIZU_IX_CLASS_FACTOR))) {
    if (!mizu_interop_names_ok(levels)) ixr_stop_no_home(attrs);
    if (na == 3 && !ix_names_ok(fnames, XLENGTH(value)))
      ixr_stop_no_home(attrs);
    const R_xlen_t nl = XLENGTH(levels);
    for (R_xlen_t i = 0; i < nl; i++)
      if (STRING_ELT(levels, i) == NA_STRING) ixr_stop_no_home(attrs);
    const int *codes = INTEGER(value);
    for (R_xlen_t i = 0, nv = XLENGTH(value); i < nv; i++)
      if (codes[i] != NA_INTEGER &&
          (codes[i] < 1 || (R_xlen_t) codes[i] > nl))
        ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* data.frame: value a plain list of one-length columns; attrs exactly
     names, class, row.names */
  if (TYPEOF(value) == VECSXP && !ANY_ATTRIB(value) && na == 3 &&
      ix_strv_is(klass, MIZU_IX_CLASS_DATAFRAME) && rn != R_NilValue) {
    ixr_frame_body_check(value, attrs, fnames, rn);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* dim array: attrs exactly dim, product == length (an integer64 array's
     class rides the 0x0e value tag, so its dict is {dim} alone here too) */
  if (dim != R_NilValue && na == 1) {
    switch (TYPEOF(value)) {
    case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    case STRSXP:
      break;
    default:
      ixr_stop_no_home(attrs);
    }
    const int dim_ok = TYPEOF(value) == STRSXP ?
      ix_str_dim_ok(dim, XLENGTH(value)) : ix_dim_ok(dim, XLENGTH(value));
    if (!dim_ok) ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* dim array with dimnames (MIZU_CAP_LABELED): attrs exactly dim and
     dimnames, class absent or exactly "table" (an integer64 array's own
     class still rides the 0x0e tag) */
  if (dim != R_NilValue && dn != R_NilValue && (na == 2 || na == 3)) {
    if (na == 3 && !ix_strv_is(klass, MIZU_IX_CLASS_TABLE))
      ixr_stop_no_home(attrs);
    switch (TYPEOF(value)) {
    case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
      break;
    case STRSXP:
      if (na == 2) break;
      ixr_stop_no_home(attrs);
    default:
      ixr_stop_no_home(attrs);
    }
    const int dim_ok = TYPEOF(value) == STRSXP ?
      ix_str_dim_ok(dim, XLENGTH(value)) : ix_dim_ok(dim, XLENGTH(value));
    if (!dim_ok || !ix_dimnames_ok(dn, dim)) ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* a named vector: attrs exactly names — on an atomic or string vector,
     or on a list (the dimnames carrier's names-attributed form, the one
     place that shape is not a 0x0d dict) */
  if (na == 1 && fnames != R_NilValue) {
    switch (TYPEOF(value)) {
    case LGLSXP: case INTSXP: case REALSXP: case CPLXSXP: case RAWSXP:
    case STRSXP: case VECSXP:
      break;
    default:
      ixr_stop_no_home(attrs);
    }
    if (!ix_names_ok(fnames, XLENGTH(value))) ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* Date: value realv integral days; attrs exactly class */
  if (TYPEOF(value) == REALSXP && na == 1 &&
      ix_strv_is(klass, MIZU_IX_CLASS_DATE)) {
    if (!ix_date_integral(REAL(value), XLENGTH(value)))
      ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* POSIXct: value realv epoch seconds; attrs class plus optional tzone */
  if (TYPEOF(value) == REALSXP &&
      (na == 1 || (na == 2 && tz != R_NilValue)) &&
      ix_strv_is2(klass, MIZU_IX_CLASS_POSIXCT, MIZU_IX_CLASS_POSIXT)) {
    if (tz != R_NilValue &&
        (TYPEOF(tz) != STRSXP || XLENGTH(tz) != 1 ||
         STRING_ELT(tz, 0) == NA_STRING))
      ixr_stop_no_home(attrs);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* difftime: value realv in the declared units; attrs exactly class and
     a known length-1 units */
  if (TYPEOF(value) == REALSXP && na == 2 && units != R_NilValue &&
      ix_strv_is(klass, MIZU_IX_CLASS_DIFFTIME) && ix_units_known(units)) {
    ixr_attrs_apply(value, attrs);
    return value;
  }
  /* the extended frame (MIZU_CAP_LABELED): required keys present, class
     a strv whose last element is "data.frame", every extra outside the
     reserved set, comment character or NULL — the extras read opaque
     already (the attr dict's per-key rule), so a corrupt one failed
     there; this branch's own checks mirror the writer's */
  if (TYPEOF(value) == VECSXP && !ANY_ATTRIB(value) && na >= 3 &&
      TYPEOF(klass) == STRSXP && XLENGTH(klass) >= 1 &&
      strcmp(CHAR(STRING_ELT(klass, XLENGTH(klass) - 1)),
             MIZU_IX_CLASS_DATAFRAME) == 0) {
    if (rn == R_NilValue || fnames == R_NilValue) ixr_stop_no_home(attrs);
    SEXP keys = Rf_getAttrib(attrs, R_NamesSymbol);
    for (R_xlen_t i = 0; i < na; i++) {
      const char *nm = CHAR(STRING_ELT(keys, i));
      if (!strcmp(nm, MIZU_IX_ATTR_NAMES) ||
          !strcmp(nm, MIZU_IX_ATTR_CLASS) ||
          !strcmp(nm, MIZU_IX_ATTR_ROWNAMES))
        continue;
      if (mizu_ix_attr_reserved(nm, strlen(nm)))
        ixr_stop_no_home(attrs);
      SEXP v = VECTOR_ELT(attrs, i);
      if (!strcmp(nm, "comment") && v != R_NilValue && TYPEOF(v) != STRSXP)
        ixr_stop_no_home(attrs);
    }
    ixr_frame_body_check(value, attrs, fnames, rn);
    ixr_attrs_apply(value, attrs);
    return value;
  }
  ixr_stop_no_home(attrs);
}

SEXP mizu_interop_attrs_build(SEXP value, SEXP attrs, int validate) {
  if (!validate) {
    PROTECT(value);
    PROTECT(attrs);
    ixr_attrs_apply(value, attrs);
    UNPROTECT(2);
    return value;
  }
  PROTECT(value);
  PROTECT(attrs);
  value = ixr_attrs_validated(value, attrs);
  UNPROTECT(2);
  return value;
}

// The layout attribute blob (the view layer's embedder hooks) -----------------

/* The attribute set as a plain named list — the blob's dict value for
   an arbitrary encodable set: R_getAttributes' named list on R >= 4.6,
   the pairlist walked below. Caller PROTECTs. */
static SEXP ix_attrs_list(SEXP x) {
  if (!ANY_ATTRIB(x)) return R_NilValue;
  const R_xlen_t na = ix_attr_count(x);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, na));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, na));
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP attrs = PROTECT(R_getAttributes(x));
  SEXP keys = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  for (R_xlen_t i = 0; i < na; i++) {
    SET_VECTOR_ELT(out, i, VECTOR_ELT(attrs, i));
    SET_STRING_ELT(names, i, STRING_ELT(keys, i));
  }
  UNPROTECT(2);
#else
  R_xlen_t i = 0;
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a), i++) {
    SET_VECTOR_ELT(out, i, CAR(a));
    SET_STRING_ELT(names, i, PRINTNAME(TAG(a)));
  }
#endif
  Rf_setAttrib(out, R_NamesSymbol, names);
  UNPROTECT(2);
  return out;
}

/* A whitelisted shape's blob dict: the inline writer's attr dict, so
   the wire forms are the blob's forms too (row.names normalization
   included — ixw_rownames re-detects the compact form; the generic
   dict write would emit a named-axes dimnames list as a 0x0d dict and
   decline a classed extra). No caps word: the zero-copy filter's
   admission is the gate upstream. */
static size_t ix_blob_dict_write(unsigned char *dst, size_t limit, SEXP x,
                                 mizu_ixq q) {
  mizu_ixw w = { .dst = dst, .limit = limit };
  IXW_PUT0(&w, mizu_ix_put_header);
  ixw_attr_dict(&w, x, q, 1);
  return ixw_finish(&w);
}

/* The blob size hook: a complete 'I' stream whose value is the attribute
   dict, when the set is encodable — else a decline (0) and the view
   layer's R_Serialize fallback. No peer knowledge: the zero-copy
   filter keeps a peer without MIZU_CAP_ATTRS off the layouts, and an R
   reader homes any dict. */
static size_t mizu_interop_attrs_blob_size(SEXP x) {
  const mizu_ixq q = ix_qualify_blob(x);
  if (q == MIZU_IXQ_NONE) return 0;
  if (q != MIZU_IXQ_ENCODABLE)
    return ix_blob_dict_write(NULL, 0, x, q);
  SEXP attrs = PROTECT(ix_attrs_list(x));
  size_t total = attrs == R_NilValue ? 0 :
    mizu_interop_write(NULL, 0, attrs, NULL, MIZU_R_CAPS);
  UNPROTECT(1);
  return total;
}

/* The blob write hook: emits behind the size pass's total — the two
   passes run the same qualification over the same object (the per-stage
   verdict cache makes the write pass's the size pass's own), so they
   agree (a zero return after a nonzero size is the view layer's bug
   guard, never a fallback). */
static size_t mizu_interop_attrs_blob_write(unsigned char *dst,
                                            size_t capacity, SEXP x) {
  const mizu_ixq q = ix_qualify_blob(x);
  if (q == MIZU_IXQ_NONE) return 0;
  size_t limit = capacity;
#ifdef MIZU_TEST_HOOKS
  const int short_write = mizu_test_view_mode() == MIZU_TEST_VIEW_SHORT_INTEROP;
  if (short_write && limit > 0) limit--;
#endif
  size_t total;
  if (q != MIZU_IXQ_ENCODABLE) {
    total = ix_blob_dict_write(dst, limit, x, q);
  } else {
    SEXP attrs = PROTECT(ix_attrs_list(x));
    total = attrs == R_NilValue ? 0 :
      mizu_interop_write(dst, limit, attrs, NULL, MIZU_R_CAPS);
    UNPROTECT(1);
  }
#ifdef MIZU_TEST_HOOKS
  if (short_write && total > 0) total--;
#endif
  return total;
}

/* The verbatim ns temporal landing (MIZU_CAP_MIZL_TSN): an INT64 view
   whose blob is exactly {class, tzone|units, tscale = "ns"} lands as
   POSIXct / difftime double seconds — the fallback writer's own
   (double) count * 1e-9 op, so the values are byte-identical to the
   fallback form. tscale is consumed; any other tscale shape falls
   through to apply-as-is (corrupt-or-newer house style). */
static SEXP ix_tsn_landing(SEXP result, SEXP attrs) {
  if (XLENGTH(attrs) != 3) return R_NilValue;
  SEXP tscale = ix_dict_get(attrs, MIZU_IX_ATTR_TSCALE);
  if (!ix_strv_is(tscale, "ns")) return R_NilValue;
  SEXP klass = ix_dict_get(attrs, MIZU_IX_ATTR_CLASS);
  SEXP tz = ix_dict_get(attrs, MIZU_IX_ATTR_TZONE);
  SEXP units = ix_dict_get(attrs, MIZU_IX_ATTR_UNITS);
  const int posix = tz != R_NilValue &&
    ix_strv_is2(klass, MIZU_IX_CLASS_POSIXCT, MIZU_IX_CLASS_POSIXT) &&
    TYPEOF(tz) == STRSXP && XLENGTH(tz) == 1 && STRING_ELT(tz, 0) != NA_STRING;
  const int difftime = !posix && units != R_NilValue &&
    ix_strv_is(klass, MIZU_IX_CLASS_DIFFTIME) && ix_units_known(units);
  if (!posix && !difftime) return R_NilValue;

  const R_xlen_t n = XLENGTH(result);
  SEXP out = PROTECT(Rf_allocVector(REALSXP, n));
  double *o = REAL(out);
  /* the read-only Dataptr returns the region buffer: no COW, no release */
  const int64_t *v = (const int64_t *) mizu_view_data_ro(result);
  for (R_xlen_t i = 0; i < n; i++)
    o[i] = v[i] == MIZU_NA_INT64 ? NA_REAL : (double) v[i] * 1e-9;
  Rf_setAttrib(out, posix ? ix_tzone_sym : ix_units_sym, posix ? tz : units);
  Rf_classgets(out, klass);
  UNPROTECT(1);
  return out;
}

/* The verbatim uint64 marker (MIZU_CAP_MIZL_U64V): the blob is exactly
   {u64 = TRUE} — consumed, never applied as an attribute. */
static int ix_u64_marker(SEXP attrs) {
  if (XLENGTH(attrs) != 1) return 0;
  SEXP u = ix_dict_get(attrs, MIZU_IX_ATTR_U64);
  return TYPEOF(u) == LGLSXP && XLENGTH(u) == 1 && LOGICAL(u)[0] == TRUE;
}

/* The whole-stream read (defined with the task decoders below): the
   blob hooks' opaque entry — an attr dict's extras build apply-as-is,
   the mode the blob's apply runs anyway, so an extended frame's
   classed-list extra parses where the validating mode would no-home
   it. */
static SEXP ixr_read(const unsigned char *buf, size_t len, mizu_ix_refs refs,
                     int opaque);

/* The blob parse hook (the REF gates' attrs compare): the attr dict
   read as a value — no object to apply it to, so the TSN/u64 landings
   and the apply path never run; the compare needs the verbatim dict. */
static SEXP mizu_interop_attrs_blob_parse(const unsigned char *buf,
                                          size_t size) {
  return ixr_read(buf, size, IX_REFS_DECLINE, 1);
}

/* The blob read hook: the cursor opens the 'I' stream (its own errors
   reject a malformed blob in the corrupt-region house style), the dict
   applies apply-as-is — no frame-shape validation on a layout read: an
   R reader homes any attribute set, whoever wrote the region, and a
   legitimate frame's columns legitimately escape the whitelisted shapes
   (list, matrix, Date and ordered-factor columns ride leaf blobs). A
   TSN blob substitutes a converted value instead, and a u64 marker
   re-wraps the leaf as the converting u64 class (the bits stay
   authoritative; the integer64 class never lands); returns the
   possibly-converted result. */
static SEXP mizu_interop_attrs_blob_read(SEXP result,
                                         const unsigned char *buf,
                                         size_t size) {
  SEXP attrs = PROTECT(ixr_read(buf, size, IX_REFS_DECLINE, 1));
  if (ix_is_int64(result)) {
    SEXP out = ix_tsn_landing(result, attrs);
    if (out != R_NilValue) {
      UNPROTECT(1);
      return out;
    }
    if (ix_u64_marker(attrs)) {
      out = PROTECT(mizu_view_u64_rewrap(result));
      UNPROTECT(2);
      return out;
    }
  }
  mizu_interop_attrs_build(result, attrs, 0);
  UNPROTECT(1);
  return result;
}

/* The err tag's R home: a mizu_error_remote condition as a *value* — the
   channel's remote-error discipline is that user code decides to raise
   (mizu_raise). Fields: message, remote_type, detail, and index (1-based)
   when the flags carry one. The cursor has validated the three bare
   strings as UTF-8; they are never NA. */
static SEXP ixr_err(const mizu_ix_item *it) {
  static const char *const fnames[4] =
    { "message", "remote_type", "detail", "index" };
  static const int order[3] = { 1, 0, 2 };   /* wire: type, message, detail */
  const int has_index = (it->err_flags & MIZU_IX_ERR_HAS_INDEX) != 0;
  const R_xlen_t n = has_index ? 4 : 3;
  SEXP cond = PROTECT(Rf_allocVector(VECSXP, n));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));
  SEXP klass = PROTECT(Rf_allocVector(STRSXP, 4));
  for (int i = 0; i < 3; i++) {
    SEXP s = PROTECT(Rf_allocVector(STRSXP, 1));
    SET_STRING_ELT(s, 0,
                   Rf_mkCharLenCE((const char *) it->err_str[order[i]].ptr,
                                  (int) it->err_str[order[i]].len, CE_UTF8));
    SET_VECTOR_ELT(cond, i, s);
    SET_STRING_ELT(names, i, Rf_mkChar(fnames[i]));
    UNPROTECT(1);
  }
  if (has_index) {
    const uint64_t w = it->err_index;
    SET_VECTOR_ELT(cond, 3,
                   w < (uint64_t) INT32_MAX ?
                     Rf_ScalarInteger((int) w + 1) :
                     Rf_ScalarReal((double) w + 1.0));
    SET_STRING_ELT(names, 3, Rf_mkChar(fnames[3]));
  }
  SET_STRING_ELT(klass, 0, Rf_mkChar("mizu_error_remote"));
  SET_STRING_ELT(klass, 1, Rf_mkChar("mizu_error"));
  SET_STRING_ELT(klass, 2, Rf_mkChar("error"));
  SET_STRING_ELT(klass, 3, Rf_mkChar("condition"));
  Rf_setAttrib(cond, R_NamesSymbol, names);
  Rf_classgets(cond, klass);
  UNPROTECT(3);
  return cond;
}

/* The value builder over the cursor. refs is the 0x13 mode: 0 declines
   (the channel value reader — a ref never crosses as a channel value),
   1 resolves to a view (the task decode, the map descriptor reader, and
   the pool's collect-side result reader — the counted add lands in the
   resolve, the consumer-mapping cache dedupes), 2 represents the
   identifier as a classed string for the corpus's conformance loop (the
   hook decode — never resolves, so synthetic identifiers round-trip). */
static SEXP ixr_value(mizu_ix *cur, mizu_ix_refs refs, int opaque) {
  mizu_ix_item it;
  if (mizu_ix_next(cur, &it) != MIZU_OK) ixr_stop_tls();
  R_CheckStack();

  switch (it.kind) {
  case MIZU_IX_NIL:
    return R_NilValue;
  case MIZU_IX_LGL:
    return Rf_ScalarLogical(
      it.u64[0] == MIZU_IX_LGL_NA ? NA_LOGICAL : (int) it.u64[0]);
  case MIZU_IX_INT: {
    int64_t v;
    memcpy(&v, &it.u64[0], 8);
    if (v == INT64_MIN) return Rf_ScalarInteger(NA_INTEGER);
    if (v > INT32_MIN && v <= INT32_MAX)
      return Rf_ScalarInteger((int) v);
    SEXP out = PROTECT(mizu_wire_alloc(MIZU_TYPE_INT64, 1));
    memcpy(REAL(out), &v, 8);
    UNPROTECT(1);
    return out;
  }
  case MIZU_IX_REAL: {
    double v;
    memcpy(&v, &it.u64[0], 8);
    return Rf_ScalarReal(v);
  }
  case MIZU_IX_CPLX: {
    Rcomplex v;
    memcpy(&v.r, &it.u64[0], 8);
    memcpy(&v.i, &it.u64[1], 8);
    return Rf_ScalarComplex(v);
  }
  case MIZU_IX_STR1:
    return Rf_ScalarString(ixr_charsxp(&it));
  case MIZU_IX_BYTES: {
    SEXP out = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) it.count));
    memcpy(RAW(out), it.ptr, (size_t) it.count);
    UNPROTECT(1);
    return out;
  }
  case MIZU_IX_VEC: {
    SEXP out = PROTECT(mizu_wire_alloc((int) it.type, (R_xlen_t) it.count));
    memcpy(mizu_vec_ptr(out), it.ptr,
           (size_t) it.count * mizu_view_sizeof_elt(
             it.type == MIZU_TYPE_INT64 ? REALSXP : (int) it.type));
    UNPROTECT(1);
    return out;
  }
  case MIZU_IX_STRV: {
    SEXP out = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) it.count));
    for (uint64_t i = 0; i < it.count; i++) {
      mizu_ix_item elt;
      ixr_expect_str(cur, &elt);
      SET_STRING_ELT(out, (R_xlen_t) i, ixr_charsxp(&elt));
    }
    UNPROTECT(1);
    return out;
  }
  case MIZU_IX_LIST: {
    SEXP out = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) it.count));
    for (uint64_t i = 0; i < it.count; i++)
      SET_VECTOR_ELT(out, (R_xlen_t) i, ixr_value(cur, refs, opaque));
    UNPROTECT(1);
    return out;
  }
  case MIZU_IX_DICT: {
    SEXP names = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) it.count));
    SEXP out = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) it.count));
    ix_keyset ks = { NULL, 0 };
    if (it.count != 0) ixr_keyset_init(&ks, it.count);
    ixr_dict_into(cur, out, names, it.count, it.count != 0 ? &ks : NULL,
                  refs, opaque, 0);
    Rf_setAttrib(out, R_NamesSymbol, names);
    UNPROTECT(2);
    return out;
  }
  case MIZU_IX_ATTR: {
    SEXP value = PROTECT(ixr_value(cur, refs, opaque));
    mizu_ix_item d;
    if (mizu_ix_next(cur, &d) != MIZU_OK) {
      UNPROTECT(1);
      ixr_stop_tls();
    }
    /* the attr dict (the cursor's position rule guarantees the dict
       begin): an extras value reads opaque, so a nested attr homes
       apply-as-is behind the special-setter pre-check — the top-level
       dict's own checks run in the builder either way */
    SEXP names = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) d.count));
    SEXP attrs = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) d.count));
    ix_keyset ks = { NULL, 0 };
    if (d.count != 0) ixr_keyset_init(&ks, d.count);
    ixr_dict_into(cur, attrs, names, d.count, d.count != 0 ? &ks : NULL,
                  refs, opaque, 1);
    Rf_setAttrib(attrs, R_NamesSymbol, names);
    if (opaque && !ixr_special_ok(value, attrs))
      ixr_stop_no_home(attrs);
    value = mizu_interop_attrs_build(value, attrs, opaque ? 0 : 1);
    UNPROTECT(3);
    return value;
  }
  case MIZU_IX_ERR:
    return ixr_err(&it);
  case MIZU_IX_REF: {
    if (refs == IX_REFS_DECLINE)
      mizu_stop_interop("an interop ref cannot cross as a channel value");
    _Static_assert(MIZU_VIEW_IDENTIFIER_MAX > MIZU_VIEW_REF_SPAN_MAX,
                   "a bounded ref span and its NUL fit the identifier buffer");
    char idbuf[MIZU_VIEW_IDENTIFIER_MAX];
    /* the cursor bounded the span to 1..255 */
    MIZU_R_ASSERT(it.len < sizeof idbuf);
    memcpy(idbuf, it.ptr, it.len);
    idbuf[it.len] = '\0';
    if (refs == IX_REFS_MARKER) {
      SEXP out = PROTECT(Rf_ScalarString(
        Rf_mkCharLenCE(idbuf, (int) it.len, CE_UTF8)));
      SEXP klass = PROTECT(Rf_allocVector(STRSXP, 1));
      SET_STRING_ELT(klass, 0, Rf_mkChar("mizu_ix_ref"));
      Rf_setAttrib(out, R_ClassSymbol, klass);
      UNPROTECT(2);
      return out;
    }
    SEXP out = mizu_view_resolve_id(idbuf, R_NilValue);
    if (out == R_NilValue)
      mizu_stop_interop("a malformed interop ref identifier");
    return out;
  }
  case MIZU_IX_TENSOR:
    return mizu_tensor_from_wire(it.ptr, (size_t) it.count);
  case MIZU_IX_TASK:
    mizu_stop_interop("an interop task is not a value");
  default:
    mizu_stop_interop("an unknown interop item");
  }
}

// The task stream decode ------------------------------------------------------

/* The per-field shape checks are the core's mizu_ixt_* decode shim (the
   byte-shape helper registry — the texts record through the TLS slot, so
   they reach here through ixr_stop_tls like any cursor failure); what
   stays local is the raise idiom for the plain item pulls. */
static void ixt_next(mizu_ix *cur, mizu_ix_item *it) {
  if (mizu_ix_next(cur, it) != MIZU_OK) ixr_stop_tls();
}

/* Resolve the qualified name through the worker's own namespace machinery
   (there is no name registry): pkg::fn / pkg:::fn. R_FindNamespace reads
   the namespace registry first and evals loadNamespace only on a miss —
   the eval costs ~12 us on an already-loaded namespace, and this runs per
   task. findFun searches the namespace, its imports and base — R's own
   resolution order — and raises on a miss (the exec hook contains it).
   The span is the validated UTF-8 code string. */
static SEXP ixt_resolve_name(const unsigned char *code, uint64_t len) {
  uint64_t sep = 0;
  while (sep + 1 < len && !(code[sep] == ':' && code[sep + 1] == ':')) sep++;
  uint64_t fn_off = sep + 2;
  if (fn_off < len && code[fn_off] == ':') fn_off++;
  if (sep + 1 >= len || sep == 0 || fn_off >= len)
    mizu_stop_interop("malformed task stream: the task name is not "
                      "qualified");
  SEXP pkg = PROTECT(Rf_mkCharLenCE((const char *) code, (int) sep,
                                    CE_UTF8));
  SEXP info = PROTECT(Rf_ScalarString(pkg));
  SEXP ns = PROTECT(R_FindNamespace(info));
  SEXP fn = PROTECT(Rf_mkCharLenCE((const char *) code + fn_off,
                                   (int) (len - fn_off), CE_UTF8));
  SEXP value = Rf_findFun(Rf_installChar(fn), ns);
  UNPROTECT(4);
  return value;    /* a function, anchored by the namespace */
}

/* The per-kind call construction, shared by the exec decode and the map
   descriptor decode: the cursor stands past the TASK item; builds only
   what the call needs — the name kind conses its LANGSXP directly as the
   cursor yields the arguments (the do.call shape); the source kind builds
   a closure over the named-argument frame — the parsed forms its body
   (the trailing form's value is the result), the positional arguments
   riding its "..." so the source's ..N pronouns resolve (a plain "..1"
   binding never does — the dots mechanism owns those names) — and the
   element the first formal on the map path.
   Every value is stored the moment it is allocated (the mizu_codec_read
   discipline). No finishing check: the caller owns the stream boundary.
   Raises the informative shape errors; the exec hook contains them. */
static SEXP ixt_call(mizu_ix *cur, int kind, SEXP base, int map) {
  mizu_ix_item code, pos, named;
  if (mizu_ixt_want_code(cur, &code) != MIZU_OK) ixr_stop_tls();
  if (mizu_ixt_want_list(cur, &pos) != MIZU_OK) ixr_stop_tls();
  SEXP out;
  if (kind == MIZU_IX_TASK_NAME) {
    /* fn stays protected to the end — it is the call's CAR anyway, and
       the LIFO pop order is the one rule rchk reads strictly */
    SEXP fn = PROTECT(ixt_resolve_name(code.ptr, code.len));
    out = PROTECT(Rf_lcons(fn, R_NilValue));
    SEXP tail = out;
    for (uint64_t i = 0; i < pos.count; i++) {
      SEXP cell = PROTECT(Rf_cons(R_NilValue, R_NilValue));
      SETCAR(cell, ixr_value(cur, IX_REFS_RESOLVE, 0));
      SETCDR(tail, cell);
      tail = cell;
      UNPROTECT(1);
    }
    if (mizu_ixt_want_dict(cur, &named) != MIZU_OK) ixr_stop_tls();
    ix_keyset ks = { NULL, 0 };
    if (named.count != 0) ixr_keyset_init(&ks, named.count);
    for (uint64_t i = 0; i < named.count; i++) {
      mizu_ix_item key;
      ixr_expect_str(cur, &key);
      SEXP cs = PROTECT(ixr_charsxp(&key));
      if (!ix_keyset_add(&ks, cs)) {
        UNPROTECT(1);
        mizu_stop_interop("malformed task stream: a duplicate dict key");
      }
      SEXP cell = PROTECT(Rf_cons(R_NilValue, R_NilValue));
      SET_TAG(cell, Rf_installChar(cs));
      SETCAR(cell, ixr_value(cur, IX_REFS_RESOLVE, 0));
      SETCDR(tail, cell);
      tail = cell;
      UNPROTECT(2);
    }
    UNPROTECT(2);                  /* fn, out */
    return out;
  }
  SEXP cs = PROTECT(Rf_ScalarString(ixr_charsxp(&code)));
  ParseStatus status;
  SEXP exprs = PROTECT(R_ParseVector(cs, -1, &status, R_NilValue));
  if (status != PARSE_OK)
    mizu_stop_interop("malformed task stream: the source does not parse");
  SEXP env = PROTECT(R_NewEnv(base, 0, 0));
  /* the positional arguments as a plain list (they ride the call's "..."),
     the named ones bound in the closure's frame */
  SEXP pos_args = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) pos.count));
  for (uint64_t i = 0; i < pos.count; i++)
    SET_VECTOR_ELT(pos_args, (R_xlen_t) i, ixr_value(cur, IX_REFS_RESOLVE, 0));
  if (mizu_ixt_want_dict(cur, &named) != MIZU_OK) ixr_stop_tls();
  ix_keyset ks = { NULL, 0 };
  if (named.count != 0) ixr_keyset_init(&ks, named.count);
  for (uint64_t i = 0; i < named.count; i++) {
    mizu_ix_item key;
    ixr_expect_str(cur, &key);
    SEXP kc = PROTECT(ixr_charsxp(&key));
    if (!ix_keyset_add(&ks, kc)) {
      UNPROTECT(1);
      mizu_stop_interop("malformed task stream: a duplicate dict key");
    }
    SEXP v = PROTECT(ixr_value(cur, IX_REFS_RESOLVE, 0));
    Rf_defineVar(Rf_installChar(kc), v, env);
    UNPROTECT(2);
  }
  SEXP body = PROTECT(Rf_lcons(Rf_install("{"), R_NilValue));
  SEXP tail = body;
  for (R_xlen_t i = 0; i < Rf_xlength(exprs); i++) {
    SEXP cell = PROTECT(Rf_cons(VECTOR_ELT(exprs, i), R_NilValue));
    SETCDR(tail, cell);
    tail = cell;
    UNPROTECT(1);
  }
  SEXP dots = PROTECT(Rf_cons(R_MissingArg, R_NilValue));
  SET_TAG(dots, R_DotsSymbol);
  SEXP formals = PROTECT(map ? Rf_cons(R_MissingArg, dots) : dots);
  if (map) SET_TAG(formals, Rf_install("x"));
  SEXP fn = PROTECT(R_mkClosure(formals, body, env));
  out = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(out, 0, fn);
  SET_VECTOR_ELT(out, 1, pos_args);
  UNPROTECT(9);
  return out;
}

SEXP mizu_interop_exec_task(const unsigned char *buf, size_t len, SEXP base,
                            int *kind_out, uint64_t *ident_out) {
  mizu_ix cur;
  mizu_ix_item it;
  if (mizu_ixt_open(&cur, buf, len, &it, MIZU_IX_TASK_SOURCE) != MIZU_OK)
    ixr_stop_tls();
  /* the submitter identity out ahead of every field read, so even a torn
     stream fails the task in the submitter's own format */
  *ident_out = it.u64[0];
  const int kind = (int) it.task_kind;
  *kind_out = kind;
  SEXP out = PROTECT(ixt_call(&cur, kind, base, 0));
  if (mizu_ix_end(&cur) != MIZU_OK) {
    UNPROTECT(1);
    ixr_stop_tls();
  }
  UNPROTECT(1);
  return out;
}

// The runner stream and map descriptor decodes --------------------------------

/* The submitter identity returns through ident_out as the call kinds' —
   the runner's result policy keys on it. */
SEXP mizu_interop_exec_runner(const unsigned char *buf, size_t len,
                              uint64_t *ident_out) {
  mizu_ix cur;
  mizu_ix_item it, name, gen, seed;
  if (mizu_ixt_open(&cur, buf, len, &it, MIZU_IX_TASK_RUNNER) != MIZU_OK)
    ixr_stop_tls();
  *ident_out = it.u64[0];
  if (it.task_kind != MIZU_IX_TASK_RUNNER)
    mizu_stop_interop("malformed runner stream: not a runner task");
  ixt_next(&cur, &name);
  if (name.kind != MIZU_IX_STR1 || name.na)
    mizu_stop_interop("malformed runner stream: the region name is not a "
                      "string");
  ixt_next(&cur, &gen);
  if (gen.kind != MIZU_IX_INT)
    mizu_stop_interop("malformed runner stream: the generation is not an "
                      "integer");
  ixt_next(&cur, &seed);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 4));
  int64_t word;
  memcpy(&word, &gen.u64[0], 8);
  uint32_t ordinal, generation;
  mizu_ix_runner_gen_unpack(word, &ordinal, &generation);
  SET_VECTOR_ELT(out, 0, Rf_ScalarString(ixr_charsxp(&name)));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal((double) ordinal));
  SET_VECTOR_ELT(out, 2, Rf_ScalarReal((double) generation));
  if (seed.kind == MIZU_IX_NIL) {
    SET_VECTOR_ELT(out, 3, R_NilValue);
  } else if (seed.kind == MIZU_IX_VEC && seed.type == MIZU_TYPE_INT64 &&
             seed.count == 2) {
    int64_t pair[2];
    memcpy(pair, seed.ptr, 16);
    SEXP sd = PROTECT(Rf_allocVector(REALSXP, 2));
    REAL(sd)[0] = (double) pair[0];
    REAL(sd)[1] = (double) pair[1];
    SET_VECTOR_ELT(out, 3, sd);
    UNPROTECT(1);
  } else {
    UNPROTECT(1);
    mizu_stop_interop("malformed runner stream: the seed is not nil or an "
                      "i64 pair");
  }
  if (mizu_ix_end(&cur) != MIZU_OK) {
    UNPROTECT(1);
    ixr_stop_tls();
  }
  UNPROTECT(1);
  return out;
}

/* The map descriptor's 'I' form: list[task, x | nil] — the descriptor
   reader is the one other builder with a task case (DESIGN.md): the spec
   decodes through the exec decode's per-kind construction (no stash —
   the runner task's own identity rules the result policy), the list-x
   through the generic builder. base is the frame parent for the source
   kind (the global environment — the mizu_call() contract). */
SEXP mizu_interop_read_map_desc(const unsigned char *buf, size_t len,
                                SEXP base) {
  mizu_ix cur;
  mizu_ix_item it;
  if (mizu_ix_open(&cur, buf, len) != MIZU_OK) ixr_stop_tls();
  ixt_next(&cur, &it);
  if (it.kind != MIZU_IX_LIST || it.count != 2)
    mizu_stop_interop("malformed map descriptor: not a two-element list");
  ixt_next(&cur, &it);
  if (it.kind != MIZU_IX_TASK)
    mizu_stop_interop("malformed map descriptor: no task tag");
  if (it.task_kind > MIZU_IX_TASK_SOURCE)
    mizu_stop_interop("malformed map descriptor: kind 0x%02X is not a "
                      "call spec", it.task_kind);
  SEXP task = PROTECT(ixt_call(&cur, (int) it.task_kind, base, 1));
  SEXP x = PROTECT(ixr_value(&cur, IX_REFS_RESOLVE, 0));
  if (mizu_ix_end(&cur) != MIZU_OK) {
    UNPROTECT(2);
    ixr_stop_tls();
  }
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(out, 0, Rf_ScalarInteger((int) it.task_kind));
  SET_VECTOR_ELT(out, 1, task);
  SET_VECTOR_ELT(out, 2, x);
  /* the worker's map context dispatches on the descriptor form — a class
     beats shape-sniffing beside the private (f, dots[, x]) triple */
  SEXP klass = PROTECT(Rf_allocVector(STRSXP, 1));
  SET_STRING_ELT(klass, 0, Rf_mkChar("mizu_map_ix"));
  Rf_setAttrib(out, R_ClassSymbol, klass);
  UNPROTECT(4);
  return out;
}

static SEXP ixr_read(const unsigned char *buf, size_t len, mizu_ix_refs refs,
                     int opaque) {
  mizu_ix cur;
  if (mizu_ix_open(&cur, buf, len) != MIZU_OK) ixr_stop_tls();
  SEXP out = PROTECT(ixr_value(&cur, refs, opaque));
  if (mizu_ix_end(&cur) != MIZU_OK) {
    UNPROTECT(1);
    ixr_stop_tls();
  }
  UNPROTECT(1);
  return out;
}

SEXP mizu_interop_read_mode(const unsigned char *buf, size_t len,
                            mizu_ix_refs refs) {
  return ixr_read(buf, len, refs, 0);
}

SEXP mizu_interop_read(const unsigned char *buf, size_t len) {
  return ixr_read(buf, len, IX_REFS_DECLINE, 0);
}

// Test hooks (init.c) -----------------------------------------------------------------

#ifdef MIZU_TEST_HOOKS
static uint64_t ix_test_u64(SEXP x) {
  const double value = Rf_asReal(x);
  if (!(value >= 0) || value != floor(value) || value >= MIZU_DBL_U64)
    Rf_error("mizu test: invalid interop geometry");
  return (uint64_t) value;
}

SEXP mizu_test_interop_geometry(SEXP count, SEXP wire_type) {
  mizu_ixw w = { 0 };
  size_t bytes = 0;
  const int ok = ixw_vector_geometry(&w, Rf_asInteger(wire_type),
                                     ix_test_u64(count), &bytes);
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(out, 0, Rf_ScalarLogical(ok));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal(ok ? (double) bytes : NA_REAL));
  UNPROTECT(1);
  return out;
}

SEXP mizu_test_interop_account(SEXP initial, SEXP n) {
  mizu_ixw w = { .total = (size_t) ix_test_u64(initial) };
  ixw_account(&w, (size_t) ix_test_u64(n));
  SEXP out = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(out, 0, Rf_ScalarLogical(!w.failed));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal((double) w.total));
  UNPROTECT(1);
  return out;
}
#endif

SEXP mizu_interop_write_call(SEXP object) {
  mizu_ix_decline rec;
  size_t n = mizu_interop_write(NULL, 0, object, &rec, MIZU_R_CAPS);
  if (n == 0)
    mizu_stop_interop("not portable at %s (%s)", rec.path, rec.reason);
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  size_t wrote = mizu_interop_write(RAW(bytes), n, object, NULL,
                                    MIZU_R_CAPS);
  if (wrote != n) {
    UNPROTECT(1);
    mizu_stop_interop("interop write mismatch");
  }
  UNPROTECT(1);
  return bytes;
}

SEXP mizu_interop_read_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  return mizu_interop_read(RAW(bytes), (size_t) XLENGTH(bytes));
}

/* Test streams use the default 256-byte slot's inline budget. */
#define IX_TEST_INLINE_MAX (256u - sizeof(mizu_slot_hdr))

/* The err framer, two-pass behind a budget argument. */
SEXP mizu_interop_write_err_call(SEXP cond, SEXP budget) {
  const int cap = Rf_asInteger(budget);
  if (cap < 0) Rf_error("mizu: budget must be non-negative");
  size_t n = mizu_interop_write_err(NULL, (uint32_t) cap, cond);
  SEXP out = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  if (mizu_interop_write_err(RAW(out), (uint32_t) cap, cond) != n) {
    UNPROTECT(1);
    mizu_stop_interop("interop err write mismatch");
  }
  UNPROTECT(1);
  return out;
}

/* The whole-dispatch read over a synthetic channel context (the decline
   stashes on a scratch prot chain): the 'I' branch, the private-codec
   branches, and the unlisted-byte consumed decline without a live
   channel. Returns the value, or the stashed condition on a consume. */
SEXP mizu_stream_read_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  mizu_r_handle rh = { 0 };
  SEXP prot = PROTECT(Rf_allocVector(VECSXP, MIZU_CHAN_PROT_SIZE));
  SET_VECTOR_ELT(prot, MIZU_CHAN_PROT_ZOC,
                 Rf_allocVector(VECSXP, MIZU_OPEN_CACHE_MAX));
  rh.prot = prot;
  rh.pin_slot = MIZU_CHAN_PROT_PIN;
  rh.decline_slot = MIZU_CHAN_PROT_DECLINE;
  rh.zoc.wraps = VECTOR_ELT(prot, MIZU_CHAN_PROT_ZOC);
  mizu_read_ctx ctx = { 0 };
  ctx.size = sizeof(ctx);
  ctx.binding_ctx = &rh;
  SEXP out = mizu_stream_read(RAW(bytes), (size_t) XLENGTH(bytes), &ctx, 1);
  if (out == NULL) {
    SEXP rec = VECTOR_ELT(rh.prot, rh.decline_slot);
    if (rec != R_NilValue) {
      UNPROTECT(1);
      return rec;
    }
    UNPROTECT(1);
    Rf_error("mizu: read failed");
  }
  UNPROTECT(1);
  return out;
}

/* The task writer as a stream (target a language byte, ident the whole
   submitter word as a double — the corpus's words are < 2^53). h is
   NULL (refs on, no checkout): a REF-qualifying view emits its ref leaf
   and the corpus's marker strings round-trip; no_zc exercises the
   degrade path. */
SEXP mizu_interop_write_task_call(SEXP spec, SEXP target, SEXP ident,
                                  SEXP no_zc) {
  const int t = Rf_asInteger(target);
  if (t < 0 || t > 255) Rf_error("mizu: expected a language byte");
  const uint64_t id = (uint64_t) Rf_asReal(ident);
  const int nz = Rf_asLogical(no_zc) == 1;
  mizu_ix_decline rec;
  size_t n = 0;
  mizu_ixw_status status = mizu_interop_write_task(
    NULL, 0, spec, (uint32_t) t, id, &rec, NULL, 0, IX_TEST_INLINE_MAX,
    R_NilValue, 0, nz, NULL, &n);
  if (status == IXW_DECLINE)
    mizu_stop_interop("not portable at %s (%s)", rec.path, rec.reason);
  if (status != IXW_OK) mizu_stop_interop("task sizing write abandoned");
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  size_t wrote = 0;
  status = mizu_interop_write_task(
    RAW(bytes), n, spec, (uint32_t) t, id, NULL, NULL, 0, IX_TEST_INLINE_MAX,
    R_NilValue, 0, nz, NULL, &wrote);
  if (status != IXW_OK || wrote != n) {
    UNPROTECT(1);
    mizu_stop_interop("task write mismatch");
  }
  UNPROTECT(1);
  return bytes;
}

/* The map descriptor writer as a stream: the map path's spec staging
   (x the list-x, or NULL when the raw section carries it). */
SEXP mizu_interop_map_desc_call(SEXP spec, SEXP x, SEXP target) {
  const int t = Rf_asInteger(target);
  if (t < 0 || t > 255) Rf_error("mizu: expected a language byte");
  mizu_ix_decline rec;
  size_t n = mizu_interop_write_map_desc(NULL, 0, spec, x, (uint32_t) t,
                                         MIZU_R_IDENT, &rec);
  if (n == 0)
    mizu_stop_not_portable(rec.path, rec.reason, rec.remedy);
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  size_t wrote = mizu_interop_write_map_desc(RAW(bytes), n, spec, x,
                                             (uint32_t) t, MIZU_R_IDENT,
                                             NULL);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&wrote, MIZU_TEST_INTEROP_SHORT_MAP);
#endif
  if (wrote != n) {
    UNPROTECT(1);
    mizu_stop_interop("map descriptor write mismatch");
  }
  UNPROTECT(1);
  return bytes;
}

/* The runner writer as a stream, with the submit veneer's shared argument
   validation. Ordinal and generation remain separate until the C pack. */
SEXP mizu_interop_runner_call(SEXP name, SEXP ordinal, SEXP generation,
                              SEXP seed, SEXP target, SEXP ident) {
  const int t = Rf_asInteger(target);
  if (t < 0 || t > 255) Rf_error("mizu: expected a language byte");
  uint32_t ord, gen;
  SEXP seed2 = PROTECT(
    mizu_r_runner_validate(name, ordinal, generation, seed, &ord, &gen));
  const uint64_t id = (uint64_t) Rf_asReal(ident);
  size_t n = mizu_interop_write_runner(NULL, 0, name, ord, gen, seed2,
                                       (uint32_t) t, id);
  if (n == 0 || n == SIZE_MAX)
    mizu_stop_interop("runner write failed");
  SEXP bytes = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) n));
  size_t wrote = mizu_interop_write_runner(RAW(bytes), n, name, ord, gen,
                                           seed2, (uint32_t) t, id);
#ifdef MIZU_TEST_HOOKS
  mizu_test_interop_short_rewrite(&wrote, MIZU_TEST_INTEROP_SHORT_RUNNER);
#endif
  if (wrote != n) {
    UNPROTECT(2);
    mizu_stop_interop("runner write mismatch");
  }
  UNPROTECT(2);
  return bytes;
}

/* The hook decode: the same cursor walk and shape checks as the exec
   decode, building the components for inspection (no name resolution, no
   eval). The stash is not touched — this is not a worker. */
SEXP mizu_interop_read_task_call(SEXP bytes) {
  if (TYPEOF(bytes) != RAWSXP) Rf_error("mizu: expected a raw vector");
  mizu_ix cur;
  mizu_ix_item it, code, pos, named;
  if (mizu_ixt_open(&cur, RAW(bytes), (size_t) XLENGTH(bytes), &it,
                    MIZU_IX_TASK_SOURCE) != MIZU_OK)
    ixr_stop_tls();
  if (mizu_ixt_want_code(&cur, &code) != MIZU_OK) ixr_stop_tls();
  if (mizu_ixt_want_list(&cur, &pos) != MIZU_OK) ixr_stop_tls();
  SEXP positional = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) pos.count));
  for (uint64_t i = 0; i < pos.count; i++)
    SET_VECTOR_ELT(positional, (R_xlen_t) i, ixr_value(&cur, IX_REFS_MARKER, 0));
  if (mizu_ixt_want_dict(&cur, &named) != MIZU_OK) ixr_stop_tls();
  SEXP nn = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) named.count));
  SEXP nv = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) named.count));
  ix_keyset ks = { NULL, 0 };
  if (named.count != 0) ixr_keyset_init(&ks, named.count);
  for (uint64_t i = 0; i < named.count; i++) {
    mizu_ix_item key;
    ixr_expect_str(&cur, &key);
    SEXP kc = PROTECT(ixr_charsxp(&key));
    if (!ix_keyset_add(&ks, kc)) {
      UNPROTECT(1);
      mizu_stop_interop("malformed task stream: a duplicate dict key");
    }
    SET_STRING_ELT(nn, (R_xlen_t) i, kc);
    SET_VECTOR_ELT(nv, (R_xlen_t) i, ixr_value(&cur, IX_REFS_MARKER, 0));
    UNPROTECT(1);
  }
  Rf_setAttrib(nv, R_NamesSymbol, nn);
  if (mizu_ix_end(&cur) != MIZU_OK) {
    UNPROTECT(3);
    ixr_stop_tls();
  }
  const char *names[] = { "target", "kind", "ident", "code", "positional",
                          "named", "" };
  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(out, 0, Rf_ScalarInteger((int) it.target));
  SET_VECTOR_ELT(out, 1, Rf_ScalarInteger((int) it.task_kind));
  SET_VECTOR_ELT(out, 2, Rf_ScalarReal((double) it.u64[0]));
  SET_VECTOR_ELT(out, 3, Rf_ScalarString(ixr_charsxp(&code)));
  SET_VECTOR_ELT(out, 4, positional);
  SET_VECTOR_ELT(out, 5, nv);
  UNPROTECT(4);
  return out;
}

/* The foreign STR1: a top-level length-1 string crosses as STR1, but
   normalized to UTF-8 first — ASCII and CE_UTF8 as-is, native after the
   validity check, latin1 translated; a bytes-marked string declines
   (aux always CE_UTF8: an R peer reading it back is identical()-clean). */
mizu_str1_result mizu_interop_str1_foreign(mizu_slot_hdr *hdr,
                                           unsigned char *payload,
                                           uint32_t inline_max, SEXP x,
                                           mizu_ix_decline *rec) {
  if (TYPEOF(x) != STRSXP || XLENGTH(x) != 1 || ANY_ATTRIB(x) ||
      Rf_isS4(x))
    return MIZU_STR1_NO;
  SEXP cs = STRING_ELT(x, 0);
  if (cs == NA_STRING) {
    hdr->kind = MIZU_KIND_STR1;
    hdr->len = 0;
    hdr->aux = MIZU_STR1_NA;
    return MIZU_STR1_STAGED;
  }
  int ok;
  int32_t len;
  const char *u = ix_char_utf8(cs, &ok, &len);
  if (!ok) {
    if (rec != NULL) {
      rec->decline = 1;
      snprintf(rec->path, sizeof rec->path, "x");
      snprintf(rec->reason, sizeof rec->reason, "%s",
               "a string is not writable as UTF-8 (CE_BYTES or invalid "
               "native bytes)");
      rec->remedy[0] = '\0';
    }
    return MIZU_STR1_DECLINE;
  }
  if ((uint32_t) len > inline_max) return MIZU_STR1_NO;
  hdr->kind = MIZU_KIND_STR1;
  hdr->len = (uint32_t) len;
  hdr->aux = MIZU_CE_UTF8;
  memcpy(payload, u, (size_t) len);
  return MIZU_STR1_STAGED;
}

// Init --------------------------------------------------------------------------------

/* Fill-then-preserve, protected across the allocating mkChar calls. */
static SEXP ix_class_vec(const char *a, const char *b) {
  SEXP v = PROTECT(Rf_allocVector(STRSXP, b != NULL ? 2 : 1));
  SET_STRING_ELT(v, 0, Rf_mkChar(a));
  if (b != NULL) SET_STRING_ELT(v, 1, Rf_mkChar(b));
  R_PreserveObject(v);
  UNPROTECT(1);
  return v;
}

void mizu_interop_init(void) {
  ix_tzone_sym = Rf_install(MIZU_IX_ATTR_TZONE);
  ix_units_sym = Rf_install(MIZU_IX_ATTR_UNITS);
  ix_date_class = ix_class_vec(MIZU_IX_CLASS_DATE, NULL);
  ix_difftime_class = ix_class_vec(MIZU_IX_CLASS_DIFFTIME, NULL);
  ix_factor_class = ix_class_vec(MIZU_IX_CLASS_FACTOR, NULL);
  ix_frame_class = ix_class_vec(MIZU_IX_CLASS_DATAFRAME, NULL);
  ix_posixct_class = ix_class_vec(MIZU_IX_CLASS_POSIXCT, MIZU_IX_CLASS_POSIXT);
  ix_posixlt_class = ix_class_vec("POSIXlt", "POSIXt");
  ix_ordered_class = ix_class_vec("ordered", "factor");
  ix_ref_marker_class = ix_class_vec("mizu_ix_ref", NULL);
  /* the view layer's attribute blobs are 'I' streams from here (mori
     leaves the triple unset and keeps R_Serialize both ways) */
  mizu_view_set_attrs_hooks(mizu_interop_attrs_blob_size,
                            mizu_interop_attrs_blob_write,
                            mizu_interop_attrs_blob_read);
  mizu_view_set_attrs_parse_hook(mizu_interop_attrs_blob_parse);
}
