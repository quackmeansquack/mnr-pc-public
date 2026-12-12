/* Portable text/shape rasteriser for the in-game overlays (on-screen-keyboard box, HUD) where GDI is unavailable.
 * Plain C11, no platform headers. SINGLE-THREADED: call everything from the one rendering thread. */
#ifndef OVERLAY_TEXT_H
#define OVERLAY_TEXT_H
#include <stdint.h>

/* A pixel buffer: 0xAARRGGBB per uint32 (= B,G,R,A bytes little-endian = DXGI B8G8R8A8_UNORM), top-down.
 * stride is in PIXELS (use w for a tightly packed buffer; upload pitch is stride*4 bytes). */
typedef struct { uint32_t *px; int w, h, stride; } ovl_canvas;

enum { OVL_LEFT = 0, OVL_CENTER = 1, OVL_RIGHT = 2,   /* horizontal alignment (DT_LEFT/CENTER/RIGHT) */
       OVL_VCENTER = 4,                               /* centre the text line vertically in the rect (else top; DT_VCENTER) */
       OVL_ELLIPSIS = 8 };                            /* too wide: cut the end and add "..." (DT_END_ELLIPSIS) */

/* Find and load the UI font once (env MNR_FONT, fontconfig, common paths); 0 on failure (skip the overlays). Idempotent. */
int  ovl_init(void);
/* Set every pixel to argb. */
void ovl_clear(ovl_canvas *c, uint32_t argb);
/* Fill a rect (clipped to the canvas; argb alpha < 255 blends over what is there). */
void ovl_fill_rect(ovl_canvas *c, int x, int y, int w, int h, uint32_t argb);
/* Antialiased filled ellipse inscribed in the rect x,y,w,h (like GDI Ellipse with a null pen). */
void ovl_fill_ellipse(ovl_canvas *c, int x, int y, int w, int h, uint32_t argb);
/* Width in pixels of UTF-16 text (len < 0: NUL-terminated); px_height = em height (CreateFontW's -height). */
int  ovl_text_width(const uint16_t *s, int len, int px_height, int bold);
/* One line of UTF-16 text in the rect x,y,w,h (clipped to it and the canvas, alpha-blended); flags = OVL_*.
 * bold = FW_SEMIBOLD or heavier; the colour's alpha scales the glyph coverage. */
void ovl_draw_text(ovl_canvas *c, const uint16_t *s, int len, int x, int y, int w, int h, int px_height, int bold, uint32_t argb, int flags);

/* The game's own UI fonts (0 KartTitle, 1 KartBody), read once from MEGAFONT.GFX at path; 1 when both loaded. */
int  ovl_game_font_load(const char *path);
/* Width in a game font, -1 when it is not loaded. */
int  ovl_game_text_width(const uint16_t *s, int len, int px_height, int which);
/* ovl_draw_text in a game font; 0 (nothing drawn) when it is not loaded. */
int  ovl_game_draw_text(ovl_canvas *c, const uint16_t *s, int len, int x, int y, int w, int h, int px_height, int which, uint32_t argb, int flags);

#endif
