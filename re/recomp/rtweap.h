/* What Road Trip's weapons do where the PS3 game has nothing like it (part of host.c, after rtmode.h). My own code, written after
 * how the Vita game behaves; all its numbers and effects come from the player's own files (the RTW list in the launcher's text).
 *
 * Six weapons are made from the PS3's straight missile (rtmode.h: their base) and get their own movement here: the boulder launcher
 * and its boulders, the phoenix, the ice bolt, the ice vortex and the snowball. The fireballs fly as on the PS3 and then stay and
 * burn. Every machine moves its copy; hits are found on the machine of whoever fired, and go to everyone with the game's own hit
 * message (0x624B58), its type RW_TYPE + the kind of hit.
 *
 * A hit keeps a similar hit state of the PS3 game (animations, sounds and the network know that number); its numbers in the game's
 * table are exchanged for Road Trip's while the game reads them, and what the PS3 doesn't have (swerving, side pushes, getting out
 * early by pressing buttons) is added after. */
#define RW_TYPE 100u
#define RW_END 99u
#define RW_TABLE 0x014F3FC8u      /* the hit states' numbers: 17 states a setting */
enum { RW_SEEDPOD, RW_BEE, RW_BOULDER, RW_FIREBALL, RW_PHOENIXFB, RW_ICE1, RW_ICE1P, RW_ICE2, RW_ICE3, RW_MINE1, RW_MINE2, RW_MINE3,
       RW_SHARED, RW_SONIC3 = RW_SHARED + 10, RW_HITS = RW_SHARED + 16 };   /* from RW_SHARED on: the 16 hit states both games have, in the PS3's order */
enum { RWK_NONE, RWK_LAUNCHER, RWK_BOULDER, RWK_FIREBALL, RWK_PHOENIX, RWK_BOLT, RWK_VORTEX, RWK_SNOWBALL, RWK_QUAKE };

/* ---- numbers and names: lines "Weapon.Setting=value" */
static const char *rw_text;
static const char *rw_find(const char *key) {
    size_t l = strlen(key); if (!rw_text) return NULL;
    for (const char *p = rw_text; (p = strstr(p, key)); p += l) if (p[-1] == '\n' && p[l] == '=') return p + l + 1;
    return NULL;
}
static float rw_num(const char *key, float other) { const char *p = rw_find(key); return p ? (float)atof(p) : other; }
static uint32_t rw_name(ctx_t *c, const char *key) {   /* an effect's id, 0: none */
    const char *p = rw_find(key), *e; if (!p || *p != '"' || !(e = strchr(p + 1, '"')) || e == p + 1 || e - p > 60) return 0;
    char s[64]; memcpy(s, p + 1, (size_t)(e - p - 1)); s[e - p - 1] = 0; ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; uint32_t id = rs_call(c, 0x001DA4D0u, gstrdup(s, strlen(s)), 0xFFFFFFFFu); *c = sv; return id;   /* (effects go by another hash than the names of weapons) */
}

/* ---- calls into the game; nothing of the caller's registers changes */
static uint32_t rw_call(ctx_t *c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f, float x) {
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 768) & ~(uint64_t)15; c->r[3] = a; c->r[4] = b; c->r[5] = d; c->r[6] = e; c->r[7] = f; c->f[1].d = x;
    call_guest(c, fn); uint32_t r = (uint32_t)c->r[3]; *c = sv; return r;
}
static uint32_t rw_comp(uint32_t obj, uint32_t at) { uint32_t id = ld_u32(at); return obj && id ? rp_comp_id(obj, id) : 0; }

/* ---- vectors, matrices (rows: forward, side, up, place), karts */
static void rw_get(uint32_t a, float *v, int n) { for (int i = 0; i < n; i++) v[i] = ld_f32(a + 4u * i); }
static void rw_put(uint32_t a, const float *v, int n) { for (int i = 0; i < n; i++) st_f32(a + 4u * i, v[i]); }
static float rw_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float rw_len(const float *a) { return sqrtf(rw_dot(a, a)); }
static float rw_dist(const float *a, const float *b) { float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; return rw_len(d); }
static int rw_unit(float *a) { float l = rw_len(a); if (!(l > 1e-5f)) return 0; for (int i = 0; i < 3; i++) a[i] /= l; return 1; }
static void rw_cross(const float *a, const float *b, float *o) { float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0]; o[0] = x; o[1] = y; o[2] = z; }
static void rw_look(float *m, const float *forward, const float *up, const float *place) {   /* the matrix that points forward, up as near to `up` as it can be */
    float f[3] = { forward[0], forward[1], forward[2] }, s[3], u[3]; if (!rw_unit(f)) { f[0] = 1; f[1] = f[2] = 0; }
    rw_cross(up, f, s); if (!rw_unit(s)) { float x[3] = { fabsf(f[0]) > .7f ? 0.f : 1.f, fabsf(f[0]) > .7f ? 1.f : 0.f, 0 }; rw_cross(x, f, s); rw_unit(s); }
    rw_cross(f, s, u); for (int i = 0; i < 3; i++) { m[i] = f[i]; m[4 + i] = s[i]; m[8 + i] = u[i]; m[12 + i] = place[i]; } m[3] = m[7] = m[11] = 0; m[15] = 1;
}
static void rw_turn(float *m, int a, int b, float angle) {   /* turns two of its rows into each other */
    float s = sinf(angle), k = cosf(angle); for (int i = 0; i < 3; i++) { float x = m[4 * a + i], y = m[4 * b + i]; m[4 * a + i] = x * k + y * s; m[4 * b + i] = y * k - x * s; }
}
#define RW_KARTS 16
static int rw_karts(uint32_t *k) {
    int n = 0; for (uint32_t p = ld_u32(0x014F3D08u + 4), g = 0; p >= 0x10000 && p != 0x014F3D08u && g < 40 && n < RW_KARTS; p = ld_u32(p + 4), g++) { uint32_t x = ld_u32(p - 0x20C + 0x120); if (x >= 0x10000) k[n++] = x; }
    return n;
}
static uint32_t rw_kart(uint32_t id) { uint32_t k[RW_KARTS]; int n = rw_karts(k); if (id == 0xFFFFFFFFu) return 0; for (int i = 0; i < n; i++) if (ld_u32(k[i] + 0xD8) == id) return k[i]; return 0; }
static void rw_kart_matrix(uint32_t k, float *m) { rw_get(k + 0xDC, m, 16); m[3] = m[7] = m[11] = 0; m[15] = 1; }

/* ---- a ray against the track: 4 what weapons stand on, 0x1A walls */
static int rw_ray(ctx_t *c, const float *from, const float *to, uint32_t layer, float *place, float *normal) {
    static uint32_t q; if (!q) q = gmalloc(0xD0) + 15 & ~15u;
    uint32_t w = ld_u32(0x00EFD03Cu); if (w < 0x10000) return 0;
    mem_zero(q, 0xC0); rw_put(q + 0x30, from, 3); rw_put(q + 0x40, to, 3); st_u32(q + 0x54, layer); st_f32(q + 0x70, 1); st_u32(q + 0x74, 0xFFFFFFFFu); st_u32(q + 0x80, 0xFFFFFFFFu);
    if (!(rw_call(c, 0x001C3A3Cu, w, q, 0, 0, 0, 0) & 0xFF)) return 0;
    if (place) rw_get(q, place, 3); if (normal) rw_get(q + 0xC, normal, 3); return 1;
}

/* ---- the track's middle line, as places with their distance from the start */
#define RW_LINE 4096
static struct { float p[3], d; } rw_line[RW_LINE + 1];
static int rw_lines; static float rw_lap;
static int rw_track(ctx_t *c) {
    static uint32_t curve, sum; static float first[3]; uint32_t v = rw_call(c, 0x0028B7E8u, 0, 0, 0, 0, 0, 0); int n = v >= 0x10000 ? ld_s16(v + 4) : 0; if (n < 4) return rw_lines = 0;
    static uint32_t out; if (!out) out = gmalloc(16);
    float p[3]; rw_call(c, 0x002106E0u, v, 0, out, 0, 0, 1.5f); rw_get(out, p, 3);
    if (rw_lines && curve == v && sum == (uint32_t)n && !memcmp(first, p, 12)) return 1;
    curve = v; sum = (uint32_t)n; memcpy(first, p, 12); int each = RW_LINE / n; if (each > 8) each = 8; if (each < 1) each = 1;
    float longest = 0; rw_lines = 0; rw_lap = 0;
    for (int i = 0; i < (n - 1) * each && rw_lines < RW_LINE; i++) {
        rw_call(c, 0x002106E0u, v, 0, out, 0, 0, (float)i / each); rw_get(out, p, 3);
        if (rw_lines) { float s = rw_dist(p, rw_line[rw_lines - 1].p); if (s < .01f) continue; rw_lap += s; if (s > longest) longest = s; }
        memcpy(rw_line[rw_lines].p, p, 12); rw_line[rw_lines++].d = rw_lap;
    }
    float s = rw_lines ? rw_dist(rw_line[0].p, rw_line[rw_lines - 1].p) : 0; memcpy(rw_line[rw_lines].p, rw_line[0].p, 12); rw_lap += s; rw_line[rw_lines].d = rw_lap;
    printf("[roadtrip] the track's line: %d knots, %d places, %.0f long, largest step %.1f, closes over %.1f\n", n, rw_lines, rw_lap, longest, s);
    if (rw_lines < 8 || rw_lap < 50) rw_lines = 0;
    return rw_lines > 0;
}
static float rw_along(const float *p, float *off) {   /* how far along the line a place is */
    float best = 1e30f, d = 0; for (int i = 0; i < rw_lines; i++) {
        const float *a = rw_line[i].p, *b = rw_line[i + 1].p; float s[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, r[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] }, l = rw_dot(s, s), t = l > 0 ? rw_dot(r, s) / l : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t; for (int k = 0; k < 3; k++) r[k] -= t * s[k]; float q = rw_dot(r, r); if (q < best) { best = q; d = rw_line[i].d + t * (rw_line[i + 1].d - rw_line[i].d); }
    }
    if (off) *off = sqrtf(best); return d;
}
static float rw_wrap(float d) { d = fmodf(d, rw_lap); return d < 0 ? d + rw_lap : d; }
static void rw_line_at(float d, float *m) {   /* the line's matrix there */
    d = rw_wrap(d); int a = 0, b = rw_lines; while (b - a > 1) { int k = (a + b) / 2; if (rw_line[k].d <= d) a = k; else b = k; }
    const float *p = rw_line[a].p, *q = rw_line[a + 1].p; float l = rw_line[a + 1].d - rw_line[a].d, t = l > 0 ? (d - rw_line[a].d) / l : 0, f[3], x[3], up[3] = { 0, 0, 1 };
    for (int i = 0; i < 3; i++) { f[i] = q[i] - p[i]; x[i] = p[i] + t * f[i]; } rw_look(m, f, up, x);
}

/* ---- effects: at a fixed place, on a kart, or on one of the weapons below; they can turn, and end by themselves */
#define RW_FX 160
typedef struct { uint32_t node, handle, kart, owner; float m[16], spin, angle, left, wait, after; uint32_t id; int on, fixed; } rw_fx_t;
static rw_fx_t rw_fx[RW_FX];
static void rw_fx_place(ctx_t *c, rw_fx_t *x) {
    static uint32_t gm; if (!gm) gm = gmalloc(80) + 15 & ~15u;
    float m[16]; memcpy(m, x->m, 64);
    if (x->kart) { float k[16]; rw_kart_matrix(x->kart, k); for (int i = 0; i < 3; i++) k[12 + i] += x->m[12] * k[i] + x->m[13] * k[4 + i] + x->m[14] * k[8 + i]; memcpy(m, k, 64); }
    if (x->spin != 0) rw_turn(m, 0, 1, x->angle);
    rw_put(gm, m, 16); rw_call(c, 0x001B3C3Cu, x->node, gm, 0, 0, 0, 0); if (ld_u32(x->node + 0x78) & 1) rw_call(c, 0x001B3DCCu, x->node, 0, 0, 0, 0, 0);
}
static void rw_fx_stop(ctx_t *c, rw_fx_t *x) {
    if (x->handle != 0xFFFFFFFFu) rw_call(c, 0x0022AD20u, 0x01443A38u, x->handle, 0, 0, 0, 0);
    x->handle = 0xFFFFFFFFu; x->on = 0;
}
/* m: where (for one on a kart only the last row counts, in the kart's own directions); kart: rides on it; owner: 0, or what ends it; life: seconds, 0 until
 * it is stopped; wait: starts later */
static int rw_effect(ctx_t *c, uint32_t id, const float *m, uint32_t kart, uint32_t owner, float spin, float life, float wait) {
    if (!id) return -1;
    int i = 0; while (i < RW_FX && rw_fx[i].on) i++; if (i == RW_FX) return -1;
    rw_fx_t *x = &rw_fx[i]; uint32_t node = x->node;
    if (!node) { node = gmalloc(0x140) + 15 & ~15u; mem_zero(node, 0x130); rw_call(c, 0x001B4584u, node, 0x271B3226u, 0, 0x0142D254u, 0, 0); }
    memset(x, 0, sizeof *x); x->node = node; x->on = 1; x->id = id; x->kart = kart; x->owner = owner; x->spin = spin; x->left = life; x->wait = wait; x->handle = 0xFFFFFFFFu;
    static const float one[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; memcpy(x->m, m ? m : one, 64);
    rw_fx_place(c, x); if (wait <= 0) x->handle = rw_call(c, 0x0022A914u, 0x01443A38u, id, node, 0, 0, 0);
    static int esaid; if (x->handle == 0xFFFFFFFFu && wait <= 0 && esaid++ < 40) printf("[roadtrip] no effect %08x\n", id);
    return i;
}
static void rw_effect_size(ctx_t *c, uint32_t id, const float *place, const float *normal, float life, float size) {   /* one that plays once */
    float up[3] = { 0, 0, 1 }, f[3], m[16]; if (normal && rw_len(normal) > .1f) memcpy(up, normal, 12);
    f[0] = 1 - up[0] * up[0]; f[1] = -up[0] * up[1]; f[2] = -up[0] * up[2]; if (rw_len(f) < .1f) { f[0] = -up[1] * up[0]; f[1] = 1 - up[1] * up[1]; f[2] = -up[1] * up[2]; }
    rw_look(m, f, up, place); for (int i = 0; i < 12; i++) m[i] *= size; rw_effect(c, id, m, 0, 0, 0, life, 0);
}
static void rw_effect_at(ctx_t *c, uint32_t id, const float *place, const float *normal, float life) { rw_effect_size(c, id, place, normal, life, 1); }
static void rw_fx_end(ctx_t *c, uint32_t owner) { if (owner) for (int i = 0; i < RW_FX; i++) if (rw_fx[i].on && rw_fx[i].owner == owner) {
    if (rw_fx[i].after > 0 && rw_fx[i].kart) { rw_fx[i].left = rw_fx[i].after; rw_fx[i].after = 0; rw_fx[i].owner = 0; } else rw_fx_stop(c, &rw_fx[i]); } }   /* after: goes on that long */
static void rw_fx_tick(ctx_t *c, float dt) {
    for (int i = 0; i < RW_FX; i++) {
        rw_fx_t *x = &rw_fx[i]; if (!x->on) continue;
        if (x->wait > 0) { if ((x->wait -= dt) > 0) continue; rw_fx_place(c, x); x->handle = rw_call(c, 0x0022A914u, 0x01443A38u, x->id, x->node, 0, 0, 0); continue; }
        if (x->left > 0 && (x->left -= dt) <= 0) { rw_fx_stop(c, x); continue; }
        x->angle += x->spin * dt; if (x->kart || x->spin != 0) rw_fx_place(c, x);
    }
}

/* ---- all numbers, read once */
static struct {
    float hit[RW_HITS][24];
    struct { float n, ahead_min, ahead_max, aim, found, first, each, height, clear, speed, tilt, emit; uint32_t base, launch, cloud, boulder; } la;
    struct { float bounces, fuse, own, gravity, radius, restitution, friction, spin, trigger, stars, sway_time, sway; uint32_t hit, crumble, bounce, rolling, star; } bo;
    struct { float flight, dist, tolerance, linger, own, trigger; uint32_t hit, moving, still, star; } fb;
    struct { float speed, ramp, low, high, rise, max, fall, delay, each, before, count, group_r, group_n, above, small, scale_time, off[10][2], group[12][2], tilt_up, tilt, tilt_f, tilt_a; uint32_t self, target, die; } ph;
    struct { float radius, time, crater, crater_time, ball, kart, stars, size, crater_size; uint32_t trail, target, cloud, hit, fire, decal; } pf;
    uint32_t burn[2][2], mine2[3]; float mine2_spin[3];   /* a kart on fire: by a fireball, by the phoenix; the player's, the others' */
    struct { float offset[3], speed[3], puddle_time, puddle, gravity, low_g, high_g, bounce, restitution, low, ray, radius, kart; uint32_t beam, patch, engine, tire, blocked; } bolt;
    struct { float fuse, radius, spin_base, spin_bias, trigger, up, spin[3], stars; uint32_t base[3], end, wall, kart, hit[2]; } vo;
    struct { float fuse, radius, cancel, cancel_after, bias, sink, trigger, up; uint32_t end, rolling, star, snow; } sn;
    struct { float ahead_min, ahead_max, found, height, off[5], apart, inner, outer, time, each; uint32_t fly, pulse; } qu;
    uint32_t seed[3];
} rw;
static const char *const rw_hit_names[RW_HITS] = { "SEEDPOD", "BEE", "BOULDER", "FIREBALL", "PHOENIXFB", "ICE1", "ICE1P", "ICE2", "ICE3", "MINE1", "MINE2", "MINE3",
    "SLIDE", "INAIR", "EXPLOSION", "CRUSHED", "NOTRACTION", "BOLT1", "BOLT2", "BOLT3", "SONIC1", "SONIC2", "SONIC3", "GUN1", "GUN2", "GUN3", "STALLED", "ONFIRE" };
static const char *const rw_hit_as[RW_HITS] = { "NOTRACTIONSLIDE", "STUNNEDSLIDE", "CRUSHED", "ONFIRE", "ONFIRE", "NOTRACTIONSLIDE", "NOTRACTIONSLIDE", "SONIC_LEVEL2", "KNOCKEDINAIR", "EXPLOSION", "STALLED", "GUN_LEVEL2",
    "STUNNEDSLIDE", "KNOCKEDINAIR", "EXPLOSION", "CRUSHED", "NOTRACTIONSLIDE", "ELECTROCUTED", "ELECTROCUTED_LEVEL2", "ELECTROCUTED_LEVEL3", "SONIC_LEVEL1", "SONIC_LEVEL2", "SONIC_LEVEL3", "GUN_LEVEL1", "GUN_LEVEL2", "GUN_LEVEL3", "STALLED", "ONFIRE" };
static uint32_t rw_hit_state[RW_HITS];
enum { RWH_Pods, RWH_Gas, RWH_Friction, RWH_Lock, RWH_Duration, RWH_MinVelocity, RWH_MinDuration, RWH_Up, RWH_Explode, RWH_Counter, RWH_Invincible, RWH_Race, RWH_DistOwner, RWH_DistMax, RWH_TABLE,
       RWH_Swerve = RWH_TABLE, RWH_SwerveF, RWH_Side, RWH_Yaw, RWH_MaxStuns, RWH_Quick, RWH_N };
static int rw_ready;
static void rw_read(ctx_t *c, char *text) {   /* from rtmode.h, when the weapons are read */
    static int done; if (done || !text) return; done = 1;
    char *a = strstr(text, "--[[RTW\n"); if (!a) { printf("[roadtrip] an older launcher's weapons: the PS3's code for all of them\n"); return; }
    rw_text = a + 8;
    static const char *const names[RWH_N] = { "WeaponPodsLost", "GasBrakeAmt", "TireFriction", "LockSteering", "Duration", "MinVelocity", "MinDuration", "UpImpulse", "ExplodeKart", "CounterBoost", "InvicibleDur", "RacePosDurAdd",
        "DistOwnerDurAdd", "MaxDistDurAdd", "SwerveSteeringAm", "SwerveSteeringFr", "SideImpulse", "YRotImpulse", "MaxStuns", "QuickExitCount" };
    char k[64]; int bad = 0;
    for (int h = 0; h < RW_HITS; h++) {
        for (int i = 0; i < RWH_N; i++) { snprintf(k, sizeof k, "Hit%d.%s", h, names[i]); if (!rw_find(k)) bad++; rw.hit[h][i] = rw_num(k, 0); }
        snprintf(k, sizeof k, "eSTUNSTATE_%s", rw_hit_as[h]); ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; uint32_t id = rt_id(c, k); *c = sv;
        static uint32_t cell; if (!cell) cell = gmalloc(64); mem_zero(cell, 64); st_u32(cell + 0x14, id); rw_hit_state[h] = rw_call(c, 0x005DF5B8u, cell, 0, 0, 0, 0, 0);
    }
#define N(f, key, other) rw.f = rw_num(key, other)
#define E(f, key) rw.f = rw_name(c, key)
#define L "NatureBoulderLauncher."
    N(la.n, L "AmmoCount", 7); N(la.ahead_min, L "DistAheadMin", 180); N(la.ahead_max, L "DistAheadMax", 350); N(la.aim, L "DistAheadAim", -15); N(la.found, L "DistAheadSuccessOffset", 135); N(la.first, L "InitialLaunchDelay", .75f);
    N(la.each, L "LaunchDelay", .3f); N(la.height, L "MaxLaunchHeight", 2.4f); N(la.clear, L "LaunchHeadClearance", 3); N(la.speed, L "LaunchSpeed", -80); N(la.tilt, L "LaunchTilt", -40); N(la.emit, L "EmitEffectDelay", .3f);
    E(la.base, L "BaseEffectName"); E(la.launch, L "LaunchEffectName"); E(la.cloud, L "LaunchEffectNameMov"); { ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; rw.la.boulder = rt_id(c, "NatureBoulder"); *c = sv; }
#undef L
#define L "NatureBoulder."
    N(bo.bounces, L "MaxBounces", 4); N(bo.fuse, L "FuseTime", 3); N(bo.own, L "InvincibleTime", 10); N(bo.gravity, L "Gravity", 120); N(bo.radius, L "Radius", 2); N(bo.restitution, L "Restitution", .9f); N(bo.friction, L "Friction", .1f);
    N(bo.spin, L "RotationSpeed.y", -6); N(bo.trigger, L "TriggerRadius", 2); N(bo.stars, L "StarsFXRotationSpeed", -2); N(bo.sway_time, L "SideToSideTime", 1.5f); N(bo.sway, L "SideToSideVariance", .15f);
    E(bo.hit, L "ExplosionEffect"); E(bo.crumble, L "CrumbleEffect"); E(bo.bounce, L "GroundImpactEffect"); E(bo.rolling, L "RollingEffect"); E(bo.star, L "ChassisEffectAI");
#undef L
#define L "Fireball."
    N(fb.flight, L "FlightTimeMin", 2); N(fb.dist, L "LingerSplineDist", 6); N(fb.tolerance, L "FlightTimeTolerance", 2); N(fb.linger, L "LingerTime", 3); N(fb.own, L "InvincibleTime", .8f); N(fb.trigger, L "TriggerRadius", 1.25f);
    E(fb.hit, L "ExplosionEffect"); E(fb.moving, L "SmokeMoving"); E(fb.still, L "SmokeStationary"); E(burn[0][0], L "ChassisEffectPlayer"); E(burn[0][1], L "ChassisEffectAI");
    for (int i = 0; i < 3; i++) { snprintf(k, sizeof k, "Mine2.HitEffectName%d", i + 1); rw.mine2[i] = rw_name(c, k); snprintf(k, sizeof k, "Mine2.HitFXSpinRate%d", i + 1); rw.mine2_spin[i] = rw_num(k, 0); }
#undef L
#define L "FirePhoenix."
    N(ph.speed, L "Speed", 300); N(ph.ramp, L "SpeedRampTime", 1.5f); N(ph.low, L "InitialHeight", 1); N(ph.high, L "MaxHeight", 12.5f); N(ph.rise, L "HeightRampTime", .75f); N(ph.max, L "MaxDist", 1200); N(ph.fall, L "FireballTimeToTarget", .625f);
    N(ph.delay, L "InitialTargettingDelay", .75f); N(ph.each, L "ConsecutiveTargettingDelay", .075f); N(ph.before, L "FiringDistOffset", 21.25f); N(ph.count, L "NumFireballs", 9); N(ph.group_r, L "GroupRadius", 25); N(ph.group_n, L "GroupNumFireballs", 12);
    N(ph.above, L "TargetHeightAboveTrack", .375f); N(ph.small, L "InitialScale", .1f); N(ph.scale_time, L "ScaleTime", 1.5f); N(ph.tilt_up, L "AscentTilt", -75); N(ph.tilt, L "AscendedTilt", 22.5f); N(ph.tilt_f, L "TiltOscillationFreq", .6f); N(ph.tilt_a, L "TiltOscillationAmplitude", 20);
    for (int i = 0; i < 10; i++) for (int j = 0; j < 2; j++) { snprintf(k, sizeof k, L "TargetOffset%d.%c", i, "xy"[j]); rw.ph.off[i][j] = rw_num(k, 0) + (j ? rw_num(L "TargetOffsetY", 0) : 0); }
    for (int i = 0; i < 12; i++) for (int j = 0; j < 2; j++) { snprintf(k, sizeof k, L "GroupTargetOffset%d.%c", i, "xy"[j]); rw.ph.group[i][j] = rw_num(k, 0) + (j ? rw_num(L "GroupTargetOffsetY", 0) : 0); }
    E(ph.self, L "PhoenixEffect"); E(ph.die, L "DieEffect"); E(ph.target, L "TargetEffect");
#undef L
#define L "FirePhoenixFireball."
    N(pf.radius, L "ExplosionRadius", 1.75f); N(pf.time, L "ExplosionDuration", 2); N(pf.crater, L "CraterRadius", 1.75f); N(pf.crater_time, L "CraterDuration", 2); N(pf.ball, L "FireballRadius", 1.75f); N(pf.kart, L "KartRadius", .6625f); N(pf.stars, L "StarsFXRotationSpeed", -2); N(pf.size, L "ExplosionEffectScale", .075f); N(pf.crater_size, L "CraterEffectScale", 1.75f);
    E(pf.trail, L "TrailEffect"); E(pf.target, L "TargetEffect"); E(pf.cloud, L "CloudEffect"); E(pf.hit, L "ExplosionEffect"); E(pf.fire, L "CraterFireEffect"); E(pf.decal, L "CraterDecalEffect"); E(burn[1][0], L "ChassisEffectPlayer"); E(burn[1][1], L "ChassisEffectAI");
#undef L
#define L "IceBolt."
    for (int j = 0; j < 3; j++) { snprintf(k, sizeof k, L "SprayOffset.%c", "xyz"[j]); rw.bolt.offset[j] = rw_num(k, 0); snprintf(k, sizeof k, L "SpraySpeed.%c", "xyz"[j]); rw.bolt.speed[j] = rw_num(k, 0); }
    N(bolt.puddle_time, L "PuddleDuration", 1.5f); N(bolt.puddle, L "PuddleRadius", 2.2f); N(bolt.gravity, L "Gravity", 100); N(bolt.low_g, L "LowAltGravity", 50); N(bolt.high_g, L "HighAltGravity", 200); N(bolt.bounce, L "BounceDist", 80);
    N(bolt.restitution, L "Restitution", .8f); N(bolt.low, L "LowHeight", 1.5f); N(bolt.ray, L "AltRayCastLength", 6); N(bolt.radius, L "IceBoltRadius", 1.5f); N(bolt.kart, L "KartRadius", .6625f);
    E(bolt.beam, L "SprayEffect"); E(bolt.patch, L "PuddleDecalEffect"); E(bolt.engine, L "AttackEffect"); E(bolt.tire, L "TireEffect"); E(bolt.blocked, L "PlayerShieldHitEffect");
#undef L
#define L "IceVortex."
    N(vo.fuse, L "FuseTime", 10); N(vo.radius, L "Radius", .9f); N(vo.spin_base, L "RotationSpeedBase", .1f); N(vo.spin_bias, L "RotationSpeedBias", .4f); N(vo.trigger, L "TriggerRadius", 4); N(vo.up, L "SpeedUp", 30); N(vo.stars, L "StarsFXRotationSpeed", -2);
    for (int i = 0; i < 3; i++) { snprintf(k, sizeof k, L "BaseEffect%d", i + 1); rw.vo.base[i] = rw_name(c, k); snprintf(k, sizeof k, L "BaseEffect%dSpinRate", i + 1); rw.vo.spin[i] = rw_num(k, 0); }
    E(vo.end, L "CrumbleEffect"); E(vo.wall, L "WallImpactEffect"); E(vo.kart, L "AttachedHitEffectName"); E(vo.hit[0], L "PlayerHitEffectName"); E(vo.hit[1], L "AIHitEffectName");
#undef L
#define L "IceSnowball."
    N(sn.fuse, L "FuseTime", 10); N(sn.radius, L "Radius", 1.7f); N(sn.cancel, L "CancelSpeed", 5); N(sn.cancel_after, L "SpeedCrumbleTimeMin", 2); N(sn.bias, L "RotationSpeedBias", .8f); N(sn.sink, L "SinkInPercent", 5); N(sn.trigger, L "TriggerRadius", 4); N(sn.up, L "SpeedUp", 45);
    E(sn.end, L "CrumbleEffect"); E(sn.rolling, L "RollingEffect"); E(sn.star, L "PlayerHitEffectName"); E(sn.snow, L "PlayerHitEffectName2");
#undef L
#define L "SonicQuake."
    N(qu.ahead_min, L "DistAheadMin", 182.5f); N(qu.ahead_max, L "DistAheadMax", 350); N(qu.found, L "DistAheadSuccessOffset", 75); N(qu.height, L "LaunchHeight", 1.5f); N(qu.apart, L "Separation", 40); N(qu.inner, L "InnerRadius", 1.75f);
    N(qu.outer, L "OuterRadius", 8); N(qu.time, L "MaxActiveTime", 7); N(qu.each, L "TimeBetweenPulseEffects", .2f); E(qu.fly, L "LaunchEffectNameMov"); E(qu.pulse, L "PulseEffect");
    for (int i = 0; i < 5; i++) { snprintf(k, sizeof k, L "LaunchOffset%d", i + 1); rw.qu.off[i] = rw_num(k, 0); }
#undef L
    for (int i = 0; i < 3; i++) { snprintf(k, sizeof k, "NatureSeedPod.AttackEffect%d", i + 1); rw.seed[i] = rw_name(c, k); }
#undef N
#undef E
    rw_ready = !bad; printf("[roadtrip] Road Trip's ways: %s (states", bad ? "hit numbers missing, off" : "read"); for (int h = 0; h < RW_HITS; h++) printf(" %s=%u", rw_hit_names[h], rw_hit_state[h]); printf(")\n");
}

/* ================================================================ hits */
static __thread int rw_next = -1;           /* the hit being given: which of Road Trip's, -1 the game's own */
static struct { uint32_t comp, kart, vehicle; int hit, count, sign; float time, press, wait; unsigned pad; int steer; } rw_who[RW_KARTS];
static uint32_t rw_pad_state(uint32_t kart);
static int rw_who_of(uint32_t kart) {
    int free = -1; for (int i = 0; i < RW_KARTS; i++) { if (rw_who[i].kart == kart) return i; if (free < 0 && !rw_who[i].kart) free = i; }
    if (free < 0) { uint32_t k[RW_KARTS]; int n = rw_karts(k); for (int i = 0; i < RW_KARTS && free < 0; i++) { int j = 0; while (j < n && k[j] != rw_who[i].kart) j++; if (j == n) free = i; } }   /* one of the race before */
    if (free >= 0) { memset(&rw_who[free], 0, sizeof rw_who[0]); rw_who[free].kart = kart; rw_who[free].hit = -1; }
    return free;
}
/* Road Trip's numbers in the table's column, or the game's back */
static void rw_column(int hit, uint32_t *keep, int in) {
    static const uint32_t at[RWH_TABLE] = { 0, 0x44, 0x88, 0xCC, 0x110, 0x154, 0x198, 0x1DC, 0x220, 0x264, 0x2A8, 0x2EC, 0x330, 0x374 };
    uint32_t t = RW_TABLE + 4 * rw_hit_state[hit];
    for (int i = 0; i < RWH_TABLE; i++) { if (in) { keep[i] = ld_u32(t + at[i]); st_f32(t + at[i], rw.hit[hit][i]); } else st_u32(t + at[i], keep[i]); }
}
static void rw_push(ctx_t *c, uint32_t comp, const float *v, int turn) {
    static uint32_t g; if (!g) g = gmalloc(16); uint32_t m = ld_u32(comp + 0x118); if (m < 0x10000) return;
    rw_put(g, v, 3); rw_call(c, turn ? 0x005BBC14u : 0x005BB4F8u, m - 4, g, 0, 0, 0, 0);
}
static void rw_hit_effects(ctx_t *c, int hit, uint32_t kart, int count) {
    uint32_t own = kart ^ 0x80000000u; int other = ld_u32(kart + 0x50) != 1; rw_fx_end(c, own); float up[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1 };
    switch (hit) {
    case RW_SEEDPOD: rw_effect(c, rw.seed[count > 3 ? 2 : count - 1], NULL, kart, own, 0, 0, 0); break;
    case RW_BOULDER: rw_effect(c, rw.bo.star, up, kart, own, rw.bo.stars, 0, 0); break;
    case RW_FIREBALL: case RW_PHOENIXFB: { int i = rw_effect(c, rw.burn[hit == RW_PHOENIXFB][other], NULL, kart, own, 0, 0, 0); if (i >= 0) rw_fx[i].after = .3f; break; }
    case RW_MINE2: if (rw_next == RW_MINE2) for (int i = 0; i < 3; i++) rw_effect(c, rw.mine2[i], NULL, kart, own, rw.mine2_spin[i], 0, 0); break;   /* (not the puddle) */
    case RW_ICE1: case RW_ICE1P: rw_effect(c, rw.bolt.engine, NULL, kart, own, 0, 0, 0); rw_effect(c, rw.bolt.tire, NULL, kart, own, 0, 0, 0); break;
    case RW_ICE2: rw_effect(c, rw.vo.hit[other], up, kart, own, rw.vo.stars, 0, 0); rw_effect(c, rw.vo.kart, NULL, kart, own, 0, 0, 0); break;
    case RW_ICE3: if (!other) rw_effect(c, rw.sn.star, up, kart, own, 0, 0, 0); rw_effect(c, rw.sn.snow, NULL, kart, own, 0, 0, 0); break;
    }
}
/* 0x5DAC80 (hit component, state, attacker, pods lost or -1, force): a kart is hit */
void f_005dac80_orig(ctx_t *restrict c);
void native_rw_hit(ctx_t *restrict c) {
    int hit = rw_next; if (hit < 0 && (uint32_t)c->lr == 0x00621484u) hit = RW_MINE2;   /* the puddle the third mine leaves */
    if (hit < 0 && rt_active && ARG32(1) >= 1 && ARG32(1) <= 16) { hit = RW_SHARED + (int)ARG32(1) - 1; if (rw_hit_state[hit] != ARG32(1)) hit = -1; }   /* the weapons and accidents of both games, with Road Trip's numbers */
    uint32_t comp = ARG32(0), kart = ld_u32(comp + 0x154); int w = hit >= 0 && rw_ready && rt_active && kart >= 0x10000 ? rw_who_of(kart) : -1;
    if (w < 0) { if (rt_active && rw_ready && kart >= 0x10000 && !ld_u32(kart + 0x2F4)) for (int i = 0; i < RW_KARTS; i++) if (rw_who[i].kart == kart) rw_who[i].hit = -1;
        uint32_t want = ARG32(1), lr = (uint32_t)c->lr; int other = rt_active && kart >= 0x10000 && !ld_u32(kart + 0x2F4); f_005dac80_orig(c);
        static int said; if (other && said++ < 200) printf("[roadtrip] hit of the game's own on kart %u (kind %u): state %u wanted, %u now, from %06x\n", ld_u32(kart + 0xD8), ld_u32(kart + 0x50), want, ld_u32(kart + 0x2F4), lr); return; }
    uint32_t was = ld_u32(kart + 0x2F4);
    if ((was || ld_u8(kart + 0x490)) && hit >= RW_SHARED && rw_next < 0) {   /* the game decides whether it counts now */
        uint32_t had[RWH_TABLE]; rw_column(hit, had, 1); f_005dac80_orig(c); rw_column(hit, had, 0); if (ld_u32(kart + 0x2F4) != was) { rw_who[w].hit = -1; rw_fx_end(c, kart ^ 0x80000000u); } return;
    }
    if (was || ld_u8(kart + 0x490)) {   /* again while it lasts: only counted, no longer */
        if (was && rw_who[w].hit == hit && rw_who[w].count < (int)rw.hit[hit][RWH_MaxStuns]) { rw_who[w].count++; rw_hit_effects(c, hit, kart, rw_who[w].count); }
        return;
    }
    uint32_t keep[RWH_TABLE]; c->r[4] = rw_hit_state[hit]; rw_column(hit, keep, 1);
    uint32_t up = RW_TABLE + 4 * rw_hit_state[hit] + 0x1DC; st_f32(up, fabsf(rw.hit[hit][RWH_Up])); ctx_t sv = *c; f_005dac80_orig(c); st_f32(up, rw.hit[hit][RWH_Up]); ctx_t end = *c; *c = sv;
    rw_column(hit, keep, 0);
    int mine = ld_u32(kart + 0x2F4) != 0; rw_who[w].comp = comp; rw_who[w].hit = hit; rw_who[w].count = 1; rw_who[w].time = 0; rw_who[w].press = rw.hit[hit][RWH_Quick]; rw_who[w].wait = 0; rw_who[w].pad = 0xFFFF; rw_who[w].steer = 0;
    static uint32_t dice = 0x2545F491u; dice = dice * 1664525u + 1013904223u; int sign = dice >> 16 & 1 ? 1 : -1; rw_who[w].sign = sign;
    if (mine) {
        float m[16]; rw_kart_matrix(kart, m); float s = fabsf(rw.hit[hit][RWH_Side]) * (float)sign, y = fabsf(rw.hit[hit][RWH_Yaw]);
        if (s != 0) { float v[3] = { m[4] * s, m[5] * s, m[6] * s }; rw_push(c, comp, v, 0); }
        if (y != 0) { float v[3] = { y * .7f, y * .3f, y * 10 * (float)sign }; rw_push(c, comp, v, 1); }
    }
    rw_hit_effects(c, hit, kart, 1);
    static int said; if (said++ < 300) printf("[roadtrip] hit %s on kart %u (kind %u): %s, state %u, ends after %.2f\n", rw_hit_names[hit], ld_u32(kart + 0xD8), ld_u32(kart + 0x50), mine ? "given here" : "its own machine's", ld_u32(kart + 0x2F4), ld_f32(comp + 0x2EC));
    *c = end;
}
/* 0x5DD770 (hit component, dt): a hit lasts */
void f_005dd770_orig(ctx_t *restrict c);
void native_rw_hit_frame(ctx_t *restrict c) {
    uint32_t comp = ARG32(0), kart = rt_active ? ld_u32(comp + 0x154) : 0; int w = -1; if (kart >= 0x10000 && rw_ready) for (int i = 0; i < RW_KARTS; i++) if (rw_who[i].kart == kart && rw_who[i].hit >= 0) w = i;
    if (w < 0) { f_005dd770_orig(c); return; }
    float dt = (float)c->f[1].d; int hit = rw_who[w].hit; const float *h = rw.hit[hit]; uint32_t state = ld_u32(kart + 0x2F4); rw_who[w].time += dt;
    if (state != rw_hit_state[hit]) {   /* over; another machine's kart shows its state a little later */
        f_005dd770_orig(c); if (state || rw_who[w].time > h[RWH_Duration] + 1 || ld_u32(kart + 0x50) != 2) { rw_who[w].hit = -1; rw_fx_end(c, kart ^ 0x80000000u); }
        return;
    }
    if (ld_u32(kart + 0x50) == 1 && rw_who[w].press > 0) {   /* out of it early: a button counts one, turning the stick the other way half */
        unsigned p = rw_pad_state(kart), n = p & ~rw_who[w].pad & 0xF0; float less = 0; int st = p >> 16 & 1 ? -1 : p >> 17 & 1 ? 1 : 0;
        rw_who[w].pad = p & 0xFFFF; for (; n; n &= n - 1) less += 1; if (st && st == -rw_who[w].steer) less += .5f; if (st) rw_who[w].steer = st;
        if (less > 0 && (rw_who[w].press -= less) <= .1f) {
            st_f32(comp + 0x224, 1e4f); static uint32_t done; static int first = 1; if (first) { first = 0; done = rw_name(c, "Fireball.StunQuickExitCompletedEffect"); }
            rw_effect(c, done, NULL, kart, 0, 0, 2, 0); static int said; if (said++ < 10) printf("[roadtrip] out of %s after %.2f s by pressing\n", rw_hit_names[hit], rw_who[w].time);
        }
    }
    float t = ld_f32(comp + 0x224) + dt; uint32_t keep[RWH_TABLE]; rw_column(hit, keep, 1); ctx_t sv = *c; f_005dd770_orig(c); ctx_t end = *c; *c = sv; rw_column(hit, keep, 0);
    if (!ld_u32(kart + 0x2F4)) { rw_who[w].hit = -1; rw_fx_end(c, kart ^ 0x80000000u); *c = end; return; }
    if (ld_u32(kart + 0x50) != 2 && (h[RWH_Up] < 0 || h[RWH_Side] < 0 || h[RWH_Yaw] < 0)) {   /* pushes that go on */
        float m[16], v[3], o[3]; rw_kart_matrix(kart, m); rw_get(kart + 0x304, v, 3);
        if (h[RWH_Up] < 0 && t < h[RWH_MinDuration]) { for (int i = 0; i < 3; i++) o[i] = m[i] - m[8 + i] * h[RWH_Up] * dt; rw_push(c, comp, o, 0); }
        if (h[RWH_Side] < 0 && t < h[RWH_MinDuration]) { float s = -h[RWH_Side] * dt * (rw_dot(v, m + 4) < 0 ? -1.f : 1.f); for (int i = 0; i < 3; i++) o[i] = m[4 + i] * s; rw_push(c, comp, o, 0); }
        if (h[RWH_Yaw] < 0 && t < h[RWH_MinDuration] * 1.1f) {
            float d[3] = { v[0], v[1], v[2] }; int stop = t > .909f * h[RWH_MinDuration] && rw_unit(d) && rw_dot(d, m) > .707f; float y = -h[RWH_Yaw] * dt;
            if (!stop) { o[0] = y * .7f; o[1] = y * .3f; o[2] = y * 10 * (float)rw_who[w].sign; rw_push(c, comp, o, 1); }
        }
    }
    *c = end;
}
/* 0x80A7D0 (vehicle, input): what a hit does to the controls */
void f_0080a7d0_orig(ctx_t *restrict c);
static void rw_vehicle(uint32_t kart, uint32_t v);
void native_rw_controls(ctx_t *restrict c) {
    uint32_t v = ARG32(0), in = ARG32(1), k = rt_active && rw_ready && v ? ld_u32(v + 0x488) : 0;
    if (k < 0x10000) { f_0080a7d0_orig(c); return; }
    uint32_t kart = k - 0xDC; rw_vehicle(kart, v); int w = -1; for (int i = 0; i < RW_KARTS; i++) if (rw_who[i].kart == kart && rw_who[i].hit >= 0) w = i;
    if (w < 0 || ld_u32(k + 0x218) != rw_hit_state[rw_who[w].hit]) { f_0080a7d0_orig(c); return; }
    int hit = rw_who[w].hit; uint32_t keep[RWH_TABLE]; rw_column(hit, keep, 1); f_0080a7d0_orig(c); rw_column(hit, keep, 0);
    const float *h = rw.hit[hit]; if (h[RWH_Swerve] != 0) { float s = h[RWH_Swerve] * sinf(6.2831853f * h[RWH_SwerveF] * rw_who[w].time); st_f32(in + 8, s); st_f32(k + 0x280, s); }
}

/* ================================================================ the weapons */
typedef struct { uint32_t think, item, obj; int kind, state, count, bounces, fx, fx2, emit; uint32_t mask; float age, m[16], v[3], d, speed, height, dist, wait, turn, last, last_fx, up, gravity, puddle; float cool[RW_KARTS], to[16]; int over, sent, frames; } rw_item_t;
#define RW_ITEMS 64
static rw_item_t rw_items[RW_ITEMS];
static struct { uint32_t obj; int kind, hit; float at; } rw_made[96]; static int rw_made_at; static float rw_time;
static int rw_kind_of(const char *n, int *hit) {
    static const struct { const char *n; int kind, hit; } all[] = {
        { "NatureSeedPod", 0, RW_SEEDPOD }, { "NatureBeeSwarm", 0, RW_BEE }, { "NatureBoulderLauncher", RWK_LAUNCHER, -1 }, { "NatureBoulder", RWK_BOULDER, RW_BOULDER }, { "Fireball", RWK_FIREBALL, RW_FIREBALL }, { "Fireballs", RWK_FIREBALL, RW_FIREBALL },
        { "FirePhoenix", RWK_PHOENIX, RW_PHOENIXFB }, { "IceBolt", RWK_BOLT, RW_ICE1 }, { "IceVortex", RWK_VORTEX, RW_ICE2 }, { "IceSnowball", RWK_SNOWBALL, RW_ICE3 }, { "Mine1", 0, RW_MINE1 }, { "Mine2", 0, RW_MINE2 }, { "Mine3", 0, RW_MINE3 }, { "ToxicTrap", 0, RW_MINE3 }, { "Rt_SonicQuake", RWK_QUAKE, RW_SONIC3 } };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) if (!strcmp(all[i].n, n)) { *hit = all[i].hit; return all[i].kind; }
    *hit = -1; return 0;
}
static void rw_note_made(uint32_t obj, const char *name) { int h, k = rw_kind_of(name, &h); if (obj < 0x10000) return; rw_made_at = (rw_made_at + 1) % 96; rw_made[rw_made_at].obj = obj; rw_made[rw_made_at].kind = k; rw_made[rw_made_at].hit = h; rw_made[rw_made_at].at = rw_time; }
static int rw_made_of(uint32_t obj, int *hit) {
    for (int i = 0; i < 96; i++) { int k = (rw_made_at + 96 - i) % 96; if (rw_made[k].obj == obj && obj) { if (hit) *hit = rw_made[k].hit; return rw_made[k].kind; } }
    if (hit) *hit = -1; return -1;
}
static rw_item_t *rw_of(uint32_t think) { if (rt_active && rw_ready) for (int i = 0; i < RW_ITEMS; i++) if (rw_items[i].think == think && think) return &rw_items[i]; return NULL; }

/* 0x6173E0 (blast): the hits of weapons that fly as on the PS3 */
void f_006173e0_orig(ctx_t *restrict c);
void native_rw_blast(ctx_t *restrict c) {
    uint32_t b = ARG32(0), item = rt_active && rw_ready && b ? ld_u32(b + 0x78) : 0; int hit = -1, was = rw_next; if (item >= 0x10000) rw_made_of(ld_u32(item + 0x40), &hit);
    static int said; if (item >= 0x10000 && said++ < 60) printf("[roadtrip] blast of %08x (%s)\n", ld_u32(item + 0x19C), hit < 0 ? "not known" : rw_hit_names[hit]);
    rw_next = hit; f_006173e0_orig(c); rw_next = was;
}

static uint32_t rw_owner(const rw_item_t *t) { return rw_kart(ld_u32(t->item + 0x214)); }
static int rw_mine(const rw_item_t *t) { return !ld_u8(t->item + 0x1F0); }
static const float rw_z[3] = { 0, 0, 1 };
static void rw_send(ctx_t *c, rw_item_t *t, uint32_t type, uint32_t victim, const float *place, const float *normal) {   /* to everyone, this machine too */
    static uint32_t g; if (!g) g = gmalloc(0x80) + 15 & ~15u; mem_zero(g, 0x60); rw_put(g + 0x1C, place, 3); rw_put(g + 0x28, normal ? normal : rw_z, 3); st_u32(g + 0x34, type);
    rw_call(c, 0x00624B58u, t->think, g, victim ? 0 : 1, victim ? ld_u32(victim + 0x40) : 0, 0, 0);
}
static void rw_speed_up(ctx_t *c, rw_item_t *t, uint32_t kart, float by) {   /* the owner's kart gets faster, and slower again */
    if (by > 0 ? t->up != 0 : t->up == 0) return;
    int w = kart ? rw_who_of(kart) : -1; uint32_t v = w >= 0 ? rw_who[w].vehicle : 0; if (by <= 0) by = -t->up;
    if (v >= 0x10000 && ld_u32(v + 0x488) == kart + 0xDC) { rw_call(c, 0x0080A980u, v, 0, 0, 0, 0, by); t->up = by > 0 ? by : 0; } else if (by < 0) t->up = 0;
}
static void rw_vehicle(uint32_t kart, uint32_t v) { int w = rw_who_of(kart); if (w >= 0) rw_who[w].vehicle = v; }
static void rw_forget(ctx_t *c, rw_item_t *t) { rw_fx_end(c, t->think); if (t->up != 0) rw_speed_up(c, t, rw_owner(t), 0); memset(t, 0, sizeof *t); }
static void rw_remove(ctx_t *c, rw_item_t *t) {   /* marks it as the game does after a blast */
    if (t->over == 2) return; t->over = 2; rw_fx_end(c, t->think); if (t->up != 0) rw_speed_up(c, t, rw_owner(t), 0);
    uint32_t mgr = rw_call(c, 0x00477090u, 0, 0, 0, 0, 0, 0); rw_call(c, 0x004A20C0u, mgr, ld_u32(t->item + 0x198), ld_u8(t->item + 0x1F0), 0, 0, 0);
}
static void rw_finish(ctx_t *c, rw_item_t *t, const float *normal) { if (rw_mine(t) && !t->sent) { t->sent = 1; rw_send(c, t, RW_END, 0, t->m + 12, normal); } }

/* a kart is hit, on every machine; only the kart's own machine gives it the hit */
static void rw_receive(ctx_t *c, rw_item_t *t, int hit, uint32_t victim, const float *place) {
    uint32_t kart = rw_kart(victim), own = rw_owner(t); if (!kart) return;
    if (ld_u8(kart + 0x2F1)) {   /* its shield holds */
        uint32_t e = rw_comp(ld_u32(kart + 0x40), 0x014F4540u); static uint32_t g; if (!g) g = gmalloc(16); rw_put(g, place, 3); if (e) rw_call(c, 0x005F1178u, e - 4, g, 0, 0, 0, 0);
        if (hit == RW_ICE1 || hit == RW_ICE1P) rw_effect_at(c, rw.bolt.blocked, place, NULL, 3);
        static int said; if (said++ < 20) printf("[roadtrip] %s: kart %u's shield holds\n", rw_hit_names[hit], victim); return;
    }
    uint32_t comp = rw_comp(ld_u32(kart + 0x40), 0x014F3FC4u); if (!comp || ld_u32(kart + 0x2F4) || ld_u8(kart + 0x490)) return;
    int was = rw_next; rw_next = hit; ctx_t sv = *c; c->r[1] = (sv.r[1] - 768) & ~(uint64_t)15; c->r[3] = comp; c->r[4] = rw_hit_state[hit]; c->r[5] = own; c->r[6] = 0xFFFFFFFFFFFFFFFFull; c->r[7] = 0; call_guest(c, 0x005DAC80u); *c = sv; rw_next = was;
    if (!own || own == kart) return;   /* who did it: points and boost, as after a blast */
    uint32_t oo = ld_u32(own + 0x40), vo = ld_u32(kart + 0x40), r = rw_comp(oo, 0x014F4570u), i = ld_u32(kart + 0x54), b = rw_comp(oo, 0x014F3E90u), vb = rw_comp(vo, 0x014F3E90u); float f = ld_f32(0x006173CCu);
    int human = i < 4 || i >= 27 && i <= 37; uint32_t oi = ld_u32(own + 0x54); int ai = ld_u8(own + 0x514) || oi >= 4 && oi <= 26;
    if (human && ai) { uint32_t mgr = rw_call(c, 0x00477090u, 0, 0, 0, 0, 0, 0); rw_call(c, 0x0049F8FCu, mgr, vo, oo, 0, 0, 0); } else if (human && b) rw_call(c, 0x005A2DA8u, b, 1, 0, i, 0, f);
    if (r) rw_call(c, 0x005F9B64u, r - 4, vo, t->item, 0, 0, 0);
    if (vb) rw_call(c, 0x005A2DA8u, vb, 14, 0, oi, 0, f);
}

/* fire that a phoenix throws: only places and effects, no weapon of the game's */
#define RW_FIRES 96
static struct { int on, step; uint32_t think, slot; float wait, t, from[3], to[3], up[3]; int fx; uint32_t mask; } rw_fire[RW_FIRES];
static void rw_fire_at(ctx_t *c, rw_item_t *t, float d, float x, float wait) {
    int i = 0; while (i < RW_FIRES && rw_fire[i].on) i++; if (i == RW_FIRES) return;
    float m[16]; rw_line_at(d, m); for (int k = 0; k < 3; k++) m[12 + k] += m[4 + k] * x;
    float a[3] = { m[12], m[13], m[14] + 6 }, b[3] = { m[12], m[13], m[14] - 12 }, p[3], n[3] = { 0, 0, 1 }; if (rw_ray(c, a, b, 4, p, n)) memcpy(m + 12, p, 12);
    memset(&rw_fire[i], 0, sizeof rw_fire[i]); rw_fire[i].on = 1; rw_fire[i].think = t->think; rw_fire[i].wait = wait; rw_fire[i].fx = -1; for (int k = 0; k < 3; k++) { rw_fire[i].to[k] = m[12 + k] + n[k] * rw.ph.above; rw_fire[i].up[k] = n[k]; }
    rw_effect_at(c, rw.pf.target ? rw.pf.target : rw.ph.target, rw_fire[i].to, n, wait + rw.ph.fall);
}
static void rw_fires(ctx_t *c, rw_item_t *t, float dt) {
    uint32_t k[RW_KARTS]; int n = rw_karts(k); uint32_t own = ld_u32(t->item + 0x214); int left = 0;
    for (int i = 0; i < RW_FIRES; i++) {
        if (!rw_fire[i].on || rw_fire[i].think != t->think) continue;
        left++; rw_fire[i].t += dt; float r = 0, p[3]; memcpy(p, rw_fire[i].to, 12);
        if (rw_fire[i].step == 0) { if (rw_fire[i].t < rw_fire[i].wait) continue; rw_fire[i].step = 1; rw_fire[i].t = 0; memcpy(rw_fire[i].from, t->m + 12, 12); rw_effect_at(c, rw.pf.cloud, t->m + 12, NULL, 2); rw_fire[i].fx = rw_effect(c, rw.pf.trail, t->m, 0, t->think, 0, 0, 0); }
        if (rw_fire[i].step == 1) {
            float s = rw_fire[i].t / rw.ph.fall; if (s > 1) s = 1; for (int j = 0; j < 3; j++) p[j] = rw_fire[i].from[j] + (rw_fire[i].to[j] - rw_fire[i].from[j]) * s; r = rw.pf.ball;
            if (rw_fire[i].fx >= 0 && rw_fx[rw_fire[i].fx].owner == t->think) { memcpy(rw_fx[rw_fire[i].fx].m + 12, p, 12); rw_fx_place(c, &rw_fx[rw_fire[i].fx]); }
            if (s >= 1) {
                if (rw_fire[i].fx >= 0 && rw_fx[rw_fire[i].fx].owner == t->think) rw_fx_stop(c, &rw_fx[rw_fire[i].fx]);
                rw_fire[i].step = 2; rw_fire[i].t = 0; rw_effect_size(c, rw.pf.hit, p, rw_fire[i].up, rw.pf.time + 1, rw.pf.size); rw_effect_size(c, rw.pf.fire, p, rw_fire[i].up, rw.pf.crater_time, rw.pf.crater_size); rw_effect_size(c, rw.pf.decal, p, rw_fire[i].up, rw.pf.crater_time + 1, rw.pf.crater_size);
            }
        }
        if (rw_fire[i].step == 2) { r = rw_fire[i].t < rw.pf.time ? rw.pf.radius : 0; if (rw_fire[i].t < rw.pf.crater_time && rw.pf.crater > r) r = rw.pf.crater; if (r == 0) { rw_fire[i].on = 0; continue; } }
        if (rw_mine(t)) for (int j = 0; j < n; j++) {
            float q[3]; if (ld_u32(k[j] + 0xD8) == own || rw_fire[i].mask >> j & 1 || ld_u32(k[j] + 0x2F4) || ld_u8(k[j] + 0x490) || t->cool[j] > 0) continue;
            rw_get(k[j] + 0x10C, q, 3); if (rw_dist(p, q) < r + rw.pf.kart) { rw_fire[i].mask |= 1u << j; t->cool[j] = 1; rw_send(c, t, RW_TYPE + RW_PHOENIXFB, k[j], q, NULL); }
        }
    }
    t->count = left;
}

static uint32_t rw_make(ctx_t *c, uint32_t name, const float *m, uint32_t owner_id) {
    static uint32_t g; if (!g) g = gmalloc(128) + 15 & ~15u; rw_put(g, m, 16); mem_zero(g + 64, 48); uint32_t mgr = rw_call(c, 0x00477090u, 0, 0, 0, 0, 0, 0);
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 768) & ~(uint64_t)15; st_u64((uint32_t)c->r[1] + 0x70, 0); c->r[3] = mgr; c->r[4] = name; c->r[5] = g; c->r[6] = g + 64; c->r[7] = g + 80; c->r[8] = (uint64_t)(int64_t)(int32_t)owner_id; c->r[9] = 0; c->r[10] = 0;
    call_guest(c, 0x0049E3B8u); uint32_t slot = (uint32_t)c->r[3]; *c = sv;
    static int said; if (said++ < 20 || slot == 0xFFFFFFFFu) printf("[roadtrip] a weapon of a weapon: slot %d\n", (int)slot);
    if (slot != 0xFFFFFFFFu) rw_call(c, 0x004A1DA0u, mgr, slot, owner_id, 1, 0, 0);
    return slot;
}

/* where the weapon is, for the game: its own matrix, and the node its model hangs on */
static void rw_show(ctx_t *c, rw_item_t *t) {
    static uint32_t gm; if (!gm) gm = gmalloc(80) + 15 & ~15u;
    rw_put(gm, t->m, 16); float s = t->kind == RWK_PHOENIX ? rw.ph.small + (1 - rw.ph.small) * t->age / rw.ph.scale_time : t->kind == RWK_VORTEX ? rw.vo.radius : t->kind == RWK_SNOWBALL ? rw.sn.radius : t->kind == RWK_QUAKE ? .001f : 1;   /* (the quake carries the PS3 one's ball, Road Trip's has none) */
    if (t->kind == RWK_PHOENIX && s > 1) s = 1; if (s != 1) for (int i = 0; i < 12; i++) st_f32(gm + 4u * i, t->m[i] * s);
    memcpy(gp(t->item + 0x218), gp(gm), 64);   /* (its model is drawn from this one, with the size in it) */
    float f[3] = { t->m[0], t->m[1], t->m[2] }; rw_put(t->item + 0x25C, f, 3);
    uint32_t mover = ld_u32(t->think + 0xF8), node = mover >= 0x10000 ? ld_u32(mover + 0xC8) : 0; if (node < 0x10000) return;
    rw_call(c, 0x001B3C3Cu, node, gm, 0, 0, 0, 0); if (ld_u32(node + 0x78) & 1) rw_call(c, 0x001B3DCCu, node, 0, 0, 0, 0, 0);
    if (t->fx >= 0 && rw_fx[t->fx].owner == t->think) { memcpy(rw_fx[t->fx].m, t->m, 64); rw_fx_place(c, &rw_fx[t->fx]); }
}

/* 0x6277B8, gate (think): a straight missile starts */
int gate_rw_launch(ctx_t *c) {
    uint32_t think = ARG32(0), item = rt_active && rw_ready && think ? ld_u32(think + 0xE8) : 0; if (item < 0x10000) return 0;
    uint32_t obj = ld_u32(item + 0x40); int hit, kind = rw_made_of(obj, &hit); if (kind <= 0) return 0;
    rw_item_t *t = NULL; for (int i = 0; i < RW_ITEMS; i++) if (rw_items[i].think == think) { rw_forget(c, &rw_items[i]); t = &rw_items[i]; }
    for (int i = 0; i < RW_ITEMS && !t; i++) if (!rw_items[i].think) t = &rw_items[i];
    if (!t) return 0;
    memset(t, 0, sizeof *t); t->think = think; t->item = item; t->obj = obj; t->kind = kind; t->fx = t->fx2 = -1; rw_get(item + 0x1A4, t->m, 16); t->m[3] = t->m[7] = t->m[11] = 0; t->m[15] = 1; t->last = t->last_fx = -9;
    uint32_t own = rw_owner(t); float k[16] = { 0 }; if (own) rw_kart_matrix(own, k); else memcpy(k, t->m, 64);
    static int said; if (said++ < 300) printf("[roadtrip] starts: kind %d, slot %u, %s, owner %d, name %08x, at %.1f %.1f %.1f (kart %.1f %.1f %.1f)\n", kind, ld_u32(item + 0x198), rw_mine(t) ? "mine" : "another machine's", (int)ld_u32(item + 0x214), ld_u32(item + 0x19C), t->m[12], t->m[13], t->m[14], k[12], k[13], k[14]);
    if (kind == RWK_FIREBALL) { t->fx2 = rw_effect(c, rw.fb.moving, t->m, 0, think, 0, 0, 0); return 0; }
    rw_call(c, 0x00623D28u, think, 0, 0, 0, 0, 0); st_u32(think + 0xB4, 0x00EDF8E0u); st_u32(item + 0x268, 1); st_u8(item + 0x1F1, 1);
    rw_call(c, 0x00626598u, think, 0, 0, 0, 0, 1); rw_call(c, 0x00626690u, think, 0, 0, 0, 0, 0);
    int line = rw_track(c); float v[3] = { 0 }; if (own) rw_get(own + 0x304, v, 3);
    switch (kind) {
    case RWK_LAUNCHER: {
        if (!line) { t->state = 9; break; }
        float d0 = rw_along(k + 12, NULL), max = rw.la.ahead_max < rw_lap ? rw.la.ahead_max : rw_lap, best = rw.la.ahead_min; int found = 0; uint32_t ks[RW_KARTS]; int n = rw_karts(ks);
        for (int i = 0; i < n; i++) if (ks[i] != own) { float p[3]; rw_get(ks[i] + 0x10C, p, 3); float a = rw_wrap(rw_along(p, NULL) - d0); if (a > best && a < max) { best = a; found = 1; } }
        if (best > max) best = max; if (found) best += rw.la.found;
        float at[16], aim[16]; rw_line_at(d0 + best, at); rw_line_at(d0 + best + rw.la.aim, aim); memcpy(aim + 12, at + 12, 12);
        float up = rw.la.height + rw.la.clear, a[3], b[3], p[3], q[3]; for (int i = 0; i < 3; i++) { a[i] = at[12 + i] + rw_z[i] * 4; b[i] = at[12 + i] - rw_z[i] * 20; }
        if (rw_ray(c, a, b, 4, p, q)) memcpy(aim + 12, p, 12);
        for (int i = 0; i < 3; i++) { a[i] = aim[12 + i] + rw_z[i] * .5f; b[i] = aim[12 + i] + rw_z[i] * (up + rw.bo.radius); }
        float h = rw.la.height; if (rw_ray(c, a, b, 4, p, q)) { float roof = rw_dist(aim + 12, p) - rw.la.clear; if (roof < h) h = roof > .5f ? roof : .5f; }
        float ground[3] = { aim[12], aim[13], aim[14] }; memcpy(t->m, aim, 64); t->m[14] += h; t->dist = best;
        rw_effect(c, rw.la.base, aim, 0, think, 0, 0, 0); memcpy(t->v, ground, 12);
        t->fx2 = rw_effect(c, rw.la.cloud, k, 0, think, 0, 2, 0); t->turn = 0; memcpy(&t->cool[0], k + 12, 12);   /* the cloud flies from the kart to it */
        printf("[roadtrip] boulders: %.0f ahead (%s), at %.0f %.0f %.0f\n", best, found ? "behind a kart" : "nobody there", t->m[12], t->m[13], t->m[14]);
        break; }
    case RWK_BOULDER: {
        float a = rw.la.tilt * .0174533f, f = cosf(a) * rw.la.speed, u = sinf(a) * rw.la.speed; for (int i = 0; i < 3; i++) t->v[i] = t->m[i] * f + t->m[8 + i] * u;
        t->fx = rw_effect(c, rw.bo.rolling, t->m, 0, think, 0, 0, 0); break; }
    case RWK_PHOENIX: {
        if (!line) { t->state = 9; break; }
        t->d = rw_along(k + 12, NULL); t->speed = rw_len(v); if (t->speed > rw.ph.speed) t->speed = rw.ph.speed; t->height = rw.ph.low; t->turn = t->speed; memcpy(t->m, k, 64); t->m[14] += rw.ph.low; t->fx = rw_effect(c, rw.ph.self, t->m, 0, think, 0, 0, 0); break; }
    case RWK_BOLT:
        for (int i = 0; i < 3; i++) t->v[i] = v[i] + k[i] * rw.bolt.speed[0] + k[4 + i] * rw.bolt.speed[1] + k[8 + i] * rw.bolt.speed[2];
        memcpy(t->m, k, 64); for (int i = 0; i < 3; i++) t->m[12 + i] = k[12 + i] + k[i] * rw.bolt.offset[0] + k[4 + i] * rw.bolt.offset[1] + k[8 + i] * rw.bolt.offset[2];
        t->gravity = rw.bolt.gravity; t->fx = rw_effect(c, rw.bolt.beam, t->m, 0, think, 0, 0, 0); break;
    case RWK_QUAKE: {   /* five at once, each further ahead than the one before */
        if (!line) { t->state = 9; break; }
        int nth = 0; for (int i = 0; i < RW_ITEMS; i++) if (&rw_items[i] != t && rw_items[i].think && rw_items[i].kind == RWK_QUAKE && rw_items[i].age < .5f && ld_u32(rw_items[i].item + 0x214) == ld_u32(item + 0x214)) nth++;
        nth %= 5; float d0 = rw_along(k + 12, NULL), max = rw.qu.ahead_max < rw_lap ? rw.qu.ahead_max : rw_lap, best = rw.qu.ahead_min; int found = 0; uint32_t ks[RW_KARTS]; int n = rw_karts(ks);
        for (int i = 0; i < n; i++) if (ks[i] != own) { float p[3]; rw_get(ks[i] + 0x10C, p, 3); float a = rw_wrap(rw_along(p, NULL) - d0); if (a > best && a < max && a < rw_lap / 2) { best = a; found = 1; } }
        if (best > max) best = max; if (found) best += rw.qu.found; best += rw.qu.apart * (float)nth;
        rw_line_at(d0 + best, t->to); float a[3] = { t->to[12], t->to[13], t->to[14] + 4 }, b[3] = { a[0], a[1], a[2] - 16 }, p[3]; if (rw_ray(c, a, b, 4, p, NULL)) memcpy(t->to + 12, p, 12);
        for (int i = 0; i < 3; i++) t->to[12 + i] += t->to[8 + i] * rw.qu.height - t->to[4 + i] * rw.qu.off[nth];
        float f[3]; for (int i = 0; i < 3; i++) f[i] = k[i] * .75f + k[8 + i] * .25f; rw_unit(f); for (int i = 0; i < 3; i++) t->v[i] = (f[i] * 100 + v[i]) * .5f;
        memcpy(t->m, k, 64); t->wait = rw.qu.each; t->fx = rw_effect(c, rw.qu.fly, t->m, 0, think, 0, 0, 0);
        static int qsaid; if (qsaid++ < 40) printf("[roadtrip] quake %d: %.0f ahead (%s)\n", nth + 1, best, found ? "behind a kart" : "nobody there");
        break; }
    case RWK_VORTEX: for (int i = 0; i < 3; i++) rw_effect(c, rw.vo.base[i], NULL, own, think, rw.vo.spin[i], 0, 0); if (own && ld_u32(own + 0x50) != 2) rw_speed_up(c, t, own, rw.vo.up * .01f); memcpy(t->m, k, 64); break;
    case RWK_SNOWBALL: if (own && ld_u32(own + 0x50) != 2) rw_speed_up(c, t, own, rw.sn.up * .01f); memcpy(t->m, k, 64); break;
    }
    rw_show(c, t); c->r[3] = 1; return 1;
}

/* the kart nearest to a place that can be hit */
static int rw_nearest(rw_item_t *t, const float *p, float r, uint32_t not_id, uint32_t *kart) {
    uint32_t k[RW_KARTS]; int n = rw_karts(k), best = -1; for (int i = 0; i < n; i++) { float q[3]; if (ld_u32(k[i] + 0xD8) == not_id || t->cool[i] > 0) continue; rw_get(k[i] + 0x10C, q, 3); float d = rw_dist(p, q); if (d < r) { r = d; best = i; } }
    if (best >= 0) *kart = k[best]; return best;
}
static void rw_launcher(ctx_t *c, rw_item_t *t, float dt) {
    if (t->state == 9) { rw_finish(c, t, NULL); return; }
    if (t->fx2 >= 0 && rw_fx[t->fx2].on && rw_fx[t->fx2].owner == t->think) {   /* the cloud on its way */
        float *m = rw_fx[t->fx2].m, d[3] = { t->m[12] - m[12], t->m[13] - m[13], t->m[14] - m[14] }, s = rw_len(d), go = (t->dist / 2 > 100 ? t->dist / 2 : 100) * dt; if (s <= go) { rw_fx_stop(c, &rw_fx[t->fx2]); t->fx2 = -1; } else { for (int i = 0; i < 3; i++) m[12 + i] += d[i] / s * go; rw_fx_place(c, &rw_fx[t->fx2]); }
    }
    if (t->count >= (int)rw.la.n) { if (t->age > rw.la.first + rw.la.each * (rw.la.n - 1) + 1) rw_finish(c, t, NULL); return; }
    float next = rw.la.first + rw.la.each * (float)t->count;
    if (t->emit <= t->count && t->age > next - rw.la.emit) { t->emit = t->count + 1; rw_effect_at(c, rw.la.launch, t->m + 12, NULL, 2); }
    if (t->age <= next) return;
    int i = t->count++; if (!rw_mine(t)) return;
    float m[16]; memcpy(m, t->m, 64); if (rw.bo.sway_time > 0) rw_turn(m, 0, 1, rw.bo.sway * sinf(6.2831853f * (float)i / rw.bo.sway_time));
    rw_make(c, rw.la.boulder, m, ld_u32(t->item + 0x214));
}
static void rw_boulder(ctx_t *c, rw_item_t *t, float dt) {
    if (t->sent) return;
    int n = (int)(dt * 60 + .999f); n = n < 1 ? 1 : n > 4 ? 4 : n; float s = dt / (float)n, *p = t->m + 12, R = rw.bo.radius; int over = 0; float nn[3] = { 0, 0, 1 };
    for (int j = 0; j < n && !over; j++) {
        t->v[2] -= rw.bo.gravity * s; float d[3] = { t->v[0], t->v[1], t->v[2] }, to[3], down[3] = { p[0], p[1], p[2] - R }, q[3]; int hit = 0, wall = rw_unit(d); for (int i = 0; i < 3; i++) to[i] = p[i] + t->v[i] * s + d[i] * R;
        (void)wall; if (rw_ray(c, p, to, 4, q, nn)) hit = 1; else { for (int i = 0; i < 3; i++) p[i] += t->v[i] * s; down[0] = p[0]; down[1] = p[1]; down[2] = p[2] - R; hit = rw_ray(c, p, down, 4, q, nn); }
        if (!hit) continue;
        if (rw_dot(nn, t->v) > 0 && rw_dot(nn, d) > 0) { for (int i = 0; i < 3; i++) nn[i] = -nn[i]; }
        for (int i = 0; i < 3; i++) p[i] = q[i] + nn[i] * R;
        float vn = rw_dot(t->v, nn); if (vn >= 0) continue;
        float hard = -vn; for (int i = 0; i < 3; i++) { float a = nn[i] * vn, b = t->v[i] - a; t->v[i] = b * (hard > 6 ? 1 - rw.bo.friction : 1) - a * (hard > 6 ? rw.bo.restitution : 0); }
        if (hard > 6 && t->age - t->last >= .2f) { t->last = t->age; if (++t->bounces > (int)rw.bo.bounces) over = 1; if (t->age - t->last_fx >= .5f) { t->last_fx = t->age; rw_effect_at(c, rw.bo.bounce, q, nn, 3); } }
    }
    float f[3] = { t->v[0], t->v[1], 0 }; if (rw_len(f) > 1) { rw_look(t->m, f, rw_z, p); t->turn -= rw.bo.spin * dt; rw_turn(t->m, 0, 2, -t->turn); }
    float keep[16]; memcpy(keep, t->m, 64); rw_show(c, t);
    if (t->fx >= 0 && rw_fx[t->fx].owner == t->think && rw_len(f) > 1) { rw_look(rw_fx[t->fx].m, f, rw_z, p); rw_fx_place(c, &rw_fx[t->fx]); }   /* the dust doesn't turn with it */
    uint32_t k = 0; if (rw_mine(t) && rw_nearest(t, p, rw.bo.trigger + rw.pf.kart, t->age < rw.bo.own ? ld_u32(t->item + 0x214) : 0xFFFFFFFEu, &k) >= 0) { t->sent = 1; rw_send(c, t, RW_TYPE + RW_BOULDER, k, p, NULL); return; }
    if (over || t->age > rw.bo.fuse || p[2] < -2000) rw_finish(c, t, nn);
}
static void rw_phoenix(ctx_t *c, rw_item_t *t, float dt) {
    if (t->state == 9) { rw_finish(c, t, NULL); return; }
    for (int i = 0; i < RW_KARTS; i++) if (t->cool[i] > 0) t->cool[i] -= dt;
    if (t->state == 0) {
        t->speed += (rw.ph.speed - t->turn) / rw.ph.ramp * dt; if (t->speed > rw.ph.speed) t->speed = rw.ph.speed;
        t->d += t->speed * dt; t->dist += t->speed * dt; if (t->age > .1f) t->height += (rw.ph.high - rw.ph.low) / rw.ph.rise * dt; if (t->height > rw.ph.high) t->height = rw.ph.high;
        float a[16], b[16], up = t->height, p[3], q[3]; rw_line_at(t->d, a); rw_line_at(t->d + 40, b);
        float lo[3] = { a[12], a[13], a[14] + .5f }, hi[3] = { a[12], a[13], a[14] + up + 3 }; if (rw_ray(c, lo, hi, 4, p, q)) { up = p[2] - a[14] - 3; if (up < 1) up = 1; }
        a[14] += up; b[14] += up; float z = 1 - powf(.9f, dt * 30), f[3], *m = t->m; for (int i = 0; i < 3; i++) m[12 + i] += (a[12 + i] - m[12 + i]) * (t->speed > 150 ? 1 - (1 - z) * (1 - z) : z);
        for (int i = 0; i < 3; i++) f[i] = b[12 + i] - m[12 + i];
        float at[3] = { m[12], m[13], m[14] }; rw_look(m, f, rw_z, at);
        float tilt = t->height < rw.ph.high ? rw.ph.tilt_up : rw.ph.tilt; t->wait += (tilt - t->wait) * (1 - powf(.9f, dt * 30));   /* (degrees, nose up below zero) */
        rw_turn(m, 0, 2, (-t->wait * .35f + rw.ph.tilt_a * .35f * sinf(6.2831853f * rw.ph.tilt_f * t->age)) * .0174533f);
        uint32_t k[RW_KARTS]; int n = rw_karts(k); float where[RW_KARTS], low = t->speed * (rw.ph.fall + rw.ph.delay);
        for (int i = 0; i < n; i++) { float x[3]; rw_get(k[i] + 0x10C, x, 3); where[i] = rw_along(x, NULL); }
        for (int i = 0; i < n; i++) {
            if (t->mask >> i & 1 || ld_u32(k[i] + 0xD8) == ld_u32(t->item + 0x214)) continue;
            float d = rw_wrap(where[i] - t->d); if (d > rw_lap / 2 + 100) continue; d -= rw.ph.before; if (d < low - t->speed * dt * 2 || d > low + 40) continue;
            int close = 0; float sum = 0; t->mask |= 1u << i;
            for (int j = 0; j < n; j++) if (j == i || !(t->mask >> j & 1) && ld_u32(k[j] + 0xD8) != ld_u32(t->item + 0x214)) { float x[3], y[3]; rw_get(k[i] + 0x10C, x, 3); rw_get(k[j] + 0x10C, y, 3); if (rw_dist(x, y) >= rw.ph.group_r) continue; t->mask |= 1u << j; close++; float r = rw_wrap(where[j] - where[i] + rw_lap / 2) - rw_lap / 2; sum += r; }
            int many = close > 1, count = (int)(many ? rw.ph.group_n : rw.ph.count); if (count > (many ? 12 : 10)) count = many ? 12 : 10; float mid = where[i] + sum / (float)(close ? close : 1);
            for (int j = 0; j < count; j++) { const float *o = many ? rw.ph.group[j] : rw.ph.off[j]; rw_fire_at(c, t, mid + o[1], o[0], rw.ph.delay + rw.ph.each * (float)j); }
            printf("[roadtrip] phoenix: %d fireballs at %d kart%s, %.0f ahead of it\n", count, close, many ? "s" : "", d + rw.ph.before);
        }
        rw_show(c, t); if (t->dist > rw.ph.max) { t->state = 1; rw_effect_at(c, rw.ph.die, t->m + 12, NULL, 3); if (t->fx >= 0 && rw_fx[t->fx].owner == t->think) rw_fx_stop(c, &rw_fx[t->fx]); t->fx = -1; }
    } else if (t->state == 1) { t->m[14] -= 5000; rw_show(c, t); t->m[14] += 5000; t->state = 2; }   /* gone, its fire still burns */
    rw_fires(c, t, dt); if (t->state && !t->count) rw_finish(c, t, NULL);
}
static void rw_bolt(ctx_t *c, rw_item_t *t, float dt) {
    uint32_t own = rw_owner(t), k[RW_KARTS]; int n = rw_karts(k); float *p = t->m + 12;
    if (t->state == 0) {
        if (t->frames++ < 4 && own) { float m[16]; rw_kart_matrix(own, m); memcpy(t->m, m, 48); for (int i = 0; i < 3; i++) p[i] = m[12 + i] + m[i] * rw.bolt.offset[0] + m[4 + i] * rw.bolt.offset[1] + m[8 + i] * rw.bolt.offset[2]; }
        else {
            if (t->frames % 4 == 1) { float d[3] = { p[0], p[1], p[2] - rw.bolt.ray }, q[3]; t->gravity = !rw_ray(c, p, d, 4, q, NULL) ? rw.bolt.high_g : p[2] - q[2] > rw.bolt.low ? rw.bolt.gravity : rw.bolt.low_g; }
            float to[3], q[3], m[3]; for (int i = 0; i < 3; i++) to[i] = p[i] + t->v[i] * dt; t->dist += rw_len(t->v) * dt; t->v[2] -= t->gravity * dt;
            if (rw_ray(c, p, to, 4, q, m)) {
                if (t->dist <= rw.bolt.bounce && t->bounces < 4) { t->bounces++; float d = rw_dot(t->v, m); if (d < 0) for (int i = 0; i < 3; i++) t->v[i] = (t->v[i] - 2 * d * m[i]) * rw.bolt.restitution; }
                else { t->state = 1; t->puddle = 0; if (t->fx >= 0 && rw_fx[t->fx].owner == t->think) rw_fx_stop(c, &rw_fx[t->fx]); t->fx = -1; memcpy(p, q, 12); rw_effect_at(c, rw.bolt.patch, q, m, rw.bolt.puddle_time); }
            } else memcpy(p, to, 12);
            if (t->state == 0) { float at[3] = { p[0], p[1], p[2] }; rw_look(t->m, t->v, rw_z, at); }
        }
        rw_show(c, t); if (t->age > 3 && t->state == 0) { rw_finish(c, t, NULL); return; }
    } else if ((t->puddle += dt) > rw.bolt.puddle_time) { rw_finish(c, t, NULL); return; }
    if (!rw_mine(t)) return;
    for (int i = 0; i < n; i++) {
        float q[3]; if (t->cool[i] > 0) { t->cool[i] -= dt; continue; } if (k[i] == own || ld_u32(k[i] + 0x2F4) || ld_u8(k[i] + 0x490)) continue;
        rw_get(k[i] + 0x10C, q, 3); float r = rw.bolt.kart + (t->state ? rw.bolt.puddle : rw.bolt.radius); if (rw_dist(p, q) >= r || t->state && !ld_u32(k[i] + 0x29C)) continue;
        int safe = 0; for (int j = 0; j < RW_ITEMS; j++) if (rw_items[j].think && (rw_items[j].kind == RWK_VORTEX || rw_items[j].kind == RWK_SNOWBALL) && ld_u32(rw_items[j].item + 0x214) == ld_u32(k[i] + 0xD8)) safe = 1;
        t->cool[i] = 1; if (safe) { rw_effect_at(c, rw.bolt.blocked, q, NULL, 3); continue; }
        rw_send(c, t, RW_TYPE + (t->state ? RW_ICE1P : RW_ICE1), k[i], q, NULL);
    }
}
static void rw_ride(ctx_t *c, rw_item_t *t, float dt) {   /* the vortex and the snowball go with the kart */
    uint32_t own = rw_owner(t); int snow = t->kind == RWK_SNOWBALL; if (!own) { rw_finish(c, t, NULL); return; }
    float m[16], v[3]; rw_kart_matrix(own, m); rw_get(own + 0x304, v, 3); float speed = rw_len(v), along = rw_dot(v, m), sign = along < 0 ? -1.f : 1.f, fast = fabsf(along); int ground = ld_u32(own + 0x29C) != 0;
    if (snow) {
        t->turn += sign * (fast > 1 ? powf(fast, rw.sn.bias) : fast) * dt / rw.sn.radius; for (int i = 0; i < 3; i++) m[12 + i] += m[8 + i] * (rw.sn.radius - .2f) * (1 - rw.sn.sink * .01f);   /* round the kart */
        if (ground && t->fx2 < 0) t->fx2 = rw_effect(c, rw.sn.rolling, NULL, own, t->think, 0, 0, 0); else if (!ground && t->fx2 >= 0) { if (rw_fx[t->fx2].owner == t->think) rw_fx_stop(c, &rw_fx[t->fx2]); t->fx2 = -1; }
        rw_turn(m, 0, 2, -t->turn);
    } else { t->turn += rw.vo.spin_base * dt * 30 + sign * (fast > 1 ? powf(fast, rw.vo.spin_bias) : fast) / rw.vo.radius * dt; for (int i = 0; i < 3; i++) m[12 + i] -= m[8 + i] * .2f; rw_turn(m, 0, 1, t->turn); }
    memcpy(t->m, m, 64); rw_show(c, t);
    if (!t->up && own && ld_u32(own + 0x50) != 2 && !t->sent) rw_speed_up(c, t, own, (snow ? rw.sn.up : rw.vo.up) * .01f);
    for (int i = 0; i < RW_KARTS; i++) if (t->cool[i] > 0) t->cool[i] -= dt;
    if (!rw_mine(t) || t->sent) return;
    uint32_t k = 0; float at[3]; rw_get(own + 0x10C, at, 3); int i = rw_nearest(t, at, snow ? rw.sn.trigger : rw.vo.trigger, ld_u32(t->item + 0x214), &k);
    if (i >= 0) { float q[3]; rw_get(k + 0x10C, q, 3); t->cool[i] = snow ? 1.f : 30.f; if (!ld_u32(k + 0x2F4) && !ld_u8(k + 0x490)) rw_send(c, t, RW_TYPE + (snow ? RW_ICE3 : RW_ICE2), k, q, NULL); else t->cool[i] = .2f; }
    if (t->age > (snow ? rw.sn.fuse : rw.vo.fuse) || ld_u32(own + 0x2F4) || snow && t->age > rw.sn.cancel_after && speed < rw.sn.cancel) rw_finish(c, t, NULL);
}
/* a ring across the road: harmless in its middle, it catches a kart as it goes through */
static void rw_quake(ctx_t *c, rw_item_t *t, float dt) {
    if (t->state == 9 || t->age > rw.qu.time) { rw_finish(c, t, NULL); return; }
    if (t->state == 0) {
        float *p = t->m + 12, d[3]; for (int i = 0; i < 3; i++) d[i] = t->to[12 + i] - p[i]; float far_off = rw_len(d); rw_unit(d);
        if (far_off < 20 || t->age > 2) { t->state = 1; if (t->fx >= 0 && rw_fx[t->fx].owner == t->think) rw_fx_stop(c, &rw_fx[t->fx]); t->fx = -1; memcpy(t->m, t->to, 64); }
        else { float keep = powf(1 - t->age * .5f, dt * 30); for (int i = 0; i < 3; i++) { t->v[i] = d[i] * 100 * (1 - keep) + t->v[i] * keep; p[i] += t->v[i] * dt; } }
        rw_show(c, t); if (t->state == 0) return;
    }
    if ((t->wait += dt) >= rw.qu.each) { t->wait = 0; rw_effect(c, rw.qu.pulse, t->to, 0, 0, 0, .7f, 0); }
    if (!rw_mine(t)) return;
    uint32_t k[RW_KARTS]; int n = rw_karts(k); for (int i = 0; i < n; i++) {
        if (t->mask >> i & 1 || ld_u32(k[i] + 0xD8) == ld_u32(t->item + 0x214)) continue;
        float q[3], r[3]; rw_get(k[i] + 0x10C, q, 3); for (int j = 0; j < 3; j++) r[j] = q[j] - t->to[12 + j]; float x = rw_dot(r, t->to), y = rw_dot(r, t->to + 4), z = rw_dot(r, t->to + 8), s = sqrtf(y * y + z * z);
        if (x <= 0) continue; t->mask |= 1u << i;   /* past it: once, hit or not */
        if (x < 20 && s >= rw.qu.inner && s <= rw.qu.outer) rw_send(c, t, RW_TYPE + RW_SONIC3, k[i], q, NULL);
    }
}
/* a fireball that has flown long enough stays and burns; 0 while it flies as the game's own */
static int rw_fireball(ctx_t *c, rw_item_t *t, float dt) {
    if (t->state == 0) {
        rw_get(t->item + 0x218, t->m, 16); t->m[3] = t->m[7] = t->m[11] = 0; t->m[15] = 1; if (t->fx2 >= 0 && rw_fx[t->fx2].owner == t->think) { memcpy(rw_fx[t->fx2].m, t->m, 64); rw_fx_place(c, &rw_fx[t->fx2]); }
        if (t->age < rw.fb.flight || ld_u8(t->think + 0x138)) return 0;
        float off = 0; if (rw_track(c)) rw_along(t->m + 12, &off); if (off > rw.fb.dist && t->age < rw.fb.flight + rw.fb.tolerance) return 0;
        t->state = 1; t->wait = 0; if (t->fx2 >= 0 && rw_fx[t->fx2].owner == t->think) rw_fx_stop(c, &rw_fx[t->fx2]); t->fx2 = rw_effect(c, rw.fb.still, t->m, 0, t->think, 0, 0, 0);
        static int said; if (said++ < 20) printf("[roadtrip] fireball stays after %.1f s, %.1f from the middle\n", t->age, off);
    }
    rw_show(c, t); if (t->sent) return 1;
    t->wait += dt; uint32_t k = 0; if (rw_mine(t) && rw_nearest(t, t->m + 12, rw.fb.trigger + rw.pf.kart, t->age < rw.fb.own ? ld_u32(t->item + 0x214) : 0xFFFFFFFEu, &k) >= 0) { t->sent = 1; rw_send(c, t, RW_TYPE + RW_FIREBALL, k, t->m + 12, NULL); return 1; }
    if (t->wait > rw.fb.linger) rw_finish(c, t, NULL);
    return 1;
}
/* 0x627AE4, gate (think, dt): it flies */
int gate_rw_update(ctx_t *c) {
    rw_item_t *t = rw_of(ARG32(0)); if (!t) return 0;
    float dt = (float)c->f[1].d; if (!(dt >= 0 && dt < .5f)) dt = 1 / 30.f;
    if (t->over) return 1;
    t->age += dt; if (t->kind == RWK_FIREBALL && !rw_fireball(c, t, dt)) return 0;
    st_f32(t->think + 0x198, t->age); st_f32(t->think + 0x134, ld_f32(t->think + 0x134) - dt);
    switch (t->kind) { case RWK_LAUNCHER: rw_launcher(c, t, dt); break; case RWK_BOULDER: rw_boulder(c, t, dt); break; case RWK_PHOENIX: rw_phoenix(c, t, dt); break; case RWK_BOLT: rw_bolt(c, t, dt); break; case RWK_VORTEX: case RWK_SNOWBALL: rw_ride(c, t, dt); break; case RWK_QUAKE: rw_quake(c, t, dt); break; }
    if (!t->over && t->age > (rw_mine(t) ? 20 : 16)) rw_remove(c, t);   /* (whoever fired it is gone) */
    return 1;
}
/* 0x627C70, before (think): it is taken away */
void prehook_rw_gone(ctx_t *c) {
    rw_item_t *t = rw_of(ARG32(0)); if (!t) return;
    for (int i = 0; i < RW_FIRES; i++) if (rw_fire[i].on && rw_fire[i].think == t->think) rw_fire[i].on = 0;
    rw_forget(c, t);
}
/* 0x627CA0, gate (think, event): what it touches, and the hit messages */
int gate_rw_event(ctx_t *c) {
    rw_item_t *t = rw_of(ARG32(0)); uint32_t e = ARG32(1), what = e ? ld_u32(e + 0xC) : 0; if (!t) return 0;
    int own = t->kind != RWK_FIREBALL || t->state == 1; uint32_t type = what == 0xA3F55698u ? ld_u32(e + 0x40) : 0;
    if (type != RW_END && (type < RW_TYPE || type >= RW_TYPE + RW_HITS)) return own && what != 0xA3F55698u;   /* contacts, and the game's own time limit */
    float p[3], n[3]; rw_get(e + 0x28, p, 3); rw_get(e + 0x34, n, 3); int hit = (int)(type - RW_TYPE);
    if (type != RW_END) rw_receive(c, t, hit, ld_u32(e + 0x24), p);
    int ends = type == RW_END || t->kind == RWK_BOULDER || t->kind == RWK_FIREBALL;
    if (ends) {
        uint32_t fx = t->kind == RWK_BOULDER ? type == RW_END ? rw.bo.crumble : rw.bo.hit : t->kind == RWK_FIREBALL ? type == RW_END ? 0 : rw.fb.hit : t->kind == RWK_VORTEX ? rw.vo.end : t->kind == RWK_SNOWBALL ? rw.sn.end : 0;
        rw_effect_at(c, fx, p, NULL, 3); static int said; if (said++ < 400) printf("[roadtrip] ends: kind %d after %.2f s, %s\n", t->kind, t->age, type == RW_END ? "by itself" : "on a kart"); rw_remove(c, t);
    }
    return 1;
}
/* 0x621210, gate (puddle, kart's object): who left it is safe for the first second */
int gate_rw_puddle(ctx_t *c) {
    uint32_t p = ARG32(0), kart = rt_active && rw_ready && p ? rw_comp(ARG32(1), 0x014F3D58u) : 0, item = kart ? ld_u32(p + 0x5C) : 0; if (item < 0x10000 || ld_u32(item + 0x214) != ld_u32(kart + 0xD8)) return 0;
    for (int i = 0; i < 96; i++) if (rw_made[i].obj == ld_u32(item + 0x40) && rw_time - rw_made[i].at < 1) { c->r[3] = 1; return 1; }
    return 0;
}
/* 0x61C810, gate (mover, dt): the game would put it back where its physics are */
int gate_rw_mover(ctx_t *c) {
    if (!rt_active || !rw_ready) return 0; uint32_t item = ld_u32(ARG32(0) + 0xB8); if (item < 0x10000) return 0;
    for (int i = 0; i < RW_ITEMS; i++) if (rw_items[i].think && rw_items[i].item == item) return rw_items[i].kind != RWK_FIREBALL || rw_items[i].state == 1;
    return 0;
}

/* a race with or without them begins, or the karts are new */
static void rw_clear(ctx_t *c) {
    for (int i = 0; i < RW_ITEMS; i++) if (rw_items[i].think) memset(&rw_items[i], 0, sizeof rw_items[i]);
    for (int i = 0; i < RW_FX; i++) if (rw_fx[i].on) rw_fx_stop(c, &rw_fx[i]);
    memset(rw_fire, 0, sizeof rw_fire); memset(rw_who, 0, sizeof rw_who); memset(rw_made, 0, sizeof rw_made); for (int i = 0; i < RW_KARTS; i++) rw_who[i].hit = -1;
    rw_lines = 0;
}
static void rw_frame(ctx_t *c, uint32_t held, float dt) {   /* from every kart, every frame: once a frame */
    static uint32_t first; static int calls; if (!rw_ready) return;
    if (held != first) { if (++calls > 24) { first = held; calls = 0; } return; }
    calls = 0; rw_time += dt; rw_fx_tick(c, dt);
}
static uint32_t rw_pad_state(uint32_t kart) {   /* the buttons its player holds: 0x10 to 0x80 the four with signs; bits 16 and 17 the stick to a side */
    uint32_t i = ld_u32(kart + 0x54); return i < 4 ? rw_pads[i] : 0;
}

/* Road Trip's camera behind the snowball: further back and higher (its cameras' "Context_Snowball"; the PS3's list of situations ends one
 * before it). A camera (0x2F3B28, each frame) picks one of 23 situations and copies that one's 222 numbers (+0x9DC, 4440 bytes a
 * situation: five times 888); [0xF028DC] names one to take instead, 23 none. The snowball borrows the missile's, 11, and gives it back.
 * As in Road Trip it comes after a fall, the look back and the start, and before everything else. */
static const float rt_cam_snow[222] = {
    0, 6, 2, 2, 0, .1f, 10, 0, 0, 1, 5, .6f, 0, 0, 5, 6, 0, 0, .1f, 0, 0, 3, 0, 1, 5, 3, 0, 1, 35, 4, .5f, 2, 1, 2, .8f, 2, -6, 0, 5, 30, .8f, .19f,
    0, 0, 1, 35, 7, 3, 0, 1, 5, 10, .05f, 10, .2f, 8, .5f, -.65f, 0, 35, 95, 105, 10, 30, 0, 0, .5f, 1, 10, 30, 0, 0, 10, 5, 10, .5f, 20, 5, 100, 8,
    .05f, 0, -11, 0, 5, 10, 6, 1, .8f, 30, 2, .08f, -1, 0, .2f, 3, 0, 1, 35, 5, 15, 0, .7f, 5, 15, 0, .7f, .4f, 10, 30, 90, 90, 2, 1, .8f, .5f, 1, -7,
    0, 5, 10, -11, 0, 3.5f, 30, 20, 6, 5, 10, 0, .5f, 2, 1, .7f, 1, 2, 1, 100, .3f, .3f, 0, 1, .9f, 0, -8, 0, 6, 30, 1, 0, 1, 0, 10, 5, 1, .2f, 5, 10,
    0, .5f, .1f, .8f, 0, 0, 0, 0, 1, 35, 20, 2, 50, .4f, .9f, .9f, .9f, .3f, 0, .3f, 0, 0, 1, 5, 0, .8f, .6f, 6, .1f, .5f, .19f, 0, 0, .08f, 0, .7f,
    .7f, 0, 1, 1, -11, 0, 5, 10, 15, 6, 0, .1f, 1, 15, -5, 0, 5, 10, 1, .4f, 5, 0, 15, .5f, -11, 0, 3.5f, 30 };
static struct { uint32_t cam; float was[222 * 5]; } rt_cams[4];
enum { RT_CAM_NOW = 0x00F028DC, RT_CAM_NONE = 23, RT_CAM_LENT = 11, RT_CAM_AT = 0x9DC + RT_CAM_LENT * 4440 };
static int rt_cam_wants(uint32_t cam) {
    if (!rt_active || !rw_ready || ld_u32(cam + 0x30) == 3 || ld_u8(cam + 0x9BD) || ld_u8(cam + 0x9BE) || ld_u8(cam + 0x9BF)) return 0;
    uint32_t on = ld_u32(cam + 0x9AC), k = on ? rw_comp(ld_u32(on + 0x40), 0x014F3D58u) : 0;
    if (k < 0x10000 || ld_u8(k + 0x341) || ld_u8(k + 0x34A) || ld_u8(k + 0x3E0)) return 0;   /* falls, looks back, starts */
    for (int i = 0; i < RW_ITEMS; i++) if (rw_items[i].think && rw_items[i].kind == RWK_SNOWBALL && !rw_items[i].over && ld_u32(rw_items[i].item + 0x214) == ld_u32(k + 0xD8)) return 1;
    return 0;
}
/* 0x2F3B28, before (camera) */
void prehook_rt_camera(ctx_t *c) {
    uint32_t cam = ARG32(0), now = ld_u32(RT_CAM_NOW); int i = 0, want = cam && (now == RT_CAM_NONE || now == RT_CAM_LENT) && rt_cam_wants(cam);
    while (i < 4 && rt_cams[i].cam != cam) i++;
    if (want && i == 4) {
        for (i = 0; i < 4 && rt_cams[i].cam; i++) { }
        if (i < 4) {
            rt_cams[i].cam = cam; rw_get(cam + RT_CAM_AT, rt_cams[i].was, 222 * 5);
            for (int s = 0; s < 5; s++) { uint32_t to = cam + RT_CAM_AT + (uint32_t)s * 888; rw_put(to, rt_cam_snow, 222); for (uint32_t o = 232; o < 248; o += 4) st_u32(to + o, ld_u32(cam + 0x9DC + (uint32_t)s * 888 + o)); }   /* the width of view is the one of driving, with the player's setting */
            static int said; if (said++ < 20) printf("[roadtrip] camera: behind the snowball\n");
        } else want = 0;
    } else if (!want && i < 4) { rw_put(cam + RT_CAM_AT, rt_cams[i].was, 222 * 5); rt_cams[i].cam = 0; static int said; if (said++ < 20) printf("[roadtrip] camera: as before\n"); }
    if (want) st_u32(RT_CAM_NOW, RT_CAM_LENT); else if (now == RT_CAM_LENT) st_u32(RT_CAM_NOW, RT_CAM_NONE);
}
static void rt_cam_over(void) { memset(rt_cams, 0, sizeof rt_cams); if (ld_u32(RT_CAM_NOW) == RT_CAM_LENT) st_u32(RT_CAM_NOW, RT_CAM_NONE); }   /* the race is taken down, and its cameras with it */
