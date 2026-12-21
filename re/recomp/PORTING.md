# Porting the host runtime to plat.h

`plat.h` is the OS layer (frozen). `plat_win.c` wraps exactly the Win32 calls the runtime made before; `plat_posix.c`
implements the same contract for Linux. `plat_sock.h` (header-only) covers the Winsock/BSD socket differences.
Each converted file includes `plat.h` (and `plat_sock.h` for sockets) and must compile for both
`--target windows` and `--target linux` with no `#ifdef _WIN32` except where this file says so.

## Rules
- **Timeouts** are `uint32_t` ms, `PLAT_INFINITE` = `INFINITE`. `wait_ms()` (host.c) keeps its µs->ms rounding; change its return type to `uint32_t`.
- **Results** are 1 = success/acquired/signalled, 0 = failure/timeout. `WaitForSingleObject(..) == WAIT_OBJECT_0` -> `plat_*_wait(..)`.
- **Recursive mutex**: `CRITICAL_SECTION` -> `plat_mutex_t` stays recursive (lwmutex, kernel mutex rely on it). Condition waits need it held exactly once.
- **Zero init**: `plat_rwlock_t` and `plat_cond_t` are valid when zero-filled (calloc'd / static), like SRWLOCK / CONDITION_VARIABLE. `plat_mutex_t` needs `plat_mutex_init`.
- **32-bit futex**: `plat_wait32` / `plat_wake32_*` take a pointer to a 32-bit word. Any variable passed to them that is `long` / `LONG` / `DWORD` must be retyped to `int32_t` / `uint32_t` (8-byte `long` on Linux). `WaitOnAddress(p, &cur, sizeof cur, ms)` -> `plat_wait32(p, (uint32_t)cur, ms)`.
- **`long` counters** (statistics, `volatile long n`) may stay `long`: atomics are type-generic. Keep `%ld`.
- **`LONG` over guest words**: `volatile LONG *w = (volatile LONG *)gp(a)` -> `volatile uint32_t *w = (volatile uint32_t *)gp(a)`; drop the `(LONG)` casts; use `PLAT_ATOMIC_CMPXCHG`.
- **GetTickCount wraps** (32-bit ms): `plat_tick_ms32()` keeps that; store in `uint32_t` and compare by unsigned difference (`now - last >= x`), never `now > end`.
- **QPC values** (`LARGE_INTEGER .QuadPart`, `LONGLONG`) -> `int64_t` from `plat_ticks()`; divide by `plat_ticks_freq()` (not 1e9 or a cached QPF of your own).
- **Win32 types**: `DWORD`->`uint32_t`, `LONG`->`int32_t`, `BOOL`->`int`, `ULONGLONG`/`DWORD64`->`uint64_t`, `LONGLONG`->`int64_t`, `HANDLE` -> the plat handle type.
- **Fault handlers** (`plat_fault_fn`) are signal handlers on Linux: only `plat_wait32`, `plat_wake32_*`, `PLAT_ATOMIC_*`, `plat_mem_protect`, `plat_fault_single_step`, `plat_ticks`, `plat_yield` inside them (the MNR_WATCH debug printf is tolerated).
- **Paths**: keep passing native paths; separators and case-insensitive lookup are a later step. Only replace `MAX_PATH` with `PLAT_PATH_MAX` and `'\\'` literals you touch with `PLAT_SEP` / `PLAT_SEP_STR` when trivially safe.

## Mapping
| Win32 / CRT | plat replacement | notes |
|---|---|---|
| `DWORD WINAPI fn(void *p)` | `static int fn(void *p)` | return value ignored |
| `CreateThread(NULL, sz, fn, arg, 0, NULL)` (handle unused/leaked) | `plat_thread_create(NULL, fn, arg, sz, 0)` | NULL out = detached |
| `CloseHandle(CreateThread(..))` | `plat_thread_create(NULL, ..)` | |
| `h = CreateThread(NULL, sz, fn, arg, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL)` | `plat_thread_create(&h, fn, arg, sz, PLAT_THREAD_STACK_RESERVE)` | `h` is `plat_thread_t *`; returns 1/0 |
| `WaitForSingleObject(thread, ms)` | `plat_thread_wait(t, ms)` | repeatable |
| `ExitThread(0)` | `plat_thread_exit()` | only on plat-created threads |
| `SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_X)` | `plat_thread_set_priority(NULL, PLAT_PRIO_X)` | |
| `DuplicateHandle(.., GetCurrentThread(), .., &h, ..)` (thread_register) | `h = plat_thread_self()` | `treg_t.h` -> `plat_thread_t *` |
| `GetThreadTimes` / `GetProcessTimes` (thr_cpu, proc_cpu) | `plat_thread_cpu_100ns(t)` / `plat_process_cpu_100ns()` | 100 ns units as before |
| `GetCurrentThreadId()` / `GetCurrentProcessId()` | `plat_thread_id()` / `plat_process_id()` | `%lu` |
| `ExitProcess(n)` | `plat_exit_now(n)` | |
| `SRWLOCK x = SRWLOCK_INIT` | `plat_rwlock_t x = PLAT_RWLOCK_INIT` | |
| `AcquireSRWLockExclusive` / `ReleaseSRWLockExclusive` | `plat_rwlock_lock` / `plat_rwlock_unlock` | |
| `AcquireSRWLockShared` / `ReleaseSRWLockShared` | `plat_rwlock_lock_shared` / `plat_rwlock_unlock_shared` | |
| `CRITICAL_SECTION` | `plat_mutex_t` | recursive |
| `InitializeCriticalSection` / `DeleteCriticalSection` | `plat_mutex_init` / `plat_mutex_destroy` | |
| `EnterCriticalSection` / `LeaveCriticalSection` | `plat_mutex_lock` / `plat_mutex_unlock` | |
| `TryEnterCriticalSection(m)` | `plat_mutex_trylock(m)` | 1 = acquired |
| `CONDITION_VARIABLE x = CONDITION_VARIABLE_INIT` | `plat_cond_t x = PLAT_COND_INIT` | |
| `InitializeConditionVariable` | `plat_cond_init` | |
| `SleepConditionVariableCS(cv, cs, ms)` | `plat_cond_wait(cv, m, ms)` | 1 woken, 0 timeout |
| `SleepConditionVariableSRW(cv, l, ms, 0)` | `plat_cond_wait_rw(cv, l, ms)` | exclusive only |
| `WakeConditionVariable` / `WakeAllConditionVariable` | `plat_cond_signal` / `plat_cond_broadcast` | |
| `WaitOnAddress(p, &v, 4, ms)` | `plat_wait32(p, v, ms)` | 32-bit word only |
| `WakeByAddressAll(p)` / `WakeByAddressSingle(p)` | `plat_wake32_all(p)` / `plat_wake32_one(p)` | |
| `CreateSemaphoreA(NULL, init, max, NULL)` | `plat_sema_create(init, max)` | `HANDLE h` -> `plat_sema_t *` |
| `WaitForSingleObject(sema, ms) == WAIT_OBJECT_0` | `plat_sema_wait(s, ms)` | ms 0 = trywait |
| `ReleaseSemaphore(h, n, NULL)` | `plat_sema_post(s, n)` | |
| `CreateEventA(NULL, manual, initial, NULL)` | `plat_event_create(manual, initial)` | `plat_event_t *` |
| `SetEvent` / `ResetEvent` / `WaitForSingleObject(ev, ms)` | `plat_event_set` / `plat_event_reset` / `plat_event_wait(e, ms)` | |
| `WaitForMultipleObjects(n, evs, TRUE, INFINITE)` | `for (i) plat_event_wait(evs[i], PLAT_INFINITE)` | wait-all on auto-reset events |
| `CreateWaitableTimerExW` + `SetWaitableTimer` + wait (host.c sys_timer_usleep) | `plat_sleep_us(us)` | the whole `else` block |
| `Sleep(ms)` | `plat_sleep_ms(ms)` | 0 = yield slice |
| `SwitchToThread()` | `plat_yield()` | |
| `timeBeginPeriod(1)` / `timeEndPeriod(1)` | `plat_timer_hires_begin()` / `plat_timer_hires_end()` | |
| `InterlockedIncrement(p)` / `InterlockedDecrement(p)` | `PLAT_ATOMIC_INC(p)` / `PLAT_ATOMIC_DEC(p)` | new value |
| `InterlockedAdd(p, v)` / `InterlockedAdd64(p, v)` | `PLAT_ATOMIC_ADD(p, v)` | new value |
| `InterlockedExchangeAdd(p, v)` | `PLAT_ATOMIC_FETCH_ADD(p, v)` | old value |
| `InterlockedExchange(p, v)` | `PLAT_ATOMIC_XCHG(p, v)` | old value |
| `InterlockedCompareExchange(p, x, c)` | `PLAT_ATOMIC_CMPXCHG(p, x, c)` | same order, old value |
| `MemoryBarrier()` | `PLAT_FENCE()` | |
| `QueryPerformanceCounter(&t); t.QuadPart` | `plat_ticks()` | `int64_t` |
| `QueryPerformanceFrequency(&f); f.QuadPart` | `plat_ticks_freq()` | |
| `(double)t.QuadPart / f.QuadPart` (perf_now, now_s) | `plat_seconds()` | |
| `GetTickCount()` | `plat_tick_ms32()` | wraps; `uint32_t` |
| `GetTickCount64()` | `plat_tick_ms64()` | |
| `GetSystemTimeAsFileTime(&ft)` + high/low combine | `plat_filetime_now()` | 1601 epoch kept; `PLAT_FILETIME_UNIX_EPOCH` = 116444736000000000 |
| `SYSTEMTIME st; GetLocalTime(&st); st.wYear ..` | `plat_datetime_t t; plat_local_time(&t); t.year ..` | wYear->year, wMonth->month, wDay->day, wHour->hour, wMinute->minute, wSecond->second, wMilliseconds->ms, wDayOfWeek->dow |
| `VirtualAlloc(NULL, n, MEM_RESERVE \| MEM_WRITE_WATCH, PAGE_NOACCESS)` | `plat_mem_reserve(n, PLAT_MEM_WRITE_WATCH)` | |
| `VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE)` | `plat_mem_commit(p, n)` | 1/0 |
| `VirtualProtect(p, n, PAGE_READONLY / PAGE_READWRITE / PAGE_NOACCESS, &old)` | `plat_mem_protect(p, n, PLAT_PROT_READ / _RW / _NONE)` | old value dropped |
| `GetSystemInfo` `.dwPageSize` / `.dwNumberOfProcessors` | `plat_page_size()` / `plat_cpu_count()` | |
| `GlobalMemoryStatusEx` `.ullTotalPhys` | `plat_mem_total()` | |
| `RegGetValueA(.. ProcessorNameString ..)` | `plat_cpu_name(buf, cap)` | buf untouched on failure |
| `GetWriteWatch(WRITE_WATCH_FLAG_RESET, p, n, hits, &count, &gran) != 0` | `!plat_ww_collect(p, n, hits, &count)` | `count` -> `size_t`; drop `gran` |
| `ww_touch(addr, n)` after fread into guest memory | `plat_ww_external_begin(gp(addr), n)` BEFORE the fread, `plat_ww_mark(gp(addr), done)` after | Linux protects watched pages: the kernel must not write into them unprepared |
| `AddVectoredExceptionHandler(1, h)` | `plat_fault_install(fn)` | `int fn(plat_fault_t *f)`; see below |
| `SetUnhandledExceptionFilter(crash_handler)` | `plat_crash_install(fn)` | `void fn(const plat_fault_t *f)` |
| `(pc - GetModuleHandleA(NULL)) + 0x140000000` | `plat_pc_to_exe_addr(pc)` | for addr2line |
| `CreateDirectoryA(p, NULL)` | `plat_mkdir(p)` | `PLAT_MKDIR_OK` / `_EXISTS` / `_FAIL`; replaces `GetLastError() == ERROR_ALREADY_EXISTS` |
| `RemoveDirectoryA` / `DeleteFileA` | `plat_rmdir` / `plat_remove` | 1/0 |
| `MoveFileExA(a, b, MOVEFILE_REPLACE_EXISTING)` | `plat_rename(a, b)` | |
| `GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES` | `plat_stat(p, NULL)` | |
| `attr & FILE_ATTRIBUTE_DIRECTORY` | `plat_stat(p, &st) && st.is_dir` | |
| `GetFileAttributesExA` + `WIN32_FILE_ATTRIBUTE_DATA` (fs_fill_stat) | `plat_stat_t` | `.size`, `.mtime` (Unix seconds: drop the FILETIME math) |
| `FindFirstFileA("dir\\pat")` / `FindNextFileA` / `FindClose` | `plat_dir_open(dir, "pat")` / `plat_dir_next(d, &e)` / `plat_dir_close` | open returns `plat_dir_t *` or NULL (no INVALID_HANDLE_VALUE); the first entry comes from the first `plat_dir_next` (drop `dir_first`) |
| `WIN32_FIND_DATAA fd` `.cFileName`, dir attr, `.nFileSizeLow` | `plat_dirent_t e` `.name`, `.is_dir`, `.size` | |
| `GetLastError() == ERROR_SHARING_VIOLATION` after fopen | `plat_fopen_busy()` | |
| `_fseeki64` / `_ftelli64` | `plat_fseek64` / `plat_ftell64` | |
| `GetModuleFileNameA(NULL, b, n)` | `plat_exe_path(b, n)` | |
| `MAX_PATH` | `PLAT_PATH_MAX` | 260 / 4096 |
| `_stricmp` / `_strnicmp` / `_strupr` / `strtok_s` | `plat_stricmp` / `plat_strnicmp` / `plat_strupr` / `plat_strtok_r` | |
| `MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)` | `plat_utf8_to_utf16(s, w, n)` | retype the `wchar_t`/`WCHAR` buffer to `uint16_t` (wchar_t is 4 bytes on Linux) |
| `<winsock2.h>` `<ws2tcpip.h>` | `#include "plat_sock.h"` | |
| `SOCKET` / `INVALID_SOCKET` / `SOCKET_ERROR` | `plat_sock_t` / `PLAT_SOCK_INVALID` / `PLAT_SOCK_ERROR` | |
| `WSAStartup` / `closesocket` / `ioctlsocket(s, FIONBIO, &nb)` | `plat_sock_init()` / `plat_sock_close(s)` / `plat_sock_nonblock(s, on)` | |
| `WSAGetLastError()` (+ `- 10000`), `WSAEWOULDBLOCK`, `WSAEINVAL` | `plat_sock_err_bsd()`: BSD numbers, 35 / 22; -1 unknown | pending non-blocking connect: 35 (Windows) or 36 (Linux) |
| `WSAIoctl(.. SIO_UDP_CONNRESET ..)` | `plat_sock_udp_noreset(s)` | |
| `select(0, ..)` | `select(maxfd + 1, ..)` | Windows ignores nfds, POSIX needs it |

## Faults
`watch_handler` (MNR_WATCH): `f->kind == PLAT_FAULT_ACCESS && f->is_write` and `f->addr` in the page -> `plat_mem_protect(page, 0x1000, PLAT_PROT_RW)`,
`plat_fault_single_step(f)`, return `PLAT_FAULT_HANDLED`; on `PLAT_FAULT_STEP` reprotect `PLAT_PROT_READ`, return `PLAT_FAULT_HANDLED`;
else `PLAT_FAULT_CONTINUE_SEARCH`. `crash_handler`: `f->code` (exception code / signal), `f->pc`, `plat_pc_to_exe_addr(f->pc)`,
and for `PLAT_FAULT_ACCESS` `f->addr` / `f->is_write`. Return nothing (the process ends after it).

## Not converted (wrap in `#ifdef _WIN32`, stub the `#else` minimally)
- Window, input, audio, D3D, GDI, XInput (`LoadLibraryA("xinput..")`), DirectInput, clipboard, console window (`GetConsoleWindow`, `GetForegroundWindow`, `GetAsyncKeyState`, `GetKeyState`): their own backends.
  Files present.c, input.c, audio.c, voice.c (waveIn, `GetPrivateProfile*`), rsx_d3d.c, rsx_hlsl*.c stay Windows-only (the GPU split: "GPU backends" below).
- Debug profilers and thread dumps: `SuspendThread` / `ResumeThread` / `GetThreadContext` / `RtlLookupFunctionEntry` / `RtlVirtualUnwind` / `GetModuleHandleExA` / `GetModuleFileNameA(module)` (host.c spu_sample_thread, profiler_thread, the thread stacks in dump_to_file and log_state). Use `plat_thread_native(t)` for the HANDLE inside the `#ifdef`.
- The fopen-failed `CreateFileA` probe (host.c cell_fs_open diagnostics).
- The async log (host.c `log_async_setup`, `log_pump`, `log_writer`, `log_drain`, `log_state`, `run_log_open`'s `CreateFileA`): Win32 pipes and handles, kept as is under `#ifdef _WIN32`. POSIX for now: `log_async_setup` = `setvbuf(stdout, NULL, _IOLBF, 0)`, `log_drain` = fflush both, `log_state` prints nothing; a pipe()/dup2() version is a later step.
- BCrypt AES in fwextract.c: replaced by a vendored AES in a later step.
- rsx_d3d.c's own VEH (`lazy_fault`, `VirtualQuery`) and Interlocked calls: D3D-only file.

## GPU backends (rsx_gpu.h)
`rsx_gpu.h` is the interface between the RSX front end (rsx.c, rsx_render.c, host.c, present*.c) and one GPU backend
per build: `rsx_d3d.c` (Direct3D 11, Windows) and `rsx_vk.c` (Vulkan, Linux, steps 4.3-4.5). Frozen with step 4.1.
- **Front end -> backend** (each backend defines these): `rsx_gpu_init(window)`, `draw`, `clear`, `blit`, `sync`,
  `flush_range`, `reload_range`, `lazy_service`, `present`, `read_display`. The header gives each one's thread and what
  must hold on return (e.g. `flush_range`: guest memory over the range holds the GPU's results; callable from any thread).
- **Common** (`rsx_gpu_common.c`, both targets, plat.h only): `rsx_use_gpu` / `rsx_gpu_select()` (GPU unless
  `MNR_RSX=sw`, both targets), every stats counter (`rsx_gpu_*`, read by rsx.c and
  host.c), `rsx_gpu_lazy_req`, `rsx_gpu_res_scaled`, and the occlusion reports `rsx_gpu_zpass_*` over the backend's
  query ops (`rsxc_zq_register`).
- **Services for backends** (`rsxc_*`): hashing; RSX surface formats and guest<->host pixel conversion (`rsxc_surf_read`
  / `rsxc_surf_write`: swizzle, byte order, Z24S8, R5G6B5, res-scale resampling); render-target decode
  (`rsxc_targets`); blend/depth/stencil/raster decode (`rsxc_state`, raw RSX enums: the backend maps them); primitive
  expansion to lists (`rsxc_to_list`); the fragment-program decode cache; vertex staging layout and the shaders'
  constant-buffer layouts (`rsx_gpu_draw_cb_t`, `rsx_gpu_fpd_cb_t`); the texture-cache sample hash; the shader cache
  (slots keyed by RSX program + state, emitter-neutral), its background compile queue and the shader list
  (shadercache/programs.bin), plugged with `rsxc_sh_backend_t` (emitter + disk cache + object creation).
- **Stays in the backend**: device, swap chain, the surface cache itself (surf_t with its API objects, find/get,
  write-back ordering, the lazy write-back page protection and fault handler), texture/cube/3D caches, vertex/index
  rings, state objects, presentation and overlays (text entry, HUD), GPU timing, debug dumps.
- On Linux `rsx_gpu_common.c` has weak no-op versions of the backend entry points; rsx_vk.c's definitions replace
  them. Env switches keep their `MNR_D3D_*` names (shared by both backends).
- **Vulkan** (`rsx_vk.c` the RSX side, `rsx_vk_dev.c` device/memory/submission/rings/SPIR-V/swap chain, `rsx_vk.h`):
  present_sdl.c picks `PRESENT_SDL_VULKAN` when `rsx_gpu_select()` says GPU, creates the window with
  `SDL_WINDOW_VULKAN` and calls `rsx_gpu_init(window)` on the RSX thread at the first flip (software renderer if that
  fails). Vulkan 1.3 (or 1.2 + dynamic rendering + extended dynamic state) with VK_KHR_push_descriptor. Every image
  stays in `VK_IMAGE_LAYOUT_GENERAL`; one global barrier separates a pass or transfer that wrote from what follows.
  Lazy write-back (as D3D, `MNR_D3D_LAZY=0` off) with a signal-safe fault handler: other threads post the page and
  sleep on a futex until the RSX thread wrote the surface back. The RSX thread can't wait for itself, so before it
  reads or writes guest memory (texture / surface loads, vertex data, the display buffer, write-backs, the CPU side of
  blits and transfers) it writes back the protected surfaces on those pages (`lazy_touch`, the page-granular
  equivalent of rsx_d3d.c writing back in its handler); a fault it still takes only unprotects (the access sees memory
  as it was) and writes the surface back at its next draw/clear/blit/sync, logged as "[vk] the RSX thread read a
  protected surface page" (`MNR_LAZY_LOG=1`: with the call stack, for addr2line; `MNR_VK_NO_PRETOUCH=1`: no pre-touch,
  debug). Before it, a boot + race faulted ~900 times (texture uploads sharing a page with a protected target, each
  re-uploaded every frame because the fix-up's write-back bumped the page; surface loads; write-backs of a neighbour).
  Still uncovered: index-buffer reads in rsx_render.c's `rsx_draw_index_array` (before the backend sees the draw; seen
  once in a race, reading bytes next to a surface, so correct). Pipelines: a new one is first created from the
  pipeline cache alone (`VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`, needs 1.3's
  pipelineCreationCacheControl; without it pipelines are created in the draw as before); one the driver would have to
  compile is created on a worker thread (3, or 2 under 8 CPUs), each with its own VkPipelineCache merged into the main
  one every 5 s (NVIDIA holds a cache's lock for a whole compile), with the shader queue's policy meanwhile (main-scene
  draws skipped and counted in [perf]'s "draws skipped while compiling", other targets wait, taking the job over if
  it is still queued). `MNR_VK_SYNC_PIPELINES=1` or `MNR_D3D_SYNC_SHADERS=1`: created in the draw. The colour-grading
  LUT the game draws into a 32x1024 target is copied into its 3D texture on the GPU (image copies + a swizzled view, no
  shader; `MNR_D3D_LUT_CPU=1` off, `MNR_VK_LUT_CHECK=1` compares every 60th copy with the CPU path: bit-identical).
  `MNR_VK_DEVICE`, `MNR_VK_VALIDATE=1`,
  `MNR_VK_STATS=1` (per 300 frames: GPU time, waits, write-backs, and GPU time per render pass / upload / write-back
  copy, measured with bottom-of-pipe timestamps). Depth surfaces are read back by a compute shader packing Z24S8 / Z16
  into words (`MNR_VK_DEPTH_COPY=1`: aspect copies, 1.5 ms of GPU time for a 256x256 D24S8 on an RTX 4090). Mailbox
  presentation when available (`MNR_VK_FIFO=1`: FIFO, which blocked the RSX thread ~18 ms a frame on KDE Wayland).
  Presentation (`rsx_vk_present.c`): the displayed surface is drawn into a composition image the size of the swap
  chain (16:9 letterbox; `MNR_FXAA=1` uses rsx_d3d.c's FXAA shader ported to GLSL), the text-entry panel
  (`osk_overlay`) and the HUD (push-to-talk, microphone, volume, friend notices) are drawn on the CPU with
  `overlay_text.c` (rsx_d3d.c's layout, colours and sizes) and alpha-blended over it, and the result is blitted onto the
  swap chain image. `MNR_BBSHOT=<flip>,..` saves the composed picture (`bb_<flip>.bmp`; headless: composed at the
  picture's size for those flips only); debug `MNR_VK_OSK_TEST=<text>` / `MNR_VK_HUD_TEST=1` show the overlays with
  sample contents. `MNR_RESOLUTION=<h>` / `MNR_RES_SCALE=<f>` as in D3D: the main scene's 1280x720 / 2560x720 targets
  are larger images, viewports/scissors/clears scaled, `wps` for programs reading WPOS, CPU loads stretched (colour:
  GPU blit with linear filtering, depth: nearest), write-backs resampled by `rsxc_surf_write`.
  Below 720 (`MNR_RESOLUTION=360`/`540`, the launcher's Very low and Low presets) they are smaller the same way.
  `MNR_GAME_AA=0` keeps the 2560x720 (2x AA) targets only 1280 wide times the scale (`rsxc_target_size`), so the
  game's own AA filter reads each pixel twice: half the main scene's pixels, for slow graphics chips.
  Caches: `shadercache/<hash>.spv`,
  `shadercache/vk_pipelines.bin` (relative to the working directory, like programs.bin and the D3D .cso files).

## plat_posix.c notes (implementer)
- `plat_cond_t` is a futex sequence: wait = read seq, unlock, `futex_wait(&seq, v, timeout)`, relock; signal/broadcast = seq++, wake 1 / all. Works for both `plat_mutex_t` and `plat_rwlock_t` waits.
- Threads: refcounted handle {pthread_t, done flag (futex), jmp_buf}; the start trampoline `setjmp`s and `plat_thread_exit` `longjmp`s back (no unwind tables needed); always `pthread_detach`; `plat_thread_wait` waits on the done flag. Stack = `max(stack, PLAT_STACK_DEFAULT)`.
- Timeouts: CLOCK_MONOTONIC. `plat_tick_ms32` = (uint32_t) of the ms clock.
- Write watch: watched committed pages are made read-only by `plat_ww_collect` after reporting; a write fault inside the reservation marks the page dirty and unprotects it (handled before user `plat_fault_fn`s); `plat_mem_commit` / `plat_mem_protect(RW)` mark pages dirty; ranges between `plat_ww_external_begin` and `plat_ww_mark` are not re-protected.
- Write watch version 2 (default where the kernel has it, Linux 6.7+; `MNR_WW_MPROTECT=1` forces the above): the reservation is registered with a userfaultfd in async write-protect mode and `plat_ww_collect` asks `PAGEMAP_SCAN` (with `PM_SCAN_WP_MATCHING`) for the pages written since, which re-protects them; writes never signal. Hardware protection is only the user's; `plat_mem_protect(RW)` no longer marks pages dirty (commit still does). Version 1 cost the opening race ~4000 write faults + ~1000 mprotects per frame, about half the main thread's time (25 fps instead of 30); Wine tracks the Windows build's write watches the same way as version 2.
- Faults: one SIGSEGV/SIGBUS + SIGTRAP sigaction (SA_SIGINFO | SA_ONSTACK, sigaltstack per thread), handlers newest first, `is_write` from the x86 error code (`uc_mcontext.gregs[REG_ERR] & 2`); single step sets `EFL` TF (0x100). Unhandled -> crash fn, then restore default and re-raise.
