/*
 * Settings store: the registry and win.ini, as files in the data folder.
 *
 *   <data>/registry.reg  regedit format (UTF-16 with BOM as reg.exe exports it,
 *                        or ANSI); seeded by copying an export of the user's
 *                        HKCU\Software\Team17SoftwareLTD key there.
 *   <data>/win.ini       profile strings ([NetSettings]: name, flag, addresses).
 *
 * Every change is written back at once. The real Windows registry is never
 * touched by the portable host.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"
#include "settings.h"

static SDL_Mutex *g_lock;

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

typedef struct RegValue {
    char *name;            /* "" = default value */
    uint32_t type;
    uint8_t *data;
    uint32_t size;
    struct RegValue *next;
} RegValue;

typedef struct RegKey {
    char *path;            /* full path, original case: HKEY_CURRENT_USER\Software\... */
    RegValue *values;
    struct RegKey *next;
} RegKey;

static RegKey *g_keys;
static int g_reg_dirty;

static RegKey *key_find(const char *path)
{
    RegKey *k;
    for (k = g_keys; k; k = k->next)
        if (!SDL_strcasecmp(k->path, path)) return k;
    return NULL;
}

static RegKey *key_create(const char *path)
{
    RegKey *k = key_find(path), **tail;
    char parent[1024], *slash;
    if (k) return k;
    /* Parents exist too, as in a real registry. */
    snprintf(parent, sizeof(parent), "%s", path);
    slash = strrchr(parent, '\\');
    if (slash) { *slash = 0; if (strchr(parent, '\\')) key_create(parent); }
    k = (RegKey *)calloc(1, sizeof(*k));
    k->path = SDL_strdup(path);
    for (tail = &g_keys; *tail; tail = &(*tail)->next) {}
    *tail = k;
    return k;
}

static RegValue *value_find(RegKey *k, const char *name)
{
    RegValue *v;
    for (v = k->values; v; v = v->next)
        if (!SDL_strcasecmp(v->name, name)) return v;
    return NULL;
}

static void value_set(RegKey *k, const char *name, uint32_t type, const void *data, uint32_t size)
{
    RegValue *v = value_find(k, name), **tail;
    if (!v) {
        v = (RegValue *)calloc(1, sizeof(*v));
        v->name = SDL_strdup(name);
        for (tail = &k->values; *tail; tail = &(*tail)->next) {}
        *tail = v;
    }
    free(v->data);
    v->data = (uint8_t *)malloc(size ? size : 1);
    if (size) memcpy(v->data, data, size);
    v->size = size;
    v->type = type;
}

/* ---- .reg text ---- */

static char *read_text_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *raw;
    char *out;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    raw = (uint8_t *)malloc((size_t)n + 2);
    if (fread(raw, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(raw); return NULL; }
    fclose(f);
    raw[n] = raw[n + 1] = 0;
    if (n >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        /* UTF-16 LE: keep Latin-1, the game's text is Windows-1252. */
        long i, j = 0;
        out = (char *)malloc((size_t)n / 2 + 1);
        for (i = 2; i + 1 < n; i += 2) {
            unsigned c = raw[i] | (raw[i + 1] << 8);
            out[j++] = c < 256 ? (char)c : '?';
        }
        out[j] = 0;
        free(raw);
        return out;
    }
    return (char *)raw;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Parses a quoted string at s (after the opening quote); writes the unescaped
 * text to out and returns the position after the closing quote. */
static const char *parse_quoted(const char *s, char *out, size_t n)
{
    size_t j = 0;
    while (*s && *s != '"') {
        char c = *s++;
        if (c == '\\' && *s) c = *s++;
        if (j + 1 < n) out[j++] = c;
    }
    out[j] = 0;
    return *s == '"' ? s + 1 : s;
}

static void reg_parse(char *text)
{
    RegKey *cur = NULL;
    char *line = text, *next;
    char logical[65536];
    while (line && *line) {
        size_t L = 0;
        /* Join continuation lines (hex data ends lines with a backslash). */
        logical[0] = 0;
        for (;;) {
            size_t n;
            next = strpbrk(line, "\r\n");
            n = next ? (size_t)(next - line) : strlen(line);
            while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
            if (L + n >= sizeof(logical)) n = sizeof(logical) - L - 1;
            memcpy(logical + L, line, n);
            L += n;
            logical[L] = 0;
            if (next) { while (*next == '\r' || *next == '\n') next++; }
            line = next;
            if (L && logical[L - 1] == '\\' && line) {
                L--;
                while (*line == ' ' || *line == '\t') line++;
                continue;
            }
            break;
        }
        {
            char *p = logical;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') {
                char *e = strrchr(p, ']');
                if (e) { *e = 0; cur = p[1] == '-' ? NULL : key_create(p + 1); }
            } else if (cur && (*p == '"' || *p == '@')) {
                char name[512], sval[8192];
                const char *q;
                if (*p == '@') { name[0] = 0; q = p + 1; }
                else q = parse_quoted(p + 1, name, sizeof(name));
                if (*q != '=') continue;
                q++;
                if (*q == '"') {
                    parse_quoted(q + 1, sval, sizeof(sval));
                    value_set(cur, name, 1, sval, (uint32_t)strlen(sval) + 1);
                } else if (!strncmp(q, "dword:", 6)) {
                    uint32_t d = (uint32_t)strtoul(q + 6, NULL, 16);
                    value_set(cur, name, 4, &d, 4);
                } else if (!strncmp(q, "hex", 3)) {
                    uint32_t type = 3, n = 0;
                    uint8_t *buf = (uint8_t *)malloc(strlen(q) / 2 + 1);
                    q += 3;
                    if (*q == '(') { type = (uint32_t)strtoul(q + 1, (char **)&q, 16); if (*q == ')') q++; }
                    if (*q == ':') q++;
                    while (*q) {
                        int a = hexval(q[0]), b = a >= 0 ? hexval(q[1]) : -1;
                        if (a >= 0 && b >= 0) { buf[n++] = (uint8_t)(a * 16 + b); q += 2; }
                        else q++;
                    }
                    value_set(cur, name, type, buf, n);
                    free(buf);
                }
            }
        }
    }
}

static void write_quoted(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        fputc(*s, f);
    }
    fputc('"', f);
}

static void reg_save(void)
{
    char path[1200], tmp[1210];
    FILE *f;
    RegKey *k;
    RegValue *v;
    uint32_t i;
    snprintf(path, sizeof(path), "%s/registry.reg", g_host_data_dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) { port_log("[REG] cannot write %s\n", tmp); return; }
    fprintf(f, "REGEDIT4\r\n");
    for (k = g_keys; k; k = k->next) {
        fprintf(f, "\r\n[%s]\r\n", k->path);
        for (v = k->values; v; v = v->next) {
            if (v->name[0]) write_quoted(f, v->name); else fputc('@', f);
            fputc('=', f);
            if (v->type == 1 && v->size && !v->data[v->size - 1] && !memchr(v->data, 0, v->size - 1)) {
                write_quoted(f, (const char *)v->data);
            } else if (v->type == 4 && v->size == 4) {
                fprintf(f, "dword:%08x", *(uint32_t *)v->data);
            } else {
                if (v->type == 3) fprintf(f, "hex:"); else fprintf(f, "hex(%x):", v->type);
                for (i = 0; i < v->size; i++) fprintf(f, i ? ",%02x" : "%02x", v->data[i]);
            }
            fprintf(f, "\r\n");
        }
    }
    fclose(f);
    remove(path);
    rename(tmp, path);
    g_reg_dirty = 0;
}

/* ---- the API side (advapi32.c) ---- */

static const char *root_name(uint32_t hkey)
{
    switch (hkey) {
    case 0x80000000u: return "HKEY_CLASSES_ROOT";
    case 0x80000001u: return "HKEY_CURRENT_USER";
    case 0x80000002u: return "HKEY_LOCAL_MACHINE";
    case 0x80000003u: return "HKEY_USERS";
    case 0x80000005u: return "HKEY_CURRENT_CONFIG";
    default: return NULL;
    }
}

int reg_join(const char *base, const char *sub, char *out, size_t n)
{
    if (!base) return 0;
    if (sub && *sub) {
        while (*sub == '\\') sub++;
        snprintf(out, n, "%s\\%s", base, sub);
    } else {
        snprintf(out, n, "%s", base);
    }
    /* No trailing backslash. */
    {
        size_t L = strlen(out);
        while (L && out[L - 1] == '\\') out[--L] = 0;
    }
    return 1;
}

const char *reg_root_path(uint32_t hkey) { return root_name(hkey); }

int reg_key_exists(const char *path)
{
    int r;
    SDL_LockMutex(g_lock);
    r = key_find(path) != NULL || !strchr(path, '\\');
    SDL_UnlockMutex(g_lock);
    return r;
}

void reg_key_create(const char *path)
{
    SDL_LockMutex(g_lock);
    if (!key_find(path)) { key_create(path); reg_save(); }
    SDL_UnlockMutex(g_lock);
}

/*
 * Options this host decides. WA's options screens still show them, but what is picked
 * there is not kept, and the game always reads the value below:
 * - Renderer: OpenGL (shader) is the only renderer this host has (opengl.c);
 * - Android: no windowed mode (the window is the screen), no WormKit modules (Windows
 *   DLLs: nothing to load them).
 * And on Android a match size (Options' list or "Custom Resolution") that is not one
 * of the screen's own shape (user32.c) reads as unset, so WA takes the default size.
 */
#define OPTIONS_KEY "HKEY_CURRENT_USER\\Software\\Team17SoftwareLTD\\WormsArmageddon\\Options"
static const struct { const char *name; uint32_t value; int android_only; } k_locked[] = {
    { "Renderer", 6, 0 },
    { "WindowedMode", 0, 1 },
    { "LoadWormKitModules", 0, 1 },
};

static int option_locked(const char *path, const char *name, uint32_t *value)
{
    size_t i;
    if (!name || SDL_strcasecmp(path, OPTIONS_KEY)) return 0;
    for (i = 0; i < sizeof(k_locked) / sizeof(k_locked[0]); i++) {
#ifndef __ANDROID__
        if (k_locked[i].android_only) continue;
#endif
        if (!SDL_strcasecmp(name, k_locked[i].name)) { *value = k_locked[i].value; return 1; }
    }
    return 0;
}

#ifdef __ANDROID__
extern int w32_screen_mode_ok(int w, int h);

/* Caller holds g_lock. */
static int match_size_bad(const char *path, const char *name)
{
    RegKey *k;
    RegValue *x, *y;
    if (!name || SDL_strcasecmp(path, OPTIONS_KEY)) return 0;
    if (SDL_strcasecmp(name, "DisplayXSize") && SDL_strcasecmp(name, "DisplayYSize")) return 0;
    k = key_find(path);
    x = k ? value_find(k, "DisplayXSize") : NULL;
    y = k ? value_find(k, "DisplayYSize") : NULL;
    if (!x || !y || x->size != 4 || y->size != 4) return 0;
    return !w32_screen_mode_ok((int)*(uint32_t *)x->data, (int)*(uint32_t *)y->data);
}
#endif

int reg_value_get(const char *path, const char *name, uint32_t *type, void *data, uint32_t *size)
{
    RegKey *k;
    RegValue *v;
    uint32_t locked;
    int r = 0;
    if (option_locked(path, name, &locked)) {
        if (type) *type = 4;                                /* REG_DWORD */
        if (data) {
            if (!size || *size < 4) { if (size) *size = 4; return 234; }
            memcpy(data, &locked, 4);
        }
        if (size) *size = 4;
        return 0;
    }
    SDL_LockMutex(g_lock);
#ifdef __ANDROID__
    if (match_size_bad(path, name)) { r = 2; goto out; }
#endif
    k = key_find(path);
    v = k ? value_find(k, name ? name : "") : NULL;
    if (!v) { r = 2; goto out; }                       /* ERROR_FILE_NOT_FOUND */
    if (type) *type = v->type;
    if (data) {
        if (!size || *size < v->size) { if (size) *size = v->size; r = 234; goto out; }  /* MORE_DATA */
        memcpy(data, v->data, v->size);
    }
    if (size) *size = v->size;
out:
    SDL_UnlockMutex(g_lock);
    return r;
}

void reg_value_set(const char *path, const char *name, uint32_t type, const void *data, uint32_t size)
{
    uint32_t locked;
    if (option_locked(path, name, &locked)) return;           /* not kept */
    SDL_LockMutex(g_lock);
    value_set(key_create(path), name ? name : "", type, data, size);
    reg_save();
    SDL_UnlockMutex(g_lock);
}

int reg_value_delete(const char *path, const char *name)
{
    RegKey *k;
    RegValue **pv;
    int r = 2;
    SDL_LockMutex(g_lock);
    k = key_find(path);
    if (k)
        for (pv = &k->values; *pv; pv = &(*pv)->next)
            if (!SDL_strcasecmp((*pv)->name, name ? name : "")) {
                RegValue *v = *pv;
                *pv = v->next;
                free(v->name); free(v->data); free(v);
                r = 0;
                reg_save();
                break;
            }
    SDL_UnlockMutex(g_lock);
    return r;
}

int reg_key_delete(const char *path)
{
    RegKey **pk;
    int r = 2;
    SDL_LockMutex(g_lock);
    for (pk = &g_keys; *pk; pk = &(*pk)->next)
        if (!SDL_strcasecmp((*pk)->path, path)) {
            RegKey *k = *pk;
            *pk = k->next;
            free(k->path);
            free(k);
            r = 0;
            reg_save();
            break;
        }
    SDL_UnlockMutex(g_lock);
    return r;
}

/* Name of the index-th direct subkey of path (RegEnumKey). */
int reg_enum_subkey(const char *path, uint32_t index, char *out, size_t n)
{
    RegKey *k;
    size_t L = strlen(path);
    uint32_t i = 0;
    int r = 259;                                       /* ERROR_NO_MORE_ITEMS */
    SDL_LockMutex(g_lock);
    for (k = g_keys; k; k = k->next) {
        const char *rest;
        if (SDL_strncasecmp(k->path, path, L) || k->path[L] != '\\') continue;
        rest = k->path + L + 1;
        if (strchr(rest, '\\')) continue;
        if (i++ == index) { snprintf(out, n, "%s", rest); r = 0; break; }
    }
    SDL_UnlockMutex(g_lock);
    return r;
}

/* ------------------------------------------------------------------ */
/* win.ini                                                             */
/* ------------------------------------------------------------------ */

typedef struct IniLine { char *text; struct IniLine *next; } IniLine;
static IniLine *g_ini;

static void ini_load(void)
{
    char path[1200], *text, *p;
    IniLine **tail = &g_ini;
    snprintf(path, sizeof(path), "%s/win.ini", g_host_data_dir);
    text = read_text_file(path);
    if (!text) return;
    for (p = text; *p;) {
        char *e = strpbrk(p, "\r\n");
        size_t n = e ? (size_t)(e - p) : strlen(p);
        IniLine *l = (IniLine *)calloc(1, sizeof(*l));
        l->text = (char *)malloc(n + 1);
        memcpy(l->text, p, n);
        l->text[n] = 0;
        *tail = l;
        tail = &l->next;
        if (!e) break;
        p = e;
        if (*p == '\r') p++;
        if (*p == '\n') p++;
    }
    free(text);
}

static void ini_save(void)
{
    char path[1200];
    FILE *f;
    IniLine *l;
    snprintf(path, sizeof(path), "%s/win.ini", g_host_data_dir);
    f = fopen(path, "wb");
    if (!f) return;
    for (l = g_ini; l; l = l->next) fprintf(f, "%s\r\n", l->text);
    fclose(f);
}

static int is_section(const char *t, const char *sec)
{
    size_t n = strlen(sec);
    while (*t == ' ') t++;
    return t[0] == '[' && !SDL_strncasecmp(t + 1, sec, n) && t[1 + n] == ']';
}

/* Line holding key in section (or NULL); *sec_line gets the section header. */
static IniLine *ini_find(const char *sec, const char *key, IniLine **sec_line)
{
    IniLine *l, *in = NULL;
    size_t n = key ? strlen(key) : 0;
    if (sec_line) *sec_line = NULL;
    for (l = g_ini; l; l = l->next) {
        const char *t = l->text;
        while (*t == ' ') t++;
        if (*t == '[') { in = is_section(t, sec) ? l : NULL; if (in && sec_line) *sec_line = l; continue; }
        if (in && key && !SDL_strncasecmp(t, key, n) && (t[n] == '=' || t[n] == ' ')) return l;
    }
    return NULL;
}

int ini_get(const char *sec, const char *key, char *out, size_t n)
{
    IniLine *l;
    int found = 0;
    SDL_LockMutex(g_lock);
    l = ini_find(sec, key, NULL);
    if (l) {
        const char *v = strchr(l->text, '=');
        v = v ? v + 1 : "";
        while (*v == ' ') v++;
        snprintf(out, n, "%s", v);
        found = 1;
    }
    SDL_UnlockMutex(g_lock);
    return found;
}

void ini_set(const char *sec, const char *key, const char *value)
{
    IniLine *l, *sl, **pp;
    SDL_LockMutex(g_lock);
    l = ini_find(sec, key, &sl);
    if (!value) {
        for (pp = &g_ini; *pp; pp = &(*pp)->next)
            if (*pp == l) { *pp = l->next; free(l->text); free(l); break; }
    } else if (l) {
        size_t n = strlen(key) + strlen(value) + 2;
        free(l->text);
        l->text = (char *)malloc(n);
        snprintf(l->text, n, "%s=%s", key, value);
    } else {
        IniLine *nl = (IniLine *)calloc(1, sizeof(*nl));
        size_t n = strlen(key) + strlen(value) + 2;
        nl->text = (char *)malloc(n);
        snprintf(nl->text, n, "%s=%s", key, value);
        if (!sl) {
            IniLine *h = (IniLine *)calloc(1, sizeof(*h));
            size_t m = strlen(sec) + 3;
            h->text = (char *)malloc(m);
            snprintf(h->text, m, "[%s]", sec);
            for (pp = &g_ini; *pp; pp = &(*pp)->next) {}
            *pp = h;
            sl = h;
        }
        /* After the last line of the section. */
        for (l = sl; l->next && l->next->text[0] != '['; l = l->next) {}
        nl->next = l->next;
        l->next = nl;
    }
    ini_save();
    SDL_UnlockMutex(g_lock);
}

void ini_delete_section(const char *sec)
{
    IniLine **pp = &g_ini;
    int in = 0;
    SDL_LockMutex(g_lock);
    while (*pp) {
        IniLine *l = *pp;
        if (l->text[0] == '[') in = is_section(l->text, sec);
        if (in) { *pp = l->next; free(l->text); free(l); }
        else pp = &l->next;
    }
    ini_save();
    SDL_UnlockMutex(g_lock);
}

/* ------------------------------------------------------------------ */

int settings_load(void)
{
    char path[1200], *text;
    g_lock = SDL_CreateMutex();
    snprintf(path, sizeof(path), "%s/registry.reg", g_host_data_dir);
    text = read_text_file(path);
    if (text) { reg_parse(text); free(text); }
    else port_log("[REG] no %s yet: starting with an empty registry\n", path);
    /* The game lives at WA_GUEST_ROOT for the guest, whatever the seed says. */
    reg_value_set("HKEY_CURRENT_USER\\Software\\Team17SoftwareLTD\\WormsArmageddon", "PATH", 1,
                  WA_GUEST_ROOT, (uint32_t)strlen(WA_GUEST_ROOT) + 1);
    /* Options\Renderer and a few others are decided here: option_locked(). */
    /* Region (the nation flag default), as on the user's PC. */
    if (reg_value_get("HKEY_CURRENT_USER\\Control Panel\\International\\Geo", "Nation", NULL, NULL, NULL)) {
        reg_value_set("HKEY_CURRENT_USER\\Control Panel\\International\\Geo", "Nation", 1, "32", 3);
        reg_value_set("HKEY_CURRENT_USER\\Control Panel\\International\\Geo", "Name", 1, "BR", 3);
    }
    ini_load();
    port_log("[REG] settings loaded from %s\n", g_host_data_dir);
    return 1;
}

void port_flush_settings(void)
{
    if (!g_lock) return;
    SDL_LockMutex(g_lock);
    if (g_reg_dirty) reg_save();
    SDL_UnlockMutex(g_lock);
}
