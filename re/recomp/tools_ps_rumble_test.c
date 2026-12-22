/* ps_rumble.h: clang -o t tools_ps_rumble_test.c && ./t */
#include <stdio.h>
#include "ps_rumble.h"
#define T(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)
int main(void) {
    int bad = 0; uint8_t b[64];
    T(ps_pad_kind(0x054C, 0x0CE6) == 5); T(ps_pad_kind(0x054C, 0x09CC) == 4); T(!ps_pad_kind(0x054C, 0x0268)); T(!ps_pad_kind(0x046D, 0x0CE6));
    T(ps_rumble_report(5, b, 48, 200, 90) == 48 && b[0] == 2 && b[1] == 3 && b[2] == 0 && b[3] == 90 && b[4] == 200);
    for (int i = 5; i < 48; i++) T(!b[i]);   /* light, triggers, mute untouched */
    T(ps_rumble_report(4, b, 32, 200, 90) == 32 && b[0] == 5 && b[1] == 1 && b[4] == 90 && b[5] == 200 && !b[6] && !b[7] && !b[8]);
    T(!ps_rumble_report(5, b, 78, 1, 1)); T(!ps_rumble_report(4, b, 547, 1, 1)); T(!ps_rumble_report(5, b, 32, 1, 1)); T(!ps_rumble_report(0, b, 48, 1, 1));
    printf(bad ? "%d failed\n" : "all ok\n", bad); return bad != 0;
}
