/*
 * USER32: window classes, the window tree, geometry, hooks.
 *
 * Windows are our own objects; only the game's main window is shown, as one
 * SDL window (message.c). Window procedures are guest code (or host bridges for
 * our built-in classes) called with call_wndproc.
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"

void w32_screen_size(int *w, int *h);

/* ------------------------------------------------------------------ */
/* Classes                                                             */
/* ------------------------------------------------------------------ */

#define CLASS_MAX 64
static WndClass g_classes[CLASS_MAX];
static int g_nclasses;

static int g_builtin_done;

WndClass *class_find_host(const char *name)
{
    int i;
    if (!g_builtin_done) { g_builtin_done = 1; dialog_init_classes(); }
    for (i = 0; i < g_nclasses; i++)
        if (!SDL_strcasecmp(g_classes[i].name, name)) return &g_classes[i];
    return NULL;
}

WndClass *class_find(uint32_t name_or_atom)
{
    int i;
    if (!g_builtin_done) { g_builtin_done = 1; dialog_init_classes(); }
    if (name_or_atom > 0xFFFF) return class_find_host(GSTR(name_or_atom));
    for (i = 0; i < g_nclasses; i++)
        if (g_classes[i].atom == name_or_atom) return &g_classes[i];
    return NULL;
}

static WndClass *class_new(const char *name)
{
    WndClass *c;
    if (g_nclasses == CLASS_MAX) port_fatal("[USER] too many window classes\n");
    c = &g_classes[g_nclasses++];
    memset(c, 0, sizeof(*c));
    c->atom = 0xC100u + (uint32_t)(g_nclasses - 1);
    snprintf(c->name, sizeof(c->name), "%s", name);
    return c;
}

WndClass *class_add_builtin(const char *name, w32_handler proc, uint32_t wnd_extra, uint32_t style)
{
    WndClass *c = class_find_host(name);
    if (c) return c;
    c = class_new(name);
    c->wndproc = bridge_for_host(proc, name, 4);
    c->wnd_extra = wnd_extra;
    c->style = style;
    c->builtin = 1;
    return c;
}

static uint32_t class_register(uint32_t wc, int ex)
{
    /* WNDCLASSA starts at style; WNDCLASSEXA has cbSize first and hIconSm last. */
    uint32_t p = wc + (ex ? 4u : 0u), name = MEM32(p + 36);
    WndClass *c = class_find(name);
    char tmp[64];
    if (c && !c->builtin) { set_last_error(1410); return 0; }   /* ERROR_CLASS_ALREADY_EXISTS */
    if (name <= 0xFFFF) { snprintf(tmp, sizeof(tmp), "#%u", name); c = class_new(tmp); }
    else if (!c) c = class_new(GSTR(name));
    c->builtin = 0;
    c->style = MEM32(p);
    c->wndproc = MEM32(p + 4);
    c->cls_extra = MEM32(p + 8);
    c->wnd_extra = MEM32(p + 12);
    c->inst = MEM32(p + 16);
    c->icon = MEM32(p + 20);
    c->cursor = MEM32(p + 24);
    c->brush = MEM32(p + 28);
    c->menu = MEM32(p + 32);
    if (w32_trace) port_log("[USER] class %s wndproc %08X\n", c->name, c->wndproc);
    return c->atom;
}

W32(RegisterClassA) { RET(1, class_register(ARG(0), 0)); }
W32(RegisterClassExA) { RET(1, class_register(ARG(0), 1)); }

static int class_info(uint32_t name, uint32_t out, int ex)
{
    WndClass *c = class_find(name);
    uint32_t p = out + (ex ? 4u : 0u);
    if (!c) { set_last_error(1411); return 0; }  /* ERROR_CLASS_DOES_NOT_EXIST */
    MEM32(p) = c->style;
    MEM32(p + 4) = c->wndproc;
    MEM32(p + 8) = c->cls_extra;
    MEM32(p + 12) = c->wnd_extra;
    MEM32(p + 16) = c->inst;
    MEM32(p + 20) = c->icon;
    MEM32(p + 24) = c->cursor;
    MEM32(p + 28) = c->brush;
    MEM32(p + 32) = c->menu;
    MEM32(p + 36) = name;
    if (ex) MEM32(p + 40) = 0;
    return (int)c->atom;
}

W32(GetClassInfoA) { RET(3, class_info(ARG(1), ARG(2), 0) != 0); }
W32(GetClassInfoExA) { RET(3, (uint32_t)class_info(ARG(1), ARG(2), 1)); }

W32(UnregisterClassA)
{
    WndClass *c = class_find(ARG(0));
    if (!c || c->builtin) RET(2, 0);
    /* Classes stay in place (windows point at them); the name goes. */
    c->name[0] = 0;
    c->atom = 0;
    RET(2, 1);
}

/* ------------------------------------------------------------------ */
/* Window table                                                        */
/* ------------------------------------------------------------------ */

#define WND_MAX 4096
static Wnd *g_wnds[WND_MAX];
static uint8_t g_wnd_gen[WND_MAX];
static uint32_t g_top_first;            /* top-level windows, topmost first */
static SDL_Mutex *g_wnd_lock;

Wnd *wnd_get(uint32_t hwnd)
{
    uint32_t i = (hwnd >> 2) & 0x3FFFu;
    Wnd *w;
    if ((hwnd & 0xFF000000u) != 0x10000000u || i >= WND_MAX) return NULL;
    w = g_wnds[i];
    return w && w->hwnd == hwnd ? w : NULL;
}

int wnd_valid(uint32_t hwnd) { return hwnd == HWND_DESKTOP_VALUE || wnd_get(hwnd) != NULL; }

static uint32_t *child_head(uint32_t parent)
{
    Wnd *p = wnd_get(parent);
    return p ? &p->first_child : &g_top_first;
}

static void link_child(uint32_t parent, uint32_t hwnd, int at_top)
{
    uint32_t *pp = child_head(parent);
    Wnd *w = wnd_get(hwnd);
    if (at_top) { w->next_sibling = *pp; *pp = hwnd; return; }
    while (*pp) pp = &wnd_get(*pp)->next_sibling;
    w->next_sibling = 0;
    *pp = hwnd;
}

static void unlink_child(uint32_t parent, uint32_t hwnd)
{
    uint32_t *pp = child_head(parent);
    while (*pp && *pp != hwnd) pp = &wnd_get(*pp)->next_sibling;
    if (*pp) *pp = wnd_get(hwnd)->next_sibling;
}

static uint32_t sibling_parent(Wnd *w) { return (w->style & WS_CHILD) ? w->parent : 0; }

/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */

void wnd_frame_insets(Wnd *w)
{
    int b = 0, cap = 0;
    uint32_t s = w->style, ex = w->exstyle;
    if (s & 0x00040000u) b = 4;                                     /* WS_THICKFRAME */
    else if ((s & 0x00400000u) || (ex & 1u)) b = 3;                 /* WS_DLGFRAME, modal frame */
    else if (s & 0x00800000u) b = 1;                                /* WS_BORDER */
    if ((s & WS_CAPTION) == WS_CAPTION) cap = 23;
    if (ex & 0x200u) b += 2;                                        /* WS_EX_CLIENTEDGE */
    if (ex & 0x20000u) b += 1;                                      /* WS_EX_STATICEDGE */
    w->bl = w->br = w->bb = b;
    w->bt = b + cap;
}

void wnd_screen_origin(Wnd *w, int *x, int *y)
{
    if ((w->style & WS_CHILD) && wnd_get(w->parent)) {
        wnd_client_origin(wnd_get(w->parent), x, y);
        *x += w->x;
        *y += w->y;
    } else {
        *x = w->x;
        *y = w->y;
    }
}

void wnd_client_origin(Wnd *w, int *x, int *y)
{
    wnd_screen_origin(w, x, y);
    *x += w->bl;
    *y += w->bt;
}

uint32_t wnd_top_level(uint32_t hwnd)
{
    Wnd *w = wnd_get(hwnd);
    while (w && (w->style & WS_CHILD) && wnd_get(w->parent)) w = wnd_get(w->parent);
    return w ? w->hwnd : 0;
}

int wnd_is_visible(uint32_t hwnd)
{
    Wnd *w = wnd_get(hwnd);
    if (hwnd == HWND_DESKTOP_VALUE) return 1;
    while (w) {
        if (!(w->style & WS_VISIBLE)) return 0;
        if (!(w->style & WS_CHILD)) return 1;
        w = wnd_get(w->parent);
    }
    return 0;
}

static int contains(Wnd *w, int sx, int sy)
{
    int x, y;
    wnd_screen_origin(w, &x, &y);
    return sx >= x && sx < x + w->w && sy >= y && sy < y + w->h;
}

/* Statics (without SS_NOTIFY) and group boxes answer HTTRANSPARENT: the point goes on. */
static int hit_transparent(Wnd *c)
{
    if (!c->cls->builtin) return 0;
    if (!SDL_strcasecmp(c->cls->name, "Static")) return !(c->style & 0x100u);
    if (!SDL_strcasecmp(c->cls->name, "Button")) return (c->style & 0x0Fu) == 7u;
    return 0;
}

static uint32_t child_at(uint32_t parent, int sx, int sy, int skip_disabled)
{
    uint32_t h;
    for (h = *child_head(parent); h; h = wnd_get(h)->next_sibling) {
        Wnd *c = wnd_get(h);
        if (!(c->style & WS_VISIBLE)) continue;
        if (skip_disabled && (c->style & WS_DISABLED)) continue;
        if (hit_transparent(c)) continue;
        if (contains(c, sx, sy)) return h;
    }
    return 0;
}

uint32_t wnd_from_point(int sx, int sy)
{
    uint32_t h = child_at(0, sx, sy, 0), c;
    if (!h) return 0;
    while ((c = child_at(h, sx, sy, 0))) {
        /* Disabled children (and group boxes) let the parent have the point. */
        Wnd *cw = wnd_get(c);
        if (cw->style & WS_DISABLED) break;
        h = c;
    }
    return h;
}

int wnd_top_levels(uint32_t *out, int max)
{
    uint32_t h;
    int n = 0;
    for (h = g_top_first; h && n < max; h = wnd_get(h)->next_sibling) out[n++] = h;
    return n;
}

/* Test aid: log the window tree (z-order, top first) with rects and styles. */
static void dump_tree(uint32_t first, int depth)
{
    uint32_t h;
    for (h = first; h; ) {
        Wnd *w = wnd_get(h);
        if (!w) break;
        port_log("[USER] %*s%08X %s id %u \"%.40s\" %d,%d %dx%d style %08X ex %08X\n", depth * 2, "",
                 h, w->cls ? w->cls->name : "?", w->id, w->text, w->x, w->y, w->w, w->h, w->style, w->exstyle);
        dump_tree(w->first_child, depth + 1);
        h = w->next_sibling;
    }
}

void wnd_dump(void) { dump_tree(g_top_first, 0); }

uint32_t wnd_find_paint(uint32_t tid, uint32_t within)
{
    int i;
    for (i = 0; i < WND_MAX; i++) {
        Wnd *w = g_wnds[i];
        if (!w || !w->invalid || w->tid != tid || w->destroying) continue;
        if (within && w->hwnd != within && !wnd_is_child_of(within, w->hwnd)) continue;
        if (!wnd_is_visible(w->hwnd)) continue;
        return w->hwnd;
    }
    return 0;
}

uint32_t wnd_child_by_id(uint32_t parent, uint32_t id)
{
    uint32_t h;
    for (h = *child_head(parent); h; h = wnd_get(h)->next_sibling)
        if (wnd_get(h)->id == id) return h;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Hooks                                                               */
/* ------------------------------------------------------------------ */

#define HOOK_MAX 32
typedef struct { int id; uint32_t proc, tid; } Hook;
static Hook g_hooks[HOOK_MAX];

int call_hook(int id, uint32_t code, uint32_t wp, uint32_t lp, int *called)
{
    int i;
    uint32_t tid = MEM32(g_fs_base + TIB_TID);
    if (called) *called = 0;
    for (i = HOOK_MAX - 1; i >= 0; i--)
        if (g_hooks[i].proc && g_hooks[i].id == id && (!g_hooks[i].tid || g_hooks[i].tid == tid)) {
            uint32_t a[3] = { code, wp, lp };
            if (called) *called = 1;
            return (int)guest_call(g_hooks[i].proc, 3, a);
        }
    return 0;
}

W32(SetWindowsHookExA)
{
    int i;
    for (i = 0; i < HOOK_MAX; i++)
        if (!g_hooks[i].proc) {
            g_hooks[i].id = (int)ARG(0);
            g_hooks[i].proc = ARG(1);
            g_hooks[i].tid = ARG(3);
            port_log("[USER] hook %d proc %08X thread %X\n", g_hooks[i].id, ARG(1), ARG(3));
            RET(4, 0x00A00000u + (uint32_t)i);
        }
    port_fatal("[USER] too many hooks\n");
}

W32(UnhookWindowsHookEx)
{
    uint32_t i = ARG(0) - 0x00A00000u;
    if (i >= HOOK_MAX || !g_hooks[i].proc) RET(1, 0);
    g_hooks[i].proc = 0;
    RET(1, 1);
}

/* One hook per id: there is no next one. */
W32(CallNextHookEx) { RET(4, 0); }

/* ------------------------------------------------------------------ */
/* Creation and destruction                                            */
/* ------------------------------------------------------------------ */

uint32_t call_wndproc(uint32_t proc, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    uint32_t a[4] = { hwnd, msg, wp, lp };
    if (!proc) return def_window_proc(hwnd, msg, wp, lp);
    return guest_call(proc, 4, a);
}

/* Sends WM_WINDOWPOSCHANGING / CHANGED around a move, size or z-order change. */
void wnd_set_pos(Wnd *w, int x, int y, int cx, int cy, uint32_t flags)
{
    uint32_t wp, h = w->hwnd;
    g_esp -= 32;
    wp = g_esp;
    MEM32(wp) = h;
    MEM32(wp + 4) = 0;
    MEM32(wp + 8) = (flags & 2u) ? (uint32_t)w->x : (uint32_t)x;
    MEM32(wp + 12) = (flags & 2u) ? (uint32_t)w->y : (uint32_t)y;
    MEM32(wp + 16) = (flags & 1u) ? (uint32_t)w->w : (uint32_t)cx;
    MEM32(wp + 20) = (flags & 1u) ? (uint32_t)w->h : (uint32_t)cy;
    MEM32(wp + 24) = flags;
    send_message(h, WM_WINDOWPOSCHANGING, 0, wp);
    if (!wnd_get(h)) { g_esp += 32; return; }
    flags = MEM32(wp + 24);
    if (!(flags & 2u) && (w->x != (int32_t)MEM32(wp + 8) || w->y != (int32_t)MEM32(wp + 12))) {
        w->x = (int32_t)MEM32(wp + 8);
        w->y = (int32_t)MEM32(wp + 12);
    } else {
        flags |= 0x800u;                                /* SWP_NOCLIENTMOVE */
    }
    if (!(flags & 1u) && (w->w != (int32_t)MEM32(wp + 16) || w->h != (int32_t)MEM32(wp + 20))) {
        w->w = SDL_max(0, (int32_t)MEM32(wp + 16));
        w->h = SDL_max(0, (int32_t)MEM32(wp + 20));
    } else {
        flags |= 0x1000u;                               /* SWP_NOCLIENTSIZE */
    }
    if (flags & 0x20u) wnd_frame_insets(w);            /* SWP_FRAMECHANGED */
    if (flags & 0x40u) w->style |= WS_VISIBLE;
    if (flags & 0x80u) w->style &= ~WS_VISIBLE;
    MEM32(wp + 24) = flags;
    send_message(h, WM_WINDOWPOSCHANGED, 0, wp);
    g_esp += 32;
    if (wnd_get(h)) user_sdl_sync(w);
}

void wnd_show(Wnd *w, int show)
{
    uint32_t h = w->hwnd;
    if (!!(w->style & WS_VISIBLE) == !!show) return;
    send_message(h, WM_SHOWWINDOW, (uint32_t)!!show, 0);
    if (!wnd_get(h)) return;
    wnd_set_pos(w, 0, 0, 0, 0, 0x1u | 0x2u | 0x4u | (show ? 0x40u : 0x80u));
    if (show) w->invalid = 1;
}

uint32_t wnd_create(uint32_t ex, WndClass *cls, const char *title, uint32_t style, int x, int y,
                    int cx, int cy, uint32_t parent, uint32_t menu, uint32_t inst, uint32_t param)
{
    Wnd *w;
    uint32_t i, h, cs, cbt, r, owner = 0;
    int called;

    if (!g_wnd_lock) g_wnd_lock = SDL_CreateMutex();
    if (parent == HWND_DESKTOP_VALUE) parent = 0;
    if ((style & WS_CHILD) && !wnd_get(parent)) {
        port_log("[USER] child window without a parent (%08X)\n", parent);
        set_last_error(1406);                       /* ERROR_TLW_WITH_WSCHILD */
        return 0;
    }
    if (!(style & WS_CHILD) && parent) { owner = wnd_top_level(parent); parent = 0; }

    SDL_LockMutex(g_wnd_lock);
    for (i = 0; i < WND_MAX && g_wnds[i]; i++) {}
    if (i == WND_MAX) port_fatal("[USER] too many windows\n");
    w = (Wnd *)SDL_calloc(1, sizeof(*w));
    g_wnd_gen[i]++;
    h = 0x10000000u | ((uint32_t)g_wnd_gen[i] << 16) | (i << 2);
    w->hwnd = h;
    g_wnds[i] = w;
    SDL_UnlockMutex(g_wnd_lock);

    w->cls = cls;
    w->style = style & ~WS_VISIBLE;
    w->exstyle = ex;
    w->parent = parent;
    w->owner = owner;
    w->wndproc = cls->wndproc;
    w->inst = inst;
    w->id = menu;
    w->tid = MEM32(g_fs_base + TIB_TID);
    w->nextra = cls->wnd_extra;
    w->extra = (uint8_t *)SDL_calloc(1, w->nextra + 4);
    snprintf(w->text, sizeof(w->text), "%s", title ? title : "");
    if ((uint32_t)x == 0x80000000u) { x = 64; y = 64; }
    if ((uint32_t)cx == 0x80000000u) { cx = 640; cy = 480; }
    /* A negative size becomes 0, as on Windows. WormNET's lobby makes a strip 4 pixels
       short of nothing and sizes a surface from its window rect. */
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    w->x = x; w->y = y; w->w = cx; w->h = cy;
    wnd_frame_insets(w);
    link_child(parent, h, !(style & WS_CHILD));

    /* CREATESTRUCTA and CBT_CREATEWNDA on the guest stack. */
    g_esp -= 64;
    cs = g_esp;
    cbt = cs + 48;
    MEM32(cs) = param;
    MEM32(cs + 4) = inst;
    MEM32(cs + 8) = menu;
    MEM32(cs + 12) = parent ? parent : owner;
    MEM32(cs + 16) = (uint32_t)cy;
    MEM32(cs + 20) = (uint32_t)cx;
    MEM32(cs + 24) = (uint32_t)y;
    MEM32(cs + 28) = (uint32_t)x;
    MEM32(cs + 32) = style;
    MEM32(cs + 36) = title ? guest_heap_strdup(title) : 0;
    MEM32(cs + 40) = guest_heap_strdup(cls->name);
    MEM32(cs + 44) = ex;
    MEM32(cbt) = cs;
    MEM32(cbt + 4) = 0;
    if (w32_trace) port_log("[USER] create %08X class %s \"%s\" style %08X parent %08X\n", h,
                            cls->name, w->text, style, parent);

    {
        int ok = 1;
        r = (uint32_t)call_hook(5, 3, h, cbt, &called);        /* WH_CBT, HCBT_CREATEWND */
        if ((called && r) || !wnd_get(h)) ok = 0;
        if (ok && !send_message(h, WM_NCCREATE, 0, cs)) {
            if (w32_trace) port_log("[USER] %08X refused WM_NCCREATE\n", h);
            ok = 0;
        }
        if (ok && wnd_get(h) && send_message(h, WM_CREATE, 0, cs) == 0xFFFFFFFFu) ok = 0;
        g_esp += 64;
        guest_free(MEM32(cs + 40));
        if (MEM32(cs + 36)) guest_free(MEM32(cs + 36));
        if (!ok) { wnd_destroy(h); return 0; }
    }
    if (!wnd_get(h)) return 0;
    send_message(h, WM_SIZE, 0, (uint32_t)(w->w - w->bl - w->br) | ((uint32_t)(w->h - w->bt - w->bb) << 16));
    send_message(h, WM_MOVE, 0, (uint32_t)(uint16_t)(w->x + w->bl) | ((uint32_t)(uint16_t)(w->y + w->bt) << 16));
    if ((style & WS_CHILD) && !(ex & 4u) && wnd_get(parent))
        send_message(parent, WM_PARENTNOTIFY, WM_CREATE | (menu << 16), h);
    if (!wnd_get(h)) return 0;
    if (style & WS_VISIBLE) {
        wnd_show(w, 1);
        if (!(style & WS_CHILD) && wnd_get(h)) set_active(h);
    }
    return h;
}

static void destroy_rec(uint32_t h)
{
    Wnd *w = wnd_get(h);
    uint32_t c, i;
    if (!w || w->destroying) return;
    w->destroying = 1;
    send_message(h, WM_DESTROY, 0, 0);
    while ((w = wnd_get(h)) && (c = w->first_child)) {
        destroy_rec(c);
        if (wnd_get(c)) { unlink_child(h, c); }
    }
    if (!wnd_get(h)) return;
    send_message(h, WM_NCDESTROY, 0, 0);
    w = wnd_get(h);
    if (!w) return;
    if (g_focus == h) g_focus = 0;
    if (g_active == h) g_active = 0;
    if (g_capture == h) g_capture = 0;
    unlink_child(sibling_parent(w), h);
    i = (h >> 2) & 0x3FFFu;
    SDL_LockMutex(g_wnd_lock);
    g_wnds[i] = NULL;
    SDL_UnlockMutex(g_wnd_lock);
    SDL_free(w->extra);
    SDL_free(w->ctl);
    SDL_free(w);
}

void wnd_destroy(uint32_t hwnd)
{
    Wnd *w = wnd_get(hwnd);
    uint32_t i;
    if (!w) return;
    /* Owned popups go first. */
    for (i = 0; i < WND_MAX; i++)
        if (g_wnds[i] && g_wnds[i]->owner == hwnd) wnd_destroy(g_wnds[i]->hwnd);
    if ((w->style & WS_CHILD) && !(w->exstyle & 4u) && wnd_get(w->parent))
        send_message(w->parent, WM_PARENTNOTIFY, WM_DESTROY | (w->id << 16), hwnd);
    if (!(w = wnd_get(hwnd))) return;
    if (w->style & WS_VISIBLE) wnd_show(w, 0);
    destroy_rec(hwnd);
}

W32(CreateWindowExA)
{
    WndClass *c = class_find(ARG(1));
    uint32_t h;
    if (!c) {
        port_log("[USER] CreateWindowExA: no class %s\n", ARG(1) > 0xFFFF ? ARGS(1) : "#atom");
        set_last_error(1407);                       /* ERROR_CANNOT_FIND_WND_CLASS */
        RET(12, 0);
    }
    h = wnd_create(ARG(0), c, ARG(2) ? ARGS(2) : NULL, ARG(3), (int32_t)ARG(4), (int32_t)ARG(5),
                   (int32_t)ARG(6), (int32_t)ARG(7), ARG(8), ARG(9), ARG(10), ARG(11));
    RET(12, h);
}

W32(DestroyWindow)
{
    if (!wnd_get(ARG(0))) { set_last_error(1400); RET(1, 0); }   /* ERROR_INVALID_WINDOW_HANDLE */
    wnd_destroy(ARG(0));
    RET(1, 1);
}

/* ------------------------------------------------------------------ */
/* Queries and changes                                                 */
/* ------------------------------------------------------------------ */

#define WARG(n) Wnd *w = wnd_get(ARG(0)); if (!w) { set_last_error(1400); RET(n, 0); }

W32(IsWindow) { RET(1, wnd_valid(ARG(0))); }
W32(IsWindowVisible) { RET(1, wnd_is_visible(ARG(0))); }
W32(IsWindowEnabled) { WARG(1); RET(1, !(w->style & WS_DISABLED)); }
W32(IsIconic) { WARG(1); RET(1, (w->style & WS_MINIMIZE) != 0); }
int wnd_is_child_of(uint32_t parent, uint32_t h)
{
    Wnd *w = wnd_get(h);
    while (w && (w->style & WS_CHILD)) {
        if (w->parent == parent) return 1;
        w = wnd_get(w->parent);
    }
    return 0;
}

W32(IsChild) { RET(2, wnd_is_child_of(ARG(0), ARG(1))); }

W32(EnableWindow)
{
    uint32_t was;
    WARG(2);
    was = (w->style & WS_DISABLED) != 0;
    if (ARG(1)) w->style &= ~WS_DISABLED; else w->style |= WS_DISABLED;
    if (was != !ARG(1)) {
        if (!ARG(1) && (g_focus == ARG(0) || wnd_is_child_of(ARG(0), g_focus))) set_focus(0);
        send_message(ARG(0), WM_ENABLE, ARG(1) != 0, 0);
    }
    RET(2, was);
}

W32(GetParent)
{
    Wnd *w = wnd_get(ARG(0));
    if (!w) RET(1, 0);
    RET(1, (w->style & WS_CHILD) ? w->parent : w->owner);
}

W32(SetParent)
{
    uint32_t old, np = ARG(1) == HWND_DESKTOP_VALUE ? 0 : ARG(1);
    WARG(2);
    old = (w->style & WS_CHILD) ? w->parent : 0;
    unlink_child(sibling_parent(w), w->hwnd);
    w->parent = np;
    if (np && !(w->style & WS_CHILD)) port_log("[USER] SetParent of a popup %08X\n", w->hwnd);
    link_child(sibling_parent(w), w->hwnd, 1);
    RET(2, old ? old : HWND_DESKTOP_VALUE);
}

W32(GetWindow)
{
    Wnd *w = wnd_get(ARG(0)), *p;
    uint32_t h;
    if (ARG(0) == HWND_DESKTOP_VALUE && ARG(1) == 5) RET(2, g_top_first);
    if (!w) RET(2, 0);
    switch (ARG(1)) {
    case 0:                                         /* GW_HWNDFIRST */
        RET(2, *child_head(sibling_parent(w)));
    case 1:                                         /* GW_HWNDLAST */
        for (h = *child_head(sibling_parent(w)); h && wnd_get(h)->next_sibling; h = wnd_get(h)->next_sibling) {}
        RET(2, h);
    case 2: RET(2, w->next_sibling);                /* GW_HWNDNEXT */
    case 3:                                         /* GW_HWNDPREV */
        for (h = *child_head(sibling_parent(w)); h; h = wnd_get(h)->next_sibling)
            if (wnd_get(h)->next_sibling == w->hwnd) RET(2, h);
        RET(2, 0);
    case 4: RET(2, w->owner);                       /* GW_OWNER */
    case 5: RET(2, w->first_child);                 /* GW_CHILD */
    case 6:                                         /* GW_ENABLEDPOPUP */
        RET(2, 0);
    default:
        (void)p;
        RET(2, 0);
    }
}

W32(GetTopWindow)
{
    if (!ARG(0) || ARG(0) == HWND_DESKTOP_VALUE) RET(1, g_top_first);
    {
        WARG(1);
        RET(1, w->first_child);
    }
}

W32(GetDesktopWindow) { RET(0, HWND_DESKTOP_VALUE); }

static uint32_t find_window(uint32_t parent, uint32_t after, uint32_t cls_va, uint32_t title_va)
{
    uint32_t h = after ? wnd_get(after)->next_sibling : *child_head(parent);
    WndClass *c = cls_va ? class_find(cls_va) : NULL;
    if (cls_va && !c) return 0;
    for (; h; h = wnd_get(h)->next_sibling) {
        Wnd *w = wnd_get(h);
        if (c && w->cls != c) continue;
        if (title_va && strcmp(w->text, GSTR(title_va))) continue;
        return h;
    }
    return 0;
}

W32(FindWindowA) { RET(2, find_window(0, 0, ARG(0), ARG(1))); }
W32(FindWindowExA)
{
    uint32_t p = ARG(0) == HWND_DESKTOP_VALUE ? 0 : ARG(0);
    if (ARG(1) && !wnd_get(ARG(1))) RET(4, 0);
    RET(4, find_window(p, ARG(1), ARG(2), ARG(3)));
}

W32(GetWindowThreadProcessId)
{
    Wnd *w = wnd_get(ARG(0));
    if (ARG(1)) MEM32(ARG(1)) = MEM32(g_fs_base + TIB_PID);
    RET(2, w ? w->tid : MEM32(g_fs_base + TIB_TID));
}

W32(GetLastActivePopup) { RET(1, ARG(0)); }

/* ---- longs ---- */

static uint32_t get_long(Wnd *w, int32_t i)
{
    switch (i) {
    case -4: return w->wndproc;
    case -6: return w->inst;
    case -8: return (w->style & WS_CHILD) ? w->parent : w->owner;
    case -12: return w->id;
    case -16: return w->style;
    case -20: return w->exstyle;
    case -21: return w->userdata;
    default:
        if (i >= 0 && (uint32_t)i + 4 <= w->nextra) return *(uint32_t *)(w->extra + i);
        port_log("[USER] GetWindowLong(%08X, %d) out of range\n", w->hwnd, i);
        return 0;
    }
}

static uint32_t set_long(Wnd *w, int32_t i, uint32_t v)
{
    uint32_t old = get_long(w, i);
    switch (i) {
    case -4: w->wndproc = v; break;
    case -6: w->inst = v; break;
    case -8: w->owner = v; break;
    case -12: w->id = v; break;
    case -16: {
        /* WM_STYLECHANGING/CHANGED with STYLESTRUCT {old, new}. */
        uint32_t ss;
        g_esp -= 8;
        ss = g_esp;
        MEM32(ss) = w->style;
        MEM32(ss + 4) = v;
        uint32_t h = w->hwnd;
        send_message(h, WM_STYLECHANGING, (uint32_t)-16, ss);
        if (wnd_get(h)) {
            w->style = MEM32(ss + 4);
            send_message(h, WM_STYLECHANGED, (uint32_t)-16, ss);
        }
        g_esp += 8;
        break;
    }
    case -20: w->exstyle = v; break;
    case -21: w->userdata = v; break;
    default:
        if (i >= 0 && (uint32_t)i + 4 <= w->nextra) *(uint32_t *)(w->extra + i) = v;
        else port_log("[USER] SetWindowLong(%08X, %d) out of range\n", w->hwnd, i);
        break;
    }
    return old;
}

W32(GetWindowLongA) { WARG(2); RET(2, get_long(w, (int32_t)ARG(1))); }
W32(SetWindowLongA) { WARG(3); RET(3, set_long(w, (int32_t)ARG(1), ARG(2))); }

W32(GetClassLongA)
{
    WARG(2);
    switch ((int32_t)ARG(1)) {
    case -10: RET(2, w->cls->brush);
    case -12: RET(2, w->cls->cursor);
    case -14: RET(2, w->cls->icon);
    case -16: RET(2, w->cls->inst);
    case -18: RET(2, w->cls->wnd_extra);
    case -20: RET(2, w->cls->cls_extra);
    case -24: RET(2, w->cls->wndproc);
    case -26: RET(2, w->cls->style);
    case -32: RET(2, w->cls->atom);
    default: RET(2, 0);
    }
}

W32(GetClassNameA)
{
    size_t L;
    WARG(3);
    L = strlen(w->cls->name);
    if (!ARG(2)) RET(3, 0);
    if (L >= ARG(2)) L = ARG(2) - 1;
    memcpy(ARGP(1), w->cls->name, L);
    MEM8(ARG(1) + L) = 0;
    RET(3, (uint32_t)L);
}

/* ---- properties ---- */

static uint32_t prop_atom(uint32_t name)
{
    extern uint32_t user_register_name(const char *name);
    return name <= 0xFFFF ? name : user_register_name(GSTR(name));
}

W32(SetPropA)
{
    uint32_t a = prop_atom(ARG(1));
    int i, free_i = -1;
    WARG(3);
    for (i = 0; i < WND_PROP_MAX; i++) {
        if (w->props[i].atom == a) { w->props[i].value = ARG(2); RET(3, 1); }
        if (!w->props[i].atom && free_i < 0) free_i = i;
    }
    if (free_i < 0) port_fatal("[USER] too many window properties\n");
    w->props[free_i].atom = a;
    w->props[free_i].value = ARG(2);
    RET(3, 1);
}

W32(GetPropA)
{
    uint32_t a = prop_atom(ARG(1));
    int i;
    WARG(2);
    for (i = 0; i < WND_PROP_MAX; i++)
        if (w->props[i].atom == a) RET(2, w->props[i].value);
    RET(2, 0);
}

W32(RemovePropA)
{
    uint32_t a = prop_atom(ARG(1)), v;
    int i;
    WARG(2);
    for (i = 0; i < WND_PROP_MAX; i++)
        if (w->props[i].atom == a) {
            v = w->props[i].value;
            w->props[i].atom = 0;
            RET(2, v);
        }
    RET(2, 0);
}

/* ---- text ---- */

W32(SetWindowTextA) { WARG(2); RET(2, send_message(ARG(0), WM_SETTEXT, 0, ARG(1))); }
W32(GetWindowTextA)
{
    WARG(3);
    (void)w;
    if (!ARG(2)) RET(3, 0);
    RET(3, send_message(ARG(0), WM_GETTEXT, ARG(2), ARG(1)));
}
W32(GetWindowTextLengthA) { WARG(1); (void)w; RET(1, send_message(ARG(0), WM_GETTEXTLENGTH, 0, 0)); }

/* ---- position ---- */

W32(GetWindowRect)
{
    int x, y;
    if (ARG(0) == HWND_DESKTOP_VALUE) {
        int sw, sh;
        w32_screen_size(&sw, &sh);
        rect_set(ARG(1), 0, 0, sw, sh);
        RET(2, 1);
    }
    {
        WARG(2);
        wnd_screen_origin(w, &x, &y);
        rect_set(ARG(1), x, y, x + w->w, y + w->h);
        if (getenv("WA_TRACE_RECTS"))
            port_log("[USER] GetWindowRect(%08X id %u) = %d,%d %dx%d from %08X%c", ARG(0), w->id, x, y, w->w, w->h, MEM32(g_esp), 10);
    }
    RET(2, 1);
}

W32(GetClientRect)
{
    if (ARG(0) == HWND_DESKTOP_VALUE) {
        int sw, sh;
        w32_screen_size(&sw, &sh);
        rect_set(ARG(1), 0, 0, sw, sh);
        RET(2, 1);
    }
    {
        WARG(2);
        rect_set(ARG(1), 0, 0, SDL_max(0, w->w - w->bl - w->br), SDL_max(0, w->h - w->bt - w->bb));
    }
    RET(2, 1);
}

static void client_origin_of(uint32_t h, int *x, int *y)
{
    Wnd *w = wnd_get(h);
    if (w) wnd_client_origin(w, x, y); else { *x = 0; *y = 0; }
}

W32(ClientToScreen)
{
    int x, y;
    client_origin_of(ARG(0), &x, &y);
    MEM32(ARG(1)) += (uint32_t)x;
    MEM32(ARG(1) + 4) += (uint32_t)y;
    RET(2, 1);
}

W32(ScreenToClient)
{
    int x, y;
    client_origin_of(ARG(0), &x, &y);
    MEM32(ARG(1)) -= (uint32_t)x;
    MEM32(ARG(1) + 4) -= (uint32_t)y;
    RET(2, 1);
}

W32(MapWindowPoints)
{
    int fx, fy, tx, ty;
    uint32_t i, p = ARG(2);
    int dx, dy;
    client_origin_of(ARG(0), &fx, &fy);
    client_origin_of(ARG(1), &tx, &ty);
    dx = fx - tx;
    dy = fy - ty;
    for (i = 0; i < ARG(3); i++) {
        MEM32(p + 8 * i) += (uint32_t)dx;
        MEM32(p + 8 * i + 4) += (uint32_t)dy;
    }
    RET(4, ((uint32_t)(uint16_t)dx) | ((uint32_t)(uint16_t)dy << 16));
}

W32(WindowFromPoint) { RET(2, wnd_from_point((int32_t)ARG(0), (int32_t)ARG(1))); }

W32(ChildWindowFromPointEx)
{
    int ox, oy, sx, sy;
    uint32_t h, flags = ARG(3);
    WARG(4);
    wnd_client_origin(w, &ox, &oy);
    sx = ox + (int32_t)ARG(1);
    sy = oy + (int32_t)ARG(2);
    if (!contains(w, sx, sy)) RET(4, 0);
    for (h = w->first_child; h; h = wnd_get(h)->next_sibling) {
        Wnd *c = wnd_get(h);
        if ((flags & 1u) && !(c->style & WS_VISIBLE)) continue;
        if ((flags & 2u) && (c->style & WS_DISABLED)) continue;
        if ((flags & 4u) && (c->exstyle & 0x20u)) continue;
        if (contains(c, sx, sy)) RET(4, h);
    }
    RET(4, ARG(0));
}

W32(MoveWindow)
{
    WARG(6);
    wnd_set_pos(w, (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4), 0x4u | 0x10u);
    RET(6, 1);
}

W32(SetWindowPos)
{
    uint32_t after = ARG(1), flags = ARG(6);
    WARG(7);
    if (!(flags & 4u)) {
        uint32_t sp = sibling_parent(w);
        unlink_child(sp, w->hwnd);
        if (after == 1u) link_child(sp, w->hwnd, 0);                          /* HWND_BOTTOM */
        else if (after == 0 || after == 0xFFFFFFFFu || after == 0xFFFFFFFEu || !wnd_get(after))
            link_child(sp, w->hwnd, 1);
        else {
            Wnd *a = wnd_get(after);
            w->next_sibling = a->next_sibling;
            a->next_sibling = w->hwnd;
        }
    }
    if ((flags & 0x40u) && !(w->style & WS_VISIBLE)) send_message(ARG(0), WM_SHOWWINDOW, 1, 0);
    if ((flags & 0x80u) && (w->style & WS_VISIBLE)) send_message(ARG(0), WM_SHOWWINDOW, 0, 0);
    if (!(w = wnd_get(ARG(0)))) RET(7, 0);
    wnd_set_pos(w, (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4), (int32_t)ARG(5), flags);
    if ((flags & 0x40u) && !(flags & 0x10u) && !(w->style & WS_CHILD) && wnd_get(ARG(0))) set_active(ARG(0));
    RET(7, 1);
}

W32(BringWindowToTop)
{
    WARG(1);
    unlink_child(sibling_parent(w), w->hwnd);
    link_child(sibling_parent(w), w->hwnd, 1);
    if (!(w->style & WS_CHILD)) set_active(w->hwnd);
    RET(1, 1);
}

/* WINDOWPLACEMENT: length, flags, showCmd, ptMin, ptMax, rcNormal (44 bytes). */
W32(GetWindowPlacement)
{
    uint32_t p = ARG(1);
    WARG(2);
    MEM32(p + 4) = 0;
    MEM32(p + 8) = (w->style & WS_MINIMIZE) ? 2u : (w->style & WS_MAXIMIZE) ? 3u : 1u;
    MEM32(p + 12) = MEM32(p + 16) = MEM32(p + 20) = MEM32(p + 24) = 0xFFFFFFFFu;
    rect_set(p + 28, w->x, w->y, w->x + w->w, w->y + w->h);
    RET(2, 1);
}

W32(SetWindowPlacement)
{
    uint32_t p = ARG(1);
    WARG(2);
    wnd_set_pos(w, RL(p + 28), RT_(p + 28), RR(p + 28) - RL(p + 28), RB(p + 28) - RT_(p + 28), 0x4u | 0x10u);
    if ((w = wnd_get(ARG(0)))) wnd_show(w, MEM32(p + 8) != 0);
    RET(2, 1);
}

W32(ShowWindow)
{
    uint32_t cmd = ARG(1), was;
    WARG(2);
    was = (w->style & WS_VISIBLE) != 0;
#ifdef __ANDROID__
    /* No taskbar to bring a minimised game back from: the window stays, and WA is brought
     * back in a moment as from the taskbar (message.c). Its menu's "Minimise game" is
     * dimmed for touch; this is for a mouse. */
    if ((cmd == 2 || cmd == 6 || cmd == 7) && !(w->style & WS_CHILD)) { user_restore_later(ARG(0)); RET(2, was); }
#endif
    switch (cmd) {
    case 0: wnd_show(w, 0); break;                                  /* SW_HIDE */
    case 2: case 6: case 7: w->style |= WS_MINIMIZE; wnd_show(w, cmd != 6); break;
    case 3: w->style |= WS_MAXIMIZE; w->style &= ~WS_MINIMIZE; wnd_show(w, 1); break;
    default: w->style &= ~WS_MINIMIZE; wnd_show(w, 1); break;
    }
    if ((w = wnd_get(ARG(0))) && cmd != 0 && cmd != 4 && cmd != 7 && cmd != 8 && !(w->style & WS_CHILD))
        set_active(ARG(0));
    RET(2, was);
}

W32(LockWindowUpdate) { RET(1, 1); }
W32(FlashWindow) { RET(2, 0); }

/* ---- painting: the game draws through OpenGL; this only keeps WM_PAINT honest ---- */

W32(InvalidateRect)
{
    Wnd *w = wnd_get(ARG(0));
    if (!ARG(0)) RET(3, 1);
    if (!w) RET(3, 0);
    w->invalid = 1 | (ARG(2) ? 2 : 0);
    RET(3, 1);
}

W32(ValidateRect)
{
    Wnd *w = wnd_get(ARG(0));
    if (w && !ARG(1)) w->invalid = 0;
    RET(2, 1);
}

W32(UpdateWindow)
{
    Wnd *w = wnd_get(ARG(0));
    if (!w) RET(1, 0);
    if (w->invalid && wnd_is_visible(ARG(0))) send_message(ARG(0), WM_PAINT, 0, 0);
    RET(1, 1);
}

/* PAINTSTRUCT: hdc, fErase, rcPaint, fRestore, fIncUpdate, rgbReserved[32]. */
W32(BeginPaint)
{
    extern uint32_t gdi_dc_new(uint32_t hwnd);
    uint32_t ps = ARG(1);
    WARG(2);
    memset(G2H(ps), 0, 64);
    MEM32(ps) = gdi_dc_new(ARG(0));
    MEM32(ps + 4) = (w->invalid & 2) != 0;
    if (MEM32(ps + 4)) send_message(ARG(0), WM_ERASEBKGND, MEM32(ps), 0);
    if (!(w = wnd_get(ARG(0)))) RET(2, MEM32(ps));
    rect_set(ps + 8, 0, 0, w->w - w->bl - w->br, w->h - w->bt - w->bb);
    w->invalid = 0;
    RET(2, MEM32(ps));
}

W32(EndPaint)
{
    extern void gdi_dc_free(uint32_t hdc);
    gdi_dc_free(MEM32(ARG(1)));
    RET(2, 1);
}

/* ---- menus: WA's windows have none ---- */

W32(GetMenu) { RET(1, 0); }
W32(GetSubMenu) { RET(2, 0); }
W32(GetMenuItemCount) { RET(1, 0xFFFFFFFFu); }
W32(GetMenuItemID) { RET(2, 0xFFFFFFFFu); }
W32(GetMenuState) { RET(3, 0xFFFFFFFFu); }
W32(EnableMenuItem) { RET(3, 0xFFFFFFFFu); }
W32(CheckMenuItem) { RET(3, 0xFFFFFFFFu); }
W32(ModifyMenuA) { RET(5, 0); }
W32(DestroyMenu) { RET(1, 1); }
W32(SetMenuItemBitmaps) { RET(5, 0); }
W32(GetMenuCheckMarkDimensions) { RET(0, 13u | (13u << 16)); }

const W32Export w32_user32_exports_window[] = {
    X(RegisterClassA, 1), X(RegisterClassExA, 1), X(GetClassInfoA, 3), X(GetClassInfoExA, 3),
    X(UnregisterClassA, 2),
    X(SetWindowsHookExA, 4), X(UnhookWindowsHookEx, 1), X(CallNextHookEx, 4),
    X(CreateWindowExA, 12), X(DestroyWindow, 1),
    X(IsWindow, 1), X(IsWindowVisible, 1), X(IsWindowEnabled, 1), X(IsIconic, 1), X(IsChild, 2),
    X(EnableWindow, 2), X(GetParent, 1), X(SetParent, 2), X(GetWindow, 2), X(GetTopWindow, 1),
    X(GetDesktopWindow, 0), X(FindWindowA, 2), X(FindWindowExA, 4), X(GetWindowThreadProcessId, 2),
    X(GetLastActivePopup, 1), X(GetWindowLongA, 2), X(SetWindowLongA, 3), X(GetClassLongA, 2),
    X(GetClassNameA, 3), X(SetPropA, 3), X(GetPropA, 2), X(RemovePropA, 2),
    X(SetWindowTextA, 2), X(GetWindowTextA, 3), X(GetWindowTextLengthA, 1),
    X(GetWindowRect, 2), X(GetClientRect, 2), X(ClientToScreen, 2), X(ScreenToClient, 2),
    X(MapWindowPoints, 4), X(WindowFromPoint, 2), X(ChildWindowFromPointEx, 4),
    X(MoveWindow, 6), X(SetWindowPos, 7), X(BringWindowToTop, 1), X(GetWindowPlacement, 2),
    X(SetWindowPlacement, 2), X(ShowWindow, 2), X(LockWindowUpdate, 1), X(FlashWindow, 2),
    X(InvalidateRect, 3), X(ValidateRect, 2), X(UpdateWindow, 1), X(BeginPaint, 2), X(EndPaint, 2),
    X(GetMenu, 1), X(GetSubMenu, 2), X(GetMenuItemCount, 1), X(GetMenuItemID, 2),
    X(GetMenuState, 3), X(EnableMenuItem, 3), X(CheckMenuItem, 3), X(ModifyMenuA, 5),
    X(DestroyMenu, 1), X(SetMenuItemBitmaps, 5), X(GetMenuCheckMarkDimensions, 0),
    XEND
};
