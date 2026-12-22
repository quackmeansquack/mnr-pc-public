/* The vibration reports of PlayStation controllers on USB (input.c ps_*), kept apart for tools_ps_rumble_test.c.
 * Not over Bluetooth: there the first such report switches the controller to its long input format, which the Windows
 * joystick API the game reads it with doesn't understand (the sticks would go dead). */
#pragma once
#include <stdint.h>
#include <string.h>
static int ps_pad_kind(unsigned vid, unsigned pid) {   /* 5 DualSense (Edge), 4 DualShock 4, 0 neither */
    if (vid != 0x054C) return 0;
    return pid == 0x0CE6 || pid == 0x0DF2 ? 5 : pid == 0x05C4 || pid == 0x09CC ? 4 : 0;
}
/* fills the report (len = the device's output report length); returns its size, 0 when that isn't the USB one */
static int ps_rumble_report(int kind, uint8_t *b, unsigned len, uint8_t big, uint8_t small) {
    if (len > 64) return 0;
    memset(b, 0, len);
    if (kind == 5 && len >= 48) {   /* report 2: flags (compatible vibration instead of haptics), right (small) motor, left (big) */
        b[0] = 0x02; b[1] = 0x01 | 0x02; b[3] = small; b[4] = big; return (int)len;
    }
    if (kind == 4 && len >= 32) {   /* report 5: flags (motors only: the light bar stays), -, -, right, left */
        b[0] = 0x05; b[1] = 0x01; b[4] = small; b[5] = big; return (int)len;
    }
    return 0;
}
