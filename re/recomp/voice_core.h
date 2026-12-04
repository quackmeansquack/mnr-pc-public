/* voice_core.h: the cellVoice service shared by both microphone back-ends (internal to voice_core.c, voice.c and
 * voice_sdl.c). voice_core.c is all of cellVoice that does not touch a recording device: ports, edges, the 20 ms voice
 * thread, push-to-talk (mnr_key_down), the CELP encode/decode (voice_celp.c), the headset feed into audio_core.c, the
 * settings and the F8 device cycle. The back-end owns the recording device (16 kHz mono 16-bit):
 *   - voice.c     (Windows): waveIn, 8 buffers of VOICE_TICK samples, polled
 *   - voice_sdl.c (Linux)  : an SDL3 recording stream, polled with SDL_GetAudioStreamData
 * Every vmic_* call except vmic_count / vmic_name is made on the voice thread under the service lock; vmic_count /
 * vmic_name may also come from the window thread (F8). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define VOICE_RATE 16000
#define VOICE_TICK 320   /* samples per 20 ms period */

/* ---- implemented by the back-end */
/* Open and start the recording device whose name contains `want` (strstr; the first match in vmic_name order), or the
 * system's default one when want is empty or matches none. 1 ok: name[cap] = the device in use, as the overlay shows it
 * (left as it was if that can't be told); 0 failed (the back-end prints why). */
int  vmic_open(const char *want, char *name, size_t cap);
void vmic_close(void);
void vmic_pull(void);                         /* hand what the device recorded since the last call to voice_mic_push */
int  vmic_count(void);                        /* recording devices */
int  vmic_name(int i, char *buf, size_t cap); /* the name of device i (the names `want` is matched against): 1 ok, 0 none */
extern const char vmic_default_label[];       /* the overlay's name for the system's default device */

/* ---- provided by voice_core.c for the back-end */
void voice_mic_push(const float *s, uint32_t n);   /* recorded samples (16-bit scale) */
