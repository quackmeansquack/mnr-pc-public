/* TEMPORARY headless stubs for the Linux build: the Windows-only files present.c, input.c, audio.c and voice.c (and
 * rsx_d3d.c / rsx_hlsl*.c, whose symbols nothing else references on Linux) are compiled out on Linux until their
 * replacements land, but the rest of the runtime calls into them. This file defines exactly the symbols the Linux host
 * objects leave undefined from those files (found with nm -u / nm --defined-only), with headless behaviour:
 *   - present   : no window (rsx_window stays NULL); rsx_present only counts frames and feeds the [perf] lines.
 *                 Replaced by step 3.1 (SDL window, present_sdl.c) and 4.x (Vulkan backend).
 *   - input     : no keyboard layout file, no wheel / joystick; MNR_PAD_SCRIPT (host.c) still works.
 *                 Replaced by step 3.3 (SDL input).
 * (audio and voice: replaced by audio_core.c + audio_sdl.c and voice_core.c + voice_sdl.c, step 3.2.)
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

#endif /* !_WIN32 */
