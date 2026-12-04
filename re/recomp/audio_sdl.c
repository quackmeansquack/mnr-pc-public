/* Linux (non-Windows) output back-end for cellAudio (audio_core.h): an SDL3 audio stream on the default playback device.
 * audio_core.c's thread stays the game's audio clock: SDL never calls us back, the clock pushes finished buffers into the
 * stream (SDL_PutAudioStreamData) and SDL's device thread drains it at the device's rate.
 *
 * It is a drop-in for audio.c's waveOut stream, with the same buffer arithmetic, so the late-block wait and the drop
 * rule behave as on Windows: samples go out in buffers of AUDIO_BUF_FRAMES (1024 frames, ~21 ms), up to AUDIO_NBUF (16)
 * of them in flight, plus AUDIO_SIL_BUF (12) buffers of silence queued as the cushion when the device runs dry. waveOut's
 * per-buffer DONE flags are emulated from the stream's byte counts: a buffer is done once the device has taken every byte
 * of it (played = bytes put in - SDL_GetAudioStreamQueued), so audio_out_queued() counts exactly what waveOut would.
 * No device (SDL can't init or open one): nothing is played, and audio_out_queued() reports every buffer as queued, like
 * audio.c's never-opened headers, so the clock runs (silently) with the same timing as a muted Windows build. */
#ifndef _WIN32
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "audio_core.h"

#define NBUF AUDIO_NBUF
#define BUF_FRAMES AUDIO_BUF_FRAMES
#define SIL_BUF AUDIO_SIL_BUF
#define BUF_BYTES (BUF_FRAMES * 4)
static SDL_AudioStream *as;
static int16_t pcm[BUF_FRAMES * 2];      /* the buffer being filled */
static const int16_t sil_pcm[BUF_FRAMES * 2];
static int cur_buf, cur_frames;
static uint64_t pushed;                  /* bytes put into the stream so far */
static uint64_t data_end[NBUF], sil_end[SIL_BUF];   /* where each buffer ends in the stream; 0 = never queued (done) */
static uint64_t played_now;              /* bytes the device has taken, as of the last out_poll() */

/* Test hook (harness only; NULL in the game): sees every buffer put into the stream, silence included. */
void (*audio_sdl_tap)(const int16_t *pcm, int frames, int silence);

static void out_poll(void) {
    int q = SDL_GetAudioStreamQueued(as);
    played_now = q < 0 ? pushed : pushed - (uint64_t)q;
}
static int buf_done(uint64_t end) { return end <= played_now; }
static void out_put(const int16_t *s, int silence) {
    if (!SDL_PutAudioStreamData(as, s, BUF_BYTES)) return;   /* (out of memory) the buffer counts as played */
    pushed += BUF_BYTES;
    if (audio_sdl_tap) audio_sdl_tap(s, BUF_FRAMES, silence);
}
static void out_queue_silence(void) {   /* every silence buffer the device is done with goes back in the queue */
    for (int i = 0; i < SIL_BUF; i++) {
        if (!buf_done(sil_end[i])) continue;
        out_put(sil_pcm, 1); sil_end[i] = pushed;
    }
}
void audio_out_open(void) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { printf("[audio] no sound output (SDL audio: %s): the clock runs silently\n", SDL_GetError()); return; }
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, 48000};   /* (S16 is native-endian: SDL_AUDIO_S16LE here) */
    as = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!as) { printf("[audio] no sound output (%s): the clock runs silently\n", SDL_GetError()); return; }
    out_poll();
    out_queue_silence();   /* prime the cushion here: the first dry-check would otherwise count startup as a dry run */
    SDL_ResumeAudioStreamDevice(as);   /* (opened paused) */
    const char *dev = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(as));
    printf("[audio] output: %s (SDL %s driver)\n", dev ? dev : "default device", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
}
static void out_prime_if_dry(void) {
    out_poll();
    for (int i = 0; i < NBUF; i++) if (!buf_done(data_end[i])) return;   /* something still queued */
    for (int i = 0; i < SIL_BUF; i++) if (!buf_done(sil_end[i])) return;
    audio_starved++;
    out_queue_silence();
}
int audio_out_queued(void) {   /* buffers still waiting in the device, in BUF_FRAMES units */
    if (!as) return NBUF + SIL_BUF;   /* as audio.c without a device: no buffer ever completes */
    out_poll();
    int q = 0;
    for (int i = 0; i < NBUF; i++) if (!buf_done(data_end[i])) q++;
    for (int i = 0; i < SIL_BUF; i++) if (!buf_done(sil_end[i])) q++;
    return q;
}
void audio_out_frames(const float *lr, int n) {   /* n stereo frames */
    if (!as) return;
    for (int i = 0; i < n; i++) {
        if (cur_frames == 0) {
            out_poll();
            if (!buf_done(data_end[cur_buf])) { audio_st_dropped++; return; }   /* device behind: drop rather than stall the game */
            out_prime_if_dry();   /* queue the cushion while this buffer fills, not after it */
        }
        for (int k = 0; k < 2; k++) pcm[2 * cur_frames + k] = audio_out_sample(lr[2 * i + k]);
        if (++cur_frames == BUF_FRAMES) {
            out_prime_if_dry();
            out_put(pcm, 0); data_end[cur_buf] = pushed;
            cur_buf = (cur_buf + 1) % NBUF; cur_frames = 0;
        }
    }
}
#endif /* !_WIN32 */
