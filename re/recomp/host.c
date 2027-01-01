/* Host side for the recompiled EBOOT code: guest memory, ELF loading, dispatch, HLE, and a
 * test harness that runs the game's own Lua 5.1 VM natively.
 *
 * Guest layout: ELF segments at their PS3 addresses (0x10000..0x1170000), host-function
 * code addresses at HOST_CODE (+4 per function) with OPDs at HOST_OPD, a bump heap at HEAP_LO,
 * and the stack below STACK_TOP. 512 MB of the 4 GB reservation is committed.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#endif
#include <stdio.h>
#include <errno.h>
#include <stdarg.h>
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <stdlib.h>
#ifndef _WIN32
#include <signal.h>
#endif
#include "runtime.h"
#include "plat.h"
#include "host.h"
#include "present.h"
#include "net.h"
#include "rsx.h"
#include "rsx_gpu.h"
#define RSX_LAZY_SERVICE()    do { if (rsx_gpu_lazy_req) rsx_gpu_lazy_service(); } while (0)   /* another thread touched a surface the GPU owns */
#define RSX_FLUSH(from, a, n) do { rsx_gpu_flush_from = (from); rsx_gpu_flush_range((a), (n)); } while (0)   /* write the GPU's surfaces back to guest memory */
#include "spu.h"

uint8_t *guest_mem;
__thread uint64_t trace_ring[32];
__thread unsigned trace_pos;
static __thread ctx_t *crash_ctx;   /* per host thread, for crash reports */
static plat_rwlock_t alloc_lock = PLAT_RWLOCK_INIT;   /* guards the guest bump allocators and the jmp_buf table */
static uint32_t tls_va, tls_filesz, tls_memsz;   /* PT_TLS template */
static char mnr_root[PLAT_PATH_MAX];                   /* the MNR folder (set in main) */
const char *mnr_root_dir(void) { return mnr_root[0] ? mnr_root : "."; }
const char *mnr_settings_path(void) {               /* the PC build's own settings (volume, push to talk) */
    static char p[PLAT_PATH_MAX + 32];
    if (!p[0]) snprintf(p, sizeof p, "%s" PLAT_SEP_STR "pc_settings.ini", mnr_root[0] ? mnr_root : ".");
    return p;
}
static int fs_host_path(const char *g, char *out, size_t cap);   /* cellFs path mapping (below) */
static int fs_host_path_read(const char *g, char *out, size_t cap);   /* the same, preferring files from enabled mods */
static void head_icon_note(const char *hp);   /* a character's head portrait the game opened (race announcements) */
static void fs_mkdirs(const char *path);
static int fs_writable(const char *host);   /* only hdd0/hdd1 may be modified */

#define PSEP PLAT_SEP_STR   /* the host path separator inside string literals: "%s" PSEP "logs" */
/* The last '/' or '\\' of a path (both separate directories on Windows; our own Linux paths only hold '/'). */
static char *fs_last_sep(const char *s) {
    const char *a = strrchr(s, '/'), *b = strrchr(s, '\\');
    return (char *)(a && b ? (a > b ? a : b) : a ? a : b);
}
/* ---- fs_sort begin: directory listings in NTFS order (the sort test extracts this region) ---------------------------
 * FindFirstFile on NTFS returns "." and "..", then the names in case-insensitive order (compared upper-cased, bytes
 * beyond ASCII as they are). plat_dir_open on Linux returns the raw readdir order, which differs from run to run and
 * between file systems; the game sees the order (cellFsReaddir, the save-data file list), so on Linux the whole listing
 * is read at open time and sorted the same way: "." then "..", then by upper-cased name, ties (names that differ only
 * in case) by their exact bytes. Where the order is not observable (delete-all, directory caches) plat_dir_* is used.
 * Windows: fs_dir_* are plat_dir_* (the OS order is already this one). */
#ifdef _WIN32
typedef plat_dir_t fs_dir_t;
#define fs_dir_open(path, pat) plat_dir_open((path), (pat))
#define fs_dir_next(d, e)      plat_dir_next((d), (e))
#define fs_dir_close(d)        plat_dir_close(d)
#else
typedef struct { char *name; uint64_t size; int64_t mtime; uint8_t is_dir, readonly; } fs_dent_t;
typedef struct { fs_dent_t *e; size_t n, pos; } fs_dir_t;
static int fs_dots(const char *s) { return s[0] == '.' ? (!s[1] ? 1 : s[1] == '.' && !s[2] ? 2 : 0) : 0; }   /* 1 ".", 2 "..", else 0 */
static int fs_name_cmp(const char *a, const char *b) {
    int da = fs_dots(a), db = fs_dots(b);
    if (da || db) return da && db ? da - db : da ? -1 : 1;   /* "." < ".." < everything else */
    const char *p = a, *q = b;
    for (; *p && *q; p++, q++) {
        int x = (uint8_t)*p, y = (uint8_t)*q;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return x - y;
    }
    if (*p != *q) return (uint8_t)*p - (uint8_t)*q;   /* one is a prefix of the other: the shorter first */
    return strcmp(a, b);                              /* equal but for case: exact bytes */
}
static int fs_dent_cmp(const void *a, const void *b) { return fs_name_cmp(((const fs_dent_t *)a)->name, ((const fs_dent_t *)b)->name); }
static fs_dir_t *fs_dir_open(const char *path, const char *pat) {   /* NULL when plat_dir_open fails */
    plat_dir_t *h = plat_dir_open(path, pat);
    if (!h) return NULL;
    fs_dir_t *d = calloc(1, sizeof *d);
    plat_dirent_t *de = malloc(sizeof *de);
    size_t cap = 0;
    if (!d || !de) { plat_dir_close(h); free(d); free(de); return NULL; }
    while (plat_dir_next(h, de)) {
        if (d->n == cap) {
            cap = cap ? cap * 2 : 32;
            fs_dent_t *ne = realloc(d->e, cap * sizeof *ne);
            if (!ne) break;
            d->e = ne;
        }
        char *nm = strdup(de->name);
        if (!nm) break;
        d->e[d->n].name = nm; d->e[d->n].size = de->size; d->e[d->n].mtime = de->mtime;
        d->e[d->n].is_dir = (uint8_t)(de->is_dir != 0); d->e[d->n].readonly = (uint8_t)(de->readonly != 0); d->n++;
    }
    plat_dir_close(h); free(de);
    if (d->n > 1) qsort(d->e, d->n, sizeof *d->e, fs_dent_cmp);
    return d;
}
static int fs_dir_next(fs_dir_t *d, plat_dirent_t *e) {
    if (!d || d->pos >= d->n) return 0;
    const fs_dent_t *s = &d->e[d->pos++];
    snprintf(e->name, sizeof e->name, "%s", s->name);
    e->is_dir = s->is_dir; e->readonly = s->readonly; e->size = s->size; e->mtime = s->mtime;
    return 1;
}
static void fs_dir_close(fs_dir_t *d) {
    if (!d) return;
    for (size_t i = 0; i < d->n; i++) free(d->e[i].name);
    free(d->e); free(d);
}
#endif
/* ---- fs_sort end ---------------------------------------------------------------------------------------------- */
/* ---- fs_ci begin: case-insensitive host path lookup (the resolver test extracts this region) -------------------
 * Windows filesystems ignore case, Linux ones do not, and the game asks for files in whatever case it likes while the
 * disc's files are mostly UPPERCASE. fs_ci_resolve(path, cap) rewrites the existing components of a host path to the
 * case on disk: if the exact path exists it is kept; otherwise the deepest existing ancestor is found, and each
 * further component is matched case-insensitively (ASCII) against that directory's listing. A component with no match
 * (a file about to be created) and everything after it keep the caller's spelling. Directory listings are cached
 * (sorted by lower-cased name, binary search): the game opens thousands of files. Rules for the cache:
 *   - fs_ci_changed(path) must follow every create / delete / rename / mkdir the runtime does at a host path: it drops
 *     the listing of the path's directory and of every directory below the path (case-insensitive compare);
 *   - a lookup that misses in a cached listing re-reads the directory once if its mtime moved (changes by other
 *     programs, to the second);
 *   - lookups take the shared lock; loading, inserting and dropping take it exclusively. */
#ifdef _WIN32
#define fs_ci_resolve(p, cap) ((void)(p), (void)(cap), 1)   /* NTFS ignores case: paths are used as they are */
#define fs_ci_changed(p)      ((void)(p))
#else
typedef struct { char *fold, *name; } fsci_ent_t;
typedef struct fsci_dir { struct fsci_dir *next; char *path; int64_t mtime; uint32_t n; fsci_ent_t *e; } fsci_dir_t;
#define FSCI_BUCKETS 256
static fsci_dir_t *fsci_tab[FSCI_BUCKETS];
static plat_rwlock_t fsci_lock = PLAT_RWLOCK_INIT;
static unsigned fsci_hash(const char *s) { unsigned h = 2166136261u; for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u; return h % FSCI_BUCKETS; }
static char fsci_lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static int fsci_cmp(const void *a, const void *b) {
    const fsci_ent_t *x = a, *y = b; int r = strcmp(x->fold, y->fold);
    return r ? r : strcmp(x->name, y->name);
}
static void fsci_free(fsci_dir_t *d) {
    for (uint32_t i = 0; i < d->n; i++) { free(d->e[i].fold); free(d->e[i].name); }
    free(d->e); free(d->path); free(d);
}
static fsci_dir_t *fsci_read(const char *path) {   /* list a directory; NULL when it cannot be read */
    plat_stat_t st; int64_t mt = plat_stat(path, &st) ? st.mtime : 0;   /* before the listing: a change in between shows up as a newer mtime */
    plat_dir_t *h = plat_dir_open(path, NULL);
    if (!h) return NULL;
    fsci_dir_t *d = calloc(1, sizeof *d);
    plat_dirent_t *de = malloc(sizeof *de);
    size_t cap = 0;
    if (!d || !de) { plat_dir_close(h); free(d); free(de); return NULL; }
    d->path = strdup(path); d->mtime = mt;
    while (plat_dir_next(h, de)) {
        if (!strcmp(de->name, ".") || !strcmp(de->name, "..")) continue;
        if (d->n == cap) {
            cap = cap ? cap * 2 : 64;
            fsci_ent_t *ne = realloc(d->e, cap * sizeof *ne);
            if (!ne) break;
            d->e = ne;
        }
        char *nm = strdup(de->name), *fo = strdup(de->name);
        if (!nm || !fo) { free(nm); free(fo); break; }
        for (char *q = fo; *q; q++) *q = fsci_lc(*q);
        d->e[d->n].name = nm; d->e[d->n].fold = fo; d->n++;
    }
    plat_dir_close(h); free(de);
    if (d->n > 1) qsort(d->e, d->n, sizeof *d->e, fsci_cmp);
    return d;
}
static fsci_dir_t *fsci_get(const char *path) {   /* lock held */
    for (fsci_dir_t *d = fsci_tab[fsci_hash(path)]; d; d = d->next) if (!strcmp(d->path, path)) return d;
    return NULL;
}
static int fsci_search(const fsci_dir_t *d, const char *comp, char *out, size_t cap) {   /* lock held; 1 found */
    char fold[PLAT_PATH_MAX]; size_t i = 0;
    for (; comp[i] && i + 1 < sizeof fold; i++) fold[i] = fsci_lc(comp[i]);
    if (comp[i]) return 0;
    fold[i] = 0;
    uint32_t lo = 0, hi = d->n;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (strcmp(d->e[mid].fold, fold) < 0) lo = mid + 1; else hi = mid; }
    const fsci_ent_t *pick = NULL;
    for (uint32_t k = lo; k < d->n && !strcmp(d->e[k].fold, fold); k++) {   /* the exact spelling wins among names that differ only in case */
        if (!pick) pick = &d->e[k];
        if (!strcmp(d->e[k].name, comp)) { pick = &d->e[k]; break; }
    }
    if (!pick || strlen(pick->name) >= cap) return 0;
    strcpy(out, pick->name);
    return 1;
}
static void fsci_drop_exact(const char *path) {
    plat_rwlock_lock(&fsci_lock);
    for (fsci_dir_t **pp = &fsci_tab[fsci_hash(path)]; *pp; pp = &(*pp)->next)
        if (!strcmp((*pp)->path, path)) { fsci_dir_t *d = *pp; *pp = d->next; fsci_free(d); break; }
    plat_rwlock_unlock(&fsci_lock);
}
/* 1 = comp found in dir (its spelling on disk is in out), 0 = no such entry, -1 = dir cannot be listed */
static uint32_t fsci_gen;   /* bumped by every fs_ci_changed: a listing read before a change must not be cached after it */
static int fsci_find(const char *dir, const char *comp, char *out, size_t cap) {
    plat_rwlock_lock_shared(&fsci_lock);
    fsci_dir_t *d = fsci_get(dir);
    int hit = d ? fsci_search(d, comp, out, cap) : 0; int64_t mt = d ? d->mtime : 0;
    plat_rwlock_unlock_shared(&fsci_lock);
    if (d) {
        if (hit) return 1;
        plat_stat_t st;
        if (!plat_stat(dir, &st) || st.mtime == mt) return 0;
        fsci_drop_exact(dir);   /* changed behind our back (another program): list it again */
    }
    for (int tries = 0; tries < 3; tries++) {
        uint32_t gen = PLAT_ATOMIC_LOAD(&fsci_gen);
        fsci_dir_t *n = fsci_read(dir);
        if (!n) return -1;
        hit = fsci_search(n, comp, out, cap);   /* on our own copy: nobody can invalidate it under us */
        plat_rwlock_lock(&fsci_lock);
        int cache = gen == fsci_gen && !fsci_get(dir);
        if (cache) { unsigned b = fsci_hash(dir); n->next = fsci_tab[b]; fsci_tab[b] = n; }
        int same = gen == fsci_gen;
        plat_rwlock_unlock(&fsci_lock);
        if (!cache) fsci_free(n);
        if (hit || same) return hit;   /* else the runtime changed something while we listed: once more */
    }
    return hit;
}
static void fs_ci_changed(const char *path) {
    char par[PLAT_PATH_MAX];
    snprintf(par, sizeof par, "%s", path);
    char *s = strrchr(par, '/');
    if (!s) strcpy(par, "."); else if (s == par) par[1] = 0; else *s = 0;
    size_t pl = strlen(path);
    plat_rwlock_lock(&fsci_lock);
    fsci_gen++;
    for (int b = 0; b < FSCI_BUCKETS; b++)
        for (fsci_dir_t **pp = &fsci_tab[b]; *pp;) {
            fsci_dir_t *d = *pp; size_t dl = strlen(d->path);
            if (!plat_stricmp(d->path, par) || (dl >= pl && !plat_strnicmp(d->path, path, pl) && (dl == pl || d->path[pl] == '/'))) { *pp = d->next; fsci_free(d); }
            else pp = &d->next;
        }
    plat_rwlock_unlock(&fsci_lock);
}
static int fs_ci_resolve(char *path, size_t cap) {   /* 1 = the path exists (maybe after the case fix), 0 = not (all of it) */
    if (plat_stat(path, NULL)) return 1;
    size_t len = strlen(path);
    if (len >= PLAT_PATH_MAX || len >= cap) return 0;
    char out[PLAT_PATH_MAX], comp[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], act[PLAT_PATH_MAX], tmp[PLAT_PATH_MAX];
    size_t anc = len;   /* the exact prefix path[0..anc) that exists (ends in '/'), found from the end */
    for (;;) {
        while (anc > 0 && path[anc - 1] == '/') anc--;
        while (anc > 0 && path[anc - 1] != '/') anc--;
        if (!anc) break;   /* relative path: the ancestor is "." */
        size_t e = anc; while (e > 1 && path[e - 1] == '/') e--;
        memcpy(tmp, path, e); tmp[e] = 0;
        if (plat_stat(tmp, NULL)) break;
        anc = e;
    }
    memcpy(out, path, anc);
    size_t ol = anc; int all = 1;
    for (const char *p = path + anc; *p;) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *q = p; while (*q && *q != '/') q++;
        size_t cl = (size_t)(q - p);
        if (cl >= sizeof comp) return 0;
        memcpy(comp, p, cl); comp[cl] = 0;
        p = q;
        const char *use = comp;
        if (all && strcmp(comp, ".") && strcmp(comp, "..")) {
            size_t dl = ol; while (dl > 1 && out[dl - 1] == '/') dl--;
            if (!ol) strcpy(dir, "."); else { memcpy(dir, out, dl); dir[dl] = 0; }
            if (fsci_find(dir, comp, act, sizeof act) == 1) use = act; else all = 0;
        }
        size_t ul = strlen(use);
        if (ol + ul + 2 > cap || ol + ul + 2 > sizeof out) return 0;
        if (ol && out[ol - 1] != '/') out[ol++] = '/';
        memcpy(out + ol, use, ul); ol += ul;
    }
    out[ol] = 0;
    memcpy(path, out, ol + 1);
    return all;
}
#endif
/* ---- fs_ci end ---- */
/* mkdir / delete / rename at a host path, telling the case-insensitive lookup cache */
static int fsx_mkdir(const char *p) { int r = plat_mkdir(p); fs_ci_changed(p); return r; }
static int fsx_remove(const char *p) { int r = plat_remove(p); fs_ci_changed(p); return r; }
static int fsx_rmdir(const char *p) { int r = plat_rmdir(p); fs_ci_changed(p); return r; }
static int fsx_rename(const char *a, const char *b) { int r = plat_rename(a, b); fs_ci_changed(a); fs_ci_changed(b); return r; }

#include "game.h"   /* per-build guest addresses (game_v100.h / game_v111.h) */
#define TOC        G_TOC
static void apply_patches(void);
#define HOST_CODE  0x0F000000u
#define HOST_OPD   0x0F100000u
#define HEAP_LO    0x10000000u
#define HEAP_HI    0x1F000000u
#define STACK_TOP  0x1FFF0000u
#define COMMIT     0x20000000u

/* Lua entry points identified in the EBOOT (see lua_api.tsv / FORMATS.md) */
#define LUA_NEWSTATE     0x37F40u
#define LUA_ATPANIC      0x1CB00u
#define LUAOPEN_BASE     0x21408u
#define LUAOPEN_STRING   0x386DCu
#define LUAOPEN_TABLE    0x3C6E0u
#define LUAL_LOADBUFFER  0x21100u
#define LUA_PCALL        0x1E47Cu
#define LUA_GETFIELD     0x1DBD4u
#define LUA_TONUMBER     0x1D288u
#define LUA_TOLSTRING    0x1D39Cu
#define LUA_TYPE         0x1CFE4u
#define LUA_SETTOP       0x1CBB0u
#define LUA_GLOBALSINDEX (-10002)

/* ------------------------------------------------------------------ guest heap (bump) */
static uint32_t heap_top = HEAP_LO;
static uint32_t gmalloc(uint32_t n) {
    plat_rwlock_lock(&alloc_lock);
    uint32_t a = (heap_top + 16 + 15) & ~15u;
    if (a + n > HEAP_HI) { fprintf(stderr, "guest heap exhausted\n"); exit(2); }
    st_u32(a - 4, n);
    heap_top = a + n;
    plat_rwlock_unlock(&alloc_lock);
    return a;
}
static uint32_t gstrdup(const char *s, size_t n) {
    uint32_t a = gmalloc((uint32_t)n + 1);
    memcpy(gp(a), s, n); *gp(a + (uint32_t)n) = 0;
    return a;
}

/* ------------------------------------------------------------------ host functions callable from guest */
typedef void (*host_fn)(ctx_t *);
static host_fn host_fns[64];
static const char *host_names[64];
static unsigned host_count;

static uint32_t host_register(host_fn fn, const char *name) {  /* returns the OPD address */
    unsigned i = host_count++;
    host_fns[i] = fn; host_names[i] = name;
    uint32_t opd = HOST_OPD + 8 * i;
    st_u32(opd, HOST_CODE + 4 * i);
    st_u32(opd + 4, TOC);
    return opd;
}

static unsigned long long alloc_calls, alloc_bytes;
static void host_lua_alloc(ctx_t *c) {   /* void *(*lua_Alloc)(void *ud, void *ptr, size_t osize, size_t nsize) */
    uint32_t ptr = (uint32_t)c->r[4], osize = (uint32_t)c->r[5], nsize = (uint32_t)c->r[6];
    alloc_calls++;
    if (nsize == 0) { c->r[3] = 0; return; }           /* free: bump allocator never reuses */
    uint32_t a = gmalloc(nsize);
    alloc_bytes += nsize;
    if (ptr) memcpy(gp(a), gp(ptr), osize < nsize ? osize : nsize);
    c->r[3] = a;
}
static void host_lua_panic(ctx_t *c) {
    fprintf(stderr, "lua panic\n");
    exit(3);
}

/* ------------------------------------------------------------------ dispatch */
/* indirect calls: a direct table over the code range, one slot per instruction word */
static void (**fn_direct)(ctx_t *); static uint32_t fn_direct_lo, fn_direct_n;
static void fn_direct_build(void) {
    fn_direct_lo = fn_table[0].addr;
    fn_direct_n = (fn_table[fn_table_count - 1].addr - fn_direct_lo) / 4 + 1;
    fn_direct = calloc(fn_direct_n, sizeof *fn_direct);
    for (unsigned i = 0; i < fn_table_count; i++) fn_direct[(fn_table[i].addr - fn_direct_lo) / 4] = fn_table[i].fn;
}
static const fn_entry_t *find_fn(uint32_t addr) {
    unsigned lo = 0, hi = fn_table_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (fn_table[mid].addr == addr) return &fn_table[mid];
        if (fn_table[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

void dispatch(ctx_t *c, uint32_t target, uint32_t from) {
    if (target >= HOST_CODE && target < HOST_CODE + 4 * host_count) {
        host_fns[(target - HOST_CODE) / 4](c);
        return;
    }
    if (!fn_direct) fn_direct_build();
    uint32_t slot = (target - fn_direct_lo) / 4;
    if (!(target & 3) && slot < fn_direct_n && fn_direct[slot]) { fn_direct[slot](c); return; }
    const fn_entry_t *e = find_fn(target);
    if (!e) {
        fprintf(stderr, "dispatch: no recompiled function at 0x%08x (from 0x%08x)\n", target, from);
        exit(4);
    }
    e->fn(c);
}

static void call_guest(ctx_t *c, uint32_t addr) {
    c->lr = 0;
    c->r[2] = TOC;
    dispatch(c, addr, 0);
}

/* ------------------------------------------------------------------ setjmp/longjmp pairing */
#define MAX_JMPBUFS 256
static struct { uint32_t guest; jmp_buf buf; } jmpbufs[MAX_JMPBUFS];
jmp_buf *host_jmpbuf(uint32_t guest) {
    unsigned h = (guest >> 4) % MAX_JMPBUFS;
    plat_rwlock_lock(&alloc_lock);
    for (unsigned i = 0; i < MAX_JMPBUFS; i++) {
        unsigned k = (h + i) % MAX_JMPBUFS;
        if (jmpbufs[k].guest == guest || jmpbufs[k].guest == 0) {
            jmpbufs[k].guest = guest;
            plat_rwlock_unlock(&alloc_lock);
            return &jmpbufs[k].buf;
        }
    }
    fprintf(stderr, "too many live jmp_bufs\n");
    exit(10);
}

/* ------------------------------------------------------------------ guest user memory (sys_memory) */
#define USER_LO   0x30000000u   /* PS3 user memory region; committed lazily in 1 MB steps */
#define USER_HI   0x3FF00000u   /* not 0x40000000: with a block ending there, the audio engine never waits (100 times too many mixer batches) and the game freezes in the loading screen */
static uint32_t user_top = USER_LO;
/* Blocks in use and blocks given back. The game swaps pools with sys_memory_free: going into the character, kart or track studio
 * it returns the 48 MB for track sections and asks for 11 MB, and the other way round on the way out. (While free did nothing,
 * a few visits used up the memory; with the bigger pools of 2026-12-22 the first one did.) */
static struct { uint32_t at, size; } user_used[256], user_freed[256];
static int user_nused, user_nfreed;
static uint32_t user_alloc(uint32_t size, uint32_t align) {
    plat_rwlock_lock(&alloc_lock);
    uint32_t a = 0; size = (size + 15) & ~15u;
    int best = -1;
    for (int i = 0; i < user_nfreed; i++) {   /* the smallest returned block it fits in */
        uint32_t s = (user_freed[i].at + align - 1) & ~(align - 1);
        if (s + size <= user_freed[i].at + user_freed[i].size && (best < 0 || user_freed[i].size < user_freed[best].size)) best = i;
    }
    if (best >= 0 && user_nfreed < 255) {
        uint32_t at = user_freed[best].at, end = at + user_freed[best].size; a = (at + align - 1) & ~(align - 1);
        user_freed[best] = user_freed[--user_nfreed];
        if (a > at) { user_freed[user_nfreed].at = at; user_freed[user_nfreed++].size = a - at; }
        if (end > a + size) { user_freed[user_nfreed].at = a + size; user_freed[user_nfreed++].size = end - a - size; }
        memset(guest_mem + a, 0, size);   /* new memory is zero on the console too */
    } else {
        a = (user_top + align - 1) & ~(align - 1);
        if (size > USER_HI - USER_LO || a + size > USER_HI || !plat_mem_commit(guest_mem + a, size)) a = 0;
        else user_top = a + size;
    }
    if (a && user_nused < 256) { user_used[user_nused].at = a; user_used[user_nused++].size = size; }
    plat_rwlock_unlock(&alloc_lock);
    return a;
}
static int user_free(uint32_t a) {   /* 0: not a block of ours */
    plat_rwlock_lock(&alloc_lock);
    int i = 0; while (i < user_nused && user_used[i].at != a) i++;
    int ok = i < user_nused && user_nfreed < 255;
    if (ok) {
        uint32_t size = user_used[i].size; user_used[i] = user_used[--user_nused];
        for (int k = 0; k < user_nfreed; ) {   /* joined with free neighbours */
            uint32_t at = user_freed[k].at, n = user_freed[k].size;
            if (at + n == a || a + size == at) { if (at < a) a = at; size += n; user_freed[k] = user_freed[--user_nfreed]; k = 0; } else k++;
        }
        user_freed[user_nfreed].at = a; user_freed[user_nfreed++].size = size;
    }
    plat_rwlock_unlock(&alloc_lock);
    return ok;
}

/* ------------------------------------------------------------------ HLE */
static int hle_lenient;
#define ARG(n) (c->r[3 + (n)])
#define ARG32(n) ((uint32_t)c->r[3 + (n)])
#define RET(v) (c->r[3] = (uint64_t)(int64_t)(v))

typedef void (*hle_fn)(ctx_t *);
static void hle_ok(ctx_t *c) { RET(0); }
/* cellSysutilGetBgmPlaybackStatus(2)(CellSysutilBgmPlaybackStatus(2) *): no PS3 music player here: playerState 1 (STOP),
 * enableState 0 (ENABLE: the game plays its own music). PLAY (0) made the game ask, on joining with voice chat on, whether
 * to turn voice chat off because PS3 music can't play alongside it. */
static void sysutil_bgm_status(ctx_t *c) { if (ARG32(0)) { mem_zero(ARG32(0), 8); st_u8(ARG32(0), 1); } RET(0); }

static void sys_initialize_tls(ctx_t *c) {   /* (main thread id, tls seg addr, tls seg size, tls mem size) */
    uint32_t seg = ARG32(1), filesz = ARG32(2), memsz = ARG32(3);
    uint32_t tls = gmalloc(0x8000 + memsz);
    memcpy(gp(tls), gp(seg), filesz);
    memset(gp(tls + filesz), 0, memsz - filesz);
    c->r[13] = tls + 0x7030;
    RET(0);
}
static void sys_time_get_system_time(ctx_t *c) {   /* microseconds */
    RET(host_timebase() / 80);
}
static uint32_t lwmutex_next = 1;
static void sys_lwmutex_create(ctx_t *c) {   /* (sys_lwmutex_t *mutex, attr *) - single thread: just tag it */
    st_u32(ARG32(0) + 0x10, lwmutex_next++);   /* sleep_queue id field */
    RET(0);
}

static void cell_sync_mutex_init(ctx_t *c) { st_u32(ARG32(0), 0); RET(0); }   /* CellSyncMutex: 4 bytes */
/* CellSyncMutex {be16 rel, be16 acq}: locked while acq != rel. TryLock takes it (acq++) only when free, Unlock
 * releases (rel++). Both atomic on the guest word: SPUs and other PPU threads use the same mutex. (These were stubs
 * that always succeeded, so two threads could hold it at once.) */
static void cell_sync_mutex_trylock(ctx_t *c) {
    volatile uint32_t *w = (volatile uint32_t *)gp(ARG32(0));
    for (;;) {
        uint32_t raw = *w; uint32_t v = __builtin_bswap32(raw);
        uint16_t rel = (uint16_t)(v >> 16), acq = (uint16_t)v;
        if (rel != acq) { RET(0x8041010A); return; }   /* CELL_SYNC_ERROR_BUSY */
        uint32_t nv = (uint32_t)rel << 16 | (uint16_t)(acq + 1);
        if (PLAT_ATOMIC_CMPXCHG(w, __builtin_bswap32(nv), raw) == raw) { RET(0); return; }
    }
}
static void cell_sync_mutex_unlock(ctx_t *c) {
    volatile uint32_t *w = (volatile uint32_t *)gp(ARG32(0));
    for (;;) {
        uint32_t raw = *w; uint32_t v = __builtin_bswap32(raw);
        uint32_t nv = (uint32_t)(uint16_t)((v >> 16) + 1) << 16 | (v & 0xFFFF);
        if (PLAT_ATOMIC_CMPXCHG(w, __builtin_bswap32(nv), raw) == raw) { RET(0); return; }
    }
}

/* cellSysutil callbacks: up to 4 slots of (opd, userdata); events go out from cellSysutilCheckCallback
 * (sysutil_post, with the on-screen keyboard below). */
static uint32_t sysutil_cb[4][2];
static void cell_sysutil_register_callback(ctx_t *c) {   /* (slot, func opd, userdata) */
    if (ARG32(0) >= 4) { RET(0x8002b101); return; }       /* CELL_SYSUTIL_ERROR_VALUE */
    sysutil_cb[ARG32(0)][0] = ARG32(1); sysutil_cb[ARG32(0)][1] = ARG32(2);
    RET(0);
}

/* ------------------------------------------------------------------ threads and synchronisation
 * PPU threads are host threads (each with its own ctx_t, guest stack and TLS block). Guest sync
 * objects map to host ones, keyed by guest address (lw* objects) or by kernel id. */
#define CELL_EBUSY     0x8001000Au
#define CELL_EINVAL    0x80010002u
#define CELL_ETIMEDOUT 0x8001000Bu
#define CELL_ESRCH     0x80010005u
#define CELL_EAGAIN    0x80010001u

typedef struct { ctx_t ctx; plat_thread_t *h; uint32_t entry; uint64_t exit_value; char name[32]; } pthr_t;
#define MAX_KOBJ 65536
static void *kobj[MAX_KOBJ];            /* kernel objects by (id & 0xFFFF) */
static uint32_t kobj_next = 1;
static plat_rwlock_t kobj_lock = PLAT_RWLOCK_INIT;
static uint32_t kobj_new(void *p, uint32_t tag) {
    plat_rwlock_lock(&kobj_lock);
    uint32_t i = kobj_next++ & (MAX_KOBJ - 1);
    kobj[i] = p;
    plat_rwlock_unlock(&kobj_lock);
    return tag | i;
}
static void *kobj_get(uint32_t id) { return kobj[id & (MAX_KOBJ - 1)]; }

/* address-keyed host objects (lwmutex -> plat_mutex_t, lwcond -> plat_cond_t + its lwmutex) */
#define MAX_AOBJ 65536
#define AOBJ_DEAD 0xFFFFFFFFu   /* tombstone: slot freed by a destroy */
static struct { uint32_t addr; void *obj; } aobj[MAX_AOBJ];
static void *aobj_get(uint32_t addr, size_t size) {   /* creates (zeroed) on first use */
    if (addr == 0 || addr == AOBJ_DEAD) {
        fprintf(stderr, "[aobj] sync object at guest address 0x%08x; recent calls on this thread:", addr);
        for (unsigned i = 0; i < 12; i++) {
            uint64_t e = trace_ring[(trace_pos - 1 - i) & 31];
            fprintf(stderr, " %06x<-%06x", (unsigned)(e >> 32), (unsigned)e);
        }
        fprintf(stderr, "\n");
        exit(12);
    }
    plat_rwlock_lock(&kobj_lock);
    unsigned h = (addr >> 3) % MAX_AOBJ, free_slot = MAX_AOBJ;
    void *r = NULL;
    for (unsigned i = 0; i < MAX_AOBJ; i++) {
        unsigned k = (h + i) % MAX_AOBJ;
        if (aobj[k].addr == addr) { r = aobj[k].obj; break; }
        if (aobj[k].addr == AOBJ_DEAD) { if (free_slot == MAX_AOBJ) free_slot = k; continue; }
        if (aobj[k].addr == 0) { if (free_slot == MAX_AOBJ) free_slot = k; break; }
    }
    if (!r && free_slot != MAX_AOBJ) {
        aobj[free_slot].addr = addr; aobj[free_slot].obj = r = calloc(1, size);
        static unsigned created;
        if (++created % 4096 == 0) fprintf(stderr, "[aobj] %u address-keyed objects created; latest 0x%08x size %u\n", created, addr, (unsigned)size);
    }
    plat_rwlock_unlock(&kobj_lock);
    if (!r) { fprintf(stderr, "too many guest sync objects\n"); exit(11); }
    return r;
}
/* destroy: drop the address mapping. The host object is leaked on purpose (another thread may still
 * be returning from a wait on it); a later create at the same address gets a fresh one. */
static void aobj_del(uint32_t addr) {
    plat_rwlock_lock(&kobj_lock);
    unsigned h = (addr >> 3) % MAX_AOBJ;
    for (unsigned i = 0; i < MAX_AOBJ; i++) {
        unsigned k = (h + i) % MAX_AOBJ;
        if (aobj[k].addr == addr) { aobj[k].addr = AOBJ_DEAD; break; }
        if (aobj[k].addr == 0) break;
    }
    plat_rwlock_unlock(&kobj_lock);
}
static void sys_lw_destroy(ctx_t *c) { aobj_del(ARG32(0)); RET(0); }   /* sys_lwmutex_destroy / sys_lwcond_destroy */

typedef struct { plat_mutex_t cs; int init; plat_rwlock_t once; } hmutex_t;
static plat_mutex_t *lwmutex_cs(uint32_t addr) {
    hmutex_t *m = aobj_get(addr, sizeof(hmutex_t));
    plat_rwlock_lock(&m->once);
    if (!m->init) { plat_mutex_init(&m->cs); m->init = 1; }
    plat_rwlock_unlock(&m->once);
    return &m->cs;
}
typedef struct { plat_cond_t cv; uint32_t lwmutex; } hlwcond_t;

static uint32_t wait_ms(uint64_t usec) { return usec ? (uint32_t)((usec + 999) / 1000) : PLAT_INFINITE; }

/* registry of guest threads for the watchdog dump: each thread registers its ctx and trace ring */
typedef struct { ctx_t *ctx; uint64_t *ring; unsigned *pos; const char *name; plat_thread_t *h;
                 const char *volatile hle; volatile uint32_t hle_lr; } treg_t;   /* hle: import/syscall in progress (profiler) */
static treg_t tregs[128];
static volatile long treg_count;
static __thread treg_t *my_treg;
static void thread_register(ctx_t *c, const char *name) {
    long i = PLAT_ATOMIC_INC(&treg_count) - 1;
    if (i < 128) {
        my_treg = &tregs[i];
        tregs[i].ctx = c; tregs[i].ring = trace_ring; tregs[i].pos = &trace_pos; tregs[i].name = name;
        tregs[i].h = plat_thread_self();
    }
#ifndef _WIN32
    { void prof_thread_start_(void); prof_thread_start_(); }
#endif
}

/* MNR_PROFILE=<seconds>: sample every guest thread's host instruction pointer each millisecond and write
 * the hottest addresses (as image-relative + 0x140000000, for llvm-addr2line -f -e out/mnr.exe) to
 * mnr_profile.txt every <seconds>. MNR_PROFILE_THREAD=<text> samples only the threads whose name contains it. */
static ctx_t cp_ctx_prof;   /* the RSX command processor's registration (gcm_thread) */
#ifdef _WIN32   /* TODO(linux): sampling profiler (SuspendThread/GetThreadContext/RtlVirtualUnwind) is Windows-only; no-op elsewhere */
#define PROF_SLOTS (1 << 16)
static struct { uint64_t rip; uint32_t n; } prof[PROF_SLOTS], cprof[PROF_SLOTS];
static struct { HMODULE mod; uint32_t n; uint64_t thread_mask; } modprof[64];
static uint32_t thr_in[128], thr_out[128];   /* per guest thread: samples in mnr.exe / elsewhere */
static struct { long t; const char *hle; uint32_t lr, n; } waitprof[1024];   /* out-of-exe samples by (thread, HLE call, caller) */
/* MNR_PROFILE_GUEST=1: the game's own call stack of each sample too (back chain in r1, return addresses at +16), one line
 * per sample, innermost first, appended to mnr_guest_stacks.txt: which part of the game a library's time belongs to */
static int prof_guest_stack(uint32_t *lr, const ctx_t *c) {   /* (while the thread is suspended: no printing, no locks) */
    int n = 0; uint32_t sp = (uint32_t)c->r[1];
    for (; n < 40 && sp >= 0x10000 && sp < 0xC0000000u && !(sp & 15); ) {
        uint32_t up = (uint32_t)ld_u64(sp); if (up <= sp || up - sp > 0x100000) break;
        lr[n++] = (uint32_t)ld_u64(up + 16); sp = up;
    }
    return n;
}
static int profiler_thread(void *p) {
    unsigned every = (unsigned)(uintptr_t)p; FILE *gs = getenv("MNR_PROFILE_GUEST") ? fopen("mnr_guest_stacks.txt", "w") : NULL;
    uint64_t base = (uint64_t)GetModuleHandleA(NULL), total = 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    uint64_t end = base + nt->OptionalHeader.SizeOfImage;   /* only samples inside mnr.exe count (not waits in system DLLs) */
    DWORD last = plat_tick_ms32();
    const char *only = getenv("MNR_PROFILE_THREAD");   /* sample only threads whose name contains this */
    int unwind = getenv("MNR_PROFILE_UNWIND") != NULL; /* attribute out-of-exe samples to their caller in mnr.exe */
    /* a thread stopped while it holds the loader lock (the graphics driver being loaded) would hang the module lookup
     * below, and with it the game: sampling starts with the race. MNR_PROFILE_BOOT=1: at once */
    if (!getenv("MNR_PROFILE_BOOT")) while (!race_began) plat_sleep_ms(50);
    last = plat_tick_ms32();
    for (;;) {
        plat_sleep_ms(1);
        for (long t = 0; t < treg_count && t < 128; t++) {
            HANDLE h = (HANDLE)plat_thread_native(tregs[t].h);
            if (only && !(tregs[t].name && strstr(tregs[t].name, only))) continue;
            if (!h || SuspendThread(h) == (DWORD)-1) continue;
            CONTEXT cx; cx.ContextFlags = unwind ? CONTEXT_FULL : CONTEXT_CONTROL;
            if (GetThreadContext(h, &cx)) {
                uint64_t rip = cx.Rip;
                if ((rip < base || rip >= end) && unwind) {   /* charge the sample to the nearest caller inside mnr.exe */
                    CONTEXT u = cx;
                    for (int depth = 0; depth < 48; depth++) {
                        DWORD64 ib = 0; PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(u.Rip, &ib, NULL);
                        if (fe) { void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, ib, u.Rip, fe, &u, &hd, &est, NULL); }
                        else { u.Rip = *(DWORD64 *)u.Rsp; u.Rsp += 8; }
                        if (!u.Rip) break;
                        if (u.Rip >= base && u.Rip < end) {
                            unsigned k = (unsigned)((u.Rip * 0x9E3779B97F4A7C15ull) >> 48) & (PROF_SLOTS - 1);
                            for (unsigned j = 0; j < 64; j++, k = (k + 1) & (PROF_SLOTS - 1)) {
                                if (cprof[k].rip == u.Rip) { cprof[k].n++; break; }
                                if (!cprof[k].rip) { cprof[k].rip = u.Rip; cprof[k].n = 1; break; }
                            }
                            break;
                        }
                    }
                }
                if (rip < base || rip >= end) {
                    thr_out[t]++;
                    const char *hn = tregs[t].hle; uint32_t lr = tregs[t].hle_lr;
                    if (tregs[t].ctx == &cp_ctx_prof) hn = (const char *)rsx_cp_state;   /* the command processor reports its own state */
                    for (int k = 0; k < 1024; k++) {
                        if (!waitprof[k].n) { waitprof[k].t = t; waitprof[k].hle = hn; waitprof[k].lr = lr; waitprof[k].n = 1; break; }
                        if (waitprof[k].t == t && waitprof[k].hle == hn && waitprof[k].lr == lr) { waitprof[k].n++; break; }
                    }
                } else thr_in[t]++;
                if (rip < base || rip >= end) {   /* outside mnr.exe: count per module (driver, ntdll waits, ...) */
                    HMODULE m = NULL;
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)rip, &m);
                    int k = 0;
                    while (k < 64 && modprof[k].mod && modprof[k].mod != m) k++;
                    if (k < 64) { modprof[k].mod = m; modprof[k].n++; modprof[k].thread_mask |= 1ull << (t & 63); }
                    ResumeThread(h); continue;
                }
                unsigned k = (unsigned)((rip * 0x9E3779B97F4A7C15ull) >> 48) & (PROF_SLOTS - 1);
                for (unsigned j = 0; j < 64; j++, k = (k + 1) & (PROF_SLOTS - 1)) {
                    if (prof[k].rip == rip) { prof[k].n++; break; }
                    if (!prof[k].rip) { prof[k].rip = rip; prof[k].n = 1; break; }
                }
                total++;
            }
            uint32_t glr[40]; int gn = gs && race_began && tregs[t].ctx ? prof_guest_stack(glr, tregs[t].ctx) : 0;
            ResumeThread(h);
            for (int i = 0; i < gn; i++) fprintf(gs, i + 1 < gn ? "%x " : "%x\n", glr[i]);
        }
        if (plat_tick_ms32() - last >= every * 1000) {
            last = plat_tick_ms32();
            char pn[64]; static int keep = -1; if (keep < 0) keep = getenv("MNR_PROFILE_KEEP") != NULL;   /* one file per snapshot */
            if (keep) snprintf(pn, sizeof pn, "mnr_profile_%05lu.txt", (unsigned long)(plat_tick_ms64() / 1000 % 100000)); else strcpy(pn, "mnr_profile.txt");
            FILE *f = fopen(pn, "w");
            if (!f) continue;
            fprintf(f, "# %llu samples; columns: count, address for addr2line (image base 0x140000000)\n", (unsigned long long)total);
            for (int top = 0; top < 1500; top++) {   /* simple selection of the top entries */
                int best = -1;
                for (int k = 0; k < PROF_SLOTS; k++)
                    if (prof[k].rip && !(prof[k].n & 0x80000000u) && (best < 0 || prof[k].n > prof[best].n)) best = k;
                if (best < 0 || !prof[best].n) break;
                fprintf(f, "%u 0x%llx\n", prof[best].n, (unsigned long long)(prof[best].rip - base + 0x140000000ull));
                prof[best].n |= 0x80000000u;   /* mark as printed */
            }
            for (int k = 0; k < PROF_SLOTS; k++) prof[k].n &= 0x7FFFFFFFu;
            for (int top = 0; unwind && top < 200; top++) {   /* "# caller <count> <address>": out-of-exe time by calling site */
                int best = -1;
                for (int k = 0; k < PROF_SLOTS; k++)
                    if (cprof[k].rip && !(cprof[k].n & 0x80000000u) && (best < 0 || cprof[k].n > cprof[best].n)) best = k;
                if (best < 0 || !cprof[best].n) break;
                fprintf(f, "# caller %u 0x%llx\n", cprof[best].n, (unsigned long long)(cprof[best].rip - base + 0x140000000ull));
                cprof[best].n |= 0x80000000u;
            }
            for (int k = 0; k < PROF_SLOTS; k++) cprof[k].n &= 0x7FFFFFFFu;
            for (int k = 0; k < 64 && modprof[k].mod; k++) {
                char nm[PLAT_PATH_MAX] = "?"; GetModuleFileNameA(modprof[k].mod, nm, sizeof nm);
                const char *bn = strrchr(nm, '\\'); bn = bn ? bn + 1 : nm;
                fprintf(f, "# module %s: %u samples, threads", bn, modprof[k].n);
                for (int t = 0; t < 64; t++) if (modprof[k].thread_mask >> t & 1) fprintf(f, " %s", tregs[t].name);
                fprintf(f, "\n");
            }
            for (long t = 0; t < treg_count && t < 128; t++)
                if (thr_in[t] + thr_out[t]) fprintf(f, "# thread %-40s %8u in mnr.exe %8u elsewhere\n", tregs[t].name ? tregs[t].name : "?", thr_in[t], thr_out[t]);
            for (int k = 0; k < 1024 && waitprof[k].n; k++)
                if (waitprof[k].n > 200) fprintf(f, "# wait %-32s %-28s lr 0x%08x %8u\n", tregs[waitprof[k].t].name ? tregs[waitprof[k].t].name : "?",
                                                 waitprof[k].hle ? waitprof[k].hle : "(no HLE call)", waitprof[k].lr, waitprof[k].n);
            if (getenv("MNR_PROFILE_DELTA")) { memset(thr_in, 0, sizeof thr_in); memset(thr_out, 0, sizeof thr_out); memset(waitprof, 0, sizeof waitprof); memset(cprof, 0, sizeof cprof); for (int k = 0; k < 64; k++) modprof[k].n = 0; }
            fclose(f);
        }
    }
    return 0;
}
#elif defined(__linux__)
/* Linux: each registered thread gets a CPU-time timer (1 kHz of its own CPU time, SIGPROF to that thread); the
 * handler records the interrupted pc and its call stack into a ring. Every <seconds> the profiler appends the new
 * samples to mnr_profile.bin (records: u32 thread index, u32 depth, depth x u64 pc) and writes the thread names to
 * mnr_profile_threads.txt and the process maps to mnr_profile_maps.txt; prof_report.py turns them into per-thread flat
 * and inclusive profiles (the exe is not position independent: pcs are its own addresses). */
#include <execinfo.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>
#define PROF_DEPTH 24
typedef struct { uint32_t t, n; uint64_t pc[PROF_DEPTH]; } prof_rec_t;
#define PROF_RING (1 << 19)
static prof_rec_t *prof_ring; static volatile long prof_head; static int prof_on;
static void prof_sig(int sig, siginfo_t *si, void *ucv) {
    (void)sig; (void)si;
    if (!prof_ring || !my_treg) return;
    int e = errno;
    long i = PLAT_ATOMIC_INC(&prof_head) - 1;
    prof_rec_t *r = &prof_ring[i & (PROF_RING - 1)];
    void *bt[PROF_DEPTH + 4]; int n = backtrace(bt, PROF_DEPTH + 4);
#if defined(__aarch64__)
    uint64_t rip = (uint64_t)((ucontext_t *)ucv)->uc_mcontext.pc;
#else
    uint64_t rip = (uint64_t)((ucontext_t *)ucv)->uc_mcontext.gregs[16 /* REG_RIP */];
#endif
    int k = 0; while (k < n && (uint64_t)bt[k] != rip) k++;   /* skip the handler and the signal trampoline */
    if (k == n) { r->pc[0] = rip; r->n = 1; }
    else { int m = 0; for (; k < n && m < PROF_DEPTH; k++) r->pc[m++] = (uint64_t)bt[k]; r->n = (uint32_t)m; }
    r->t = (uint32_t)(my_treg - tregs);
    errno = e;
}
static void prof_thread_start(void) {   /* on the registering thread */
    if (!prof_on) return;
    struct sigevent sev; memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID; sev.sigev_signo = SIGPROF; sev._sigev_un._tid = (int)syscall(SYS_gettid);
    timer_t tm;
    /* MNR_PROFILE_WALL=1: wall-clock ticks instead (waits show up too, at the call that blocked) */
    if (timer_create(getenv("MNR_PROFILE_WALL") ? CLOCK_MONOTONIC : CLOCK_THREAD_CPUTIME_ID, &sev, &tm)) return;
    struct itimerspec its = { { 0, 1000000 }, { 0, 1000000 } };
    timer_settime(tm, 0, &its, NULL);
}
static int profiler_thread(void *p) {
    unsigned every = (unsigned)(uintptr_t)p;
    long done = 0;
    remove("mnr_profile.bin");
    for (;;) {
        plat_sleep_ms(every * 1000);
        long h = prof_head; if (h - done > PROF_RING) done = h - PROF_RING;
        FILE *f = fopen("mnr_profile.bin", "ab");
        if (f) { for (; done < h; done++) { prof_rec_t *r = &prof_ring[done & (PROF_RING - 1)]; fwrite(r, 8 + 8 * r->n, 1, f); } fclose(f); }
        if ((f = fopen("mnr_profile_threads.txt", "w"))) { for (long t = 0; t < treg_count && t < 128; t++) fprintf(f, "%ld %s\n", t, tregs[t].name ? tregs[t].name : "?"); fclose(f); }
        FILE *m = fopen("/proc/self/maps", "r"), *o = fopen("mnr_profile_maps.txt", "w");
        if (m && o) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, m))) fwrite(b, 1, n, o); }
        if (m) fclose(m); if (o) fclose(o);
    }
    return 0;
}
void prof_thread_start_(void) { prof_thread_start(); }
static void profiler_setup(void) {
    prof_ring = calloc(PROF_RING, sizeof *prof_ring);
    void *bt[4]; backtrace(bt, 4);   /* loads libgcc_s outside the signal handler */
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = prof_sig; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    prof_on = 1;
}
#else   /* macOS: no per-thread CPU timers (MNR_PROFILE is a Windows and Linux debugging aid) */
void prof_thread_start_(void) {}
static int profiler_thread(void *p) { (void)p; return 0; }
static void profiler_setup(void) { printf("[profile] MNR_PROFILE: not available on this system\n"); }
#endif
/* MNR_TIMELINE=<s> (debug): <s> seconds after the race began, record 3 s of every blocking call over 50 us on every
 * guest thread (what, caller, how long) and the command processor's waits and flips, then write mnr_timeline.txt:
 * shows which wait each frame's critical path runs through */
typedef struct { int64_t t0, t1; const char *th, *what; uint32_t lr, arg; } tl_ev_t;
#define TL_MAX (1 << 20)
static tl_ev_t *tl_ev; static volatile long tl_n; volatile int tl_state;   /* 1: recording */
static int64_t tl_us50;
void tl_rec(const char *what, int64_t t0, int64_t t1, uint32_t lr, uint32_t arg) {
    if (tl_state != 1 || t1 - t0 < tl_us50) return;
    long i = PLAT_ATOMIC_INC(&tl_n) - 1; if (i >= TL_MAX) return;
    tl_ev[i].t0 = t0; tl_ev[i].t1 = t1; tl_ev[i].th = my_treg && my_treg->name ? my_treg->name : "?"; tl_ev[i].what = what; tl_ev[i].lr = lr; tl_ev[i].arg = arg;
}
void tl_mark(const char *what, uint32_t arg) {   /* an instant (recorded whatever its length; leaves the threshold alone for other threads) */
    if (tl_state != 1) return;
    int64_t t = plat_ticks();
    long i = PLAT_ATOMIC_INC(&tl_n) - 1; if (i >= TL_MAX) return;
    tl_ev[i].t0 = tl_ev[i].t1 = t; tl_ev[i].th = my_treg && my_treg->name ? my_treg->name : "?"; tl_ev[i].what = what; tl_ev[i].lr = 0; tl_ev[i].arg = arg;
}
static int tl_thread(void *p) {
    extern volatile uint64_t autodrive_file_tick;   /* (or from MNR_AUTODRIVE_AFTER's track open: race_began needs the run log) */
    while (!race_began && !autodrive_file_tick) plat_sleep_ms(100);
    plat_sleep_ms((uint32_t)(uintptr_t)p * 1000);
    int64_t f = plat_ticks_freq(), t0; tl_us50 = f / 20000;
    tl_ev = calloc(TL_MAX, sizeof *tl_ev); t0 = plat_ticks(); tl_state = 1;
    { const char *e = strchr(getenv("MNR_TIMELINE"), ','); plat_sleep_ms(e ? (uint32_t)atoi(e + 1) * 1000 : 3000); }   /* MNR_TIMELINE=<s>,<length s> */
    tl_state = 2; plat_sleep_ms(50);
    FILE *o = fopen("mnr_timeline.txt", "w"); if (!o) return 0;
    long n = tl_n < TL_MAX ? tl_n : TL_MAX;
    for (long i = 0; i < n; i++) { tl_ev_t *e = &tl_ev[i];
        fprintf(o, "%.0f %.0f %s|%s|0x%08x|0x%x\n", (e->t0 - t0) * 1e6 / f, (e->t1 - t0) * 1e6 / f, e->th, e->what, e->lr, e->arg); }
    fclose(o); printf("[timeline] %ld events written to mnr_timeline.txt\n", n);
    return 0;
}
/* MNR_SPU_SAMPLE=<s> (debug): once the race began, sample the SPURS job chain thread's host instruction pointer
 * every ms for <s> seconds and write mnr_samples.txt (mnr.exe offset, count; llvm-addr2line -i -e mnr.exe
 * 0x140000000+offset names the spu_p_*.c line, one line per SPU instruction) */
#ifdef _WIN32   /* TODO(linux): Windows-only debug sampler (SuspendThread/GetThreadContext) */
static int spu_sample_thread(void *p) {
    while (!race_began) plat_sleep_ms(100);
    HANDLE h = NULL;
    for (long t = 0; t < treg_count && t < 128; t++) if (tregs[t].name && !strcmp(tregs[t].name, "SPURS job chain")) h = (HANDLE)plat_thread_native(tregs[t].h);
    if (!h) return 0;
    enum { N = 1 << 16 }; static uint64_t key[N]; static uint32_t cnt[N];
    uint64_t base = (uint64_t)GetModuleHandleA(NULL); long total = 0;
    timeBeginPeriod(1);
    for (DWORD end = plat_tick_ms32() + (DWORD)(uintptr_t)p * 1000; plat_tick_ms32() < end; plat_sleep_ms(1)) {
        if (SuspendThread(h) == (DWORD)-1) break;
        CONTEXT cx; cx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(h, &cx)) {
            uint64_t r = cx.Rip - base; uint32_t i = (uint32_t)(r * 0x9E3779B97F4A7C15ull >> 48);
            while (key[i] && key[i] != r + 1) i = (i + 1) & (N - 1);
            key[i] = r + 1; cnt[i]++; total++;
        }
        ResumeThread(h);
    }
    timeEndPeriod(1);
    FILE *o = fopen("mnr_samples.txt", "w"); if (!o) return 0;
    for (int i = 0; i < N; i++) if (key[i]) fprintf(o, "0x%llx %u\n", (unsigned long long)(key[i] - 1), cnt[i]);
    fclose(o); printf("[sample] %ld samples of the SPURS job chain written to mnr_samples.txt\n", total);
    return 0;
}
#else
static int spu_sample_thread(void *p) { (void)p; return 0; }
#endif
static void gcm_cp_report(void);
/* every guest thread's state: where it is, the import/syscall it waits in, its recent calls. F9 in the game
 * window writes this to <MNR>/logs/dump_<time>.txt (for hangs: press it while stuck) */
static volatile long gcm_flips;   /* (defined with the GCM state below) */
void mnr_dump_threads(FILE *o) {
    fprintf(o, "===== %ld guest threads, flip %ld =====\n", treg_count, (long)gcm_flips);
    fprintf(o, "-- RSX command processor: %s, get 0x%x put 0x%x\n", rsx_cp_state, ld_u32(0x0E010000u + 4), ld_u32(0x0E010000u));   /* GCM_CONTROL */
    for (long t = 0; t < treg_count && t < 128; t++) {
        treg_t *r = &tregs[t]; ctx_t *x = r->ctx;
        fprintf(o, "-- thread 0x%08llx '%s' lr=%08llx r3=%08llx in %s (from 0x%08x)\n   recent:", (unsigned long long)x->thread_id,
                r->name, (unsigned long long)x->lr, (unsigned long long)x->r[3], r->hle ? r->hle : "(game code)", r->hle_lr);
        unsigned pos = *r->pos;
        for (unsigned i = 16; i < 32; i++) { uint64_t e = r->ring[(pos + i) & 31]; fprintf(o, " %08x<-%08x", (uint32_t)(e >> 32), (uint32_t)e); }
        fprintf(o, "\n");
    }
    fflush(o);
}
/* Short form of the dump for the log (the audio thread calls it when the game's audio runs late): what each
 * guest thread is in right now. Read without stopping the threads, so a line can be a moment out of date. */
void mnr_print_thread_states(FILE *o) {
    for (long t = 0; t < treg_count && t < 128; t++) {
        treg_t *r = &tregs[t]; const char *h = r->hle;
        if (h) fprintf(o, "    %s: in %s (from 0x%08x)\n", r->name ? r->name : "?", h, r->hle_lr);
        else fprintf(o, "    %s: running (lr 0x%08llx)\n", r->name ? r->name : "?", (unsigned long long)r->ctx->lr);
    }
}
static int dump_to_file(void *p) {
    (void)p;
    char dir[PLAT_PATH_MAX], path[PLAT_PATH_MAX]; plat_datetime_t st; plat_local_time(&st);
    snprintf(dir, sizeof dir, "%s" PSEP "logs", mnr_root); plat_mkdir(dir);
    snprintf(path, sizeof path, "%s" PSEP "dump_%04d%02d%02d_%02d%02d%02d.txt", dir, st.year, st.month, st.day, st.hour, st.minute, st.second);
    FILE *f = fopen(path, "w");
    if (f) {
        mnr_dump_threads(f);
        log_state(f);
        /* the host call stack of every guest thread (where a thread blocked inside Windows: module+offset; for
         * mnr.exe, llvm-addr2line -f -e mnr.exe <0x140000000 + offset>) */
#ifdef _WIN32   /* TODO(linux): native thread stacks (SuspendThread/GetThreadContext/RtlVirtualUnwind) are Windows-only */
        fprintf(f, "\n===== native stacks =====\n");
        for (long t = 0; t < treg_count && t < 128; t++) {
            HANDLE h = (HANDLE)plat_thread_native(tregs[t].h);
            if (!h || GetThreadId(h) == GetCurrentThreadId() || SuspendThread(h) == (DWORD)-1) continue;
            CONTEXT cx; cx.ContextFlags = CONTEXT_FULL;
            fprintf(f, "-- %s:", tregs[t].name ? tregs[t].name : "?");
            if (GetThreadContext(h, &cx)) {
                for (int d = 0; d < 24 && cx.Rip; d++) {
                    HMODULE m = NULL; char mn[PLAT_PATH_MAX] = "?";
                    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)cx.Rip, &m) && m) {
                        GetModuleFileNameA(m, mn, sizeof mn); const char *b = strrchr(mn, '\\'); if (b) memmove(mn, b + 1, strlen(b));
                    }
                    fprintf(f, " %s+0x%llx", mn, (unsigned long long)(cx.Rip - (DWORD64)m));
                    DWORD64 ib = 0; PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(cx.Rip, &ib, NULL);
                    if (fe) { void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, ib, cx.Rip, fe, &cx, &hd, &est, NULL); }
                    else { cx.Rip = *(DWORD64 *)cx.Rsp; cx.Rsp += 8; }
                }
            }
            fprintf(f, "\n");
            ResumeThread(h);
        }
#endif
        fclose(f); printf("[dump] thread states written to %s\n", path);
    }
    return 0;
}
void mnr_request_dump(void) { plat_thread_create(NULL, dump_to_file, NULL, 0, 0); }
#ifdef _WIN32
static int f9_thread(void *p) {   /* F9 with the console in front (another process's window, so polled) */
    (void)p; HWND con = GetConsoleWindow(); int was = 0;
    for (;;) {
        plat_sleep_ms(50);
        HWND fg = GetForegroundWindow();
        int down = con && fg == con && (GetAsyncKeyState(VK_F9) & 0x8000);   /* the game window handles F9 itself (present.c) */
        if (down && !was) mnr_request_dump();
        was = down;
        static int tick; if (++tick % 20 == 0) { fflush(stdout); fflush(stderr); }   /* a killed run keeps its log */
    }
    return 0;
}
#else
/* TODO(linux): SDL backend (step 3.x): the F9 key. Until then (and for runs without a window), MNR_DUMP_ON_SIGUSR1=1: `kill -USR1 <pid>`
 * writes the same thread dump (logs/dump_<time>.txt). The signal handler only sets a flag; this thread, which ticks anyway
 * on Windows (it also flushes the log there), writes the file, since the dump is not signal-safe. */
static volatile sig_atomic_t dump_signalled;
static void dump_on_signal(int sig) { (void)sig; dump_signalled = 1; }
static int f9_thread(void *p) {
    (void)p;
    const char *e = getenv("MNR_DUMP_ON_SIGUSR1");
    if (!e || !*e || *e == '0') return 0;
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = dump_on_signal; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_RESTART;
    if (sigaction(SIGUSR1, &sa, NULL) != 0) return 0;
    printf("[dump] kill -USR1 %lu writes the thread dump to logs/\n", plat_process_id());
    for (;;) {
        plat_sleep_ms(50);
        if (dump_signalled) { dump_signalled = 0; dump_to_file(NULL); fflush(stdout); }
    }
    return 0;
}
#endif
static int watchdog_thread(void *p) {   /* MNR_DUMP_AFTER=<s>, optionally MNR_DUMP_REPEAT=<s> */
    unsigned after = (unsigned)(uintptr_t)p, rep = getenv("MNR_DUMP_REPEAT") ? (unsigned)atoi(getenv("MNR_DUMP_REPEAT")) : 0;
    plat_sleep_ms(after * 1000);
    for (;;) {
        fprintf(stderr, "\n===== watchdog: %ld guest threads after %u s =====\n", treg_count, after);
        gcm_cp_report();
        for (long t = 0; t < treg_count && t < 128; t++) {
            treg_t *r = &tregs[t];
            ctx_t *x = r->ctx;
            fprintf(stderr, "-- thread 0x%08llx '%s' lr=%08llx r1=%08llx r3=%08llx\n   recent:", (unsigned long long)x->thread_id,
                    r->name, (unsigned long long)x->lr, (unsigned long long)x->r[1], (unsigned long long)x->r[3]);
            unsigned pos = *r->pos;
            for (unsigned i = 24; i < 32; i++) {
                uint64_t e = r->ring[(pos + i) & 31];
                fprintf(stderr, " %08x<-%08x", (uint32_t)(e >> 32), (uint32_t)e);
            }
            fprintf(stderr, "\n   r23-r31:");
            for (int i = 23; i < 32; i++) fprintf(stderr, " %llx", (unsigned long long)x->r[i]);
            fprintf(stderr, "  f27 %g f31 %g\n", x->f[27].d, x->f[31].d);
        }
        fflush(stderr);
        if (!rep) break;
        plat_sleep_ms(rep * 1000); after += rep;
    }
    return 0;
}

static int ppu_thread_main(void *p) {
    pthr_t *t = p;
    crash_ctx = &t->ctx;
    thread_register(&t->ctx, t->name);
    dispatch(&t->ctx, t->entry, 0);
    return 0;
}

static uint32_t ppu_thread_spawn(uint32_t opd, uint64_t arg, uint32_t stack, const char *name) {
    pthr_t *t = calloc(1, sizeof *t);
    uint32_t sp = gmalloc(stack + 0x100);
    t->entry = ld_u32(opd);
    t->ctx.r[1] = (sp + stack - 0x70) & ~15u;
    t->ctx.r[2] = ld_u32(opd + 4);
    t->ctx.r[3] = arg;
    uint32_t tls = gmalloc(0x8000 + tls_memsz);
    memcpy(gp(tls), gp(tls_va), tls_filesz);
    memset(gp(tls + tls_filesz), 0, tls_memsz - tls_filesz);
    t->ctx.r[13] = tls + 0x7030;
    uint32_t id = kobj_new(t, 0x01000000);
    t->ctx.thread_id = id;
    snprintf(t->name, sizeof t->name, "%s", name);
    printf("[thread] create 0x%08x '%s' entry 0x%08x stack 0x%x\n", id, name, t->entry, stack);
    return plat_thread_create(&t->h, ppu_thread_main, t, 64 << 20, PLAT_THREAD_STACK_RESERVE) ? id : 0;
}
static void sys_ppu_thread_create(ctx_t *c) {   /* (u64 *id, opd entry, u64 arg, prio, stacksize, flags, name) */
    uint32_t opd = ARG32(1), stack = ARG32(4) ? ARG32(4) : 0x10000;
    const char *name = ARG32(6) ? (const char *)gp(ARG32(6)) : "";
    uint32_t id = ppu_thread_spawn(opd, ARG(2), stack, name);
    st_u64(ARG32(0), id);
    /* qTasks that would run on up to five SPUs share one PPU worker here; tasks that wait on each other
     * (or long data-parallel batches) need more. MNR_QTASK_WORKERS workers run the same loop: 4, or 3 on a
     * processor with up to 4 threads (held to 2 cores, a race ran 60.0 fps with 4, 61.6 with 3, with fewer dips). */
    if (!strcmp(name, "qTaskManager_WorkerThread")) {
        const char *e = getenv("MNR_QTASK_WORKERS");   /* (8 measured the same as 4 in races at the 60 fps cap) */
        int n = e ? atoi(e) : plat_cpu_count() <= 4 ? 3 : 4;
        for (int i = 1; i < n && i < 16; i++) {
            char nm[32]; snprintf(nm, sizeof nm, "qTaskManager_Worker+%d", i);
            ppu_thread_spawn(opd, ARG(2), stack, nm);
        }
    }
    RET(id ? 0 : CELL_EAGAIN);
}
static void ppu_thread_exit(ctx_t *c) {   /* syscall 41 and sysPrxForUser::sys_ppu_thread_exit */
    if (c->thread_id == 0) { printf("main thread exit(0x%llx)\n", (unsigned long long)ARG(0)); fflush(stdout); exit(0); }
    ((pthr_t *)kobj_get((uint32_t)c->thread_id))->exit_value = ARG(0);
    printf("[thread] exit 0x%08llx\n", (unsigned long long)c->thread_id);
    plat_thread_exit();
}
static void sys_ppu_thread_get_id_r(ctx_t *c) { st_u64(ARG32(0), c->thread_id ? c->thread_id : 0x01000500); RET(0); }

static void sys_lwmutex_lock(ctx_t *c) { plat_mutex_lock(lwmutex_cs(ARG32(0))); RET(0); }
static void sys_lwmutex_unlock(ctx_t *c) { plat_mutex_unlock(lwmutex_cs(ARG32(0))); RET(0); }
static void sys_lwmutex_trylock(ctx_t *c) { RET(plat_mutex_trylock(lwmutex_cs(ARG32(0))) ? 0 : CELL_EBUSY); }
static void sys_lwcond_create(ctx_t *c) {   /* (lwcond *, lwmutex *, attr *) */
    hlwcond_t *cv = aobj_get(ARG32(0), sizeof(hlwcond_t));
    plat_cond_init(&cv->cv);
    cv->lwmutex = ARG32(1);
    st_u32(ARG32(0), ARG32(1));   /* sys_lwcond_t: lwmutex pointer first */
    RET(0);
}
static void sys_lwcond_wait(ctx_t *c) {   /* (lwcond *, timeout usec) */
    hlwcond_t *cv = aobj_get(ARG32(0), sizeof(hlwcond_t));
    uint32_t mtx = cv->lwmutex ? cv->lwmutex : ld_u32(ARG32(0));
    int ok = plat_cond_wait(&cv->cv, lwmutex_cs(mtx), wait_ms(ARG(1)));
    RET(ok ? 0 : CELL_ETIMEDOUT);
}
static void sys_lwcond_signal(ctx_t *c) { plat_cond_signal(&((hlwcond_t *)aobj_get(ARG32(0), sizeof(hlwcond_t)))->cv); RET(0); }
static void sys_lwcond_signal_all(ctx_t *c) { plat_cond_broadcast(&((hlwcond_t *)aobj_get(ARG32(0), sizeof(hlwcond_t)))->cv); RET(0); }

/* kernel mutex / cond / semaphore objects (syscalls) */
typedef struct { plat_mutex_t cs; } kmutex_t;
typedef struct { plat_cond_t cv; kmutex_t *m; } kcond_t;
static void ksys_mutex_create(ctx_t *c) { kmutex_t *m = calloc(1, sizeof *m); plat_mutex_init(&m->cs); st_u32(ARG32(0), kobj_new(m, 0x85000000)); RET(0); }
/* sys_mutex_lock(id, timeout in us, 0 = wait for ever). Only the Bink player passes a timeout: its sound thread and its
 * file thread lock a mutex the main thread keeps, and the timeout is their clock (5 ms for the sound). Without it both
 * slept for ever and the sound was only fed once per pass of the main loop: more than 25 ms apart and Bink restarted it
 * (movies at half speed with holes in the sound at 30 passes a second, dropouts at 60 on a slow machine). */
static void ksys_mutex_lock(ctx_t *c) {
    kmutex_t *m = kobj_get(ARG32(0)); if (!m) { RET(CELL_ESRCH); return; }
    uint64_t us = ARG(1);
    if (!us) { plat_mutex_lock(&m->cs); RET(0); return; }
    int64_t f = plat_ticks_freq(), t0 = plat_ticks();
    while (!plat_mutex_trylock(&m->cs)) {
        uint64_t gone = (uint64_t)((double)(plat_ticks() - t0) * 1e6 / (double)f);
        if (gone >= us) { RET(CELL_ETIMEDOUT); return; }
        plat_sleep_us(us - gone > 1000 ? 1000 : (uint32_t)(us - gone));
    }
    RET(0);
}
static void ksys_mutex_trylock(ctx_t *c) { kmutex_t *m = kobj_get(ARG32(0)); RET(m && plat_mutex_trylock(&m->cs) ? 0 : CELL_EBUSY); }
static void ksys_mutex_unlock(ctx_t *c) { kmutex_t *m = kobj_get(ARG32(0)); if (m) plat_mutex_unlock(&m->cs); RET(0); }
static void ksys_cond_create(ctx_t *c) {   /* (*cond_id, mutex_id, attr) */
    kcond_t *k = calloc(1, sizeof *k); plat_cond_init(&k->cv); k->m = kobj_get(ARG32(1));
    st_u32(ARG32(0), kobj_new(k, 0x86000000)); RET(0);
}
static void ksys_cond_wait(ctx_t *c) {
    kcond_t *k = kobj_get(ARG32(0));
    if (!k || !k->m) { RET(CELL_ESRCH); return; }
    RET(plat_cond_wait(&k->cv, &k->m->cs, wait_ms(ARG(1))) ? 0 : CELL_ETIMEDOUT);
}
/* MNR_SYNC_SPIN=<us> (default 0: off; 30 measured no faster, with more long frames): before a blocking wait on an event flag, semaphore or event queue sleeps,
 * spin that long re-checking the condition. Waits for the job workers are often shorter than the sleep and
 * wake-up through the OS, which delayed the main thread on every one. */
static int64_t sync_spin_ticks(void) {
    static int64_t t = -1;
    if (t < 0) { const char *e = getenv("MNR_SYNC_SPIN"); long us = e ? atol(e) : 0; t = us > 0 ? us * plat_ticks_freq() / 1000000 : 0; }
    return t;
}
#define SYNC_SPIN_UNTIL(cond) do { int64_t lim_ = sync_spin_ticks(); if (lim_ && !(cond)) { int64_t t0_ = plat_ticks(); \
    do { for (int k_ = 0; k_ < 32; k_++) PLAT_PAUSE(); } while (!(cond) && plat_ticks() - t0_ < lim_); } } while (0)
typedef struct { plat_sema_t *h; } ksema_t;
static void ksys_sema_create(ctx_t *c) {   /* (*sem_id, attr, initial, max) */
    ksema_t *s = calloc(1, sizeof *s);
    s->h = plat_sema_create(ARG32(2), ARG32(3));
    st_u32(ARG32(0), kobj_new(s, 0x96000000)); RET(0);
}
static void ksys_sema_wait(ctx_t *c) {
    ksema_t *s = kobj_get(ARG32(0));
    if (!s) { RET(CELL_ESRCH); return; }
    if (sync_spin_ticks()) { int got = 0; SYNC_SPIN_UNTIL((got = plat_sema_wait(s->h, 0))); if (got) { RET(0); return; } }
    RET(plat_sema_wait(s->h, wait_ms(ARG(1))) ? 0 : CELL_ETIMEDOUT);
}

/* ------------------------------------------------------------------ video out */
static void video_out_get_state(ctx_t *c) {   /* (videoOut, deviceIndex, CellVideoOutState *) */
    uint32_t s = ARG32(2);
    mem_zero(s, 16);
    st_u8(s + 0, 0);          /* state: ENABLED */
    st_u8(s + 1, 1);          /* colorSpace: RGB */
    st_u8(s + 8, 2);          /* displayMode.resolutionId: 720p */
    st_u8(s + 9, 1);          /* scanMode: progressive */
    st_u8(s + 11, 2);         /* aspect: 16:9 */
    st_u16(s + 14, 0x04);     /* refreshRates: 59.94 Hz */
    RET(0);
}
static void video_out_get_resolution(ctx_t *c) {   /* (resolutionId, CellVideoOutResolution *) */
    static const uint16_t res[][2] = {{0, 0}, {1920, 1080}, {1280, 720}, {0, 0}, {720, 480}, {720, 576}};
    uint32_t id = ARG32(0) < 6 ? ARG32(0) : 2;
    st_u16(ARG32(1), res[id][0] ? res[id][0] : 1280);
    st_u16(ARG32(1) + 2, res[id][1] ? res[id][1] : 720);
    RET(0);
}
static void video_out_one(ctx_t *c) { RET(1); }

/* ------------------------------------------------------------------ GCM (RSX) - null backend
 * Enough of libgcm for the game to run without a GPU: command-buffer context with a wrap
 * callback, control register (put/get/ref), labels, reports, IO mapping, and a command
 * processor thread that follows jumps/calls and executes semaphore/reference methods (the
 * parts the CPU side waits on). Draw commands are skipped; flips are counted. */
#define RSX_LOCAL      RSX_LOCAL_BASE   /* RSX local memory (sizes in rsx.h) */
#define RSX_LOCAL_SIZE (505u << 20)   /* what the game may use */
#define GCM_LABELS     0x0E000000u   /* 256 labels x 16 bytes */
#define GCM_CONTROL    0x0E010000u   /* CellGcmControl {put, get, ref} */
#define GCM_CONTEXT    0x0E010100u   /* CellGcmContextData {begin, end, current, callback} */
#define GCM_REPORTS    (RSX_LOCAL + RSX_REPORTS_OFF)   /* above what the game may allocate: inside it (0x0F800000 once), the occlusion reports overwrote textures */
static uint32_t gcm_io_base, gcm_io_size, gcm_io_map[4096];   /* io offset (1 MB pages) -> ea */
static uint16_t gcm_ea_io[4096];   /* reverse: ea >> 20 -> 1 + the io page whose mapping starts in that megabyte, 0 = none,
                                    * 0xFFFF = more than one (rebuilt by gcm_map) */
static int gcm_ea_to_io_fast(uint32_t ea, uint32_t *io) {   /* the game converts addresses thousands of times a frame */
    /* the same answer as the scan below: the lowest io page that maps ea (memory mapped twice has two offsets). A
     * mapping that covers ea starts in ea's megabyte or the one before, and each of those has at most one start
     * (gcm_ea_io), so the two hints decide it; a megabyte where two mappings start takes the scan. */
    uint32_t best = 0xFFFFFFFF; int multi = 0;
    for (int d = 0; d < 2; d++) {
        uint32_t k = (ea >> 20) - (uint32_t)d;
        if (k >= 4096 || !gcm_ea_io[k]) continue;
        if (gcm_ea_io[k] == 0xFFFF) { multi = 1; break; }
        uint32_t i = gcm_ea_io[k] - 1u, e = gcm_io_map[i];
        if (e && ea - e < 0x100000 && i < best) best = i;
    }
    if (!multi && best != 0xFFFFFFFF) { *io = (best << 20) + (ea - gcm_io_map[best]); return 1; }
    for (uint32_t i = 0; i < 4096; i++)
        if (gcm_io_map[i] && ea - gcm_io_map[i] < 0x100000) { *io = (i << 20) + (ea - gcm_io_map[i]); return 1; }
    return 0;
}
static uint32_t gcm_cb_opd;
static volatile long gcm_flips;

static uint32_t gcm_io_to_ea(uint32_t off) {
    uint32_t ea = gcm_io_map[(off >> 20) & 4095];
    return ea ? ea + (off & 0xFFFFF) : 0;
}
static void gcm_map(uint32_t ea, uint32_t io, uint32_t size) {
    for (uint32_t o = 0; o < size; o += 0x100000) gcm_io_map[((io + o) >> 20) & 4095] = ea + o;
    memset(gcm_ea_io, 0, sizeof gcm_ea_io);   /* rebuilt whole (a few times per boot): a replaced mapping leaves no stale hint */
    for (uint32_t i = 0; i < 4096; i++) if (gcm_io_map[i]) {   /* (the same start twice: the lower page, found first, covers the same) */
        uint16_t *h = &gcm_ea_io[gcm_io_map[i] >> 20];
        if (!*h) *h = (uint16_t)(i + 1); else if (*h != 0xFFFF && gcm_io_map[*h - 1u] != gcm_io_map[i]) *h = 0xFFFF;
    }
}

static uint32_t gcm_ea_to_io(uint32_t ea) { uint32_t io; return gcm_ea_to_io_fast(ea, &io) ? io : 0xFFFFFFFF; }
static int gcm_ea_to_io_checked(uint32_t ea, uint32_t *io) {   /* MNR_IO_VERIFY=1: each answer against the plain scan */
    static int v = -1; if (v < 0) v = getenv("MNR_IO_VERIFY") != NULL;
    int r = gcm_ea_to_io_fast(ea, io);
    if (v) {
        uint32_t want = 0xFFFFFFFF; static volatile long n, bad;
        for (uint32_t i = 0; i < 4096; i++) if (gcm_io_map[i] && ea - gcm_io_map[i] < 0x100000) { want = (i << 20) + (ea - gcm_io_map[i]); break; }
        if ((r ? *io : 0xFFFFFFFF) != want && PLAT_ATOMIC_INC(&bad) <= 10) printf("[gcm] io lookup 0x%08x: 0x%08x, the scan says 0x%08x\n", ea, r ? *io : 0xFFFFFFFF, want);
        if (PLAT_ATOMIC_INC(&n) % 1000000 == 0) printf("[gcm] io lookups checked: %ld, mismatches %ld\n", (long)n, (long)bad);
    }
    return r;
}
/* The last millisecond before a pacing deadline (frame lock, flip cap, vblank): sleep most of it when this OS's short
 * sleeps are precise (measured once: Linux hrtimers wake ~60 us late), yielding only the final 200 us; otherwise yield
 * as before. Yielding through the whole millisecond cost the command processor ~10% of a core per 60 fps. */
void host_pace_step(int64_t left, int64_t f) {
    static int precise = -1;
    if (precise < 0) { int64_t a = plat_ticks(); for (int i = 0; i < 5; i++) plat_sleep_us(50); precise = (plat_ticks() - a) * 1000000 / f < 5 * 150; }
    int64_t us = left * 1000000 / f;
    if (precise && us > 250) plat_sleep_us((uint32_t)(us - 200)); else plat_yield();
}
volatile int gcm_frame_ticked;   /* the game's frame lock (label 68) was paced here since the last flip */
static volatile int64_t gcm_wrap_qpc; static volatile long gcm_wraps;   /* time the CPU waited in ring wraps */
#define GCM_SEG 0x40000u
static void gcm_callback(ctx_t *c) {   /* context full: (context*, count) -> jump back to the start, like libgcm */
    uint32_t ctx = ARG32(0), begin = ld_u32(ctx), cur = ld_u32(ctx + 8);
    { static int n; static int on = -1; if (on < 0) on = getenv("MNR_GCM_CALLLOG") != NULL; if (on && n++ < 400) printf("[gcmwrap] flip %ld ctx 0x%x begin 0x%x end 0x%x cur 0x%x need %u\n", (long)rsx_flips, ctx, begin, ld_u32(ctx + 4), cur, ARG32(1)); }
    uint32_t begin_io = gcm_ea_to_io(begin), cur_io = gcm_ea_to_io(cur);
    int64_t w0 = plat_ticks();
    /* The main context's ring (2 MB) is used in 256 KB segments, as RPCS3 does: at each segment's end the commands
     * so far are flushed (put = the jump into the next segment) and the CPU waits only until the processor has left
     * the segment it is about to fill. Waiting for the whole ring to drain at every wrap made the CPU and the GPU
     * take turns once per busy frame. MNR_GCM_WHOLE_RING=1: the old behaviour (A/B tests). */
    static int whole = -1; if (whole < 0) whole = getenv("MNR_GCM_WHOLE_RING") != NULL;
    static uint32_t ring_b, ring_e;
    if (ctx == GCM_CONTEXT && !whole && cur_io != 0xFFFFFFFF) {
        if (!ring_b) { ring_b = begin; ring_e = ld_u32(ctx + 4); }
        uint32_t next = ring_b + ((cur - ring_b) / GCM_SEG + 1) * GCM_SEG;
        if (next + 0x10000 > ring_e) next = ring_b;   /* (a sliver left at the ring's end: wrap now) */
        uint32_t end = next + GCM_SEG - 4; if (end > ring_e) end = ring_e;
        uint32_t next_io = gcm_ea_to_io(next);
        st_u32(cur, next_io | 1);                        /* JUMP next segment */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        st_u32(GCM_CONTROL, cur_io); rsx_cp_wake();      /* flush up to the jump (taken once the game flushes past it) */
        for (int i = 0; i < 20000; i++) {                /* the processor must be out of the segment to be overwritten */
            uint32_t g = ld_u32(GCM_CONTROL + 4);
            if (g - next_io >= GCM_SEG) break;
            if (i < 200) plat_yield(); else plat_sleep_ms(1);
        }
        { int64_t w1 = plat_ticks(); gcm_wrap_qpc += w1 - w0; gcm_wraps++; }
        st_u32(ctx + 4, end); st_u32(ctx + 8, next);
        RET(0);
        return;
    }
    if (begin_io != 0xFFFFFFFF) {
        st_u32(cur, begin_io | 1);                       /* JUMP begin */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        /* First let the processor reach the jump: put = the jump's own offset. Setting put = begin straight away
         * lost a whole ring of commands when a frame wrapped twice: the processor, still parked at begin from the
         * first wrap, saw get == put and skipped everything written since (frames over 2 MB of commands went
         * black, with most of their draws and state missing). */
        if (cur_io != 0xFFFFFFFF && ld_u32(GCM_CONTROL + 4) != cur_io) {
            st_u32(GCM_CONTROL, cur_io); rsx_cp_wake();
            for (int i = 0; i < 20000 && ld_u32(GCM_CONTROL + 4) != cur_io; i++) { if (i < 200) plat_yield(); else plat_sleep_ms(1); }
        }
        st_u32(GCM_CONTROL, begin_io); rsx_cp_wake();    /* put = begin: the processor follows the jump */
        for (int i = 0; i < 5000 && ld_u32(GCM_CONTROL + 4) != begin_io; i++) { if (i < 200) plat_yield(); else plat_sleep_ms(1); }   /* drained */
    }
    { int64_t w1 = plat_ticks(); gcm_wrap_qpc += w1 - w0; gcm_wraps++; }   /* ([perf] lines) */
    st_u32(ctx + 8, begin);                              /* current = begin */
    RET(0);
}

volatile long fs_movies_open;   /* Bink movie files open */
volatile uint64_t nis_hold_until;
volatile uint64_t autodrive_file_tick;   /* MNR_AUTODRIVE_AFTER=<file>:<s>: when that file was opened (0: not yet) */   /* MNR_AUTOPRESS_NOSKIP: no automatic presses until this tick (an in-engine cutscene began) */
volatile int64_t fs_movie_read_qpc;   /* last read from one: a movie plays while it keeps streaming */
static volatile long lbl_acq, lbl_wait, lbl_rel, lbl_rel_1337;   /* MNR_LABEL_STATS: label 68 traffic per second */
static void label_stats(void) {
    static int on = -1; if (on < 0) on = getenv("MNR_LABEL_STATS") != NULL;
    if (!on) return;
    static int64_t t0; int64_t f = plat_ticks_freq(); if (!t0) t0 = plat_ticks();
    int64_t t = plat_ticks();
    if (t - t0 >= f) {
        printf("[label68] per s: %ld acquires (%ld waited), %ld releases (%ld of 0x1337), flips %ld\n", lbl_acq, lbl_wait, lbl_rel, lbl_rel_1337, (long)gcm_flips);
        lbl_acq = lbl_wait = lbl_rel = lbl_rel_1337 = 0; t0 = t;
    }
}
static void gcm_method(uint32_t m, uint32_t arg, uint32_t *sem_off) {
    label_stats();
    switch (m) {
    case 0x0050: st_u32(GCM_CONTROL + 8, arg); plat_wake32_all(gp(GCM_CONTROL + 8)); break;   /* NV406E_SET_REFERENCE (cellGcmFinish may sleep on it) */
    case 0x0064: case 0x1d6c: *sem_off = arg; break;                      /* SEMAPHORE_OFFSET */
    case 0x0068: {                                                        /* SEMAPHORE_ACQUIRE: wait until the label holds arg */
        if (*sem_off == 0x440) { lbl_acq++; if (ld_u32(GCM_LABELS + *sem_off) != arg) lbl_wait++; }
        { static int off = -1; if (off < 0) off = getenv("MNR_NO_SEM_ACQUIRE") != NULL; if (off) break; }   /* A/B testing */
        /* While a Bink movie plays, its flips go ahead (30 frames a second shown by a 60 Hz loop: a pass that comes
         * a little late then costs no movie frame). The game's own rendering stays locked at 30. */
        {   static int keep = -1; if (keep < 0) keep = getenv("MNR_MOVIE_WAIT") != NULL;
            int64_t q = plat_ticks(), qf = plat_ticks_freq();
            if (!keep && fs_movies_open > 0 && (q - fs_movie_read_qpc) < 2 * qf) { st_u32(GCM_LABELS + *sem_off, arg); break; }   /* read in the last 2 s (Bink reads in bursts) */
        }
        { static int n; if (*sem_off != 0x10 && n++ < 12) printf("[gcm] semaphore acquire (flip %ld): label 0x%x = 0x%x (now 0x%x)\n", (long)rsx_flips, *sem_off, arg, ld_u32(GCM_LABELS + *sem_off)); }
        /* The game's flips wait on label 68 = 0x1337, which its vblank handler writes on every second vblank:
         * that is the console's 30 fps lock for gameplay (videos and loading flip without it). Bounded so a
         * label nobody writes can't hang the command processor. */
        int64_t f = plat_ticks_freq(), t0 = plat_ticks(), t;
        static int handlers = -1; if (handlers < 0) handlers = getenv("MNR_VBLANK_HANDLER") != NULL;
        if (!handlers && ld_u32(GCM_LABELS + *sem_off) != arg) {
            /* without the game's vblank handler, the label it would set on every second vblank is set here, on a
             * 30 Hz grid: the flip waits for the next tick, then goes ahead (videos and loading never wait) */
            /* MNR_FPS_CAP (the launcher's frame-rate setting) sets the grid instead: the game measures its frame
             * time, so at 60 it runs at normal speed with twice the frames (like its handler writing every vblank) */
            /* MNR_FPS_CAP=0: unlocked, no tick at all (frames go as fast as they are made) */
            static int64_t fps = -1; if (fps < 0) { const char *e = getenv("MNR_FPS_CAP"); fps = e && atoi(e) > 0 ? atoi(e) : e && *e == '0' ? 0 : 30; }
            static int64_t next; int64_t tick = fps ? f / fps : 0;
            if (!next || t0 - next > tick) next = t0;
            for (; fps;) {
                t = plat_ticks(); if (t >= next) break;
                RSX_LAZY_SERVICE();
                rsx_cp_state = "semaphore acquire (30 Hz tick)";
                if ((next - t) * 1000 / f > 1) plat_sleep_ms(1); else host_pace_step(next - t, f);
            }
            next += tick; gcm_frame_ticked = 1;   /* (rsx.c wait_vblank: this frame is paced already) */
            st_u32(GCM_LABELS + *sem_off, arg);
        }
        while (ld_u32(GCM_LABELS + *sem_off) != arg) {
            RSX_LAZY_SERVICE();
            t = plat_ticks();
            if ((t - t0) * 1000 / f > 200) {
                static int warned; if (warned++ < 5) printf("[gcm] semaphore acquire timed out: label 0x%x = 0x%x, waiting for 0x%x\n", *sem_off, ld_u32(GCM_LABELS + *sem_off), arg);
                break;
            }
            rsx_cp_state = "semaphore acquire";
            plat_yield();
        }
        break;
    }
    case 0x006c: case 0x1d74: if (*sem_off == 0x440) { lbl_rel++; if (arg == 0x1337) lbl_rel_1337++; } st_u32(GCM_LABELS + *sem_off, arg);  /* SEMAPHORE_RELEASE */
        plat_wake32_all(gp(GCM_LABELS + *sem_off)); break;   /* a thread may sleep on the label (sys_timer_usleep below) */
    case 0x1d70:                                                          /* BACK_END_WRITE_SEMAPHORE_RELEASE */
        st_u32(GCM_LABELS + *sem_off, (arg & 0xff00ff00) | ((arg & 0xff) << 16) | ((arg >> 16) & 0xff));
        plat_wake32_all(gp(GCM_LABELS + *sem_off));
        break;
    }
}

/* MNR_GCM_CALLLOG=<from flip>: per flip, each command-buffer CALL with the draws (BEGIN_END) inside it, for 300 flips (debug) */
static long cl_from = -2, cl_flip = -1; static uint32_t cl_target[8]; static unsigned cl_draws[8], cl_top_draws;
static int cl_on(void) { if (cl_from == -2) { const char *e = getenv("MNR_GCM_CALLLOG"); cl_from = e ? atol(e) : -1; } return cl_from >= 0 && rsx_flips >= cl_from && rsx_flips < cl_from + 300; }
static unsigned cl_bytes;
static void cl_newflip(void) { if (cl_flip != rsx_flips) { if (cl_flip >= 0) printf("[gcmcall] flip %ld end: %u draws outside calls, %u command bytes\n", cl_flip, cl_top_draws, cl_bytes); cl_flip = rsx_flips; cl_top_draws = 0; cl_bytes = 0; } }
static void gcm_calllog_call(uint32_t target, uint32_t sp) { if (!cl_on()) return; cl_newflip(); if (sp >= 1 && sp <= 8) { cl_target[sp - 1] = target; cl_draws[sp - 1] = 0; } }
static void gcm_calllog_ret(uint32_t sp) { if (!cl_on() || !sp || sp > 8) return; cl_newflip(); printf("[gcmcall] flip %ld depth %u call 0x%x: %u draws\n", (long)rsx_flips, sp, cl_target[sp - 1], cl_draws[sp - 1]); }
static int gcm_cl_sp;
static void gcm_calllog_draw(void) { if (!cl_on()) return; cl_newflip(); if (gcm_cl_sp) cl_draws[gcm_cl_sp - 1]++; else cl_top_draws++; }
static void gcm_calllog_overflow(void) { static int n; if (n++ < 5) printf("[gcm] CALL nested deeper than 8\n"); }
volatile const char *rsx_cp_state = "idle";
/* The command processor sleeps on put when it has nothing to do; whoever gives it work wakes it: the game's flush
 * (libgcm's cellGcmFlush, 0x827264, done here), the ring's wrap and other threads that need a surface back. Polling put
 * with 100 us sleeps cost 0.5-1 ms each on Windows, several times a frame, on the race's critical path. */
void rsx_cp_wake(void) { plat_wake32_all(gp(GCM_CONTROL)); }
void f_00827264_orig(ctx_t *restrict c);
void hook_gcm_flush(ctx_t *c) {   /* (CellGcmContextData *) put = the offset of context->current */
    uint32_t io;
    if (!gcm_ea_to_io_checked(ld_u32(ARG32(0) + 8), &io)) { f_00827264_orig(c); rsx_cp_wake(); return; }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    st_u32(GCM_CONTROL, io); __atomic_thread_fence(__ATOMIC_SEQ_CST);
    rsx_cp_wake();
}
static void gcm_cp_report(void) {
    fprintf(stderr, "-- RSX command processor: %s, get 0x%x put 0x%x ref 0x%x\n", rsx_cp_state, ld_u32(GCM_CONTROL + 4), ld_u32(GCM_CONTROL), ld_u32(GCM_CONTROL + 8));
}
/* MNR_FRAMELOG=<file> (debug, Windows): one line for each frame of a race: time, frame time, draws, what the command processor
 * did with it (ms: working, idle, waiting for SPU jobs, for a semaphore, pacing + present) and each guest thread's CPU time
 * (ms, from its cycle counter: thread times are too coarse for one frame) */
/* MNR_AB=<what>[,<s>] (benchmarks): switches one option on and off every <s> seconds (2) during a race and ends each line of
 * MNR_FRAMELOG with A (off) or B (on). Both sides see the same race, so small differences show that whole races hide.
 * native: spu_native.h; ixcache: indices kept on the card; vmirror: vertices kept on the card */
static int ab_side;
static int ab_opt = -1; static double ab_secs = 2;
static void ab_flip(void) {
    if (ab_opt < 0) {
        static const char *const name[] = {"", "native", "ixcache", "vmirror"}; const char *e = getenv("MNR_AB"); ab_opt = 0;
        if (e) { size_t l = strcspn(e, ","); for (int i = 1; i < 4; i++) if (strlen(name[i]) == l && !strncmp(e, name[i], l)) ab_opt = i; if (e[l]) ab_secs = atof(e + l + 1); }
    }
    if (ab_opt <= 0) return;
    int on = (int)(plat_seconds() / ab_secs) & 1, was = ab_side != 0; if (on == was) return;
    ab_side = on;
    extern int spu_native_on, rsx_ix_on, rsx_vm_on; *(ab_opt == 1 ? &spu_native_on : ab_opt == 2 ? &rsx_ix_on : &rsx_vm_on) = on;
}
static double fl_idle, fl_spu, fl_sem, fl_flip; static long fl_draws; static int fl_on = -1;
#define FL_ADD(v, a, b) do { if (fl_on > 0) (v) += (double)((b) - (a)); } while (0)
static void framelog_flip(void) {
#ifdef _WIN32
    static FILE *f; static ULONG64 cy[128], tsc0; static int64_t q0, qs; static int nthr;
    if (fl_on < 0) { const char *e = getenv("MNR_FRAMELOG"); fl_on = e && *e && (f = fopen(e, "w")) != NULL; }
    if (fl_on <= 0 || !race_began) return;
    int64_t q = plat_ticks(); ULONG64 tsc = __rdtsc(); double ms = 1000.0 / plat_ticks_freq();
    if (nthr != treg_count) {   /* (threads were added: name the columns again) */
        nthr = treg_count; fprintf(f, "#t frame draws work idle spu sem flip");
        for (int i = 0; i < nthr && i < 128; i++) fprintf(f, "|%d:%s", i, tregs[i].name ? tregs[i].name : "?");
        fprintf(f, "\n");
    }
    if (q0) {
        double fr = (q - q0) * ms, permsc = (double)(tsc - tsc0) / fr;
        fprintf(f, "%.1f %.2f %ld %.2f %.2f %.2f %.2f %.2f", (q - qs) * ms, fr, fl_draws, fr - (fl_idle + fl_spu + fl_sem + fl_flip) * ms, fl_idle * ms, fl_spu * ms, fl_sem * ms, fl_flip * ms);
        for (int i = 0; i < nthr && i < 128; i++) {
            ULONG64 c = 0; QueryThreadCycleTime((HANDLE)plat_thread_native(tregs[i].h), &c);
            double v = cy[i] && c > cy[i] ? (double)(c - cy[i]) / permsc : 0; cy[i] = c;
            if (v >= 0.05) fprintf(f, " %d:%.2f", i, v);
        }
        fprintf(f, ab_opt > 0 ? ab_side ? " B\n" : " A\n" : "\n");
    } else qs = q;
    ab_flip();
    q0 = q; tsc0 = tsc; fl_idle = fl_spu = fl_sem = fl_flip = 0; fl_draws = 0;
#endif
}
static int gcm_thread(void *p) {
    thread_register(&cp_ctx_prof, "RSX command processor");   /* for the profiler and dumps */
    uint32_t sem_off = 0, call_stack[8], sp = 0;
    /* get is kept here and published to the control block only when the processor catches up with put, before a
     * semaphore wait, and every 64 packets: storing it after every packet shared a cache line with the game's put
     * writes (the two threads kept taking the line from each other) */
    uint32_t get = ld_u32(GCM_CONTROL + 4), pub = get, packets = 0;
    for (;;) {
        RSX_LAZY_SERVICE();   /* another thread touched a surface the GPU owns */
        /* (Reading the control block only every 64 packets was tried on 2026-12-21: no measurable gain, and it is suspected of
         * two start-up failures where commands were read before the game had written them.) */
        { uint32_t g = ld_u32(GCM_CONTROL + 4); if (g != pub) get = pub = g; }   /* get set from outside (a ring reset): follow it */
        uint32_t put = ld_u32(GCM_CONTROL);
        if (get != pub && (get == put || !(++packets & 63))) st_u32(GCM_CONTROL + 4, pub = get);
        {   /* new commands published: SPU jobs launched before them (their output is vertex data) must be done */
            static uint32_t last_put = 0xFFFFFFFF; static int32_t need; static int spins;
            if (put != last_put) { last_put = put; need = spu_async_launched; }
            if (spu_async_done < need) {   /* spin a little, then sleep until a worker finishes one (at most 1 ms: lazy requests) */
                rsx_cp_state = "waiting for SPU jobs";
                int64_t a = plat_ticks(), b;
                if (spins++ < 64) plat_yield();
                else { int32_t cur = spu_async_done; if (cur < need) plat_wait32(&spu_async_done, (uint32_t)cur, 1); }
                b = plat_ticks(); tl_rec("rsx waits for SPU jobs", a, b, 0, 0); FL_ADD(fl_spu, a, b);
                continue;
            }
            spins = 0;
        }
        /* idle: until put changes (rsx_cp_wake), at most 1 ms at a time */
        if (get == put) { rsx_cp_state = "idle (get == put)"; int64_t a = plat_ticks(), b;
            {   uint32_t raw; memcpy(&raw, gp(GCM_CONTROL), 4);   /* (as stored: big-endian) */
                if (ld_u32(GCM_CONTROL) == put && !rsx_gpu_lazy_req) plat_wait32(gp(GCM_CONTROL), raw, 1);
            }
            b = plat_ticks(); tl_rec("rsx idle", a, b, 0, get); FL_ADD(fl_idle, a, b); continue; }
        rsx_cp_state = "processing";
        uint32_t ea = gcm_io_to_ea(get);
        if (!ea) { fprintf(stderr, "[gcm] bad get offset 0x%x\n", get); plat_sleep_ms(100); continue; }
        uint32_t cmd = ld_u32(ea);
        if ((cmd & 0xE0000003) == 0x20000000) { get = cmd & 0x1FFFFFFC; continue; }  /* old jump */
        if ((cmd & 3) == 1) { get = cmd & 0xFFFFFFFC; continue; }                    /* jump */
        if ((cmd & 3) == 2) { if (sp < 8) call_stack[sp++] = get + 4; else gcm_calllog_overflow(); gcm_calllog_call(cmd & 0xFFFFFFFC, sp); get = cmd & 0xFFFFFFFC; continue; }
        if (cmd == 0x00020000) { gcm_calllog_ret(sp); get = sp ? call_stack[--sp] : get + 4; continue; }  /* return */
        uint32_t count = (cmd >> 18) & 0x7FF, method = cmd & 0x1FFC, ninc = cmd & 0x40000000, sc = (cmd >> 13) & 7;
        gcm_cl_sp = (int)sp; if (cl_on()) { cl_newflip(); cl_bytes += 4 + 4 * count; }
        if ((method <= 0x0068 && method + 4 * count > 0x0068) || (cmd & 0xFFFC) == 0xFEAC) st_u32(GCM_CONTROL + 4, pub = get);   /* (a semaphore or flip wait may follow: the CPU sees how far we got) */
        const uint32_t *words = (const uint32_t *)gp(ea + 4); int inc0 = !ninc && sc == 0;
        for (uint32_t i = 0; i < count; i++) {
            /* state and vertex constants (nearly all the words of a race frame) are taken many at a time */
            if (inc0 && (i += rsx_state_words(method + 4 * i, words + i, count - i)) >= count) break;
            uint32_t m = ninc ? method : method + 4 * i, arg = ld_u32(ea + 4 + 4 * i);
            if ((cmd & 0xFFFC) == 0xFEAC) { tl_mark("rsx flip", (uint32_t)rsx_flips); int64_t a = plat_ticks(), b; rsx_flip(arg); b = plat_ticks(); tl_rec("rsx flip (pacing + present)", a, b, 0, 0); FL_ADD(fl_flip, a, b); framelog_flip(); continue; }
            if (m == 0x1808 && arg) { gcm_calllog_draw(); fl_draws++; }
            rsx_method(sc, m, arg);          /* first: surface write-backs at semaphores must land before the label the CPU waits on */
            if (m == 0x0068 && (tl_state == 1 || fl_on > 0)) { int64_t a = plat_ticks(), b; gcm_method(m, arg, &sem_off); b = plat_ticks(); tl_rec("rsx semaphore acquire", a, b, 0, sem_off); FL_ADD(fl_sem, a, b); }
            else if (m <= 0x006C || (m >= 0x1D6C && m <= 0x1D74)) gcm_method(m, arg, &sem_off);   /* (the only methods it handles) */
        }
        get += 4 + 4 * count;
    }
    return 0;
}

static void gcm_init_body(ctx_t *c) {   /* _cellGcmInitBody(CellGcmContextData **ctx, cmdSize, ioSize, ioAddress) */
    uint32_t cmd_size = ARG32(1), io_size = ARG32(2), io_addr = ARG32(3);
    plat_mem_commit(guest_mem + RSX_LOCAL, RSX_LOCAL_BYTES);
    gcm_io_base = io_addr; gcm_io_size = io_size;
    gcm_map(io_addr, 0, io_size);
    gcm_cb_opd = host_register(gcm_callback, "gcm_callback");
    uint32_t begin = io_addr + 0x1000;   /* first 4 KB of the IO area is reserved by libgcm */
    st_u32(GCM_CONTEXT + 0, begin);
    st_u32(GCM_CONTEXT + 4, begin + cmd_size - 0x1004);
    st_u32(GCM_CONTEXT + 8, begin);
    st_u32(GCM_CONTEXT + 12, gcm_cb_opd);
    st_u32(ARG32(0), GCM_CONTEXT);
    st_u32(GCM_CONTROL + 0, 0x1000); st_u32(GCM_CONTROL + 4, 0x1000); st_u32(GCM_CONTROL + 8, 0xFFFFFFFF);
    printf("[gcm] init: cmd 0x%x, io 0x%x bytes at 0x%08x\n", cmd_size, io_size, io_addr);
    plat_thread_create(NULL, gcm_thread, NULL, 1 << 20, 0);
    RET(0);
}
static void gcm_get_configuration(ctx_t *c) {   /* CellGcmConfig* */
    uint32_t p = ARG32(0);
    st_u32(p + 0, RSX_LOCAL); st_u32(p + 4, gcm_io_base);
    st_u32(p + 8, RSX_LOCAL_SIZE); st_u32(p + 12, gcm_io_size);
    st_u32(p + 16, 650000000); st_u32(p + 20, 500000000);
    RET(0);
}
/* The io offset at which the RSX expects reports in main memory: the game maps a megabyte of its own there
 * (cellGcmMapEaIoAddress), whenever it gets to it. The pool for track sections used to be mapped across it, so whatever lay
 * 22 to 23 MB into that pool had no offset any more: on tracks that large, some of the road was not drawn. */
#define GCM_IO_REPORTS 0x0E000000u
static uint32_t gcm_free_io(uint32_t size) {   /* the lowest free io range for that many bytes */
    uint32_t n = (size + 0xFFFFF) >> 20, p = (gcm_io_size + 0xFFFFF) >> 20;
    for (uint32_t i = p; i < p + n && p + n <= 4096; i++)
        if (gcm_io_map[i] || i == GCM_IO_REPORTS >> 20) p = i + 1;
    return p << 20;
}
static void gcm_map_main_memory(ctx_t *c) {   /* (ea, size, u32 *offset) */
    /* The studios map their pool again on every visit, at the same place (unmapping does nothing here): the same io address
     * again, or a few dozen visits would use them all up. */
    static struct { uint32_t ea, size, io; } done[64]; static int ndone;
    for (int i = 0; i < ndone; i++) if (done[i].ea == ARG32(0) && done[i].size == ARG32(1)) { gcm_map(ARG32(0), done[i].io, ARG32(1)); st_u32(ARG32(2), done[i].io); RET(0); return; }
    uint32_t io = gcm_free_io(ARG32(1));
    if (ndone < 64) { done[ndone].ea = ARG32(0); done[ndone].size = ARG32(1); done[ndone++].io = io; }
    gcm_map(ARG32(0), io, ARG32(1));
    st_u32(ARG32(2), io);
    RET(0);
}
static void gcm_map_ea_io(ctx_t *c) { gcm_map(ARG32(0), ARG32(1), ARG32(2)); RET(0); }   /* (ea, io, size) */
static void gcm_address_to_offset(ctx_t *c) {   /* (address, u32 *offset) */
    uint32_t a = ARG32(0), off = 0;
    if (a >= RSX_LOCAL) off = a - RSX_LOCAL;
    else {
        if (!gcm_ea_to_io_checked(a, &off)) { RET(0x802100FF); return; }   /* CELL_GCM_ERROR_FAILURE (the game compares with it) */
    }
    st_u32(ARG32(1), off);
    RET(0);
}
static void gcm_get_control_register(ctx_t *c) { RET(GCM_CONTROL); }
static void gcm_get_label_address(ctx_t *c) { RET(GCM_LABELS + 16 * (ARG32(0) & 255)); }
static void gcm_get_report_address(ctx_t *c) { RET(GCM_REPORTS + 16 * ARG32(0)); }   /* (index, location) */
/* VBlank and flip handlers (cellGcmSetVBlankHandler / cellGcmSetFlipHandler). The game paces itself with
 * them (frames end on every second vblank: 30 fps on the console); left uncalled, light scenes ran at our
 * 60 Hz flip cap. A host thread with its own guest stack calls the vblank handler at 60 Hz, and first the
 * flip handler once per flip the RSX thread completed (game code never runs on the RSX thread). Both get the
 * display head (1). Off by default (MNR_VBLANK_HANDLERS=1 to try): run from our thread, the flip handler
 * corrupted rendering mid-race (textures turned black, the HUD's stencil mask failed). The 30 fps lock comes
 * from the flip pacing instead (rsx.c wait_vblank, MNR_FPS_CAP). */
static volatile uint32_t gcm_vblank_opd, gcm_flip_opd;
static volatile long gcm_flips_done;   /* flips the RSX thread presented (rsx_flip -> gcm_flip_presented) */
void gcm_flip_presented(void) {
    PLAT_ATOMIC_INC(&gcm_flips_done);
#ifdef G_FLIP_COUNT
    /* what the game's flip handler does (it isn't run: game code on another thread broke rendering): count
     * the flip and record its time, which the game measures its frame time from */
    static int fh = -1; if (fh < 0) fh = getenv("MNR_FLIP_HANDLER") != NULL;
    if (!fh) { st_u32(G_FLIP_COUNT, ld_u32(G_FLIP_COUNT) + 1); st_u64(G_FLIP_TIME, host_timebase()); }
#endif
}
static void vblank_call(ctx_t *c, uint32_t opd, uint64_t a0, uint32_t sp) {
    c->r[1] = sp; c->r[2] = ld_u32(opd + 4); c->r[3] = a0; c->lr = 0;
    dispatch(c, ld_u32(opd), 0);
}
static int vblank_thread(void *p) {
    (void)p;
    static ctx_t vctx;
    uint32_t stack = 0x10000, sp = gmalloc(stack + 0x100);
    uint32_t tls = gmalloc(0x8000 + tls_memsz);
    memcpy(gp(tls), gp(tls_va), tls_filesz); memset(gp(tls + tls_filesz), 0, tls_memsz - tls_filesz);
    vctx.r[13] = tls + 0x7030;
    vctx.thread_id = kobj_new(NULL, 0x01000000);
    thread_register(&vctx, "_gcm_intr_thread");
    int64_t f = plat_ticks_freq(), next = plat_ticks(), now;
    int64_t period = f / 60; long flips_seen = 0;
    uint32_t top = (sp + stack - 0x70) & ~15u;
    for (;;) {
        next += period;
        for (;;) { now = plat_ticks(); int64_t left = next - now; if (left <= 0) break;
                   if (left * 1000 / f > 1) plat_sleep_ms(1); else host_pace_step(left, f); }
        if (now - next > 4 * period) next = now;   /* fell far behind (debugger, load): don't burst */
        long done = gcm_flips_done;
        static int flip_cb = -1; if (flip_cb < 0) flip_cb = getenv("MNR_FLIP_HANDLER") != NULL;   /* normally done at the flip in host code (gcm_flip_presented) */
        if (flip_cb && gcm_flip_opd && done != flips_seen) { flips_seen = done; vblank_call(&vctx, gcm_flip_opd, 1, top); }
        else flips_seen = done;
        if (gcm_vblank_opd) vblank_call(&vctx, gcm_vblank_opd, 1, top);
    }
    return 0;
}
static void gcm_start_vblank_thread(void) {
    static volatile long started;
    if (!getenv("MNR_VBLANK_HANDLER") || PLAT_ATOMIC_XCHG(&started, 1)) return;   /* off by default: flicker at boot */   /* experimental, off by default: calling them broke rendering mid-race */
    plat_thread_create(NULL, vblank_thread, NULL, 1 << 20, 0);
}
static void gcm_set_vblank_handler(ctx_t *c) {   /* (void (*handler)(u32 head)) */
    gcm_vblank_opd = ARG32(0);
    printf("[gcm] vblank handler 0x%08x (code 0x%08x)\n", ARG32(0), ARG32(0) ? ld_u32(ARG32(0)) : 0);
    if (ARG32(0)) gcm_start_vblank_thread();
    RET(0);
}
static void gcm_set_flip_handler(ctx_t *c) {   /* (void (*handler)(u32 head)) */
    gcm_flip_opd = ARG32(0);
    printf("[gcm] flip handler 0x%08x (code 0x%08x)\n", ARG32(0), ARG32(0) ? ld_u32(ARG32(0)) : 0);
    if (ARG32(0)) gcm_start_vblank_thread();
    RET(0);
}
static void gcm_set_flip_mode(ctx_t *c) { printf("[gcm] flip mode %u\n", ARG32(0)); RET(0); }   /* 1 = vsync, 2 = hsync */
static void gcm_get_tiled_pitch(ctx_t *c) {
    static const uint32_t pitches[] = {0x200, 0x300, 0x400, 0x500, 0x600, 0x700, 0x800, 0xA00, 0xC00, 0xD00, 0xE00,
                                       0x1000, 0x1400, 0x1800, 0x1A00, 0x1C00, 0x2000, 0x2800, 0x3000, 0x3400, 0x3800,
                                       0x4000, 0x5000, 0x6000, 0x6800, 0x7000, 0x8000, 0xA000, 0xC000, 0xD000, 0xE000, 0x10000};
    for (unsigned i = 0; i < sizeof pitches / 4; i++) if (pitches[i] >= ARG32(0)) { RET(pitches[i]); return; }
    RET(0);
}
/* [perf] lines (always on): every 30 s and for the whole session at exit - fps, slow frames,
 * time blocked in Present (GPU backlog), and the busiest guest threads by CPU time - so any machine's log shows its bottleneck */
typedef struct { uint32_t hist[256]; long frames; double t0, gpu, pres; long gpuf; uint64_t thr[128], proc, sys; long shc, shus, shskip, shwait; } perf_win_t;
static perf_win_t perf_w, perf_s;   /* window, session */
static plat_rwlock_t perf_lock = PLAT_RWLOCK_INIT;
static double perf_now(void) { return plat_seconds(); }
static uint64_t thr_cpu(plat_thread_t *h) { return plat_thread_cpu_100ns(h); }
static uint64_t proc_cpu(void) { return plat_process_cpu_100ns(); }
static void perf_start(perf_win_t *w, double now) {
    memset(w->hist, 0, sizeof w->hist); w->frames = 0; w->t0 = now;
    w->proc = proc_cpu(); w->sys = plat_system_cpu_100ns();
    if (w == &perf_w) plat_cpu_speed_pct();   /* (its first call only starts the measurement) */
    w->gpu = rsx_gpu_gpu_ms; w->gpuf = rsx_gpu_gpu_frames; w->pres = rsx_gpu_present_ms;   /* GPU time, Present time and shader compile counters */
    w->shc = rsx_gpu_sh_compiles; w->shus = rsx_gpu_sh_compile_us; w->shskip = rsx_gpu_sh_skipped; w->shwait = rsx_gpu_sh_waited;
    for (long t = 0; t < treg_count && t < 128; t++) w->thr[t] = thr_cpu(tregs[t].h);
}
static double perf_pct_ms(const perf_win_t *w, double frac) {   /* frame time (ms) that frac of the frames stay under */
    long want = (long)(w->frames * frac), n = 0;
    for (int i = 0; i < 256; i++) { n += w->hist[i]; if (n > want) return i + 0.5; }
    return 255;
}
static void perf_report(perf_win_t *w, double now, const char *what) {
    double secs = now - w->t0; if (secs <= 0 || w->frames < 2) return;
    long slow = 0; for (int i = 50; i < 256; i++) slow += w->hist[i];
    int ncpu = plat_cpu_count();
    char busy[512]; int bn = 0;
    {   /* guest threads by name (the job workers share one), busiest first */
        struct { const char *name; double pct; int n; } g[32]; int ng = 0;
        for (long t = 0; t < treg_count && t < 128; t++) {
            uint64_t c = thr_cpu(tregs[t].h);   /* 0 once the thread has exited (Linux): no share, not a wrapped one */
            double p = c > w->thr[t] ? (double)(c - w->thr[t]) / (secs * 1e5) : 0;   /* 100 ns units -> % of one core */
            const char *nm = tregs[t].name ? tregs[t].name : "?"; int k = 0;
            while (k < ng && strcmp(g[k].name, nm)) k++;
            if (k == ng) { if (ng == 32) continue; g[ng].name = nm; g[ng].pct = 0; g[ng].n = 0; ng++; }
            g[k].pct += p; g[k].n++;
        }
        for (int shown = 0; shown < 5 && ng; shown++) {
            int b = 0; for (int k = 1; k < ng; k++) if (g[k].pct > g[b].pct) b = k;
            if (g[b].pct < 3) break;
            bn += snprintf(busy + bn, sizeof busy - bn, "%s%s", shown ? ", " : "", g[b].name);
            if (g[b].n > 1) bn += snprintf(busy + bn, sizeof busy - bn, " x%d", g[b].n);
            bn += snprintf(busy + bn, sizeof busy - bn, " %.0f%%", g[b].pct);
            g[b] = g[--ng];
        }
    }
    double pres_ms = (rsx_gpu_present_ms - w->pres) / w->frames;
    printf("[perf] %s %.0f s: %.1f fps (1%% low %.1f), %ld frames over 50 ms | Present %.1f ms/frame | "
           "CPU %.0f%% of %d cores | busiest: %s\n",
           what, secs, w->frames / secs, 1000.0 / perf_pct_ms(w, 0.99), slow,
           pres_ms,
           (double)(proc_cpu() - w->proc) / (secs * 1e5 * ncpu),
           ncpu, bn ? busy : "-");
    {   /* shader compiles (not disk-cache hits) in the window, and the draws they skipped or held up */
        long n = rsx_gpu_sh_compiles - w->shc, us = rsx_gpu_sh_compile_us - w->shus, sk = rsx_gpu_sh_skipped - w->shskip, wt = rsx_gpu_sh_waited - w->shwait;
        static long w0; static int64_t q0;
        if (gcm_wraps != w0) printf("[perf]   command ring: %ld segment switches, CPU waited %.0f ms for the GPU\n", gcm_wraps - w0, (gcm_wrap_qpc - q0) * 1000.0 / plat_ticks_freq());
        if (!strcmp(what, "last")) { w0 = gcm_wraps; q0 = gcm_wrap_qpc; }
        if (!strcmp(what, "last") && w->sys) {   /* a slow PC: is something else taking the processor, or is it running slowed down (heat, battery)? */
            double all = (double)(plat_system_cpu_100ns() - w->sys) / (secs * 1e5 * ncpu), sp = plat_cpu_speed_pct();
            printf("[perf]   this PC: every program together %.0f%% of the CPU", all);
            if (sp > 0) printf(", processor at %.0f%% of its rated speed", sp);
            printf("\n");
        }
        if (!strcmp(what, "last")) {   /* write watch by memory protection: what it costs */
            static long f0; long f1 = plat_ww_faults;
            if (f1 != f0) printf("[perf]   memory tracking: %.0f interrupted writes a frame\n", (double)(f1 - f0) / w->frames);
            f0 = f1;
        }
        if (n || sk || wt) printf("[perf]   shaders: %ld compiled (%.0f ms), %ld draws skipped while compiling, %ld draws waited\n", n, us / 1000.0, sk, wt);
    }
}
/* MNR_PERF_RACE=<delay s>,<length s> (benchmarks): one "[perf] race" line for the frames from <delay> to <delay + length>
 * seconds after the race began (default length 60), so menus and loading don't count */
static perf_win_t perf_r; static int perf_r_state; static double perf_r_at, perf_r_len;
static void perf_race(double now, int ms) {
    if (!perf_r_state) {
        const char *e = getenv("MNR_PERF_RACE"); perf_r_state = e ? 1 : -1;
        if (e) { const char *c = strchr(e, ','); perf_r_at = atof(e); perf_r_len = c ? atof(c + 1) : 60; }
    }
    if (perf_r_state == 1 && race_began) { perf_r_at += now; perf_r_state = 2; }
    if (perf_r_state == 2 && now >= perf_r_at) { perf_start(&perf_r, now); perf_r_state = 3; }
    else if (perf_r_state == 3) {
        perf_r.hist[ms]++; perf_r.frames++;
        if (now - perf_r.t0 >= perf_r_len) { perf_report(&perf_r, now, "race"); perf_r_state = 4; fflush(stdout); }
    }
}
void perf_frame(void) {   /* each displayed frame (present.c): frame times as seen on screen */
    static double last;
    double now = perf_now();
    plat_rwlock_lock(&perf_lock);
    if (!last) { perf_start(&perf_w, now); perf_start(&perf_s, now); }
    else {
        int ms = (int)((now - last) * 1000.0); if (ms > 255) ms = 255;
        perf_w.hist[ms]++; perf_w.frames++; perf_s.hist[ms]++; perf_s.frames++;
        if (now - perf_w.t0 >= 30) { perf_report(&perf_w, now, "last"); perf_start(&perf_w, now); }
        if (perf_r_state >= 0) perf_race(now, ms);
    }
    last = now;
    plat_rwlock_unlock(&perf_lock);
}
static void perf_exit(void) { plat_rwlock_lock(&perf_lock); perf_report(&perf_s, perf_now(), "session"); plat_rwlock_unlock(&perf_lock); fflush(stdout); }

static void watch_init(void);
static void gcm_set_flip_command(ctx_t *c) {   /* _cellGcmSetFlipCommand(ctx, id): queue a flip in the stream */
    { static long wat = -2; if (wat == -2) { const char *e = getenv("MNR_WATCH_AT"); wat = e ? atol(e) : -1; }
      if (wat >= 0 && gcm_flips == wat) watch_init(); }
    uint32_t ctx = ARG32(0), cur = ld_u32(ctx + 8);
    if (cur + 8 > ld_u32(ctx + 4)) {                     /* no room: wrap like the context callback */
        ctx_t tmp = *c; tmp.r[3] = ctx; gcm_callback(&tmp);
        cur = ld_u32(ctx + 8);
    }
    st_u32(cur, (1u << 18) | 0xFEAC);                    /* GCM flip method, 1 argument */
    st_u32(cur + 4, ARG32(1));
    st_u32(ctx + 8, cur + 8);
    long n = PLAT_ATOMIC_INC(&gcm_flips);
    {   static int64_t f0; if (!f0) f0 = plat_ticks();
        int64_t t = plat_ticks();
        if (n == 1 || n % 300 == 0) printf("[gcm] flip #%ld (buffer %u) at %.1f s\n", n, ARG32(1), (double)(t - f0) / plat_ticks_freq()); }
    {   /* MNR_MATHPROBE=<hex fn>: once, call that guest float function f(x) for a few x and print the results (debug) */
        static int done; const char *list = getenv("MNR_MATHPROBE");
        for (char *e = (char *)list; e && *e && !done && gcm_flips > 2000; ) {
            long fn = (long)strtoul(e, &e, 16); if (*e == ',') e++;
            printf("[mathprobe] function 0x%08lx\n", fn);
            static const double xs[] = {0, 0.5, 1, 1.5707963, 2, 3.1415927, -1, 10, 0.25};
            for (unsigned i = 0; i < sizeof xs / sizeof xs[0]; i++) {
                ctx_t t = *c; t.f[1].d = xs[i]; t.r[1] -= 1024; t.lr = 0;
                dispatch(&t, (uint32_t)fn, 0);
                printf("[mathprobe] f(%g) = %.7g   (sin %.7g cos %.7g tan %.7g exp %.7g log %.7g sqrt %.7g atan %.7g)\n", xs[i], t.f[1].d,
                       sin(xs[i]), cos(xs[i]), tan(xs[i]), exp(xs[i]), log(xs[i]), sqrt(xs[i]), atan(xs[i]));
            }
            if (!*e) done = 1;
        }
    }
    {   /* MNR_TERRAIN_DUMP=<flips>: every so many flips, the terrain's two work buffers to terrain_a.bin / terrain_b.bin */
        static int td = -1; if (td < 0) { const char *e = getenv("MNR_TERRAIN_DUMP"); td = e ? atoi(e) : 0; }
        if (td && n % td == 0) for (int k = 0; k < 2; k++) {
            uint32_t p = ld_u32(0x1381C94 + 4 * k), sz = (k ? 4u : 8u) * (1u << 20); if (!p) continue;
            FILE *f = fopen(k ? "terrain_b.bin" : "terrain_a.bin", "wb"); if (f) { fwrite(gp(p), 1, sz, f); fclose(f); }
        }
    }
    {   /* MNR_BUDGET_LOG=1: what the track editor's budget bar is made of (0x393968 takes the fullest), every 300 flips */
        static int bl = -1; if (bl < 0) bl = getenv("MNR_BUDGET_LOG") != NULL;
        uint32_t secs = ld_u32(0x14a06c0), props = 0x147399c;
        if (bl && n % 300 == 0 && ld_u8(0x1468338) && secs && ld_u32(secs + 16) && ld_u32(props + 16)) {   /* (0x1468338: the editor's scene is up) */
            static uint32_t tmp; if (!tmp) tmp = gmalloc(16);
            ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
            t.r[3] = props; t.r[4] = tmp; t.r[5] = tmp + 4; call_guest(&t, 0x1e00e8);
            uint32_t used = ld_u32(tmp), left = ld_u32(tmp + 4);
            t.r[3] = secs; call_guest(&t, 0x1e004c); uint32_t sa = (uint32_t)t.r[3];
            t.r[3] = secs; call_guest(&t, 0x1e007c); uint32_t sb = (uint32_t)t.r[3];
            t.r[3] = ld_u32(0x1478268 + 84); uint32_t tex = 0; if ((int32_t)t.r[3] != -1) { call_guest(&t, 0x1fc29c); tex = (uint32_t)t.r[3]; }
            uint32_t vp = 0x14384c4, fr = 0; for (uint32_t e = ld_u32(vp + 52); e != vp + 48 && fr < 100000; e = ld_u32(e + 4)) fr++;
            float b1, b2, all; uint32_t bo = 0x1476c84, u; u = ld_u32(bo + 24); memcpy(&b1, &u, 4); u = ld_u32(bo + 28); memcpy(&b2, &u, 4); u = ld_u32(bo + 32); memcpy(&all, &u, 4);
            printf("[budget] bars %.3f %.3f overall %.3f | props %u used %u free | sections %u of %u | textures %u free | video blocks %u of %u free, %u bytes free | animated %u\n",
                   b1, b2, all, used, left, sb, sa, tex, fr, ld_u32(vp + 72), ld_u32(vp + 16), ld_u32(bo + 40));
        }
    }
    {   /* MNR_DUMPMEM=<flip>:<hex addr>:<hex len>[;...]: debug dump of guest memory at that flip */
        static const char *dm = (const char *)-1;
        if (dm == (const char *)-1) dm = getenv("MNR_DUMPMEM");
        for (const char *p = dm; p && *p; ) {
            char *e; long fl = strtol(p, &e, 10); uint32_t a = 0, l = 0;
            if (*e == ':') a = (uint32_t)strtoul(e + 1, &e, 16);
            if (*e == ':') l = (uint32_t)strtoul(e + 1, &e, 16);
            if (fl == n)
                for (uint32_t i = 0; i < l; i += 32) {
                    printf("[mem] %08x", a + i);
                    for (int k = 0; k < 8; k++) printf(" %08x", ld_u32(a + i + 4 * k));
                    printf("\n");
                }
            p = *e == ';' ? e + 1 : NULL;
        }
    }
    RET(0);
}
static void gcm_set_display_buffer(ctx_t *c) {   /* (id, offset, pitch, width, height) */
    uint32_t id = ARG32(0) & 7;
    rsx_display[id].offset = ARG32(1); rsx_display[id].pitch = ARG32(2);
    rsx_display[id].width = ARG32(3); rsx_display[id].height = ARG32(4);
    printf("[gcm] display buffer %u: offset 0x%x pitch %u %ux%u\n", id, ARG32(1), ARG32(2), ARG32(3), ARG32(4));
    RET(0);
}
uint32_t gcm_io_to_ea_pub(uint32_t off) { return gcm_io_to_ea(off); }
/* main-memory ranges the RSX can reach (cellGcmMapMainMemory / MapEaIoAddress), merged: with RSX local memory, the only
 * memory the GPU reads, so the only memory whose CPU writes the renderer has to notice */
int gcm_io_regions(uint32_t *ea, uint32_t *size, int max) {
    int n = 0;
    for (int i = 0; i < 4096; i++) {
        uint32_t e = gcm_io_map[i];
        if (!e) continue;
        int merged = 0;
        for (int k = 0; k < n; k++) if (ea[k] + size[k] == e) { size[k] += 0x100000; merged = 1; break; }
        if (!merged && n < max) { ea[n] = e; size[n] = 0x100000; n++; }
    }
    return n;
}

/* ------------------------------------------------------------------ SPURS lock-free queues (PPU side)
 * The game's qTaskManager worker threads pop {cmd, arg} records from these and run PPU task
 * functions directly, so a host-side FIFO per guest queue address is enough for PPU tasks. */
typedef struct {
    plat_mutex_t cs; plat_cond_t not_empty, not_full;
    uint32_t size, depth, head, count; uint8_t *data; int init;
} lfq_t;
static lfq_t *lfq_get(uint32_t q) { return aobj_get(q, sizeof(lfq_t)); }
static void spurs_lfq_init(ctx_t *c) {   /* (spurs/taskset, CellSpursLFQueue *q, buffer, size, depth, direction) */
    lfq_t *q = lfq_get(ARG32(1));
    if (!q->init) { plat_mutex_init(&q->cs); plat_cond_init(&q->not_empty); plat_cond_init(&q->not_full); }
    q->size = ARG32(3); q->depth = ARG32(4) ? ARG32(4) : 1;
    q->data = calloc(q->depth, q->size); q->head = q->count = 0; q->init = 1;
    RET(0);
}
static void spurs_lfq_push(ctx_t *c) {   /* (q, buffer, isBlocking) */
    lfq_t *q = lfq_get(ARG32(0));
    if (!q->init) { RET(0x80410902); return; }   /* CELL_SPURS_TASK_ERROR_INVAL-ish */
    plat_mutex_lock(&q->cs);
    while (q->count == q->depth) {
        if (!ARG32(2)) { plat_mutex_unlock(&q->cs); RET(0x80410901); return; }   /* EAGAIN */
        plat_cond_wait(&q->not_full, &q->cs, PLAT_INFINITE);
    }
    memcpy(q->data + ((q->head + q->count) % q->depth) * q->size, gp(ARG32(1)), q->size);
    q->count++;
    plat_cond_signal(&q->not_empty);
    plat_mutex_unlock(&q->cs);
    RET(0);
}
/* hook for the qTask SPU launcher (0x7A7CD0): (table, slot, spu job, task, ppu queue, manager, 0).
 * Instead of starting an SPU task, queue the task for the PPU workers exactly like the manager does
 * for tasks without an SPU job ({0, task} record); the worker then runs the task's PPU function. */
static int qtask_log = -1;

/* ------------------------------------------------------------------ cellPngEnc / cellJpgEnc over imgenc.c */
/* The game encodes creation thumbnails (PNG) and photos (JPEG) with these; without them the Creation Station
 * studio sat on its loading screen. Encoding happens synchronously in EncodePicture; the Wait calls return at once. */
#include "imgenc.h"
typedef struct { int used, done; uint32_t state, loc, name, addr, limit, size, lines; uint64_t user; } imgenc_t;
static imgenc_t imgencs[16];
static imgenc_t *imgenc_of(uint32_t h) { return h >= 1 && h <= 16 && imgencs[h - 1].used ? &imgencs[h - 1] : NULL; }
static void enc_query_attr(ctx_t *c) {   /* (config*, attr* {u32 memSize, u8 cmdQueueDepth, u32 versionUpper, versionLower}) */
    uint32_t a = ARG32(1);
    st_u32(a, 0x10000); st_u8(a + 4, 1); st_u32(a + 8, 0x00420000); st_u32(a + 12, 0);
    RET(0);
}
static void enc_open(ctx_t *c) {   /* (config*, resource[Ex]*, u32 *handle) */
    for (int i = 0; i < 16; i++) if (!imgencs[i].used) {
        memset(&imgencs[i], 0, sizeof imgencs[i]); imgencs[i].used = 1;
        st_u32(ARG32(2), (uint32_t)i + 1); RET(0); return;
    }
    RET(0x80611292);
}
static void enc_close(ctx_t *c) { imgenc_t *e = imgenc_of(ARG32(0)); if (e) e->used = 0; RET(0); }
static void enc_wait_input(ctx_t *c) { RET(imgenc_of(ARG32(0)) ? 0 : 0x80611292); }
static void enc_wait_output(ctx_t *c) {   /* (handle, u32 *streamInfoNum, b8 block) */
    imgenc_t *e = imgenc_of(ARG32(0));
    if (!e) { RET(0x80611292); return; }
    if (ARG32(1)) st_u32(ARG32(1), e->done ? 1 : 0);
    RET(e->done ? 0 : 0x80611294);   /* ..._ERROR_EMPTY: nothing encoded yet */
}
/* guest picture -> RGBA8. fmt: 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA, 5 ARGB */
static uint8_t *enc_fetch(uint32_t addr, uint32_t w, uint32_t h, uint32_t pitch, int fmt) {
    static const int bpp[6] = {0, 1, 2, 3, 4, 4};
    uint8_t *o = malloc((size_t)w * h * 4);
    if (!o) return NULL;
    if (!pitch) pitch = w * bpp[fmt];
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *s = gp(addr + y * pitch); uint8_t *d = o + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x++, s += bpp[fmt], d += 4)
            switch (fmt) {
            case 1: d[0] = d[1] = d[2] = s[0]; d[3] = 255; break;
            case 2: d[0] = d[1] = d[2] = s[0]; d[3] = s[1]; break;
            case 3: d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; break;
            case 4: memcpy(d, s, 4); break;
            default: d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = s[0]; break;
            }
    }
    return o;
}
static void enc_store(imgenc_t *e, uint32_t out, uint8_t *data, size_t n, uint32_t h, uint64_t user) {   /* outputParam {location, fileName, streamAddr, limitSize} */
    e->loc = ld_u32(out); e->name = ld_u32(out + 4); e->addr = ld_u32(out + 8); e->limit = ld_u32(out + 12);
    e->state = 0; e->size = 0; e->lines = h; e->user = user; e->done = 1;
    if (!data) { e->state = 0x80611293; return; }
    if (e->loc == 1) {   /* buffer */
        if (n > e->limit) { e->state = 0x80611293; printf("[imgenc] %zu-byte stream over the 0x%x limit\n", n, e->limit); }
        else { memcpy(gp(e->addr), data, n); e->size = (uint32_t)n; }
    } else {             /* file */
        char hp[PLAT_PATH_MAX]; FILE *f = NULL;
        if (e->name && fs_host_path((const char *)gp(e->name), hp, sizeof hp)) { f = fopen(hp, "wb"); fs_ci_changed(hp); }
        if (f) { fwrite(data, 1, n, f); fclose(f); e->size = (uint32_t)n; } else e->state = 0x80611293;
    }
    free(data);
}
static int enc_fmt(uint32_t cs, int fallback_bpp) {   /* colour-space enum -> enc_fetch format */
    switch (cs) {
    case 20: case 32: return 5;   /* ARGB */
    case 10: case 16: case 6: return 4;   /* RGBA */
    case 2: case 3: return 3;     /* RGB (YCbCr input treated as RGB) */
    case 8: return 2;
    case 1: case 4: return 1;     /* grayscale */
    }
    return fallback_bpp >= 4 ? 5 : fallback_bpp == 3 ? 3 : fallback_bpp == 2 ? 2 : 1;
}
static void pngenc_encode(ctx_t *c) {   /* (handle, picture*, encodeParam*, outputParam*) */
    imgenc_t *e = imgenc_of(ARG32(0));
    if (!e) { RET(0x80611292); return; }
    uint32_t p = ARG32(1), w = ld_u32(p), h = ld_u32(p + 4), pitch = ld_u32(p + 8), cs = ld_u32(p + 12), addr = ld_u32(p + 24);
    int fmt = enc_fmt(cs, w ? (int)(pitch / w) : 4);
    uint32_t ocs = ARG32(2) ? ld_u32(ARG32(2) + 4) : 0;
    int och = ocs == 2 ? 3 : (ocs == 20 || ocs == 32 || ocs == 16 || ocs == 6 || ocs == 10) ? 4 : ocs == 8 ? 2 : (ocs == 1 || ocs == 4) ? 1
            : (fmt == 5 ? 4 : fmt);
    {   /* the picture is often a render target (the player's avatar): bring guest memory up to date first */
        uint32_t bytes = (pitch ? pitch : w * 4) * h;
        uint64_t before = 0; for (uint32_t i = 0; i < bytes; i += 64) before += ld_u32(addr + i);
        RSX_FLUSH(5, addr, bytes);
        uint64_t after = 0; for (uint32_t i = 0; i < bytes; i += 64) after += ld_u32(addr + i);
        printf("[imgenc] source 0x%08x pitch %u%s\n", addr, pitch, before != after ? " (updated from the GPU)" : "");
    }
    uint8_t *rgba = enc_fetch(addr, w, h, pitch, fmt); size_t n = 0;
    uint8_t *s = rgba ? png_encode(rgba, w, h, och, &n) : NULL;
    if (s && getenv("MNR_IMGENC_DUMP")) {   /* debug: the picture as read from memory, next to the surfaces dumped by the flush */
        static int k; char nm[64]; snprintf(nm, sizeof nm, "enc_%02d_mem_%08x_%ux%u.png", k++, addr, w, h);
        FILE *f = fopen(nm, "wb"); if (f) { fwrite(s, 1, n, f); fclose(f); }
    }
    free(rgba);
    printf("[imgenc] png %ux%u (cs %u -> %u) -> %zu bytes\n", w, h, cs, ocs, n);
    enc_store(e, ARG32(3), s, n, h, ld_u64(p + 32));
    RET(0);
}
static void jpgenc_encode(ctx_t *c) {   /* (handle, picture2* {w, h, pitch, colorSpace, addr}, encodeParam*, outputParam*) */
    imgenc_t *e = imgenc_of(ARG32(0));
    if (!e) { RET(0x80611292); return; }
    uint32_t p = ARG32(1), w = ld_u32(p), h = ld_u32(p + 4), pitch = ld_u32(p + 8), cs = ld_u32(p + 12), addr = ld_u32(p + 16);
    int q = ARG32(2) ? (int)ld_u32(ARG32(2) + 16) : 85;
    uint8_t *rgba = enc_fetch(addr, w, h, pitch, enc_fmt(cs, w ? (int)(pitch / w) : 4)); size_t n = 0;
    uint8_t *s = rgba ? jpg_encode(rgba, w, h, q, &n) : NULL;
    free(rgba);
    printf("[imgenc] jpeg %ux%u q%d -> %zu bytes\n", w, h, q, n);
    enc_store(e, ARG32(3), s, n, h, 0);
    RET(0);
}
static void enc_stream_info(ctx_t *c, int with_user) {   /* (handle, streamInfo* {state, location, fileName, streamAddr, limitSize, streamSize, processedLine, [u64 userData]}) */
    imgenc_t *e = imgenc_of(ARG32(0)); uint32_t i = ARG32(1);
    if (!e) { RET(0x80611292); return; }
    st_u32(i, e->state); st_u32(i + 4, e->loc); st_u32(i + 8, e->name); st_u32(i + 12, e->addr);
    st_u32(i + 16, e->limit); st_u32(i + 20, e->size); st_u32(i + 24, e->lines);
    if (with_user) st_u64(i + 32, e->user);
    e->done = 0;
    RET(0);
}
static void pngenc_stream_info(ctx_t *c) { enc_stream_info(c, 1); }
static void jpgenc_stream_info(ctx_t *c) { enc_stream_info(c, 0); }

/* ------------------------------------------------------------------ cellPngDec over png.c */
#include "png.h"
typedef struct { uint8_t *file; size_t size; png_info_t info; uint32_t out_cs, alpha_sel, alpha_val; int used; } pngsub_t;
static pngsub_t png_subs[64];
static void png_create(ctx_t *c) {   /* (u32 *mainHandle, threadInParam*, threadOutParam* {u32 version}) */
    st_u32(ARG32(0), 0x504E4701);
    if (ARG32(2)) st_u32(ARG32(2), 0x00420000);
    RET(0);
}
static void png_open(ctx_t *c) {   /* (main, u32 *subHandle, CellPngDecSrc*, openInfo*) */
    uint32_t src = ARG32(2), sel = ld_u32(src);
    int slot = -1;
    for (int i = 0; i < 64; i++) if (!png_subs[i].used) { slot = i; break; }
    if (slot < 0) { RET(0x80611202); return; }   /* CELL_PNGDEC_ERROR_BUSY-ish */
    pngsub_t *p = &png_subs[slot];
    memset(p, 0, sizeof *p);
    if (sel == 0) {   /* CELL_PNGDEC_FILE: {sel, fileName, s64 fileOffset, u32 fileSize, ...} */
        char hp[PLAT_PATH_MAX];
        const char *g = (const char *)gp(ld_u32(src + 4));
        if (!fs_host_path_read(g, hp, sizeof hp)) { RET(0x80611201); return; }
        FILE *f = fopen(hp, "rb");
        if (!f) { RET(0x80611201); return; }
        uint64_t off = ld_u64(src + 8); uint32_t sz = ld_u32(src + 16);
        if (!sz) { fseek(f, 0, SEEK_END); sz = (uint32_t)(ftell(f) - (long)off); }
        fseek(f, (long)off, SEEK_SET);
        p->file = malloc(sz); p->size = fread(p->file, 1, sz, f);
        fclose(f);
    } else {          /* CELL_PNGDEC_BUFFER: streamPtr at +20, streamSize at +24 */
        uint32_t ptr = ld_u32(src + 20), sz = ld_u32(src + 24);
        p->file = malloc(sz); memcpy(p->file, gp(ptr), sz); p->size = sz;
    }
    if (png_header(p->file, p->size, &p->info)) { free(p->file); RET(0x80611201); return; }
    p->used = 1; p->out_cs = 10;
    st_u32(ARG32(1), (uint32_t)slot + 1);
    if (ARG32(3)) st_u32(ARG32(3), 0);
    RET(0);
}
static pngsub_t *png_sub(uint32_t h) { return h >= 1 && h <= 64 && png_subs[h - 1].used ? &png_subs[h - 1] : NULL; }
static void png_read_header(ctx_t *c) {   /* (main, sub, CellPngDecInfo*) */
    pngsub_t *p = png_sub(ARG32(1));
    if (!p) { RET(0x80611201); return; }
    static const uint32_t comps[7] = {1, 0, 3, 1, 2, 0, 4}, cs[7] = {1, 0, 2, 4, 9, 0, 10};
    int ct = p->info.color_type <= 6 ? p->info.color_type : 6;
    uint32_t o = ARG32(2);
    st_u32(o, p->info.width); st_u32(o + 4, p->info.height); st_u32(o + 8, comps[ct]);
    st_u32(o + 12, cs[ct]); st_u32(o + 16, (uint32_t)p->info.bit_depth); st_u32(o + 20, (uint32_t)p->info.interlace); st_u32(o + 24, 0);
    RET(0);
}
static uint32_t png_cs_comps(uint32_t cs) { return cs == 1 ? 1 : cs == 2 ? 3 : cs == 9 ? 2 : cs == 4 ? 1 : 4; }
static void png_set_parameter(ctx_t *c) {   /* (main, sub, inParam*, outParam*) */
    pngsub_t *p = png_sub(ARG32(1));
    if (!p) { RET(0x80611201); return; }
    uint32_t in = ARG32(2), out = ARG32(3);
    p->out_cs = ld_u32(in + 8); p->alpha_sel = ld_u32(in + 20); p->alpha_val = ld_u32(in + 24);
    uint32_t comps = png_cs_comps(p->out_cs);
    st_u64(out, (uint64_t)p->info.width * comps);
    st_u32(out + 8, p->info.width); st_u32(out + 12, p->info.height); st_u32(out + 16, comps);
    st_u32(out + 20, 8); st_u32(out + 24, ld_u32(in + 4)); st_u32(out + 28, p->out_cs); st_u32(out + 32, 0);
    RET(0);
}
static void png_decode_data(ctx_t *c) {   /* (main, sub, u8 *data, ctrl {u64 bytesPerLine}*, outInfo*) */
    pngsub_t *p = png_sub(ARG32(1));
    if (!p) { RET(0x80611201); return; }
    png_info_t info;
    uint8_t *rgba = png_decode_rgba(p->file, p->size, &info);
    uint32_t out_info = ARG32(4);
    if (out_info) mem_zero(out_info, 16);
    if (!rgba) { if (out_info) st_u32(out_info + 12, 1); RET(0x80611201); return; }   /* status: STOP */
    uint32_t comps = png_cs_comps(p->out_cs), w = info.width;
    uint64_t bpl = ARG32(3) ? ld_u64(ARG32(3)) : 0;
    if (!bpl) bpl = (uint64_t)w * comps;
    for (uint32_t y = 0; y < info.height; y++) {
        uint8_t *dst = gp(ARG32(2) + (uint32_t)(y * bpl));
        const uint8_t *s = rgba + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x++, s += 4) {
            uint8_t a = p->alpha_sel ? (uint8_t)p->alpha_val : s[3];
            switch (p->out_cs) {
            case 1: case 4: dst[x] = s[0]; break;
            case 2: dst[3 * x] = s[0]; dst[3 * x + 1] = s[1]; dst[3 * x + 2] = s[2]; break;
            case 9: dst[2 * x] = s[0]; dst[2 * x + 1] = a; break;
            case 20: dst[4 * x] = a; dst[4 * x + 1] = s[0]; dst[4 * x + 2] = s[1]; dst[4 * x + 3] = s[2]; break;
            default: dst[4 * x] = s[0]; dst[4 * x + 1] = s[1]; dst[4 * x + 2] = s[2]; dst[4 * x + 3] = a; break;
            }
        }
    }
    free(rgba);
    {   static int tl = -1; if (tl < 0) tl = getenv("MNR_THUMB_LOG") != NULL;   /* debug: where decoded pictures go */
        if (tl) printf("[thumb] png %ux%u cs %u -> 0x%08x (%llu bytes/line) flip %ld\n", info.width, info.height, p->out_cs, ARG32(2), (unsigned long long)bpl, (long)rsx_flips); }
    if (out_info) st_u32(out_info + 12, 0);   /* CELL_PNGDEC_DEC_STATUS_FINISH */
    RET(0);
}
static void png_close(ctx_t *c) {
    pngsub_t *p = png_sub(ARG32(1));
    if (p) { free(p->file); p->used = 0; }
    RET(0);
}

/* SPU DXT compression job, launched from 0x7A340C (composited character textures during loading).
 * Job block: [0] source A8R8G8B8 pixels, [4] destination, [8] source pitch (width * 4), [12] number of
 * 4x4 blocks, [16] mode 0 DXT1 / 1 DXT3 / 2 DXT5. The PPU waits for the word at r7 to become non-zero. */
static void dxt_color_block(const uint8_t px[16][4], uint8_t *out) {   /* px: r, g, b, a */
    int mn[3] = {255, 255, 255}, mx[3] = {0, 0, 0};
    for (int i = 0; i < 16; i++) for (int k = 0; k < 3; k++) { if (px[i][k] < mn[k]) mn[k] = px[i][k]; if (px[i][k] > mx[k]) mx[k] = px[i][k]; }
    uint16_t c0 = (uint16_t)((mx[0] >> 3) << 11 | (mx[1] >> 2) << 5 | (mx[2] >> 3));
    uint16_t c1 = (uint16_t)((mn[0] >> 3) << 11 | (mn[1] >> 2) << 5 | (mn[2] >> 3));
    uint32_t idx = 0;
    if (c0 == c1) { if (c0) c1 = c0 - 1; else c0 = 1; }
    if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
    float e0[3] = {(float)((c0 >> 11) * 255 / 31), (float)(((c0 >> 5) & 63) * 255 / 63), (float)((c0 & 31) * 255 / 31)};
    float e1[3] = {(float)((c1 >> 11) * 255 / 31), (float)(((c1 >> 5) & 63) * 255 / 63), (float)((c1 & 31) * 255 / 31)};
    float pal[4][3];
    for (int k = 0; k < 3; k++) { pal[0][k] = e0[k]; pal[1][k] = e1[k]; pal[2][k] = (2 * e0[k] + e1[k]) / 3; pal[3][k] = (e0[k] + 2 * e1[k]) / 3; }
    for (int i = 0; i < 16; i++) {
        int best = 0; float bd = 1e30f;
        for (int p = 0; p < 4; p++) {
            float d = 0;
            for (int k = 0; k < 3; k++) { float t = px[i][k] - pal[p][k]; d += t * t; }
            if (d < bd) { bd = d; best = p; }
        }
        idx |= (uint32_t)best << (2 * i);
    }
    out[0] = (uint8_t)c0; out[1] = (uint8_t)(c0 >> 8); out[2] = (uint8_t)c1; out[3] = (uint8_t)(c1 >> 8);
    out[4] = (uint8_t)idx; out[5] = (uint8_t)(idx >> 8); out[6] = (uint8_t)(idx >> 16); out[7] = (uint8_t)(idx >> 24);
}
static void dxt5_alpha_block(const uint8_t px[16][4], uint8_t *out) {
    int mn = 255, mx = 0;
    for (int i = 0; i < 16; i++) { if (px[i][3] < mn) mn = px[i][3]; if (px[i][3] > mx) mx = px[i][3]; }
    out[0] = (uint8_t)mx; out[1] = (uint8_t)mn;
    uint64_t bits = 0;
    for (int i = 0; i < 16; i++) {
        int a = px[i][3], code;
        if (mx == mn) code = 0;
        else {   /* 8-level palette: 0 = max, 1 = min, 2..7 = interpolated from max to min */
            int best = 0, bd = 1 << 30;
            for (int p = 0; p < 8; p++) {
                int v = p == 0 ? mx : p == 1 ? mn : ((8 - p) * mx + (p - 1) * mn) / 7;
                int d = (a - v) * (a - v);
                if (d < bd) { bd = d; best = p; }
            }
            code = best;
        }
        bits |= (uint64_t)code << (3 * i);
    }
    for (int k = 0; k < 6; k++) out[2 + k] = (uint8_t)(bits >> (8 * k));
}
static void spu_job_dxt_compress(uint32_t job, uint32_t done) {
    uint32_t src = ld_u32(job), dst = ld_u32(job + 4), pitch = ld_u32(job + 8), blocks = ld_u32(job + 12), mode = ld_u32(job + 16);
    uint32_t w = pitch / 4, bw = w / 4;
    if (!src || !dst || !bw) { if (done) st_u32(done, 1); return; }
    uint32_t bs = mode == 0 ? 8 : 16;
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t bx = b % bw, by = b / bw;
        uint8_t px[16][4];
        for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
            uint32_t a = src + (by * 4 + (uint32_t)y) * pitch + (bx * 4 + (uint32_t)x) * 4;   /* A R G B */
            px[y * 4 + x][3] = ld_u8(a); px[y * 4 + x][0] = ld_u8(a + 1); px[y * 4 + x][1] = ld_u8(a + 2); px[y * 4 + x][2] = ld_u8(a + 3);
        }
        uint8_t out[16];
        if (mode == 0) dxt_color_block(px, out);
        else {
            if (mode == 1) {   /* DXT3: explicit 4-bit alpha */
                for (int i = 0; i < 8; i++) out[i] = (uint8_t)((px[2 * i][3] >> 4) | (px[2 * i + 1][3] & 0xF0));
            } else dxt5_alpha_block(px, out);
            dxt_color_block(px, out + 8);
        }
        memcpy(gp(dst + b * bs), out, bs);
    }
    if (done) st_u32(done, 1);
}

/* Asynchronous SPU jobs. The skinning jobs (launched from 0x7B0730) read their inputs and PUT skinned
 * vertices into RSX local memory, and nothing but the GPU reads them: the draws that use them come later in
 * the command buffer. On the PS3 they ran on SPUs beside the PPU; run inline here they cost the main thread
 * most of its frame. So they go to worker threads, and the RSX command processor, whenever the PPU has
 * published new commands, first waits until every job launched before that is done (spu_async_fence). */
#define ASYNC_RING 8192
static struct { uint32_t elf, arg[4], job, desc_size; volatile int32_t *done; } async_q[ASYNC_RING];   /* job != 0: a SPURS job */
static volatile long async_head, async_tail;   /* head: next to take, tail: next free (both only grow) */
volatile int32_t spu_async_launched, spu_async_done;   /* 32-bit: waited on with plat_wait32 */
static plat_rwlock_t async_lock = PLAT_RWLOCK_INIT; static plat_cond_t async_cv = PLAT_COND_INIT;
static int spu_async_worker(void *p) {
    (void)p;
    static ctx_t prof_ctx[8]; static volatile long nw; long me = PLAT_ATOMIC_INC(&nw) - 1;
    if (me < 8) thread_register(&prof_ctx[me], "SPU job worker");
    for (;;) {
        plat_rwlock_lock(&async_lock);
        while (async_head == async_tail) plat_cond_wait_rw(&async_cv, &async_lock, PLAT_INFINITE);
        long i = async_head++;
        uint32_t elf = async_q[i % ASYNC_RING].elf, arg[4], job = async_q[i % ASYNC_RING].job, dsz = async_q[i % ASYNC_RING].desc_size;
        volatile int32_t *done = async_q[i % ASYNC_RING].done;
        memcpy(arg, async_q[i % ASYNC_RING].arg, sizeof arg);
        plat_rwlock_unlock(&async_lock);
        int r = job ? spu_run_job(job, dsz) : spu_run_task(elf, arg, 0, 50000000);
        static volatile long fails; if (r && PLAT_ATOMIC_INC(&fails) <= 10) printf("[spu] async %s 0x%08x failed (%d)\n", job ? "job" : "task", job ? job : elf, r);
        PLAT_ATOMIC_INC(done);
        plat_wake32_all(done);   /* waiters sleep on the counter (jobchain_drain, the RSX command processor) */
    }
    return 0;
}
static int async_workers = -1;
static void spu_async_start(void) {
    if (async_workers >= 0) return;
    {   int workers;
        /* MNR_SPU_ASYNC=<workers>, 0 = run inline. Default: half the logical processors, 2..8 (ModSpot at 12 threads: 2 workers
         * 14.1 fps, 4: 17.7, 6: 18.4, 8: 18.5; the GPU side waits for these jobs before each command batch) */
        int def = plat_cpu_count() / 2; if (def < 2) def = 2; if (def > 8) def = 8;
        const char *e = getenv("MNR_SPU_ASYNC"); workers = e ? atoi(e) : def;
        if (workers > 8) workers = 8;
        for (int i = 0; i < workers; i++) plat_thread_create(NULL, spu_async_worker, NULL, 1 << 20, 0);
        async_workers = workers;
    }
}
static void spu_async_push(uint32_t elf, const uint32_t *arg, uint32_t job, uint32_t desc_size, volatile int32_t *done) {
    while (async_tail - async_head >= ASYNC_RING - 1) plat_yield();   /* full: let the workers catch up */
    plat_rwlock_lock(&async_lock);
    long i = async_tail++;
    async_q[i % ASYNC_RING].elf = elf; async_q[i % ASYNC_RING].job = job; async_q[i % ASYNC_RING].desc_size = desc_size; async_q[i % ASYNC_RING].done = done;
    if (arg) memcpy(async_q[i % ASYNC_RING].arg, arg, 4 * sizeof *arg);
    plat_rwlock_unlock(&async_lock);
    plat_cond_signal(&async_cv);
}
static int spu_async_submit(uint32_t elf, const uint32_t arg[4]) {
    spu_async_start();
    if (!async_workers) return 0;
    PLAT_ATOMIC_INC(&spu_async_launched);   /* before the PPU can publish commands that use the output */
    spu_async_push(elf, arg, 0, 0, &spu_async_done);
    return 1;
}

void hook_qtask_spu_launch(ctx_t *c) {
    {   /* debug: MNR_SPUJOB_LOG=1 - every SPU job launch: caller, program, arguments (DXT jobs: source and destination) */
        static int jl = -1; static volatile long n; if (jl < 0) jl = getenv("MNR_SPUJOB_LOG") != NULL;
        if (jl && PLAT_ATOMIC_INC(&n) <= 3000) {
            printf("[spulaunch] flip %ld lr 0x%08x elf 0x%08x args %08x %08x %08x %08x", (long)rsx_flips, (uint32_t)c->lr, ARG32(2), ARG32(3), ARG32(4), ARG32(5), ARG32(6));
            if ((uint32_t)c->lr == G_LR_DXT_JOB) printf(" dxt src 0x%08x dst 0x%08x pitch %u blocks %u mode %u", ld_u32(ARG32(3)), ld_u32(ARG32(3) + 4), ld_u32(ARG32(3) + 8), ld_u32(ARG32(3) + 12), ld_u32(ARG32(3) + 16));
            printf("\n");
        }
    }
    if ((uint32_t)c->lr == G_LR_DXT_JOB) {   /* DXT compression job: run it here */
        if (qtask_log < 0) { const char *e = getenv("MNR_QTASK_LOG"); qtask_log = e && *e == '1'; }
        {   /* the source is usually a render target the GPU just composited: bring guest memory up to date */
            uint32_t src = ld_u32(ARG32(3)), pitch = ld_u32(ARG32(3) + 8), blocks = ld_u32(ARG32(3) + 12), w = pitch / 4;
            {   static int nl, on = -1; if (on < 0) on = getenv("MNR_DXT_LOG") != NULL; if (on && nl++ < 3000) printf("[dxtjob] flip %ld src 0x%08x dst 0x%08x pitch %u blocks %u -> flush 0x%x bytes\n", (long)rsx_flips, src, ld_u32(ARG32(3) + 4), pitch, blocks, w >= 4 ? pitch * ((blocks / (w / 4)) * 4) : 0); }
            if (src && w >= 4) { RSX_FLUSH(4, src, pitch * ((blocks / (w / 4)) * 4)); }
        }
        if (qtask_log) {
            uint32_t src = ld_u32(ARG32(3)); uint64_t sum[4] = {0};
            for (uint32_t i = 0; i < 4096; i++) for (int k = 0; k < 4; k++) sum[k] += ld_u8(src + i * (ld_u32(ARG32(3) + 8) * (ld_u32(ARG32(3) + 12) / (ld_u32(ARG32(3) + 8) / 16)) * 4 / 4096 & ~3u) + k);
            printf("[spujob] (rsx flip %ld get 0x%x put 0x%x) ", (long)rsx_flips, ld_u32(GCM_CONTROL + 4), ld_u32(GCM_CONTROL)); printf("[spujob] DXT compress (flip %ld): src 0x%08x dst 0x%08x pitch %u blocks %u mode %u, source mean ARGB %llu %llu %llu %llu\n", gcm_flips,
                   src, ld_u32(ARG32(3) + 4), ld_u32(ARG32(3) + 8), ld_u32(ARG32(3) + 12), ld_u32(ARG32(3) + 16),
                   (unsigned long long)sum[0] / 4096, (unsigned long long)sum[1] / 4096, (unsigned long long)sum[2] / 4096, (unsigned long long)sum[3] / 4096);
        }
        {   /* MNR_DXT_DUMP=1: save each compression source as dxt_NNN_<addr>.bmp (debug) */
            static int on = -1, n; if (on < 0) on = getenv("MNR_DXT_DUMP") != NULL;
            uint32_t src = ld_u32(ARG32(3)), pitch = ld_u32(ARG32(3) + 8), blocks = ld_u32(ARG32(3) + 12), w = pitch / 4;
            if (on && w >= 4 && n < 60) {
                uint32_t h = blocks / (w / 4) * 4; char name[64]; snprintf(name, sizeof name, "dxt_%03d_%08x.bmp", n++, src);
                FILE *f = fopen(name, "wb");
                if (f) {
                    uint32_t sz = w * h * 4, hd[13] = {0}; uint16_t bm = 0x4D42;
                    hd[0] = 54 + sz; hd[2] = 54; hd[3] = 40; hd[4] = w; hd[5] = (uint32_t)-(int32_t)h; hd[6] = 1 | 32 << 16;
                    fwrite(&bm, 2, 1, f); fwrite(hd, 52, 1, f);
                    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
                        uint32_t a = src + y * pitch + x * 4; uint8_t px[4] = {ld_u8(a + 3), ld_u8(a + 2), ld_u8(a + 1), ld_u8(a)};
                        fwrite(px, 4, 1, f);
                    }
                    fclose(f);
                }
            }
        }
        {   static int tl = -1; if (tl < 0) tl = getenv("MNR_THUMB_LOG") != NULL;
            if (tl) printf("[thumb] dxt job src 0x%08x -> 0x%08x pitch %u blocks %u mode %u flip %ld\n", ld_u32(ARG32(3)), ld_u32(ARG32(3) + 4), ld_u32(ARG32(3) + 8), ld_u32(ARG32(3) + 12), ld_u32(ARG32(3) + 16), (long)rsx_flips); }
        spu_job_dxt_compress(ARG32(3), ARG32(4));
        RET(0);
        return;
    }
    if (qtask_log < 0) { const char *e = getenv("MNR_QTASK_LOG"); qtask_log = e && *e == '1'; }
    uint32_t from = (uint32_t)c->lr;   /* qTask manager call sites: 0x7B41F4, 0x7B4318 (x2), 0x7B4654 */
    int from_qtask = from == G_LR_QTASK_A || from == G_LR_QTASK_B || from == G_LR_QTASK_SYNC || from == G_LR_QTASK_D;
    if (!from_qtask || !ARG32(4)) {   /* other SPU job systems (0x7B0604 skinning, ...): run the SPU program */
        static int interp = -1;
        if (interp < 0) { const char *e = getenv("MNR_SPU"); interp = !(e && *e == '0'); }
        if (interp && ARG32(2)) {
            uint32_t arg[4] = {ARG32(3), ARG32(4), ARG32(5), ARG32(6)};
            if ((uint32_t)c->lr == G_LR_SKINNING && ld_u32(ARG32(3) + 8) >= RSX_LOCAL && spu_async_submit(ARG32(2), arg)) { RET(0); return; }   /* skinning into RSX memory */
            int r = spu_run_task(ARG32(2), arg, 0, 50000000);
            static long runs, fails;
            runs++;
            if (r && fails++ < 10) printf("[spu] task 0x%08x from 0x%08x failed (%d)\n", ARG32(2), (uint32_t)c->lr, r);
            if (qtask_log && runs % 500 == 1) printf("[spu] %ld SPU tasks run (%ld failed)\n", runs, fails);
            if (qtask_log) {   /* first launch of each program, with its caller */
                static uint32_t seen[64]; static int nseen;
                int k = 0; while (k < nseen && seen[k] != ARG32(2)) k++;
                if (k == nseen && nseen < 64) { seen[nseen++] = ARG32(2); printf("[spu] first run of SPU program 0x%08x from 0x%08x -> %d\n", ARG32(2), (uint32_t)c->lr, r); }
            }
            RET(0);
            return;
        }
        if (qtask_log) printf("[qtask] SPU launch without a PPU queue from 0x%08x (slot %u, arg 0x%08x 0x%08x): skipped\n",
                              (uint32_t)c->lr, ARG32(1), ARG32(2), ARG32(3));
        RET(0);
        return;
    }
    lfq_t *q = lfq_get(ARG32(4));
    if (qtask_log) {
        printf("[qtask] SPU launch from 0x%08x of task 0x%08x (slot %u, job 0x%08x, ppu fn 0x%08x) -> PPU queue; record:", (uint32_t)c->lr,
               ARG32(3), ARG32(1), ARG32(2), ld_u32(ARG32(3) + 0x1C));
        for (int i = 0; i < 0x48; i += 4) printf(" %08x", ld_u32(ARG32(3) + i));
        printf("\n");
    }
    if (!q->init) { RET(-1); return; }
    /* record {cmd, task}: cmd 0 runs the task; at 0x7B4630 ("PshSync": the task main is waiting on, in
     * mgr+0x100, just finished) it is 1 = SyncSET, which makes a worker set the event flag main sleeps on */
    uint8_t rec[16] = {0};
    uint32_t cmd = __builtin_bswap32(from == G_LR_QTASK_SYNC ? 1u : 0u), task = __builtin_bswap32(ARG32(3));
    memcpy(rec, &cmd, 4);
    memcpy(rec + 4, &task, 4);
    plat_mutex_lock(&q->cs);
    while (q->count == q->depth) plat_cond_wait(&q->not_full, &q->cs, PLAT_INFINITE);
    memcpy(q->data + ((q->head + q->count) % q->depth) * q->size, rec, q->size < 16 ? q->size : 16);
    q->count++;
    plat_cond_signal(&q->not_empty);
    plat_mutex_unlock(&q->cs);
    RET(0);
}
static void spurs_lfq_pop(ctx_t *c) {    /* (q, buffer, isBlocking) */
    lfq_t *q = lfq_get(ARG32(0));
    if (!q->init) { RET(0x80410902); return; }
    if (ARG32(2)) SYNC_SPIN_UNTIL(__atomic_load_n(&q->count, __ATOMIC_ACQUIRE) != 0);   /* the qTask workers: woken sooner (MNR_SYNC_SPIN) */
    plat_mutex_lock(&q->cs);
    while (q->count == 0) {
        if (!ARG32(2)) { plat_mutex_unlock(&q->cs); RET(0x80410901); return; }
        plat_cond_wait(&q->not_empty, &q->cs, PLAT_INFINITE);
    }
    memcpy(gp(ARG32(1)), q->data + q->head * q->size, q->size);
    q->head = (q->head + 1) % q->depth; q->count--;
    plat_cond_signal(&q->not_full);
    plat_mutex_unlock(&q->cs);
    RET(0);
}

/* ------------------------------------------------------------------ event flags (syscalls 82..88, 118, 139) */
typedef struct { plat_mutex_t cs; plat_cond_t cv; uint64_t bits; } kflag_t;
static void ksys_eflag_create(ctx_t *c) {   /* (*id, attr, init) */
    kflag_t *f = calloc(1, sizeof *f);
    plat_mutex_init(&f->cs); plat_cond_init(&f->cv); f->bits = ARG(2);
    st_u32(ARG32(0), kobj_new(f, 0x98000000)); RET(0);
}
static int eflag_match(uint64_t bits, uint64_t pat, uint32_t mode) { return (mode & 2) ? (bits & pat) != 0 : (bits & pat) == pat; }
static void ksys_eflag_wait(ctx_t *c, int try_only) {   /* (id, bitptn, mode, *result, timeout) */
    kflag_t *f = kobj_get(ARG32(0));
    if (!f) { RET(CELL_ESRCH); return; }
    uint64_t pat = ARG(1); uint32_t mode = ARG32(2);   /* mode: 1 AND, 2 OR; 0x10 clear all, 0x20 clear matched */
    if (!try_only) SYNC_SPIN_UNTIL(eflag_match(__atomic_load_n(&f->bits, __ATOMIC_ACQUIRE), pat, mode));
    plat_mutex_lock(&f->cs);
    while (!eflag_match(f->bits, pat, mode)) {
        if (try_only) { plat_mutex_unlock(&f->cs); RET(CELL_EBUSY); return; }
        if (!plat_cond_wait(&f->cv, &f->cs, wait_ms(ARG(4)))) { plat_mutex_unlock(&f->cs); RET(CELL_ETIMEDOUT); return; }
    }
    if (ARG32(3)) st_u64(ARG32(3), f->bits);
    if (mode & 0x10) f->bits = 0; else if (mode & 0x20) f->bits &= ~pat;
    plat_mutex_unlock(&f->cs);
    RET(0);
}
static void ksys_eflag_set(ctx_t *c) {
    kflag_t *f = kobj_get(ARG32(0));
    if (!f) { RET(CELL_ESRCH); return; }
    plat_mutex_lock(&f->cs); f->bits |= ARG(1); plat_cond_broadcast(&f->cv); plat_mutex_unlock(&f->cs);
    tl_mark("event flag set", ARG32(0));   /* (MNR_TIMELINE: who releases the waits) */
    RET(0);
}
static void ksys_eflag_clear(ctx_t *c) {   /* (id, bitptn): bits &= bitptn */
    kflag_t *f = kobj_get(ARG32(0));
    if (!f) { RET(CELL_ESRCH); return; }
    plat_mutex_lock(&f->cs); f->bits &= ARG(1); plat_mutex_unlock(&f->cs);
    RET(0);
}

/* ------------------------------------------------------------------ event queues / ports (syscalls 128..139)
 * receive blocks until an event arrives and returns it in r4..r7 (source, data1..3), like lv2. */
typedef struct { uint64_t src, d1, d2, d3; } kevent_t;
typedef struct { plat_mutex_t cs; plat_cond_t cv; kevent_t ev[127]; uint32_t head, count, cap, id; } kqueue_t;
typedef struct { uint64_t name; kqueue_t *q; } kport_t;
static uint32_t eq_watch(void) {   /* MNR_EQ_WATCH=<queue id, hex> (debug): log who connects to and sends to that queue */
    static long w = -1; if (w < 0) { const char *e = getenv("MNR_EQ_WATCH"); w = e ? (long)strtoul(e, NULL, 16) : 0; }
    return (uint32_t)w;
}
static struct { uint64_t key; kqueue_t *q; } queue_keys[64]; static int nqueue_keys;   /* IPC keys (cellVoice finds queues by key) */
static kqueue_t *kqueue_by_key(uint64_t key) { for (int i = 0; i < nqueue_keys; i++) if (queue_keys[i].key == key) return queue_keys[i].q; return NULL; }
static void ksys_queue_create(ctx_t *c) {   /* (*id, attr, ipc_key, size) */
    kqueue_t *q = calloc(1, sizeof *q);
    plat_mutex_init(&q->cs); plat_cond_init(&q->cv);
    q->cap = ARG32(3) && ARG32(3) <= 127 ? ARG32(3) : 127;
    q->id = kobj_new(q, 0x8d000000);
    if (ARG(2) && nqueue_keys < 64) { queue_keys[nqueue_keys].key = ARG(2); queue_keys[nqueue_keys++].q = q; }
    st_u32(ARG32(0), q->id); RET(0);
}
static int kqueue_push(kqueue_t *q, kevent_t e) {
    plat_mutex_lock(&q->cs);
    int ok = q->count < q->cap;
    if (ok) { q->ev[(q->head + q->count++) % q->cap] = e; plat_cond_signal(&q->cv); }
    plat_mutex_unlock(&q->cs);
    return ok;
}
static void ksys_queue_receive(ctx_t *c, int try_only) {   /* (id, *event (unused), timeout) */
    kqueue_t *q = kobj_get(ARG32(0));
    if (!q) { RET(CELL_ESRCH); return; }
    if (eq_watch() && q->id == eq_watch()) {   /* the timeouts its waiters pass: the first 30, then unusual ones */
        static volatile long n; long k = PLAT_ATOMIC_INC(&n); uint64_t us = ARG(2);
        if (k <= 30 || us == 0 || us > 1000000) printf("[eqwatch] receive #%ld on queue 0x%08x by %s (lr 0x%llx): timeout %llu us%s\n", k, q->id, my_treg ? my_treg->name : "?", (unsigned long long)c->lr, (unsigned long long)us, us == 0 ? " (forever)" : "");
    }
    if (!try_only) SYNC_SPIN_UNTIL(__atomic_load_n(&q->count, __ATOMIC_ACQUIRE) != 0);
    plat_mutex_lock(&q->cs);
    while (q->count == 0) {
        if (try_only) { plat_mutex_unlock(&q->cs); RET(CELL_EBUSY); return; }
        if (!plat_cond_wait(&q->cv, &q->cs, wait_ms(ARG(2)))) { plat_mutex_unlock(&q->cs); RET(CELL_ETIMEDOUT); return; }
    }
    kevent_t e = q->ev[q->head]; q->head = (q->head + 1) % q->cap; q->count--;
    plat_mutex_unlock(&q->cs);
    c->r[4] = e.src; c->r[5] = e.d1; c->r[6] = e.d2; c->r[7] = e.d3;
    RET(0);
}
static void ksys_port_create(ctx_t *c) {    /* (*id, port_type, name) */
    kport_t *p = calloc(1, sizeof *p); p->name = ARG(2);
    st_u32(ARG32(0), kobj_new(p, 0x0e000000)); RET(0);
}
static void ksys_port_connect(ctx_t *c) {   /* (port, queue) */
    kport_t *p = kobj_get(ARG32(0)); kqueue_t *q = kobj_get(ARG32(1));
    if (!p || !q) { RET(CELL_ESRCH); return; }
    if (eq_watch() && q->id == eq_watch()) printf("[eqwatch] port 0x%08x (name 0x%llx) connected to queue 0x%08x by %s (lr 0x%llx)\n", ARG32(0), (unsigned long long)p->name, q->id, my_treg ? my_treg->name : "?", (unsigned long long)c->lr);
    p->q = q; RET(0);
}
static void ksys_port_send(ctx_t *c) {      /* (port, d1, d2, d3) */
    kport_t *p = kobj_get(ARG32(0));
    if (!p || !p->q) { RET(CELL_ESRCH); return; }
    if (eq_watch() && p->q->id == eq_watch()) { static volatile long n; long k = PLAT_ATOMIC_INC(&n);
        if (k <= 40 || k % 2000 == 0) printf("[eqwatch] send #%ld to queue 0x%08x by %s (lr 0x%llx): %llx %llx %llx, %u queued\n", k, p->q->id, my_treg ? my_treg->name : "?", (unsigned long long)c->lr, (unsigned long long)ARG(1), (unsigned long long)ARG(2), (unsigned long long)ARG(3), p->q->count); }
    kevent_t e = {p->name, ARG(1), ARG(2), ARG(3)};
    RET(kqueue_push(p->q, e) ? 0 : CELL_EBUSY);
}

/* ------------------------------------------------------------------ cellVoice (voice.c): ports, the microphone, the codec.
 * Events (service / microphone attached, ...) go to every queue the game registered with cellVoiceSetNotifyEventQueue
 * as (source, event, data2, 0). */
#include "voice.h"
static struct { kqueue_t *q; uint64_t source; } voice_queues[8]; static int nvoice_queues; static plat_rwlock_t voice_qlock = PLAT_RWLOCK_INIT;
static void voice_send_event(uint64_t event, uint64_t data2) {
    plat_rwlock_lock_shared(&voice_qlock);
    for (int i = 0; i < nvoice_queues; i++) { kevent_t e = {voice_queues[i].source, event, data2, 0}; kqueue_push(voice_queues[i].q, e); }
    plat_rwlock_unlock_shared(&voice_qlock);
}
static uint32_t voice_alloc_cb(uint32_t size, uint32_t align) { return user_alloc(size, align); }
static void hle_voice_init(ctx_t *c) { voice_notify = voice_send_event; voice_guest_alloc = voice_alloc_cb; RET(ARG32(0) ? voice_init() : 0x80310805); }
static void hle_voice_end(ctx_t *c) {
    RET(voice_stop(1));
    plat_rwlock_lock(&voice_qlock); nvoice_queues = 0; plat_rwlock_unlock(&voice_qlock);
}
static void hle_voice_start(ctx_t *c) { RET(voice_start()); }
static void hle_voice_stop(ctx_t *c) { RET(voice_stop(0)); }
static void hle_voice_create_queue(ctx_t *c) {   /* (*id, *key): a queue with a free key */
    for (uint64_t i = 0; i < 10; i++) {
        uint64_t key = 0x80004d494f323285ull + i;
        if (kqueue_by_key(key)) continue;
        kqueue_t *q = calloc(1, sizeof *q);
        plat_mutex_init(&q->cs); plat_cond_init(&q->cv); q->cap = 0x40;
        q->id = kobj_new(q, 0x8d000000);
        if (nqueue_keys < 64) { queue_keys[nqueue_keys].key = key; queue_keys[nqueue_keys++].q = q; }
        st_u32(ARG32(0), q->id); st_u64(ARG32(1), key);
        RET(0); return;
    }
    RET(0x8031080f);
}
static void hle_voice_set_queue(ctx_t *c) {   /* (key, source) */
    kqueue_t *q = kqueue_by_key(ARG(0));
    if (!q) { printf("[voice] cellVoiceSetNotifyEventQueue: no queue with key 0x%llx\n", (unsigned long long)ARG(0)); RET(0x8031080f); return; }
    static uint32_t next_src;
    uint64_t src = ARG(1) ? ARG(1) : ((uint64_t)2 << 32) | (0x0e000000u + 0x100u * (next_src++ % 256));
    plat_rwlock_lock(&voice_qlock);
    if (nvoice_queues < 8) { voice_queues[nvoice_queues].q = q; voice_queues[nvoice_queues++].source = src; }
    plat_rwlock_unlock(&voice_qlock);
    RET(0);
}
static void hle_voice_remove_queue(ctx_t *c) {   /* (key) */
    kqueue_t *q = kqueue_by_key(ARG(0));
    plat_rwlock_lock(&voice_qlock);
    for (int i = 0; i < nvoice_queues; ) if (voice_queues[i].q == q) voice_queues[i] = voice_queues[--nvoice_queues]; else i++;
    plat_rwlock_unlock(&voice_qlock);
    RET(q ? 0 : 0x8031080f);
}
static void hle_voice_create_port(ctx_t *c) {   /* (*portId, CellVoicePortParam *) */
    uint32_t id = 0, r = ARG32(1) ? voice_create_port(ARG32(1), &id) : 0x80310805;
    if (!r) st_u32(ARG32(0), id);
    RET(r);
}
static void hle_voice_delete_port(ctx_t *c) { RET(voice_delete_port(ARG32(0))); }
static void hle_voice_connect(ctx_t *c) { RET(voice_connect(ARG32(0), ARG32(1), 1)); }
static void hle_voice_disconnect(ctx_t *c) { RET(voice_connect(ARG32(0), ARG32(1), 0)); }
static void hle_voice_port_info(ctx_t *c) { RET(voice_port_info(ARG32(0), ARG32(1))); }
static void hle_voice_write(ctx_t *c) {   /* (port, data, *size) (and the Ex forms: frames lost / gaps, unused) */
    if (!ARG32(2)) { RET(0x8031080a); return; }
    uint32_t n = ld_u32(ARG32(2)), r = voice_write(ARG32(0), ARG32(1), &n);
    if (!r) st_u32(ARG32(2), n);
    RET(r);
}
static void hle_voice_read(ctx_t *c) {   /* (port, data, *size) */
    if (!ARG32(2)) { RET(0); return; }
    uint32_t want = ld_u32(ARG32(2)), n = want, r = voice_read(ARG32(0), ARG32(1), &n);
    { static volatile long k; static uint32_t maxw; if (PLAT_ATOMIC_INC(&k) <= 20 || want > maxw) { if (want > maxw) maxw = want; printf("[voice] game reads port 0x%x: asks %u bytes, gets %u (lr 0x%llx, buffer 0x%08x)\n", ARG32(0), want, n, (unsigned long long)c->lr, ARG32(1)); } }
    if (!r) st_u32(ARG32(2), n);
    RET(r);
}
static void hle_voice_set_volume(ctx_t *c) { RET(voice_set(ARG32(0), 0, 0, (float)F(1))); }
static void hle_voice_get_volume(ctx_t *c) { float v = 0; uint32_t r = voice_get(ARG32(0), 0, NULL, &v); if (!r) st_f32(ARG32(1), v); RET(r); }
static void hle_voice_set_mute(ctx_t *c) { RET(voice_set(ARG32(0), 1, ARG32(1) & 0xFFFF, 0)); }
static void hle_voice_get_mute(ctx_t *c) { uint32_t v = 0, r = voice_get(ARG32(0), 1, &v, NULL); if (!r) st_u16(ARG32(1), v); RET(r); }
static void hle_voice_mute_all(ctx_t *c) { RET(voice_all(1, ARG32(0) & 0xFFFF)); }
static void hle_voice_set_bitrate(ctx_t *c) { RET(voice_set(ARG32(0), 3, ARG32(1), 0)); }
static void hle_voice_get_bitrate(ctx_t *c) { uint32_t v = 0, r = voice_get(ARG32(0), 3, &v, NULL); if (!r) st_u32(ARG32(1), v); RET(r); }
static void hle_voice_pause(ctx_t *c) { RET(voice_set(ARG32(0), 2, 1, 0)); }
static void hle_voice_resume(ctx_t *c) { RET(voice_set(ARG32(0), 2, 0, 0)); }
static void hle_voice_pause_all(ctx_t *c) { RET(voice_all(2, 1)); }
static void hle_voice_resume_all(ctx_t *c) { RET(voice_all(2, 0)); }
static void hle_voice_reset_port(ctx_t *c) { RET(voice_set(ARG32(0), 4, 0, 0)); }
static void hle_voice_set_attr(ctx_t *c) {   /* (port, attr, *value) */
    if (!ARG32(2)) { RET(0x8031080a); return; }
    uint32_t v = ld_u32(ARG32(2)); RET(voice_attr(ARG32(0), ARG32(1), &v, 1));
}
static void hle_voice_get_attr(ctx_t *c) {
    if (!ARG32(2)) { RET(0x8031080a); return; }
    uint32_t v = 0, r = voice_attr(ARG32(0), ARG32(1), &v, 0); if (!r) st_u32(ARG32(2), v); RET(r);
}
static void hle_voice_signal_state(ctx_t *c) { RET(0x80310812); }   /* (port, attr, *value): no per-signal state */

/* ------------------------------------------------------------------ cellGame (PARAM.SFO from the disc) */
typedef struct { char key[32]; char str[256]; uint32_t num; int is_num; } sfo_entry_t;
static sfo_entry_t sfo[64];
static int sfo_count;
static void sfo_load(void) {   /* PSF format: magic "\0PSF", key table, data table, index entries */
    char path[PLAT_PATH_MAX];
    snprintf(path, sizeof path, "%s" PSEP "extracted" PSEP "PS3_GAME" PSEP "PARAM.SFO", mnr_root); fs_ci_resolve(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    static uint8_t b[65536];
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    if (n < 20 || memcmp(b, "\0PSF", 4)) return;
    uint32_t keys, data, count;
    memcpy(&keys, b + 8, 4); memcpy(&data, b + 12, 4); memcpy(&count, b + 16, 4);   /* little-endian */
    for (uint32_t i = 0; i < count && i < 64; i++) {
        const uint8_t *e = b + 20 + 16 * i;
        uint16_t koff; uint16_t fmt; uint32_t len, off;
        memcpy(&koff, e, 2); memcpy(&fmt, e + 2, 2); memcpy(&len, e + 4, 4); memcpy(&off, e + 12, 4);
        sfo_entry_t *s = &sfo[sfo_count++];
        snprintf(s->key, sizeof s->key, "%s", (const char *)b + keys + koff);
        if (fmt == 0x0404) { memcpy(&s->num, b + data + off, 4); s->is_num = 1; }
        else snprintf(s->str, sizeof s->str, "%.*s", (int)len, (const char *)b + data + off);
    }
}
static const sfo_entry_t *sfo_find(const char *key) {
    for (int i = 0; i < sfo_count; i++) if (!strcmp(sfo[i].key, key)) return &sfo[i];
    return NULL;
}
static char game_content[128] = "/dev_bdvd/PS3_GAME";
static void cell_game_boot_check(ctx_t *c) {   /* (u32 *type, u32 *attributes, CellGameContentSize *size, char dirName[32]) */
    st_u32(ARG32(0), 1);                        /* CELL_GAME_GAMETYPE_DISC */
    snprintf(game_content, sizeof game_content, "/dev_bdvd/PS3_GAME");
    /* CELL_GAME_ATTRIBUTE_PATCH when the update is installed, as the PS3 reports a disc booted with its patch: the game
     * only then loads the patch's shader list (DATA\SHADERS\SHADERLIST_LOAD_01.XML), which brings the terrain, water and
     * sky shaders of track themes 6 and 7. Without it those tracks drew no ground (a black or blue screen). */
    {   char hp[PLAT_PATH_MAX]; uint32_t attr = 0;
        if (fs_host_path("/dev_hdd0/game/BCUS98167/PARAM.SFO", hp, sizeof hp) && plat_stat(hp, NULL)) attr = 1;
        const char *e = getenv("MNR_BOOT_ATTR"); if (e) attr = (uint32_t)strtoul(e, NULL, 0);   /* override (tests) */
        st_u32(ARG32(1), attr); }
    if (ARG32(2)) { st_u32(ARG32(2), 10 << 20); st_u32(ARG32(2) + 4, (uint32_t)-1); st_u32(ARG32(2) + 8, 0); }   /* hddFree 10 GB */
    if (ARG32(3)) mem_zero(ARG32(3), 32);
    RET(0);
}
/* cellGame state: which content ContentPermit hands back. BootCheck selects the disc; GameDataCheck(type 3)
 * selects /dev_hdd0/game/<dirName> (created by CreateGameData when missing). */
static void cell_game_data_check(ctx_t *c) {   /* (type, dirName, size *) */
    if (ARG32(2)) { st_u32(ARG32(2), 10 << 20); st_u32(ARG32(2) + 4, (uint32_t)-1); st_u32(ARG32(2) + 8, 0); }
    if (ARG32(0) != 3 || !ARG32(1)) {   /* 1 disc, 2 HDD boot game, 3 game data */ snprintf(game_content, sizeof game_content, "/dev_bdvd/PS3_GAME"); RET(0); return; }
    char g[128], hp[PLAT_PATH_MAX];
    snprintf(g, sizeof g, "/dev_hdd0/game/%s", (const char *)gp(ARG32(1)));
    snprintf(game_content, sizeof game_content, "%s", g);
    printf("[game] data check %s\n", g);
    plat_stat_t gst;
    int found = fs_host_path(g, hp, sizeof hp) && plat_stat(hp, &gst) && gst.is_dir;
    RET(found ? 0 : 2);   /* OK / CELL_GAME_RET_NONE */
}
static void game_get_size_kb(ctx_t *c) { if (ARG32(0)) st_u32(ARG32(0), 0); RET(0); }   /* (s32 *sizeKB) */
static void cell_game_content_permit(ctx_t *c) {   /* (char contentInfoPath[128], char usrdirPath[128]) */
    char b[160];
    snprintf(b, sizeof b, "%s/USRDIR", game_content);
    memcpy(gp(ARG32(0)), game_content, strlen(game_content) + 1);
    memcpy(gp(ARG32(1)), b, strlen(b) + 1);
    printf("[game] content permit %s\n", b);
    RET(0);
}
static void cell_game_get_param_int(ctx_t *c) {   /* (id, s32 *value) */
    const char *key = ARG32(0) == 102 ? "PARENTAL_LEVEL" : ARG32(0) == 103 ? "RESOLUTION" : ARG32(0) == 104 ? "SOUND_FORMAT" : "";
    const sfo_entry_t *e = sfo_find(key);
    st_u32(ARG32(1), e ? e->num : 0);
    RET(0);
}
static void cell_game_get_param_string(ctx_t *c) {   /* (id, char *buf, bufsize) */
    uint32_t id = ARG32(0);
    const char *key = id <= 20 ? "TITLE" : id == 100 ? "TITLE_ID" : id == 101 ? "VERSION" : id == 106 ? "APP_VER" : "";
    const sfo_entry_t *e = sfo_find(key);
    const char *s = e ? e->str : "";
    uint32_t cap = ARG32(2);
    if (cap) { size_t n = strlen(s); if (n >= cap) n = cap - 1; memcpy(gp(ARG32(1)), s, n); st_u8(ARG32(1) + (uint32_t)n, 0); }
    RET(0);
}
static void cell_user_info_get_list(ctx_t *c) {   /* (u32 *listNum, CellUserInfoUserList *list, u32 *currentUserId) */
    if (ARG32(0)) st_u32(ARG32(0), 1);
    if (ARG32(1)) { mem_zero(ARG32(1), 16 * 4); st_u32(ARG32(1), 1); }
    if (ARG32(2)) st_u32(ARG32(2), 1);
    RET(0);
}
static void cell_user_info_get_stat(ctx_t *c) {   /* (id, CellUserInfoUserStat {u32 id; char name[64];}) */
    mem_zero(ARG32(1), 4 + 64);
    st_u32(ARG32(1), 1);
    memcpy(gp(ARG32(1) + 4), "Player", 7);
    RET(0);
}
static void np_trophy_create(ctx_t *c) { st_u32(ARG32(0), 1); RET(0); }   /* context / handle id = 1 */
static void np_trophy_space(ctx_t *c) { if (ARG32(2)) st_u64(ARG32(2), 0); RET(0); }   /* (ctx, handle, u64 *reqspace, opt) */
#include "trophy.h"
static void np_trophy_unlock(ctx_t *c) {   /* (ctx, handle, trophyId, SceNpTrophyId *platinumId): trophy.c, trophies.json */
    int plat = -1; uint32_t r = trophy_unlock((int)(int32_t)ARG32(2), &plat);
    if (ARG32(3)) st_u32(ARG32(3), (uint32_t)plat);
    RET(r);
}

/* ------------------------------------------------------------------ more system services */
#include "pcsettings.h"
/* [game] language in pc_settings.ini (the launcher's "Game language"): the PS3 system language to report, if the
 * installed game has its text (DATA/LOCALIZATION/<NAME>.XML on the disc or in the update); -1 = the edition's English.
 * The game has no language menu of its own: it follows the system language. */
static int game_language_id(void) {
    static int id = -2;
    if (id != -2) return id;
    static const struct { const char *name; int ps3; } L[] = {
        {"japanese", 0}, {"french", 2}, {"spanish", 3}, {"german", 4}, {"italian", 5}, {"dutch", 6}, {"portuguese", 7},
        {"russian", 8}, {"korean", 9}, {"chinese", 10}, {"finnish", 12}, {"swedish", 13}, {"danish", 14},
        {"norwegian", 15}, {"polish", 16},
    };
    char want[32]; pcs_get_str("game", "language", "", want, sizeof want);
    for (char *p = want; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    id = -1;
    int known = !want[0] || !strcmp(want, "english");
    for (unsigned i = 0; i < sizeof L / sizeof L[0]; i++) {
        if (strcmp(want, L[i].name)) continue;
        known = 1;
        char up[32], g[160], hp[PLAT_PATH_MAX]; size_t k = 0;
        for (; L[i].name[k] && k < sizeof up - 1; k++) up[k] = (char)(L[i].name[k] - 32);
        up[k] = 0;
        static const char *const where[] = { "/dev_bdvd/PS3_GAME/USRDIR", "/dev_hdd0/game/BCUS98167/USRDIR" };
        for (unsigned w = 0; w < 2 && id < 0; w++) {
            snprintf(g, sizeof g, "%s/DATA/LOCALIZATION/%s.XML", where[w], up);
            FILE *f = fs_host_path(g, hp, sizeof hp) ? fopen(hp, "rb") : NULL;
            if (f) { fclose(f); id = L[i].ps3; }
        }
        if (id < 0) printf("[lang] this game has no %s text: playing in English\n", L[i].name);
        else printf("[lang] game language: %s\n", L[i].name);
    }
    if (!known) printf("[lang] unknown game language '%s': playing in English\n", want);
    return id;
}
static void sysutil_get_param_int(ctx_t *c) {   /* (id, s32 *value) */
    int32_t v = 0;
    switch (ARG32(0)) {
    case 0x111: {   /* LANG: English (US); the European edition English (UK), whose text its 1.11 update adds */
        const sfo_entry_t *id = sfo_find("TITLE_ID");
        v = game_language_id() >= 0 ? game_language_id() : id && !strncmp(id->str, "BCES", 4) ? 18 : 1; break; }
    case 0x112: v = 1; break;   /* ENTER_BUTTON_ASSIGN: cross */
    case 0x114: v = 1; break;   /* DATE_FORMAT: DDMMYYYY */
    case 0x115: v = 1; break;   /* TIME_FORMAT: 24 hour */
    case 0x116: v = 0; break;   /* TIMEZONE (minutes) */
    case 0x117: v = 0; break;   /* SUMMERTIME */
    case 0x121: v = 9; break;   /* GAME_PARENTAL_LEVEL: off */
    case 0x141: v = net_enabled && getenv("MNR_NP_ID") && *getenv("MNR_NP_ID"); break;   /* CURRENT_USER_HAS_NP_ACCOUNT (the online boot flow needs it) */
    }
    st_u32(ARG32(1), (uint32_t)v);
    RET(0);
}
static uint64_t rtc_tick_now(void) {   /* CellRtcTick: microseconds since 0001-01-01 */
    uint64_t t100 = plat_filetime_now();   /* since 1601 */
    return t100 / 10 + 50491123200000000ULL;                                 /* 0001 -> 1601 */
}
static void rtc_get_current_tick(ctx_t *c) { st_u64(ARG32(0), rtc_tick_now()); RET(0); }
static int rtc_leap(uint32_t y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
/* CellRtcDateTime: u16 year, month, day, hour, minute, second; u32 microsecond (16 bytes). */
static uint64_t rtc_date_to_tick(const uint16_t *d) {
    uint32_t y = d[0] ? d[0] : 1, m = d[1] >= 1 && d[1] <= 12 ? d[1] : 1, dd = d[2] ? d[2] : 1;
    static const uint16_t cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    uint64_t days = 365ull * y + (y + 3) / 4 - (y + 99) / 100 + (y + 399) / 400 - 366;   /* y*365-366 == (y-1)*365+leaps */
    days += cum[m - 1] + ((m > 2 && rtc_leap(y)) ? 1 : 0) + dd - 1;
    return d[6] + 1000000ull * (d[5] + 60ull * (d[4] + 60ull * (d[3] + 24ull * days)));
}
static void rtc_tick_to_date(uint64_t t, uint16_t *d) {
    d[6] = (uint16_t)(t % 1000000); t /= 1000000;
    d[5] = (uint16_t)(t % 60); t /= 60;
    d[4] = (uint16_t)(t % 60); t /= 60;
    d[3] = (uint16_t)(t % 24); t /= 24;   /* days since 0001-01-01 */
    uint32_t y = 1;
    while (t >= (rtc_leap(y) ? 366u : 365u)) { t -= rtc_leap(y) ? 366u : 365u; y++; }
    d[0] = (uint16_t)y;
    static const uint8_t md[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint32_t m = 1;
    while (m < 12 && t >= md[m - 1] + (m == 2 && rtc_leap(y))) { t -= md[m - 1] + (m == 2 && rtc_leap(y)); m++; }
    d[1] = (uint16_t)m;
    d[2] = (uint16_t)(t + 1);
}
static void rtc_set_tick(ctx_t *c) {   /* (CellRtcDateTime *date, const CellRtcTick *tick) */
    uint16_t d[7] = {0};
    rtc_tick_to_date(ARG32(1) ? ld_u64(ARG32(1)) : 0, d);
    uint32_t p = ARG32(0);
    if (p) { for (int i = 0; i < 6; i++) st_u16(p + 2u * (uint32_t)i, d[i]); st_u32(p + 12, d[6]); }
    RET(0);
}
static void rtc_utc_to_local(ctx_t *c) {   /* (const CellRtcTick *utc, CellRtcTick *local) */
    if (ARG32(1)) st_u64(ARG32(1), ARG32(0) ? ld_u64(ARG32(0)) : rtc_tick_now());   /* host clock is UTC */
    RET(0);
}
static void rtc_win32_file_time(ctx_t *c) {   /* (const CellRtcDateTime *date, u64 *filetime) */
    uint16_t d[7] = {0};
    uint32_t p = ARG32(0);
    if (p) { for (int i = 0; i < 6; i++) d[i] = ld_u16(p + 2u * (uint32_t)i); d[6] = (uint16_t)ld_u32(p + 12); }
    uint64_t t = rtc_date_to_tick(d);
    if (ARG32(1)) st_u64(ARG32(1), t >= 50491123200000000ULL ? (t - 50491123200000000ULL) * 10 : 0);
    RET(0);
}
static void game_create_game_data(ctx_t *c) {   /* (init*, char tmpContentInfoPath[128], char tmpUsrdirPath[128]) */
    char b[160], hp[PLAT_PATH_MAX];
    if (strncmp(game_content, "/dev_hdd0/game/", 15)) {
        const sfo_entry_t *id = sfo_find("TITLE_ID");
        snprintf(game_content, sizeof game_content, "/dev_hdd0/game/%s", id ? id->str : "BCUS98167");
    }
    snprintf(b, sizeof b, "%s/USRDIR", game_content);   /* created in place (no tmp + rename) */
    if (fs_host_path(b, hp, sizeof hp)) { fs_mkdirs(hp); fsx_mkdir(hp); }
    memcpy(gp(ARG32(1)), game_content, strlen(game_content) + 1);
    memcpy(gp(ARG32(2)), b, strlen(b) + 1);
    printf("[game] create game data %s\n", b);
    RET(0);
}
static void msg_dialog_open(ctx_t *c) {   /* (type, msgString, callback, userData, extParam) */
    printf("[dialog] %s\n", ARG32(1) ? (const char *)gp(ARG32(1)) : "");
    RET(0);
}
/* ------------------------------------------------------------------ cellSaveData (auto save/load)
 * Saves live in hdd0/home/00000001/savedata/<dirName>/ (plus PARAM.BIN: the game's
 * CellSaveDataSystemFileParam, used for the stat callback). The game drives everything through two
 * callbacks: funcStat (sees CellSaveDataStatGet, may set the parameters) and funcFile (asks for one file
 * operation per call until it answers OK_LAST). */
static void call_opd(ctx_t *c, uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2) {   /* call a guest function pointer, keep our registers */
    ctx_t save = *c;
    c->r[3] = a0; c->r[4] = a1; c->r[5] = a2;
    c->r[2] = ld_u32(opd + 4); c->lr = 0;
    c->r[1] -= 256;   /* leave the caller's frame alone */
    dispatch(c, ld_u32(opd), 0);
    *c = save;
}
/* ------------------------------------------------------------------ sysutil events and the on-screen keyboard
 * Events are queued by the HLE (any thread) and delivered to the registered callbacks when the game calls
 * cellSysutilCheckCallback, as the firmware does. The on-screen keyboard (naming a creation, chat) is a box over
 * the game picture typed into with the keyboard: Enter accepts, Esc cancels, Ctrl+V pastes. */
static struct { uint32_t status, param; } sysutil_q[32];
static int sysutil_qn;
static plat_rwlock_t sysutil_qlock = PLAT_RWLOCK_INIT;
static void sysutil_post(uint32_t status, uint32_t param) {
    plat_rwlock_lock(&sysutil_qlock);
    if (sysutil_qn < 32) { sysutil_q[sysutil_qn].status = status; sysutil_q[sysutil_qn].param = param; sysutil_qn++; }
    plat_rwlock_unlock(&sysutil_qlock);
}
static void np_deliver(ctx_t *c);
/* ------------------------------------------------------------------ cellPhotoExport: the game's photos into <MNR>/photos
 * Photo Mode's "Take Photo" encodes a 1280x720 JPEG to /dev_hdd1/MODNATION.JPG (cellJpgEnc), then exports it with
 * Initialize2 / FromFile / Finalize, each answering through its finish callback (result, userdata), which the
 * game waits for: they are delivered from cellSysutilCheckCallback, as on the console. A copy goes to
 * <MNR>/photos/MODNATION.JPG, then "MODNATION (2).JPG" and so on. */
static struct { uint32_t opd, user; int32_t result; } photo_q[8];
static int photo_qn;
static void photo_post(uint32_t opd, uint32_t user, int32_t result) {
    plat_rwlock_lock(&sysutil_qlock);
    if (opd && photo_qn < 8) { photo_q[photo_qn].opd = opd; photo_q[photo_qn].user = user; photo_q[photo_qn].result = result; photo_qn++; }
    plat_rwlock_unlock(&sysutil_qlock);
}
static void photo_deliver(ctx_t *c) {   /* (from cellSysutilCheckCallback) */
    for (;;) {
        plat_rwlock_lock(&sysutil_qlock);
        if (!photo_qn) { plat_rwlock_unlock(&sysutil_qlock); return; }
        uint32_t opd = photo_q[0].opd, user = photo_q[0].user; int32_t r = photo_q[0].result;
        memmove(photo_q, photo_q + 1, --photo_qn * sizeof photo_q[0]);
        plat_rwlock_unlock(&sysutil_qlock);
        call_opd(c, opd, (uint64_t)(int64_t)r, user, 0);
    }
}
/* the next free name in <MNR>/photos for <base>.<ext> (base, then "base (2)", ...); 0 if none */
static int photo_path(const char *base, const char *ext, char *out, size_t cap) {
    char dir[PLAT_PATH_MAX];
    snprintf(dir, sizeof dir, "%s" PSEP "photos", mnr_root_dir()); plat_mkdir(dir);
    for (int n = 1; n < 10000; n++) {
        if (n == 1) snprintf(out, cap, "%s" PSEP "%s.%s", dir, base, ext);
        else snprintf(out, cap, "%s" PSEP "%s (%d).%s", dir, base, n, ext);
        if (!plat_stat(out, NULL)) return 1;
    }
    return 0;
}
/* F12 (photo_shot on the Controls page): the next presented frame at the resolution it was drawn at, without the PC's
 * own overlays (FPS, chat, banners), as <MNR>/photos/MNR yyyy-mm-dd hh-mm-ss.png. The present code (rsx_d3d.c,
 * rsx_vk_present.c) reads the picture back and hands it to photo_save_rgba, which encodes it on its own thread. */
volatile int photo_png_req;
typedef struct { uint8_t *rgba; uint32_t w, h; } photo_job_t;
static int photo_png_thread(void *arg) {
    photo_job_t *j = arg; size_t n = 0;
    uint8_t *png = png_encode(j->rgba, j->w, j->h, 3, &n);
    char base[64], path[PLAT_PATH_MAX]; time_t t = time(NULL); struct tm *tm = localtime(&t);
    strftime(base, sizeof base, "MNR %Y-%m-%d %H-%M-%S", tm);
    FILE *f = png && photo_path(base, "png", path, sizeof path) ? fopen(path, "wb") : NULL;
    if (f) { fwrite(png, 1, n, f); fclose(f); printf("[photo] saved %s (%ux%u)\n", path, j->w, j->h); }
    else printf("[photo] can't save the %ux%u picture\n", j->w, j->h);
    free(png); free(j->rgba); free(j);
    return 0;
}
void photo_save_rgba(uint8_t *rgba, uint32_t w, uint32_t h) {   /* takes rgba (malloc'd, R,G,B,A rows top down) */
    photo_job_t *j = malloc(sizeof *j);
    if (!j) { free(rgba); return; }
    j->rgba = rgba; j->w = w; j->h = h;
    if (!plat_thread_create(NULL, photo_png_thread, j, 0, 0)) photo_png_thread(j);
}
static void photo_export_init(ctx_t *c) {   /* (version, funcFinish, userdata) */
    photo_post(ARG32(1), ARG32(2), 0); RET(0);
}
static void photo_export_from_file(ctx_t *c) {   /* (srcHddDir, srcHddFile, CellPhotoExportSetParam *, funcFinish, userdata) */
    char g[600], src[PLAT_PATH_MAX], dst[PLAT_PATH_MAX]; int32_t r = (int32_t)0x8002c201;   /* a failure (CELL_PHOTO_EXPORT_UTIL_ERROR_BUSY) */
    snprintf(g, sizeof g, "%s/%s", ARG32(0) ? (const char *)gp(ARG32(0)) : "", ARG32(1) ? (const char *)gp(ARG32(1)) : "");
    const char *name = ARG32(1) ? (const char *)gp(ARG32(1)) : "PHOTO.JPG", *dot = strrchr(name, '.');
    char base[128]; size_t bl = dot ? (size_t)(dot - name) : strlen(name); if (bl >= sizeof base) bl = sizeof base - 1;
    memcpy(base, name, bl); base[bl] = 0;
    FILE *in = fs_host_path(g, src, sizeof src) ? fopen(src, "rb") : NULL, *out = NULL;
    if (in && photo_path(base, dot ? dot + 1 : "JPG", dst, sizeof dst) && (out = fopen(dst, "wb"))) {
        char buf[65536]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
        fclose(out); r = 0;
        printf("[photo] saved %s\n", dst);
    } else printf("[photo] can't export %s\n", g);
    if (in) fclose(in);
    photo_post(ARG32(3), ARG32(4), r); RET(0);
}
static void photo_export_finalize(ctx_t *c) {   /* (funcFinish, userdata) */
    photo_post(ARG32(0), ARG32(1), 0); RET(0);
}
static void cell_sysutil_check_callback(ctx_t *c) {
    for (;;) {
        uint32_t st, pa;
        plat_rwlock_lock(&sysutil_qlock);
        if (!sysutil_qn) { plat_rwlock_unlock(&sysutil_qlock); break; }
        st = sysutil_q[0].status; pa = sysutil_q[0].param;
        memmove(sysutil_q, sysutil_q + 1, --sysutil_qn * sizeof sysutil_q[0]);
        plat_rwlock_unlock(&sysutil_qlock);
        printf("[sysutil] event 0x%04x\n", st);
        for (int i = 0; i < 4; i++) if (sysutil_cb[i][0]) call_opd(c, sysutil_cb[i][0], st, pa, sysutil_cb[i][1]);
    }
    np_deliver(c);
    photo_deliver(c);
    RET(0);
}

#define OSK_LOADED 0x0502
#define OSK_FINISHED 0x0503
#define OSK_UNLOADED 0x0504
#define OSK_INPUT_CANCELED 0x0506
static struct { volatile long open; int result; uint32_t limit; uint16_t title[256], text[512]; } osk;
/* UTF-16 text (the guest's, and what the overlay draws): wchar_t is 4 bytes on Linux, so plain 16-bit units */
static size_t u16len(const uint16_t *s) { size_t n = 0; while (s[n]) n++; return n; }
static void u16ncpy(uint16_t *d, const uint16_t *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; }
static void u16_to_utf8(const uint16_t *s, char *out, size_t cap) {   /* (log output) */
    size_t o = 0;
    for (; *s && o + 4 < cap; s++) {
        uint32_t ch = *s;
        if (ch >= 0xD800 && ch < 0xDC00 && s[1] >= 0xDC00 && s[1] < 0xE000) { ch = 0x10000 + ((ch - 0xD800) << 10) + (s[1] - 0xDC00); s++; }
        if (ch < 0x80) out[o++] = (char)ch;
        else if (ch < 0x800) { out[o++] = (char)(0xC0 | ch >> 6); out[o++] = (char)(0x80 | (ch & 63)); }
        else if (ch < 0x10000) { out[o++] = (char)(0xE0 | ch >> 12); out[o++] = (char)(0x80 | (ch >> 6 & 63)); out[o++] = (char)(0x80 | (ch & 63)); }
        else { out[o++] = (char)(0xF0 | ch >> 18); out[o++] = (char)(0x80 | (ch >> 12 & 63)); out[o++] = (char)(0x80 | (ch >> 6 & 63)); out[o++] = (char)(0x80 | (ch & 63)); }
    }
    out[o] = 0;
}
/* The text entry is drawn over the game picture (rsx_d3d.c, osk_overlay) and typed into the game window (present.c,
 * osk_key): a separate Windows text box stayed hidden behind the game in fullscreen. */
static volatile long osk_typing;   /* accepting keys */
static plat_rwlock_t osk_lock = PLAT_RWLOCK_INIT;
static void osk_finish(int result) {
    plat_rwlock_lock(&osk_lock);
    int was = osk_typing; osk_typing = 0; osk.result = result;
    plat_rwlock_unlock(&osk_lock);
    if (!was) return;
    printf("[osk] %s\n", result ? "canceled" : "entered");
    if (result) sysutil_post(OSK_INPUT_CANCELED, 0);
    sysutil_post(OSK_FINISHED, 0);
}
int osk_overlay(uint16_t *title, size_t tcap, uint16_t *text, size_t xcap) {   /* (render thread) 1 while typing, with the texts */
    static const uint16_t enter_text[] = {'E', 'n', 't', 'e', 'r', ' ', 't', 'e', 'x', 't', 0};
    if (!osk_typing) return 0;
    plat_rwlock_lock_shared(&osk_lock);
    u16ncpy(title, osk.title[0] ? osk.title : enter_text, tcap - 1); title[tcap - 1] = 0;
    u16ncpy(text, osk.text, xcap - 1); text[xcap - 1] = 0;
    plat_rwlock_unlock_shared(&osk_lock);
    return 1;
}
enum { OSK_WM_KEYDOWN = 0x0100, OSK_WM_CHAR = 0x0102, OSK_VK_RETURN = 0x0D, OSK_VK_ESCAPE = 0x1B };   /* the Win32 values, kept as the input backends' contract */
int osk_active(void) { return osk_typing != 0; }   /* the text entry is open: the window backend starts text input */
int osk_key(unsigned msg, unsigned wp) {   /* (window thread) WM_CHAR / WM_KEYDOWN; 1 when taken */
    if (!osk_typing) return 0;
    if (msg == OSK_WM_KEYDOWN) {
        if (wp == OSK_VK_RETURN) { osk_finish(0); return 1; }
        if (wp == OSK_VK_ESCAPE) { osk_finish(1); return 1; }
#ifndef _WIN32   /* Ctrl+V: the SDL clipboard (present_sdl.c; this runs on its window thread) */
        if (wp == 'V' && present_sdl_ctrl_down()) {
            uint16_t clip[1024]; int cn = present_sdl_clipboard_utf16(clip, 1024);
            if (cn > 0) {
                plat_rwlock_lock(&osk_lock);
                size_t n = u16len(osk.text), lim = osk.limit ? osk.limit : 511;
                for (const uint16_t *t = clip; *t && n < lim; t++) if (*t >= 32) osk.text[n++] = *t;
                osk.text[n] = 0;
                plat_rwlock_unlock(&osk_lock);
            }
            return 1;
        }
#else
        if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) && OpenClipboard(NULL)) {   /* Ctrl+V */
            HANDLE h = GetClipboardData(CF_UNICODETEXT); const WCHAR *t = h ? GlobalLock(h) : NULL;
            if (t) {
                plat_rwlock_lock(&osk_lock);
                size_t n = u16len(osk.text), lim = osk.limit ? osk.limit : 511;
                for (; *t && n < lim; t++) if (*t >= 32) osk.text[n++] = *t;
                osk.text[n] = 0;
                plat_rwlock_unlock(&osk_lock);
                GlobalUnlock(h);
            }
            CloseClipboard(); return 1;
        }
#endif
        return 1;   /* nothing reaches the game's keyboard controls while typing */
    }
    if (msg == OSK_WM_CHAR) {
        plat_rwlock_lock(&osk_lock);
        size_t n = u16len(osk.text), lim = osk.limit ? osk.limit : 511;
        if (wp == 8) { if (n) osk.text[n - 1] = 0; }
        else if (wp == 0x7F) { while (n && osk.text[n - 1] == ' ') n--; while (n && osk.text[n - 1] != ' ') n--; osk.text[n] = 0; }   /* Ctrl+Backspace: a word */
        else if (wp >= 32 && n < lim) { osk.text[n] = (uint16_t)wp; osk.text[n + 1] = 0; }
        plat_rwlock_unlock(&osk_lock);
        return 1;
    }
    return 0;
}
static int osk_thread(void *p) {
    (void)p;
    {   /* MNR_OSK_AUTO (tests): entered at once - the game's suggested text, or this text when not empty */
        const char *e = getenv("MNR_OSK_AUTO");
        if (e) {
            plat_sleep_ms(500);
            if (*e) plat_utf8_to_utf16(e, osk.text, 512);
            char shown[1600]; u16_to_utf8(osk.text, shown, sizeof shown);
            printf("[osk] entered automatically: %s\n", shown);
            osk_finish(0);
            return 0;
        }
    }
#ifdef _WIN32   /* TODO(linux): SDL backend (step 3.x) */
    if (rsx_window) SetForegroundWindow(rsx_window);   /* the keys go to the game window */
#endif
    return 0;
}
static void be_wstr_in(uint32_t a, uint16_t *out, size_t cap) {   /* guest big-endian UTF-16 -> host */
    size_t i = 0;
    if (a) for (; i + 1 < cap; i++) { uint16_t ch = ld_u16(a + 2 * (uint32_t)i); if (!ch) break; out[i] = ch; }
    out[i] = 0;
}
static void osk_load_async(ctx_t *c) {   /* (container, CellOskDialogParam*, CellOskDialogInputFieldInfo* {u16 *message, u16 *init_text, u32 limit_length}) */
    if (PLAT_ATOMIC_XCHG(&osk.open, 1)) { RET(0x8002b502); return; }   /* CELL_OSKDIALOG_ERROR_IME_ALREADY_IN_USE */
    uint32_t f = ARG32(2);
    be_wstr_in(f ? ld_u32(f) : 0, osk.title, 256);
    be_wstr_in(f ? ld_u32(f + 4) : 0, osk.text, 512);
    osk.limit = f ? ld_u32(f + 8) : 0; if (osk.limit > 511) osk.limit = 511;
    osk.result = 1; osk_typing = 1;
    sysutil_post(OSK_LOADED, 0);
    plat_thread_create(NULL, osk_thread, NULL, 0, 0);
    RET(0);
}
static void osk_unload_async(ctx_t *c) {   /* (CellOskDialogCallbackReturnParam* {s32 result, s32 numCharsResultString, u16 *pResultString}) */
    uint32_t o = ARG32(0);
    if (o) {
        uint32_t s = ld_u32(o + 8); size_t n = u16len(osk.text);
        if (osk.limit && n > osk.limit) n = osk.limit;
        st_u32(o, (uint32_t)(osk.result ? 1 : n ? 0 : 3));   /* OK / CANCELED / NO_INPUT_TEXT */
        st_u32(o + 4, osk.result ? 0 : (uint32_t)n);
        if (s) { for (size_t i = 0; i < n && !osk.result; i++) st_u16(s + 2 * (uint32_t)i, osk.text[i]); st_u16(s + 2 * (uint32_t)(osk.result ? 0 : n), 0); }
    }
    osk.open = 0;
    sysutil_post(OSK_UNLOADED, 0);
    RET(0);
}
static void osk_abort(ctx_t *c) { osk_finish(1); RET(0); }

/* ------------------------------------------------------------------ a save imported from a PS3 (the launcher's Save
 * profiles > Import PS3 save): its game files are still encrypted as the console wrote them (protected files), with their
 * keys in PARAM.PFD, which the launcher puts in <save>/PS3IMPORT/. On a PS3 the system decrypts protected files with the
 * secure file ID the game passes in each file operation; here the first operation that carries it decrypts every file
 * PARAM.PFD lists, in place, once. The scheme (as public save tools such as Apollo and pfdtool do it):
 *  - hash key: the secure file ID with the bytes 11, 15, 14, 10 inserted at 1, 2, 5 and 8 (20 bytes);
 *  - each file's entry holds HMAC-SHA1(hash key, the encrypted file): checked first, so a wrong ID or a damaged file
 *    changes nothing;
 *  - the entry's key (64 bytes) is AES-128-CBC encrypted with the PS3's public "syscon manager" key, the IV being the
 *    hash key's first 16 bytes; the file key is its first 16 bytes;
 *  - the file is AES-128 per 16-byte block i: plain = AES_dec(key, block) ^ AES_enc(key, counter), the counter being
 *    i big endian then 8 zero bytes; PARAM.PFD has the real size (the last block is padded, not with zeros).
 * The encrypted originals and PARAM.PFD are kept in PS3IMPORT (renamed PARAM.PFD.used): the folder is not listed to
 * the game. */
#include "fwaes.h"
#define PS3_IMPORT_DIR "PS3IMPORT"
static const uint8_t pfd_syscon_key[16] = { 0xd4, 0x13, 0xb8, 0x96, 0x63, 0xe1, 0xfe, 0x9f, 0x75, 0x14, 0x3d, 0x3b, 0xb4, 0x56, 0x52, 0x74 };   /* public PS3 key (Apollo / pfdtool) */
static uint64_t be64p(const uint8_t *p) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | p[i]; return v; }

/* SHA-1 (FIPS 180-4) and HMAC-SHA1, only for checking imported files */
typedef struct { uint32_t h[5]; uint64_t n; uint8_t b[64]; } sha1_t;
static uint32_t rol32(uint32_t x, int s) { return x << s | x >> (32 - s); }
static void sha1_block(sha1_t *s, const uint8_t *p) {
    uint32_t w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1_init(sha1_t *s) { static const uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}; memcpy(s->h, h, sizeof h); s->n = 0; }
static void sha1_add(sha1_t *s, const uint8_t *p, size_t len) {
    while (len--) { s->b[s->n++ % 64] = *p++; if (s->n % 64 == 0) sha1_block(s, s->b); }
}
static void sha1_end(sha1_t *s, uint8_t out[20]) {
    uint64_t bits = s->n * 8; uint8_t pad = 0x80, z = 0, l[8];
    sha1_add(s, &pad, 1);
    while (s->n % 64 != 56) sha1_add(s, &z, 1);
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_add(s, l, 8);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}
static void hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *d, size_t len, uint8_t out[20]) {
    uint8_t k[64] = {0}, ipad[64], opad[64], in[20]; sha1_t s;
    if (klen > 64) { sha1_init(&s); sha1_add(&s, key, klen); sha1_end(&s, k); } else memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    sha1_init(&s); sha1_add(&s, ipad, 64); sha1_add(&s, d, len); sha1_end(&s, in);
    sha1_init(&s); sha1_add(&s, opad, 64); sha1_add(&s, in, 20); sha1_end(&s, out);
}

typedef struct { char name[66]; uint8_t key[64]; uint8_t hash[20]; uint64_t size; } pfd_entry_t;
/* the protected files PARAM.PFD lists (PARAM.SFO left out); -1 when there is no pending import or it is damaged */
static int ps3_pfd_read(const char *hdir, pfd_entry_t *out, int max) {
    char p[PLAT_PATH_MAX];
    snprintf(p, sizeof p, "%s" PSEP PS3_IMPORT_DIR PSEP "PARAM.PFD", hdir); fs_ci_resolve(p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    static uint8_t b[65536];
    size_t n = fread(b, 1, sizeof b, f); fclose(f);
    if (n < 0x78 || be64p(b) != 0x50464442 || (be64p(b + 8) != 3 && be64p(b + 8) != 4)) return -1;
    uint64_t cap = be64p(b + 0x60), res = be64p(b + 0x68);
    if (cap > 1024 || res > 1024 || 0x78 + cap * 8 + res * 272 > n) return -1;
    const uint8_t *et = b + 0x78 + cap * 8;
    int cnt = 0, guard = 0;
    for (uint64_t h = 0; h < cap; h++)   /* each hash bucket chains its entries through their first u64 (res ends it) */
        for (uint64_t idx = be64p(b + 0x78 + h * 8); idx < res && guard++ < 1024; idx = be64p(et + idx * 272)) {
            const uint8_t *e = et + idx * 272;
            char name[66]; memcpy(name, e + 8, 65); name[65] = 0;
            if (!name[0] || !strcmp(name, "PARAM.SFO")) continue;
            if (strchr(name, '/') || strchr(name, '\\') || strstr(name, "..") || cnt >= max) return -1;
            memcpy(out[cnt].name, name, sizeof name); memcpy(out[cnt].key, e + 80, 64); memcpy(out[cnt].hash, e + 144, 20);
            out[cnt].size = be64p(e + 264);
            if (out[cnt].size > (16u << 20)) return -1;
            cnt++;
        }
    return cnt;
}
/* A pending import's real size of <name> (the files on disk are padded to 16 bytes): 1 and *size when PARAM.PFD lists it */
static int ps3_pending_size(const char *hdir, const char *name, uint64_t *size) {
    pfd_entry_t e[32]; int n = ps3_pfd_read(hdir, e, 32);
    for (int i = 0; i < n; i++) if (!plat_stricmp(e[i].name, name)) { *size = e[i].size; return 1; }
    return 0;
}
static void ps3_decrypt(const uint8_t key[16], uint8_t *d, size_t len) {
    fw_aes_t a; fw_aes_setkey(&a, key, 128);
    for (size_t i = 0; i < len / 16; i++) {
        uint8_t ctr[16] = {0}, k[16];
        for (int j = 0; j < 8; j++) ctr[j] = (uint8_t)((uint64_t)i >> (56 - 8 * j));
        fw_aes_encrypt_block(&a, ctr, k);
        fw_aes_decrypt_block(&a, d + i * 16, d + i * 16);
        for (int j = 0; j < 16; j++) d[i * 16 + j] ^= k[j];
    }
}
/* 1 decrypted now, 0 nothing to do, -1 failed (left as it was) */
static int ps3_import(const char *hdir, const uint8_t sfid[16], int log) {
    (void)log;
    pfd_entry_t e[32]; int n = ps3_pfd_read(hdir, e, 32);
    if (n <= 0) return 0;
    static const uint8_t zero[16];
    if (!memcmp(sfid, zero, 16)) { printf("[savedata] imported PS3 save: the game gave no secure file ID, can't decrypt it\n"); return -1; }
    uint8_t hk[20];
    for (int i = 0, j = 0; i < 20; i++) hk[i] = i == 1 ? 11 : i == 2 ? 15 : i == 5 ? 14 : i == 8 ? 10 : sfid[j++];
    uint8_t *data[32] = {0}; size_t len[32] = {0}; int ok = 1;
    char p[PLAT_PATH_MAX];
    for (int i = 0; i < n && ok; i++) {   /* read and check them all first */
        snprintf(p, sizeof p, "%s" PSEP "%s", hdir, e[i].name); fs_ci_resolve(p, sizeof p);
        FILE *f = fopen(p, "rb");
        if (!f) { printf("[savedata] imported PS3 save: %s is missing\n", e[i].name); ok = 0; break; }
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz % 16 || (uint64_t)sz < e[i].size || (uint64_t)sz - e[i].size >= 16) { fclose(f); printf("[savedata] imported PS3 save: %s has the wrong size\n", e[i].name); ok = 0; break; }
        len[i] = (size_t)sz; data[i] = malloc(len[i]);
        if (!data[i] || fread(data[i], 1, len[i], f) != len[i]) ok = 0;
        fclose(f);
        uint8_t h[20];
        if (ok) { hmac_sha1(hk, 20, data[i], len[i], h); if (memcmp(h, e[i].hash, 20)) { printf("[savedata] imported PS3 save: %s doesn't match PARAM.PFD (another game's save, or damaged)\n", e[i].name); ok = 0; } }
    }
    int done = 0;
    if (ok) {
        char orig[PLAT_PATH_MAX], tmp[PLAT_PATH_MAX];
        done = 1;
        for (int i = 0; i < n; i++) {
            uint8_t ek[64]; memcpy(ek, e[i].key, 64);
            fw_aes_cbc_decrypt(pfd_syscon_key, 128, hk, ek, 64);
            ps3_decrypt(ek, data[i], len[i]);
            snprintf(p, sizeof p, "%s" PSEP "%s", hdir, e[i].name); fs_ci_resolve(p, sizeof p);
            snprintf(tmp, sizeof tmp, "%s.dec", p);
            snprintf(orig, sizeof orig, "%s" PSEP PS3_IMPORT_DIR PSEP "%s", hdir, e[i].name);
            FILE *f = fopen(tmp, "wb"); fs_ci_changed(tmp);
            if (!f || fwrite(data[i], 1, (size_t)e[i].size, f) != (size_t)e[i].size) { if (f) fclose(f); printf("[savedata] imported PS3 save: can't write %s\n", tmp); done = 0; break; }
            fclose(f);
        }
        for (int i = 0; i < n; i++) {   /* all written: swap them in (or take the .dec files away again) */
            snprintf(p, sizeof p, "%s" PSEP "%s", hdir, e[i].name); fs_ci_resolve(p, sizeof p);
            snprintf(tmp, sizeof tmp, "%s.dec", p);
            snprintf(orig, sizeof orig, "%s" PSEP PS3_IMPORT_DIR PSEP "%s", hdir, e[i].name);
            if (!done) { remove(tmp); fs_ci_changed(tmp); continue; }
            fsx_rename(p, orig);   /* keep the encrypted original */
            fsx_rename(tmp, p);
        }
        if (done) {
            char pfd[PLAT_PATH_MAX], used[PLAT_PATH_MAX];
            snprintf(pfd, sizeof pfd, "%s" PSEP PS3_IMPORT_DIR PSEP "PARAM.PFD", hdir); fs_ci_resolve(pfd, sizeof pfd);
            snprintf(used, sizeof used, "%s" PSEP PS3_IMPORT_DIR PSEP "PARAM.PFD.used", hdir);
            fsx_rename(pfd, used);
            printf("[savedata] imported PS3 save: decrypted %d files\n", n);
        }
    }
    for (int i = 0; i < n; i++) free(data[i]);
    return done ? 1 : -1;
}

#define SD_PARAM_SIZE 1552   /* CellSaveDataSystemFileParam */
static int savedata_log = -1;
static void save_data_auto(ctx_t *c, int save, uint32_t dir_name, uint32_t setbuf, uint32_t fstat, uint32_t ffile, uint32_t userdata) {
    if (savedata_log < 0) savedata_log = getenv("MNR_SAVEDATA_LOG") != NULL;
    char gdir[128], hdir[PLAT_PATH_MAX], hp[PLAT_PATH_MAX];
    snprintf(gdir, sizeof gdir, "/dev_hdd0/home/00000001/savedata/%s", (const char *)gp(dir_name));
    if (!fs_host_path(gdir, hdir, sizeof hdir)) { RET(0x8002b402); return; }
    {   /* MNR_SAVEDATA_DIR=<host folder>: keep saves there instead (test runs leave the player's save alone) */
        const char *sd = getenv("MNR_SAVEDATA_DIR");
        if (sd) { plat_mkdir(sd); snprintf(hdir, sizeof hdir, "%s" PSEP "%s", sd, (const char *)gp(dir_name)); fs_ci_resolve(hdir, sizeof hdir); }
    }
    plat_stat_t hst;
    int exists = plat_stat(hdir, &hst) && hst.is_dir;
    if (savedata_log) printf("[savedata] auto%s %s (%s)\n", save ? "save" : "load", gdir, exists ? "exists" : "new");
    if (!save && !exists) { RET(0x8002b40b); return; }   /* CELL_SAVEDATA_ERROR_NODATA */
    static uint32_t blk;   /* result 32 | statGet 1704 | statSet 16 | fileGet 68 | fileSet 48 | file names */
    if (!blk) blk = gmalloc(0x1000);
    uint32_t res = blk, sget = blk + 0x40, sset = blk + 0x700, fget = blk + 0x740, fset = blk + 0x7C0;
    mem_zero(blk, 0x1000);
    st_u32(res + 16, userdata);
    /* stat: free space, new-data flag, directory name, stored parameters, file list */
    st_u32(sget, 10 * 1024 * 1024);
    st_u32(sget + 4, !exists);
    memcpy(gp(sget + 8 + 24), gp(dir_name), strnlen((const char *)gp(dir_name), 31));
    snprintf(hp, sizeof hp, "%s" PSEP "PARAM.BIN", hdir); fs_ci_resolve(hp, sizeof hp);
    FILE *pf = fopen(hp, "rb");
    if (pf) {   /* (a read of this size goes from the kernel straight into guest memory: bracketed, see cell_fs_read) */
        plat_ww_external_begin(gp(sget + 64), SD_PARAM_SIZE);
        size_t got = fread(gp(sget + 64), 1, SD_PARAM_SIZE, pf); fclose(pf);
        plat_ww_mark(gp(sget + 64), got);
    }
    uint32_t list_max = setbuf ? ld_u32(setbuf + 4) : 0, list = setbuf ? ld_u32(setbuf + 36) : 0, nfiles = 0, nlist = 0;
    uint64_t total = 0;
    if (exists) {
        plat_dirent_t fd;
        fs_dir_t *h = fs_dir_open(hdir, NULL);   /* (the order shows in the file list the game gets) */
        if (h) {
            while (fs_dir_next(h, &fd)) {
                if (fd.is_dir || !plat_stricmp(fd.name, "PARAM.BIN")) continue;
                nfiles++; total += (uint32_t)fd.size;   /* nFileSizeLow */
                uint64_t real;   /* an imported PS3 save not yet decrypted: the files' sizes without their padding */
                if (ps3_pending_size(hdir, fd.name, &real)) { total -= (uint32_t)fd.size; total += real; fd.size = real; }
                if (list && nlist < list_max && strlen(fd.name) < 13) {   /* CellSaveDataFileStat {type, pad, u64 size, 3 times, name[13]} = 56 bytes */
                    uint32_t e = list + 56 * nlist++;
                    mem_zero(e, 56);
                    st_u64(e + 8, (uint32_t)fd.size);
                    memcpy(gp(e + 40), fd.name, strlen(fd.name));
                }
            }
            fs_dir_close(h);
        }
    }
    st_u32(sget + 1620, (uint32_t)((total + 1023) / 1024));
    st_u32(sget + 1628, nfiles); st_u32(sget + 1632, nlist); st_u32(sget + 1636, list);
    call_opd(c, fstat, res, sget, sset);
    int32_t r = (int32_t)ld_u32(res);
    if (savedata_log) printf("[savedata]   stat callback -> %d\n", r);
    if (r < 0) { RET(0x8002b401); return; }   /* CELL_SAVEDATA_ERROR_CBRESULT */
    if (save) {
        fsx_mkdir(hdir);   /* parent folders: created by fs_host_path users below */
        if (!plat_stat(hdir, NULL)) { fs_mkdirs(hdir); fsx_mkdir(hdir); }
        uint32_t param = ld_u32(sset);
        if (param) { snprintf(hp, sizeof hp, "%s" PSEP "PARAM.BIN", hdir); fs_ci_resolve(hp, sizeof hp); FILE *f = fopen(hp, "wb"); fs_ci_changed(hp); if (f) { fwrite(gp(param), 1, SD_PARAM_SIZE, f); fclose(f); } }
    }
    if (r == 1 || r == 2) { RET(0); return; }   /* OK_LAST(_NOCONFIRM): no file operations */
    mem_zero(fget, 0x80);   /* fileGet.excSize reports the previous operation to the next callback: don't clear it per call */
    for (int it = 0; it < 4096; it++) {
        mem_zero(fset, 48);
        call_opd(c, ffile, res, fget, fset);
        r = (int32_t)ld_u32(res);
        if (r < 0) { if (savedata_log) printf("[savedata]   file callback -> %d\n", r); RET(0x8002b401); return; }
        if (r == 1 || r == 2) break;
        uint32_t op = ld_u32(fset), type = ld_u32(fset + 8), nm = ld_u32(fset + 28), off = ld_u32(fset + 32), size = ld_u32(fset + 36);
        uint32_t bufsize = ld_u32(fset + 40), buf = ld_u32(fset + 44);
        static const char *fixed[] = {NULL, NULL, "ICON0.PNG", "ICON1.PAM", "PIC1.PNG", "SND0.AT3"};
        /* content files (ICON0, ICON1, PIC1, SND0) have fixed names whatever the game passes: MNR names its icon
         * "ICONS/ICON0.PNG", and refusing that ended every save before UP-OPS/UP-CREA ("corrupt save" on the next load) */
        const char *name = type >= 2 && type < 6 ? fixed[type] : nm ? (const char *)gp(nm) : NULL;
        if (!name || strchr(name, '/') || strchr(name, '\\') || strstr(name, "..")) { RET(0x8002b402); return; }
        if (type == 0 && exists) {   /* a protected file (CELL_SAVEDATA_FILETYPE_SECUREFILE): the operation carries the game's secure
                                      * file ID, which opens an imported PS3 save (once) */
            static char tried[PLAT_PATH_MAX];
            if (strcmp(tried, hdir)) { snprintf(tried, sizeof tried, "%s", hdir); ps3_import(hdir, gp(fset + 12), savedata_log); }
        }
        snprintf(hp, sizeof hp, "%s" PSEP "%s", hdir, name); fs_ci_resolve(hp, sizeof hp);
        uint32_t done = 0;
        if (op == 0) {   /* READ */
            FILE *f = fopen(hp, "rb");
            if (!f) {   /* as the firmware does (and RPCS3): a missing file ends the operation with FAILURE, no further callbacks */
                if (savedata_log) printf("[savedata]   read %s: no such file -> CELL_SAVEDATA_ERROR_FAILURE\n", name);
                RET(0x8002b407); return;
            }
            fseek(f, off, SEEK_SET);
            plat_ww_external_begin(gp(buf), size < bufsize ? size : bufsize);
            done = (uint32_t)fread(gp(buf), 1, size < bufsize ? size : bufsize, f); fclose(f); plat_ww_mark(gp(buf), done);
        } else if (op == 1 || op == 3) {   /* WRITE (truncating), WRITE_NOTRUNC */
            if (!save) { RET(0x8002b402); return; }
            FILE *f = fopen(hp, op == 1 ? "wb" : "r+b");
            if (!f && op == 3) f = fopen(hp, "wb");
            fs_ci_changed(hp);
            if (f) { fseek(f, off, SEEK_SET); done = (uint32_t)fwrite(gp(buf), 1, size, f); fclose(f); }
        } else if (op == 2) {   /* DELETE */
            if (save) fsx_remove(hp);
        }
        st_u32(fget, done);
        if (savedata_log) printf("[savedata]   %s %s: %u bytes\n", op == 0 ? "read" : op == 2 ? "delete" : "write", name, done);
    }
    RET(0);
}
/* (version, userId, dirName, errDialog, setBuf, funcStat, funcFile, container, userdata on the stack) */
static void save_data_user_auto_save(ctx_t *c) { save_data_auto(c, 1, ARG32(2), ARG32(4), ARG32(5), ARG32(6), (uint32_t)ld_u64((uint32_t)c->r[1] + 112)); }
static void save_data_user_auto_load(ctx_t *c) { save_data_auto(c, 0, ARG32(2), ARG32(4), ARG32(5), ARG32(6), (uint32_t)ld_u64((uint32_t)c->r[1] + 112)); }
/* (version, dirName, errDialog, setBuf, funcStat, funcFile, container, userdata) */
static void save_data_auto_save2(ctx_t *c) { save_data_auto(c, 1, ARG32(1), ARG32(3), ARG32(4), ARG32(5), ARG32(7)); }
static void save_data_auto_load2(ctx_t *c) { save_data_auto(c, 0, ARG32(1), ARG32(3), ARG32(4), ARG32(5), ARG32(7)); }

/* ------------------------------------------------------------------ PSN (NP) sign-in
 * Offline unless MNR_NET=1 and MNR_NP_ID (the online name) are set. Online, the game asks for an NP ticket (the
 * signed proof of identity it hands to its servers); tickets come from the launcher, which signs in to RPCN with
 * the player's own account (MNR_NP_HELPER=host:port answers "GET /ticket?service=<id>&cookie=<hex>" with the
 * ticket bytes), or from a file (MNR_NP_TICKET). Results reach the game through its manager callback, run from
 * cellSysutilCheckCallback as on the console. */
static int np_online(void) { static int id = -1; if (id < 0) { const char *e = getenv("MNR_NP_ID"); id = e && *e; } return net_enabled && id; }
static uint32_t np_cb, np_cb_arg;
static struct { int32_t event, result; } np_q[16];
static int np_qn;
static uint8_t *np_ticket; static int np_ticket_len;
static void np_post(int32_t event, int32_t result) {
    plat_rwlock_lock(&sysutil_qlock);
    if (np_qn < 16) { np_q[np_qn].event = event; np_q[np_qn].result = result; np_qn++; }
    plat_rwlock_unlock(&sysutil_qlock);
}
/* sceNpBasic's handler and its queued calls (the friends block below) */
static struct { int32_t event, ret; uint32_t req; } npb_calls[64]; static int npb_ncalls;
static uint32_t npb_handler, npb_arg;
static int npb_log(void) { static int on = -1; if (on < 0) on = getenv("MNR_NP_LOG") != NULL || getenv("MNR_NET_LOG") != NULL; return on; }
static void np_deliver(ctx_t *c) {   /* (from cellSysutilCheckCallback) */
    for (;;) {
        int32_t ev, re;
        plat_rwlock_lock(&sysutil_qlock);
        if (!np_qn) { plat_rwlock_unlock(&sysutil_qlock); break; }
        ev = np_q[0].event; re = np_q[0].result;
        memmove(np_q, np_q + 1, --np_qn * sizeof np_q[0]);
        plat_rwlock_unlock(&sysutil_qlock);
        printf("[np] manager event %d result 0x%x\n", ev, re);
        if (np_cb) call_opd(c, np_cb, (uint64_t)(int64_t)ev, (uint64_t)(int64_t)re, np_cb_arg);
    }
    for (;;) {   /* sceNpBasic events: handler(s32 event, s32 retCode, u32 reqId, void *arg) */
        int32_t ev, re; uint32_t rq;
        plat_rwlock_lock(&sysutil_qlock);
        if (!npb_ncalls) { plat_rwlock_unlock(&sysutil_qlock); break; }
        ev = npb_calls[0].event; re = npb_calls[0].ret; rq = npb_calls[0].req;
        memmove(npb_calls, npb_calls + 1, --npb_ncalls * sizeof npb_calls[0]);
        plat_rwlock_unlock(&sysutil_qlock);
        if (npb_log()) printf("[np] basic event %d result %d\n", ev, re);
        if (npb_handler) {
            ctx_t save = *c;
            c->r[3] = (uint64_t)(int64_t)ev; c->r[4] = (uint64_t)(int64_t)re; c->r[5] = rq; c->r[6] = npb_arg;
            c->r[2] = ld_u32(npb_handler + 4); c->lr = 0; c->r[1] -= 256;
            dispatch(c, ld_u32(npb_handler), 0);
            *c = save;
        }
    }
}
static void np_manager_register_callback(ctx_t *c) {
    np_cb = ARG32(0); np_cb_arg = ARG32(1);
    if (np_online()) np_post(3, 0);   /* SCE_NP_MANAGER_STATUS_ONLINE */
    RET(0);
}
static void np_manager_unregister_callback(ctx_t *c) { np_cb = 0; RET(0); }
static void np_manager_get_status(ctx_t *c) { st_u32(ARG32(0), np_online() ? 3 : (uint32_t)-1); RET(0); }   /* ONLINE / OFFLINE */
#define NP_ERR_OFFLINE 0x80550006   /* SCE_NP_ERROR_INVALID_STATE */
static void np_fill_online_id(uint32_t a) {   /* SceNpOnlineId {char data[16]; char term; char dummy[3]} */
    mem_zero(a, 20);
    const char *id = getenv("MNR_NP_ID");
    if (id) { size_t n = strlen(id); if (n > 16) n = 16; memcpy(gp(a), id, n); }
}
static void np_manager_get_np_id(ctx_t *c) {   /* SceNpId {online id (20), u8 opt[8], u8 reserved[8]} */
    if (!np_online()) { RET(NP_ERR_OFFLINE); return; }
    mem_zero(ARG32(0), 36); np_fill_online_id(ARG32(0));
    memcpy(gp(ARG32(0) + 20), "un\0\0\0\0\0\0", 8);   /* as RPCN signs in ("un" + platform bytes left 0) */
    RET(0);
}
static void np_manager_get_online_id(ctx_t *c) { if (!np_online()) { RET(NP_ERR_OFFLINE); return; } np_fill_online_id(ARG32(0)); RET(0); }
static void np_manager_get_account_region(ctx_t *c) {   /* (SceNpCountryCode {char data[2]; char term; char pad}*, s32 *language) */
    if (!np_online()) { RET(NP_ERR_OFFLINE); return; }
    if (ARG32(0)) { mem_zero(ARG32(0), 4); memcpy(gp(ARG32(0)), "us", 2); }
    if (ARG32(1)) st_u32(ARG32(1), 1);   /* English (US) */
    RET(0);
}
static void np_manager_get_chat_restriction(ctx_t *c) { if (ARG32(0)) st_u32(ARG32(0), 0); RET(np_online() ? 0 : NP_ERR_OFFLINE); }
static void np_manager_get_content_rating(ctx_t *c) {   /* (s32 *isRestricted, s32 *age) */
    if (ARG32(0)) st_u32(ARG32(0), 0);
    if (ARG32(1)) st_u32(ARG32(1), 18);
    RET(np_online() ? 0 : NP_ERR_OFFLINE);
}
static void np_manager_get_avatar_url(ctx_t *c) {   /* SceNpAvatarUrl {char data[128]; char term; char pad[3]} */
    if (ARG32(0)) { mem_zero(ARG32(0), 132); strcpy((char *)gp(ARG32(0)), "http://static-resource.np.community.playstation.net/avatar_m/default/DefaultAvatar_m.png"); }
    RET(np_online() ? 0 : NP_ERR_OFFLINE);
}
/* sceNpSignaling: connections between players, kept by p2p.c on the shared P2P port (RPCS3-compatible). The game
 * only creates a context and checks or ends connections other players open to it. */
#include "p2p.h"
static uint32_t np_sig_handler, np_sig_arg;
static void np_signaling_create_ctx(ctx_t *c) {   /* (const SceNpId *, handler, arg, u32 *ctx_id) */
    if (!ARG32(0) || !ARG32(3)) { RET(0x8002a815); return; }   /* SCE_NP_SIGNALING_ERROR_INVALID_ARGUMENT */
    np_sig_handler = ARG32(1); np_sig_arg = ARG32(2);
    st_u32(ARG32(3), 1);
    RET(0);
}
static void np_signaling_destroy_ctx(ctx_t *c) { np_sig_handler = 0; RET(0); }
static void np_signaling_get_connection_status(ctx_t *c) {   /* (ctx, conn_id, s32 *status, in_addr *peer, u16 *port) */
    uint32_t addr = 0; uint16_t port = 0;
    int st = p2p_conn_status(ARG32(1), &addr, &port);
    if (!ARG32(2)) { RET(0x8002a815); return; }
    st_u32(ARG32(2), st < 0 ? 0 : (uint32_t)st);
    if (st < 0) { RET(0x8002a80e); return; }   /* SCE_NP_SIGNALING_ERROR_CONN_NOT_FOUND */
    if (ARG32(3)) memcpy(gp(ARG32(3)), &addr, 4);   /* network order, as the console stores it */
    if (ARG32(4)) st_u16(ARG32(4), port);
    RET(0);
}
static void np_signaling_terminate_connection(ctx_t *c) { p2p_terminate(ARG32(1)); RET(0); }

/* the ticket from the launcher (MNR_NP_HELPER) or a file (MNR_NP_TICKET) */
static int np_fetch_ticket(const char *service, const uint8_t *cookie, int cookie_len) {
    const char *file = getenv("MNR_NP_TICKET"), *helper = getenv("MNR_NP_HELPER");
    free(np_ticket); np_ticket = NULL; np_ticket_len = 0;
    if (helper && *helper) {
        char path[2600]; int n = snprintf(path, sizeof path, "/ticket?service=%s&cookie=", service);
        for (int i = 0; i < cookie_len && n < (int)sizeof path - 3; i++) n += snprintf(path + n, sizeof path - n, "%02x", cookie[i]);
        np_ticket_len = net_http_get(helper, path, &np_ticket);
        if (np_ticket_len <= 0) { printf("[np] the launcher's ticket service at %s gave no ticket\n", helper); free(np_ticket); np_ticket = NULL; np_ticket_len = 0; }
    }
    if (!np_ticket && file && *file) {
        FILE *f = fopen(file, "rb");
        if (f) { fseek(f, 0, SEEK_END); np_ticket_len = (int)ftell(f); fseek(f, 0, SEEK_SET); np_ticket = malloc(np_ticket_len ? np_ticket_len : 1); np_ticket_len = (int)fread(np_ticket, 1, np_ticket_len, f); fclose(f); }
    }
    printf("[np] ticket for service %s: %d bytes\n", service, np_ticket_len);
    return np_ticket_len > 0;
}
static struct { char service[256]; uint8_t cookie[1024]; int cookie_len; } np_req;
static int np_ticket_thread(void *p) {
    (void)p;
    np_post(255, np_fetch_ticket(np_req.service, np_req.cookie, np_req.cookie_len) ? np_ticket_len : (int32_t)0x8002a1a0);   /* SCE_NP_MANAGER_EVENT_GOT_TICKET (size, or an auth error) */
    return 0;
}
static void np_request_ticket_common(ctx_t *c, uint32_t service, uint32_t cookie, uint32_t cookie_size) {
    if (!np_online()) { RET(NP_ERR_OFFLINE); return; }
    snprintf(np_req.service, sizeof np_req.service, "%s", service ? (const char *)gp(service) : "");
    np_req.cookie_len = cookie && cookie_size <= sizeof np_req.cookie ? (int)cookie_size : 0;
    if (np_req.cookie_len) memcpy(np_req.cookie, gp(cookie), np_req.cookie_len);
    printf("[np] ticket requested: service %s, cookie %d bytes\n", np_req.service, np_req.cookie_len);
    plat_thread_create(NULL, np_ticket_thread, NULL, 0, 0);
    RET(0);
}
/* (const SceNpId *, const char *serviceId, const void *cookie, size_t cookieSize, const char *entitlementId, u32 consumedCount) */
static void np_manager_request_ticket(ctx_t *c) { np_request_ticket_common(c, ARG32(1), ARG32(2), ARG32(3)); }
/* (const SceNpId *, const SceNpTicketVersion *, serviceId, cookie, cookieSize, entitlementId, consumedCount) */
static void np_manager_request_ticket2(ctx_t *c) { np_request_ticket_common(c, ARG32(2), ARG32(3), ARG32(4)); }
static void np_manager_get_ticket(ctx_t *c) {   /* (void *buffer, size_t *bufferSize) */
    if (!np_ticket) { RET(0x80550008); return; }   /* SCE_NP_ERROR_ABORTED-ish: no ticket yet */
    uint32_t sz = ld_u32(ARG32(1));
    if (!ARG32(0)) { st_u32(ARG32(1), np_ticket_len); RET(0); return; }
    if (sz < (uint32_t)np_ticket_len) { RET(0x80550005); return; }   /* SCE_NP_ERROR_INVALID_ARGUMENT */
    memcpy(gp(ARG32(0)), np_ticket, np_ticket_len); st_u32(ARG32(1), np_ticket_len);
    RET(0);
}
/* cellSslCertificateLoader(flag, buffer, size, size_t *required): the game loads the console's root certificates
 * before starting HTTP(S). Its servers are plain HTTP, so an empty PEM-sized block will do. */
static void ssl_certificate_loader(ctx_t *c) {
    if (ARG32(3)) st_u32(ARG32(3), 4096);
    if (ARG32(1) && ARG32(2)) mem_zero(ARG32(1), ARG32(2));
    RET(0);
}
/* sceNpLookup: the game looks up other players' NP ids by online name (online rooms, before their pictures and
 * profiles). Answered locally and at once: an NP id is the online name plus fixed option bytes. */
static volatile long np_lookup_next;
static void np_lookup_create_title_ctx(ctx_t *c) { RET(1); }
static void np_lookup_create_transaction_ctx(ctx_t *c) { RET(1 + (PLAT_ATOMIC_INC(&np_lookup_next) & 0x3FF)); }
static void np_lookup_np_id_async(ctx_t *c) {   /* (transId, const SceNpOnlineId *, SceNpId *out, option, ...) */
    uint32_t id = ARG32(1), out = ARG32(2);
    if (out) {
        mem_zero(out, 36);
        if (id) memcpy(gp(out), gp(id), 16);
        memcpy(gp(out + 20), "un", 2);
    }
    RET(0);
}
static void np_lookup_poll_async(ctx_t *c) { if (ARG32(1)) st_u32(ARG32(1), 0); RET(0); }   /* (transId, s32 *result): finished, OK */
static void np_basic_count0_arg0(ctx_t *c) { if (ARG32(0)) st_u32(ARG32(0), 0); RET(0); }   /* friend / block list counts: none */
/* sceNpBasicAddPlayersHistoryAsync(const SceNpId *, u32 count, u64 options, u32 *reqId): the console's "players met"
 * list; there is none here, so it is accepted (the game warned "AddRecentPlayer failed!" after every online race) */
static void np_basic_add_players_history(ctx_t *c) { static uint32_t req; if (ARG32(3)) st_u32(ARG32(3), ++req); RET(0); }
static void np_basic_count0_arg1(ctx_t *c) { if (ARG32(1)) st_u32(ARG32(1), 0); RET(0); }   /* players history (options, u32 *count) */
/* sceNpCommerce2CreateCtx(u32 version, void *ctx): the store is offline, so no context; clear the out slot
 * (returning success without writing it left the game reading stack garbage). */
static void np_commerce2_create_ctx(ctx_t *c) {
    uint32_t p = ARG32(1);
    if (p >= 0x10000 && p < COMMIT) st_u32(p, 0);
    RET(0);
}

/* ------------------------------------------------------------------ sceNpBasic: friends, presence, messages
 * As RPCS3 answers them from its RPCN client. The RPCN session is the launcher's (one sign-in per account), so the
 * friend list, presence and messages come through MNR_NP_HELPER: GET /rpcn/friends (the list), /rpcn/friendevents
 * (polled every second: status, presence, new/lost friends, messages), /rpcn/friendpresence (ours), /rpcn/friendadd
 * (a friend request) and /rpcn/friendmsg (invites). Events reach the game's basic handler from
 * cellSysutilCheckCallback; it then fetches each with sceNpBasicGetEvent. */
/* Friend notices for the player (the console's own pop-ups, RPCS3's overlay messages): drawn for 6 s in the corner box
 * with the volume and microphone (rsx_d3d.c, draw_hud). */
static struct { uint32_t at; char text[96]; } npb_notes[8]; static int npb_note_next;
static plat_rwlock_t npb_note_lock = PLAT_RWLOCK_INIT;
static void np_notice(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    plat_rwlock_lock(&npb_note_lock);
    vsnprintf(npb_notes[npb_note_next].text, sizeof npb_notes[0].text, fmt, ap);
    npb_notes[npb_note_next].at = plat_tick_ms32(); npb_note_next = (npb_note_next + 1) % 8;
    plat_rwlock_unlock(&npb_note_lock);
    va_end(ap);
}
int np_notices(uint16_t out[][96], int max) {   /* the notices still shown, oldest first */
    int n = 0; uint32_t now = plat_tick_ms32();
    plat_rwlock_lock_shared(&npb_note_lock);
    for (int k = 0; k < 8 && n < max; k++) {
        int i = (npb_note_next + k) % 8;
        if (!npb_notes[i].at || now - npb_notes[i].at > 6000) continue;
        plat_utf8_to_utf16(npb_notes[i].text, out[n], 96); n++;
    }
    plat_rwlock_unlock_shared(&npb_note_lock);
    return n;
}
static void np_util_cmp_np_id(ctx_t *c) {   /* (const SceNpId *, const SceNpId *): the same online id? */
    if (!ARG32(0) || !ARG32(1)) { RET(0x8002ab01); return; }   /* SCE_NP_UTIL_ERROR_INVALID_ARGUMENT */
    RET(strncmp((const char *)gp(ARG32(0)), (const char *)gp(ARG32(1)), 16) ? 0x8002ab0f : 0);   /* NOT_MATCH */
}
#define NPB_MAXF 100
typedef struct { char name[17]; int online; char com[13]; char title[128], status[64], comment[64]; uint8_t data[128]; uint32_t size; } npb_friend_t;
typedef struct { int32_t event; char from[17]; uint8_t data[1024]; uint32_t size; } npb_event_t;
static npb_friend_t npb_f[NPB_MAXF]; static int npb_nf;
static npb_event_t npb_ev[32]; static int npb_nev;
static plat_rwlock_t npb_lock = PLAT_RWLOCK_INIT;
static int npb_ctx_sensitive; static char npb_com[13];
static const char *npb_helper(void) { const char *h = getenv("MNR_NP_HELPER"); return np_online() && h && *h ? h : NULL; }
static int npb_unhex(const char *s, uint8_t *out, int max) {   /* "-" = empty */
    int n = 0;
    if (!s || !strcmp(s, "-")) return 0;
    for (; s[0] && s[1] && n < max; s += 2) { unsigned v; if (sscanf(s, "%2x", &v) != 1) break; out[n++] = (uint8_t)v; }
    return n;
}
static void npb_hex(char *out, const uint8_t *b, int n) { if (!n) { strcpy(out, "-"); return; } for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02X", b[i]); }
static void npb_call(int32_t event, int32_t ret) {   /* the game's basic handler, from cellSysutilCheckCallback */
    plat_rwlock_lock(&sysutil_qlock);
    if (npb_ncalls < 64) { npb_calls[npb_ncalls].event = event; npb_calls[npb_ncalls].ret = ret; npb_calls[npb_ncalls].req = 0; npb_ncalls++; }
    plat_rwlock_unlock(&sysutil_qlock);
}
static void npb_event(int32_t event, const char *from, const uint8_t *data, uint32_t size) {   /* (npb_lock held) for sceNpBasicGetEvent */
    if (npb_nev == 32) { memmove(npb_ev, npb_ev + 1, 31 * sizeof npb_ev[0]); npb_nev--; }
    npb_event_t *e = &npb_ev[npb_nev++];
    e->event = event; strncpy(e->from, from, 16); e->from[16] = 0;
    e->size = size > sizeof e->data ? sizeof e->data : size; if (e->size) memcpy(e->data, data, e->size);
    npb_call(event, 0);
}
static void npb_presence_event(const npb_friend_t *f) {   /* (npb_lock held) as RPCS3: PRESENCE in our game, else OUT_OF_CONTEXT / OFFLINE */
    if (f->online && !strcmp(f->com, npb_com)) npb_event(1, f->name, f->data, f->size);
    else npb_event(f->online && npb_ctx_sensitive ? 9 : 0, f->name, NULL, 0);
}
static npb_friend_t *npb_find(const char *name, int add) {   /* (npb_lock held) */
    for (int i = 0; i < npb_nf; i++) if (!strcmp(npb_f[i].name, name)) return &npb_f[i];
    if (!add || npb_nf == NPB_MAXF) return NULL;
    npb_friend_t *f = &npb_f[npb_nf++]; memset(f, 0, sizeof *f); strncpy(f->name, name, 16); return f;
}
static void npb_set_presence(npb_friend_t *f, char **tok) {   /* tok: online com title status comment data */
    f->online = atoi(tok[0]);
    snprintf(f->com, sizeof f->com, "%s", strcmp(tok[1], "-") ? tok[1] : "");
    uint8_t b[256]; int n;
    n = npb_unhex(tok[2], b, sizeof f->title - 1); memcpy(f->title, b, n); f->title[n] = 0;
    n = npb_unhex(tok[3], b, sizeof f->status - 1); memcpy(f->status, b, n); f->status[n] = 0;
    n = npb_unhex(tok[4], b, sizeof f->comment - 1); memcpy(f->comment, b, n); f->comment[n] = 0;
    f->size = (uint32_t)npb_unhex(tok[5], f->data, sizeof f->data);
}
static int npb_split(char *line, char **tok, int max) { int n = 0; for (char *t = strtok(line, " "); t && n < max; t = strtok(NULL, " ")) tok[n++] = t; return n; }
static void npb_load_friends(void) {   /* the list at registration, then an initial presence event per friend (as RPCS3) */
    const char *h = npb_helper(); if (!h) return;
    uint8_t *b = NULL; int n = net_http_get(h, "/rpcn/friends", &b);
    if (n < 0) { free(b); return; }
    char *s = malloc(n + 1); memcpy(s, b, n); s[n] = 0; free(b);
    plat_rwlock_lock(&npb_lock);
    npb_nf = 0;
    char *save = NULL;
    for (char *line = plat_strtok_r(s, "\n", &save); line; line = plat_strtok_r(NULL, "\n", &save)) {
        char *tok[8]; int k = npb_split(line, tok, 8);
        if (k == 8 && !strcmp(tok[0], "friend")) { npb_friend_t *f = npb_find(tok[1], 1); if (f) npb_set_presence(f, tok + 2); }
    }
    for (int i = 0; i < npb_nf; i++) npb_presence_event(&npb_f[i]);
    printf("[np] %d friends\n", npb_nf);
    plat_rwlock_unlock(&npb_lock);
    npb_call(6, 0);   /* SCE_NP_BASIC_EVENT_END_OF_INITIAL_PRESENCE */
    free(s);
}
/* Joining a player from outside the game (the launcher's Discord "Join", Discord.cs): MNR_JOIN_FILE=<path>; the launcher
 * writes "<o|f> <online name>" there (o = the host lets anyone join, f = only their friends). Once the player is in the
 * ModSpot the game asks that player for their game's join data, exactly as its own friends list does ("Join game room":
 * an 8-byte general message, type 0x53B). Their game answers by itself (NetCommunicator::OnGameJoinDataRequested) and
 * ours joins them on the answer (OnRequestGameJoinDataResult). The host's launcher drops the request from a player who
 * isn't their friend unless they let anyone join (Rpcn.cs), so a friends-only host who isn't our friend is named here. */
static int pcst_in_modspot(void);
static void npb_message(const char *to, unsigned main_type, unsigned sub, unsigned feat, const char *subject, const char *body, const uint8_t *data, uint32_t size);
static void npb_join_check(void) {
    static const char *path; static int init;
    if (!init) { init = 1; const char *e = getenv("MNR_JOIN_FILE"); path = e && *e ? e : NULL; }
    if (!path || !pcst_in_modspot()) return;
    FILE *f = fopen(path, "rb"); if (!f) return;
    char line[80] = ""; size_t n = fread(line, 1, sizeof line - 1, f); fclose(f); line[n] = 0;
    remove(path);
    char who = line[0], *name = line + (line[0] && line[1] == ' ' ? 2 : 0);
    if (name == line) who = 'o';
    name[strcspn(name, "\r\n \t")] = 0;
    if (!name[0] || strlen(name) > 16) return;
    for (const char *q = name; *q; q++) if (!(isalnum((unsigned char)*q) || *q == '-' || *q == '_')) return;
    if (who == 'f') {
        plat_rwlock_lock_shared(&npb_lock);
        int friend_ = 0;
        for (int i = 0; i < npb_nf; i++) if (!strcmp(npb_f[i].name, name)) friend_ = 1;
        plat_rwlock_unlock_shared(&npb_lock);
        if (!friend_) {
            printf("[np] join: %s only lets friends join\n", name);
            np_notice("%s only lets friends join. Send them a friend request first.", name);
            return;
        }
    }
    static const uint8_t req[8] = {0, 0, 0x05, 0x3B, 0, 0, 0, 0};
    printf("[np] join: asking %s for their game\n", name);
    npb_message(name, 1, 0, 0, NULL, NULL, req, sizeof req);
    np_notice("Joining %s...", name);
}
static int npb_poll(void *p) {
    (void)p;
    for (;;) {
        plat_sleep_ms(1000);
        const char *h = npb_helper(); if (!h || !npb_handler) continue;
        npb_join_check();
        uint8_t *b = NULL; int n = net_http_get(h, "/rpcn/friendevents", &b);
        if (n <= 0) { free(b); continue; }
        char *s = malloc(n + 1); memcpy(s, b, n); s[n] = 0; free(b);
        plat_rwlock_lock(&npb_lock);
        char *save = NULL;
        for (char *line = plat_strtok_r(s, "\n", &save); line; line = plat_strtok_r(NULL, "\n", &save)) {
            if (npb_log()) printf("[np] friend event: %.120s\n", line);
            char *tok[8]; int k = npb_split(line, tok, 8);
            npb_friend_t *f;
            if (k == 3 && !strcmp(tok[0], "status") && (f = npb_find(tok[1], 0))) {   /* on- or offline: presence cleared */
                char *t[6] = {tok[2], "-", "-", "-", "-", "-"}; npb_set_presence(f, t); npb_presence_event(f);
                np_notice(f->online ? "%s is online" : "%s went offline", f->name);
            } else if (k == 8 && !strcmp(tok[0], "presence") && (f = npb_find(tok[1], 0))) { npb_set_presence(f, tok + 2); npb_presence_event(f); }
            else if (k == 3 && !strcmp(tok[0], "new") && (f = npb_find(tok[1], 1))) {
                char *t[6] = {tok[2], "-", "-", "-", "-", "-"}; npb_set_presence(f, t); npb_presence_event(f);
                printf("[np] new friend %s\n", f->name); np_notice("You're now friends with %s", f->name);
            }
            else if (k == 2 && !strcmp(tok[0], "lost")) {
                for (int i = 0; i < npb_nf; i++) if (!strcmp(npb_f[i].name, tok[1])) { npb_f[i] = npb_f[--npb_nf]; break; }
                printf("[np] %s is no longer a friend\n", tok[1]); np_notice("%s is no longer your friend", tok[1]);
            } else if (k == 2 && !strcmp(tok[0], "query")) { printf("[np] friend request from %s\n", tok[1]); np_notice("%s sent you a friend request", tok[1]); }
            else if (k == 7 && !strcmp(tok[0], "msg") && !strcmp(tok[2], npb_com)) {   /* msg from com main sub features data */
                unsigned main_type = (unsigned)atoi(tok[3]), feat = (unsigned)atoi(tok[5]); int ev;
                switch (main_type) {
                case 0: case 5: ev = 4; break;                       /* attachment: INCOMING_ATTACHMENT */
                case 3: ev = feat & 2 ? 23 : 5; break;               /* invite: INCOMING_(BOOTABLE_)INVITATION */
                case 4: ev = feat & 2 ? 25 : 21; break;              /* custom data */
                case 1: ev = 2; break;                               /* general: MESSAGE */
                default: ev = -1; break;
                }
                if (ev >= 0) { static uint8_t d[1024]; int dn = npb_unhex(tok[6], d, sizeof d); npb_event(ev, tok[1], d, (uint32_t)dn); printf("[np] message (type %u) from %s\n", main_type, tok[1]);
                             np_notice(main_type == 3 ? "%s sent you an invite" : "Message from %s", tok[1]); }
            }
        }
        plat_rwlock_unlock(&npb_lock);
        free(s);
    }
    return 0;
}
static void npb_register(ctx_t *c, int sensitive) {   /* (const SceNpCommunicationId *, handler, arg) */
    uint32_t ctx = ARG32(0);
    if (ctx) snprintf(npb_com, sizeof npb_com, "%.9s_%02u", (const char *)gp(ctx), (unsigned)ld_u8(ctx + 10));
    npb_handler = ARG32(1); npb_arg = ARG32(2); npb_ctx_sensitive = sensitive;
    printf("[np] basic handler registered (%s)\n", npb_com);
    if (npb_helper()) {
        static int started; if (!started++) plat_thread_create(NULL, npb_poll, NULL, 1 << 16, 0);
        npb_load_friends();
    }
    RET(0);
}
static void np_basic_register_handler(ctx_t *c) { npb_register(c, 0); }
static void np_basic_register_cs_handler(ctx_t *c) { npb_register(c, 1); }
static void np_basic_unregister_handler(ctx_t *c) { npb_handler = 0; RET(0); }
static void np_basic_friend_count(ctx_t *c) {   /* (u32 *count) */
    if (!ARG32(0)) { RET(0x8002a665); return; }
    plat_rwlock_lock_shared(&npb_lock); st_u32(ARG32(0), np_online() ? (uint32_t)npb_nf : 0); plat_rwlock_unlock_shared(&npb_lock);
    RET(0);
}
static void np_basic_friend_presence(ctx_t *c) {   /* (u32 index, SceNpUserInfo *user, SceNpBasicPresenceDetails *pres, u32 options) */
    uint32_t i = ARG32(0), user = ARG32(1), pres = ARG32(2);
    if (!user || !pres) { RET(0x8002a665); return; }
    plat_rwlock_lock_shared(&npb_lock);
    if (i >= (uint32_t)npb_nf) { plat_rwlock_unlock_shared(&npb_lock); RET(0x8002a665); return; }
    const npb_friend_t *f = &npb_f[i];
    mem_zero(user, 216);   /* {SceNpId (36), SceNpOnlineName (52), SceNpAvatarUrl (128)} */
    memcpy(gp(user), f->name, strlen(f->name)); memcpy(gp(user + 36), f->name, strlen(f->name));
    mem_zero(pres, 392);   /* {title[128], status[64], comment[64], data[128], u32 size, s32 state} */
    memcpy(gp(pres), f->title, strlen(f->title)); memcpy(gp(pres + 128), f->status, strlen(f->status)); memcpy(gp(pres + 192), f->comment, strlen(f->comment));
    memcpy(gp(pres + 256), f->data, f->size); st_u32(pres + 384, f->size);
    st_u32(pres + 388, f->online ? (!strcmp(f->com, npb_com) ? 2 : 1) : 0);   /* IN_CONTEXT / OUT_OF_CONTEXT / OFFLINE */
    plat_rwlock_unlock_shared(&npb_lock);
    RET(0);
}
static void np_basic_get_event(ctx_t *c) {   /* (s32 *event, SceNpUserInfo *from, u8 *data, u32 *size) */
    uint32_t pe = ARG32(0), from = ARG32(1), data = ARG32(2), psize = ARG32(3);
    if (!pe || !from || !data || !psize) { RET(0x8002a665); return; }
    plat_rwlock_lock(&npb_lock);
    if (!npb_nev) { plat_rwlock_unlock(&npb_lock); RET(0x8002a66a); return; }   /* SCE_NP_BASIC_ERROR_NO_EVENT */
    npb_event_t e = npb_ev[0]; memmove(npb_ev, npb_ev + 1, --npb_nev * sizeof npb_ev[0]);
    plat_rwlock_unlock(&npb_lock);
    st_u32(pe, (uint32_t)e.event);
    mem_zero(from, 216); memcpy(gp(from), e.from, strlen(e.from)); memcpy(gp(from + 36), e.from, strlen(e.from));
    uint32_t r = 0;
    if (e.event != 0) {
        uint32_t avail = ld_u32(psize), n = e.size < avail ? e.size : avail;
        memcpy(gp(data), e.data, n); st_u32(psize, n);
        if (n < e.size) r = 0x8002a66e;   /* DATA_LOST */
    }
    if (npb_log()) printf("[np] event %d from %s (%u bytes)\n", e.event, e.from, e.size);
    RET(r);
}
static void npb_send_presence(const char *status, const uint8_t *data, int size) {   /* only when it changes (as RPCS3) */
    static char last_status[64]; static uint8_t last_data[128]; static int last_size = -1, has_status;
    if (status) { if (has_status && !strcmp(status, last_status)) status = NULL; else { snprintf(last_status, sizeof last_status, "%s", status); has_status = 1; } }
    if (data) { if (size == last_size && !memcmp(data, last_data, size)) data = NULL; else { memcpy(last_data, data, size); last_size = size; } }
    if (!status && !data && last_size >= 0) return;
    const char *h = npb_helper(); if (!h) return;
    char path[1024], st[160], dt[300], ti[64];
    npb_hex(st, (const uint8_t *)last_status, (int)strlen(last_status));
    npb_hex(dt, last_data, last_size > 0 ? last_size : 0);
    npb_hex(ti, (const uint8_t *)"ModNation Racers", 16);
    snprintf(path, sizeof path, "/rpcn/friendpresence?com=%s&title=%s&status=%s&data=%s", npb_com, ti, st, dt);
    uint8_t *b = NULL; net_http_get(h, path, &b); free(b);
}
static void np_basic_set_presence(ctx_t *c) {   /* (const u8 *data, u32 size) */
    uint32_t n = ARG32(1); if (n > 128) { RET(0x8002a66b); return; }
    if (!npb_handler) { RET(0x8002a66d); return; }
    npb_send_presence(NULL, n ? gp(ARG32(0)) : (const uint8_t *)"", (int)n);
    RET(0);
}
static void np_basic_set_presence_details(ctx_t *c) {   /* (const SceNpBasicPresenceDetails *, u32 options: 1 data, 2 status) */
    uint32_t p = ARG32(0), opt = ARG32(1);
    if (!npb_handler) { RET(0x8002a66d); return; }
    if (!p || opt < 1 || opt > 3) { RET(0x8002a665); return; }
    uint32_t size = ld_u32(p + 384); if (size > 128) { RET(0x8002a66b); return; }
    char status[64]; memcpy(status, gp(p + 128), 63); status[63] = 0;
    npb_send_presence(opt & 2 ? status : NULL, opt & 1 ? gp(p + 256) : NULL, (int)size);
    RET(0);
}
static void npb_message(const char *to, unsigned main_type, unsigned sub, unsigned feat, const char *subject, const char *body, const uint8_t *data, uint32_t size) {
    const char *h = npb_helper(); if (!h) return;
    size_t cap = 512 + 2 * size + 2 * (subject ? strlen(subject) : 0) + 2 * (body ? strlen(body) : 0);
    char *path = malloc(cap), *dt = malloc(2 * size + 2), *sj = malloc(2 * (subject ? strlen(subject) : 0) + 2), *bd = malloc(2 * (body ? strlen(body) : 0) + 2);
    npb_hex(dt, data, (int)size); npb_hex(sj, (const uint8_t *)(subject ? subject : ""), subject ? (int)strlen(subject) : 0); npb_hex(bd, (const uint8_t *)(body ? body : ""), body ? (int)strlen(body) : 0);
    snprintf(path, cap, "/rpcn/friendmsg?com=%s&main=%u&sub=%u&feat=%u&to=%s&subject=%s&body=%s&data=%s", npb_com, main_type, sub, feat, to, sj, bd, dt);
    uint8_t *b = NULL; net_http_get(h, path, &b); free(b);
    printf("[np] message (type %u, %u bytes) to %s\n", main_type, size, to);
    free(path); free(dt); free(sj); free(bd);
}
static void np_basic_send_message(ctx_t *c) {   /* (const SceNpId *to, const void *data, u32 size): a general message */
    uint32_t to = ARG32(0), data = ARG32(1), size = ARG32(2);
    if (!npb_handler) { RET(0x8002a66d); return; }
    if (!to || !ld_u8(to) || !data || !size) { RET(0x8002a665); return; }
    if (size > 512) { RET(0x8002a66b); return; }
    char name[17]; memcpy(name, gp(to), 16); name[16] = 0;
    if (!npb_helper()) { RET(0x8002a678); return; }   /* NOT_CONNECTED */
    npb_message(name, 1, 0, 0, NULL, NULL, gp(data), size);
    RET(0);
}
static int npb_add_friend(const char *name) {   /* 0 = sent / accepted */
    const char *h = npb_helper(); if (!h) return -1;
    char path[128]; snprintf(path, sizeof path, "/rpcn/friendadd?npid=%s", name);
    uint8_t *b = NULL; int n = net_http_get(h, path, &b);
    int ok = n >= 2 && !memcmp(b, "ok", 2);
    printf("[np] friend request to %s: %.*s\n", name, n > 0 ? (n < 40 ? n : 40) : 6, n > 0 ? (const char *)b : "failed");
    free(b);
    return ok ? 0 : -1;
}
/* sceNpBasicSendMessageGui: the console shows a box to confirm (and pick recipients). Here the game's own recipients
 * are used without a box (the game's lists choose them); with none, it is cancelled. */
static void np_basic_send_message_gui(ctx_t *c) {   /* (const SceNpBasicMessageDetails *, container) */
    uint32_t m = ARG32(0);
    if (!npb_handler) { RET(0x8002a66d); return; }
    if (!m) { RET(0x8002a665); return; }
    unsigned main_type = ld_u16(m + 8), sub = ld_u16(m + 10), feat = ld_u32(m + 12);
    uint32_t npids = ld_u32(m + 16), count = ld_u32(m + 20), subj = ld_u32(m + 24), body = ld_u32(m + 28), data = ld_u32(m + 32), size = ld_u32(m + 36);
    if (size > 1024) { RET(0x8002a66b); return; }
    char to[17 * 16 + 1] = ""; int ok = npids && count && count <= 16;
    for (uint32_t i = 0; ok && i < count; i++) {
        char n[17]; memcpy(n, gp(npids + 36 * i), 16); n[16] = 0;
        if (!n[0]) { ok = 0; break; }
        if (i) strcat(to, ","); strcat(to, n);
    }
    int ret = -1;
    if (ok && main_type == 2) ret = npb_add_friend(to);   /* ADD_FRIEND (one recipient) */
    else if (ok) { npb_message(to, main_type, sub, feat, subj ? (const char *)gp(subj) : NULL, body ? (const char *)gp(body) : NULL, data ? gp(data) : NULL, data ? size : 0); ret = 0; }
    static const int result_event[6] = {7, 12, 3, 13, 19, 22};   /* SEND_ATTACHMENT / SEND_MESSAGE / ADD_FRIEND / SEND_INVITATION / SEND_CUSTOM_DATA / SEND_URL_ATTACHMENT _RESULT */
    if (main_type < 6) npb_call(result_event[main_type], ret);
    RET(0);
}
static void np_basic_add_friend(ctx_t *c) {   /* (const SceNpId *contact, const char *body, container): a friend request */
    uint32_t to = ARG32(0);
    if (!npb_handler) { RET(0x8002a66d); return; }
    if (!to || !ld_u8(to)) { RET(0x8002a665); return; }
    char name[17]; memcpy(name, gp(to), 16); name[16] = 0;
    npb_call(3, npb_add_friend(name));   /* ADD_FRIEND_RESULT */
    RET(0);
}
/* sceNpBasicRecvMessageCustom opens the console's list of received invites; the game shows its own (from the
 * INCOMING_INVITATION events), so the box is cancelled, as when the player backs out of it. */
static void np_basic_recv_message_custom(ctx_t *c) { RET(0x8002a671); }   /* SCE_NP_BASIC_ERROR_CANCEL */
/* The "connecting to the network" dialog: already connected, so it loads and finishes at once
 * (CELL_SYSUTIL_NET_CTL_NETSTART_LOADED / FINISHED / UNLOADED); the result {u32 size; s32 result} is success. */
static void net_ctl_netstart_load(ctx_t *c) {
    sysutil_post(0x0801, 0);
    sysutil_post(0x0802, 0);
    RET(0);
}
static void net_ctl_netstart_unload(ctx_t *c) {
    if (ARG32(0)) st_u32(ARG32(0) + 4, net_enabled ? 0 : 0x80130106);
    sysutil_post(0x0803, 0);
    RET(0);
}
/* cellNetCtl: connected (IP obtained) when online */
static void net_ctl_get_info(ctx_t *c) {   /* (s32 code, CellNetCtlInfo *info) */
    if (!net_enabled) { RET(0x80130106); return; }   /* CELL_NET_CTL_ERROR_NOT_CONNECTED */
    uint32_t code = ARG32(0), p = ARG32(1);
    mem_zero(p, 256);
    switch (code) {
    case 1: st_u32(p, 0); break;            /* device: wired */
    case 2: {                               /* ether address: one per account (a shared one made every PC the same console online) */
        const char *id = getenv("MNR_NP_ID");
        uint32_t h = 2166136261u;
        for (const char *s = id && *id ? id : "mnr"; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
        uint8_t *m = gp(p);
        m[0] = 0x00; m[1] = 0x1f; m[2] = 0xa7; m[3] = (uint8_t)(h >> 16); m[4] = (uint8_t)(h >> 8); m[5] = (uint8_t)h;
        static int said; if (!said++) printf("[net] ether address %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
        break;
    }
    case 3: st_u32(p, 1500); break;         /* MTU */
    case 4: st_u32(p, 1); break;            /* link: connected */
    case 5: st_u32(p, 2); break;            /* link type: 100BASE full duplex */
    case 13: st_u32(p, 0); break;           /* IP config: DHCP */
    case 16: strcpy((char *)gp(p), net_local_ip()); break;
    case 17: strcpy((char *)gp(p), "255.255.255.0"); break;
    case 18: case 19: { char r[32]; snprintf(r, sizeof r, "%s", net_local_ip()); char *d = strrchr(r, '.'); if (d) strcpy(d, ".1"); strcpy((char *)gp(p), r); break; }
    case 20: strcpy((char *)gp(p), "8.8.8.8"); break;
    default: break;                         /* proxies off, UPnP off, ... */
    }
    RET(0);
}

/* ------------------------------------------------------------------ guest function hooks (recomp/hooks.txt) */
/* qTaskFunctionManager::OnSpuElfLoaded(decl list, SPU ELF descriptor {+8 name, +0x10 ufg_qtask records,
 * +0x14 their size}): for each record (4 magic words, +0x14 SPU entry, +0x1C uid) bind the PPU declaration
 * with the same uid to the ELF (decl +0x10 = descriptor, +0x14 = SPU entry). Tasks of bound functions are
 * then launched through the SPU launcher (hook_qtask_spu_launch, which queues them for the PPU workers).
 * Every ELF is bound, as on a PS3 (MNR_QTASK_BIND=<names> binds only those, =none none): the bound
 * functions' tasks then run their SPU versions (qtask_run_spu). */
static void qtask_elf_note(uint32_t rec, const char *name);
void hook_qtask_on_spu_elf_loaded(ctx_t *c) {
    uint32_t list = ARG32(0), desc = ARG32(1);
    const char *name = ld_u32(desc + 8) ? (const char *)gp(ld_u32(desc + 8)) : "";
    const char *e = getenv("MNR_QTASK_BIND");
    int bind = !e || !strcmp(e, "all") || (strcmp(e, "none") && strstr(e, name) != NULL);
    if (!bind) return;
    if (ld_u32(desc + 0x14)) qtask_elf_note(ld_u32(desc + 0x10), name);
    int n = 0;
    for (uint32_t rec = ld_u32(desc + 0x10), end = rec + ld_u32(desc + 0x14); rec < end; rec += 0x10) {
        if (ld_u32(rec) != 0x12345678 || ld_u32(rec + 4) != 0x12345678 || ld_u32(rec + 8) != 0x12345678 ||
            ld_u32(rec + 12) != 0x12345678 || !ld_u32(rec + 0x1C)) continue;
        for (uint32_t node = ld_u32(list); node; node = ld_u32(node)) {
            uint32_t decl = ld_u32(node + 4);
            if (ld_u32(decl + 0x1C) != ld_u32(rec + 0x1C)) continue;
            st_u32(rec + 0x10, desc); st_u32(rec + 0x18, ld_u32(decl + 0x18));
            st_u32(decl + 0x14, ld_u32(rec + 0x14)); st_u32(decl + 0x10, desc);
            n++;
            break;
        }
    }
    printf("[hook] qTask SPU ELF '%s': %d functions bound\n", name, n);
}

/* Lua debugging pre-hooks: remember recent table lookups made through the C API */
static __thread struct { uint32_t key, caller; int32_t idx; } lua_lookups[16];
static __thread unsigned lua_lookup_pos;
static volatile int so_state;          /* offline Track Shuffle's next track (SO_* below, at Track Shuffle) */
static void so_tick(ctx_t *c);
void prehook_lua_getfield(ctx_t *c) {   /* lua_getfield(L, idx, const char *k) */
    if (__builtin_expect(so_state == 2, 0)) so_tick(c);   /* SO_PICKED: start its download on the game thread */
    unsigned i = lua_lookup_pos++ & 15;
    lua_lookups[i].key = ARG32(2); lua_lookups[i].idx = (int32_t)ARG32(1); lua_lookups[i].caller = (uint32_t)c->lr;
}
void prehook_lua_gettable(ctx_t *c) {   /* lua_gettable(L, idx): key is on the stack */
    unsigned i = lua_lookup_pos++ & 15;
    lua_lookups[i].key = 0; lua_lookups[i].idx = (int32_t)ARG32(1); lua_lookups[i].caller = (uint32_t)c->lr;
}
/* qTasks with an SPU implementation run it on the SPU core, as on a PS3. A task of a function whose ELF
 * hook_qtask_on_spu_elf_loaded bound carries the SPU ELF image at +0x14 and the function's LS entry at
 * +0x18; the SPU qTask kernel calls entry(ctx, scratch, params at task+0x20..0x2C). The PPU versions are
 * development fallbacks: SceneModel_DrawModels / DrawModelTable (0x20C9D8) are empty stubs, and the
 * culling, track-scene and scene-model tasks keep their data in layouts the SPU versions don't share.
 * With the PPU versions, the per-view model groups in the SceneModel layers (0xFACF20, 0xFAD020) were
 * never built, so no scene model drew: no Track Studio road, props, buildings or ModSpot scenery.
 * The PPU worker still schedules the task and completes it: after the SPU function ran, the task's PPU
 * function is pointed at an empty one (0xEA0A70's) for the rest of 0x7B4318.
 * MNR_QTASK_SPU=0 runs the PPU versions instead; MNR_QTASK_SPU_ELFS=all|<names> picks the programs
 * (RenderQueueTask stays on the PPU by default: its PPU version is complete and the SPU one asserts on
 * DMA alignment here). */
static const char qtask_spu_default[] = "SceneModelTask,SPUOcclusionCullTask,KartTrackSceneTask,TrackViewTask,"
                                        "GroundCoverUpdateTask,FlowfieldTask,ParticleRenderUpdateTask,DecalCreateTask,LightningTask";
int spu_run_func(uint32_t elf, uint32_t init, uint32_t entry, const uint32_t regs[6], uint32_t scratch, uint64_t max_steps);
#define QTASK_EMPTY_OPD G_QTASK_EMPTY_OPD
static struct { uint32_t image, init; char name[32]; } qtask_elfs[32];
static int qtask_nelfs;
static void qtask_elf_note(uint32_t rec, const char *name) {   /* the ELF image holding a ufg_qtask record */
    uint32_t a = rec & ~0x7Fu;
    for (int i = 0; i < 0x2000 && ld_u32(a) != 0x7F454C46; i++) a -= 0x80;
    if (ld_u32(a) != 0x7F454C46 || qtask_nelfs >= 32) return;
    for (int i = 0; i < qtask_nelfs; i++) if (qtask_elfs[i].image == a) return;
    uint32_t init = 0, shoff = ld_u32(a + 0x20), shnum = ld_u16(a + 0x30), shstr = ld_u16(a + 0x32);
    uint32_t strtab = a + ld_u32(a + shoff + 40 * shstr + 16);
    for (uint32_t i = 0; i < shnum; i++)
        if (!strcmp((const char *)gp(strtab + ld_u32(a + shoff + 40 * i)), ".init")) init = ld_u32(a + shoff + 40 * i + 12);
    qtask_elfs[qtask_nelfs].image = a; qtask_elfs[qtask_nelfs].init = init;
    snprintf(qtask_elfs[qtask_nelfs].name, sizeof qtask_elfs[0].name, "%s", name);
    qtask_nelfs++;
}
static void qtask_run_spu(ctx_t *c, uint32_t task) {
    static int mode = -1;
    if (mode < 0) { const char *e = getenv("MNR_QTASK_SPU"); mode = !(e && *e == '0'); }
    uint32_t fd = ld_u32(task + 0x1C), elf = ld_u32(task + 0x14), entry = ld_u32(task + 0x18);
    if (!mode || !elf || !entry || fd == 0xFFFFFFFF || fd == 0xFFFFFFFE) return;
    int k = 0;
    while (k < qtask_nelfs && qtask_elfs[k].image != elf) k++;
    if (k == qtask_nelfs) return;
    {   /* which SPU programs run (MNR_QTASK_SPU_ELFS=all or a list of names): the rest use their PPU versions */
        static const char *want = (const char *)-1;
        if (want == (const char *)-1) { want = getenv("MNR_QTASK_SPU_ELFS"); if (!want) want = qtask_spu_default; }
        if (strcmp(want, "all") && !strstr(want, qtask_elfs[k].name)) return;
    }
    uint32_t regs[6] = {1, 0x3FF00, ld_u32(task + 0x20), ld_u32(task + 0x24), ld_u32(task + 0x28), ld_u32(task + 0x2C)};
    int r = spu_run_func(elf, qtask_elfs[k].init, entry, regs, 0x3FF00, 60000000);
    st_u32(task + 0x1C, QTASK_EMPTY_OPD);
    static volatile long fails; static volatile long seen[32];
    if (r && PLAT_ATOMIC_INC(&fails) <= 10) printf("[qtask] SPU function 0x%x of %s (task 0x%08x) failed: %d\n", entry, qtask_elfs[k].name, task, r);
    if (PLAT_ATOMIC_INC(&seen[k]) == 1) printf("[qtask] running %s functions on the SPU core\n", qtask_elfs[k].name);
}
/* qTask runner (0x7B4318: manager, isMain, task): SPU versions (above); MNR_QTASK_STATS=1 prints how many
 * tasks ran, per PPU function, every 2 seconds (to tell long task chains from stalls). */
static uint32_t area_k;   /* the size of the map (two map sizes, below) */
void prehook_qtask_run(ctx_t *c) {
    if (area_k == 2 && ARG32(2) && ld_u32(ARG32(2) + 16) == 0x137E800) {   /* the grass on the terrain (0x55F660) has 512 as the size of the map; it stood in the air */
        uint32_t a = ld_u32(ARG32(2) + 32);
        if (a && ld_u32(a + 24) == 512) st_u32(a + 24, 1024);
    }
    if (ARG32(2)) qtask_run_spu(c, ARG32(2));
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_QTASK_STATS"); on = e && *e == '1'; }
    if (!on) return;
    static volatile long total;
    static struct { uint32_t fn; long n; } per[64];
    static plat_rwlock_t l = PLAT_RWLOCK_INIT;
    static uint32_t last;
    uint32_t task = ARG32(2), fd = task ? ld_u32(task + 0x1C) : 0, fn = (fd && fd != 0xFFFFFFFF && fd != 0xFFFFFFFE) ? ld_u32(fd) : fd;
    if (fn == G_FN_QTASK_STAT && (total % 997) == 0)
        printf("[qtask] 22f1c0 task 0x%08x args %08x %08x %08x %08x state %016llx\n", task, ld_u32(task + 0x20), ld_u32(task + 0x24),
               ld_u32(task + 0x28), ld_u32(task + 0x2C), (unsigned long long)ld_u64(task + 0x38));
    plat_rwlock_lock(&l);
    total++;
    int i = 0;
    while (i < 64 && per[i].n && per[i].fn != fn) i++;
    if (i < 64) { per[i].fn = fn; per[i].n++; }
    uint32_t now = plat_tick_ms32();
    if (now - last > 2000) {
        last = now;
        printf("[qtask] %ld tasks run:", total);
        for (int k = 0; k < 64 && per[k].n; k++) printf(" %08x x%ld", per[k].fn, per[k].n);
        printf("\n");
    }
    plat_rwlock_unlock(&l);
}

/* Havok hkSpuJobThreadPool::waitForCompletion replacement (see hooks.txt) */
void hook_havok_spu_wait(ctx_t *c) {
    static long n;
    uint32_t pool = ARG32(0);
    if (ld_u8(pool + 0x14)) {
        if (n++ < 3) printf("[havok] waitForCompletion on %d SPU workers skipped (jobs ran on the PPU)\n", (int)ld_u32(pool + 0x10));
        st_u8(pool + 0x14, 0);
    }
}

void prehook_async_physics_off(ctx_t *c) {
    static int said;
    if (ld_u8(G_HAVOK_ASYNC_FLAG)) { st_u8(G_HAVOK_ASYNC_FLAG, 0); if (!said++) printf("[havok] async physics job disabled (no SPU thread pool)\n"); }
}

/* MNR_UNLOCK_TRACKS=1 (launcher: "Unlock all career tracks"): every career track counts as unlocked, so a new player
 * can race any track an online room picks. The career's UnlockManager keeps its unlocks in a hash table of 128
 * buckets (entry: +0 hash, +32 unlocked, +33 new, +36 type, +48 next; manager +512 = number unlocked). Right after
 * LoadUnlocks has read a save (prehook_game_printf sees its closing log call) the tracks (type 2, eUAT_TRACK) are
 * marked unlocked. Like a real unlock, the next save keeps them. */
void career_unlock_tracks(uint32_t mgr) {
    static int on = -1;
    if (on < 0) on = getenv("MNR_UNLOCK_TRACKS") && atoi(getenv("MNR_UNLOCK_TRACKS"));
    if (!on || mgr < 0x10000) return;
    int n = 0, tracks = 0;
    for (uint32_t b = 0; b < 128; b++)
        for (uint32_t e = ld_u32(mgr + 4 * b), guard = 0; e && guard < 4096; e = ld_u32(e + 48), guard++)
            if (ld_u32(e + 36) == 2) { tracks++; if (!ld_u8(e + 32)) { st_u8(e + 32, 1); n++; } }
    if (n) st_u32(mgr + 512, ld_u32(mgr + 512) + n);
    printf("[career] unlock table 0x%08x: %d career tracks, %d newly unlocked (MNR_UNLOCK_TRACKS)\n", mgr, tracks, n);
}

#ifdef G_RACE_TYPE_LABELS
/* ------------------------------------------------------------------ extra race types */
/* The game has seven race types (0 Pure, 1 Action, 2 Last Kart Standing, 3 Time Trial, 4 Hot Seat, 5 Thug Race,
 * 6 Score Attack: the order of the gameplay Lua's mode table and of the online event settings), but its race setup
 * offers only Pure and Action. The PC version offers all seven (MNR_EXTRA_MODES=0 goes back to the game's two):
 * UIScreenRaceSetup::populateList builds the race type list widget (label table +192 = G_RACE_TYPE_LABELS, highest
 * index +200 = 1, value pointer +188 = screen+392) and clamps the saved choice to it; afterwards its label table and
 * highest index are replaced and a saved extra choice is put back. The widgets hang in a ring at screen+752 (each one's
 * link at widget+4: +0 previous, +4 next). Thug Race and Score Attack have no localized names, so they read in
 * English. */
static int extra_modes_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MNR_EXTRA_MODES");
        on = !(e && *e == '0');
        if (!on) printf("[modes] extra race types off (MNR_EXTRA_MODES=0): race setup offers Pure and Action only\n");
    }
    return on;
}
static void race_setup_ai_find(uint32_t self);
void f_00714448_orig(ctx_t *restrict c);
void hook_race_setup_list(ctx_t *c) {
    uint32_t self = (uint32_t)c->r[3];
    if (!extra_modes_on() || !self) { f_00714448_orig(c); return; }
    static uint32_t labels;   /* guest const char *[7]; the UI thread only */
    if (!labels) {
        static const char *extra[] = {"$RACE_SETUP_TYPE_LAST_KART", "$RACE_SETUP_TIME_TRIAL", "$KARTPARK_HOT_SEAT",
                                      "Thug Race", "Score Attack"};
        uint32_t t = gmalloc(7 * 4);
        st_u32(t, ld_u32(G_RACE_TYPE_LABELS));       /* the game's own Pure and Action labels */
        st_u32(t + 4, ld_u32(G_RACE_TYPE_LABELS + 4));
        for (unsigned i = 0; i < 5; i++) st_u32(t + 8 + 4 * i, gstrdup(extra[i], strlen(extra[i])));
        labels = t;
    }
    uint32_t saved = ld_u32(self + 392);
    f_00714448_orig(c);
    uint32_t ring = self + 752, guard = 0;
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) {
        uint32_t w = n - 4;
        if (ld_u32(w + 192) != G_RACE_TYPE_LABELS || ld_u32(w + 200) != 1) continue;
        st_u32(w + 192, labels);
        st_u32(w + 200, 6);
        if (saved >= 2 && saved <= 6 && ld_u32(w + 188) == self + 392) st_u32(self + 392, saved);
        static int nlog; if (nlog++ < 4) printf("[modes] race setup 0x%08x: race types 0-6 (current %u)\n", self, ld_u32(self + 392));
        break;
    }
    race_setup_ai_find(self);
}
/* Time Trial and Hot Lap with no AI: the single-player AI count (value screen+0x178, labels "0".."12" at 0x13801F8,
 * lowest index +196 = 3, highest +200 = 11) can go down to 0 in those two race types. The list is built once, so the
 * screen's update (0x718190) keeps the lowest index in step with the race type (screen+392: 3 Time Trial, 4 Hot Lap),
 * putting a count under 3 back to 3 in the other types. Score Attack (6) has no AI at all (0 to 0): the game keeps
 * points only for players, so AI karts always had 0; single player is you against your own best score (see sa_race_start). */
static uint32_t rs_ai_self, rs_ai_widget;   /* the UI thread only */
static void race_setup_ai_find(uint32_t self) {
    rs_ai_self = rs_ai_widget = 0;
    uint32_t ring = self + 752, guard = 0;
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) {
        uint32_t w = n - 4;
        if (ld_u32(w + 188) == self + 0x178 && ld_u32(w + 192) == 0x013801F8u && ld_u32(w + 196) == 3) { rs_ai_self = self; rs_ai_widget = w; return; }
    }
}
static void shuffle_off_poll(ctx_t *c, uint32_t screen); static void speed_row_poll(uint32_t screen); static void rt_row_poll(uint32_t screen);
void prehook_race_setup_update(ctx_t *c) {
    uint32_t self = (uint32_t)c->r[3];
    shuffle_off_poll(c, self); speed_row_poll(self); rt_row_poll(self);
    if (!self || self != rs_ai_self || !rs_ai_widget) return;
    uint32_t ring = self + 752, guard = 0, w = 0;   /* (still in this screen's list) */
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) if (n - 4 == rs_ai_widget) { w = rs_ai_widget; break; }
    if (!w || ld_u32(w + 188) != self + 0x178) return;
    uint32_t type = ld_u32(self + 392), lo = (type == 3 || type == 4 || type == 6) ? 0 : 3, hi = type == 6 ? 0 : 11;
    if (ld_u32(w + 196) == lo && ld_u32(w + 200) == hi) return;
    st_u32(w + 196, lo); st_u32(w + 200, hi);
    if (lo == 3 && ld_u32(self + 0x178) < 3) st_u32(self + 0x178, 3);
    if (hi == 0) st_u32(self + 0x178, 0);
    else if (ld_u32(self + 0x178) == 0 && lo == 3) st_u32(self + 0x178, 3);
    {   ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; c->r[3] = self; call_guest(c, 0x00718610u); *c = sv; }   /* (the screen's
         * apply, as a change on the row does: the race takes the count from there) */
    static int nlog; if (nlog++ < 8) printf("[modes] race setup: AI count from %u (race type %u, now %u AI)\n", lo, type, ld_u32(self + 0x178));
}

/* ------------------------------------------------------------------ Track Shuffle */
/* The online race setup (the one with the Visibility row: value screen+400, labels 0x1380258) gets one more row,
 * "Track Shuffle": Off, All Tracks, Hearted Tracks, Hearted Creators, This Creator. The host's game sends the choice to
 * Bombd in the event settings' unused word +0x78 (server/bombd/track-shuffle.patch), and the room then races a series
 * of the pool's tracks, dealt by the server (PLGarage mnrpc/shuffle), each downloaded by every player like any series
 * track. "This Creator" = tracks by the creator of the track the host picked.
 * The row is built the way UIScreenRaceSetup::populateList (0x714448) builds its toggle rows: a 212-byte
 * WidgetSlotToggle (operator new 0x1D7F80 with the function's tag), base vtable 0x141F958 then 0x141FDF8, the strings
 * +28 and +56 (""), +84 (empty), +112 (the class name), +160 (the caption); the value pointer +188, labels +192, lowest
 * +196, highest +200, +204 = 1, layout floats +12/+16; linked at the end of the ring at screen+752 (node = widget+4).
 * It's added just before the list is handed to the UI (0x6B2E20 called from 0x7155D0). The choice is kept for the
 * session (guest word shuffle_val); it's sent only while armed: from that race setup until the player is back in the
 * ModSpot or the menus, so a booth room or another player's room never shuffles. MNR_SHUFFLE=0 leaves the row out. */
static uint32_t shuffle_val;          /* guest u32: the row's value (0 = Off), kept between race setups */
static volatile int shuffle_armed;    /* the online race setup with the row was the last one shown */
static volatile int shuffle_off_armed;   /* the offline race setup with the row was the last one shown */
static volatile int game_online;      /* (defined with the state tracking below) */
static uint32_t shuffle_off_screen;
static void shuffle_off_new_round(void);
static int shuffle_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_SHUFFLE"); on = !(e && *e == '0'); }
    return on;
}
static uint32_t rs_call(ctx_t *t, uint32_t fn, uint32_t a, uint32_t b) {
    t->r[3] = a; t->r[4] = b; call_guest(t, fn); return (uint32_t)t->r[3];
}
static uint32_t toggle_row(ctx_t *t, uint32_t tag, uint32_t caption, uint32_t val, uint32_t labels, uint32_t top) {   /* a WidgetSlotToggle over the guest word val, 0..top; the caller links it (+4) into its list */
    static uint32_t s_empty, s_class;
    if (!s_class) { s_empty = gstrdup("", 0); s_class = gstrdup("WidgetSlotToggle", 16); }
    uint32_t w = rs_call(t, 0x001D7F80u, 212, tag);
    if (!w) return 0;
    for (uint32_t i = 0; i < 212; i += 4) st_u32(w + i, 0);
    st_u32(w + 0, 0x0141F958u);
    st_u32(w + 4, w + 4); st_u32(w + 8, w + 4);
    rs_call(t, 0x001D959Cu, w + 28, s_empty);
    rs_call(t, 0x001D959Cu, w + 56, s_empty);
    rs_call(t, 0x001D770Cu, w + 84, 0);
    rs_call(t, 0x001D959Cu, w + 112, s_class);
    st_u8(w + 153, 1);
    st_u32(w + 0, 0x0141FDF8u);
    rs_call(t, 0x001D959Cu, w + 160, caption);
    st_u32(w + 188, val); st_u32(w + 192, labels); st_u32(w + 196, 0); st_u32(w + 200, top); st_u32(w + 204, 1); st_u32(w + 208, 0);
    st_u32(w + 12, 0x4385ACCDu); st_u32(w + 16, 0x428C0000u);
    return w;
}
static int lua_run_chunk(ctx_t *c, uint32_t L, uint32_t src, uint32_t len, uint32_t name, char *out, size_t outn);
/* Road Trip's weapons (rtmode.h): the race setup's row, and what the room's settings and the server say */
static void rt_row(ctx_t *c, uint32_t screen); static void rt_row_poll(uint32_t screen);
static volatile int rt_armed, rt_online_armed, rt_room, rt_server;   /* rt_server: 1 it knows such rooms, -1 it doesn't, 0 not known */
static volatile unsigned rw_pads[4];   /* each player's second button word and, in bits 16 and 17, the left stick to a side (rtweap.h) */
static void rw_pad_seen(uint32_t port, uint32_t d) { unsigned x = ld_u16(d + 4 + 6 * 2); rw_pads[port] = ld_u16(d + 4 + 3 * 2) | (x < 0x40 ? 1u << 16 : x > 0xC0 ? 2u << 16 : 0); }
static int rt_files(void) { const char *e = getenv("MNR_RT_ITEMS"); return e && *e; }   /* this player has Road Trip's files */
/* ------------------------------------------------------------------ A fourth speed class */
/* The single-player race setup's Speed row (value screen+388, 0 Fast .. 2 Fastest, labels 0x13801E4) gets a fourth choice.
 * About 40 places in the game read the race's speed (race setup +0x2BC), and the one that turns it into the karts' physics
 * theme (0x322290: 0, 1, 2 = ThemeOne, Two, Three) takes any other number for the slowest. So the game goes on seeing
 * Fastest: the row shows a word of our own (sc_val), the screen gets the lower of it and 2, and when a kart is given
 * ThemeThree (0x5DC4C0: kart, theme number at kart+556) in such a race it gets number 20 instead, ThemeTwenty, a name the game
 * can build but has no table for. The table is made in the KartState Lua just before the theme is built (0x5DBB30 ->
 * BuildTunedTheme): a copy of ThemeThree with a higher topSpeed (38 there) and the engine torque to reach it.
 * Not in Time Trial and Score Attack: their best times and scores are kept. A Hot Lap has a board of its own for it (see
 * prehook_race_finished).
 * Online (casual rooms; not Time Trial, Hot Lap or Score Attack, whose times go on the boards): the host's choice goes to Bombd
 * in the top bit of the event settings' word +0x78 (Track Shuffle's word), and Bombd sends it back to everyone in the room
 * with the settings (server/bombd/extreme-rooms.patch); the race is of the fourth class only when it came back. Every game
 * tells the server at the ModSpot that it knows the class (mnrpc/hello): Bombd keeps a game that didn't out of such rooms, and
 * a room with one in it at Fastest. The row has the choice only on a server that answers.
 * Track Studio's Race Settings (the same screen, screen+0x28 = 0, no AI racers row) has a choice of its own, taken with
 * Select (0x71A124 saves the settings in the profile, where it is Fastest) for the Test Race and the Test Drive.
 * MNR_SPEED_CLASS=0 leaves the row alone, =<top speed> changes it; MNR_SPEED_CLASS_SET=<name>=<number>;... sets other numbers
 * of the theme (VehiclePhysicsParameters, or DriftV2Parameters with "drift." before the name) for tuning. */
static uint32_t sc_val, sc_widget, sc_screen;   /* guest u32: the row's value; the row and its screen (the UI thread only) */
static volatile int sc_armed;                   /* the race setup with the row was the last one shown, and the row is at the new class */
static volatile int sc_studio;                  /* Track Studio's Race Settings are at the new class */
static volatile int sc_edit_mode = -1;          /* the studio's tool (22: its Test Drive) */
static volatile int sc_in_studio;               /* in Track Studio's editor, or in a race started from it (from the game's state changes) */
static int sc_keep;                             /* the other race setups' row was at the new class last */
static int sc_is_online, sc_online_keep;        /* the race setup with the row is an online room's; its row was at the new class last */
static volatile int sc_online_armed;            /* ... and is at it now */
static volatile int sc_room;                    /* the room's settings, as the server sent them, are of the new class */
static volatile int sc_server;                  /* 1 the server knows rooms of the new class, -1 it doesn't, 0 not known */
#define SC_TOP 65.0   /* the class's top speed (Fastest: 38); 45 until v2026.12.27.0235 */
static double sc_top(void) {
    static double v = -1;
    if (v < 0) { const char *e = getenv("MNR_SPEED_CLASS"); v = e ? atof(e) : SC_TOP; if (v > 90) v = 90; if (v < 0) v = 0; }
    return v;
}
static uint32_t sc_name(void) { static uint32_t n; if (!n) n = gstrdup("Extreme", 7); return n; }
/* The room's settings reach every player as a sync object (0x4F5128: session manager, 0 or 1 made or changed / 2 removed, object
 * with its data at +0x54 and size at +0x58). The room screen's name for Fastest is the class's own meanwhile. */
static void sc_room_set(int on) {
    static uint32_t was;
    if (on == sc_room) return;
    if (!was) was = ld_u32(0x01380190u);
    st_u32(0x01380190u, on ? sc_name() : was);
    sc_room = on;
    printf("[speed] the room's races are %s\n", on ? "of the fourth speed class" : "of the game's own classes");
}
void prehook_room_settings(ctx_t *c) {
    uint32_t op = ARG32(1), o = ARG32(2);
    if (op > 1 || o < 0x10000 || ld_u32(o + 0x58) != 0x14C) return;
    uint32_t ev = ld_u32(o + 0x54); if (ev < 0x10000) return;
    sc_room_set(ld_u32(ev + 0x78) >> 31 && ld_u32(ev + 0x50) == 2 && sc_top() > 0);
    int rt = (ld_u32(ev + 0x78) >> 30 & 1) && rt_files();
    if (rt != rt_room) { rt_room = rt; printf("[roadtrip] the room's races have %s weapons\n", rt ? "Road Trip's" : "the game's own"); }
}
static int so_server(char *buf, size_t n); static void np_user_url(char *out, size_t n);
static int sc_hello(void *arg) {   /* tells the server what this game knows; its answer says what the server does */
    (void)arg;
    char srv[64], user[200], path[300], s[160] = ""; np_user_url(user, sizeof user);
    snprintf(path, sizeof path, "/mnrpc/hello?user=%s&can=extreme%s", user, rt_files() ? ",roadtrip,roadtrip2" : "");   /* 2: the weapons fly as in Road Trip; games before that would see them elsewhere */
    uint8_t *b = NULL; int n = *user && so_server(srv, sizeof srv) ? net_http_get(srv, path, &b) : -1;
    if (n > 0) { size_t k = (size_t)n < sizeof s - 1 ? (size_t)n : sizeof s - 1; memcpy(s, b, k); s[k] = 0; }
    free(b);
    int was = sc_server; if (n > 0) { sc_server = strstr(s, "extreme-rooms 1") ? 1 : -1; rt_server = strstr(s, "roadtrip-rooms 1") ? 1 : -1; }
    if (was != sc_server) printf("[speed] online rooms of the fourth speed class: %s\n", sc_server > 0 ? "the server has them" : "not on this server");
    return 0;
}
static void speed_row(uint32_t screen) {   /* the race setup's list has just been built */
    static uint32_t labels;
    sc_armed = 0; sc_online_armed = 0; sc_widget = 0;
    if (sc_top() <= 0) return;
    uint32_t ring = screen + 752, guard = 0, w = 0; int offline = 0, online = 0;
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) {
        if (ld_u32(n - 4 + 188) == screen + 388 && ld_u32(n - 4 + 192) == 0x013801E4u && ld_u32(n - 4 + 200) == 2) w = n - 4;
        if (ld_u32(n - 4 + 188) == screen + 0x178 && ld_u32(n - 4 + 192) == 0x013801F8u) offline = 1;   /* the AI racers row */
        if (ld_u32(n - 4 + 188) == screen + 400 && ld_u32(n - 4 + 192) == 0x01380258u) online = 1;        /* the Visibility row */
    }
    int studio = !online && ld_u32(screen + 0x28) == 0;
    sc_is_online = online;
    if (!w || !(offline || studio || (online && sc_server > 0 && sc_top() == SC_TOP && !getenv("MNR_SPEED_CLASS_SET")))) return;
    if (!labels) {
        uint32_t l = gmalloc(4 * 4);
        for (uint32_t i = 0; i < 3; i++) st_u32(l + 4 * i, ld_u32(0x013801E4u + 4 * i));
        st_u32(l + 12, sc_name());
        sc_val = gmalloc(4); st_u32(sc_val, 0); labels = l;
    }
    uint32_t now = ld_u32(screen + 388);
    st_u32(sc_val, now == 2 && (studio ? sc_studio : online ? sc_online_keep : sc_keep) ? 3 : now);   /* (kept between race setups) */
    st_u32(w + 188, sc_val); st_u32(w + 192, labels); st_u32(w + 200, 3);
    sc_widget = w; sc_screen = screen;
    static int nlog; if (nlog++ < 4) printf("[speed] %s 0x%08x: a fourth speed class (current %u)\n", studio ? "Track Studio's race settings" : online ? "online race setup" : "race setup", screen, ld_u32(sc_val));
}
static void speed_row_poll(uint32_t screen) {   /* before each update of the race setup screen */
    if (!sc_widget || screen != sc_screen) return;
    uint32_t type = ld_u32(screen + 392), top = type == 3 || type == 6 || (type == 4 && sc_is_online) ? 2 : 3, v = ld_u32(sc_val);
    if (ld_u32(sc_widget + 188) != sc_val) return;
    if (ld_u32(sc_widget + 200) != top) st_u32(sc_widget + 200, top);
    if (v > top) st_u32(sc_val, v = top);
    st_u32(screen + 388, v > 2 ? 2 : v);
    if (sc_is_online) {
        sc_online_keep = v == 3;
        if (sc_online_armed != (v == 3)) { sc_online_armed = v == 3; static int nlog; if (nlog++ < 12) printf("[speed] online: the fourth speed class is %s\n", v == 3 ? "on" : "off"); }
        return;
    }
    if (ld_u32(screen + 0x28) == 0) return;   /* (Track Studio's: with Select) */
    sc_keep = v == 3;
    if (sc_armed != (v == 3)) { sc_armed = v == 3; static int nlog; if (nlog++ < 12) printf("[speed] the fourth speed class is %s\n", sc_armed ? "on" : "off"); }
}
void prehook_race_setup_changed(ctx_t *c) {   /* 0x718610 (screen): a row was changed; the game copies the speed (+388) to the race's settings (+124) here, before the next update */
    speed_row_poll(ARG32(0));
}
void prehook_race_settings_copy(ctx_t *c) {   /* 0x481240 (race setup, settings): from Track Studio's Race Settings, on Select */
    if ((uint32_t)c->lr != 0x71A128u || !sc_screen || ARG32(1) != sc_screen + 0x2C) return;   /* (the rows may be gone by now) */
    int on = ld_u32(sc_val) == 3;
    static int nlog; if (nlog++ < 12) printf("[speed] Track Studio: speed class %u saved as %u\n", ld_u32(sc_val), ld_u32(ARG32(1) + 0x50));
    int was = sc_studio; sc_studio = on;
    if (on == was) return;
    /* The game gives the editor's kart its class when the editor opens and after a Test Race only (0x3A44F0, 0x3D5480: every
     * kart of the list at 0x14F3FBC): a Test Drive before that kept the old one. */
    uint32_t list = 0x014F3FBCu, val = ld_u32(sc_val), guard = 0; ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    for (uint32_t n = ld_u32(list + 4); n >= 0x10000 && n != list && guard < 16; n = ld_u32(n + 4), guard++)
        rs_call(c, 0x005DC4C0u, n - 0x48, on ? 20 : val < 3 ? val + 1 : 3);
    *c = sv;
}
static uint32_t race_setup_now(ctx_t *c);
static int speed_race(ctx_t *c) {   /* the race now is one of the fourth class (not career, split screen, or a Hot Lap booth's: its board, 2) */
    if (game_online ? !sc_room : !(sc_in_studio ? sc_studio : sc_armed)) return 0;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    uint32_t s = race_setup_now(c); *c = sv;
    if (game_online) return s && ld_u32(s + 0x2BC) == 2;
    return s && ld_u32(s + 0x2BC) == 2 && !ld_u8(s + 0x2F7) && !ld_u8(s + 0x2EF) && ld_u32(s + 0x2C8) != 2;
}
void prehook_kart_theme_set(ctx_t *c) {   /* 0x5DC4C0 (kart, theme number) */
    uint32_t lr = (uint32_t)c->lr;
    if (ARG32(1) != 3) return;
    if (lr == 0x3A44F4u || lr == 0x3D5484u) { if (!sc_studio) return; }   /* Track Studio's Test Drive: from the settings, no race */
    else if (!speed_race(c)) return;
    c->r[4] = 20;
}
static volatile int sc_player;   /* a kart of a player on this PC runs the fourth class now */
void prehook_kart_theme_load(ctx_t *c) {   /* 0x5DBB30 (kart, ...): builds the kart's theme in the KartState Lua */
    { uint32_t k = ld_u32(ARG32(0) + 340); if (k >= 0x10000 && ld_u32(k + 80) == 1) sc_player = ld_u32(ARG32(0) + 556) == 20; }
    if (ld_u32(ARG32(0) + 556) != 20) return;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    uint32_t st = rs_call(c, 0x001FE2C4u, 0x0143ABA4u, 0x00DCC370u), L = st >= 0x10000 ? ld_u32(st + 24) : 0;
    if (L) {
        static uint32_t src, name; static int len;
        if (!src) {
            char x[2048]; int n = snprintf(x, sizeof x, "if VehicleThemes.ThemeTwenty ~= nil then return 'there' end "
                "local t = karttuning_deepcopy(VehicleThemes.ThemeThree) local p = t.VehiclePhysicsParameters "
                "t.DriftV2Parameters = t.DriftV2Parameters or {} local d = t.DriftV2Parameters "
                "p.maxEngineTorque = p.maxEngineTorque * %g / p.topSpeed p.topSpeed = %g ", sc_top(), sc_top());
            for (const char *q = getenv("MNR_SPEED_CLASS_SET"); q && *q; ) {   /* letters and digits = a number only: nothing else reaches Lua */
                char k[40]; double v; int used = 0, dr = !strncmp(q, "drift.", 6); if (dr) q += 6;
                if (sscanf(q, "%39[A-Za-z0-9_]=%lf%n", k, &v, &used) == 2 && n < (int)sizeof x - 160) n += snprintf(x + n, sizeof x - n, "%s.%s = %g ", dr ? "d" : "p", k, v);
                q += used; while (*q && *q != ';') q++; while (*q == ';') q++;
            }
            n += snprintf(x + n, sizeof x - n, "VehicleThemes.ThemeTwenty = t return 'made, top speed ' .. p.topSpeed .. ', torque ' .. p.maxEngineTorque");
            name = gstrdup("=mnr_speed", 10); len = n; PLAT_FENCE(); src = gstrdup(x, (size_t)n);
        }
        char r[96] = ""; int rc = lua_run_chunk(c, L, src, (uint32_t)len, name, r, sizeof r);
        if (rc || strcmp(r, "there")) printf("[speed] ThemeTwenty: %s\n", rc ? "failed" : r);
        if (rc) { st_u32((uint32_t)sv.r[3] + 556, 3); }   /* (the fastest of the game's own) */
    }
    *c = sv;
}
/* Braking in a drift (every race, every speed; suggested on Discord, as in Mario Kart 8 and Road Trip). The game ends a drift as soon as the
 * kart is not on the gas (0x526050: gas and brake are one number, state +648, -1 gas .. +1 brake, both held = 0). Here a held
 * brake keeps it: the kart follows a speed that falls steadily (db_rate) to a part of the drift's own (db_keep) and stays
 * there, on the brake or the gas as needed (sliding alone slows a kart more than its brakes do; without the gas it stopped),
 * the drift's push (targets at drift +148 / +152) comes down with it, and the stick reaches further: tighter into the turn,
 * wider out of it (35% more than the game's own 110 into the turn; the game's 65 centred, 30 away and force 5000 change in step).
 * Kart state = kart + 220: +552 velocity, +604 drifting, +640 steering, +648 gas/brake. Input = kart + 1240.
 * MNR_DRIFT_BRAKE=0 off, =2 only in the fourth speed class; MNR_DRIFT_BRAKE_SET=<brake 0-1>,<turning rate with the stick
 * into the turn>,<centred>,<away from it>,<turning force>,<speed kept 0-1>,<speed lost per second>. */
static struct { volatile uint32_t kart; volatile int held; volatile float top, goal; } db_pad[4];   /* top: the speed the drift holds without the brake; goal: with it, now */
static float db_brake = 0.25f, db_in = 148.5f, db_mid = 51, db_out = -19, db_force = 8500, db_keep = 0.6f, db_rate = 12;
static int db_mode(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("MNR_DRIFT_BRAKE_SET"); if (e) sscanf(e, "%f,%f,%f,%f,%f,%f,%f", &db_brake, &db_in, &db_mid, &db_out, &db_force, &db_keep, &db_rate);
        e = getenv("MNR_DRIFT_BRAKE"); v = e ? atoi(e) : 1;
    }
    return v;
}
static int db_on(uint32_t kart) {   /* this kart: a player's, drifting, with the brake held */
    if (!db_mode() || (db_mode() == 2 && !sc_player) || !ld_u8(kart + 220 + 604)) return 0;
    for (int i = 0; i < 4; i++) if (db_pad[i].kart == kart) return db_pad[i].held;
    return 0;
}
static float kart_speed(uint32_t s) {
    float x = ld_f32(s + 552), y = ld_f32(s + 556), z = ld_f32(s + 560); return sqrtf(x * x + y * y + z * z);
}
void prehook_kart_pad(ctx_t *c) {   /* 0x5F3FF8 (the player's controller): the pad's actions become the kart's input */
    uint32_t p = ARG32(0), k = ld_u32(p + 92), a = ld_u32(p + 284);
    if (k < 0x10000 || a < 0x10000) return;
    uint32_t port = ld_u32(a + 4); if (port > 3) return;
    uint32_t brake = ld_u32(0x01492EC4u + 4 * port);   /* (the gas is at 0x01492E84) */
    db_pad[port].held = brake >= 0x10000 && ld_u8(brake + 72) != 0; db_pad[port].kart = k;
    if (!ld_u8(k + 220 + 604)) db_pad[port].top = 0;
    if (!db_pad[port].top || !db_pad[port].held) db_pad[port].goal = 0;
}
void prehook_kart_step(ctx_t *c) {   /* 0x80AC40 (vehicle, input, dt) */
    uint32_t in = ARG32(1);
    if (in < 0x10000 || !db_on(in - 1240)) return;
    float v = kart_speed(in - 1240 + 220), dt = (float)c->f[1].d, want = db_brake;
    if (!(dt > 0 && dt < 0.1f)) dt = 1 / 60.f;
    for (int i = 0; i < 4; i++) if (db_pad[i].kart == in - 1240 && db_pad[i].top > 0) {
        float low = fmaxf(db_pad[i].top * db_keep, 10);   /* (the game ends a drift below 8) */
        float g = db_pad[i].goal > 0 ? db_pad[i].goal - db_rate * dt : v; if (g < low) g = low;
        db_pad[i].goal = g; want = fminf(fmaxf((v - g) * 0.4f, -1), db_brake);
    }
    st_f32(in + 4, want);   /* (with the gas let go the game would brake fully: the same either way) */
}
void f_00526050_orig(ctx_t *restrict c); void f_00526558_orig(ctx_t *restrict c);
void hook_drift_state(ctx_t *c) {   /* 0x526050 (drift, input): starts and ends the drift */
    uint32_t o = ld_u32(ARG32(0) + 8), s = o >= 0x10000 ? ld_u32(o + 1160) : 0;
    if (s < 0x10000 || !db_on(s - 220) || ld_f32(s + 648) < 0) { f_00526050_orig(c); return; }
    float was = ld_f32(s + 648);
    st_f32(s + 648, -0.01f); f_00526050_orig(c); st_f32(s + 648, was);
    static int nlog; if (nlog++ < 6) printf("[speed] braking in a drift: %s\n", ld_u8(s + 604) ? "it goes on" : "it ended");
}
void hook_drift_forces(ctx_t *c) {   /* 0x526558 (drift, step): its turn and push */
    uint32_t d = ARG32(0), o = ld_u32(d + 8), s = o >= 0x10000 ? ld_u32(o + 1160) : 0;
    if (s < 0x10000 || !db_on(s - 220)) { f_00526558_orig(c); return; }
    float goal = 0;
    for (int i = 0; i < 4; i++) if (db_pad[i].kart == s - 220) { db_pad[i].top = fmaxf(ld_f32(d + 148), ld_f32(d + 152)); goal = db_pad[i].goal; }
    /* +140 stick into the turn, blended with +84 (centred) by the game; +76 away from it, one fixed rate: blended here */
    static const uint32_t at[6] = {140, 84, 76, 116, 148, 152}; uint32_t was[6];
    for (int i = 0; i < 6; i++) was[i] = ld_u32(d + at[i]);
    for (uint32_t k = 148; k <= 152; k += 4) if (goal > 0 && ld_f32(d + k) > goal) st_f32(d + k, goal);
    float steer = fabsf(ld_f32(s + 640)); if (!(steer < 1)) steer = 1;
    st_f32(d + 140, db_in); st_f32(d + 84, db_mid); st_f32(d + 76, db_mid + (db_out - db_mid) * steer); st_f32(d + 116, db_force);
    f_00526558_orig(c);
    for (int i = 0; i < 6; i++) st_u32(d + at[i], was[i]);
}
static void studio_size_row(ctx_t *c);
void prehook_rs_list_commit(ctx_t *c) {   /* 0x6B2E20 (list, 1): only populateList's call, and Theme Select's */
    if ((uint32_t)c->lr == 0x7AB1F0u) { studio_size_row(c); return; }
    if ((uint32_t)c->lr != 0x7155D0u) return;
    speed_row(ARG32(0) - 736); rt_row(c, ARG32(0) - 736);
    if (!shuffle_on()) return;
    uint32_t screen = ARG32(0) - 736, ring = screen + 752, guard = 0;
    int online = 0, offline = 0;
    for (uint32_t n = ld_u32(ring + 4); n && n != ring && guard < 64; n = ld_u32(n + 4), guard++) {
        uint32_t w = n - 4;
        if (ld_u32(w + 188) == screen + 400 && ld_u32(w + 192) == 0x01380258u) online = 1;
        if (ld_u32(w + 188) == screen + 0x178 && ld_u32(w + 192) == 0x013801F8u) offline = 1;   /* the AI racers row */
        if (shuffle_val && ld_u32(w + 188) == shuffle_val) return;   /* already there */
    }
    shuffle_armed = 0; shuffle_off_armed = 0;
    if (!online && !offline) return;
    static uint32_t labels, tag, s_caption;
    if (!labels) {
        static const char *v[] = {"Off", "All Tracks", "Hearted Tracks", "Hearted Creators", "This Creator"};
        labels = gmalloc(5 * 4);
        for (unsigned i = 0; i < 5; i++) st_u32(labels + 4 * i, gstrdup(v[i], strlen(v[i])));
        shuffle_val = gmalloc(4); st_u32(shuffle_val, 0);
        tag = gstrdup("UIScreenRaceSetup::populateList", 31);
        s_caption = gstrdup("Track Shuffle", 13);
    }
    ctx_t t = *c; t.r[1] -= 1024;
    if (ld_u32(shuffle_val) > 4) st_u32(shuffle_val, 0);
    uint32_t w = toggle_row(&t, tag, s_caption, shuffle_val, labels, 4);
    if (!w) return;
    uint32_t node = w + 4, tail = ld_u32(ring);
    st_u32(tail + 4, node); st_u32(node, tail); st_u32(node + 4, ring); st_u32(ring, node);
    if (online) shuffle_armed = 1;
    else { shuffle_off_armed = 1; shuffle_off_screen = screen; shuffle_off_new_round(); }
    static int nlog; if (nlog++ < 4) printf("[shuffle] %s race setup 0x%08x: Track Shuffle row (current %u)\n", online ? "online" : "offline", screen, ld_u32(shuffle_val));
}
/* Hearted Tracks: the favorites a player sets in the game (up to 256 creation ids at *(0xF035A0) + 0x61C, tracks, karts and
 * characters alike) are kept in the save and never sent, so the server had no hearted tracks for anyone. The list goes
 * to PLGarage (mnrpc/shuffle/favorites) under a random number made at each start; the requests for tracks carry that
 * number (online in the pool word's upper bits). A server that doesn't know the request gets the plain pool. */
enum { FAV_NONE, FAV_SENDING, FAV_SENT, FAV_FAILED };
static volatile int fav_state;
static uint32_t fav_ids[256], fav_n, fav_list;
static int so_server(char *buf, size_t n);
static int fav_send(void *arg) {
    (void)arg;
    char srv[64], path[3400]; size_t o = (size_t)snprintf(path, sizeof path, "/mnrpc/shuffle/favorites?list=%u&ids=", fav_list);
    for (uint32_t i = 0; i < fav_n; i++) o += (size_t)snprintf(path + o, sizeof path - o, "%s%u", i ? "," : "", fav_ids[i]);
    uint8_t *b = NULL; int n = so_server(srv, sizeof srv) ? net_http_get(srv, path, &b) : -1; free(b);
    printf("[shuffle] %u favorite(s) %s\n", fav_n, n > 0 ? "sent to the server" : "not sent (no answer)");
    fav_state = n > 0 ? FAV_SENT : FAV_FAILED;
    return 0;
}
static void fav_update(void) {   /* on the game thread: sends the list if it isn't there yet or has changed */
    uint32_t base = ld_u32(0x00F035A0u), ids[256], n = 0;
    if (!base || fav_state == FAV_SENDING) return;
    for (uint32_t i = 0; i < 256; i++) { uint32_t v = ld_u32(base + 0x61C + 4 * i); if (v) ids[n++] = v; }
    if (fav_state == FAV_SENT && n == fav_n && !memcmp(ids, fav_ids, 4 * n)) return;
    if (!fav_list) { fav_list = (uint32_t)(plat_filetime_now() * 2654435761u ^ (uint32_t)(uintptr_t)&base * 40503u) & 0x07FFFFFFu; if (!fav_list) fav_list = 1; }
    memcpy(fav_ids, ids, 4 * n); fav_n = n; fav_state = FAV_SENDING;
    if (!plat_thread_create(NULL, fav_send, NULL, 1 << 20, 0)) fav_state = FAV_FAILED;
}
static uint32_t fav_wait(int ms) {   /* the list's number once the server has it, 0 if it doesn't answer in time */
    for (; fav_state == FAV_SENDING && ms > 0; ms -= 10) plat_sleep_ms(10);
    return fav_state == FAV_SENT ? fav_list : 0;
}
void prehook_send_event_settings(ctx_t *c) {   /* NetGameSessionManager::SendEventSettingsUpdate (this, settings 0x14C) */
    uint32_t ev = ARG32(1);
    if (!ev) return;
    uint32_t pool = (shuffle_armed && shuffle_val) ? ld_u32(shuffle_val) : 0;
    uint32_t list = 0;
    if (pool == 2) { fav_update(); list = fav_wait(3000); }
    int x = sc_online_armed && ld_u32(ev + 0x50) == 2;
    st_u32(ev + 0x78, (pool <= 4 ? pool | list << 3 : 0) | (x ? 0x80000000u : 0) | (rt_online_armed ? 0x40000000u : 0));   /* (the list's number has 27 bits) */
    if (x) { static int nlog; if (nlog++ < 8) printf("[speed] event settings sent for the fourth speed class\n"); }
    if (pool) { static int nlog; if (nlog++ < 8) printf("[shuffle] event settings sent with Track Shuffle pool %u (track %u)\n", pool, ld_u32(ev + 0x40)); }
}

/* Offline Track Shuffle (single-player race setup: the row comes after Difficulty). With no room to deal a series, the
 * PC picks one track at a time: the next track of the player's pool comes from the server (PLGarage
 * mnrpc/shuffle/next, the same order as online), the game downloads it with its own creation download (as a room's
 * series tracks: FUN_004e30d8 request, our callback), and when the race loads (EnterRace_LoadTrack 0x48D9C0) its
 * race settings get that track (+720 = creation id; FUN_0064f4e0 finds its file). The next one is fetched while this
 * race runs. A track that isn't ready in time, or no answer from the server, leaves the race on the chosen track.
 * DLC tracks are in the pool when this PC has DLC licences (DRM-*.EDAT); without any, the server leaves them out.
 * "This Creator" starts on the chosen track (the creator's), then the creator's other tracks. */
enum { SO_IDLE, SO_FETCHING, SO_PICKED, SO_DOWNLOADING, SO_READY, SO_NONE };
static volatile uint32_t so_id, so_pool, so_hint, so_last;
static volatile uint32_t so_from;   /* the pool so_id was picked from (the row passes All Tracks on its way to the others) */
static char so_name[96];
static uint32_t so_cb, so_req, so_str;
#define SO_TRACKS_MGR() ld_u32(ld_u32(0x0137F3E0u) + 20)   /* the creation manager FUN_0064f4e0 looks tracks up in */

static int so_has_dlc(void) {
    static int h = -1;
    if (h < 0) {
        h = 0;
        char p[PLAT_PATH_MAX];
        for (int i = 1; i <= 80 && !h; i++) {
            snprintf(p, sizeof p, "%s" PSEP "hdd0" PSEP "game" PSEP "BCUS98167" PSEP "USRDIR" PSEP "DRM-%d.EDAT", mnr_root_dir(), i);
            FILE *f = fopen(p, "rb"); if (f) { h = 1; fclose(f); }
        }
    }
    return h;
}
static int so_server(char *buf, size_t n) {   /* PLGarage on the launcher's server (MNR_HOSTS), port 10050 */
    const char *e = getenv("MNR_SHUFFLE_SERVER");
    if (e && *e) { snprintf(buf, n, "%s", e); return 1; }
    const char *h = getenv("MNR_HOSTS"), *eq = h ? strchr(h, '=') : NULL;
    if (!eq) return 0;
    size_t l = strcspn(eq + 1, ";, ");
    if (!l || l > 45) return 0;
    snprintf(buf, n, "%.*s:10050", (int)l, eq + 1);
    return 1;
}
static void np_user_url(char *user, size_t n) {   /* the player's online name, for a request to the server */
    const char *u = getenv("MNR_NP_ID"); size_t o = 0; user[0] = 0;
    for (size_t i = 0; u && u[i] && o + 4 < n; i++) {
        unsigned char ch = (unsigned char)u[i];
        if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.') { user[o++] = (char)ch; user[o] = 0; }
        else o += (size_t)snprintf(user + o, n - o, "%%%02X", ch);
    }
}
static int so_fetch(void *arg) {
    (void)arg;
    char srv[64], user[200], path[512];
    uint32_t pool = so_pool, list = pool == 2 ? fav_wait(5000) : 0;
    so_from = pool;
    np_user_url(user, sizeof user);
    snprintf(path, sizeof path, "/mnrpc/shuffle/next?user=%s&pool=%u&track=%u&dlc=%d&list=%u", user, pool, so_hint, so_has_dlc(), list);
    uint8_t *b = NULL;
    int n = so_server(srv, sizeof srv) ? net_http_get(srv, path, &b) : -1;
    uint32_t id = 0; so_name[0] = 0;
    if (n > 0) {
        char *t = malloc((size_t)n + 1); memcpy(t, b, (size_t)n); t[n] = 0;
        const char *q = strstr(t, "\"id\":");
        if (q) id = (uint32_t)strtoul(q + 5, NULL, 10);
        q = strstr(t, "\"name\":\"");
        if (q) { q += 8; size_t o = 0; while (*q && *q != '"' && o + 1 < sizeof so_name) { if (*q == '\\' && q[1]) q++; so_name[o++] = *q++; } so_name[o] = 0; }
        free(t);
    }
    free(b);
    if (id) { so_id = id; printf("[shuffle] offline: next track %u \"%s\" (pool %u)\n", id, so_name, pool); so_state = SO_PICKED; }
    else { printf("[shuffle] offline: no track from the server (%s)\n", n < 0 ? "no answer" : "nothing in the pool"); so_state = SO_NONE; }
    return 0;
}
static void so_fetch_start(void) {
    if (so_state != SO_IDLE) return;
    if (so_pool == 2) fav_update();
    so_state = SO_FETCHING;
    if (!plat_thread_create(NULL, so_fetch, NULL, 1 << 20, 0)) so_state = SO_NONE;
}
static int so_on_hdd(ctx_t *t, uint32_t id, char *path, size_t n) {   /* the track's file is known to the game */
    t->r[3] = so_str; t->r[4] = SO_TRACKS_MGR(); t->r[5] = id; call_guest(t, 0x0064F4E0u);
    uint32_t len = ld_u32(so_str + 16), data = ld_u32(so_str + 12);
    if (path) snprintf(path, n, "%s", len && data ? (const char *)gp(data) : "");
    t->r[3] = so_str; call_guest(t, 0x001D4BE4u);
    return len != 0;
}
static void so_dl_done(ctx_t *c) {   /* the download's callback: (handle r3:r4, the creation r5, context r6, 1 = downloaded r7) */
    uint32_t cr = (uint32_t)c->r[5]; int ok = (uint32_t)c->r[7] == 1, added = 0;
    if (ok && cr) {   /* as TrackDownloadedCallback (0x4A66B4): hand the creation to the game's list (FUN_0066fea8(creation, 1)) */
        if (!so_name[0]) snprintf(so_name, sizeof so_name, "%s", (const char *)gp(cr + 680));
        ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
        t.r[3] = cr; t.r[4] = 1; call_guest(&t, 0x0066FEA8u); added = (uint32_t)t.r[3] != 0;
    }
    printf("[shuffle] offline: download of %u \"%s\" %s\n", so_id, so_name, !ok ? "failed" : added ? "done" : "done, but the game didn't take it");
    so_state = ok && added ? SO_READY : SO_NONE;
}
static void so_tick(ctx_t *c) {   /* SO_PICKED, on the game thread: download the picked track unless the game has it */
    so_state = SO_DOWNLOADING;
    if (!so_cb) {
        so_cb = host_register(so_dl_done, "shuffle_downloaded");
        so_req = gmalloc(64); so_str = gmalloc(64);
        for (uint32_t i = 0; i < 64; i += 4) { st_u32(so_req + i, 0); st_u32(so_str + i, 0); }
    }
    ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
    char path[300];
    if (so_on_hdd(&t, so_id, path, sizeof path)) { printf("[shuffle] offline: %u is already here (%s)\n", so_id, path); so_state = SO_READY; return; }
    for (uint32_t i = 0; i < 16; i += 4) st_u32(so_req + i, 0);
    for (uint32_t i = 112; i < 128; i += 4) st_u32((uint32_t)t.r[1] + i, 0);   /* the two stack arguments (+116, +124) */
    t.r[3] = so_req; t.r[4] = so_id; t.r[5] = 0; t.r[6] = so_cb; t.r[7] = 0; t.r[8] = t.r[9] = t.r[10] = 1;
    call_guest(&t, 0x004E30D8u);
    int ok = 0; for (uint32_t i = 0; i < 16; i += 4) if (ld_u32(so_req + i)) ok = 1;
    printf("[shuffle] offline: downloading %u %s\n", so_id, ok ? "started" : "refused (not signed in?)");
    if (!ok) so_state = SO_NONE;
}
static void shuffle_off_new_round(void) {   /* the offline race setup with the row was shown */
    if (so_state == SO_NONE) so_state = SO_IDLE;
}
static void shuffle_off_poll(ctx_t *c, uint32_t screen) {   /* the race setup's update: follow the row's value */
    (void)c;
    if (!shuffle_off_armed || screen != shuffle_off_screen || !shuffle_val) return;
    uint32_t pool = ld_u32(shuffle_val);
    if (pool != so_pool) {   /* a new pool: forget the old pick (a download in flight finishes on its own) */
        so_pool = pool; so_hint = 0;
        if (so_state != SO_FETCHING && so_state != SO_DOWNLOADING) so_state = SO_IDLE;
    }
    if (so_from != pool && (so_state == SO_PICKED || so_state == SO_READY || so_state == SO_NONE)) so_state = SO_IDLE;   /* it finished since: not this pool's */
    if (pool >= 1 && pool <= 3) so_fetch_start();   /* This Creator needs the chosen track: from the first race */
}
void prehook_enter_race_track(ctx_t *c) {   /* EnterRace_LoadTrack (helper): race settings at helper+112, track +720 */
    uint32_t rs = ld_u32(ARG32(0) + 112);
    {   /* MNR_FORCE_TRACK=<creation id> (tests): every offline race is on that track, which must be downloaded */
        const char *e = getenv("MNR_FORCE_TRACK"); if (e && rs && !game_online) { printf("[test] track %u -> %s\n", ld_u32(rs + 720), e); st_u32(rs + 720, (uint32_t)atoi(e)); return; }
    }
    if (!rs || !shuffle_off_armed || game_online || !shuffle_val) return;
    uint32_t pool = ld_u32(shuffle_val), cur = ld_u32(rs + 720);
    if (!pool || pool > 4) return;
    if (pool == 4 && !so_hint && cur != so_last) so_hint = cur;
    if (so_state == SO_READY && so_from != pool) { so_pool = pool; so_state = SO_IDLE; }
    if (so_state == SO_READY) {
        ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
        char path[300];
        if (so_on_hdd(&t, so_id, path, sizeof path)) {
            st_u32(rs + 720, so_id); so_last = so_id;
            printf("[shuffle] offline race: track %u \"%s\" instead of %u (%s)\n", so_id, so_name, cur, path);
        } else printf("[shuffle] offline race: track %u isn't in the game's list after its download; racing %u\n", so_id, cur);
        so_state = SO_IDLE;
    } else printf("[shuffle] offline race: the next track isn't ready (state %d); racing the chosen track %u\n", so_state, cur);
    if (so_state == SO_NONE) so_state = SO_IDLE;
    so_fetch_start();   /* the next one, while this race runs */
}

/* Last Kart Standing: the game's lastKartStandingLogic is an empty placeholder (its body was removed; the mode table
 * points the race type at the plain race logic), so the PC build supplies one, in Lua, run in the gameplay script's
 * own state when a race mode's setup calls GameplayInitDriver (every mode does, once per kart). Each time the leader
 * completes a lap (counted from its race progress), the last karts still racing are out (finished where they are; "last"
 * by race progress too: on some Track Studio tracks GameplayGetRacePosition gives every kart the same value, the lap):
 * ceil((karts - 1) / laps) of them, at least one, so the field is down to one kart by the last lap (8 karts, 9 laps: one
 * a lap, won after lap 7; 12 karts, 3 laps: four a lap). A kart reaching the finish finishes normally; so does the one
 * kart left once all the others are out (the winner). GameplayUpdateLoop looked up its mode's logic before the setup ran, but it reads the
 * global gameMode again every frame: during a Last Kart Standing setup that global is pointed at the new logic too.
 * Online every PC runs the logic for every kart; a kart finished over the network (knocked out on the PC that runs it)
 * then reports 1.01 complete: one that jumps there from short of the line counts as knocked out here too (finished here
 * the same way, for its banner and results time), and only progress below 1 counts towards the leader's laps.
 * Installed even with MNR_EXTRA_MODES=0, so a player who joins such a race runs the same rules. */
static const char lks_lua[] =
    "mnrLastKartSkip = nil\n"
    "if mnrLastKartLogic == nil then\n"
    "  local function fresh() return {seen = {}, out = {}, pos = {}, pct = {}, opct = {}, n = 0, nout = 0, laps = 0, done = 0, started = false, frames = 0, L = nil} end\n"
    "  mnrLastKart = fresh()\n"
    "  local function logic(kart, id, modeData)\n"
    "    local s = mnrLastKart\n"
    "    local pct = GameplayUpdateAndGetPctComplete(kart, id, true)\n"
    "    GameplayUpdateLapTimes(kart, id)\n"
    "    local started = GameplayIsRaceStarted(kart)\n"
    "    if started then s.started = true elseif s.started then s = fresh() mnrLastKart = s end\n"
    "    s.frames = s.frames + 1\n"
    /* a Track Studio Test Race also has the studio's own test drive kart, left at the start: the game gives it no place */
    "    local pos = GameplayGetRacePosition(kart, true)\n"   /* (its own place: see hook_race_position) */
    "    if not s.seen[kart] and pos < 0 then return false end\n"
    "    if not s.seen[kart] then s.seen[kart] = true s.n = s.n + 1 end\n"
    "    if s.out[kart] then s.opct[kart] = pct return true end\n"
    "    local prev = s.pct[kart]\n"
    "    s.pos[kart] = pos s.pct[kart] = pct\n"
    "    local lap = GameplayGetJustFinishedLap(kart, id)\n"
    "    s.lastPos = pos s.lastLap = lap s.lastPct = pct\n"
    "    if s.L == nil then s.L = GameplayGetNumLapsInRace() end\n"
    "    if s.L ~= nil and s.L > 0 and pct > 0 and pct < 1 then\n"
    "      local done = pct * s.L\n"
    "      done = done - done % 1\n"
    "      if done > s.laps then s.laps = done end\n"
    "    end\n"
    "    if pct >= 1 and prev ~= nil and prev < 0.97 and s.L ~= nil and s.laps < s.L then\n"
    "      s.out[kart] = true s.nout = s.nout + 1 s.done = s.done + 1 s.gone = (s.gone or 0) + 1\n"
    "      s.why = 'lap ' .. s.laps .. ': finished over the network at ' .. string.format('%.3f', prev)\n"
    "      GameplaySetRaceFinished(kart, id, true, s.laps)\n"
    "      return true\n"
    "    end\n"
    "    if pct >= 1 or (started and s.n >= 2 and s.n - s.nout <= 1 and s.nout == s.done) then\n"
    "      s.out[kart] = true s.nout = s.nout + 1\n"
    "      GameplaySetRaceFinished(kart, id, true)\n"
    "      return true\n"
    "    end\n"
    "    local target = 0\n"
    "    if s.L ~= nil and s.L > 0 and s.laps < s.L then\n"
    "      local per = ((s.n - 1) - (s.n - 1) % s.L) / s.L\n"
    "      if (s.n - 1) % s.L > 0 then per = per + 1 end\n"
    "      if per < 1 then per = 1 end\n"
    "      target = per * s.laps\n"
    "      if target > s.n - 1 then target = s.n - 1 end\n"
    "    end\n"
    "    if mnrLastKartSkip and target < s.n - 1 then target = s.n - 1 end\n"   /* the player is out and skips the rest */
    "    if started and target > s.done then\n"
    "      local last = nil\n"
    "      for k, p in pairs(s.pct) do\n"
    "        if not s.out[k] and (last == nil or p < s.pct[last]) and not (mnrLastKartSafe and GameplayIsPlayerNum(k, 0)) then last = k end\n"
    "      end\n"
    "      if last == kart then\n"
    "        s.done = s.done + 1\n"
    "        s.out[kart] = true s.nout = s.nout + 1\n"
    "        s.lastOut = pos\n"
    "        local w = {} for k, p in pairs(s.pos) do w[#w + 1] = string.format('%s%d/%.3f', s.out[k] and 'x' or '', p, s.pct[k] or -1) end\n"
    "        s.why = 'lap ' .. s.laps .. ' out pos ' .. pos .. ' pct ' .. string.format('%.3f', pct) .. ' of ' .. table.concat(w, ' ')\n"
    "        GameplaySetRaceFinished(kart, id, true, s.laps)\n"
    "        return true\n"
    "      end\n"
    "    end\n"
    "    return false\n"
    "  end\n"
    "  function mnrLastKartLogic(kart, id, modeData)\n"
    "    local ok, r = pcall(logic, kart, id, modeData)\n"
    "    if ok then return r end\n"
    "    mnrLastKartErr = tostring(r)\n"
    "    return false\n"
    "  end\n"
    "end\n"
    "if GameModeList ~= nil and GameModeStartupList ~= nil then\n"
    "  GameModeList.LastKartStanding = mnrLastKartLogic\n"
    "  if modeStartup ~= nil and modeStartup == GameModeStartupList.LastKartStanding then gameMode = mnrLastKartLogic end\n"
    "end\n"
    /* Time Trial online: a lap is timed only on the PC that runs the kart, so the board had no times for the other
     * PC's karts (in Hot Lap they get one: their finish arrives over the network right after the lap). mnrWatchLap watches a kart's progress (every PC has it); when it wraps to a new lap,
     * GameplayUpdateLapTimes gets a third argument, and for a kart run by another PC the lap is then timed from its race
     * clock (see hook_lap_times_inner). Returns true on a new lap. */
    "function mnrWatchLap(w, kart, id)\n"
    "  local L = GameplayGetNumLapsInRace()\n"
    "  if L == nil or L < 1 then L = 1 end\n"
    "  local pct = GameplayUpdateAndGetPctComplete(kart, id, true, 'watch')\n"   /* (the fourth argument marks it: hook_tt_watch_pct) */
    "  local x = pct * L\n"
    "  local lap = x - x % 1\n"
    "  local pl, pp = w.lap[kart], w.pct[kart]\n"
    "  w.lap[kart] = lap w.pct[kart] = pct\n"
    "  if pl ~= nil and pct >= 0 and pl >= 0 and (lap > pl or pct < pp - 0.5 / L) then GameplayUpdateLapTimes(kart, id, true) return true end\n"
    "  return false\n"
    "end\n"
    /* Hot Lap (HotSeat): the game's logic never finishes the race (laps go on for ever); each kart is finished once it
     * completes a lap */
    "if mnrHotLapLogic == nil and GameModeList ~= nil and GameModeList.HotSeat ~= nil then\n"
    "  local orig = GameModeList.HotSeat\n"
    "  mnrHotLap = {done = {}, started = false, n = 0}\n"
    "  local function logic(kart, id, modeData)\n"
    "    local h = mnrHotLap\n"
    "    local started = GameplayIsRaceStarted(kart)\n"
    "    if started then h.started = true elseif h.started then h.done = {} h.saved = false h.started = false mnrHotLapDNF = false end\n"
    "    if h.done[kart] then return true end\n"
    /* every player's kart is in (the host sets mnrHotLapDNF, see hotlap_humans_in): the AI karts still on their lap are
     * finished without one, which the results show as DNF */
    "    if mnrHotLapDNF and started then h.done[kart] = true h.n = h.n + 1 GameplaySetRaceFinished(kart, id, true) return true end\n"
    "    local r = orig(kart, id, modeData)\n"
    "    local lap = started and not r and GameplayGetJustFinishedLap(kart, id)\n"
    /* the player's lap is over (the game's logic ends a one-lap race itself): its ghost is kept for the upload */
    "    if (r or lap) and mnrHotLapGhost and not h.saved and GameplayIsPlayerNum(kart, 0) then h.saved = true GameplaySavePlayerGhost(kart, id) end\n"
    "    if r then return r end\n"
    "    if lap then\n"
    "      h.done[kart] = true h.n = h.n + 1\n"
    "      GameplaySetRaceFinished(kart, id, true)\n"
    "      return true\n"
    "    end\n"
    "    return false\n"
    "  end\n"
    "  function mnrHotLapLogic(kart, id, modeData)\n"
    "    local ok, r = pcall(logic, kart, id, modeData)\n"
    "    if ok then return r end\n"
    "    mnrLastKartErr = 'hot lap: ' .. tostring(r)\n"
    "    return false\n"
    "  end\n"
    "end\n"
    "if mnrHotLapLogic ~= nil and GameModeStartupList ~= nil then\n"
    "  GameModeList.HotSeat = mnrHotLapLogic\n"
    "  if modeStartup ~= nil and modeStartup == GameModeStartupList.HotSeat then gameMode = mnrHotLapLogic end\n"
    "end\n"
    /* Hot Lap ghosts, single player: after the Hot Lap setup, ghosts are set up as the Time Trial setup does (ghosts
     * on; the player's kart downloads the board's best and a mid-rank ghost, and races them with its own), and the Hot
     * Lap logic above saves the player's ghost at the end of the lap. mnrHotLapGhosts is set by the host while the setup
     * runs (its GameplayInitDriver call, see prehook_gameplay_init_driver): true only offline with one local player.
     * (The Hot Lap setup hides the other karts only online, where it stays as it was.) */
    "if mnrHotLapSetup == nil and GameModeStartupList ~= nil and GameModeStartupList.HotSeat ~= nil then\n"
    "  local hs = GameModeStartupList.HotSeat\n"
    "  function mnrHotLapSetup(kart)\n"
    "    mnrHotLapGhosts = false mnrHotLapDNF = false\n"
    "    local r = hs(kart)\n"
    "    mnrHotLapGhost = mnrHotLapGhosts == true\n"
    "    if mnrHotLapGhost then\n"
    "      GameplayInitGhost(kart)\n"
    "      if GameplayIsPlayerNum(kart, 0) then\n"
    "        GameplayDownloadGhostsForPlayersTrack(kart)\n"
    "        bestGhost = 0 midGhost = 1 myGhost = 2\n"
    "        GameplayLoadGhost(myGhost) GameplayLoadGhost(bestGhost) GameplayLoadGhost(midGhost)\n"
    "      end\n"
    "    end\n"
    "    return r\n"
    "  end\n"
    "  GameModeStartupList.HotSeat = mnrHotLapSetup\n"
    "end\n"
    /* Time Trial: the other PC's karts get their laps timed for the board (mnrWatchLap) */
    "if mnrTimeTrialLogic == nil and GameModeList ~= nil and GameModeList.TimeTrial ~= nil then\n"
    "  local orig = GameModeList.TimeTrial\n"
    "  mnrTT = {lap = {}, pct = {}}\n"
    "  local function logic(kart, id, modeData)\n"
    "    local r = orig(kart, id, modeData)\n"
    "    mnrWatchLap(mnrTT, kart, id)\n"
    "    return r\n"
    "  end\n"
    "  function mnrTimeTrialLogic(kart, id, modeData)\n"
    "    local ok, r = pcall(logic, kart, id, modeData)\n"
    "    if ok then return r end\n"
    "    mnrLastKartErr = 'time trial: ' .. tostring(r)\n"
    "    return false\n"
    "  end\n"
    "end\n"
    "if mnrTimeTrialLogic ~= nil and GameModeStartupList ~= nil then\n"
    "  GameModeList.TimeTrial = mnrTimeTrialLogic\n"
    "  if modeStartup ~= nil and modeStartup == GameModeStartupList.TimeTrial then gameMode = mnrTimeTrialLogic end\n"
    "end\n";
/* Last Kart Standing eliminations (see hook_kart_set_finished) */
static int lks_elim_pending;
static uint32_t lks_elim_comp[64]; static uint8_t lks_elim_done[64]; static int lks_elim_n;
static int lks_skip;   /* spectating after a knock-out: 1 Start pressed, 2 the logic knows */
static void lks_fix_times(void);
static uint64_t lks_last_init;
static volatile unsigned pad1_digital;   /* player 1's first button byte (0x08 Start), as the game last read it */
static int lks_race, lks_karts, lks_finished, lks_hold, thug_race;   /* this race is Last Kart Standing (1) or Hot Lap (2: one
                                                                      * lap each; a player who is done watches the rest too); karts; karts finished or out; spectating */
static uint8_t lks_elim_lap[64]; static int lks_pending_lap;   /* the leader's lap when each was knocked out */
static void lks_knocked_out(ctx_t *c, uint32_t comp);
static int tt_race;
void tt_lapstart_reset(void);
static void tt_setup(ctx_t *c);
static void tt_collisions_restore(void);
static void tt_ghost_others(ctx_t *c);
void hook_tt_leaderboard(ctx_t *c);
static void lks_unhide_all(ctx_t *c);
/* Runs a Lua chunk (source text) in L: returns 0, or the Lua error status (message logged). With want_str, the chunk's
 * first result is copied to out (as text). The guest stack is left as it was. */
static int lua_run_chunk(ctx_t *c, uint32_t L, uint32_t src, uint32_t len, uint32_t name, char *out, size_t outn) {
    c->r[3] = L; c->r[4] = src; c->r[5] = len; c->r[6] = name;
    call_guest(c, G_LUAL_LOADBUFFER);
    int st = (int)(int32_t)c->r[3];
    if (st == 0) {
        c->r[3] = L; c->r[4] = 0; c->r[5] = out ? 1 : 0; c->r[6] = 0;
        call_guest(c, G_LUA_PCALL);
        st = (int)(int32_t)c->r[3];
    }
    if (st == 0 && !out) return 0;
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-1; c->r[5] = 0;   /* the result, or the error message */
    call_guest(c, G_LUA_TOLSTRING);
    uint32_t m = (uint32_t)c->r[3];
    const char *t = m ? (const char *)gp(m) : "?";
    if (st != 0) { static int nerr; if (nerr++ < 5) printf("[modes] Lua error %d: %s\n", st, t); }
    else if (out && outn) { strncpy(out, t, outn - 1); out[outn - 1] = 0; }
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-2;
    call_guest(c, G_LUA_SETTOP);
    return st;
}
/* Status file for the launcher (Discord status), MNR_STATUS_FILE=<path>: what the player is doing, rewritten every
 * 5 s and within a second of a change. Fed by the game's own log calls (state OnEnter lines, "Loading track", the
 * online race settings) and by the race mode setup below. Raw values; the launcher turns them into text:
 *   {"v":1,"time":<unix s>,"state":"KartPark","online":false,"mode":"HotSeat","race_type":"$KARTPARK_ACTION",
 *    "track":"Subway Mayhem","track_file":"/dev_hdd0/.../0000027A_T7_SUBWAYMAYHEM.TRK","karts":8} */
static struct { char state[64], mode[40], race_type[40], track[64], track_file[256]; int online, karts; } pcst;
static volatile int pcst_lock, pcst_dirty;
static const char *pcst_path;
static void pcst_take(void) { while (__atomic_exchange_n(&pcst_lock, 1, __ATOMIC_ACQUIRE)) plat_yield(); }
static void pcst_give(void) { __atomic_store_n(&pcst_lock, 0, __ATOMIC_RELEASE); }
static void pcst_set(char *dst, size_t n, const char *s) { if (!s) s = ""; strncpy(dst, s, n - 1); dst[n - 1] = 0; }
static void pcst_json(FILE *f, const char *k, const char *s) {
    fprintf(f, "\"%s\":\"", k);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)   /* the game's strings are Latin-1 */
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p); else if (*p < 0x20 || *p >= 0x7f) fprintf(f, "\\u%04x", *p); else fputc(*p, f);
    fputs("\",", f);
}
static int pcst_thread(void *arg) {
    (void)arg;
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.tmp", pcst_path);
    for (int n = 0;; n++) {
        if (pcst_dirty || n % 5 == 0) {
            pcst_dirty = 0;
            FILE *f = fopen(tmp, "wb");
            if (f) {
                pcst_take();
                fprintf(f, "{\"v\":1,\"time\":%llu,", (unsigned long long)((plat_filetime_now() - PLAT_FILETIME_UNIX_EPOCH) / 10000000ull));
                pcst_json(f, "state", pcst.state); pcst_json(f, "mode", pcst.mode); pcst_json(f, "race_type", pcst.race_type);
                pcst_json(f, "track", pcst.track); pcst_json(f, "track_file", pcst.track_file);
                fprintf(f, "\"online\":%s,\"karts\":%d}\n", pcst.online ? "true" : "false", pcst.karts);
                pcst_give();
                fclose(f);
                plat_rename(tmp, pcst_path);
            }
        }
        plat_sleep_ms(1000);
    }
    return 0;
}
static int pcst_on(void) {
    static volatile int on = -1;
    if (on >= 0) return on;
    static volatile int once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) { while (on < 0) plat_yield(); return on; }
    const char *p = getenv("MNR_STATUS_FILE");
    pcst_path = p && *p ? p : NULL;
    if (pcst_path) { pcst_set(pcst.state, sizeof pcst.state, "Boot"); plat_thread_create(NULL, pcst_thread, NULL, 1 << 20, 0); }
    on = pcst_path != NULL;
    return on;
}
/* from prehook_game_printf (every game log call, logging on or off): f = the format, arguments in r4.. */
static volatile int game_online;   /* in an online game room or its race (from the game's state changes, status file or not) */
static void rp_arm(const char *track);   /* replay.h */
static void rp_leave(void);
/* The ModSpot's own class. The game gives a kart its class when it is loaded for a race (0x322290, 0x486184) and never again: the
 * player's kart stays loaded after the race, so it kept the race's class in the ModSpot (Extreme: 45 m/s there instead of 30).
 * Every other kart there is of the first class, and so is the player's until the first race. */
static void modspot_speed(ctx_t *c) {
    uint32_t list = 0x014F3FBCu, guard = 0; ctx_t sv = *c; c->r[1] = (sv.r[1] - 1024) & ~(uint64_t)15;
    for (uint32_t n = ld_u32(list + 4); n >= 0x10000 && n != list && guard < 64; n = ld_u32(n + 4), guard++) {
        uint32_t k = n - 0x48, d = ld_u32(k + 340), was = ld_u32(k + 556);
        if (d < 0x10000 || ld_u32(d + 80) != 1 || was == 1 || was > 20) continue;
        rs_call(c, 0x005DC4C0u, k, 1);
        printf("[speed] ModSpot: the player's kart is of the first class again (was %u)\n", was);
    }
    *c = sv;
}
static void pcst_log(ctx_t *c, const char *f) {
    if (!strncmp(f, "Requested State: %d, EditMode: %d", 33)) { sc_edit_mode = (int32_t)c->r[5]; return; }
    if (f[0] != 'G' && f[0] != 'K' && f[0] != '[') return;
    if (!strncmp(f, "GameState", 9) && (strstr(f, " OnEnter called") || strstr(f, "::OnEnter called"))) {
        const char *s = f + 9; if (*s == '_') s++; if (!strncmp(s, "Kart_", 5)) s += 5;
        if (strstr(s, "TrackEdit")) sc_in_studio = 1; else if (!strncmp(s, "FE", 2) || !strncmp(s, "Enter", 5)) sc_in_studio = 0;
        if (!strncmp(s, "KartPark OnEnter", 16)) modspot_speed(c);
        if (strstr(s, "OnlineGameRoom") && strncmp(s, "Exit", 4)) game_online = 1;
        else if (!strncmp(s, "FE ", 3) || !strncmp(s, "FE:", 3) || !strncmp(s, "EnterKartPark", 13) || !strncmp(s, "EnterCareerCentral", 18)
                 || !strncmp(s, "EnterSplitScreenSetup", 21) || !strncmp(s, "EnterStudio", 11) || !strncmp(s, "EnterTrackEdit", 14)
                 || !strncmp(s, "EnterShopCentral", 16)) {
            rp_leave(); game_online = 0; shuffle_armed = 0; shuffle_off_armed = 0; sc_armed = 0; sc_online_armed = 0; rt_armed = 0; rt_online_armed = 0; sc_room_set(0);
            if (!strncmp(s, "EnterKartPark", 13)) plat_thread_create(NULL, sc_hello, NULL, 1 << 20, 0);
        }
    } else if (!strncmp(f, "[NetGameSessionManager] BindRaceToAllPlayers", 44)) game_online = 1;
    else if (!strncmp(f, "KartGameState_EnterRaceHelper::EnterRace_LoadTrack", 50)) rp_arm((uint32_t)c->r[4] ? (const char *)gp((uint32_t)c->r[4]) : "");
    if (!pcst_on()) return;
    #define PCST_ARG(k) ((uint32_t)c->r[3 + (k)] ? (const char *)gp((uint32_t)c->r[3 + (k)]) : "")
    if (!strncmp(f, "GameState", 9) && (strstr(f, " OnEnter called") || strstr(f, "::OnEnter called"))) {
        const char *s = f + 9; if (*s == '_') s++; if (!strncmp(s, "Kart_", 5)) s += 5;
        size_t n = strcspn(s, " :"); char st[64]; if (n >= sizeof st) n = sizeof st - 1; memcpy(st, s, n); st[n] = 0;
        pcst_take();
        pcst_set(pcst.state, sizeof pcst.state, st);
        if (strstr(st, "OnlineGameRoom") && strncmp(st, "Exit", 4)) pcst.online = 1;
        else if (!strcmp(st, "FE") || !strcmp(st, "EnterKartPark") || !strcmp(st, "EnterCareerCentral") || !strcmp(st, "EnterSplitScreenSetup")
                 || !strcmp(st, "EnterStudio") || !strcmp(st, "EnterTrackEdit") || !strcmp(st, "EnterShopCentral")) pcst.online = 0;
        pcst_give(); pcst_dirty = 1;
    } else if (!strncmp(f, "KartGameState_EnterRaceHelper::EnterRace_LoadTrack", 50)) {
        pcst_take();
        pcst_set(pcst.track_file, sizeof pcst.track_file, PCST_ARG(1));
        if (!pcst.online) pcst.track[0] = 0;   /* offline: the launcher names it from the track's .CMD */
        pcst_give(); pcst_dirty = 1;
    } else if (!strncmp(f, "[NetGameSessionManager] BindRaceToAllPlayers", 44)) {
        pcst_take(); pcst_set(pcst.track, sizeof pcst.track, PCST_ARG(1)); pcst.online = 1; pcst_give(); pcst_dirty = 1;
    } else if (!strncmp(f, "[NetGameSessionManager] NET_OBJECT_RACE_SETTINGS Update", 55)) {
        pcst_take(); pcst_set(pcst.track, sizeof pcst.track, PCST_ARG(1)); pcst_set(pcst.race_type, sizeof pcst.race_type, PCST_ARG(5));
        pcst_give(); pcst_dirty = 1;
    }
    #undef PCST_ARG
}
/* from the race mode setup: once per kart, the karts of one race together */
static int pcst_in_modspot(void) {   /* the player is in the ModSpot (for npb_join_check) */
    if (!pcst_on()) return 1;
    pcst_take(); int in = !strcmp(pcst.state, "KartPark"); pcst_give();
    return in;
}
static void pcst_mode(const char *m) {
    if (!pcst_on()) return;
    static uint64_t last; uint64_t now = plat_tick_ms64();
    size_t n = strcspn(m, " ");
    pcst_take();
    if (now - last > 5000) { pcst.karts = 0; if (!pcst.online) pcst.race_type[0] = 0; }
    last = now;
    pcst.karts++;
    char md[40]; if (n >= sizeof md) n = sizeof md - 1; memcpy(md, m, n); md[n] = 0;
    pcst_set(pcst.mode, sizeof pcst.mode, md);
    pcst_give(); pcst_dirty = 1;
}

/* The race setup being played (the game's 0x471EC8() +0x7D4, its +0x24; the player's +0x1E0 is the same object):
 * race type +0x2B8, track +0x2D0, split screen +0x2EF, career +0x2F7. 0 when there is none. */
static uint32_t race_setup_now(ctx_t *c) {
    ctx_t sv = *c;
    call_guest(c, 0x00471EC8u);
    uint32_t g = (uint32_t)c->r[3], s = 0;
    if (g >= 0x10000) { s = ld_u32(g + 0x7D4); s = s >= 0x10000 ? ld_u32(s + 0x24) : 0; }
    *c = sv;
    return s >= 0x10000 ? s : 0;
}
static void rolling_restore(void);
static int sa_race;   /* a Score Attack race (its mode setup) */
static void sa_race_start(ctx_t *c); static void sa_race_end(ctx_t *c);
/* A Hot Lap in the fourth speed class (Extreme): today's track has a board of its own for it on the server, which the website
 * and Discord show (the game's own boards have no place for it). Asked once per Hot Lap: mnrpc/caps says whether this server
 * has one ("extreme"); a server without it would file the lap under a wrong board, so nothing is sent there. The lap goes
 * out as any Hot Lap's does (prehook_race_finished) with the board's name changed; no ghosts, neither raced nor kept. */
static volatile int xl_caps;   /* 1 the server has the board, -1 it doesn't, 0 not known */
static int so_server(char *buf, size_t n);
static int xl_ask(void *arg) {
    (void)arg;
    char srv[64], s[128] = ""; uint8_t *b = NULL; int n = so_server(srv, sizeof srv) ? net_http_get(srv, "/mnrpc/caps", &b) : -1;
    if (n > 0) { size_t k = (size_t)n < sizeof s - 1 ? (size_t)n : sizeof s - 1; memcpy(s, b, k); s[k] = 0; }
    free(b);
    xl_caps = n <= 0 ? 0 : strstr(s, "extreme") ? 1 : -1;
    printf("[hotlap] Extreme board: %s\n", xl_caps > 0 ? "the server has one" : n > 0 ? "not on this server" : "the server didn't answer");
    return 0;
}
/* Hot Lap ghosts (see mnrHotLapSetup in lks_lua): sets the Lua global mnrHotLapGhosts while the Hot Lap setup runs, true
 * offline (game_online), not split screen, not career, not Extreme. MNR_HOTLAP_GHOSTS=0 turns them off. */
static uint32_t hl_fin[64]; static int hl_nfin, hl_dnf;   /* Hot Lap: the race components finished this race; AI DNF'd */
static void hotlap_ghosts_flag(ctx_t *c, uint32_t L, uint32_t name) {
    static const char yes[] = "mnrHotLapGhosts = true", no[] = "mnrHotLapGhosts = false";
    static volatile uint32_t ysrc, nsrc; static int off = -1;
    if (off < 0) { const char *e = getenv("MNR_HOTLAP_GHOSTS"); off = e && *e == '0'; }
    if (!ysrc) { nsrc = gstrdup(no, sizeof no - 1); PLAT_FENCE(); ysrc = gstrdup(yes, sizeof yes - 1); }
    uint32_t s = race_setup_now(c);
    int extreme = speed_race(c), on = !off && !extreme && s && !game_online && !ld_u8(s + 0x2EF) && !ld_u8(s + 0x2F7);
    static int nlog; if (nlog++ < 4) printf("[hotlap] ghosts %s (online %d, split %u, career %u%s)\n",
        on ? "on" : "off", game_online, s ? ld_u8(s + 0x2EF) : 0, s ? ld_u8(s + 0x2F7) : 0, extreme ? ", Extreme" : "");
    static uint64_t asked;   /* (once per race: every kart's setup comes here) */
    if (extreme && xl_caps <= 0 && plat_tick_ms64() - asked > 5000) { asked = plat_tick_ms64(); plat_thread_create(NULL, xl_ask, NULL, 1 << 20, 0); }
    if (on) lua_run_chunk(c, L, ysrc, sizeof yes - 1, name, NULL, 0);
    else lua_run_chunk(c, L, nsrc, sizeof no - 1, name, NULL, 0);
}
/* (log) which mode's setup is running: GameplayUpdateLoop has just set the globals gameMode and modeStartup */
static const char mode_name_lua[] =
    "local n = '?' if GameModeStartupList ~= nil then for k, v in pairs(GameModeStartupList) do if v == modeStartup then n = k end end end "
    "local g = '?' if GameModeList ~= nil then for k, v in pairs(GameModeList) do if v == gameMode then g = k end end end "
    "return n .. ' (logic ' .. g .. (gameMode == mnrLastKartLogic and ', PC Last Kart Standing' or '') .. ')'";
void prehook_gameplay_init_driver(ctx_t *c) {   /* GameplayInitDriver(L): the Lua binding's C function */
    static volatile uint32_t src, name, msrc;
    uint32_t L = (uint32_t)c->r[3];
    if (!L || getenv("MNR_LKS_OFF")) return;   /* (MNR_LKS_OFF: the game's own placeholder, for comparison) */
    if (!src) {
        name = gstrdup("=mnr_last_kart", 14);
        msrc = gstrdup(mode_name_lua, sizeof mode_name_lua - 1);
        PLAT_FENCE();
        src = gstrdup(lks_lua, sizeof lks_lua - 1);
        printf("[modes] Last Kart Standing logic installed in the gameplay Lua\n");
    }
    if (plat_tick_ms64() - lks_last_init > 5000) lks_elim_n = 0;   /* a new race */
    lks_last_init = plat_tick_ms64();
    ctx_t saved = *c;   /* the binding runs after this with its own arguments and stack */
    lua_run_chunk(c, L, src, sizeof lks_lua - 1, name, NULL, 0);
    if (getenv("MNR_LKS_SAFE")) {   /* (tests) the player is never knocked out */
        static volatile uint32_t safe; static const char yes[] = "mnrLastKartSafe = true";
        if (!safe) safe = gstrdup(yes, sizeof yes - 1);
        lua_run_chunk(c, L, safe, sizeof yes - 1, name, NULL, 0);
    }
    static int nlog;
    char m[96] = "";
    if (lua_run_chunk(c, L, msrc, sizeof mode_name_lua - 1, name, m, sizeof m) == 0) {
        if (nlog < 40) { nlog++; printf("[modes] race mode setup: %s\n", m); }
        pcst_mode(m);   /* status file */
        static uint64_t last;   /* the karts of one race are set up together: a pause starts a new race */
        uint64_t now = plat_tick_ms64();
        if (now - last > 5000) { rolling_restore(); lks_race = 0; lks_karts = 0; lks_finished = 0; lks_hold = 0; lks_skip = 0; lks_unhide_all(c); tt_collisions_restore(); tt_lapstart_reset(); hl_nfin = 0; hl_dnf = 0; }
        last = now;
        if (!strncmp(m, "LastKartStanding", 16)) { lks_race = 1; lks_karts++; }
        else if (!strncmp(m, "HotSeat", 7)) { lks_race = 2; lks_karts++; }   /* Hot Lap: the same waiting and spectating */
        thug_race = !strncmp(m, "ThugRace", 8);
        sa_race = !strncmp(m, "ScoreAttack", 11);
        tt_race = !strncmp(m, "TimeTrial", 9) || !strncmp(m, "HotSeat", 7);   /* (Hot Lap) */
        if (tt_race) tt_setup(c);
        if (!strncmp(m, "HotSeat", 7)) hotlap_ghosts_flag(c, L, name);
    }
    *c = saved;
}
/* (log, MNR_LKS_LOG=1) the Last Kart Standing state every few seconds of a race: GameplayUpdateLapTimes(L), which the
 * logic calls every frame for each kart */
static const char lks_status_lua[] =
    "if mnrTimeTrialLogic ~= nil and gameMode == mnrTimeTrialLogic then return mnrLastKartErr and ('time trial: err ' .. tostring(mnrLastKartErr)) or '' end "
    "if mnrHotLapLogic ~= nil and gameMode == mnrHotLapLogic then return 'hot lap: karts finished ' .. mnrHotLap.n .. ' err ' .. tostring(mnrLastKartErr) end "
    "local s = mnrLastKart if s == nil or gameMode ~= mnrLastKartLogic then return '' end "
    "return string.format('karts %d out %d (gone quiet ' .. tostring(s.gone or 0) .. ') leader laps %d eliminated %d started %s frames %d | last kart: pos %s lap %s pct %s | err %s', "
    "s.n, s.nout, s.laps, s.done, tostring(s.started), s.frames, tostring(s.lastPos), tostring(s.lastLap), tostring(s.lastPct), tostring(mnrLastKartErr)) .. "
    "(s.why and (' | last knock-out: ' .. s.why) or '') .. "
    "(function() local w = {} for k, p in pairs(s.opct) do w[#w + 1] = string.format('%.3f', p) end "
    "return #w > 0 and (' | out karts now at ' .. table.concat(w, ' ')) or '' end)()";
static uint32_t lks_player(int i);
static uint32_t lks_component(ctx_t *c, uint32_t obj, uint32_t type_at);
static int tt_remote_lap;   /* GameplayUpdateLapTimes(kart, id, true): a lap seen from the kart's progress */
void prehook_gameplay_lap_times(ctx_t *c) {
    lks_fix_times();
    if (lks_skip == 1 && c->r[3]) {   /* the player is out and pressed Start: the logic knocks out the rest */
        static volatile uint32_t src, nm; static const char yes[] = "mnrLastKartSkip = true";
        if (!src) { nm = gstrdup("=mnrLastKartSkip", 16); PLAT_FENCE(); src = gstrdup(yes, sizeof yes - 1); }
        ctx_t sv = *c; lua_run_chunk(c, (uint32_t)c->r[3], src, sizeof yes - 1, nm, NULL, 0); *c = sv;
        lks_skip = 2;
    }
    tt_remote_lap = 0;
    if (tt_race && c->r[3]) {   /* (kart, id, true): from mnrWatchLap (Time Trial) */
        ctx_t sv = *c; call_guest(c, G_LUA_GETTOP); int top = (int)(int32_t)c->r[3]; *c = sv;
        tt_remote_lap = top == 3;
    }
    if (tt_race) { static uint64_t nt; uint64_t t = plat_tick_ms64(); if (t >= nt) { nt = t + 500; ctx_t sv = *c; tt_setup(c); tt_ghost_others(c); *c = sv; } }
    static int on = -1;
    if (on < 0) on = getenv("MNR_LKS_LOG") != NULL;
    uint32_t L = (uint32_t)c->r[3];
    if (!on || !L) return;
    static uint64_t next; uint64_t now = plat_tick_ms64();
    if (now < next) return;
    next = now + 3000;
    static volatile uint32_t src, name;
    if (!src) { name = gstrdup("=mnr_lks_status", 15); PLAT_FENCE(); src = gstrdup(lks_status_lua, sizeof lks_status_lua - 1); }
    ctx_t saved = *c;
    char m[600] = "";
    if (lua_run_chunk(c, L, src, sizeof lks_status_lua - 1, name, m, sizeof m) == 0 && *m) printf("[modes] Last Kart Standing: %s\n", m);
    *c = saved;
}
/* Results order: the results list sorts karts by race time (race component +648, a float in seconds, written as the
 * kart finishes), so karts knocked out early would top it. The logic finishes an eliminated kart with a fourth
 * argument (GameplaySetRaceFinished(kart, id, true, n): the binding reads three); the race component that 0x59da80 then
 * marks finished is remembered, and once its time is written (checked after the binding and on every
 * GameplayUpdateLapTimes) it becomes 99:59 (5999 s) less a second per earlier elimination: eliminated karts rank after
 * every kart still racing, the last one out first (the results show 99:59, 99:58, ... for them). */
static void lks_fix_times(void) {
    for (int i = 0; i < lks_elim_n; i++) {
        if (lks_elim_done[i]) continue;
        uint32_t u = ld_u32(lks_elim_comp[i] + 648); float t; memcpy(&t, &u, 4);
        if (!(t > 0.f && t < 3000.f)) continue;
        t = 5999.f - (float)i; memcpy(&u, &t, 4); st_u32(lks_elim_comp[i] + 648, u);
        lks_elim_done[i] = 1;
        static int nlog; if (nlog++ < 64) printf("[modes] Last Kart Standing: kart 0x%08x out %d%s, results time %.3f\n", lks_elim_comp[i], i + 1, i == 0 ? "st" : i == 1 ? "nd" : i == 2 ? "rd" : "th", t);
    }
}
/* Hot Lap: the race (and the waiting after it, see hook_celebration_update) goes on until every kart is in, and an AI
 * kart may never finish its lap. Once every player's kart is in (this PC's, type 1, and other PCs', type 2: on those
 * this PC's AI karts are type 2 too, so only the PC that runs the AI finishes it, and its finish reaches the others), the
 * AI karts still racing (type 3) are finished without a lap: mnrHotLapDNF for the Hot Lap logic. So are the ghost
 * karts (type 4: they run the Hot Lap logic too and never finish it), without which a race with no AI never ended.
 * The number of karts left when it is time, else 0. */
static int hotlap_humans_in(ctx_t *c) {
    int humans = 0, ai_left = 0;
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i); if (!p) continue;
        uint32_t t = ld_u32(p + 344); if (t < 1 || t > 4) continue;
        uint32_t comp = lks_component(c, ld_u32(p + 20), 0x014F3D10u); if (comp < 0x10000) continue;
        int fin = 0; for (int k = 0; k < hl_nfin; k++) if (hl_fin[k] == comp) { fin = 1; break; }
        if (t >= 3) { if (!fin) ai_left++; continue; }
        humans++;
        if (!fin) return 0;
    }
    return humans > 0 && ai_left > 0 ? ai_left : 0;
}
/* GameplayGetRacePosition(kart) gives the first local player's place whichever kart is asked about. With a second argument
 * (our logic) it is the kart's own: -1 for a kart the game doesn't rank. */
void f_00576d38_orig(ctx_t *restrict c);
void hook_race_position(ctx_t *c) {
    uint32_t L = (uint32_t)c->r[3]; ctx_t sv = *c;
    call_guest(c, G_LUA_GETTOP); int top = (int)(int32_t)c->r[3]; *c = sv;
    if (top != 2) { f_00576d38_orig(c); return; }
    c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    c->r[3] = L; c->r[4] = 1; c->r[5] = 0; call_guest(c, G_LUA_TOLSTRING); uint32_t id = (uint32_t)c->r[3];
    call_guest(c, 0x00477188u); c->r[4] = id; call_guest(c, 0x0047ACECu);
    int32_t slot = (int32_t)c->r[3], pos = -1; uint32_t obj = 0;
    if (slot >= 0) { c->r[3] = (uint32_t)slot; call_guest(c, 0x0047A69Cu); obj = (uint32_t)c->r[3]; }
    if (obj) { uint32_t comp = lks_component(c, obj, 0x014F3D10u); if (comp >= 0x10000) pos = (int32_t)ld_u32(comp + 804); }
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)pos; call_guest(c, 0x00010FA8u);   /* lua_pushinteger */
    uint64_t r1 = sv.r[1]; *c = sv; c->r[1] = r1; c->r[3] = 1;
}
void f_00575b08_orig(ctx_t *restrict c);
void hook_gameplay_set_race_finished(ctx_t *c) {   /* GameplaySetRaceFinished(L): the binding, then the time fix */
    uint32_t L = (uint32_t)c->r[3];
    if (L) {
        ctx_t saved = *c;
        c->r[3] = L; call_guest(c, G_LUA_GETTOP);
        int top = (int)(int32_t)c->r[3];
        *c = saved;
        if (top == 4) {
            lks_elim_pending = 1;
            c->r[3] = L; c->r[4] = 4; call_guest(c, G_LUA_TOINTEGER);
            lks_pending_lap = (int)(int32_t)c->r[3];
            *c = saved;
        }
    }
    if (lks_race) lks_finished++;
    f_00575b08_orig(c);
    lks_elim_pending = 0;
    lks_fix_times();
    if (lks_race == 2 && L && !hl_dnf) {
        static volatile uint32_t src, nm; static const char yes[] = "mnrHotLapDNF = true";
        if (!src) { nm = gstrdup("=mnrHotLapDNF", 13); PLAT_FENCE(); src = gstrdup(yes, sizeof yes - 1); }
        ctx_t sv = *c;
        c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
        int left = hotlap_humans_in(c);
        if (left) { hl_dnf = 1; lua_run_chunk(c, L, src, sizeof yes - 1, nm, NULL, 0);
                    printf("[hotlap] every player is in: %d AI or ghost kart(s) still racing are finished as DNF\n", left); }
        *c = sv;
    }
}
/* UpdateLapTimes (0x59f920(race component, ...)) times a lap only on the PC that runs the kart. For a lap seen from
 * the progress of a kart another PC runs (player type 2), the lap is timed here from the component's race time (+648,
 * kept up to date on every PC): since its previous lap, or since the start for its first; the best goes in +676, which
 * the board shows, and the lap in +672. */
static struct { uint32_t comp; float start; } tt_lapstart[64]; static int tt_nlapstart;
void tt_lapstart_reset(void) { tt_nlapstart = 0; }
void f_0059f920_orig(ctx_t *restrict c);
void hook_lap_times_inner(ctx_t *c) {
    uint32_t comp = (uint32_t)c->r[3];
    if (!tt_remote_lap || comp < 0x10000 || ld_u8(comp + 813)) { tt_remote_lap = 0; f_0059f920_orig(c); return; }
    tt_remote_lap = 0;
    ctx_t sv = *c;
    uint32_t type = 0, obj = ld_u32(comp + 64), p = 0;
    if (obj >= 0x10000) { uint32_t x = lks_component(c, obj, 0x014F3D58u); if (x >= 0x10000) { p = lks_player((int)(int32_t)ld_u32(x + 84)); if (p) type = ld_u32(p + 344); } }
    *c = sv;
    if (type != 2) { f_0059f920_orig(c); return; }
    uint32_t u = ld_u32(comp + 648); float now; memcpy(&now, &u, 4);
    int k; for (k = 0; k < tt_nlapstart; k++) if (tt_lapstart[k].comp == comp) break;
    if (k == tt_nlapstart) { if (k == 64) { c->r[3] = 0; return; } tt_lapstart[k].comp = comp; tt_lapstart[k].start = 0.f; tt_nlapstart++; }
    float lt = now - tt_lapstart[k].start;
    c->r[3] = 0;
    if (lt >= 0.f && lt <= 5.f) return;   /* the kart nudged back over the line (a network correction): the same lap */
    tt_lapstart[k].start = now;
    if (!(lt > 5.f && lt < 900.f)) return;
    uint32_t b = ld_u32(comp + 676); float bt; memcpy(&bt, &b, 4);
    memcpy(&u, &lt, 4); st_u32(comp + 672, u);
    if (!(bt > 0.f) || lt < bt) { bt = lt; st_u32(comp + 676, u); }
    static int on = -1; if (on < 0) on = getenv("MNR_LKS_LOG") != NULL;
    if (on) printf("[modes] lap by %.32s (another PC's kart): %.3f s, best %.3f s\n", (const char *)gp(p + 348), lt, bt);
}
/* mnrWatchLap reads each kart's progress every frame with GameplayUpdateAndGetPctComplete (binding 0x575208), which
 * runs the race component's progress update (0x59fa50(component, 1)) a second time in the frame. For the karts this PC
 * runs, that second update sets off the track's "Skipped Ahead" check from the second lap on: the kart is put back
 * on the track again and again (the illegal-shortcut reset loop in Time Trial). The watcher only needs the karts
 * another PC runs (player type 2), so for every other kart its call returns the progress the game's own update of
 * that frame left (+0x2D0) and changes nothing. The watcher's call is the one with four arguments (the game's own
 * Time Trial logic makes the same call with three, once a frame: that one is the update that counts). */
static int tt_watch_call;
void f_00575208_orig(ctx_t *restrict c);
void hook_tt_watch_pct(ctx_t *c) {
    ctx_t sv = *c; call_guest(c, G_LUA_GETTOP); int top = (int)(int32_t)c->r[3]; *c = sv;
    tt_watch_call = tt_race && top == 4;
    f_00575208_orig(c);
    tt_watch_call = 0;
}
void f_0059fa50_orig(ctx_t *restrict c);
void hook_tt_progress(ctx_t *c) {   /* (race component, update) -> progress (f1) */
    uint32_t comp = (uint32_t)c->r[3];
    if (!tt_watch_call || comp < 0x10000) { f_0059fa50_orig(c); return; }
    tt_watch_call = 0;
    ctx_t sv = *c;
    uint32_t type = 0, obj = ld_u32(comp + 64);
    if (obj >= 0x10000) { uint32_t x = lks_component(c, obj, 0x014F3D58u); if (x >= 0x10000) { uint32_t p = lks_player((int)(int32_t)ld_u32(x + 84)); if (p) type = ld_u32(p + 344); } }
    *c = sv;
    if (type == 2) { f_0059fa50_orig(c); return; }
    uint64_t u = ((uint64_t)ld_u32(comp + 0x2D0) << 32) | ld_u32(comp + 0x2D4);
    memcpy(&c->f[1].d, &u, 8);
    static int nlog; if (nlog++ < 1) printf("[modes] Time Trial: lap watcher reads the progress of this PC's karts without updating it\n");
}
/* Online, the first kart in starts the server's force-finish timer (0x59fce8(race component, server time in ms), from
 * the server's message): the rest are finished when it runs out. A knock-out is not a finish: in Last Kart Standing the
 * timer is ignored (the race ends when the last kart is out); in Hot Lap it runs 90 s more, time to finish a slow lap. */
void f_0059fce8_orig(ctx_t *restrict c);
void hook_force_finish_timer(ctx_t *c) {
    static int nlog;
    if (lks_race == 1) { if (nlog++ < 2) printf("[modes] Last Kart Standing: server force-finish timer ignored\n"); return; }
    if (lks_race == 2) { c->r[4] = (uint32_t)((uint32_t)c->r[4] + 90000u); if (nlog++ < 2) printf("[modes] Hot Lap: server force-finish timer +90 s\n"); }
    f_0059fce8_orig(c);
}
/* The results a PC sends the server (0x479558) give each kart's race time (0x59ec88, called from 0x479748) as its
 * eventScore, which the server sorts on: a knocked-out kart sends its 99:59-less-n results time instead, as offline. */
void f_0059ec88_orig(ctx_t *restrict c);
void hook_event_score(ctx_t *c) {
    uint32_t comp = (uint32_t)c->r[3];
    if (lks_race == 1 && (uint32_t)c->lr == 0x0047974Cu)
        for (int i = 0; i < lks_elim_n; i++) if (lks_elim_comp[i] == comp) { c->f[1].d = 5999.0 - i; return; }
    f_0059ec88_orig(c);
}
void f_0059da80_orig(ctx_t *restrict c);
void hook_kart_set_finished(ctx_t *c) {   /* (race component, finished) */
    uint32_t comp = (uint32_t)c->r[3];
    int fin = (int)(int32_t)c->r[4], elim = lks_elim_pending;
    lks_elim_pending = 0;
    f_0059da80_orig(c);
    if (lks_race == 2 && fin == 1 && comp && hl_nfin < 64) {
        int k; for (k = 0; k < hl_nfin; k++) if (hl_fin[k] == comp) break;
        if (k == hl_nfin) hl_fin[hl_nfin++] = comp;
    }
    if (!elim || fin != 1 || !comp || lks_elim_n >= 64) return;
    lks_elim_comp[lks_elim_n] = comp; lks_elim_done[lks_elim_n] = 0; lks_elim_lap[lks_elim_n] = (uint8_t)lks_pending_lap; lks_elim_n++;
    lks_fix_times();
    ctx_t after = *c;
    lks_knocked_out(c, comp);
    *c = after;
}
/* Spectating after a knockout: when the local player is out while karts are still racing, the post-race celebration
 * (GameStateKart_PostRace_Celebration) takes its online path: OnEnter (0x4be274) sees race info +484 == 2 and opens the
 * waiting screen (screen 14, UIScreenPostRaceWaiting), whose L1/R1 cycle the kart the camera follows. Its update
 * (0x4be480), which offline counts down 3 s to the results once the local players are done, is held until every kart
 * has finished or is out; then it starts that countdown. Race info: as the celebration reads it (0xF03E70: the state
 * stack, entry +12, then +4). */
static uint32_t lks_race_info(void) {
    uint32_t g = ld_u32(0x00F03E70u); if (g < 0x10000) return 0;   /* the game state stack: its top state */
    uint32_t a = ld_u32(g + 4 + 4 * ld_u32(g + 12)); if (a < 0x10000) return 0;
    a = ld_u32(a + 4); return a < 0x10000 ? 0 : a;
}
/* The karts in this race: a Track Studio Test Race also sets up the studio's own test drive kart, which stays at the start
 * without a place (-1) and never finishes. (Hot Lap: every kart set up, ghosts too: they are finished with the AI.) */
static int lks_live(uint32_t *out, int max);
static int lks_total(void) {
    if (lks_race != 1) return lks_karts;
    uint32_t live[128]; int nl = lks_live(live, 128), n = lks_karts;
    for (int i = 0; i < nl; i++) if ((int32_t)ld_u32(live[i] + 804) < 0) n--;
    return n < 1 ? 1 : n;
}
void f_004be274_orig(ctx_t *restrict c);
void hook_celebration_enter(ctx_t *c) {
    uint32_t self = (uint32_t)c->r[3];
    uint32_t info = lks_race_info();
    if (lks_race) printf("[modes] Last Kart Standing: race over for this player (%d of %d karts in; race info 0x%08x, online %u, split %u)\n",
                         lks_finished, lks_total(), info, info ? ld_u32(info + 484) : 0, info ? ld_u8(info + 751) : 0);
    if (!lks_race || lks_finished >= lks_total() || !info || ld_u32(info + 484) == 2 || ld_u8(info + 751)) { lks_hold = 0; f_004be274_orig(c); return; }
    uint32_t was = ld_u32(info + 484);
    st_u32(info + 484, 2);
    f_004be274_orig(c);
    st_u32(info + 484, was);
    lks_hold = 1;
    printf("[modes] Last Kart Standing: out with %d of %d karts still racing: spectating (L1/R1 switch karts)%s\n",
           lks_total() - lks_finished, lks_total(), ld_u32(self + 36) == info ? "" : " (race info differs!)");
}
static void lks_skip_check(void) {   /* Start while spectating: skip the rest of the race */
    static unsigned was; unsigned d = pad1_digital;
    if (lks_race == 1 && !lks_skip && (d & 8) && !(was & 8)) { lks_skip = 1; printf("[modes] Last Kart Standing: Start: skipping the rest\n"); }
    was = d;
}
void f_004be480_orig(ctx_t *restrict c);
void hook_celebration_update(ctx_t *c) {
    uint32_t self = (uint32_t)c->r[3];
    if (lks_hold) {
        if (lks_race && lks_finished < lks_total()) {   /* still racing: keep watching, or skip to the results */
            lks_skip_check(); return;
        }
        lks_hold = 0;
        st_u32(self + 28, 0);   /* the local-players-finished count: makes the update start its 3 s countdown */
        printf("[modes] Last Kart Standing: every kart is in: results\n");
    }
    f_004be480_orig(c);
}

/* Online, the waiting state (GameStateKart_PostRace_Waiting) waits for every kart to finish (stage +28 = 0), sends
 * the preliminary results (stage 1) and waits for the server's final results (stage 2: the results screen). Offline,
 * spectating a Last Kart Standing race, there is no server: stage 1 goes straight on to 2. The karts still racing
 * need their race scripts to keep running after the local race state has ended: GameplayFinishScriptCheck (0x57508c),
 * which tells a kart's script to stop once its race component is cleared, answers false while spectating. */
void f_004beadc_orig(ctx_t *restrict c);
void hook_waiting_update(ctx_t *c) {
    uint32_t self = (uint32_t)c->r[3];
    f_004beadc_orig(c);
    if (lks_hold && lks_finished < lks_total()) lks_skip_check();
    if (lks_hold && self && ld_u32(self + 28) == 1) {
        st_u32(self + 28, 2);
        lks_hold = 0;
        printf("[modes] Last Kart Standing: every kart is in: results\n");
    }
}
void f_0057508c_orig(ctx_t *restrict c);
void hook_finish_script_check(ctx_t *c) {   /* GameplayFinishScriptCheck(L): (kart, id) -> stop? */
    if (!lks_hold) { f_0057508c_orig(c); return; }
    uint32_t L = (uint32_t)c->r[3];
    c->r[4] = 0; call_guest(c, G_LUA_PUSHBOOLEAN);
    (void)L;
    c->r[3] = 1;
}

/* The waiting screen's "You finished Nth" (0x77ccc4) reads the local kart's race position (its race component +804, the
 * component found as the game does: 0x47a69c(0), then 0x1b24a4 with the type at 0x14F3D10). A knocked-out player sees
 * their Last Kart Standing place instead: karts less the number knocked out before them (the first out is last). */
void f_0077ccc4_orig(ctx_t *restrict c);
void hook_finish_place(ctx_t *c) {
    if (!lks_hold || !lks_elim_n) { f_0077ccc4_orig(c); return; }
    ctx_t saved = *c;
    c->r[3] = 0; call_guest(c, 0x0047A69Cu);
    uint32_t comp = 0;
    if ((uint32_t)c->r[3]) {
        c->r[3] = 0; call_guest(c, 0x0047A69Cu);
        c->r[4] = ld_u32(0x014F3D10u); c->r[5] = 0; c->r[6] = 0; call_guest(c, 0x001B24A4u);
        comp = (uint32_t)c->r[3];
    }
    *c = saved;
    int i;
    for (i = 0; i < lks_elim_n; i++) if (lks_elim_comp[i] == comp) break;
    if (!comp || i == lks_elim_n) { f_0077ccc4_orig(c); return; }
    uint32_t was = ld_u32(comp + 804);
    st_u32(comp + 804, (uint32_t)(lks_total() - i));
    printf("[modes] Last Kart Standing: knocked out %d of %d: shown as place %d\n", i + 1, lks_total(), lks_total() - i);
    f_0077ccc4_orig(c);
    st_u32(comp + 804, was);
}

/* A knocked-out kart leaves the race for the karts still in it (as the game does for nothing else: a disconnected
 * player's kart is removed). Race components: the game's list at 0x14F3D08 (link at +524), type 0x14F3D10. Players:
 * 0x147DFEC -> +28 -> +88 + 4 * i (i < 42): +20 the kart object, +348 the name. Components of a kart: 0x1B24A4(object,
 * type) (a kart's render component: type 0x14F4534, the result less 20).
 * - The kart is hidden: its render component's Hide (vtable +40, 0x5EAE60: +1457 = 1 and every drawable off). The
 *   minimap (0x466EB8) leaves out karts whose render component says they are not visible (vtable +48), so its icon goes
 *   too. A new race shows any kart still hidden (Show, 0x5EAE94), in case its object is used again (restart).
 * - The HUD's place (0x784868: the race component +804 of local player r5's slot, hud + 584 + 80 * r5 + 28) leaves out
 *   the knocked-out karts placed ahead; its racer count (0x785170: race components whose player's KartData,
 *   0x478954(object +64 -> +60), has byte +484 clear) leaves them out too (that byte is set while it counts).
 * - The racer bar beside it (0x787838: slots at hud + 2036 + 252 * i, count hud + 1656) hides a slot whose race
 *   component (slot +12) is empty: a knocked-out kart's is emptied while it updates.
 * - An announcement over the picture: "<name> is out" (race_banner_*; drawn by rsx_d3d.c / rsx_vk_present.c). */
static int lks_live(uint32_t *out, int max) {   /* the race components in the game's list */
    int n = 0; uint32_t head = 0x014F3D08u, node = ld_u32(head + 4);
    for (int g = 0; node && node != head && g < 128; g++, node = ld_u32(node + 4))
        if (n < max) out[n++] = node - 524;
    return n;
}
static int lks_is_out(uint32_t comp) {
    for (int i = 0; i < lks_elim_n; i++) if (lks_elim_comp[i] == comp) return 1;
    return 0;
}
static int lks_out_live(uint32_t *out, int max) {   /* knocked-out karts still in this race */
    uint32_t live[128]; int nl = lks_live(live, 128), n = 0;
    if (!lks_elim_n) return 0;
    for (int i = 0; i < nl; i++) if (lks_is_out(live[i]) && n < max) out[n++] = live[i];
    return n;
}
static uint32_t lks_player(int i) {
    uint32_t m = ld_u32(0x0147DFECu); if (m < 0x10000) return 0;
    m = ld_u32(m + 28); if (m < 0x10000) return 0;
    uint32_t p = ld_u32(m + 88 + 4 * (uint32_t)i); return p < 0x10000 ? 0 : p;
}
static uint32_t lks_component(ctx_t *c, uint32_t obj, uint32_t type_at) {
    c->r[3] = obj; c->r[4] = ld_u32(type_at); c->r[5] = 0; c->r[6] = 0;
    call_guest(c, 0x001B24A4u);
    return (uint32_t)c->r[3];
}
/* Single-player Hot Lap times go to the server. The game uploads a lap only from its own Time Trial (NetGhostManager:
 * UploadLocalGhost, 0x4E11BC, once the race's ghost is recorded); a Hot Lap (race type 4) from Quick Race sets up no
 * ghost, so its time stayed on the PC. When the race ends (0x4A84A4, "RACE FINISHED", before the results screen) the
 * local player's best lap is sent the way UploadLocalGhost sends one: 0x7E9528(web service [0x137D74C], 0x21 =
 * ONLINE_HOT_SEAT_RACE, track, character, kart, f1 lap, r9/r10 the lap's ghost data / size (0 when none was
 * recorded; see mnrHotLapSetup); stack +0x74 the result callback (the
 * .opd of OnUploadLocalGhost, 0x4E110C, which only logs and clears the ghost manager's pending upload) and +0x7C its
 * context), so it reaches single_player_games/create_finish_and_post_stats.xml. The server keeps the player's best:
 * on the daily Hot Lap board for today's Hot Lap track, on the track's Time Trial board otherwise (which also feeds the
 * Community Hot Laps booth). Only with one local player, no other PC's karts, not in career, signed in; tracks the
 * server doesn't know are refused there. MNR_HOTLAP_UPLOAD=0 turns it off; =any (tests) counts any single-player race.
 * Race setup = player +0x1E0: race type +0x2B8, track +0x2D0, split screen +0x2EF, career +0x2F7. Player: type +344
 * (1 local, 2 another PC's, 3 AI, 4 ghost), kart object +20, character / kart creation 0x4791E8(player, 0 / 1); race
 * component (type at 0x14F3D10): best lap +676. */
/* Ghosts whose data never came (a board time without a ghost file: the game doesn't read the board's ghost MD5, so it
 * tries a download for every row): their kart keeps the board's best lap (OnGhostRacerComponentsAttached sets the race
 * component's +676), so the results listed them, first, with a race time of 0:00.000. Before the results, such a
 * ghost's best lap is cleared. Records: the ghost manager [0x137D78C] +0x14 + 4 * type (0 best, 1 mid-rank, 2 the
 * player's own): lap +0x18, data size +0x20. Ghost karts: player type 4. */
static void ghosts_without_data(ctx_t *c) {
    uint32_t gm_ = ld_u32(0x0137D78Cu); if (gm_ < 0x10000) return;
    for (int t = 0; t < 3; t++) {
        uint32_t rec = ld_u32(gm_ + 0x14 + 4 * (uint32_t)t);
        if (rec < 0x10000 || ld_u32(rec + 0x20)) continue;
        float lap = ld_f32(rec + 0x18); if (!(lap > 0.f)) continue;
        for (int i = 0; i < 42; i++) {
            uint32_t p = lks_player(i); if (!p || ld_u32(p + 344) != 4) continue;
            uint32_t comp = lks_component(c, ld_u32(p + 20), 0x014F3D10u);
            if (comp < 0x10000 || ld_f32(comp + 676) != lap) continue;
            st_u32(comp + 676, 0);
            printf("[ghosts] %.32s: no ghost data, left out of the results\n", (const char *)gp(p + 348));
        }
    }
}
/* Restart in a race with a rolling start (Hot Lap; Time Trial): GameStateKart_Race::OnNISComplete (0x499EF8, state in r3,
 * race setup at state+0x70) notes each kart's position for a restart (0x5A01B4: the kart's transform into its race
 * component +0x340) only on its standing-start path. Offline (setup+0x1E4 == 1) with a rolling start (setup+0x2F4) it starts
 * the karts' clocks and returns first, so a restart put every kart at a position never written (NaN): the karts fell
 * out of the world ("Drowning"). Hot Lap was online only on the PS3, with no restart. The positions are noted here as
 * the other path does, once (state+0x34, which that path clears too). */
void prehook_nis_complete(ctx_t *c) {
    uint32_t st = (uint32_t)c->r[3];
    if (st < 0x10000) return;
    uint32_t s = ld_u32(st + 0x70);
    if (s < 0x10000 || ld_u32(s + 0x1E4) != 1 || !ld_u8(s + 0x2F4) || !ld_u8(st + 0x34)) return;
    ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    const uint32_t head = 0x014F3D08u, end = head - 0x20C;   /* the race components' list (as at 0x49A0D8) */
    int n = 0;
    for (uint32_t comp = ld_u32(head + 4) - 0x20C, guard = 0; comp != end && comp >= 0x10000 && guard < 64; guard++) {
        uint32_t next = ld_u32(comp + 0x20C + 4) - 0x20C;
        c->r[3] = comp; call_guest(c, 0x005A01B4u); n++;
        comp = next;
    }
    c->r[3] = st; call_guest(c, 0x0048E9D4u);   /* and the rest of the restart snapshot, as that path does next */
    *c = sv;
    st_u8(st + 0x34, 0);
    static int nlog; if (nlog++ < 4) printf("[modes] rolling start: %d kart position(s) noted for a restart\n", n);
}
/* A restart comes back here too. The rolling-start path only starts the karts' clocks: after a restart the race
 * never ended (Hot Lap went on lap after lap, no results) and the track map lost its road. A restart takes the
 * standing-start path instead, as other races' restarts do: the karts at their noted positions, a countdown, then
 * the race. The countdown's end reads the flag too, so it stays off until the race ends (rolling_restore, from the
 * race end and a new race's setup). MNR_ROLLING_RESTART_FIX=0: as before. */
static uint32_t rolling_off;   /* the race setup whose rolling-start flag a restart turned off */
static void rolling_restore(void) { if (rolling_off) { st_u8(rolling_off + 0x2F4, 1); rolling_off = 0; } }
void f_00499ef8_orig(ctx_t *restrict c);
void hook_nis_complete(ctx_t *c) {
    uint32_t st = (uint32_t)c->r[3];
    uint32_t s = st >= 0x10000 ? ld_u32(st + 0x70) : 0;
    int rolling = s >= 0x10000 && ld_u32(s + 0x1E4) == 1 && ld_u8(s + 0x2F4);
    int restart = rolling && !ld_u8(st + 0x34);   /* (the positions were noted at the first start) */
    static int fix = -1; if (fix < 0) { const char *e = getenv("MNR_ROLLING_RESTART_FIX"); fix = !(e && *e == '0'); }
    prehook_nis_complete(c);
    sa_race_start(c);
    if (!restart || !fix) { f_00499ef8_orig(c); return; }
    st_u8(s + 0x2F4, 0); rolling_off = s;
    f_00499ef8_orig(c);
    static int nlog; if (nlog++ < 8) printf("[modes] rolling start: a restart starts with a countdown (race stage %u)\n", ld_u32(st + 68));
}
/* The game's own upload of a lap (Time Trial, the Hot Lap booths) goes through 0x7E9528 too: MNR_HOTLAP_UPLOAD=0 holds it back
 * as if the request could not be made, so a test never puts a time on the server. */
void f_007e9528_orig(ctx_t *restrict c);
void hook_lap_upload(ctx_t *c) {
    const char *e = getenv("MNR_HOTLAP_UPLOAD");
    if (!e || *e != '0') { f_007e9528_orig(c); return; }
    printf("[hotlap] lap %.3f on track %u not sent (board 0x%x; MNR_HOTLAP_UPLOAD=0)\n", c->f[1].d, ARG32(2), ARG32(1));
    c->r[3] = 0;
}
void prehook_race_finished(ctx_t *c) {
    rolling_restore();
    sa_race_end(c);
    if (tt_race) { ctx_t sv = *c; c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15; ghosts_without_data(c); *c = sv; }
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_HOTLAP_UPLOAD"); on = !(e && *e == '0') + (e && !strcmp(e, "any")); }
    if (!on || (lks_race != 2 && on < 2)) return;   /* (=any, tests: any single-player race counts) */
    if (sc_room && game_online) return;   /* (a room of the fourth class has no Hot Lap) */
    int why = on == 2 || lks_race == 2;   /* say why a Hot Lap (or, =any, any race) isn't uploaded */
    uint32_t me = 0; int locals = 0, remotes = 0; char types[128] = ""; size_t tn = 0;
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i); if (!p) continue;
        uint32_t t = ld_u32(p + 344);
        if (tn < sizeof types - 8) tn += snprintf(types + tn, sizeof types - tn, " %u", t);
        if (t == 1) { locals++; if (!me) me = p; } else if (t == 2) remotes++;
    }
    if (!me || locals != 1 || remotes) { if (why) printf("[hotlap] race end not uploaded: %d local, %d remote players (types%s)\n", locals, remotes, types); return; }
    uint32_t setup = ld_u32(me + 0x1E0);
    if (setup < 0x10000 || (ld_u32(setup + 0x2B8) != 4 && on < 2) || ld_u8(setup + 0x2EF) || ld_u8(setup + 0x2F7)) {
        static int nlog; if (why && nlog++ < 4) printf("[hotlap] race end not uploaded: setup 0x%08x (race type %u)\n", setup,
            setup >= 0x10000 ? ld_u32(setup + 0x2B8) : 0);
        return;
    }
    uint32_t track = ld_u32(setup + 0x2D0);
    int extreme = sc_player;
    const char *no = !extreme ? NULL : lks_race != 2 ? "not a Hot Lap" : sc_top() != SC_TOP || getenv("MNR_SPEED_CLASS_SET") || getenv("MNR_DRIFT_BRAKE_SET") ? "its karts are tuned" :
        xl_caps <= 0 ? "the server has no board for it" : NULL;
    if (no) { if (why) printf("[hotlap] an Extreme lap is not uploaded: %s\n", no); return; }
    ctx_t sv = *c;
    c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    uint32_t comp = lks_component(c, ld_u32(me + 20), 0x014F3D10u);
    float lap = comp >= 0x10000 ? ld_f32(comp + 676) : -1.f;
    static uint32_t last_track; static float last_lap; static int last_x;   /* one upload per race end */
    if (!(lap > 0.f && lap < 3000.f) || (int32_t)track <= 0 || (track == last_track && lap == last_lap && extreme == last_x)) {
        if (why) printf("[hotlap] race end not uploaded: lap %.3f, track %u\n", lap, track);
        *c = sv; return;
    }
    uint32_t ws = ld_u32(0x0137D74Cu);
    int ready = ld_u8(0x0137D729u) && ws >= 0x10000;
    if (ready) { c->r[3] = ws; call_guest(c, 0x007DD1CCu); ready = (uint32_t)c->r[3] && ld_u8(ws + 4) && !ld_u8(ws + 0xD0); }
    if (!ready) { printf("[hotlap] lap %.3f on track %u not uploaded: not signed in to the server\n", lap, track); *c = sv; return; }
    c->r[3] = me; c->r[4] = 0; call_guest(c, 0x004791E8u); uint32_t chr = (uint32_t)c->r[3];
    c->r[3] = me; c->r[4] = 1; call_guest(c, 0x004791E8u); uint32_t kart = (uint32_t)c->r[3];
    /* The lap's ghost, when the Hot Lap recorded one (mnrHotLapSetup / GameplaySavePlayerGhost): the ghost manager's local
     * record (+28), as UploadLocalGhost reads it: track +12, data +28, size +32, ready +36. It is sent here and marked
     * sent, so the results screen doesn't upload it again as a Time Trial. */
    uint32_t gm_ = ld_u32(0x0137D78Cu), rec = gm_ >= 0x10000 ? ld_u32(gm_ + 28) : 0, gdata = 0, gsize = 0;
    if (!extreme && rec >= 0x10000 && ld_u8(rec + 36) && ld_u32(rec + 12) == track) {
        gdata = ld_u32(rec + 28); gsize = ld_u32(rec + 32);
        if (gdata < 0x10000 || gsize == 0 || gsize > (4u << 20)) gdata = gsize = 0;
    }
    uint32_t sp = (uint32_t)c->r[1];
    st_u32(sp + 0x70, 0); st_u32(sp + 0x74, 0x00EDB2C8u);              /* OnUploadLocalGhost (.opd) */
    st_u32(sp + 0x78, 0); st_u32(sp + 0x7C, gm_);                      /* its context: the ghost manager */
    c->r[3] = ws; c->r[4] = 0x21; c->r[5] = track; c->r[6] = chr; c->r[7] = kart; c->r[8] = 0;
    c->r[9] = gdata; c->r[10] = gsize; F(1) = lap;
    /* the board's name, "ONLINE_HOT_SEAT_RACE" (0x21): copied into the request during the call */
    char *board = (char *)gp(0x00DB16B0u), was[21]; memcpy(was, board, sizeof was);
    if (extreme) memcpy(board, "HOT_LAP_EXTREME", 16);
    call_guest(c, 0x007E9528u);
    if (extreme) memcpy(board, was, sizeof was);
    int sent = (int)(uint32_t)c->r[3];
    *c = sv;
    if (sent && gsize) st_u8(rec + 36, 0);
    last_track = track; last_lap = lap; last_x = extreme;
    printf("[hotlap] %slap %.3f on track %u (character %u, kart %u, ghost %u bytes): %s\n", extreme ? "Extreme " : "", lap, track, chr, kart, gsize,
           sent ? "sent to the server" : "the request could not be made");
}

static uint32_t lks_hidden[64]; static int lks_nhidden;   /* render components hidden this race */
/* Character head portraits: the game opens <id>_<NAME>_HEAD_SMALL.PNG (128x128) for each racer as a race loads, from
 * DATA/ROM/CHARACTER or a creation folder; the paths are kept by the creation id (the file name's first 8 hex digits). */
static plat_rwlock_t race_banner_lock = PLAT_RWLOCK_INIT;
static struct { uint32_t at, serial; char title[96], detail[128]; } sa_ban;   /* the Score Attack banner (race_banner_lock) */
static struct { uint32_t id; char path[PLAT_PATH_MAX]; } head_icons[96]; static int head_icon_n;
static void head_icon_note(const char *hp) {
    size_t L = strlen(hp);
    if (L < 24 || plat_stricmp(hp + L - 15, "_HEAD_SMALL.PNG")) return;
    const char *b = hp + L; while (b > hp && b[-1] != '/' && b[-1] != '\\') b--;
    char *e; unsigned long id = strtoul(b, &e, 16); if (e != b + 8 || *e != '_' || !id) return;
    plat_rwlock_lock(&race_banner_lock);
    int k = 0; while (k < head_icon_n && head_icons[k].id != id) k++;
    if (k == head_icon_n && head_icon_n < 96) head_icon_n++;
    if (k < 96) { head_icons[k].id = (uint32_t)id; snprintf(head_icons[k].path, sizeof head_icons[k].path, "%s", hp); }
    plat_rwlock_unlock(&race_banner_lock);
}
static uint8_t *head_icon_load(uint32_t id, int *w, int *h) {   /* RGBA, malloc'd; NULL when unknown */
    char path[PLAT_PATH_MAX] = "";
    plat_rwlock_lock_shared(&race_banner_lock);
    for (int k = 0; k < head_icon_n; k++) if (head_icons[k].id == id) { snprintf(path, sizeof path, "%s", head_icons[k].path); break; }
    plat_rwlock_unlock_shared(&race_banner_lock);
    if (!*path) return NULL;
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    uint8_t *d = NULL; long n = 0;
    if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
    if (n > 0 && n < 4 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0 && (d = malloc((size_t)n)) && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (!d) return NULL;
    png_info_t pi; uint8_t *px = png_decode_rgba(d, (size_t)n, &pi); free(d);
    if (!px) return NULL;
    *w = (int)pi.width; *h = (int)pi.height; return px;
}
/* The knock-out announcements: knock-outs within 1.5 s of each other share one banner (up to 6 racers), each banner
 * shows 3 s (longer by 1 s for each racer added, at most 5 s), one after the other. */
enum { BAN_N = 8, BAN_MAX = 6 };
typedef struct { char name[40]; uint8_t *icon; int iw, ih, skip; } ban_racer;   /* skip: the player, who can skip to the results */
static struct { uint32_t at, first, len; int n, left, serial; ban_racer r[BAN_MAX]; } race_banners[BAN_N]; static int race_banner_next, ban_serial;
static uint8_t *png_file_rgba(const char *path, int *w, int *h) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    uint8_t *d = NULL; long n = 0;
    if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
    if (n > 0 && n < 4 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0 && (d = malloc((size_t)n)) && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (!d) return NULL;
    png_info_t pi; uint8_t *px = png_decode_rgba(d, (size_t)n, &pi); free(d);
    if (!px) return NULL;
    *w = (int)pi.width; *h = (int)pi.height; return px;
}
/* A racer's head portrait, as the game's own racer icons pick it (0x66D460): a local player's avatar
 * (Data/Local/Avatars/player_<n>_primary_small.png); an AI or remote racer's character, found by the racer's name in the
 * creation table (0xF0359C -> +1200, lookup 0x32BE00; the entry's +68 is the creation's file path, whose first 8 hex
 * digits are its id), and that character's <id>_<NAME>_HEAD_SMALL.PNG the race loaded. NULL when not found. */
static uint32_t ban_scratch;
static uint8_t *player_portrait(ctx_t *c, uint32_t p, int *w, int *h) {
    uint32_t type = ld_u32(p + 344);
    if (type == 1) {
        int n = 0; for (int i = 0; i < 42; i++) { uint32_t q = lks_player(i); if (q == p) break; if (q && ld_u32(q + 344) == 1) n++; }
        char g[160], hp[PLAT_PATH_MAX];
        snprintf(g, sizeof g, "/dev_hdd0/game/BCUS98167_UCC/USRDIR/1/Data/Local/Avatars/player_%d_primary_small.png", n);
        return fs_host_path_read(g, hp, sizeof hp) ? png_file_rgba(hp, w, h) : NULL;
    }
    if (!ban_scratch) ban_scratch = user_alloc(512, 16);
    uint32_t tbl = ld_u32(0x00F0359Cu);
    if (!ban_scratch || tbl < 0x10000 || !ld_u8(p + 348)) return NULL;
    ctx_t sv = *c;
    memset(gp(ban_scratch), 0, 512);
    memcpy(gp(ban_scratch + 256), gp(p + 348), 64); *(char *)gp(ban_scratch + 319) = 0;
    c->r[3] = ban_scratch; c->r[4] = ban_scratch + 256; call_guest(c, 0x001D959Cu);   /* a game string of the name */
    c->r[3] = tbl + 1200; c->r[4] = ban_scratch; call_guest(c, 0x0032BE00u);
    uint32_t e = (uint32_t)c->r[3];
    c->r[3] = ban_scratch; call_guest(c, 0x001D4BE4u);
    *c = sv;
    if (e < 0x10000) { printf("[modes] portrait: no creation for %.32s\n", (const char *)gp(p + 348)); return NULL; }
    uint32_t sp = ld_u32(e + 68); if (sp < 0x10000) return NULL;
    const char *path = (const char *)gp(sp), *b = path + strlen(path);
    while (b > path && b[-1] != '/' && b[-1] != '\\') b--;
    char *end; unsigned long id = strtoul(b, &end, 16);
    uint8_t *px = (end == b + 8 && id) ? head_icon_load((uint32_t)id, w, h) : NULL;
    printf("[modes] portrait for %.32s: %s (%s)\n", (const char *)gp(p + 348), path, px ? "found" : "not loaded");
    return px;
}
static void race_banner_add(const char *name, uint8_t *icon, int iw, int ih, int left, int skip) {
    plat_rwlock_lock(&race_banner_lock);
    uint32_t now = plat_tick_ms32();
    int prev = (race_banner_next + BAN_N - 1) % BAN_N, slot;
    if (race_banners[prev].at && race_banners[prev].n < BAN_MAX && (int32_t)(now - race_banners[prev].first) < 1500 &&
        (int32_t)(now - (race_banners[prev].at + race_banners[prev].len)) < 0) {
        slot = prev; if (race_banners[slot].len < 5000) race_banners[slot].len += 1000;
    } else {
        slot = race_banner_next; race_banner_next = (race_banner_next + 1) % BAN_N;
        for (int k = 0; k < race_banners[slot].n; k++) free(race_banners[slot].r[k].icon);
        uint32_t at = now;
        if (race_banners[prev].at && (int32_t)(race_banners[prev].at + race_banners[prev].len - at) > 0) at = race_banners[prev].at + race_banners[prev].len;
        race_banners[slot].at = at ? at : 1; race_banners[slot].first = now; race_banners[slot].len = 3000; race_banners[slot].n = 0;
    }
    ban_racer *r = &race_banners[slot].r[race_banners[slot].n++];
    snprintf(r->name, sizeof r->name, "%s", name); r->icon = icon; r->iw = iw; r->ih = ih; r->skip = skip; if (skip) race_banners[slot].len = 6000;
    race_banners[slot].left = left; race_banners[slot].serial = ++ban_serial;
    plat_rwlock_unlock(&race_banner_lock);
}
static void lks_knocked_out(ctx_t *c, uint32_t comp) {
    char name[48] = "A racer";
    int hid = 0, iw = 0, ih = 0, skip = 0; uint8_t *icon = NULL;
    if (lks_skip) return;   /* skipping to the results: no more announcements */
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i); if (!p) continue;
        uint32_t obj = ld_u32(p + 20); if (obj < 0x10000) continue;
        if (lks_component(c, obj, 0x014F3D10u) != comp) continue;
        const char *nm = (const char *)gp(p + 348); size_t k = 0;
        for (; k < sizeof name - 1 && nm[k]; k++) name[k] = nm[k] >= 32 && nm[k] < 127 ? nm[k] : '?';
        if (k) name[k] = 0;
        icon = player_portrait(c, p, &iw, &ih);
        uint32_t info = lks_race_info(); skip = ld_u32(p + 344) == 1 && info && ld_u32(info + 484) != 2 && !ld_u8(info + 751);
        uint32_t r = lks_component(c, obj, 0x014F4534u);
        static int off = -1; if (off < 0) off = getenv("MNR_LKS_SHOW_OUT") != NULL;   /* (debug: leave them visible) */
        if (r >= 0x10000 && !off) {
            c->r[3] = r - 20; call_guest(c, 0x005EAE60u);
            if (lks_nhidden < 64) lks_hidden[lks_nhidden++] = r - 20;
            hid = 1;
        }
        break;
    }
    int left = lks_total() - lks_elim_n; if (left < 1) left = 1;
    printf("[modes] Last Kart Standing: %s is out (%d left)%s\n", name, left, hid ? ", kart hidden" : ", kart not found");
    race_banner_add(name, icon, iw, ih, left, skip);
}
static void lks_unhide_all(ctx_t *c) {
    if (!lks_nhidden) return;
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i); if (!p) continue;
        uint32_t obj = ld_u32(p + 20); if (obj < 0x10000) continue;
        uint32_t r = lks_component(c, obj, 0x014F4534u);
        if (r < 0x10000) continue;
        for (int k = 0; k < lks_nhidden; k++)
            if (lks_hidden[k] == r - 20 && ld_u8(r - 20 + 1457)) { c->r[3] = r - 20; call_guest(c, 0x005EAE94u); printf("[modes] Last Kart Standing: kart shown again\n"); }
    }
    lks_nhidden = 0;
}
/* The announcement (the renderers ask for it each frame): 1 while one is up, with its name, karts left and age (ms) */
/* The announcement (the renderers ask for it each frame): 1 while one is up, with a key that changes when its picture does,
 * the karts left and its age (ms). MNR_BANNER_TEST=<name>[,<name>...] (debug): always up, with those names and the first
 * portraits the race loaded. */
static int ban_test_n; static ban_racer ban_test[BAN_MAX];
int race_banner(char *name, size_t cap, int *left, int *age) {
    int got = 0; uint32_t now = plat_tick_ms32();
    plat_rwlock_lock_shared(&race_banner_lock);
    for (int k = 0; k < BAN_N && !got; k++) {
        int i = (race_banner_next + k) % BAN_N;
        if (!race_banners[i].at || (int32_t)(now - race_banners[i].at) < 0 || now - race_banners[i].at >= race_banners[i].len) continue;
        snprintf(name, cap, "#%d.%d", i, race_banners[i].serial); *left = race_banners[i].left; *age = (int)(now - race_banners[i].at); got = 1;
    }
    if (!got && sa_ban.at && now - sa_ban.at < 5000u) { snprintf(name, cap, "#S.%u", sa_ban.serial); *left = 0; *age = (int)(now - sa_ban.at); got = 1; }   /* Score Attack */
    int nicons = head_icon_n;
    plat_rwlock_unlock_shared(&race_banner_lock);
    if (!got && trophy_banner(name, cap, age)) { *left = 0; got = 1; }   /* a trophy unlocked (trophy.c), after any race announcement */
    const char *bt = getenv("MNR_BANNER_TEST");
    if (!got && bt) {
        static int built_icons = -1;
        if (!ban_test_n) {
            const char *q = bt;
            while (*q && ban_test_n < BAN_MAX) { const char *e = strchr(q, ','); size_t l = e ? (size_t)(e - q) : strlen(q);
                snprintf(ban_test[ban_test_n].name, sizeof ban_test[0].name, "%.*s", (int)l, q); ban_test_n++; q = e ? e + 1 : q + l; }
        }
        if (built_icons != nicons && nicons) {   /* portraits once the race has loaded some */
            built_icons = nicons;
            for (int k = 0; k < ban_test_n; k++) if (!ban_test[k].icon && k < nicons) {
                uint32_t id; plat_rwlock_lock_shared(&race_banner_lock); id = head_icons[k].id; plat_rwlock_unlock_shared(&race_banner_lock);
                ban_test[k].icon = head_icon_load(id, &ban_test[k].iw, &ban_test[k].ih); }
        }
        snprintf(name, cap, "#T.%d", built_icons); *left = 5; *age = 1000; got = 1;
    }
    {   static int saved; const char *bp = getenv("MNR_BANNER_BMP");   /* debug: the announcement as a picture */
        static char last[32];
        if (bp && got && strcmp(last, name) && saved < 6) { snprintf(last, sizeof last, "%s", name); int w = 720, h = 120; uint32_t *px = malloc((size_t)w * h * 4);
            char fn[PLAT_PATH_MAX]; snprintf(fn, sizeof fn, "%s_%d.bmp", bp, saved++);
            if (px && race_banner_paint(px, w, h, name, *left)) { FILE *f = fopen(fn, "wb"); if (f) {
                uint32_t sz = (uint32_t)w * h * 4, off = 54, tot = off + sz, hs = 40, pl = 1 | (32u << 16), uw = (uint32_t)w, nh = (uint32_t)-(int32_t)h;
                uint8_t hd[54] = {'B', 'M'}; memcpy(hd + 2, &tot, 4); memcpy(hd + 10, &off, 4); memcpy(hd + 14, &hs, 4);
                memcpy(hd + 18, &uw, 4); memcpy(hd + 22, &nh, 4); memcpy(hd + 26, &pl, 4); memcpy(hd + 34, &sz, 4);
                fwrite(hd, 1, 54, f); fwrite(px, 4, (size_t)w * h, f); fclose(f); } }
            free(px); } }
    return got;
}
#include "overlay_text.h"
/* The announcement's picture (w x h, about 6:1): a red "OUT" badge, the name, and the karts left */
/* The announcement's text in the game's own lettering (KartTitle / KartBody from the player's MEGAFONT.GFX), else the
 * system UI font. */
static void banner_text(ovl_canvas *c, const char *u8, int x, int y, int w, int h, int px, int which, uint32_t argb, int flags) {
    static int tried;
    if (!tried) {
        tried = 1;
        static const char *const rel[] = {PSEP "hdd0" PSEP "game" PSEP "BCUS98167" PSEP "USRDIR" PSEP "DATA" PSEP "FE_KART" PSEP "FONTS" PSEP "MEGAFONT.GFX",
                                          PSEP "extracted" PSEP "PS3_GAME" PSEP "USRDIR" PSEP "DATA" PSEP "FE_KART" PSEP "FONTS" PSEP "MEGAFONT.GFX"};
        for (int i = 0; i < 2; i++) {
            char path[PLAT_PATH_MAX]; snprintf(path, sizeof path, "%s%s", mnr_root_dir(), rel[i]);
            if (ovl_game_font_load(path)) { printf("[modes] announcement font: the game's (%s)\n", path); break; }
        }
    }
    uint16_t t[128]; plat_utf8_to_utf16(u8, t, 128);
    int tw = ovl_game_text_width(t, -1, px, which);
    if (tw > w) { int lo = which ? px * 11 / 20 : px * 7 / 10, np = px * w / tw; px = np < lo ? lo : np; }   /* a long name: smaller first, then "..." */
    if (!ovl_game_draw_text(c, t, -1, x, y, w, h, px, which, argb, flags))
        ovl_draw_text(c, t, -1, x, y, w, h, px * 4 / 5, 1, argb, flags);
}
/* A portrait in a circle of diameter d at x,y (bilinear, antialiased edge) with a ring; no portrait: a plain disc */
static void banner_portrait(ovl_canvas *c, int x, int y, int d, const uint8_t *rgba, int iw, int ih, uint32_t ring) {
    ovl_fill_ellipse(c, x, y, d, d, ring);
    int b = d / 14 + 1, dd = d - 2 * b;
    ovl_fill_ellipse(c, x + b, y + b, dd, dd, 0xFF2A2D36u);
    if (!rgba || iw <= 0 || ih <= 0) return;
    float r = dd * 0.5f;
    for (int j = 0; j < dd; j++) {
        int py = y + b + j; if (py < 0 || py >= c->h) continue;
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int i = 0; i < dd; i++) {
            int pxx = x + b + i; if (pxx < 0 || pxx >= c->w) continue;
            float fx = i + 0.5f - r, fy = j + 0.5f - r, dist = sqrtf(fx * fx + fy * fy);
            float edge = r - dist; if (edge <= 0) continue; if (edge > 1) edge = 1;
            float u = (i + 0.5f) * iw / dd - 0.5f, v = (j + 0.5f) * ih / dd - 0.5f;
            int u0 = (int)floorf(u), v0 = (int)floorf(v); float fu = u - u0, fv = v - v0;
            float acc[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; k++) {
                int uu = u0 + (k & 1), vv = v0 + (k >> 1); uu = uu < 0 ? 0 : uu >= iw ? iw - 1 : uu; vv = vv < 0 ? 0 : vv >= ih ? ih - 1 : vv;
                float wgt = ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                const uint8_t *q = rgba + ((size_t)vv * iw + uu) * 4;
                for (int ch = 0; ch < 4; ch++) acc[ch] += q[ch] * wgt;
            }
            float a = acc[3] / 255.f * edge; if (a <= 0) continue;
            uint32_t d0 = row[pxx];
            int rr = (int)(acc[0] * a + ((d0 >> 16) & 255) * (1 - a)), gg = (int)(acc[1] * a + ((d0 >> 8) & 255) * (1 - a)), bb = (int)(acc[2] * a + (d0 & 255) * (1 - a));
            row[pxx] = 0xFF000000u | (uint32_t)rr << 16 | (uint32_t)gg << 8 | (uint32_t)bb;
        }
    }
}
/* ------------------------------------------------------------------ Score Attack best scores */
/* The game's own Score Attack target (a ghost of your best run, GameplayMaybePlaybackScoreAttackGhost) is switched off
 * in the shipped game: that binding always answers false, so a Quick Race Score Attack had nothing to beat. Each
 * profile keeps its best score per track in score_attack_best.txt next to its saves ("<track id> <points>" lines); a
 * single-player offline Score Attack shows the best at the start and the result against it at the finish. */
static char sa_path[PLAT_PATH_MAX];
static uint32_t sa_track;   /* the race's track, 0 when this race doesn't count */
static const char *sa_file(void) {
    if (!*sa_path) {
        const char *sd = getenv("MNR_SAVEDATA_DIR");
        if (sd && *sd) snprintf(sa_path, sizeof sa_path, "%s" PSEP "score_attack_best.txt", sd);
        else snprintf(sa_path, sizeof sa_path, "%s" PSEP "hdd0" PSEP "home" PSEP "00000001" PSEP "savedata" PSEP "score_attack_best.txt", mnr_root_dir());
    }
    return sa_path;
}
static long long sa_best_get(uint32_t track) {
    FILE *f = fopen(sa_file(), "rb"); if (!f) return -1;
    char ln[96]; long long best = -1;
    while (fgets(ln, sizeof ln, f)) { unsigned t; long long v; if (sscanf(ln, "%u %lld", &t, &v) == 2 && t == track) best = v; }
    fclose(f);
    return best;
}
static void sa_best_set(uint32_t track, long long pts) {
    const char *fn = sa_file();
    char tmp[PLAT_PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.tmp", fn);
    {   char dir[PLAT_PATH_MAX]; snprintf(dir, sizeof dir, "%s", fn); char *e = strrchr(dir, PLAT_SEP); if (e) { *e = 0; plat_mkdir(dir); } }
    FILE *in = fopen(fn, "rb"), *out = fopen(tmp, "wb");
    if (!out) { if (in) fclose(in); printf("[score] can't write %s\n", tmp); return; }
    char ln[96];
    if (in) { while (fgets(ln, sizeof ln, in)) { unsigned t; long long v; if (sscanf(ln, "%u %lld", &t, &v) == 2 && t != track) fprintf(out, "%u %lld\n", t, v); } fclose(in); }
    fprintf(out, "%u %lld\n", track, pts);
    int ok = fclose(out) == 0;
    if (!ok || !plat_rename(tmp, fn)) printf("[score] can't replace %s\n", fn);
}
static void sa_fmt(char *b, size_t cap, long long v) {   /* 72176 -> "72,176" */
    char t[32]; int n = snprintf(t, sizeof t, "%lld", v < 0 ? 0 : v), o = 0;
    for (int i = 0; i < n && o < (int)cap - 1; i++) { if (i && (n - i) % 3 == 0 && o < (int)cap - 2) b[o++] = ','; b[o++] = t[i]; }
    b[o] = 0;
}
static void sa_show(const char *title, const char *detail) {
    plat_rwlock_lock(&race_banner_lock);
    snprintf(sa_ban.title, sizeof sa_ban.title, "%s", title); snprintf(sa_ban.detail, sizeof sa_ban.detail, "%s", detail);
    static uint32_t serial; sa_ban.serial = ++serial; uint32_t now = plat_tick_ms32(); sa_ban.at = now ? now : 1;
    plat_rwlock_unlock(&race_banner_lock);
}
static uint32_t sa_me(ctx_t *c, uint32_t *setup) {   /* the one local player of an offline single-player race, else 0 */
    (void)c; uint32_t me = 0; int locals = 0, remotes = 0;
    for (int i = 0; i < 42; i++) { uint32_t p = lks_player(i); if (!p) continue; uint32_t t = ld_u32(p + 344); if (t == 1) { locals++; if (!me) me = p; } else if (t == 2) remotes++; }
    uint32_t s = me ? ld_u32(me + 0x1E0) : 0;
    static int nlog; if (getenv("MNR_SCORE_LOG") && nlog++ < 6) printf("[score] players: %d local, %d remote, setup 0x%08x offline %u\n", locals, remotes, s, s >= 0x10000 ? ld_u32(s + 0x1E4) : 0);
    if (!me || locals != 1) return 0;
    if (s < 0x10000 || ld_u32(s + 0x1E4) != 1) return 0;   /* (offline: a player list can still hold a remote player's entry) */
    *setup = s; return me;
}
static void sa_race_start(ctx_t *c) {
    static int off = -1; if (off < 0) { const char *e = getenv("MNR_SCORE_BEST"); off = e && *e == '0'; }
    sa_track = 0;
    if (off || !sa_race) return;
    uint32_t setup = 0; int ok = sa_me(c, &setup) != 0;
    uint32_t track = ok ? ld_u32(setup + 0x2D0) : 0;
    if (!ok || (int32_t)track <= 0) {
        static int nlog; if (nlog++ < 4) printf("[score] Score Attack: no best score kept (%s)\n", ok ? "no track id" : "not one local player offline");
        return;
    }
    sa_track = track;
    long long best = sa_best_get(track); char b[40], d[128]; sa_fmt(b, sizeof b, best);
    if (best > 0) snprintf(d, sizeof d, "Your best on this track: %s points", b);
    else snprintf(d, sizeof d, "No best score on this track yet: set one!");
    sa_show("Score Attack", d);
    printf("[score] Score Attack on track %u: best %lld\n", track, best);
}
static void sa_race_end(ctx_t *c) {
    if (!sa_track || !sa_race) return;
    uint32_t setup, me = sa_me(c, &setup); if (!me || ld_u32(setup + 0x2D0) != sa_track) return;
    uint32_t track = sa_track; sa_track = 0;   /* (once per race) */
    (void)me;
    uint32_t sc = ld_u32(0x0149BF1Cu);   /* the race's points, as the HUD shows them: the score object (global 0x149BF1C) +244 */
    if (sc < 0x10000) return;
    int32_t raw = (int32_t)ld_u32(sc + 244);
    if (raw < 0) return;
    long long pts = raw, best = sa_best_get(track);
    char a[40], b[40], t[96], x[128]; sa_fmt(a, sizeof a, pts); sa_fmt(b, sizeof b, best);
    if (pts > best && pts > 0) {
        sa_best_set(track, pts);
        snprintf(t, sizeof t, "New best score: %s!", a);
        if (best > 0) snprintf(x, sizeof x, "Score Attack  -  your old best was %s", b); else snprintf(x, sizeof x, "Score Attack  -  your first best on this track");
    } else {
        snprintf(t, sizeof t, "Score: %s", a);
        snprintf(x, sizeof x, "Score Attack  -  your best is %s", b);
    }
    sa_show(t, x);
    printf("[score] Score Attack on track %u: %lld points (best was %lld)\n", track, pts, best);
}
static int sa_banner_paint(uint32_t *px, int w, int h, const char *name) {
    if (!px || w < 64 || h < 24 || !ovl_init()) return 0;
    char t[96], d[128];
    plat_rwlock_lock_shared(&race_banner_lock);
    if ((unsigned)atoi(name + 3) != sa_ban.serial) { plat_rwlock_unlock_shared(&race_banner_lock); return 0; }
    snprintf(t, sizeof t, "%s", sa_ban.title); snprintf(d, sizeof d, "%s", sa_ban.detail);
    plat_rwlock_unlock_shared(&race_banner_lock);
    ovl_canvas c = {px, w, h, w};
    ovl_clear(&c, 0xFF14161Cu);
    ovl_fill_rect(&c, 0, 0, w, h / 14 + 1, 0xFFE8B83Au);   /* a gold edge on top */
    int pad = h / 6, tw = w - 2 * pad;
    banner_text(&c, t, pad, pad - h / 16, tw, h * 9 / 16, h * 9 / 20, 0, 0xFFF2F4F8u, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    banner_text(&c, d, pad, h / 2 + h / 24, tw, h * 2 / 5 - h / 24, h * 3 / 10, 1, 0xFFAAB0BEu, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    return 1;
}
int race_banner_paint(uint32_t *px, int w, int h, const char *name, int left) {
    if (name && !strncmp(name, "#A.", 3)) return trophy_banner_paint(px, w, h, name);
    if (name && !strncmp(name, "#S.", 3)) return sa_banner_paint(px, w, h, name);
    if (!px || w < 64 || h < 24 || !ovl_init() || !name || name[0] != '#') return 0;
    static uint32_t *cache; static int cw, ch; static char ckey[40];
    char key[40]; snprintf(key, sizeof key, "%s/%d", name, left);
    if (cache && cw == w && ch == h && !strcmp(key, ckey)) { memcpy(px, cache, (size_t)w * h * 4); return 1; }
    ovl_canvas c = {px, w, h, w};
    plat_rwlock_lock_shared(&race_banner_lock);
    const ban_racer *rs; int n;
    if (name[1] == 'T') { rs = ban_test; n = ban_test_n; }
    else { int slot = atoi(name + 1); if (slot < 0 || slot >= BAN_N) { plat_rwlock_unlock_shared(&race_banner_lock); return 0; } rs = race_banners[slot].r; n = race_banners[slot].n; }
    if (n < 1) { plat_rwlock_unlock_shared(&race_banner_lock); return 0; }
    ovl_clear(&c, 0xFF14161Cu);
    ovl_fill_rect(&c, 0, 0, w, h / 14 + 1, 0xFFD63A2Eu);   /* a red edge on top */
    int pad = h / 6, d = h - 2 * pad;
    int step = n == 1 ? d : d * 2 / 3, x = pad;   /* portraits side by side, overlapping when several */
    for (int k = n - 1; k >= 0; k--) banner_portrait(&c, x + k * step, pad, d, rs[k].icon, rs[k].iw, rs[k].ih, 0xFFD63A2Eu);
    {   /* an "OUT" tag over the bottom of the last portrait */
        int tw = d * 3 / 4, th = d / 3, tx = x + (n - 1) * step + (d - tw) / 2, ty = pad + d - th + th / 4;
        ovl_fill_rect(&c, tx, ty, tw, th, 0xFFD63A2Eu);
        banner_text(&c, "OUT", tx, ty, tw, th, th * 9 / 10, 0, 0xFFFFFFFFu, OVL_CENTER | OVL_VCENTER);
    }
    int tx = x + (n - 1) * step + d + pad, tw = w - tx - pad;
    char b[300];
    if (n == 1) snprintf(b, sizeof b, "%s is out!", rs[0].name);
    else if (n == 2) snprintf(b, sizeof b, "%s and %s are out!", rs[0].name, rs[1].name);
    else snprintf(b, sizeof b, "%d racers are out!", n);
    banner_text(&c, b, tx, pad - h / 16, tw, h * 9 / 16, h * 9 / 20, 0, 0xFFF2F4F8u, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    if (n >= 3) {   /* the names on the second line */
        int o = 0; for (int k = 0; k < n && o < 250; k++) o += snprintf(b + o, sizeof b - o, "%s%s", k ? (k == n - 1 ? " and " : ", ") : "", rs[k].name);
        snprintf(b + o, sizeof b - o, "  -  %d left", left);
    } else snprintf(b, sizeof b, "Last Kart Standing  -  %d kart%s left", left, left == 1 ? "" : "s");
    for (int k = 0; k < n; k++) if (rs[k].skip) snprintf(b, sizeof b, "Start: skip to the results  -  %d kart%s left", left, left == 1 ? "" : "s");
    plat_rwlock_unlock_shared(&race_banner_lock);
    banner_text(&c, b, tx, h / 2 + h / 24, tw, h * 2 / 5 - h / 24, h * 3 / 10, 1, 0xFFAAB0BEu, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
    if (cw != w || ch != h || !cache) { free(cache); cache = malloc((size_t)w * h * 4); cw = w; ch = h; }
    if (cache) { memcpy(cache, px, (size_t)w * h * 4); snprintf(ckey, sizeof ckey, "%s", key); }
    return 1;
}
void f_00784868_orig(ctx_t *restrict c);
void hook_hud_place(ctx_t *c) {   /* (hud, ?, local player, dt) */
    { static int first = 1; if (first) { first = 0; printf("[modes] HUD place: first call (hud 0x%08x)\n", (unsigned)c->r[3]); } }
    uint32_t hud = (uint32_t)c->r[3]; int idx = (int)(int32_t)c->r[5];
    uint32_t out[64]; int no = lks_out_live(out, 64);
    if (!no || !hud || idx < 0 || idx > 3) { f_00784868_orig(c); return; }
    uint32_t comp = ld_u32(hud + 584 + 80 * (uint32_t)idx + 28);
    if (comp < 0x10000 || lks_is_out(comp)) { f_00784868_orig(c); return; }
    int32_t pos = (int32_t)ld_u32(comp + 804), ahead = 0;
    for (int i = 0; i < no; i++) if ((int32_t)ld_u32(out[i] + 804) < pos) ahead++;
    if (!ahead || pos - ahead < 1) { f_00784868_orig(c); return; }
    st_u32(comp + 804, (uint32_t)(pos - ahead));
    f_00784868_orig(c);
    st_u32(comp + 804, (uint32_t)pos);
    static int32_t lastshown = -1; if (pos - ahead != lastshown) { lastshown = pos - ahead; printf("[modes] Last Kart Standing: HUD place %d (race place %d, %d out ahead)\n", pos - ahead, pos, ahead); }
}
void f_00785170_orig(ctx_t *restrict c);
void hook_hud_racers(ctx_t *c) {   /* (hud, dt): the racer count beside the place */
    { static int first = 1; if (first) { first = 0; printf("[modes] HUD racers: first call (hud 0x%08x)\n", (unsigned)c->r[3]); } }
    if (tt_race && !getenv("MNR_TT_LIST_ALL")) {   /* Time Trial / Hot Lap: the times list top right is rebuilt only on some
                                                   * HUD events (a local lap); rebuilt each second, so every kart's best shows */
        static uint64_t next; uint64_t t = plat_tick_ms64();
        if (t >= next) { next = t + 1000; ctx_t sv = *c; hook_tt_leaderboard(c); *c = sv; }
    }
    uint32_t out[64]; int no = lks_out_live(out, 64);
    if (!no) { f_00785170_orig(c); return; }
    ctx_t saved = *c;
    uint32_t kd[64]; uint8_t was[64]; int n = 0;
    for (int i = 0; i < no; i++) {
        uint32_t o = ld_u32(out[i] + 64); if (o < 0x10000) continue;
        c->r[3] = ld_u32(o + 60); call_guest(c, 0x00478954u);
        uint32_t k = (uint32_t)c->r[3]; if (k < 0x10000) continue;
        kd[n] = k; was[n] = ld_u8(k + 484); st_u8(k + 484, 1); n++;
    }
    *c = saved;
    uint32_t before = ld_u32((uint32_t)c->r[3] + 316);
    uint32_t hud = (uint32_t)c->r[3];
    f_00785170_orig(c);
    for (int i = n - 1; i >= 0; i--) st_u8(kd[i] + 484, was[i]);
    if (hud && ld_u32(hud + 316) != before) printf("[modes] Last Kart Standing: HUD racers %u (%d out)\n", ld_u32(hud + 316), no);
}
void f_00787838_orig(ctx_t *restrict c);
void hook_hud_racer_bar(ctx_t *c) {   /* (hud, dt) */
    { static int first = 1; if (first) { first = 0; printf("[modes] HUD racer bar: first call (hud 0x%08x)\n", (unsigned)c->r[3]); } }
    uint32_t hud = (uint32_t)c->r[3];
    if (!lks_elim_n || !hud) { f_00787838_orig(c); return; }
    uint32_t n = ld_u32(hud + 1656); if (n > 64) n = 64;
    uint32_t slot[64], comp[64]; int k = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = hud + 2036 + 252 * i, rc = ld_u32(s + 12);
        if (rc >= 0x10000 && lks_is_out(rc)) { slot[k] = s; comp[k] = rc; k++; st_u32(s + 12, 0); }
    }
    f_00787838_orig(c);
    for (int i = 0; i < k; i++) if (!ld_u32(slot[i] + 12)) st_u32(slot[i] + 12, comp[i]);
    static int lastk = -1; if (k != lastk) { lastk = k; printf("[modes] Last Kart Standing: racer bar hides %d of %u\n", k, n); }
}

/* Time Trial: every kart but the local players' is a ghost: drawn with the ghost effect (the render component's
 * vtable +52, 0x5EAEC8, as GameplayUseGhostEffectForRemotePlayers does for remote players) and not collided with
 * (GameplayDisablePlayerCollisions' 0x47F2AC: the physics group filter, 0xEFD03C -> +168, stops layer 1 / 11 and 11 / 11
 * colliding; each layer's mask is a word at filter + 52 + 4 * layer). The masks are put back before the next race. */
static uint32_t tt_filter, tt_mask[2]; static int tt_off;
static uint32_t tt_filter_now(void) { uint32_t w = ld_u32(0x00EFD03Cu); if (w < 0x10000) return 0; w = ld_u32(w + 168); return w < 0x10000 ? 0 : w; }
static void tt_collisions_restore(void) {
    if (!tt_off) return;
    tt_off = 0;
    if (tt_filter_now() != tt_filter) return;   /* a new physics world: nothing to put back */
    st_u32(tt_filter + 52 + 4 * 1, tt_mask[0]); st_u32(tt_filter + 52 + 4 * 11, tt_mask[1]);
    printf("[modes] Time Trial: kart collisions back on\n");
}
static void tt_setup(ctx_t *c) {
    static int off = -1; if (off < 0) off = getenv("MNR_TT_GHOSTS_OFF") != NULL;
    if (off || tt_off) return;
    uint32_t f = tt_filter_now(); if (!f) return;
    tt_filter = f; tt_mask[0] = ld_u32(f + 52 + 4 * 1); tt_mask[1] = ld_u32(f + 52 + 4 * 11);
    ctx_t sv = *c; call_guest(c, 0x0047F2ACu); *c = sv;
    tt_off = 1;
    printf("[modes] Time Trial: kart collisions off (masks %08x %08x -> %08x %08x)\n", tt_mask[0], tt_mask[1], ld_u32(f + 56), ld_u32(f + 96));
}
static void tt_ghost_others(ctx_t *c) {
    static int off = -1; if (off < 0) off = getenv("MNR_TT_GHOSTS_OFF") != NULL;
    if (off) return;
    for (int i = 0; i < 42; i++) {
        uint32_t p = lks_player(i); if (!p) continue;
        uint32_t type = ld_u32(p + 344), obj = ld_u32(p + 20);
        if (type == 1 || type == 4 || obj < 0x10000) continue;   /* local players; ghosts are already */
        uint32_t r = lks_component(c, obj, 0x014F4534u);
        if (r < 0x10000 || ld_u8(r - 20 + 1636)) continue;
        c->r[3] = r - 20; c->r[4] = 1; call_guest(c, 0x005EAEC8u);
        printf("[modes] Time Trial: %.32s (type %u) drawn as a ghost\n", (const char *)gp(p + 348), type);
    }
}
/* The Time Trial leaderboard top right (0x78ADD0) lists every race component with a player: racers always, ghosts
 * (player type 4) when they have a best time (+676 > 0); its name is the player's (+348). A player's ghosts carry the
 * player's name, so a name showed once per run. Each name shows once, with its best time: while it builds the list,
 * the racer's own entry (or the best ghost when the name has no racer) holds the name's best time and that name's other
 * ghosts none. Players: the component found with type 0x14F3D58 on the kart (+64), its +84 the player number. */
void f_0078add0_orig(ctx_t *restrict c);
void hook_tt_leaderboard(ctx_t *c) {
    { static int first = 1; if (first) { first = 0; printf("[modes] HUD tt leaderboard: first call (hud 0x%08x)\n", (unsigned)c->r[3]); } }
    if (!tt_race || getenv("MNR_TT_LIST_ALL")) { f_0078add0_orig(c); return; }
    ctx_t saved = *c;
    uint32_t live[128]; int n = lks_live(live, 128);
    struct { uint32_t comp; uint32_t p; float t; } e[128]; int m = 0;
    for (int i = 0; i < n; i++) {
        uint32_t obj = ld_u32(live[i] + 64); if (obj < 0x10000) continue;
        uint32_t x = lks_component(c, obj, 0x014F3D58u); if (x < 0x10000) continue;
        uint32_t p = lks_player((int)(int32_t)ld_u32(x + 84)); if (!p) continue;
        uint32_t u = ld_u32(live[i] + 676); float t; memcpy(&t, &u, 4);
        e[m].comp = live[i]; e[m].p = p; e[m].t = t > 0.f ? t : 0.f; m++;
    }
    *c = saved;
    {   static uint64_t nl; uint64_t t = plat_tick_ms64();
        if (getenv("MNR_LKS_LOG") && t >= nl) { nl = t + 15000; char b[600]; int o = 0;
            for (int i = 0; i < m && o < 520; i++) o += snprintf(b + o, sizeof b - o, " %.16s=%.2f", (const char *)gp(e[i].p + 348), e[i].t);
            printf("[modes] Time Trial: list times%s\n", o ? b : " (none)"); } }
    uint32_t wcomp[128], wwas[128], wnow[128]; int nw = 0;
    uint8_t done[128] = {0};
    for (int i = 0; i < m; i++) {
        if (done[i]) continue;
        const char *ni = (const char *)gp(e[i].p + 348);
        int g[128], ng = 0, keep = -1; float best = 0.f;
        for (int j = i; j < m; j++)
            if (!done[j] && !strncmp(ni, (const char *)gp(e[j].p + 348), 32)) { g[ng++] = j; done[j] = 1; }
        if (ng < 2) continue;
        for (int k = 0; k < ng; k++) {
            int j = g[k];
            if (e[j].t > 0.f && (best == 0.f || e[j].t < best)) best = e[j].t;
            if (ld_u32(e[j].p + 344) != 4 && keep < 0) keep = j;
        }
        if (keep < 0) for (int k = 0; k < ng; k++) if (e[g[k]].t == best) { keep = g[k]; break; }
        for (int k = 0; k < ng && nw < 126; k++) {
            int j = g[k]; float v = j == keep ? best : 0.f;
            if (j != keep && ld_u32(e[j].p + 344) != 4) continue;   /* a second racer of that name: left alone */
            uint32_t u; memcpy(&u, &v, 4);
            if (ld_u32(e[j].comp + 676) == u) continue;
            wcomp[nw] = e[j].comp; wwas[nw] = ld_u32(e[j].comp + 676); wnow[nw] = u; nw++;
            st_u32(e[j].comp + 676, u);
        }
        static int nlog; if (nlog < 20) { nlog++; printf("[modes] Time Trial: leaderboard shows %.32s once (%d entries, best %.3f)\n", ni, ng, best); }
    }
    f_0078add0_orig(c);
    for (int i = nw - 1; i >= 0; i--) if (ld_u32(wcomp[i] + 676) == wnow[i]) st_u32(wcomp[i] + 676, wwas[i]);   /* unless the game wrote a new time meanwhile */
}

/* Thug Race: each thug goes after its own player. An AI picks what to shoot or ram by scoring the karts around it, each
 * score scaled by (1 - friend), where friend = 0x2a1240(me, other): its tuning's HumanFriendCoeff when either is a
 * human, AIFriendCoeff otherwise (the racer's +80 is its player type: 1 local, 2 remote, 3 AI, 4 ghost). An AI runs
 * on one PC only: offline that is the player's, online the room owner's PC that the server gave it to (Bombd hands out
 * the AI in turn, so the players get the same number each). So in a Thug Race an AI is friendly (1) to every kart but
 * the local player(s) on the PC that runs it, and not at all (0) to those: each player's thugs hunt that player. */
void f_002a1240_orig(ctx_t *restrict c);
void hook_ai_friend(ctx_t *c) {
    uint32_t me = (uint32_t)c->r[3], other = (uint32_t)c->r[4];
    static int off = -1; if (off < 0) off = getenv("MNR_THUG_FOCUS_OFF") != NULL;   /* to compare with the original game */
    if (off || !thug_race || !me || !other || ld_u32(me + 80) != 3) { f_002a1240_orig(c); return; }
    uint32_t t = ld_u32(other + 80);
    c->f[1].d = t == 1 ? 0.0 : 1.0;
    static unsigned seen[6], calls;
    seen[t < 5 ? t : 5]++;
    if (++calls % 200 == 1) printf("[modes] Thug Race: thugs scored karts: local players %u, remote %u, AI %u, other %u\n", seen[1], seen[2], seen[3], seen[0] + seen[4] + seen[5]);
}

/* The results row (0x77a338: r4 place, r5 entry, r6 name, r7 XP, r8 time, r9 gap, r10 best lap, all text): a knocked-out
 * kart's 99:5x time reads "OUT" and its gap "lap N", the leader's lap when it went out. */
void f_0077a338_orig(ctx_t *restrict c);
void hook_results_row(ctx_t *c) {
    uint32_t t = (uint32_t)c->r[8];
    if (lks_elim_n && t >= 0x10000) {
        const char *ts = (const char *)gp(t);
        if (!strncmp(ts, "99:5", 4) && ts[4] >= '0' && ts[4] <= '9') {
            int i = 5999 - (int)(atoi(ts) * 60 + atoi(ts + 3));   /* 99:59 - i */
            static uint32_t out, lapstr[32];
            if (!out) out = gstrdup("OUT", 3);
            int lap = (i >= 0 && i < lks_elim_n) ? lks_elim_lap[i] : 0;
            if (lap < 0 || lap > 31) lap = 0;
            if (!lapstr[lap]) { char b[24]; int n = lap ? snprintf(b, sizeof b, "lap %d", lap) : snprintf(b, sizeof b, " "); lapstr[lap] = gstrdup(b, (size_t)n); }
            c->r[8] = out; c->r[9] = lapstr[lap];
        }
    }
    f_0077a338_orig(c);
}
#else
int race_banner(char *name, size_t cap, int *left, int *age) { (void)name; (void)cap; (void)left; (void)age; return 0; }
int race_banner_paint(uint32_t *px, int w, int h, const char *name, int left) { (void)px; (void)w; (void)h; (void)name; (void)left; return 0; }
#endif

void prehook_lua_panic(ctx_t *c) {
    fprintf(stderr, "\n[lua] panic; recent C-API table lookups on this thread (oldest first):\n");
    for (unsigned n = 0; n < 16; n++) {
        unsigned i = (lua_lookup_pos + n) & 15;
        if (!lua_lookups[i].caller) continue;
        fprintf(stderr, "   %s(idx %d, \"%s\") from 0x%08x\n", lua_lookups[i].key ? "getfield" : "gettable", lua_lookups[i].idx,
                lua_lookups[i].key ? (const char *)gp(lua_lookups[i].key) : "<stack key>", lua_lookups[i].caller);
    }
    fflush(stderr);
}

/* ------------------------------------------------------------------ misc system */
static void sys_ppu_thread_once(ctx_t *c) {   /* (once_ctrl *, init opd) */
    static plat_rwlock_t once_lock = PLAT_RWLOCK_INIT;
    plat_rwlock_lock(&once_lock);
    int run = ld_u32(ARG32(0)) == 0;
    if (run) st_u32(ARG32(0), 1);
    plat_rwlock_unlock(&once_lock);
    if (run) {
        uint32_t opd = ARG32(1);
        uint64_t save_r2 = c->r[2], save_lr = c->lr;
        c->r[2] = ld_u32(opd + 4);
        dispatch(c, ld_u32(opd), 0);
        c->r[2] = save_r2; c->lr = save_lr;
    }
    RET(0);
}
static void sys_cache_mount(ctx_t *c) {   /* CellSysCacheParam {char cacheId[32]; char getCachePath[1024]; ...} */
    const char *p = "/dev_hdd1";
    memcpy(gp(ARG32(0) + 32), p, strlen(p) + 1);
    RET(0);   /* CELL_SYSCACHE_RET_OK_CLEARED */
}
/* SPURS event ports: cellSpursAttachLv2EventQueue hands out an SPU-side port number; SPU programs
 * (tasks, jobs) send to it with sys_spu_thread_send_event, which lands in the attached queue. */
/* Ports are freed by cellSpursDetachLv2EventQueue and handed out round-robin over the free ones. They used to be
 * counted up and never freed: by the second race the count wrapped past 63 and re-assigned port 58, the one Wwise's
 * SPU mixing jobs report to, so the audio thread waited forever, its message queue filled and the game froze
 * (2026-10-26, online, both players at the second race's intro). */
static kqueue_t *spurs_port_q[64];   /* where an SPU event on the port goes; kept after a detach for events still in flight */
static uint8_t spurs_port_used[64];   /* attached (a detach frees the number for the next attach) */
static plat_rwlock_t spurs_port_lock = PLAT_RWLOCK_INIT;
static int jobchain_log = -1;
static void spurs_attach_queue(ctx_t *c) {   /* (spurs, queue, u8 *port, isDynamic) */
    kqueue_t *q = kobj_get(ARG32(1));
    if (!q) { RET(0x80410711); return; }   /* CELL_SPURS_CORE_ERROR_INVAL */
    plat_rwlock_lock(&spurs_port_lock);
    int port = -1;
    if (ARG32(3) || !ARG32(2)) {   /* dynamic: the next free one after the last handed out (a freed port is reused only after a full cycle) */
        static int next = 16;
        for (int k = 0; k < 48 && port < 0; k++) { int p = 16 + (next - 16 + k) % 48; if (!spurs_port_used[p]) port = p; }
        if (port >= 0) next = port + 1 > 63 ? 16 : port + 1;
    }
    else { port = ld_u8(ARG32(2)) & 63; if (spurs_port_used[port] && spurs_port_q[port] != q) port = -2; }       /* the port asked for */
    if (port >= 0) { spurs_port_q[port] = q; spurs_port_used[port] = 1; }
    plat_rwlock_unlock(&spurs_port_lock);
    if (port < 0) {
        printf("[spurs] attach queue 0x%08x: %s\n", ARG32(1), port == -1 ? "no free SPU event port" : "port in use");
        RET(port == -1 ? 0x80410710 : 0x80410708); return;   /* CELL_SPURS_CORE_ERROR_AGAIN / _BUSY */
    }
    if (ARG32(2)) st_u8(ARG32(2), (uint8_t)port);
    if (jobchain_log < 0) jobchain_log = getenv("MNR_JOBCHAIN_LOG") ? atoi(getenv("MNR_JOBCHAIN_LOG")) : 0;
    if (jobchain_log > 0) printf("[spurs] SPU event port %d -> queue 0x%08x (%s)\n", port, ARG32(1), ARG32(3) || !ARG32(2) ? "dynamic" : "asked for");
    RET(0);
}
static void spurs_detach_queue(ctx_t *c) {   /* (spurs, port) */
    uint32_t port = ARG32(1) & 63;
    plat_rwlock_lock(&spurs_port_lock);
    spurs_port_used[port] = 0;
    plat_rwlock_unlock(&spurs_port_lock);
    if (jobchain_log > 0) printf("[spurs] SPU event port %u detached\n", port);
    RET(0);
}
/* sys_spu_thread_send_event from SPU code: event {SYS_SPU_THREAD_EVENT_USER_KEY, spu, port << 32 | data0, data1} */
int spurs_send_event(uint32_t port, uint32_t data0, uint32_t data1) {
    kqueue_t *q = spurs_port_q[port & 63];
    if (jobchain_log > 1) printf("[jobchain] event: port %u data0 0x%x data1 0x%x\n", port, data0, data1);
    if (!q) return -1;
    kevent_t e = {0xFFFFFFFF53505501ull, 0x02000000, (uint64_t)(port & 0xFF) << 32 | (data0 & 0xFFFFFF), data1};
    if (kqueue_push(q, e)) return 0;
    {   /* an event lost because the queue is full: whoever waits for it may wait forever (a freeze), so say so */
        static volatile long n; if (PLAT_ATOMIC_INC(&n) <= 20) printf("[spurs] SPU event on port %u DROPPED: queue full (data0 0x%x data1 0x%x)\n", port, data0, data1);
    }
    return -2;
}

/* ------------------------------------------------------------------ SPURS job chains
 * A job chain is a list of 64-bit commands in guest memory (JOB descriptors, NEXT/CALL/RET jumps,
 * GUARDs the PPU opens with cellSpursJobGuardNotify, SYNC barriers, END). One host thread per running
 * chain walks the list; consecutive jobs run on the SPU worker pool when the chain allows more than one
 * SPU (jobchain_job), and every other command first waits for them. Our own attribute layout (the game
 * never reads it back): +0 command list, +4 job descriptor size, +8 max descriptor size, +12 max contention. */
typedef struct { uint32_t chain, pc, desc_size, max_desc, contention; uint32_t stack[16]; int sp; plat_event_t *wake; volatile int running;
                 volatile int32_t launched, done;   /* 32-bit: done and at_guard are waited on with plat_wait32 */
                 volatile int32_t passes, at_guard;   /* guards passed; 1 while the thread waits at a guard (lockstep) */
                 plat_rwlock_t guard_lock;               /* a guard's count: notifications and the chain's reset after passing */
                 struct { uint32_t guard; long count; } early[8]; } jobchain_t;   /* notifications that came while a guard's count was 0 */
static jobchain_t jobchains[16];
static int njobchains;
static jobchain_t *jobchain_find(uint32_t chain) {
    for (int i = 0; i < njobchains; i++) if (jobchains[i].chain == chain) return &jobchains[i];
    return NULL;
}
static void spurs_jc_attr_init(ctx_t *c) {   /* (jmVer, sdkVer, attr, commandList, sizeJobDesc, maxGrabbed, prio[8], maxContention, autoReq, tag1, tag2, fixedMem, maxSizeJobDesc, initReq) */
    uint32_t attr = ARG32(2);
    mem_zero(attr, 512);
    st_u32(attr, ARG32(3)); st_u32(attr + 4, ARG32(4));
    st_u32(attr + 8, (uint32_t)ld_u64((uint32_t)c->r[1] + 112 + 8 * 4));   /* 13th argument: maxSizeJobDescriptor (stack parameter area) */
    st_u32(attr + 12, ARG32(7));   /* maxContention: SPUs that may run the chain's jobs at once */
    RET(0);
}
static void spurs_jc_create(ctx_t *c) {   /* (spurs, chain, attr) */
    if (jobchain_log < 0) jobchain_log = getenv("MNR_JOBCHAIN_LOG") ? atoi(getenv("MNR_JOBCHAIN_LOG")) : 0;
    if (njobchains >= 16) { RET(0x80410911); return; }
    jobchain_t *j = &jobchains[njobchains++];
    memset(j, 0, sizeof *j);
    j->chain = ARG32(1); j->pc = ld_u32(ARG32(2)); j->desc_size = ld_u32(ARG32(2) + 4); j->max_desc = ld_u32(ARG32(2) + 8);
    j->contention = ld_u32(ARG32(2) + 12);
    j->wake = plat_event_create(0, 0);
    if (jobchain_log) printf("[jobchain] create 0x%08x: commands at 0x%08x, descriptors %u bytes (max %u), max contention %u\n", j->chain, j->pc, j->desc_size, j->max_desc, j->contention);
    RET(0);
}
/* guard (128 bytes, ours): +0 remaining notifications, +4 notify count, +8 auto reset, +12 chain */
static void spurs_jc_guard_init(ctx_t *c) {   /* (chain, guard, notifyCount, requestSpuCount, autoReset) */
    uint32_t g = ARG32(1);
    mem_zero(g, 128);
    st_u32(g, ARG32(2)); st_u32(g + 4, ARG32(2)); st_u32(g + 8, ARG32(4)); st_u32(g + 12, ARG32(0));
    RET(0);
}
/* Lockstep with the chain. Wwise's audio thread fills in the next batch of mixer jobs and then opens the guard in
 * front of them. On the PS3 the mixer had an SPU to itself and always finished a batch long before the next one
 * was filled in, and Wwise counts on that: it writes the next batch into the same job descriptors. Here the chain
 * shares the CPU with the game, and when it fell behind it ran jobs whose descriptors were already being
 * rewritten: the mixer halted on a null pointer (heqi at +0x33c8 of job 0x00e93900) and the audio thread crashed
 * on the garbage soon after (2026-11-25, a hidden race; also 2026-11-06). So the thread that opens a guard waits
 * here until the chain has run that batch and stands at its next guard; it then fills in the next batch while
 * nothing reads it. MNR_JOBCHAIN_LOCKSTEP=0 turns it off (tests). */
static struct { long batches, waited; double longest_ms, total_ms; uint32_t since; } lockstep_stats;
static void lockstep_wait(jobchain_t *j, int32_t passes_before) {
    int64_t f = plat_ticks_freq(), t0 = plat_ticks(), t;
    int waited = 0;
    for (;;) {
        if (!j->running) break;
        if (j->passes > passes_before && j->at_guard) break;
        t = plat_ticks();
        if ((t - t0) * 1000 / f >= 250) {   /* never hang the game on it */
            static volatile long timeouts;
            if (PLAT_ATOMIC_INC(&timeouts) <= 10) printf("[jobchain] lockstep: the chain did not reach its next guard in 250 ms\n");
            break;
        }
        waited = 1;
        int32_t at = j->at_guard;
        if (!at) plat_wait32(&j->at_guard, (uint32_t)at, 1);
        else plat_yield();   /* at the old guard still: it is about to pass */
    }
    t = plat_ticks();
    double ms = (double)(t - t0) * 1000 / f;
    lockstep_stats.batches++;   /* one line every 30 s while the audio thread had to wait: how far behind the mixer was */
    if (waited) { lockstep_stats.waited++; lockstep_stats.total_ms += ms; if (ms > lockstep_stats.longest_ms) lockstep_stats.longest_ms = ms; }
    uint32_t tick = plat_tick_ms32();
    if (!lockstep_stats.since) lockstep_stats.since = tick;
    if (tick - lockstep_stats.since >= 30000) {
        if (lockstep_stats.waited)
            printf("[jobchain] last 30 s: the audio thread waited for the mixer at %ld of %ld batches, %.0f ms in all, longest %.1f ms\n",
                   lockstep_stats.waited, lockstep_stats.batches, lockstep_stats.total_ms, lockstep_stats.longest_ms);
        memset(&lockstep_stats, 0, sizeof lockstep_stats);
        lockstep_stats.since = tick;
    }
}
static void spurs_jc_guard_notify(ctx_t *c) {   /* (guard) */
    uint32_t g = ARG32(0);
    tl_mark("jobchain: guard notify", (uint32_t)c->lr);
    static int lockstep = -1;
    if (lockstep < 0) { const char *e = getenv("MNR_JOBCHAIN_LOCKSTEP"); lockstep = !(e && *e == '0'); }   /* MNR_JOBCHAIN_LOCKSTEP: =0 the thread that opens a job chain's guard does not wait for the chain to run that batch (tests; the default waits) */
    jobchain_t *j = jobchain_find(ld_u32(g + 12));
    int32_t passes_before = j ? j->passes : 0;   /* (read before the guard can open) */
    volatile uint32_t *n = (volatile uint32_t *)gp(g);   /* big-endian in guest memory: update under the chain's view */
    int opened = 0;
    if (j) plat_rwlock_lock(&j->guard_lock);
    for (;;) {
        uint32_t old = *n; uint32_t v = __builtin_bswap32(old);
        if (!v) {
            /* the guard is open already: the chain has not got back to it since the last notification. Dropping this
             * one left the chain waiting at the guard for a notification that had come, while the audio thread
             * waited for the chain's jobs: the game froze at a race start (2026-11-25, on 4 cores). Keep it for
             * the chain's next pass instead (the GUARD command in jobchain_thread). */
            if (j) {
                int i = 0;
                while (i < 8 && j->early[i].guard && j->early[i].guard != g) i++;
                if (i < 8) { j->early[i].guard = g; j->early[i].count++; }
                static volatile long noted;
                if (PLAT_ATOMIC_INC(&noted) <= 10) printf("[jobchain] guard 0x%08x notified while open: kept for the chain's next pass\n", g);
            }
            break;
        }
        if (PLAT_ATOMIC_CMPXCHG(n, __builtin_bswap32(v - 1), old) == old) { opened = v == 1; break; }
    }
    if (j) plat_rwlock_unlock(&j->guard_lock);
    if (j) plat_event_set(j->wake);
    if (j && opened && lockstep) lockstep_wait(j, passes_before);
    RET(0);
}
static void spurs_jc_guard_reset(ctx_t *c) { uint32_t g = ARG32(0); st_u32(g, ld_u32(g + 4)); RET(0); }

int spu_run_job(uint32_t job, uint32_t desc_size);   /* spu.c */
/* Jobs between two other commands may run at once (several SPUs take jobs from a chain until a SYNC):
 * they go to the SPU worker pool, and the chain waits for them before any command that is not a job. */
static void jobchain_job(jobchain_t *j, uint32_t job, uint32_t size) {
    spu_async_start();
    if (async_workers && j->contention > 1) { j->launched++; spu_async_push(0, NULL, job, size, &j->done); return; }
    int64_t t0 = plat_ticks(), t1;
    int r = spu_run_job(job, size);
    t1 = plat_ticks(); tl_rec("jobchain: job", t0, t1, 0, (uint32_t)ld_u64(job));   /* MNR_TIMELINE: arg = binary */
    if (r && jobchain_log) printf("[jobchain] job 0x%08x failed (%d)\n", job, r);
}
static void jobchain_drain(jobchain_t *j) {   /* spin a little, then sleep until a worker finishes one (spinning took a core) */
    for (int spins = 0; j->done < j->launched; spins++) {
        if (spins < 64) { plat_yield(); continue; }
        int32_t cur = j->done;
        if (cur < j->launched) plat_wait32(&j->done, (uint32_t)cur, 2);
    }
}
static int jobchain_thread(void *p) {
    jobchain_t *j = p;
    static ctx_t jc_ctx; thread_register(&jc_ctx, "SPURS job chain");
    /* MNR's only job chain is Wwise's audio renderer (created with the first audio port; its jobs fill the
     * ports). On the PS3 it had an SPU to itself; here it shares the cores with a dozen busy threads at race
     * starts, fell behind, and the sound cut out (once the renderer even halted on a descriptor the game had
     * already reused, and the game froze). MNR_JOBCHAIN_HIGH_PRIO=1 runs it above the game's threads (off: in
     * tests it helped one race and not the next; the chain is short of CPU time, not of priority). */
    if (getenv("MNR_JOBCHAIN_HIGH_PRIO")) plat_thread_set_priority(NULL, PLAT_PRIO_HIGHEST);
    while (j->running) {
        uint64_t cmd = ld_u64(j->pc);
        uint32_t op = (uint32_t)cmd & 7;
        if (op != 6 && !(op == 0 && cmd)) jobchain_drain(j);
        if (jobchain_log > 1) printf("[jobchain] 0x%08x: %016llx%s %08x\n", j->pc, (unsigned long long)cmd, (cmd & 7) == 0 && cmd ? " job, binary" : "",
                                     (cmd & 7) == 0 && cmd ? (uint32_t)ld_u64((uint32_t)cmd & ~0xFu) : 0);
        switch (op) {
        case 0:
            if (cmd) jobchain_job(j, (uint32_t)cmd & ~0xFu, j->desc_size);   /* JOB */
            j->pc += 8; break;
        case 1: j->pc = (uint32_t)cmd & ~7u; break;                 /* RESET_PC */
        case 2: case 5: j->pc += 8; break;                           /* SYNC / LWSYNC / labels, FLUSH: jobs run in order */
        case 3: j->pc = (uint32_t)cmd & ~7u; break;                  /* NEXT */
        case 4: if (j->sp < 16) j->stack[j->sp++] = j->pc + 8; j->pc = (uint32_t)cmd & ~7u; break;   /* CALL */
        case 6: {   /* JOBLIST: {u32 numJobs, u32 sizeOfJob, u64 eaJobList} */
            uint32_t l = (uint32_t)cmd & ~7u, n = ld_u32(l), sz = ld_u32(l + 4), base = (uint32_t)ld_u64(l + 8);
            for (uint32_t i = 0; i < n; i++) jobchain_job(j, base + i * sz, sz);
            j->pc += 8; break;
        }
        case 7:
            switch (((uint32_t)cmd >> 3) & 15) {
            case 1: {   /* GUARD: wait until the PPU has notified it often enough */
                uint32_t g = (uint32_t)cmd & ~0x7Fu;
                int64_t t0 = plat_ticks(), t1;
                j->at_guard = 1; plat_wake32_all(&j->at_guard);   /* (lockstep: the batch before this guard is done) */
                while (j->running && ld_u32(g)) plat_event_wait(j->wake, 5);
                t1 = plat_ticks(); tl_rec("jobchain: guard wait", t0, t1, 0, g);
                if (ld_u32(g + 8)) {   /* auto reset; a notification that came early counts for this next round */
                    plat_rwlock_lock(&j->guard_lock);
                    uint32_t count = ld_u32(g + 4);
                    for (int i = 0; i < 8; i++)
                        if (j->early[i].guard == g && j->early[i].count > 0 && count > 0) { j->early[i].count--; count--; }
                    st_u32(g, count);
                    plat_rwlock_unlock(&j->guard_lock);
                }
                j->at_guard = 0; PLAT_ATOMIC_INC(&j->passes);
                j->pc += 8; break;
            }
            case 14: j->pc = j->sp ? j->stack[--j->sp] : j->pc + 8; break;   /* RET */
            case 15: case 0:                                              /* END, ABORT */
                if (jobchain_log) printf("[jobchain] 0x%08x ended at 0x%08x\n", j->chain, j->pc);
                j->running = 0; break;
            default: j->pc += 8; break;                                   /* SET_LABEL, ... */
            }
            break;
        }
    }
    return 0;
}
static void spurs_jc_run(ctx_t *c) {   /* (chain) */
    jobchain_t *j = jobchain_find(ARG32(0));
    if (!j) { RET(0x80410902); return; }   /* CELL_SPURS_JOB_ERROR_INVAL */
    if (!j->running) { j->running = 1; plat_thread_create(NULL, jobchain_thread, j, 1 << 20, 0); }
    RET(0);
}
static void audio_out_get_state(ctx_t *c) {   /* (audioOut, deviceIndex, CellAudioOutState *) */
    uint32_t s = ARG32(2);   /* {u8 state, encoder, reserved[6]; u32 downMixer; CellAudioOutSoundMode {u8 type, channel, fs, reserved; u32 layout}} */
    mem_zero(s, 0x14);
    st_u8(s, 0);             /* CELL_AUDIO_OUT_OUTPUT_STATE_ENABLED (the game polls for it after configuring) */
    st_u8(s + 12, 0);        /* CELL_AUDIO_OUT_CODING_TYPE_LPCM */
    st_u8(s + 13, 2);        /* 2 channels */
    st_u8(s + 14, 4);        /* CELL_AUDIO_OUT_FS_48KHZ */
    st_u32(s + 16, 1);       /* CELL_AUDIO_OUT_SPEAKER_LAYOUT_2CH */
    RET(0);
}
/* cellAudio: see audio.c (ports, read indices, waveOut output) */
#include "audio.h"
#include "input.h"
static uint32_t audio_alloc_cb(uint32_t size, uint32_t align) { return user_alloc(size, align); }
static void hle_audio_init(ctx_t *c) { audio_guest_alloc = audio_alloc_cb; RET(audio_init()); }
static void hle_audio_port_open(ctx_t *c) {   /* (CellAudioPortParam {u64 nChannel, nBlock, attr; float level}*, u32 *portNum) */
    uint32_t prm = ARG32(0), port;
    float level = (ld_u64(prm + 16) & 0x1000) ? ld_f32(prm + 24) : 1.0f;   /* CELL_AUDIO_PORTATTR_INITLEVEL */
    if (audio_port_open((uint32_t)ld_u64(prm), (uint32_t)ld_u64(prm + 8), level, &port)) { RET(0x80310705); return; }   /* PORT_FULL */
    st_u32(ARG32(1), port);
    RET(0);
}
static void hle_audio_get_port_config(ctx_t *c) { RET(audio_port_config(ARG32(0), ARG32(1)) ? 0x80310704 : 0); }
static void hle_audio_port_start(ctx_t *c) { RET(audio_port_start(ARG32(0)) ? 0x80310704 : 0); }
static void hle_audio_port_stop(ctx_t *c) { RET(audio_port_stop(ARG32(0)) ? 0x80310704 : 0); }
static void hle_audio_port_close(ctx_t *c) { RET(audio_port_close(ARG32(0)) ? 0x80310704 : 0); }
static void hle_audio_set_level(ctx_t *c) { RET(audio_port_level(ARG32(0), (float)F(1)) ? 0x80310704 : 0); }
static void net_ctl_get_state(ctx_t *c) { st_u32(ARG32(0), net_enabled ? 3 : 0); RET(0); }   /* IPObtained / Disconnected */
/* cellPad: port 0 is a DualShock 3 driven by the keyboard (and the first XInput controller), read only while the console
 * window has focus; ports 1-3, for split screen, are players 2-4 (see pad_assign), connected only while their controller is.
 * Arrows = d-pad and left stick, Enter = START, Backspace = SELECT, Z/Space = Cross, X = Circle,
 * A = Square, S = Triangle, Q/W = L1/R1, 1/2 = L2/R2. MNR_AUTOPRESS=1 taps Start, then Cross, every
 * 3 seconds (for headless runs). */
typedef input_xpad_t xi_pad_t;   /* = XINPUT_GAMEPAD (input.h) */
static int xinput_read(uint32_t slot, xi_pad_t *out);
/* Which XInput slot (Xbox controller 1-4; SDL gamepads on Linux) each port reads, from the launcher's Controls page
 * (option player<n>, input.h): "xpad<n>" takes that slot; "auto" takes the next slot nobody chose, in player order,
 * unless a controller bound to that player on the Controls page (a wheel, a PlayStation-style pad) is connected; "own"
 * and "off" take none. With nothing set up: Xbox controller 1 is player 1, 2 player 2 and so on; with a wheel for
 * player 1, Xbox controller 1 is player 2. -1: no slot. */
static void pad_assign(int slot[INPUT_PLAYERS]) {
    int used[4] = {0}, src[INPUT_PLAYERS];
    for (int p = 0; p < INPUT_PLAYERS; p++) {
        src[p] = input_player_source(p); slot[p] = -1;
        if (src[p] >= INPUT_SRC_XPAD && src[p] < INPUT_SRC_XPAD + 4) { slot[p] = src[p] - INPUT_SRC_XPAD; used[slot[p]] = 1; }
    }
    for (int p = 0, next = 0; p < INPUT_PLAYERS; p++) {
        if (src[p] != INPUT_SRC_AUTO || input_bound_present(p)) continue;
        while (next < 4 && used[next]) next++;
        if (next < 4) { slot[p] = next; used[next] = 1; next++; }
    }
    static int was[INPUT_PLAYERS] = {-2, -2, -2, -2};
    if (memcmp(was, slot, sizeof was)) {
        memcpy(was, slot, sizeof was);
        printf("[pad] Xbox controllers: player 1 takes %d, player 2 %d, player 3 %d, player 4 %d (0: none)\n", slot[0] + 1, slot[1] + 1, slot[2] + 1, slot[3] + 1);
    }
}
static int xinput_port(unsigned port, xi_pad_t *out) {
    int slot[INPUT_PLAYERS]; pad_assign(slot);
    return port < INPUT_PLAYERS && slot[port] >= 0 && xinput_read((uint32_t)slot[port], out);
}
/* ---- vibration: cellPadSetActDirect(port, {u8 small on/off, u8 big 0..255}). The game only asks when the pad says it has
 * motors (device capability bit 4), which it now does. It passes changes, and repeats a steady one now and then; motors
 * that hear nothing for 10 s are stopped (a load, a freeze). MNR_RUMBLE=0: no vibration; MNR_RUMBLE_GAIN=0..200: strength
 * in percent; MNR_RUMBLE_LOG=1: print the changes. */
static int rumble_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("MNR_RUMBLE"); on = !(e && *e == '0'); } return on; }
static struct { uint32_t at; int slot, run; } rumble[INPUT_PLAYERS];   /* (the game's pad thread only) */
enum { RUMBLE_BOUND = 100 };   /* slot: a PlayStation controller bound to the player, not an Xbox-style one */
static void rumble_stop(unsigned p) {
    if (!rumble[p].run) return;
    rumble[p].run = 0;
    if (rumble[p].slot == RUMBLE_BOUND) input_bound_rumble((int)p, 0, 0); else input_rumble((unsigned)rumble[p].slot, 0, 0);
}
void pad_rumble_stop_all(void) {
    int any = 0;
    for (unsigned p = 0; p < INPUT_PLAYERS; p++) { any |= rumble[p].run && rumble[p].slot == RUMBLE_BOUND; rumble_stop(p); }
    if (any) plat_sleep_ms(50);   /* (input.c writes it from its own thread, and the process is about to end) */
}
static void rumble_tick(void) { for (unsigned p = 0; p < INPUT_PLAYERS; p++) if (rumble[p].run && plat_tick_ms32() - rumble[p].at > 10000) rumble_stop(p); }
static void pad_set_act_direct(ctx_t *c) {
    uint32_t port = ARG32(0), p = ARG32(1);
    RET(0);
    if (port >= INPUT_PLAYERS || !p || !rumble_on()) return;
    static int gain = -1; if (gain < 0) { const char *e = getenv("MNR_RUMBLE_GAIN"); gain = e && *e ? atoi(e) : 100; if (gain < 0) gain = 0; if (gain > 200) gain = 200; }
    static int log = -1; if (log < 0) log = getenv("MNR_RUMBLE_LOG") != NULL;
    int small = ld_u8(p) != 0, big = ld_u8(p + 1);
    if (log) printf("[rumble] player %u: big %d small %d\n", port + 1, big, small);
    int lo = big * 257 * gain / 100, hi = small ? 0xFFFF * gain / 200 : 0;   /* (the DualShock's small motor is weaker than an Xbox pad's at full) */
    if (lo > 0xFFFF) lo = 0xFFFF; if (hi > 0xFFFF) hi = 0xFFFF;
    int slot[INPUT_PLAYERS]; pad_assign(slot);
    if (slot[port] < 0 && input_bound_rumble((int)port, (uint8_t)(lo >> 8), (uint8_t)(hi >> 8))) slot[port] = RUMBLE_BOUND;
    if (slot[port] < 0) return;
    if (rumble[port].run && rumble[port].slot != slot[port]) rumble_stop(port);   /* (another pad took over) */
    rumble[port].at = plat_tick_ms32(); rumble[port].slot = slot[port]; rumble[port].run = lo || hi;
    if (slot[port] != RUMBLE_BOUND) input_rumble((unsigned)slot[port], (uint16_t)lo, (uint16_t)hi);
}
/* tests: MNR_PADS=<n> plugs in pads for players 2..n driven by the pad script's "p2".."p4" steps (MNR_PAD2=1 = MNR_PADS=2) */
static int pad_fake(unsigned port) {
    static int n = -1;
    if (n < 0) { const char *e = getenv("MNR_PADS"), *e2 = getenv("MNR_PAD2"); n = e ? atoi(e) : e2 && *e2 == '1' ? 2 : 0; }
    return port > 0 && (int)port < n;
}
/* port 1-3 has something to read: its Xbox controller, a controller bound to that player, its keys ("own"), or a test pad */
static int pad_connected(unsigned port) {
    if (port == 0) return 1;
    if (port >= INPUT_PLAYERS) return 0;
    if (pad_fake(port)) return 1;
    int src = input_player_source((int)port);
    if (src == INPUT_SRC_OFF) return 0;
    xi_pad_t xp;
    if (xinput_port(port, &xp)) return 1;
    if (input_bound_present((int)port)) return 1;
    return src == INPUT_SRC_OWN && input_player_keys((int)port);
}
static int pad_script(unsigned port, unsigned *d1, unsigned *d2);
static void pad_get_info2(ctx_t *c) {   /* CellPadInfo2 {max_connect, now_connect, system_info, port_status[7], port_setting[7], device_capability[7], device_type[7]} */
    uint32_t p = ARG32(0);
    mem_zero(p, 124);   /* its whole size: 0x100 wiped the stack of the vibration code that asks (8d03a4) */
    st_u32(p, 7);
    st_u32(p + 12, 1);              /* port 0: CELL_PAD_STATUS_CONNECTED */
    uint32_t cap = 1 | 2 | (rumble_on() ? 16 : 0);   /* PS3 conformity, pressure-sensitive, vibration motors */
    st_u32(p + 12 + 56, cap);
    static int had[INPUT_PLAYERS] = {1, -1, -1, -1};
    int now = 1;
    for (unsigned port = 1; port < INPUT_PLAYERS; port++) {   /* players 2-4 (split screen) */
        int on = pad_connected(port);
        if (on) { st_u32(p + 12 + 4 * port, 1 | (had[port] != 1 ? 2 : 0)); st_u32(p + 12 + 56 + 4 * port, cap); now++; }   /* (2: ASSIGN_CHANGES, just plugged in) */
        else if (had[port] == 1) st_u32(p + 12 + 4 * port, 2);   /* just unplugged */
        if (on != had[port]) printf("[pad] player %u's controller %s (port %u)\n", port + 1, on ? "connected" : had[port] < 0 ? "not connected" : "disconnected", port);
        had[port] = on;
    }
    st_u32(p + 4, (uint32_t)now);
    RET(0);
}
static int key(int vk);
int mnr_key_down(int vk) { return key(vk); }   /* voice.c: push to talk */
#ifdef _WIN32
static int key(int vk) {
    static HWND con; static int con_known;   /* (asked once: without a console it returns NULL, and at 15 us a call the
                                              * 20 key checks per pad read cost the main thread 0.3 ms a frame) */
    if (!con_known) { con = GetConsoleWindow(); con_known = 1; }
    HWND fg = GetForegroundWindow();
    if (osk_typing) return 0;   /* the keyboard is typing text */
    return fg && (fg == con || fg == rsx_window) && (GetAsyncKeyState(vk) & 0x8000);
}
#else
static int key(int vk) { return !osk_typing && input_sdl_key(vk); }   /* input_sdl.c: SDL keyboard state, while the window has focus */
enum { VK_BACK = 0x08, VK_RETURN = 0x0D, VK_SPACE = 0x20, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28 };   /* the Win32 key codes mnr_key_down(vk) takes */
#endif
/* XInput (Xbox-layout controllers, slots 0-3: which player each is, see pad_assign), loaded at runtime: buttons
 * map by position (A = Cross, B = Circle, X = Square, Y = Triangle), LB/RB = L1/R1, triggers = L2/R2 (analog), Back = Select. */
#ifdef _WIN32
typedef struct { DWORD packet; xi_pad_t pad; } xi_state_t;
static int xinput_read(uint32_t slot, xi_pad_t *out) {
    static DWORD (WINAPI *get)(DWORD, xi_state_t *); static int tried; static DWORD next_try[4];
    if (!tried) {
        tried = 1;
        if (getenv("MNR_NO_XINPUT")) return 0;   /* test runs: a controller in use elsewhere must not drive them */
        HMODULE m = LoadLibraryA("xinput1_4.dll");
        if (!m) m = LoadLibraryA("xinput9_1_0.dll");
        if (m) get = (DWORD (WINAPI *)(DWORD, xi_state_t *))GetProcAddress(m, "XInputGetState");
    }
    if (!get || slot > 3 || plat_tick_ms32() < next_try[slot]) return 0;
    xi_state_t st;
    if (get(slot, &st) != 0) { next_try[slot] = plat_tick_ms32() + 1000; return 0; }   /* not connected: poll again in a second */
    *out = st.pad;
    return 1;
}
#else
static int xinput_read(uint32_t slot, xi_pad_t *out) { return slot <= 3 && input_gamepad_read(slot, out); }   /* input_sdl.c: SDL gamepads, same values as XInput */
#endif
unsigned mnr_pad_buttons(void) {   /* voice push to talk ([voice] ptt_pad): the buttons held on any of the four controllers */
    unsigned m = 0;
    for (uint32_t s = 0; s < 4; s++) {
        xi_pad_t p;
        if (!xinput_read(s, &p)) continue;
        m |= p.buttons | (p.lt > 128 ? 0x10000u : 0) | (p.rt > 128 ? 0x20000u : 0);
    }
    return m;
}
static unsigned stick8(int v, int invert) {   /* XInput -32768..32767 -> DualShock 0..255 (y down = 255), with a dead zone */
    if (v > -7849 && v < 7849) return 0x80;
    int u = (v + 32768) >> 8;
    return (unsigned)(invert ? 255 - u : u);
}
/* MNR_PAD_SCRIPT="<s>:<buttons>;<s>:<buttons>;..." (tests): at <s> seconds after the clock starts (MNR_PAD_SCRIPT_AFTER,
 * or the first pad read), press <buttons> for 150 ms: '+'-joined names up down left right start select x o sq tri l1 r1
 * l2 r2 l3 r3, "hold<ms>" to make that press longer, "shot" for a screenshot (shot_<flip>.bmp), "p2" "p3" "p4" for that
 * player's pad (split screen; MNR_PADS=<n> plugs in pads up to player n, MNR_PAD2=1 player 2's). While a script runs,
 * MNR_AUTOPRESS stays quiet.
 * With MNR_FREECAM=1: "cam" switches the free camera on or off, and while a step lasts "cfwd" "cback" "cleft" "cright"
 * "cup" "cdown" move it, "cyl" "cyr" turn it left/right, "cpu" "cpd" tilt it up/down, "cfast" four times faster.
 * "pshot" is F12 (a full-resolution PNG in <MNR>/photos). "lsu" "lsd" "lsl" "lsr" hold player 1's left stick,
 * "rsu" "rsd" the right one, "dpu" "dpd" "dpl" "dpr" the d-pad of a controller ("up" ... are the keyboard's arrows).
 * MNR_PAD_LIVE=<file>: also takes steps while the game runs. Each line added to the file is a script whose times count from
 * the moment it is read ("0:x;1.5:shot"), so a test can look at a picture before it presses the next button. */
volatile uint64_t pad_script_t0;
volatile int pad_script_shot;
enum { FC_FWD = 1, FC_BACK = 2, FC_LEFT = 4, FC_RIGHT = 8, FC_UP = 16, FC_DOWN = 32, FC_YL = 64, FC_YR = 128, FC_PU = 256,
       FC_PD = 512, FC_FAST = 1024, FC_TOGGLE = 2048, FC_PSHOT = 8192, SC_LU = 1 << 16, SC_LD = 1 << 17, SC_LL = 1 << 18, SC_LR = 1 << 19, SC_RU = 1 << 20, SC_RD = 1 << 21,
       SC_PU = 1 << 22, SC_PD = 1 << 23, SC_PL = 1 << 24, SC_PR = 1 << 25 };
static volatile unsigned freecam_script;    /* FC_ bits the script holds now */
static volatile int freecam_toggle_req;     /* the script's "cam" fired */
static int pad_script(unsigned port, unsigned *d1, unsigned *d2) {   /* 1 while the script is active */
    static int n = -1; static struct { unsigned at, ms, b1, b2, shot, port, cam; } ev[256]; static int fired[256];
    static const char *live; static long live_at; static unsigned live_next; char more[2048]; const char *e = NULL; unsigned base = 0;
    if (n < 0) { n = 0; e = getenv("MNR_PAD_SCRIPT"); live = getenv("MNR_PAD_LIVE"); }
    else if (live && pad_script_t0 && port == 0 && (base = (unsigned)(plat_tick_ms64() - pad_script_t0)) >= live_next) {
        live_next = base + 50;
        FILE *f = fopen(live, "rb");
        if (f) {
            size_t l = fseek(f, live_at, SEEK_SET) ? 0 : fread(more, 1, sizeof more - 1, f); fclose(f); more[l] = 0;
            char *end = strchr(more, '\n');   /* one line at a time, once it is complete */
            if (end) { live_at += (long)(end + 1 - more); *end = 0; if (end > more && end[-1] == '\r') end[-1] = 0; e = more; }
        }
        if (e) { int k = 0; for (int i = 0; i < n; i++) if (!fired[i] || base < ev[i].at + ev[i].ms) { ev[k] = ev[i]; fired[k++] = fired[i]; } n = k; }   /* room: the steps that are over */
    }
    if (e) {
        for (const char *p = e; p && *p && n < 256; ) {
            char item[128]; const char *q = strchr(p, ';'); size_t l = q ? (size_t)(q - p) : strlen(p);
            if (l >= sizeof item) l = sizeof item - 1;
            memcpy(item, p, l); item[l] = 0; p = q ? q + 1 : p + l;
            char *colon = strchr(item, ':'); if (!colon) continue;
            *colon = 0; ev[n].at = base + (unsigned)(atof(item) * 1000); fired[n] = 0; ev[n].ms = 150; ev[n].b1 = ev[n].b2 = ev[n].shot = ev[n].port = ev[n].cam = 0;
            for (char *t = strtok(colon + 1, "+"); t; t = strtok(NULL, "+")) {
                static const struct { const char *nm; unsigned bit; } cams[] = {
                    {"cam", FC_TOGGLE}, {"cfwd", FC_FWD}, {"cback", FC_BACK}, {"cleft", FC_LEFT}, {"cright", FC_RIGHT}, {"cup", FC_UP},
                    {"cdown", FC_DOWN}, {"cyl", FC_YL}, {"cyr", FC_YR}, {"cpu", FC_PU}, {"cpd", FC_PD}, {"cfast", FC_FAST},
                    {"pshot", FC_PSHOT}, {"lsu", SC_LU}, {"lsd", SC_LD}, {"lsl", SC_LL}, {"lsr", SC_LR}, {"rsu", SC_RU}, {"rsd", SC_RD},
                    {"dpu", SC_PU}, {"dpd", SC_PD}, {"dpl", SC_PL}, {"dpr", SC_PR}};
                int is_cam = 0;
                for (unsigned k = 0; k < sizeof cams / sizeof cams[0]; k++) if (!strcmp(t, cams[k].nm)) { ev[n].cam |= cams[k].bit; is_cam = 1; }
                if (is_cam) continue;
                static const struct { const char *nm; unsigned b1, b2; } names[] = {
                    {"left", 0x80, 0}, {"down", 0x40, 0}, {"right", 0x20, 0}, {"up", 0x10, 0}, {"start", 0x08, 0}, {"select", 0x01, 0}, {"l3", 0x02, 0}, {"r3", 0x04, 0},
                    {"sq", 0, 0x80}, {"x", 0, 0x40}, {"o", 0, 0x20}, {"tri", 0, 0x10}, {"r1", 0, 0x08}, {"l1", 0, 0x04}, {"r2", 0, 0x02}, {"l2", 0, 0x01}};
                if (!strcmp(t, "shot")) { ev[n].shot = 1; continue; }
                if (t[0] == 'p' && t[1] >= '2' && t[1] <= '4' && !t[2]) { ev[n].port = (unsigned)(t[1] - '1'); continue; }   /* p2-p4: that player's pad */
                if (!strncmp(t, "hold", 4)) { ev[n].ms = (unsigned)atoi(t + 4); continue; }
                for (unsigned k = 0; k < sizeof names / sizeof names[0]; k++) if (!strcmp(t, names[k].nm)) { ev[n].b1 |= names[k].b1; ev[n].b2 |= names[k].b2; }
            }
            n++;
        }
        if (n) printf("[padscript] %d steps\n", n);
    }
    if (!n && !live) return 0;
    if (!getenv("MNR_PAD_SCRIPT_AFTER") && !pad_script_t0) pad_script_t0 = plat_tick_ms64();
    if (!pad_script_t0) return 0;   /* waiting for MNR_PAD_SCRIPT_AFTER: the usual automatic presses (title screen) */
    unsigned now = (unsigned)(plat_tick_ms64() - pad_script_t0), cam = 0;
    for (int i = 0; i < n; i++) {
        if (ev[i].port != port) continue;
        if (now >= ev[i].at && now < ev[i].at + ev[i].ms) { *d1 |= ev[i].b1; *d2 |= ev[i].b2; cam |= ev[i].cam & ~FC_TOGGLE; }
        if (now >= ev[i].at && !fired[i]) {
            fired[i] = 1;
            if (ev[i].shot) pad_script_shot = 1;
            if (ev[i].cam & FC_TOGGLE) freecam_toggle_req = 1;
            if (ev[i].cam & FC_PSHOT) photo_png_req = 1;
            printf("[padscript] step %d at %.1f s\n", i, now / 1000.0);
        }
    }
    if (port == 0) freecam_script = cam & ~FC_PSHOT;
    return 1;
}

/* MNR_FREECAM=1 (testing): the game's own debug camera, with PC controls. The camera director's update (0x30BB70) calls
 * 0x30B400(director, dt, move, -, turn) for the debug camera's input: in the retail build nothing is bound to it, so this
 * fills it in. F6 (or the pad script's "cam") switches it on and off (0x30AF98, the game's own switch: director+772 is on,
 * the camera entity at director+704 takes over). While on: I/K forward/back, J/L left/right, U/O down/up, F/H turn,
 * R/V tilt (T is push to talk), Shift four times faster; on Windows, hold the right mouse button and move the mouse to look around.
 * The keys are the launcher's Controls page "Free camera" bindings (cam_* in controls.cfg), these by default.
 * The race carries on underneath (the kart still answers its own controls). MNR_FREECAM=0 switches it all off. */
static int fc_key(const char *control, int dflt) {   /* a free camera control is held: its bound keys, else its default */
    static int file_has_cam = -1;   /* the Controls page saved free camera keys: one it left unbound stays unbound */
    if (file_has_cam < 0) {
        static const char *const all[] = { "cam_toggle", "cam_fwd", "cam_back", "cam_left", "cam_right", "cam_up", "cam_down",
                                           "cam_turn_left", "cam_turn_right", "cam_tilt_up", "cam_tilt_down", "cam_fast" };
        int v; file_has_cam = 0;
        for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) if (input_control_keys(all[i], &v, 1)) file_has_cam = 1;
    }
    int vk[4], n = input_control_keys(control, vk, 4);
    if (!n) return file_has_cam ? 0 : key(dflt);
    for (int i = 0; i < n; i++) if (key(vk[i])) return 1;
    return 0;
}
static int photo_key(const char *control, int dflt) {   /* a photo control is held: its bound keys, else its default */
    static int file_has_photo = -1;   /* (a controls.cfg saved before these existed keeps the defaults) */
    if (file_has_photo < 0) { int v; file_has_photo = input_control_keys("photo_shot", &v, 1); }
    int vk[4], n = input_control_keys(control, vk, 4);
    if (!n) return file_has_photo ? 0 : key(dflt);
    for (int i = 0; i < n; i++) if (key(vk[i])) return 1;
    return 0;
}
void prehook_debugcam_input(ctx_t *c) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_FREECAM"); on = !e || atoi(e) > 0; }
    if (!on) return;
    uint32_t dir = (uint32_t)c->r[3];
    static int was_down;
    int down = fc_key("cam_toggle", 0x75);   /* F6 */
    int toggle = (down && !was_down) || freecam_toggle_req;
    was_down = down; freecam_toggle_req = 0;
    {   /* F12: a PNG of what is on screen (works with the free camera on or off) */
        static int shot_was;
        int sh = photo_key("photo_shot", 0x7B);
        if (sh && !shot_was) photo_png_req = 1;
        shot_was = sh;
    }
    if (toggle && ld_u32(0x137D530)) {
        ctx_t sv = *c;
        c->r[3] = dir; c->r[4] = 0;
        call_guest(c, 0x30AF98);
        *c = sv;
        if (ld_u8(dir + 772)) {   /* the debug camera starts from identity, which views straight up: start level and upright
                                   * instead, facing world -z (the way a kart faces at the Modspot entrance; rows: right, view, up) */
            static const float start[9] = { 1, 0, 0, 0, 0, -1, 0, 1, 0 };
            for (int r = 0; r < 3; r++) for (int q = 0; q < 3; q++) st_f32(dir + 120 + r * 16 + q * 4, start[r * 3 + q]);
        }
        printf("[freecam] %s (camera %08x, at %.1f %.1f %.1f)\n", ld_u8(dir + 772) ? "on" : "off", ld_u32(dir + 704),
               ld_f32(dir + 756), ld_f32(dir + 760), ld_f32(dir + 764));
    }
    if (!ld_u8(dir + 772)) return;
    float dt = (float)F(1);
    if (!(dt > 0 && dt < 0.25f)) dt = 1.0f / 60;
    unsigned s = freecam_script;
    float speed = (fc_key("cam_fast", 0x10) || (s & FC_FAST)) ? 60.0f : 15.0f, turn = 1.5f;   /* world units and radians a second */
    float mx = (float)((fc_key("cam_right", 'L') || (s & FC_RIGHT)) - (fc_key("cam_left", 'J') || (s & FC_LEFT)));
    float my = (float)((fc_key("cam_up", 'O') || (s & FC_UP)) - (fc_key("cam_down", 'U') || (s & FC_DOWN)));
    float mz = (float)((fc_key("cam_fwd", 'I') || (s & FC_FWD)) - (fc_key("cam_back", 'K') || (s & FC_BACK)));
    float yaw = (float)((fc_key("cam_turn_left", 'F') || (s & FC_YL)) - (fc_key("cam_turn_right", 'H') || (s & FC_YR)));
    float pitch = (float)((fc_key("cam_tilt_up", 'R') || (s & FC_PU)) - (fc_key("cam_tilt_down", 'V') || (s & FC_PD)));
    uint32_t mv = (uint32_t)c->r[5], tn = (uint32_t)c->r[7];
    st_f32(mv + 0, ld_f32(mv + 0) - mx * speed * dt);   /* the camera's +x is left */
    st_f32(mv + 4, ld_f32(mv + 4) - my * speed * dt);   /* the camera's +y is down */
    st_f32(mv + 8, ld_f32(mv + 8) + mz * speed * dt);
    float dyaw = yaw * turn * dt, dpitch = pitch * turn * dt;
#ifdef _WIN32
    {   /* mouse look while the right button is held */
        static POINT last; static int have;
        POINT p;
        if (key(0x02) && GetCursorPos(&p)) {
            if (have) { dyaw -= (float)(p.x - last.x) * 0.004f; dpitch -= (float)(p.y - last.y) * 0.004f; }
            last = p; have = 1;
        } else have = 0;
    }
#endif
    st_f32(tn + 0, ld_f32(tn + 0) - dpitch);   /* and its pitch is positive looking down */
    st_f32(tn + 4, ld_f32(tn + 4) - dyaw);   /* and its yaw is positive turning right (keys and mouse) */
}
static void pad_write(uint32_t d, unsigned d1, unsigned d2, const xi_pad_t *xpp, const input_state_t *jsp);
static void test_drive(ctx_t *c, unsigned *d1, unsigned *d2);
static void pad_get_data(ctx_t *c) {   /* (port, CellPadData {s32 len; u16 button[64]}) */
    uint32_t d = ARG32(1);
    mem_zero(d, 0x84);
    uint32_t port = ARG32(0);
    if (!port) rumble_tick();
    if (port >= 1 && port < INPUT_PLAYERS) {   /* players 2-4: their Xbox controller, their Controls-page keys and controllers
                                                * (MNR_PADS / MNR_PAD2, tests: a pad driven by the script's "p2".."p4" steps) */
        static int said[INPUT_PLAYERS]; if (!said[port]++) printf("[pad] the game reads player %u's pad (port %u)\n", port + 1, port);
        if (input_player_source((int)port) == INPUT_SRC_OFF && !pad_fake(port)) { RET(0); return; }
        xi_pad_t xp; unsigned s1 = 0, s2 = 0;
        int xi = xinput_port(port, &xp);
        input_state_t js; int jy = input_read((int)port, &js);
        if (pad_fake(port)) pad_script(port, &s1, &s2);
        if (xi || jy || pad_fake(port)) { pad_write(d, s1, s2, xi ? &xp : NULL, jy ? &js : NULL); if (port < 4) rw_pad_seen(port, d); }
        RET(0); return;
    }
    if (port != 0) { RET(0); return; }
    static int autopress = -1;
    if (autopress < 0) { const char *e = getenv("MNR_AUTOPRESS"); autopress = e && *e == '1'; }
    unsigned d1 = 0, d2 = 0;
    if (!input_custom_keys()) {   /* the built-in keyboard layout; the launcher's Controls page replaces it (input.c) */
        if (key(VK_LEFT)) d1 |= 0x80;  if (key(VK_DOWN)) d1 |= 0x40;
        if (key(VK_RIGHT)) d1 |= 0x20; if (key(VK_UP)) d1 |= 0x10;
        if (key(VK_RETURN)) d1 |= 0x08; if (key(VK_BACK)) d1 |= 0x01;
        if (key('A')) d2 |= 0x80; if (key('Z') || key(VK_SPACE)) d2 |= 0x40;
        if (key('X')) d2 |= 0x20; if (key('S')) d2 |= 0x10;
        if (key('W')) d2 |= 0x08; if (key('Q')) d2 |= 0x04;
        if (key('2')) d2 |= 0x02; if (key('1')) d2 |= 0x01;
    }
    static long autodrive = -2;
    if (autodrive == -2) { const char *e = getenv("MNR_AUTODRIVE"); autodrive = e ? atol(e) : -1; }
    static int noskip = -1; if (noskip < 0) noskip = getenv("MNR_AUTOPRESS_NOSKIP") != NULL;
    int64_t hq = plat_ticks(), hf = plat_ticks_freq();
    int hold = noskip && ((fs_movies_open > 0 && hq - fs_movie_read_qpc < 2 * hf) || plat_tick_ms64() < nis_hold_until);   /* let videos and cutscenes play out */
#ifdef G_AI_CONTROLS_HUMANS
    {   /* MNR_AI_PLAYER=1 (tests): the game's own debug option "AIControlsHumans", so the AI drives the player's kart;
         * =2: only once a race track (.TRK) has been opened (in ModSpot the AI drove off and menu presses did nothing);
         * =3: only once the race itself has begun (split-screen setup menus come after ModSpot's track is open) */
        static int ai = -1; if (ai < 0) { const char *e = getenv("MNR_AI_PLAYER"); ai = e ? atoi(e) : 0; }
        if (ai == 1 || (ai == 2 && race_track_opened) || (ai == 3 && race_began)) {
            st_u8(G_AI_CONTROLS_HUMANS, 1);
            /* the game hands karts to the AI (FUN_00294D14) only when the option changes, and only karts of type 0-3
             * (kart+84) in its kart list: MNR_AI_REPEAT=<s> re-runs that every <s> seconds for karts made later (Hot Lap),
             * MNR_AI_DEBUG=1 logs the list each time */
            static int rep = -1, dbg; static uint64_t next;
            if (rep < 0) { const char *e = getenv("MNR_AI_REPEAT"); rep = e ? atoi(e) : 0; dbg = getenv("MNR_AI_DEBUG") != NULL; }
            uint64_t now = plat_tick_ms64();
            if ((rep > 0 || dbg) && now >= next) {
                next = now + (uint64_t)(rep > 0 ? rep : 5) * 1000;
                if (dbg) {
                    uint32_t end = 0x14F3D50u - 72, n = ld_u32(0x14F3D50u + 4) - 72; int i = 0;
                    printf("[ai] karts:");
                    while (n != end && n && i++ < 16) { printf(" %08x(type %d)", n, (int)ld_u32(n + 84)); n = ld_u32(n + 72 + 4) - 72; }
                    printf("\n");
                }
                if (rep > 0) st_u8(G_AI_CONTROLS_HUMANS + 1, 0);   /* the "last seen" copy: the game runs the hand-over again */
            }
        }
    }
#endif
    test_drive(c, &d1, &d2);
    if (pad_script(0, &d1, &d2)) ;   /* MNR_PAD_SCRIPT: scripted presses only */
    else if (hold) ;
    else if (autodrive_file_tick && plat_tick_ms64() < autodrive_file_tick) ;   /* MNR_AUTODRIVE_AFTER: waiting, no presses */
    else if ((autodrive >= 0 && rsx_flips >= autodrive) || autodrive_file_tick) {   /* MNR_AUTODRIVE=<flip>: from then on hold R2 (accelerate) and tap Cross (dismisses tutorial panels), no Start */
        d2 |= 0x02;
        if (plat_tick_ms32() % 3000 >= 1500 && plat_tick_ms32() % 3000 < 1700) d2 |= 0x40;
        static long drift = -2; if (drift == -2) { const char *e = getenv("MNR_AUTODRIFT"); drift = e ? atol(e) : -1; }
        if (drift >= 0 && rsx_flips >= drift) {   /* MNR_AUTODRIFT=<flip>: from then on also drift (R1 + steer) left then right, to fill the boost gauge (testing) */
            uint32_t t = plat_tick_ms32() % 4000;
            if (t < 1500) d2 |= 0x08, d1 |= 0x80; else if (t >= 2000 && t < 3500) d2 |= 0x08, d1 |= 0x20;
        }
    }
    else if (autopress) {   /* 3 s cycle: Start held 0.0-0.2 s, Cross held 1.5-1.7 s */
        uint32_t t = plat_tick_ms32() % 3000;
        if (t < 200) d1 |= 0x08;
        else if (t >= 1500 && t < 1700) d2 |= 0x40;
    }
    xi_pad_t xp; int xi = xinput_port(0, &xp);
    if (freecam_script >> 16) {   /* the script holds a controller's sticks or d-pad */
        unsigned v = freecam_script; if (!xi) { memset(&xp, 0, sizeof xp); xi = 1; }
        xp.ly = (int16_t)(v & SC_LU ? 32767 : v & SC_LD ? -32767 : 0); xp.lx = (int16_t)(v & SC_LR ? 32767 : v & SC_LL ? -32767 : 0);
        xp.buttons |= (uint16_t)(v / SC_PU & 15);   /* up, down, left, right */
        if (v & (SC_RU | SC_RD)) xp.ry = (int16_t)(v & SC_RU ? 32767 : -32767);
    }
    input_state_t js; int jy = input_read(0, &js);   /* wheels, pedals, other controllers (MNR_INPUT_CONFIG) */
    pad_write(d, d1, d2, xi ? &xp : NULL, jy ? &js : NULL);
    pad1_digital = ld_u16(d + 4 + 2 * 2); rw_pad_seen(0, d);
    RET(0);
}
/* CellPadData for one pad: buttons already pressed (keyboard, scripts), an XInput controller and a wheel, if any. */
static void pad_write(uint32_t d, unsigned d1, unsigned d2, const xi_pad_t *xpp, const input_state_t *jsp) {
    int xi = xpp != NULL, jy = jsp != NULL;
    xi_pad_t xp = xi ? *xpp : (xi_pad_t){0};
    input_state_t js = jy ? *jsp : (input_state_t){0};
    unsigned lt = 0, rt = 0;
    /* The keyboard has no stick: its arrows are the d-pad and the left stick. So is the d-pad of a controller that has no
     * stick bound. Every other controller's d-pad is only the d-pad, as on the console: the track editor raises a prop with
     * Triangle and the d-pad, and the stick would move the camera at the same time. */
    unsigned sx = d1 | js.keys | (jy && !xi && js.lx < 0 ? js.d1 : 0), sy = d1 | js.keys | (jy && !xi && js.ly < 0 ? js.d1 : 0);
    if (xi) {
        uint16_t b = xp.buttons;
        if (b & 0x0004) d1 |= 0x80; if (b & 0x0002) d1 |= 0x40; if (b & 0x0008) d1 |= 0x20; if (b & 0x0001) d1 |= 0x10;
        if (b & 0x0010) d1 |= 0x08; if (b & 0x0080) d1 |= 0x04; if (b & 0x0040) d1 |= 0x02; if (b & 0x0020) d1 |= 0x01;
        if (b & 0x4000) d2 |= 0x80; if (b & 0x1000) d2 |= 0x40; if (b & 0x2000) d2 |= 0x20; if (b & 0x8000) d2 |= 0x10;
        if (b & 0x0200) d2 |= 0x08; if (b & 0x0100) d2 |= 0x04;
        lt = xp.lt; rt = xp.rt;
        if (rt > 30) d2 |= 0x02; if (lt > 30) d2 |= 0x01;
    }
    if (jy) { d1 |= js.d1; d2 |= js.d2; }
    st_u32(d, 24);                       /* len: digital + analog + pressure fields */
    st_u16(d + 4 + 2 * 2, d1);           /* button[2] digital 1 */
    st_u16(d + 4 + 3 * 2, d2);           /* button[3] digital 2 */
    unsigned rx = xi ? stick8(xp.rx, 0) : 0x80, ry = xi ? stick8(xp.ry, 1) : 0x80;
    unsigned lx = xi ? stick8(xp.lx, 0) : 0x80, ly = xi ? stick8(xp.ly, 1) : 0x80;
    if (lx == 0x80) lx = sx & 0x80 ? 0x00 : sx & 0x20 ? 0xFF : 0x80;
    if (ly == 0x80) ly = sy & 0x10 ? 0x00 : sy & 0x40 ? 0xFF : 0x80;
    if (jy) { if (js.lx >= 0) lx = (unsigned)js.lx; if (js.ly >= 0) ly = (unsigned)js.ly; if (js.rx >= 0) rx = (unsigned)js.rx; if (js.ry >= 0) ry = (unsigned)js.ry; }
    st_u16(d + 4 + 4 * 2, rx);           /* right stick x, y */
    st_u16(d + 4 + 5 * 2, ry);
    st_u16(d + 4 + 6 * 2, lx);           /* left stick x, y */
    st_u16(d + 4 + 7 * 2, ly);
    static const unsigned pmap[12][2] = {   /* pressure: right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2 */
        {1, 0x20}, {1, 0x80}, {1, 0x10}, {1, 0x40}, {2, 0x10}, {2, 0x20}, {2, 0x40}, {2, 0x80}, {2, 0x04}, {2, 0x08}, {2, 0x01}, {2, 0x02}};
    for (int i = 0; i < 12; i++)
        st_u16(d + 4 + (8 + i) * 2, ((pmap[i][0] == 1 ? d1 : d2) & pmap[i][1]) ? 0xFF : 0);
    if (lt > 30) st_u16(d + 4 + 18 * 2, lt);   /* analog L2/R2 pressure from the triggers */
    if (rt > 30) st_u16(d + 4 + 19 * 2, rt);
    if (jy && js.l2 > 0) st_u16(d + 4 + 18 * 2, (unsigned)js.l2);   /* pedals: their own pressure, light presses too */
    if (jy && js.r2 > 0) st_u16(d + 4 + 19 * 2, (unsigned)js.r2);
}

/* ------------------------------------------------------------------ cellFs over the extracted disc
 * /dev_bdvd and /app_home -> <MNR>/extracted, /dev_hdd0 -> <MNR>/hdd0, /dev_hdd1 -> <MNR>/hdd1. */
#define CELL_FS_ENOENT 0x80010006u
#define CELL_FS_EBADF  0x8001002Au
#define CELL_FS_EEXIST 0x80010014u
#define CELL_FS_EMFILE 0x80010025u
static char mnr_root[PLAT_PATH_MAX];
/* Creations' paint jobs are composed on the GPU once and cached (DATA\COMPOSITES\LOCAL_2\COMPRESSED, keyed by the
 * creation's data). Ones composed before the shader fix of 2026-11-01 (source precision modifiers, rsx_hlsl.c) can have
 * pattern stamps spread over whole panels, so that cache is emptied once (the game composes them again as needed). */
static void composites_reset_once(void) {
    char dir[PLAT_PATH_MAX], mark[PLAT_PATH_MAX];
    snprintf(dir, sizeof dir, "%s" PSEP "hdd0" PSEP "game" PSEP "BCUS98167" PSEP "USRDIR" PSEP "DATA" PSEP "COMPOSITES" PSEP "LOCAL_2" PSEP "COMPRESSED", mnr_root);
    fs_ci_resolve(dir, sizeof dir);
    snprintf(mark, sizeof mark, "%s" PSEP ".." PSEP "mnr_composed_v2", dir);
    if (!plat_stat(dir, NULL) || plat_stat(mark, NULL)) return;
    int n = 0;
    plat_dir_t *h = plat_dir_open(dir, "*.BIN");
    if (h) {
        plat_dirent_t fd;
        while (plat_dir_next(h, &fd)) { char f[PLAT_PATH_MAX]; snprintf(f, sizeof f, "%s" PSEP "%s", dir, fd.name); if (plat_remove(f)) n++; }
        plat_dir_close(h);
    }
    fs_ci_changed(dir);
    FILE *m = fopen(mark, "w"); if (m) { fputs("paint jobs composed with the 2026-11-01 shader fix\n", m); fclose(m); }
    printf("[composites] %d cached paint jobs cleared (composed again with the shader fix)\n", n);
}
typedef struct { FILE *f; fs_dir_t *dir, *added; plat_dirent_t ent; char path[PLAT_PATH_MAX];  int movie; int patch; } fsh_t;

/* Texture patches: our own art in place of one texture of a game texture pack, as the pack is read (nothing on disk
 * changes). A patch applies only if the pack's record for that texture is the one we know (name, size, format, data
 * length and where its pixels are), so another version of the data is left alone. MNR_TEX_PATCHES=0 turns them off.
 * - The ModSpot's Coming Attractions booth sign (AI_COI_COMINGATTRACTIONS_D, 512x512 DXT1, mipmaps down to 2x2,
 *   0x2AAB0 bytes) becomes "COMMUNITY HOT LAPS" (assets/make_sign.py draws it, assets/dxt1_encode.py encodes it).
 *   English only: the French and Spanish packs keep their own translated sign.
 * A texture's pixels follow its 0x100-byte TextureData header in the pack; the header must stay as it is (the game
 * finds the texture by the id in it), so only the pixels are replaced. */
static const unsigned char tex_sign_community_hot_laps[] = {
#embed "sign_community_hot_laps.dxt1"
};
typedef struct { const char *file; uint64_t rec; const char *name; uint16_t w, h; uint8_t fmt; uint64_t data;
                 const unsigned char *bytes; uint32_t len; } tex_patch_t;
static const tex_patch_t tex_patches[] = {
    {"THEME99TEXTUREPACK.PERM.BIN", 0x026C2000u, "AI_COI_COMINGATTRACTIONS_D", 512, 512, 8, 0x02697500u,
     tex_sign_community_hot_laps, sizeof tex_sign_community_hot_laps},
};
#define TEX_PATCHES (sizeof tex_patches / sizeof tex_patches[0])
static int tex_patch_state[TEX_PATCHES];   /* 0 not checked yet, 1 applies, -1 doesn't */
static int tex_patch_for(const char *g, FILE *f) {   /* the patch (1-based) for a pack being opened for reading, or 0 */
    static int off = -1; if (off < 0) { const char *e = getenv("MNR_TEX_PATCHES"); off = e && *e == '0'; }
    if (off) return 0;
    const char *base = strrchr(g, '/'); base = base ? base + 1 : g;
    for (unsigned i = 0; i < TEX_PATCHES; i++) {
        const tex_patch_t *p = &tex_patches[i];
        if (plat_stricmp(base, p->file)) continue;
        if (!tex_patch_state[i]) {   /* check the record once: magic, name, size, format, data length, header */
            unsigned char r[0x80], blk[0x100]; int ok = 0;
            int64_t at = plat_ftell64(f);
            if (!plat_fseek64(f, (int64_t)p->rec, SEEK_SET) && fread(r, 1, sizeof r, f) == sizeof r &&
                !plat_fseek64(f, (int64_t)p->data - 0x100, SEEK_SET) && fread(blk, 1, sizeof blk, f) == sizeof blk) {
                uint32_t len = (uint32_t)r[0x7c] << 24 | (uint32_t)r[0x7d] << 16 | (uint32_t)r[0x7e] << 8 | r[0x7f];
                ok = r[0] == 0xCD && r[1] == 0xBF && r[2] == 0xA0 && r[3] == 0x90 &&
                     !strncmp((const char *)r + 0x2c, p->name, 0x28) &&
                     ((r[0x5c] << 8) | r[0x5d]) == p->w && ((r[0x5e] << 8) | r[0x5f]) == p->h && r[0x60] == p->fmt &&
                     len == p->len && blk[0] == 0x5E && blk[1] == 0x73 && blk[2] == 0xCD && blk[3] == 0xD7 && blk[15] == 0x70 &&
                     !memcmp(blk + 0x8c, r + 0x74, 4);   /* the header's TextureData id is the record's */
            }
            plat_fseek64(f, at, SEEK_SET);
            tex_patch_state[i] = ok ? 1 : -1;
            printf("[texpatch] %s %s: %s\n", p->file, p->name, ok ? "replaced with our own" : "not the expected data, left alone");
        }
        if (tex_patch_state[i] > 0) return (int)i + 1;
    }
    return 0;
}
static void tex_patch_apply(int patch, int64_t pos, unsigned char *dst, size_t n) {   /* bytes [pos, pos+n) were read */
    const tex_patch_t *p = &tex_patches[patch - 1];
    int64_t lo = pos > (int64_t)p->data ? pos : (int64_t)p->data;
    int64_t hi = pos + (int64_t)n < (int64_t)(p->data + p->len) ? pos + (int64_t)n : (int64_t)(p->data + p->len);
    if (lo < hi) memcpy(dst + (lo - pos), p->bytes + (lo - (int64_t)p->data), (size_t)(hi - lo));
}
static fsh_t *fs_handles[256];
static plat_rwlock_t fs_lock = PLAT_RWLOCK_INIT;

/* Every edition's installed files live under hdd0/game/BCUS98167 (the launcher installs the European update there
 * too), but the game names its folders after its own title id (BCES00764, BCES00764_UCC, ...): map those onto the US
 * names, so one folder layout serves every edition. */
static const char *fs_title_alias(const char *g, char *buf, size_t cap) {
    static const char *ids[] = {"BCES00764", "BCES00701"};
    const size_t n = 15;   /* strlen("/dev_hdd0/game/") */
    if (plat_strnicmp(g, "/dev_hdd0/game/", n)) return g;
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        char c = g[n + 9];
        if (!plat_strnicmp(g + n, ids[i], 9) && (c == 0 || c == '/' || c == '_')) { snprintf(buf, cap, "/dev_hdd0/game/BCUS98167%s", g + n + 9); return buf; }
    }
    return g;
}
/* Guest paths with "." or ".." parts, resolved by name: "/dev_hdd0/a/../b" -> "/dev_hdd0/b". Without this the host
 * path "<root>/hdd0/../../x" left the game folder (and passed fs_writable's prefix check). A path that climbs above
 * "/" gives NULL (not found); paths without dot parts come back unchanged. On Windows '\\' separates too. */
static int fs_is_sep(char ch) {
#ifdef _WIN32
    return ch == '/' || ch == '\\';
#else
    return ch == '/';
#endif
}
static const char *fs_guest_clean(const char *g, char *buf, size_t cap) {
    int dots = 0;
    for (const char *p = g; *p; ) {
        while (fs_is_sep(*p)) p++;
        const char *e = p; while (*e && !fs_is_sep(*e)) e++;
        if ((e - p == 1 && p[0] == '.') || (e - p == 2 && p[0] == '.' && p[1] == '.')) { dots = 1; break; }
        p = e;
    }
    if (!dots) return g;
    size_t len = 0, marks[128]; int depth = 0;
    for (const char *p = g; *p; ) {
        while (fs_is_sep(*p)) p++;
        if (!*p) break;
        const char *e = p; while (*e && !fs_is_sep(*e)) e++;
        size_t n = (size_t)(e - p);
        if (n == 1 && p[0] == '.') { p = e; continue; }
        if (n == 2 && p[0] == '.' && p[1] == '.') { if (!depth) return NULL; len = marks[--depth]; p = e; continue; }
        if (depth >= 128 || len + 1 + n + 1 > cap) return NULL;
        marks[depth++] = len;
        buf[len++] = '/'; memcpy(buf + len, p, n); len += n;
        p = e;
    }
    if (!len) buf[len++] = '/';
    buf[len] = 0;
    return buf;
}
static int fs_host_path(const char *g, char *out, size_t cap) {
    char clean_buf[1024]; if (!(g = fs_guest_clean(g, clean_buf, sizeof clean_buf))) return 0;
    char alias_buf[1024]; g = fs_title_alias(g, alias_buf, sizeof alias_buf);
    static const struct { const char *prefix, *dir; } map[] = {
        {"/dev_bdvd", "extracted"}, {"/app_home", "extracted/PS3_GAME/USRDIR"},
        {"/dev_hdd0", "hdd0"}, {"/dev_hdd1", "hdd1"}, {"/host_root", "extracted"},
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
        size_t n = strlen(map[i].prefix);
        if (!plat_strnicmp(g, map[i].prefix, n) && (g[n] == '/' || g[n] == 0)) {
            snprintf(out, cap, "%s/%s%s", mnr_root, map[i].dir, g + n);
            for (char *p = out; *p; p++) if (*p == '/') *p = PLAT_SEP;
            fs_ci_resolve(out, cap);   /* Linux: the game's spelling -> the case on disk (no-op on Windows) */
            return 1;
        }
    }
    return 0;
}
/* Mods (MNR_MODS=<dir>;<dir>..., set by the launcher; the first mod that has a file wins): <mod>/files/ mirrors the
 * game's USRDIR, e.g. <mod>/files/DATA/WORLD/THEMEDEFS.XML replaces USRDIR/DATA/WORLD/THEMEDEFS.XML whether the game
 * reads it from the disc or the installed copy. Only reads are redirected. */
static int fs_mod_path(const char *g, char *out, size_t cap) {
    char clean_buf[1024]; if (!(g = fs_guest_clean(g, clean_buf, sizeof clean_buf))) return 0;
    char alias_buf[1024]; g = fs_title_alias(g, alias_buf, sizeof alias_buf);
    static char *mods[32]; static int nmods = -1;
    if (nmods < 0) {
        nmods = 0;
        const char *m = getenv("MNR_MODS");
        while (m && *m && nmods < 32) {
            const char *end = strchr(m, ';'); size_t n = end ? (size_t)(end - m) : strlen(m);
            if (n) { mods[nmods] = malloc(n + 1); memcpy(mods[nmods], m, n); mods[nmods][n] = 0; printf("[mods] %s\n", mods[nmods]); nmods++; }
            m = end ? end + 1 : NULL;
        }
    }
    if (!nmods) return 0;
    static const char *roots[] = {"/dev_bdvd/PS3_GAME/USRDIR/", "/dev_hdd0/game/BCUS98167/USRDIR/", "/app_home/"};
    const char *rest = NULL;
    for (int i = 0; i < 3 && !rest; i++) { size_t n = strlen(roots[i]); if (!plat_strnicmp(g, roots[i], n)) rest = g + n; }
    if (!rest || !*rest) return 0;
    while (*rest == '/') rest++;
    for (int i = 0; i < nmods; i++) {
        snprintf(out, cap, "%s" PSEP "files" PSEP "%s", mods[i], rest);
        for (char *q = out; *q; q++) if (*q == '/') *q = PLAT_SEP;
        fs_ci_resolve(out, cap);
        plat_stat_t mst;
        if (plat_stat(out, &mst) && !mst.is_dir) {
            static int nlog; if (nlog++ < 200) printf("[mods] %s -> %s\n", g, out);
            return 1;
        }
    }
    return 0;
}
/* Creations under USRDIR\1\DATA are named <8 hex id>_<name>; the game asks for them by the name kept in its save
 * (000013f6_GirDogSuit.sav) while the launcher installs downloads under their display name (000013F6_Gir Dog Suit.SAV),
 * which left downloaded characters unloaded (the default look; black outside the Creation Station). A missing file
 * there is looked up by its id among files whose names match ignoring case, spaces and punctuation. */
static void fs_name_key(const char *s, char *k, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap; s++) if (isalnum((unsigned char)*s)) k[n++] = (char)toupper((unsigned char)*s);
    k[n] = 0;
}
static int fs_creation_fallback(char *out, size_t cap) {
    char *file = fs_last_sep(out);
    char up[PLAT_PATH_MAX]; snprintf(up, sizeof up, "%s", out); plat_strupr(up);
    if (!file || !strstr(up, PSEP "USRDIR" PSEP "1" PSEP "DATA" PSEP) || plat_stat(out, NULL)) return 0;
    file++;
    if (strlen(file) < 10 || file[8] != '_') return 0;
    for (int i = 0; i < 8; i++) if (!isxdigit((unsigned char)file[i])) return 0;
    char want[PLAT_PATH_MAX], pat[PLAT_PATH_MAX], key[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    fs_name_key(file + 9, want, sizeof want);
    snprintf(dir, sizeof dir, "%.*s", (int)(file - out) - 1, out);
    snprintf(pat, sizeof pat, "%.8s_*", file);
    fs_dir_t *h = fs_dir_open(dir, pat);   /* sorted: the first of several candidates is the same on every OS */
    if (!h) return 0;
    plat_dirent_t fd;
    int found = 0;
    /* else the one file with this id and the same kind (extension; _SMALL picture or not): the launcher cut names longer
     * than 24 characters short ("Sonic Kart - Transformed" for the game's "...Transformed2"), and a missing kart there
     * crashed the game on leaving the studio. Ids are unique in a folder (the launcher won't install a second). */
    const char *ext = strrchr(file, '.'); if (!ext) ext = file + strlen(file);
    int small = ext - file >= 6 && !plat_strnicmp(ext - 6, "_SMALL", 6), nkind = 0;
    char kind[PLAT_PATH_MAX] = "";
    while (fs_dir_next(h, &fd)) {
        fs_name_key(fd.name + 9, key, sizeof key);
        if (!strcmp(key, want)) { snprintf(file, cap - (size_t)(file - out), "%s", fd.name); found = 1; break; }
        const char *e2 = strrchr(fd.name, '.'); if (!e2) e2 = fd.name + strlen(fd.name);
        int s2 = e2 - fd.name >= 6 && !plat_strnicmp(e2 - 6, "_SMALL", 6);
        if (!plat_stricmp(e2, ext) && s2 == small) { nkind++; snprintf(kind, sizeof kind, "%s", fd.name); }
    }
    fs_dir_close(h);
    if (!found && nkind == 1) { snprintf(file, cap - (size_t)(file - out), "%s", kind); found = 1; }
    if (found) { static int nlog; if (nlog++ < 50) printf("[fs] creation file found as %s\n", out); }
    return found;
}
static int fs_host_path_read(const char *g, char *out, size_t cap) {
    if (fs_mod_path(g, out, cap)) return 1;
    if (!fs_host_path(g, out, cap)) return 0;
    fs_creation_fallback(out, cap);
    return 1;
}
static void fs_mkdirs(const char *path) {   /* create parent directories of a host path */
    char tmp[PLAT_PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
#ifdef _WIN32
    char *p = tmp + 3;   /* after the drive: "X:\" */
#else
    char *p = tmp + (tmp[0] == '/');   /* after the leading '/' */
#endif
    for (; *p; p++) if (*p == PLAT_SEP) { *p = 0; fsx_mkdir(tmp); *p = PLAT_SEP; }
}
volatile int race_track_opened;   /* a .TRK was opened (MNR_AI_PLAYER=2) */
volatile int race_began;          /* the game logged GameStateKart_Race OnEnter (MNR_AI_PLAYER=3) */
static int fs_alloc(fsh_t *h) {
    plat_rwlock_lock(&fs_lock);
    for (int i = 3; i < 256; i++) if (!fs_handles[i]) { fs_handles[i] = h; plat_rwlock_unlock(&fs_lock); return i; }
    plat_rwlock_unlock(&fs_lock);
    return -1;
}
static fsh_t *fs_get(uint32_t fd) { return fd < 256 ? fs_handles[fd] : NULL; }
static int fs_log;

static void cell_fs_open(ctx_t *c) {   /* (path, flags, *fd, arg, size) */
    const char *g = (const char *)gp(ARG32(0));
    uint32_t flags = ARG32(1);
    char hp[PLAT_PATH_MAX];
    int reading = !(flags & 3) && !(flags & 0x240);
    if (!(reading ? fs_host_path_read : fs_host_path)(g, hp, sizeof hp)) { if (fs_log) printf("[fs] open %s -> unmapped\n", g); RET(CELL_FS_ENOENT); return; }
    if (reading) head_icon_note(hp);
    const char *mode = "rb";
    uint32_t acc = flags & 3;
    if (((flags & 3) || (flags & 0x240)) && !fs_writable(hp)) {   /* the disc is read-only */
        if (fs_log) printf("[fs] open %s (flags 0x%x) -> read-only\n", g, flags);
        RET(CELL_FS_ENOENT); return;
    }
    if (flags & 0x40) fs_mkdirs(hp);   /* CREAT */
    if (acc == 0) mode = "rb";
    else if (flags & 0x400) mode = acc == 1 ? "ab" : "a+b";                               /* APPEND */
    else if ((flags & 0x200) || ((flags & 0x40) && !plat_stat(hp, NULL))) mode = acc == 1 ? "wb" : "w+b";
    else mode = "r+b";
    FILE *f = fopen(hp, mode);
    /* another program holding the file (a picture viewer, Explorer's preview, antivirus): the game reports a failed
     * save as "not enough space in the HDD", so wait for it a little (up to 2 s) before giving up */
    for (int tries = 0; !f && acc != 0 && tries < 40 && plat_fopen_busy(); tries++) { plat_sleep_ms(50); f = fopen(hp, mode); }
#ifndef _WIN32
    int open_errno = errno;
#endif
    if (f && acc != 0) fs_ci_changed(hp);   /* maybe a new file: the cached listing of its folder is stale */
    if (fs_log) { static int64_t q0; if (!q0) q0 = plat_ticks(); int64_t q = plat_ticks();
                  printf("[fs] open %s (flags 0x%x) -> %s at %.2f s\n", g, flags, f ? "ok" : "ENOENT", (double)(q - q0) / plat_ticks_freq()); }
    if (!f) {   /* say why: the game only reports "failed", which hides open vs read problems */
#ifdef _WIN32
        HANDLE probe = CreateFileA(hp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (probe != INVALID_HANDLE_VALUE) { CloseHandle(probe); fprintf(stderr, "[fs] open %s: fopen failed but CreateFile succeeds (CRT/sharing)\n", g); }
        else fprintf(stderr, "[fs] open %s: win32 error %lu\n", g, (unsigned long)GetLastError());
#else
        fprintf(stderr, "[fs] open %s: %s\n", g, strerror(open_errno));
#endif
        RET(CELL_FS_ENOENT); return;
    }
    fsh_t *h = calloc(1, sizeof *h); h->f = f; snprintf(h->path, sizeof h->path, "%s", hp);
    { size_t L = strlen(g); if (L > 4 && !plat_stricmp(g + L - 4, ".BIK")) { h->movie = 1; PLAT_ATOMIC_INC(&fs_movies_open); } }
    {   /* MNR_AUTODRIVE_AFTER=<file>:<seconds> (benchmarks): no more Start presses once <file> is opened, driving <seconds> later */
        static char want[64]; static int secs = -1;
        if (secs < 0) { const char *e = getenv("MNR_AUTODRIVE_AFTER"); secs = 0; if (e) { const char *c2 = strchr(e, ':'); size_t n = c2 ? (size_t)(c2 - e) : strlen(e); if (n < sizeof want) { memcpy(want, e, n); want[n] = 0; } secs = c2 ? atoi(c2 + 1) : 0; } }
        if (want[0] && !autodrive_file_tick) {
            char up[512]; size_t i = 0; for (; g[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)g[i]); up[i] = 0;
            char w2[64]; for (i = 0; want[i] && i < sizeof w2 - 1; i++) w2[i] = (char)toupper((unsigned char)want[i]); w2[i] = 0;
            if (strstr(up, w2)) { autodrive_file_tick = plat_tick_ms64() + 1000ull * secs; printf("[autodrive] %s opened: driving in %d s\n", want, secs); }
        }
    }
    {   /* MNR_PAD_SCRIPT_AFTER=<file>: the pad script's clock starts when that file is first opened */
        const char *want = getenv("MNR_PAD_SCRIPT_AFTER");
        if (want && *want && !pad_script_t0) {
            char up[512], w2[64]; size_t i = 0;
            for (; g[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)g[i]); up[i] = 0;
            for (i = 0; want[i] && i < sizeof w2 - 1; i++) w2[i] = (char)toupper((unsigned char)want[i]); w2[i] = 0;
            if (strstr(up, w2)) { pad_script_t0 = plat_tick_ms64(); printf("[padscript] %s opened: script clock started\n", want); }
        }
    }
    {   size_t L = strlen(g); const char *base = strrchr(g, '/'); base = base ? base + 1 : g;
        if (L > 4 && !plat_stricmp(g + L - 4, ".ACT") && !plat_strnicmp(base, "NIS_SCENE", 9)) {
            const char *e = getenv("MNR_AUTOPRESS_NIS_HOLD"); nis_hold_until = plat_tick_ms64() + 1000ull * (e ? atoi(e) : 90);
            if (getenv("MNR_AUTOPRESS_NOSKIP")) printf("[autopress] cutscene %s: presses held\n", base);
        }
    }
    {   size_t L = strlen(g); if (L > 4 && !plat_stricmp(g + L - 4, ".TRK")) race_track_opened = 1; }   /* MNR_AI_PLAYER=2 */
    if (reading) h->patch = tex_patch_for(g, f);
    int fd = fs_alloc(h);
    if (fd < 0) { fclose(f); free(h); fprintf(stderr, "[fs] open %s: no free handles (256 in use)\n", g); RET(CELL_FS_EMFILE); return; }
    st_u32(ARG32(2), (uint32_t)fd);
    RET(0);
}
/* Large freads go straight from the kernel (ReadFile) into guest memory, and the kernel's writes are not counted by
 * GetWriteWatch: the renderer then kept a texture's old contents when a file (thumbnails, ...) was read over it.
 * plat_ww_external_begin before the read and plat_ww_mark after it (one user-mode write per page on Windows) report them. */
static void cell_fs_read(ctx_t *c) {   /* (fd, buf, nbytes, *nread) */
    fsh_t *h = fs_get(ARG32(0));
    if (!h || !h->f) { RET(CELL_FS_EBADF); return; }
    size_t want = (size_t)ARG(2);
    plat_ww_external_begin(gp(ARG32(1)), want);
    int64_t pos = h->patch ? plat_ftell64(h->f) : 0;
    size_t n = fread(gp(ARG32(1)), 1, want, h->f);
    if (h->patch && n) tex_patch_apply(h->patch, pos, gp(ARG32(1)), n);
    if (n == 0 && want) {   /* the game only says "failed"; name the file and the reason */
        const char *bn = fs_last_sep(h->path); bn = bn ? bn + 1 : h->path;
#ifdef _WIN32
        fprintf(stderr, "[fs] read %s: 0 of %zu bytes%s (win32 %lu)\n", bn, want,
                ferror(h->f) ? ", error" : " at end of file", (unsigned long)GetLastError());
#else
        { int err = errno;   /* fread's error (kept before anything else can change it) */
          fprintf(stderr, "[fs] read %s: 0 of %zu bytes%s (%s)\n", bn, want,
                  ferror(h->f) ? ", error" : " at end of file", ferror(h->f) && err ? strerror(err) : "no error"); }
#endif
    }
    plat_ww_mark(gp(ARG32(1)), n);
    if (ARG32(3)) st_u64(ARG32(3), n);
    if (h->movie && n) fs_movie_read_qpc = plat_ticks();
    RET(0);
}
static void cell_fs_write(ctx_t *c) {  /* (fd, buf, nbytes, *nwrite) */
    fsh_t *h = fs_get(ARG32(0));
    if (!h || !h->f) { RET(CELL_FS_EBADF); return; }
    size_t n = fwrite(gp(ARG32(1)), 1, (size_t)ARG(2), h->f);
    if (ARG32(3)) st_u64(ARG32(3), n);
    RET(0);
}
static void cell_fs_close(ctx_t *c) {
    fsh_t *h = fs_get(ARG32(0));
    if (!h) { RET(CELL_FS_EBADF); return; }
    if (h->f) fclose(h->f);
    if (h->movie) PLAT_ATOMIC_DEC(&fs_movies_open);
    if (h->dir) fs_dir_close(h->dir);
    if (h->added) fs_dir_close(h->added);
    plat_rwlock_lock(&fs_lock); fs_handles[ARG32(0)] = NULL; plat_rwlock_unlock(&fs_lock);
    free(h);
    RET(0);
}
static void cell_fs_lseek(ctx_t *c) {   /* (fd, s64 offset, whence, u64 *pos) */
    fsh_t *h = fs_get(ARG32(0));
    if (!h || !h->f) { RET(CELL_FS_EBADF); return; }
    plat_fseek64(h->f, (int64_t)ARG(1), (int)ARG32(2));   /* SEEK_SET/CUR/END = 0/1/2 on both sides */
    if (ARG32(3)) st_u64(ARG32(3), (uint64_t)plat_ftell64(h->f));
    RET(0);
}
static void fs_fill_stat(uint32_t st, const plat_stat_t *a) {   /* CellFsStat, packed, 52 bytes */
    int dir = a->is_dir;
    uint64_t size = a->size;
    uint64_t t = (uint64_t)a->mtime;   /* Unix seconds: plat_stat did the (FILETIME - 1970) / 10^7 */
    mem_zero(st, 52);
    st_u32(st + 0, dir ? 0040777 : 0100666);
    st_u64(st + 12, t); st_u64(st + 20, t); st_u64(st + 28, t);
    st_u64(st + 36, dir ? 0 : size); st_u64(st + 44, 512);
}
static void cell_fs_stat(ctx_t *c) {   /* (path, *stat) */
    const char *g = (const char *)gp(ARG32(0));
    char hp[PLAT_PATH_MAX];
    plat_stat_t a;
    if (!fs_host_path_read(g, hp, sizeof hp) || !plat_stat(hp, &a)) {
        if (fs_log) printf("[fs] stat %s -> ENOENT\n", g);
        RET(CELL_FS_ENOENT); return;
    }
    if (fs_log) printf("[fs] stat %s -> ok\n", g);
    fs_fill_stat(ARG32(1), &a);
    RET(0);
}
static void cell_fs_fstat(ctx_t *c) {
    fsh_t *h = fs_get(ARG32(0));
    plat_stat_t a;
    if (!h || !plat_stat(h->path, &a)) { RET(CELL_FS_EBADF); return; }
    fs_fill_stat(ARG32(1), &a);
    RET(0);
}
/* The game finds its own tracks by listing Data/ROM/Track, and a mod's files are only looked up by name. Road Trip's
 * tracks (ids 200-21D, converted by the launcher from the player's files) are new files, so that one listing goes on
 * with them after the game's own. */
static int fs_added_track(const char *n) {
    return strlen(n) > 9 && !plat_strnicmp(n, "000002", 6) && n[8] == '_' && isxdigit((unsigned char)n[6]) && isxdigit((unsigned char)n[7]) && strtoul(n, NULL, 16) <= 0x21D;
}
static fs_dir_t *fs_added_tracks(const char *g) {
    size_t n = strlen(g); while (n && (g[n - 1] == '/' || g[n - 1] == '\\')) n--;
    if (n < 9 || n > 900 || plat_strnicmp(g + n - 5, "track", 5) || plat_strnicmp(g + n - 9, "rom", 3)) return NULL;
    char one[1024], hp[PLAT_PATH_MAX]; snprintf(one, sizeof one, "%.*s/00000200_TOUR1RACE1.TRK", (int)n, g);
    if (!fs_mod_path(one, hp, sizeof hp)) return NULL;
    char *s = fs_last_sep(hp); if (!s) return NULL;
    *s = 0; printf("[mods] tracks of %s are listed with the game's\n", hp);
    return fs_dir_open(hp, NULL);
}
static void cell_fs_opendir(ctx_t *c) {   /* (path, *fd) */
    const char *g = (const char *)gp(ARG32(0));
    char hp[PLAT_PATH_MAX];
    if (!fs_host_path(g, hp, sizeof hp)) { RET(CELL_FS_ENOENT); return; }
    fsh_t *h = calloc(1, sizeof *h);
    h->dir = fs_dir_open(hp, NULL);
    if (fs_log) printf("[fs] opendir %s -> %s\n", g, h->dir ? "ok" : "ENOENT");
    if (!h->dir) { free(h); RET(CELL_FS_ENOENT); return; }
    snprintf(h->path, sizeof h->path, "%s", hp);
    h->added = fs_added_tracks(g);
    int fd = fs_alloc(h);
    if (fd < 0) { fs_dir_close(h->dir); if (h->added) fs_dir_close(h->added); free(h); RET(CELL_FS_EMFILE); return; }
    st_u32(ARG32(1), (uint32_t)fd);
    RET(0);
}
static void cell_fs_readdir(ctx_t *c) {   /* (fd, CellFsDirent *, u64 *nread) */
    fsh_t *h = fs_get(ARG32(0));
    if (!h || !h->dir) { RET(CELL_FS_EBADF); return; }
    int have = fs_dir_next(h->dir, &h->ent);   /* the first call returns the first entry (".") */
    while (!have && h->added && fs_dir_next(h->added, &h->ent)) have = !h->ent.is_dir && fs_added_track(h->ent.name);
    if (!have) { if (ARG32(2)) st_u64(ARG32(2), 0); RET(0); return; }
    uint32_t d = ARG32(1);
    size_t n = strlen(h->ent.name);
    if (n > 255) n = 255;   /* CellFsDirent.d_name[256]: Windows names never get here */
    st_u8(d, h->ent.is_dir ? 1 : 2);
    st_u8(d + 1, (uint8_t)n);
    memcpy(gp(d + 2), h->ent.name, n); st_u8(d + 2 + (uint32_t)n, 0);
    if (ARG32(2)) st_u64(ARG32(2), 258);
    RET(0);
}
/* lv2 fs syscalls (801..818) used directly by the game's libc. Destructive ones only act under hdd0/hdd1. */
static int fs_writable(const char *host) {
    char a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
    snprintf(a, sizeof a, "%s" PSEP "hdd0" PSEP, mnr_root); snprintf(b, sizeof b, "%s" PSEP "hdd1" PSEP, mnr_root);
    for (char *q = a; *q; q++) if (*q == '/') *q = PLAT_SEP;   /* MNR_ROOT may use forward slashes */
    for (char *q = b; *q; q++) if (*q == '/') *q = PLAT_SEP;
    return !plat_strnicmp(host, a, strlen(a)) || !plat_strnicmp(host, b, strlen(b));
}
static void ksys_fs_path_op(ctx_t *c, int op) {   /* 811 mkdir, 813 rmdir, 814 unlink, 816 access */
    char hp[PLAT_PATH_MAX];
    if (!fs_host_path((const char *)gp(ARG32(0)), hp, sizeof hp)) { RET(CELL_FS_ENOENT); return; }
    int exists = plat_stat(hp, NULL);
    switch (op) {
    case 811: if (!fs_writable(hp)) { RET(CELL_FS_ENOENT); return; } fs_mkdirs(hp); RET(fsx_mkdir(hp) == PLAT_MKDIR_OK ? 0 : CELL_FS_EEXIST); return;
    case 813: RET(fs_writable(hp) && fsx_rmdir(hp) ? 0 : CELL_FS_ENOENT); return;
    case 814: RET(exists && fs_writable(hp) && fsx_remove(hp) ? 0 : CELL_FS_ENOENT); return;
    case 816: RET(exists ? 0 : CELL_FS_ENOENT); return;
    }
}
static void ksys_fs_rename(ctx_t *c) {   /* 812 (from, to) */
    char a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
    if (!fs_host_path((const char *)gp(ARG32(0)), a, sizeof a) || !fs_host_path((const char *)gp(ARG32(1)), b, sizeof b)
        || !fs_writable(a) || !fs_writable(b)) { RET(CELL_FS_ENOENT); return; }
    RET(fsx_rename(a, b) ? 0 : CELL_FS_ENOENT);
}

static void cell_fs_mkdir(ctx_t *c) {
    char hp[PLAT_PATH_MAX];
    if (!fs_host_path((const char *)gp(ARG32(0)), hp, sizeof hp)) { RET(CELL_FS_ENOENT); return; }
    fs_mkdirs(hp);
    int mk = fsx_mkdir(hp);
    RET(mk == PLAT_MKDIR_FAIL ? CELL_FS_ENOENT : mk == PLAT_MKDIR_EXISTS ? CELL_FS_EEXIST : 0);
}

static const struct { const char *name; hle_fn fn; } hle_table[] = {
    {"cellSysutil::cellVideoOutGetState", video_out_get_state},
    {"cellSysutil::cellVideoOutGetResolution", video_out_get_resolution},
    {"cellSysutil::cellVideoOutGetNumberOfDevice", video_out_one},
    {"cellSysutil::cellVideoOutGetResolutionAvailability", video_out_one},
    {"cellSysutil::cellVideoOutConfigure", hle_ok},
    {"cellGcmSys::_cellGcmInitBody", gcm_init_body},
    {"cellGcmSys::cellGcmGetConfiguration", gcm_get_configuration},
    {"cellGcmSys::cellGcmMapMainMemory", gcm_map_main_memory},
    {"cellGcmSys::cellGcmMapEaIoAddress", gcm_map_ea_io},
    {"cellGcmSys::cellGcmUnmapEaIoAddress", hle_ok},
    {"cellGcmSys::cellGcmAddressToOffset", gcm_address_to_offset},
    {"cellGcmSys::cellGcmGetControlRegister", gcm_get_control_register},
    {"cellGcmSys::cellGcmGetLabelAddress", gcm_get_label_address},
    {"cellGcmSys::cellGcmGetReportDataAddressLocation", gcm_get_report_address},
    {"cellGcmSys::cellGcmGetTiledPitchSize", gcm_get_tiled_pitch},
    {"cellGcmSys::cellGcmSetDisplayBuffer", gcm_set_display_buffer},
    {"cellGcmSys::cellGcmUnbindTile", hle_ok},
    {"cellGcmSys::cellGcmUnbindZcull", hle_ok},
    {"cellGcmSys::_cellGcmSetFlipCommand", gcm_set_flip_command},
    {"cellGcmSys::cellGcmSetTileInfo", hle_ok},
    {"cellGcmSys::cellGcmBindTile", hle_ok},
    {"cellGcmSys::cellGcmSetFlipMode", gcm_set_flip_mode},
    {"cellGcmSys::cellGcmSetUserHandler", hle_ok},
    {"cellGcmSys::cellGcmSetFlipHandler", gcm_set_flip_handler},
    {"cellGcmSys::cellGcmSetVBlankHandler", gcm_set_vblank_handler},
    {"cellSpurs::_cellSpursLFQueueInitialize", spurs_lfq_init},
    {"cellSpurs::_cellSpursLFQueuePushBody", spurs_lfq_push},
    {"cellSpurs::_cellSpursLFQueuePopBody", spurs_lfq_pop},
    {"cellSpurs::cellSpursLFQueueAttachLv2EventQueue", hle_ok},
    {"cellSpurs::cellSpursAttachLv2EventQueue", spurs_attach_queue},
    {"cellSpurs::_cellSpursJobChainAttributeInitialize", spurs_jc_attr_init},
    {"cellSpurs::cellSpursCreateJobChainWithAttribute", spurs_jc_create},
    {"cellSpurs::cellSpursJobGuardInitialize", spurs_jc_guard_init},
    {"cellSpurs::cellSpursJobGuardNotify", spurs_jc_guard_notify},
    {"cellSpurs::cellSpursJobGuardReset", spurs_jc_guard_reset},
    {"cellSpurs::cellSpursRunJobChain", spurs_jc_run},
    {"cellSpurs::cellSpursDetachLv2EventQueue", spurs_detach_queue},
    {"cellSysutil::cellAudioOutGetState", audio_out_get_state},
    {"cellSysutil::cellAudioOutConfigure", hle_ok},
    {"cellPngEnc::cellPngEncQueryAttr", enc_query_attr},
    {"cellPngEnc::cellPngEncOpenEx", enc_open},
    {"cellPngEnc::cellPngEncOpen", enc_open},
    {"cellPngEnc::cellPngEncWaitForInput", enc_wait_input},
    {"cellPngEnc::cellPngEncEncodePicture", pngenc_encode},
    {"cellPngEnc::cellPngEncWaitForOutput", enc_wait_output},
    {"cellPngEnc::cellPngEncGetStreamInfo", pngenc_stream_info},
    {"cellPngEnc::cellPngEncClose", enc_close},
    {"cellJpgEnc::cellJpgEncQueryAttr", enc_query_attr},
    {"cellJpgEnc::cellJpgEncOpen", enc_open},
    {"cellJpgEnc::cellJpgEncOpenEx", enc_open},
    {"cellJpgEnc::cellJpgEncWaitForInput", enc_wait_input},
    {"cellJpgEnc::cellJpgEncEncodePicture2", jpgenc_encode},
    {"cellJpgEnc::cellJpgEncWaitForOutput", enc_wait_output},
    {"cellJpgEnc::cellJpgEncGetStreamInfo", jpgenc_stream_info},
    {"cellJpgEnc::cellJpgEncClose", enc_close},
    {"cellPhotoUtility::cellPhotoExportInitialize2", photo_export_init},
    {"cellPhotoUtility::cellPhotoExportFromFile", photo_export_from_file},
    {"cellPhotoUtility::cellPhotoExportFinalize", photo_export_finalize},
    {"cellPngDec::cellPngDecCreate", png_create},
    {"cellPngDec::cellPngDecOpen", png_open},
    {"cellPngDec::cellPngDecReadHeader", png_read_header},
    {"cellPngDec::cellPngDecSetParameter", png_set_parameter},
    {"cellPngDec::cellPngDecDecodeData", png_decode_data},
    {"cellPngDec::cellPngDecClose", png_close},
    {"cellPngDec::cellPngDecDestroy", hle_ok},
    {"cellAudio::cellAudioPortClose", hle_audio_port_close},
    {"cellSysutil::cellSysutilGetBgmPlaybackStatus2", sysutil_bgm_status},
    {"cellVoice::cellVoiceInit", hle_voice_init},
    {"cellVoice::cellVoiceInitEx", hle_voice_init},
    {"cellVoice::cellVoiceEnd", hle_voice_end},
    {"cellVoice::cellVoiceStart", hle_voice_start},
    {"cellVoice::cellVoiceStartEx", hle_voice_start},
    {"cellVoice::cellVoiceStop", hle_voice_stop},
    {"cellVoice::cellVoiceCreateNotifyEventQueue", hle_voice_create_queue},
    {"cellVoice::cellVoiceSetNotifyEventQueue", hle_voice_set_queue},
    {"cellVoice::cellVoiceRemoveNotifyEventQueue", hle_voice_remove_queue},
    {"cellVoice::cellVoiceCreatePort", hle_voice_create_port},
    {"cellVoice::cellVoiceDeletePort", hle_voice_delete_port},
    {"cellVoice::cellVoiceConnectIPortToOPort", hle_voice_connect},
    {"cellVoice::cellVoiceDisconnectIPortFromOPort", hle_voice_disconnect},
    {"cellVoice::cellVoiceGetPortInfo", hle_voice_port_info},
    {"cellVoice::cellVoiceWriteToIPort", hle_voice_write},
    {"cellVoice::cellVoiceWriteToIPortEx", hle_voice_write},
    {"cellVoice::cellVoiceWriteToIPortEx2", hle_voice_write},
    {"cellVoice::cellVoiceReadFromOPort", hle_voice_read},
    {"cellVoice::cellVoiceSetVolume", hle_voice_set_volume},
    {"cellVoice::cellVoiceGetVolume", hle_voice_get_volume},
    {"cellVoice::cellVoiceSetMuteFlag", hle_voice_set_mute},
    {"cellVoice::cellVoiceGetMuteFlag", hle_voice_get_mute},
    {"cellVoice::cellVoiceSetMuteFlagAll", hle_voice_mute_all},
    {"cellVoice::cellVoiceSetBitRate", hle_voice_set_bitrate},
    {"cellVoice::cellVoiceGetBitRate", hle_voice_get_bitrate},
    {"cellVoice::cellVoicePausePort", hle_voice_pause},
    {"cellVoice::cellVoiceResumePort", hle_voice_resume},
    {"cellVoice::cellVoicePausePortAll", hle_voice_pause_all},
    {"cellVoice::cellVoiceResumePortAll", hle_voice_resume_all},
    {"cellVoice::cellVoiceResetPort", hle_voice_reset_port},
    {"cellVoice::cellVoiceSetPortAttr", hle_voice_set_attr},
    {"cellVoice::cellVoiceGetPortAttr", hle_voice_get_attr},
    {"cellVoice::cellVoiceGetSignalState", hle_voice_signal_state},
    {"cellSysutil::cellSysutilGetBgmPlaybackStatus", sysutil_bgm_status},
    {"cellAudio::cellAudioInit", hle_audio_init},
    {"cellAudio::cellAudioPortOpen", hle_audio_port_open},
    {"cellAudio::cellAudioGetPortConfig", hle_audio_get_port_config},
    {"cellAudio::cellAudioPortStart", hle_audio_port_start},
    {"cellAudio::cellAudioPortStop", hle_audio_port_stop},
    {"cellAudio::cellAudioSetPortLevel", hle_audio_set_level},
    {"cellAudio::cellAudioQuit", hle_ok},
    {"cellSysutil::cellSysutilEnableBgmPlaybackEx", hle_ok},
    {"cellSysutil::cellSysutilDisableBgmPlayback", hle_ok},
    {"cellSpurs::_cellSpursAttributeInitialize", hle_ok},
    {"cellSpurs::cellSpursAttributeSetNamePrefix", hle_ok},
    {"cellSpurs::cellSpursAttributeEnableSpuPrintfIfAvailable", hle_ok},
    {"cellSpurs::cellSpursAttributeSetSpuThreadGroupType", hle_ok},
    {"cellSpurs::cellSpursInitializeWithAttribute", hle_ok},
    {"cellSpurs::_cellSpursTasksetAttributeInitialize", hle_ok},
    {"cellSpurs::cellSpursTasksetAttributeSetName", hle_ok},
    {"cellSpurs::cellSpursTasksetAttributeSetTasksetSize", hle_ok},
    {"cellSpurs::cellSpursCreateTasksetWithAttribute", hle_ok},
    {"sysPrxForUser::sys_ppu_thread_once", sys_ppu_thread_once},
    {"sysPrxForUser::sys_ppu_thread_exit", ppu_thread_exit},
    {"cellSysutil::cellSysutilGetSystemParamInt", sysutil_get_param_int},
    {"cellRtc::cellRtcGetCurrentTick", rtc_get_current_tick},
    {"cellRtc::cellRtcSetTick", rtc_set_tick},
    {"cellRtc::cellRtcConvertUtcToLocalTime", rtc_utc_to_local},
    {"cellRtc::cellRtcGetWin32FileTime", rtc_win32_file_time},
    {"cellGame::cellGameCreateGameData", game_create_game_data},
    {"cellGame::cellGameSetParamString", hle_ok},
    {"cellSysutil::cellMsgDialogOpen2", msg_dialog_open},
    {"cellSysutil::cellMsgDialogClose", hle_ok},
    {"cellSysutil::cellMsgDialogProgressBarReset", hle_ok},
    {"cellSysutil::cellMsgDialogProgressBarInc", hle_ok},
    {"cellSysutil::cellSaveDataUserAutoLoad", save_data_user_auto_load},
    {"cellSysutil::cellSaveDataUserAutoSave", save_data_user_auto_save},
    {"cellSysutil::cellSaveDataAutoLoad2", save_data_auto_load2},
    {"cellSysutil::cellSaveDataAutoSave2", save_data_auto_save2},
    {"sceNp::sceNpInit", hle_ok},
    {"sceNp::sceNpDrmIsAvailable", hle_ok},   /* the game's own data is always "available" */
    {"sceNp::sceNpManagerGetStatus", np_manager_get_status},
    {"sceNp::sceNpManagerRegisterCallback", np_manager_register_callback},
    {"sceNp::sceNpManagerUnregisterCallback", np_manager_unregister_callback},
    {"sceNp::sceNpManagerGetOnlineId", np_manager_get_online_id},
    {"sceNp::sceNpManagerGetAccountRegion", np_manager_get_account_region},
    {"sceNp::sceNpManagerGetChatRestrictionFlag", np_manager_get_chat_restriction},
    {"sceNp::sceNpManagerGetContentRatingFlag", np_manager_get_content_rating},
    {"sceNp::sceNpManagerGetAvatarUrl", np_manager_get_avatar_url},
    {"sceNp::sceNpManagerRequestTicket", np_manager_request_ticket},
    {"sceNp::sceNpManagerRequestTicket2", np_manager_request_ticket2},
    {"sceNp::sceNpManagerGetTicket", np_manager_get_ticket},
    {"sceNp::sceNpBasicRegisterContextSensitiveHandler", np_basic_register_cs_handler},
    {"sceNp::sceNpBasicRegisterHandler", np_basic_register_handler},
    {"sceNp::sceNpBasicUnregisterHandler", np_basic_unregister_handler},
    {"sceNp::sceNpBasicGetFriendPresenceByIndex", np_basic_friend_presence},
    {"sceNp::sceNpBasicGetEvent", np_basic_get_event},
    {"sceNp::sceNpBasicSetPresence", np_basic_set_presence},
    {"sceNp::sceNpBasicSendMessage", np_basic_send_message},
    {"sceNp::sceNpBasicSendMessageGui", np_basic_send_message_gui},
    {"sceNp::sceNpBasicAddFriend", np_basic_add_friend},
    {"sceNp::sceNpBasicRecvMessageCustom", np_basic_recv_message_custom},
    {"sceNp::sceNpBasicAbortGui", hle_ok},
    {"sceNp::sceNpUtilCmpNpId", np_util_cmp_np_id},
    {"cellNetCtl::cellNetCtlGetInfo", net_ctl_get_info},
    {"cellNetCtl::cellNetCtlAddHandler", hle_ok},
    {"sys_net::inet_aton", net_inet_aton},
    {"sceNp::sceNpLookupInit", hle_ok},
    {"sceNp::sceNpLookupTerm", hle_ok},
    {"sceNp::sceNpLookupCreateTitleCtx", np_lookup_create_title_ctx},
    {"sceNp::sceNpLookupDestroyTitleCtx", hle_ok},
    {"sceNp::sceNpLookupCreateTransactionCtx", np_lookup_create_transaction_ctx},
    {"sceNp::sceNpLookupDestroyTransactionCtx", hle_ok},
    {"sceNp::sceNpLookupNpIdAsync", np_lookup_np_id_async},
    {"sceNp::sceNpLookupPollAsync", np_lookup_poll_async},
    {"sceNp::sceNpBasicGetFriendListEntryCount", np_basic_friend_count},
    {"sceNp::sceNpBasicGetBlockListEntryCount", np_basic_count0_arg0},
    {"sceNp::sceNpBasicGetPlayersHistoryEntryCount", np_basic_count0_arg1},
    {"sceNp::sceNpBasicAddPlayersHistoryAsync", np_basic_add_players_history},
    {"sceNp::sceNpSignalingCreateCtx", np_signaling_create_ctx},
    {"sceNp::sceNpSignalingDestroyCtx", np_signaling_destroy_ctx},
    {"sceNp::sceNpSignalingGetConnectionStatus", np_signaling_get_connection_status},
    {"sceNp::sceNpSignalingTerminateConnection", np_signaling_terminate_connection},
    {"sceNpCommerce2::sceNpCommerce2Init", hle_ok},
    {"sceNpCommerce2::sceNpCommerce2Term", hle_ok},
    {"sceNpCommerce2::sceNpCommerce2CreateCtx", np_commerce2_create_ctx},
    {"cellSsl::cellSslCertificateLoader", ssl_certificate_loader},
    {"cellNetCtl::cellNetCtlNetStartDialogLoadAsync", net_ctl_netstart_load},
    {"cellNetCtl::cellNetCtlNetStartDialogUnloadAsync", net_ctl_netstart_unload},
    {"cellHttp::cellHttpInit", hle_ok},
    {"cellHttp::cellHttpInitCookie", hle_ok},
    {"cellHttp::cellHttpsInit", hle_ok},
    {"cellHttp::cellHttpEnd", hle_ok},
    {"cellHttp::cellHttpEndCookie", hle_ok},
    {"cellHttp::cellHttpsEnd", hle_ok},
    {"cellSsl::cellSslInit", hle_ok},
    {"cellSsl::cellSslEnd", hle_ok},
    {"sys_net::socket", net_socket},             /* (no sockets unless MNR_NET=1) */
    {"sys_net::socketclose", net_socketclose},
    {"sys_net::shutdown", net_shutdown},
    {"sys_net::inet_addr", net_inet_addr},
    {"sys_net::inet_ntoa", net_inet_ntoa},
    {"sys_net::gethostbyname", net_gethostbyname},
    {"sys_net::_sys_net_h_errno_loc", net_h_errno_loc},
    {"sys_net::bind", net_bind},
    {"sys_net::listen", net_listen},
    {"sys_net::accept", net_accept},
    {"sys_net::connect", net_connect},
    {"sys_net::getpeername", net_getpeername},
    {"sys_net::send", net_send},
    {"sys_net::sendto", net_sendto},
    {"sys_net::recv", net_recv},
    {"sys_net::recvfrom", net_recvfrom},
    {"sys_net::socketpoll", net_socketpoll},
    {"sys_net::socketselect", net_socketselect},
    {"cellSpurs::cellSpursShutdownTaskset", hle_ok},   /* tasksets are nominal here (tasks run on the caller) */
    {"cellSpurs::cellSpursJoinTaskset", hle_ok},
    {"cellSpurs::cellSpursFinalize", hle_ok},
    {"sceNp::sceNpBasicSetPresenceDetails", np_basic_set_presence_details},
    {"sceNp::sceNpManagerGetNpId", np_manager_get_np_id},
    {"sys_net::setsockopt", net_setsockopt},
    {"sys_net::_sys_net_errno_loc", net_errno_loc},
    {"cellGame::cellGameBootCheck", cell_game_boot_check},
    {"cellGame::cellGameDataCheck", cell_game_data_check},
    {"cellGame::cellGameContentPermit", cell_game_content_permit},
    {"cellGame::cellGameGetSizeKB", game_get_size_kb},
    {"cellGame::cellGameGetParamInt", cell_game_get_param_int},
    {"cellGame::cellGameGetParamString", cell_game_get_param_string},
    {"cellUserInfo::cellUserInfoGetList", cell_user_info_get_list},
    {"cellUserInfo::cellUserInfoGetStat", cell_user_info_get_stat},
    {"sceNpTrophy::sceNpTrophyInit", hle_ok},
    {"sceNpTrophy::sceNpTrophyCreateContext", np_trophy_create},
    {"sceNpTrophy::sceNpTrophyCreateHandle", np_trophy_create},
    {"sceNpTrophy::sceNpTrophyRegisterContext", hle_ok},
    {"sceNpTrophy::sceNpTrophyGetRequiredDiskSpace", np_trophy_space},
    {"sceNpTrophy::sceNpTrophyUnlockTrophy", np_trophy_unlock},
    {"cellGcmSys::cellGcmBindZcull", hle_ok},
    {"sysPrxForUser::_sys_spu_printf_initialize", hle_ok},
    {"sysPrxForUser::_sys_spu_printf_finalize", hle_ok},
    {"sysPrxForUser::_sys_spu_printf_attach_group", hle_ok},
    {"sysPrxForUser::_sys_spu_printf_detach_group", hle_ok},
    {"cellSysmodule::cellSysmoduleLoadModule", hle_ok},
    {"cellSysmodule::cellSysmoduleUnloadModule", hle_ok},
    {"cellSysmodule::cellSysmoduleIsLoaded", hle_ok},
    {"cellSysutil::cellSysCacheMount", sys_cache_mount},
    {"sys_net::sys_net_initialize_network_ex", hle_ok},
    {"cellNetCtl::cellNetCtlInit", hle_ok},
    {"cellNetCtl::cellNetCtlGetState", net_ctl_get_state},
    {"sys_io::cellPadInit", hle_ok},
    {"sys_io::cellPadSetPortSetting", hle_ok},
    {"sys_io::cellPadGetInfo2", pad_get_info2},
    {"sys_io::cellPadGetData", pad_get_data},
    {"sys_io::cellPadSetActDirect", pad_set_act_direct},
    {"sys_io::cellPadClearBuf", hle_ok},
    {"sys_fs::cellFsOpen", cell_fs_open},
    {"sys_fs::cellFsRead", cell_fs_read},
    {"sys_fs::cellFsWrite", cell_fs_write},
    {"sys_fs::cellFsClose", cell_fs_close},
    {"sys_fs::cellFsLseek", cell_fs_lseek},
    {"sys_fs::cellFsStat", cell_fs_stat},
    {"sys_fs::cellFsFstat", cell_fs_fstat},
    {"sys_fs::cellFsOpendir", cell_fs_opendir},
    {"sys_fs::cellFsReaddir", cell_fs_readdir},
    {"sys_fs::cellFsClosedir", cell_fs_close},
    {"sys_fs::cellFsMkdir", cell_fs_mkdir},
    {"sys_fs::cellFsUtime", hle_ok},
    {"sys_fs::cellFsAioInit", hle_ok},
    {"sys_fs::cellFsAioFinish", hle_ok},
    {"sysPrxForUser::sys_initialize_tls", sys_initialize_tls},
    {"sysPrxForUser::sys_prx_register_library", hle_ok},
    {"sysPrxForUser::_sys_process_atexitspawn", hle_ok},
    {"sysPrxForUser::_sys_process_at_Exitspawn", hle_ok},
    {"sysPrxForUser::sys_time_get_system_time", sys_time_get_system_time},
    {"sysPrxForUser::sys_ppu_thread_get_id", sys_ppu_thread_get_id_r},
    {"sysPrxForUser::sys_ppu_thread_create", sys_ppu_thread_create},
    {"sysPrxForUser::sys_lwmutex_create", sys_lwmutex_create},
    {"sysPrxForUser::sys_lwmutex_destroy", sys_lw_destroy},
    {"sysPrxForUser::sys_lwmutex_lock", sys_lwmutex_lock},
    {"sysPrxForUser::sys_lwmutex_unlock", sys_lwmutex_unlock},
    {"sysPrxForUser::sys_lwmutex_trylock", sys_lwmutex_trylock},
    {"sysPrxForUser::sys_lwcond_create", sys_lwcond_create},
    {"sysPrxForUser::sys_lwcond_destroy", sys_lw_destroy},
    {"sysPrxForUser::sys_lwcond_wait", sys_lwcond_wait},
    {"sysPrxForUser::sys_lwcond_signal", sys_lwcond_signal},
    {"sysPrxForUser::sys_lwcond_signal_all", sys_lwcond_signal_all},
    {"cellSysutil::cellSysutilRegisterCallback", cell_sysutil_register_callback},
    {"cellSysutil::cellSysutilUnregisterCallback", hle_ok},
    {"cellSysutil::cellSysutilCheckCallback", cell_sysutil_check_callback},
    {"cellSysutil::cellOskDialogLoadAsync", osk_load_async},
    {"cellSysutil::cellOskDialogUnloadAsync", osk_unload_async},
    {"cellSysutil::cellOskDialogAbort", osk_abort},
    {"cellSysutil::cellOskDialogSetLayoutMode", hle_ok},
    {"cellSysutil::cellOskDialogSetKeyLayoutOption", hle_ok},
    {"cellSysutil::cellOskDialogSetInitialKeyLayout", hle_ok},
    {"cellSysutil::cellOskDialogSetDeviceMask", hle_ok},
    {"cellSysutil::cellOskDialogAddSupportLanguage", hle_ok},
    {"cellOskExtUtility::cellOskDialogExtRegisterConfirmWordFilterCallback", hle_ok},
    {"cellSync::cellSyncMutexInitialize", cell_sync_mutex_init},
    {"cellSync::cellSyncMutexTryLock", cell_sync_mutex_trylock},
    {"cellSync::cellSyncMutexUnlock", cell_sync_mutex_unlock},
};

static void hle_call_inner(ctx_t *c, const char *name, uint32_t stub);
void hle_call(ctx_t *c, const char *name, uint32_t stub) {   /* MNR_HLE_TRACE=a,b: log calls whose names contain a or b */
    static const char *trace = (const char *)1;
    if (trace == (const char *)1) trace = getenv("MNR_HLE_TRACE");
    int hit = 0;
    if (trace) { char t[256]; snprintf(t, sizeof t, "%s", trace); char *ctx_s = NULL;
        for (char *k = plat_strtok_r(t, ",", &ctx_s); k; k = plat_strtok_r(NULL, ",", &ctx_s)) if (strstr(name, k)) { hit = 1; break; } }
    if (!hit) {
        if (tl_state == 1) { uint32_t lr = (uint32_t)c->lr, a0 = (uint32_t)c->r[3]; int64_t a = plat_ticks(), b; hle_call_inner(c, name, stub); b = plat_ticks(); tl_rec(name, a, b, lr, a0); return; }
        hle_call_inner(c, name, stub); return; }
    uint64_t a0 = ARG(0), a1 = ARG(1), a2 = ARG(2), a3 = ARG(3), lr = c->lr;
    hle_call_inner(c, name, stub);
    printf("[hle] %s(%llx, %llx, %llx, %llx) = 0x%llx (lr 0x%llx)\n", name, (unsigned long long)a0, (unsigned long long)a1,
           (unsigned long long)a2, (unsigned long long)a3, (unsigned long long)c->r[3], (unsigned long long)lr);
}
static void hle_call_inner(ctx_t *c, const char *name, uint32_t stub) {
    /* cache by stub address: each stub always names the same import (no strcmp scan per call) */
    static struct { uint32_t stub; void (*fn)(ctx_t *); } cache[4096];
    unsigned h = (stub >> 2) & 4095;
    treg_t *tr = my_treg;
    if (tr) { tr->hle_lr = (uint32_t)c->lr; tr->hle = name; }
    if (cache[h].stub == stub && cache[h].fn) { cache[h].fn(c); if (tr) tr->hle = NULL; return; }
    for (unsigned i = 0; i < sizeof hle_table / sizeof hle_table[0]; i++)
        if (!strcmp(name, hle_table[i].name)) { cache[h].fn = hle_table[i].fn; cache[h].stub = stub; hle_table[i].fn(c); if (tr) tr->hle = NULL; return; }
    fprintf(stderr, "HLE not implemented: %s (stub 0x%08x, lr 0x%08llx, args %llx %llx %llx %llx)\n", name, stub,
            (unsigned long long)c->lr, (unsigned long long)ARG(0), (unsigned long long)ARG(1),
            (unsigned long long)ARG(2), (unsigned long long)ARG(3));
    if (!hle_lenient) exit(5);
    RET(0);
}

static int syscall_log;
static void hle_syscall_inner(ctx_t *c);
void hle_syscall(ctx_t *c) {
    static char names[1024][16];
    unsigned n = (unsigned)c->r[11] & 1023;
    treg_t *tr = my_treg;
    if (tr) { if (!names[n][0]) snprintf(names[n], 16, "syscall %u", n); tr->hle_lr = (uint32_t)c->lr; tr->hle = names[n]; }
    if (tl_state == 1) { if (!names[n][0]) snprintf(names[n], 16, "syscall %u", n);
        uint32_t lr = (uint32_t)c->lr, a0 = (uint32_t)c->r[3]; int64_t a = plat_ticks(), b; hle_syscall_inner(c); b = plat_ticks();
        tl_rec(names[n], a, b, lr, a0); if (tr) tr->hle = NULL; return; }
    hle_syscall_inner(c);
    if (tr) tr->hle = NULL;
}
static void hle_syscall_inner(ctx_t *c) {
    uint64_t n = c->r[11];
    if (syscall_log && n != 141 && n != 130)   /* skip the noisiest (sleep, event receive) */
        printf("[sc] %llu(%llx, %llx, %llx, %llx) lr 0x%08llx thread 0x%llx\n", (unsigned long long)n,
               (unsigned long long)ARG(0), (unsigned long long)ARG(1), (unsigned long long)ARG(2),
               (unsigned long long)ARG(3), (unsigned long long)c->lr, (unsigned long long)c->thread_id);
    switch (n) {
    case 402: if (ARG32(3)) st_u32(ARG32(3), 0); RET(0); return;   /* sys_tty_read: no console input */
    case 403: {  /* sys_tty_write(ch, buf, len, *written) */
        uint32_t len = ARG32(2);
        fwrite(gp(ARG32(1)), 1, len, stdout);
        if (ARG32(3)) st_u32(ARG32(3), len);
        RET(0);
        return;
    }
    case 348: {  /* sys_memory_allocate(size, flags, *alloc_addr) */
        uint32_t align = (ARG(1) & 0x400) ? 0x100000 : 0x10000;   /* 1M vs 64K pages */
        uint32_t a = user_alloc(ARG32(0), align);
        printf("[mem] sys_memory_allocate(0x%x, flags 0x%llx) -> 0x%08x (lr 0x%08llx)\n", ARG32(0),
               (unsigned long long)ARG(1), a, (unsigned long long)c->lr);
        if (!a) { RET(0x80010004); return; }   /* CELL_ENOMEM */
        st_u32(ARG32(2), a);
        RET(0);
        return;
    }
    case 349: {  /* sys_memory_free(addr) */
        int ok = user_free(ARG32(0));
        printf("[mem] sys_memory_free(0x%08x)%s\n", ARG32(0), ok ? "" : ": not an allocated block");
        RET(ok ? 0 : 0x80010002);   /* CELL_EINVAL */
        return;
    }
    case 352: {  /* sys_memory_get_user_memory_size(*mem_info {total, available}) */
        /* Report a retail console's 213 MB. The game sizes its Main Pool from 'available' and
         * takes a devkit branch (subtracting 196 MB) above ~195 MB, which starved the pool. */
        const uint32_t total = 0x0D500000;
        uint32_t used = user_top - USER_LO;
        st_u32(ARG32(0), total);
        st_u32(ARG32(0) + 4, used < total ? total - used : 0);
        RET(0);
        return;
    }
    case 1: RET(0x01000500 >> 8); return;   /* sys_process_getpid */
    case 12: {  /* sys_process_get_number_of_object(object, u32 *count) */
        /* lv2 object types are 1..0x13; anything else is CELL_EINVAL. The count must be written:
         * returning success without it left the game reading stack garbage. Our kobj table is
         * untyped, so valid types report none. */
        uint32_t obj = ARG32(0);
        if (obj < 1 || obj > 0x13) { RET(CELL_EINVAL); return; }
        if (ARG32(1)) st_u32(ARG32(1), 0);
        RET(0);
        return;
    }
    case 100: ksys_mutex_create(c); return;       /* sys_mutex_create(*id, attr) */
    case 101: RET(0); return;                      /* sys_mutex_destroy */
    case 102: ksys_mutex_lock(c); return;          /* sys_mutex_lock(id, timeout) */
    case 103: ksys_mutex_trylock(c); return;
    case 104: ksys_mutex_unlock(c); return;
    case 105: ksys_cond_create(c); return;        /* sys_cond_create(*id, mutex_id, attr) */
    case 106: RET(0); return;
    case 107: ksys_cond_wait(c); return;          /* sys_cond_wait(id, timeout) */
    case 108: { kcond_t *k = kobj_get(ARG32(0)); if (k) plat_cond_signal(&k->cv); RET(0); return; }
    case 109: { kcond_t *k = kobj_get(ARG32(0)); if (k) plat_cond_broadcast(&k->cv); RET(0); return; }
    case 110: { kcond_t *k = kobj_get(ARG32(0)); if (k) plat_cond_broadcast(&k->cv); RET(0); return; }  /* sys_cond_signal_to(id, thread): waking all is safe, waiters recheck */
    case 90: ksys_sema_create(c); return;         /* sys_semaphore_create(*id, attr, initial, max) */
    case 91: RET(0); return;
    case 92: ksys_sema_wait(c); return;           /* sys_semaphore_wait(id, timeout) */
    case 93: { ksema_t *s = kobj_get(ARG32(0)); RET(s && plat_sema_wait(s->h, 0) ? 0 : CELL_EBUSY); return; }
    case 94: { ksema_t *s = kobj_get(ARG32(0)); if (s) plat_sema_post(s->h, ARG32(1)); RET(0); return; }
    case 41: ppu_thread_exit(c); return;          /* sys_ppu_thread_exit(value) */
    case 43: plat_yield(); RET(0); return;    /* sys_ppu_thread_yield */
    case 82: ksys_eflag_create(c); return;        /* sys_event_flag_create(*id, attr, init) */
    case 83: RET(0); return;                       /* sys_event_flag_destroy */
    case 85: ksys_eflag_wait(c, 0); return;       /* sys_event_flag_wait(id, pat, mode, *result, timeout) */
    case 86: ksys_eflag_wait(c, 1); return;       /* sys_event_flag_trywait */
    case 87: ksys_eflag_set(c); return;           /* sys_event_flag_set(id, pat) */
    case 118: ksys_eflag_clear(c); return;        /* sys_event_flag_clear(id, pat) */
    case 169: RET(0); return;                      /* sys_spu_initialize */
    case 128: ksys_queue_create(c); return;       /* sys_event_queue_create(*id, attr, key, size) */
    case 129: RET(0); return;                      /* sys_event_queue_destroy */
    case 130: ksys_queue_receive(c, 0); return;   /* sys_event_queue_receive(id, *ev, timeout) */
    case 131: ksys_queue_receive(c, 1); return;   /* sys_event_queue_tryreceive */
    case 134: ksys_port_create(c); return;        /* sys_event_port_create(*id, type, name) */
    case 135: RET(0); return;                      /* sys_event_port_destroy */
    case 136: ksys_port_connect(c); return;       /* sys_event_port_connect_local(port, queue) */
    case 137: RET(0); return;                      /* sys_event_port_disconnect */
    case 138: ksys_port_send(c); return;          /* sys_event_port_send(port, d1, d2, d3) */
    case 44: {                                     /* sys_ppu_thread_join(id, *value) */
        pthr_t *t = kobj_get(ARG32(0));
        if (!t) { RET(CELL_ESRCH); return; }
        plat_thread_wait(t->h, PLAT_INFINITE);
        if (ARG32(1)) st_u64(ARG32(1), t->exit_value);
        RET(0);
        return;
    }
    case 45: case 47: case 48: RET(0); return;    /* detach / set_priority / get_priority (stubbed) */
    case 141: {                                    /* sys_timer_usleep(usec) */
        uint64_t us = ARG(0);
        {   /* MNR_USLEEP_LOG=1 (debug): the GCM labels polled with usleep(300) (r31 holds the label's address), per 5 s */
            static int on = -1; if (on < 0) on = getenv("MNR_USLEEP_LOG") != NULL;
            if (on && us == 300) {
                static long cnt[256]; static uint64_t t0; uint32_t a = (uint32_t)c->r[31];
                if (a >= GCM_LABELS && a < GCM_LABELS + 0x1000) cnt[(a - GCM_LABELS) / 16]++;
                uint64_t t = plat_tick_ms64(); if (!t0) t0 = t;
                if (t - t0 >= 5000) { t0 = t; printf("[usleep] label polls (5 s):"); for (int i = 0; i < 256; i++) if (cnt[i]) printf(" %d(0x%x)=%ld", i, i * 16, cnt[i]); printf(" flips %ld\n", (long)gcm_flips); memset(cnt, 0, sizeof cnt); }
            }
        }
        if (us >= 1000) plat_sleep_ms((uint32_t)(us / 1000));
        else if (us == 300 && (uint32_t)c->r[31] >= GCM_LABELS && (uint32_t)c->r[31] < GCM_LABELS + 0x1000 && !(c->r[31] & 3) && ld_u32((uint32_t)c->r[31]) == 0) {
            /* the render thread's fence wait (FUN_007cad24: while (label == 0) usleep(300), r31 = the label): sleep on the
             * label itself, woken the moment the command processor writes it (gcm_method wakes every released label) */
            plat_wait32(gp((uint32_t)c->r[31]), 0, 1);
        } else if (us == 30 && (uint32_t)c->r[30] == GCM_CONTROL) {
            /* libgcm's cellGcmFinish (0x8272BC: while (control->ref != r31) usleep(30)): sleep on ref itself. The game does up to
             * eight of these in a row now and then, at 0.5 ms a sleep */
            uint32_t raw; memcpy(&raw, gp(GCM_CONTROL + 8), 4);
            if (__builtin_bswap32(raw) != (uint32_t)c->r[31]) plat_wait32(gp(GCM_CONTROL + 8), raw, 1);
        } else {   /* a real short sleep: the game polls labels with usleep(300), and yielding made that loop spin a whole core */
            plat_sleep_us((uint32_t)(us ? us : 1));
        }
        RET(0);
        return;
    }
    case 142: plat_sleep_ms((uint32_t)(ARG(0) * 1000)); RET(0); return;   /* sys_timer_sleep(sec) */
    case 145: {                        /* sys_time_get_current_time(*sec, *nsec) */
        uint64_t t100 = plat_filetime_now() - PLAT_FILETIME_UNIX_EPOCH;
        st_u64(ARG32(0), t100 / 10000000ULL);
        st_u64(ARG32(1), (t100 % 10000000ULL) * 100);
        RET(0);
        return;
    }
    case 144:                          /* sys_time_get_timezone(*timezone minutes, *summertime) */
        if (ARG32(0)) st_u32(ARG32(0), 0);
        if (ARG32(1)) st_u32(ARG32(1), 0);
        RET(0);
        return;
    case 872: {                        /* sys_ss_get_open_psid(CellSsOpenPSID *{u64 high, low}): one per account. The game
                                          * hashes it into its online player ids, so a shared one made every PC the same player */
        const char *id = getenv("MNR_NP_ID");
        uint64_t h = 14695981039346656037ull, l = 0x9e3779b97f4a7c15ull;
        for (const char *t = id && *id ? id : "mnr"; *t; t++) { h = (h ^ (uint8_t)*t) * 1099511628211ull; l = (l ^ (uint8_t)*t) * 0x100000001b3ull + 0x632be59bd9b4e019ull; }
        st_u64(ARG32(0), h); st_u64(ARG32(0) + 8, l);
        printf("[ss] open psid %016llx%016llx\n", (unsigned long long)h, (unsigned long long)l);
        RET(0); return;
    }
    case 147: RET(79800000); return;   /* sys_time_get_timebase_frequency */
    case 808: { ctx_t tmp = *c; tmp.r[3] = ARG(0); tmp.r[4] = ARG(1); cell_fs_stat(&tmp); c->r[3] = tmp.r[3]; return; }  /* sys_fs_stat */
    /* the other lv2 fs syscalls take the same arguments as their cellFs wrappers */
    case 801: cell_fs_open(c); return;       /* sys_fs_open(path, flags, *fd, mode, arg, size) */
    case 802: cell_fs_read(c); return;       /* sys_fs_read(fd, buf, n, *nread) */
    case 803: cell_fs_write(c); return;      /* sys_fs_write(fd, buf, n, *nwrite) */
    case 804: cell_fs_close(c); return;      /* sys_fs_close(fd) */
    case 805: cell_fs_opendir(c); return;    /* sys_fs_opendir(path, *fd) */
    case 806: cell_fs_readdir(c); return;    /* sys_fs_readdir(fd, *dirent, *nread) */
    case 807: cell_fs_close(c); return;      /* sys_fs_closedir(fd) */
    case 809: cell_fs_fstat(c); return;      /* sys_fs_fstat(fd, *stat) */
    case 818: cell_fs_lseek(c); return;      /* sys_fs_lseek(fd, offset, whence, *pos) */
    case 811: case 813: case 814: case 816: ksys_fs_path_op(c, (int)n); return;
    case 812: ksys_fs_rename(c); return;
    case 49: {                         /* sys_ppu_thread_get_stack_information(*info {u32 addr, u32 size}) */
        uint32_t top = (uint32_t)(c->r[1] + 0xFFFF) & ~0xFFFFu;
        st_u32(ARG32(0), top - 0x10000); st_u32(ARG32(0) + 4, 0x10000);
        RET(0);
        return;
    }
    }
    fprintf(stderr, "syscall %llu not implemented (lr 0x%08llx, args %llx %llx %llx %llx)", (unsigned long long)n,
            (unsigned long long)c->lr, (unsigned long long)ARG(0), (unsigned long long)ARG(1),
            (unsigned long long)ARG(2), (unsigned long long)ARG(3));
    for (int i = 0; i < 2; i++) {   /* show string arguments, if any, to help identify the call */
        uint32_t a = ARG32(i);
        if (a >= 0x10000 && a < COMMIT && gp(a)[0] >= 0x20 && gp(a)[0] < 0x7f) fprintf(stderr, " arg%d=\"%.80s\"", i, (const char *)gp(a));
    }
    fprintf(stderr, "\n");
    if (!hle_lenient) exit(6);
    RET(0);
}

_Noreturn void unimpl(ctx_t *c, uint32_t addr, uint32_t insn) {
    fprintf(stderr, "untranslated instruction %08x at 0x%08x\n", insn, addr);
    exit(7);
}
void trap_always(ctx_t *c, uint32_t addr) {
    fprintf(stderr, "trap at 0x%08x\n", addr);
    exit(8);
}
uint64_t host_timebase(void) {
    return (uint64_t)((double)plat_ticks() / (double)plat_ticks_freq() * 79800000.0);
}

/* ------------------------------------------------------------------ loading */

static void load_elf(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); exit(1); }
    fseek(fp, 0, SEEK_END); long size = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint8_t *d = malloc(size);
    if (fread(d, 1, size, fp) != (size_t)size) { perror("read"); exit(1); }
    fclose(fp);
#define BE64(p) __builtin_bswap64(*(uint64_t *)(p))
#define BE32(p) __builtin_bswap32(*(uint32_t *)(p))
#define BE16(p) __builtin_bswap16(*(uint16_t *)(p))
    uint64_t phoff = BE64(d + 0x20);
    unsigned phnum = BE16(d + 0x38);
    for (unsigned i = 0; i < phnum; i++) {
        uint8_t *ph = d + phoff + i * 56;
        uint64_t off = BE64(ph + 8), va = BE64(ph + 16), fsz = BE64(ph + 32), msz = BE64(ph + 40);
        if (BE32(ph) == 7) { tls_va = (uint32_t)va; tls_filesz = (uint32_t)fsz; tls_memsz = (uint32_t)msz; continue; }
        if (BE32(ph) != 1) continue;
        if (!msz) continue;
        memcpy(gp((uint32_t)va), d + off, fsz);
        memset(gp((uint32_t)va + (uint32_t)fsz), 0, msz - fsz);
    }
    free(d);
}

/* ------------------------------------------------------------------ Lua helpers */
static uint32_t opd_alloc, opd_panic;

static uint32_t lua_open_state(ctx_t *c) {
    c->r[3] = opd_alloc; c->r[4] = 0;
    call_guest(c, LUA_NEWSTATE);
    uint32_t L = (uint32_t)c->r[3];
    if (!L) { fprintf(stderr, "lua_newstate returned NULL\n"); exit(9); }
    c->r[3] = L; c->r[4] = opd_panic; call_guest(c, LUA_ATPANIC);
    uint32_t libs[] = {LUAOPEN_BASE, LUAOPEN_STRING, LUAOPEN_TABLE};
    for (unsigned i = 0; i < 3; i++) {
        c->r[3] = L; call_guest(c, libs[i]);
        c->r[3] = L; c->r[4] = 0; call_guest(c, LUA_SETTOP);
    }
    return L;
}

static int lua_run(ctx_t *c, uint32_t L, const char *buf, size_t len, const char *name) {
    uint32_t gbuf = gstrdup(buf, len), gname = gstrdup(name, strlen(name));
    c->r[3] = L; c->r[4] = gbuf; c->r[5] = len; c->r[6] = gname;
    call_guest(c, LUAL_LOADBUFFER);
    int st = (int)(int32_t)c->r[3];
    if (st == 0) {
        c->r[3] = L; c->r[4] = 0; c->r[5] = 0; c->r[6] = 0;
        call_guest(c, LUA_PCALL);
        st = (int)(int32_t)c->r[3];
    }
    if (st != 0) {
        c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-1; c->r[5] = 0;
        call_guest(c, LUA_TOLSTRING);
        uint32_t s = (uint32_t)c->r[3];
        printf("  [%s] error %d: %s\n", name, st, s ? (char *)gp(s) : "(non-string error)");
        c->r[3] = L; c->r[4] = 0; call_guest(c, LUA_SETTOP);
    }
    return st;
}

static int lua_global_type(ctx_t *c, uint32_t L, const char *g) {
    uint32_t gname = gstrdup(g, strlen(g));
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)LUA_GLOBALSINDEX; c->r[5] = gname; call_guest(c, LUA_GETFIELD);
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-1; call_guest(c, LUA_TYPE);
    int t = (int)(int32_t)c->r[3];
    return t;
}
static double lua_global_number(ctx_t *c, uint32_t L, const char *g) {
    lua_global_type(c, L, g);
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-1; call_guest(c, LUA_TONUMBER);
    double v = c->f[1].d;
    c->r[3] = L; c->r[4] = 0; call_guest(c, LUA_SETTOP);
    return v;
}
static const char *lua_global_string(ctx_t *c, uint32_t L, const char *g, char *out, size_t cap) {
    lua_global_type(c, L, g);
    c->r[3] = L; c->r[4] = (uint64_t)(int64_t)-1; c->r[5] = 0; call_guest(c, LUA_TOLSTRING);
    uint32_t s = (uint32_t)c->r[3];
    snprintf(out, cap, "%s", s ? (char *)gp(s) : "(nil)");
    c->r[3] = L; c->r[4] = 0; call_guest(c, LUA_SETTOP);
    return out;
}

/* A crash report from Track Studio (2026-12-27, leaving after a save): something had written a 4 over the link of a free block, the
 * game gave that out as the next block, and stopped. What writes it is not known. A free block's link is 0 or in its own page:
 * any other ends the page's list there (its other free blocks, 8 KB at most, stay unused), and the log gets what was written. */
void prehook_small_block(ctx_t *c) {   /* 0x1D64E8(size class, page's last 16 bytes, size, ...) */
    uint32_t at = ARG32(1), b = ld_u32(at + 8), next;
    if (b - (at & ~0x1FFFu) >= 0x1FF0u || !(next = ld_u32(b)) || (next - (at & ~0x1FFFu) < 0x1FF0u && !(next & 15))) return;
    static int said;
    if (said++ < 8) printf("[heap] free block %08x (%u bytes, thread %08x) had been written to: %08x %08x %08x %08x, before it %08x %08x %08x %08x; its page's other free blocks are left alone\n",
        b, 16u * (ld_u16(at + 12) + 1), (uint32_t)c->thread_id, next, ld_u32(b + 4), ld_u32(b + 8), ld_u32(b + 12),
        ld_u32(b - 16), ld_u32(b - 12), ld_u32(b - 8), ld_u32(b - 4));
    st_u32(b, 0);
}
/* In a crash report: is the game's own heap damaged, and what is written there? Its small blocks (16 to 512 bytes) lie in pages
 * of 8 KB; a free one starts with the address of the next free one, and the page's last 16 bytes have the page after it in
 * the list (+4), the first free block (+8) and the size (+12). Whatever wrote to a block after it was given back shows there. */
static void crash_heap_report(void) {
    const uint32_t heap = 0xEFDCBC, lo = ld_u32(heap + 0x68), hi = ld_u32(heap + 0x6C); int bad = 0, pages = 0;
    if (lo < 0x30000000u || hi <= lo || hi > 0x40000000u || (lo & 0x1FFF)) return;
    for (uint32_t i = 0; i < 32 && bad < 6; i++) {
        uint32_t ring = heap + 0xA0 + 0x80 * i, size = 16 * (i + 1), at = ld_u32(ring + 4);
        for (int n = 0; n < 4096 && at != ring && bad < 6; n++, pages++) {
            if (at < lo || at >= hi || (at & 0x1FFF) != 0x1FF0) { fprintf(stderr, "    game heap: %u byte blocks: bad page %08x\n", size, at); bad++; break; }
            uint32_t page = at & ~0x1FFFu, b = ld_u32(at + 8), before = 0;
            for (int k = 0; b && k < 512; k++) {
                if (b < page || b >= at || (b & 15)) {
                    fprintf(stderr, "    game heap: %u byte blocks, page %08x: free block %d is %08x; before it %08x\n", size, page, k, b, before); bad++;
                    for (uint32_t a = before ? before - (before - page >= 32 ? 32 : 0) : page, e = a + size + 64; a < e && a < at; a += 16)
                        fprintf(stderr, "      %08x: %08x %08x %08x %08x\n", a, ld_u32(a), ld_u32(a + 4), ld_u32(a + 8), ld_u32(a + 12));
                    break;
                }
                before = b; b = ld_u32(b);
            }
            at = ld_u32(at + 4);
        }
    }
    fprintf(stderr, "    game heap: %d pages of small blocks looked at, %d damaged\n", pages, bad);
}
static void log_drain(void);
static int draw_fault(plat_fault_t *f);
static void crash_handler(const plat_fault_t *f) {
    log_drain();
#ifdef _WIN32
    fprintf(stderr, "\n*** host exception 0x%08x at host pc %p (addr2line -e mnr.exe 0x%llx)\n",
            (unsigned)f->code, f->pc, (unsigned long long)plat_pc_to_exe_addr(f->pc));
#else   /* f->code is the signal number; the launcher's bug report greps for the "*** host exception" prefix */
    {
        const char *sn = f->code == SIGSEGV ? "SIGSEGV" : f->code == SIGBUS ? "SIGBUS" : f->code == SIGILL ? "SIGILL" :
                         f->code == SIGFPE ? "SIGFPE" : f->code == SIGTRAP ? "SIGTRAP" : "?";
        fprintf(stderr, "\n*** host exception: signal %u (%s) at host pc %p (addr2line -e mnr 0x%llx)\n",
                (unsigned)f->code, sn, f->pc, (unsigned long long)plat_pc_to_exe_addr(f->pc));
    }
#endif
    {   /* one write: the Windows stderr is unbuffered, and a report cut off mid-line (bug report 2026-12-17) lost the rest */
        char line[256];
        snprintf(line, sizeof line, "    thread '%s' (guest thread 0x%08llx, lr %08llx, r1 %08llx, r3 %08llx)\n", my_treg ? my_treg->name : "?",
                 crash_ctx ? (unsigned long long)crash_ctx->thread_id : 0ULL, crash_ctx ? (unsigned long long)crash_ctx->lr : 0ULL,
                 crash_ctx ? (unsigned long long)crash_ctx->r[1] : 0ULL, crash_ctx ? (unsigned long long)crash_ctx->r[3] : 0ULL);
        fputs(line, stderr);
    }
    if (crash_ctx && (uint32_t)crash_ctx->lr == 0x7c9e1c)   /* 0x7C911C used a failed allocation (0xFFFFFFFF) from 0x1FBF6C */
        fputs("    (here the game uses a failed video memory allocation: it probably ran out loading this track)\n", stderr);
    fflush(stderr);
    if (f->kind == PLAT_FAULT_ACCESS) {
        uintptr_t a = (uintptr_t)f->addr;
        if (a >= (uintptr_t)guest_mem && a < (uintptr_t)guest_mem + 0x100000000ULL)
            fprintf(stderr, "    %s of guest address 0x%08llx\n", f->is_write ? "write" : "read",
                    (unsigned long long)(a - (uintptr_t)guest_mem));
        else
            fprintf(stderr, "    %s of host address %p (outside guest memory)\n", f->is_write ? "write" : "read", (void *)a);
    }
#ifndef _WIN32
    else fprintf(stderr, "    not a memory access (illegal instruction, arithmetic error or breakpoint): no fault address\n");   /* PLAT_FAULT_OTHER / _STEP */
#endif
    fprintf(stderr, "    last functions entered on this thread (oldest first, function<-caller):\n     ");
    for (unsigned i = 0; i < 32; i++) {
        uint64_t e = trace_ring[(trace_pos + i) & 31];
        fprintf(stderr, " %08x<-%08x%s", (uint32_t)(e >> 32), (uint32_t)e, (i % 6 == 5) ? "\n     " : "");
    }
    if (crash_ctx) {
        fprintf(stderr, "\n    thread 0x%08llx", (unsigned long long)crash_ctx->thread_id);
        fprintf(stderr, "\n    r1=%08llx r2=%08llx r3=%08llx r4=%08llx r5=%08llx lr=%08llx ctr=%08llx",
                (unsigned long long)crash_ctx->r[1], (unsigned long long)crash_ctx->r[2], (unsigned long long)crash_ctx->r[3],
                (unsigned long long)crash_ctx->r[4], (unsigned long long)crash_ctx->r[5],
                (unsigned long long)crash_ctx->lr, (unsigned long long)crash_ctx->ctr);
        fprintf(stderr, "\n    game call stack:");   /* back chain: the caller's frame at sp, its return address 16 above that */
        uint32_t sp = (uint32_t)crash_ctx->r[1];
        for (int n = 0; n < 24 && sp >= 0x10000 && sp < 0x40000000u && !(sp & 15); n++) {
            uint32_t up = (uint32_t)ld_u64(sp);
            if (up <= sp || up - sp > 0x100000) break;
            fprintf(stderr, " %08x", (uint32_t)ld_u64(up + 16)); sp = up;
        }
    }
    fprintf(stderr, "\n");
    crash_heap_report();
    log_drain();   /* the process ends right after this: without the wait, reports stopped mid-line */
}

/* MNR_WATCH=<hex addr>[,<hex len>]: debug write watchpoint on guest memory. The page is made read-only;
 * a write into the range logs the writing thread's recent guest functions, single-steps the store with
 * the page writable, logs the new value and protects the page again. */
static uint32_t watch_lo, watch_hi;
static __thread uint32_t watch_hit;
static int watch_handler(plat_fault_t *f) {   /* (a signal handler on Linux: see PORTING.md, Faults) */
    uint8_t *page = guest_mem + (watch_lo & ~0xFFFu);
    if (f->kind == PLAT_FAULT_ACCESS && f->is_write) {
        uintptr_t a = (uintptr_t)f->addr;
        if (a < (uintptr_t)page || a >= (uintptr_t)page + 0x1000) return PLAT_FAULT_CONTINUE_SEARCH;
        uint32_t g = (uint32_t)(a - (uintptr_t)guest_mem);
        watch_hit = g >= watch_lo && g < watch_hi ? g : 0;
        if (watch_hit) {
            printf("[watch] write to 0x%08x (old %08x); recent functions:", g, ld_u32(g & ~3u));
            for (unsigned i = 24; i < 32; i++) { uint64_t e = trace_ring[(trace_pos + i) & 31]; printf(" %08x<-%08x", (uint32_t)(e >> 32), (uint32_t)e); }
            printf("\n");
        }
        plat_mem_protect(page, 0x1000, PLAT_PROT_RW);
        plat_fault_single_step(f);   /* trap after the store */
        return PLAT_FAULT_HANDLED;
    }
    if (f->kind == PLAT_FAULT_STEP && watch_lo) {
        if (watch_hit) printf("[watch]   0x%08x now %08x\n", watch_hit, ld_u32(watch_hit & ~3u));
        watch_hit = 0;
        plat_mem_protect(page, 0x1000, PLAT_PROT_READ);
        return PLAT_FAULT_HANDLED;
    }
    return PLAT_FAULT_CONTINUE_SEARCH;
}
static void watch_init(void) {
    const char *e = getenv("MNR_WATCH");
    if (!e) return;
    { static int armed; const char *at = getenv("MNR_WATCH_AT");   /* arm at that game flip (heap pages exist by then) */
      if (at && !armed && gcm_flips < atol(at)) return;
      if (armed++) return; }
    char *end; watch_lo = (uint32_t)strtoul(e, &end, 16); watch_hi = watch_lo + (*end == ',' ? (uint32_t)strtoul(end + 1, NULL, 16) : 4);
    plat_fault_install(watch_handler);
    plat_mem_protect(guest_mem + (watch_lo & ~0xFFFu), 0x1000, PLAT_PROT_READ);
    printf("[watch] watching 0x%08x..0x%08x\n", watch_lo, watch_hi);
}

static char *read_file(const char *path, size_t *len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END); *len = ftell(fp); fseek(fp, 0, SEEK_SET);
    char *b = malloc(*len);
    if (fread(b, 1, *len, fp) != *len) { fclose(fp); free(b); return NULL; }
    fclose(fp);
    return b;
}

#ifdef _WIN32
/* The log reaches the launcher (a pipe) or a console window, and both can be slow readers: written a line at a time,
 * a detailed log (every network packet) stalled the game's network threads until the servers dropped it from online
 * ModSpot. So stdout goes into a 16 MB pipe of our own, and this thread copies it out at whatever pace the reader
 * manages; a write only waits if 16 MB are backed up. */
#include <io.h>
#include <fcntl.h>
static HANDLE log_sink, log_rd, log_tee;   /* log_tee: MNR_LOG_FILE, a copy of the output while it goes to a console */
static HANDLE log_run;                     /* logs\run_<date>_<time>.txt: a copy of every run's output (run_log_open) */
/* The game's output never waits for its reader: one thread takes it from our pipe into memory at once, another
 * writes it on. When the launcher stopped reading (a busy .NET thread pool), the pipe filled, a printf blocked, and
 * the game froze on the loading screen. Beyond 64 MB waiting, output is dropped (and counted). */
typedef struct lchunk { struct lchunk *next; DWORD n; char d[]; } lchunk_t;
static lchunk_t *lq_head, *lq_tail; static size_t lq_bytes; static long lq_dropped; static volatile long lq_busy;
static SRWLOCK lq_lock = SRWLOCK_INIT; static CONDITION_VARIABLE lq_cv = CONDITION_VARIABLE_INIT;
static DWORD log_out_type, log_err_type; static int log_async_on; static HANDLE log_pump_h, log_writer_h;
static volatile long long log_pumped, log_written;
static void log_drain(void) {   /* at exit and on a crash: the last lines must reach the reader */
    fflush(stdout); fflush(stderr);
    /* until nothing has moved for 40 ms (at most 3 s). Not by asking the pipe how much is left: the pump thread sits in a
     * ReadFile on it, and PeekNamedPipe waits for that read, so a quiet process (or a crash with no more output) hung here */
    long long seen = -1; int still = 0;
    for (int i = 0; i < 300 && log_rd && still < 4; i++) {
        if (log_pumped != seen || lq_head || lq_busy) { seen = log_pumped; still = 0; } else still++;
        Sleep(10);
    }
    Sleep(log_rd ? 20 : 0);
}
static DWORD WINAPI log_pump(void *p) {   /* pipe -> memory */
    HANDLE rd = p; static char buf[1 << 16]; DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, NULL) && n) {
        AcquireSRWLockExclusive(&lq_lock);
        if (lq_bytes + n > (64u << 20)) lq_dropped += n;
        else {
            lchunk_t *c = malloc(sizeof *c + n);
            if (c) { c->next = NULL; c->n = n; memcpy(c->d, buf, n); if (lq_tail) lq_tail->next = c; else lq_head = c; lq_tail = c; lq_bytes += n; }
        }
        ReleaseSRWLockExclusive(&lq_lock); WakeConditionVariable(&lq_cv);
        log_pumped += n;
    }
    return 0;
}
void log_state(FILE *f) {   /* for the F9 dump */
    fprintf(f, "\n===== log =====\nasync %d, stdout type %lu, stderr type %lu, pumped %lld, written %lld, queued %zu, dropped %ld, writer busy %ld\n",
            log_async_on, log_out_type, log_err_type, log_pumped, log_written, lq_bytes, lq_dropped, lq_busy);
    HANDLE th[2] = {log_pump_h, log_writer_h}; const char *nm[2] = {"pump", "writer"};
    for (int i = 0; i < 2; i++) {
        if (!th[i] || SuspendThread(th[i]) == (DWORD)-1) continue;
        CONTEXT cx; cx.ContextFlags = CONTEXT_FULL; fprintf(f, "-- log %s:", nm[i]);
        if (GetThreadContext(th[i], &cx))
            for (int d = 0; d < 16 && cx.Rip; d++) {
                HMODULE m = NULL; char mn[MAX_PATH] = "?";
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)cx.Rip, &m) && m) {
                    GetModuleFileNameA(m, mn, sizeof mn); const char *b = strrchr(mn, '\\'); if (b) memmove(mn, b + 1, strlen(b)); }
                fprintf(f, " %s+0x%llx", mn, (unsigned long long)(cx.Rip - (DWORD64)m));
                DWORD64 ib = 0; PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(cx.Rip, &ib, NULL);
                if (fe) { void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, ib, cx.Rip, fe, &cx, &hd, &est, NULL); } else { cx.Rip = *(DWORD64 *)cx.Rsp; cx.Rsp += 8; }
            }
        fprintf(f, "\n"); ResumeThread(th[i]);
    }
}
static DWORD WINAPI log_writer(void *p) {   /* memory -> the launcher's pipe / the console (may block: only this thread waits) */
    (void)p; DWORD w;
    for (;;) {
        AcquireSRWLockExclusive(&lq_lock);
        while (!lq_head) SleepConditionVariableSRW(&lq_cv, &lq_lock, INFINITE, 0);
        lchunk_t *c = lq_head; lq_head = c->next; if (!lq_head) lq_tail = NULL; lq_bytes -= c->n;
        long dropped = lq_dropped; lq_dropped = 0; lq_busy = 1;
        ReleaseSRWLockExclusive(&lq_lock);
        if (dropped) { char m[96]; int k = snprintf(m, sizeof m, "\n[log] %ld bytes of output dropped (the reader fell behind)\n", dropped); WriteFile(log_sink, m, (DWORD)k, &w, NULL); }
        WriteFile(log_sink, c->d, c->n, &w, NULL); if (log_tee) WriteFile(log_tee, c->d, c->n, &w, NULL);
        if (log_run) WriteFile(log_run, c->d, c->n, &w, NULL);
        log_written += c->n; free(c); lq_busy = 0;
    }
    return 0;
}
/* Every run's output also goes to MNR\logs\run_<date>_<time>.txt (the launcher's logs\last_run.txt is overwritten each
 * start), so several test runs can be kept and sent together; the newest 100 are kept. MNR_RUN_LOG=0 turns it off. */
static void run_log_open(void) {
    const char *off = getenv("MNR_RUN_LOG");
    if (off && *off == '0') return;
    char root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    if (getenv("MNR_ROOT")) snprintf(root, sizeof root, "%s", getenv("MNR_ROOT"));
    else { GetModuleFileNameA(NULL, root, sizeof root); for (int up = 0; up < 4; up++) { char *s = strrchr(root, '\\'); if (s) *s = 0; } }   /* as main does */
    snprintf(dir, sizeof dir, "%s\\logs", root);
    CreateDirectoryA(dir, NULL);
    {   /* keep the newest 99 + this one (names sort by date) */
        static char names[1024][40]; int n = 0; WIN32_FIND_DATAA fd; char pat[MAX_PATH]; snprintf(pat, sizeof pat, "%s\\run_*.txt", dir);
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) { do { if (n < 1024 && strlen(fd.cFileName) < 40) strcpy(names[n++], fd.cFileName); } while (FindNextFileA(h, &fd)); FindClose(h); }
        qsort(names, (size_t)n, sizeof names[0], (int (*)(const void *, const void *))strcmp);
        for (int i = 0; i < n - 99; i++) { snprintf(path, sizeof path, "%s\\%s", dir, names[i]); DeleteFileA(path); }
    }
    SYSTEMTIME t; GetLocalTime(&t);
    for (int k = 1; k < 100 && !log_run; k++) {   /* two starts in the same second get _2, _3 ... */
        if (k == 1) snprintf(path, sizeof path, "%s\\run_%04u-%02u-%02u_%02u-%02u-%02u.txt", dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        else snprintf(path, sizeof path, "%s\\run_%04u-%02u-%02u_%02u-%02u-%02u_%d.txt", dir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, k);
        log_run = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log_run == INVALID_HANDLE_VALUE) { log_run = NULL; if (GetLastError() != ERROR_FILE_EXISTS) return; }
    }
}
static void log_async_setup(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD type = out && out != INVALID_HANDLE_VALUE ? GetFileType(out) : FILE_TYPE_UNKNOWN;
    log_out_type = type;
    { HANDLE e = GetStdHandle(STD_ERROR_HANDLE); log_err_type = e && e != INVALID_HANDLE_VALUE ? GetFileType(e) : 0; }
    if (type != FILE_TYPE_PIPE && type != FILE_TYPE_CHAR) { setvbuf(stdout, NULL, _IONBF, 0); return; }   /* a file: fast as it is */
    HANDLE rd, wr, sink;
    /* our own copy of the real output: _dup2 below closes the handle stdout had */
    if (!DuplicateHandle(GetCurrentProcess(), out, GetCurrentProcess(), &sink, 0, FALSE, DUPLICATE_SAME_ACCESS)) { setvbuf(stdout, NULL, _IONBF, 0); return; }
    if (!CreatePipe(&rd, &wr, NULL, 16u << 20)) { CloseHandle(sink); setvbuf(stdout, NULL, _IONBF, 0); return; }
    out = sink;
    int fd = _open_osfhandle((intptr_t)wr, _O_WRONLY | _O_TEXT);
    if (fd < 0 || _dup2(fd, _fileno(stdout)) != 0) { setvbuf(stdout, NULL, _IONBF, 0); return; }
    log_sink = out; log_rd = rd;
    { const char *lf = getenv("MNR_LOG_FILE");
      if (lf && *lf && type == FILE_TYPE_CHAR) { log_tee = CreateFileA(lf, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (log_tee == INVALID_HANDLE_VALUE) log_tee = NULL; } }
    run_log_open();
    SetStdHandle(STD_OUTPUT_HANDLE, wr);
    {   /* stderr too (it went to the launcher on a pipe of its own, and could block the game the same way) */
        HANDLE e = GetStdHandle(STD_ERROR_HANDLE); DWORD et = e && e != INVALID_HANDLE_VALUE ? GetFileType(e) : FILE_TYPE_UNKNOWN;
        if (et == FILE_TYPE_PIPE || et == FILE_TYPE_CHAR) { fflush(stderr); if (_dup2(fd, _fileno(stderr)) == 0) SetStdHandle(STD_ERROR_HANDLE, wr); }
    }
    atexit(log_drain);
    log_pump_h = CreateThread(NULL, 1 << 16, log_pump, rd, 0, NULL);
    log_writer_h = CreateThread(NULL, 1 << 16, log_writer, NULL, 0, NULL);
    log_async_on = 1;
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);   /* flushed every second by f9_thread, and at exit */
}
#else
/* TODO(linux): a pipe()/dup2() async log like the Windows one (a later step); until then stdout is line buffered */
static void log_drain(void) { fflush(stdout); fflush(stderr); }
void log_state(FILE *f) { (void)f; }
static void log_async_setup(void) { setvbuf(stdout, NULL, _IOLBF, 0); }
#endif

#ifdef MNR_PGO_GEN   /* build.py --pgo-gen, hidden profiling runs: MNR_PGO_EXIT_AFTER=<s> writes re\mnr.profraw and exits */
static int pgo_exit_thread(void *p) {
    extern void __llvm_profile_set_filename(const char *); extern int __llvm_profile_write_file(void);
    plat_sleep_ms((uint32_t)(uintptr_t)p * 1000);
    __llvm_profile_set_filename("mnr.profraw"); int r = __llvm_profile_write_file();
    printf("[pgo] profile written (%d), exiting\n", r); fflush(stdout);
    plat_exit_now(0);
}
#endif
static int guest_main(int argc, char **argv);   /* everything the process does once its fault hooks are in (below) */
#ifndef _WIN32
/* The generated code nests calls very deeply: Windows links the exe with a 256 MB main stack (-Wl,--stack), but the main
 * thread of a Linux process is limited by RLIMIT_STACK (8 MB by default). So on Linux the guest's main PPU work runs
 * on a thread of its own (plat_thread_create: stack 0 = PLAT_STACK_DEFAULT, 256 MB, with its own alternate signal
 * stack) and the real main thread only waits for it and returns its exit code, as main used to return it. */
static int guest_argc, guest_rc;
static char **guest_argv;
static int guest_thread(void *p) {
    (void)p; guest_rc = guest_main(guest_argc, guest_argv);
#ifdef __APPLE__
    fflush(NULL); plat_exit_now(guest_rc);   /* (the main thread may be in the window loop, which never returns) */
#endif
    return 0;
}
#endif
static char cpu_msg[200];   /* plat_cpu_setup: what was done, for the [sys] lines */
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s EBOOT.elf [file.LBIN ...]\n", argv[0]); return 1; }
    log_async_setup();
    plat_cpu_setup(cpu_msg, sizeof cpu_msg);
    plat_timer_hires_begin();   /* 1 ms timer resolution: guest sleeps and timed waits are short */
    plat_fault_install(draw_fault);
    plat_crash_install(crash_handler);   /* on the main thread (Linux: it gets its alternate signal stack here) */
#ifdef _WIN32
    return guest_main(argc, argv);
#else
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 0);   /* SDL would turn Ctrl+C/SIGTERM into a quit event nothing reads headless */
    guest_argc = argc; guest_argv = argv;
    plat_thread_t *t = NULL;
    if (!plat_thread_create(&t, guest_thread, NULL, 0, 0)) { fprintf(stderr, "cannot start the guest main thread\n"); return 1; }
#ifdef __APPLE__
    {   /* macOS: windows and their events belong to the main thread, which runs the game window once rsx_present asks */
        int present_sdl_main_thread(plat_thread_t *guest);
        present_sdl_main_thread(t);
    }
#else
    plat_thread_wait(t, PLAT_INFINITE);
#endif
    plat_thread_release(t);
    return guest_rc;   /* (a guest exit() or plat_exit_now() ends the process from the guest thread before this) */
#endif
}
static int guest_main(int argc, char **argv) {
    guest_mem = plat_mem_reserve(0x100000000ULL, PLAT_MEM_WRITE_WATCH);
    if (!guest_mem || !plat_mem_commit(guest_mem, COMMIT)) {
        fprintf(stderr, "cannot reserve guest memory\n"); return 1;
    }
    load_elf(argv[1]);
    opd_alloc = host_register(host_lua_alloc, "lua_alloc");
    opd_panic = host_register(host_lua_panic, "lua_panic");

    static ctx_t ctx;
    ctx_t *c = &ctx;
    crash_ctx = c;
    {   /* which machine, for the [perf] lines */
        char cpu[128] = "?"; plat_cpu_name(cpu, sizeof cpu);
        printf("[sys] CPU %s, %d logical cores, %.0f GB RAM\n", cpu, plat_cpu_count(), plat_mem_total() / 1073741824.0);
        if (cpu_msg[0]) printf("[sys] %s\n", cpu_msg);
        char os[256]; if (plat_os_name(os, sizeof os)) printf("[sys] %s\n", os);
    }
    atexit(perf_exit);   /* after log_async_setup: atexit runs it before the log drains */
#ifndef _WIN32
    if (getenv("MNR_PROFILE")) profiler_setup();
#endif
    thread_register(c, "main");
    c->r[1] = STACK_TOP - 0x100;
    /* Thread-local storage: PowerPC64 ABI as used on the PS3, r13 = TLS block + 0x7030
     * (code reaches TLS variables at negative offsets from r13). Block = PT_TLS template. */
    uint32_t tls = gmalloc(0x8000 + tls_memsz);
    memcpy(gp(tls), gp(tls_va), tls_filesz);
    memset(gp(tls + tls_filesz), 0, tls_memsz - tls_filesz);
    c->r[13] = tls + 0x7030;
    net_setup(gmalloc);
    hle_lenient = getenv("MNR_HLE_STRICT") == NULL;   /* unimplemented imports return 0 and are logged; MNR_HLE_STRICT=1 stops at the first */
    fs_log = getenv("MNR_FS_LOG") != NULL;
    syscall_log = getenv("MNR_SYSCALL_LOG") != NULL;
    if (getenv("MNR_SPU_SAMPLE")) plat_thread_create(NULL, spu_sample_thread, (void *)(uintptr_t)atoi(getenv("MNR_SPU_SAMPLE")), 0, 0);
    if (getenv("MNR_TIMELINE")) plat_thread_create(NULL, tl_thread, (void *)(uintptr_t)atoi(getenv("MNR_TIMELINE")), 0, 0);
    if (getenv("MNR_PROFILE")) plat_thread_create(NULL, profiler_thread, (void *)(uintptr_t)atoi(getenv("MNR_PROFILE")), 0, 0);
#ifdef MNR_PGO_GEN
    if (getenv("MNR_PGO_EXIT_AFTER")) plat_thread_create(NULL, pgo_exit_thread, (void *)(uintptr_t)atoi(getenv("MNR_PGO_EXIT_AFTER")), 0, 0);
#endif
    plat_thread_create(NULL, f9_thread, NULL, 0, 0);
    if (getenv("MNR_DUMP_AFTER")) plat_thread_create(NULL, watchdog_thread, (void *)(uintptr_t)atoi(getenv("MNR_DUMP_AFTER")), 0, 0);
    {   /* file-system root: the MNR folder, three levels above recomp\out\mnr.exe */
        plat_exe_path(mnr_root, sizeof mnr_root);
        for (int up = 0; up < 4; up++) { char *s = fs_last_sep(mnr_root); if (s) *s = 0; }
        if (getenv("MNR_ROOT")) snprintf(mnr_root, sizeof mnr_root, "%s", getenv("MNR_ROOT"));
    }
    {   /* the release the launcher installed (Updater.cs), for the logs players send */
        char p[PLAT_PATH_MAX + 64], v[64] = ""; snprintf(p, sizeof p, "%s" PSEP "launcher" PSEP "data" PSEP "installed_release.txt", mnr_root);
        FILE *f = fopen(p, "r"); if (f) { if (!fgets(v, sizeof v, f)) v[0] = 0; fclose(f); }
        v[strcspn(v, "\r\n")] = 0; printf("[sys] release %s\n", v[0] ? v : "not recorded");
    }
    if (argc >= 3 && !strcmp(argv[2], "--shaders")) { int rsxc_sh_prepare(void); int rc = rsxc_sh_prepare(); exit(rc); }   /* rsx_gpu_common.c */
    composites_reset_once();
    sfo_load();

    if (argc >= 3 && !strcmp(argv[2], "--boot")) {
        /* lv2-style process start: entry OPD from the ELF header, arguments as RPCS3's loader
         * passes them (r3 argc, r4 argv, r5 envp, r7 main thread id, r8-r10 TLS template,
         * r12 malloc page size). The game calls sys_initialize_tls itself. */
        const char *path = "/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN";
        uint32_t gpath = gstrdup(path, strlen(path));
        /* lv2 passes argv/envp as arrays of 64-bit pointers; the CRT narrows them for main */
        uint32_t argvp = gmalloc(16), envp = gmalloc(8);
        st_u64(argvp, gpath); st_u64(argvp + 8, 0); st_u64(envp, 0);
        c->r[1] = STACK_TOP - 0x70;
        c->r[3] = 1; c->r[4] = argvp; c->r[5] = envp; c->r[6] = 0;
        c->r[7] = 0x01000500; c->r[8] = tls_va; c->r[9] = tls_filesz; c->r[10] = tls_memsz;
        c->r[11] = 0; c->r[12] = 0x100000;
        c->r[13] = 0;
        uint32_t entry = ld_u32(G_ENTRY_OPD);
        /* data patches: switches that select SPU jobs where the game has a PPU implementation.
         * 0xED1D95 (read by 0x2ABD00, 0x2AC318, 0x2AC36C, 0x2AE488): 1 = SPU job (completion flag at
         * object+0x2E0 set by the SPU), 0 = run the PPU path. */
        if (!getenv("MNR_SPU_2AB")) st_u8(G_SPU2AB_FLAG, 0);   /* MNR_SPU_2AB=1: keep the SPU path (test) */
        apply_patches();
        printf("booting EBOOT %s: entry 0x%08x, TOC 0x%08x\n", G_NAME, entry, ld_u32(G_ENTRY_OPD + 4));
        watch_init();
        call_guest(c, entry);
        printf("entry returned, r3 = 0x%llx\n", (unsigned long long)c->r[3]);
        return 0;
    }

    uint32_t L = lua_open_state(c);
    printf("lua_newstate -> L = 0x%08x (%llu allocator calls so far)\n", L, alloc_calls);

    /* 1. VM self-test in Lua source, compiled by the game's own parser */
    const char *test =
        "local s = 0 for i = 1, 100 do s = s + i end\n"
        "local t = {} for i = 1, 10 do t[i] = (i * 7) % 11 end table.sort(t)\n"
        "local function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end\n"
        "local parts = {} for w in string.gmatch('alpha beta gamma', '%a+') do parts[#parts+1] = string.upper(w) end\n"
        "local mt = setmetatable({}, {__index = function(_, k) return k * 2 end})\n"
        "sum100 = s\n"
        "sorted = table.concat(t, ',')\n"
        "fib20 = fib(20)\n"
        "words = table.concat(parts, '-')\n"
        "meta = mt[21]\n"
        "fmt = string.format('%d|%5.2f|%s|%x', 42, 3.14159, 'ok', 255)\n"
        "float = 1/3 + 2^10\n"
        "rep = string.rep('ab', 3) .. #('hello')\n";
    int st = lua_run(c, L, test, strlen(test), "=selftest");
    char buf[256];
    printf("self-test status %d\n", st);
    printf("  sum100 = %.17g (expect 5050)\n", lua_global_number(c, L, "sum100"));
    printf("  sorted = %s (expect 1,2,3,4,5,6,7,8,9,10)\n", lua_global_string(c, L, "sorted", buf, sizeof buf));
    printf("  fib20  = %.17g (expect 6765)\n", lua_global_number(c, L, "fib20"));
    printf("  words  = %s (expect ALPHA-BETA-GAMMA)\n", lua_global_string(c, L, "words", buf, sizeof buf));
    printf("  meta   = %.17g (expect 42)\n", lua_global_number(c, L, "meta"));
    printf("  fmt    = %s (expect 42| 3.14|ok|ff)\n", lua_global_string(c, L, "fmt", buf, sizeof buf));
    printf("  float  = %.17g (expect %.17g)\n", lua_global_number(c, L, "float"), 1.0 / 3.0 + 1024.0);
    printf("  rep    = %s (expect ababab5)\n", lua_global_string(c, L, "rep", buf, sizeof buf));

    /* 2. Game scripts (.LBIN bytecode), each in a fresh state */
    int ok = 0, total = 0;
    for (int i = 2; i < argc; i++) {
        size_t len;
        char *b = read_file(argv[i], &len);
        if (!b) { printf("cannot read %s\n", argv[i]); continue; }
        const char *base = fs_last_sep(argv[i]) ? fs_last_sep(argv[i]) + 1 : argv[i];
        uint32_t Ls = lua_open_state(c);
        int r = lua_run(c, Ls, b, len, base);
        total++; ok += r == 0;
        printf("script %s: status %d\n", base, r);
        if (!strcmp(base, "BOOSTPAD.LBIN"))
            printf("  BoostPadTrigger is a %s (expect function)\n",
                   lua_global_type(c, Ls, "BoostPadTrigger") == 6 ? "function" : "NOT a function");
        free(b);
    }
    if (total) printf("game scripts: %d of %d ran without error\n", ok, total);
    printf("allocator: %llu calls, %llu bytes; guest heap used %u KB\n",
           alloc_calls, alloc_bytes, (heap_top - HEAP_LO) / 1024);
    return 0;
}

/* Game patches: <MNR>/patches/<G_PATCH_FILE> (or MNR_PATCHES=<file>), applied once the executable is
 * loaded, before it starts (like RPCS3's patch.yml, whose data patches carry over as they are). One patch
 * per line: <byte|be16|be32|bef32> <hex address> <value>; '#' starts a comment, so a patch is turned off by
 * commenting it out. Patches to code (below G_TEXT_END) can't apply at run time: the code is recompiled
 * ahead of time. */
/* The track studio's budget bar shows how full the game's own memory pools are (0x393968), and stops at a full one. A PC has
 * memory to spare, so tracks may hold twice as much as on the PS3: track sections 48 MB (24), props +20 MB, textures 128 MB
 * (64) and 1500 animated props (750; both in hooks_v111.txt), with the main arena grown to fit. Races and downloaded tracks
 * use the same pools, so every player needs them to load such a track; PS3s and versions before 2026-12-22 may run out.
 * The values are the game's own variables, set before it starts. MNR_TRACK_LIMITS=0 (tests): the PS3's. */
/* All road of a track, the lap and its branches, in steps of 2 m. The PS3's 1250 (2500 m) also is the size of the track's
 * buffers and of the Branches tool's lists, which hold a word per 20 m of the lap (125) and are filled without a check: on a
 * lap over 2500 m, which the launcher's track editor makes, the tool wrote past their end, and had no road left for a branch. */
#define ROAD_STEPS 3750
static void track_limits_apply(void) {
    const char *e = getenv("MNR_TRACK_LIMITS"); if (e && *e == '0') return;
    st_u32(0x1381908, 48u << 20);                       /* the pool mapped for the RSX that holds track sections */
    st_u32(0xF036B0, ld_u32(0xF036B0) + (20u << 20));   /* KartTrackMemPool: its size, and the part of it for small blocks */
    st_u32(0xF036B4, ld_u32(0xF036B4) + (20u << 20));
    st_u32(0x1547840, 200);                             /* the main arena in MB (a developer setting; 0: from the memory left, 178) */
    st_u32(0xF03D30, ROAD_STEPS);                       /* all road of a track (hook_road_*) */
}
/* Two map sizes. The PS3's terrain is 1024 x 1024 m around the origin in 512 x 512 cells of 2 m; new tracks get 2048 x 2048 m
 * (the cells kept). A track made on the big map says so in its file: BIG_MAP in a spare word of the packed file's header
 * (QCMP, 64 bytes, the last 20 unused), which saving, publishing and downloading keep and old versions ignore. Tracks without
 * it get the PS3's size: their terrain brushes come out different on the big one. The size is picked each time the game makes
 * a terrain (0x81F008), which is before the track is unpacked but after the editor or the race knows its id.
 * MNR_BIG_MAP=0: new tracks have the PS3's size; =1: every track is on the big map (tests).
 *
 * The player picks the size of a new track on the studio's Theme Select screen, in a "Map Size" row above the themes: Big,
 * or Original, which is the PS3's size with the PS3's limits (hook_studio_budget; ORIG_MAP in the file, so they still hold
 * when the track is opened again). The last choice is kept in pc_settings.ini, [studio] map_size. The row is built like
 * Track Shuffle's and goes first in the list, which starts on it: hook_theme_selected keeps the theme and its picture
 * meanwhile, so Cross on the row takes the theme shown. */
#define BIG_MAP 0x4D4E5232u   /* "MNR2" */
#define ORIG_MAP 0x4D4E5231u  /* "MNR1" */
static uint32_t area_k = 1;            /* the terrain now in use: 1 or 2 times 1024 m */
static int area_new;                   /* the track studio has a new track, not a saved one */
static int area_orig;                  /* ... or this one was made with Original */
static uint32_t size_val, size_row, size_theme;   /* the Map Size row: its value (guest word, 0 Big, 1 Original), its widget, and the row of the theme chosen last */
static void size_init(void) {
    if (size_val) return;
    char v[16]; pcs_get_str("studio", "map_size", "big", v, sizeof v);
    uint32_t w = gmalloc(4); st_u32(w, !strcmp(v, "original")); size_val = w;
}
static void studio_size_row(ctx_t *c) {   /* Theme Select's list (screen + 64) is about to be shown; screen + 56: for a new track, not to change a track's theme */
    uint32_t screen = ARG32(0) - 64, ring = screen + 80, head = ld_u32(ring + 4); size_row = 0;
    if (!ld_u8(screen + 56) || head == ring) return;
    static uint32_t labels, tag, caption;
    if (!labels) {
        size_init(); tag = gstrdup("UIScreenTrackStudioThemeSelect", 30); caption = gstrdup("Map Size", 8);
        labels = gmalloc(8); st_u32(labels, gstrdup("Big", 3)); st_u32(labels + 4, gstrdup("Original", 8));
    }
    ctx_t t = *c; t.r[1] -= 1024;
    uint32_t w = toggle_row(&t, tag, caption, size_val, labels, 1), node = w + 4;
    if (!w) return;
    st_u32(node, ring); st_u32(node + 4, head); st_u32(head, node); st_u32(ring + 4, node);
    size_row = w; size_theme = head - 4;   /* (the first theme) */
}
void f_007aaf34_orig(ctx_t *restrict c);
void hook_theme_selected(ctx_t *c) {   /* 0x7AAF34(screen): the list's selection (+76) changed: its theme to +188, and the theme's picture */
    uint32_t screen = ARG32(0), sel = ld_u32(screen + 76);
    if (!size_row || sel != size_row) { size_theme = sel; f_007aaf34_orig(c); return; }
    st_u32(screen + 76, size_theme);   /* on the Map Size row: the theme chosen last, whose picture was just taken away */
    f_007aaf34_orig(c);
    st_u32(screen + 76, size_row);
}
/* Original: a track of the PS3's size also keeps to the PS3's limits, so it still loads there. The pools stay
 * large, as other tracks need them; the budget bar counts as if they weren't, and it stops at full by itself. */
uint32_t studio_animated = 1500;       /* the most animated props (hooks_v111.txt); the PS3: 750 */
void f_00393968_orig(ctx_t *restrict c);
void hook_studio_budget(ctx_t *c) {    /* 0x393968(bar): +24 props, +28 video memory, +32 both, 1 = full; the most of each */
    uint32_t bar = ARG32(0), secs = ld_u32(0x14A06C0), sp = (uint32_t)c->r[1]; ctx_t t = *c;
    f_00393968_orig(c);
    int on = area_orig; studio_animated = on ? 750 : 1500;
    if (!on || !ld_u8(0x1468338) || !secs || !ld_u32(secs + 16)) return;
    static uint32_t tmp; if (!tmp) tmp = gmalloc(16);
    t.r[1] = (sp - 2048) & ~15u;
    t.r[3] = 0x147399C; t.r[4] = tmp; t.r[5] = tmp + 4; call_guest(&t, 0x1E00E8);
    float used = (float)ld_u32(tmp), props = used / (used + (float)ld_u32(tmp + 4) - (float)((20u << 20) / 8192 * 5216));   /* (the bar counts 5216 bytes for each 8 KB of the pool; measured: 11,866,032 with the PS3's, 25,218,992 with ours) */
    t.r[3] = secs; call_guest(&t, 0x1E007C); float video = (float)(uint32_t)t.r[3] / (float)(24u << 20);      /* track sections */
    t.r[3] = ld_u32(0x1478268 + 84);
    if ((int32_t)t.r[3] != -1) { call_guest(&t, 0x1FC29C); float tex = (float)((128u << 20) - (uint32_t)t.r[3]) / (float)(64u << 20); if (tex > video) video = tex; }
    float p = ld_f32(bar + 24), v = ld_f32(bar + 28);   /* (video also holds the blocks in use, whose limit is the PS3's) */
    if (props < 0 || props > 1) props = 1;
    if (video > 1) video = 1;
    if (props > p) st_f32(bar + 24, p = props);
    if (video > v) st_f32(bar + 28, v = video);
    float all = (p > v ? p : v) * ld_f32(0x39394C + 8);   /* (the game calls 95% full) */
    if (all > ld_f32(bar + 32) && ld_f32(bar + 32) >= 0) st_f32(bar + 32, all);
}
/* The road's limits: 7500 m in all, 5000 m of it for the lap (a road has 256 points, 20 m apart) and 2500 m for one branch, as
 * much as the PS3 can have. A track made with Original: the PS3's 2500 m in all. The buffers have the big size for each of them. */
static int road_steps(void) { return (int)ld_u32(0xF03D30); }
static int road_all(void) { return area_orig || road_steps() < 2500 ? 1250 : road_steps(); }
static int road_branches(uint32_t track) {   /* the steps that branches take (0x40F040 counts them the same way; +13: a breadcrumb trail) */
    int n = 0, k = (int)ld_u32(track + 0x17A4);
    for (int i = 0; i < k && i < 64; i++) { uint32_t a = ld_u32(track + 0x17A8 + 4 * i); if (!a || ld_u8(a + 13)) continue; int m = (int16_t)ld_u16(ld_u32(a + 16) + 4) - 1; n += (m > 0 ? m : 0) * 10 - 20; }
    return n;
}
static void road_meter(ctx_t *c, uint32_t track) {   /* a share of the buffers' size -> how full the track is: all its road or its lap, whichever is nearer to its limit */
    float used = (float)c->f[1].d * (float)road_steps(), all = used / (float)road_all(), lap = (used - (float)road_branches(track)) / (area_orig || road_steps() < 2500 ? 1250.0f : 2500.0f);
    if (lap > all) all = lap;
    c->f[1].d = all > 1 ? 1 : all;
}
void f_0040f040_orig(ctx_t *restrict c); void f_0040f218_orig(ctx_t *restrict c);
void hook_road_meter(ctx_t *c) { uint32_t t = ARG32(0); f_0040f040_orig(c); road_meter(c, t); }        /* 0x40F040(track) -> 0 to 1, with the road being laid */
void hook_road_meter_done(ctx_t *c) { uint32_t t = ARG32(0); f_0040f218_orig(c); road_meter(c, t); }   /* 0x40F218: without it */
static int road_left(int left) { return left - (road_steps() - road_all()) / 10; }                     /* 20 m pieces */
void f_003fa73c_orig(ctx_t *restrict c); void f_003fc1ac_orig(ctx_t *restrict c);
void hook_road_left(ctx_t *c) {        /* 0x3FA73C(track) -> how many more pieces it can have (Auto Complete) */
    uint32_t track = ARG32(0); f_003fa73c_orig(c);
    int n = road_left((int32_t)c->r[3]), lap = 250 - ((int16_t)ld_u16(track + 0x3100) - 1); if (n > lap) n = lap;
    c->r[3] = (uint64_t)(int64_t)n;
}
void hook_branch_begin(ctx_t *c) {     /* 0x3FC1AC(Branches tool): a branch is about to be placed; +0x9B4: the pieces it can have (0 with 16 of them) */
    uint32_t tool = ARG32(0); f_003fc1ac_orig(c);
    int n = (int32_t)ld_u32(tool + 0x9B4); if (n <= 0) return;
    n = road_left(n); if (n > 125) n = 125; if (n < 0) n = 0;
    st_u32(tool + 0x9B4, (uint32_t)n);
}
static uint32_t area_bounds;           /* the editor's bounds (min x, max x, min y, max y; made once, 0x374110) */
static void area_vec(uint32_t p, int n) {   /* the floats at p that are the PS3's +-512 or 1024 m, or twice that, to the size in use */
    for (int i = 0; i < n; i++) { float v = ld_f32(p + 4 * i), a = fabsf(v), o = a == 1024.0f && n == 16 ? 1024.0f : 512.0f;
        if (a == o || a == 2 * o) st_f32(p + 4 * i, (v < 0 ? -o : o) * (float)area_k); }
}
static uint32_t track_tag(ctx_t *c, uint32_t id, int *known) {   /* the tag in the file of a track the game knows */
    static uint32_t str; if (!str) str = gmalloc(64);
    ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL; char path[300] = "", host[PLAT_PATH_MAX]; uint8_t h[64] = {0};
    t.r[3] = str; t.r[4] = ld_u32(ld_u32(0x0137F3E0u) + 20); t.r[5] = id; call_guest(&t, 0x0064F4E0u);   /* as the callers do next */
    if (ld_u32(str + 16) && ld_u32(str + 12)) snprintf(path, sizeof path, "%s", (const char *)gp(ld_u32(str + 12)));
    t.r[3] = str; call_guest(&t, 0x001D4BE4u);
    *known = path[0] != 0;
    if (!path[0] || fs_host_path_read(path, host, sizeof host) <= 0) return 0;
    FILE *f = fopen(host, "rb"); if (!f) return 0;
    size_t n = fread(h, 1, sizeof h, f); fclose(f);
    uint32_t tag = n == 64 && !memcmp(h, "QCMP", 4) ? (uint32_t)h[44] << 24 | h[45] << 16 | h[46] << 8 | h[47] : 0;
    printf("[map] track %u %s: %s map\n", id, path, tag == BIG_MAP ? "big" : tag == ORIG_MAP ? "original" : "normal");
    return tag;
}
void prehook_terrain_size(ctx_t *c) {   /* 0x81F008(terrain system, ...) */
    static int e = -2; if (e == -2) { const char *v = getenv("MNR_BIG_MAP"); e = v ? atoi(v) : -1; }
    uint32_t lr = (uint32_t)c->lr, rs = 0; int big = 0, known = 1;
    if (lr == 0x4905a8) rs = ld_u32((uint32_t)c->r[30] + 4);                               /* the track studio */
    else if (lr == 0x48da5c || lr == 0x48daf4) rs = ld_u32((uint32_t)c->r[31] + 112);      /* a race */
    area_new = 0; area_orig = 0;
    if (rs) {
        uint32_t id = ld_u32(rs + 720), tag = track_tag(c, id, &known); big = tag == BIG_MAP; area_orig = tag == ORIG_MAP;
        if (lr == 0x4905a8 && !known) {
            size_init(); area_new = 1; area_orig = e < 0 && ld_u32(size_val) == 1; big = e != 0 && !area_orig;
            if (e < 0) pcs_set_str("studio", "map_size", area_orig ? "original" : "big");
            printf("[map] new track: %s map\n", big ? "big" : area_orig ? "original" : "normal");
        }
        if (e == 1) { big = 1; area_orig = 0; }
    }
    area_k = big ? 2 : 1;
    area_vec(0x14ec300, 2); area_vec(0x14ec308, 2);   /* the light map's bounds */
    if (area_bounds) area_vec(area_bounds, 4);
    /* how far from the middle the studio lets road, props and strokes go (450 m), the cursor (475 m, twice), and where a kart is held back (475 m) and put back on the road (500 m) */
    static const struct { uint32_t at; float m; } reach[] = {{0xF03628, 450}, {0x3995D0, 475}, {0x3B59F8, 475}, {0xD8C954, 475}, {0xF0362C, 500}};
    /* and how far out props may be placed, moved and copied: the same 475 m, as 1/475 (props further out were pulled back to it) */
    static const uint32_t reach_inv[] = {0x399678, 0x3A8B40, 0x3A9394, 0x3A9BC8, 0x3AA1B8, 0x3B1810, 0x3B4628, 0x3BA07C};
    for (int i = 0; i < 8; i++) { uint32_t v = ld_u32(reach_inv[i]); if (v == 0x3B09F874 || v == 0x3A89F874) st_u32(reach_inv[i], area_k == 2 ? 0x3A89F874 : 0x3B09F874); else printf("[map] unexpected limit %08x at 0x%x\n", v, reach_inv[i]); }
    for (int i = 0; i < 5; i++) { float v = ld_f32(reach[i].at); if (v == reach[i].m || v == 2 * reach[i].m) st_f32(reach[i].at, reach[i].m * (float)area_k); else printf("[map] unexpected limit %g at 0x%x\n", v, reach[i].at); }
}
void prehook_terrain_new(ctx_t *c) {   /* 0x813850(terrain, manager, matrix, cells x, cells y, cells per patch, ...): bigger patches keep their number, and the draw calls, the same */
    if (area_k == 1) return;
    uint32_t m = ARG32(2); st_f32(m, 2048.0f); st_f32(m + 20, 2048.0f); st_f32(m + 48, -1024.0f); st_f32(m + 52, -1024.0f);
    c->r[6] = 1024; c->r[7] = 1024; c->r[8] = 64;
}
/* The patches' index buffers hold row * 1024 + column in 16 bits, and a patch's last row, 64, does not fit: it comes out as row 0.
 * The renderer puts it back (rsx_draw_index_array), for the buffers listed here: three sizes for each column of patches. */
static struct { uint32_t at, n; struct { uint32_t at, size; int filled; } copy[2]; } terr_idx[3][16];
void prehook_terrain_indexed(ctx_t *c) {   /* 0x8150EC, in the terrain's constructor: they have been made */
    uint32_t t = (uint32_t)c->r[19], n = ld_u32(t + 360);
    if (area_k == 1 || ld_u32(t + 200) != 64 || ld_u32(t + 52) != 1024) return;
    for (int k = 0; k < 3; k++) for (uint32_t i = 0, l = ld_u32(t + 364 + 4 * k); i < n && l; i++) {
        uint32_t b = ld_u32(l + 4 * i), at = b ? ld_u32(b + 72) : 0;
        if (!at) continue;
        rsx_wide_index(t, b + 72 + at, 2 * ld_u32(b + 80));
        if (i < 16) { terr_idx[k][i].at = b + 72 + at; terr_idx[k][i].n = ld_u32(b + 80); terr_idx[k][i].copy[0].filled = terr_idx[k][i].copy[1].filled = 0; }
    }
}
void prehook_terrain_free(ctx_t *c) {   /* 0x816358(terrain) */
    rsx_wide_index(ARG32(0), 0, 0);
    for (int k = 0; k < 3; k++) for (int i = 0; i < 16; i++) terr_idx[k][i].at = 0;
}
/* Pads, puddles and the like are cut out of the ground they lie on: an SPU task gets every patch a decal touches, and reads the
 * same index buffers. A last row that came out as row 0 is a sheet of ground from one end of the patch to the other, and
 * the decal was drawn on that as well, folded and in the air. The task gets one of two copies instead: near the patch's
 * first row one without the last, near its last row one that counts from a row further on, so the last fits, without
 * the first (no decal is as long as a patch). */
void f_0022f74c_orig(ctx_t *restrict c);
void hook_decal_ground(ctx_t *c) {   /* 0x22F74C(manager, mesh, index buffer, the decal's matrix, ...) -> node; node + 32: what the task gets */
    uint32_t m = ARG32(3), node, in, ib;
    float y = area_k == 1 ? 0 : ld_f32(m + 52);
    f_0022f74c_orig(c);
    if (area_k == 1 || !(node = (uint32_t)c->r[3]) || !(in = ld_u32(node + 32)) || !(ib = ld_u32(in + 136))) return;
    int k = 0; while (k < 48 && terr_idx[k / 16][k % 16].at != ib) k++;
    if (k == 48) return;
    uint32_t t = ld_u32(0x155E624), points = ld_u32(in + 128), first = t ? points - ld_u32(t + 244) : 1;   /* the terrain's copy of its points, 1024 of 8 bytes in a row */
    if (ld_u32(in + 172) != 8 || ld_u32(in + 176) != 4 || first % (64 * 8192) || first >= 16 * 64 * 8192) {
        static int said; if (!said) { said = 1; printf("[map] unexpected ground under a pad: points of %u and %u bytes, %x in\n", ld_u32(in + 172), ld_u32(in + 176), first); }
        return;
    }
    int end = (1024.0f - y) / 2 - (float)(first / 8192) >= 32;   /* nearer to the last row (rows go from +y to -y, 2 m each) */
    uint32_t n = terr_idx[k / 16][k % 16].n;
    if (terr_idx[k / 16][k % 16].copy[end].size < n) {   /* (kept for the next terrain: this heap takes nothing back) */
        terr_idx[k / 16][k % 16].copy[end].at = gmalloc(2 * n + 256); terr_idx[k / 16][k % 16].copy[end].size = n; terr_idx[k / 16][k % 16].copy[end].filled = 0;
    }
    uint32_t copy = ((terr_idx[k / 16][k % 16].copy[end].at + 127) & ~127u) + (ib & 127);   /* (ib changes only with the terrain, which clears filled) */
    if (!terr_idx[k / 16][k % 16].copy[end].filled) {
        for (uint32_t i = 0; i + 6 <= n; i += 6) {   /* a square: its second, fourth and sixth index are in the lower row (rsx_draw_index_array) */
            uint32_t v[6]; int out = 0;
            for (int q = 0; q < 6; q++) { v[q] = ld_u16(ib + 2 * (i + q)); if ((q & 1) && v[q] < v[0]) v[q] += 65536; out |= end ? v[q] < 1024 : v[q] > 65535; }
            for (int q = 0; q < 6; q++) st_u16(copy + 2 * (i + q), (uint16_t)(out ? 0 : end ? v[q] - 1024 : v[q]));
        }
        terr_idx[k / 16][k % 16].copy[end].filled = 1;
    }
    st_u32(in + 136, copy);
    if (!end) return;
    st_u32(in + 128, points + 8192); st_u32(in + 132, ld_u32(in + 132) + 4096);
    st_u32(in + 164, ld_u32(in + 164) - 8192); st_u32(in + 168, ld_u32(in + 168) - 4096);
}
/* What karts drive on is a height field over the terrain's own heights, made for 512 x 512 of them (0x523DA0). */
void prehook_height_field(ctx_t *c) {   /* 0xB64E28(shape, info, heights): info has the scale (x, y, z, 0) and the heights per row and column */
    if ((uint32_t)c->lr != 0x523fe4 || area_k == 1) return;
    uint32_t p = ARG32(1);
    if (ld_u32(p + 16) != 512 || ld_u32(p + 20) != 512) { printf("[map] unexpected height field %u x %u\n", ld_u32(p + 16), ld_u32(p + 20)); return; }
    st_u32(p + 16, 1024); st_u32(p + 20, 1024); st_f32(p, ld_f32(p) / 2); st_f32(p + 8, ld_f32(p + 8) / 2);
}
void prehook_area_scale(ctx_t *c) { if ((uint32_t)c->lr == 0x561bd0 && area_k != 1) { st_f32(ARG32(1), 2048.0f); st_f32(ARG32(1) + 4, 2048.0f); } }          /* 0x1F4B14: the terrain maps' projection */
void prehook_area_translate(ctx_t *c) { if ((uint32_t)c->lr == 0x561c2c && area_k != 1) { st_f32(ARG32(1), -1024.0f); st_f32(ARG32(1) + 4, -1024.0f); } }   /* 0x1F4AA8 */
void prehook_area_bounds(ctx_t *c) { uint32_t l = (uint32_t)c->lr; if (l == 0x37474c || l == 0x3747e8) { area_bounds = (uint32_t)c->r[31] + 20; area_vec(area_bounds, 4); } }   /* 0x1D74DC */
void prehook_area_corner(ctx_t *c) {   /* 0x3648B0(scene, corner) */
    if (area_k == 1) return;
    static uint32_t v; if (!v) v = gmalloc(16);
    st_f32(v, -1024.0f); st_f32(v + 4, -1024.0f); st_u32(v + 8, ld_u32(ARG32(1) + 8)); c->r[4] = v;
}
/* The mountains around the map (the theme's "panorama") are one big prop: twice the size, they look the same from the middle and
 * stand outside the big map. New tracks get one, saved tracks contain it, so it is known by its model (prop + 20), which the
 * game looks up by theme. Its scale (prop + 100) is set where a prop's place is worked out (0x3467E0) or it joins the scene. */
static void area_panorama(ctx_t *c, uint32_t prop) {
    static uint32_t theme, model; uint32_t t = ld_u32(0xF03C18);   /* the theme's number */
    if (area_k == 1 && !model) return;
    if (t != theme || !model) {
        ctx_t x = *c; x.r[1] = (x.r[1] - 2048) & ~15ULL; theme = t;
        x.r[3] = ld_u32(0xF03D40); call_guest(&x, 0x003CCAA4u); call_guest(&x, 0x003721F8u);   /* theme -> its panorama's definition */
        model = (uint32_t)x.r[3] ? ld_u32((uint32_t)x.r[3] + 32) : 0;
    }
    if (!model || ld_u32(prop + 20) != model) return;
    float want = (float)area_k; if (ld_f32(prop + 100) == want) return;
    printf("[map] mountains at %g times their size (theme %u, at %g %g %g)\n", want, t, ld_f32(prop + 28), ld_f32(prop + 32), ld_f32(prop + 36));
    st_f32(prop + 100, want);
}
void prehook_prop_place(ctx_t *c) { area_panorama(c, ARG32(0)); }   /* 0x3467E0 and 0x346F78 (prop, ...) */
/* A new track starts with the theme's own content: 19 brush strokes that make a ring of hills 500 m out, at the edge of the
 * PS3's map. On the big one they go to its edge. (Strokes are lists of points with 16-bit floats, x y height: one more in the
 * exponent doubles.) A saved track is not new when it is opened again: its ring is where it was saved. */
void prehook_stroke_load(ctx_t *c) {   /* 0x37E668(list, stroke): a stroke has been read */
    if (area_k == 1 || !area_new || (uint32_t)c->lr != 0x387288) return;
    uint32_t s = ARG32(1); int n = 0;
    for (uint32_t p = ld_u32(s + 84); p && p != s + 80 && n < 5000; p = ld_u32(p + 4), n++)
        for (int k = 0; k < 2; k++) { uint32_t h = ld_u16(p + 8 + 2 * k); if ((h & 0x7C00) && (h & 0x7C00) < 0x7800) st_u16(p + 8 + 2 * k, (uint16_t)(h + 0x400)); }
}
/* Breadcrumbs: a trail that ends at a lower lap position than it starts was drawn against the race, so the editor turns it
 * round when it is finished. One that goes forward over the start line ends lower too, and was turned the wrong way: its arrows
 * then point backwards, and as races link the road at a trail's first arrow to the road at its last, the shortcut doesn't count.
 * More than half a lap "back" is over the line. */
void f_00425b40_orig(ctx_t *restrict c);
void hook_crumb_check(ctx_t *c) {      /* 0x425B40(tool, cursor) -> what is wrong with the trail so far; 0x10: backwards */
    uint32_t tool = ARG32(0), sp = (uint32_t)c->r[1], track = ld_u32(0xF03D40), trail = ld_u32(tool + 0x178);
    f_00425b40_orig(c);
    if (!((uint32_t)c->r[3] & 0x10) || !track || !trail || ld_u32(track + 0x32B0)) return;   /* (+0x32B0: the cursor is on a branch, not on the lap) */
    float step = ld_f32(0x1479560), lap = (float)((int16_t)ld_u16(track + 0x3100) - 1) * step;
    float from = ld_f32(trail + 4), to = (ld_f32(sp - 0x130 + 0xCC) + 0.5f) * step;            /* the place on the road it found, still in its frame */
    if (to >= 0 && to < from && from - to > lap / 2) c->r[3] &= ~(uint64_t)0x10;
}
/* A race turns a kart's place on a trail into its share of the lap by going evenly from the trail's start to its end. Over the
 * start line that ran down from 0.95 to 0.04, and a lap is counted when the share drops from the end to the beginning at once:
 * whoever drove over the trail got no lap. Up to the line and on from 0, as the road does. */
void f_00299a38_orig(ctx_t *restrict c);
void hook_crumb_progress(ctx_t *c) {   /* 0x299A38(place: link, how far) -> 0 to 1 */
    uint32_t link = ld_u32(ARG32(0)), road, graph, track = ld_u32(0xF03D40);
    float at = ld_f32(ARG32(0) + 4);
    f_00299a38_orig(c);
    if (!link || !track || !(at >= 0) || (ld_u32((road = ld_u32(link + 12)) + 4) & 1)) return;   /* (1: the road itself) */
    graph = ld_u32(link);
    float a = ld_f32(ld_u32(graph + 80 * ld_u32(link + 4) + 4)), b = ld_f32(ld_u32(graph + 80 * ld_u32(link + 8) + 4));
    float lap = (float)((int16_t)ld_u16(track + 0x3100) - 1), from = ld_f32(road + 16), to = ld_f32(road + 20);
    if (!(a - b > lap / 2) || to == from) return;
    a += (at - from) / (to - from) * (b + lap - a);
    c->f[1].d = (a >= lap ? a - lap : a) / lap;
}
/* Tools that lay props in a line (0x399F60: brush, cursor's matrix) add one after the other until the last one is near the cursor.
 * If it never gets there (it did not beyond 475 m, when only some of the limits above were scaled), that filled the memory in one
 * frame and the game stopped. A frame's worth is a few props, so a line that gets 200 in one frame ends there. */
static int lay_count;
/* Laying road with the paver (a new track, Re-Pave) switches the game's clock to a fixed step: every frame counts as 1/30 s
 * (0x1B0B74 reads the byte at 0x1478065). Right at the console's 30 fps, double speed at 60. The real time of the frame is
 * used instead, at most the 1/30 s it had (a slow frame must not make the paver jump). Re-Pave also never switched it off
 * again: test drives and races ran at double speed after it. Its destructor (0x359D74) does that now. */
#include "replay.h"
#include "speedo.h"
#include "rtmode.h"
#include "rtweap.h"
/* The main thread works on the next frame while the render thread still draws the last one. Before the game unloads a mesh it
 * waits for the render thread (0x7CCE9C), but not where it throws away parts of karts and characters: when a new look is put
 * on (0x5D3C90, 0x5CBFA4, 0x5CD140, 0x458168; the player's own character on the way back from Track Studio) and in 0x4546F8,
 * their shader settings. The render thread and its jobs then went on with memory that was already used for something else.
 * Same wait there. Not one level up, in 0x5D49C8 and 0x2E4D80: those run all through a race without throwing anything away
 * that is drawn, and each wait can take most of a frame.
 * 0x155C0D0: the render thread's messages, +56 how many were sent, +60 how many are done. */
void prehook_wait_draw(ctx_t *c) {
    if (c->thread_id != 0 || ld_u32(0x155C0D0u + 56) == ld_u32(0x155C0D0u + 60)) return;
    ctx_t t = *c; t.r[1] = (c->r[1] - 512) & ~(uint64_t)15;
    call_guest(&t, 0x7CCE9Cu);
}
void prehook_wait_set(ctx_t *c) { if (c->r[3]) prehook_wait_draw(c); }
/* 0x7BE2FC(list): the render thread is about to draw a list: chunks (+4 next, +12 how many) of entries (kind, slot, what). Kind 18
 * is a mesh, 19 a record with a mesh first; the mesh has its vertex layout at +0x38 and how many triangles at +0x78. Twice, on
 * the way into the Creation Station, a mesh held something else by then and the read of its layout ended the game (lr 0x7BE5DC).
 * What overwrote it isn't known. Such an entry is left out (kind 0 is none the game draws), and so is the one that sets the
 * same mesh up (kind 2, which can also be other things). The log says what was in it. */
static int mesh_ptr(uint32_t a) { return a >= 0x10000u && a < 0x40000000u && !(a & 3); }
#define DRAW_ENTRIES(l, e) for (uint32_t k = ld_u32((l) + 12); k != (l) + 8; k = ld_u32(k + 4)) for (uint32_t e = k + 16, end = e + 8 * ld_u32(k + 12); e != end; e += 8)
void prehook_draw_list(ctx_t *c) {
    uint32_t l = ARG32(0), bad[16]; int n = 0; if (!ld_u32(l + 24)) return;
    DRAW_ENTRIES(l, e) {
        int kind = ld_u16(e); if (kind != 19 && kind != 18) continue;
        uint32_t rec = ld_u32(e + 4), m = kind == 18 ? rec : mesh_ptr(rec) ? ld_u32(rec) : 0, v = mesh_ptr(m) ? ld_u32(m + 0x38) : 1;
        if ((!v || mesh_ptr(v)) && ld_u32(m + 0x78) <= 0x200000u) continue;
        st_u16(e, 0); if (n < 16) bad[n++] = m;
        static int said; if (said++ >= 24) continue;
        printf("[draw] broken mesh left out: kind %d %08x mesh %08x, messages %u of %u done", kind, rec, m, ld_u32(0x155C0D0u + 60), ld_u32(0x155C0D0u + 56));
        for (int i = 0; i < 6 && kind == 19 && mesh_ptr(rec); i++) printf("%s%08x", i ? " " : "; record ", ld_u32(rec + 4 * i));
        for (int i = -4; i < 36 && mesh_ptr(m); i++) printf("%s%08x", i > -4 ? " " : "; from 16 bytes before the mesh ", ld_u32(m + 4 * i));
        printf("\n"); fflush(stdout);
    }
    if (n) DRAW_ENTRIES(l, e) if (ld_u16(e) == 2) for (int i = 0; i < n; i++) if (ld_u32(e + 4) == bad[i]) { st_u16(e, 0); break; }
}
/* The same when the mesh is overwritten after that look, while its list is drawn: a read at an address the game has no memory
 * at (0x40000000 to 0xBFFFFFFF) from inside 0x7BE2FC gets zeros instead of ending the game, and the draw it was for (0x82B024)
 * is left out. So is a mesh's draw (lr 0x7BE6D8) with more indices than fit in the video chip's 256 MB. */
#define IN_DRAW_LIST(lr) ((uint32_t)(lr) - 0x7BE2FCu < 0x97Cu)
static volatile uint32_t mesh_fault;
static int draw_fault(plat_fault_t *f) {   /* (in a signal handler on Linux: nothing but memory protection here) */
    uintptr_t g = (uintptr_t)f->addr - (uintptr_t)guest_mem;
    if (f->kind != PLAT_FAULT_ACCESS || f->is_write || g < 0x40000000u || g >= 0xC0000000u || !crash_ctx || !IN_DRAW_LIST(crash_ctx->lr)) return PLAT_FAULT_CONTINUE_SEARCH;
    if (!plat_mem_commit(guest_mem + (g & ~(uintptr_t)0xFFFF), 0x10000) || !plat_mem_protect(guest_mem + (g & ~(uintptr_t)0xFFFF), 0x10000, PLAT_PROT_RW)) return PLAT_FAULT_CONTINUE_SEARCH;
    mesh_fault = (uint32_t)g; return PLAT_FAULT_HANDLED;
}
int gate_mesh_draw(ctx_t *c) {   /* 0x82B024(video chip, triangles, how many indices, their size, memory, where) */
    int big = (uint32_t)c->lr == 0x7BE6D8 && (uint64_t)ARG32(5) + 2 * (uint64_t)ARG32(2) > 0x10000000u;
    if (!big && (!mesh_fault || !IN_DRAW_LIST(c->lr))) return 0;
    static int said; if (said++ < 24) { printf("[draw] a mesh broke while it was drawn: read at %08x, %u indices at %08x, its draw (lr %08x) left out\n", mesh_fault, ARG32(2), ARG32(5), (uint32_t)c->lr); fflush(stdout); }
    if (mesh_fault) { plat_mem_protect(guest_mem + (mesh_fault & ~0xFFFFu), 0x10000, PLAT_PROT_NONE); mesh_fault = 0; }
    return 1;
}
#define FIXED_STEP 0x1478065u
uint32_t fixed_step_on;   /* what 0x1B0B7C compares the byte with: equal = no fixed step there */
void prehook_clock_step(ctx_t *c) {   /* 0x1B0B74(clock; f2 = this frame's time, also at +36) */
    fixed_step_on = ld_u8(FIXED_STEP);
    if (fixed_step_on && F(2) >= 0.032) { F(2) = 1.0f / 30; st_f32(ARG32(0) + 36, 1.0f / 30); }
    sp_tick(F(2)); rp_tick(ARG32(0), F(2));
}
void prehook_repave_gone(ctx_t *c) { (void)c; st_u8(FIXED_STEP, 0); }
void prehook_lay_line(ctx_t *c) { lay_count = 0; }
void prehook_lay_one(ctx_t *c) {   /* 0x398E50(brush, spacing, matrix, place; f1 = how far the cursor is from the last one) */
    if ((uint32_t)c->lr != 0x39a1dc || !ld_u8(ARG32(1) + 21) || ++lay_count < 200) return;
    uint32_t b = ARG32(0), g = ld_u32(b);
    printf("[studio] a line of props does not end: cursor at %g %g, last one at %g %g, size %g\n", ld_f32(g + 28), ld_f32(g + 32), ld_f32(b + 212), ld_f32(b + 216), ld_f32(g + 100));
    F(1) = -1.0; st_u8(b + 208, 0);   /* near enough, and the line is over */
}
void prehook_pack_header(ctx_t *c) { if ((uint32_t)c->lr == 0x1e4ad8 && (area_k != 1 || area_orig)) st_u32(ARG32(0) + 44, area_orig ? ORIG_MAP : BIG_MAP); }   /* 0x1E4684: a packed file's header, about to be written */
static void apply_patch_file(const char *path);
static void apply_patches(void) {
    char path[PLAT_PATH_MAX];
    track_limits_apply();
    const char *e = getenv("MNR_PATCHES");
    if (e) snprintf(path, sizeof path, "%s", e); else snprintf(path, sizeof path, "%s/patches/%s", mnr_root, G_PATCH_FILE);
    apply_patch_file(path);
    {   /* MNR_ASPECT (wide screens, rsx_gpu_common.c): the game's 16:9 aspect constant (0x7CD290; 0x7CD298 returns it,
         * or the 4:3 one at 0x7CD28C on a 4:3 TV), which the camera's projection and culling read */
        float v = rsxc_aspect();
        if (v != 16.0f / 9.0f) { st_f32(0x7CD290, v); printf("[aspect] game aspect %.4f\n", v); }
    }
    const char *m = getenv("MNR_MOD_PATCHES");   /* enabled mods' patches.txt (the launcher sets this), in load order */
    while (m && *m) {
        const char *end = strchr(m, ';'); size_t n = end ? (size_t)(end - m) : strlen(m);
        if (n && n < sizeof path) { memcpy(path, m, n); path[n] = 0; apply_patch_file(path); }
        m = end ? end + 1 : NULL;
    }
}
static void apply_patch_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { printf("[patch] can't open %s\n", path); return; }
    char line[512]; int n = 0, skipped = 0;
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        char type[16], val[64]; unsigned long addr;
        if (sscanf(line, "%15s %lx %63s", type, &addr, val) != 3) continue;
        uint32_t a = (uint32_t)addr;
        if (a < G_TEXT_END) { if (!skipped++) printf("[patch] %s: patches to code (0x%08x...) are not supported (recompiled ahead of time)\n", path, a); continue; }
        if (!strcmp(type, "byte")) st_u8(a, (uint8_t)strtoul(val, NULL, 0));
        else if (!strcmp(type, "be16")) st_u16(a, (uint16_t)strtoul(val, NULL, 0));
        else if (!strcmp(type, "be32")) st_u32(a, (uint32_t)strtoul(val, NULL, 0));
        else if (!strcmp(type, "bef32")) { float fv = strtof(val, NULL); uint32_t u; memcpy(&u, &fv, 4); st_u32(a, u); }
        else { printf("[patch] unknown type '%s'\n", type); continue; }
        n++;
    }
    fclose(f);
    printf("[patch] %d patch%s from %s\n", n, n == 1 ? "" : "es", path);
}
/* Low detail for slow PCs. The game loads its detail settings (LODPARAMETERS.LBIN) at boot, one set per screen
 * layout: LODDefinitionsP1 for one player, P2 to P4 for split screen (0x554f28 -> 0xabd808 -> LuaReader::Open). The
 * split-screen sets are the developers' own lower-detail settings: no shadows, no grass and ground cover, no motion
 * blur, shorter draw distances. MNR_LOW_DETAIL makes the one-player set read as one of them. */
/* MNR_FOV=<degrees> (Settings > Graphics > Field of view): wider (or narrower) views for the game's cameras. The game has
 * no FOV option; each camera reads its FOV from a Lua table when it is set up, through LuaReader::Open (below): the race
 * camera's contexts (CAMERAPARAMETERS: FovRamp {speed, speed, FOV at the first, FOV at the second}, normally 95 -> 105,
 * and FovRamp_SplitScreen) and the orbit and simple cameras (CAMERAS: Fov 35-80, photo mode's included). Just before
 * such a table is read, its FOVs get the degrees added (once per table, at most 150). The minimap and the thumbnail and
 * portrait cameras keep theirs (they draw pictures, not the view). Cutscene cameras are animated and keep theirs. */
static const char fov_lua[] =
    "local n, d = ... "
    "if mnrFovSeen == nil then mnrFovSeen = setmetatable({}, {__mode = 'k'}) end "
    "local t = _G[n] "
    "if type(t) ~= 'table' or mnrFovSeen[t] then return 'no' end "
    "local cnt, kinds = 0, '' "
    "local function w(f) if type(f) ~= 'number' or f <= 1 or f >= 170 then return nil end f = f + d if f > 150 then f = 150 end if f < 10 then f = 10 end cnt = cnt + 1 return f end "
    /* a ramp {speed, speed, FOV, FOV}: a list, a vector (x y z w) or named fields; the FOVs are the 3rd and 4th */
    "local function ramp(r) "
    "  if type(r) == 'table' and type(r[3]) == 'number' then kinds = kinds .. 'list ' r[3] = w(r[3]) or r[3] r[4] = w(r[4]) or r[4] return end "
    "  local ok, z = pcall(function() return r.z end) "
    "  if ok and type(z) == 'number' then kinds = kinds .. type(r) .. ' ' local zz, ww = w(z), w(r.w) "
    "    if zz then pcall(function() r.z = zz end) end if ww then pcall(function() r.w = ww end) end end "
    "end "
    "local skip = {minimap = 1, thumbnail = 1, hudfaces = 1, playercard = 1} "
    "local function walk(x, depth) "
    "  if mnrFovSeen[x] or depth > 3 then return end mnrFovSeen[x] = true "
    "  if type(x.Fov) == 'number' then x.Fov = w(x.Fov) or x.Fov end "
    "  for _, k in ipairs({'FovRamp', 'FovRamp_SplitScreen'}) do if x[k] ~= nil then ramp(x[k]) end end "
    "  for k, v in pairs(x) do "
    "    if type(v) == 'table' then local lk = type(k) == 'string' and string.lower(k) or '' local bad = false "
    "      for s in pairs(skip) do if string.find(lk, s, 1, true) then bad = true end end "
    "      if not bad then walk(v, depth + 1) end end "
    "  end "
    "end "
    "walk(t, 0) "
    "if cnt == 0 then return 'no' end "
    "return cnt .. ' ' .. kinds";
static void fov_adjust(ctx_t *c, uint32_t L, uint32_t table) {
    static int deg = -1000; static volatile uint32_t src, chunk_name; static plat_rwlock_t lk = PLAT_RWLOCK_INIT;
    if (deg == -1000) { const char *e = getenv("MNR_FOV"); int v = e ? atoi(e) : 0; deg = v < -30 ? -30 : v > 60 ? 60 : v;
                        if (deg) printf("[fov] cameras' field of view %+d degrees\n", deg); }
    if (!deg || !L || !table) return;
    const char *n = (const char *)gp(table);
    static const char *const keep[] = { "minimap", "thumbnail", "hudfaces" };
    if (strlen(n) > 96 || !strncmp(n, "LOD", 3) || !strncmp(n, "NIS", 3)) return;   /* (NIS: the race intro cutscenes keep theirs) */
    for (unsigned k = 0; k < sizeof keep / sizeof keep[0]; k++)
        for (const char *q = n; *q; q++) if (!plat_strnicmp(q, keep[k], strlen(keep[k]))) return;
    for (const char *q = n; *q; q++) if (*q == '\'' || *q == '\\' || (unsigned char)*q < 32) return;   /* (a plain table name only) */
    char text[sizeof fov_lua + 160];   /* the chunk takes (name, degrees) as ...: wrapped in a function called with them */
    int len = snprintf(text, sizeof text, "local f = function(...) %s end return f('%s', %d)", fov_lua, n, deg);
    if (len <= 0 || len >= (int)sizeof text) return;
    plat_rwlock_lock(&lk);
    if (!src) { src = gmalloc(sizeof text); chunk_name = gstrdup("=mnr_fov", 8); }
    memcpy(gp(src), text, (size_t)len);
    ctx_t sv = *c;
    c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    char r[64] = "";   /* "no", or "<FOVs changed> <how the ramps were stored>" */
    if (lua_run_chunk(c, L, src, (uint32_t)len, chunk_name, r, sizeof r) == 0 && r[0] && strcmp(r, "no")) printf("[fov] %s: %s\n", n, r);
    *c = sv;
    plat_rwlock_unlock(&lk);
}
/* MNR_LOW_DETAIL=3: below the game's own sets. The four-player set, with some of its numbers changed before the game reads
 * them: models and terrain always at their lowest detail, and what looks small on the screen isn't drawn (PixelThreshold,
 * 0.02 in the game's sets). From the start line of Mod Circuit 448 draws a frame instead of 663; at 1, parts of the
 * player's own kart go missing. A shorter Model_distanceD changed nothing. (Compare detail from a standing kart: in a race
 * the karts in view change the count by hundreds.)
 * MNR_LOD=<name>=<number>,... changes any of the chosen set's numbers (tests). */
static void lod_adjust(ctx_t *c, uint32_t L, const char *table, int level) {
    const char *user = getenv("MNR_LOD");
    if (!L || (level < 3 && !user)) return;
    char text[1024]; int n = snprintf(text, sizeof text, "local t = %s and %s.LODDefs if type(t) ~= 'table' then return 'no' end ", table, table);
    if (level >= 3) n += snprintf(text + n, sizeof text - n, "t.Model_distanceC = 0 t.Terrain_distanceC = 0 t.PixelThreshold = 0.5 ");
    for (const char *q = user ? user : ""; *q; ) {   /* letters, digits and '_' = a number only: nothing else reaches Lua */
        char k[40]; double v; int used = 0;
        if (sscanf(q, "%39[A-Za-z0-9_]=%lf%n", k, &v, &used) == 2 && n < (int)sizeof text - 120) n += snprintf(text + n, sizeof text - n, "t.%s = %g ", k, v);
        q += used; while (*q && *q != ';' && *q != ',') q++; while (*q == ';' || *q == ',') q++;
    }
    n += snprintf(text + n, sizeof text - n, "return 'ok'");
    static uint32_t src, cn; if (!src) { src = gmalloc(sizeof text); cn = gstrdup("=mnr_lod", 8); }
    memcpy(gp(src), text, (size_t)n + 1);
    ctx_t sv = *c;
    c->r[1] = (sv.r[1] - 256) & ~(uint64_t)15;
    char r[64] = ""; int rc = lua_run_chunk(c, L, src, (uint32_t)n, cn, r, sizeof r);
    *c = sv;
    printf("[params] detail numbers of %s changed: %s\n", table, rc ? "failed" : r);
}
void prehook_lod_detail(ctx_t *c) {   /* LuaReader::Open(reader, L, const char *table) */
    fov_adjust(c, ARG32(1), ARG32(2));
    static volatile int level = -1;
    static volatile uint32_t name;   /* the replacement table's name, in guest memory */
    if (level < 0) {
        const char *e = getenv("MNR_LOW_DETAIL");   /* MNR_LOW_DETAIL: =1 one player draws with the game's two-player split-screen detail (no shadows, grass or motion blur, shorter draw distances), =2 with the three-player detail (lower still), =3 with less than the four-player detail (props and terrain at their lowest, things that look small not drawn): for slow PCs */
        int v = e ? atoi(e) : 0;
        if (v < 0) v = 0;
        if (v > 3) v = 3;
        if (v) {
            const char *table = v == 1 ? "LODDefinitionsP2" : v == 2 ? "LODDefinitionsP3" : "LODDefinitionsP4";
            uint32_t n = (uint32_t)strlen(table) + 1;
            name = gmalloc(n);
            memcpy(gp(name), table, n);
        }
        PLAT_FENCE();   /* (name before level, for another thread opening a table meanwhile) */
        level = v;
    }
    uint32_t table = ARG32(2);
    if (!table || plat_stricmp((const char *)gp(table), "LODDefinitionsP1") != 0) return;
    lod_adjust(c, ARG32(1), level ? (const char *)gp(name) : "LODDefinitionsP1", level);
    if (!level) return;
    c->r[5] = name;
    printf("[params] low detail: one player uses %s\n", (const char *)gp(name));
}
/* the game's debug printf (0x986314, an empty varargs function in retail): MNR_GAME_LOG=1 formats and
 * prints it. PPC64 varargs: argument k is in r3+k for k < 8, else in the parameter save area at r1+48+8k
 * (doubles are passed there too, as their bit pattern). */
static uint64_t game_arg(ctx_t *c, int k) { return k < 8 ? c->r[3 + k] : ld_u64((uint32_t)c->r[1] + 48 + 8 * k); }
void prehook_game_printf(ctx_t *c) {
    {   /* the career's LoadUnlocks (0x332DA4) ends with this log call, its unlock table in r29: tracks unlocked here */
        if ((uint32_t)c->lr == 0x333034) career_unlock_tracks((uint32_t)c->r[29]);
    }
    if ((uint32_t)c->lr == 0x1fa9a4) {   /* the defragmenting heap (0x1FA890: pool r26, size r25) found no free block of this size */
        static unsigned n;
        if (n++ < 20) printf("[mem] game memory pool 0x%08x has no block of %u bytes: compacting it (%u bytes free in all)\n",
                             (uint32_t)c->r[26], (uint32_t)c->r[25], ld_u32((uint32_t)c->r[26] + 16));
    }
    if (ARG32(0)) pcst_log(c, (const char *)gp(ARG32(0)));   /* status file */
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_GAME_LOG"); on = e && *e == '1'; }
    if (!on || !ARG32(0)) return;
    const char *f = (const char *)gp(ARG32(0));
    char out[1024]; size_t o = 0; int k = 1;
    for (int i = 0; f[i] && o < sizeof out - 64 && i < 900; i++) {
        if (f[i] != '%') { out[o++] = f[i]; continue; }
        char spec[16]; int s = 0; spec[s++] = '%'; i++;
        while (f[i] && strchr("-+ #0123456789.lhzjt", f[i]) && s < 12) { if (!strchr("lhzjt", f[i])) spec[s++] = f[i]; i++; }
        char cv = f[i]; if (!cv) break;
        if (cv == '%') { out[o++] = '%'; continue; }
        uint64_t v = game_arg(c, k++);
        if (cv == 's') { spec[s++] = 's'; spec[s] = 0; const char *str = (uint32_t)v ? (const char *)gp((uint32_t)v) : "(null)"; o += snprintf(out + o, sizeof out - o, spec, str); }
        else if (strchr("fFeEgG", cv)) { double d; memcpy(&d, &v, 8); spec[s++] = cv; spec[s] = 0; o += snprintf(out + o, sizeof out - o, spec, d); }
        else if (cv == 'c') { out[o++] = (char)v; }
        else if (cv == 'p') { o += snprintf(out + o, sizeof out - o, "0x%08x", (uint32_t)v); }
        else { spec[s++] = 'l'; spec[s++] = 'l'; spec[s++] = cv; spec[s] = 0; o += snprintf(out + o, sizeof out - o, spec, strchr("di", cv) ? (long long)(int32_t)v : (long long)(uint32_t)v); }
        if (o >= sizeof out) o = sizeof out - 1;
    }
    out[o] = 0;
    { if (!race_began && strstr(out, "GameStateKart_Race OnEnter")) race_began = 1; }
    static int stamp = -1; if (stamp < 0) stamp = getenv("MNR_GAME_LOG_TIME") != NULL;   /* tests: seconds since boot */
    if (stamp) { printf("[game] @%.3f %s%s", plat_tick_ms64() / 1000.0, out, o && out[o - 1] == '\n' ? "" : "\n"); return; }
    printf("[game] %s%s", out, o && out[o - 1] == '\n' ? "" : "\n");
}

/* Community Hot Lap screen: the Modspot's Coming Attractions booth (the game's DLC Demo booth, COI 3) was a store
 * advert: its screen (KartParkDemoDome.gfx) shows the texts $KARTPARK_DLC_DEMO (title) and $OFFLINE_MESSAGE_DEMO_DOME
 * (body), and no button. The private server gives the booth a daily track: an archive Top Track or a track uploaded to
 * the server, every other day; Bombd sends it as COI 3's event, its TranslatedTrackName (+0xCC, 128 bytes, otherwise
 * unused for this booth) carrying the line to show. When that event arrives (it does before the booth and its screen
 * load), the two texts become "Community Hot Lap" and that line. The texts live in the game's dictionary: 0x14-byte
 * entries (+0xC key hash, +0x10 the text) that the loader (0x254ECC) inserts with 0x1D9A90; the key hash is 0x1DA4D0's
 * case-folded CRC-32 (table at 0xEFD8A0, start ~0). The title is rewritten in place; the body (the line, and how to race
 * the track, below) gets a buffer from the game's own string pool, which the dictionary frees with the rest. Without a
 * line (another server, or offline) nothing changes. */
static uint32_t loc_title_entry, loc_body_entry;
static uint32_t booth_cid;   /* today's Community Hot Lap track, from COI 3's event; 0 if none (the picture, below) */
static uint32_t hotlap_cid;  /* the Hot Lap booth's track (COI 2) */
static uint32_t loc_hash(const char *k) {
    uint32_t h = 0xFFFFFFFFu;
    for (; *k; k++) {
        int ch = (signed char)*k;
        if (ch >= 'a' && ch <= 'z') ch -= 0x20;
        h = (h << 8) ^ ld_u32(0xEFD8A0u + (((h >> 24) ^ (uint32_t)ch) & 0xFF) * 4);
    }
    return h;
}
void prehook_loc_insert(ctx_t *c) {   /* tree insert (tree, entry): only the dictionary loader's call */
    if ((uint32_t)c->lr != 0x255158u || !ARG32(1)) return;
    static uint32_t title, body;
    if (!title) { title = loc_hash("KARTPARK_DLC_DEMO"); body = loc_hash("OFFLINE_MESSAGE_DEMO_DOME"); }
    uint32_t h = ld_u32(ARG32(1) + 0xC);
    if (h == title) loc_title_entry = ARG32(1);
    else if (h == body) loc_body_entry = ARG32(1);
}
static void loc_set(uint32_t entry, const char *text) {   /* in place (the game owns the buffer), cut to its length */
    uint32_t a = ld_u32(entry + 0x10); if (!a) return;
    size_t room = 0; while (room < 1024 && ld_u8(a + (uint32_t)room)) room++;
    size_t n = strlen(text); if (n > room) n = room;
    while (n && ((unsigned char)text[n] & 0xC0) == 0x80) n--;   /* not inside a UTF-8 character */
    for (size_t i = 0; i < n; i++) st_u8(a + (uint32_t)i, (uint8_t)text[i]);
    st_u8(a + (uint32_t)n, 0);
}
static uint32_t booth_call(ctx_t *c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    c->r[3] = a; c->r[4] = b; c->r[5] = d; c->r[6] = e; c->r[7] = f;
    call_guest(c, fn);
    return (uint32_t)c->r[3];
}
#define BOOTH_TEXT 256
#define BOOTH_PROMPT "Press the X button to race it."
/* The game never opens this booth: switching the booths on (0x49BB50: their ring, arrow and "Examine") it leaves out
 * number 3. That number is this variable (hooks_v111.txt, 49bca0), no booth's once there is a track to race. */
uint32_t booth_closed = 3;
static int booth_race_on(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("MNR_BOOTH_RACE"); on = !e || *e != '0'; }
    return on;
}
static uint32_t booth_text;   /* our body text (guest), BOOTH_TEXT bytes */
static void booth_body(ctx_t *c, const char *text) {
    if (!booth_text || ld_u32(loc_body_entry + 0x10) != booth_text) {   /* the first time, or the dictionary was loaded again */
        static uint32_t tag; if (!tag) tag = gstrdup("mnr booth text", 14);
        ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
        uint32_t a = booth_call(&t, 0x001D70D0u, 0x01499A3Cu, BOOTH_TEXT, tag, 0, 1);   /* as the loader does (0x255194) */
        if (!a) { loc_set(loc_body_entry, text); return; }
        booth_text = a; st_u32(loc_body_entry + 0x10, a);
    }
    size_t n = strlen(text); if (n > BOOTH_TEXT - 1) n = BOOTH_TEXT - 1;
    while (n && text[n] && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    memcpy(gp(booth_text), text, n); st_u8(booth_text + (uint32_t)n, 0);
}
void prehook_coi_event(ctx_t *c) {   /* CircleOfInfluenceGameDescription (node, event settings 0x14C bytes) */
    uint32_t ev = ARG32(1);
    if (ev && ld_u32(ev + 0x70) == 2) hotlap_cid = ld_u32(ev + 0x40);
    if (!ev || (int32_t)ld_u32(ev + 0x70) != 3) return;
    char line[129]; unsigned n = 0;
    for (; n < 128 && ld_u8(ev + 0xCC + n); n++) line[n] = (char)ld_u8(ev + 0xCC + n);
    line[n] = 0;
    if (!n) return;
    { static int64_t id = -1; if (id < 0) { const char *e = getenv("MNR_BOOTH_TRACK"); id = e ? atoll(e) : 0; }   /* (tests: another track) */
      if (id > 0) st_u32(ev + 0x40, (uint32_t)id); }
    booth_cid = ld_u32(ev + 0x40);   /* the track, for the screen's picture (CreationId) */
    booth_closed = booth_race_on() && booth_cid ? 0xFF : 3;
    if (!loc_title_entry || !loc_body_entry) return;
    static char last[129];
    if (!strcmp(last, line) && ld_u32(loc_body_entry + 0x10) == booth_text) return;
    memcpy(last, line, sizeof last);
    loc_set(loc_title_entry, "Community Hot Laps");
    char body[BOOTH_TEXT]; snprintf(body, sizeof body, "%s%s", line, booth_race_on() ? "\n" BOOTH_PROMPT : "");
    booth_body(c, body);
    printf("[booth] Coming Attractions screen: Community Hot Laps - %s\n", line);
}

/* The screen's picture: its clips onlineImage and offlineImage draw the 256x256 external image
 * JumboTron_ComingAttract_Offline (the store advert). It becomes the day's track's preview, the way the Hot Lap screen
 * (UIScreenHotSeat::showOnline, 0x70BC8C, and its handleMessage, 0x70CABC) shows its track:
 * - a thumbnail downloader: 8 bytes, vtable 0x141F138 and the texture at +4; 0x65D7C8 makes a 256x256 texture,
 *   0x65D820 gives what the download writes to;
 * - a download request (0x14 bytes, 0x668620: texture, creation id, 1) and a message for the screen (0x50 bytes,
 *   0x668650: screen, screen name, request, 0x654264(id)), queued with 0x66D150 on [[0x137F3E0] + 0x14];
 * - when it's done the screen gets message [0x14F9AF0] (failed: [0x14F9AF4]), and 0x7D6990 (the screen's movie
 *   holder from vtable slot 0x1C, the image's name, the texture) swaps the image.
 * The Coming Attractions screen (UIScreenDemoDome, vtable 0x14235C8) opens with 0x70B128 (it loads the movie
 * FX_COI_DemoDome_D and sets +0x29 when the booth is on) and takes messages in 0x70B4CC. The texture is kept for the
 * session and put on the screen each time it opens; a new day's track downloads again. No track (another server, or
 * offline): nothing changes. */
static uint32_t booth_dl, booth_dl_cid;     /* our downloader (guest), and the track it holds or is fetching */
static int booth_dl_done;
static void booth_show(ctx_t *c, uint32_t screen) {   /* put the downloaded preview on the screen's picture */
    static uint32_t str, name;
    uint32_t tex = ld_u32(booth_dl + 4);
    if (!tex) return;
    uint32_t holder = booth_call(c, ld_u32(ld_u32(ld_u32(screen) + 0x1C)), screen, 0, 0, 0, 0);
    if (!holder) return;
    if (!str) { str = gmalloc(0x20); name = gstrdup("JumboTron_ComingAttract_Offline", 31); }
    booth_call(c, 0x001D959Cu, str, name, 0, 0, 0);          /* String(name) */
    booth_call(c, 0x007D6990u, holder, str, tex, 0, 0);
    booth_call(c, 0x001D4BE4u, str, 0, 0, 0, 0);             /* ~String */
    printf("[booth] Coming Attractions screen: the preview of track %u\n", booth_dl_cid);
}
static void booth_fetch(ctx_t *c, uint32_t screen) {   /* as UIScreenHotSeat::showOnline */
    static uint32_t tag, sname, str;
    if (!booth_dl) { booth_dl = gmalloc(8); st_u32(booth_dl, 0x0141F138u); st_u32(booth_dl + 4, 0); }
    if (!tag) {
        tag = gstrdup("UIScreenDemoDome::preview", 25); sname = gstrdup("UIScreenDemoDome", 16); str = gmalloc(0x20);
    }
    booth_call(c, 0x0065D7C8u, booth_dl, 0, 0, 0, 0);
    uint32_t req = booth_call(c, 0x001D7F80u, 0x14, tag, 0, 0, 0);
    if (req) {
        uint32_t into = booth_call(c, 0x0065D820u, booth_dl, 0, 0, 0, 0);
        booth_call(c, 0x00668620u, req, into, booth_cid, 1, 0);
    }
    uint32_t flag = booth_call(c, 0x00654264u, booth_cid, 0, 0, 0, 0) & 0xFF;
    uint32_t msg = booth_call(c, 0x001D7F80u, 0x50, tag, 0, 0, 0);
    if (!msg) { printf("[booth] Coming Attractions screen: no memory for the preview download\n"); return; }
    booth_call(c, 0x001D959Cu, str, sname, 0, 0, 0);
    booth_call(c, 0x00668650u, msg, screen, str, req, flag);
    booth_call(c, 0x001D4BE4u, str, 0, 0, 0, 0);
    booth_call(c, 0x0066D150u, ld_u32(ld_u32(0x0137F3E0u) + 0x14), msg, 0, 0, 0);
    printf("[booth] Coming Attractions screen: downloading the preview of track %u\n", booth_cid);
}
void f_0070b128_orig(ctx_t *restrict c);
void hook_demodome_open(ctx_t *c) {   /* UIScreenDemoDome open (screen, node) */
    uint32_t screen = (uint32_t)c->r[3];
    f_0070b128_orig(c);
    if (!booth_cid || !screen || !ld_u8(screen + 0x29)) return;
    ctx_t sv = *c;
    if (booth_dl_done && booth_dl_cid == booth_cid) booth_show(c, screen);
    else { booth_dl_cid = booth_cid; booth_dl_done = 0; booth_fetch(c, screen); }
    *c = sv;
}
static void booth_picture_msg(ctx_t *c) {
    if (!booth_dl || booth_dl_done) return;
    uint32_t m = (uint32_t)c->r[4];
    if (m == ld_u32(0x014F9AF4u)) { printf("[booth] Coming Attractions screen: the preview download failed\n"); return; }
    if (m != ld_u32(0x014F9AF0u)) return;
    ctx_t sv = *c;
    booth_dl_done = 1;
    booth_show(c, (uint32_t)c->r[3]);
    *c = sv;
}

/* X on that screen races the track, as X on the Hot Lap booth's does (UIScreenHotSeat: CreateCoiGame, 0x70D070, and
 * OnTrackDownloaded, 0x70C524). A track the game doesn't have is downloaded first, behind the game's own "downloading"
 * message with Cancel. The Hot Lap booth's download is only for the race (Data\Remote, deleted back in the ModSpot), so
 * this one is the Download button's: a request (84 bytes; 0x665770: screen, a name to cancel it by, type, id) queued on
 * the creation manager with 0x66CC28, which saves the track with the player's downloads and tells the screen
 * ([0x14F5D38] done; [0x14F5D3C], [0x14F5D40] and [0x14F5D44] failed); 0x66DD50 cancels it. The race is then made by 0x70C524 itself: it takes the
 * booth's event from the screen's booth number (+44) and sets the race type, laps and speed of the Hot Lap booth. That
 * screen has fields ours doesn't (+42: waiting for the track, +72: its downloads), so it gets a stand-in with only those.
 * MNR_BOOTH_RACE=0: the screen only shows the track. */
static int booth_wait;           /* 1 downloading, 2 the "download failed" message is up */
static uint32_t booth_name;      /* the request's name (a String of the game's) */
static uint32_t booth_raced;     /* the track of the last race started here */
static void booth_dialog(ctx_t *t, uint32_t screen, uint32_t text, uint32_t button, uint32_t msg) {   /* text, button: strings of the game's */
    static uint32_t s; if (!s) s = gmalloc(0x60);
    booth_call(t, 0x001D959Cu, s, 0x00D59350u, 0, 0, 0);   /* String(""), as the Hot Lap screen's */
    booth_call(t, 0x001D959Cu, s + 0x20, text, 0, 0, 0);
    booth_call(t, 0x001D959Cu, s + 0x40, button, 0, 0, 0);
    t->r[8] = 0; booth_call(t, 0x006AE994u, screen, s, s + 0x20, s + 0x40, ld_u32(msg));
    for (uint32_t i = 0; i < 0x60; i += 0x20) booth_call(t, 0x001D4BE4u, s + i, 0, 0, 0, 0);
}
static void booth_failed(ctx_t *t, uint32_t screen) {
    booth_dialog(t, screen, 0x00DEA2D0u /* $HOT_LAP_DOWNLOAD_FAILED */, 0x00DD5178u /* $OK */, 0x014FA534u);
    booth_wait = 2;
}
static void booth_race(ctx_t *t, uint32_t screen) {
    static uint32_t hs;   /* the stand-in */
    if (!hs) { hs = gmalloc(0x80); memset(gp(hs), 0, 0x80); st_u32(hs + 72, hs + 72); st_u32(hs + 76, hs + 72); }   /* (+72: an empty list) */
    st_u8(hs + 42, 1); st_u32(hs + 44, ld_u32(screen + 44));
    t->r[8] = 1; t->r[9] = 0;   /* downloaded; nothing to add to the list, no message to close */
    printf("[booth] Community Hot Laps: racing track %u\n", booth_cid);
    booth_raced = booth_cid;
    booth_call(t, 0x0070C524u, hs, 0, 0, 0, 0);
}
/* That race is set up as the Hot Lap booth's, with board 2 (setup +0x2C8), the Hot Lap's. There is one such board, the
 * day's, and the game asks for it without the track: the ghosts, the times list and the best time shown at the finish were
 * the regular Hot Lap's. The server keeps a lap of another track on that track's Time Trial board, so these ask for that
 * one (0): the ghosts (0x50A57C: track, board; the lap is sent under the same board) and the best time (0x65CA58 asks,
 * 0x65CBE0 drops it: manager, race type, board, track). */
static uint32_t booth_board(uint32_t track, uint32_t board, const char *what) {
    if (board != 2 || !track || track != booth_raced || track == hotlap_cid) return board;
    if (what) printf("[booth] Community Hot Laps: %s from track %u's own board (today's Hot Lap: track %u)\n", what, track, hotlap_cid);
    return 0;
}
void prehook_track_ghosts(ctx_t *c) { c->r[4] = booth_board(ARG32(0), ARG32(1), "ghosts"); }
void prehook_best_time(ctx_t *c) { c->r[5] = booth_board(ARG32(3), ARG32(2), "best time"); }
void prehook_best_time_drop(ctx_t *c) { c->r[5] = booth_board(ARG32(3), ARG32(2), NULL); }
static int booth_have(ctx_t *t, uint32_t id) {   /* the game knows the track's file, and it's there */
    static uint32_t s; if (!s) { s = gmalloc(64); memset(gp(s), 0, 64); }
    t->r[3] = s; t->r[4] = SO_TRACKS_MGR(); t->r[5] = id; call_guest(t, 0x0064F4E0u);
    int ok = ld_u32(s + 16) && booth_call(t, 0x007C78B8u, ld_u32(s + 12), 0, 0, 0, 0) != 0;
    booth_call(t, 0x001D4BE4u, s, 0, 0, 0, 0);
    return ok;
}
static void booth_start(ctx_t *t, uint32_t screen) {
    if (booth_have(t, booth_cid)) { booth_race(t, screen); return; }
    static uint32_t tag;
    if (!tag) { tag = gstrdup("CommunityHotLap", 15); booth_name = gmalloc(0x20); booth_call(t, 0x001D959Cu, booth_name, tag, 0, 0, 0); }
    uint32_t req = booth_call(t, 0x001D7F80u, 84, tag, 0, 0, 0);
    if (!req) { booth_failed(t, screen); return; }
    booth_call(t, 0x00665770u, req, screen, booth_name, 1 /* a track */, booth_cid);
    printf("[booth] Community Hot Laps: downloading track %u\n", booth_cid);
    booth_wait = 1;
    booth_dialog(t, screen, 0x00DEA460u /* $HOT_LAP_DOWNLOADING */, 0x00DDEA08u /* $CANCEL */, 0x014FA530u);
    if (booth_call(t, 0x0066CC28u, SO_TRACKS_MGR(), req, 0, 0, 0)) printf("[booth] Community Hot Laps: that download is already queued\n");
}
static void booth_cancel(ctx_t *t) {
    booth_wait = 0; booth_call(t, 0x0066DD50u, SO_TRACKS_MGR(), booth_name, 0, 0, 0);
    printf("[booth] Community Hot Laps: the download of track %u was cancelled\n", booth_cid);
}
static void booth_downloaded(ctx_t *t, uint32_t screen, int ok) {
    booth_wait = 0;
    int here = ld_u8(screen + 40);   /* the booth is still open */
    printf("[booth] Community Hot Laps: download of track %u %s%s\n", booth_cid, ok ? "done" : "failed", here ? "" : " (the booth is closed)");
    if (!here) return;
    if (ok && booth_have(t, booth_cid)) { booth_race(t, screen); return; }
    booth_call(t, 0x002540D4u, ld_u32(0x013819D0u), 1, 0, 0, 0);   /* close the "downloading" message */
    booth_failed(t, screen);
}
/* Test Drive (the track editor's button): MNR_TEST_FILE=<path>; the launcher writes a track's creation id there. A game that
 * starts with one pressed through its title screen by itself; once the player is in the ModSpot, the race is set up as the
 * Hot Lap booth sets up its own (0x70C524): the player's race setup (0x478DE4), sent to the session (0x474FAC), and on to
 * the race (0x474040, state 3). Also later: the file is looked at whenever the player is in the ModSpot. */
static void test_drive(ctx_t *c, unsigned *d1, unsigned *d2) {
    static const char *path; static int init, boot, id; static uint64_t next, since;
    uint64_t now = plat_tick_ms64();
    if (!init) { init = 1; const char *e = getenv("MNR_TEST_FILE"); path = e && *e ? e : NULL; FILE *f = path ? fopen(path, "rb") : NULL; if (f) { boot = 1; fclose(f); } }
    if (!path) return;
    int spot = pcst_in_modspot();
    if (boot && !spot && !race_track_opened) {   /* the title screen: Start, then Cross, as MNR_AUTOPRESS */
        uint32_t t = (uint32_t)now % 3000;
        if (t < 200) *d1 |= 0x08; else if (t >= 1500 && t < 1700) *d2 |= 0x40;
    }
    if (!spot) { since = 0; return; }
    boot = 0; if (!since) since = now;
    if (now < next || now - since < 1500) return;
    next = now + 500;
    FILE *f = fopen(path, "rb"); if (!f) return;
    char line[32] = ""; size_t n = fread(line, 1, sizeof line - 1, f); fclose(f); line[n] = 0; id = atoi(line);
    if (id <= 0) { remove(path); return; }
    ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
    uint32_t me = booth_call(&t, 0x00477420u, 0, 0, 0, 0, 0), sid = me >= 0x10000 ? ld_u32(me + 476) : 0;
    if (!sid) return;
    remove(path);
    if (!booth_have(&t, (uint32_t)id)) { printf("[testdrive] track %d: the game doesn't know it\n", id); np_notice("Restart the game to test drive a track saved since it started."); return; }
    uint32_t rs = booth_call(&t, 0x00478DE4u, me, sid, 1, 0, 0);
    if (rs < 0x10000) { printf("[testdrive] no race setup\n"); return; }
    printf("[testdrive] track %d, setup %08x, thread %lu\n", id, rs, plat_thread_id());
    /* What the track menus hand over (100 bytes, 0x481240): +64 the track, +68 how many race, +76 laps, +80 speed (2 the
     * fastest), +84 the kind of race (1 action), +88 board, +92, +96. Alone on the track, three laps. */
    static uint32_t info; if (!info) info = gmalloc(112);
    memset(gp(info), 0, 112); st_u32(info + 64, (uint32_t)id); st_u32(info + 68, 1); st_u32(info + 76, 3); st_u32(info + 80, 2); st_u32(info + 84, 1); st_u32(info + 92, 1); st_u32(info + 96, 1);
    booth_call(&t, 0x00481240u, rs, info, 0, 0, 0);
    booth_call(&t, 0x00471EC8u, 0, 0, 0, 0, 0); booth_call(&t, 0x00474FACu, (uint32_t)t.r[3], sid, 0, 0, 0);
    booth_call(&t, 0x00471EC8u, 0, 0, 0, 0, 0); booth_call(&t, 0x00474040u, (uint32_t)t.r[3], 3, 0, 0, 0);
}
void f_0070b4cc_orig(ctx_t *restrict c);
/* An open booth shows the movie's "active" page, whose texts and picture are the clip offlineScreen: 617 frames that
 * play round, the text and the picture (41 to 260) and then "Closed... connect to online" (410 to 617, 7 seconds of
 * every 21). It is held on the first while the booth is open, and plays on when the player leaves. */
static void booth_page(ctx_t *c, uint32_t screen, int hold) {
    static uint32_t stop, play, num, none;
    if (!stop) { stop = gstrdup("offlineScreen.gotoAndStop", 25); play = gstrdup("offlineScreen.play", 18); num = gstrdup("%d", 2); none = gstrdup("", 0); }
    ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
    uint32_t holder = booth_call(&t, ld_u32(ld_u32(ld_u32(screen) + 0x1C)), screen, 0, 0, 0, 0), movie = holder ? ld_u32(holder + 80) : 0;
    if (movie) booth_call(&t, 0x00A677A4u, movie, hold ? stop : play, hold ? num : none, hold ? 100 : 0, 0);   /* Invoke(method, format, ...) */
}
void hook_demodome_msg(ctx_t *c) {   /* UIScreenDemoDome::handleMessage (screen, message, its data): 1 = taken */
    uint32_t screen = (uint32_t)c->r[3], m = (uint32_t)c->r[4];
    static int log = -1; if (log < 0) log = getenv("MNR_BOOTH_LOG") != NULL;
    if (log) { static int n; if (n++ < 400) printf("[booth] message 0x%08x (screen on %u, wait %d)\n", m, ld_u8(screen + 40), booth_wait); }
    booth_picture_msg(c);
    ctx_t t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL;
    if (booth_wait == 1) {
        int ok = m == ld_u32(0x014F5D38u);
        if (ok || m == ld_u32(0x014F5D3Cu) || m == ld_u32(0x014F5D40u) || m == ld_u32(0x014F5D44u)) { booth_downloaded(&t, screen, ok); c->r[3] = 1; return; }
        if (m == ld_u32(0x014FA530u)) { booth_cancel(&t); c->r[3] = 1; return; }   /* Cancel */
    }
    if (booth_wait == 2 && m == ld_u32(0x014FA534u)) { booth_wait = 0; c->r[3] = 1; return; }
    if (booth_race_on() && booth_cid && m == ld_u32(0x014F9838u) && ld_u8(screen + 40)   /* X, with no message box open */
        && !booth_call(&t, 0x00254824u, ld_u32(0x013819D0u), 0, 0, 0, 0)) { booth_start(&t, screen); c->r[3] = 1; return; }
    int open = ld_u8(screen + 40);
    f_0070b4cc_orig(c);
    if (booth_race_on() && ld_u8(screen + 40) != open) {
        booth_page(c, screen, !open);
        if (open && booth_wait == 1) { t = *c; t.r[1] = (t.r[1] - 2048) & ~15ULL; booth_cancel(&t); }   /* closed by the game (connection lost) */
        booth_wait = 0;
    }
}

/* Voice chat (debug, MNR_VOICE_LOG=1): each step of the game's NetCodeVoipPlayer setup that ends in cellVoiceInit */
static void voice_trace(ctx_t *c, const char *what) {
    static int on = -1; if (on < 0) on = getenv("MNR_VOICE_LOG") != NULL;
    static int n; if (!on || n++ > 200) return;
    printf("[voice] %s (lr 0x%08x, r3 0x%08x r4 0x%08x)\n", what, (uint32_t)c->lr, (uint32_t)R(3), (uint32_t)R(4));
}
void prehook_voice_a(ctx_t *c) { voice_trace(c, "8eb484 (vtable slot 22)"); }
void prehook_voice_b(ctx_t *c) { voice_trace(c, "91c168"); }
void prehook_voice_c(ctx_t *c) { voice_trace(c, "91b684"); }
void prehook_voice_d(ctx_t *c) { voice_trace(c, "91aacc"); }
void prehook_voice_e(ctx_t *c) { voice_trace(c, "91a7f0 (calls cellVoiceInit)"); }
void prehook_voice_f(ctx_t *c) { voice_trace(c, "8ef6d0 (voip ctor A)"); }
void prehook_voice_g(ctx_t *c) { voice_trace(c, "8efc78 (voip ctor B)"); }
void prehook_voice_h(ctx_t *c) { voice_trace(c, "8f01fc (voip ctor C)"); }
void prehook_voice_i(ctx_t *c) { voice_trace(c, "8d7c84 (calls ctor C)"); }

/* voice object methods (debug, MNR_VOICE_LOG=1): the first calls of each */
static void voice_m(ctx_t *c, int slot, int *n) { if (*n < 3) { (*n)++; char w[48]; snprintf(w, sizeof w, "method slot %d", slot); voice_trace(c, w); } }
void prehook_vm_2(ctx_t *c) { static int n; voice_m(c, 2, &n); }
void prehook_vm_3(ctx_t *c) { static int n; voice_m(c, 3, &n); }
void prehook_vm_4(ctx_t *c) { static int n; voice_m(c, 4, &n); }
void prehook_vm_5(ctx_t *c) { static int n; voice_m(c, 5, &n); }
void prehook_vm_6(ctx_t *c) { static int n; voice_m(c, 6, &n); }
void prehook_vm_8(ctx_t *c) { static int n; voice_m(c, 8, &n); }
void prehook_vm_9(ctx_t *c) { static int n; voice_m(c, 9, &n); }
void prehook_vm_10(ctx_t *c) { static int n; voice_m(c, 10, &n); }
void prehook_vm_11(ctx_t *c) { static int n; voice_m(c, 11, &n); }
void prehook_vm_12(ctx_t *c) { static int n; voice_m(c, 12, &n); }
void prehook_vm_13(ctx_t *c) { static int n; voice_m(c, 13, &n); }
void prehook_vm_14(ctx_t *c) { static int n; voice_m(c, 14, &n); }
void prehook_vm_15(ctx_t *c) { static int n; voice_m(c, 15, &n); }
void prehook_vm_18(ctx_t *c) { static int n; voice_m(c, 18, &n); }
void prehook_vm_19(ctx_t *c) { static int n; voice_m(c, 19, &n); }
void prehook_vm_20(ctx_t *c) { static int n; voice_m(c, 20, &n); }
void prehook_vm_21(ctx_t *c) { static int n; voice_m(c, 21, &n); }
void prehook_vm_23(ctx_t *c) { static int n; voice_m(c, 23, &n); }
void prehook_vm_24(ctx_t *c) { static int n; voice_m(c, 24, &n); }
void prehook_vm_25(ctx_t *c) { static int n; voice_m(c, 25, &n); }
void prehook_vm_26(ctx_t *c) { static int n; voice_m(c, 26, &n); }
void prehook_vm_113(ctx_t *c) { static int n; voice_m(c, 113, &n); }
void prehook_vm_114(ctx_t *c) { static int n; voice_m(c, 114, &n); }
void prehook_vm_1113(ctx_t *c) { static int n; voice_m(c, 1113, &n); }
void prehook_vm_1114(ctx_t *c) { static int n; voice_m(c, 1114, &n); }
void prehook_vm_1115(ctx_t *c) { static int n; voice_m(c, 1115, &n); }
