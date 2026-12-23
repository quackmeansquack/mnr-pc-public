/* plat_posix.c: plat.h for Linux and macOS (pthreads, futex / __ulock, clock_gettime, mmap/mprotect, SIGSEGV/SIGTRAP).
 * macOS differences (__APPLE__): address waits use __ulock_wait/__ulock_wake (the kernel's futex, used by libc++ and
 * the Swift runtime); condvar deadlines are CLOCK_REALTIME; thread CPU time and ids come from Mach; the executable path
 * from dyld; write watching is always version 1 (mprotect + signal: SIGBUS or SIGSEGV); no single-stepping.
 *
 * Design notes (see also PORTING.md "plat_posix.c notes"):
 *  - plat_rwlock_t: NOT a pthread_rwlock. A zero-filled pthread_rwlock_t is always reader-preferring (glibc cannot apply
 *    PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP to a zero-initialised lock) and readers can starve a writer forever.
 *    So the storage is overlaid with a small writer-preferring futex lock (all-zero = unlocked, PLAT_RWLOCK_INIT works).
 *    Like SRWLOCK it is not recursive: re-taking a shared lock while a writer is queued deadlocks.
 *  - plat_mutex_t: pthread recursive mutex. plat_cond_t: futex sequence counter (+ waiter count in .pad).
 *  - plat_sema_t / plat_event_t: pthread mutex + condvar (CLOCK_MONOTONIC) on the heap.
 *  - Threads: refcounted handle with a futex done flag; plat_thread_exit longjmps to the start trampoline.
 *  - Priorities: nice values per thread (no realtime scheduling); see plat_thread_set_priority. */
#ifndef _WIN32
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#else
#include <linux/futex.h>
#endif
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#ifndef __APPLE__
#include <sys/syscall.h>
#endif
#include <time.h>
#include <unistd.h>
#include "plat.h"
#ifdef __APPLE__
#define st_mtim st_mtimespec   /* (macOS names the stat times differently) */
#endif

/* ------------------------------------------------------------------ address waits (futex), signal-safe */
static void ms_to_ts(uint32_t ms, struct timespec *ts) { ts->tv_sec = ms / 1000; ts->tv_nsec = (long)(ms % 1000) * 1000000L; }

#ifdef __APPLE__
/* (declared by no public header; stable since macOS 10.12) */
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);
#define UL_COMPARE_AND_WAIT 1
#define ULF_WAKE_ALL 0x100
#define ULF_NO_ERRNO 0x01000000
int plat_wait32(volatile void *addr, uint32_t expected, uint32_t ms) {
    /* timeout in microseconds, 0 = forever: a wait longer than ~71 minutes is cut into pieces */
    int64_t end = ms == PLAT_INFINITE ? 0 : plat_ticks() + (int64_t)ms * 1000000;
    for (;;) {
        if (*(volatile uint32_t *)addr != expected) return 1;
        uint32_t us = 0;
        if (ms != PLAT_INFINITE) {
            int64_t left = end - plat_ticks();
            if (left <= 0) return 0;
            us = left / 1000 > 0xFFFFFFFE ? 0xFFFFFFFE : (uint32_t)(left / 1000) + 1;
        }
        int r = __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *)addr, expected, us);
        if (r >= 0) return 1;                       /* woken (maybe spuriously: callers recheck their condition) */
        if (r == -ETIMEDOUT && ms != PLAT_INFINITE && plat_ticks() >= end) return 0;
        if (r != -EINTR && r != -ETIMEDOUT) return 1;   /* EFAULT etc.: let the caller recheck */
    }
}
static void futex_wake_n(volatile void *addr, int n) {
    int saved = errno;
    __ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO | (n > 1 ? ULF_WAKE_ALL : 0), (void *)addr, 0);
    errno = saved;
}
#else
int plat_wait32(volatile void *addr, uint32_t expected, uint32_t ms) {
    struct timespec ts;
    int saved = errno, r = 1;
    if (ms != PLAT_INFINITE) ms_to_ts(ms, &ts);
    /* FUTEX_WAIT takes a relative timeout on CLOCK_MONOTONIC */
    if (syscall(SYS_futex, (uint32_t *)addr, FUTEX_WAIT_PRIVATE, expected, ms == PLAT_INFINITE ? NULL : &ts, NULL, 0) != 0 && errno == ETIMEDOUT)
        r = 0;                                   /* EAGAIN (value differed) and EINTR count as woken */
    errno = saved;
    return r;
}
static void futex_wake_n(volatile void *addr, int n) {
    int saved = errno;
    syscall(SYS_futex, (uint32_t *)addr, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0);
    errno = saved;
}
#endif
void plat_wake32_one(volatile void *addr) { futex_wake_n(addr, 1); }
void plat_wake32_all(volatile void *addr) { futex_wake_n(addr, INT_MAX); }

/* ------------------------------------------------------------------ locks */
/* Writer-preferring reader/writer lock in the storage of plat_rwlock_t.
 *   state: low 31 bits = active readers, bit 31 = write-locked.   wwait: writers waiting (new readers hold back).
 *   seq/nwait: every blocked thread registers in nwait, reads seq, rechecks, then futex-waits on seq; a release that sees
 *   nwait != 0 bumps seq and wakes everybody (no lost wakeups, a herd on contention which is fine here). */
typedef struct { uint32_t state, wwait, seq, nwait; } __attribute__((may_alias)) rw_t;
#define RW_W 0x80000000u
_Static_assert(sizeof(rw_t) <= sizeof(plat_rwlock_t) && _Alignof(rw_t) <= _Alignof(plat_rwlock_t), "rw_t fits plat_rwlock_t");

static void rw_release_wake(rw_t *r) {
    if (PLAT_ATOMIC_LOAD(&r->nwait)) { PLAT_ATOMIC_INC(&r->seq); plat_wake32_all(&r->seq); }
}
void plat_rwlock_lock_shared(plat_rwlock_t *l) {
    rw_t *r = (rw_t *)l;
    for (;;) {
        uint32_t s = PLAT_ATOMIC_LOAD(&r->state);
        if (!(s & RW_W) && PLAT_ATOMIC_LOAD(&r->wwait) == 0) {
            if (__atomic_compare_exchange_n(&r->state, &s, s + 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
            continue;
        }
        PLAT_ATOMIC_INC(&r->nwait);
        uint32_t sq = PLAT_ATOMIC_LOAD(&r->seq);
        s = PLAT_ATOMIC_LOAD(&r->state);
        if ((s & RW_W) || PLAT_ATOMIC_LOAD(&r->wwait) != 0) plat_wait32(&r->seq, sq, PLAT_INFINITE);
        PLAT_ATOMIC_DEC(&r->nwait);
    }
}
void plat_rwlock_unlock_shared(plat_rwlock_t *l) {
    rw_t *r = (rw_t *)l;
    if (PLAT_ATOMIC_DEC(&r->state) == 0) rw_release_wake(r);   /* last reader: a queued writer may go */
}
void plat_rwlock_lock(plat_rwlock_t *l) {
    rw_t *r = (rw_t *)l;
    PLAT_ATOMIC_INC(&r->wwait);                                /* announce: new readers queue behind us */
    for (;;) {
        uint32_t exp = 0;
        if (__atomic_compare_exchange_n(&r->state, &exp, RW_W, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        PLAT_ATOMIC_INC(&r->nwait);
        uint32_t sq = PLAT_ATOMIC_LOAD(&r->seq);
        if (PLAT_ATOMIC_LOAD(&r->state) != 0) plat_wait32(&r->seq, sq, PLAT_INFINITE);
        PLAT_ATOMIC_DEC(&r->nwait);
    }
    PLAT_ATOMIC_DEC(&r->wwait);
}
void plat_rwlock_unlock(plat_rwlock_t *l) {
    rw_t *r = (rw_t *)l;
    PLAT_ATOMIC_STORE(&r->state, 0);
    rw_release_wake(r);
}

void plat_mutex_init(plat_mutex_t *m) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
}
void plat_mutex_destroy(plat_mutex_t *m) { pthread_mutex_destroy(&m->m); }
void plat_mutex_lock(plat_mutex_t *m) { pthread_mutex_lock(&m->m); }
void plat_mutex_unlock(plat_mutex_t *m) { pthread_mutex_unlock(&m->m); }
int plat_mutex_trylock(plat_mutex_t *m) { return pthread_mutex_trylock(&m->m) == 0; }   /* recursive: 0 (acquired) when already ours */

/* seq = futex word (bumped by every signal/broadcast), pad = number of waiters between "read seq" and "woke up". A waiter
 * reads seq and registers while still holding its lock; a signaller bumps seq, then wakes only if someone is registered.
 * Either the waiter's futex_wait sees the new seq (returns at once) or the signaller sees the registration. */
void plat_cond_init(plat_cond_t *c) { c->seq = 0; c->pad = 0; }
static uint32_t cond_register(plat_cond_t *c) {   /* lock still held; the caller unlocks, then waits on the returned value */
    uint32_t seq = PLAT_ATOMIC_LOAD(&c->seq);
    PLAT_ATOMIC_INC(&c->pad);
    return seq;
}
int plat_cond_wait(plat_cond_t *c, plat_mutex_t *m, uint32_t ms) {
    uint32_t seq = cond_register(c);
    plat_mutex_unlock(m);
    int r = plat_wait32(&c->seq, seq, ms);
    PLAT_ATOMIC_DEC(&c->pad);
    plat_mutex_lock(m);
    return r;
}
int plat_cond_wait_rw(plat_cond_t *c, plat_rwlock_t *l, uint32_t ms) {
    uint32_t seq = cond_register(c);
    plat_rwlock_unlock(l);
    int r = plat_wait32(&c->seq, seq, ms);
    PLAT_ATOMIC_DEC(&c->pad);
    plat_rwlock_lock(l);
    return r;
}
void plat_cond_signal(plat_cond_t *c) { PLAT_ATOMIC_INC(&c->seq); if (PLAT_ATOMIC_LOAD(&c->pad)) plat_wake32_one(&c->seq); }
void plat_cond_broadcast(plat_cond_t *c) { PLAT_ATOMIC_INC(&c->seq); if (PLAT_ATOMIC_LOAD(&c->pad)) plat_wake32_all(&c->seq); }

/* ------------------------------------------------------------------ time */
int64_t plat_ticks(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec; }
int64_t plat_ticks_freq(void) { return 1000000000LL; }
double plat_seconds(void) { return (double)plat_ticks() / 1e9; }
uint64_t plat_tick_ms64(void) { return (uint64_t)plat_ticks() / 1000000ULL; }
uint32_t plat_tick_ms32(void) { return (uint32_t)plat_tick_ms64(); }
uint64_t plat_filetime_now(void) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100 + PLAT_FILETIME_UNIX_EPOCH;
}
void plat_local_time(plat_datetime_t *t) {
    struct timespec ts; struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t sec = ts.tv_sec;
    memset(&tm, 0, sizeof tm);
    localtime_r(&sec, &tm);
    t->year = (uint16_t)(tm.tm_year + 1900); t->month = (uint16_t)(tm.tm_mon + 1); t->dow = (uint16_t)tm.tm_wday; t->day = (uint16_t)tm.tm_mday;
    t->hour = (uint16_t)tm.tm_hour; t->minute = (uint16_t)tm.tm_min; t->second = (uint16_t)tm.tm_sec; t->ms = (uint16_t)(ts.tv_nsec / 1000000);
}

/* absolute CLOCK_MONOTONIC deadline for pthread_cond_timedwait (condvars below use CLOCK_MONOTONIC) */
#ifdef __APPLE__
#define COND_CLOCK CLOCK_REALTIME   /* (macOS condvars have no clock attribute) */
#else
#define COND_CLOCK CLOCK_MONOTONIC
#endif
static void deadline_after_ms(uint32_t ms, struct timespec *ts) {
    clock_gettime(COND_CLOCK, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

/* ------------------------------------------------------------------ semaphores and events */
struct plat_sema { pthread_mutex_t m; pthread_cond_t c; uint32_t count, max; };
struct plat_event { pthread_mutex_t m; pthread_cond_t c; int manual, state; };

static int sync_init(pthread_mutex_t *m, pthread_cond_t *c) {
    pthread_condattr_t a;
    if (pthread_mutex_init(m, NULL)) return 0;
    pthread_condattr_init(&a);
#ifndef __APPLE__
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    int rc = pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
    if (rc) { pthread_mutex_destroy(m); return 0; }
    return 1;
}
/* with m held: wait until *ready != 0 or ms elapse (0 = poll, PLAT_INFINITE = forever); returns *ready != 0 */
static int wait_ready(pthread_mutex_t *m, pthread_cond_t *c, const volatile int *ready, uint32_t ms) {
    if (*ready) return 1;
    if (ms == 0) return 0;
    struct timespec dl;
    if (ms != PLAT_INFINITE) deadline_after_ms(ms, &dl);
    while (!*ready) {
        int rc = ms == PLAT_INFINITE ? pthread_cond_wait(c, m) : pthread_cond_timedwait(c, m, &dl);
        if (rc == ETIMEDOUT) return *ready != 0;   /* a unit that arrived while timing out is still taken */
    }
    return 1;
}

plat_sema_t *plat_sema_create(uint32_t initial, uint32_t max) {
    if (max == 0 || max > INT32_MAX || initial > max) return NULL;   /* CreateSemaphore rejects these */
    plat_sema_t *s = malloc(sizeof *s);
    if (!s) return NULL;
    if (!sync_init(&s->m, &s->c)) { free(s); return NULL; }
    s->count = initial; s->max = max;
    return s;
}
void plat_sema_destroy(plat_sema_t *s) {
    if (!s) return;
    pthread_cond_destroy(&s->c); pthread_mutex_destroy(&s->m);
    free(s);
}
int plat_sema_wait(plat_sema_t *s, uint32_t ms) {
    int ok;
    pthread_mutex_lock(&s->m);
    struct timespec dl;
    if (s->count) ok = 1;
    else if (ms == 0) ok = 0;
    else {
        if (ms != PLAT_INFINITE) deadline_after_ms(ms, &dl);
        while (!s->count) {
            int rc = ms == PLAT_INFINITE ? pthread_cond_wait(&s->c, &s->m) : pthread_cond_timedwait(&s->c, &s->m, &dl);
            if (rc == ETIMEDOUT) break;
        }
        ok = s->count != 0;
    }
    if (ok) s->count--;
    pthread_mutex_unlock(&s->m);
    return ok;
}
int plat_sema_post(plat_sema_t *s, uint32_t n) {
    int ok = 0;
    pthread_mutex_lock(&s->m);
    if (n != 0 && (uint64_t)s->count + n <= s->max) {   /* ReleaseSemaphore: 0 is invalid, passing max fails */
        s->count += n; ok = 1;
        if (n == 1) pthread_cond_signal(&s->c); else pthread_cond_broadcast(&s->c);
    }
    pthread_mutex_unlock(&s->m);
    return ok;
}

plat_event_t *plat_event_create(int manual_reset, int initial) {
    plat_event_t *e = malloc(sizeof *e);
    if (!e) return NULL;
    if (!sync_init(&e->m, &e->c)) { free(e); return NULL; }
    e->manual = manual_reset != 0; e->state = initial != 0;
    return e;
}
void plat_event_destroy(plat_event_t *e) {
    if (!e) return;
    pthread_cond_destroy(&e->c); pthread_mutex_destroy(&e->m);
    free(e);
}
void plat_event_set(plat_event_t *e) {
    pthread_mutex_lock(&e->m);
    e->state = 1;
    if (e->manual) pthread_cond_broadcast(&e->c); else pthread_cond_signal(&e->c);
    pthread_mutex_unlock(&e->m);
}
void plat_event_reset(plat_event_t *e) { pthread_mutex_lock(&e->m); e->state = 0; pthread_mutex_unlock(&e->m); }
int plat_event_wait(plat_event_t *e, uint32_t ms) {
    pthread_mutex_lock(&e->m);
    int ok = wait_ready(&e->m, &e->c, &e->state, ms);
    if (ok && !e->manual) e->state = 0;   /* auto-reset: the one waiter that takes it clears it */
    pthread_mutex_unlock(&e->m);
    return ok;
}

/* ------------------------------------------------------------------ threads */
struct plat_thread {
    pthread_t th;            /* plat_thread_native() points here; dangling use after the thread ended is the caller's problem */
    uint32_t done;           /* futex word: 1 once fn returned / plat_thread_exit ran */
    int refs;
    int tid;                 /* gettid of the thread; 0 until it ran its first instruction */
    int clk;                 /* its CPU-time clock id (0 = not known yet); clock ids of dead threads fail cleanly */
    jmp_buf jb;
    plat_thread_fn fn;
    void *arg;
};
static __thread plat_thread_t *tls_cur;          /* plat_thread_create thread: its own handle */
static pthread_key_t other_key;                  /* threads not made by plat: lazily created handle, unref'd at thread exit */
static pthread_once_t other_once = PTHREAD_ONCE_INIT;

#ifdef __APPLE__
static int os_tid(void) { uint64_t id = 0; pthread_threadid_np(NULL, &id); return (int)id; }
#else
static int os_tid(void) { return (int)syscall(SYS_gettid); }
#endif
static void thread_unref(plat_thread_t *t) { if (PLAT_ATOMIC_DEC(&t->refs) == 0) free(t); }
static void thread_note_self(plat_thread_t *t) {
#ifdef __APPLE__
    PLAT_ATOMIC_STORE(&t->clk, (int)pthread_mach_thread_np(pthread_self()));   /* (the Mach thread port: thread_info) */
#else
    clockid_t clk;
    if (pthread_getcpuclockid(pthread_self(), &clk) == 0) PLAT_ATOMIC_STORE(&t->clk, (int)clk);
#endif
    PLAT_ATOMIC_STORE(&t->tid, os_tid());
}
static void fault_thread_init(void);   /* per-thread alternate signal stack (faults section at the end) */
static void fault_thread_fini(void);
static void *thread_main(void *p) {
    plat_thread_t *t = p;
    tls_cur = t;
    thread_note_self(t);
    fault_thread_init();
    if (_setjmp(t->jb) == 0) t->fn(t->arg);   /* plat_thread_exit longjmps back here */
    fault_thread_fini();
    tls_cur = NULL;
    PLAT_ATOMIC_STORE(&t->done, 1);
    plat_wake32_all(&t->done);
    thread_unref(t);
    return NULL;
}
int plat_thread_create(plat_thread_t **out, plat_thread_fn fn, void *arg, size_t stack, unsigned flags) {
    (void)flags;   /* the stack is always a lazily mapped reservation on Linux */
    if (out) *out = NULL;
    plat_thread_t *t = calloc(1, sizeof *t);
    if (!t) return 0;
    t->fn = fn; t->arg = arg;
    t->refs = out ? 2 : 1;   /* the thread's own + the caller's */
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);   /* never joined: plat_thread_wait uses the done flag */
    pthread_attr_setstacksize(&a, stack > PLAT_STACK_DEFAULT ? stack : PLAT_STACK_DEFAULT);
    int rc = pthread_create(&t->th, &a, thread_main, t);
    pthread_attr_destroy(&a);
    if (rc) { free(t); return 0; }
    if (out) *out = t;
    return 1;
}
int plat_thread_wait(plat_thread_t *t, uint32_t ms) {
    /* the deadline on plat_ticks' clock (CLOCK_MONOTONIC): deadline_after_ms is CLOCK_REALTIME on macOS, which made a
     * 10 ms wait last days there, so the main thread never got to open the game window (present_sdl_main_thread) */
    int64_t end = ms != PLAT_INFINITE && ms != 0 ? plat_ticks() + (int64_t)ms * 1000000 : 0;
    for (;;) {
        if (PLAT_ATOMIC_LOAD(&t->done)) return 1;
        uint32_t left = ms;
        if (ms != PLAT_INFINITE && ms != 0) {
            int64_t ns = end - plat_ticks();
            if (ns <= 0) return 0;
            left = (uint32_t)((ns + 999999) / 1000000);
        }
        if (!plat_wait32(&t->done, 0, left) && ms != PLAT_INFINITE) return PLAT_ATOMIC_LOAD(&t->done) != 0;
    }
}
void plat_thread_release(plat_thread_t *t) { if (t) thread_unref(t); }

static void other_dtor(void *p) { thread_unref((plat_thread_t *)p); }
static void other_make_key(void) { pthread_key_create(&other_key, other_dtor); }
plat_thread_t *plat_thread_self(void) {
    plat_thread_t *t = tls_cur;
    if (!t) {
        pthread_once(&other_once, other_make_key);
        t = pthread_getspecific(other_key);
        if (!t) {
            t = calloc(1, sizeof *t);
            if (!t) return NULL;
            t->th = pthread_self(); t->refs = 1;   /* owned by the thread-specific slot */
            thread_note_self(t);
            pthread_setspecific(other_key, t);
        }
    }
    PLAT_ATOMIC_INC(&t->refs);
    return t;
}
_Noreturn void plat_thread_exit(void) {
    if (tls_cur) _longjmp(tls_cur->jb, 1);
    pthread_exit(NULL);   /* not a plat thread: best effort */
}
/* Best effort, per-thread nice value (Linux nice is per task). No realtime scheduling: it needs privileges and can starve
 * the machine. Raising priority (negative nice) fails with EPERM for normal users and is silently ignored; so is going back
 * toward NORMAL after having lowered it (an unprivileged thread cannot lower its nice value again). */
void plat_thread_set_priority(plat_thread_t *t, int prio) {
    int nice_v = prio <= PLAT_PRIO_LOWEST ? 10 : prio == PLAT_PRIO_BELOW_NORMAL ? 5 : prio == PLAT_PRIO_NORMAL ? 0 :
                 prio == PLAT_PRIO_ABOVE_NORMAL ? -5 : prio < PLAT_PRIO_TIME_CRITICAL ? -10 : -15;
    int tid;
    if (!t) tid = os_tid();
    else {
        while (!(tid = PLAT_ATOMIC_LOAD(&t->tid)) && !PLAT_ATOMIC_LOAD(&t->done)) sched_yield();   /* thread still starting */
        if (PLAT_ATOMIC_LOAD(&t->done)) return;
    }
    int saved = errno;
#ifdef __APPLE__
    (void)tid; (void)nice_v;   /* (macOS: no per-thread nice value; the scheduler's defaults) */
#else
    if (tid) setpriority(PRIO_PROCESS, (id_t)tid, nice_v);
#endif
    errno = saved;
}
uint64_t plat_thread_cpu_100ns(plat_thread_t *t) {
    struct timespec ts;
    if (!t || PLAT_ATOMIC_LOAD(&t->done)) return 0;
    int clk = PLAT_ATOMIC_LOAD(&t->clk);
#ifdef __APPLE__
    (void)ts;
    thread_basic_info_data_t bi; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
    if (!clk || thread_info((thread_act_t)clk, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) != KERN_SUCCESS) return 0;
    return ((uint64_t)bi.user_time.seconds + bi.system_time.seconds) * 10000000ULL +
           ((uint64_t)bi.user_time.microseconds + bi.system_time.microseconds) * 10ULL;
#else
    if (!clk || clock_gettime((clockid_t)clk, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100;
#endif
}
uint64_t plat_process_cpu_100ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100;
}
void *plat_thread_native(plat_thread_t *t) { return t ? (void *)&t->th : NULL; }
unsigned long plat_thread_id(void) { return (unsigned long)os_tid(); }
unsigned long plat_process_id(void) { return (unsigned long)getpid(); }
_Noreturn void plat_exit_now(int code) { _exit(code); }

/* ------------------------------------------------------------------ sleeping */
static void sleep_ns(uint64_t ns) {
    struct timespec dl;
    clock_gettime(CLOCK_MONOTONIC, &dl);
    uint64_t t = (uint64_t)dl.tv_nsec + ns % 1000000000ULL;
    dl.tv_sec += (time_t)(ns / 1000000000ULL + t / 1000000000ULL);
    dl.tv_nsec = (long)(t % 1000000000ULL);
#ifdef __APPLE__
    for (;;) {   /* (no clock_nanosleep: relative sleeps until the deadline) */
        struct timespec now, rel; clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t left = (int64_t)(dl.tv_sec - now.tv_sec) * 1000000000LL + (dl.tv_nsec - now.tv_nsec);
        if (left <= 0) break;
        rel.tv_sec = (time_t)(left / 1000000000LL); rel.tv_nsec = (long)(left % 1000000000LL);
        if (nanosleep(&rel, NULL) == 0) break;
    }
#else
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &dl, NULL) == EINTR) {}
#endif
}
void plat_sleep_ms(uint32_t ms) { if (ms == 0) sched_yield(); else sleep_ns((uint64_t)ms * 1000000ULL); }
void plat_sleep_us(uint32_t us) { if (us == 0) sched_yield(); else sleep_ns((uint64_t)us * 1000ULL); }   /* hrtimers: precise */
void plat_yield(void) { sched_yield(); }
void plat_timer_hires_begin(void) {}
void plat_timer_hires_end(void) {}

/* ------------------------------------------------------------------ files */
size_t plat_page_size(void) { long p = sysconf(_SC_PAGESIZE); return p > 0 ? (size_t)p : 4096; }

/* readonly = the owner has no write permission (S_IWUSR clear): a pure mode test, cheap for directory listings, and it
 * mirrors the Windows READONLY attribute (a file the user cannot write without chmod). access(W_OK) is not used: it
 * depends on who runs the process (root sees everything writable) and costs a syscall per directory entry. */
static void fill_stat(const struct stat *s, int *is_dir, int *readonly, uint64_t *size, int64_t *mtime) {
    *is_dir = S_ISDIR(s->st_mode) != 0;
    *readonly = (s->st_mode & S_IWUSR) == 0;
    *size = (uint64_t)s->st_size;
    *mtime = (int64_t)s->st_mtim.tv_sec;
}
int plat_stat(const char *path, plat_stat_t *st) {
    struct stat s;
    if (stat(path, &s) != 0) return 0;
    if (st) fill_stat(&s, &st->is_dir, &st->readonly, &st->size, &st->mtime);
    return 1;
}
int plat_mkdir(const char *path) {
    if (mkdir(path, 0755) == 0) return PLAT_MKDIR_OK;
    return errno == EEXIST ? PLAT_MKDIR_EXISTS : PLAT_MKDIR_FAIL;
}
int plat_rmdir(const char *path) { return rmdir(path) == 0; }
int plat_remove(const char *path) { return unlink(path) == 0; }   /* unlink refuses directories (EISDIR), like DeleteFileA */
int plat_rename(const char *from, const char *to) { return rename(from, to) == 0; }   /* replaces atomically */
int plat_fopen_busy(void) { return 0; }
int plat_exe_path(char *buf, size_t cap) {
    if (!cap) return 0;
#ifdef __APPLE__
    char raw[PLAT_PATH_MAX]; uint32_t rl = sizeof raw;
    if (_NSGetExecutablePath(raw, &rl) != 0) return 0;
    char full[PATH_MAX];
    if (!realpath(raw, full)) return 0;
    size_t n = strlen(full);
    if (n >= cap) return 0;
    memcpy(buf, full, n + 1);
    return (int)n;
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    return (int)n;
#endif
}

/* FindFirstFile pattern: '*' and '?' only, ASCII case-insensitive, everything else literal (no [] or \ escapes, so not
 * fnmatch). "*.*" matches every name, also ones without a dot (Win32 quirk). */
static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int wild_match(const char *p, const char *n) {
    const char *star_p = NULL, *star_n = NULL;
    if (!strcmp(p, "*.*")) return 1;
    for (;;) {
        if (*p == '*') { star_p = ++p; star_n = n; continue; }
        if (*n == 0 && *p == 0) return 1;
        if (*n && *p && (*p == '?' || lc((uint8_t)*p) == lc((uint8_t)*n))) { p++; n++; continue; }
        if (star_p && star_n[0]) { n = ++star_n; p = star_p; continue; }
        return 0;
    }
}

struct plat_dir { DIR *d; char *pat; char pending[PLAT_PATH_MAX]; int has_pending; };
static const char *dir_next_match(plat_dir_t *d) {
    struct dirent *de;
    while ((de = readdir(d->d)) != NULL) if (wild_match(d->pat, de->d_name)) return de->d_name;
    return NULL;
}
plat_dir_t *plat_dir_open(const char *dir, const char *pattern) {
    plat_dir_t *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->d = opendir(dir);
    d->pat = strdup(pattern ? pattern : "*");
    if (!d->d || !d->pat) goto fail;
    /* FindFirstFile fails when nothing matches: read ahead to the first match and hold it for the first plat_dir_next */
    const char *first = dir_next_match(d);
    if (!first) goto fail;
    snprintf(d->pending, sizeof d->pending, "%s", first);
    d->has_pending = 1;
    return d;
fail:
    plat_dir_close(d);
    return NULL;
}
int plat_dir_next(plat_dir_t *d, plat_dirent_t *e) {
    if (d->has_pending) d->has_pending = 0;
    else {
        const char *n = dir_next_match(d);
        if (!n) return 0;
        snprintf(d->pending, sizeof d->pending, "%s", n);
    }
    snprintf(e->name, sizeof e->name, "%s", d->pending);
    struct stat s;
    if (fstatat(dirfd(d->d), d->pending, &s, 0) != 0 && fstatat(dirfd(d->d), d->pending, &s, AT_SYMLINK_NOFOLLOW) != 0) {
        e->is_dir = 0; e->readonly = 0; e->size = 0; e->mtime = 0;   /* vanished or unreadable: still listed */
    } else fill_stat(&s, &e->is_dir, &e->readonly, &e->size, &e->mtime);
    return 1;
}
void plat_dir_close(plat_dir_t *d) {
    if (!d) return;
    if (d->d) closedir(d->d);
    free(d->pat);
    free(d);
}

/* ------------------------------------------------------------------ machine and text */
void plat_cpu_setup(char *msg, int cap) { if (cap > 0) *msg = 0; }   /* (Windows only: the Linux and macOS schedulers know these cores) */
uint64_t plat_system_cpu_100ns(void) {
    unsigned long long v[8] = {0}; FILE *f = fopen("/proc/stat", "r"); if (!f) return 0;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7); fclose(f);
    return n < 4 ? 0 : (v[0] + v[1] + v[2] + v[5] + v[6] + v[7]) * 10000000ULL / (uint64_t)sysconf(_SC_CLK_TCK);
}
double plat_cpu_speed_pct(void) { return 0; }
int plat_cpu_count(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
uint64_t plat_mem_total(void) {
    long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    return pages > 0 && ps > 0 ? (uint64_t)pages * (uint64_t)ps : 0;
}
volatile long plat_ww_faults;
int plat_os_name(char *buf, size_t cap) {
    struct utsname u; if (!cap || uname(&u) != 0) return 0;
    char dist[128] = "", line[256]; FILE *f = fopen("/etc/os-release", "r");
    if (f) {   /* PRETTY_NAME="Fedora Linux 43" */
        while (!dist[0] && fgets(line, sizeof line, f)) if (!strncmp(line, "PRETTY_NAME=", 12)) {
            char *p = line + 12, *e; if (*p == '"') p++;
            e = p + strcspn(p, "\"\r\n"); *e = 0; snprintf(dist, sizeof dist, "%s", p);
        }
        fclose(f);
    }
    snprintf(buf, cap, "%s %s %s%s%s%s", u.sysname, u.release, u.machine, dist[0] ? " (" : "", dist, dist[0] ? ")" : "");
    return 1;
}
/* ARM Linux: /proc/cpuinfo names no processor; the device tree names the device and its chip ("AYN Odin 2, qcom,sm8550") */
static int device_name(char *buf, size_t cap) {
    char model[128] = "", chip[256]; const char *last = NULL; size_t n;
    FILE *f = fopen("/proc/device-tree/model", "r");
    if (f) { n = fread(model, 1, sizeof model - 1, f); model[n] = 0; fclose(f); }
    f = fopen("/proc/device-tree/compatible", "r");
    if (f) {   /* strings one after the other, the chip last */
        n = fread(chip, 1, sizeof chip - 1, f); chip[n] = 0; fclose(f);
        for (size_t i = 0; i < n; i += strlen(chip + i) + 1) if (chip[i]) last = chip + i;
    }
    if (!model[0] && !last) return 0;
    snprintf(buf, cap, "%s%s%s", model, model[0] && last ? ", " : "", last ? last : "");
    return 1;
}
int plat_cpu_name(char *buf, size_t cap) {
#ifdef __APPLE__
    size_t len = cap;
    if (!cap || sysctlbyname("machdep.cpu.brand_string", buf, &len, NULL, 0) != 0) return 0;
    buf[cap - 1] = 0;
    return (int)strlen(buf);
#endif
    static const char *const keys[] = { "model name", "Model Name", "Hardware", "Processor", "cpu model" };
    char line[512], name[256];
    int found = 0;
    FILE *f = cap ? fopen("/proc/cpuinfo", "r") : NULL;
    if (!f) return 0;
    for (size_t k = 0; k < sizeof keys / sizeof *keys && !found; k++) {
        rewind(f);
        while (fgets(line, sizeof line, f)) {
            size_t kl = strlen(keys[k]);
            if (strncmp(line, keys[k], kl) != 0) continue;
            const char *p = line + kl;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != ':') continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            size_t n = strlen(p);
            while (n && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
            if (!n) continue;
            if (n >= sizeof name) n = sizeof name - 1;
            memcpy(name, p, n); name[n] = 0;
            found = 1;
            break;
        }
    }
    fclose(f);
    if (!found) return device_name(buf, cap);
    snprintf(buf, cap, "%s", name);
    return 1;
}

/* Strict UTF-8 (Unicode Table 3-7: no overlongs, no surrogates, nothing above U+10FFFF). Each maximal invalid prefix
 * becomes one U+FFFD, like MultiByteToWideChar on current Windows. Returns the bytes consumed; *cp = code point. */
static size_t utf8_decode(const uint8_t *p, uint32_t *cp) {
    uint8_t b = p[0];
    uint8_t lo = 0x80, hi = 0xBF;
    int need;
    uint32_t v;
    if (b < 0x80) { *cp = b; return 1; }
    if (b >= 0xC2 && b <= 0xDF) { need = 1; v = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) { need = 2; v = b & 0x0F; if (b == 0xE0) lo = 0xA0; if (b == 0xED) hi = 0x9F; }
    else if (b >= 0xF0 && b <= 0xF4) { need = 3; v = b & 0x07; if (b == 0xF0) lo = 0x90; if (b == 0xF4) hi = 0x8F; }
    else { *cp = 0xFFFD; return 1; }
    size_t i = 1;
    for (; i <= (size_t)need; i++) {
        if (p[i] < lo || p[i] > hi) { *cp = 0xFFFD; return i; }   /* p[i] == 0 fails the range, so the NUL is never consumed */
        v = (v << 6) | (p[i] & 0x3F);
        lo = 0x80; hi = 0xBF;
    }
    *cp = v;
    return i;
}
/* cap == 0: just count (MultiByteToWideChar's size query). Otherwise the output must fit entirely or 0 is returned. */
int plat_utf8_to_utf16(const char *s, uint16_t *out, int cap) {
    for (int pass = 0; pass < 2; pass++) {
        const uint8_t *p = (const uint8_t *)s;
        size_t n = 0;
        for (;;) {
            uint32_t cp;
            size_t len = utf8_decode(p, &cp);
            size_t units = cp >= 0x10000 ? 2 : 1;
            if (pass) {
                if (cp >= 0x10000) { out[n] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10)); out[n + 1] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF)); }
                else out[n] = (uint16_t)cp;
            }
            n += units;
            if (cp == 0) break;   /* the terminating NUL is written too */
            p += len;
        }
        if (!pass) {
            if (cap <= 0 || !out) return cap == 0 ? (int)n : 0;
            if (n > (size_t)cap) return 0;
        } else return (int)n;
    }
    return 0;
}

/* ------------------------------------------------------------------ virtual memory, write watch, faults
 *
 * Memory: plat_mem_reserve = mmap(PROT_NONE, MAP_NORESERVE); commit / protect = mprotect (an untouched anonymous page
 * reads as zero, a committed one keeps its contents). PLAT_MEM_WRITE_WATCH reservations (up to WW_MAXRES) also get
 * per-page state, one bit per 4 KB page in 64-page bitmap words, each word with its own spin lock:
 *   commit  committed (never cleared: there is no decommit)
 *   rw      the protection the user asked for (plat_mem_commit / plat_mem_protect) is RW
 *   extb    inside a plat_ww_external_begin .. plat_ww_mark bracket (ext[] counts the brackets per page)
 *   track   rw && !extb: collect may make the page read-only to see the next write
 *   dirty   written since the last collect that reported it
 * The hardware protection of a watched committed page is derived from these: the user's protection when it is not RW;
 * for rw pages RW when dirty or extb, else READ. Uncommitted pages stay PROT_NONE, so a fault on them is never taken for
 * a write-watch fault: it goes to the plat_fault_fns / the crash hook like any other.
 *
 * Write watch protocol (version 1: mprotect + SIGSEGV). Invariant, for every committed rw page outside external brackets:
 *     hardware RW  =>  dirty set.
 *   - write fault on a READ page (SIGSEGV, SEGV_ACCERR, write, page committed and rw): lock the page's word, set dirty,
 *     mprotect RW, unlock, retry the instruction. Dirty is set BEFORE the page becomes writable.
 *   - plat_ww_collect, per batch of words: lock the words, mprotect READ every run of dirty tracked pages, THEN
 *     read-and-clear their dirty bits and report them, unlock.
 *   Why no write is lost (a write W to page P; C = the first collect whose clear of P comes after W):
 *     W either faulted (then the handler set dirty before the retried W, and only a collect clears it) or ran on a page
 *     that was already RW. RW comes only from the fault handler, commit, protect(RW) or external_begin, all of which set
 *     dirty first, under the word lock. A collect clears dirty only after its mprotect READ returned, under the same
 *     lock, and mprotect returns only once every CPU's TLB has dropped the writable mapping (the shootdown IPI also
 *     drains the writer's store buffer on x86), so a store that executes after that point faults and must take the lock
 *     we hold: it sets dirty again after our clear. So at C's clear, dirty is set for every W that completed before C's
 *     mprotect, and every W after it re-faults. Doing it the other way (clear, then protect) loses a write that lands
 *     between the two; doing either step without the lock loses the race "fault handler set dirty -> collect protects
 *     and clears -> handler makes the page RW (clean but writable: later writes never reported)".
 *   - Two threads faulting on the same page: the second finds it already RW (or makes it RW again): harmless.
 *   - The fast path of collect skips words whose dirty bits (unlocked load) are zero: by the invariant those pages are
 *     read-only, or a fault handler is about to set dirty (the write it guards has not happened yet).
 *   - Collects run in ascending word order; fault handlers take a single word lock: no lock-order deadlock. Nothing holding
 *     a word lock touches guest memory, so it cannot fault into itself. (An ASYNC signal handler that writes watched
 *     memory on a thread inside collect/commit/protect could deadlock: none does.)
 *   Commit vs. write (differs from Windows on purpose): GetWriteWatch reports only pages written after the commit; here
 *   plat_mem_commit and plat_mem_protect(RW) mark their pages dirty and leave them writable, so the first collect over
 *   them reports every committed page once (a superset: callers treat a report as "may have changed", which is always
 *   safe), after which reports are exact. Benefits: memory that is never collected (everything outside the renderer's
 *   ranges) is never made read-only, so it never costs a fault and the kernel can write into it without EFAULT; and the
 *   MNR_WATCH protect(RW) + single-step needs no second fault.
 *   Kernel writes: a syscall writing into a read-only page fails with EFAULT instead of faulting (read(), recv(), fread's
 *   large-read path). plat_ww_external_begin makes the committed rw pages of the range writable and dirty and keeps them
 *   out of collect's re-protection until plat_ww_mark (same thread, same start address: the begin is recorded per thread,
 *   so mark may pass a smaller size, e.g. the bytes actually read); mark sets dirty over its range. A collect in between
 *   reports and clears those pages but does not protect them; mark sets dirty again, so the kernel's writes are reported.
 *   Every begin must be paired with a mark: a page left in a bracket is never re-protected, so writes to it after the
 *   next collect would not be seen.
 *   mprotect splits VMAs: alternating RW/READ pages cost VMAs (vm.max_map_count, 65530 by default, 1048576 on Fedora).
 *   A failed mprotect READ in collect leaves the pages dirty (reported again next time: still correct); a failed mprotect
 *   RW in the fault handler is not handled (the crash hook sees the fault).
 *
 * Kernel write tracking (version 2, used when the kernel has it: Linux 6.7+, userfaultfd with UFFD_FEATURE_WP_ASYNC and
 * the PAGEMAP_SCAN ioctl; MNR_WW_MPROTECT=1 forces version 1). A reservation is registered with a userfaultfd in
 * write-protect mode with asynchronous resolution: a write to a write-protected page is resolved inside the kernel (it
 * clears the page's uffd-wp bit, no signal, no mprotect, no TLB shootdown), and PAGEMAP_SCAN with PM_SCAN_WP_MATCHING
 * reports the pages written since (uffd-wp clear) and write-protects them again, atomically per page table. Version 1
 * cost the opening race ~4000 write faults and ~1000 mprotects per frame: the game's main thread spent about half its
 * time in the kernel (25 fps where Wine, which tracks writes the same way as version 2, ran the Windows build at 30).
 * In version 2 the hardware protection of a watched page is the user's protection (never READ for tracking); collect
 * first ORs the kernel's written pages into the dirty bitmap, then reports and clears dirty bits as before without the
 * mprotect step; protect(RW) does not mark pages dirty (the uffd-wp bit survives mprotect, so writes after it are seen;
 * a commit still does); the fault handler never sees a tracking fault; external brackets need no mprotect (a kernel
 * write into a write-protected page is resolved the same way).
 *
 * Faults: one sigaction (SA_SIGINFO | SA_ONSTACK | SA_RESTART, no SA_NODEFER) for SIGSEGV, SIGBUS, SIGTRAP, SIGILL and
 * SIGFPE, with all five blocked while it runs: a fault inside a handler (or inside the crash hook) is then fatal at
 * once (the kernel forces the default action) instead of recursing. Not SIGABRT: Windows' unhandled-exception filter does
 * not see abort() either, and abort() from inside malloc would deadlock a stdio crash report.
 * Order: (a) write watch (internal), (b) a fault within 64 KB of the stack pointer = stack overflow -> message + crash,
 * (c) plat_fault_fns newest first, (d) the crash hook, then the default action (SIG_DFL + raise: delivered as the handler
 * returns, before the instruction re-executes, so the core shows the faulting state). Without a crash hook an earlier
 * handler of that signal (installed before ours) is chained to instead. Signals sent with kill() skip (a)-(c).
 * Alternate signal stacks: 128 KB + guard, per thread: plat_thread_create threads in the trampoline (freed at exit), the
 * thread that calls plat_fault_install / plat_crash_install / plat_mem_reserve(WRITE_WATCH) (normally the main thread).
 * Other threads (SDL, drivers) have none and run the handler on their own stack, which is fine except for a stack
 * overflow (the kernel then kills the process with SIGSEGV: no report, but no loop either). */
#include <dlfcn.h>
#include <sys/ioctl.h>
#ifdef __APPLE__
#include <sys/ucontext.h>
#ifndef MAP_STACK
#define MAP_STACK 0
#endif
#else
#include <link.h>
#include <ucontext.h>
#include <linux/fs.h>
#include <linux/userfaultfd.h>
#endif

/* Write-watch granularity: the host's page size (4 KB on x86 and most ARM Linux; 16 KB on Apple Silicon and some ARM
 * kernels, 64 KB on a few). Set once, before the first reservation. Callers still see PLAT_WW_PAGE (4 KB) pages:
 * plat_ww_collect reports each written host page as its 4 KB pieces. */
static unsigned ww_shift = 12;
#define WW_SHIFT ww_shift
#define WW_PAGE ((size_t)1 << ww_shift)
#define WW_MAXRES 4
#define WW_BATCH 32         /* bitmap words (32 x 64 pages = 8 MB) one collect step locks and protects together */
#define ALT_STACK (128u << 10)

typedef struct {
    uintptr_t base, end;
    size_t npages, nwords;
    uint64_t *dirty, *commit, *rw, *extb, *track;
    uint32_t *lock;         /* one spin lock per bitmap word */
    uint16_t *ext;          /* per page: open external brackets */
    int kern;               /* version 2: the kernel tracks writes (registered with ww_uffd) */
} wwres_t;
static int ww_uffd = -1, ww_pagemap = -1;   /* version 2's userfaultfd and /proc/self/pagemap (-1: version 1) */
static wwres_t ww_res[WW_MAXRES];
static int ww_nres;         /* entries [0, ww_nres) are complete (published with a seq_cst store) */
static uint32_t ww_res_lock;

static void fault_setup(void);
static int os_prot(int p) { return p == PLAT_PROT_RW ? PROT_READ | PROT_WRITE : p == PLAT_PROT_READ ? PROT_READ : PROT_NONE; }

static void spin_lock(uint32_t *l) {
    unsigned spins = 0;
    while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(l, __ATOMIC_RELAXED)) {
            if (++spins >= 64) { sched_yield(); spins = 0; }   /* sched_yield: a syscall, signal-safe */
            else PLAT_PAUSE();
        }
    }
}
static void spin_unlock(uint32_t *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

static wwres_t *ww_find(uintptr_t a) {   /* signal-safe */
    int n = PLAT_ATOMIC_LOAD(&ww_nres);
    for (int i = 0; i < n; i++) if (a >= ww_res[i].base && a < ww_res[i].end) return &ww_res[i];
    return NULL;
}
/* bits of word w that are pages in [p0, p1) */
static uint64_t wmask(size_t w, size_t p0, size_t p1) {
    size_t lo = w * 64;
    uint64_t m = ~0ULL;
    if (p0 > lo) m &= ~0ULL << (p0 - lo);
    if (p1 < lo + 64) m &= ~0ULL >> (64 - (p1 - lo));   /* p1 > lo for every word of the range */
    return m;
}
static void bits_set(uint64_t *a, size_t from, size_t to) {   /* bits [from, to) of the bitmap a */
    for (size_t b = from; b < to; b++) a[b >> 6] |= 1ULL << (b & 63);
}
static void lock_words(wwres_t *r, size_t w, size_t nb) { for (size_t i = 0; i < nb; i++) spin_lock(&r->lock[w + i]); }
static void unlock_words(wwres_t *r, size_t w, size_t nb) { for (size_t i = nb; i-- > 0;) spin_unlock(&r->lock[w + i]); }

static int ww_mprotect(wwres_t *r, size_t w0, size_t rs, size_t re, int prot, uint64_t *fail) {
    int e = errno, ok = mprotect((void *)(r->base + (rs << WW_SHIFT)), (re - rs) << WW_SHIFT, prot) == 0;
    errno = e;
    if (!ok && fail) bits_set(fail, rs - w0 * 64, re - w0 * 64);
    return ok;
}
/* mprotect each maximal run of set bits of m[0..nb) (bitmap words w0..w0+nb; runs may cross words): one call per run.
 * Bits of failed runs are added to fail[] (may be NULL). 1 = all ok. */
static int ww_apply(wwres_t *r, size_t w0, size_t nb, const uint64_t *m, int prot, uint64_t *fail) {
    int ok = 1, have = 0;
    size_t rs = 0, re = 0;
    for (size_t i = 0; i < nb; i++)
        for (uint64_t x = m[i]; x;) {
            unsigned s = (unsigned)__builtin_ctzll(x);
            uint64_t y = ~(x >> s);
            unsigned len = y ? (unsigned)__builtin_ctzll(y) : 64 - s;
            x = s + len >= 64 ? 0 : x & (~0ULL << (s + len));   /* bits below s are clear already */
            size_t ps = (w0 + i) * 64 + s, pe = ps + len;
            if (have && ps == re) { re = pe; continue; }
            if (have) ok &= ww_mprotect(r, w0, rs, re, prot, fail);
            rs = ps; re = pe; have = 1;
        }
    if (have) ok &= ww_mprotect(r, w0, rs, re, prot, fail);
    return ok;
}

/* the part of [a, a+size) inside reservation r, as page indices; 0 if empty */
static int ww_pages(const wwres_t *r, uintptr_t a, size_t size, size_t *p0, size_t *p1) {
    uintptr_t lo = a < r->base ? r->base : a, hi = a + size < a || a + size > r->end ? r->end : a + size;
    if (!size || lo >= hi) return 0;
    *p0 = (lo - r->base) >> WW_SHIFT;
    *p1 = (hi - r->base + WW_PAGE - 1) >> WW_SHIFT;
    return 1;
}

/* commit (commit = 1) or protect pages [p0, p1) of r. Signal-safe (spin locks, mprotect). */
static int ww_set_prot(wwres_t *r, size_t p0, size_t p1, int prot, int commit) {
    size_t wl = (p1 - 1) >> 6;
    if (!commit)   /* VirtualProtect fails, changing nothing, if a page is not committed */
        for (size_t w = p0 >> 6; w <= wl; w++) {
            uint64_t m = wmask(w, p0, p1);
            if ((PLAT_ATOMIC_LOAD(&r->commit[w]) & m) != m) return 0;
        }
    int ok = 1;
    for (size_t w = p0 >> 6; w <= wl;) {
        size_t nb = wl - w + 1 < WW_BATCH ? wl - w + 1 : WW_BATCH;
        uint64_t hw[WW_BATCH];
        lock_words(r, w, nb);
        for (size_t i = 0; i < nb; i++) {
            uint64_t m = wmask(w + i, p0, p1);
            if (commit) PLAT_ATOMIC_OR(&r->commit[w + i], m);
            if (prot == PLAT_PROT_RW) { r->rw[w + i] |= m; if (commit || !r->kern) PLAT_ATOMIC_OR(&r->dirty[w + i], m); }   /* dirty before writable (version 2: the kernel sees later writes) */
            else r->rw[w + i] &= ~m;
            r->track[w + i] = r->rw[w + i] & ~r->extb[w + i];
            hw[i] = m;
        }
        if (!ww_apply(r, w, nb, hw, os_prot(prot), NULL)) ok = 0;
        unlock_words(r, w, nb);
        w += nb;
    }
    return ok;
}

#ifdef __APPLE__   /* (no userfaultfd: version 1 only) */
static int ww_kern_register(uintptr_t a, size_t size) { (void)a; (void)size; return 0; }
static void ww_kern_scan(wwres_t *r, size_t p0, size_t p1) { (void)r; (void)p0; (void)p1; }
#else
static void ww_slow(const char *what, int err) {   /* why it is version 1 (the log said nothing) */
    static int said; if (said++) return;
    printf("[plat] write watch: by memory protection, slower: %s%s%s\n", what, err ? ": " : "", err ? strerror(err) : "");
}
/* version 2 (see above): set up once, then register the reservation; 0 = version 1 for it */
static int ww_kern_register(uintptr_t a, size_t size) {
    static int tried;
    if (!tried) {
        tried = 1;
        const char *e = getenv("MNR_WW_MPROTECT");
        if (e && *e == '1') { ww_slow("MNR_WW_MPROTECT", 0); return 0; }
        int fd = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
        if (fd < 0) { ww_slow("userfaultfd", errno); return 0; }
        struct uffdio_api api = {UFFD_API, UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED, 0};
        int pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
        if (pm < 0) { ww_slow("/proc/self/pagemap", errno); close(fd); return 0; }
        if (ioctl(fd, UFFDIO_API, &api) || !(api.features & UFFD_FEATURE_WP_ASYNC)) { ww_slow("the kernel has no asynchronous write protection (userfaultfd)", errno); close(fd); close(pm); return 0; }
        ww_uffd = fd; ww_pagemap = pm;
    }
    if (ww_uffd < 0) return 0;
    struct uffdio_register reg = {{a, size}, UFFDIO_REGISTER_MODE_WP, 0};
    if (ioctl(ww_uffd, UFFDIO_REGISTER, &reg)) { ww_slow("userfaultfd registration", errno); return 0; }
    struct pm_scan_arg q;   /* the ioctl works on this range (an old kernel: version 1) */
    memset(&q, 0, sizeof q); q.size = sizeof q; q.start = a; q.end = a + WW_PAGE; q.return_mask = PAGE_IS_WRITTEN; q.category_mask = PAGE_IS_WRITTEN;
    struct page_region pr; q.vec = (uint64_t)(uintptr_t)&pr; q.vec_len = 1;
    if (ioctl(ww_pagemap, PAGEMAP_SCAN, &q) < 0) { ww_slow("the kernel has no PAGEMAP_SCAN", errno); struct uffdio_range ur = {a, size}; ioctl(ww_uffd, UFFDIO_UNREGISTER, &ur); return 0; }
    static int said; if (!said++) printf("[plat] write watch: kernel-tracked (userfaultfd async write-protect + PAGEMAP_SCAN)\n");
    return 1;
}
/* version 2: the pages of [p0, p1) the kernel saw written since the last scan, into r->dirty (write-protecting them again) */
static void ww_kern_scan(wwres_t *r, size_t p0, size_t p1) {
    struct page_region v[256];
    uint64_t at = r->base + ((uint64_t)p0 << WW_SHIFT), end = r->base + ((uint64_t)p1 << WW_SHIFT);
    while (at < end) {
        struct pm_scan_arg q;
        memset(&q, 0, sizeof q);
        q.size = sizeof q; q.flags = PM_SCAN_WP_MATCHING | PM_SCAN_CHECK_WPASYNC; q.start = at; q.end = end;
        q.vec = (uint64_t)(uintptr_t)v; q.vec_len = 256; q.category_mask = PAGE_IS_WRITTEN; q.return_mask = PAGE_IS_WRITTEN;
        int e = errno; long n = ioctl(ww_pagemap, PAGEMAP_SCAN, &q); errno = e;
        if (n < 0) {   /* should not happen: report the whole rest as written (a superset is always safe) */
            for (size_t pg = (at - r->base) >> WW_SHIFT; pg < p1; pg++) PLAT_ATOMIC_OR(&r->dirty[pg >> 6], (1ULL << (pg & 63)) & r->commit[pg >> 6]);
            return;
        }
        for (long i = 0; i < n; i++) {
            size_t a0 = (v[i].start - r->base) >> WW_SHIFT, a1 = (v[i].end - r->base) >> WW_SHIFT;
            for (size_t w = a0 >> 6; a0 < a1 && w <= (a1 - 1) >> 6; w++) PLAT_ATOMIC_OR(&r->dirty[w], wmask(w, a0, a1));
        }
        if (q.walk_end <= at) break;
        at = q.walk_end;
    }
}
#endif

void *plat_mem_reserve(size_t size, unsigned flags) {
    if (!size) return NULL;
    if (!PLAT_ATOMIC_LOAD(&ww_nres)) { size_t ps = plat_page_size(); if (ps >= 4096 && !(ps & (ps - 1))) ww_shift = (unsigned)__builtin_ctzll(ps); }
    size = (size + WW_PAGE - 1) & ~(WW_PAGE - 1);
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if (!(flags & PLAT_MEM_WRITE_WATCH)) return p;
    size_t npages = size >> WW_SHIFT, nwords = (npages + 63) / 64;
    size_t meta = nwords * 8 * 5 + nwords * 4 + npages * 2;   /* lazily backed: zero pages until touched */
    uint8_t *m = mmap(NULL, meta, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { munmap(p, size); return NULL; }
    fault_setup();
    spin_lock(&ww_res_lock);
    int n = ww_nres;
    if (n >= WW_MAXRES) { spin_unlock(&ww_res_lock); munmap(m, meta); munmap(p, size); return NULL; }
    wwres_t *r = &ww_res[n];
    r->kern = ww_kern_register((uintptr_t)p, size);
    r->base = (uintptr_t)p; r->end = r->base + size; r->npages = npages; r->nwords = nwords;
    r->dirty = (uint64_t *)m; r->commit = r->dirty + nwords; r->rw = r->commit + nwords;
    r->extb = r->rw + nwords; r->track = r->extb + nwords;
    r->lock = (uint32_t *)(r->track + nwords); r->ext = (uint16_t *)(r->lock + nwords);
    PLAT_ATOMIC_STORE(&ww_nres, n + 1);
    spin_unlock(&ww_res_lock);
    return p;
}

int plat_mem_commit(void *addr, size_t size) { return plat_mem_protect(addr, size, -1); }   /* -1: commit as RW */

/* Signal-safe. prot -1 = commit. Parts of the range outside a watched reservation get a plain mprotect. */
int plat_mem_protect(void *addr, size_t size, int prot) {
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)(WW_PAGE - 1), e = (uintptr_t)addr + size;
    int commit = prot < 0, p = commit ? PLAT_PROT_RW : prot;
    if (!size) return commit ? 1 : 0;
    wwres_t *r = ww_find(a);
    if (!r) r = ww_find(e - 1);
    if (!r) {
        int er = errno, ok = mprotect((void *)a, e - a, os_prot(p)) == 0;
        errno = er;
        return ok;
    }
    int ok = 1;
    if (a < r->base) { int er = errno; ok &= mprotect((void *)a, r->base - a, os_prot(p)) == 0; errno = er; }
    if (e > r->end) { int er = errno; ok &= mprotect((void *)r->end, e - r->end, os_prot(p)) == 0; errno = er; }
    size_t p0, p1;
    if (ww_pages(r, a, e - a, &p0, &p1)) ok &= ww_set_prot(r, p0, p1, p, commit);
    return ok;
}

int plat_ww_collect(void *addr, size_t size, void **pages, size_t *count) {
    size_t cap4 = *count, n = 0, p0, p1, sub = WW_PAGE / PLAT_WW_PAGE;   /* 4 KB pieces per host page */
    size_t cap = cap4 / sub;   /* host pages that fit (each reported as `sub` pieces) */
    *count = 0;
    uintptr_t a = (uintptr_t)addr;
    wwres_t *r = ww_find(a);
    if (!r || a + size < a || a + size > r->end) return 0;   /* GetWriteWatch fails outside a write-watch region */
    size_t n4 = 0;
    if (!size || !cap) return 1;
    if (!ww_pages(r, a, size, &p0, &p1)) return 1;
    if (r->kern) ww_kern_scan(r, p0, p1);
    size_t w = p0 >> 6, wl = (p1 - 1) >> 6;
    uint64_t take[WW_BATCH], prot[WW_BATCH], fail[WW_BATCH];
    while (w <= wl && n < cap) {
        if (!(PLAT_ATOMIC_LOAD(&r->dirty[w]) & wmask(w, p0, p1))) { w++; continue; }   /* clean: already read-only */
        size_t nb = 1;
        while (nb < WW_BATCH && w + nb <= wl && (PLAT_ATOMIC_LOAD(&r->dirty[w + nb]) & wmask(w + nb, p0, p1))) nb++;
        lock_words(r, w, nb);
        size_t left = cap - n;
        for (size_t i = 0; i < nb; i++) {
            uint64_t d = left ? PLAT_ATOMIC_LOAD(&r->dirty[w + i]) & wmask(w + i, p0, p1) : 0;
            size_t c = (size_t)__builtin_popcountll(d);
            if (c > left) {   /* capacity: the lowest `left` pages, the rest stay dirty for the next call */
                uint64_t k = 0;
                for (size_t j = 0; j < left; j++) { uint64_t b = d & (0 - d); k |= b; d ^= b; }
                d = k; c = left;
            }
            left -= c;
            take[i] = d; prot[i] = d & r->track[w + i]; fail[i] = 0;
        }
        if (!r->kern) ww_apply(r, w, nb, prot, PROT_READ, fail);   /* 1: make them read-only ... */
        for (size_t i = 0; i < nb; i++)              /* 2: ... then clear (a failed protect keeps the page dirty) */
            if (take[i] & ~fail[i]) PLAT_ATOMIC_AND(&r->dirty[w + i], ~(take[i] & ~fail[i]));
        unlock_words(r, w, nb);
        for (size_t i = 0; i < nb; i++)
            for (uint64_t d = take[i]; d; d &= d - 1) {
                uintptr_t pg = r->base + (((w + i) * 64 + (size_t)__builtin_ctzll(d)) << WW_SHIFT);
                for (size_t k = 0; k < sub; k++) {   /* (pieces outside the asked range are left out) */
                    uintptr_t q = pg + k * PLAT_WW_PAGE;
                    if (q + PLAT_WW_PAGE > a && q < a + size) pages[n4++] = (void *)q;
                }
                n++;
            }
        w += nb;
    }
    *count = n4;
    return 1;
}

/* external brackets of this thread, matched by start address (mark may be given fewer bytes than begin) */
static __thread struct { uintptr_t a; size_t size; } ext_open[8];
static __thread int ext_nopen;

void plat_ww_external_begin(void *addr, size_t size) {
    uintptr_t a = (uintptr_t)addr;
    wwres_t *r = ww_find(a);
    size_t p0, p1;
    if (!r || !ww_pages(r, a, size, &p0, &p1)) return;
    int counted = ext_nopen < 8;   /* more than 8 open brackets on one thread: the pages are made writable, not pinned */
    if (counted) { ext_open[ext_nopen].a = a; ext_open[ext_nopen].size = size; ext_nopen++; }
    for (size_t w = p0 >> 6, wl = (p1 - 1) >> 6; w <= wl;) {
        size_t nb = wl - w + 1 < WW_BATCH ? wl - w + 1 : WW_BATCH;
        uint64_t hw[WW_BATCH];
        lock_words(r, w, nb);
        for (size_t i = 0; i < nb; i++) {
            uint64_t m = wmask(w + i, p0, p1) & PLAT_ATOMIC_LOAD(&r->commit[w + i]);
            if (counted)
                for (uint64_t x = m; x; x &= x - 1) r->ext[(w + i) * 64 + (size_t)__builtin_ctzll(x)]++;
            if (counted) r->extb[w + i] |= m;
            r->track[w + i] = r->rw[w + i] & ~r->extb[w + i];
            hw[i] = m & r->rw[w + i];   /* pages the user made READ / NONE stay so (the kernel write fails, as on Windows) */
            PLAT_ATOMIC_OR(&r->dirty[w + i], hw[i]);
        }
        if (!r->kern) ww_apply(r, w, nb, hw, PROT_READ | PROT_WRITE, NULL);
        unlock_words(r, w, nb);
        w += nb;
    }
}

void plat_ww_mark(void *addr, size_t size) {
    uintptr_t a = (uintptr_t)addr;
    wwres_t *r = ww_find(a);
    if (!r) return;
    size_t p0 = 0, p1 = 0, q0 = 0, q1 = 0;
    int mk = ww_pages(r, a, size, &p0, &p1), br = 0;
    for (int i = ext_nopen - 1; i >= 0; i--)
        if (ext_open[i].a == a) {
            br = ww_pages(r, a, ext_open[i].size, &q0, &q1);
            for (int j = i; j + 1 < ext_nopen; j++) ext_open[j] = ext_open[j + 1];
            ext_nopen--;
            break;
        }
    if (!mk && !br) return;
    size_t lo = !mk ? q0 : !br ? p0 : p0 < q0 ? p0 : q0, hi = !mk ? q1 : !br ? p1 : p1 > q1 ? p1 : q1;
    for (size_t w = lo >> 6, wl = (hi - 1) >> 6; w <= wl;) {
        size_t nb = wl - w + 1 < WW_BATCH ? wl - w + 1 : WW_BATCH;
        lock_words(r, w, nb);
        for (size_t i = 0; i < nb; i++) {
            uint64_t c = PLAT_ATOMIC_LOAD(&r->commit[w + i]);
            if (mk) PLAT_ATOMIC_OR(&r->dirty[w + i], wmask(w + i, p0, p1) & c & r->rw[w + i]);
            if (br && w + i >= (q0 >> 6) && w + i <= ((q1 - 1) >> 6))
                for (uint64_t x = wmask(w + i, q0, q1) & c; x; x &= x - 1) {
                    unsigned b = (unsigned)__builtin_ctzll(x);
                    uint16_t *e = &r->ext[(w + i) * 64 + b];
                    if (*e && --*e == 0) {
                        r->extb[w + i] &= ~(1ULL << b);
                        /* still writable in hardware, and a collect inside the bracket may have cleared its dirty bit
                         * without protecting it (mark may cover less than begin did): dirty again keeps the invariant */
                        PLAT_ATOMIC_OR(&r->dirty[w + i], (1ULL << b) & r->rw[w + i]);
                    }
                }
            r->track[w + i] = r->rw[w + i] & ~r->extb[w + i];   /* a page leaving its bracket is RW and dirty: invariant holds */
        }
        unlock_words(r, w, nb);
        w += nb;
    }
}

/* write fault on a watched page: 1 = handled (page made writable, retry). Signal-safe. */
static int ww_fault(wwres_t *r, uintptr_t a) {
    size_t pg = (a - r->base) >> WW_SHIFT, w = pg >> 6;
    uint64_t b = 1ULL << (pg & 63);
    if (!(PLAT_ATOMIC_LOAD(&r->commit[w]) & b)) return 0;   /* uncommitted: a real fault */
    int ok = 0;
    spin_lock(&r->lock[w]);
    if (r->rw[w] & b) {                                      /* else the user protected it (watchpoint ...): theirs */
        PLAT_ATOMIC_OR(&r->dirty[w], b);                     /* dirty BEFORE writable */
        ok = mprotect((void *)(r->base + (pg << WW_SHIFT)), WW_PAGE, PROT_READ | PROT_WRITE) == 0;
    }
    spin_unlock(&r->lock[w]);
    PLAT_ATOMIC_INC(&plat_ww_faults);
    return ok;
}

/* ---- faults */
#if defined(__APPLE__) && defined(__aarch64__)
#define UC_PC(uc)   ((uintptr_t)(uc)->uc_mcontext->__ss.__pc)
#define UC_SP(uc)   ((uintptr_t)(uc)->uc_mcontext->__ss.__sp)
/* ESR (as on Linux): data abort WnR = write; instruction abort = fetch */
static uintptr_t UC_ERR(ucontext_t *uc) {
    uint64_t esr = uc->uc_mcontext->__es.__esr; unsigned ec = (unsigned)(esr >> 26) & 0x3F;
    return ec == 0x24 || ec == 0x25 ? ((esr & 0x40) ? 2 : 0) : ec == 0x20 || ec == 0x21 ? 0x10 : 0;
}
#elif defined(__APPLE__)
#define UC_PC(uc)   ((uintptr_t)(uc)->uc_mcontext->__ss.__rip)
#define UC_SP(uc)   ((uintptr_t)(uc)->uc_mcontext->__ss.__rsp)
#define UC_ERR(uc)  ((uintptr_t)(uc)->uc_mcontext->__es.__err)   /* x86 page-fault error code */
#elif defined(__x86_64__)
#define UC_PC(uc)   ((uintptr_t)(uc)->uc_mcontext.gregs[REG_RIP])
#define UC_SP(uc)   ((uintptr_t)(uc)->uc_mcontext.gregs[REG_RSP])
#define UC_ERR(uc)  ((uintptr_t)(uc)->uc_mcontext.gregs[REG_ERR])   /* page-fault error code: 2 = write, 0x10 = fetch */
#define UC_FLAGS(uc) ((uc)->uc_mcontext.gregs[REG_EFL])
#define HAVE_SINGLE_STEP 1
#elif defined(__aarch64__)
#define UC_PC(uc)   ((uintptr_t)(uc)->uc_mcontext.pc)
#define UC_SP(uc)   ((uintptr_t)(uc)->uc_mcontext.sp)
#define UC_ERR(uc)  uc_err_arm64(uc)
/* The kernel puts the fault's syndrome register (ESR_EL1) in the signal frame's extra records (esr_context, magic
 * "ESR\1"). Data abort (EC 0x24/0x25): WnR, bit 6, = write. Instruction abort (EC 0x20/0x21) = fetch. Returned in the
 * x86 page-fault code's bits (2 = write, 0x10 = fetch). */
static uintptr_t uc_err_arm64(ucontext_t *uc) {
    const uint8_t *p = (const uint8_t *)uc->uc_mcontext.__reserved, *end = p + sizeof uc->uc_mcontext.__reserved;
    while (p + 8 <= end) {
        uint32_t magic, size; memcpy(&magic, p, 4); memcpy(&size, p + 4, 4);
        if (!magic || size < 8) break;
        if (magic == 0x45535201u && size >= 16) {
            uint64_t esr; memcpy(&esr, p + 8, 8);
            unsigned ec = (unsigned)(esr >> 26) & 0x3F;
            if (ec == 0x24 || ec == 0x25) return (esr & 0x40) ? 2 : 0;
            if (ec == 0x20 || ec == 0x21) return 0x10;
            return 0;
        }
        p += size;
    }
    return 2;   /* no syndrome record: treated as a write (the write-watch handler checks the page is a tracked rw page) */
}
#else
#error "plat_posix.c faults: x86-64 and ARM64 only (ucontext register names)"
#endif
#define EFL_TF 0x100

static plat_fault_fn fault_fns[8];
static int fault_n;
static uint32_t fault_fns_lock;
static plat_crash_fn crash_fn;
static const int fault_sigs[5] = { SIGSEGV, SIGBUS, SIGTRAP, SIGILL, SIGFPE };
static struct sigaction fault_old[5];
static uint32_t fault_state;   /* 0 not installed, 1 installing, 2 installed */
static uint32_t crash_tid;     /* thread running the crash hook (others wait for it to end the process) */
static __thread int tls_step;  /* plat_fault_single_step armed on this thread */
static __thread void *alt_mem;
static __thread size_t alt_len;

static void fault_thread_init(void) {
    if (alt_mem) return;
    stack_t old;
    if (sigaltstack(NULL, &old) == 0 && !(old.ss_flags & SS_DISABLE)) return;   /* the thread has one already */
    size_t guard = plat_page_size(), len = guard + ALT_STACK;
    void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (m == MAP_FAILED) return;
    mprotect(m, guard, PROT_NONE);
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = (uint8_t *)m + guard; ss.ss_size = ALT_STACK;
    if (sigaltstack(&ss, NULL) != 0) { munmap(m, len); return; }
    alt_mem = m; alt_len = len;
}
static void fault_thread_fini(void) {
    if (!alt_mem) return;
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_flags = SS_DISABLE;
    if (sigaltstack(&ss, NULL) == 0) munmap(alt_mem, alt_len);
    alt_mem = NULL;
}

static size_t fmt_hex(char *b, uintptr_t v) {
    char t[18]; size_t n = 0, o = 0;
    do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    b[o++] = '0'; b[o++] = 'x';
    while (n) b[o++] = t[--n];
    return o;
}
static void say(const char *s) { ssize_t r = write(2, s, strlen(s)); (void)r; }

static int run_fault_fns(plat_fault_t *f) {
    for (int i = PLAT_ATOMIC_LOAD(&fault_n) - 1; i >= 0; i--) {
        plat_fault_fn fn = PLAT_ATOMIC_LOAD(&fault_fns[i]);
        if (fn && fn(f) == PLAT_FAULT_HANDLED) return 1;
    }
    return 0;
}

/* unhandled: crash hook (or the handler that was there before ours), then the default action */
static void fault_unhandled(int sig, plat_fault_t *f, siginfo_t *si, void *uc) {
    int k = 0;
    while (k < 4 && fault_sigs[k] != sig) k++;
    plat_crash_fn fn = PLAT_ATOMIC_LOAD(&crash_fn);
    if (!fn) {
        struct sigaction *o = &fault_old[k];
        if ((o->sa_flags & SA_SIGINFO) && o->sa_sigaction) { o->sa_sigaction(sig, si, uc); return; }
        if (!(o->sa_flags & SA_SIGINFO) && o->sa_handler != SIG_DFL && o->sa_handler != SIG_IGN) { o->sa_handler(sig); return; }
    } else {
        uint32_t me = (uint32_t)os_tid(), prev = PLAT_ATOMIC_CMPXCHG(&crash_tid, me, 0);
        if (prev != 0 && prev != me)   /* another thread is reporting: let it finish and end the process */
            for (int i = 0; i < 10; i++) plat_wait32(&crash_tid, prev, 1000);
        else fn(f);
    }
    struct sigaction d;
    memset(&d, 0, sizeof d);
    d.sa_handler = SIG_DFL;
    sigemptyset(&d.sa_mask);
    sigaction(sig, &d, NULL);
    raise(sig);   /* blocked while we run: delivered (default action: core) when this handler returns */
}

static void fault_sig(int sig, siginfo_t *si, void *ucv) {
    int saved = errno;
    ucontext_t *uc = ucv;
    plat_fault_t f;
    memset(&f, 0, sizeof f);
    f.code = (uint32_t)sig; f.os = uc; f.pc = (void *)UC_PC(uc); f.addr = si->si_addr;
    int kernel = si->si_code > 0;   /* a real fault/trap, not kill() / raise() */
    if (sig == SIGSEGV || sig == SIGBUS) {
        uintptr_t a = (uintptr_t)si->si_addr, sp = UC_SP(uc);
        f.kind = PLAT_FAULT_ACCESS;
        f.is_write = (UC_ERR(uc) & 2) != 0; f.is_exec = (UC_ERR(uc) & 0x10) != 0;
        if (kernel) {
            wwres_t *r;
#ifdef __APPLE__   /* (macOS reports a write to a read-only page as SIGBUS, sometimes SIGSEGV) */
            if (f.is_write && (r = ww_find(a)) && ww_fault(r, a)) goto out;
#else
            if (sig == SIGSEGV && si->si_code == SEGV_ACCERR && f.is_write && (r = ww_find(a)) && ww_fault(r, a)) goto out;
#endif
            if (a + 65536 >= sp && a < sp + 4096) {   /* at/below the stack pointer: stack overflow (or a wild sp) */
                char b[160]; size_t o = 0;
                const char *m1 = "\n*** stack overflow on thread ", *m2 = " (fault address ", *m3 = ", sp ";
                memcpy(b + o, m1, strlen(m1)); o += strlen(m1);
                o += fmt_hex(b + o, (uintptr_t)(uint32_t)os_tid());
                memcpy(b + o, m2, strlen(m2)); o += strlen(m2);
                o += fmt_hex(b + o, a);
                memcpy(b + o, m3, strlen(m3)); o += strlen(m3);
                o += fmt_hex(b + o, sp);
                b[o++] = ')'; b[o++] = '\n'; b[o] = 0;
                say(b);
                fault_unhandled(sig, &f, si, uc);
                goto out;
            }
            if (run_fault_fns(&f)) goto out;
        }
    } else if (sig == SIGTRAP) {
#ifdef HAVE_SINGLE_STEP
        if (kernel && tls_step && ((UC_FLAGS(uc) & EFL_TF) || si->si_code == TRAP_TRACE)) {
            tls_step = 0;
            UC_FLAGS(uc) &= ~(greg_t)EFL_TF;
            f.kind = PLAT_FAULT_STEP; f.addr = NULL;
            if (run_fault_fns(&f)) goto out;
        } else
#endif
        f.kind = PLAT_FAULT_OTHER;   /* int3 / breakpoint */
    } else f.kind = PLAT_FAULT_OTHER;      /* SIGILL, SIGFPE */
    fault_unhandled(sig, &f, si, uc);
out:
    errno = saved;
}

static void fault_setup(void) {
    fault_thread_init();   /* the calling thread (normally main) gets an alternate stack too */
    if (PLAT_ATOMIC_LOAD(&fault_state) == 2) return;
    if (PLAT_ATOMIC_CMPXCHG(&fault_state, 1, 0) != 0) { while (PLAT_ATOMIC_LOAD(&fault_state) != 2) sched_yield(); return; }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault_sig;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    for (int i = 0; i < 5; i++) sigaddset(&sa.sa_mask, fault_sigs[i]);
    for (int i = 0; i < 5; i++) sigaction(fault_sigs[i], &sa, &fault_old[i]);
    PLAT_ATOMIC_STORE(&fault_state, 2);
}

int plat_fault_install(plat_fault_fn fn) {
    int ok = 0;
    fault_setup();
    spin_lock(&fault_fns_lock);
    int n = fault_n;
    if (n < 8) { PLAT_ATOMIC_STORE(&fault_fns[n], fn); PLAT_ATOMIC_STORE(&fault_n, n + 1); ok = 1; }
    spin_unlock(&fault_fns_lock);
    return ok;
}
void plat_fault_single_step(plat_fault_t *f) {   /* (x86 only: the MNR_WATCH debugging aid; ARM user space has no trap flag) */
#ifdef HAVE_SINGLE_STEP
    ucontext_t *uc = f->os;
    UC_FLAGS(uc) |= EFL_TF;
    tls_step = 1;
#else
    (void)f;
#endif
}
void plat_crash_install(plat_crash_fn fn) { PLAT_ATOMIC_STORE(&crash_fn, fn); fault_setup(); }

#ifdef __APPLE__
/* macOS: the main image's ASLR slide gives the address atos/llvm-symbolizer want (atos -o mnr -l <load address> also works) */
uint64_t plat_pc_to_exe_addr(const void *pc) {
    uintptr_t p = (uintptr_t)pc;
    Dl_info di;
    if (dladdr(pc, &di) && di.dli_fbase) {
        if (di.dli_fbase == (void *)_dyld_get_image_header(0)) return (uint64_t)(p - (uintptr_t)_dyld_get_image_vmaddr_slide(0));
        return (uint64_t)(p - (uintptr_t)di.dli_fbase);
    }
    return (uint64_t)p;
}
#else
/* The main executable: its ELF header (linker-defined) and program headers give the load bias (0 for -no-pie, where the
 * pc already IS the addr2line address) and its address range. Pure memory reads: signal-safe. */
extern const ElfW(Ehdr) __ehdr_start __attribute__((weak, visibility("hidden")));
uint64_t plat_pc_to_exe_addr(const void *pc) {
    uintptr_t p = (uintptr_t)pc;
    const ElfW(Ehdr) *eh = &__ehdr_start;
    if (eh) {
        const ElfW(Phdr) *ph = (const ElfW(Phdr) *)((const uint8_t *)eh + eh->e_phoff);
        uintptr_t lo = UINTPTR_MAX, hi = 0, bias = 0;
        for (int i = 0; i < eh->e_phnum; i++)
            if (ph[i].p_type == PT_LOAD) {
                if (ph[i].p_offset == 0) bias = (uintptr_t)eh - ph[i].p_vaddr;
                if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
                if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
            }
        if (p >= lo + bias && p < hi + bias) return (uint64_t)(p - bias);
    }
    /* a shared library: the offset into it (addr2line -e <that library>). dladdr takes the loader lock: not signal-safe,
     * acceptable in the crash report (which uses stdio anyway) */
    Dl_info di;
    if (dladdr(pc, &di) && di.dli_fbase) return (uint64_t)(p - (uintptr_t)di.dli_fbase);
    return (uint64_t)p;
}
#endif
#endif
