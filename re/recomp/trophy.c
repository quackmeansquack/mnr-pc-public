/* Trophies: see trophy.h.
 *
 * The game (NetTrophyManager, 0x4dcb50..0x4dd6cc) never asks which trophies are unlocked: it calls
 * sceNpTrophyUnlockTrophy each time a trophy's condition happens (Newcomer after every race finish, Fill'er Up each
 * time the boost meter fills ...) and expects the system to answer "already unlocked". So the whole job is:
 *   - remember unlocks in trophies.json next to the save directories (hdd0/home/00000001/savedata, or the launcher
 *     profile's MNR_SAVEDATA_DIR), so each profile has its own;
 *   - the names, descriptions, grades and icons come from the player's own TROPHY.TRP (extracted/PS3_GAME/TROPDIR/
 *     <NPCOMMID>/TROPHY.TRP: a plain TRP archive with the XML TROP.SFM and TROPnnn.PNG), read when first needed;
 *   - the platinum unlocks itself when every trophy under it is unlocked, like the console does;
 *   - each unlock queues a banner (race_banner in host.c hands it to the renderers when no race announcement is up).
 * Never return 0x8002292B (the game then drops every later request) or 0x80022910 (sets a flag it keeps).
 *
 * trophies.json (written by the game, read by the launcher's Achievements page):
 *   {"npcommid": "NPWR00300_00", "unlocked": [{"id": 2, "time": 1765623600}, ...]}   (time: Unix seconds, UTC)
 * MNR_TROPHY_TRP=<file> uses another pack; MNR_TROPHY_LOG=1 prints the pack as it is read. */
#include "trophy.h"
#include "host.h"
#include "overlay_text.h"
#include "png.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PSEP PLAT_SEP_STR
#define TR_MAX 128

typedef struct { int present, hidden, pid; char grade; char name[96], detail[192]; } tr_info;
static plat_rwlock_t tr_lock = PLAT_RWLOCK_INIT;
static int tr_loaded;                         /* pack + state read (tried) */
static tr_info tr[TR_MAX]; static int tr_n;   /* by id */
static char tr_commid[16] = "NPWR00300_00";
static int64_t tr_time[TR_MAX];               /* 0 = locked */
static uint8_t *tr_pack; static size_t tr_pack_n;
static char tr_json[PLAT_PATH_MAX];

/* ------------------------------------------------------------------ the pack */
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
/* An entry of the TRP archive (header: magic DCA24D00, version, file size u64, count, entry size; 64-byte entries
 * from 0x40: name[32], offset u64, size u64). */
static const uint8_t *trp_file(const char *name, size_t *n) {
    if (!tr_pack || tr_pack_n < 0x40 || be32(tr_pack) != 0xDCA24D00u) return NULL;
    uint32_t cnt = be32(tr_pack + 16), esz = be32(tr_pack + 20);
    if (esz < 48 || cnt > 4096) return NULL;
    for (uint32_t i = 0; i < cnt; i++) {
        size_t at = 0x40 + (size_t)i * esz; if (at + 48 > tr_pack_n) break;
        const uint8_t *e = tr_pack + at;
        if (plat_strnicmp((const char *)e, name, 32)) continue;
        uint64_t off = be64(e + 32), sz = be64(e + 40);
        if (off > tr_pack_n || sz > tr_pack_n - off) return NULL;
        *n = (size_t)sz; return tr_pack + off;
    }
    return NULL;
}
static void xml_text(const char *s, const char *e, char *out, size_t cap) {   /* inner text, entities decoded */
    size_t o = 0;
    while (s < e && o + 1 < cap) {
        if (*s == '&') {
            static const struct { const char *ent; char ch; } m[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
            int hit = 0;
            for (unsigned k = 0; k < 5; k++) { size_t l = strlen(m[k].ent); if ((size_t)(e - s) >= l && !strncmp(s, m[k].ent, l)) { out[o++] = m[k].ch; s += l; hit = 1; break; } }
            if (hit) continue;
        }
        out[o++] = *s++;
    }
    while (o && (out[o - 1] == ' ' || out[o - 1] == '\n' || out[o - 1] == '\r' || out[o - 1] == '\t')) o--;
    out[o] = 0;
}
static const char *xml_attr(const char *tag, const char *tag_end, const char *attr, char *out, size_t cap) {
    char pat[32]; snprintf(pat, sizeof pat, "%s=\"", attr);
    for (const char *p = tag; p && p < tag_end; p++) {
        if (strncmp(p, pat, strlen(pat))) continue;
        p += strlen(pat); const char *q = memchr(p, '"', (size_t)(tag_end - p)); if (!q) return NULL;
        xml_text(p, q, out, cap); return out;
    }
    return NULL;
}
static const char *find_in(const char *s, const char *e, const char *needle) {
    size_t l = strlen(needle);
    for (; s && s + l <= e; s++) if (!memcmp(s, needle, l)) return s;
    return NULL;
}
static void pack_parse(const char *x, size_t n) {   /* TROP.SFM: <trophy id hidden ttype pid><name/><detail/></trophy> */
    const char *e = x + n, *p = x, *c = find_in(x, e, "<npcommid>");
    if (c) { const char *ce = find_in(c, e, "</npcommid>"); if (ce) xml_text(c + 10, ce, tr_commid, sizeof tr_commid); }
    while ((p = find_in(p, e, "<trophy ")) != NULL) {
        const char *te = memchr(p, '>', (size_t)(e - p)); if (!te) break;
        const char *close = find_in(te, e, "</trophy>"); if (!close) close = e;
        char v[32]; int id = xml_attr(p, te, "id", v, sizeof v) ? atoi(v) : -1;
        if (id >= 0 && id < TR_MAX) {
            tr_info *t = &tr[id]; memset(t, 0, sizeof *t); t->present = 1;
            t->hidden = xml_attr(p, te, "hidden", v, sizeof v) && !strcmp(v, "yes");
            t->grade = xml_attr(p, te, "ttype", v, sizeof v) ? v[0] : 'B';
            t->pid = xml_attr(p, te, "pid", v, sizeof v) ? atoi(v) : -1;
            const char *a = find_in(te, close, "<name>"), *b = a ? find_in(a, close, "</name>") : NULL;
            if (a && b) xml_text(a + 6, b, t->name, sizeof t->name);
            a = find_in(te, close, "<detail>"); b = a ? find_in(a, close, "</detail>") : NULL;
            if (a && b) xml_text(a + 8, b, t->detail, sizeof t->detail);
            if (!t->name[0]) snprintf(t->name, sizeof t->name, "Trophy %d", id);
            if (id + 1 > tr_n) tr_n = id + 1;
        }
        p = close;
    }
}
static int read_file(const char *path, uint8_t **d, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    long sz = -1; if (fseek(f, 0, SEEK_END) == 0) sz = ftell(f);
    int ok = sz > 0 && sz < 64 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0 && (*d = malloc((size_t)sz + 1)) != NULL;
    if (ok && fread(*d, 1, (size_t)sz, f) != (size_t)sz) { free(*d); *d = NULL; ok = 0; }
    fclose(f);
    if (ok) { (*d)[sz] = 0; *n = (size_t)sz; }
    return ok;
}
static void pack_load(void) {
    char path[PLAT_PATH_MAX] = "";
    const char *ov = getenv("MNR_TROPHY_TRP");
    if (ov && *ov) snprintf(path, sizeof path, "%s", ov);
    else {   /* the first TROPDIR/<id>/TROPHY.TRP */
        char dir[PLAT_PATH_MAX]; snprintf(dir, sizeof dir, "%s" PSEP "extracted" PSEP "PS3_GAME" PSEP "TROPDIR", mnr_root_dir());
        plat_dir_t *d = plat_dir_open(dir, NULL); plat_dirent_t de;
        while (d && plat_dir_next(d, &de)) {
            if (!de.is_dir || de.name[0] == '.') continue;
            snprintf(path, sizeof path, "%s" PSEP "%s" PSEP "TROPHY.TRP", dir, de.name);
            plat_stat_t st; if (plat_stat(path, &st) && !st.is_dir) break;
            path[0] = 0;
        }
        plat_dir_close(d);
    }
    if (!*path || !read_file(path, &tr_pack, &tr_pack_n)) { printf("[trophy] no trophy pack found (TROPDIR); unlocks are kept without names\n"); return; }
    size_t n; const uint8_t *x = trp_file("TROP.SFM", &n);
    if (!x) x = trp_file("TROPCONF.SFM", &n);
    if (x) pack_parse((const char *)x, n);
    printf("[trophy] pack %s: %s, %d trophies\n", path, tr_commid, tr_n);
    if (getenv("MNR_TROPHY_LOG"))
        for (int i = 0; i < tr_n; i++) if (tr[i].present) printf("[trophy]   %03d %c%s %s - %s\n", i, tr[i].grade, tr[i].hidden ? " (hidden)" : "", tr[i].name, tr[i].detail);
}

/* ------------------------------------------------------------------ trophies.json */
static void state_load(void) {
    const char *sd = getenv("MNR_SAVEDATA_DIR");
    char dir[PLAT_PATH_MAX];
    if (sd && *sd) snprintf(dir, sizeof dir, "%s", sd);
    else snprintf(dir, sizeof dir, "%s" PSEP "hdd0" PSEP "home" PSEP "00000001" PSEP "savedata", mnr_root_dir());
    snprintf(tr_json, sizeof tr_json, "%s" PSEP "trophies.json", dir);
    uint8_t *d; size_t n; int got = 0;
    if (!read_file(tr_json, &d, &n)) return;
    for (const char *p = (const char *)d; (p = strstr(p, "\"id\"")) != NULL; ) {   /* {"id": N, "time": T} objects */
        const char *q = strchr(p, ':'); if (!q) break;
        int id = atoi(q + 1);
        const char *ob = strchr(p, '}'), *t = strstr(p, "\"time\"");
        int64_t tm = 1;
        if (t && (!ob || t < ob)) { const char *tq = strchr(t, ':'); if (tq) tm = strtoll(tq + 1, NULL, 10); }
        if (id >= 0 && id < TR_MAX) { tr_time[id] = tm > 0 ? tm : 1; got++; }
        p = q;
    }
    free(d);
    printf("[trophy] %s: %d unlocked\n", tr_json, got);
}
static void state_save(void) {
    if (!*tr_json) return;
    char tmp[PLAT_PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.tmp", tr_json);
    {   /* the save folder may not exist yet (a fresh profile) */
        char dir[PLAT_PATH_MAX]; snprintf(dir, sizeof dir, "%s", tr_json);
        char *s = strrchr(dir, PLAT_SEP); if (s) { *s = 0; plat_mkdir(dir); }
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) { printf("[trophy] can't write %s\n", tmp); return; }
    fprintf(f, "{\n  \"npcommid\": \"%s\",\n  \"unlocked\": [", tr_commid);
    int k = 0;
    for (int i = 0; i < TR_MAX; i++) if (tr_time[i]) fprintf(f, "%s\n    {\"id\": %d, \"time\": %lld}", k++ ? "," : "", i, (long long)tr_time[i]);
    fprintf(f, "%s]\n}\n", k ? "\n  " : "");
    int ok = fclose(f) == 0;
    if (!ok || !plat_rename(tmp, tr_json)) printf("[trophy] can't replace %s\n", tr_json);
}
static void ensure_loaded(void) {   /* (tr_lock held) */
    if (tr_loaded) return;
    tr_loaded = 1;
    pack_load();
    state_load();
}

/* ------------------------------------------------------------------ banners */
#define TB_N 8
#define TB_LEN 4500u
static struct { int id; uint32_t serial, at; } tb_q[TB_N]; static int tb_head, tb_cnt; static uint32_t tb_serial;
static void banner_push(int id) {   /* (tr_lock held) */
    if (tb_cnt == TB_N) { tb_head = (tb_head + 1) % TB_N; tb_cnt--; }   /* full: the oldest goes */
    int i = (tb_head + tb_cnt) % TB_N; tb_q[i].id = id; tb_q[i].serial = ++tb_serial; tb_q[i].at = 0; tb_cnt++;
}

uint32_t trophy_unlock(int id, int *platinum) {
    if (platinum) *platinum = -1;
    plat_rwlock_lock(&tr_lock);
    ensure_loaded();
    uint32_t r;
    if (id < 0 || id >= TR_MAX || (tr_n && !tr[id].present)) { r = TROPHY_INVALID_ID; printf("[trophy] %d is not in the trophy pack\n", id); }
    else if (tr_time[id]) r = TROPHY_ALREADY_UNLOCKED;
    else {
        r = 0;
        tr_time[id] = (int64_t)time(NULL);
        printf("[trophy] unlocked %03d %s (%c)\n", id, tr[id].name[0] ? tr[id].name : "?", tr[id].grade ? tr[id].grade : '?');
        banner_push(id);
        for (int p = 0; p < tr_n; p++) {   /* the platinum: every trophy under it unlocked */
            if (!tr[p].present || tr[p].grade != 'P' || tr_time[p]) continue;
            int all = 1, any = 0;
            for (int i = 0; i < tr_n && all; i++) if (tr[i].present && i != p && tr[i].pid == p) { any = 1; if (!tr_time[i]) all = 0; }
            if (all && any) {
                tr_time[p] = tr_time[id]; banner_push(p);
                printf("[trophy] unlocked %03d %s (platinum)\n", p, tr[p].name);
                if (platinum) *platinum = p;
            }
        }
        state_save();
    }
    plat_rwlock_unlock(&tr_lock);
    return r;
}

int trophy_banner(char *key, size_t cap, int *age) {
    int got = 0; uint32_t now = plat_tick_ms32();
    plat_rwlock_lock(&tr_lock);
    while (tb_cnt) {
        int i = tb_head;
        if (!tb_q[i].at) tb_q[i].at = now ? now : 1;   /* its time starts when it is first shown */
        if (now - tb_q[i].at < TB_LEN) { snprintf(key, cap, "#A.%d.%u", tb_q[i].id, (unsigned)tb_q[i].serial); *age = (int)(now - tb_q[i].at); got = 1; break; }
        tb_head = (tb_head + 1) % TB_N; tb_cnt--;
    }
    plat_rwlock_unlock(&tr_lock);
    return got;
}

/* ------------------------------------------------------------------ painting */
static void tb_text(ovl_canvas *c, const char *u8, int x, int y, int w, int h, int px, int which, uint32_t argb, int flags) {
    static int tried;
    if (!tried) {   /* the game's lettering (as the race announcement), else the system UI font */
        tried = 1;
        static const char *const rel[] = {PSEP "hdd0" PSEP "game" PSEP "BCUS98167" PSEP "USRDIR" PSEP "DATA" PSEP "FE_KART" PSEP "FONTS" PSEP "MEGAFONT.GFX",
                                          PSEP "extracted" PSEP "PS3_GAME" PSEP "USRDIR" PSEP "DATA" PSEP "FE_KART" PSEP "FONTS" PSEP "MEGAFONT.GFX"};
        for (int i = 0; i < 2; i++) {   /* (ovl_game_font_load only tries once: hand it a file that exists) */
            char path[PLAT_PATH_MAX]; snprintf(path, sizeof path, "%s%s", mnr_root_dir(), rel[i]);
            plat_stat_t st; if (plat_stat(path, &st) && !st.is_dir) { ovl_game_font_load(path); break; }
        }
    }
    uint16_t t[256]; plat_utf8_to_utf16(u8, t, 256);
    int tw = ovl_game_text_width(t, -1, px, which);
    if (tw > w) { int lo = px * 3 / 4, np = px * w / tw; px = np < lo ? lo : np; }
    if (!ovl_game_draw_text(c, t, -1, x, y, w, h, px, which, argb, flags))
        ovl_draw_text(c, t, -1, x, y, w, h, px * 4 / 5, which == 0, argb, flags);
}
static void tb_icon(ovl_canvas *c, int x, int y, int d, const uint8_t *rgba, int iw, int ih) {   /* bilinear, over */
    for (int j = 0; j < d; j++) {
        int py = y + j; if (py < 0 || py >= c->h) continue;
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int i = 0; i < d; i++) {
            int pxx = x + i; if (pxx < 0 || pxx >= c->w) continue;
            float u = (i + 0.5f) * iw / d - 0.5f, v = (j + 0.5f) * ih / d - 0.5f;
            int u0 = (int)floorf(u), v0 = (int)floorf(v); float fu = u - u0, fv = v - v0, acc[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; k++) {
                int uu = u0 + (k & 1), vv = v0 + (k >> 1); uu = uu < 0 ? 0 : uu >= iw ? iw - 1 : uu; vv = vv < 0 ? 0 : vv >= ih ? ih - 1 : vv;
                float wgt = ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                const uint8_t *q = rgba + ((size_t)vv * iw + uu) * 4;
                for (int ch = 0; ch < 4; ch++) acc[ch] += q[ch] * wgt;
            }
            float a = acc[3] / 255.f; if (a <= 0) continue;
            uint32_t d0 = row[pxx];
            int rr = (int)(acc[0] * a + ((d0 >> 16) & 255) * (1 - a)), gg = (int)(acc[1] * a + ((d0 >> 8) & 255) * (1 - a)), bb = (int)(acc[2] * a + (d0 & 255) * (1 - a));
            row[pxx] = 0xFF000000u | (uint32_t)rr << 16 | (uint32_t)gg << 8 | (uint32_t)bb;
        }
    }
}
static uint32_t grade_colour(char g) {
    switch (g) { case 'P': return 0xFF9FC6E8u; case 'G': return 0xFFE8B83Au; case 'S': return 0xFFB8C0CCu; default: return 0xFFC07A45u; }
}
static const char *grade_name(char g) {
    switch (g) { case 'P': return "Platinum"; case 'G': return "Gold"; case 'S': return "Silver"; default: return "Bronze"; }
}
int trophy_banner_paint(uint32_t *px, int w, int h, const char *key) {
    if (!px || w < 64 || h < 24 || !key || strncmp(key, "#A.", 3) || !ovl_init()) return 0;
    int id = atoi(key + 3); if (id < 0 || id >= TR_MAX) return 0;
    static uint32_t *cache; static int cw, ch; static char ckey[40];
    if (cache && cw == w && ch == h && !strcmp(key, ckey)) { memcpy(px, cache, (size_t)w * h * 4); return 1; }
    static uint8_t *icon; static int icon_id = -1; static png_info_t ii;
    tr_info t; memset(&t, 0, sizeof t);
    plat_rwlock_lock_shared(&tr_lock);
    if (tr[id].present) t = tr[id];
    if (icon_id != id) {
        free(icon); icon = NULL; icon_id = id;
        char nm[16]; snprintf(nm, sizeof nm, "TROP%03d.PNG", id);
        size_t n; const uint8_t *p = trp_file(nm, &n);
        if (p) icon = png_decode_rgba(p, n, &ii);
    }
    plat_rwlock_unlock_shared(&tr_lock);
    if (!t.name[0]) snprintf(t.name, sizeof t.name, "Trophy %d", id);
    ovl_canvas c = {px, w, h, w};
    uint32_t gc = grade_colour(t.grade);
    ovl_clear(&c, 0xFF14161Cu);
    ovl_fill_rect(&c, 0, 0, w, h / 14 + 1, gc);   /* the grade's colour on top */
    int pad = h / 6, d = h - 2 * pad;
    ovl_fill_rect(&c, pad - 2, pad - 2, d + 4, d + 4, gc);
    ovl_fill_rect(&c, pad, pad, d, d, 0xFF2A2D36u);
    if (icon) tb_icon(&c, pad, pad, d, icon, (int)ii.width, (int)ii.height);
    int tx = pad + d + pad, tw = w - tx - pad;
    char b[300];
    snprintf(b, sizeof b, "%s", t.name);
    tb_text(&c, b, tx, pad - h / 16, tw, h * 9 / 16, h * 9 / 20, 0, 0xFFF2F4F8u, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    if (t.detail[0]) snprintf(b, sizeof b, "%s trophy unlocked  -  %s", grade_name(t.grade), t.detail);
    else snprintf(b, sizeof b, "%s trophy unlocked", grade_name(t.grade));
    tb_text(&c, b, tx, h / 2 + h / 24, tw, h * 2 / 5 - h / 24, h * 3 / 10, 1, 0xFFAAB0BEu, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    if (cw != w || ch != h || !cache) { free(cache); cache = malloc((size_t)w * h * 4); cw = w; ch = h; }
    if (cache) { memcpy(cache, px, (size_t)w * h * 4); snprintf(ckey, sizeof ckey, "%s", key); }
    return 1;
}
