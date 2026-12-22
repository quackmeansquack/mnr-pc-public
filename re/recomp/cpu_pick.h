/* Which logical processors the game should stay off (plat_win.c plat_cpu_setup), kept apart from Windows so
 * tools_cpu_pick_test.c can check it with the layouts of processors nobody here owns.
 * Some laptop processors (Intel Core Ultra) have two or so "low power" cores on a separate part of the chip, without the
 * shared last-level cache, meant for an idle desktop. A game thread that lands on one holds up every other thread. They
 * report the same efficiency class as the ordinary efficient cores, so they are told apart by their cache: the lowest
 * class, outside the biggest cache group. Left alone when that would take more than a quarter of the processor or leave
 * fewer than 8 (AMD's compact cores also sit outside the main group, but there are many of them and they are fast). */
#pragma once
#include <stdint.h>
typedef struct { uint32_t id; uint8_t eff, llc; } cpu_pick_t;   /* CPU set id, efficiency class (higher = faster), last-level cache group */
static int cpu_pick(const cpu_pick_t *c, int n, uint8_t *avoid) {   /* avoid[i] = 1: stay off; returns how many */
    int cnt[256] = {0}, big = 0, lo = 255, hi = 0, na = 0;
    for (int i = 0; i < n; i++) {
        avoid[i] = 0;
        if (++cnt[c[i].llc] > cnt[big]) big = c[i].llc;
        if (c[i].eff < lo) lo = c[i].eff;
        if (c[i].eff > hi) hi = c[i].eff;
    }
    if (lo >= hi) return 0;   /* one kind of core */
    for (int i = 0; i < n; i++) if (c[i].eff == lo && c[i].llc != big) { avoid[i] = 1; na++; }
    if (na * 4 > n || n - na < 8) { for (int i = 0; i < n; i++) avoid[i] = 0; return 0; }
    return na;
}
