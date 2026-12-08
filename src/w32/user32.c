/* USER32: windows, messages, dialogs, input. */
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "user.h"
#include "gdi.h"
#include "../port/files.h"

/* ---- registered names: window messages and clipboard formats share 0xC000+ ---- */
#define ATOM_MAX 256
static char *g_atom_names[ATOM_MAX];
static int g_natoms;

uint32_t user_register_name(const char *name)
{
    int i;
    for (i = 0; i < g_natoms; i++)
        if (!SDL_strcasecmp(g_atom_names[i], name)) return 0xC000u + (uint32_t)i;
    if (g_natoms == ATOM_MAX) port_fatal("[USER] out of registered names\n");
    g_atom_names[g_natoms] = SDL_strdup(name);
    return 0xC000u + (uint32_t)g_natoms++;
}

/* The same table answers the global atom calls (kernel32.c); atoms are never
   deleted (WA adds a handful). */
uint32_t user_find_name(const char *name)
{
    int i;
    for (i = 0; i < g_natoms; i++)
        if (!SDL_strcasecmp(g_atom_names[i], name)) return 0xC000u + (uint32_t)i;
    return 0;
}

const char *user_atom_name(uint32_t atom)
{
    uint32_t i = atom - 0xC000u;
    return i < (uint32_t)g_natoms ? g_atom_names[i] : NULL;
}

W32(RegisterWindowMessageA) { RET(1, user_register_name(ARGS(0))); }
W32(RegisterClipboardFormatA) { RET(1, user_register_name(ARGS(0))); }

/* ---- the screen ---- */

static int g_video_up;

void w32_video_init(void)
{
    if (g_video_up) return;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
        port_fatal("[USER] SDL video init failed: %s\n", SDL_GetError());
    g_video_up = 1;
}

/* The real display in pixels. */
static void real_screen_size(int *w, int *h)
{
    const SDL_DisplayMode *m;
    w32_video_init();
    m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    if (!m) { *w = 1920; *h = 1080; return; }
    *w = (int)(m->w * (m->pixel_density > 0 ? m->pixel_density : 1.0f) + 0.5f);
    *h = (int)(m->h * (m->pixel_density > 0 ? m->pixel_density : 1.0f) + 0.5f);
}

#ifdef __ANDROID__
/* A phone has about as many pixels as a PC monitor on a twentieth of its area, and WA
 * draws a match one game pixel per screen pixel: at the phone's own size the worms are
 * tiny. So the game sees a smaller screen of the phone's shape (opengl.c scales it up to
 * the real one), and EnumDisplaySettings lists that shape at a few heights: WA's own
 * resolution option then works as a zoom. WA_SCREEN_H picks the default height. */
static const int k_heights[] = { 480, 540, 600, 720, 900, 1080 };
#define N_HEIGHTS ((int)(sizeof(k_heights) / sizeof(k_heights[0])))

static void shape_size(int hv, int *w, int *h)
{
    int rw, rh;
    real_screen_size(&rw, &rh);
    if (rh > rw) { int t = rw; rw = rh; rh = t; }          /* landscape */
    if (hv > rh) hv = rh;
    *h = hv;
    *w = (int)((double)hv * rw / rh / 8.0 + 0.5) * 8;   /* a multiple of 8, like PC modes */
}

/* Mode i of the list (heights up to the real one, then the real size); 0 past the end. */
static int screen_mode(int i, int *w, int *h)
{
    int rw, rh, n = 0, k;
    real_screen_size(&rw, &rh);
    if (rh > rw) { int t = rw; rw = rh; rh = t; }
    for (k = 0; k < N_HEIGHTS && k_heights[k] < rh; k++, n++)
        if (n == i) { shape_size(k_heights[k], w, h); return 1; }
    if (n == i) { *w = rw; *h = rh; return 1; }
    return 0;
}

int w32_screen_mode_ok(int w, int h)
{
    int i, mw, mh;
    for (i = 0; screen_mode(i, &mw, &mh); i++)
        if (mw == w && mh == h) return 1;
    return 0;
}

void w32_screen_size(int *w, int *h)
{
    const char *e = getenv("WA_SCREEN_H");
    shape_size(e && atoi(e) > 0 ? atoi(e) : 600, w, h);
}
void w32_screen_shape(int lines, int *w, int *h) { shape_size(lines, w, h); }
#else
int w32_screen_mode_ok(int w, int h) { (void)w; (void)h; return 1; }
void w32_screen_size(int *w, int *h) { real_screen_size(w, h); }
void w32_screen_shape(int lines, int *w, int *h)
{
    int rw, rh;
    real_screen_size(&rw, &rh);
    *h = lines;
    *w = (int)((double)lines * rw / (rh > 0 ? rh : 1) / 8.0 + 0.5) * 8;
}
#endif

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

uint32_t gdi_packed_bits(uint32_t bmi);

/* A bitmap resource (packed DIB) or a .bmp file. */
static uint32_t load_bitmap(uint32_t name, uint32_t flags)
{
    uint32_t size, data, hb;
    int dib = (flags & 0x2000u) != 0;                       /* LR_CREATEDIBSECTION */
    if (flags & 0x10u) {                                    /* LR_LOADFROMFILE */
        char gabs[GPATH_MAX], host[GPATH_MAX];
        size_t n = 0;
        uint8_t *f;
        if (!path_guest_abs(GSTR(name), gabs, sizeof(gabs)) || !path_lookup(gabs, host, sizeof(host)) ||
            !(f = (uint8_t *)SDL_LoadFile(host, &n)) || n < 54 || f[0] != 'B' || f[1] != 'M') {
            port_log("[USER] LoadImageA: no bitmap file %s\n", GSTR(name));
            set_last_error(2);
            return 0;
        }
        data = guest_malloc((uint32_t)n, 0);
        memcpy(G2H(data), f, n);
        SDL_free(f);
        hb = gdi_bitmap_from_info(data + 14, data + MEM32(data + 10), dib);
        guest_free(data);
        return hb;
    }
    data = pe_find_resource(RT_BITMAP, name, 0, &size);
    if (!data) {
        if (name > 0xFFFF) port_log("[USER] no bitmap resource %s\n", GSTR(name));
        else port_log("[USER] no bitmap resource #%u\n", name);
        set_last_error(1812);
        return 0;
    }
    return gdi_bitmap_from_info(data, gdi_packed_bits(data), dib);
}

W32(LoadBitmapA) { RET(2, load_bitmap(ARG(1), 0)); }

/* LoadImageA(inst, name, type, cx, cy, flags) */
W32(LoadImageA)
{
    switch (ARG(2)) {
    case 0: RET(6, load_bitmap(ARG(1), ARG(5)));
    case 1: RET(6, load_cursor_icon(ARG(0), ARG(1), GDI_ICON));
    case 2: RET(6, load_cursor_icon(ARG(0), ARG(1), GDI_CURSOR));
    default:
        port_log("[USER] LoadImageA type %u not supported\n", ARG(2));
        RET(6, 0);
    }
}

W32(DestroyIcon) { RET(1, 1); }

/* The cursor: shown when the count is >= 0 and one is set (as SDL's own arrow for now). */
void mouse_mode_update(void);
int user_cursor_hidden(void) { return !(g_cursor_show >= 0 && g_cursor_cur); }

static void cursor_update(void)
{
    if (!user_sdl_window()) return;
    if (!user_cursor_hidden()) SDL_ShowCursor(); else SDL_HideCursor();
    mouse_mode_update();
}

void user_set_cursor(uint32_t h) { g_cursor_cur = h; cursor_update(); }

W32(SetCursor)
{
    uint32_t prev = g_cursor_cur;
    user_set_cursor(ARG(0));
    RET(1, prev);
}

W32(ShowCursor)
{
    g_cursor_show += ARG(0) ? 1 : -1;
    cursor_update();
    RET(1, (uint32_t)g_cursor_show);
}

W32(GetDC) { RET(1, gdi_dc_new(ARG(0))); }
W32(GetWindowDC) { RET(1, gdi_dc_new(ARG(0))); }
W32(ReleaseDC) { gdi_dc_free(ARG(1)); RET(2, 1); }

/* ---- rectangles: RECT = left, top, right, bottom (int32) ---- */

static int rect_empty(uint32_t r) { return RR(r) <= RL(r) || RB(r) <= RT_(r); }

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

/* ---- input state (message.c fills these from SDL) ---- */

int32_t g_mouse_x, g_mouse_y;
uint8_t g_key_state[256];

W32(GetCursorPos) { MEM32(ARG(0)) = (uint32_t)g_mouse_x; MEM32(ARG(0) + 4) = (uint32_t)g_mouse_y; RET(1, 1); }
W32(SetCursorPos) { user_warp_mouse((int32_t)ARG(0), (int32_t)ARG(1)); RET(2, 1); }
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
#ifdef __ANDROID__
        if (!screen_mode((int)i, &w, &h)) { SDL_free(modes); RET(3, 0); }
        (void)count;
#else
        /* Windows lists each size at 8, 16 and 32 bits; we list 32 only. */
        if (!modes || (int)i >= count) { SDL_free(modes); RET(3, 0); }
        w = modes[i]->w;
        h = modes[i]->h;
        hz = modes[i]->refresh_rate > 0 ? modes[i]->refresh_rate : 60.0f;
#endif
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

/* ---- monitors: one, the desktop ---- */

#define HMONITOR_PRIMARY 0x00C00001u
W32(MonitorFromRect) { RET(2, HMONITOR_PRIMARY); }
W32(MonitorFromWindow) { RET(2, HMONITOR_PRIMARY); }
W32(MonitorFromPoint) { RET(3, HMONITOR_PRIMARY); }

/* MONITORINFO(EX)A: cbSize, rcMonitor, rcWork, dwFlags[, szDevice[32]]. */
W32(GetMonitorInfoA)
{
    uint32_t mi = ARG(1);
    int w, h;
    w32_screen_size(&w, &h);
    rect_set(mi + 4, 0, 0, w, h);
    rect_set(mi + 20, 0, 0, w, h - 40);
    MEM32(mi + 36) = 1;                                 /* MONITORINFOF_PRIMARY */
    if (MEM32(mi) >= 72) snprintf((char *)G2H(mi + 40), 32, "\\\\.\\DISPLAY1");
    RET(2, 1);
}

W32(FlashWindowEx) { RET(1, 0); }
W32(GetDoubleClickTime) { RET(0, 500); }

/* ---- characters (code page 1252) ---- */

uint8_t cp1252_upper(uint8_t c)
{
    if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) return (uint8_t)(c - 0x20);
    return c;
}
uint8_t cp1252_lower(uint8_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) return (uint8_t)(c + 0x20);
    return c;
}

W32(CharUpperA)
{
    uint32_t p = ARG(0);
    if (p <= 0xFFFF) RET(1, cp1252_upper((uint8_t)p));
    for (; MEM8(p); p++) MEM8(p) = cp1252_upper(MEM8(p));
    RET(1, ARG(0));
}
W32(CharLowerA)
{
    uint32_t p = ARG(0);
    if (p <= 0xFFFF) RET(1, cp1252_lower((uint8_t)p));
    for (; MEM8(p); p++) MEM8(p) = cp1252_lower(MEM8(p));
    RET(1, ARG(0));
}
W32(CharNextA) { RET(1, MEM8(ARG(0)) ? ARG(0) + 1 : ARG(0)); }
W32(CharPrevA) { RET(2, ARG(1) > ARG(0) ? ARG(1) - 1 : ARG(0)); }

/* wsprintfA: %[-][0][width][.prec][l|h]{d,i,u,x,X,c,s,%} into a 1024-byte buffer. */
static uint32_t guest_wsprintf(uint32_t out, uint32_t fmt, uint32_t ap)
{
    char buf[1024], spec[16];
    size_t n = 0;
    uint32_t f = fmt;
    while (MEM8(f) && n < sizeof(buf) - 1) {
        char c = (char)MEM8(f++);
        size_t sl = 0;
        if (c != '%') { buf[n++] = c; continue; }
        spec[sl++] = '%';
        while (strchr("-0# ", (char)MEM8(f)) && MEM8(f) && sl < 6) spec[sl++] = (char)MEM8(f++);
        while (MEM8(f) >= '0' && MEM8(f) <= '9' && sl < 10) spec[sl++] = (char)MEM8(f++);
        if (MEM8(f) == '.') {
            spec[sl++] = (char)MEM8(f++);
            while (MEM8(f) >= '0' && MEM8(f) <= '9' && sl < 13) spec[sl++] = (char)MEM8(f++);
        }
        while (MEM8(f) == 'l' || MEM8(f) == 'h') f++;
        c = (char)MEM8(f++);
        if (!c) break;
        spec[sl++] = c;
        spec[sl] = 0;
        switch (c) {
        case 'd': case 'i': n += (size_t)snprintf(buf + n, sizeof(buf) - n, spec, (int32_t)MEM32(ap)); ap += 4; break;
        case 'u': case 'x': case 'X': n += (size_t)snprintf(buf + n, sizeof(buf) - n, spec, MEM32(ap)); ap += 4; break;
        case 'c': n += (size_t)snprintf(buf + n, sizeof(buf) - n, spec, (int)(uint8_t)MEM32(ap)); ap += 4; break;
        case 's': n += (size_t)snprintf(buf + n, sizeof(buf) - n, spec, MEM32(ap) ? GSTR(MEM32(ap)) : "(null)"); ap += 4; break;
        default: buf[n++] = c; break;
        }
        if (n > sizeof(buf) - 1) n = sizeof(buf) - 1;
    }
    buf[n] = 0;
    memcpy(G2H(out), buf, n + 1);
    return (uint32_t)n;
}

W32(wsprintfA) { RET_C(guest_wsprintf(ARG(0), ARG(1), g_esp + 12)); }
W32(wvsprintfA) { RET(3, guest_wsprintf(ARG(0), ARG(1), ARG(2))); }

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

/* ---- clipboard: text only (CF_TEXT 1, CF_OEMTEXT 7, CF_UNICODETEXT 13), on SDL's.
   WA pastes into the chat and copies chat or scheme text. Guest text is Windows-1252,
   taken as Latin-1 here (0x80-0x9F as is). ---- */

static uint32_t g_clip_data;    /* the last block GetClipboardData gave: the clipboard owns it */

static int clip_text_format(uint32_t f) { return f == 1 || f == 7 || f == 13; }

W32(OpenClipboard) { RET(1, 1); }
W32(CloseClipboard) { RET(0, 1); }
W32(EmptyClipboard) { RET(0, 1); }
W32(IsClipboardFormatAvailable) { RET(1, clip_text_format(ARG(0)) && SDL_HasClipboardText()); }

W32(GetClipboardData)
{
    uint32_t f = ARG(0), n = 0, i, cp, va;
    char *u, *s;
    if (!clip_text_format(f) || !(u = SDL_GetClipboardText())) RET(1, 0);
    for (s = u; (cp = SDL_StepUTF8((const char **)&s, NULL)) != 0; ) n++;
    va = guest_malloc((n + 1) * (f == 13 ? 2 : 1), 1);
    for (s = u, i = 0; va && i < n; i++) {
        cp = SDL_StepUTF8((const char **)&s, NULL);
        if (f == 13) MEM16(va + 2 * i) = (uint16_t)(cp > 0xFFFF ? '?' : cp);
        else MEM8(va + i) = (uint8_t)(cp > 0xFF ? '?' : cp);
    }
    SDL_free(u);
    if (g_clip_data) guest_free(g_clip_data);
    g_clip_data = va;
    RET(1, va);
}

W32(SetClipboardData)
{
    uint32_t f = ARG(0), h = ARG(1), size, i;
    char *u, *p;
    if (!clip_text_format(f) || !h) RET(2, 0);
    size = guest_msize(h);
    if (!(u = p = (char *)SDL_malloc((size_t)size * 3 + 1))) RET(2, 0);
    for (i = 0; i < size; i += f == 13 ? 2 : 1) {
        uint32_t cp = f == 13 ? (i + 1 < size ? MEM16(h + i) : 0) : MEM8(h + i);
        if (!cp) break;
        if (cp < 0x80) *p++ = (char)cp;
        else if (cp < 0x800) { *p++ = (char)(0xC0 | cp >> 6); *p++ = (char)(0x80 | (cp & 63)); }
        else { *p++ = (char)(0xE0 | cp >> 12); *p++ = (char)(0x80 | (cp >> 6 & 63)); *p++ = (char)(0x80 | (cp & 63)); }
    }
    *p = 0;
    SDL_SetClipboardText(u);
    SDL_free(u);
    guest_free(h);                              /* the clipboard owns it now */
    RET(2, h);
}

const W32Export w32_user32_exports[] = {
    X(OpenClipboard, 1), X(CloseClipboard, 0), X(EmptyClipboard, 0), X(IsClipboardFormatAvailable, 1),
    X(GetClipboardData, 1), X(SetClipboardData, 2),
    X(RegisterWindowMessageA, 1), X(RegisterClipboardFormatA, 1), X(GetSystemMetrics, 1),
    X(GetDC, 1), X(GetWindowDC, 1), X(ReleaseDC, 2), X(GetSysColor, 1), X(GetSysColorBrush, 1),
    X(LoadCursorA, 2), X(LoadIconA, 2), X(LoadImageA, 6), X(LoadBitmapA, 2), X(DestroyIcon, 1), X(SetCursor, 1),
    X(ShowCursor, 1),
    X(SetRect, 5), X(SetRectEmpty, 1), X(CopyRect, 2), X(EqualRect, 2), X(OffsetRect, 3),
    X(InflateRect, 3), X(PtInRect, 3), X(IntersectRect, 3), X(SubtractRect, 3),
    X(GetCursorPos, 1), X(SetCursorPos, 2), X(GetKeyState, 1), X(GetKeyboardState, 1),
    X(SetKeyboardState, 1), X(GetKeyboardLayout, 1), X(GetMessageTime, 0), X(GetMessagePos, 0),
    X(SystemParametersInfoA, 4), X(EnumDisplaySettingsA, 3), X(ChangeDisplaySettingsA, 2),
    X(AdjustWindowRect, 3), X(AdjustWindowRectEx, 4), X(MessageBoxA, 4),
    X(MonitorFromRect, 2), X(MonitorFromWindow, 2), X(MonitorFromPoint, 3), X(GetMonitorInfoA, 2),
    X(FlashWindowEx, 1), X(GetDoubleClickTime, 0), X(CharUpperA, 1), X(CharLowerA, 1),
    X(CharNextA, 1), X(CharPrevA, 2), { "wsprintfA", 0, 0xFF, w_wsprintfA }, X(wvsprintfA, 3),
    XEND
};
