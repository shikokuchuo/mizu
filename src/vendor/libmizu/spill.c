



#include <stdlib.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif
#include "internal.h"







static void mizu_region_destroy(mizu_shm *shm) {
  if (shm == NULL) return;
#ifndef _WIN32
  mizu_shm_host_release(shm);
#endif
  mizu_shm_close_stack(shm, 0);
  free(shm);
}

void mizu_region_unlink(mizu_shm *shm) {
  mizu_shm_host_release(shm);
#ifdef _WIN32
  shm->handle = NULL;
#endif
}






int mizu_handle_kind(const mizu_handle *h) {
  return h->htype;
}

int mizu_handle_churn(const mizu_handle *h) {
  return h->fl.churn;
}



static size_t spill_round(size_t n) {
  size_t c = MIZU_SPILL_FL_FLOOR;
  while (c < n) c <<= 1;
  return c;
}

static void spill_collapse(mizu_shm *shm) {
#if defined(__linux__)











  if (shm->size >= MIZU_HUGE_EXTENT && !shm->collapsed &&
      madvise(shm->addr, shm->size & ~(MIZU_HUGE_EXTENT - 1),
              MADV_COLLAPSE) == 0)
    shm->collapsed = 1;
#else
  (void) shm;
#endif
}

void mizu_spill_fl_insert(mizu_spill_fl *fl, mizu_shm *shm) {
  size_t size = shm->size;
  if (size > MIZU_SPILL_FL_BYTES) {
    mizu_region_destroy(fl->large);
    fl->large = shm;
    spill_collapse(shm);
    return;
  }
  int cls = 0, slot = -1;
  for (int i = 0; i < MIZU_SPILL_FL_MAX; i++) {
    if (fl->size[i] == 0) slot = i;
    else cls += spill_round(fl->size[i]) == spill_round(size);
  }
  if (cls >= MIZU_SPILL_FL_CLASS) {
    mizu_region_destroy(shm);
    return;
  }

  while (fl->n > 0 && fl->total + size > MIZU_SPILL_FL_BYTES) {
    int vic = -1;
    for (int i = 0; i < MIZU_SPILL_FL_MAX; i++) {
      if (fl->size[i] == 0) continue;
      if (vic < 0 || fl->size[i] > fl->size[vic] ||
          (fl->size[i] == fl->size[vic] && fl->stamp[i] < fl->stamp[vic]))
        vic = i;
    }
    mizu_region_destroy(fl->regions[vic]);
    fl->regions[vic] = NULL;
    fl->total -= fl->size[vic];
    fl->size[vic] = 0;
    fl->n--;
    slot = vic;
  }
  if (slot < 0) {
    mizu_region_destroy(shm);
    return;
  }
  fl->regions[slot] = shm;
  fl->size[slot] = size;
  fl->stamp[slot] = ++fl->tick;
  fl->total += size;
  fl->n++;
  spill_collapse(shm);
}






static mizu_shm *spill_fl_pop(mizu_spill_fl *fl, size_t n) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (n > MIZU_SPILL_FL_BYTES) {

      if (fl->large != NULL && fl->large->size >= n) {
        mizu_shm *shm = fl->large;
        fl->large = NULL;
        return shm;
      }
    } else {
      int best = -1;
      for (int i = 0; i < MIZU_SPILL_FL_MAX; i++) {
        if (fl->size[i] < n || fl->size[i] == 0) continue;
        if (best < 0 || fl->size[i] < fl->size[best]) best = i;
      }
      if (best >= 0) {
        mizu_shm *shm = fl->regions[best];
        fl->regions[best] = NULL;
        fl->total -= fl->size[best];
        fl->size[best] = 0;
        fl->n--;
        return shm;
      }
    }
    if (attempt > 0 || fl->led_n == 0) break;
    mizu_ledger_sweep(fl, MIZU_LEDGER_MAX);
  }
#ifdef __linux__










  if (fl->lent_bytes > MIZU_ZC_LENT_BUDGET) fl->churn = 1;
#endif
  return NULL;
}




mizu_shm *mizu_spill_region_get(mizu_spill_fl *fl, size_t n) {
  mizu_shm *shm = NULL;
  if (fl != NULL) {
    MIZU_ASSERT(fl->staging == NULL);
    if (fl->staging != NULL) {




      mizu_spill_fl_insert(fl, fl->staging);
      fl->staging = NULL;
    }
    fl->last_reused = 0;
    shm = spill_fl_pop(fl, n);
  }
  if (shm != NULL) {
    fl->last_reused = 1;
    fl->hits++;
  } else {
    size_t cap = fl != NULL && n <= MIZU_SPILL_FL_BYTES ? spill_round(n) : n;
    mizu_errcat rc = mizu_shm_create_heap(&shm, cap);
    if (rc != MIZU_ERRCAT_NONE) {
      mizu_err_record_create(rc, "payload region", cap);
      return NULL;
    }
  }
  if (fl != NULL) fl->staging = shm;
  return shm;
}



mizu_status mizu_stage_spill_get(mizu_handle *h, size_t n, mizu_shm **out) {
  *out = NULL;
  mizu_shm *shm = mizu_spill_region_get(&h->fl, n);
  if (shm == NULL) {
    mizu_err_record(h, mizu_last_error_category(), "%s",
                   mizu_last_error_message());
    return MIZU_ERR;
  }
  *out = shm;
  return MIZU_OK;
}

mizu_status mizu_stage_spill_get_zc(mizu_handle *h, size_t n, mizu_shm **out) {
  *out = NULL;
  if (n < MIZU_HEADER_SIZE) {
    mizu_err_record(h, MIZU_ERRCAT_OTHER,
                    "zero-copy checkout smaller than the layout header");
    return MIZU_ERR;
  }
  mizu_status st = mizu_stage_spill_get(h, n, out);
  if (st != MIZU_OK) return st;
  memset((uint8_t *) (*out)->addr + MIZU_ZC_REFCOUNT_OFF, 0,
         MIZU_HEADER_SIZE - MIZU_ZC_REFCOUNT_OFF);
  return MIZU_OK;
}





static mizu_status stage_retain_live(mizu_handle *h, const mizu_shm *region) {
  if (region != NULL && region == h->fl.staging &&
      (h->fl.staging_kind == MIZU_KEEP_FREE ||
       h->fl.staging_kind == MIZU_KEEP_PIN))
    return MIZU_OK;
  mizu_err_record(h, MIZU_ERRCAT_OTHER,
                  "retain does not match the live staging checkout");
  return MIZU_ERR;
}

mizu_status mizu_stage_retain(mizu_handle *h, mizu_shm *region) {
  if (stage_retain_live(h, region) != MIZU_OK) return MIZU_ERR;
  h->fl.staging_kind = MIZU_KEEP_SPILL;
  return MIZU_OK;
}

mizu_status mizu_stage_retain_zc(mizu_handle *h, mizu_shm *region) {
  if (stage_retain_live(h, region) != MIZU_OK) return MIZU_ERR;


  atomic_store_explicit(mizu_zc_rc(region->addr), 1, memory_order_relaxed);
  atomic_store_explicit(mizu_zc_flags_(region->addr), 0, memory_order_relaxed);
  h->fl.staging_kind = MIZU_KEEP_ZC;
  return MIZU_OK;
}

void mizu_stage_pin(mizu_handle *h, void *pin) {
  h->fl.staging_pin = pin;
  if (h->fl.staging_kind == MIZU_KEEP_FREE)
    h->fl.staging_kind = MIZU_KEEP_PIN;
}



static void spill_pin_drop(mizu_handle *h, void *pin) {
  if (pin != NULL && h->binding.drop != NULL)
    h->binding.drop(h->binding.ctx, pin);
}


static void spill_staging_clear(mizu_spill_fl *fl) {
  fl->staging = NULL;
  fl->staging_pin = NULL;
  fl->staging_kind = MIZU_KEEP_FREE;
}

static void spill_surrender(mizu_spill_fl *fl, mizu_shm *shm,
                           mizu_keep_kind kind, int32_t key, int64_t pid) {
  if (shm == NULL) return;
  switch (kind) {
  case MIZU_KEEP_ZC:
    mizu_zc_release(fl, shm, key, pid);
    break;
  case MIZU_KEEP_FREE:
  case MIZU_KEEP_SPILL:
  case MIZU_KEEP_PIN:
    mizu_spill_fl_insert(fl, shm);
    break;
  }
}

void mizu_stage_rollback(mizu_handle *h) {
  mizu_spill_fl *fl = &h->fl;
  mizu_shm *shm = fl->staging;
  void *pin = fl->staging_pin;
  spill_staging_clear(fl);
  spill_pin_drop(h, pin);
  if (shm != NULL) mizu_spill_fl_insert(fl, shm);
}

void mizu_keeper_commit(mizu_handle *h, mizu_keeper *tab, uint32_t at) {
  mizu_spill_fl *fl = &h->fl;
  MIZU_ASSERT(tab[at].kind == MIZU_KEEP_FREE);
  tab[at].region = fl->staging;
  tab[at].pin = fl->staging_pin;
  tab[at].key = MIZU_LED_CHANNEL;
  tab[at].pid = 0;
  tab[at].kind = fl->staging_kind;
  spill_staging_clear(fl);
}

void mizu_keeper_release(mizu_handle *h, mizu_keeper *tab, uint32_t at) {
  mizu_keeper *k = &tab[at];
  mizu_keep_kind kind = (mizu_keep_kind) k->kind;
  if (kind == MIZU_KEEP_FREE) return;
  mizu_shm *shm = k->region;
  int32_t key = k->key;
  int64_t pid = k->pid;
  void *pin = k->pin;
  k->kind = MIZU_KEEP_FREE;
  k->region = NULL;
  k->key = MIZU_LED_CHANNEL;
  k->pid = 0;
  k->pin = NULL;
  spill_pin_drop(h, pin);
  spill_surrender(&h->fl, shm, kind, key, pid);
}

void mizu_keeper_discard(mizu_handle *h) {
  mizu_spill_fl *fl = &h->fl;
  mizu_keep_kind kind = (mizu_keep_kind) fl->staging_kind;
  mizu_shm *shm = fl->staging;
  void *pin = fl->staging_pin;
  spill_staging_clear(fl);
  spill_pin_drop(h, pin);
  spill_surrender(fl, shm, kind, MIZU_LED_CHANNEL, 0);
}


void mizu_keepers_teardown(mizu_handle *h, mizu_keeper *tab, uint32_t n) {
  if (tab == NULL) return;
  for (uint32_t i = 0; i < n; i++) {
    if (tab[i].kind == MIZU_KEEP_FREE) continue;
    mizu_region_destroy(tab[i].region);
    spill_pin_drop(h, tab[i].pin);
    tab[i].kind = MIZU_KEEP_FREE;
    tab[i].region = NULL;
    tab[i].key = MIZU_LED_CHANNEL;
    tab[i].pid = 0;
    tab[i].pin = NULL;
  }
}

void mizu_spill_fl_teardown(mizu_handle *h, mizu_spill_fl *fl) {



  spill_pin_drop(h, fl->staging_pin);
  fl->staging_pin = NULL;
  fl->staging_kind = MIZU_KEEP_FREE;
  mizu_region_destroy(fl->staging);
  fl->staging = NULL;
  for (int i = 0; i < MIZU_SPILL_FL_MAX; i++) {
    mizu_region_destroy(fl->regions[i]);
    fl->regions[i] = NULL;
    fl->size[i] = 0;
  }
  fl->n = 0;
  fl->total = 0;
  mizu_region_destroy(fl->large);
  fl->large = NULL;
  for (int i = 0; i < MIZU_LEDGER_MAX; i++) {
    mizu_region_destroy(fl->led_regions[i]);
    fl->led_regions[i] = NULL;
  }
  fl->led_n = 0;
  fl->lent_bytes = 0;


  for (uint32_t i = 0; i < fl->dropped_n; i++) {
    mizu_region_destroy(fl->dropped[i]);
  }
  free(fl->dropped);
  fl->dropped = NULL;
  fl->dropped_n = 0;
  fl->dropped_cap = 0;
}



mizu_shm *mizu_oc_lookup(mizu_open_cache *oc, const unsigned char *name,
                       uint32_t len) {
  for (int i = 0; i < MIZU_OPEN_CACHE_MAX; i++)
    if (oc->name_len[i] == len &&
        memcmp(oc->names[i], name, len) == 0) {
      oc->stamp[i] = ++oc->tick;
      oc->hits++;
      return oc->maps[i];
    }
  return NULL;
}


void mizu_oc_store(mizu_open_cache *oc, mizu_shm *shm) {
  int slot = 0;
  for (int i = 0; i < MIZU_OPEN_CACHE_MAX; i++) {
    if (oc->name_len[i] == 0) {
      slot = i;
      break;
    }
    if (oc->stamp[i] < oc->stamp[slot]) slot = i;
  }
  if (oc->name_len[slot] != 0)
    mizu_shm_close(oc->maps[slot], 0);
  oc->maps[slot] = shm;
  memcpy(oc->names[slot], shm->name, shm->name_len);
  oc->name_len[slot] = shm->name_len;
  oc->stamp[slot] = ++oc->tick;
  oc->misses++;
}

void mizu_oc_teardown(mizu_open_cache *oc) {
  for (int i = 0; i < MIZU_OPEN_CACHE_MAX; i++) {
    if (oc->maps[i] != NULL) {
      mizu_shm_close(oc->maps[i], 0);
      oc->maps[i] = NULL;
    }
    oc->name_len[i] = 0;
  }
}

mizu_shm *mizu_read_region(mizu_read_ctx *ctx, const uint8_t *name,
                         uint32_t len) {
  mizu_handle *h = ctx->handle;
  mizu_shm *shm = mizu_oc_lookup(&h->oc, name, len);
  if (shm == NULL) {
    if (len == 0 || len >= MIZU_NAME_MAX) {
      ctx->gone = 1;
      return NULL;
    }
    char nbuf[MIZU_NAME_MAX];
    memcpy(nbuf, name, len);
    nbuf[len] = '\0';


    if (!mizu_name_valid(nbuf)) {
      ctx->gone = 1;
      return NULL;
    }
    shm = mizu_shm_open_ro_heap(nbuf);
    if (shm == NULL) {


      ctx->gone = 1;
      return NULL;
    }
    mizu_oc_store(&h->oc, shm);
  }
  return shm;
}



#ifdef MIZU_DEBUG
static int spill_lent_check(const mizu_spill_fl *fl) {
  size_t total = 0;
  for (uint32_t i = 0; i < fl->led_n; i++) total += fl->led_regions[i]->size;
  for (uint32_t i = 0; i < fl->dropped_n; i++) total += fl->dropped[i]->size;
  return total == fl->lent_bytes;
}
#endif







static void mizu_overflow_drop(mizu_spill_fl *fl, mizu_shm *shm) {
  if (fl->dropped_n == fl->dropped_cap) {
    uint32_t cap = fl->dropped_cap == 0 ? 8 : 2 * fl->dropped_cap;
    mizu_shm **next = realloc(fl->dropped, cap * sizeof(*next));
    if (next == NULL) {
      mizu_region_destroy(shm);
      MIZU_ASSERT(spill_lent_check(fl));
      return;
    }
    fl->dropped = next;
    fl->dropped_cap = cap;
  }




  fl->lent_bytes += shm->size;
  mizu_shm_close_stack(shm, 0);
  fl->dropped[fl->dropped_n++] = shm;
  MIZU_ASSERT(spill_lent_check(fl));
}





void mizu_zc_release(mizu_spill_fl *fl, mizu_shm *shm, int32_t key,
                     int64_t pid) {
  uint32_t prev =
    atomic_fetch_sub_explicit(mizu_zc_rc(shm->addr), 1, memory_order_acq_rel);
  if (prev == 0) {
    mizu_region_destroy(shm);
    MIZU_ASSERT(spill_lent_check(fl));
    return;
  }
  if (prev == 1) {
    mizu_spill_fl_insert(fl, shm);
    MIZU_ASSERT(spill_lent_check(fl));
    return;
  }
  if (fl->led_n >= MIZU_LEDGER_MAX) {
    mizu_overflow_drop(fl, shm);
    return;
  }
  fl->lent_bytes += shm->size;
  fl->led_regions[fl->led_n] = shm;
  fl->led_key[fl->led_n] = key;
  fl->led_pid[fl->led_n] = pid;
  fl->led_n++;
  MIZU_ASSERT(spill_lent_check(fl));
}



static void mizu_ledger_drop(mizu_spill_fl *fl, uint32_t i) {
  fl->lent_bytes -= fl->led_regions[i]->size;




  if (fl->lent_bytes <= MIZU_ZC_LENT_BUDGET) fl->churn = 0;
  fl->led_n--;
  fl->led_regions[i] = fl->led_regions[fl->led_n];
  fl->led_regions[fl->led_n] = NULL;
  fl->led_key[i] = fl->led_key[fl->led_n];
  fl->led_pid[i] = fl->led_pid[fl->led_n];
  MIZU_ASSERT(spill_lent_check(fl));
}

void mizu_ledger_sweep(mizu_spill_fl *fl, uint32_t quota) {
  uint32_t n = fl->led_n;
  if (n == 0) {
    fl->sweep_next = 0;
    return;
  }





  uint32_t window = quota < n ? quota : n;
  uint32_t i = fl->sweep_next % n;
  for (uint32_t visited = 0; visited < window && fl->led_n > 0; visited++) {
    if (i >= fl->led_n) i = 0;
    mizu_shm *shm = fl->led_regions[i];
    uint32_t count =
      atomic_load_explicit(mizu_zc_rc(shm->addr), memory_order_acquire);
    if (count == 0) {
      mizu_ledger_drop(fl, i);
      mizu_spill_fl_insert(fl, shm);
    } else {
      i++;
    }
  }
  fl->sweep_next = fl->led_n == 0 ? 0 : i % fl->led_n;
}










void mizu_ledger_force(mizu_spill_fl *fl, int32_t kind, int32_t slot,
                       int64_t pid) {
  int32_t key = kind < 0 ? MIZU_LED_CHANNEL : MIZU_LED_KEY(kind, slot);
  uint32_t i = 0;
  while (i < fl->led_n) {
    if ((key >= 0 && fl->led_key[i] != key) ||
        (pid != 0 && fl->led_pid[i] != pid)) {
      i++;
      continue;
    }
    mizu_shm *shm = fl->led_regions[i];
    uint32_t flags =
      atomic_load_explicit(mizu_zc_flags_(shm->addr), memory_order_acquire);
    mizu_ledger_drop(fl, i);
    if (flags & MIZU_ZC_FLAG_REFHELD) {
      mizu_region_destroy(shm);
    } else {
      mizu_spill_fl_insert(fl, shm);
    }
  }
}
