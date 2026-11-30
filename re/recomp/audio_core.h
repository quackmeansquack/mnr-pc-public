/* audio_core.h: the cellAudio service shared by both output back-ends (internal to audio_core.c, audio.c, audio_sdl.c).
 *
 * audio_core.c is everything of the PC build's cellAudio that does not touch an output device: the ports in guest
 * memory, the audio thread that is the game's audio clock (one 256-sample block per 256/48000 s, at most 8 blocks of
 * catch-up per pass), the NaN tags on played blocks, the wait for a late block, the decay over a gap, the surround
 * downmix, the read-index advance, the master volume and soft limiter, the voice chat's headset ring and the stats.
 * The back-end owns the device and is driven only from the audio thread, through the three audio_out_* calls below:
 *   - audio.c     (Windows): waveOut, 16 buffers of AUDIO_BUF_FRAMES + AUDIO_SIL_BUF silence buffers as the cushion
 *   - audio_sdl.c (Linux)  : an SDL3 audio stream fed with the same buffers (it emulates waveOut's per-buffer DONE flags)
 * The back-end converts samples with audio_out_sample() (master volume, limiter, silent test, 16-bit clamp). */
#pragma once
#include <stdint.h>

#define AUDIO_BLOCK 256                    /* samples per cellAudio block (5.33 ms at 48 kHz) */
#define AUDIO_NBUF 16                      /* output buffers of sound */
#define AUDIO_BUF_FRAMES (4 * AUDIO_BLOCK) /* 1024 stereo frames, ~21 ms */
#define AUDIO_SIL_BUF 12                   /* silence buffers queued ahead of the game's audio: an ~256 ms cushion */

/* ---- implemented by the back-end; all called on the audio thread only */
void audio_out_open(void);                     /* open the device and prime the cushion (not called when muted) */
int  audio_out_queued(void);                   /* buffers still waiting in the device, in AUDIO_BUF_FRAMES units */
void audio_out_frames(const float *lr, int n); /* n stereo frames of the mix (before volume / limiter) */

/* ---- provided by audio_core.c for the back-end */
extern volatile long audio_starved;      /* times the device ran dry (back-end counts, core reports) */
extern volatile long audio_st_dropped;   /* blocks dropped because the device was behind (back-end counts) */
extern int audio_silent_test;            /* MNR_AUDIO_SILENT=1: real timing, silent samples */
int16_t audio_out_sample(float v);       /* one mix sample -> the 16-bit sample to play */
