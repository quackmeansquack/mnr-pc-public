/* Road Trip weapons in a race (part of host.c). The Vita game has eight classes of weapons, this one four; its numbers come from the
 * player's own Road Trip files: the launcher writes them as Lua text (MNR_RT_ITEMS=<file>), nothing of them is in here.
 *
 * What the game has: the ItemManager's constructor (0x484028) reads the numbers of its 21 weapons from the Lua tables into static
 * blocks (0x481504, manager, name id, 0), then the lists of classes (0x483C4C: PodList, ItemTable, iPodFrequencies; room for 12
 * classes and 50 weapons, by name). 0x49DCB8 (manager, name id, object name) makes a weapon: the components of that name, and the
 * numbers copied from its blocks into them. Only those two know weapons by name, everything else goes by the lists.
 *
 * So a new weapon borrows the components of one the game has (its base): at the start the base's tables are exchanged for the new
 * weapon's, read into fresh blocks and kept (bank); when one is made, its blocks are put in place of the base's for the call. */
#define RT_LO 0x014900E8u          /* the static blocks and their "is set up" bytes */
#define RT_HI 0x01492D38u
#define RT_MAX 28
typedef struct { char name[40], base[24]; uint32_t id, base_id; uint8_t *bank; int shots, instead; float gap, angle; } rt_item_t;   /* gap: seconds between the shots of one press, 0 all at once */
static rt_item_t rt_items[RT_MAX];
static int rt_n;
static volatile int rt_active;     /* this race has Road Trip's weapons */
/* "Rt_X" is Road Trip's own X, a weapon both games have: it takes the place of the game's in such a race only */
static const rt_item_t *rt_item_of(uint32_t id) { for (int i = 0; i < rt_n; i++) if (rt_items[i].id == id && (rt_active || !rt_items[i].instead)) return &rt_items[i]; return NULL; }
static uint8_t *rt_fresh;          /* the blocks as they are before the game set any up */
static uint32_t rt_src, rt_len;    /* the Lua text, in guest memory */

static int rt_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *p = getenv("MNR_RT_ITEMS"); v = 0; FILE *f = p && *p ? fopen(p, "rb") : NULL;
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); char *t = n > 0 && n < 1 << 20 ? malloc((size_t)n + 1) : NULL;
            if (t && fread(t, 1, (size_t)n, f) == (size_t)n) { t[n] = 0; rt_src = gstrdup(t, (size_t)n); rt_len = (uint32_t)n; v = 1; }
            free(t); fclose(f);
        }
        if (p && *p) printf("[roadtrip] weapons: %s\n", v ? "on" : "the file can't be read");
    }
    return v;
}
static uint32_t rt_id(ctx_t *c, const char *s) { return rs_call(c, 0x001E09A0u, gstrdup(s, strlen(s)), 0xFFFFFFFFu); }
static void rt_classes_ready(ctx_t *c);
static void rw_read(ctx_t *c, char *text); static void rw_note_made(uint32_t obj, const char *name); static void rw_frame(ctx_t *c, uint32_t held, float dt); static void rw_clear(ctx_t *c);   /* rtweap.h */
static int rt_lua(ctx_t *c, uint32_t L, const char *text, char *out, size_t n) {
    static uint32_t name; if (!name) name = gstrdup("=mnr_roadtrip", 13);
    static uint32_t buf; if (!buf) { char z[256]; memset(z, ' ', sizeof z); buf = gstrdup(z, sizeof z); }
    size_t l = strlen(text); if (l > 255) return -1; memcpy(gp(buf), text, l);
    return lua_run_chunk(c, L, buf, (uint32_t)l, name, out, n);
}
/* 0x484028, before: the blocks as they come */
void prehook_rt_items_new(ctx_t *c) {
    (void)c; if (rt_fresh || !rt_on()) return;
    rt_fresh = malloc(RT_HI - RT_LO); if (rt_fresh) memcpy(rt_fresh, gp(RT_LO), RT_HI - RT_LO);
}
/* 0x483C4C (manager): the game's weapons are read, its lists are not. The lists get all eight classes; which of them a race
 * has is only their number (+28052, the new ones come last) and how often each comes, by place: twelve numbers a class at
 * +23780 (48 bytes a class) and again as a curve at +24912 (280 a class). */
static uint32_t rt_mgr;
static int rt_old_n;                     /* the game's own classes (4) */
static float rt_often[2][8][12];         /* [0] the game's, [1] Road Trip's */
static void rt_lists_set(int on) {
    if (!rt_mgr || !rt_n) return;
    for (int k = 0; k < rt_old_n; k++) for (int i = 0; i < 12; i++) {
        st_f32(rt_mgr + 23780u + 48u * k + 4u * i, rt_often[on][k][i]); st_f32(rt_mgr + 24912u + 280u * k + 4u * i, rt_often[on][k][i]);
    }
    st_u32(rt_mgr + 28052u, (uint32_t)(on ? rt_old_n + 4 : rt_old_n)); rt_active = on;
}
void f_00483c4c_orig(ctx_t *restrict c);
void native_rt_items_lists(ctx_t *restrict c) {
    if (!rt_on() || !rt_fresh) { f_00483c4c_orig(c); return; }
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 512) & ~(uint64_t)15; uint32_t L = ld_u32(0x0143ABA4u), mgr = (uint32_t)sv.r[3];
    rt_classes_ready(c); rt_mgr = 0; rt_active = 0;
    static uint32_t nm; if (!nm) nm = gstrdup("=mnr_roadtrip_items", 19);
    char r[2048] = "";
    if (L && lua_run_chunk(c, L, rt_src, rt_len, nm, r, sizeof r) == 0) {   /* gives "new=base,shots,gap,angle;..." */
        uint8_t *own = malloc(RT_HI - RT_LO); rt_n = 0;
        if (own) memcpy(own, gp(RT_LO), RT_HI - RT_LO);
        for (char *q = r; own && *q && rt_n < RT_MAX; ) {
            rt_item_t *t = &rt_items[rt_n]; int used = 0; char s[96];
            if (sscanf(q, "%39[A-Za-z0-9_]=%23[A-Za-z0-9_],%d,%f,%f;%n", t->name, t->base, &t->shots, &t->gap, &t->angle, &used) != 5 || !used) break;
            q += used; t->instead = !strncmp(t->name, "Rt_", 3); t->id = rt_id(c, t->name + 3 * t->instead); t->base_id = rt_id(c, t->base);
            snprintf(s, sizeof s, "RT_swap('%s')", t->name); if (rt_lua(c, L, s, NULL, 0)) continue;
            memcpy(gp(RT_LO), rt_fresh, RT_HI - RT_LO);
            c->r[3] = mgr; c->r[4] = t->base_id; c->r[5] = 0; call_guest(c, 0x00481504u);
            if (!t->bank) t->bank = malloc(RT_HI - RT_LO);
            if (t->bank) { memcpy(t->bank, gp(RT_LO), RT_HI - RT_LO); rt_n++; }
            rt_lua(c, L, "RT_back()", NULL, 0);
        }
        if (own) memcpy(gp(RT_LO), own, RT_HI - RT_LO);
        free(own); r[0] = 0; int bad = rt_lua(c, L, "return RT_lists()", r, sizeof r);   /* the old classes' new numbers, twelve each, in the list's order */
        const char *q = r; int got = 0; for (int used; !bad && got < 96 && sscanf(q, "%f%n", &rt_often[1][got / 12][got % 12], &used) == 1; q += used) got++;
        rw_read(c, (char *)gp(rt_src)); printf("[roadtrip] %d weapons read, %d numbers\n", rt_n, got); if (bad || !got || got % 12) rt_n = 0;
        rt_old_n = got / 12;
    }
    *c = sv; f_00483c4c_orig(c);
    if (rt_n && ld_u32(mgr + 28052u) == (uint32_t)rt_old_n + 4) {
        for (int k = 0; k < rt_old_n; k++) for (int i = 0; i < 12; i++) rt_often[0][k][i] = ld_f32(mgr + 23780u + 48u * k + 4u * i);
        rt_mgr = mgr; rt_lists_set(0); printf("[roadtrip] ready: %d classes and 4 of Road Trip's\n", rt_old_n);
    } else if (rt_n) { rt_n = 0; printf("[roadtrip] the lists have %u classes: off\n", ld_u32(mgr + 28052u)); }
}
/* 0x49DCB8, gate (manager, name id, object name): one of the new weapons is made from its base, with its own numbers */
int gate_rt_item_make(ctx_t *c) {
    if (!rt_n) return 0;
    static __thread int making; if (making) return 0;
    uint32_t id = (uint32_t)c->r[4]; const rt_item_t *t = rt_item_of(id);
    if (!t) { if (!rt_active) return 0; making = 1; call_guest(c, 0x0049DCB8u); making = 0; rw_note_made((uint32_t)c->r[3], ""); return 1; }   /* (where one of the new ones was before) */
    static __thread uint8_t own[RT_HI - RT_LO]; memcpy(own, gp(RT_LO), sizeof own); memcpy(gp(RT_LO), t->bank, sizeof own);
    c->r[4] = t->base_id; making = 1; call_guest(c, 0x0049DCB8u); making = 0;
    memcpy(gp(RT_LO), own, sizeof own); rw_note_made((uint32_t)c->r[3], t->name);
    static int said; if (said++ < 40) printf("[roadtrip] made %s (as %s): 0x%08x\n", t->name, t->base, (uint32_t)c->r[3]);
    return 1;
}

/* ---- the option: a row "Weapons: PS3 / Road Trip" in the race setup (single races, and online rooms on a server that knows them). Online the
 * host's choice goes to Bombd in bit 30 of the event settings' word +0x78 and comes back to everyone (server/bombd/
 * roadtrip-rooms.patch), as Extreme does; Bombd keeps out who has no Road Trip files (mnrpc/hello). MNR_RT_MODE=1: every race. */
static uint32_t rt_val, rt_widget, rt_screen;
static int rt_row_online, rt_keep, rt_online_keep;
static void rt_row(ctx_t *c, uint32_t screen) {   /* the race setup's list has just been built */
    if (!rt_on()) return;
    uint32_t ring = screen + 752, guard = 0; int online = 0, offline = 0;
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) {
        uint32_t w = n - 4;
        if (rt_val && ld_u32(w + 188) == rt_val) return;   /* already there */
        if (ld_u32(w + 188) == screen + 400 && ld_u32(w + 192) == 0x01380258u) online = 1;
        if (ld_u32(w + 188) == screen + 0x178 && ld_u32(w + 192) == 0x013801F8u) offline = 1;
    }
    rt_armed = 0; rt_online_armed = 0; rt_widget = 0;
    if (!offline && !(online && rt_server > 0)) return;
    static uint32_t labels, tag, caption;
    if (!labels) {
        uint32_t l = gmalloc(2 * 4); st_u32(l, gstrdup("PS3", 3)); st_u32(l + 4, gstrdup("Road Trip", 9));
        rt_val = gmalloc(4); tag = gstrdup("UIScreenRaceSetup::populateList", 31); caption = gstrdup("Weapons", 7); labels = l;
    }
    st_u32(rt_val, (uint32_t)(online ? rt_online_keep : rt_keep));
    ctx_t t = *c; t.r[1] -= 1024; uint32_t w = toggle_row(&t, tag, caption, rt_val, labels, 1); if (!w) return;
    uint32_t node = w + 4, tail = ld_u32(ring); st_u32(tail + 4, node); st_u32(node, tail); st_u32(node + 4, ring); st_u32(ring, node);
    rt_widget = w; rt_screen = screen; rt_row_online = online;
    static int nlog; if (nlog++ < 4) printf("[roadtrip] %s race setup: Weapons row (current %u)\n", online ? "online" : "offline", ld_u32(rt_val));
}
static void rt_row_poll(uint32_t screen) {   /* before each update of the race setup screen */
    if (!rt_widget || screen != rt_screen) return;
    int v = ld_u32(rt_val) == 1;
    if (rt_row_online) rt_online_armed = rt_online_keep = v; else rt_armed = rt_keep = v;
}
static int rt_want(ctx_t *c) {
    static int all = -1; if (all < 0) { const char *e = getenv("MNR_RT_MODE"); all = e && atoi(e); }
    if (!rt_n || !rt_mgr) return 0;
    if (all) return 1;
    if (game_online) return rt_room;
    if (!rt_armed || sc_in_studio) return 0;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; uint32_t s = race_setup_now(c); *c = sv;
    return s && !ld_u8(s + 0x2F7) && !ld_u8(s + 0x2EF);   /* (not career, not split screen) */
}
/* ---- in the race
 * What a kart holds (0x5A1C60 makes it): +64 its object, +140 level (0 none, 1 to 3), +148 the class's name id, +192 the fire
 * control (+84 state, +96 what to fire: 1 the weapon, 2 the secondary). 0x5A4C3C (held, 1 or 2) names the weapon, 0x5A2718
 * fires it, 0x5A4BE4 empties it. 0x5A2718 leaves it in the slot: 0x5A45C8, its only caller, takes it out afterwards (0x5A4E74). */
typedef struct { const char *name, *as; const char *shown[3]; uint32_t id, as_id, as_text; } rt_class_t;
static rt_class_t rt_classes[4] = {   /* (the names players see: Road Trip's WEAPON_..._LVL texts) */
    { "Nature", "Gun", { "Pebble Blaster", "Dust Devils", "Rockslide" }, 0, 0, 0 }, { "Fire", "Gun", { "Flaming Fury", "Triple Fury", "Phoenix" }, 0, 0, 0 },
    { "Ice", "Sonic", { "Freeze Spray", "Ice Vortex", "Snow Boulder" }, 0, 0, 0 }, { "Mine", "Gun", { "Plutonium Mine", "Toxic Cloud", "Toxic Cesspool" }, 0, 0, 0 } };
static float rt_cash[3] = { .1f, .25f, .5f };   /* what a weapon is worth: a part of the whole boost meter, by level */
static struct { uint32_t held, cls, level; float t; } rt_had[16]; static int rt_hads;   /* what each kart holds, and since when */
static void rt_burst(ctx_t *c, uint32_t h, float dt);
static struct { uint32_t held, id, cls, level; int left, n; float wait; } rt_ammo[16];   /* left: shots of a burst still to come */
static __thread int rt_ai;   /* a computer driver is deciding: to it, a new weapon is the one it is built on */

static void rt_classes_ready(ctx_t *c) {
    if (rt_classes[3].as_id) return;
    for (int i = 0; i < 4; i++) { rt_class_t *k = &rt_classes[i]; k->id = rt_id(c, k->name); k->as_text = gstrdup(k->as, strlen(k->as)); k->as_id = rt_id(c, k->as); }
}
/* the weapon a computer driver takes a new one for. It doesn't know the secondaries (0x2C0F30 compares 16 names): it lays a mine
 * when it would set off a sonic bomb, with someone close by */
static uint32_t rt_seen_as(ctx_t *c, uint32_t id) {
    static uint32_t bomb; if (!bomb) bomb = rt_id(c, "SonicBomb");
    static const char *const as[4][2] = { { "IceVortex", "SonicCannon" }, { "IceSnowball", "SonicCannon" }, { "FirePhoenix", "Seekr" }, { "NatureBoulderLauncher", "Seekr" } }; static uint32_t as_id[4];   /* (their base only lends its parts) */
    if (!as_id[0]) for (int i = 0; i < 4; i++) as_id[i] = rt_id(c, as[i][1]);
    for (int i = 0; i < rt_n; i++) if (rt_items[i].id == id && !rt_items[i].instead) { for (int k = 0; k < 4; k++) if (!strcmp(rt_items[i].name, as[k][0])) return as_id[k]; return strcmp(rt_items[i].base, "GunSecondary") ? rt_items[i].base_id : bomb; }
    return id;
}

/* 0x2C0F30: a computer driver decides whether to fire, and what */
void f_002c0f30_orig(ctx_t *restrict c);
void native_rt_ai_use(ctx_t *restrict c) { rt_ai++; f_002c0f30_orig(c); rt_ai--; }
/* 0x2C0E20, before (class, ...): how keen it is on that class */
void prehook_rt_ai_class(ctx_t *c) { if (rt_n) for (int i = 0; i < 4; i++) if (rt_classes[i].id == ARG32(0)) { c->r[3] = rt_classes[i].as_id; return; } }

/* 0x5A2530 (held, the kart's state), every frame: the number of the class held, 1 to 4 by its name, 0 for one it doesn't know.
 * With a 0 the fire control (0x5A04D4) takes neither button: no shot and no cash-in, for players and computer drivers */
void f_005a2530_orig(ctx_t *restrict c);
void native_rt_class_number(ctx_t *restrict c) {
    uint32_t h = ARG32(0), s = ARG32(1); f_005a2530_orig(c);
    if (!rt_active || !h || !s || ld_u32(s + 708)) return;
    for (int i = 0; i < 4; i++) if (rt_classes[i].id && rt_classes[i].id == ld_u32(h + 148)) { st_u32(s + 708, strcmp(rt_classes[i].as, "Sonic") ? 1 : 3); return; }
}
/* MNR_RT_TRY=<seconds> (tests): every kart gets the new weapons one after the other and fires each at once, that often; every
 * fourth is cashed in instead. MNR_RT_TRY_ONLY=<name>,...: only those, never cashed in. 0x5A45C8, before (held): every frame */
static const char *const rt_try_names[24] = { "NatureSeedPod", "NatureBeeSwarm", "NatureBoulderLauncher", "Fireball", "Fireballs", "FirePhoenix", "IceBolt", "IceVortex", "IceSnowball", "Mine1", "Mine2", "Mine3",
    "Straight_MkII", "Seekr", "HydraBase", "BoltSeek", "BoltChain", "BoltStorm", "SonicBomb", "SonicCannon", "SonicQuake", "SuperCrg_lv1", "SuperCrg_lv2", "TetheredPortal" };
/* 0x67441C, gate (the player's statistics, number, amount): it doesn't look whether there is such a number (+8: how many). Each
 * weapon used is counted by its class, and Road Trip's have no place there: their shots went into what lies behind the list, the
 * first statue of the ModSpot, whose kind picks the script that makes it. MNR_RT_STATS=1 (tests): what is counted, and that statue */
static int rt_stats_said(void) { static int v = -1; if (v < 0) { const char *e = getenv("MNR_RT_STATS"); v = e && atoi(e); } return v; }
int gate_rt_stat_add(ctx_t *c) {
    uint32_t s = ARG32(0), n = ARG32(1); if (!s) return 0;
    int none = n >= ld_u32(s + 8); static int said;
    if (none ? said++ < 8 : rt_stats_said() && rt_active) printf("[roadtrip] statistic %u of %u%s, from %08x\n", n, ld_u32(s + 8), none ? ": there is none" : "", (uint32_t)c->lr);
    if (none && rt_stats_said() < 2) c->r[3] = 0;
    return none && rt_stats_said() < 2;   /* (2: count it all the same, as before) */
}
static void rt_statue_look(void) {
    static uint32_t was; uint32_t m = ld_u32(0x0137F3E0u), s = m ? ld_u32(m + 0x10) : 0, v = s ? ld_u32(s + 0x28) : 0;
    if (v != was) { printf("[roadtrip] the first statue's kind: %u -> %u\n", was, v); was = v; }
}
static unsigned rt_tick;   /* now and then: which weapons does this race have */
void prehook_rt_held_frame(ctx_t *c) {
    if (!rt_n) return;
    if (rt_tick++ % 32 == 0) { int w = rt_want(c); if (w != rt_active) { rw_clear(c); memset(rt_ammo, 0, sizeof rt_ammo); rt_hads = 0; rt_lists_set(w); printf("[roadtrip] this race has %s weapons\n", w ? "Road Trip's" : "the game's own"); } }
    if (rt_stats_said()) rt_statue_look();
    if (!rt_active) return;
    rw_frame(c, ARG32(0), (float)c->f[1].d); rt_burst(c, ARG32(0), (float)c->f[1].d);
    {   /* what the karts pick up */
        static int said; uint32_t h = ARG32(0), cls = ld_u32(h + 148), lv = ld_u32(h + 140); int w = 0;
        while (w < rt_hads && rt_had[w].held != h) w++;
        if (w == rt_hads && rt_hads < 16) rt_had[rt_hads++].held = h;
        if (w < 16) rt_had[w].t += (float)c->f[1].d;
        if (w < 16 && (rt_had[w].cls != cls || rt_had[w].level != lv)) {
            rt_had[w].cls = cls; rt_had[w].level = lv; rt_had[w].t = 0; const char *n = "one of the game's own"; for (int i = 0; i < 4; i++) if (rt_classes[i].id == cls) n = rt_classes[i].name;
            if ((lv || rt_stats_said()) && said++ < (rt_stats_said() ? 600 : 80)) printf("[roadtrip] kart %d has %s %u\n", w, n, lv);
        }
    }
    static float every = -1; static const char *only;
    if (every < 0) { const char *e = getenv("MNR_RT_TRY"); every = e ? (float)atof(e) : 0; only = getenv("MNR_RT_TRY_ONLY"); }
    if (every <= 0 || !rt_n) return;
    static struct { uint32_t held; float t; int k; } who[16]; static int whos; uint32_t h = ARG32(0); int w = 0;
    while (w < whos && who[w].held != h) w++;
    if (w == whos) { if (whos == 16) return; who[w].held = h; who[w].t = -12 - .37f * w; who[w].k = w * 5; whos++; }
    who[w].t += (float)c->f[1].d; if (who[w].t < every) return;
    uint32_t fc = ld_u32(h + 192); if (!fc) return;
    static int give = -1; if (give < 0) { const char *e = getenv("MNR_RT_GIVE"); give = e && atoi(e); }   /* (hand out only, to who has nothing: they fire themselves) */
    if (give && ld_u32(h + 140)) return;
    who[w].t = 0; int k = who[w].k++ % 12, cash = !(only && *only) && who[w].k % 4 == 0;
    if (only && *only) {   /* the next one of the list */
        int n = 1, at; for (const char *q = only; *q; q++) n += *q == ',';
        at = (who[w].k - 1) % n; const char *q = only; while (at--) q = strchr(q, ',') + 1;
        size_t l = strcspn(q, ","); for (int i = 0; i < 24; i++) { const char *m = rt_try_names[i]; if (strlen(m) == l && !memcmp(m, q, l)) k = i; }
    }
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 512) & ~(uint64_t)15;
    static const char *const both[4] = { "Gun", "Bolt", "Sonic", "SuperCrg" }; const char *cn = k < 12 ? rt_classes[k / 3].name : both[k / 3 - 4]; uint32_t ci = k < 12 ? rt_classes[k / 3].id : rt_id(c, cn);
    st_u32(h + 148, ci); st_u32(h + 140, (uint32_t)(k % 3 + 1)); if (give) { *c = sv; return; }
    uint32_t was = ld_u32(fc + 96); st_u32(fc + 96, cash ? 2 : 1);
    static int said; if (said++ < 60) printf("[roadtrip] try: kart %d %s %s %d\n", w, cash ? "cashes in" : "fires", cn, k % 3 + 1);
    for (int i = 0; i < rt_hads; i++) if (rt_had[i].held == h) { rt_had[i].cls = ci; rt_had[i].level = (uint32_t)(k % 3 + 1); rt_had[i].t = 1; }
    c->r[3] = h; call_guest(c, 0x005A2718u); c->r[3] = h; call_guest(c, 0x005A4E74u); st_u32(fc + 96, was); *c = sv;
}
void f_005a4c3c_orig(ctx_t *restrict c);
void native_rt_held_weapon(ctx_t *restrict c) {
    f_005a4c3c_orig(c);
    if (!rt_active || (uint32_t)c->r[3] + 1 < 2) return;
    if (rt_ai) { uint32_t id = (uint32_t)c->r[3]; ctx_t sv = *c; id = rt_seen_as(c, id); *c = sv; c->r[3] = id; }
}
static void rt_cam_over(void);
/* 0x365980 (world, ...), before: a race or the ModSpot is taken down ("*** Exit Race"; +0x281: there is one). Effects, shots and hits
 * still under way end here, with the karts they hang on; the first kart of what comes next asks again which weapons it has */
void prehook_rt_race_over(ctx_t *c) {
    uint32_t w = ARG32(0); if (!rt_n || !rt_active || !w || !ld_u8(w + 0x281)) return;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 512) & ~(uint64_t)15; rw_clear(c); *c = sv;
    memset(rt_ammo, 0, sizeof rt_ammo); rt_hads = 0; rt_tick = 0;
    rt_cam_over();
}
static __thread uint32_t rt_unused;   /* nothing was fired: 0x5A45C8 must leave what this one holds alone */
static void rt_keep_it(uint32_t h, uint32_t fc) { rt_unused = h; st_u32(fc + 84, 0); st_u32(fc + 100, 0); }   /* the button counts from the start again, as after a shot */
/* 0x5A4E74, gate (held): the weapon has been used */
int gate_rt_used(ctx_t *c) { uint32_t h = ARG32(0), keep = rt_unused; rt_unused = 0; return rt_active && h && keep == h; }
static __thread float rt_turn;   /* radians to the left of where the kart points: the weapon being made goes that way */
static int rt_ammo_of(uint32_t h) {
    int a = 0; while (a < 16 && rt_ammo[a].held && rt_ammo[a].held != h) a++;
    if (a < 16) rt_ammo[a].held = h;
    return a;
}
/* 0x49E3B8, before (manager, name id, the kart's matrix, its speed, ...): a fan of shots */
void prehook_rt_item_start(ctx_t *c) {
    uint32_t m = ARG32(2); if (rt_turn == 0 || m < 0x10000) return;
    static __thread uint32_t own; if (!own) own = gmalloc(64);
    float s = sinf(rt_turn), k = cosf(rt_turn); memcpy(gp(own), gp(m), 64);
    static int at = -1; if (at < 0) at = fabsf(ld_f32(m + 20)) > fabsf(ld_f32(m + 40)) ? 0 : 1;   /* the row that is up: the second (0) or the third (1) */
    uint32_t x = m, y = m + (at ? 16u : 32u);
    for (uint32_t i = 0; i < 12; i += 4) { float u = ld_f32(x + i), v = ld_f32(y + i); st_f32(own + i, u * k + v * s); st_f32(own + (y - m) + i, v * k - u * s); }
    static int said; if (said++ < 3) printf("[roadtrip] matrix %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f\n", ld_f32(m), ld_f32(m + 4), ld_f32(m + 8), ld_f32(m + 16), ld_f32(m + 20), ld_f32(m + 24), ld_f32(m + 32), ld_f32(m + 36), ld_f32(m + 40));
    c->r[5] = own;
}
/* 0x5A2718 (held): fires. The secondary's button turns the weapon into boost instead; and some of Road Trip's have more than one shot */
void f_005a2718_orig(ctx_t *restrict c);
void native_rt_fire(ctx_t *restrict c) {
    uint32_t h = ARG32(0), fc = h ? ld_u32(h + 192) : 0, level = h ? ld_u32(h + 140) : 0, cls = h ? ld_u32(h + 148) : 0;
    rt_unused = 0;
    if (!rt_active || !fc || !level) { f_005a2718_orig(c); return; }
    for (int i = 0; i < 16; i++) if (rt_ammo[i].held == h && rt_ammo[i].left > 0) { rt_keep_it(h, fc); return; }   /* the last one is still firing: this one, picked up since, waits */
    if (ld_u32(fc + 96) == 2) {
        for (int i = 0; i < rt_hads; i++) if (rt_had[i].held == h && rt_had[i].t <= .6f) { rt_keep_it(h, fc); return; }   /* not at once */
        uint32_t obj = ld_u32(h + 64), id = ld_u32(0x14F3E90u), b = id ? rp_comp_id(obj, id) : 0; float was = 0, now = 0;
        if (b) { float all = ld_f32(b + 424); was = ld_f32(b + 432); now = was + rt_cash[level > 3 ? 2 : level - 1] * all; if (now > all) now = all; if (now > was) st_f32(b + 432, now); }
        static int said; if (said++ < 40) printf("[roadtrip] cashed in level %u: boost %.2f -> %.2f\n", level, was, now);
        c->r[3] = h; call_guest(c, 0x005A4BE4u);
        return;
    }
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; c->r[4] = 1; f_005a4c3c_orig(c); uint32_t id = (uint32_t)c->r[3]; *c = sv;
    const rt_item_t *t = rt_item_of(id);
    int n = t ? t->shots : 1, a = n > 1 ? rt_ammo_of(h) : 16; float deg = t ? t->angle * 0.0174533f : 0;
    if (a == 16) { f_005a2718_orig(c); return; }
    for (int i = 0; i < (t->gap == 0 ? n : 1); i++) {   /* all at once: the middle one last, so the kart's own sound and flash are its */
        st_u32(h + 140, level); st_u32(h + 148, cls); *c = sv;
        rt_turn = t->gap == 0 ? deg * ((float)((i + n / 2 + 1) % n) - (float)(n - 1) / 2) : 0; f_005a2718_orig(c); rt_turn = 0;
    }
    if (t->gap == 0) return;
    rt_ammo[a].id = id; rt_ammo[a].cls = cls; rt_ammo[a].level = level; rt_ammo[a].left = n - 1; rt_ammo[a].n = n; rt_ammo[a].wait = t->gap;
}
/* the rest of a burst: one press fires all shots of a weapon like that, one after the other. Not while the kart is hit. The slot is
 * empty by then, or has something new: it gets the burst's weapon for the shot only */
static void rt_burst(ctx_t *c, uint32_t h, float dt) {
    int a = 0; while (a < 16 && rt_ammo[a].held != h) { if (!rt_ammo[a].held) return; a++; }
    if (a == 16 || rt_ammo[a].left < 1) return;
    uint32_t kart = rp_comp_id(ld_u32(h + 64), ld_u32(0x14F3D58u)), fc = ld_u32(h + 192); const rt_item_t *t = rt_item_of(rt_ammo[a].id);
    if (!t || !fc) { rt_ammo[a].left = 0; return; }
    if (kart && ld_u32(kart + 0x2F4) || (rt_ammo[a].wait -= dt) > 0) return;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 512) & ~(uint64_t)15; uint32_t what = ld_u32(fc + 96), level = ld_u32(h + 140), cls = ld_u32(h + 148);
    st_u32(h + 140, rt_ammo[a].level); st_u32(h + 148, rt_ammo[a].cls); st_u32(fc + 96, 1); c->r[3] = h; f_005a2718_orig(c);
    rt_ammo[a].wait += t->gap; st_u32(fc + 96, what); *c = sv; rt_ammo[a].left--; st_u32(h + 140, level); st_u32(h + 148, cls);
    static int said; if (said++ < 40) printf("[roadtrip] %s: shot %d of %d\n", t->name, rt_ammo[a].n - rt_ammo[a].left, rt_ammo[a].n);
}
/* The race screen's weapon (0x783BF0): its name (0x25B6F4, texts, name id, the text to replace) and picture (0x1DB47C, printf into a text) */
static int rt_hud(ctx_t *c) { uint32_t lr = (uint32_t)c->lr; return rt_active && lr >= 0x00783BF0u && lr < 0x00784900u; }
void prehook_rt_hud_name(ctx_t *c) {
    if (!rt_hud(c)) return;
    uint32_t o = ARG32(2), s = o ? ld_u32(o + 12) : 0; char n[24]; int lv;
    if (!s || sscanf((const char *)gp(s), "WEAPON_%23[A-Za-z]_LVL%d", n, &lv) != 2 || lv < 1 || lv > 3) return;
    for (int i = 0; i < 4; i++) if (!strcasecmp(n, rt_classes[i].name)) {
        static uint32_t text[4][3]; const char *w = rt_classes[i].shown[lv - 1]; if (!text[i][lv - 1]) text[i][lv - 1] = gstrdup(w, strlen(w));
        ctx_t sv = *c; c->r[3] = o; c->r[4] = text[i][lv - 1]; call_guest(c, 0x001D7674u); *c = sv; return;
    }
}
void prehook_rt_hud_picture(ctx_t *c) {
    if (!rt_hud(c) || ARG32(1) != 0x00DF6330u || !ARG32(2)) return;
    for (int i = 0; i < 4; i++) if (!strcasecmp((const char *)gp(ARG32(2)), rt_classes[i].name)) { c->r[5] = rt_classes[i].as_text; return; }
}
/* 0x4A3194 (manager, weapon): the text object with its class. The marker of a weapon on its way (0x789318) has pictures for the
 * game's own classes only */
void f_004a3194_orig(ctx_t *restrict c);
void native_rt_class_text(ctx_t *restrict c) {
    uint32_t lr = (uint32_t)c->lr; f_004a3194_orig(c); uint32_t o = (uint32_t)c->r[3], s = rt_active && o ? ld_u32(o + 12) : 0;
    if (!s || lr < 0x00789318u || lr >= 0x00789700u) return;
    for (int i = 0; i < 3; i++) if (!strcmp((const char *)gp(s), rt_classes[i].name)) {   /* (it has one for mines) */
        static uint32_t text[3]; if (!text[i]) { uint32_t t = gmalloc(28); memcpy(gp(t), gp(o), 28); st_u32(t + 12, rt_classes[i].as_text); st_u32(t + 16, (uint32_t)strlen(rt_classes[i].as)); text[i] = t; }
        c->r[3] = text[i]; return;
    }
}
