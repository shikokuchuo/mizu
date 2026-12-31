



#include <stdlib.h>
#include <stdio.h>
#include "internal.h"

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int mizu_live_open(const char *path, intptr_t *out) {


  HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return -1;
  *out = (intptr_t) h;
  return 0;
}

int mizu_live_open_existing(const char *path, intptr_t *out) {
  HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return -1;
  *out = (intptr_t) h;
  return 0;
}

int mizu_live_try(intptr_t h) {
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  if (LockFileEx((HANDLE) h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                 0, 1, 0, &ov))
    return MIZU_LIVE_ACQUIRED;
  return GetLastError() == ERROR_LOCK_VIOLATION ? MIZU_LIVE_HELD : -1;
}

void mizu_live_unlock(intptr_t h) {
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  UnlockFileEx((HANDLE) h, 0, 1, 0, &ov);
}

void mizu_live_close(intptr_t h) {
  CloseHandle((HANDLE) h);
}

int mizu_live_ident(intptr_t h, uint64_t *dev, uint64_t *ino) {
  BY_HANDLE_FILE_INFORMATION info;
  if (!GetFileInformationByHandle((HANDLE) h, &info)) return -1;
  *dev = (uint64_t) info.dwVolumeSerialNumber;
  *ino = ((uint64_t) info.nFileIndexHigh << 32) | info.nFileIndexLow;
  return 0;
}




static int mizu_live_dir_default(char *buf, size_t size) {
  DWORD n = GetTempPathA((DWORD) size, buf);
  return (n > 0 && (size_t) n < size) ? 0 : -1;
}

#else

#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>







static int mizu_live_fd_bounce(int fd) {
  if (fd > 2) return fd;
  int nfd;
  do {
    nfd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
  } while (nfd < 0 && errno == EINTR);
  close(fd);
  return nfd;
}









typedef struct mizu_live_fd_s {
  intptr_t fd;
  struct mizu_live_fd_s *next;
} mizu_live_fd;

static pthread_mutex_t mizu_live_mu = PTHREAD_MUTEX_INITIALIZER;
static mizu_live_fd *mizu_live_fds;



static mizu_live_fd *mizu_live_orphaned;

static void mizu_live_atfork_prepare(void) {
  pthread_mutex_lock(&mizu_live_mu);
}

static void mizu_live_atfork_parent(void) {
  pthread_mutex_unlock(&mizu_live_mu);
}

static void mizu_live_atfork_child(void) {
  while (mizu_live_fds != NULL) {
    mizu_live_fd *n = mizu_live_fds;
    mizu_live_fds = n->next;
    close((int) n->fd);


    n->next = mizu_live_orphaned;
    mizu_live_orphaned = n;
  }
  pthread_mutex_unlock(&mizu_live_mu);
}

static pthread_once_t mizu_live_once = PTHREAD_ONCE_INIT;

static void mizu_live_atfork_install(void) {
  (void) pthread_atfork(mizu_live_atfork_prepare, mizu_live_atfork_parent,
                        mizu_live_atfork_child);
}




static void mizu_live_registry_lock(void) {
  (void) pthread_once(&mizu_live_once, mizu_live_atfork_install);
  pthread_mutex_lock(&mizu_live_mu);
}

static int mizu_live_registry_add(intptr_t fd) {
  mizu_live_fd *n = malloc(sizeof(*n));
  if (n == NULL) return -1;
  n->fd = fd;
  n->next = mizu_live_fds;
  mizu_live_fds = n;
  return 0;
}

int mizu_live_open(const char *path, intptr_t *out) {



  mizu_live_registry_lock();
  int fd;
  do {
    fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  } while (fd < 0 && errno == EINTR);
  if (fd >= 0) {




    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_uid != geteuid()) {
      close(fd);
      fd = -1;
    } else {
      fd = mizu_live_fd_bounce(fd);
      if (fd >= 0 && mizu_live_registry_add((intptr_t) fd) != 0) {
        close(fd);
        fd = -1;
      }
    }
  }
  pthread_mutex_unlock(&mizu_live_mu);
  if (fd < 0) return -1;
  *out = (intptr_t) fd;
  return 0;
}

int mizu_live_open_existing(const char *path, intptr_t *out) {
  mizu_live_registry_lock();
  int fd;
  do {
    fd = open(path, O_RDWR | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd >= 0) {
    fd = mizu_live_fd_bounce(fd);
    if (fd >= 0 && mizu_live_registry_add((intptr_t) fd) != 0) {
      close(fd);
      fd = -1;
    }
  }
  pthread_mutex_unlock(&mizu_live_mu);
  if (fd < 0) return -1;
  *out = (intptr_t) fd;
  return 0;
}

int mizu_live_try(intptr_t h) {
  if (flock((int) h, LOCK_EX | LOCK_NB) == 0) return MIZU_LIVE_ACQUIRED;
  return (errno == EWOULDBLOCK || errno == EAGAIN) ? MIZU_LIVE_HELD : -1;
}

void mizu_live_unlock(intptr_t h) {
  flock((int) h, LOCK_UN);
}

void mizu_live_close(intptr_t h) {



  mizu_live_registry_lock();
  mizu_live_fd **pp = &mizu_live_fds;
  while (*pp != NULL && (*pp)->fd != h) pp = &(*pp)->next;
  if (*pp != NULL) {
    mizu_live_fd *dead = *pp;
    *pp = dead->next;
    close((int) h);
    free(dead);
  }
  pthread_mutex_unlock(&mizu_live_mu);
}

int mizu_live_ident(intptr_t h, uint64_t *dev, uint64_t *ino) {
  struct stat st;
  if (fstat((int) h, &st) != 0) return -1;
  *dev = (uint64_t) st.st_dev;
  *ino = (uint64_t) st.st_ino;
  return 0;
}




static int mizu_live_dir_default(char *buf, size_t size) {
#ifdef __linux__
  int n = snprintf(buf, size, "/dev/shm");
  return (n > 0 && (size_t) n < size) ? 0 : -1;
#else
  return mizu_posix_temp_dir(buf, size);
#endif
}

#endif



static size_t mizu_live_dir_trim(char *buf, size_t n) {
  while (n > 1 && (buf[n - 1] == '/'
#ifdef _WIN32
                   || buf[n - 1] == '\\'
#endif
                   )) n--;
  buf[n] = '\0';
  return n;
}

const char *mizu_live_dir(void) {






  static _Thread_local char ovr[MIZU_PATH_BUF];
  static _Thread_local char def[MIZU_PATH_BUF];
  static _Thread_local int resolved = 0;
  const char *out;

  const char *env = getenv(MIZU_LIVENESS_DIR_ENV);
  if (env != NULL && env[0] != '\0') {
    size_t n = strlen(env);
    if (n >= sizeof(ovr)) n = sizeof(ovr) - 1;
    memcpy(ovr, env, n);
    mizu_live_dir_trim(ovr, n);
    out = ovr;
  } else {
    if (resolved == 0) {
      resolved = mizu_live_dir_default(def, sizeof(def)) == 0 ? 1 : -1;
      if (resolved > 0) mizu_live_dir_trim(def, strlen(def));
    }
    out = resolved > 0 ? def : NULL;
  }
  return out;
}
