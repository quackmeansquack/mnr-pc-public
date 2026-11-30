/* Windows microphone back-end for cellVoice (voice_core.h): waveIn, the device through the wave mapper or by number,
 * 16 kHz mono 16-bit, MIC_BUFS buffers of one tick, polled from the voice thread. The cellVoice service itself (ports,
 * push to talk, CELP, the headset) is voice_core.c, shared with voice_sdl.c (Linux). */
#ifdef _WIN32
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <mmsystem.h>
#include "voice_core.h"

#define TICK VOICE_TICK
#define MIC_BUFS 8
static HWAVEIN wi; static WAVEHDR mic_hdr[MIC_BUFS]; static int16_t mic_pcm[MIC_BUFS][TICK];
const char vmic_default_label[] = "Windows default";

int vmic_count(void) { return (int)waveInGetNumDevs(); }
int vmic_name(int i, char *buf, size_t cap) {   /* waveInGetDevCapsA's szPname (at most 31 characters) */
    WAVEINCAPSA c;
    if (i < 0 || waveInGetDevCapsA((UINT)i, &c, sizeof c) != MMSYSERR_NOERROR) return 0;
    snprintf(buf, cap, "%s", c.szPname);
    return 1;
}
int vmic_open(const char *want, char *name, size_t cap) {
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 1, VOICE_RATE, VOICE_RATE * 2, 2, 16, 0};
    UINT dev = WAVE_MAPPER;
    for (UINT i = 0, n = waveInGetNumDevs(); i < n && want[0]; i++) { WAVEINCAPSA c; if (waveInGetDevCapsA(i, &c, sizeof c) == MMSYSERR_NOERROR && strstr(c.szPname, want)) { dev = i; break; } }
    MMRESULT r = waveInOpen(&wi, dev, &f, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) { wi = NULL; printf("[voice] no microphone (waveInOpen %u)\n", r); return 0; }
    for (int i = 0; i < MIC_BUFS; i++) {
        mic_hdr[i].lpData = (LPSTR)mic_pcm[i]; mic_hdr[i].dwBufferLength = sizeof mic_pcm[i]; mic_hdr[i].dwFlags = 0;
        waveInPrepareHeader(wi, &mic_hdr[i], sizeof mic_hdr[i]); waveInAddBuffer(wi, &mic_hdr[i], sizeof mic_hdr[i]);
    }
    waveInStart(wi);
    WAVEINCAPSA caps;
    if (dev == WAVE_MAPPER) snprintf(name, cap, "%s", vmic_default_label);
    else if (waveInGetDevCapsA(dev, &caps, sizeof caps) == MMSYSERR_NOERROR) snprintf(name, cap, "%s", caps.szPname);
    return 1;
}
void vmic_close(void) {
    if (!wi) return;
    waveInReset(wi);
    for (int i = 0; i < MIC_BUFS; i++) waveInUnprepareHeader(wi, &mic_hdr[i], sizeof mic_hdr[i]);
    waveInClose(wi); wi = NULL;
}
void vmic_pull(void) {
    if (!wi) return;
    for (int i = 0; i < MIC_BUFS; i++) {
        WAVEHDR *h = &mic_hdr[i];
        if (!(h->dwFlags & WHDR_DONE)) continue;
        float s[TICK]; uint32_t n = h->dwBytesRecorded / 2;
        for (uint32_t k = 0; k < n && k < TICK; k++) s[k] = mic_pcm[i][k];
        voice_mic_push(s, n < TICK ? n : TICK);
        h->dwFlags &= ~WHDR_DONE; h->dwBytesRecorded = 0;
        waveInAddBuffer(wi, h, sizeof *h);
    }
}
#endif /* _WIN32 */
