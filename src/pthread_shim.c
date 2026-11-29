/* pthread_shim.c -- bionic pthread/semaphore API on top of Darwin pthreads
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx imports.c pthread fakes)
 * Copyright (c) 2026 Yello4 (iOS port)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * The game allocates bionic-sized objects (pthread_mutex_t is 40 bytes on
 * Android, 64 on Darwin; pthread_rwlock_t 56 vs 200 ...). As on the Switch we
 * keep a pointer to a real, heap-allocated Darwin object in the first 8 bytes
 * of the game's object and create it lazily (bionic's static initialisers
 * are all-zero, or small "magic" values for recursive/errorcheck mutexes).
 * Lazy creation uses compare-and-swap so two threads cannot both create one.
 *
 * Constant differences handled: mutex type (bionic RECURSIVE = 1, Darwin 2),
 * detach state (bionic DETACHED = 1, Darwin 2), error codes (ETIMEDOUT 110 vs
 * 60 ...), pthread_key_t (int vs unsigned long), sched_param (4 vs 8 bytes),
 * condition variables bound to CLOCK_MONOTONIC (Darwin waits on realtime only).
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "bionic_compat.h"
#include "libc_shim.h"
#include "log.h"

#define RET(r) return ((r) ? bc_errno_host_to_bionic(r) : 0)
#define BIONIC_ETIMEDOUT 110
#define BIONIC_EBUSY 16
#define BIONIC_EINVAL 22
#define BIONIC_EAGAIN 11

static int is_ptr(uintptr_t v) { return v > 0xffff; }

// ---------------------------------------------------------------------------
// mutexes
// ---------------------------------------------------------------------------

static pthread_mutex_t *new_mutex(int bionic_type) {
  pthread_mutex_t *m = malloc(sizeof(*m));
  if (!m) return NULL;
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, bionic_type == 1 ? PTHREAD_MUTEX_RECURSIVE
                               : bionic_type == 2 ? PTHREAD_MUTEX_ERRORCHECK : PTHREAD_MUTEX_NORMAL);
  pthread_mutex_init(m, &a);
  pthread_mutexattr_destroy(&a);
  return m;
}

static pthread_mutex_t *get_mutex(uintptr_t *slot) {
  uintptr_t v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (is_ptr(v)) return (pthread_mutex_t *)v;
  // 0 = PTHREAD_MUTEX_INITIALIZER, 0x4000 = recursive, 0x8000 = errorcheck
  int type = ((uint32_t)v >> 14) & 3;
  pthread_mutex_t *m = new_mutex(type);
  if (!m) return NULL;
  if (__atomic_compare_exchange_n(slot, &v, (uintptr_t)m, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return m;
  pthread_mutex_destroy(m);
  free(m);
  return (pthread_mutex_t *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
}

static int mutexattr_init_fake(long *a) { *a = 0; return 0; }
static int mutexattr_destroy_fake(long *a) { (void)a; return 0; }
static int mutexattr_settype_fake(long *a, int t) { if (t < 0 || t > 2) return BIONIC_EINVAL; *a = (*a & ~3L) | t; return 0; }
static int mutexattr_gettype_fake(const long *a, int *t) { *t = (int)(*a & 3); return 0; }
static int mutexattr_setpshared_fake(long *a, int p) { (void)a; (void)p; return 0; }
static int mutexattr_getpshared_fake(const long *a, int *p) { (void)a; *p = 0; return 0; }
static int mutexattr_setprotocol_fake(long *a, int p) { (void)a; (void)p; return 0; }

static int mutex_init_fake(uintptr_t *slot, const long *attr) {
  pthread_mutex_t *m = new_mutex(attr ? (int)(*attr & 3) : 0);
  if (!m) return 12; // ENOMEM
  __atomic_store_n(slot, (uintptr_t)m, __ATOMIC_RELEASE);
  return 0;
}
static int mutex_destroy_fake(uintptr_t *slot) {
  uintptr_t v = __atomic_exchange_n(slot, 0, __ATOMIC_ACQ_REL);
  if (is_ptr(v)) { pthread_mutex_destroy((pthread_mutex_t *)v); free((void *)v); }
  return 0;
}
static int mutex_lock_fake(uintptr_t *slot) { pthread_mutex_t *m = get_mutex(slot); if (!m) return BIONIC_EINVAL; RET(pthread_mutex_lock(m)); }
static int mutex_trylock_fake(uintptr_t *slot) { pthread_mutex_t *m = get_mutex(slot); if (!m) return BIONIC_EINVAL; RET(pthread_mutex_trylock(m)); }
static int mutex_unlock_fake(uintptr_t *slot) { pthread_mutex_t *m = get_mutex(slot); if (!m) return BIONIC_EINVAL; RET(pthread_mutex_unlock(m)); }

static int64_t ns_until(int host_clock, const struct timespec *abs) {
  struct timespec now;
  clock_gettime((clockid_t)host_clock, &now);
  return (int64_t)(abs->tv_sec - now.tv_sec) * 1000000000LL + (abs->tv_nsec - now.tv_nsec);
}

// Darwin has no pthread_mutex_timedlock: poll with short sleeps
static int timed_try(int (*try_fn)(void *), void *obj, int host_clock, const struct timespec *abs) {
  for (;;) {
    int r = try_fn(obj);
    if (r != EBUSY) RET(r);
    if (ns_until(host_clock, abs) <= 0) return BIONIC_ETIMEDOUT;
    usleep(500);
  }
}
static int try_mutex(void *m) { return pthread_mutex_trylock(m); }
static int mutex_timedlock_fake(uintptr_t *slot, const struct timespec *abs) {
  pthread_mutex_t *m = get_mutex(slot);
  if (!m) return BIONIC_EINVAL;
  return timed_try(try_mutex, m, CLOCK_REALTIME, abs);
}
static int mutex_timedlock_monotonic_np_fake(uintptr_t *slot, const struct timespec *abs) {
  pthread_mutex_t *m = get_mutex(slot);
  if (!m) return BIONIC_EINVAL;
  return timed_try(try_mutex, m, CLOCK_MONOTONIC, abs);
}
static int mutex_clocklock_fake(uintptr_t *slot, int clk, const struct timespec *abs) {
  pthread_mutex_t *m = get_mutex(slot);
  if (!m) return BIONIC_EINVAL;
  return timed_try(try_mutex, m, bc_clock_to_host(clk), abs);
}
static int mutex_lock_timeout_np_fake(uintptr_t *slot, unsigned ms) {
  struct timespec abs;
  clock_gettime(CLOCK_MONOTONIC, &abs);
  abs.tv_sec += ms / 1000;
  abs.tv_nsec += (long)(ms % 1000) * 1000000L;
  if (abs.tv_nsec >= 1000000000L) { abs.tv_nsec -= 1000000000L; abs.tv_sec++; }
  return mutex_timedlock_monotonic_np_fake(slot, &abs);
}

// ---------------------------------------------------------------------------
// condition variables
// ---------------------------------------------------------------------------

typedef struct { pthread_cond_t c; int clock; /* Linux clock id */ } HCond;

static HCond *new_cond(int clock) {
  HCond *c = malloc(sizeof(*c));
  if (!c) return NULL;
  pthread_cond_init(&c->c, NULL);
  c->clock = clock;
  return c;
}
static HCond *get_cond(uintptr_t *slot) {
  uintptr_t v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (is_ptr(v)) return (HCond *)v;
  HCond *c = new_cond(0);
  if (!c) return NULL;
  if (__atomic_compare_exchange_n(slot, &v, (uintptr_t)c, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return c;
  pthread_cond_destroy(&c->c);
  free(c);
  return (HCond *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
}

// condattr (bionic: long). We keep the clock id in bits 8..15.
static int condattr_init_fake(long *a) { *a = 0; return 0; }
static int condattr_destroy_fake(long *a) { (void)a; return 0; }
static int condattr_setclock_fake(long *a, int clk) { *a = (*a & ~0xff00L) | ((long)(clk & 0xff) << 8); return 0; }
static int condattr_getclock_fake(const long *a, int *clk) { *clk = (int)((*a >> 8) & 0xff); return 0; }
static int condattr_setpshared_fake(long *a, int p) { (void)a; (void)p; return 0; }

static int cond_init_fake(uintptr_t *slot, const long *attr) {
  HCond *c = new_cond(attr ? (int)((*attr >> 8) & 0xff) : 0);
  if (!c) return 12;
  __atomic_store_n(slot, (uintptr_t)c, __ATOMIC_RELEASE);
  return 0;
}
static int cond_destroy_fake(uintptr_t *slot) {
  uintptr_t v = __atomic_exchange_n(slot, 0, __ATOMIC_ACQ_REL);
  if (is_ptr(v)) { pthread_cond_destroy(&((HCond *)v)->c); free((void *)v); }
  return 0;
}
static int cond_signal_fake(uintptr_t *slot) { HCond *c = get_cond(slot); if (!c) return BIONIC_EINVAL; RET(pthread_cond_signal(&c->c)); }
static int cond_broadcast_fake(uintptr_t *slot) { HCond *c = get_cond(slot); if (!c) return BIONIC_EINVAL; RET(pthread_cond_broadcast(&c->c)); }
static int cond_wait_fake(uintptr_t *cs, uintptr_t *ms) {
  HCond *c = get_cond(cs); pthread_mutex_t *m = get_mutex(ms);
  if (!c || !m) return BIONIC_EINVAL;
  RET(pthread_cond_wait(&c->c, m));
}

static int cond_wait_abs(HCond *c, pthread_mutex_t *m, int linux_clock, const struct timespec *abs) {
  if (!abs) RET(pthread_cond_wait(&c->c, m));
  if (linux_clock == 0) RET(pthread_cond_timedwait(&c->c, m, abs)); // realtime: native
  int64_t ns = ns_until(bc_clock_to_host(linux_clock), abs);
  if (ns <= 0) return BIONIC_ETIMEDOUT;
  struct timespec rel = { (time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL) };
  RET(pthread_cond_timedwait_relative_np(&c->c, m, &rel));
}
static int cond_timedwait_fake(uintptr_t *cs, uintptr_t *ms, const struct timespec *abs) {
  HCond *c = get_cond(cs); pthread_mutex_t *m = get_mutex(ms);
  if (!c || !m) return BIONIC_EINVAL;
  return cond_wait_abs(c, m, c->clock, abs);
}
static int cond_timedwait_monotonic_np_fake(uintptr_t *cs, uintptr_t *ms, const struct timespec *abs) {
  HCond *c = get_cond(cs); pthread_mutex_t *m = get_mutex(ms);
  if (!c || !m) return BIONIC_EINVAL;
  return cond_wait_abs(c, m, 1, abs);
}
static int cond_clockwait_fake(uintptr_t *cs, uintptr_t *ms, int clk, const struct timespec *abs) {
  HCond *c = get_cond(cs); pthread_mutex_t *m = get_mutex(ms);
  if (!c || !m) return BIONIC_EINVAL;
  return cond_wait_abs(c, m, clk, abs);
}
static int cond_timedwait_relative_np_fake(uintptr_t *cs, uintptr_t *ms, const struct timespec *rel) {
  HCond *c = get_cond(cs); pthread_mutex_t *m = get_mutex(ms);
  if (!c || !m) return BIONIC_EINVAL;
  RET(pthread_cond_timedwait_relative_np(&c->c, m, rel));
}

// ---------------------------------------------------------------------------
// rwlocks
// ---------------------------------------------------------------------------

static pthread_rwlock_t *get_rw(uintptr_t *slot) {
  uintptr_t v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (is_ptr(v)) return (pthread_rwlock_t *)v;
  pthread_rwlock_t *l = malloc(sizeof(*l));
  if (!l) return NULL;
  pthread_rwlock_init(l, NULL);
  if (__atomic_compare_exchange_n(slot, &v, (uintptr_t)l, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return l;
  pthread_rwlock_destroy(l);
  free(l);
  return (pthread_rwlock_t *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
}
static int rw_init_fake(uintptr_t *slot, const void *attr) { (void)attr; *slot = 0; return get_rw(slot) ? 0 : 12; }
static int rw_destroy_fake(uintptr_t *slot) {
  uintptr_t v = __atomic_exchange_n(slot, 0, __ATOMIC_ACQ_REL);
  if (is_ptr(v)) { pthread_rwlock_destroy((pthread_rwlock_t *)v); free((void *)v); }
  return 0;
}
static int rw_rdlock_fake(uintptr_t *s) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; RET(pthread_rwlock_rdlock(l)); }
static int rw_wrlock_fake(uintptr_t *s) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; RET(pthread_rwlock_wrlock(l)); }
static int rw_tryrdlock_fake(uintptr_t *s) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; RET(pthread_rwlock_tryrdlock(l)); }
static int rw_trywrlock_fake(uintptr_t *s) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; RET(pthread_rwlock_trywrlock(l)); }
static int rw_unlock_fake(uintptr_t *s) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; RET(pthread_rwlock_unlock(l)); }
static int try_rd(void *l) { return pthread_rwlock_tryrdlock(l); }
static int try_wr(void *l) { return pthread_rwlock_trywrlock(l); }
static int rw_timedrdlock_fake(uintptr_t *s, const struct timespec *abs) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; return timed_try(try_rd, l, CLOCK_REALTIME, abs); }
static int rw_timedwrlock_fake(uintptr_t *s, const struct timespec *abs) { pthread_rwlock_t *l = get_rw(s); if (!l) return BIONIC_EINVAL; return timed_try(try_wr, l, CLOCK_REALTIME, abs); }
static int rwattr_noop(void *a) { (void)a; return 0; }
static int rwattr_noop2(void *a, int b) { (void)a; (void)b; return 0; }

// ---------------------------------------------------------------------------
// spinlocks (bionic: 8 bytes)
// ---------------------------------------------------------------------------

static int spin_init_fake(int *l, int p) { (void)p; *l = 0; return 0; }
static int spin_destroy_fake(int *l) { (void)l; return 0; }
static int spin_lock_fake(int *l) { while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) sched_yield(); return 0; }
static int spin_trylock_fake(int *l) { return __atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE) ? BIONIC_EBUSY : 0; }
static int spin_unlock_fake(int *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); return 0; }

// ---------------------------------------------------------------------------
// thread attributes (bionic layout, 56 bytes)
// ---------------------------------------------------------------------------

typedef struct {
  uint32_t flags;      // bit 0 = detached
  void *stack_base;
  size_t stack_size;
  size_t guard_size;
  int32_t sched_policy;
  int32_t sched_priority;
  char reserved[16];
} BAttr;
_Static_assert(sizeof(BAttr) == 56, "bionic pthread_attr_t is 56 bytes on arm64");

#define DEFAULT_STACK (1024 * 1024)

static int attr_init_fake(BAttr *a) { memset(a, 0, sizeof(*a)); a->stack_size = DEFAULT_STACK; a->guard_size = 4096; return 0; }
static int attr_destroy_fake(BAttr *a) { (void)a; return 0; }
static int attr_setdetachstate_fake(BAttr *a, int s) { if (s) a->flags |= 1; else a->flags &= ~1u; return 0; }
static int attr_getdetachstate_fake(const BAttr *a, int *s) { *s = (a->flags & 1) ? 1 : 0; return 0; }
static int attr_setstacksize_fake(BAttr *a, size_t s) { if (s < 16384) return BIONIC_EINVAL; a->stack_size = s; return 0; }
static int attr_getstacksize_fake(const BAttr *a, size_t *s) { *s = a->stack_size; return 0; }
static int attr_setstack_fake(BAttr *a, void *b, size_t s) { a->stack_base = b; a->stack_size = s; return 0; }
static int attr_getstack_fake(const BAttr *a, void **b, size_t *s) { *b = a->stack_base; *s = a->stack_size; return 0; }
static int attr_setguardsize_fake(BAttr *a, size_t g) { a->guard_size = g; return 0; }
static int attr_getguardsize_fake(const BAttr *a, size_t *g) { *g = a->guard_size; return 0; }
static int attr_setschedpolicy_fake(BAttr *a, int p) { a->sched_policy = p; return 0; }
static int attr_getschedpolicy_fake(const BAttr *a, int *p) { *p = a->sched_policy; return 0; }
static int attr_setschedparam_fake(BAttr *a, const int *p) { a->sched_priority = *p; return 0; }
static int attr_getschedparam_fake(const BAttr *a, int *p) { *p = a->sched_priority; return 0; }
static int attr_setscope_fake(BAttr *a, int s) { (void)a; (void)s; return 0; }
static int attr_getscope_fake(const BAttr *a, int *s) { (void)a; *s = 0; return 0; }
static int attr_setinheritsched_fake(BAttr *a, int s) { (void)a; (void)s; return 0; }

static int getattr_np_fake(pthread_t t, BAttr *a) {
  attr_init_fake(a);
  size_t sz = pthread_get_stacksize_np(t);
  uint8_t *top = pthread_get_stackaddr_np(t);
  a->stack_size = sz;
  a->stack_base = top - sz; // bionic reports the lowest address
  return 0;
}

// ---------------------------------------------------------------------------
// threads
// ---------------------------------------------------------------------------

typedef struct { void *(*fn)(void *); void *arg; } Start;
static void *thread_start(void *p) {
  Start s = *(Start *)p;
  free(p);
  crash_thread_init();
  return s.fn(s.arg);
}

static int create_fake(pthread_t *out, const BAttr *ba, void *(*fn)(void *), void *arg) {
  Start *s = malloc(sizeof(*s));
  if (!s) return BIONIC_EAGAIN;
  s->fn = fn;
  s->arg = arg;
  pthread_attr_t a;
  pthread_attr_init(&a);
  size_t stack = ba && ba->stack_size ? ba->stack_size : DEFAULT_STACK;
  if (stack < 512 * 1024) stack = 512 * 1024; // Darwin threads need a little headroom for our shims
  stack = (stack + 16383) & ~(size_t)16383;
  pthread_attr_setstacksize(&a, stack);
  if (ba && (ba->flags & 1)) pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  int r = pthread_create(out, &a, thread_start, s);
  pthread_attr_destroy(&a);
  if (r) { free(s); log_printf("pthread_create failed: %d", r); }
  RET(r);
}
static int join_fake(pthread_t t, void **ret) { RET(pthread_join(t, ret)); }
static int detach_fake(pthread_t t) { pthread_detach(t); return 0; }
static int setname_np_fake(pthread_t t, const char *name) {
  if (pthread_equal(t, pthread_self())) pthread_setname_np(name ? name : "");
  return 0;
}
static int getname_np_fake(pthread_t t, char *buf, size_t n) { RET(pthread_getname_np(t, buf, n)); }
static int gettid_np_fake(pthread_t t) { uint64_t id = 0; pthread_threadid_np(t, &id); return (int)(id & 0x7fffffff); }
static int pthread_kill_fake(pthread_t t, int sig) { (void)t; (void)sig; return 0; }
static int getschedparam_fake(pthread_t t, int *policy, int *prio) {
  (void)t;
  if (policy) *policy = 0; // SCHED_OTHER
  if (prio) *prio = 0;
  return 0;
}
static int setschedparam_fake(pthread_t t, int policy, const int *prio) { (void)t; (void)policy; (void)prio; return 0; }
static int setschedprio_fake(pthread_t t, int prio) { (void)t; (void)prio; return 0; }
static int sched_get_priority_max_fake(int p) { return p == 0 ? 0 : 99; }
static int sched_get_priority_min_fake(int p) { return p == 0 ? 0 : 1; }
static int sched_yield_fake(void) { return sched_yield(); }

// keys: bionic pthread_key_t is an int
static int key_create_fake(int *key, void (*dtor)(void *)) {
  pthread_key_t k;
  int r = pthread_key_create(&k, dtor);
  if (r == 0) *key = (int)k;
  RET(r);
}
static int key_delete_fake(int key) { RET(pthread_key_delete((pthread_key_t)(unsigned)key)); }
static void *getspecific_fake(int key) { return pthread_getspecific((pthread_key_t)(unsigned)key); }
static int setspecific_fake(int key, const void *v) { RET(pthread_setspecific((pthread_key_t)(unsigned)key, v)); }

// once: bionic pthread_once_t is an int initialised to 0
static int once_fake(volatile int *once, void (*init)(void)) {
  if (__atomic_load_n(once, __ATOMIC_ACQUIRE) == 2) return 0;
  int expected = 0;
  if (__atomic_compare_exchange_n(once, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    init();
    __atomic_store_n(once, 2, __ATOMIC_RELEASE);
  } else {
    while (__atomic_load_n(once, __ATOMIC_ACQUIRE) != 2) sched_yield();
  }
  return 0;
}

// ---------------------------------------------------------------------------
// semaphores (bionic sem_t is 16 bytes; Darwin has no unnamed semaphores)
// ---------------------------------------------------------------------------

typedef struct { pthread_mutex_t m; pthread_cond_t c; unsigned count; } HSem;

static HSem *sem_of(void *s) { return *(HSem **)s; }
static int sem_init_fake(void *s, int pshared, unsigned value) {
  (void)pshared;
  HSem *h = malloc(sizeof(*h));
  if (!h) { errno = ENOMEM; return -1; }
  pthread_mutex_init(&h->m, NULL);
  pthread_cond_init(&h->c, NULL);
  h->count = value;
  *(HSem **)s = h;
  return 0;
}
static int sem_destroy_fake(void *s) {
  HSem *h = sem_of(s);
  if (h) { pthread_cond_destroy(&h->c); pthread_mutex_destroy(&h->m); free(h); *(HSem **)s = NULL; }
  return 0;
}
static int sem_post_fake(void *s) {
  HSem *h = sem_of(s);
  if (!h) { errno = EINVAL; return -1; }
  pthread_mutex_lock(&h->m);
  h->count++;
  pthread_cond_signal(&h->c);
  pthread_mutex_unlock(&h->m);
  return 0;
}
static int sem_wait_fake(void *s) {
  HSem *h = sem_of(s);
  if (!h) { errno = EINVAL; return -1; }
  pthread_mutex_lock(&h->m);
  while (h->count == 0) pthread_cond_wait(&h->c, &h->m);
  h->count--;
  pthread_mutex_unlock(&h->m);
  return 0;
}
static int sem_trywait_fake(void *s) {
  HSem *h = sem_of(s);
  if (!h) { errno = EINVAL; return -1; }
  pthread_mutex_lock(&h->m);
  int ok = h->count > 0;
  if (ok) h->count--;
  pthread_mutex_unlock(&h->m);
  if (!ok) { errno = EAGAIN; return -1; }
  return 0;
}
static int sem_timedwait_clock(void *s, int host_clock, const struct timespec *abs) {
  HSem *h = sem_of(s);
  if (!h) { errno = EINVAL; return -1; }
  pthread_mutex_lock(&h->m);
  while (h->count == 0) {
    int64_t ns = ns_until(host_clock, abs);
    if (ns <= 0) { pthread_mutex_unlock(&h->m); errno = ETIMEDOUT; return -1; }
    struct timespec rel = { (time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL) };
    pthread_cond_timedwait_relative_np(&h->c, &h->m, &rel);
  }
  h->count--;
  pthread_mutex_unlock(&h->m);
  return 0;
}
static int sem_timedwait_fake(void *s, const struct timespec *abs) { return sem_timedwait_clock(s, CLOCK_REALTIME, abs); }
static int sem_timedwait_monotonic_np_fake(void *s, const struct timespec *abs) { return sem_timedwait_clock(s, CLOCK_MONOTONIC, abs); }
static int sem_clockwait_fake(void *s, int clk, const struct timespec *abs) { return sem_timedwait_clock(s, bc_clock_to_host(clk), abs); }
static int sem_getvalue_fake(void *s, int *v) {
  HSem *h = sem_of(s);
  if (!h) { *v = 0; return 0; }
  pthread_mutex_lock(&h->m);
  *v = (int)h->count;
  pthread_mutex_unlock(&h->m);
  return 0;
}

void pthread_shim_init(void) {}

#define E(name, fn) { name, (uintptr_t)&(fn) }
const DynLibFunction pthread_shim_table[] = {
  E("pthread_mutexattr_init", mutexattr_init_fake), E("pthread_mutexattr_destroy", mutexattr_destroy_fake),
  E("pthread_mutexattr_settype", mutexattr_settype_fake), E("pthread_mutexattr_gettype", mutexattr_gettype_fake),
  E("pthread_mutexattr_setpshared", mutexattr_setpshared_fake), E("pthread_mutexattr_getpshared", mutexattr_getpshared_fake),
  E("pthread_mutexattr_setprotocol", mutexattr_setprotocol_fake),
  E("pthread_mutex_init", mutex_init_fake), E("pthread_mutex_destroy", mutex_destroy_fake),
  E("pthread_mutex_lock", mutex_lock_fake), E("pthread_mutex_trylock", mutex_trylock_fake),
  E("pthread_mutex_unlock", mutex_unlock_fake), E("pthread_mutex_timedlock", mutex_timedlock_fake),
  E("pthread_mutex_timedlock_monotonic_np", mutex_timedlock_monotonic_np_fake),
  E("pthread_mutex_clocklock", mutex_clocklock_fake), E("pthread_mutex_lock_timeout_np", mutex_lock_timeout_np_fake),

  E("pthread_condattr_init", condattr_init_fake), E("pthread_condattr_destroy", condattr_destroy_fake),
  E("pthread_condattr_setclock", condattr_setclock_fake), E("pthread_condattr_getclock", condattr_getclock_fake),
  E("pthread_condattr_setpshared", condattr_setpshared_fake),
  E("pthread_cond_init", cond_init_fake), E("pthread_cond_destroy", cond_destroy_fake),
  E("pthread_cond_signal", cond_signal_fake), E("pthread_cond_broadcast", cond_broadcast_fake),
  E("pthread_cond_wait", cond_wait_fake), E("pthread_cond_timedwait", cond_timedwait_fake),
  E("pthread_cond_timedwait_monotonic_np", cond_timedwait_monotonic_np_fake),
  E("pthread_cond_timedwait_monotonic", cond_timedwait_monotonic_np_fake),
  E("pthread_cond_clockwait", cond_clockwait_fake),
  E("pthread_cond_timedwait_relative_np", cond_timedwait_relative_np_fake),

  E("pthread_rwlock_init", rw_init_fake), E("pthread_rwlock_destroy", rw_destroy_fake),
  E("pthread_rwlock_rdlock", rw_rdlock_fake), E("pthread_rwlock_wrlock", rw_wrlock_fake),
  E("pthread_rwlock_tryrdlock", rw_tryrdlock_fake), E("pthread_rwlock_trywrlock", rw_trywrlock_fake),
  E("pthread_rwlock_unlock", rw_unlock_fake), E("pthread_rwlock_timedrdlock", rw_timedrdlock_fake),
  E("pthread_rwlock_timedwrlock", rw_timedwrlock_fake),
  E("pthread_rwlockattr_init", rwattr_noop), E("pthread_rwlockattr_destroy", rwattr_noop),
  E("pthread_rwlockattr_setpshared", rwattr_noop2), E("pthread_rwlockattr_setkind_np", rwattr_noop2),

  E("pthread_spin_init", spin_init_fake), E("pthread_spin_destroy", spin_destroy_fake),
  E("pthread_spin_lock", spin_lock_fake), E("pthread_spin_trylock", spin_trylock_fake),
  E("pthread_spin_unlock", spin_unlock_fake),

  E("pthread_attr_init", attr_init_fake), E("pthread_attr_destroy", attr_destroy_fake),
  E("pthread_attr_setdetachstate", attr_setdetachstate_fake), E("pthread_attr_getdetachstate", attr_getdetachstate_fake),
  E("pthread_attr_setstacksize", attr_setstacksize_fake), E("pthread_attr_getstacksize", attr_getstacksize_fake),
  E("pthread_attr_setstack", attr_setstack_fake), E("pthread_attr_getstack", attr_getstack_fake),
  E("pthread_attr_setguardsize", attr_setguardsize_fake), E("pthread_attr_getguardsize", attr_getguardsize_fake),
  E("pthread_attr_setschedpolicy", attr_setschedpolicy_fake), E("pthread_attr_getschedpolicy", attr_getschedpolicy_fake),
  E("pthread_attr_setschedparam", attr_setschedparam_fake), E("pthread_attr_getschedparam", attr_getschedparam_fake),
  E("pthread_attr_setscope", attr_setscope_fake), E("pthread_attr_getscope", attr_getscope_fake),
  E("pthread_attr_setinheritsched", attr_setinheritsched_fake), E("pthread_getattr_np", getattr_np_fake),

  E("pthread_create", create_fake), E("pthread_join", join_fake), E("pthread_detach", detach_fake),
  E("pthread_self", pthread_self), E("pthread_equal", pthread_equal), E("pthread_exit", pthread_exit),
  E("pthread_setname_np", setname_np_fake), E("pthread_getname_np", getname_np_fake),
  E("pthread_gettid_np", gettid_np_fake), E("pthread_kill", pthread_kill_fake),
  E("pthread_getschedparam", getschedparam_fake), E("pthread_setschedparam", setschedparam_fake),
  E("pthread_setschedprio", setschedprio_fake),
  E("sched_get_priority_max", sched_get_priority_max_fake), E("sched_get_priority_min", sched_get_priority_min_fake),
  E("sched_yield", sched_yield_fake),

  E("pthread_key_create", key_create_fake), E("pthread_key_delete", key_delete_fake),
  E("pthread_getspecific", getspecific_fake), E("pthread_setspecific", setspecific_fake),
  E("pthread_once", once_fake),

  E("sem_init", sem_init_fake), E("sem_destroy", sem_destroy_fake), E("sem_post", sem_post_fake),
  E("sem_wait", sem_wait_fake), E("sem_trywait", sem_trywait_fake), E("sem_timedwait", sem_timedwait_fake),
  E("sem_timedwait_monotonic_np", sem_timedwait_monotonic_np_fake), E("sem_clockwait", sem_clockwait_fake),
  E("sem_getvalue", sem_getvalue_fake),
};
const size_t pthread_shim_count = sizeof(pthread_shim_table) / sizeof(pthread_shim_table[0]);
