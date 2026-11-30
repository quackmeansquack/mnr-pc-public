/* TEMPORARY headless stubs for the Linux build: the Windows-only files present.c, input.c, audio.c and voice.c (and
 * rsx_d3d.c / rsx_hlsl*.c, whose symbols nothing else references on Linux) are compiled out on Linux until their
 * replacements land, but the rest of the runtime calls into them. This file defines exactly the symbols the Linux host
 * objects leave undefined from those files (found with nm -u / nm --defined-only), with headless behaviour:
 *   - present   : no window (rsx_window stays NULL); rsx_present only counts frames and feeds the [perf] lines.
 *                 Replaced by step 3.1 (SDL window, present_sdl.c) and 4.x (Vulkan backend).
 *   - audio     : no sound output, but cellAudio's clock runs: a thread advances every started port's read index at the
 *                 console's rate (48 kHz, 256-sample blocks) and clears the block it "played" like audio.c does, so a game
 *                 that waits for the index (or mixes with cellAudioAddData, which adds to the buffer) keeps running.
 *                 Replaced by step 3.2 (audio_sdl.c).
 *   - input     : no keyboard layout file, no wheel / joystick; MNR_PAD_SCRIPT (host.c) still works.
 *                 Replaced by step 3.3 (SDL input).
 *   - voice     : the cellVoice service accepts everything and never produces data (nobody talks).
 *                 Replaced by step 4.x (voice on SDL audio).
 * Remove each section when its real file takes over; the whole file goes when all of them have. */
#ifndef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "plat.h"
#include "host.h"
#include "rsx.h"
#include "present.h"
#include "input.h"
#include "audio.h"
#include "voice.h"

/* ---------------------------------------------------------------------------------------------- present (step 3.1) */
void *rsx_window;   /* present.h: the window handle; never set while headless */

void rsx_present(uint32_t buffer) {
    static volatile long frames;
    (void)buffer;
    PLAT_ATOMIC_INC(&frames);
    if (pad_script_shot) {   /* MNR_PAD_SCRIPT "shot" step: nothing to save without a window */
        pad_script_shot = 0;
        printf("[rsx] screenshot requested at flip %ld: not available while headless (no present backend yet)\n", rsx_flips);
    }
    perf_frame();   /* [perf] lines (host.c), as the Windows present does once per flip */
}

/* ----------------------------------------------------------------------------------------------- input (step 3.3) */
int input_read(input_state_t *out) { (void)out; return 0; }   /* no bound controller */
int input_custom_keys(void) { return 0; }                     /* no layout file: the built-in keys (which no key reaches yet) */
int input_bound_present(void) { return 0; }

/* ----------------------------------------------------------------------------------------------- audio (step 3.2) */
/* The clock of audio.c without the mixing, the output device and the waiting for a late game: each started port gets
 * one block's worth of read index per 256/48000 s of wall time (at most 8 blocks per pass when behind, like audio.c).
 * audio.c (Windows) holds the clock back up to ~190 ms for a block the game is still filling; with no output to keep
 * fed there is nothing to protect, so this clock never waits. */
#define A_MAX_PORTS 8
#define A_BLOCK 256
typedef struct { int open, started; uint32_t addr, nch, nblk, size, index_addr; uint64_t blk; float level; } aport_t;
static aport_t aports[A_MAX_PORTS];
static uint32_t aindex_area;   /* guest: 8 x u64 read indices */
static plat_rwlock_t alock = PLAT_RWLOCK_INIT;
uint32_t (*audio_guest_alloc)(uint32_t size, uint32_t align);

static uint32_t ablk_base(const aport_t *p, uint64_t b) { return p->addr + (uint32_t)(b % p->nblk) * p->nch * A_BLOCK * 4; }
static int audio_clock_thread(void *arg) {
    (void)arg;
    const int64_t t0 = plat_ticks(), freq = plat_ticks_freq();
    uint64_t done = 0;
    plat_thread_set_priority(NULL, PLAT_PRIO_TIME_CRITICAL);   /* (best effort) as audio.c: game threads must not delay the clock */
    for (;;) {
        plat_sleep_ms(1);
        uint64_t due = (uint64_t)(plat_ticks() - t0) * 48000 / A_BLOCK / (uint64_t)freq;
        for (int produced = 0; done < due && produced < 8; produced++, done++) {
            plat_rwlock_lock_shared(&alock);
            for (int i = 0; i < A_MAX_PORTS; i++) {
                aport_t *p = &aports[i];
                if (!p->open || !p->started) continue;
                mem_zero(ablk_base(p, p->blk), p->nch * A_BLOCK * 4);   /* "played": the next cellAudioAddData starts from silence */
                p->blk++;
                st_u64(p->index_addr, p->blk % p->nblk);
            }
            plat_rwlock_unlock_shared(&alock);
        }
    }
    return 0;
}
int audio_init(void) {
    if (aindex_area) return 0;
    aindex_area = audio_guest_alloc(A_MAX_PORTS * 8, 0x80);
    mem_zero(aindex_area, A_MAX_PORTS * 8);
    plat_thread_create(NULL, audio_clock_thread, NULL, 1 << 16, 0);
    printf("[audio] headless: silent clock only, no sound output (linux_stubs.c)\n");
    return 0;
}
int audio_port_open(uint32_t nch, uint32_t nblk, float level, uint32_t *port) {
    plat_rwlock_lock(&alock);
    int i = 0;
    while (i < A_MAX_PORTS && aports[i].open) i++;
    if (i == A_MAX_PORTS) { plat_rwlock_unlock(&alock); return -1; }
    aport_t *p = &aports[i];
    memset(p, 0, sizeof *p);
    p->nch = nch ? nch : 2; p->nblk = nblk ? nblk : 8; p->level = level > 0 ? level : 1.0f;
    p->size = p->nch * p->nblk * A_BLOCK * 4;
    p->addr = audio_guest_alloc(p->size, 0x10000);
    mem_zero(p->addr, p->size);
    p->index_addr = aindex_area + 8 * (uint32_t)i;
    st_u64(p->index_addr, 0);
    p->open = 1;
    plat_rwlock_unlock(&alock);
    *port = (uint32_t)i;
    printf("[audio] port %d open: %u channels, %u blocks at 0x%08x\n", i, p->nch, p->nblk, p->addr);
    return 0;
}
int audio_port_config(uint32_t port, uint32_t cfg) {   /* CellAudioPortConfig {u32 readIndexAddr, status; u64 nChannel, nBlock; u32 portSize, portAddr} */
    if (port >= A_MAX_PORTS || !aports[port].open) return -1;
    aport_t *p = &aports[port];
    st_u32(cfg, p->index_addr); st_u32(cfg + 4, p->started ? 2 : 1);
    st_u64(cfg + 8, p->nch); st_u64(cfg + 16, p->nblk);
    st_u32(cfg + 24, p->size); st_u32(cfg + 28, p->addr);
    return 0;
}
int audio_port_start(uint32_t port) {
    if (port >= A_MAX_PORTS || !aports[port].open) return -1;
    plat_rwlock_lock(&alock);
    aports[port].started = 1;
    plat_rwlock_unlock(&alock);
    return 0;
}
int audio_port_stop(uint32_t port) { if (port >= A_MAX_PORTS || !aports[port].open) return -1; aports[port].started = 0; return 0; }
int audio_port_close(uint32_t port) {
    if (port >= A_MAX_PORTS) return -1;
    plat_rwlock_lock(&alock);
    aports[port].open = aports[port].started = 0;
    plat_rwlock_unlock(&alock);
    return 0;
}
int audio_port_level(uint32_t port, float level) { if (port >= A_MAX_PORTS) return -1; aports[port].level = level; return 0; }

/* ----------------------------------------------------------------------------------------------- voice (step 4.x) */
/* cellVoice as a service that is always there and never has anything to say: ports are created, connected and written to
 * (the data is dropped), and every output port is empty. Errors follow voice.c for a service that is not initialised,
 * not started or does not know the port. */
#define V_MAX_PORTS 32
enum { V_IN_MIC, V_IN_PCMAUDIO, V_IN_VOICE, V_OUT_PCMAUDIO, V_OUT_VOICE, V_OUT_SECONDARY };
enum { V_EV_SERVICE_ATTACHED = 8, V_EV_SERVICE_DETACHED = 16 };
#define V_E_NOT_INIT 0x80310801u
#define V_E_INITIALIZED 0x80310802u
#define V_E_ARGUMENT 0x80310805u
#define V_E_TOPOLOGY 0x80310807u
#define V_E_RESOURCE 0x80310808u
#define V_E_DETACHED 0x8031080bu
typedef struct { int used; uint16_t id; uint32_t type, bitrate; uint32_t mute, paused; float volume; } vport_t;
void (*voice_notify)(uint64_t event, uint64_t data2);   /* set by host.c */
static vport_t vports[V_MAX_PORTS];
static int v_inited, v_started;
static uint8_t v_ctr;
static plat_rwlock_t vlock = PLAT_RWLOCK_INIT;

static vport_t *vport_get(uint32_t id) {   /* lock held */
    for (int i = 0; i < V_MAX_PORTS; i++) if (vports[i].used && vports[i].id == (uint16_t)id) return &vports[i];
    return NULL;
}
static int v_is_input(uint32_t t) { return t == V_IN_MIC || t == V_IN_PCMAUDIO || t == V_IN_VOICE; }
uint32_t voice_init(void) {
    plat_rwlock_lock(&vlock);
    uint32_t r = v_inited ? V_E_INITIALIZED : 0;
    if (!v_inited) { v_inited = 1; printf("[voice] headless: voice chat accepted and dropped, nobody talks (linux_stubs.c)\n"); }
    plat_rwlock_unlock(&vlock);
    return r;
}
uint32_t voice_start(void) {
    plat_rwlock_lock(&vlock);
    uint32_t r = v_inited ? 0 : V_E_NOT_INIT; int was = v_started;
    if (v_inited) v_started = 1;
    plat_rwlock_unlock(&vlock);
    if (!r && !was && voice_notify) voice_notify(V_EV_SERVICE_ATTACHED, 0);
    return r;
}
uint32_t voice_stop(int ending) {
    plat_rwlock_lock(&vlock);
    if (!v_inited) { plat_rwlock_unlock(&vlock); return V_E_NOT_INIT; }
    int was = v_started; v_started = 0;
    if (ending) { memset(vports, 0, sizeof vports); v_inited = 0; }
    plat_rwlock_unlock(&vlock);
    if (was && voice_notify) voice_notify(V_EV_SERVICE_DETACHED, 0);
    return 0;
}
uint32_t voice_create_port(uint32_t param, uint32_t *id_out) {   /* CellVoicePortParam {u32 type, u16 threshold, u16 bMute, f32 volume, ...} */
    uint32_t type = ld_u32(param);
    if (type > V_OUT_SECONDARY) return V_E_ARGUMENT;
    plat_rwlock_lock(&vlock);
    if (!v_inited) { plat_rwlock_unlock(&vlock); return V_E_NOT_INIT; }
    int slot = -1; for (int i = 0; i < V_MAX_PORTS; i++) if (!vports[i].used) { slot = i; break; }
    if (slot < 0) { plat_rwlock_unlock(&vlock); return V_E_RESOURCE; }
    v_ctr = (uint8_t)((v_ctr + 1) % 0xa0);
    uint16_t id = 0;   /* bits 8..15 nonzero and unique, bits 0..7 a creation counter (as voice.c hands them out) */
    for (uint32_t hi = 1; hi < 256 && !id; hi++) if (!vport_get((hi << 8) | v_ctr)) id = (uint16_t)((hi << 8) | v_ctr);
    vport_t *p = &vports[slot]; memset(p, 0, sizeof *p);
    p->used = 1; p->id = id; p->type = type; p->mute = ld_u16(param + 6) != 0; p->volume = ld_f32(param + 8);
    if (type == V_IN_VOICE || type == V_OUT_VOICE) p->bitrate = ld_u32(param + 12);
    plat_rwlock_unlock(&vlock);
    *id_out = id;
    return 0;
}
uint32_t voice_delete_port(uint32_t id) {
    plat_rwlock_lock(&vlock);
    vport_t *p = v_inited ? vport_get(id) : NULL; uint32_t r = !v_inited ? V_E_NOT_INIT : p ? 0 : V_E_TOPOLOGY;
    if (p) memset(p, 0, sizeof *p);
    plat_rwlock_unlock(&vlock);
    return r;
}
uint32_t voice_connect(uint32_t in, uint32_t out, int connect) {   /* edges are not kept: nothing flows */
    (void)connect;
    plat_rwlock_lock_shared(&vlock);
    vport_t *a = vport_get(in), *b = vport_get(out);
    uint32_t r = !v_inited ? V_E_NOT_INIT : (!a || !v_is_input(a->type) || !b || v_is_input(b->type)) ? V_E_TOPOLOGY : 0;
    plat_rwlock_unlock_shared(&vlock);
    return r;
}
uint32_t voice_port_info(uint32_t id, uint32_t info) {   /* CellVoiceBasePortInfo {type, state, u16 numEdge, pEdge, numByte, frameSize} */
    plat_rwlock_lock_shared(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p ? V_E_TOPOLOGY : !v_started ? V_E_DETACHED : 0;
    if (!r) {
        st_u32(info, p->type); st_u32(info + 4, 3 /* RUNNING */); st_u16(info + 8, 0); st_u32(info + 12, 0);
        st_u32(info + 16, v_is_input(p->type) ? 0x10000 : 0);   /* inputs: plenty of room; outputs: nothing to read */
        st_u32(info + 20, 1);
    }
    plat_rwlock_unlock_shared(&vlock);
    return r;
}
uint32_t voice_write(uint32_t id, uint32_t src, uint32_t *size) {   /* takes all of it, and drops it */
    (void)src; (void)size;
    plat_rwlock_lock_shared(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p || !v_is_input(p->type) ? V_E_TOPOLOGY : 0;
    plat_rwlock_unlock_shared(&vlock);
    return r;
}
uint32_t voice_read(uint32_t id, uint32_t dst, uint32_t *size) {   /* nothing to read */
    (void)dst;
    plat_rwlock_lock_shared(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p || v_is_input(p->type) ? V_E_TOPOLOGY : 0;
    plat_rwlock_unlock_shared(&vlock);
    if (!r) *size = 0;
    return r;
}
uint32_t voice_set(uint32_t id, int what, uint32_t value, float fvalue) {   /* what: 0 volume, 1 mute, 2 pause, 3 bitrate, 4 reset */
    plat_rwlock_lock(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p ? V_E_TOPOLOGY : 0;
    if (!r) switch (what) {
        case 0: p->volume = fvalue; break;
        case 1: p->mute = value != 0; break;
        case 2: p->paused = value != 0; break;
        case 3: if (p->type == V_IN_VOICE || p->type == V_OUT_VOICE) p->bitrate = value; else r = V_E_ARGUMENT; break;
        default: break;
    }
    plat_rwlock_unlock(&vlock);
    return r;
}
uint32_t voice_get(uint32_t id, int what, uint32_t *value, float *fvalue) {   /* what: 0 volume, 1 mute, 3 bitrate */
    plat_rwlock_lock_shared(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p ? V_E_TOPOLOGY : 0;
    if (!r) {
        if (what == 0) { if (fvalue) *fvalue = p->volume; }
        else if (what == 1) { if (value) *value = p->mute; }
        else if (p->type == V_IN_VOICE || p->type == V_OUT_VOICE) { if (value) *value = p->bitrate; }
        else r = V_E_TOPOLOGY;
    }
    plat_rwlock_unlock_shared(&vlock);
    return r;
}
uint32_t voice_all(int what, uint32_t value) {   /* what: 1 mute all, 2 pause all */
    (void)what; (void)value;
    return v_inited ? 0 : V_E_NOT_INIT;
}
uint32_t voice_attr(uint32_t id, uint32_t attr, uint32_t *value, int set) {   /* 1000 ENERGY_LEVEL, 1001 VAD: always silent */
    (void)attr;
    plat_rwlock_lock_shared(&vlock);
    vport_t *p = vport_get(id); uint32_t r = !v_inited ? V_E_NOT_INIT : !p ? 0x80310804u : 0;
    plat_rwlock_unlock_shared(&vlock);
    if (!r && !set && value) *value = 0;
    return r;
}
#endif /* !_WIN32 */
