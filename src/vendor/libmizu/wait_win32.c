








#include "internal.h"

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>



int mizu_parker_attach(mizu_parker *pk, _Atomic uint32_t *epoch,
                      const char *region_name, int entity, int create) {
  char name[MIZU_NAME_MAX + 16];
  int n = snprintf(name, sizeof(name), "%s.pk.%d", region_name, entity);
  if (n <= 0 || (size_t) n >= sizeof(name)) return -1;
  pk->epoch = epoch;
  pk->event = create ?
    CreateEventA(NULL, FALSE, FALSE, name) :
    OpenEventA(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
  return pk->event != NULL ? 0 : -1;
}

void mizu_parker_detach(mizu_parker *pk) {
  if (pk->event != NULL) CloseHandle((HANDLE) pk->event);
  pk->event = NULL;
  pk->epoch = NULL;
}

int mizu_park(mizu_parker *pk, uint32_t snapshot, long timeout_ms) {
  if (atomic_load_explicit(pk->epoch, memory_order_acquire) != snapshot)
    return MIZU_PARK_WOKEN;
  if (timeout_ms == 0) return MIZU_PARK_TIMEOUT;

  DWORD ms = timeout_ms < 0 ? INFINITE : (DWORD) timeout_ms;
  DWORD r = WaitForSingleObject((HANDLE) pk->event, ms);



  return r == WAIT_OBJECT_0 ? MIZU_PARK_WOKEN : MIZU_PARK_TIMEOUT;
}

void mizu_unpark(mizu_parker *pk) {
  atomic_fetch_add_explicit(pk->epoch, 1, memory_order_release);
  SetEvent((HANDLE) pk->event);
}



void mizu_unpark_all(mizu_parker *pk) {
  mizu_unpark(pk);
}



struct mizu_death_watch_s {
  HANDLE process;
  HANDLE wait;
  _Atomic int *flag;
  mizu_parker pk;
  int has_pk;
  void (*cb)(void *);
  void *cb_arg;
};

static void mizu_dw_fire(struct mizu_death_watch_s *w) {
  atomic_store_explicit(w->flag, 1, memory_order_release);
  if (w->has_pk) mizu_unpark(&w->pk);
  if (w->cb != NULL) w->cb(w->cb_arg);
}

static VOID CALLBACK mizu_dw_cb(PVOID ctx, BOOLEAN timed_out) {
  (void) timed_out;
  mizu_dw_fire((struct mizu_death_watch_s *) ctx);
}

mizu_death_watch *mizu_death_watch_start2(long pid, _Atomic int *flag,
                                        const mizu_parker *pk,
                                        void (*cb)(void *), void *cb_arg) {
  struct mizu_death_watch_s *w = calloc(1, sizeof(*w));
  if (w == NULL) return NULL;
  MIZU_DW_INIT_COMMON(w, flag, pk, cb, cb_arg);

  w->process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD) pid);
  if (w->process == NULL) {


    if (GetLastError() == ERROR_INVALID_PARAMETER) {
      mizu_dw_fire(w);
      return w;
    }
    free(w);
    return NULL;
  }



  if (!RegisterWaitForSingleObject(&w->wait, w->process, mizu_dw_cb, w,
                                   INFINITE, WT_EXECUTEONLYONCE)) {
    CloseHandle(w->process);
    free(w);
    return NULL;
  }
  return w;
}

void mizu_death_watch_stop(mizu_death_watch *w) {


  if (w->wait != NULL) UnregisterWaitEx(w->wait, INVALID_HANDLE_VALUE);
  if (w->process != NULL) CloseHandle(w->process);
  free(w);
}


void mizu_death_watch_abandon(mizu_death_watch *w) {
  MIZU_ASSERT(0);
  free(w);
}

void mizu_death_listener_teardown(void) {
}






struct mizu_notify_watch_s {
  HANDLE wait;
  void (*cb)(void *);
  void *cb_arg;
};

static VOID CALLBACK mizu_nw_cb(PVOID ctx, BOOLEAN timed_out) {
  (void) timed_out;
  struct mizu_notify_watch_s *w = ctx;
  if (w->cb != NULL) w->cb(w->cb_arg);
}

mizu_notify_watch *mizu_notify_watch_start(intptr_t ep_handle,
                                         void (*cb)(void *), void *ctx) {
  struct mizu_notify_watch_s *w = calloc(1, sizeof(*w));
  if (w == NULL) return NULL;
  w->cb = cb;
  w->cb_arg = ctx;
  if (!RegisterWaitForSingleObject(&w->wait, (HANDLE) ep_handle,
                                   mizu_nw_cb, w, INFINITE, 0)) {
    free(w);
    return NULL;
  }
  return w;
}

void mizu_notify_watch_stop(mizu_notify_watch *w) {
  if (w->wait != NULL) UnregisterWaitEx(w->wait, INVALID_HANDLE_VALUE);
  free(w);
}

void mizu_notify_watch_abandon(mizu_notify_watch *w) {
  MIZU_ASSERT(0);
  free(w);
}

#endif
