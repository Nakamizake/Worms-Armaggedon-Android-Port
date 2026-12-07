/*
 * Guest paths on the host.
 *
 * The guest sees a Windows drive C:. The game lives at C:\WA (WA_GUEST_ROOT).
 * On the host:
 *
 *   overlay  <data>/c/<path>          every file the game writes, and anything
 *                                     outside C:\WA (C:\Windows\..., temp)
 *   game     <game dir>/<path below C:\WA>   read only: the installed game
 *
 * A lookup tries the overlay first, then the game folder; a write always goes
 * to the overlay (an existing game file opened for writing is copied there
 * first, by the caller). Guest names are Windows-1252 and case-insensitive;
 * host names are UTF-8, and on case-sensitive hosts each path component is
 * matched without case.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"
#include "files.h"

char g_cur_dir[GPATH_MAX] = WA_GUEST_ROOT;

/* ---- text ---- */

static size_t cp1252_to_utf8(const char *in, char *out, size_t n)
{
    size_t j = 0;
    for (; *in && j + 3 < n; in++) {
        unsigned char c = (unsigned char)*in;
        if (c < 0x80) out[j++] = (char)c;
        else { out[j++] = (char)(0xC0 | (c >> 6)); out[j++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[j] = 0;
    return j;
}

void path_host_to_guest_name(const char *utf8, char *out, size_t n)
{
    size_t j = 0;
    const unsigned char *s = (const unsigned char *)utf8;
    while (*s && j + 1 < n) {
        if (*s < 0x80) out[j++] = (char)*s++;
        else if ((*s & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
            unsigned c = ((s[0] & 0x1Fu) << 6) | (s[1] & 0x3Fu);
            out[j++] = c < 256 ? (char)c : '?';
            s += 2;
        } else {
            out[j++] = '?';
            s++;
            while ((*s & 0xC0) == 0x80) s++;
        }
    }
    out[j] = 0;
}

static int lower1252(int c)
{
    c &= 0xFF;
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
    return c;
}

int path_name_eq(const char *a, const char *b)
{
    while (*a && *b && lower1252(*a) == lower1252(*b)) { a++; b++; }
    return !*a && !*b;
}

/* Windows wildcard match: '*', '?', case-insensitive; "*.*" matches all. */
int path_wild_match(const char *pat, const char *name)
{
    if (!strcmp(pat, "*.*")) pat = "*";
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return 1;
            for (; *name; name++)
                if (path_wild_match(pat, name)) return 1;
            /* "x*.*" still matches "x" with no dot. */
            return !strcmp(pat, ".*") || !strcmp(pat, ".");
        }
        if (!*name) return !strcmp(pat, ".*") || !strcmp(pat, ".");
        if (*pat != '?' && lower1252(*pat) != lower1252(*name)) return 0;
        pat++;
        name++;
    }
    return !*name;
}

/* ---- guest paths ---- */

int path_guest_abs(const char *in, char *out, size_t n)
{
    char buf[GPATH_MAX * 2], *parts[128], *p, *save = NULL;
    int np = 0, i;
    size_t L;

    if (!in || !*in) return 0;
    if (((in[0] | 32) >= 'a' && (in[0] | 32) <= 'z') && in[1] == ':') {
        if (in[2] == '\\' || in[2] == '/') snprintf(buf, sizeof(buf), "%s", in);
        else snprintf(buf, sizeof(buf), "%s\\%s", g_cur_dir, in + 2);   /* "C:file" */
    } else if (in[0] == '\\' || in[0] == '/') {
        if ((in[1] == '\\' || in[1] == '/')) return 0;                   /* UNC: no */
        snprintf(buf, sizeof(buf), "%c:%s", g_cur_dir[0], in);
    } else {
        snprintf(buf, sizeof(buf), "%s\\%s", g_cur_dir, in);
    }
    for (p = buf; *p; p++) if (*p == '/') *p = '\\';
    /* Split after "X:" and fold ".", ".." and empty components. */
    for (p = SDL_strtok_r(buf + 2, "\\", &save); p; p = SDL_strtok_r(NULL, "\\", &save)) {
        if (!strcmp(p, ".") || !*p) continue;
        if (!strcmp(p, "..")) { if (np) np--; continue; }
        /* Windows drops trailing dots and spaces from names. */
        L = strlen(p);
        while (L && (p[L - 1] == '.' || p[L - 1] == ' ')) p[--L] = 0;
        if (!L) continue;
        if (np < 128) parts[np++] = p;
    }
    if (n < 4) return 0;
    out[0] = (char)(buf[0] >= 'a' && buf[0] <= 'z' ? buf[0] - 32 : buf[0]);
    out[1] = ':';
    out[2] = '\\';
    out[3] = 0;
    L = 3;
    for (i = 0; i < np; i++) {
        size_t k = strlen(parts[i]);
        if (L + k + 2 > n) return 0;
        if (i) out[L++] = '\\';
        memcpy(out + L, parts[i], k);
        L += k;
        out[L] = 0;
    }
    return 1;
}

/* The part of an absolute guest path below WA_GUEST_ROOT, or NULL. */
static const char *below_game_root(const char *gabs)
{
    size_t n = strlen(WA_GUEST_ROOT);
    if (SDL_strncasecmp(gabs, WA_GUEST_ROOT, n)) return NULL;
    if (gabs[n] == 0) return "";
    if (gabs[n] == '\\') return gabs + n + 1;
    return NULL;
}

int path_type(const char *host)
{
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(host, &info)) return PATH_NONE;
    return info.type == SDL_PATHTYPE_DIRECTORY ? PATH_DIR : PATH_FILE;
}

#ifndef _WIN32
struct ci_find { const char *want; char found[512]; };
static SDL_EnumerationResult SDLCALL ci_cb(void *ud, const char *dir, const char *fname)
{
    struct ci_find *f = (struct ci_find *)ud;
    (void)dir;
    if (!SDL_strcasecmp(fname, f->want)) {
        snprintf(f->found, sizeof(f->found), "%s", fname);
        return SDL_ENUM_SUCCESS;
    }
    return SDL_ENUM_CONTINUE;
}
#endif

/* host = base + "/" + rel (rel in guest form, backslashes, 1252). On
 * case-sensitive hosts each component that does not exist as written is
 * matched without case. */
static void host_join(const char *base, const char *rel, char *host, size_t n)
{
    char u[GPATH_MAX * 2], *p;
    cp1252_to_utf8(rel, u, sizeof(u));
    for (p = u; *p; p++) if (*p == '\\') *p = '/';
    if (!*u) { snprintf(host, n, "%s", base); return; }
#ifdef _WIN32
    snprintf(host, n, "%s/%s", base, u);
#else
    {
        char *save = NULL, *c;
        int missing = 0;
        snprintf(host, n, "%s", base);
        for (c = SDL_strtok_r(u, "/", &save); c; c = SDL_strtok_r(NULL, "/", &save)) {
            size_t L = strlen(host);
            snprintf(host + L, n - L, "/%s", c);
            if (missing || path_type(host) != PATH_NONE) continue;
            {
                struct ci_find f;
                f.want = c;
                f.found[0] = 0;
                host[L] = 0;
                SDL_EnumerateDirectory(host, ci_cb, &f);
                snprintf(host + L, n - L, "/%s", f.found[0] ? f.found : c);
                if (!f.found[0]) missing = 1;
            }
        }
    }
#endif
}

void path_overlay(const char *gabs, char *host, size_t n)
{
    char base[1200];
    snprintf(base, sizeof(base), "%s/%c", g_host_data_dir, gabs[0] | 32);
    host_join(base, gabs + 3, host, n);
}

/* ---- whiteouts: game folder files the game deleted or moved away ----
 * Kept in <data>/whiteouts.txt, one absolute guest path per line. A whited-out
 * game file is invisible; an overlay file of the same name still shows. */

static char **g_wh;
static int g_nwh, g_wh_loaded;

static void whiteouts_load(void)
{
    char path[1200], *text, *line, *save = NULL;
    g_wh_loaded = 1;
    snprintf(path, sizeof(path), "%s/whiteouts.txt", g_host_data_dir);
    text = (char *)SDL_LoadFile(path, NULL);
    if (!text) return;
    for (line = SDL_strtok_r(text, "\r\n", &save); line; line = SDL_strtok_r(NULL, "\r\n", &save)) {
        g_wh = (char **)SDL_realloc(g_wh, sizeof(char *) * (size_t)(g_nwh + 1));
        g_wh[g_nwh++] = SDL_strdup(line);
    }
    SDL_free(text);
}

static int whiteout_index(const char *gabs)
{
    int i;
    if (!g_wh_loaded) whiteouts_load();
    for (i = 0; i < g_nwh; i++)
        if (path_name_eq(g_wh[i], gabs)) return i;
    return -1;
}

static void whiteouts_save(void)
{
    char path[1200];
    SDL_IOStream *io;
    int i;
    snprintf(path, sizeof(path), "%s/whiteouts.txt", g_host_data_dir);
    io = SDL_IOFromFile(path, "wb");
    if (!io) return;
    for (i = 0; i < g_nwh; i++) SDL_IOprintf(io, "%s\r\n", g_wh[i]);
    SDL_CloseIO(io);
}

void path_whiteout(const char *gabs)
{
    if (whiteout_index(gabs) >= 0) return;
    g_wh = (char **)SDL_realloc(g_wh, sizeof(char *) * (size_t)(g_nwh + 1));
    g_wh[g_nwh++] = SDL_strdup(gabs);
    whiteouts_save();
}

int path_remove(const char *gabs)
{
    char host[GPATH_MAX * 2];
    int any = 0;
    path_overlay(gabs, host, sizeof(host));
    if (path_type(host) == PATH_FILE) {
        if (!SDL_RemovePath(host)) return -1;
        any = 1;
    }
    if (path_in_game(gabs, host, sizeof(host)) == PATH_FILE) { path_whiteout(gabs); any = 1; }
    return any;
}

int path_lookup(const char *gabs, char *host, size_t n)
{
    const char *rel;
    int t;
    path_overlay(gabs, host, n);
    t = path_type(host);
    if (t) return t;
    rel = below_game_root(gabs);
    if (rel && *rel && whiteout_index(gabs) >= 0) rel = NULL;
    if (rel) {
        char game[GPATH_MAX * 2];
        host_join(g_host_game_dir, rel, game, sizeof(game));
        t = path_type(game);
        if (t) { snprintf(host, n, "%s", game); return t; }
    }
    /* The drive root and the game root always exist. */
    if (!gabs[3] || (rel && !*rel)) { path_overlay(gabs, host, n); return PATH_DIR; }
    path_overlay(gabs, host, n);
    return PATH_NONE;
}

int path_in_game(const char *gabs, char *host, size_t n)
{
    const char *rel = below_game_root(gabs);
    if (!rel || (*rel && whiteout_index(gabs) >= 0)) return 0;
    host_join(g_host_game_dir, rel, host, n);
    return path_type(host);
}

int path_parent_exists(const char *gabs)
{
    char parent[GPATH_MAX], host[GPATH_MAX * 2], *slash;
    snprintf(parent, sizeof(parent), "%s", gabs);
    slash = strrchr(parent, '\\');
    if (!slash || slash == parent + 2) return 1;
    *slash = 0;
    return path_lookup(parent, host, sizeof(host)) == PATH_DIR;
}

void path_make_overlay_parent(const char *gabs)
{
    char host[GPATH_MAX * 2], *slash;
    path_overlay(gabs, host, sizeof(host));
    slash = strrchr(host, '/');
    if (slash) { *slash = 0; SDL_CreateDirectory(host); }
}

/* ---- directory listing: overlay and game folder merged ---- */

typedef struct {
    PathEntry *e;
    int n, cap;
    const char *pattern;
    const char *gdir;       /* guest directory, when listing the game folder */
} ListCtx;

static SDL_EnumerationResult SDLCALL list_cb(void *ud, const char *dirname, const char *fname)
{
    ListCtx *c = (ListCtx *)ud;
    char name[GPATH_MAX], full[GPATH_MAX * 2];
    SDL_PathInfo info;
    int i;
    path_host_to_guest_name(fname, name, sizeof(name));
    if (!path_wild_match(c->pattern, name)) return SDL_ENUM_CONTINUE;
    for (i = 0; i < c->n; i++)
        if (path_name_eq(c->e[i].name, name)) return SDL_ENUM_CONTINUE;   /* overlay wins */
    if (c->gdir) {
        char g[GPATH_MAX];
        snprintf(g, sizeof(g), "%s%s%s", c->gdir, c->gdir[3] ? "\\" : "", name);
        if (whiteout_index(g) >= 0) return SDL_ENUM_CONTINUE;
    }
    snprintf(full, sizeof(full), "%s%s", dirname, fname);
    if (!SDL_GetPathInfo(full, &info)) return SDL_ENUM_CONTINUE;
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->e = (PathEntry *)SDL_realloc(c->e, sizeof(PathEntry) * (size_t)c->cap);
    }
    snprintf(c->e[c->n].name, sizeof(c->e[c->n].name), "%s", name);
    c->e[c->n].is_dir = info.type == SDL_PATHTYPE_DIRECTORY;
    c->e[c->n].size = info.size;
    c->e[c->n].mtime = info.modify_time;
    c->e[c->n].ctime = info.create_time;
    c->n++;
    return SDL_ENUM_CONTINUE;
}

int path_list(const char *gabs_dir, const char *pattern, PathEntry **out)
{
    ListCtx c;
    char host[GPATH_MAX * 2];
    const char *rel;
    memset(&c, 0, sizeof(c));
    c.pattern = pattern;
    /* "." and ".." come first for every directory but a drive root. */
    if (gabs_dir[3]) {
        static const char *dots[2] = {".", ".."};
        int i;
        for (i = 0; i < 2; i++) {
            if (!path_wild_match(pattern, dots[i])) continue;
            if (c.n == c.cap) {
                c.cap = 64;
                c.e = (PathEntry *)SDL_realloc(c.e, sizeof(PathEntry) * (size_t)c.cap);
            }
            memset(&c.e[c.n], 0, sizeof(PathEntry));
            snprintf(c.e[c.n].name, sizeof(c.e[c.n].name), "%s", dots[i]);
            c.e[c.n].is_dir = 1;
            c.n++;
        }
    }
    path_overlay(gabs_dir, host, sizeof(host));
    if (path_type(host) == PATH_DIR) SDL_EnumerateDirectory(host, list_cb, &c);
    rel = below_game_root(gabs_dir);
    if (rel) {
        host_join(g_host_game_dir, rel, host, sizeof(host));
        c.gdir = gabs_dir;
        if (path_type(host) == PATH_DIR) SDL_EnumerateDirectory(host, list_cb, &c);
    }
    if (getenv("WA_TRACE_FILES"))
        port_log("[FILE] list %s (%s) pattern %s: %d (game %s, type %d, %s)\n", gabs_dir, host, pattern,
                 c.n, rel ? rel : "-", path_type(host), SDL_GetError());
    *out = c.e;
    return c.n;
}
