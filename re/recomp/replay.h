/* Race replays: every race is written to <MNR>/replays as it is driven, for the launcher's Replays page to show. Included by
 * host.c. MNR_REPLAYS: how many races are kept (10 when not set), 0 = none; saved ones (replays/saved) are never touched.
 *
 * What is recorded is what the game draws: once a frame, before the game's clock steps (0x1B0B74, the main thread), the
 * places of every kart, its wheels, suspension and driver with all their bones, and of every object of the track that
 * moves. The models and pictures themselves stay in the game's own files; the paint of karts and drivers, which the game
 * bakes and keeps in DATA/COMPOSITES, goes along, as does the track (.TRK and .CMD), so a replay outlives both.
 *
 * The game's objects (UFG engine):
 * - SimObject: name +0x24, number of components +0x44, their table +0x4C (0x18 bytes each: component, instance, 4 type ids;
 *   a type id is the CRC-32 (0x04C11DB7, most significant bit first, start ~0, not inverted) of the class's name).
 * - TransformNodeComponent: world matrix +0xE0 (rows, the place in the fourth).
 * - KartRenderComponent: nodes from +0x43C (0 body, 1..4 wheels), models by level of detail (16 bytes apart, the id +4):
 *   wheels +0x68 + 0x68 * i, body +0x3A8; the suspension's animation components +0x254 + 0x68 * i.
 * - CharacterAnimationComponent: creature +0x54, its body [+0x80]: node +0x38, what hangs on it [+0x80], pose +0x84.
 *   Pose (hkaPose): skeleton +0, bones in their parents' axes +4 (count +8; 48 bytes: place, turn, size), in the model's
 *   axes +16. Skeleton: parents (int16) +4, bones (name first) +12. What hangs on it: skinned models, list at +0x98,
 *   solid ones, list at +0xA4 (bone +0x48, shown +0x4C, matrix +0x50); links are the entry's first words, ids from +0x14.
 * - SceneModelComponent (the track's models, list at 0x143E104, link +0x48): object +0x40, model id +0x64, node +0x98,
 *   +0xEC: shown when 0x50000 is set and the top byte is 0 (0x200100).
 *
 * The file: "MNRP", version, then parts: name (4), size (4, little endian), data. INFO (JSON, last), RACR (JSON: a racer,
 * again when something about it changes), PROP (track objects as they first are), FRMS (zlib: some seconds of frames,
 * readable without the ones before), TRCK / TCMD (the track's files), TEXT (one baked picture).
 * FRMS: frames, racers, how many numbers each racer has; then one number after the other through all of the frames: the
 * time (1/10000 s), the racers' numbers, then how many objects moved, which, and their 13 numbers. Whole numbers, each as
 * how far it is from going on as the two before it (an object's first from its place in PROP), zigzag, 7 bits a byte;
 * zeros as 0 and how many more follow.
 * Weapons: number 15 of a racer is what it holds (1 missiles, 2 lightning, 3 sonic, 4 super charge; the level << 4) and whether its
 * shield is up (256), 16 what hit it (the game's stun states, 0 none), 17 its boost meter: 1 + thousandths of the whole (0: not known), and
 * what it does (<< 11): 1 boosting, 2 super charge, 3 super charge nearly over. ITEM (zlib): for every frame in which something fired is about,
 * the time and how many, then each: its number, which weapon (rp_items), 1 byte and 2 free, the place (1/4096 m), the turn (1/32767).
 * - KartComponent: shield up +0x2F1, stun state +0x2F4. KartLadderItemManager: level +0x8C, class (a name's id) +0x94.
 * - ItemManager ([[0x147DFFC] + 0x1C]): 124 slots of 0x4C from +0x8C: weapon (its name's id) +4, SimObject +0x10, named "<number>_<weapon>". */
enum { RP_MAXR = 16, RP_NODES = 11, RP_POSES = 6, RP_STATE = 20, RP_MAXBONES = 100, RP_MAXCH = RP_STATE + RP_NODES * 8 + (40 + 4 * 8 + RP_MAXBONES) * 7,
       RP_PROPCH = 13, RP_MAXPROPS = 40000, RP_BLOCK = 24 << 20 };
typedef struct { uint8_t *p; size_t n, cap; } rp_buf;
static void rp_need(rp_buf *b, size_t n) { if (b->n + n > b->cap) { size_t c = b->cap ? b->cap : 4096; while (c < b->n + n) c *= 2; uint8_t *q = realloc(b->p, c); if (!q) abort(); b->p = q; b->cap = c; } }
static void rp_put(rp_buf *b, const void *d, size_t n) { rp_need(b, n); memcpy(b->p + b->n, d, n); b->n += n; }
static void rp_fmt(rp_buf *b, const char *f, ...) { va_list a; va_start(a, f); rp_need(b, 512); int n = vsnprintf((char *)b->p + b->n, 512, f, a); va_end(a); if (n > 0) b->n += n < 511 ? (size_t)n : 511; }
static void rp_str(rp_buf *b, const char *s, int max) {   /* a JSON string */
    rp_put(b, "\"", 1);
    for (int i = 0; i < max && s[i]; i++) { unsigned char k = (unsigned char)s[i]; if (k == '"' || k == '\\') rp_put(b, "\\", 1); if (k < 32) rp_put(b, " ", 1); else rp_put(b, &k, 1); }
    rp_put(b, "\"", 1);
}
static inline uint8_t *rp_var(uint8_t *p, uint32_t v) { while (v >= 128) { *p++ = (uint8_t)(v | 128); v >>= 7; } *p++ = (uint8_t)v; return p; }
/* The numbers of a block in their order, zeros counted. */
typedef struct { rp_buf *b; uint32_t zeros; } rp_col;
static void rp_zeros(rp_col *c) { if (!c->zeros) return; rp_need(c->b, 8); uint8_t *p = c->b->p + c->b->n; *p++ = 0; p = rp_var(p, c->zeros - 1); c->b->n = (size_t)(p - c->b->p); c->zeros = 0; }
static inline void rp_num(rp_col *c, uint32_t d) {
    if (!d) { c->zeros++; return; }
    rp_zeros(c); rp_need(c->b, 8); d = d << 1 ^ (uint32_t)((int32_t)d >> 31); uint8_t *p = rp_var(c->b->p + c->b->n, d); c->b->n = (size_t)(p - c->b->p);
}
static void rp_plain(rp_buf *b, uint32_t v) { rp_need(b, 8); uint8_t *p = rp_var(b->p + b->n, v); b->n = (size_t)(p - b->p); }
static uint32_t rp_id(const char *s) { uint32_t c = ~0u; for (; *s; s++) { c ^= (uint32_t)(uint8_t)*s << 24; for (int k = 0; k < 8; k++) c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1; } return c; }
static inline int rp_ok(uint32_t p) { return p >= 0x10000 && p < 0x60000000u && !(p & 3); }

/* ---- the writer: its own thread, so the race never waits for packing or the disk */
typedef struct rp_job { struct rp_job *next; char tag[5]; int pack; rp_buf d; char end; int F, nr, n[16], m; } rp_job;   /* end: 1 keep the file, 2 throw it away, 3 a new one (its name) */
static struct { plat_mutex_t m; plat_cond_t c; rp_job *first, **last; int on; FILE *f; char part[PLAT_PATH_MAX], name[PLAT_PATH_MAX]; } rp_w;
static void rp_part(const char *tag, const void *d, size_t n) { uint8_t h[8]; memcpy(h, tag, 4); for (int i = 0; i < 4; i++) h[4 + i] = (uint8_t)(n >> 8 * i); fwrite(h, 1, 8, rp_w.f); fwrite(d, 1, n, rp_w.f); }
static int rp_keep(void) { static int k = -1; if (k < 0) { const char *e = getenv("MNR_REPLAYS"); k = e && *e ? atoi(e) : 10; if (k < 0) k = 0; } return k; }
static int rp_cmp(const void *a, const void *b) { return strcmp((const char *)b, (const char *)a); }
static void rp_prune(void) {   /* the oldest go (the names are dates) */
    char dir[PLAT_PATH_MAX]; snprintf(dir, sizeof dir, "%s" PSEP "replays", mnr_root);
    static char list[512][64]; int n = 0; plat_dir_t *h = plat_dir_open(dir, "race_*.mnrreplay"); plat_dirent_t e;
    if (!h) return;
    while (n < 512 && plat_dir_next(h, &e)) if (strlen(e.name) < 64) strcpy(list[n++], e.name);
    plat_dir_close(h); qsort(list, (size_t)n, 64, rp_cmp);
    for (int i = rp_keep(); i < n; i++) { char f[PLAT_PATH_MAX + 80]; snprintf(f, sizeof f, "%s" PSEP "%s", dir, list[i]); plat_remove(f); }
}
/* Files a game that was closed in the middle of a race left behind. (One that is being written can't be removed on Windows; two games don't share a folder elsewhere.) */
static void rp_sweep(void) {
    char dir[PLAT_PATH_MAX], f[PLAT_PATH_MAX + 400]; plat_dirent_t e; snprintf(dir, sizeof dir, "%s" PSEP "replays", mnr_root);
    for (int i = 0; i < 64; i++) { plat_dir_t *h = plat_dir_open(dir, "race_*.mnrreplay.part"); if (!h) return; int got = plat_dir_next(h, &e); plat_dir_close(h); if (!got) return; snprintf(f, sizeof f, "%s" PSEP "%s", dir, e.name); if (!plat_remove(f)) return; }
}
/* A block of frames as the race left it (each: time, how many objects, the racers' numbers, the objects' numbers; at the end
 * the objects' index and first numbers), one number after the other through the frames. */
static void rp_block(rp_job *j, rp_buf *o) {
    const int32_t *w = (const int32_t *)j->d.p, **row = malloc(sizeof *row * (size_t)j->F); if (!row) return;
    int all = 0; for (int s = 0; s < j->nr; s++) all += j->n[s];
    const int32_t *q = w; for (int f = 0; f < j->F; f++) { row[f] = q; q += 2 + all + RP_PROPCH * q[1]; }
    rp_plain(o, (uint32_t)j->F); rp_plain(o, (uint32_t)j->nr); for (int s = 0; s < j->nr; s++) rp_plain(o, (uint32_t)j->n[s]);
    rp_col c = {o, 0};
    for (int k = -1; k < all; k++) {
        int at = k < 0 ? 0 : 2 + k; uint32_t v = 0, d = 0;
        for (int f = 0; f < j->F; f++) { uint32_t x = (uint32_t)row[f][at], e = x - v; rp_num(&c, f ? e - d : e); if (f) d = e; v = x; }
    }
    rp_zeros(&c);
    uint8_t *moved = calloc(1, (size_t)j->m + 1); int nm = 0; if (!moved) { free(row); return; }
    for (int i = 0; i < j->m; i++) { const int32_t *first = q + i * (1 + RP_PROPCH) + 1; for (int f = 0; f < j->F && !moved[i]; f++) if (i < row[f][1] && memcmp(row[f] + 2 + all + i * RP_PROPCH, first, 4 * RP_PROPCH)) { moved[i] = 1; nm++; } }
    rp_plain(o, (uint32_t)nm); for (int i = 0; i < j->m; i++) if (moved[i]) rp_plain(o, (uint32_t)q[i * (1 + RP_PROPCH)]);
    for (int i = 0; i < j->m; i++) {
        if (!moved[i]) continue; const int32_t *first = q + i * (1 + RP_PROPCH) + 1;
        for (int k = 0; k < RP_PROPCH; k++) {
            uint32_t v = (uint32_t)first[k], d = 0;
            for (int f = 0; f < j->F; f++) { uint32_t x = (uint32_t)(i < row[f][1] ? row[f][2 + all + i * RP_PROPCH + k] : first[k]), e = x - v; rp_num(&c, f ? e - d : e); if (f) d = e; v = x; }
        }
    }
    rp_zeros(&c); free(moved); free(row);
}
static int rp_thread(void *arg) {
    (void)arg;
    for (;;) {
        plat_mutex_lock(&rp_w.m); while (!rp_w.first) plat_cond_wait(&rp_w.c, &rp_w.m, PLAT_INFINITE);
        rp_job *j = rp_w.first; rp_w.first = j->next; if (!rp_w.first) rp_w.last = &rp_w.first; plat_mutex_unlock(&rp_w.m);
        if (j->end == 3) {
            snprintf(rp_w.name, sizeof rp_w.name, "%s", (const char *)j->d.p); snprintf(rp_w.part, sizeof rp_w.part, "%s.part", rp_w.name);
            if (rp_w.f) fclose(rp_w.f);
            rp_sweep();
            rp_w.f = fopen(rp_w.part, "wb"); if (rp_w.f) fwrite("MNRP\1\0\0\0", 1, 8, rp_w.f); else printf("[replay] can't write %s\n", rp_w.part);
        } else if (rp_w.f) {
            if (j->end) {
                fclose(rp_w.f); rp_w.f = NULL;
                if (j->end == 1 && plat_rename(rp_w.part, rp_w.name)) { printf("[replay] written: %s\n", rp_w.name); rp_prune(); } else plat_remove(rp_w.part);
            } else if (j->F) { rp_buf b = {0}; rp_block(j, &b); size_t n; uint8_t *z = b.n ? img_zlib(b.p, b.n, &n) : NULL; if (z) rp_part(j->tag, z, n); free(z); free(b.p); }
            else if (j->pack) { size_t n; uint8_t *z = img_zlib(j->d.p, j->d.n, &n); if (z) rp_part(j->tag, z, n); free(z); }
            else rp_part(j->tag, j->d.p, j->d.n);
        }
        free(j->d.p); free(j);
    }
    return 0;
}
static void rp_send_job(rp_job *j) { plat_mutex_lock(&rp_w.m); *rp_w.last = j; rp_w.last = &j->next; plat_mutex_unlock(&rp_w.m); plat_cond_signal(&rp_w.c); }
static void rp_send(const char *tag, rp_buf *d, int pack, int end) {   /* takes the buffer */
    rp_job *j = calloc(1, sizeof *j); if (!j) return;
    strcpy(j->tag, tag); j->pack = pack; j->end = (char)end; if (d) { j->d = *d; memset(d, 0, sizeof *d); }
    rp_send_job(j);
}

/* ---- the race */
typedef struct {
    uint32_t player, obj, node[RP_NODES], pose[RP_POSES], body[RP_POSES], race, render, kart, cust, ccust, items; int nb[RP_POSES], n, type; uint32_t sig;
    int32_t now[RP_MAXCH]; uint8_t raw[(40 + 4 * 8 + RP_MAXBONES) * 48]; int rawok[RP_POSES], pipes; float pipe[4][3];   /* the bones as the game had them last: most drivers sit still */
} rp_racer;
typedef struct { uint32_t comp, uid, node; int32_t first[RP_PROPCH], last[RP_PROPCH]; uint8_t moves, gone; } rp_prop;
static struct {
    float light[60]; int armed, on, nr, np, frames, online, extreme; uint32_t clock, tick, scan; char track[300], date[32]; uint32_t setup, type, id;
    rp_racer r[RP_MAXR]; rp_prop *p; uint32_t *hash; int *moving, nmoving, capmoving;
    rp_buf block, items; int nblock; uint32_t t, tstart; double dt, due, top; int64_t ticks; float clock_was, end_clock; double over, going; int ended; uint64_t hashes[RP_MAXR * 4]; int nhash;
} rp;
static uint32_t rp_ids[8];   /* class ids, in the order of the enum */
/* The boost meter, as the game's own race screen reads it (0x7836A0): the component of the type at 0x14F3E90, what is left +432, the whole +424,
   seconds of super charge left +444. It is being used while the player boosts from it (+420, and not +421: a boost pad) or the shield is up. */
static uint32_t rp_comp_id(uint32_t obj, uint32_t id);
static int32_t rp_boost(uint32_t obj, int shield) {
    uint32_t id = ld_u32(0x14F3E90), c = id ? rp_comp_id(obj, id) : 0; if (!c) return 0;
    float have = ld_f32(c + 432), all = ld_f32(c + 424), sc = ld_f32(c + 444); if (!(all > .01f && all < 1e6f && have > -1e6f && have < 1e6f)) return 0;
    float k = have / all; k = k < 0 ? 0 : k > 1 ? 1 : k; int does = ld_u8(c + 420) && !ld_u8(c + 421) || shield ? 1 : sc > 0 && sc < 1e6f ? sc <= 1.f ? 3 : 2 : 0;
    return 1 + (int32_t)(k * 1000 + .5f) + (does << 11);
}
enum { RPI_NODE, RPI_RENDER, RPI_ANIM, RPI_CUSTOM, RPI_STATE, RPI_RACER, RPI_EFFECTS, RPI_ITEMS };
static uint32_t rp_comp_id(uint32_t obj, uint32_t id) {
    uint32_t n, t; if (!rp_ok(obj)) return 0; n = ld_u32(obj + 0x44); t = ld_u32(obj + 0x4C); if (n > 64 || !rp_ok(t)) return 0;
    for (uint32_t i = 0; i < n; i++, t += 0x18) for (int k = 0; k < 4; k++) if (ld_u32(t + 8 + 4 * k) == id) { uint32_t c = ld_u32(t); return rp_ok(c) ? c : 0; }
    return 0;
}
static uint32_t rp_comp(uint32_t obj, int which) { return rp_comp_id(obj, rp_ids[which]); }
static inline int32_t rp_q(float v, float k) {   /* (lrintf is a call into the library) */
    v *= k; if (!(v < 2e9f && v > -2e9f)) return v > 0 ? 2000000000 : v < 0 ? -2000000000 : 0;
#if defined(__x86_64__) || defined(_M_X64)
    return _mm_cvtss_si32(_mm_set_ss(v));
#else
    return (int32_t)lrintf(v);
#endif
}
/* A turn as four whole numbers. The same turn can be written with either sign: the one nearer the frame before is taken. */
static void rp_turn(int32_t *o, const int32_t *was, float x, float y, float z, float w, float one) {
    float l = sqrtf(x * x + y * y + z * z + w * w); l = l > 1e-9f ? one / l : 0.f; int32_t a = rp_q(x, l), b = rp_q(y, l), c = rp_q(z, l), d = rp_q(w, l);
    if ((int64_t)a * was[0] + (int64_t)b * was[1] + (int64_t)c * was[2] + (int64_t)d * was[3] < 0) { a = -a; b = -b; c = -c; d = -d; }
    o[0] = a; o[1] = b; o[2] = c; o[3] = d;
}
/* place 1/4096 m, turn, size 1/4096 (minus: mirrored); of all but the kart itself (base: its node) as seen from the kart */
static void rp_node(int32_t *o, const int32_t *was, uint32_t n, uint32_t base) {
    if (!n) { memcpy(o, was, 32); return; }
    float m[9], p[3]; for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) m[3 * r + k] = ld_f32(n + 0xE0 + 16 * (uint32_t)r + 4 * (uint32_t)k);
    for (int k = 0; k < 3; k++) p[k] = ld_f32(n + 0x110 + 4 * (uint32_t)k);
    if (base) {
        float b[9], q[9], d[3], l = 0; for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) b[3 * r + k] = ld_f32(base + 0xE0 + 16 * (uint32_t)r + 4 * (uint32_t)k);
        for (int k = 0; k < 3; k++) { d[k] = p[k] - ld_f32(base + 0x110 + 4 * (uint32_t)k); l += b[k] * b[k]; }
        if (!(l > 1e-9f)) l = 1;
        for (int k = 0; k < 3; k++) p[k] = (d[0] * b[3 * k] + d[1] * b[3 * k + 1] + d[2] * b[3 * k + 2]) / l;
        for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) q[3 * r + k] = (m[3 * r] * b[3 * k] + m[3 * r + 1] * b[3 * k + 1] + m[3 * r + 2] * b[3 * k + 2]) / l;
        memcpy(m, q, sizeof m);
    }
    for (int k = 0; k < 3; k++) o[k] = rp_q(p[k], 4096.f);
    float det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]), s = cbrtf(det);
    if (!(fabsf(s) > 1e-5f)) { memcpy(o + 3, was + 3, 16); o[7] = 0; return; }
    for (int k = 0; k < 9; k++) m[k] /= s;
    float x, y, z, w, t = m[0] + m[4] + m[8];   /* rows are the axes: v * M */
    if (t > 0) { w = t + 1; x = m[5] - m[7]; y = m[6] - m[2]; z = m[1] - m[3]; }
    else if (m[0] > m[4] && m[0] > m[8]) { x = 1 + m[0] - m[4] - m[8]; w = m[5] - m[7]; y = m[1] + m[3]; z = m[6] + m[2]; }
    else if (m[4] > m[8]) { y = 1 + m[4] - m[0] - m[8]; w = m[6] - m[2]; x = m[1] + m[3]; z = m[5] + m[7]; }
    else { z = 1 + m[8] - m[0] - m[4]; w = m[1] - m[3]; x = m[6] + m[2]; y = m[5] + m[7]; }
    rp_turn(o + 3, was + 3, x, y, z, w, base ? 8192.f : 32768.f); o[7] = rp_q(s, 4096.f);
}
static void rp_bones(int32_t *o, const int32_t *was, uint32_t body, int n, uint8_t *raw, int *ok) {   /* place 1/8192 m and turn, in the parent's axes */
    uint32_t pose = body ? ld_u32(body + 0x84) : 0, a = rp_ok(pose) ? ld_u32(pose + 4) : 0;
    if (!rp_ok(a) || (int)ld_u32(pose + 8) != n || (*ok && !memcmp(raw, gp(a), (size_t)n * 48))) { if (o != was) memcpy(o, was, (size_t)n * 28); return; }
    memcpy(raw, gp(a), (size_t)n * 48); *ok = 1;
    for (int i = 0; i < n; i++, o += 7, was += 7, a += 48) {
        for (int k = 0; k < 3; k++) { int32_t v = rp_q(ld_f32(a + 4 * (uint32_t)k), 8192.f); o[k] = v - was[k] <= 1 && was[k] - v <= 1 ? was[k] : v; }
        rp_turn(o + 3, was + 3, ld_f32(a + 16), ld_f32(a + 20), ld_f32(a + 24), ld_f32(a + 28), 4096.f);
    }
}
static uint32_t rp_body(uint32_t anim, int *n, uint32_t most) {   /* the body of an animation component, if it has bones */
    *n = 0; if (!rp_ok(anim) || ld_u32(anim) != 0x1419CA8u) return 0;
    uint32_t c = ld_u32(anim + 0x54), b = rp_ok(c) ? ld_u32(c + 0x80) : 0, p = rp_ok(b) ? ld_u32(b + 0x84) : 0; if (!rp_ok(p)) return 0;
    uint32_t k = ld_u32(p + 8); if (!k || k > most || !rp_ok(ld_u32(p)) || !rp_ok(ld_u32(p + 4))) return 0;
    *n = (int)k; return b;
}
static void rp_find(rp_racer *r) {   /* where everything of a racer is now */
    uint32_t o = r->obj; r->render = rp_comp(o, RPI_RENDER); r->race = rp_comp(o, RPI_RACER); r->cust = rp_comp(o, RPI_CUSTOM); r->kart = rp_comp(o, RPI_STATE); r->items = rp_comp(o, RPI_ITEMS);
    memset(r->node, 0, sizeof r->node); memset(r->body, 0, sizeof r->body); memset(r->nb, 0, sizeof r->nb); r->ccust = 0;
    r->node[0] = rp_comp(o, RPI_NODE); r->body[0] = rp_body(rp_comp(o, RPI_ANIM), &r->nb[0], 40);
    if (r->render) for (int i = 0; i < 5; i++) { uint32_t n = ld_u32(r->render + 0x43C + 4 * (uint32_t)i); r->node[1 + i] = rp_ok(n) ? n : 0; }
    if (r->render) for (int i = 0; i < 4; i++) { r->body[1 + i] = rp_body(ld_u32(r->render + 0x254 + 0x68 * (uint32_t)i), &r->nb[1 + i], 8); if (r->body[1 + i]) { uint32_t n = ld_u32(r->body[1 + i] + 0x38); r->node[6 + i] = rp_ok(n) ? n : 0; } }
    char want[40]; snprintf(want, sizeof want, "Char_%.28s", (const char *)gp(o + 0x24));   /* the driver: an object of its own */
    uint32_t h = 0x14F3510u, l = ld_u32(h + 4);
    for (int g = 0; rp_ok(l) && l != h && g < 600; g++, l = ld_u32(l + 4)) {
        uint32_t a = l - 0x4C, d = ld_u32(a + 0x40); if (ld_u32(a) != 0x1419CA8u || !rp_ok(d)) continue;
        const char *name = (const char *)gp(d + 0x24); size_t len = 0; while (len < 31 && name[len]) len++;
        if (strncmp(name, want, 31) && !(len > 20 && !strncmp(name, want, len))) continue;   /* (the game cuts long names short) */
        r->body[5] = rp_body(a, &r->nb[5], RP_MAXBONES); r->node[10] = rp_comp(d, RPI_NODE); r->ccust = rp_comp(d, RPI_CUSTOM); break;
    }
    r->n = RP_STATE + RP_NODES * 8; for (int i = 0; i < RP_POSES; i++) r->n += 7 * r->nb[i];
}
static void rp_uids(rp_buf *b, uint32_t at) { rp_fmt(b, "["); for (int k = 0; k < 4; k++) rp_fmt(b, "%s%u", k ? "," : "", ld_u32(at + 16 * (uint32_t)k)); rp_fmt(b, "]"); }
/* The three colours the player gave a part (of ld_u32(at), the game's cbVinylColour): 0-255 red, green, blue of each; [] without any */
static void rp_tint(rp_buf *b, uint32_t at) {
    uint32_t p = ld_u32(at); rp_fmt(b, "["); if (rp_ok(p) && ld_u32(p) == 0x0140F438u) for (uint32_t k = 0; k < 9; k++) { float v = ld_f32(p + 0x30 + 16 * (k / 3) + 4 * (k % 3)); rp_fmt(b, "%s%d", k ? "," : "", v > 0 ? v < 1 ? (int)(v * 255 + .5f) : 255 : 0); } rp_fmt(b, "]");
}
/* The rest of what the player chose for it: the shine of the three colours, how see-through it is (255: not at all) and its relief */
static void rp_look(rp_buf *b, uint32_t at) {
    uint32_t p = ld_u32(at); rp_fmt(b, "["); if (rp_ok(p) && ld_u32(p) == 0x0140F438u) for (uint32_t k = 0; k < 11; k++) { float v = ld_f32(p + (k < 9 ? 0x60 + 16 * (k / 3) + 4 * (k % 3) : 0x90 + 4 * (k - 9))); rp_fmt(b, "%s%d", k ? "," : "", v > 0 ? v < 1 ? (int)(v * 255 + .5f) : 255 : 0); } rp_fmt(b, "]");
}
static void rp_describe(rp_racer *r, rp_buf *b) {
    static const char *const part[RP_POSES] = {"kart", "lf", "rf", "lb", "rb", "driver"};
    rp_fmt(b, "{\"slot\":%d,\"type\":%d,\"name\":", (int)(r - rp.r), r->type); rp_str(b, (const char *)gp(r->player + 348), 32);
    rp_fmt(b, ",\"object\":"); rp_str(b, (const char *)gp(r->obj + 0x24), 27);
    for (int k = 0; k < 2; k++) { uint32_t q = k ? r->ccust : r->cust; if (q) rp_fmt(b, ",\"%s\":\"%08X%08X\"", k ? "driverPaint" : "kartPaint", ld_u32(q + 0x110), ld_u32(q + 0x114)); }
    if (r->render) { rp_fmt(b, ",\"wheels\":["); for (int i = 0; i < 4; i++) { if (i) rp_fmt(b, ","); rp_uids(b, r->render + 0x6C + 0x68 * (uint32_t)i); } rp_fmt(b, "],\"wheelTints\":["); for (int i = 0; i < 4; i++) { if (i) rp_fmt(b, ","); rp_tint(b, r->render + 0xAC + 0x68 * (uint32_t)i); }
                     rp_fmt(b, "],\"body\":"); rp_uids(b, r->render + 0x3AC); rp_fmt(b, ",\"bodyTint\":"); rp_tint(b, r->render + 0x3EC); }
    rp_fmt(b, ",\"parts\":[");
    for (int i = 0; i < RP_POSES; i++) {
        uint32_t bd = r->body[i]; rp_fmt(b, "%s{\"part\":\"%s\"", i ? "," : "", part[i]);
        if (bd) {
            uint32_t sk = ld_u32(ld_u32(bd + 0x84)), par = ld_u32(sk + 4), bn = ld_u32(sk + 12), st = ld_u32(bd + 0x80); int n = r->nb[i];
            rp_fmt(b, ",\"parents\":["); for (int k = 0; k < n; k++) rp_fmt(b, "%s%d", k ? "," : "", rp_ok(par) ? (int16_t)ld_u16(par + 2 * (uint32_t)k) : -1);
            rp_fmt(b, "],\"bones\":["); for (int k = 0; k < n; k++) { uint32_t e = ld_u32(bn + 4 * (uint32_t)k), s = rp_ok(e) ? ld_u32(e) : 0; if (k) rp_fmt(b, ","); rp_str(b, s >= 0x10000 && s < 0x60000000u ? (const char *)gp(s) : "", 40); }
            uint32_t rest = ld_u32(sk + 0x14);   /* the pose its models were made in: place and turn of each bone */
            rp_fmt(b, "],\"rest\":["); if (rp_ok(rest) && (int)ld_u32(sk + 0x18) == n) for (int k = 0; k < n; k++) for (int q = 0; q < 7; q++) rp_fmt(b, "%s%.5g", k | q ? "," : "", ld_f32(rest + 48 * (uint32_t)k + 4 * (uint32_t)(q < 3 ? q : q + 1)));
            rp_fmt(b, "],\"skins\":[");
            if (rp_ok(st)) {
                uint32_t h = st + 0x98, l = ld_u32(h + 4); for (int g = 0; rp_ok(l) && l != h && g < 40; g++, l = ld_u32(l + 4)) { if (g) rp_fmt(b, ","); rp_uids(b, l + 0x14); }
                rp_fmt(b, "],\"tints\":["); l = ld_u32(h + 4); for (int g = 0; rp_ok(l) && l != h && g < 40; g++, l = ld_u32(l + 4)) { if (g) rp_fmt(b, ","); rp_tint(b, l + 0xAC); }
                rp_fmt(b, "],\"looks\":["); l = ld_u32(h + 4); for (int g = 0; rp_ok(l) && l != h && g < 40; g++, l = ld_u32(l + 4)) { if (g) rp_fmt(b, ","); rp_look(b, l + 0xAC); }
                /* where the player put it (spikes, ears, glasses ...), in the driver's resting pose; [] as it was made */
                rp_fmt(b, "],\"places\":["); l = ld_u32(h + 4); for (int g = 0; rp_ok(l) && l != h && g < 40; g++, l = ld_u32(l + 4)) {
                    int own = 0; for (int k = 0; k < 16; k++) own |= ld_f32(l + 0x4C + 4 * (uint32_t)k) != (k % 5 ? 0.f : 1.f);
                    rp_fmt(b, "%s[", g ? "," : ""); if (own) for (int k = 0; k < 16; k++) rp_fmt(b, "%s%.6g", k ? "," : "", ld_f32(l + 0x4C + 4 * (uint32_t)k)); rp_fmt(b, "]"); }
                rp_fmt(b, "],\"solids\":["); h = st + 0xA4; l = ld_u32(h + 4);
                for (int g = 0, m = 0; rp_ok(l) && l != h && g < 60; g++, l = ld_u32(l + 4)) if (ld_u8(l + 0x4C)) {
                    rp_fmt(b, "%s{\"bone\":%d,\"ids\":", m++ ? "," : "", (int)ld_u32(l + 0x48)); rp_uids(b, l + 0x14); rp_fmt(b, ",\"at\":[");
                    for (int k = 0; k < 16; k++) rp_fmt(b, "%s%.6g", k ? "," : "", ld_f32(l + 0x50 + 4 * (uint32_t)k)); rp_fmt(b, "],\"tint\":"); rp_tint(b, l + 0x90); rp_fmt(b, ",\"look\":"); rp_look(b, l + 0x90); rp_fmt(b, "}");
                }
            }
            rp_fmt(b, "]");
        }
        rp_fmt(b, "}");
    }
    rp_fmt(b, "]}");
}
static uint32_t rp_sum(const uint8_t *d, size_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ *d++) * 16777619u; return h; }
static void rp_flush(void) {
    rp_job *j = rp.nblock ? calloc(1, sizeof *j) : NULL;
    if (j) {
        for (int k = 0; k < rp.nmoving; k++) { int32_t i = rp.moving[k]; rp_put(&rp.block, &i, 4); rp_put(&rp.block, rp.p[i].first, 4 * RP_PROPCH); }
        strcpy(j->tag, "FRMS"); j->F = rp.nblock; j->nr = rp.nr; j->m = rp.nmoving; for (int s = 0; s < rp.nr; s++) j->n[s] = rp.r[s].n; j->d = rp.block; memset(&rp.block, 0, sizeof rp.block); rp_send_job(j);
    }
    rp.block.n = 0; rp.nblock = 0;
    if (rp.items.n) rp_send("ITEM", &rp.items, 1, 0);
}
static void rp_hash(uint32_t at) {
    if (!at) return; uint64_t h = (uint64_t)ld_u32(at + 0x110) << 32 | ld_u32(at + 0x114); if (!h) return;
    for (int i = 0; i < rp.nhash; i++) if (rp.hashes[i] == h) return;
    if (rp.nhash < RP_MAXR * 4) rp.hashes[rp.nhash++] = h;
}
/* The racers there are, looked at again a few times a second: players join and leave, parts arrive after the kart. */
static void rp_racers(void) {
    int nr = rp.nr, n0[RP_MAXR]; for (int s = 0; s < nr; s++) n0[s] = rp.r[s].n;
    int changed = 0;
    for (int s = 0; s < rp.nr; s++) rp.r[s].player = 0;
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i), o = p ? ld_u32(p + 20) : 0, t = p ? ld_u32(p + 344) : 0; if (!rp_ok(o) || t < 1 || t > 4) continue;
        rp_racer *r = NULL; for (int s = 0; s < rp.nr && !r; s++) if (rp.r[s].obj == o) r = &rp.r[s];
        if (!r) { if (rp.nr == RP_MAXR || !rp_comp(o, RPI_RENDER)) continue; r = &rp.r[rp.nr++]; memset(r, 0, sizeof *r); r->obj = o; changed = 1; }
        r->player = p; r->type = (int)t; int n = r->n; rp_find(r); if (r->n != n) { changed = 1; memset(r->now, 0, sizeof r->now); memset(r->rawok, 0, sizeof r->rawok); }
    }
    if (changed) {   /* the frames after this are laid out differently: the ones before go first */
        int nr1 = rp.nr, n1[RP_MAXR]; for (int s = 0; s < nr1; s++) { n1[s] = rp.r[s].n; if (s < nr) rp.r[s].n = n0[s]; }
        rp.nr = nr; rp_flush(); rp.nr = nr1; for (int s = 0; s < nr1; s++) rp.r[s].n = n1[s];
    }
    for (int s = 0; s < rp.nr; s++) {
        rp_racer *r = &rp.r[s]; if (!r->player) { memset(r->node, 0, sizeof r->node); memset(r->body, 0, sizeof r->body); r->race = r->render = r->kart = r->items = 0; continue; }
        rp_buf b = {0}; rp_describe(r, &b); uint32_t h = rp_sum(b.p, b.n); rp_hash(r->cust); rp_hash(r->ccust);
        if (h == r->sig) { free(b.p); continue; }
        rp_flush(); r->sig = h; rp_send("RACR", &b, 0, 0);
    }
}
static void rp_place(int32_t *o, uint32_t comp, uint32_t node) {
    for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) o[3 * r + k] = rp_q(ld_f32(node + 0xE0 + 16 * (uint32_t)r + 4 * (uint32_t)k), 16384.f);
    for (int k = 0; k < 3; k++) o[9 + k] = rp_q(ld_f32(node + 0x110 + 4 * (uint32_t)k), 4096.f);
    uint32_t f = ld_u32(comp + 0xEC); o[12] = f >> 24 == 0 && (f & 0x50000u) == 0x50000u;
}
#define RP_HASH 131072u
static int rp_prop_of(uint32_t comp) { for (uint32_t h = comp * 2654435761u >> 15; rp.hash[h]; h = (h + 1) % RP_HASH) if (rp.p[rp.hash[h] - 1].comp == comp) return (int)h; return -1; }
static void rp_props_scan(void) {   /* the track's models: new ones, and ones that are gone */
    uint32_t h = 0x143E104u, l = ld_u32(h + 4); rp_buf b = {0}; int fresh = 0; static uint8_t *seen; if (!seen) seen = malloc(RP_MAXPROPS); if (!seen) return;
    memset(seen, 0, (size_t)rp.np);
    for (int g = 0; rp_ok(l) && l != h && g < RP_MAXPROPS; g++, l = ld_u32(l + 4)) {
        uint32_t a = l - 0x48, uid = ld_u32(a + 0x64), n = ld_u32(a + 0x98); if (!uid || !rp_ok(n)) continue;
        int at = rp_prop_of(a), i = at < 0 ? -1 : (int)rp.hash[at] - 1;
        if (i >= 0 && rp.p[i].uid == uid && rp.p[i].node == n) { if (i < rp.np) seen[i] = 1; continue; }
        if (rp.np >= RP_MAXPROPS) continue;
        rp_prop *p = &rp.p[rp.np]; memset(p, 0, sizeof *p); p->comp = a; p->uid = uid; p->node = n; rp_place(p->first, a, n); memcpy(p->last, p->first, sizeof p->first);
        if (at < 0) { uint32_t q = a * 2654435761u >> 15; while (rp.hash[q]) q = (q + 1) % RP_HASH; at = (int)q; }
        rp.hash[at] = (uint32_t)++rp.np; seen[rp.np - 1] = 1; fresh++;
        uint8_t w[4 + 4 * RP_PROPCH]; uint32_t v = uid; memcpy(w, &v, 4); memcpy(w + 4, p->first, sizeof p->first); rp_put(&b, w, sizeof w);
    }
    for (int i = 0; i < rp.np; i++) rp.p[i].gone = !seen[i];
    if (fresh) { rp_flush(); rp_send("PROP", &b, 1, 0); } else free(b.p);
}
static void rp_props(rp_buf *b) {
    /* the ones that ever moved every frame, the others in turn */
    int each = rp.np / 6 + 1; if (each > 600) each = 600;
    for (int k = 0; k < each && rp.np; k++) {
        rp.scan = (rp.scan + 1) % (uint32_t)rp.np; rp_prop *p = &rp.p[rp.scan]; if (p->moves) continue;
        int32_t v[RP_PROPCH]; if (p->gone) { memcpy(v, p->last, sizeof v); v[12] = 0; } else rp_place(v, p->comp, p->node);
        if (!memcmp(v, p->last, sizeof v)) continue;
        if (rp.nmoving == rp.capmoving) { int c = rp.capmoving ? rp.capmoving * 2 : 512; int *q = realloc(rp.moving, (size_t)c * sizeof *q); if (!q) return; rp.moving = q; rp.capmoving = c; }
        p->moves = 1; rp.moving[rp.nmoving++] = (int)rp.scan;
    }
    rp_need(b, (size_t)rp.nmoving * 4 * RP_PROPCH);
    for (int k = 0; k < rp.nmoving; k++) {
        rp_prop *p = &rp.p[rp.moving[k]]; if (p->gone) p->last[12] = 0; else rp_place(p->last, p->comp, p->node);
        rp_put(b, p->last, sizeof p->last);
    }
}
static void rp_ids_init(void) {
    if (rp_ids[0]) return; static const char *const names[] = {"TransformNodeComponent", "KartRenderComponent", "CharacterAnimationComponent", "CustomizationComponent", "KartComponent", "RacerComponent", "KartEffectsComponent", "KartLadderItemManager"};
    for (int i = 7; i >= 0; i--) rp_ids[i] = rp_id(names[i]);
}
static void rp_start(void) {
    rp_ids_init(); if (!rp.p) { rp.p = malloc(sizeof(rp_prop) * RP_MAXPROPS); rp.hash = malloc(4 * RP_HASH); }
    if (!rp.p || !rp.hash) { rp.armed = 0; return; }
    if (!rp_w.on) { rp_w.on = 1; plat_mutex_init(&rp_w.m); rp_w.last = &rp_w.first; plat_thread_create(NULL, rp_thread, NULL, 1 << 20, 0); }
}
static void rp_open(uint32_t me) {
    time_t now = time(NULL); struct tm *t = localtime(&now); if (!t) return;
    char dir[PLAT_PATH_MAX]; snprintf(dir, sizeof dir, "%s" PSEP "replays", mnr_root); plat_mkdir(dir);
    rp_buf b = {0}; rp_fmt(&b, "%s" PSEP "race_%04d-%02d-%02d_%02d-%02d-%02d.mnrreplay", dir, t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec); rp_put(&b, "", 1);
    snprintf(rp.date, sizeof rp.date, "%04d-%02d-%02dT%02d:%02d:%02d", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec);
    rp_send("OPEN", &b, 0, 3);
    memset(rp.r, 0, sizeof rp.r); memset(rp.hash, 0, 4 * RP_HASH); rp.nr = rp.np = rp.frames = rp.nmoving = rp.nhash = 0; rp.t = rp.tstart = 0; rp.online = game_online; rp.extreme = game_online ? sc_room : sc_armed; rp.dt = rp.due = rp.top = rp.over = 0; rp.clock_was = 0; rp.ticks = 0; rp.scan = 0; rp.on = 1;
    uint32_t s = ld_u32(me + 0x1E0); rp.setup = rp_ok(s) ? s : 0; rp.type = rp.setup ? ld_u32(s + 0x2B8) : 0; rp.id = rp.setup ? ld_u32(s + 0x2D0) : 0;
}
static void rp_file(const char *tag, const char *path, const char *name) {   /* a whole file goes along */
    FILE *f = fopen(path, "rb"); if (!f) return; fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); if (n <= 0 || n > 16 << 20) { fclose(f); return; }
    rp_buf b = {0}; if (name) rp_put(&b, name, 32); rp_need(&b, (size_t)n); size_t k = fread(b.p + b.n, 1, (size_t)n, f); b.n += k; fclose(f); if (k == (size_t)n) rp_send(tag, &b, 0, 0); else free(b.p);
}
static void rp_close(void) {
    if (!rp.on) return; rp.on = 0; rp_flush();
    if (rp.top < 10) { rp_send("STOP", NULL, 0, 2); return; }   /* nothing driven */
    char h[PLAT_PATH_MAX]; if (rp.track[0] && fs_host_path_read(rp.track, h, sizeof h)) { fs_ci_resolve(h, sizeof h); rp_file("TRCK", h, NULL); char *e = strrchr(h, '.'); if (e && strlen(e) == 4) { memcpy(e, ".CMD", 4); fs_ci_resolve(h, sizeof h); rp_file("TCMD", h, NULL); } }
    for (int i = 0; i < rp.nhash; i++) for (int k = 0; k < 12; k++) {   /* its colours, bumps and shine, before and after the stickers, in either format; the game's own racers' are on every disc */
        char name[32] = {0}, g[200];
        snprintf(name, sizeof name, "%08X%08X_%s_%c_%c", (unsigned)(rp.hashes[i] >> 32), (unsigned)rp.hashes[i], k < 6 ? "FINAL" : "BASE", "DNS"[k % 3], k / 3 % 2 ? '5' : '1');
        snprintf(g, sizeof g, "/dev_hdd0/game/BCUS98167/USRDIR/DATA/COMPOSITES/LOCAL_2/COMPRESSED/%s.BIN", name); if (fs_host_path_read(g, h, sizeof h)) rp_file("TEXT", h, name);
    }
    rp_buf b = {0}; rp_fmt(&b, "{\"version\":1,\"weapons\":true,\"date\":\"%s\",\"track\":%u,\"file\":", rp.date, rp.id); rp_str(&b, rp.track, 280);
    rp_fmt(&b, ",\"type\":%u,\"online\":%s,\"extreme\":%s,\"frames\":%d,\"length\":%.3f,\"start\":%.3f", rp.type, rp.online ? "true" : "false", rp.extreme ? "true" : "false", rp.frames, rp.t / 1e4, rp.tstart / 1e4);
    if (rp.frames > 30) { rp_fmt(&b, ",\"light\":["); for (int k = 0; k < 60; k++) rp_fmt(&b, "%s%.6g", k ? "," : "", rp.light[k]); rp_fmt(&b, "]"); }
    rp_fmt(&b, ",\"racers\":[");
    for (int i = 0; i < rp.nr; i++) {
        rp_racer *r = &rp.r[i]; const int32_t *v = r->now;
        rp_fmt(&b, "%s{\"slot\":%d,\"type\":%d,\"place\":%d,\"time\":%.3f,\"best\":%.3f,\"finished\":%s", i ? "," : "", i, r->type, v[1], v[3] / 1e3, v[5] / 1e3, v[6] ? "true" : "false");
        if (r->pipes) { rp_fmt(&b, ",\"pipes\":["); for (int k = 0; k < r->pipes; k++) rp_fmt(&b, "%s[%.3f,%.3f,%.3f]", k ? "," : "", r->pipe[k][0], r->pipe[k][1], r->pipe[k][2]); rp_fmt(&b, "]"); }
        rp_fmt(&b, "}");
    }
    rp_fmt(&b, "]}"); rp_send("INFO", &b, 0, 0); rp_send("DONE", NULL, 0, 1);
}
static void rp_arm(const char *track) { rp_close(); rp.ended = 0; if (!rp_keep()) return; rp.armed = 1; snprintf(rp.track, sizeof rp.track, "%s", track ? track : ""); }
static void rp_leave(void) { rp_close(); rp.armed = 0; }
/* What the other players do. The game's own kart message (48 bytes, ten a second) has the kart's place, speed and
   acceleration but not the stick or the buttons, so they go along in the lowest bits of the speed (2 of 16 each) and
   the acceleration (5 of 16 each): far below what the game can show (0.01 m/s, 0.1 m/s2), and older versions just read
   them as part of the number. Bit 15 of the flags at +38, always 0 in the game, says they are there. */
enum { NI_DRIFT = 1, NI_BOOST = 2, NI_ITEM = 4, NI_SHIELD = 8, NI_TRIGGER = 16, NI_SWIPE = 32, NI_KNOWN = 1 << 25 };
typedef struct { uint32_t kart, bits; int item, trigger; int64_t when; } ni_kart;
static ni_kart ni_out[16], ni_in[16], *ni_cur;
static ni_kart *ni_find(ni_kart *t, uint32_t kart, int make) {
    ni_kart *old = t; for (int i = 0; i < 16; i++) { if (t[i].kart == kart) return &t[i]; if (t[i].when < old->when) old = &t[i]; }
    if (!make) return NULL; memset(old, 0, sizeof *old); old->kart = kart; return old;
}
static inline int ni_step(uint32_t at, int top) { float v = ld_f32(at); return v > -8 && v < 8 ? (int)lrintf(fmaxf(-1, fminf(1, v)) * (float)top) : 0; }
void prehook_kart_net_out(ctx_t *c) {   /* 0x5802C8 (component, ?, kart + 220): every frame, sends every tenth of a second */
    uint32_t k = ARG32(2); ni_cur = NULL; if (!rp_ok(k)) return;
    uint32_t in = k - 220 + 1240, b = 0; for (uint32_t i = 0; i < 16; i++) if (ld_u8(in + 0x10 + i)) b |= 1u << i;
    ni_kart *n = ni_cur = ni_find(ni_out, k - 220, 1); n->when = plat_ticks();
    /* item and trigger: held, or pressed for one frame and later released for one; a short press isn't lost between two messages */
    n->item = b & 1 << 14 ? 0 : b & 1 ? 60 : n->item ? n->item - 1 : 0; n->trigger = b & 1 << 6 ? 0 : b & 1 << 4 ? 60 : n->trigger ? n->trigger - 1 : 0;
    n->bits |= (b & 1 << 2 ? NI_DRIFT : 0) | (b & 1 << 1 ? NI_BOOST : 0) | (b & 1 << 3 || n->item ? NI_ITEM : 0) | (b & 1 << 15 ? NI_SHIELD : 0) | (b & 1 << 5 || n->trigger ? NI_TRIGGER : 0);
    for (uint32_t i = 0x2C; i <= 0x34; i += 4) if (fabsf(ld_f32(in + i)) > .5f) n->bits |= NI_SWIPE;
}
void prehook_net_unreliable(ctx_t *c) {   /* 0x4FA704 (session, type, message, size) */
    uint32_t m = ARG32(2); ni_kart *n = ni_cur; if (!n || ARG32(1) != 2 || ARG32(3) != 48 || !rp_ok(m & ~3u)) return;
    uint32_t in = n->kart + 1240, v = (uint32_t)(ni_step(in + 8, 63) & 127) | (uint32_t)(ni_step(in + 4, 15) & 31) << 7 | (uint32_t)(ni_step(in, 3) & 7) << 12 | (n->bits & 63) << 15; n->bits = 0;
    for (uint32_t i = 0; i < 3; i++) { uint32_t s = m + 16 + 2 * i, a = m + 22 + 2 * i; st_u16(a, (uint16_t)((ld_u16(a) & ~31u) | (v >> 5 * i & 31))); st_u16(s, (uint16_t)((ld_u16(s) & ~3u) | (v >> (15 + 2 * i) & 3))); }
    st_u16(m + 38, (uint16_t)(ld_u16(m + 38) | 0x8000));
}
void prehook_kart_net_in(ctx_t *c) {   /* 0x5AB760 (KartNetMoverComponent, message) */
    uint32_t q = ARG32(0), m = ARG32(1); if (!rp_ok(q) || m < 0x10000 || !(ld_u16(m + 38) & 0x8000)) return;
    uint32_t kart = ld_u32(q + 136), v = 0;
    for (uint32_t i = 0; i < 3; i++) { uint32_t s = m + 16 + 2 * i, a = m + 22 + 2 * i, x = ld_u16(a), y = ld_u16(s); v |= (x & 31) << 5 * i | (y & 3) << (15 + 2 * i); st_u16(a, (uint16_t)((x & ~31u) | 16)); st_u16(s, (uint16_t)((y & ~3u) | 2)); }
    st_u16(m + 38, (uint16_t)(ld_u16(m + 38) & 0x7FFF)); if (!rp_ok(kart)) return;
    ni_kart *n = ni_find(ni_in, kart, 1); n->bits = v; n->when = plat_ticks();
}
static void ni_read(uint32_t kart, int32_t *o) {   /* another player's: put where the recorder has everyone's */
    const ni_kart *n = ni_find(ni_in, kart, 0); if (!n || plat_ticks() - n->when > plat_ticks_freq()) return;
    uint32_t v = n->bits, b = v >> 15; int st = (int)(v & 127), gas = (int)(v >> 7 & 31), lean = (int)(v >> 12 & 7); if (st > 63) st -= 128; if (gas > 15) gas -= 32; if (lean > 3) lean -= 8;
    o[8] = (int32_t)lrintf((float)st / .63f); o[9] = (int32_t)lrintf((float)gas / .15f); o[10] = (int32_t)lrintf((float)lean / .03f); o[11] = b & NI_SWIPE ? 100 : 0; o[12] = o[13] = 0;
    o[14] = NI_KNOWN | (b & NI_DRIFT ? 1 << 2 : 0) | (b & NI_BOOST ? 1 << 1 : 0) | (b & NI_ITEM ? 1 << 3 : 0) | (b & NI_SHIELD ? 1 << 15 : 0) | (b & NI_TRIGGER ? 1 << 5 : 0);
}
/* what comes out of the exhausts: 0 nothing, 1 flames, 2 and 3 the super charge's, 4 plain puffs. The effects component (+92) has an emitter for each pipe:
   its place in the world (+0xC8), the running effect (+0xD8, -1: none) and which effect it is (+0xDC). Where the pipes are is kept with the racer: right, ahead, up */
static int rp_exhaust(rp_racer *r) {
    static const char *const names[] = {"KARTEXHAUSTFLAMEBOOST_EFFECT", "KARTEXHAUSTFLAMEBOOSTAI_EFFECT", "KARTEXHAUSTFLAME_SUPERCHARGELVLONE_EFFECT", "KARTEXHAUSTFLAME_SUPERCHARGELVLONEAI_EFFECT", "KARTEXHAUSTFLAME_SUPERCHARGELVLTWO_EFFECT", "KARTEXHAUSTFLAME_SUPERCHARGELVLTWOAI_EFFECT", "KARTEXHAUSTREGULAR_EFFECT"};
    static uint32_t ids[7]; if (!ids[0]) for (int i = 6; i >= 0; i--) ids[i] = rp_id(names[i]);
    uint32_t e = rp_comp(r->obj, RPI_EFFECTS), q = e ? ld_u32(e + 92) : 0, base = r->node[0], id; if (!rp_ok(q) || !base) return 0;
    q += 0x4C; id = ld_u32(q + 0xDC); int kind = 0, n = 0; for (int i = 0; i < 7; i++) if (id == ids[i]) kind = i / 2 + 1;
    if (!kind || ld_u32(q + 0xD8) == 0xFFFFFFFFu) return 0;
    if (r->pipes == 4 || rp.t < 5000) return kind;   /* (the first frames: not in place yet; they don't all start at once) */
    float at[4][3];
    float b[3][3], l = 0; for (uint32_t i = 0; i < 3; i++) for (uint32_t k = 0; k < 3; k++) b[i][k] = ld_f32(base + 0xE0 + 16 * i + 4 * k);
    for (int k = 0; k < 3; k++) l += b[0][k] * b[0][k];
    for (; n < 4 && ld_u32(q + 0xDC) == id && ld_u32(q + 0xD8) != 0xFFFFFFFFu; q += 0x130) {
        float d[3], v[3]; for (uint32_t k = 0; k < 3; k++) d[k] = ld_f32(q + 0xC8 + 4 * k) - ld_f32(base + 0x110 + 4 * k);
        for (int i = 0; i < 3; i++) v[i] = (d[0] * b[i][0] + d[1] * b[i][1] + d[2] * b[i][2]) / (l > 1e-9f ? l : 1);
        if (!(fabsf(v[0]) < 4 && fabsf(v[1]) < 4 && fabsf(v[2]) < 4)) break;
        at[n][0] = -v[1]; at[n][1] = v[0]; at[n++][2] = v[2];
    }
    if (n > r->pipes) { memcpy(r->pipe, at, sizeof at); r->pipes = n; }
    return kind;
}
/* What a kart holds, and what has been fired */
static int32_t rp_held(rp_racer *r) {
    static const char *const names[] = {"Gun", "Bolt", "Sonic", "SuperCrg"}; static uint32_t ids[4]; if (!ids[0]) for (int i = 3; i >= 0; i--) ids[i] = rp_id(names[i]);
    int32_t v = ld_u8(r->kart + 0x2F1) ? 256 : 0; uint32_t l = r->items ? ld_u32(r->items + 0x8C) : 0, c = l && l < 4 ? ld_u32(r->items + 0x94) : 0;
    if (c) for (int i = 0; i < 4; i++) if (c == ids[i]) v |= (i + 1) | (int32_t)l << 4;
    return v;
}
static void rp_items(void) {
    static const char *const names[] = {"Straight_MkII", "Seekr", "HydraBase", "HydraDrone", "GunSecondary", "BoltSeek", "BoltChain", "BoltStorm", "BoltSecondary", "SonicBomb", "SonicCannon", "SonicQuake", "SonicSecondary", "Portal", "TetheredPortal", "SuperCrgSecondary", "ItemPod", "FuelTrap", "PropBolt"};
    enum { N = sizeof names / sizeof *names }; static uint32_t ids[N]; if (!ids[0]) for (int i = N - 1; i >= 0; i--) ids[i] = rp_id(names[i]);
    uint32_t m = ld_u32(0x147DFFC), h[2] = {rp.t, 0}; m = rp_ok(m) ? ld_u32(m + 0x1C) : 0; if (!rp_ok(m)) return; size_t head = rp.items.n;
    for (uint32_t i = 0, s = m + 0x8C; i < 124; i++, s += 0x4C) {
        uint32_t o = ld_u32(s + 0x10), w = ld_u32(s + 4), n; int kind = 0; if (!rp_ok(o)) continue;
        while (kind < N && ids[kind] != w) kind++;
        if (kind == N || !(n = rp_comp(o, RPI_NODE))) continue;
        const char *name = (const char *)gp(o + 0x24); uint32_t id = 0; for (int k = 0; k < 8; k++) { char c = name[k]; id = id << 4 | (uint32_t)(c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= '0' && c <= '9' ? c - '0' : 0); }
        static const int32_t none[8]; int32_t v[8]; rp_node(v, none, n, 0); uint8_t e[28] = {0}; memcpy(e, &id, 4); e[4] = (uint8_t)(kind + 1); memcpy(e + 8, v, 12);
        for (int k = 0; k < 4; k++) { int32_t q = v[3 + k]; int16_t t = (int16_t)(q > 32767 ? 32767 : q < -32767 ? -32767 : q); memcpy(e + 20 + 2 * k, &t, 2); }
        if (!h[1]++) rp_put(&rp.items, h, 8);
        rp_put(&rp.items, e, sizeof e);
    }
    if (h[1]) memcpy(rp.items.p + head, h, 8);
}
static void rp_frame(void) {
    int64_t t0 = plat_ticks();
    if (rp.frames % 20 == 0) rp_racers();
    if (rp.frames % 60 == 0) rp_props_scan();
    rp.t += (uint32_t)lrint(rp.dt * 1e4); rp.dt = 0; rp_buf *b = &rp.block; size_t head = b->n; int32_t w[2] = {(int32_t)rp.t, 0}; rp_put(b, w, 8);
    double top = 0;
    for (int s = 0; s < rp.nr; s++) {
        rp_racer *r = &rp.r[s]; int32_t *o = r->now, keep[RP_MAXCH]; memcpy(keep, o, sizeof(int32_t) * (size_t)r->n); const int32_t *was = keep;
        o[0] = r->player != 0;
        if (r->race) {
            uint32_t q = r->race; double pr; uint64_t u = (uint64_t)ld_u32(q + 0x2D0) << 32 | ld_u32(q + 0x2D4); memcpy(&pr, &u, 8);
            o[1] = (int32_t)ld_u32(q + 804); o[2] = pr > -100 && pr < 1000 ? (int32_t)lrint(pr * 1e5) : 0; float tm = ld_f32(q + 648), la = ld_f32(q + 672), be = ld_f32(q + 676);
            o[3] = rp_q(tm, 1000.f); o[4] = rp_q(la, 1000.f); o[5] = rp_q(be, 1000.f); o[6] = ld_u8(q + 813) != 0; if (tm > top && tm < 5000.f) top = tm;
        }
        if (r->kart) {   /* drifting, boosting, bumping into a kart, hitting a wall, what the exhausts do */
            uint32_t k = r->kart + 220, in = r->kart + 1240; o[7] = (ld_u8(k + 604) ? 1 : 0) | (ld_u8(k + 621) ? 2 : 0) | (ld_u8(k + 617) ? 4 : 0) | (ld_u8(k + 603) ? 8 : 0) | rp_exhaust(r) << 4;
            /* what the driver does: the stick left and right (+8), gas and brake (+4), the stick up and down (+0), the other stick, and a bit for each button */
            static const uint8_t axis[6] = {8, 4, 0, 0x2C, 0x30, 0x34}; for (int i = 0; i < 6; i++) { float v = ld_f32(in + axis[i]); o[8 + i] = v > -8 && v < 8 ? rp_q(v, 100.f) : 0; }
            uint32_t bits = 0; for (uint32_t i = 0; i < 24; i++) if (ld_u8(in + 0x10 + i)) bits |= 1u << i;
            if (ld_u8(in + 0x38)) bits |= 1u << 24;
            o[14] = (int32_t)bits;
            if (r->type != 1) ni_read(r->kart, o);
            o[15] = rp_held(r); uint32_t hit = ld_u32(r->kart + 0x2F4); o[16] = hit < 17 ? (int32_t)hit : 0; o[17] = rp_boost(r->obj, ld_u8(r->kart + 0x2F1));
        }
        int at = RP_STATE;
        for (int i = 0; i < RP_NODES; i++, at += 8) rp_node(o + at, was + at, r->node[i], i ? r->node[0] : 0);
        uint8_t *raw = r->raw; for (int i = 0; i < RP_POSES; i++) { rp_bones(o + at, was + at, r->body[i], r->nb[i], raw, &r->rawok[i]); at += 7 * r->nb[i]; raw += 48 * r->nb[i]; }
        rp_put(b, o, sizeof(int32_t) * (size_t)r->n);
    }
    if (top > rp.top) { if (rp.top <= 0) rp.tstart = rp.t; rp.top = top; }
    rp_items(); rp_props(b); ((int32_t *)(b->p + head))[1] = rp.nmoving;
    rp.frames++; rp.nblock++; if (rp.nblock >= 120 || b->n > RP_BLOCK) rp_flush();
    rp.ticks += plat_ticks() - t0;
    if (rp.frames % 1800 == 0) printf("[replay] %d frames, %.1f s, %d racers, %d track objects, %d move, %.0f us a frame\n", rp.frames, rp.t / 1e4, rp.nr, rp.np, rp.nmoving, 1e6 * (double)rp.ticks / (double)plat_ticks_freq() / rp.frames);
}
static void rp_tick(uint32_t clock, double dt) {   /* the game's clock is about to step by dt: everything stands as it was drawn */
    if (!rp.armed) return;
    if (rp.clock != clock) { static int n; if (n++ < 8) printf("[replay] clock 0x%08x, thread %lu\n", clock, plat_thread_id()); if (rp.clock) return; rp.clock = clock; }
    static double last; double was = last; last = dt > 0 && dt < 0.5 ? dt : 0;
    if (!rp.on) {
        if (rp.tick++ % 10) return; uint32_t live[2]; if (!lks_live(live, 2)) return;
        if (rp.ended) { float now = 0; rp_ids_init();   /* wait for the next start of the clock */
            for (int i = 0; i < 42; i++) { uint32_t p = lks_player(i), o = p && ld_u32(p + 344) == 1 ? ld_u32(p + 20) : 0, q = rp_ok(o) ? rp_comp(o, RPI_RACER) : 0; if (q) { now = ld_f32(q + 648); break; } }
            if (now >= 1.f || now >= rp.end_clock) return; rp.ended = 0; }
        for (int i = 0; i < 42; i++) { uint32_t p = lks_player(i); if (p && ld_u32(p + 344) == 1 && rp_ok(ld_u32(p + 20))) { rp_start(); if (rp.armed && rp_comp(ld_u32(p + 20), RPI_RENDER)) rp_open(p); break; } }
        if (!rp.on) return; was = 0;
    }
    uint32_t live[1]; if (!lks_live(live, 1)) { rp_close(); return; }
    float now = 0; int fin = 0; for (int s = 0; s < rp.nr; s++) if (rp.r[s].type == 1 && rp.r[s].race) { now = ld_f32(rp.r[s].race + 648); fin = ld_u8(rp.r[s].race + 813); break; }
    if (rp.clock_was > 3.f && now < 1.f) { rp_close(); return; }   /* started again: a race of its own */
    /* over: a few seconds after the last one is in or was stopped (their race clocks stand still), a minute after the player at the latest (the results may stay up for hours) */
    double sum = 0; for (int s = 0; s < rp.nr; s++) if (rp.r[s].player && rp.r[s].race) sum += ld_f32(rp.r[s].race + 648);
    static double still; still = fin && sum == rp.going ? still + was : 0; rp.going = sum;
    rp.over = fin ? rp.over + was : 0; if (still > 5 || rp.over > 60) { rp.ended = 1; rp.end_clock = now; rp_close(); return; }
    if (now > 0 && now == rp.clock_was && !fin) return;   /* the game is paused */
    rp.clock_was = now; rp.dt += was; rp.due -= was; if (rp.frames && rp.due > 0.002) return;   /* 60 a second are enough on faster screens */
    rp.due += 1.0 / 60; if (rp.due < -0.05) rp.due = 0;
    if (rp.frames == 30) for (uint32_t k = 0; k < 60; k++) rp.light[k] = ld_f32(0x0143F440 + 4 * k);   /* (cbTimeOfDay: 15 x 4 numbers, the same for the whole race) */
    rp_frame(); if (rp.t > 45u * 60 * 10000) rp_leave();
}
