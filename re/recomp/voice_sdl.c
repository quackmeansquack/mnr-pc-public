/* Linux (non-Windows) microphone back-end for cellVoice (voice_core.h): an SDL3 recording stream, 16 kHz mono 16-bit
 * (SDL converts from whatever the device records), polled with SDL_GetAudioStreamData from the 20 ms voice thread.
 *
 * Device names: the names this back-end matches pc_settings.ini [voice] mic against, shows in the overlay, logs as
 * "[voice]   recording device N: ..." and saves on F8 are exactly SDL_GetAudioDeviceName() of the ids in
 * SDL_GetAudioRecordingDevices(), in that order (with PipeWire / PulseAudio: the source's description, e.g. "Blue Yeti
 * Analog Stereo"). A launcher that lists microphones for the player to choose must list those same names (SDL3, recording
 * devices) so its choice matches here; an empty name means the system's default recording device. */
#ifndef _WIN32
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "voice_core.h"

#define TICK VOICE_TICK
static SDL_AudioStream *ms;
const char vmic_default_label[] = "system default";

static int sdl_audio(void) {   /* SDL's audio subsystem, once (it is reference counted: one init for this file) */
    static int state;   /* 0 not tried, 1 up, -1 failed */
    if (!state) {
        state = SDL_InitSubSystem(SDL_INIT_AUDIO) ? 1 : -1;
        if (state < 0) printf("[voice] no microphone (SDL audio: %s)\n", SDL_GetError());
    }
    return state > 0;
}
int vmic_count(void) {
    if (!sdl_audio()) return 0;
    int n = 0; SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n);
    SDL_free(ids);
    return ids ? n : 0;
}
static SDL_AudioDeviceID dev_at(int i, char *buf, size_t cap) {   /* id and name of recording device i; 0 none */
    if (i < 0 || !sdl_audio()) return 0;
    int n = 0; SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n), id = 0;
    if (ids && i < n) {
        const char *nm = SDL_GetAudioDeviceName(ids[i]);
        if (nm) { id = ids[i]; snprintf(buf, cap, "%s", nm); }
    }
    SDL_free(ids);
    return id;
}
int vmic_name(int i, char *buf, size_t cap) { return dev_at(i, buf, cap) != 0; }
int vmic_open(const char *want, char *name, size_t cap) {
    if (!sdl_audio()) return 0;
    SDL_AudioDeviceID dev = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
    char nm[256] = "";
    for (int i = 0, n = vmic_count(); i < n && want[0]; i++) { SDL_AudioDeviceID id = dev_at(i, nm, sizeof nm); if (id && strstr(nm, want)) { dev = id; break; } }
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 1, VOICE_RATE};
    ms = SDL_OpenAudioDeviceStream(dev, &spec, NULL, NULL);
    if (!ms) { printf("[voice] no microphone (%s)\n", SDL_GetError()); return 0; }
    SDL_ResumeAudioStreamDevice(ms);   /* (opened paused) */
    snprintf(name, cap, "%s", dev == SDL_AUDIO_DEVICE_DEFAULT_RECORDING ? vmic_default_label : nm);
    return 1;
}
void vmic_close(void) {
    if (!ms) return;
    SDL_DestroyAudioStream(ms); ms = NULL;
}
void vmic_pull(void) {
    if (!ms) return;
    for (int round = 0; round < 64; round++) {   /* (bounded: voice_core.c keeps at most a few ticks anyway) */
        int16_t b[TICK]; float s[TICK];
        int got = SDL_GetAudioStreamData(ms, b, sizeof b);
        if (got <= 0) break;
        int n = got / 2;
        for (int k = 0; k < n; k++) s[k] = b[k];
        voice_mic_push(s, (uint32_t)n);
        if (got < (int)sizeof b) break;
    }
}
#endif /* !_WIN32 */
