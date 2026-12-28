/* Host services shared by the runtime modules (host.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "plat.h"

const char *mnr_root_dir(void);
const char *mnr_settings_path(void);
int mnr_key_down(int vk);   /* vk: a Win32 virtual-key code (the input backends map it) */
unsigned mnr_pad_buttons(void);   /* XInput button bits held on any controller (0x10000 / 0x20000: left / right trigger half down) */
void mnr_request_dump(void);
int osk_overlay(uint16_t *title, size_t tcap, uint16_t *text, size_t xcap);   /* UTF-16 text (Windows WCHAR layout) */
int osk_key(unsigned msg, unsigned wp);
int osk_active(void);   /* 1 while the text entry accepts keys (the window backend then wants text input events) */
int np_notices(uint16_t out[][96], int max);
int race_banner(char *name, size_t cap, int *left, int *age);   /* a race announcement to show (Last Kart Standing) */
int race_banner_paint(uint32_t *px, int w, int h, const char *name, int left);   /* paints it (overlay_text); 1 if painted */
int speedo(int *v);   /* the speedometer's number, if it is shown (speedo.h) */
int speedo_paint(uint32_t *px, int w, int h, int v);   /* paints it, see-through; 1 if painted */
int gcm_io_regions(uint32_t *ea, uint32_t *size, int max);
void career_unlock_tracks(uint32_t mgr);
void gcm_flip_presented(void);
void perf_frame(void);
void log_state(FILE *f);
void mnr_print_thread_states(FILE *o);   /* one line per guest thread: the call it waits in, or running */
void rsx_cp_wake(void);   /* the RSX command processor has something to do (commands, a lazy request) */
void tl_rec(const char *what, int64_t t0, int64_t t1, uint32_t lr, uint32_t arg);   /* MNR_TIMELINE (debug); t0/t1: plat_ticks() */
void host_pace_step(int64_t left, int64_t freq);   /* a pacing wait's last ms (left: plat_ticks until the deadline) */

extern volatile int gcm_frame_ticked;
extern volatile int race_began, race_track_opened;
extern volatile long fs_movies_open;
extern volatile int64_t fs_movie_read_qpc;   /* plat_ticks() of the last read from an open movie */
extern volatile uint64_t pad_script_t0;
extern volatile int pad_script_shot;
extern volatile int photo_png_req;   /* F12: the present code saves the next frame with photo_save_rgba (host.c) */
void photo_save_rgba(uint8_t *rgba, uint32_t w, uint32_t h);   /* takes the malloc'd R,G,B,A picture; PNG in <MNR>/photos */
extern volatile int32_t spu_async_launched, spu_async_done;   /* 32-bit: waited on with plat_wait32 */
void pad_rumble_stop_all(void);   /* host.c: every controller stops vibrating (the game is closing) */
