/* The game window (present.c on Windows; present_sdl.c on Linux, step 3.1). */
#pragma once
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>

extern HWND rsx_window;   /* read by the pad code for focus */
#else
extern void *rsx_window;  /* the SDL_Window * (present_sdl.c); NULL while headless or before the first flip. host.c only reads it inside #ifdef _WIN32 */

/* ---- present_sdl.c (Linux). The window, the event pump and the software-renderer present all live on ONE thread (the
 * "window thread", started by the first rsx_present). Every SDL event of the process is pumped there. */
enum { PRESENT_SDL_SW = 0, PRESENT_SDL_VULKAN = 1 };
/* Chosen before the first rsx_present (the window is created once): SW = SDL_Renderer + streaming texture (the software
 * renderer's frames); VULKAN = a window created with SDL_WINDOW_VULKAN and nothing drawn by present_sdl (the backend
 * from step 4.x creates its surface on present_sdl_window() and presents itself). Default PRESENT_SDL_SW. */
extern int present_sdl_mode;
void *present_sdl_window(void);                    /* the SDL_Window *, NULL until created */
void *present_sdl_wait_window(uint32_t ms);        /* waits up to ms for the window (rsx_window) to exist; NULL on timeout / failure */
int present_sdl_has_focus(void);                   /* 1 while the game window has keyboard focus (pad code: ignore keys otherwise) */
int present_sdl_ctrl_down(void);                   /* 1 while a Ctrl key is held (the OSK's Ctrl+V) */
int present_sdl_clipboard_utf16(uint16_t *out, int cap);   /* the clipboard text as UTF-16 (NUL included); 0 if empty / unavailable. Window thread only */
/* Called on the window thread for EVERY SDL_Event (SDL_Event *) before present_sdl looks at it; set it before the first
 * flip (gamepad hot-plug etc.). It must not block. */
extern void (*present_sdl_event_hook)(void *sdl_event);
/* Debug / test: after the next drawn frame, save the window's contents (letterbox bars included) as a PNG. Blocks up to
 * timeout_ms; 1 saved, 0 not. */
int present_sdl_capture_window(const char *png_path, uint32_t timeout_ms);
#endif
