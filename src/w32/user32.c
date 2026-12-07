/* USER32: windows, messages, dialogs, input. */
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "w32.h"
#include "gdi.h"

/* ---- registered names: window messages and clipboard formats share 0xC000+ ---- */
#define ATOM_MAX 256
static char *g_atom_names[ATOM_MAX];
static int g_natoms;

static uint32_t register_name(const char *name)
{
    int i;
    for (i = 0; i < g_natoms; i++)
        if (!SDL_strcasecmp(g_atom_names[i], name)) return 0xC000u + (uint32_t)i;
    if (g_natoms == ATOM_MAX) port_fatal("[USER] out of registered names\n");
    g_atom_names[g_natoms] = SDL_strdup(name);
    return 0xC000u + (uint32_t)g_natoms++;
}

W32(RegisterWindowMessageA) { RET(1, register_name(ARGS(0))); }
W32(RegisterClipboardFormatA) { RET(1, register_name(ARGS(0))); }

/* ---- the screen ---- */

static int g_video_up;

void w32_video_init(void)
{
    if (g_video_up) return;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
        port_fatal("[USER] SDL video init failed: %s\n", SDL_GetError());
    g_video_up = 1;
}

/* Desktop size in pixels. */
void w32_screen_size(int *w, int *h)
{
    const SDL_DisplayMode *m;
    w32_video_init();
    m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    if (!m) { *w = 1920; *h = 1080; return; }
    *w = (int)(m->w * (m->pixel_density > 0 ? m->pixel_density : 1.0f) + 0.5f);
    *h = (int)(m->h * (m->pixel_density > 0 ? m->pixel_density : 1.0f) + 0.5f);
}

/* Windows 10 at 100% scale, classic metrics. */
W32(GetSystemMetrics)
{
    int w, h;
    uint32_t r = 0;
    w32_screen_size(&w, &h);
    switch (ARG(0)) {
    case 0: case 16: case 61: case 78: r = (uint32_t)w; break;          /* CXSCREEN, FULLSCREEN, MAXIMIZED, VIRTUAL */
    case 1: case 62: case 79: r = (uint32_t)h; break;
    case 17: r = (uint32_t)(h - 63); break;                              /* CYFULLSCREEN: minus caption and taskbar */
    case 2: case 3: case 20: case 21: r = 17; break;                     /* scroll bars */
    case 4: r = 23; break;                                               /* CYCAPTION */
    case 5: case 6: r = 1; break;                                        /* borders */
    case 7: case 8: r = 3; break;                                        /* dialog frames */
    case 11: case 12: case 13: case 14: r = 32; break;                   /* icons, cursors */
    case 15: r = 20; break;                                              /* CYMENU */
    case 19: r = 1; break;                                               /* MOUSEPRESENT */
    case 23: r = 0; break;                                               /* SWAPBUTTON */
    case 28: r = 136; break;
    case 29: r = 39; break;
    case 30: case 31: r = 36; break;
    case 32: case 33: r = 4; break;                                      /* frames */
    case 36: case 37: case 68: case 69: r = 4; break;                    /* double click, drag */
    case 43: r = 3; break;                                               /* CMOUSEBUTTONS */
    case 45: case 46: r = 2; break;                                      /* edges */
    case 49: case 50: r = 16; break;                                     /* small icons */
    case 71: case 72: r = 13; break;                                     /* menu checks */
    case 75: r = 1; break;                                               /* MOUSEWHEELPRESENT */
    case 80: r = 1; break;                                               /* CMONITORS */
    case 81: r = 1; break;                                               /* SAMEDISPLAYFORMAT */
    case 92: r = 4; break;                                               /* CXPADDEDBORDER */
    default:
        port_log("[USER] GetSystemMetrics(%u) -> 0\n", ARG(0));
        break;
    }
    RET(1, r);
}

W32(GetSysColor) { RET(1, gdi_sys_color(ARG(0))); }

static uint32_t g_sys_brush[31];
W32(GetSysColorBrush)
{
    uint32_t i = ARG(0);
    if (i >= 31) RET(1, 0);
    if (!g_sys_brush[i]) {
        g_sys_brush[i] = gdi_obj_new(GDI_BRUSH, gdi_sys_color(i), 0, 0);
        gdi_obj(g_sys_brush[i])->stock = 1;
    }
    RET(1, g_sys_brush[i]);
}

/* ---- cursors and icons: system ones by id (style = id), the game's by
 * resource (width = resource id, color = 1 for a resource) ---- */

#define RT_CURSOR_GROUP 12u
#define RT_ICON_GROUP   14u
#define RT_BITMAP        2u

static uint32_t g_sys_cursor[32];
static uint32_t g_cursor_cur;
static int32_t g_cursor_show;

static uint32_t load_cursor_icon(uint32_t inst, uint32_t name, int kind)
{
    uint32_t size;
    if (!inst || name <= 0xFFFF) {
        if (!inst) {
            /* System cursor/icon 0x7F00..: one shared handle each. */
            uint32_t slot = (name - 0x7F00u) & 31u;
            if (name < 0x7F00u || name > 0x7F8Au) {
                port_log("[USER] unknown system %s %u\n", kind == GDI_CURSOR ? "cursor" : "icon", name);
                return 0;
            }
            if (kind == GDI_ICON) slot = (slot + 16u) & 31u;
            if (!g_sys_cursor[slot]) {
                g_sys_cursor[slot] = gdi_obj_new(kind, 0, (int)name, 0);
                gdi_obj(g_sys_cursor[slot])->stock = 1;
            }
            return g_sys_cursor[slot];
        }
    }
    if (!pe_find_resource(kind == GDI_CURSOR ? RT_CURSOR_GROUP : RT_ICON_GROUP, name, 0, &size)) {
        port_log("[USER] no %s resource %s\n", kind == GDI_CURSOR ? "cursor" : "icon",
                 name > 0xFFFF ? GSTR(name) : "(id)");
        set_last_error(1812);   /* ERROR_RESOURCE_NAME_NOT_FOUND */
        return 0;
    }
    return gdi_obj_new(kind, 1, 0, (int)name);
}

W32(LoadCursorA) { RET(2, load_cursor_icon(ARG(0), ARG(1), GDI_CURSOR)); }
W32(LoadIconA) { RET(2, load_cursor_icon(ARG(0), ARG(1), GDI_ICON)); }

/* LoadImageA(inst, name, type, cx, cy, flags) */
W32(LoadImageA)
{
    switch (ARG(2)) {
    case 1: RET(6, load_cursor_icon(ARG(0), ARG(1), GDI_ICON));
    case 2: RET(6, load_cursor_icon(ARG(0), ARG(1), GDI_CURSOR));
    default:
        port_fatal("[USER] LoadImageA type %u is not implemented yet\n", ARG(2));
    }
}

W32(DestroyIcon) { RET(1, 1); }

W32(SetCursor)
{
    uint32_t prev = g_cursor_cur;
    g_cursor_cur = ARG(0);
    RET(1, prev);
}

W32(ShowCursor)
{
    g_cursor_show += ARG(0) ? 1 : -1;
    RET(1, (uint32_t)g_cursor_show);
}

W32(GetDC) { RET(1, gdi_dc_new(ARG(0))); }
W32(GetWindowDC) { RET(1, gdi_dc_new(ARG(0))); }
W32(ReleaseDC) { gdi_dc_free(ARG(1)); RET(2, 1); }

/* ---- rectangles: RECT = left, top, right, bottom (int32) ---- */

#define RL(va) (*(int32_t *)G2H(va))
#define RT_(va) (*(int32_t *)G2H((va) + 4))
#define RR(va) (*(int32_t *)G2H((va) + 8))
#define RB(va) (*(int32_t *)G2H((va) + 12))

static int rect_empty(uint32_t r) { return RR(r) <= RL(r) || RB(r) <= RT_(r); }
static void rect_set(uint32_t r, int32_t l, int32_t t, int32_t rr, int32_t b)
{
    RL(r) = l; RT_(r) = t; RR(r) = rr; RB(r) = b;
}

W32(SetRect) { rect_set(ARG(0), (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4)); RET(5, 1); }
W32(SetRectEmpty) { rect_set(ARG(0), 0, 0, 0, 0); RET(1, 1); }
W32(CopyRect) { memmove(ARGP(0), ARGP(1), 16); RET(2, 1); }
W32(EqualRect) { RET(2, !memcmp(ARGP(0), ARGP(1), 16)); }
W32(OffsetRect)
{
    int32_t dx = (int32_t)ARG(1), dy = (int32_t)ARG(2);
    uint32_t r = ARG(0);
    rect_set(r, RL(r) + dx, RT_(r) + dy, RR(r) + dx, RB(r) + dy);
    RET(3, 1);
}
W32(InflateRect)
{
    int32_t dx = (int32_t)ARG(1), dy = (int32_t)ARG(2);
    uint32_t r = ARG(0);
    rect_set(r, RL(r) - dx, RT_(r) - dy, RR(r) + dx, RB(r) + dy);
    RET(3, 1);
}
W32(PtInRect)
{
    uint32_t r = ARG(0);
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2);
    RET(3, x >= RL(r) && x < RR(r) && y >= RT_(r) && y < RB(r));
}
W32(IntersectRect)
{
    uint32_t d = ARG(0), a = ARG(1), b = ARG(2);
    int32_t l = SDL_max(RL(a), RL(b)), t = SDL_max(RT_(a), RT_(b));
    int32_t r = SDL_min(RR(a), RR(b)), bo = SDL_min(RB(a), RB(b));
    if (r <= l || bo <= t) { rect_set(d, 0, 0, 0, 0); RET(3, 0); }
    rect_set(d, l, t, r, bo);
    RET(3, 1);
}
W32(SubtractRect)
{
    /* Windows only subtracts when b covers a whole side of a. */
    uint32_t d = ARG(0), a = ARG(1), b = ARG(2);
    int32_t l = RL(a), t = RT_(a), r = RR(a), bo = RB(a);
    if (rect_empty(a)) { rect_set(d, 0, 0, 0, 0); RET(3, 0); }
    if (RT_(b) <= t && RB(b) >= bo) {
        if (RL(b) <= l && RR(b) > l) l = RR(b);
        else if (RR(b) >= r && RL(b) < r) r = RL(b);
    } else if (RL(b) <= l && RR(b) >= r) {
        if (RT_(b) <= t && RB(b) > t) t = RB(b);
        else if (RB(b) >= bo && RT_(b) < bo) bo = RT_(b);
    }
    rect_set(d, l, t, r, bo);
    RET(3, !rect_empty(d));
}

/* ---- input state (phase 3 fills these from SDL) ---- */

static int32_t g_mouse_x, g_mouse_y;
static uint8_t g_key_state[256];

W32(GetCursorPos) { MEM32(ARG(0)) = (uint32_t)g_mouse_x; MEM32(ARG(0) + 4) = (uint32_t)g_mouse_y; RET(1, 1); }
W32(SetCursorPos) { g_mouse_x = (int32_t)ARG(0); g_mouse_y = (int32_t)ARG(1); RET(2, 1); }
W32(GetKeyState) { RET(1, (uint32_t)(int16_t)((g_key_state[ARG(0) & 255] & 0x80 ? 0x8000 : 0) | (g_key_state[ARG(0) & 255] & 1))); }
W32(GetKeyboardState) { memcpy(ARGP(0), g_key_state, 256); RET(1, 1); }
W32(SetKeyboardState) { memcpy(g_key_state, ARGP(0), 256); RET(1, 1); }
W32(GetKeyboardLayout) { RET(1, 0x04160416u); }
W32(GetMessageTime) { RET(0, (uint32_t)SDL_GetTicks()); }
W32(GetMessagePos) { RET(0, ((uint32_t)g_mouse_y << 16) | ((uint32_t)g_mouse_x & 0xFFFF)); }

/* ---- system parameters ---- */

W32(SystemParametersInfoA)
{
    uint32_t action = ARG(0), pv = ARG(2);
    int w, h;
    switch (action) {
    case 0x0030:                                    /* SPI_GETWORKAREA */
        w32_screen_size(&w, &h);
        rect_set(pv, 0, 0, w, h - 40);
        break;
    case 0x0010: case 0x000E: case 0x0018: case 0x0026: case 0x0068: case 0x200E: case 0x2000:
        if (pv) MEM32(pv) = 0;                      /* screen saver, keyboard, drag... */
        break;
    case 0x000A: if (pv) MEM32(pv) = 3; break;      /* SPI_GETKEYBOARDSPEED */
    case 0x0016: if (pv) MEM32(pv) = 1; break;      /* SPI_GETKEYBOARDDELAY */
    case 0x0029:                                    /* SPI_GETNONCLIENTMETRICS: leave zeros */
    case 0x0034: case 0x003A: case 0x0035: case 0x003B:   /* sticky/toggle/filter keys */
        if (pv && MEM32(pv) >= 8) memset((uint8_t *)G2H(pv) + 4, 0, MEM32(pv) - 4);
        break;
    default:
        if (ARG(3) || action & 1) {
            /* A SET: accept and ignore. */
            if (w32_trace) port_log("[USER] SystemParametersInfo set 0x%X ignored\n", action);
        } else {
            port_log("[USER] SystemParametersInfo(0x%X) not known: zeros\n", action);
            if (pv) MEM32(pv) = 0;
        }
        break;
    }
    RET(4, 1);
}

/* DEVMODEA: dmBitsPerPel 0x68, dmPelsWidth 0x6C, dmPelsHeight 0x70, dmDisplayFrequency 0x78,
 * dmFields 0x28, dmSize 0x24 (156). Mode -1 = current; then the SDL mode list. */
W32(EnumDisplaySettingsA)
{
    uint32_t i = ARG(1), dm = ARG(2);
    int w, h, count = 0;
    float hz = 60.0f;
    SDL_DisplayMode **modes;
    w32_video_init();
    modes = SDL_GetFullscreenDisplayModes(SDL_GetPrimaryDisplay(), &count);
    if (i == 0xFFFFFFFFu || i == 0xFFFFFFFEu) {
        const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        w32_screen_size(&w, &h);
        if (m && m->refresh_rate > 0) hz = m->refresh_rate;
    } else {
        /* Windows lists each size at 8, 16 and 32 bits; we list 32 only. */
        if (!modes || (int)i >= count) { SDL_free(modes); RET(3, 0); }
        w = modes[i]->w;
        h = modes[i]->h;
        hz = modes[i]->refresh_rate > 0 ? modes[i]->refresh_rate : 60.0f;
    }
    SDL_free(modes);
    memset((uint8_t *)G2H(dm) + 0x24, 0, 156 - 0x24);
    MEM16(dm + 0x24) = 156;
    MEM32(dm + 0x28) = 0x005C0000u;    /* BITSPERPEL | PELSWIDTH | PELSHEIGHT | DISPLAYFREQUENCY */
    MEM32(dm + 0x68) = 32;
    MEM32(dm + 0x6C) = (uint32_t)w;
    MEM32(dm + 0x70) = (uint32_t)h;
    MEM32(dm + 0x78) = (uint32_t)(hz + 0.5f);
    RET(3, 1);
}

W32(ChangeDisplaySettingsA) { RET(2, 0); }   /* DISP_CHANGE_SUCCESSFUL; fullscreen is ours */

/* ---- window classes ---- */

typedef struct {
    uint32_t atom;
    char name[128];
    uint32_t style, wndproc, cls_extra, wnd_extra, inst, icon, cursor, brush, menu;
} WndClass;

#define CLASS_MAX 64
static WndClass g_classes[CLASS_MAX];
static int g_nclasses;

static WndClass *class_find(uint32_t name_or_atom)
{
    int i;
    for (i = 0; i < g_nclasses; i++) {
        if (name_or_atom <= 0xFFFF ? g_classes[i].atom == name_or_atom
                                   : !SDL_strcasecmp(g_classes[i].name, GSTR(name_or_atom)))
            return &g_classes[i];
    }
    return NULL;
}

static uint32_t class_register(uint32_t wc, int ex)
{
    /* WNDCLASSA starts at style; WNDCLASSEXA has cbSize first and hIconSm last. */
    uint32_t p = wc + (ex ? 4u : 0u), name = MEM32(p + 36);
    WndClass *c = class_find(name);
    if (c) { set_last_error(1410); return 0; }   /* ERROR_CLASS_ALREADY_EXISTS */
    if (g_nclasses == CLASS_MAX) port_fatal("[USER] too many window classes\n");
    c = &g_classes[g_nclasses++];
    memset(c, 0, sizeof(*c));
    c->style = MEM32(p);
    c->wndproc = MEM32(p + 4);
    c->cls_extra = MEM32(p + 8);
    c->wnd_extra = MEM32(p + 12);
    c->inst = MEM32(p + 16);
    c->icon = MEM32(p + 20);
    c->cursor = MEM32(p + 24);
    c->brush = MEM32(p + 28);
    c->menu = MEM32(p + 32);
    c->atom = 0xC100u + (uint32_t)(g_nclasses - 1);
    snprintf(c->name, sizeof(c->name), "%s", name > 0xFFFF ? GSTR(name) : "#atom");
    if (w32_trace) port_log("[USER] class %s wndproc %08X\n", c->name, c->wndproc);
    return c->atom;
}

W32(RegisterClassA) { RET(1, class_register(ARG(0), 0)); }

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
    if (!c) RET(2, 0);
    *c = g_classes[--g_nclasses];
    RET(2, 1);
}

/* ---- windows that do not exist yet ---- */

W32(FindWindowA)
{
    if (w32_trace) port_log("[USER] FindWindowA(%s, %s) -> none\n", ARG(0) > 0xFFFF ? ARGS(0) : "#",
                            ARG(1) ? ARGS(1) : "-");
    RET(2, 0);
}
W32(FindWindowExA) { RET(4, 0); }
W32(GetDesktopWindow) { RET(0, 0x00010010u); }
W32(GetActiveWindow) { RET(0, 0); }
W32(GetForegroundWindow) { RET(0, 0); }
W32(GetFocus) { RET(0, 0); }
W32(GetCapture) { RET(0, 0); }

/* Only the desktop exists so far. */
#define HWND_DESKTOP_ 0x00010010u
static int is_desktop(uint32_t h) { return h == HWND_DESKTOP_; }
static void no_window(const char *fn, uint32_t h)
{
    if (h && !is_desktop(h)) port_fatal("[USER] %s on window %08X: windows do not exist yet\n", fn, h);
}
W32(GetParent) { no_window("GetParent", ARG(0)); RET(1, 0); }
W32(IsWindow) { RET(1, is_desktop(ARG(0))); }
W32(IsWindowEnabled) { no_window("IsWindowEnabled", ARG(0)); RET(1, 1); }
W32(IsWindowVisible) { no_window("IsWindowVisible", ARG(0)); RET(1, 1); }
W32(IsIconic) { no_window("IsIconic", ARG(0)); RET(1, 0); }
W32(EnableWindow) { no_window("EnableWindow", ARG(0)); RET(2, 0); }
W32(GetLastActivePopup) { RET(1, ARG(0)); }
W32(GetWindowThreadProcessId)
{
    no_window("GetWindowThreadProcessId", ARG(0));
    if (ARG(1)) MEM32(ARG(1)) = MEM32(g_fs_base + TIB_PID);
    RET(2, MEM32(g_fs_base + TIB_TID));
}
W32(GetWindowLongA)
{
    no_window("GetWindowLongA", ARG(0));
    RET(2, (int32_t)ARG(1) == -16 ? 0x96000000u : 0u);   /* GWL_STYLE: popup, visible, clip */
}
W32(GetWindowRect)
{
    int w, h;
    no_window("GetWindowRect", ARG(0));
    w32_screen_size(&w, &h);
    rect_set(ARG(1), 0, 0, w, h);
    RET(2, 1);
}
W32(GetClientRect)
{
    int w, h;
    no_window("GetClientRect", ARG(0));
    w32_screen_size(&w, &h);
    rect_set(ARG(1), 0, 0, w, h);
    RET(2, 1);
}

/* Frame sizes for a style, as classic Windows 10 metrics. */
static void adjust_rect(uint32_t r, uint32_t style, int menu, uint32_t ex)
{
    int b = 0, cap = 0;
    if (style & 0x00040000u) b = 4;                                     /* WS_THICKFRAME */
    else if ((style & 0x00C00000u) || (ex & 1u)) b = 3;                 /* dialog frame, caption */
    else if (style & 0x00800000u) b = 1;                                /* WS_BORDER */
    if ((style & 0x00C00000u) == 0x00C00000u) cap = 23;                 /* WS_CAPTION */
    if (ex & 0x200u) b += 2;                                            /* WS_EX_CLIENTEDGE */
    rect_set(r, RL(r) - b, RT_(r) - b - cap - (menu ? 20 : 0), RR(r) + b, RB(r) + b);
}

W32(AdjustWindowRect) { adjust_rect(ARG(0), ARG(1), ARG(2) != 0, 0); RET(3, 1); }
W32(AdjustWindowRectEx) { adjust_rect(ARG(0), ARG(1), ARG(2) != 0, ARG(3)); RET(4, 1); }

/* Dialogs: the same phase 2 stop as CreateWindowExA. */
W32(CreateDialogIndirectParamA)
{
    uint32_t t = ARG(1);
    port_fatal("[USER] CreateDialogIndirectParamA(inst %08X, template %08X style %08X, %d items, "
               "%dx%d, parent %08X, proc %08X) from 0x%08X: phase 2 reached the first window\n",
               ARG(0), t, MEM32(t), MEM16(t + 8), MEM16(t + 14), MEM16(t + 16), ARG(2), ARG(3),
               MEM32(g_esp));
}
W32(CreateDialogParamA)
{
    port_fatal("[USER] CreateDialogParamA(res %08X, parent %08X) from 0x%08X: phase 2 reached the first window\n",
               ARG(1), ARG(2), MEM32(g_esp));
}
W32(DialogBoxParamA)
{
    port_fatal("[USER] DialogBoxParamA(res %08X, parent %08X) from 0x%08X: phase 2 reached the first window\n",
               ARG(1), ARG(2), MEM32(g_esp));
}

/* ---- message boxes: logged; shown only with WA_MSGBOX=1 (tests run unattended) ---- */

W32(MessageBoxA)
{
    uint32_t type = ARG(3), r;
    const char *text = ARG(1) ? ARGS(1) : "", *caption = ARG(2) ? ARGS(2) : "Error";
    port_log("[USER] MessageBox \"%s\": %s (type %X)\n", caption, text, type);
    switch (type & 0xF) {
    case 1: case 5: r = 1; break;       /* OKCANCEL, RETRYCANCEL: OK / RETRY(4) */
    case 3: case 4: r = 6; break;       /* YESNOCANCEL, YESNO: YES */
    case 2: r = 5; break;               /* ABORTRETRYIGNORE: IGNORE */
    default: r = 1; break;
    }
    if ((type & 0xF) == 5) r = 4;
    if (getenv("WA_MSGBOX") && atoi(getenv("WA_MSGBOX"))) {
        SDL_ShowSimpleMessageBox((type & 0xF0) == 0x10 ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_WARNING,
                                 caption, text, NULL);
    }
    RET(4, r);
}

/* ---- hooks: MFC uses WH_MSGFILTER (-1) and WH_CBT (5, to subclass new windows) ---- */

#define HOOK_MAX 32
typedef struct { int id; uint32_t proc, tid; } Hook;
static Hook g_hooks[HOOK_MAX];

W32(SetWindowsHookExA)
{
    int i;
    for (i = 0; i < HOOK_MAX; i++)
        if (!g_hooks[i].proc) {
            g_hooks[i].id = (int)ARG(0);
            g_hooks[i].proc = ARG(1);
            g_hooks[i].tid = ARG(3);
            if (w32_trace) port_log("[USER] hook %d proc %08X\n", g_hooks[i].id, ARG(1));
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

/* The next hook in the chain: we run one hook per id, so there is none. */
W32(CallNextHookEx) { RET(4, 0); }

/* ---- windows (phase 2 stops at the first one) ---- */

W32(CreateWindowExA)
{
    port_fatal("[USER] CreateWindowExA(ex %08X, class %s, title \"%s\", style %08X, %d,%d %dx%d, "
               "parent %08X, menu %08X, inst %08X, param %08X) from 0x%08X: phase 2 reached it\n",
               ARG(0), ARG(1) > 0xFFFF ? ARGS(1) : "#atom", ARG(2) ? ARGS(2) : "", ARG(3),
               (int)ARG(4), (int)ARG(5), (int)ARG(6), (int)ARG(7), ARG(8), ARG(9), ARG(10), ARG(11),
               MEM32(g_esp));
}

const W32Export w32_user32_exports[] = {
    X(RegisterWindowMessageA, 1), X(RegisterClipboardFormatA, 1), X(GetSystemMetrics, 1),
    X(GetDC, 1), X(GetWindowDC, 1), X(ReleaseDC, 2), X(GetSysColor, 1), X(GetSysColorBrush, 1),
    X(LoadCursorA, 2), X(LoadIconA, 2), X(LoadImageA, 6), X(DestroyIcon, 1), X(SetCursor, 1),
    X(ShowCursor, 1),
    X(SetRect, 5), X(SetRectEmpty, 1), X(CopyRect, 2), X(EqualRect, 2), X(OffsetRect, 3),
    X(InflateRect, 3), X(PtInRect, 3), X(IntersectRect, 3), X(SubtractRect, 3),
    X(GetCursorPos, 1), X(SetCursorPos, 2), X(GetKeyState, 1), X(GetKeyboardState, 1),
    X(SetKeyboardState, 1), X(GetKeyboardLayout, 1), X(GetMessageTime, 0), X(GetMessagePos, 0),
    X(SystemParametersInfoA, 4), X(EnumDisplaySettingsA, 3), X(ChangeDisplaySettingsA, 2),
    X(RegisterClassA, 1), X(GetClassInfoA, 3), X(GetClassInfoExA, 3), X(UnregisterClassA, 2),
    X(FindWindowA, 2), X(FindWindowExA, 4), X(GetDesktopWindow, 0), X(GetActiveWindow, 0),
    X(GetForegroundWindow, 0), X(GetFocus, 0), X(GetCapture, 0),
    X(GetParent, 1), X(IsWindow, 1), X(IsWindowEnabled, 1), X(IsWindowVisible, 1), X(IsIconic, 1),
    X(EnableWindow, 2), X(GetLastActivePopup, 1), X(GetWindowThreadProcessId, 2),
    X(GetWindowLongA, 2), X(GetWindowRect, 2), X(GetClientRect, 2),
    X(AdjustWindowRect, 3), X(AdjustWindowRectEx, 4), X(CreateDialogIndirectParamA, 5), X(CreateDialogParamA, 5), X(DialogBoxParamA, 5),
    X(MessageBoxA, 4), X(SetWindowsHookExA, 4), X(UnhookWindowsHookEx, 1), X(CallNextHookEx, 4),
    X(CreateWindowExA, 12),
    XEND
};
