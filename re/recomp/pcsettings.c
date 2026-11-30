/* pc_settings.ini access (pcsettings.h). Windows: the Win32 profile calls, unchanged. Elsewhere: a portable INI reader
 * and writer (whole-file rewrite through a temporary file and a rename, so a crash never leaves half a file). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "host.h"
#include "pcsettings.h"

#ifdef _WIN32
#include <windows.h>
int pcs_get_int_in(const char *path, const char *section, const char *key, int def) {
    return (int)GetPrivateProfileIntA(section, key, def, path);
}
void pcs_get_str_in(const char *path, const char *section, const char *key, const char *def, char *out, size_t cap) {
    GetPrivateProfileStringA(section, key, def, out, (DWORD)cap, path);
}
int pcs_set_str_in(const char *path, const char *section, const char *key, const char *value) {
    return WritePrivateProfileStringA(section, key, value, path) != 0;
}
#else
static plat_mutex_t pcs_lock;   /* one writer at a time in this process (the window thread's hotkeys, the voice thread) */
static void pcs_enter(void) {
    static volatile int32_t init_state;   /* 0 none, 1 initialising, 2 ready */
    if (PLAT_ATOMIC_LOAD(&init_state) != 2) {
        if (PLAT_ATOMIC_CMPXCHG(&init_state, 1, 0) == 0) { plat_mutex_init(&pcs_lock); PLAT_ATOMIC_STORE(&init_state, 2); }
        else while (PLAT_ATOMIC_LOAD(&init_state) != 2) plat_yield();
    }
    plat_mutex_lock(&pcs_lock);
}
static void pcs_leave(void) { plat_mutex_unlock(&pcs_lock); }

static char *read_all(const char *path, size_t *len) {   /* the file + a NUL, NULL if missing */
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0; char *b = malloc(cap);
    for (;;) {
        if (!b) { fclose(f); return NULL; }
        size_t r = fread(b + n, 1, cap - n - 1, f); n += r;
        if (r == 0) break;
        if (n + 1 >= cap) { cap *= 2; char *nb = realloc(b, cap); if (!nb) { free(b); fclose(f); return NULL; } b = nb; }
    }
    fclose(f);
    b[n] = 0; if (len) *len = n;
    return b;
}
static int is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
/* [s, e) trimmed of blanks */
static void trim(const char **s, const char **e) { while (*s < *e && is_blank(**s)) (*s)++; while (*e > *s && is_blank((*e)[-1])) (*e)--; }
static int name_is(const char *s, const char *e, const char *name) { size_t n = strlen(name); return (size_t)(e - s) == n && plat_strnicmp(s, name, n) == 0; }
/* One line [ls, le) (no '\n'): 1 = a section header (name in *ns..*ne), 2 = key=value (key *ns..*ne, value *vs..*ve), 0 other */
static int parse_line(const char *ls, const char *le, const char **ns, const char **ne, const char **vs, const char **ve) {
    const char *s = ls, *e = le; trim(&s, &e);
    if (s == e || *s == ';') return 0;
    if (*s == '[') {
        const char *c = memchr(s, ']', (size_t)(e - s));
        if (!c) return 0;
        *ns = s + 1; *ne = c; trim(ns, ne);
        return 1;
    }
    const char *eq = memchr(s, '=', (size_t)(e - s));
    if (!eq) return 0;
    *ns = s; *ne = eq; trim(ns, ne);
    *vs = eq + 1; *ve = e; trim(vs, ve);
    if (*ve - *vs >= 2 && ((**vs == '"' && (*ve)[-1] == '"') || (**vs == '\'' && (*ve)[-1] == '\''))) { (*vs)++; (*ve)--; }
    return 2;
}
/* Finds the key: 1 found (value in *vs..*ve); also where its line is and where its section ends (for a write). */
typedef struct { const char *vs, *ve; size_t line_from, line_to; long sec_end; } found_t;   /* sec_end: -1 no such section */
static int find_key(const char *b, size_t n, const char *section, const char *key, found_t *f) {
    int in = 0; f->sec_end = -1;
    for (size_t i = 0; i < n; ) {
        const char *ls = b + i, *nl = memchr(ls, '\n', n - i), *le = nl ? nl : b + n;
        size_t next = nl ? (size_t)(nl - b) + 1 : n;
        const char *ns, *ne, *vs, *ve;
        int k = parse_line(ls, le, &ns, &ne, &vs, &ve);
        if (k == 1) in = name_is(ns, ne, section);
        else if (k == 2 && in && name_is(ns, ne, key)) { f->vs = vs; f->ve = ve; f->line_from = i; f->line_to = next; return 1; }
        if (in && (k == 2 || k == 1)) f->sec_end = (long)next;   /* after the section's last key (or its header) */
        i = next;
    }
    return 0;
}

int pcs_get_int_in(const char *path, const char *section, const char *key, int def) {
    char v[64]; pcs_get_str_in(path, section, key, "", v, sizeof v);
    if (!v[0]) return def;             /* missing or empty: the default (as Windows) */
    return (int)strtol(v, NULL, 10);   /* no digits: 0 */
}
void pcs_get_str_in(const char *path, const char *section, const char *key, const char *def, char *out, size_t cap) {
    if (!cap) return;
    pcs_enter();
    size_t n; char *b = read_all(path, &n);
    found_t f;
    if (b && find_key(b, n, section, key, &f)) {
        size_t l = (size_t)(f.ve - f.vs); if (l > cap - 1) l = cap - 1;
        memcpy(out, f.vs, l); out[l] = 0;
    } else snprintf(out, cap, "%s", def ? def : "");
    free(b);
    pcs_leave();
}
int pcs_set_str_in(const char *path, const char *section, const char *key, const char *value) {
    pcs_enter();
    size_t n = 0; char *b = read_all(path, &n);
    if (!b) { b = calloc(1, 1); n = 0; }
    char tmp[PLAT_PATH_MAX + 16]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *o = b ? fopen(tmp, "wb") : NULL;
    int ok = 0;
    if (o) {
        found_t f;
        if (find_key(b, n, section, key, &f)) {   /* replace the line, keep its line ending */
            const char *le = b + f.line_to; int crlf = f.line_to >= 2 && le[-1] == '\n' && le[-2] == '\r';
            fwrite(b, 1, f.line_from, o);
            fprintf(o, "%s=%s%s", key, value, f.line_to > f.line_from && le[-1] == '\n' ? (crlf ? "\r\n" : "\n") : "");
            fwrite(b + f.line_to, 1, n - f.line_to, o);
        } else if (f.sec_end >= 0) {   /* add it at the end of its section */
            size_t at = (size_t)f.sec_end;
            fwrite(b, 1, at, o);
            if (at && b[at - 1] != '\n') fputc('\n', o);
            fprintf(o, "%s=%s\n", key, value);
            fwrite(b + at, 1, n - at, o);
        } else {   /* a new section at the end */
            fwrite(b, 1, n, o);
            if (n && b[n - 1] != '\n') fputc('\n', o);
            fprintf(o, "[%s]\n%s=%s\n", section, key, value);
        }
        ok = fflush(o) == 0;
        ok = (fclose(o) == 0) && ok;
        if (ok) ok = plat_rename(tmp, path);
        if (!ok) plat_remove(tmp);
    }
    free(b);
    pcs_leave();
    return ok;
}
#endif

int pcs_get_int(const char *section, const char *key, int def) { return pcs_get_int_in(mnr_settings_path(), section, key, def); }
void pcs_get_str(const char *section, const char *key, const char *def, char *out, size_t cap) { pcs_get_str_in(mnr_settings_path(), section, key, def, out, cap); }
int pcs_set_str(const char *section, const char *key, const char *value) { return pcs_set_str_in(mnr_settings_path(), section, key, value); }
