/* The speedometer (MNR_SPEEDO=kmh or mph, the launcher's "Speedometer" setting; off without it): the player's own speed in
 * a race, in the game's lettering, bottom left beside the racer bar. The game thread reads the kart's speed when its clock
 * steps (hook_clock, host.c); the renderers ask for the number each frame (speedo) and draw it over the picture (speedo_paint).
 * Not in split screen: there is one number and two players. Included by host.c after replay.h. */
static volatile int32_t sp_value = -1; static volatile uint32_t sp_at;
static int sp_unit(void) {   /* 0 off, 1 km/h, 2 mph */
    static int u = -1; if (u < 0) { const char *e = getenv("MNR_SPEEDO"); u = !e || !*e || *e == '0' ? 0 : *e == 'm' || *e == 'M' ? 2 : 1; } return u;
}
static void sp_tick(double dt) {
    if (!sp_unit() || !(dt > 0)) return;
    static uint32_t obj, kart, race; static int n; static float shown; static double since;
    uint32_t live[1]; if (!lks_live(live, 1)) { obj = 0; sp_value = -1; return; }
    if (!obj || n++ % 30 == 0) {   /* the player's kart, looked up again twice a second */
        /* A Track Studio Test Race has more karts of the player's: the studio's own test drive kart waits at the start and is not
         * in the race. The one with a place is theirs. In the studio's Test Drive none is in a race: the first one is driven. */
        rp_ids_init(); uint32_t o = 0, spare = 0, first = 0; int mine = 0, spares = 0;
        for (int i = 0; i < 42; i++) { uint32_t p = lks_player(i), q = p && ld_u32(p + 344) == 1 ? ld_u32(p + 20) : 0; if (!q || !rp_ok(q)) continue;
            uint32_t rc = rp_comp(q, RPI_RACER); if (!rc) { if (!first) first = q; } else if ((int32_t)ld_u32(rc + 804) >= 0) { mine++; o = q; } else { spares++; spare = q; } }
        obj = mine == 1 ? o : mine ? 0 : spares == 1 ? spare : !spares && sc_in_studio && sc_edit_mode == 22 ? first : 0; kart = obj ? rp_comp(obj, RPI_STATE) : 0; race = obj ? rp_comp(obj, RPI_RACER) : 0;
    }
    if (!obj || !kart || (race ? ld_u8(race + 813) || lks_race && lks_is_out(race) : sc_edit_mode != 22)) { sp_value = -1; return; }   /* (over the line or knocked out: the results come) */
    /* the way it went since the last step over the time that took, as the replays do: the kart's own number (+772) stops at 57 m/s */
    uint32_t nd = rp_comp(obj, RPI_NODE); if (!nd) { sp_value = -1; return; }
    static float p0[3]; static uint32_t p_of; static double pdt; float p[3], d = 0; for (int k = 0; k < 3; k++) { p[k] = ld_f32(nd + 0x110 + 4 * (uint32_t)k); d += (p[k] - p0[k]) * (p[k] - p0[k]); }
    float v = p_of == obj && pdt > 0 ? sqrtf(d) / (float)pdt : 0; pdt = dt; p_of = obj; memcpy(p0, p, sizeof p);
    if (!(v < 400.f)) v = shown;   /* (put back on the track) */
    shown += (v - shown) * (float)(1 - exp(-dt * 12)); since += dt;   /* a steady number: the last digit does not flicker */
    if (since < 0.066 && sp_value >= 0) { sp_at = plat_tick_ms32(); return; }
    since = 0; sp_value = (int32_t)(shown * (sp_unit() == 2 ? 2.23694f : 3.6f) + 0.5f); sp_at = plat_tick_ms32();
}
int speedo(int *v) {   /* 1: show it (gone while the game is paused) */
    int32_t k = sp_value; if (!sp_unit() || k < 0 || plat_tick_ms32() - sp_at > 250) return 0;
    *v = k; return 1;
}
/* The number and its unit with a dark edge on a see-through ground (straight alpha), h : w about 1 : 2.9 */
int speedo_paint(uint32_t *px, int w, int h, int v) {
    static uint32_t *t; static int tw, th; static uint8_t *a, *b;
    if (!px || w < 40 || h < 16 || !ovl_init()) return 0;
    if (tw != w || th != h) { free(t); free(a); free(b); t = malloc((size_t)w * h * 4); a = malloc((size_t)w * h); b = malloc((size_t)w * h); tw = w; th = h; }
    if (!t || !a || !b) { tw = 0; return 0; }
    ovl_canvas c = {t, w, h, w}; char s[16]; snprintf(s, sizeof s, "%d", v);
    int r = h / 26 + 1, nw = w * 62 / 100;
    ovl_clear(&c, 0xFF000000u);
    /* red: the number, green: the unit. The letters lean past their own width, and text is cut at its box: the box goes on to the unit */
    uint16_t u[16]; plat_utf8_to_utf16(s, u, 16); int size = h * 92 / 100, lean = h * 8 / 100 + 1, len = ovl_game_text_width(u, -1, size, 0), x = nw - r - lean - len;
    if (len > 0 && x >= r) banner_text(&c, s, x, 0, nw + r - x, h, size, 0, 0xFFFF0000u, OVL_LEFT | OVL_VCENTER);
    else banner_text(&c, s, r, 0, nw - 2 * r, h, size, 0, 0xFFFF0000u, OVL_RIGHT | OVL_VCENTER);
    banner_text(&c, sp_unit() == 2 ? "MPH" : "KM/H", nw + r, h * 42 / 100, w - nw - 2 * r, h * 48 / 100, h * 40 / 100, 0, 0xFF00FF00u, OVL_LEFT | OVL_VCENTER);
    for (int i = 0; i < w * h; i++) { uint32_t p = t[i], q = (p >> 16 & 255) + (p >> 8 & 255); a[i] = (uint8_t)(q > 255 ? 255 : q); }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { int m = 0; for (int k = -r; k <= r; k++) if (x + k >= 0 && x + k < w && a[y * w + x + k] > m) m = a[y * w + x + k]; b[y * w + x] = (uint8_t)m; }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int e = 0; for (int k = -r; k <= r; k++) if (y + k >= 0 && y + k < h && b[(y + k) * w + x] > e) e = b[(y + k) * w + x];
        uint32_t p = t[y * w + x]; int n = (int)(p >> 16 & 255), u = (int)(p >> 8 & 255), f = n + u > 255 ? 255 : n + u, o = e * 200 / 255, al = f + o * (255 - f) / 255;
        if (!al) { px[y * w + x] = 0; continue; }
        int R = (n * 255 + u * 255) / al, G = (n * 255 + u * 176) / al, B = (n * 255 + u * 32) / al;
        px[y * w + x] = (uint32_t)al << 24 | (uint32_t)(R > 255 ? 255 : R) << 16 | (uint32_t)(G > 255 ? 255 : G) << 8 | (uint32_t)(B > 255 ? 255 : B);
    }
    return 1;
}
