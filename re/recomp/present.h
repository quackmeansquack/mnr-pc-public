/* The game window (present.c on Windows; present_sdl.c on Linux, step 3.1). */
#pragma once
#ifdef _WIN32
#include <windows.h>

extern HWND rsx_window;   /* read by the pad code for focus */
#else
extern void *rsx_window;  /* TODO(linux): the SDL window handle (step 3.1); host.c only reads it inside #ifdef _WIN32 */
#endif
