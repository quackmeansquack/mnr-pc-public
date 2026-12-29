/* plat_win.c: plat.h over the Win32 calls the runtime used directly before (same flags, same semantics). */
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "cpu_pick.h"

_Static_assert(sizeof(plat_rwlock_t) == sizeof(SRWLOCK), "plat_rwlock_t");
_Static_assert(sizeof(plat_cond_t) == sizeof(CONDITION_VARIABLE), "plat_cond_t");
_Static_assert(sizeof(plat_mutex_t) == sizeof(CRITICAL_SECTION) && _Alignof(plat_mutex_t) >= _Alignof(CRITICAL_SECTION), "plat_mutex_t");
_Static_assert(PLAT_INFINITE == INFINITE, "PLAT_INFINITE");
_Static_assert(PLAT_PATH_MAX == MAX_PATH, "PLAT_PATH_MAX");
_Static_assert(PLAT_PRIO_LOWEST == THREAD_PRIORITY_LOWEST && PLAT_PRIO_BELOW_NORMAL == THREAD_PRIORITY_BELOW_NORMAL &&
               PLAT_PRIO_NORMAL == THREAD_PRIORITY_NORMAL && PLAT_PRIO_ABOVE_NORMAL == THREAD_PRIORITY_ABOVE_NORMAL &&
               PLAT_PRIO_HIGHEST == THREAD_PRIORITY_HIGHEST && PLAT_PRIO_TIME_CRITICAL == THREAD_PRIORITY_TIME_CRITICAL, "PLAT_PRIO");
_Static_assert(sizeof(wchar_t) == sizeof(uint16_t), "wchar_t");

/* ------------------------------------------------------------------ locks */
void plat_rwlock_lock(plat_rwlock_t *l) { AcquireSRWLockExclusive((PSRWLOCK)l); }
void plat_rwlock_unlock(plat_rwlock_t *l) { ReleaseSRWLockExclusive((PSRWLOCK)l); }
void plat_rwlock_lock_shared(plat_rwlock_t *l) { AcquireSRWLockShared((PSRWLOCK)l); }
void plat_rwlock_unlock_shared(plat_rwlock_t *l) { ReleaseSRWLockShared((PSRWLOCK)l); }

void plat_mutex_init(plat_mutex_t *m) { InitializeCriticalSection((CRITICAL_SECTION *)m); }
void plat_mutex_destroy(plat_mutex_t *m) { DeleteCriticalSection((CRITICAL_SECTION *)m); }
void plat_mutex_lock(plat_mutex_t *m) { EnterCriticalSection((CRITICAL_SECTION *)m); }
void plat_mutex_unlock(plat_mutex_t *m) { LeaveCriticalSection((CRITICAL_SECTION *)m); }
int plat_mutex_trylock(plat_mutex_t *m) { return TryEnterCriticalSection((CRITICAL_SECTION *)m) != 0; }

void plat_cond_init(plat_cond_t *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
int plat_cond_wait(plat_cond_t *c, plat_mutex_t *m, uint32_t ms) {
    return SleepConditionVariableCS((PCONDITION_VARIABLE)c, (CRITICAL_SECTION *)m, ms) != 0;
}
int plat_cond_wait_rw(plat_cond_t *c, plat_rwlock_t *l, uint32_t ms) {
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)l, ms, 0) != 0;
}
void plat_cond_signal(plat_cond_t *c) { WakeConditionVariable((PCONDITION_VARIABLE)c); }
void plat_cond_broadcast(plat_cond_t *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }

/* ------------------------------------------------------------------ address waits */
int plat_wait32(volatile void *addr, uint32_t expected, uint32_t ms) {
    if (WaitOnAddress(addr, &expected, sizeof expected, ms)) return 1;
    return GetLastError() != ERROR_TIMEOUT;
}
void plat_wake32_one(volatile void *addr) { WakeByAddressSingle((void *)addr); }
void plat_wake32_all(volatile void *addr) { WakeByAddressAll((void *)addr); }

/* ------------------------------------------------------------------ semaphores and events */
plat_sema_t *plat_sema_create(uint32_t initial, uint32_t max) { return (plat_sema_t *)CreateSemaphoreA(NULL, (LONG)initial, (LONG)max, NULL); }
void plat_sema_destroy(plat_sema_t *s) { if (s) CloseHandle((HANDLE)s); }
int plat_sema_wait(plat_sema_t *s, uint32_t ms) { return WaitForSingleObject((HANDLE)s, ms) == WAIT_OBJECT_0; }
int plat_sema_post(plat_sema_t *s, uint32_t n) { return ReleaseSemaphore((HANDLE)s, (LONG)n, NULL) != 0; }
plat_event_t *plat_event_create(int manual_reset, int initial) { return (plat_event_t *)CreateEventA(NULL, manual_reset != 0, initial != 0, NULL); }
void plat_event_destroy(plat_event_t *e) { if (e) CloseHandle((HANDLE)e); }
void plat_event_set(plat_event_t *e) { SetEvent((HANDLE)e); }
void plat_event_reset(plat_event_t *e) { ResetEvent((HANDLE)e); }
int plat_event_wait(plat_event_t *e, uint32_t ms) { return WaitForSingleObject((HANDLE)e, ms) == WAIT_OBJECT_0; }

/* ------------------------------------------------------------------ threads */
typedef struct { plat_thread_fn fn; void *arg; } tstart_t;
static DWORD WINAPI thread_start(void *p) {
    tstart_t s = *(tstart_t *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
int plat_thread_create(plat_thread_t **out, plat_thread_fn fn, void *arg, size_t stack, unsigned flags) {
    if (out) *out = NULL;
    tstart_t *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn; s->arg = arg;
    HANDLE h = CreateThread(NULL, stack, thread_start, s, (flags & PLAT_THREAD_STACK_RESERVE) ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, NULL);
    if (!h) { free(s); return 0; }
    if (out) *out = (plat_thread_t *)h; else CloseHandle(h);
    return 1;
}
int plat_thread_wait(plat_thread_t *t, uint32_t ms) { return WaitForSingleObject((HANDLE)t, ms) == WAIT_OBJECT_0; }
void plat_thread_release(plat_thread_t *t) { if (t) CloseHandle((HANDLE)t); }
plat_thread_t *plat_thread_self(void) {
    HANDLE h = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) return NULL;
    return (plat_thread_t *)h;
}
void plat_thread_exit(void) { ExitThread(0); __builtin_unreachable(); }
void plat_thread_set_priority(plat_thread_t *t, int prio) { SetThreadPriority(t ? (HANDLE)t : GetCurrentThread(), prio); }
static uint64_t ft64(FILETIME a) { return ((uint64_t)a.dwHighDateTime << 32) | a.dwLowDateTime; }
/* CPU time from the cycles Windows counts at every switch. GetThreadTimes only looks who is running at each clock tick: threads
 * that work in short bursts between ticks hardly show (bug report, Core Ultra 9 185H: 5% for threads that were busy).
 * The rate of those cycles (the time stamp counter's) is measured once, over the time since the program started. */
static uint64_t cyc_t0; static int64_t cyc_q0;
__attribute__((constructor)) static void cyc_begin(void) { LARGE_INTEGER q; QueryPerformanceCounter(&q); cyc_q0 = q.QuadPart; cyc_t0 = __rdtsc(); }
static double cyc_100ns(void) {   /* 100 ns units per cycle */
    static double k; if (k > 0) return k;
    LARGE_INTEGER q, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q);
    if (q.QuadPart - cyc_q0 < f.QuadPart / 10) { Sleep(100); QueryPerformanceCounter(&q); }
    uint64_t t = __rdtsc() - cyc_t0; return k = (double)(q.QuadPart - cyc_q0) * 1e7 / (double)f.QuadPart / (double)(t ? t : 1);
}
uint64_t plat_thread_cpu_100ns(plat_thread_t *t) {
    ULONG64 cy = 0; if (t && QueryThreadCycleTime((HANDLE)t, &cy) && cy) return (uint64_t)((double)cy * cyc_100ns());
    FILETIME c, e, k, u;
    return t && GetThreadTimes((HANDLE)t, &c, &e, &k, &u) ? ft64(k) + ft64(u) : 0;
}
uint64_t plat_process_cpu_100ns(void) {
    ULONG64 cy = 0; if (QueryProcessCycleTime(GetCurrentProcess(), &cy) && cy) return (uint64_t)((double)cy * cyc_100ns());
    FILETIME c, e, k, u;
    return GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? ft64(k) + ft64(u) : 0;
}
void *plat_thread_native(plat_thread_t *t) { return (void *)t; }
unsigned long plat_thread_id(void) { return GetCurrentThreadId(); }
unsigned long plat_process_id(void) { return GetCurrentProcessId(); }
void plat_exit_now(int code) { ExitProcess((UINT)code); __builtin_unreachable(); }

/* ------------------------------------------------------------------ sleeping */
void plat_sleep_ms(uint32_t ms) { Sleep(ms); }
void plat_sleep_us(uint32_t us) {
    static __thread HANDLE tm; static __thread int tried;
    if (!tried++) tm = CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(us ? us : 1) * 10;
    if (tm && SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(tm, INFINITE); else SwitchToThread();
}
void plat_yield(void) { SwitchToThread(); }
void plat_timer_hires_begin(void) { timeBeginPeriod(1); }
void plat_timer_hires_end(void) { timeEndPeriod(1); }

/* ------------------------------------------------------------------ time */
static int64_t qpf;
int64_t plat_ticks(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
int64_t plat_ticks_freq(void) {
    if (!qpf) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); qpf = f.QuadPart; }
    return qpf;
}
double plat_seconds(void) { return (double)plat_ticks() / (double)plat_ticks_freq(); }
uint32_t plat_tick_ms32(void) { return GetTickCount(); }
uint64_t plat_tick_ms64(void) { return GetTickCount64(); }
uint64_t plat_filetime_now(void) { FILETIME ft; GetSystemTimeAsFileTime(&ft); return ft64(ft); }
void plat_local_time(plat_datetime_t *t) {
    SYSTEMTIME s; GetLocalTime(&s);
    t->year = s.wYear; t->month = s.wMonth; t->dow = s.wDayOfWeek; t->day = s.wDay;
    t->hour = s.wHour; t->minute = s.wMinute; t->second = s.wSecond; t->ms = s.wMilliseconds;
}

/* ------------------------------------------------------------------ virtual memory */
void *plat_mem_reserve(size_t size, unsigned flags) {
    return VirtualAlloc(NULL, size, MEM_RESERVE | ((flags & PLAT_MEM_WRITE_WATCH) ? MEM_WRITE_WATCH : 0), PAGE_NOACCESS);
}
int plat_mem_commit(void *addr, size_t size) { return VirtualAlloc(addr, size, MEM_COMMIT, PAGE_READWRITE) != NULL; }
int plat_mem_protect(void *addr, size_t size, int prot) {
    DWORD old, p = prot == PLAT_PROT_RW ? PAGE_READWRITE : prot == PLAT_PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
    return VirtualProtect(addr, size, p, &old) != 0;
}
size_t plat_page_size(void) { SYSTEM_INFO si; GetSystemInfo(&si); return si.dwPageSize; }

int plat_ww_collect(void *addr, size_t size, void **pages, size_t *count) {
    ULONG_PTR n = *count; ULONG gran;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, addr, size, pages, &n, &gran) != 0) { *count = 0; return 0; }
    *count = n;
    return 1;
}
void plat_ww_external_begin(void *addr, size_t size) { (void)addr; (void)size; }
void plat_ww_mark(void *addr, size_t size) {   /* one user-mode write per page (the kernel's writes are not counted) */
    if (!size) return;
    uintptr_t a0 = (uintptr_t)addr, end = a0 + size;
    for (uintptr_t a = a0 & ~(uintptr_t)(PLAT_WW_PAGE - 1); a < end; a += PLAT_WW_PAGE) {
        volatile uint8_t *b = (volatile uint8_t *)(a < a0 ? a0 : a); *b = *b;
    }
}

/* ------------------------------------------------------------------ faults */
static plat_fault_fn fault_fns[8];
static volatile LONG fault_n;
static plat_crash_fn crash_fn;
static void fault_fill(plat_fault_t *f, EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    memset(f, 0, sizeof *f);
    f->code = er->ExceptionCode; f->pc = er->ExceptionAddress; f->os = ep;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        f->kind = PLAT_FAULT_ACCESS;
        f->is_write = er->ExceptionInformation[0] == 1; f->is_exec = er->ExceptionInformation[0] == 8;
        f->addr = (void *)er->ExceptionInformation[1];
    } else f->kind = er->ExceptionCode == EXCEPTION_SINGLE_STEP ? PLAT_FAULT_STEP : PLAT_FAULT_OTHER;
}
static LONG WINAPI fault_veh(EXCEPTION_POINTERS *ep) {   /* newest handler first, like separate first-in-chain VEHs */
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    plat_fault_t f; fault_fill(&f, ep);
    if (f.kind == PLAT_FAULT_OTHER) return EXCEPTION_CONTINUE_SEARCH;
    for (LONG i = fault_n - 1; i >= 0; i--)
        if (fault_fns[i] && fault_fns[i](&f) == PLAT_FAULT_HANDLED) return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}
int plat_fault_install(plat_fault_fn fn) {
    static SRWLOCK lock = SRWLOCK_INIT; static PVOID veh;
    int ok = 0;
    AcquireSRWLockExclusive(&lock);
    if (fault_n < 8) {
        fault_fns[fault_n] = fn; InterlockedIncrement(&fault_n); ok = 1;
        if (!veh) veh = AddVectoredExceptionHandler(1, fault_veh);
    }
    ReleaseSRWLockExclusive(&lock);
    return ok;
}
void plat_fault_single_step(plat_fault_t *f) { ((EXCEPTION_POINTERS *)f->os)->ContextRecord->EFlags |= 0x100; }
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    plat_fault_t f; fault_fill(&f, ep);
    if (crash_fn) crash_fn(&f);
    return EXCEPTION_EXECUTE_HANDLER;
}
void plat_crash_install(plat_crash_fn fn) { crash_fn = fn; SetUnhandledExceptionFilter(crash_filter); }
uint64_t plat_pc_to_exe_addr(const void *pc) { return (uint64_t)((uintptr_t)pc - (uintptr_t)GetModuleHandleA(NULL)) + 0x140000000ULL; }

/* ------------------------------------------------------------------ files */
static int64_t ft_unix(FILETIME a) { return (int64_t)((ft64(a) - PLAT_FILETIME_UNIX_EPOCH) / 10000000ULL); }
int plat_stat(const char *path, plat_stat_t *st) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    if (st) {
        st->is_dir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; st->readonly = (a.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        st->size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow; st->mtime = ft_unix(a.ftLastWriteTime);
    }
    return 1;
}
int plat_mkdir(const char *path) {
    if (CreateDirectoryA(path, NULL)) return PLAT_MKDIR_OK;
    return GetLastError() == ERROR_ALREADY_EXISTS ? PLAT_MKDIR_EXISTS : PLAT_MKDIR_FAIL;
}
int plat_rmdir(const char *path) { return RemoveDirectoryA(path) != 0; }
int plat_remove(const char *path) { return DeleteFileA(path) != 0; }
int plat_rename(const char *from, const char *to) { return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }
int plat_fopen_busy(void) { return GetLastError() == ERROR_SHARING_VIOLATION; }
int plat_exe_path(char *buf, size_t cap) { return (int)GetModuleFileNameA(NULL, buf, (DWORD)cap); }

struct plat_dir { HANDLE h; WIN32_FIND_DATAA fd; int first; };
plat_dir_t *plat_dir_open(const char *dir, const char *pattern) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\%s", dir, pattern ? pattern : "*");
    plat_dir_t *d = malloc(sizeof *d);
    if (!d) return NULL;
    d->h = FindFirstFileA(pat, &d->fd);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    d->first = 1;
    return d;
}
int plat_dir_next(plat_dir_t *d, plat_dirent_t *e) {
    if (!d->first && !FindNextFileA(d->h, &d->fd)) return 0;
    d->first = 0;
    snprintf(e->name, sizeof e->name, "%s", d->fd.cFileName);
    e->is_dir = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; e->readonly = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    e->size = (uint64_t)d->fd.nFileSizeHigh << 32 | d->fd.nFileSizeLow; e->mtime = ft_unix(d->fd.ftLastWriteTime);
    return 1;
}
void plat_dir_close(plat_dir_t *d) { if (d) { FindClose(d->h); free(d); } }

/* ------------------------------------------------------------------ machine and text */
/* Keep the game on the fast cores (once, before the game's threads start). Windows 11 may run a process it takes for
 * background work slowly to save power, most of all on battery ("EcoQoS"), and ignore its 1 ms timer: ask for neither.
 * And stay off a laptop processor's low power cores (cpu_pick.h). The calls are looked up: older Windows lacks them.
 * MNR_CPU_SETUP=0 leaves everything to Windows. */
void plat_cpu_setup(char *msg, int cap) {
    snprintf(msg, (size_t)cap, "left to Windows");
    const char *e = getenv("MNR_CPU_SETUP"); if (e && *e == '0') return;
    HMODULE k = GetModuleHandleA("kernel32.dll");
    typedef BOOL (WINAPI *spi_t)(HANDLE, int, void *, DWORD);
    typedef BOOL (WINAPI *gsi_t)(void *, ULONG, ULONG *, HANDLE, ULONG);
    typedef BOOL (WINAPI *spd_t)(HANDLE, const ULONG *, ULONG);
    spi_t spi = (spi_t)(void *)GetProcAddress(k, "SetProcessInformation");
    gsi_t gsi = (gsi_t)(void *)GetProcAddress(k, "GetSystemCpuSetInformation");
    spd_t spd = (spd_t)(void *)GetProcAddress(k, "SetProcessDefaultCpuSets");
    struct { ULONG version, control, state; } pt = {1, 1 | 4, 0};   /* PROCESS_POWER_THROTTLING_STATE: execution speed and timer resolution, both off */
    int quick = spi && spi(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, sizeof pt);
    if (!quick) { pt.control = 1; quick = spi && spi(GetCurrentProcess(), 4, &pt, sizeof pt); }   /* (Windows 10 has no timer flag) */
    static cpu_pick_t c[256]; static uint8_t avoid[256]; ULONG keep[256], nk = 0; int n = 0, na = 0, eff[4] = {0};
    static union { uint64_t align; uint8_t b[32768]; } u; ULONG len = 0;
    if (gsi && gsi(u.b, sizeof u.b, &len, GetCurrentProcess(), 0))
        for (ULONG o = 0; o + 32 <= len && n < 256; ) {   /* SYSTEM_CPU_SET_INFORMATION */
            const uint8_t *r = u.b + o; uint32_t size, type; memcpy(&size, r, 4); memcpy(&type, r + 4, 4);
            if (size < 32) break;
            if (!type) { uint32_t id; memcpy(&id, r + 8, 4); c[n++] = (cpu_pick_t){id, r[18], r[16]}; eff[r[18] < 3 ? r[18] : 3]++; }
            o += size;
        }
    if (n) na = cpu_pick(c, n, avoid);
    if (na) {
        for (int i = 0; i < n; i++) if (!avoid[i]) keep[nk++] = c[i].id;
        if (!spd || !spd(GetCurrentProcess(), keep, nk)) na = 0;
    }
    SYSTEM_POWER_STATUS ps; int batt = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    int o = snprintf(msg, (size_t)cap, "%s cores by speed class", batt ? "on battery," : "plugged in,");
    for (int i = 0; i < 4; i++) if (eff[i] && o < cap) o += snprintf(msg + o, (size_t)(cap - o), " %d:%d", i, eff[i]);
    if (o < cap) snprintf(msg + o, (size_t)(cap - o), ", low power cores avoided: %d, power throttling %s", na, quick ? "off" : "left to Windows");
}
uint64_t plat_system_cpu_100ns(void) {
    FILETIME i, k, u; if (!GetSystemTimes(&i, &k, &u)) return 0;
#define FT(f) ((uint64_t)(f).dwHighDateTime << 32 | (f).dwLowDateTime)
    return FT(k) + FT(u) - FT(i);   /* (the kernel time includes the idle time) */
#undef FT
}
double plat_cpu_speed_pct(void) {   /* the performance counter Task Manager's "Speed" comes from; pdh.dll is loaded on the first call */
    typedef LONG (WINAPI *open_t)(LPCWSTR, DWORD_PTR, HANDLE *); typedef LONG (WINAPI *add_t)(HANDLE, LPCWSTR, DWORD_PTR, HANDLE *);
    typedef LONG (WINAPI *collect_t)(HANDLE); typedef struct { DWORD status; double v; } val_t;
    typedef LONG (WINAPI *get_t)(HANDLE, DWORD, DWORD *, val_t *);
    static int st; static HANDLE q, c; static collect_t collect; static get_t get;
    if (!st) {
        st = -1;
        HMODULE m = LoadLibraryExA("pdh.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); if (!m) return 0;
        open_t op = (open_t)(void *)GetProcAddress(m, "PdhOpenQueryW"); add_t add = (add_t)(void *)GetProcAddress(m, "PdhAddEnglishCounterW");
        collect = (collect_t)(void *)GetProcAddress(m, "PdhCollectQueryData"); get = (get_t)(void *)GetProcAddress(m, "PdhGetFormattedCounterValue");
        if (!op || !add || !collect || !get || op(NULL, 0, &q) || add(q, L"\\Processor Information(_Total)\\% Processor Performance", 0, &c)) return 0;
        st = 1; collect(q); return 0;
    }
    val_t v = {0};
    if (st < 0 || collect(q) || get(c, 0x200 | 0x8000 /* double, over 100 allowed */, NULL, &v) || v.status > 1) return 0;
    return v.v;
}
int plat_cpu_count(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }
uint64_t plat_mem_total(void) { MEMORYSTATUSEX ms = {sizeof ms}; return GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : 0; }
volatile long plat_ww_faults;   /* (never here: Windows tracks the writes itself) */
int plat_os_name(char *buf, size_t cap) {
    typedef LONG (WINAPI *ver_t)(OSVERSIONINFOW *); HMODULE nt = GetModuleHandleA("ntdll.dll");
    ver_t ver = nt ? (ver_t)(void *)GetProcAddress(nt, "RtlGetVersion") : NULL; OSVERSIONINFOW v = {sizeof v};
    if (!ver || ver(&v)) return 0;
    snprintf(buf, cap, "Windows %lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    return 1;
}
int plat_cpu_name(char *buf, size_t cap) {
    char tmp[256]; DWORD sz = sizeof tmp;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, NULL, tmp, &sz) != ERROR_SUCCESS || !cap) return 0;
    snprintf(buf, cap, "%s", tmp);
    return 1;
}
int plat_utf8_to_utf16(const char *s, uint16_t *out, int cap) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, (wchar_t *)out, cap); }
#endif
