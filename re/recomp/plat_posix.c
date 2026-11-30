/* plat_posix.c: plat.h for Linux (pthreads, futex, clock_gettime, mmap/mprotect, SIGSEGV/SIGTRAP).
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
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "plat.h"

/* ------------------------------------------------------------------ address waits (futex), signal-safe */
static void ms_to_ts(uint32_t ms, struct timespec *ts) { ts->tv_sec = ms / 1000; ts->tv_nsec = (long)(ms % 1000) * 1000000L; }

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
static void deadline_after_ms(uint32_t ms, struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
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
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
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

static int os_tid(void) { return (int)syscall(SYS_gettid); }
static void thread_unref(plat_thread_t *t) { if (PLAT_ATOMIC_DEC(&t->refs) == 0) free(t); }
static void thread_note_self(plat_thread_t *t) {
    clockid_t clk;
    if (pthread_getcpuclockid(pthread_self(), &clk) == 0) PLAT_ATOMIC_STORE(&t->clk, (int)clk);
    PLAT_ATOMIC_STORE(&t->tid, os_tid());
}
static void *thread_main(void *p) {
    plat_thread_t *t = p;
    tls_cur = t;
    thread_note_self(t);
    if (_setjmp(t->jb) == 0) t->fn(t->arg);   /* plat_thread_exit longjmps back here */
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
    struct timespec dl;
    if (ms != PLAT_INFINITE && ms != 0) deadline_after_ms(ms, &dl);
    for (;;) {
        if (PLAT_ATOMIC_LOAD(&t->done)) return 1;
        uint32_t left = ms;
        if (ms != PLAT_INFINITE && ms != 0) {
            struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
            int64_t ns = ((int64_t)dl.tv_sec - now.tv_sec) * 1000000000LL + (dl.tv_nsec - now.tv_nsec);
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
    if (tid) setpriority(PRIO_PROCESS, (id_t)tid, nice_v);
    errno = saved;
}
uint64_t plat_thread_cpu_100ns(plat_thread_t *t) {
    struct timespec ts;
    if (!t || PLAT_ATOMIC_LOAD(&t->done)) return 0;
    int clk = PLAT_ATOMIC_LOAD(&t->clk);
    if (!clk || clock_gettime((clockid_t)clk, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100;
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
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &dl, NULL) == EINTR) {}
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
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    return (int)n;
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
int plat_cpu_count(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
uint64_t plat_mem_total(void) {
    long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    return pages > 0 && ps > 0 ? (uint64_t)pages * (uint64_t)ps : 0;
}
int plat_cpu_name(char *buf, size_t cap) {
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
    if (!found) return 0;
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

/* ---- step 2.2: memory, write watch, faults (placeholders) ----
 * Minimal stand-ins so the rest of the runtime links and runs on Linux. Step 2.2 replaces this whole section with the real
 * mprotect/SIGSEGV write watch and fault handling. Self-contained: nothing above depends on it. */
void *plat_mem_reserve(size_t size, unsigned flags) {
    (void)flags;
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
int plat_mem_commit(void *addr, size_t size) { return mprotect(addr, size, PROT_READ | PROT_WRITE) == 0; }
int plat_mem_protect(void *addr, size_t size, int prot) {
    int p = prot == PLAT_PROT_RW ? PROT_READ | PROT_WRITE : prot == PLAT_PROT_READ ? PROT_READ : PROT_NONE;
    return mprotect(addr, size, p) == 0;
}
/* placeholder: every page of the range counts as written. To stay correct when the caller's buffer is smaller than the
 * range ("*count == capacity: call again") a cursor remembers where the previous call stopped for the same range. */
int plat_ww_collect(void *addr, size_t size, void **pages, size_t *count) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uintptr_t cur_a; static size_t cur_s, cur_off;
    uintptr_t a0 = (uintptr_t)addr & ~(uintptr_t)(PLAT_WW_PAGE - 1), end = (uintptr_t)addr + size;
    size_t cap = *count, n = 0;
    pthread_mutex_lock(&lock);
    if (cur_a != a0 || cur_s != size) { cur_a = a0; cur_s = size; cur_off = 0; }
    uintptr_t a = a0 + cur_off;
    while (n < cap && a < end) { pages[n++] = (void *)a; a += PLAT_WW_PAGE; }
    cur_off = a - a0;
    if (n < cap || (a >= end && n == 0)) cur_off = 0;   /* scan finished (short batch / nothing left): next scan restarts */
    pthread_mutex_unlock(&lock);
    *count = n;
    return 1;
}
void plat_ww_external_begin(void *addr, size_t size) { (void)addr; (void)size; }
void plat_ww_mark(void *addr, size_t size) { (void)addr; (void)size; }

static plat_fault_fn fault_fns[8];
static int fault_n;
static plat_crash_fn crash_fn;
int plat_fault_install(plat_fault_fn fn) {   /* stored, never called */
    if (fault_n >= 8) return 0;
    fault_fns[fault_n++] = fn;
    return 1;
}
void plat_fault_single_step(plat_fault_t *f) { (void)f; }
void plat_crash_install(plat_crash_fn fn) { crash_fn = fn; (void)crash_fn; (void)fault_fns; }
uint64_t plat_pc_to_exe_addr(const void *pc) { return (uint64_t)(uintptr_t)pc; }
#endif
