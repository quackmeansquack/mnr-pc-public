#ifndef _WIN32
/* The Linux game window (Windows: present.c). SDL3.
 *
 * Threads. SDL wants the window and the event pump on one thread, and SDL_Renderer must be used from the thread that
 * created it, so a dedicated WINDOW THREAD (started by the first rsx_present, like present.c's window_thread) does
 * SDL_Init, creates the window, pumps every SDL event of the process (keyboard, window, and the gamepad events other
 * modules init through SDL_InitSubSystem: see present_sdl_event_hook), uploads frames and presents them. The RSX
 * command processor thread (gcm_thread -> rsx_present) only converts the display buffer into a host buffer and hands it
 * over, so it waits for nothing but a short lock.
 *
 * Frame hand-off: three host buffers (write / ready / busy), indices swapped under a lock. gcm converts into its own
 * buffer, then makes it "ready" (replacing a ready frame the window thread never took: newest wins) and wakes the
 * window thread with an SDL user event. The window thread takes "ready" as "busy", uploads it to the streaming texture
 * and presents; nobody else touches a buffer it does not own, so no copy happens under the lock.
 *
 * Modes (present_sdl_mode, chosen at the first flip from rsx_gpu_select): SW draws the software renderer's frames with
 * SDL_Renderer. VULKAN creates the window with SDL_WINDOW_VULKAN and draws nothing here: rsx_gpu_init (rsx_vk.c, on the
 * RSX thread at the first flip) makes its surface on the window and rsx_gpu_present presents; if init fails, SW. The renderer must not exist on a Vulkan window, hence the mode decides the
 * creation flags up front.
 *
 * MNR_HEADLESS=1: no window (as present.c); MNR_FULLSCREEN=1: start borderless fullscreen; MNR_RESOLUTION=<h>: open at
 * h x (h*16/9) when it fits the display; MNR_NO_FPS: no fps in the title; MNR_NO_VSYNC=1: present without vsync;
 * MNR_SHOT / MNR_SHOT_EVERY / the pad script's "shot": shot_<flip>.bmp as on Windows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "runtime.h"
#include "plat.h"
#include "host.h"
#include "audio.h"
#include "voice.h"
#include "rsx.h"
#include "imgenc.h"
#include "present.h"
#include "rsx_gpu.h"

#define WM_KEYDOWN_ 0x0100   /* the Win32 values host.c's osk_key takes (its contract with the input backends) */
#define WM_CHAR_    0x0102
#define PRESENT_AR_W 16      /* the picture is stretched to 16:9 and letterboxed in the window (the console's TV output) */
#define PRESENT_AR_H 9


void *rsx_window;                       /* the SDL_Window *, published once created */
int present_sdl_mode = PRESENT_SDL_SW;
void (*present_sdl_event_hook)(void *sdl_event);

/* Provided by audio_sdl.c / the voice backend on Linux; these weak no-ops keep the link whole until they land. */
__attribute__((weak)) void audio_volume_step(int dir) { (void)dir; }
__attribute__((weak)) void voice_mic_cycle(void) {}

/* ---------------------------------------------------------------------------------------------- shared state */
static plat_rwlock_t lk = PLAT_RWLOCK_INIT;      /* frame indices, title, capture request */
static volatile int win_state;                   /* 0 not started, 1 starting, 2 up, -1 failed */
static volatile int has_focus;
static volatile int wake_pending;
static uint32_t wake_type;                       /* SDL user event: a frame / title / capture is waiting */

typedef struct { uint32_t *px; uint32_t w, h, cap; } fbuf_t;
static fbuf_t fb[3];
static int i_write = 0, i_ready = -1, i_busy = -1;

static char title_pending[96]; static int title_dirty;
static char capture_path[512]; static volatile int capture_req, capture_done;

static void wake_window(void) {
    if (win_state != 2) return;
    if (PLAT_ATOMIC_XCHG(&wake_pending, 1)) return;   /* one wake event in the queue is enough */
    SDL_Event e; SDL_zero(e); e.type = wake_type;
    SDL_PushEvent(&e);
}

/* ---------------------------------------------------------------------------------------------- keys */
/* SDL keycode -> the Win32 virtual-key code the input backends and osk_key use (layout-aware like VK: by keycode). */
static unsigned vk_of(SDL_Keycode k) {
    if (k >= 'a' && k <= 'z') return (unsigned)(k - 'a' + 'A');
    if (k >= '0' && k <= '9') return (unsigned)k;
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70u + (unsigned)(k - SDLK_F1);
    switch (k) {
    case SDLK_BACKSPACE: return 0x08; case SDLK_TAB: return 0x09;
    case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_ESCAPE: return 0x1B; case SDLK_SPACE: return 0x20;
    case SDLK_PAGEUP: return 0x21; case SDLK_PAGEDOWN: return 0x22; case SDLK_END: return 0x23; case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25; case SDLK_UP: return 0x26; case SDLK_RIGHT: return 0x27; case SDLK_DOWN: return 0x28;
    case SDLK_INSERT: return 0x2D; case SDLK_DELETE: return 0x2E;
    case SDLK_KP_PLUS: return 0x6B; case SDLK_KP_MINUS: return 0x6D;   /* VK_ADD / VK_SUBTRACT */
    case SDLK_EQUALS: case SDLK_PLUS: return 0xBB;                      /* VK_OEM_PLUS ('=' / '+' key) */
    case SDLK_MINUS: return 0xBD;                                       /* VK_OEM_MINUS */
    case SDLK_COMMA: return 0xBC; case SDLK_PERIOD: return 0xBE;
    }
    return 0;
}

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex; static uint32_t tex_w, tex_h;
static int redraw;

static void toggle_fullscreen(void) {
    /* borderless desktop fullscreen: no fullscreen mode set, so SDL uses the desktop's (and the picture is scaled by us) */
    bool full = (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(win, !full);
    redraw = 1;
}

static void key_down(const SDL_KeyboardEvent *k) {
    unsigned vk = vk_of(k->key);
    int first = !k->repeat;
    int alt = (k->mod & SDL_KMOD_ALT) != 0, ctrl = (k->mod & SDL_KMOD_CTRL) != 0;
    if (vk == 0x0D && alt) { if (first) toggle_fullscreen(); return; }    /* Alt+Enter (WM_SYSKEYDOWN on Windows; never reaches the text entry) */
    if (vk == 0x78 && first) { mnr_request_dump(); }                      /* F9: thread dump to logs/ */
    if (vk == 0x7A && first) { toggle_fullscreen(); return; }             /* F11 */
    if (osk_key(WM_KEYDOWN_, vk)) {                                       /* the text entry (host.c) */
        /* WM_CHAR equivalents for the keys that make no text: Backspace (Ctrl+Backspace: a word, 0x7F) */
        if (vk == 0x08) osk_key(WM_CHAR_, ctrl ? 0x7Fu : 8u);
        return;
    }
    if (vk == 0xBD || vk == 0x6D) { audio_volume_step(-1); return; }      /* - and = (or the keypad's - and +): overall volume */
    if (vk == 0xBB || vk == 0x6B) { audio_volume_step(1); return; }
    if (vk == 0x77 && first) { voice_mic_cycle(); return; }               /* F8: next microphone */
}

static void text_input(const char *utf8) {
    uint16_t u[256];
    int n = plat_utf8_to_utf16(utf8, u, 256);
    for (int i = 0; i + 1 < n; i++) osk_key(WM_CHAR_, u[i]);   /* the NUL is the last unit */
}

/* text entry active (host.c): SDL_StartTextInput so the compositor/IME delivers characters */
static void sync_text_input(void) {
    int want = osk_active();
    if (want == (SDL_TextInputActive(win) ? 1 : 0)) return;
    if (want) SDL_StartTextInput(win); else SDL_StopTextInput(win);
}

/* ---------------------------------------------------------------------------------------------- drawing */
static void write_png_file(const char *path, SDL_Surface *s) {
    SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    if (!c) return;
    uint8_t *rgba = malloc((size_t)c->w * c->h * 4);
    if (rgba) {
        for (int y = 0; y < c->h; y++) memcpy(rgba + (size_t)y * c->w * 4, (uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
        for (size_t i = 3; i < (size_t)c->w * c->h * 4; i += 4) rgba[i] = 255;   /* a back buffer's alpha is not meaningful */
        size_t n; uint8_t *png = png_encode(rgba, (uint32_t)c->w, (uint32_t)c->h, 4, &n);
        if (png) { FILE *f = fopen(path, "wb"); if (f) { fwrite(png, 1, n, f); fclose(f); } free(png); }
        free(rgba);
    }
    SDL_DestroySurface(c);
}

static void draw(void) {
    int ow = 0, oh = 0;
    SDL_GetCurrentRenderOutputSize(ren, &ow, &oh);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (tex && ow > 0 && oh > 0) {   /* 16:9 inside the window, centred */
        float w = (float)ow, h = w * PRESENT_AR_H / PRESENT_AR_W;
        if (h > oh) { h = (float)oh; w = h * PRESENT_AR_W / PRESENT_AR_H; }
        SDL_FRect dst = {((float)ow - w) / 2, ((float)oh - h) / 2, w, h};
        SDL_RenderTexture(ren, tex, NULL, &dst);
    }
    if (capture_req) {   /* before the present: the back buffer's contents are undefined after it */
        SDL_Surface *s = SDL_RenderReadPixels(ren, NULL);
        if (s) { write_png_file(capture_path, s); SDL_DestroySurface(s); }
        capture_req = 0; PLAT_ATOMIC_STORE(&capture_done, s ? 1 : -1);
    }
    SDL_RenderPresent(ren);
}

static void take_frame(void) {   /* window thread: upload the newest ready frame, if any */
    int b;
    plat_rwlock_lock(&lk);
    b = i_ready; if (b >= 0) { i_busy = b; i_ready = -1; }
    plat_rwlock_unlock(&lk);
    if (b < 0) return;
    fbuf_t *f = &fb[b];
    if (!tex || tex_w != f->w || tex_h != f->h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, (int)f->w, (int)f->h);
        if (tex) SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
        tex_w = f->w; tex_h = f->h;
    }
    if (tex) SDL_UpdateTexture(tex, NULL, f->px, (int)(f->w * 4));
    plat_rwlock_lock(&lk); i_busy = -1; plat_rwlock_unlock(&lk);
    redraw = 1;
}

/* ---------------------------------------------------------------------------------------------- window thread */
static void handle_event(SDL_Event *e) {
    if (present_sdl_event_hook) present_sdl_event_hook(e);
    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
#ifdef MNR_PGO_GEN   /* build.py --pgo-gen: the profile goes to re/mnr.profraw (plat_exit_now skips the runtime's own write) */
        { extern void __llvm_profile_set_filename(const char *); extern int __llvm_profile_write_file(void);
          __llvm_profile_set_filename("mnr.profraw"); __llvm_profile_write_file(); }
#endif
        pad_rumble_stop_all();
        plat_exit_now(0);
    case SDL_EVENT_KEY_DOWN: key_down(&e->key); break;
    case SDL_EVENT_TEXT_INPUT: if (osk_active()) text_input(e->text.text); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: has_focus = 1; break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: has_focus = 0; break;
    case SDL_EVENT_WINDOW_EXPOSED: case SDL_EVENT_WINDOW_RESIZED: case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESTORED: case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        redraw = 1; break;
    default:
        if (wake_type && e->type == wake_type) PLAT_ATOMIC_STORE(&wake_pending, 0);
        break;
    }
}

static int make_renderer(void) {
    ren = SDL_CreateRenderer(win, NULL);
    if (!ren) { printf("[present] SDL_CreateRenderer failed: %s: running without a window\n", SDL_GetError()); fflush(stdout); return 0; }
    const char *nv = getenv("MNR_NO_VSYNC");   /* rsx.c paces the flips itself; vsync only keeps the picture tear-free */
    SDL_SetRenderVSync(ren, nv && *nv == '1' ? 0 : 1);
    return 1;
}

static int window_thread(void *p) {
    int headless = p != NULL;
    int vulkan = present_sdl_mode == PRESENT_SDL_VULKAN;
    SDL_SetAppMetadata("ModNation Racers", NULL, "mnr-pc");
#ifdef __APPLE__
    if (vulkan) {   /* SDL loads Vulkan itself for the window's surface: the MoltenVK next to the game, which the game links */
        char exe[PLAT_PATH_MAX]; int n = plat_exe_path(exe, sizeof exe);
        char *slash = n > 0 ? strrchr(exe, '/') : NULL;
        if (slash && (size_t)(slash - exe) + 20 < sizeof exe) { strcpy(slash + 1, "libMoltenVK.dylib"); SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, exe); }
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        printf("[present] SDL_Init failed: %s: running without a window\n", SDL_GetError()); fflush(stdout);
        PLAT_ATOMIC_STORE(&win_state, -1); return 0;
    }
    wake_type = SDL_RegisterEvents(1);
#ifdef __APPLE__
    /* Controllers: SDL's subsystems must start on the main thread. On macOS the system's controller connect and
     * disconnect notifications belong to the thread that started them; started from the game thread (input_sdl.c asks
     * whenever it first reads a pad), plugging or unplugging a Bluetooth controller crashed the game. input_sdl.c's own
     * SDL_InitSubSystem then only counts a reference (it waits for this window first). */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) printf("[input] SDL gamepad init failed: %s\n", SDL_GetError());
#endif
    SDL_DisableScreenSaver();
    int w = 1280, h = 720;
    {   /* MNR_RESOLUTION: open at that size when it fits the display (fullscreen uses the display's own) */
        const char *e = getenv("MNR_RESOLUTION"); int rh = e ? atoi(e) : 0;
        SDL_Rect r;
        int have = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &r);
        if (rh > 720 && have && rh * 16 / 9 <= r.w && rh <= r.h - 80) { w = rh * 16 / 9; h = rh; }
        float ar = rsxc_aspect();   /* MNR_ASPECT: the wider shape, narrowed to fit the display */
        if (ar > 16.0f / 9.0f) {
            w = (int)(h * ar + 0.5f);
            if (have && w > r.w - 40) { w = r.w - 40; h = (int)(w / ar + 0.5f); }
        } else if (ar < 16.0f / 9.0f) {
            h = (int)(w / ar + 0.5f);
            if (have && h > r.h - 80) { h = r.h - 80; w = (int)(h * ar + 0.5f); }
        }
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (vulkan) flags |= SDL_WINDOW_VULKAN;
    if (headless) flags |= SDL_WINDOW_HIDDEN;
    win = SDL_CreateWindow("ModNation Racers", w, h, flags);
    if (!win) {
        printf("[present] SDL_CreateWindow failed: %s: running without a window\n", SDL_GetError()); fflush(stdout);
        PLAT_ATOMIC_STORE(&win_state, -1); return 0;
    }
    if (!vulkan && !make_renderer()) { SDL_DestroyWindow(win); win = NULL; PLAT_ATOMIC_STORE(&win_state, -1); return 0; }
    has_focus = (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;
    printf("[present] SDL %d.%d.%d, video driver %s, %s%s\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION,
           SDL_GetCurrentVideoDriver(), vulkan ? "vulkan window" : "renderer ", ren ? SDL_GetRendererName(ren) : ""); fflush(stdout);
    if (!headless) { const char *e = getenv("MNR_FULLSCREEN"); if (e && atoi(e)) SDL_SetWindowFullscreen(win, true); }
    rsx_window = win;
    PLAT_ATOMIC_STORE(&win_state, 2);
    for (;;) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 5)) { do handle_event(&e); while (SDL_PollEvent(&e)); }
        sync_text_input();
        {   char t[96]; int d;
            plat_rwlock_lock(&lk); d = title_dirty; if (d) { memcpy(t, title_pending, sizeof t); title_dirty = 0; } plat_rwlock_unlock(&lk);
            if (d) SDL_SetWindowTitle(win, t);
        }
        if (!ren && !headless && present_sdl_mode == PRESENT_SDL_SW && !make_renderer()) headless = 1;   /* (the Vulkan backend failed to start) */
        if (ren) {
            take_frame();
            if ((redraw || capture_req) && !(SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED)) { redraw = 0; draw(); }
        }
    }
    return 0;
}

#ifdef __APPLE__
/* macOS (Cocoa) accepts windows and event pumping only on the process's main thread: rsx_present asks for the window,
 * and the main thread (host.c main, which otherwise just waits for the guest's main thread) runs window_thread itself */
static volatile int main_req;   /* 0: none yet; 1: windowed; 2: headless */
int present_sdl_main_thread(plat_thread_t *guest) {
    for (;;) {
        int r = PLAT_ATOMIC_LOAD(&main_req);
        if (r) return window_thread(r == 2 ? (void *)1 : NULL);
        if (plat_thread_wait(guest, 10)) return 0;
    }
}
#endif

/* ---------------------------------------------------------------------------------------------- API */
void *present_sdl_window(void) { return PLAT_ATOMIC_LOAD(&win_state) == 2 ? win : NULL; }
void *present_sdl_wait_window(uint32_t ms) {
    for (uint32_t t = 0; t <= ms; t += 5) {
        int s = PLAT_ATOMIC_LOAD(&win_state);
        if (s == 2) return win;
        if (s < 0) return NULL;
        plat_sleep_ms(5);
    }
    return NULL;
}
int present_sdl_has_focus(void) { return has_focus; }
int present_sdl_ctrl_down(void) { return (SDL_GetModState() & SDL_KMOD_CTRL) != 0; }
int present_sdl_clipboard_utf16(uint16_t *out, int cap) {
    char *t = SDL_GetClipboardText();
    int n = 0;
    if (t && *t) n = plat_utf8_to_utf16(t, out, cap);
    SDL_free(t);
    return n;
}
int present_sdl_capture_window(const char *png_path, uint32_t timeout_ms) {
    if (!present_sdl_window() || !ren) return 0;
    plat_rwlock_lock(&lk);
    snprintf(capture_path, sizeof capture_path, "%s", png_path);
    PLAT_ATOMIC_STORE(&capture_done, 0); capture_req = 1;
    plat_rwlock_unlock(&lk);
    wake_window();
    for (uint32_t t = 0; t <= timeout_ms && !PLAT_ATOMIC_LOAD(&capture_done); t += 5) plat_sleep_ms(5);
    return PLAT_ATOMIC_LOAD(&capture_done) == 1;
}

/* ---------------------------------------------------------------------------------------------- rsx_present */
static void save_bmp(const char *path, const fbuf_t *f) {
    FILE *o = fopen(path, "wb");
    if (!o) return;
    uint32_t sz = f->w * f->h * 4, off = 14 + 40;
    uint8_t hd[54] = {'B', 'M'};
    uint32_t tot = off + sz, hs = 40, pl = 1 | (32u << 16), w = f->w, nh = (uint32_t)-(int32_t)f->h;   /* top-down */
    memcpy(hd + 2, &tot, 4); memcpy(hd + 10, &off, 4); memcpy(hd + 14, &hs, 4);
    memcpy(hd + 18, &w, 4); memcpy(hd + 22, &nh, 4); memcpy(hd + 26, &pl, 4); memcpy(hd + 34, &sz, 4);
    fwrite(hd, 1, sizeof hd, o); fwrite(f->px, 1, sz, o);
    fclose(o);
}

static int want_shot(long n) {
    const char *e = getenv("MNR_SHOT");
    for (; e && *e; ) {
        char *end; long v = strtol(e, &end, 10);
        if (end == e) break;
        if (v == n) return 1;
        e = *end == ',' ? end + 1 : end;
    }
    return 0;
}

void rsx_present(uint32_t buffer) {
    static int headless = -1;
    if (headless < 0) {
        const char *e = getenv("MNR_HEADLESS");
        headless = e && *e == '1';
        if (rsx_gpu_select() == 1) present_sdl_mode = PRESENT_SDL_VULKAN;   /* (rsx_use_gpu: Vulkan unless MNR_RSX=sw) */
        if (!headless || present_sdl_mode == PRESENT_SDL_VULKAN) {   /* (a Vulkan backend presents into a hidden window when headless) */
            win_state = 1;
#ifdef __APPLE__
            PLAT_ATOMIC_STORE(&main_req, headless ? 2 : 1);
#else
            if (!plat_thread_create(NULL, window_thread, (void *)(intptr_t)headless, 1 << 20, 0)) win_state = -1;
#endif
        }
        if (present_sdl_mode == PRESENT_SDL_VULKAN && rsx_gpu_init(present_sdl_wait_window(5000)) != 0) {   /* on this (the RSX) thread */
            printf("[present] Vulkan could not start: using the software renderer\n"); fflush(stdout);
            rsx_use_gpu = 0; present_sdl_mode = PRESENT_SDL_SW;
        }
    }
    long n = rsx_flips;
    {   /* FPS counter in the window title, refreshed twice a second (MNR_NO_FPS=1 turns it off); the window thread applies it */
        static int off = -1; static double t0; static long n0;
        if (off < 0) { off = getenv("MNR_NO_FPS") != NULL; t0 = plat_seconds(); n0 = n; }
        double now = plat_seconds(), dt = now - t0;
        if (!off && win_state == 2 && dt >= 0.5) {
            double fps = (n - n0) / dt;
            plat_rwlock_lock(&lk);
            snprintf(title_pending, sizeof title_pending, "ModNation Racers - %.1f fps (%.1f ms)", fps, fps > 0 ? 1000.0 / fps : 0.0);
            title_dirty = 1;
            plat_rwlock_unlock(&lk);
            wake_window();
            t0 = now; n0 = n;
        }
    }
    int shot = want_shot(n);
    {   static int k;   /* MNR_PAD_SCRIPT "shot" steps */
        if (pad_script_shot) { pad_script_shot = 0; shot = 2 + k++; } }
    {   /* MNR_SHOT_EVERY=<k>: every k-th frame once drawing is on (with MNR_RSX_DRAW_HEAVY) */
        const char *e = getenv("MNR_SHOT_EVERY");
        if (e && rsx_heavy_started == 1 && rsx_heavy_flip && n > rsx_heavy_flip + 1 && (n - rsx_heavy_flip) % atol(e) == 0) shot = 1;
    }
    perf_frame();   /* [perf] lines (host.c) */
    if (present_sdl_mode == PRESENT_SDL_VULKAN) {   /* the backend presents; a screenshot is its display surface written back */
        rsx_gpu_present(buffer);
        if (!shot || !rsx_gpu_read_display(buffer, NULL, 0, 0)) return;
    }
    int windowed = win_state >= 0 && !headless && present_sdl_mode == PRESENT_SDL_SW;
    if (!windowed && !shot) return;
    rsx_display_t d = rsx_display[buffer & 7];
    if (!d.width || !d.height || d.width > 4096 || d.height > 4096) return;
    fbuf_t *f = &fb[i_write];   /* ours alone until handed over */
    if (f->w != d.width || f->h != d.height || !f->px) {
        free(f->px); f->w = d.width; f->h = d.height; f->px = malloc((size_t)f->w * f->h * 4);
        if (!f->px) { f->w = f->h = 0; return; }
    }
    for (uint32_t y = 0; y < f->h; y++) {
        const uint8_t *s = gp(RSX_LOCAL_BASE + d.offset + y * d.pitch);
        uint32_t *o = f->px + (size_t)y * f->w;
        for (uint32_t x = 0; x < f->w; x++, s += 4) {   /* A R G B (big-endian words) -> 0xXXRRGGBB (SDL XRGB8888 / Windows BGRX) */
            uint32_t v; memcpy(&v, s, 4);
            o[x] = __builtin_bswap32(v) & 0x00FFFFFFu;
        }
    }
    if (shot) { char p[64]; snprintf(p, sizeof p, "shot_%ld.bmp", n); save_bmp(p, f); printf("[rsx] saved %s\n", p); }
    if (!windowed || win_state != 2) return;   /* no window (yet): the frame is dropped; the next one finds it */
    plat_rwlock_lock(&lk);
    int old = i_ready;
    i_ready = i_write;
    if (old >= 0) i_write = old;                     /* the window thread never took that one: reuse it */
    else for (int i = 0; i < 3; i++) if (i != i_ready && i != i_busy) { i_write = i; break; }
    plat_rwlock_unlock(&lk);
    wake_window();
}
#endif /* !_WIN32 */
