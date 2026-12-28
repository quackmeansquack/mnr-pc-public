/* Linux input back-end (SDL3): the keyboard, Xbox-layout gamepads, and wheels / joysticks with force feedback.
 * Windows has none of this file (input.c: winmm + DirectInput; host.c: GetAsyncKeyState + XInput).
 *
 * Keyboard   input_sdl_key(vk) takes a Win32 virtual-key code (the config file, the launcher and host.c all speak VK
 *            codes) and looks the key up in SDL's keyboard state. It reads SDL_GetKeyboardState()'s array without a
 *            lock, from whichever thread asks (the game thread, voice push to talk): the array is a plain bool[]
 *            that the window thread's event pump writes one byte at a time, so the worst case is seeing a key
 *            change one poll early or late - the same as GetAsyncKeyState. Gated on present_sdl_has_focus().
 * Gamepads   SDL_Gamepad stands in for XInput slots 0-3 (input_gamepad_read gives host.c an XInput-shaped state;
 *            host.c's deadzone / DualShock mapping is untouched). Every SDL gamepad - Xbox, PlayStation, Switch -
 *            qualifies, except one the Controls page binds explicitly (it then is a Controls-page device, as on Windows).
 * Wheels     SDL_Joystick, found by VID:PID (or #index), replaces joyGetPosEx: axes are scaled to winmm's 0..65535,
 *            buttons to 32 bits, the first hat to winmm's POV. input_read / input_custom_keys / input_bound_present
 *            behave like input.c's, config format and wheel options included (see input.c for the format).
 * Force feedback  SDL_Haptic on the wheel: a centring spring and a damper, autocentre off (input.c's DirectInput one).
 *
 * The device state is updated by whoever asks: SDL_UpdateJoysticks() is called here (SDL takes the joystick lock) at
 * most once per millisecond, so input works with or without the window thread pumping events. If no window exists
 * when input starts, joystick events are switched off so nothing queues up unread. Controllers work while the game
 * window is in the background (SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS), like XInput. */
#ifndef _WIN32
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "input.h"
#include "host.h"
#include "plat.h"

/* the SDL window (present_sdl.c); weak fallbacks so this file builds and runs on its own (tests, headless) */
extern int present_sdl_has_focus(void);
extern void *present_sdl_window(void);
__attribute__((weak)) int present_sdl_has_focus(void) { return 1; }
__attribute__((weak)) void *present_sdl_window(void) { return NULL; }

/* ----------------------------------------------------------------------------------------------- keyboard */
/* Win32 virtual key -> the SDL scancode(s) of that physical key (US layout positions for the OEM keys). A virtual key
 * that Windows reports for either of two keys (Enter: main and keypad; Shift, Ctrl, Alt: left or right) gives both.
 * Returns the count (0: no such key on an SDL keyboard). */
static int vk_scancodes(int vk, int sc[2]) {
    sc[0] = sc[1] = SDL_SCANCODE_UNKNOWN;
    if (vk >= 'A' && vk <= 'Z') { sc[0] = SDL_SCANCODE_A + (vk - 'A'); return 1; }
    if (vk >= '1' && vk <= '9') { sc[0] = SDL_SCANCODE_1 + (vk - '1'); return 1; }
    if (vk == '0') { sc[0] = SDL_SCANCODE_0; return 1; }
    if (vk >= 0x70 && vk <= 0x7B) { sc[0] = SDL_SCANCODE_F1 + (vk - 0x70); return 1; }      /* F1-F12 */
    if (vk >= 0x7C && vk <= 0x87) { sc[0] = SDL_SCANCODE_F13 + (vk - 0x7C); return 1; }     /* F13-F24 */
    if (vk >= 0x61 && vk <= 0x69) { sc[0] = SDL_SCANCODE_KP_1 + (vk - 0x61); return 1; }    /* numpad 1-9 */
    switch (vk) {
    case 0x03: sc[0] = SDL_SCANCODE_CANCEL; return 1;                  /* VK_CANCEL (Ctrl+Break) */
    case 0x08: sc[0] = SDL_SCANCODE_BACKSPACE; return 1;
    case 0x09: sc[0] = SDL_SCANCODE_TAB; return 1;
    case 0x0C: sc[0] = SDL_SCANCODE_CLEAR; return 1;
    case 0x0D: sc[0] = SDL_SCANCODE_RETURN; sc[1] = SDL_SCANCODE_KP_ENTER; return 2;   /* VK_RETURN: either Enter */
    case 0x10: sc[0] = SDL_SCANCODE_LSHIFT; sc[1] = SDL_SCANCODE_RSHIFT; return 2;      /* VK_SHIFT */
    case 0x11: sc[0] = SDL_SCANCODE_LCTRL; sc[1] = SDL_SCANCODE_RCTRL; return 2;        /* VK_CONTROL */
    case 0x12: sc[0] = SDL_SCANCODE_LALT; sc[1] = SDL_SCANCODE_RALT; return 2;          /* VK_MENU */
    case 0x13: sc[0] = SDL_SCANCODE_PAUSE; return 1;
    case 0x14: sc[0] = SDL_SCANCODE_CAPSLOCK; return 1;
    case 0x15: sc[0] = SDL_SCANCODE_LANG1; return 1;                   /* VK_HANGUL / KANA */
    case 0x19: sc[0] = SDL_SCANCODE_LANG2; return 1;                   /* VK_HANJA / KANJI */
    case 0x1B: sc[0] = SDL_SCANCODE_ESCAPE; return 1;
    case 0x1C: sc[0] = SDL_SCANCODE_INTERNATIONAL4; return 1;          /* VK_CONVERT */
    case 0x1D: sc[0] = SDL_SCANCODE_INTERNATIONAL5; return 1;          /* VK_NONCONVERT */
    case 0x20: sc[0] = SDL_SCANCODE_SPACE; return 1;
    case 0x21: sc[0] = SDL_SCANCODE_PAGEUP; return 1;
    case 0x22: sc[0] = SDL_SCANCODE_PAGEDOWN; return 1;
    case 0x23: sc[0] = SDL_SCANCODE_END; return 1;
    case 0x24: sc[0] = SDL_SCANCODE_HOME; return 1;
    case 0x25: sc[0] = SDL_SCANCODE_LEFT; return 1;
    case 0x26: sc[0] = SDL_SCANCODE_UP; return 1;
    case 0x27: sc[0] = SDL_SCANCODE_RIGHT; return 1;
    case 0x28: sc[0] = SDL_SCANCODE_DOWN; return 1;
    case 0x29: sc[0] = SDL_SCANCODE_SELECT; return 1;
    case 0x2B: sc[0] = SDL_SCANCODE_EXECUTE; return 1;
    case 0x2C: sc[0] = SDL_SCANCODE_PRINTSCREEN; return 1;             /* VK_SNAPSHOT */
    case 0x2D: sc[0] = SDL_SCANCODE_INSERT; return 1;
    case 0x2E: sc[0] = SDL_SCANCODE_DELETE; return 1;
    case 0x2F: sc[0] = SDL_SCANCODE_HELP; return 1;
    case 0x5B: sc[0] = SDL_SCANCODE_LGUI; return 1;
    case 0x5C: sc[0] = SDL_SCANCODE_RGUI; return 1;
    case 0x5D: sc[0] = SDL_SCANCODE_APPLICATION; return 1;
    case 0x5F: sc[0] = SDL_SCANCODE_SLEEP; return 1;
    case 0x60: sc[0] = SDL_SCANCODE_KP_0; return 1;
    case 0x6A: sc[0] = SDL_SCANCODE_KP_MULTIPLY; return 1;
    case 0x6B: sc[0] = SDL_SCANCODE_KP_PLUS; return 1;                 /* VK_ADD */
    case 0x6C: sc[0] = SDL_SCANCODE_KP_COMMA; return 1;                /* VK_SEPARATOR */
    case 0x6D: sc[0] = SDL_SCANCODE_KP_MINUS; return 1;                /* VK_SUBTRACT */
    case 0x6E: sc[0] = SDL_SCANCODE_KP_PERIOD; return 1;               /* VK_DECIMAL */
    case 0x6F: sc[0] = SDL_SCANCODE_KP_DIVIDE; return 1;
    case 0x90: sc[0] = SDL_SCANCODE_NUMLOCKCLEAR; return 1;
    case 0x91: sc[0] = SDL_SCANCODE_SCROLLLOCK; return 1;
    case 0xA0: sc[0] = SDL_SCANCODE_LSHIFT; return 1;
    case 0xA1: sc[0] = SDL_SCANCODE_RSHIFT; return 1;
    case 0xA2: sc[0] = SDL_SCANCODE_LCTRL; return 1;
    case 0xA3: sc[0] = SDL_SCANCODE_RCTRL; return 1;
    case 0xA4: sc[0] = SDL_SCANCODE_LALT; return 1;                    /* VK_LMENU */
    case 0xA5: sc[0] = SDL_SCANCODE_RALT; return 1;                    /* VK_RMENU */
    case 0xA6: sc[0] = SDL_SCANCODE_AC_BACK; return 1;                 /* browser / media keys */
    case 0xA7: sc[0] = SDL_SCANCODE_AC_FORWARD; return 1;
    case 0xA8: sc[0] = SDL_SCANCODE_AC_REFRESH; return 1;
    case 0xA9: sc[0] = SDL_SCANCODE_AC_STOP; return 1;
    case 0xAA: sc[0] = SDL_SCANCODE_AC_SEARCH; return 1;
    case 0xAB: sc[0] = SDL_SCANCODE_AC_BOOKMARKS; return 1;
    case 0xAC: sc[0] = SDL_SCANCODE_AC_HOME; return 1;
    case 0xAD: sc[0] = SDL_SCANCODE_MUTE; return 1;
    case 0xAE: sc[0] = SDL_SCANCODE_VOLUMEDOWN; return 1;
    case 0xAF: sc[0] = SDL_SCANCODE_VOLUMEUP; return 1;
    case 0xB0: sc[0] = SDL_SCANCODE_MEDIA_NEXT_TRACK; return 1;
    case 0xB1: sc[0] = SDL_SCANCODE_MEDIA_PREVIOUS_TRACK; return 1;
    case 0xB2: sc[0] = SDL_SCANCODE_MEDIA_STOP; return 1;
    case 0xB3: sc[0] = SDL_SCANCODE_MEDIA_PLAY_PAUSE; return 1;
    case 0xB5: sc[0] = SDL_SCANCODE_MEDIA_SELECT; return 1;
    case 0xBA: sc[0] = SDL_SCANCODE_SEMICOLON; return 1;               /* VK_OEM_1  ;: */
    case 0xBB: sc[0] = SDL_SCANCODE_EQUALS; return 1;                  /* VK_OEM_PLUS  =+ */
    case 0xBC: sc[0] = SDL_SCANCODE_COMMA; return 1;
    case 0xBD: sc[0] = SDL_SCANCODE_MINUS; return 1;
    case 0xBE: sc[0] = SDL_SCANCODE_PERIOD; return 1;
    case 0xBF: sc[0] = SDL_SCANCODE_SLASH; return 1;                   /* VK_OEM_2  /? */
    case 0xC0: sc[0] = SDL_SCANCODE_GRAVE; return 1;                   /* VK_OEM_3  `~ */
    case 0xDB: sc[0] = SDL_SCANCODE_LEFTBRACKET; return 1;             /* VK_OEM_4  [{ */
    case 0xDC: sc[0] = SDL_SCANCODE_BACKSLASH; return 1;               /* VK_OEM_5  \| */
    case 0xDD: sc[0] = SDL_SCANCODE_RIGHTBRACKET; return 1;            /* VK_OEM_6  ]} */
    case 0xDE: sc[0] = SDL_SCANCODE_APOSTROPHE; return 1;              /* VK_OEM_7  '" */
    case 0xDF: sc[0] = SDL_SCANCODE_GRAVE; return 1;                   /* VK_OEM_8  (UK layout's `, the same key position) */
    case 0xE2: sc[0] = SDL_SCANCODE_NONUSBACKSLASH; return 1;          /* VK_OEM_102  <> \| (ISO key) */
    }
    return 0;
}

int input_sdl_key(int vk) {
    int sc[2], n = vk_scancodes(vk, sc);
    if (!n) return 0;
    const bool *ks = SDL_GetKeyboardState(NULL);   /* see the note at the top: read from any thread */
    if (!ks) return 0;
    return (ks[sc[0]] || (n > 1 && ks[sc[1]])) && present_sdl_has_focus();
}

/* ----------------------------------------------------------------------------------------------- config */
/* The config file parser below is a copy of input.c's (Windows). Keep them in step: same fields, same defaults. */
static struct { float wheel_degrees, steer_lock, ffb, ffb_spring, ffb_damper; unsigned ffb_vid, ffb_pid; float steer_boost; } opt = {0, 0, 0, 40, 20, 0, 0, 0};
static void ffb_start(void);

typedef struct { char control[16]; int player, nth; unsigned vid, pid; int joy_index; int kind, index, invert; float dead; float lo, hi; } bind_t;
enum { K_AXIS, K_BUTTON, K_POV, K_KEY };
static bind_t binds[640];   /* (four players' worth) */
static int nbinds = -1;
static int custom_keys;   /* option keys: the keyboard layout comes from the file */
static int player_src[INPUT_PLAYERS];   /* option player<n>: INPUT_SRC_* */
/* "p2:cross" -> player 1 (0-based), control "cross"; no prefix: player 0 */
static int split_player(char *control) {
    if (control[0] == 'p' && control[1] >= '1' && control[1] <= '0' + INPUT_PLAYERS && control[2] == ':') {
        int p = control[1] - '1'; memmove(control, control + 3, strlen(control + 3) + 1); return p;
    }
    return 0;
}
static int parse_source(const char *v) {
    if (!strcmp(v, "own")) return INPUT_SRC_OWN;
    if (!strcmp(v, "off")) return INPUT_SRC_OFF;
    if (!strncmp(v, "xpad", 4) && v[4] >= '1' && v[4] <= '4' && !v[5]) return INPUT_SRC_XPAD + (v[4] - '1');
    return INPUT_SRC_AUTO;
}

static void trim(char *s) {
    char *a = s; while (*a == ' ' || *a == '\t') a++;
    memmove(s, a, strlen(a) + 1);
    size_t n = strlen(s); while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
}

static void parse_config(FILE *f) {   /* the file's lines into binds / opt */
    char line[512];
    while (fgets(line, sizeof line, f) && nbinds < 640) {
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        char *field[8]; int n = 0; char *p = line;
        while (n < 8) { field[n++] = p; char *bar = strchr(p, '|'); if (!bar) break; *bar = 0; p = bar + 1; }
        for (int i = 0; i < n; i++) trim(field[i]);
        if (n >= 3 && !strcmp(field[0], "option")) {   /* option | name | value */
            const char *k = field[1]; float v = (float)atof(field[2]);
            if (!strncmp(k, "player", 6) && k[6] >= '1' && k[6] <= '0' + INPUT_PLAYERS && !k[7]) player_src[k[6] - '1'] = parse_source(field[2]);
            else if (!strcmp(k, "wheel_degrees")) opt.wheel_degrees = v;
            else if (!strcmp(k, "steer_lock")) opt.steer_lock = v;
            else if (!strcmp(k, "steer_boost")) opt.steer_boost = v;
            else if (!strcmp(k, "ffb")) opt.ffb = v;
            else if (!strcmp(k, "ffb_spring")) opt.ffb_spring = v;
            else if (!strcmp(k, "ffb_damper")) opt.ffb_damper = v;
            else if (!strcmp(k, "ffb_device")) sscanf(field[2], "%x:%x", &opt.ffb_vid, &opt.ffb_pid);
            else if (!strcmp(k, "keys")) custom_keys = v > 0;
            continue;
        }
        if (n < 4) continue;
        bind_t *b = &binds[nbinds];
        memset(b, 0, sizeof *b);
        char ctl[24]; snprintf(ctl, sizeof ctl, "%s", field[0]);
        b->player = split_player(ctl);
        snprintf(b->control, sizeof b->control, "%s", ctl);
        b->joy_index = -1;
        b->kind = !strcmp(field[2], "axis") ? K_AXIS : !strcmp(field[2], "button") ? K_BUTTON : !strcmp(field[2], "pov") ? K_POV : !strcmp(field[2], "key") ? K_KEY : -1;
        if (b->kind < 0) continue;
        if (b->kind == K_KEY) ;   /* the keyboard: no device */
        else if (field[1][0] == '#') b->joy_index = atoi(field[1] + 1);
        else if (sscanf(field[1], "%x:%x", &b->vid, &b->pid) != 2) continue;
        else { const char *sl = strchr(field[1], '/'); b->nth = sl ? atoi(sl + 1) - 1 : 0; if (b->nth < 0) b->nth = 0; }   /* VID:PID/2: the second of that model */
        b->index = atoi(field[3]);
        if (b->kind == K_KEY && (b->index <= 0 || b->index > 255)) continue;
        b->invert = n > 4 ? atoi(field[4]) : 0;
        b->dead = n > 5 ? (float)atof(field[5]) : 0;
        b->lo = n > 6 ? (float)atof(field[6]) : 0;
        b->hi = n > 7 ? (float)atof(field[7]) : 65535;
        if (b->hi == b->lo) b->hi = b->lo + 1;
        nbinds++;
    }
}

static void load_config(void) {
    nbinds = 0;
    const char *path = getenv("MNR_INPUT_CONFIG");
    if (!path) return;
    FILE *f = fopen(path, "r");
    if (!f) { printf("[input] can't open %s\n", path); return; }
    parse_config(f);
    fclose(f);
    printf("[input] %d control bindings from %s%s\n", nbinds, path, custom_keys ? " (with the keyboard layout)" : "");
    for (int p = 0; p < INPUT_PLAYERS; p++) if (player_src[p]) printf("[input] player %d: %s\n", p + 1, player_src[p] == INPUT_SRC_OWN ? "own keys and controllers" : player_src[p] == INPUT_SRC_OFF ? "off" : "gamepad");
    if (!opt.ffb_vid) for (int i = 0; i < nbinds; i++) if (!strcmp(binds[i].control, "lx") && binds[i].vid && !binds[i].player) { opt.ffb_vid = binds[i].vid; opt.ffb_pid = binds[i].pid; break; }
    if (opt.wheel_degrees > 0 && opt.steer_lock > 0) printf("[input] wheel %.0f degrees, full lock at %.0f\n", opt.wheel_degrees, opt.steer_lock);
    if (opt.ffb > 0) ffb_start();
}

/* ----------------------------------------------------------------------------------------------- SDL devices */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;   /* guards everything below (not recursive: never nest) */
static int sdl_state;            /* 0 not tried, 1 ready, -1 failed (retried after sdl_retry) */
static uint32_t sdl_retry, last_scan, last_update;
static int scanned;

/* Starts SDL's gamepad / joystick subsystem the first time something asks. Caller holds the lock. */
static int sdl_ready(void) {
    if (sdl_state > 0) return 1;
    if (sdl_state < 0 && (int32_t)(plat_tick_ms32() - sdl_retry) < 0) return 0;
#ifdef __APPLE__
    if (!present_sdl_window()) return 0;   /* macOS: the window's main thread starts the gamepad subsystem (present_sdl.c) */
#endif
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   /* pads keep working while another window has focus */
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        printf("[input] SDL gamepad init failed: %s\n", SDL_GetError());
        sdl_state = -1; sdl_retry = plat_tick_ms32() + 5000;
        return 0;
    }
    if (!present_sdl_window()) SDL_SetJoystickEventsEnabled(false);   /* nobody pumps events: don't let them pile up */
    sdl_state = 1;
    return 1;
}

typedef struct { SDL_JoystickID id; SDL_Joystick *j; unsigned vid, pid; } joy_t;
static joy_t joys[16];                                   /* index = position in SDL_GetJoysticks(), like winmm's joystick id */
#define NPADS 4
static struct { SDL_JoystickID id; SDL_Gamepad *g; } pads[NPADS];   /* XInput slots 0-3 */

/* a joystick the config binds, by VID:PID (and which one of that model: nth) or by position */
static int dev_bound(int index, unsigned vid, unsigned pid) {
    int nth = 0;
    for (int k = 0; k < index && k < 16; k++) if (joys[k].vid == vid && joys[k].pid == pid) nth++;
    for (int i = 0; i < nbinds; i++) {
        const bind_t *b = &binds[i];
        if (b->kind == K_KEY) continue;
        if (b->joy_index >= 0 ? b->joy_index == index : (b->vid == vid && b->pid == pid && b->nth == nth)) return 1;
    }
    return 0;
}

/* Sees which devices are connected: opens the ones the config binds (joys[]), and fills the two gamepad slots with the
 * other gamepads in the order SDL lists them (a slot keeps its pad until it is unplugged, like an XInput slot). */
static void scan(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&n);
    if (n > 16) n = 16;
    joy_t old[16]; memcpy(old, joys, sizeof old);
    memset(joys, 0, sizeof joys);
    for (int i = 0; i < n; i++) {
        joy_t *d = &joys[i];
        d->id = ids[i];
        d->vid = SDL_GetJoystickVendorForID(d->id); d->pid = SDL_GetJoystickProductForID(d->id);
        if (!dev_bound(i, d->vid, d->pid)) continue;
        for (int k = 0; k < 16 && !d->j; k++) if (old[k].j && old[k].id == d->id) { d->j = old[k].j; old[k].j = NULL; }
        if (!d->j) d->j = SDL_OpenJoystick(d->id);
    }
    for (int k = 0; k < 16; k++) if (old[k].j) SDL_CloseJoystick(old[k].j);   /* unplugged, or no longer bound */
    SDL_free(ids);

    const char *no = getenv("MNR_NO_XINPUT");   /* test runs: a controller in use elsewhere must not drive them */
    for (int s = 0; s < NPADS; s++) {
        int drop = pads[s].g && (no || !SDL_GamepadConnected(pads[s].g));
        for (int i = 0; i < n && pads[s].g && !drop; i++) if (joys[i].id == pads[s].id && dev_bound(i, joys[i].vid, joys[i].pid)) drop = 1;   /* the Controls page took it */
        if (drop) { SDL_CloseGamepad(pads[s].g); pads[s].g = NULL; pads[s].id = 0; }
    }
    if (!no) {
        int m = 0;
        SDL_JoystickID *gids = SDL_GetGamepads(&m);
        for (int g = 0; g < m; g++) {
            int idx = -1;
            for (int i = 0; i < n; i++) if (joys[i].id == gids[g]) idx = i;
            if (idx >= 0 && dev_bound(idx, joys[idx].vid, joys[idx].pid)) continue;   /* a Controls-page device */
            int have = 0;
            for (int s = 0; s < NPADS; s++) if (pads[s].g && pads[s].id == gids[g]) have = 1;
            if (have) continue;
            for (int s = 0; s < NPADS; s++) if (!pads[s].g) {
                pads[s].g = SDL_OpenGamepad(gids[g]);
                if (pads[s].g) { pads[s].id = gids[g]; printf("[pad] gamepad %d: %s\n", s, SDL_GetGamepadName(pads[s].g)); }
                break;
            }
        }
        SDL_free(gids);
    }
    last_scan = plat_tick_ms32(); scanned = 1;
}

/* lock held: SDL ready, state fresh, devices current. 0 when SDL isn't available. */
static int refresh(void) {
    if (!sdl_ready()) return 0;
    uint32_t now = plat_tick_ms32();
    if (now != last_update) { SDL_UpdateJoysticks(); last_update = now; }
    if (!scanned || now - last_scan >= 1000) scan();
    return 1;
}

/* ----------------------------------------------------------------------------------------------- gamepads (XInput) */
static uint8_t trig8(int v) {   /* SDL trigger 0..32767 -> XInput 0..255 (rounded) */
    if (v <= 0) return 0;
    if (v >= 32767) return 255;
    return (uint8_t)((v * 255 + 16383) / 32767);
}
static int16_t stick16(int v, int up_positive) {   /* SDL stick -32768..32767 (y down) -> XInput (y up) */
    if (!up_positive) return (int16_t)v;
    return (int16_t)(v == -32768 ? 32767 : -v);
}
/* XInput button bits for SDL's (positional: A = south = Cross) */
static const struct { int sdl; uint16_t xi; } xbtn[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, 0x0001}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0x0002}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0x0004}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0x0008},
    {SDL_GAMEPAD_BUTTON_START, 0x0010}, {SDL_GAMEPAD_BUTTON_BACK, 0x0020}, {SDL_GAMEPAD_BUTTON_LEFT_STICK, 0x0040}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0x0080},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0x0100}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0x0200},
    {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000}, {SDL_GAMEPAD_BUTTON_EAST, 0x2000}, {SDL_GAMEPAD_BUTTON_WEST, 0x4000}, {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};

static void xpad_fill(SDL_Gamepad *g, input_xpad_t *o) {
    memset(o, 0, sizeof *o);
    for (unsigned i = 0; i < sizeof xbtn / sizeof xbtn[0]; i++) if (SDL_GetGamepadButton(g, (SDL_GamepadButton)xbtn[i].sdl)) o->buttons |= xbtn[i].xi;
    o->lt = trig8(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    o->rt = trig8(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    o->lx = stick16(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), 0);
    o->ly = stick16(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY), 1);
    o->rx = stick16(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX), 0);
    o->ry = stick16(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY), 1);
}

int input_bound_rumble(int player, uint8_t big, uint8_t small) { (void)player; (void)big; (void)small; return 0; }   /* (SDL has them among the pads below) */
void input_rumble(unsigned slot, uint16_t low, uint16_t high) {   /* the pads above only: wheels keep SDL_Haptic to themselves */
    if (slot >= NPADS) return;
    pthread_mutex_lock(&lock);
    if (pads[slot].g && SDL_GamepadConnected(pads[slot].g)) SDL_RumbleGamepad(pads[slot].g, low, high, low || high ? 10000 : 0);   /* (10 s at most: the game repeats a long one) */
    pthread_mutex_unlock(&lock);
}
int input_gamepad_read(unsigned slot, input_xpad_t *out) {
    if (slot >= NPADS) return 0;
    int ok = 0;
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();   /* (which controllers the Controls page took must be known before the pads are assigned) */
    if (refresh() && pads[slot].g && SDL_GamepadConnected(pads[slot].g)) { xpad_fill(pads[slot].g, out); ok = 1; }
    pthread_mutex_unlock(&lock);
    return ok;
}

/* ----------------------------------------------------------------------------------------------- wheels / joysticks */
static int joy_for(const bind_t *b) {
    if (b->kind == K_KEY) return -1;
    if (b->joy_index >= 0) return b->joy_index < 16 && joys[b->joy_index].j ? b->joy_index : -1;
    int seen = 0;   /* the nth listed one of that model (as the launcher lists them) */
    for (int id = 0; id < 16; id++) if (joys[id].id && joys[id].vid == b->vid && joys[id].pid == b->pid && seen++ == b->nth) return joys[id].j ? id : -1;
    return -1;
}

/* SDL hat bits (1 up, 2 right, 4 down, 8 left) -> winmm POV: hundredths of a degree clockwise from up, 0xFFFF centred */
static unsigned hat_pov(unsigned hat) {
    switch (hat & 15) {
    case 1: return 0;      case 3: return 4500;   case 2: return 9000;   case 6: return 13500;
    case 4: return 18000;  case 12: return 22500; case 8: return 27000;  case 9: return 31500;
    }
    return 0xFFFF;
}
static unsigned axis_winmm(int v) { return (unsigned)(v + 32768); }   /* SDL -32768..32767 -> winmm 0..65535 */

/* the bound control's value in [0, 1] (buttons: 0 or 1); lock held */
static int value(const bind_t *b, float *v) {
    if (b->kind == K_KEY) { *v = mnr_key_down(b->index) ? 1.0f : 0.0f; return 1; }
    int id = joy_for(b);
    if (id < 0) return 0;
    SDL_Joystick *j = joys[id].j;
    float x = 0;
    if (b->kind == K_AXIS) {   /* winmm: X Y Z R U V = the device's first six axes; an axis it lacks reads 0 */
        if (b->index < 0 || b->index > 5) return 0;
        unsigned raw = b->index < SDL_GetNumJoystickAxes(j) ? axis_winmm(SDL_GetJoystickAxis(j, b->index)) : 0;
        x = ((float)raw - b->lo) / (b->hi - b->lo);
        x = x < 0 ? 0 : x > 1 ? 1 : x;
    } else if (b->kind == K_BUTTON) {
        x = b->index >= 0 && b->index < 32 && b->index < SDL_GetNumJoystickButtons(j) && SDL_GetJoystickButton(j, b->index) ? 1.0f : 0.0f;
    } else {
        unsigned pov = SDL_GetNumJoystickHats(j) > 0 ? hat_pov(SDL_GetJoystickHat(j, 0)) : 0xFFFF;
        if (pov != 0xFFFF) {
            int dir = b->index * 9000, d = abs((int)pov - dir); if (d > 18000) d = 36000 - d;
            x = d < 6750 ? 1.0f : 0.0f;   /* within 67.5 degrees: diagonals count for both */
        }
    }
    if (b->invert) x = 1 - x;
    *v = x;
    return 1;
}

/* Split screen: when a controller set up on the launcher's Controls page (a wheel, a PlayStation-style pad, ...) is
 * connected for a player, that player doesn't take a gamepad automatically (host.c gives it to the next one). A gamepad
 * the page binds counts too. */
int input_bound_present(int player) {
    int r = 0;
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    if (nbinds && refresh()) for (int i = 0; i < nbinds && !r; i++) r = binds[i].player == player && joy_for(&binds[i]) >= 0;
    pthread_mutex_unlock(&lock);
    return r;
}
int input_player_keys(int player) {
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    int r = 0;
    for (int i = 0; i < nbinds && !r; i++) r = binds[i].player == player && binds[i].kind == K_KEY;
    pthread_mutex_unlock(&lock);
    return r;
}
int input_player_source(int player) {
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    int r = player >= 0 && player < INPUT_PLAYERS ? player_src[player] : INPUT_SRC_OFF;
    pthread_mutex_unlock(&lock);
    return r;
}
int input_custom_keys(void) {
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    int r = custom_keys;
    pthread_mutex_unlock(&lock);
    return r;
}
int input_control_keys(const char *control, int *vk, int max) {
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    int n = 0;
    for (int i = 0; i < nbinds && n < max; i++) if (binds[i].kind == K_KEY && !binds[i].player && !strcmp(binds[i].control, control)) vk[n++] = binds[i].index;
    pthread_mutex_unlock(&lock);
    return n;
}
int input_read(int player, input_state_t *out) {
    memset(out, 0, sizeof *out);
    out->lx = out->ly = out->rx = out->ry = -1; out->l2 = out->r2 = -1;
    pthread_mutex_lock(&lock);
    if (nbinds < 0) load_config();
    if (!nbinds) { pthread_mutex_unlock(&lock); return 0; }
    refresh();   /* (keyboard binds work without SDL's joystick side) */
    static const struct { const char *name; int word; unsigned bit; } btn[] = {
        {"select", 1, 0x01}, {"l3", 1, 0x02}, {"r3", 1, 0x04}, {"start", 1, 0x08}, {"up", 1, 0x10}, {"right", 1, 0x20}, {"down", 1, 0x40}, {"left", 1, 0x80},
        {"l2b", 2, 0x01}, {"r2b", 2, 0x02}, {"l1", 2, 0x04}, {"r1", 2, 0x08}, {"triangle", 2, 0x10}, {"circle", 2, 0x20}, {"cross", 2, 0x40}, {"square", 2, 0x80}};
    float half[4][2] = {{-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}};   /* lx ly rx ry: (minus, plus) */
    int any = 0;
    for (int i = 0; i < nbinds; i++) {
        bind_t *b = &binds[i]; float v;
        if (b->player != player || !value(b, &v)) continue;
        any = 1;
        const char *c = b->control;
        int stick = !strncmp(c, "lx", 2) ? 0 : !strncmp(c, "ly", 2) ? 1 : !strncmp(c, "rx", 2) ? 2 : !strncmp(c, "ry", 2) ? 3 : -1;
        if (stick >= 0) {
            int *dst = stick == 0 ? &out->lx : stick == 1 ? &out->ly : stick == 2 ? &out->rx : &out->ry;
            if (c[2] == 0) {   /* full axis, centre deadzone */
                float d = v - 0.5f;
                if (stick == 0 && opt.wheel_degrees > 0 && opt.steer_lock > 0) {   /* wheel: full lock within steer_lock degrees */
                    d *= opt.wheel_degrees / opt.steer_lock;
                    if (d > 0.5f) d = 0.5f; else if (d < -0.5f) d = -0.5f;
                }
                if (d > -b->dead / 2 && d < b->dead / 2) d = 0;
                if (stick == 0 && opt.steer_boost > 0 && d != 0) {   /* skip the game's own stick deadzone: the smallest turn already steers */
                    float m = (d < 0 ? -d : d) * 2, b0 = opt.steer_boost / 100.0f;
                    m = b0 + (1 - b0) * m; if (m > 1) m = 1;
                    d = (d < 0 ? -m : m) / 2;
                }
                int u = (int)((d + 0.5f) * 255 + 0.5f);
                *dst = u < 0 ? 0 : u > 255 ? 255 : u;
            } else {
                float m = v < b->dead ? 0 : v;
                if (c[2] == '-') { if (m > half[stick][0]) half[stick][0] = m; } else if (m > half[stick][1]) half[stick][1] = m;
            }
            continue;
        }
        if (!strcmp(c, "l2") || !strcmp(c, "r2")) {   /* analog pedal/trigger: pressure, and the button past 10% */
            float m = v < b->dead ? 0 : (v - b->dead) / (1 - b->dead);
            int p = (int)(m * 255 + 0.5f);
            int *dst = c[0] == 'l' ? &out->l2 : &out->r2;
            if (p > *dst) *dst = p;
            if (m > 0.1f) out->d2 |= c[0] == 'l' ? 0x01 : 0x02;
            continue;
        }
        for (unsigned k = 0; k < sizeof btn / sizeof btn[0]; k++)
            if (!strcmp(c, btn[k].name) && v > 0.5f) { if (btn[k].word == 1) { out->d1 |= btn[k].bit; if (b->kind == K_KEY) out->keys |= btn[k].bit; } else out->d2 |= btn[k].bit; }
    }
    for (int s = 0; s < 4; s++) {   /* one-direction bindings (e.g. steering on two buttons) */
        if (half[s][0] < 0 && half[s][1] < 0) continue;
        float m = (half[s][1] > 0 ? half[s][1] : 0) - (half[s][0] > 0 ? half[s][0] : 0);
        int *dst = s == 0 ? &out->lx : s == 1 ? &out->ly : s == 2 ? &out->rx : &out->ry;
        *dst = (int)((m + 1) * 127.5f + 0.5f);
    }
    pthread_mutex_unlock(&lock);
    return any;
}

/* ----------------------------------------------------------------------------------------------- force feedback (SDL_Haptic) */
/* input.c's DirectInput parameters: a centring spring and a damper on the steering axis, each with the coefficient
 * strength% * 100 of DI's 10000 (the same on both sides), saturation at the maximum, no dead band, centre 0; the wheel's
 * own autocentre off. Strength 0 skips the effect. DI's 0..10000 maps to SDL's 0..32767 coefficient. */
static int ff_coeff(float strength) {
    int c = (int)(strength * 100.0f); if (c < 0) c = 0; if (c > 10000) c = 10000;
    return (int)((long)c * 32767 / 10000);
}
static void ff_condition(SDL_Haptic *h, SDL_HapticEffectType kind, float strength, const char *name) {
    SDL_HapticEffect e; memset(&e, 0, sizeof e);
    e.condition.type = kind;
    e.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
    e.condition.length = SDL_HAPTIC_INFINITY;
    e.condition.right_sat[0] = e.condition.left_sat[0] = 0xFFFF;
    e.condition.right_coeff[0] = e.condition.left_coeff[0] = (Sint16)ff_coeff(strength);
    SDL_HapticEffectID id = SDL_CreateHapticEffect(h, &e);
    if (!id || !SDL_RunHapticEffect(h, id, 1)) printf("[ffb] %s effect not supported\n", name);
}

static plat_thread_t *ff_thr;
static int ff_main(void *p) {
    (void)p;
    SDL_Joystick *joy = NULL; SDL_Haptic *hap = NULL; int said_none = 0;
    pthread_mutex_lock(&lock); int ok = sdl_ready(); pthread_mutex_unlock(&lock);
    if (!ok || !SDL_InitSubSystem(SDL_INIT_HAPTIC)) { printf("[ffb] SDL haptic unavailable\n"); return 0; }
    for (;;) {   /* find the wheel, and again after it is lost (unplug) */
        if (hap && !SDL_JoystickConnected(joy)) { SDL_CloseHaptic(hap); SDL_CloseJoystick(joy); hap = NULL; joy = NULL; printf("[ffb] wheel lost\n"); }
        if (!hap) {
            int n = 0; SDL_JoystickID *ids = SDL_GetJoysticks(&n);
            for (int i = 0; i < n && !hap; i++) {
                if (opt.ffb_vid && (SDL_GetJoystickVendorForID(ids[i]) != opt.ffb_vid || SDL_GetJoystickProductForID(ids[i]) != opt.ffb_pid)) continue;
                SDL_Joystick *j = SDL_OpenJoystick(ids[i]);
                if (!j) continue;
                SDL_Haptic *h = SDL_IsJoystickHaptic(j) ? SDL_OpenHapticFromJoystick(j) : NULL;
                if (!h) { SDL_CloseJoystick(j); continue; }
                joy = j; hap = h;
                printf("[ffb] using %s (%04X:%04X)\n", SDL_GetJoystickName(j), SDL_GetJoystickVendor(j), SDL_GetJoystickProduct(j));
            }
            SDL_free(ids);
            if (hap) {
                said_none = 0;
                Uint32 feat = SDL_GetHapticFeatures(hap);
                if (feat & SDL_HAPTIC_AUTOCENTER) SDL_SetHapticAutocenter(hap, 0);   /* the stiff built-in centring off */
                if (feat & SDL_HAPTIC_GAIN) SDL_SetHapticGain(hap, 100);
                if (opt.ffb_spring > 0) ff_condition(hap, SDL_HAPTIC_SPRING, opt.ffb_spring, "spring");
                if (opt.ffb_damper > 0) ff_condition(hap, SDL_HAPTIC_DAMPER, opt.ffb_damper, "damper");
                printf("[ffb] spring %.0f%%, damper %.0f%%\n", opt.ffb_spring, opt.ffb_damper);
            } else if (!said_none++) printf("[ffb] no force feedback wheel found\n");
        }
        plat_sleep_ms(1000);
    }
    return 0;
}
static void ffb_start(void) { plat_thread_create(&ff_thr, ff_main, NULL, 0, 0); }   /* (called with the lock held; the thread takes it itself) */
#endif /* !_WIN32 */
