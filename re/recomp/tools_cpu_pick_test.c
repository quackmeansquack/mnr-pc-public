/* cpu_pick.h against the layouts of real processors: clang -o t tools_cpu_pick_test.c && ./t */
#include <stdio.h>
#include "cpu_pick.h"
static int fails;
static void t(const char *name, int want, const int (*g)[3]) {   /* groups of {count, efficiency class, cache group}, count 0 ends */
    cpu_pick_t c[256]; uint8_t av[256]; int n = 0;
    for (; (*g)[0]; g++) for (int i = 0; i < (*g)[0]; i++, n++) c[n] = (cpu_pick_t){(uint32_t)n, (uint8_t)(*g)[1], (uint8_t)(*g)[2]};
    int got = cpu_pick(c, n, av); int bad = got != want;
    for (int i = 0; i < n; i++) if (av[i] && c[i].eff != 0) bad = 1;
    fails += bad; printf("%s %-44s %2d logical, avoid %d (want %d)\n", bad ? "FAIL" : "ok  ", name, n, got, want);
}
int main(void) {
    t("Core Ultra 9 185H (6P+8E+2LP)", 2, (const int[][3]){{12, 1, 0}, {8, 0, 0}, {2, 0, 20}, {0}});
    t("Core Ultra 9 185H, own class for the 2", 2, (const int[][3]){{12, 2, 0}, {8, 1, 0}, {2, 0, 20}, {0}});
    t("Core Ultra 5 125U (2P+8E+2LP)", 2, (const int[][3]){{4, 1, 0}, {8, 0, 0}, {2, 0, 12}, {0}});
    t("Core i7-13700K (8P+8E)", 0, (const int[][3]){{16, 1, 0}, {8, 0, 0}, {0}});
    t("Core i5-1235U (2P+8E)", 0, (const int[][3]){{4, 1, 0}, {8, 0, 0}, {0}});
    t("Core Ultra 7 258V (4P+4LP, 8 in all)", 0, (const int[][3]){{4, 1, 0}, {4, 0, 4}, {0}});
    t("Ryzen AI 9 HX 370 (4 Zen 5 + 8 Zen 5c)", 0, (const int[][3]){{8, 1, 0}, {16, 0, 8}, {0}});
    t("Ryzen 9 7950X3D (two chiplets, one kind)", 0, (const int[][3]){{16, 0, 0}, {16, 0, 16}, {0}});
    t("Xeon W-2135", 0, (const int[][3]){{12, 0, 0}, {0}});
    printf(fails ? "%d FAILED\n" : "all ok\n", fails); return fails != 0;
}
