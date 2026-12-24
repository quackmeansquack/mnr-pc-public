/* RSX interface between the GCM command processor (host.c) and the RSX model (rsx.c). */
#pragma once
#include <stdint.h>

#define RSX_LOCAL_BASE 0xC0000000u   /* guest address of RSX local memory */
/* Its size. The PS3 leaves games 249 MB of it; the game takes what cellGcmGetConfiguration says for its video memory pool.
 * Heavy community tracks fill that, and the pool's emergency compacting then crashed (a Monaco track, 2026-12-22): a PC has
 * more to give. The report area sits above what the game may allocate. */
#define RSX_LOCAL_BYTES 0x20000000u      /* committed: 512 MB */
#define RSX_REPORTS_OFF 0x1FE00000u

typedef struct { uint32_t offset, pitch, width, height; } rsx_display_t;
extern rsx_display_t rsx_display[8];   /* cellGcmSetDisplayBuffer */
extern volatile long rsx_flips;
extern volatile const char *rsx_cp_state;   /* host.c: what the command processor is doing */

/* vertex program memory and its change counters (rsx.c, rsx_render.c) */
extern uint32_t rsx_vp[512][4];
extern uint32_t rsx_vpc[468][4];
extern uint32_t rsx_vp_gen_pub;
extern uint32_t rsx_vpc_gen;

/* frame logging and the MNR_RSX_DRAW_HEAVY gate (rsx.c, rsx_render.c, present.c) */
extern double rsx_draw_seconds;
extern volatile int rsx_heavy_started;
extern long rsx_heavy_flip;
extern long rsx_rg_now_calls;
extern double rsx_rg_now_s, rsx_ww_scan_s;
extern void *rsx_rg_callers[16];
extern long rsx_rg_caller_n[16];
void rsx_ww_kick(long frame);

void rsx_method(unsigned subchannel, uint32_t method, uint32_t arg);
int rsx_plain_words(uint32_t method, const uint32_t *src, uint32_t count);   /* a packet of registers that only hold state (0: not taken) */
int rsx_vpc_words(uint32_t method, const uint32_t *src, uint32_t count);   /* a packet of vertex constants at once (0: not taken) */
void rsx_flip(uint32_t buffer);
void rsx_present(uint32_t buffer);
extern uint32_t rsx_regs[8][0x4000];   /* rsx.c: last argument written to each method, per subchannel */
static inline uint32_t rsx_reg(unsigned sc, uint32_t m) { return rsx_regs[sc & 7][(m & 0xFFFC) >> 2]; }   /* (inline: read per draw many times) */
uint32_t gcm_io_to_ea_pub(uint32_t io_offset);   /* host.c: IO offset -> guest address (0 if unmapped) */

/* rsx_render.c */
void rsx_draw_begin_end(uint32_t prim);
void rsx_draw_arrays(uint32_t arg);
void rsx_draw_index_array(uint32_t arg);
void rsx_wide_index(uint32_t owner, uint32_t at, uint32_t bytes);
void rsx_clear(uint32_t mask);
void rsx_vp_dirty(void);
