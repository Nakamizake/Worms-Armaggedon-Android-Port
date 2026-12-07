/* GDI32: device contexts, bitmaps, palettes. */
#include <SDL3/SDL.h>

#include "w32.h"
#include "gdi.h"

void w32_screen_size(int *w, int *h);

uint32_t gdi_dc_new(uint32_t hwnd)
{
    GdiDC *dc = (GdiDC *)SDL_calloc(1, sizeof(*dc));
    dc->hwnd = hwnd;
    dc->text_color = 0x000000;
    dc->bk_color = 0xFFFFFF;
    dc->bk_mode = 2;    /* OPAQUE */
    return handle_new(H_DC, dc);
}

void gdi_dc_free(uint32_t hdc)
{
    GdiDC *dc = (GdiDC *)handle_get(hdc, H_DC);
    if (!dc) return;
    SDL_free(dc);
    handle_free(hdc);
}

/* ---- objects ---- */

uint32_t gdi_obj_new(int kind, uint32_t color, int style, int width)
{
    GdiObj *o = (GdiObj *)SDL_calloc(1, sizeof(*o));
    o->kind = kind;
    o->color = color;
    o->style = style;
    o->width = width;
    return handle_new(H_GDI, o);
}

GdiObj *gdi_obj(uint32_t h) { return (GdiObj *)handle_get(h, H_GDI); }

/* Windows 10 default system colors (COLOR_SCROLLBAR .. COLOR_MENUBAR). */
static const uint32_t g_sys_colors[31] = {
    0xC8C8C8, 0x000000, 0xD1B499, 0xDBCDBF, 0xF0F0F0, 0xFFFFFF, 0x646464, 0x000000,
    0x000000, 0x000000, 0xB4B4B4, 0xFCF7F4, 0xABABAB, 0xD77800, 0xFFFFFF, 0xF0F0F0,
    0xA0A0A0, 0x6D6D6D, 0x000000, 0x000000, 0xFFFFFF, 0x696969, 0xE3E3E3, 0x000000,
    0xE1FFFF, 0x000000, 0xCC6600, 0xEAD1B9, 0xF2E4D7, 0xD77800, 0xF0F0F0,
};

uint32_t gdi_sys_color(uint32_t index) { return index < 31 ? g_sys_colors[index] : 0; }

static uint32_t g_stock[20];

W32(GetStockObject)
{
    uint32_t i = ARG(0), color = 0;
    int kind = GDI_BRUSH, style = 0;
    GdiObj *o;
    if (i >= 20) RET(1, 0);
    if (!g_stock[i]) {
        switch (i) {
        case 0: color = 0xFFFFFF; break;                    /* WHITE_BRUSH */
        case 1: color = 0xC0C0C0; break;                    /* LTGRAY_BRUSH */
        case 2: color = 0x808080; break;                    /* GRAY_BRUSH */
        case 3: color = 0x404040; break;                    /* DKGRAY_BRUSH */
        case 4: color = 0x000000; break;                    /* BLACK_BRUSH */
        case 5: style = 1; break;                           /* NULL_BRUSH */
        case 6: kind = GDI_PEN; color = 0xFFFFFF; break;    /* WHITE_PEN */
        case 7: kind = GDI_PEN; break;                      /* BLACK_PEN */
        case 8: kind = GDI_PEN; style = 5; break;           /* NULL_PEN */
        case 15: kind = GDI_PALETTE; break;                 /* DEFAULT_PALETTE */
        case 18: kind = GDI_BRUSH; break;                   /* DC_BRUSH */
        case 19: kind = GDI_PEN; break;                     /* DC_PEN */
        default: kind = GDI_FONT; break;                    /* fonts 10..17 */
        }
        g_stock[i] = gdi_obj_new(kind, color, style, 1);
        o = gdi_obj(g_stock[i]);
        o->stock = 1;
    }
    RET(1, g_stock[i]);
}

W32(CreateSolidBrush) { RET(1, gdi_obj_new(GDI_BRUSH, ARG(0), 0, 0)); }
W32(CreatePen) { RET(3, gdi_obj_new(GDI_PEN, ARG(2), (int)ARG(0), (int)ARG(1))); }

W32(DeleteObject)
{
    GdiObj *o = gdi_obj(ARG(0));
    if (!o) RET(1, 0);
    if (!o->stock) { SDL_free(o); handle_free(ARG(0)); }
    RET(1, 1);
}

W32(GetDeviceCaps)
{
    int w, h;
    uint32_t r = 0;
    w32_screen_size(&w, &h);
    switch (ARG(1)) {
    case 2: r = 1; break;                       /* TECHNOLOGY: raster display */
    case 4: r = (uint32_t)(w * 254 / 960); break;   /* HORZSIZE, mm at 96 dpi */
    case 6: r = (uint32_t)(h * 254 / 960); break;
    case 8: case 118: r = (uint32_t)w; break;   /* HORZRES, DESKTOPHORZRES */
    case 10: case 117: r = (uint32_t)h; break;
    case 12: r = 32; break;                     /* BITSPIXEL */
    case 14: r = 1; break;                      /* PLANES */
    case 24: r = 0xFFFFFFFFu; break;            /* NUMCOLORS: more than 256 */
    case 38: r = 0x7E99; break;                 /* RASTERCAPS, no RC_PALETTE */
    case 88: case 90: r = 96; break;            /* LOGPIXELSX/Y */
    case 104: r = 0; break;                     /* SIZEPALETTE */
    case 106: r = 20; break;                    /* NUMRESERVED */
    case 108: r = 24; break;                    /* COLORRES */
    case 116: r = 60; break;                    /* VREFRESH */
    default:
        port_log("[GDI] GetDeviceCaps(%u) -> 0\n", ARG(1));
        break;
    }
    RET(2, r);
}

const W32Export w32_gdi32_exports[] = {
    X(GetDeviceCaps, 2), X(GetStockObject, 1), X(CreateSolidBrush, 1), X(CreatePen, 3),
    X(DeleteObject, 1),
    XEND
};
