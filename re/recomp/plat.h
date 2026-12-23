/* plat.h: the host runtime's OS layer. One interface, two implementations: plat_win.c (Win32, exactly the calls the
 * runtime made before) and plat_posix.c (Linux: pthreads, futex, clock_gettime, mmap/mprotect, signals). Window, input,
 * audio, GPU, clipboard and sockets are not here (sockets: plat_sock.h; the rest: per-backend files).
 *
 * Conventions
 *  - Never includes <windows.h>: Windows types are opaque blobs of the right size (plat_win.c checks the sizes), so a
 *    file can use plat.h without the Win32 namespace. Lock/time calls are out of line (one extra call; --lto inlines).
 *  - Return values: 1 = success / acquired / signalled / exists, 0 = failure / timeout / busy (BOOL-like), unless noted.
 *  - Timeouts are uint32_t milliseconds; PLAT_INFINITE waits forever (same value as Win32 INFINITE). 0 = poll.
 *  - Zero-filled memory is a valid unlocked plat_rwlock_t and a valid plat_cond_t (like SRWLOCK / CONDITION_VARIABLE);
 *    PLAT_RWLOCK_INIT / PLAT_COND_INIT for static initializers. plat_mutex_t needs plat_mutex_init (like a
 *    CRITICAL_SECTION) and is RECURSIVE.
 *  - Futex rule: plat_wait32 / plat_wake32_* act on 32-bit words only (Linux futexes are 32-bit). `long` is 8 bytes on
 *    Linux: a variable that is waited on must be int32_t / uint32_t.
 *  - Atomics: PLAT_ATOMIC_* are type-generic (any 1/2/4/8-byte integer or pointer lvalue), sequentially consistent (a
 *    full barrier, like Interlocked*), and the same builtins on both OSes.
 *  - Signal safety (Linux fault handlers run in a signal handler): only plat_wait32, plat_wake32_*, PLAT_ATOMIC_*,
 *    plat_mem_protect, plat_fault_single_step, plat_ticks and plat_yield may be used inside a plat_fault_fn. Everything
 *    else (locks, events, malloc, stdio) is not signal-safe.
 *  - Paths are native (PLAT_SEP separators, MAX PLAT_PATH_MAX bytes) and passed through unchanged. */
#ifndef PLAT_H
#define PLAT_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#include <strings.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define PLAT_INFINITE 0xFFFFFFFFu   /* timeout: wait forever */

/* ------------------------------------------------------------------ atomics (seq_cst, type-generic, like Interlocked*) */
#define PLAT_ATOMIC_LOAD(p)          __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define PLAT_ATOMIC_STORE(p, v)      __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define PLAT_ATOMIC_INC(p)           __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)     /* new value (InterlockedIncrement) */
#define PLAT_ATOMIC_DEC(p)           __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)     /* new value (InterlockedDecrement) */
#define PLAT_ATOMIC_ADD(p, v)        __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)   /* new value (InterlockedAdd, InterlockedAdd64) */
#define PLAT_ATOMIC_FETCH_ADD(p, v)  __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)   /* old value (InterlockedExchangeAdd) */
#define PLAT_ATOMIC_OR(p, v)         __atomic_fetch_or((p), (v), __ATOMIC_SEQ_CST)    /* old value (InterlockedOr) */
#define PLAT_ATOMIC_AND(p, v)        __atomic_fetch_and((p), (v), __ATOMIC_SEQ_CST)   /* old value (InterlockedAnd) */
#define PLAT_ATOMIC_XCHG(p, v)       __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)  /* old value (InterlockedExchange) */
/* InterlockedCompareExchange(p, xchg, cmp), same argument order: *p = xchg if *p == cmp; returns the old *p */
#define PLAT_ATOMIC_CMPXCHG(p, xchg, cmp) __extension__({ \
    __auto_type plat_p_ = (p); __auto_type plat_e_ = (__typeof__(*plat_p_))(cmp); \
    __atomic_compare_exchange_n(plat_p_, &plat_e_, (__typeof__(*plat_p_))(xchg), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
    plat_e_; })
#define PLAT_FENCE()                 __atomic_thread_fence(__ATOMIC_SEQ_CST)          /* full barrier (MemoryBarrier) */
#if defined(__x86_64__) || defined(__i386__)
#define PLAT_PAUSE()                 __builtin_ia32_pause()                          /* spin-wait hint (YieldProcessor) */
#elif defined(__aarch64__)
#define PLAT_PAUSE()                 __asm__ volatile("yield")
#else
#define PLAT_PAUSE()                 ((void)0)
#endif

/* ------------------------------------------------------------------ lock types (embeddable) */
#ifdef _WIN32
typedef struct { void *p; } plat_rwlock_t;       /* SRWLOCK */
typedef struct { void *p; } plat_cond_t;         /* CONDITION_VARIABLE */
typedef struct { void *p[5]; } plat_mutex_t;     /* CRITICAL_SECTION (40 bytes on x64) */
#define PLAT_RWLOCK_INIT {0}
#define PLAT_COND_INIT   {0}
#else
typedef struct { pthread_rwlock_t l; } plat_rwlock_t;      /* all-zero == PTHREAD_RWLOCK_INITIALIZER (glibc, musl) */
typedef struct { volatile uint32_t seq; uint32_t pad; } plat_cond_t;   /* futex sequence counter: waits on a mutex or an rwlock */
typedef struct { pthread_mutex_t m; } plat_mutex_t;        /* PTHREAD_MUTEX_RECURSIVE, set by plat_mutex_init */
#ifdef __APPLE__
#define PLAT_RWLOCK_INIT {{0}}   /* (macOS's PTHREAD_RWLOCK_INITIALIZER isn't zero: the futex lock overlaid on it needs zeros) */
#else
#define PLAT_RWLOCK_INIT {PTHREAD_RWLOCK_INITIALIZER}
#endif
#define PLAT_COND_INIT   {0, 0}
#endif

/* reader/writer lock, NOT recursive (SRWLOCK). Zero-filled = unlocked. */
void plat_rwlock_lock(plat_rwlock_t *l);              /* exclusive (AcquireSRWLockExclusive) */
void plat_rwlock_unlock(plat_rwlock_t *l);            /* ReleaseSRWLockExclusive */
void plat_rwlock_lock_shared(plat_rwlock_t *l);       /* AcquireSRWLockShared */
void plat_rwlock_unlock_shared(plat_rwlock_t *l);     /* ReleaseSRWLockShared */

/* RECURSIVE mutex (CRITICAL_SECTION): the owner may lock again; it must unlock as often as it locked. */
void plat_mutex_init(plat_mutex_t *m);                /* InitializeCriticalSection; required before first use */
void plat_mutex_destroy(plat_mutex_t *m);             /* DeleteCriticalSection; mutex must be unowned */
void plat_mutex_lock(plat_mutex_t *m);                /* EnterCriticalSection */
void plat_mutex_unlock(plat_mutex_t *m);              /* LeaveCriticalSection */
int  plat_mutex_trylock(plat_mutex_t *m);             /* TryEnterCriticalSection: 1 acquired (also when already ours), 0 busy */

/* condition variable (CONDITION_VARIABLE). Zero-filled = ready. Waits may wake spuriously: callers recheck. */
void plat_cond_init(plat_cond_t *c);                  /* InitializeConditionVariable (zeroes it) */
int  plat_cond_wait(plat_cond_t *c, plat_mutex_t *m, uint32_t ms);      /* SleepConditionVariableCS: m held EXACTLY once; 1 woken, 0 timeout */
int  plat_cond_wait_rw(plat_cond_t *c, plat_rwlock_t *l, uint32_t ms);  /* SleepConditionVariableSRW(.., 0): l held exclusive; 1 woken, 0 timeout */
void plat_cond_signal(plat_cond_t *c);                /* WakeConditionVariable */
void plat_cond_broadcast(plat_cond_t *c);             /* WakeAllConditionVariable */

/* ------------------------------------------------------------------ address waits (WaitOnAddress / futex), 32-bit only */
int  plat_wait32(volatile void *addr, uint32_t expected, uint32_t ms);  /* sleep while *(uint32_t *)addr == expected; 1 woken / value differed, 0 timeout; may wake spuriously. Signal-safe */
void plat_wake32_one(volatile void *addr);            /* WakeByAddressSingle. Signal-safe */
void plat_wake32_all(volatile void *addr);            /* WakeByAddressAll. Signal-safe */

/* ------------------------------------------------------------------ semaphores and events (heap objects; not signal-safe) */
typedef struct plat_sema plat_sema_t;
typedef struct plat_event plat_event_t;
plat_sema_t *plat_sema_create(uint32_t initial, uint32_t max);   /* CreateSemaphoreA; NULL on failure */
void plat_sema_destroy(plat_sema_t *s);                          /* CloseHandle; no waiters may remain */
int  plat_sema_wait(plat_sema_t *s, uint32_t ms);                /* WaitForSingleObject: 1 took one, 0 timeout (ms 0 = trywait) */
int  plat_sema_post(plat_sema_t *s, uint32_t n);                 /* ReleaseSemaphore(n): 1 ok, 0 (count unchanged) if it would pass max */
plat_event_t *plat_event_create(int manual_reset, int initial);  /* CreateEventA: auto-reset wakes one waiter and clears; manual stays set */
void plat_event_destroy(plat_event_t *e);                        /* CloseHandle */
void plat_event_set(plat_event_t *e);                            /* SetEvent */
void plat_event_reset(plat_event_t *e);                          /* ResetEvent */
int  plat_event_wait(plat_event_t *e, uint32_t ms);              /* WaitForSingleObject: 1 signalled, 0 timeout */

/* ------------------------------------------------------------------ threads */
typedef struct plat_thread plat_thread_t;             /* a handle to a thread (Windows HANDLE) */
typedef int (*plat_thread_fn)(void *arg);             /* was DWORD WINAPI fn(void *); the return value is ignored */
#define PLAT_THREAD_STACK_RESERVE 1u                  /* flags: stack is the reservation (STACK_SIZE_PARAM_IS_A_RESERVATION) */
#define PLAT_STACK_DEFAULT (256u << 20)               /* the exe's default stack reserve (link flag --stack); POSIX threads get at least this */
/* Starts fn(arg). stack: bytes, 0 = default; without PLAT_THREAD_STACK_RESERVE it is the initial commit (Windows), and the
 * usable stack is still >= PLAT_STACK_DEFAULT (POSIX: max(stack, PLAT_STACK_DEFAULT)). out NULL: the handle is released
 * at once (detached). Returns 1 ok, 0 failure (*out = NULL). */
int  plat_thread_create(plat_thread_t **out, plat_thread_fn fn, void *arg, size_t stack, unsigned flags);
int  plat_thread_wait(plat_thread_t *t, uint32_t ms); /* WaitForSingleObject(thread): 1 exited, 0 timeout. Repeatable, any thread; only for plat_thread_create threads */
void plat_thread_release(plat_thread_t *t);           /* CloseHandle: drop the handle (the thread keeps running); NULL ok */
plat_thread_t *plat_thread_self(void);                /* new handle to the calling thread (DuplicateHandle) for cpu time / profilers; not waitable; release it */
_Noreturn void plat_thread_exit(void);                /* ExitThread(0) from any depth; no C frames are unwound. Only on plat_thread_create threads */
enum { PLAT_PRIO_LOWEST = -2, PLAT_PRIO_BELOW_NORMAL = -1, PLAT_PRIO_NORMAL = 0, PLAT_PRIO_ABOVE_NORMAL = 1,
       PLAT_PRIO_HIGHEST = 2, PLAT_PRIO_TIME_CRITICAL = 15 };   /* = THREAD_PRIORITY_* */
void plat_thread_set_priority(plat_thread_t *t, int prio);  /* SetThreadPriority; t NULL = calling thread. POSIX: best effort */
uint64_t plat_thread_cpu_100ns(plat_thread_t *t);     /* GetThreadTimes kernel+user, 100 ns units; 0 if unknown or t NULL */
uint64_t plat_process_cpu_100ns(void);                /* GetProcessTimes kernel+user, 100 ns units */
uint64_t plat_system_cpu_100ns(void);                  /* CPU time of every program since the PC started, all processors together; 0 = unknown */
double plat_cpu_speed_pct(void);                       /* the processors' average speed since the last call, % of the rated one (over 100: turbo); 0 = unknown */
void *plat_thread_native(plat_thread_t *t);           /* Windows: the HANDLE (for #ifdef _WIN32 profilers); POSIX: pthread_t * */
unsigned long plat_thread_id(void);                   /* GetCurrentThreadId (POSIX: gettid), for logs */
unsigned long plat_process_id(void);                  /* GetCurrentProcessId */
_Noreturn void plat_exit_now(int code);               /* ExitProcess: end the process now, no atexit handlers (POSIX: _exit) */

/* ------------------------------------------------------------------ sleeping */
void plat_sleep_ms(uint32_t ms);                      /* Sleep(ms); 0 = give up the time slice to any ready thread (Sleep(0)) */
void plat_sleep_us(uint32_t us);                      /* precise short sleep (per-thread high-resolution waitable timer); falls back to plat_yield */
void plat_yield(void);                                /* SwitchToThread. Signal-safe */
void plat_timer_hires_begin(void);                    /* timeBeginPeriod(1): 1 ms scheduler ticks (POSIX: no-op) */
void plat_timer_hires_end(void);                      /* timeEndPeriod(1) */

/* ------------------------------------------------------------------ time */
int64_t  plat_ticks(void);                            /* QueryPerformanceCounter raw value (POSIX: CLOCK_MONOTONIC ns). Signal-safe */
int64_t  plat_ticks_freq(void);                       /* QueryPerformanceFrequency (POSIX: 1000000000); constant */
double   plat_seconds(void);                          /* plat_ticks() / plat_ticks_freq(), monotonic */
uint32_t plat_tick_ms32(void);                        /* GetTickCount: ms since boot, WRAPS every 49.7 days (compare by unsigned difference) */
uint64_t plat_tick_ms64(void);                        /* GetTickCount64 */
#define PLAT_FILETIME_UNIX_EPOCH 116444736000000000ULL   /* 1970-01-01 in FILETIME units */
uint64_t plat_filetime_now(void);                     /* GetSystemTimeAsFileTime: UTC, 100 ns units since 1601-01-01 */
typedef struct { uint16_t year, month, dow, day, hour, minute, second, ms; } plat_datetime_t;   /* SYSTEMTIME: month 1-12, dow 0 = Sunday */
void plat_local_time(plat_datetime_t *t);             /* GetLocalTime */

/* ------------------------------------------------------------------ virtual memory */
#define PLAT_MEM_WRITE_WATCH 1                        /* reserve flag: track writes (plat_ww_*) */
enum { PLAT_PROT_NONE = 0, PLAT_PROT_READ = 1, PLAT_PROT_RW = 3 };
void *plat_mem_reserve(size_t size, unsigned flags);  /* VirtualAlloc(MEM_RESERVE[|MEM_WRITE_WATCH], PAGE_NOACCESS); NULL on failure */
int  plat_mem_commit(void *addr, size_t size);        /* VirtualAlloc(MEM_COMMIT, PAGE_READWRITE): zero on first commit, contents kept if already committed */
int  plat_mem_protect(void *addr, size_t size, int prot);   /* VirtualProtect on committed pages; 1 ok. Signal-safe */
size_t plat_page_size(void);                          /* GetSystemInfo dwPageSize (4096) */

/* write watch over a PLAT_MEM_WRITE_WATCH reservation, 4 KB pages (GetWriteWatch). POSIX: mprotect + SIGSEGV dirty
 * bitmap, handled inside plat before any plat_fault_fn. Kernel writes (fread/recv into the range) are not seen: bracket
 * them with plat_ww_external_begin / plat_ww_mark. */
#define PLAT_WW_PAGE 4096u
/* Pages in [addr, addr+size) written since their last collect, ascending, into pages[0..*count) (in: capacity, out:
 * number stored); the reported pages are reset. *count == capacity: more may remain, call again. 1 ok, 0 failure
 * (treat the whole range as written). GetWriteWatch(WRITE_WATCH_FLAG_RESET) */
int  plat_ww_collect(void *addr, size_t size, void **pages, size_t *count);
void plat_ww_external_begin(void *addr, size_t size); /* before a kernel write into the range: POSIX makes the pages writable and keeps them so until plat_ww_mark; Windows: nothing */
void plat_ww_mark(void *addr, size_t size);           /* after it: report every page of the range as written (Windows: one user-mode write per page) */
/* Bracket rules: every plat_ww_external_begin needs a plat_ww_mark on the SAME thread with the SAME start address (size
 * may be smaller); a page left inside an open bracket is never re-protected (POSIX), so later writes go unseen.
 * POSIX also reports freshly committed / protect(RW) pages once on the first collect (a superset of Windows: safe for
 * cache invalidation). plat_mem_protect takes per-word spin locks: don't call it from an async signal that may interrupt
 * a collect/commit/protect on the same thread. */

/* ------------------------------------------------------------------ faults */
enum { PLAT_FAULT_ACCESS = 1, PLAT_FAULT_STEP = 2, PLAT_FAULT_OTHER = 3 };
typedef struct {
    int kind;        /* PLAT_FAULT_ACCESS (access violation / SIGSEGV / SIGBUS), _STEP (trap after plat_fault_single_step), _OTHER (crash hook only) */
    int is_write;    /* ACCESS: 1 write, 0 read or execute */
    int is_exec;     /* ACCESS: 1 instruction fetch (DEP) */
    void *addr;      /* ACCESS: the data address */
    void *pc;        /* faulting instruction */
    uint32_t code;   /* OS code: Windows exception code (0xC0000005 ...), POSIX signal number */
    void *os;        /* EXCEPTION_POINTERS * / ucontext_t * */
} plat_fault_t;
#define PLAT_FAULT_HANDLED 1          /* resume at the faulting instruction (EXCEPTION_CONTINUE_EXECUTION) */
#define PLAT_FAULT_CONTINUE_SEARCH 0  /* not ours: next handler, finally the crash hook (EXCEPTION_CONTINUE_SEARCH) */
typedef int (*plat_fault_fn)(plat_fault_t *f);
/* Adds fn ahead of earlier ones (AddVectoredExceptionHandler(1, ..)); up to 8. fn sees only ACCESS and STEP faults, on
 * the faulting thread, and must stay signal-safe (see top). 1 ok. */
int  plat_fault_install(plat_fault_fn fn);
void plat_fault_single_step(plat_fault_t *f);         /* in fn: trap after one instruction once resumed (EFlags TF); delivered as PLAT_FAULT_STEP */
typedef void (*plat_crash_fn)(const plat_fault_t *f);
void plat_crash_install(plat_crash_fn fn);            /* SetUnhandledExceptionFilter: fn reports an unhandled fault (stdio allowed), then the process ends */
uint64_t plat_pc_to_exe_addr(const void *pc);         /* address for addr2line -e <exe> (Windows: pc - image base + 0x140000000) */

/* ------------------------------------------------------------------ files (native paths) */
#ifdef _WIN32
#define PLAT_PATH_MAX 260   /* MAX_PATH */
#define PLAT_SEP '\\'
#define PLAT_SEP_STR "\\"
#define plat_fseek64(f, off, whence) _fseeki64((f), (long long)(off), (whence))
#define plat_ftell64(f) ((int64_t)_ftelli64(f))
#define plat_stricmp _stricmp
#define plat_strnicmp _strnicmp
#define plat_strtok_r strtok_s      /* (str, delim, char **save): the MS strtok_s */
#else
#define PLAT_PATH_MAX 4096
#define PLAT_SEP '/'
#define PLAT_SEP_STR "/"
#define plat_fseek64(f, off, whence) fseeko((f), (off_t)(off), (whence))
#define plat_ftell64(f) ((int64_t)ftello(f))
#define plat_stricmp strcasecmp
#define plat_strnicmp strncasecmp
#define plat_strtok_r strtok_r
#endif
static inline char *plat_strupr(char *s) { for (char *p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; return s; }   /* _strupr (ASCII) */

typedef struct { int is_dir, readonly; uint64_t size; int64_t mtime; } plat_stat_t;   /* mtime: Unix seconds (last write) */
int  plat_stat(const char *path, plat_stat_t *st);    /* GetFileAttributesExA: 1 exists (st filled if not NULL), 0 missing */
enum { PLAT_MKDIR_FAIL = 0, PLAT_MKDIR_OK = 1, PLAT_MKDIR_EXISTS = 2 };
int  plat_mkdir(const char *path);                    /* CreateDirectoryA (parent must exist): PLAT_MKDIR_OK / _EXISTS (file or dir there) / _FAIL */
int  plat_rmdir(const char *path);                    /* RemoveDirectoryA (empty only): 1 ok */
int  plat_remove(const char *path);                   /* DeleteFileA (files only): 1 ok */
int  plat_rename(const char *from, const char *to);   /* MoveFileExA(MOVEFILE_REPLACE_EXISTING): 1 ok */
int  plat_fopen_busy(void);                           /* right after a failed fopen: 1 if another process holds the file (ERROR_SHARING_VIOLATION); POSIX: 0 */
int  plat_exe_path(char *buf, size_t cap);            /* GetModuleFileNameA(NULL): full path of the executable; length, 0 on failure */

typedef struct plat_dir plat_dir_t;
typedef struct { char name[PLAT_PATH_MAX]; int is_dir, readonly; uint64_t size; int64_t mtime; } plat_dirent_t;
/* FindFirstFileA("<dir>\<pattern>"): entries of dir whose names match pattern ('*' '?', case-insensitive; NULL = "*"),
 * "." and ".." included when they match, in OS order. NULL if dir can't be read or (Windows) nothing matches: treat as empty. */
plat_dir_t *plat_dir_open(const char *dir, const char *pattern);
int  plat_dir_next(plat_dir_t *d, plat_dirent_t *e);  /* FindNextFileA: 1 entry stored, 0 end */
void plat_dir_close(plat_dir_t *d);                   /* FindClose; NULL ok */

/* ------------------------------------------------------------------ machine and text */
void plat_cpu_setup(char *msg, int cap);                 /* keep the process on the fast cores; msg: what was done, for the log ("" = nothing) */
int  plat_cpu_count(void);                            /* logical processors (GetSystemInfo dwNumberOfProcessors) */
uint64_t plat_mem_total(void);                        /* physical RAM bytes (GlobalMemoryStatusEx ullTotalPhys); 0 if unknown */
int  plat_os_name(char *buf, size_t cap);             /* "Windows 10.0.19045", "Linux 6.12.1 aarch64 (Fedora 43)": 1 ok, 0 (buf untouched) */
extern volatile long plat_ww_faults;                  /* write watch by memory protection (some Linux kernels, macOS): writes that interrupted the program so far */
int  plat_cpu_name(char *buf, size_t cap);            /* CPU brand string (registry ProcessorNameString): 1 ok, 0 (buf untouched) */
int  plat_utf8_to_utf16(const char *s, uint16_t *out, int cap);   /* MultiByteToWideChar(CP_UTF8, s, -1): units written incl. NUL, 0 if out too small; bad bytes -> U+FFFD */

#ifdef __cplusplus
}
#endif
#endif
