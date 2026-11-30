/* cellAudio: up to 8 ports, each a ring of nBlock blocks of 256 samples x nChannel big-endian floats in
 * guest memory, with a 64-bit read index the game polls. A host thread advances every started port's
 * read index at the console's rate (48 kHz, 256-sample blocks = 5.33 ms), mixes the block it just
 * "played" from every started port down to stereo, and streams the mix to the output back-end
 * (audio_core.h: waveOut in audio.c on Windows, SDL3 in audio_sdl.c on Linux).
 * MNR_MUTE=1 keeps the timing but plays nothing.
 *
 * This file is audio.c's device-independent half, moved here unchanged so both back-ends share it: the Win32 calls it
 * made became their plat.h equivalents, which plat_win.c implements as exactly those calls (SRWLOCK -> plat_rwlock_*,
 * QueryPerformanceCounter/Frequency -> plat_ticks/plat_ticks_freq, GetTickCount -> plat_tick_ms32, Sleep -> plat_sleep_ms,
 * SetThreadPriority(GetCurrentThread()) -> plat_thread_set_priority(NULL), CreateThread -> plat_thread_create,
 * Get/WritePrivateProfile* -> pcsettings.c), with the same constants and the same order of operations. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "plat.h"
#include "runtime.h"
#include "host.h"
#include "audio.h"
#include "audio_core.h"
#include "pcsettings.h"

#define MAX_PORTS 8
#define BLOCK AUDIO_BLOCK
#define BUF_FRAMES AUDIO_BUF_FRAMES
typedef struct { int open, started; uint32_t addr, nch, nblk, size, index_addr; uint64_t blk; float level; int filling, gapped; float last_l, last_r; float peak; int zrun, zgame; uint64_t zfrom; int64_t zt0; } port_t;
static port_t ports[MAX_PORTS];
static uint32_t index_area;   /* guest: 8 x u64 read indices */
static plat_rwlock_t lock = PLAT_RWLOCK_INIT;

#define LATE_BLOCKS 36   /* how long a block the game is filling may be waited for (~192 ms, the cushion's limit) */
static int muted = -1;
/* The device is primed with a few buffers of silence so the queue always holds about AUDIO_SIL_BUF buffers of
 * audio. A block the game is still filling can then be waited for instead of skipped, and a short stall
 * does not leave the device dry (without a cushion every hiccup was a click, and under load the clicks ran
 * together into warble). MNR_AUDIO_SILENT=1 drives the device with silent samples and reports how often it
 * ran dry (testing without sound). */
volatile long audio_starved;
int audio_silent_test;

/* The game's overall volume (keys - and = in the game window, saved in pc_settings.ini [audio] volume=0..100) and the
 * voice chat's headset output (voice_core.c: 16 kHz, made 48 kHz here) */
static volatile long master_pct = -1;
static float master(void) { return master_pct < 0 ? 1.0f : master_pct / 100.0f; }
volatile unsigned long audio_volume_changed;   /* plat_tick_ms32 of the last change (the overlay shows the level a moment) */
int audio_volume_pct(void) { return master_pct < 0 ? 100 : (int)master_pct; }
void audio_volume_step(int dir) {
    long v = audio_volume_pct() + 10 * dir; v = v < 0 ? 0 : v > 100 ? 100 : v;
    master_pct = v; audio_volume_changed = plat_tick_ms32() | 1;
    char b[16]; snprintf(b, sizeof b, "%ld", v);
    pcs_set_str("audio", "volume", b);
}
#define VRING (48000 / 2)
static float vring[VRING]; static volatile long vr_head, vr_count; static float v_last; static plat_rwlock_t vlock = PLAT_RWLOCK_INIT;
void audio_voice_feed(const float *pcm, int n) {   /* 16 kHz samples (16-bit scale) */
    plat_rwlock_lock(&vlock);
    for (int i = 0; i < n; i++) for (int k = 1; k <= 3; k++) {
        if (vr_count == VRING) { vr_head = (vr_head + 1) % VRING; vr_count--; }   /* full: drop the oldest */
        vring[(vr_head + vr_count++) % VRING] = (v_last + (pcm[i] - v_last) * k / 3.0f) / 32768.0f;
    }
    if (n) v_last = pcm[n - 1];
    plat_rwlock_unlock(&vlock);
}
static void voice_mix(float *lr, int n) {
    plat_rwlock_lock(&vlock);
    /* x2.5 (a headset on the PS3 has voice on its own, here it competes with the game), softly limited */
    for (int i = 0; i < n && vr_count; i++) { float v = vring[vr_head] * 2.5f; vr_head = (vr_head + 1) % VRING; vr_count--; v = v / (1.0f + fabsf(v) * 0.5f) * 1.5f; lr[2 * i] += v; lr[2 * i + 1] += v; }
    plat_rwlock_unlock(&vlock);
}

/* Races mix many loud sounds at once and the surround downmix adds channels together, so peaks go past full
 * scale: hard clipping crackles. Above 0.9 the level bends smoothly towards 1.0 instead. */
static volatile long st_clipped, st_late, st_missed, st_maxwait, st_maxstall;
volatile long audio_st_dropped;
#define st_dropped audio_st_dropped
static float soft_limit(float v) {
    float a = fabsf(v);
    if (a <= 0.9f) return v;
    if (a > 1.0f) st_clipped++;
    a = 0.9f + 0.1f * tanhf((a - 0.9f) / 0.1f);
    return v < 0 ? -a : a;
}
int16_t audio_out_sample(float x) {
    float v = soft_limit(x * master());
    v = audio_silent_test ? 0.0f : v * 32767.0f;   /* silent test: real timing, no sound */
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* Like RPCS3, a played block is cleared and tagged (a NaN in its first and last float the game never writes),
 * so a block the game hasn't refilled in time shows: it plays as silence, not as the stale audio from a ring
 * ago, which repeated a few ms of sound out of place (crackling when the game fell behind in races). */
#define TAG 0x7FC0A0D1u
static uint32_t blk_base(port_t *p, uint64_t b) { return p->addr + (uint32_t)(b % p->nblk) * p->nch * BLOCK * 4; }
static uint32_t blk_last(port_t *p, uint64_t b) { return blk_base(p, b) + (BLOCK - 1) * p->nch * 4; }   /* channel 0 (some games fill only the front) */
static int blk_state(port_t *p, uint64_t b) {   /* 0 refilled, 1 untouched, 2 being written */
    int first = ld_u32(blk_base(p, b)) == TAG, last = ld_u32(blk_last(p, b)) == TAG;
    return first && last ? 1 : last ? 2 : 0;
}
static void blk_clear(port_t *p, uint64_t b) {
    mem_zero(blk_base(p, b), p->nch * BLOCK * 4);
    st_u32(blk_base(p, b), TAG); st_u32(blk_last(p, b), TAG);
}
/* Silence right after sound: blocks the game refilled with zeros, or blocks it hadn't refilled that played as
 * silence. Each run is logged once it ends, with its place in the mix (the same position as in MNR_AUDIO_WAV's
 * file), to match a heard skip to what the game was doing. */
static int portlog;
static uint64_t mix_blocks;   /* blocks mixed so far: the MNR_AUDIO_WAV position */
static void silence_check(port_t *p, int st, float peak) {
    if (peak == 0.0f) {   /* (untouched blocks come here with 0) */
        if (p->zrun || p->peak > 0.01f) {
            if (!p->zrun++) { p->zfrom = mix_blocks; p->zt0 = plat_ticks(); p->zgame = 0; }
            if (st != 1) p->zgame++;
        }
    } else {
        if (p->zrun) {
            int64_t t = plat_ticks();
            printf("[audio] port %d: %d ms of silence after sound at %.2f s of the mix: %d blocks the game wrote as zeros, %d it hadn't written (%u ch, peak before %.2f)\n",
                   (int)(p - ports), p->zrun * BLOCK * 1000 / 48000, (double)p->zfrom * BLOCK / 48000, p->zgame, p->zrun - p->zgame, p->nch, p->peak);
            tl_rec("audio: game wrote silence", p->zt0, t, 0, (uint32_t)p->zrun);
            p->zrun = 0;
        }
        p->peak = peak;
    }
}
static void mix_block(port_t *p, uint64_t b, float *lr) {   /* add block b of port p into lr[256 * 2] */
    uint32_t base = blk_base(p, b);
    int st = blk_state(p, b);
    if (st == 1) {   /* nothing new: decay the last good sample across the whole block instead of a short
                       * fade that leaves a silence gap (which sounded like clipping on loud transients) */
        for (int s = 0; s < BLOCK; s++) { float g = expf(-(float)s / 32.0f); lr[2 * s] += p->last_l * g; lr[2 * s + 1] += p->last_r * g; }
        p->last_l *= expf(-(float)BLOCK / 32.0f);
        p->last_r *= expf(-(float)BLOCK / 32.0f);
        p->gapped = 1;   /* the block after the gap fades in: resuming at a random waveform phase clicks */
        silence_check(p, st, 0.0f);
        return;
    }
    if (ld_u32(base) == TAG) st_u32(base, 0);
    if (ld_u32(blk_last(p, b)) == TAG) st_u32(blk_last(p, b), 0);
    int fadein = p->gapped ? 64 : 0;
    p->gapped = 0;
    float peak = 0;
    for (int s = 0; s < BLOCK; s++) {
        float ch[8] = {0};
        for (uint32_t c = 0; c < p->nch && c < 8; c++) { ch[c] = ld_f32(base + (s * p->nch + c) * 4); if (fabsf(ch[c]) > peak) peak = fabsf(ch[c]); }
        float l, r;
        if (p->nch >= 6) {   /* L R C LFE Ls Rs [Lb Rb] */
            l = ch[0] + 0.707f * ch[2] + 0.707f * ch[4] + 0.5f * ch[6];
            r = ch[1] + 0.707f * ch[2] + 0.707f * ch[5] + 0.5f * ch[7];
        } else if (p->nch == 1) l = r = ch[0];
        else { l = ch[0]; r = ch[1]; }
        if (s < fadein) { float g = (float)(s + 1) / 64.0f; l *= g; r *= g; }
        lr[2 * s] += l * p->level; lr[2 * s + 1] += r * p->level;
        p->last_l = l * p->level; p->last_r = r * p->level;
    }
    silence_check(p, st, peak);
}

/* MNR_AUDIO_WAV=<file>: also write the mix to a 16-bit stereo WAV (checking sound without speakers) */
static void wav_frames(const float *lr, int n) {
    static FILE *f; static int tried; static uint32_t bytes, since;
    if (!tried) {
        tried = 1;
        const char *e = getenv("MNR_AUDIO_WAV");
        if (e && (f = fopen(e, "wb"))) { static const uint8_t z[44] = {0}; fwrite(z, 1, 44, f); }
    }
    if (!f) return;
    int16_t b[512 * 2];
    for (int i = 0; i < 2 * n && i < 1024; i++) { float v = lr[i] * 32767.0f; b[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
    fwrite(b, 2, 2 * n, f); bytes += 4 * n; since += n;
    if (since >= 48000) {   /* refresh the header about once a second */
        since = 0;
        uint8_t h[44] = {'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x80,0xBB,0,0, 0,0xEE,2,0, 4,0, 16,0, 'd','a','t','a'};
        uint32_t riff = 36 + bytes; memcpy(h + 4, &riff, 4); memcpy(h + 40, &bytes, 4);
        long pos = ftell(f); fseek(f, 0, SEEK_SET); fwrite(h, 1, 44, f); fseek(f, pos, SEEK_SET); fflush(f);
    }
}

static int audio_thread(void *arg) {
    (void)arg;
    portlog = getenv("MNR_AUDIO_PORTLOG") != NULL;
    const int64_t f = plat_ticks_freq(), t0 = plat_ticks(); int64_t t;
    uint64_t done = 0;
    plat_thread_set_priority(NULL, PLAT_PRIO_TIME_CRITICAL);   /* the game threads must not delay it (POSIX: best effort) */
    if (!muted) audio_out_open();
    uint32_t last_report = plat_tick_ms32(), last_stats = last_report; long last_starved = 0, last_starved_stats = 0;
    int64_t wait_from = 0, stall_from = 0;
    uint64_t wait_limit = 0;
    for (;;) {
        plat_sleep_ms(1);   /* Windows: Sleep(1) (1 ms ticks: timeBeginPeriod); POSIX: a precise 1 ms */
        if (plat_tick_ms32() - last_stats >= 30000) {   /* how the game kept up, every 30 s when anything happened */
            last_stats = plat_tick_ms32();
            long dry = audio_starved - last_starved_stats;
            if (st_late || st_missed || st_dropped || st_clipped || dry)
                printf("[audio] last 30 s: %ld blocks late, %ld missed, %ld dropped, %ld samples over full scale, %ld dry, longest wait %ld ms, longest stall %ld ms\n",
                       st_late, st_missed, st_dropped, st_clipped, dry,
                       (long)(st_maxwait * 1000LL / 48000), (long)(st_maxstall * 1000LL / 48000));
            last_starved_stats = audio_starved;
            st_late = st_missed = st_dropped = st_clipped = st_maxwait = st_maxstall = 0;
        }
        if (audio_silent_test && plat_tick_ms32() - last_report >= 5000) {
            last_report = plat_tick_ms32();
            if (audio_starved != last_starved) printf("[audio] device ran dry %ld times so far\n", audio_starved);
            last_starved = audio_starved;
        }
        t = plat_ticks();
        uint64_t due = (uint64_t)(t - t0) * 48000 / BLOCK / f;
        /* Catch up at most a few blocks per pass so a long stall is spread over several ms instead of
         * being skipped silently (which sounded like the audio cutting out). Missed blocks still decay. */
        int produced = 0;
        while (done < due && produced < 8) {
            /* A port the game is filling gets a few periods' grace for a block it hasn't refilled yet (it
             * falls behind for a moment), then the block plays as it is. The output cushion above covers the
             * wait, so waiting is better than skipping the block. */
            int late = 0;
            plat_rwlock_lock_shared(&lock);
            for (int i = 0; i < MAX_PORTS; i++) {
                port_t *p = &ports[i];
                if (!p->open || !p->started) continue;
                int st = blk_state(p, p->blk);
                if (st == 2 || (st == 1 && p->filling)) late = 1;
            }
            plat_rwlock_unlock_shared(&lock);
            if (late) {
                t = plat_ticks();
                if (!wait_from) {
                    wait_from = t;
                    if (!stall_from) stall_from = t;
                    /* the grace is fixed when the wait starts: recalculating it as the queue drains would
                     * cut every long wait short and skip blocks the cushion still had room to wait for */
                    int q = audio_out_queued();
                    wait_limit = (uint64_t)LATE_BLOCKS * BLOCK;
                    uint64_t cushion = q > 1 ? (uint64_t)(q - 1) * BUF_FRAMES : 0;
                    if (cushion < wait_limit) wait_limit = cushion;
                }
                uint64_t waited = (uint64_t)(t - wait_from) * 48000 / f;
                if (waited > (uint64_t)st_maxwait) st_maxwait = (long)waited;
                /* MNR_AUDIO_STALL_LOG=1 (debug): on a long wait, log what every game thread is doing (the one that
                 * fills the audio is stuck somewhere) */
                static int state_logs, stall_log = -1; static int64_t logged_wait;
                if (stall_log < 0) stall_log = getenv("MNR_AUDIO_STALL_LOG") != NULL;
                if (stall_log && waited >= 40 * 48 && logged_wait != wait_from && state_logs < 20) {
                    logged_wait = wait_from; state_logs++;
                    printf("[audio] the game's audio is %d ms late at %.2f s of the mix; game threads now:\n", (int)(waited / 48), (double)mix_blocks * BLOCK / 48000);
                    mnr_print_thread_states(stdout);
                }
                if (waited < wait_limit) break;   /* look again next ms */
                uint64_t stall = (uint64_t)(t - stall_from) * 48000 / f;
                if (stall > (uint64_t)st_maxstall) st_maxstall = (long)stall;
                st_missed++;
                tl_rec("audio: gave up on a late block", wait_from, t, 0, (uint32_t)done);
            } else {
                if (wait_from) { st_late++; t = plat_ticks(); tl_rec("audio: late block arrived", wait_from, t, 0, (uint32_t)done); }
                if (stall_from) {
                    t = plat_ticks();
                    uint64_t stall = (uint64_t)(t - stall_from) * 48000 / f;
                    if (stall > (uint64_t)st_maxstall) st_maxstall = (long)stall;
                    stall_from = 0;
                }
            }
            wait_from = 0;
            done++;
            produced++;
            float lr[BLOCK * 2] = {0};
            int any = 0;
            plat_rwlock_lock_shared(&lock);
            for (int i = 0; i < MAX_PORTS; i++) {
                port_t *p = &ports[i];
                if (!p->open || !p->started) continue;
                if (portlog) {   /* MNR_AUDIO_PORTLOG=1: raw level per port, about once a second */
                    uint32_t base = p->addr + (uint32_t)(p->blk % p->nblk) * p->nch * BLOCK * 4; double sq = 0; float mx = 0;
                    for (uint32_t k = 0; k < p->nch * BLOCK; k++) { float v = ld_f32(base + 4 * k); sq += (double)v * v; if (fabsf(v) > mx) mx = fabsf(v); }
                    if (done % 188 == 0) printf("[audio] port %d (%u ch, level %.2f): rms %.4f max %.4f\n", i, p->nch, p->level, sqrt(sq / (p->nch * BLOCK)), mx);
                }
                int st = blk_state(p, p->blk);
                if (st != 1) p->filling = 1; else if (p->filling) p->filling = 0;
                mix_block(p, p->blk, lr);
                blk_clear(p, p->blk);
                p->blk++;
                st_u64(p->index_addr, p->blk % p->nblk);
                any = 1;
            }
            plat_rwlock_unlock_shared(&lock);
            if (any) mix_blocks++;
            if (any) voice_mix(lr, BLOCK);
            if (any && !muted) audio_out_frames(lr, BLOCK);
            if (any) wav_frames(lr, BLOCK);
        }
    }
    return 0;
}

uint32_t (*audio_guest_alloc)(uint32_t size, uint32_t align);

int audio_init(void) {
    if (index_area) return 0;
    if (muted < 0) { const char *e = getenv("MNR_MUTE"); muted = e && *e == '1'; }
    if (getenv("MNR_AUDIO_SILENT")) { audio_silent_test = 1; muted = 0; }
    { int v = pcs_get_int("audio", "volume", 100); master_pct = v < 0 ? 0 : v > 100 ? 100 : v; }
    index_area = audio_guest_alloc(MAX_PORTS * 8, 0x80);
    mem_zero(index_area, MAX_PORTS * 8);
    plat_thread_create(NULL, audio_thread, NULL, 1 << 16, 0);
    return 0;
}
int audio_port_open(uint32_t nch, uint32_t nblk, float level, uint32_t *port) {
    plat_rwlock_lock(&lock);
    int i = 0;
    while (i < MAX_PORTS && ports[i].open) i++;
    if (i == MAX_PORTS) { plat_rwlock_unlock(&lock); return -1; }
    port_t *p = &ports[i];
    memset(p, 0, sizeof *p);
    p->nch = nch ? nch : 2; p->nblk = nblk ? nblk : 8; p->level = level > 0 ? level : 1.0f;
    p->size = p->nch * p->nblk * BLOCK * 4;
    p->addr = audio_guest_alloc(p->size, 0x10000);
    mem_zero(p->addr, p->size);
    p->index_addr = index_area + 8 * i;
    st_u64(p->index_addr, 0);
    p->open = 1;
    plat_rwlock_unlock(&lock);
    *port = (uint32_t)i;
    printf("[audio] port %d open: %u channels, %u blocks at 0x%08x\n", i, p->nch, p->nblk, p->addr);
    return 0;
}
int audio_port_config(uint32_t port, uint32_t cfg) {   /* CellAudioPortConfig {u32 readIndexAddr, status; u64 nChannel, nBlock; u32 portSize, portAddr} */
    if (port >= MAX_PORTS || !ports[port].open) return -1;
    port_t *p = &ports[port];
    st_u32(cfg, p->index_addr); st_u32(cfg + 4, p->started ? 2 : 1);
    st_u64(cfg + 8, p->nch); st_u64(cfg + 16, p->nblk);
    st_u32(cfg + 24, p->size); st_u32(cfg + 28, p->addr);
    return 0;
}
int audio_port_start(uint32_t port) {
    if (port >= MAX_PORTS || !ports[port].open) return -1;
    plat_rwlock_lock(&lock);
    ports[port].filling = 1;   /* wait for the first block instead of consuming it before the game writes it */
    ports[port].last_l = ports[port].last_r = 0;
    ports[port].started = 1;
    plat_rwlock_unlock(&lock);
    return 0;
}
int audio_port_stop(uint32_t port) { if (port >= MAX_PORTS || !ports[port].open) return -1; ports[port].started = 0; return 0; }
int audio_port_close(uint32_t port) {
    if (port >= MAX_PORTS) return -1;
    plat_rwlock_lock(&lock);
    ports[port].open = ports[port].started = 0;
    plat_rwlock_unlock(&lock);
    return 0;
}
int audio_port_level(uint32_t port, float level) { if (port >= MAX_PORTS) return -1; ports[port].level = level; return 0; }
