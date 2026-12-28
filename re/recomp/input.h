/* Wheels, pedals and other game controllers, mapped by MNR_INPUT_CONFIG: input.c (Windows: winmm + DirectInput) and
 * input_sdl.c (Linux: SDL joystick + haptic). On Linux input_sdl.c also serves the keyboard and the Xbox-layout
 * gamepads that host.c reads. */
#pragma once
#include <stdint.h>

typedef struct {
    unsigned d1, d2;      /* PS3 digital button bits to OR in (CellPadData button[2], button[3]) */
    unsigned keys;        /* the bits of d1 that keys of the keyboard hold (host.c: arrows are the left stick too) */
    int lx, ly, rx, ry;   /* sticks 0..255, or -1 when not bound */
    int l2, r2;           /* analog L2/R2 pressure 0..255, or -1 */
} input_state_t;

/* An XInput gamepad state (= XINPUT_GAMEPAD): buttons bit 0 up, 1 down, 2 left, 3 right, 4 start, 5 back, 6 L3, 7 R3,
 * 8 LB, 9 RB, 12 A, 13 B, 14 X, 15 Y; triggers 0..255; sticks -32768..32767, y up. host.c turns it into a DualShock 3. */
typedef struct { uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } input_xpad_t;

/* Split screen: players 1-4 (player = 0..3). A binding line whose control is "p2:cross" belongs to player 2 (no prefix:
 * player 1), so each player has their own keys and controllers. "option | player<n> | <source>" says where player n's
 * pad comes from (input_player_source): auto (the next free Xbox-style controller, as before), xpad1..xpad4 (that Xbox
 * controller / gamepad slot), own (only the keys and controllers bound to that player) or off. A device written
 * "VID:PID/2" is the second connected controller of that model (two identical pads for two players). */
#define INPUT_PLAYERS 4
enum { INPUT_SRC_AUTO = 0, INPUT_SRC_OWN = 1, INPUT_SRC_OFF = 2, INPUT_SRC_XPAD = 16 /* + slot 0..3 */ };

int input_read(int player, input_state_t *out);   /* 1 when a bound key or controller of that player is readable */
int input_custom_keys(void);   /* the file holds the keyboard layout: the built-in keys (player 1) are off */
int input_control_keys(const char *control, int *vk, int max);   /* the keys the file binds to a player 1 control (count) */
int input_bound_present(int player);   /* a controller bound to that player (other than an Xbox one) is connected */
int input_player_keys(int player);     /* that player has keys bound */
int input_player_source(int player);   /* INPUT_SRC_* */

void input_rumble(unsigned slot, uint16_t low, uint16_t high);   /* the pad in slot 0..3 vibrates (big motor, small motor) until told otherwise; never a wheel */
int input_bound_rumble(int player, uint8_t big, uint8_t small);   /* the same (0..255) for a PlayStation controller bound to that player on USB; 0: there is none */

#ifndef _WIN32   /* input_sdl.c */
int input_sdl_key(int vk);   /* the Win32 virtual key is down and the game window has the keyboard (any thread) */
int input_gamepad_read(unsigned slot, input_xpad_t *out);   /* slot 0..3: an SDL gamepad as an XInput state; 1 when connected */
#endif
