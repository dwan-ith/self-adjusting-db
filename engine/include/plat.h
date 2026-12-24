/*
 * plat.h — Portable platform abstraction for ADSE storage engine (Windows + POSIX/Linux).
 * Provides monotonic timers, aligned direct-I/O buffers, CPU pause, and threading primitives.
 */
#ifndef PLAT_H
#define PLAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <malloc.h>
#else
#  include <time.h>
#  include <unistd.h>
#  include <pthread.h>
#endif

static inline double plat_now_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER cnt;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart * 1e9 / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
#endif
}

static inline double plat_now_us(void) {
    return plat_now_ns() * 1e-3;
}

static inline void plat_sleep_ms(unsigned ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000u;
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static inline void plat_cpu_pause(void) {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__) || defined(_M_ARM64)
    __asm__ volatile("yield" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static inline void *plat_aligned_alloc(size_t alignment, size_t bytes) {
    if (bytes == 0) bytes = alignment;
#ifdef _WIN32
    return _aligned_malloc(bytes, alignment);
#else
    void *p = NULL;
    if (posix_memalign(&p, alignment, bytes) != 0) return NULL;
    return p;
#endif
}

static inline void plat_aligned_free(void *p) {
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
}

/* ---- Lightweight portable mutex and reader-writer lock ---- */
#ifdef _WIN32
typedef CRITICAL_SECTION plat_mutex_t;
static inline void plat_mutex_init(plat_mutex_t *m)    { InitializeCriticalSection(m); }
static inline void plat_mutex_destroy(plat_mutex_t *m) { DeleteCriticalSection(m); }
static inline void plat_mutex_lock(plat_mutex_t *m)    { EnterCriticalSection(m); }
static inline bool plat_mutex_trylock(plat_mutex_t *m) { return TryEnterCriticalSection(m) != 0; }
static inline void plat_mutex_unlock(plat_mutex_t *m)  { LeaveCriticalSection(m); }

typedef SRWLOCK plat_rwlock_t;
static inline void plat_rwlock_init(plat_rwlock_t *l)      { InitializeSRWLock(l); }
static inline void plat_rwlock_destroy(plat_rwlock_t *l)   { (void)l; }
static inline void plat_rwlock_rdlock(plat_rwlock_t *l)    { AcquireSRWLockShared(l); }
static inline void plat_rwlock_rdunlock(plat_rwlock_t *l)  { ReleaseSRWLockShared(l); }
static inline void plat_rwlock_wrlock(plat_rwlock_t *l)    { AcquireSRWLockExclusive(l); }
static inline void plat_rwlock_wrunlock(plat_rwlock_t *l)  { ReleaseSRWLockExclusive(l); }
static inline bool plat_rwlock_trywrlock(plat_rwlock_t *l) { return TryAcquireSRWLockExclusive(l) != 0; }
#else
typedef pthread_mutex_t plat_mutex_t;
static inline void plat_mutex_init(plat_mutex_t *m)    { pthread_mutex_init(m, NULL); }
static inline void plat_mutex_destroy(plat_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void plat_mutex_lock(plat_mutex_t *m)    { pthread_mutex_lock(m); }
static inline bool plat_mutex_trylock(plat_mutex_t *m) { return pthread_mutex_trylock(m) == 0; }
static inline void plat_mutex_unlock(plat_mutex_t *m)  { pthread_mutex_unlock(m); }

typedef pthread_rwlock_t plat_rwlock_t;
static inline void plat_rwlock_init(plat_rwlock_t *l)      { pthread_rwlock_init(l, NULL); }
static inline void plat_rwlock_destroy(plat_rwlock_t *l)   { pthread_rwlock_destroy(l); }
static inline void plat_rwlock_rdlock(plat_rwlock_t *l)    { pthread_rwlock_rdlock(l); }
static inline void plat_rwlock_rdunlock(plat_rwlock_t *l)  { pthread_rwlock_unlock(l); }
static inline void plat_rwlock_wrlock(plat_rwlock_t *l)    { pthread_rwlock_wrlock(l); }
static inline void plat_rwlock_wrunlock(plat_rwlock_t *l)  { pthread_rwlock_unlock(l); }
static inline bool plat_rwlock_trywrlock(plat_rwlock_t *l) { return pthread_rwlock_trywrlock(l) == 0; }
#endif

#endif /* PLAT_H */
