/* Windows output back-end for cellAudio (audio_core.h): the waveOut API. The ports, the clock, the mixing and the
 * waiting for late blocks are in audio_core.c (shared with audio_sdl.c, the Linux back-end). */
#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <math.h>
#include <mmsystem.h>
#include "audio_core.h"

/* ---- waveOut stream: 16 buffers of 4 blocks (1024 stereo frames, ~21 ms) */
#define NBUF AUDIO_NBUF
#define BUF_FRAMES AUDIO_BUF_FRAMES
#define SIL_BUF AUDIO_SIL_BUF
static HWAVEOUT wo;
static WAVEHDR hdr[NBUF];
static int16_t pcm[NBUF][BUF_FRAMES * 2];
static int cur_buf, cur_frames;
/* The device is primed with a few buffers of silence so the queue always holds about SIL_BUF buffers of
 * audio (audio_core.c waits for a late block against it). */
static WAVEHDR sil_hdr[SIL_BUF];
static int16_t sil_pcm[BUF_FRAMES * 2];

static void out_queue_silence(void) {
    for (int i = 0; i < SIL_BUF; i++) {
        WAVEHDR *h = &sil_hdr[i];
        if (!(h->dwFlags & WHDR_DONE)) continue;
        if (h->dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, h, sizeof *h);
        h->dwFlags = 0; waveOutPrepareHeader(wo, h, sizeof *h); waveOutWrite(wo, h, sizeof *h);
    }
}
void audio_out_open(void) {
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
    if (waveOutOpen(&wo, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { wo = NULL; return; }
    for (int i = 0; i < NBUF; i++) { hdr[i].lpData = (LPSTR)pcm[i]; hdr[i].dwBufferLength = sizeof pcm[i]; hdr[i].dwFlags = WHDR_DONE; }
    for (int i = 0; i < SIL_BUF; i++) { sil_hdr[i].lpData = (LPSTR)sil_pcm; sil_hdr[i].dwBufferLength = sizeof sil_pcm; sil_hdr[i].dwFlags = WHDR_DONE; }
    out_queue_silence();   /* prime the cushion here: the first dry-check would otherwise count startup as a dry run */
    /* full app volume: Windows keeps an app's volume between runs, and earlier silent test runs set it to 0 */
    waveOutSetVolume(wo, 0xFFFFFFFF);
}
static void out_prime_if_dry(void) {
    for (int i = 0; i < NBUF; i++) if (!(hdr[i].dwFlags & WHDR_DONE)) return;   /* something still queued */
    for (int i = 0; i < SIL_BUF; i++) if (!(sil_hdr[i].dwFlags & WHDR_DONE)) return;
    audio_starved++;
    out_queue_silence();
}
/* Buffers still waiting in the device, in BUF_FRAMES units. (Without a device, muted or waveOutOpen failed, no header
 * was ever marked DONE: this is NBUF + SIL_BUF, so a late block still gets the full LATE_BLOCKS wait.) */
int audio_out_queued(void) {
    int q = 0;
    for (int i = 0; i < NBUF; i++) if (!(hdr[i].dwFlags & WHDR_DONE)) q++;
    for (int i = 0; i < SIL_BUF; i++) if (!(sil_hdr[i].dwFlags & WHDR_DONE)) q++;
    return q;
}
void audio_out_frames(const float *lr, int n) {   /* n stereo frames */
    if (!wo) return;
    for (int i = 0; i < n; i++) {
        WAVEHDR *h = &hdr[cur_buf];
        if (cur_frames == 0) {
            if (!(h->dwFlags & WHDR_DONE)) { audio_st_dropped++; return; }   /* device behind: drop rather than stall the game */
            if (h->dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, h, sizeof *h);
            out_prime_if_dry();   /* queue the cushion while this buffer fills, not after it */
        }
        for (int k = 0; k < 2; k++) pcm[cur_buf][2 * cur_frames + k] = audio_out_sample(lr[2 * i + k]);
        if (++cur_frames == BUF_FRAMES) {
            out_prime_if_dry();
            h->dwFlags = 0; h->dwBufferLength = sizeof pcm[cur_buf];
            waveOutPrepareHeader(wo, h, sizeof *h);
            waveOutWrite(wo, h, sizeof *h);
            cur_buf = (cur_buf + 1) % NBUF; cur_frames = 0;
        }
    }
}
#endif /* _WIN32 */
