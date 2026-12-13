/* Wheels, pedals and other game controllers, mapped by MNR_INPUT_CONFIG: input.c (Windows: winmm + DirectInput) and
 * input_sdl.c (Linux: SDL joystick + haptic). On Linux input_sdl.c also serves the keyboard and the Xbox-layout
 * gamepads that host.c reads. */
#pragma once
#include <stdint.h>

typedef struct {
    unsigned d1, d2;      /* PS3 digital button bits to OR in (CellPadData button[2], button[3]) */
    int lx, ly, rx, ry;   /* sticks 0..255, or -1 when not bound */
    int l2, r2;           /* analog L2/R2 pressure 0..255, or -1 */
} input_state_t;

/* An XInput gamepad state (= XINPUT_GAMEPAD): buttons bit 0 up, 1 down, 2 left, 3 right, 4 start, 5 back, 6 L3, 7 R3,
 * 8 LB, 9 RB, 12 A, 13 B, 14 X, 15 Y; triggers 0..255; sticks -32768..32767, y up. host.c turns it into a DualShock 3. */
typedef struct { uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } input_xpad_t;

int input_read(input_state_t *out);   /* 1 when a bound controller is connected */
int input_custom_keys(void);
int input_control_keys(const char *control, int *vk, int max);   /* the keys the file binds to a control (count) */   /* the file holds the keyboard layout: the built-in keys are off */
int input_bound_present(void);   /* a bound controller other than an Xbox one is connected (it is player 1) */

#ifndef _WIN32   /* input_sdl.c */
int input_sdl_key(int vk);   /* the Win32 virtual key is down and the game window has the keyboard (any thread) */
int input_gamepad_read(unsigned slot, input_xpad_t *out);   /* slot 0/1: an SDL gamepad as an XInput state; 1 when connected */
#endif
