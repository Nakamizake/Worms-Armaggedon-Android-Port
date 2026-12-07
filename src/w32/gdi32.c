/* GDI32: device contexts, bitmaps, palettes. */
#include <stdio.h>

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

static uint32_t stock_object(uint32_t i)
{
    uint32_t color = 0;
    int kind = GDI_BRUSH, style = 0;
    GdiObj *o;
    if (i >= 20) return 0;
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
    return g_stock[i];
}

W32(GetStockObject) { RET(1, stock_object(ARG(0))); }

W32(CreateSolidBrush) { RET(1, gdi_obj_new(GDI_BRUSH, ARG(0), 0, 0)); }
W32(CreatePen) { RET(3, gdi_obj_new(GDI_PEN, ARG(2), (int)ARG(0), (int)ARG(1))); }

W32(DeleteObject)
{
    GdiObj *o = gdi_obj(ARG(0));
    if (!o) RET(1, 0);
    if (!o->stock) {
        if (o->kind == GDI_BITMAP && o->bits) guest_free(o->bits);
        SDL_free(o);
        handle_free(ARG(0));
    }
    RET(1, 1);
}

/* ---- bitmaps ---- */

static uint32_t bitmap_new(int w, int h, int bpp, int dib)
{
    uint32_t hb = gdi_obj_new(GDI_BITMAP, 0, 0, 0);
    GdiObj *o = gdi_obj(hb);
    o->bw = w;
    o->bh = h < 0 ? -h : h;
    o->top_down = h < 0;
    o->bpp = bpp;
    o->pitch = ((w * bpp + 31) / 32) * 4;
    o->dib = dib;
    o->bits = guest_malloc((uint32_t)(o->pitch * (o->bh ? o->bh : 1)), 1);
    return hb;
}

/* BITMAPINFOHEADER: size, width, height, planes, bit count, compression, image size, ..., clr used. */
uint32_t gdi_bitmap_from_info(uint32_t bmi, uint32_t src_bits, int dib)
{
    int32_t w = (int32_t)MEM32(bmi + 4), h = (int32_t)MEM32(bmi + 8);
    int bpp = MEM16(bmi + 14), i;
    uint32_t comp = MEM32(bmi + 16), used = MEM32(bmi + 32), hsize = MEM32(bmi), hb;
    GdiObj *o;
    if (comp != 0 && comp != 3) {
        port_log("[GDI] bitmap compression %u not supported\n", comp);
        return 0;
    }
    hb = bitmap_new(w, h, bpp, dib);
    o = gdi_obj(hb);
    o->ncolors = bpp <= 8 ? (used ? (int)used : 1 << bpp) : 0;
    if (o->ncolors > 256) o->ncolors = 256;
    for (i = 0; i < o->ncolors; i++) o->colors[i] = MEM32(bmi + hsize + 4u * (uint32_t)i);
    if (src_bits) memcpy(G2H(o->bits), G2H(src_bits), (size_t)o->pitch * (size_t)o->bh);
    return hb;
}

/* Offset of the bits after a packed BITMAPINFO (header, masks, colours). */
uint32_t gdi_packed_bits(uint32_t bmi)
{
    uint32_t hsize = MEM32(bmi), bpp = MEM16(bmi + 14), used = MEM32(bmi + 32), n;
    n = bpp <= 8 ? (used ? used : 1u << bpp) : used;
    return bmi + hsize + (MEM32(bmi + 16) == 3 && hsize == 40 ? 12u : 0u) + 4u * n;
}

W32(CreateDIBSection)
{
    uint32_t hb = gdi_bitmap_from_info(ARG(1), 0, 1);
    GdiObj *o = gdi_obj(hb);
    if (!hb) RET(6, 0);
    if (ARG(3)) MEM32(ARG(3)) = o->bits;
    RET(6, hb);
}

W32(CreateCompatibleBitmap) { RET(3, bitmap_new((int)ARG(1), (int)ARG(2), 32, 0)); }
W32(CreateBitmap)
{
    uint32_t hb = bitmap_new((int)ARG(0), -(int)ARG(1), (int)(ARG(2) * ARG(3)), 0);
    GdiObj *o = gdi_obj(hb);
    if (ARG(4)) {
        /* Rows of the source are WORD-aligned. */
        int sp = ((o->bw * o->bpp + 15) / 16) * 2, y;
        for (y = 0; y < o->bh; y++) memcpy(G2H(o->bits + (uint32_t)(y * o->pitch)), G2H(ARG(4) + (uint32_t)(y * sp)), (size_t)sp);
    }
    RET(5, hb);
}

/* BITMAP {type, width, height, width bytes, planes, bits pixel, bits}; DIBSECTION adds the header. */
W32(GetObjectA)
{
    GdiObj *o = gdi_obj(ARG(0));
    uint32_t n = ARG(1), p = ARG(2);
    if (!o) RET(3, 0);
    switch (o->kind) {
    case GDI_BITMAP:
        if (!p) RET(3, o->dib ? 84u : 24u);
        if (n < 24) RET(3, 0);
        MEM32(p) = 0;
        MEM32(p + 4) = (uint32_t)o->bw;
        MEM32(p + 8) = (uint32_t)o->bh;
        MEM32(p + 12) = (uint32_t)(o->dib ? o->pitch : ((o->bw * o->bpp + 15) / 16) * 2);
        MEM16(p + 16) = 1;
        MEM16(p + 18) = (uint16_t)o->bpp;
        MEM32(p + 20) = o->dib ? o->bits : 0;
        if (o->dib && n >= 84) {
            memset(G2H(p + 24), 0, 60);
            MEM32(p + 24) = 40;
            MEM32(p + 28) = (uint32_t)o->bw;
            MEM32(p + 32) = (uint32_t)(o->top_down ? -o->bh : o->bh);
            MEM16(p + 36) = 1;
            MEM16(p + 38) = (uint16_t)o->bpp;
            MEM32(p + 44) = (uint32_t)(o->pitch * o->bh);
            MEM32(p + 56) = (uint32_t)o->ncolors;
            RET(3, 84);
        }
        RET(3, 24);
    case GDI_BRUSH:                                         /* LOGBRUSH {style, color, hatch} */
        if (!p) RET(3, 12);
        MEM32(p) = (uint32_t)o->style;
        if (n >= 8) MEM32(p + 4) = o->color;
        if (n >= 12) MEM32(p + 8) = 0;
        RET(3, SDL_min(n, 12u));
    case GDI_PEN:                                           /* LOGPEN {style, width POINT, color} */
        if (!p) RET(3, 16);
        if (n >= 16) {
            MEM32(p) = (uint32_t)o->style;
            MEM32(p + 4) = (uint32_t)o->width;
            MEM32(p + 8) = 0;
            MEM32(p + 12) = o->color;
        }
        RET(3, 16);
    case GDI_FONT:                                          /* LOGFONTA: height, the rest zero */
        if (!p) RET(3, 60);
        memset(G2H(p), 0, SDL_min(n, 60u));
        if (n >= 4) MEM32(p) = (uint32_t)-(o->style ? o->style * 96 / 72 : 13);
        if (n >= 60) snprintf((char *)G2H(p + 28), 32, "MS Sans Serif");
        RET(3, SDL_min(n, 60u));
    default:
        port_log("[GDI] GetObjectA on kind %d\n", o->kind);
        RET(3, 0);
    }
}

/* ---- memory DCs ---- */

static uint32_t g_default_bitmap;

W32(CreateCompatibleDC)
{
    uint32_t dc = gdi_dc_new(0);
    if (!g_default_bitmap) {
        g_default_bitmap = bitmap_new(1, 1, 1, 0);
        gdi_obj(g_default_bitmap)->stock = 1;
    }
    ((GdiDC *)handle_get(dc, H_DC))->bitmap = g_default_bitmap;
    RET(1, dc);
}
W32(DeleteDC) { gdi_dc_free(ARG(0)); RET(1, 1); }

W32(SelectObject)
{
    GdiDC *dc = (GdiDC *)handle_get(ARG(0), H_DC);
    GdiObj *o = gdi_obj(ARG(1));
    uint32_t old = 0, *slot = NULL;
    if (!dc || !o) RET(2, 0);
    switch (o->kind) {
    case GDI_BITMAP: slot = &dc->bitmap; break;
    case GDI_BRUSH: slot = &dc->brush; break;
    case GDI_PEN: slot = &dc->pen; break;
    case GDI_FONT: slot = &dc->font; break;
    default: RET(2, 0);
    }
    old = *slot;
    *slot = ARG(1);
    if (!old && o->kind != GDI_BITMAP)                      /* a fresh DC holds stock objects */
        old = stock_object(o->kind == GDI_BRUSH ? 0u : o->kind == GDI_PEN ? 7u : 13u);
    RET(2, old);
}

static GdiObj *dc_bitmap(uint32_t hdc)
{
    GdiDC *dc = (GdiDC *)handle_get(hdc, H_DC);
    GdiObj *o = dc ? gdi_obj(dc->bitmap) : NULL;
    return o && o->kind == GDI_BITMAP ? o : NULL;
}

W32(GetDIBColorTable)
{
    GdiObj *o = dc_bitmap(ARG(0));
    uint32_t i, n = 0;
    if (!o || !o->ncolors) RET(4, 0);
    for (i = ARG(1); i < (uint32_t)o->ncolors && n < ARG(2); i++, n++) MEM32(ARG(3) + 4 * n) = o->colors[i];
    RET(4, n);
}

W32(SetDIBColorTable)
{
    GdiObj *o = dc_bitmap(ARG(0));
    uint32_t i, n = 0;
    if (!o || !o->ncolors) RET(4, 0);
    for (i = ARG(1); i < (uint32_t)o->ncolors && n < ARG(2); i++, n++) o->colors[i] = MEM32(ARG(3) + 4 * n);
    RET(4, n);
}

/* Row y (top = 0) of a bitmap. */
static uint8_t *bm_row(GdiObj *o, int y)
{
    int r = o->top_down ? y : o->bh - 1 - y;
    return (uint8_t *)G2H(o->bits) + (size_t)r * (size_t)o->pitch;
}

/* One pixel as 0x00RRGGBB, or the index for <= 8 bpp when raw. */
static uint32_t bm_get(GdiObj *o, int x, int y, int raw)
{
    uint8_t *row = bm_row(o, y);
    uint32_t v;
    switch (o->bpp) {
    case 1: v = (row[x >> 3] >> (7 - (x & 7))) & 1u; break;
    case 4: v = (row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15u; break;
    case 8: v = row[x]; break;
    case 16: { uint16_t p = (uint16_t)(row[2 * x] | (row[2 * x + 1] << 8));
        return ((p >> 10 & 31u) << 19) | ((p >> 5 & 31u) << 11) | ((p & 31u) << 3); }
    case 24: return (uint32_t)row[3 * x] | ((uint32_t)row[3 * x + 1] << 8) | ((uint32_t)row[3 * x + 2] << 16);
    default: return *(uint32_t *)(row + 4 * x) & 0xFFFFFFu;
    }
    if (raw) return v;
    if (o->bpp == 1 && !o->ncolors) return v ? 0xFFFFFFu : 0;
    return (int)v < o->ncolors ? o->colors[v] & 0xFFFFFFu : 0;
}

static void bm_put(GdiObj *o, int x, int y, uint32_t v)
{
    uint8_t *row = bm_row(o, y);
    switch (o->bpp) {
    case 1: if (v) row[x >> 3] |= (uint8_t)(0x80 >> (x & 7)); else row[x >> 3] &= (uint8_t)~(0x80 >> (x & 7)); break;
    case 4: row[x >> 1] = (uint8_t)((x & 1) ? (row[x >> 1] & 0xF0) | (v & 15) : (row[x >> 1] & 0x0F) | ((v & 15) << 4)); break;
    case 8: row[x] = (uint8_t)v; break;
    case 24: row[3 * x] = (uint8_t)v; row[3 * x + 1] = (uint8_t)(v >> 8); row[3 * x + 2] = (uint8_t)(v >> 16); break;
    case 32: *(uint32_t *)(row + 4 * x) = v; break;
    default: break;
    }
}

/* Nearest palette entry for an RGB, for blits into <= 8 bpp. */
static uint32_t bm_match(GdiObj *o, uint32_t rgb)
{
    int i, best = 0;
    long bd = 0x7FFFFFFF;
    if (o->bpp == 1 && !o->ncolors) return (rgb & 0xFFFFFFu) != 0;
    for (i = 0; i < o->ncolors; i++) {
        long dr = (long)((o->colors[i] >> 16) & 255) - (long)((rgb >> 16) & 255);
        long dg = (long)((o->colors[i] >> 8) & 255) - (long)((rgb >> 8) & 255);
        long db = (long)(o->colors[i] & 255) - (long)(rgb & 255);
        long d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = i; }
    }
    return (uint32_t)best;
}

/* BitBlt / StretchBlt between memory DCs (window DCs: WA draws with OpenGL, ignored). */
static int blit(uint32_t hdst, int dx, int dy, int dw, int dh, uint32_t hsrc, int sx, int sy, int sw, int sh, uint32_t rop)
{
    GdiObj *d = dc_bitmap(hdst), *s = hsrc ? dc_bitmap(hsrc) : NULL;
    GdiDC *ddc = (GdiDC *)handle_get(hdst, H_DC), *sdc = hsrc ? (GdiDC *)handle_get(hsrc, H_DC) : NULL;
    int x, y;
    if (!d) return 1;
    if (rop == 0x00000042u || rop == 0x00FF0062u) {        /* BLACKNESS, WHITENESS */
        for (y = SDL_max(0, dy); y < SDL_min(d->bh, dy + dh); y++)
            for (x = SDL_max(0, dx); x < SDL_min(d->bw, dx + dw); x++)
                bm_put(d, x, y, rop == 0x42u ? bm_match(d, 0) : (d->bpp <= 8 ? bm_match(d, 0xFFFFFF) : 0xFFFFFFu));
        return 1;
    }
    if (!s) { port_log("[GDI] blit rop %08X without a source bitmap\n", rop); return 1; }
    for (y = 0; y < dh; y++) {
        int ty = dy + y, fy = sy + (sh == dh ? y : y * sh / dh);
        if (ty < 0 || ty >= d->bh || fy < 0 || fy >= s->bh) continue;
        for (x = 0; x < dw; x++) {
            int tx = dx + x, fx = sx + (sw == dw ? x : x * sw / dw);
            uint32_t v, old;
            if (tx < 0 || tx >= d->bw || fx < 0 || fx >= s->bw) continue;
            if (d->bpp <= 8 && s->bpp <= 8 && d->bpp == s->bpp && d->ncolors == s->ncolors) v = bm_get(s, fx, fy, 1);
            else if (d->bpp == 1 && !d->ncolors) {
                /* colour -> mono: the source DC's background colour becomes 1 */
                v = (bm_get(s, fx, fy, 0) & 0xFFFFFFu) == (((sdc->bk_color & 0xFF) << 16) | (sdc->bk_color & 0xFF00) | ((sdc->bk_color >> 16) & 0xFF));
            } else if (s->bpp == 1 && !s->ncolors) {
                /* mono -> colour: 1 = destination background colour, 0 = text colour */
                uint32_t c = bm_get(s, fx, fy, 1) ? ddc->bk_color : ddc->text_color;
                c = ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);   /* COLORREF -> RGB */
                v = d->bpp <= 8 ? bm_match(d, c) : c;
            } else {
                v = bm_get(s, fx, fy, 0);
                if (d->bpp <= 8) v = bm_match(d, v);
            }
            switch (rop) {
            case 0x00CC0020u: break;                                    /* SRCCOPY */
            case 0x008800C6u: old = bm_get(d, tx, ty, 1); v &= old; break;   /* SRCAND */
            case 0x00EE0086u: old = bm_get(d, tx, ty, 1); v |= old; break;   /* SRCPAINT */
            case 0x00660046u: old = bm_get(d, tx, ty, 1); v ^= old; break;   /* SRCINVERT */
            case 0x00330008u: v = ~v; break;                            /* NOTSRCCOPY */
            default:
                port_log("[GDI] blit rop %08X treated as SRCCOPY\n", rop);
                break;
            }
            bm_put(d, tx, ty, v);
        }
    }
    return 1;
}

W32(BitBlt)
{
    RET(9, blit(ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), ARG(5), (int)ARG(6), (int)ARG(7),
                (int)ARG(3), (int)ARG(4), ARG(8)));
}
W32(StretchBlt)
{
    RET(11, blit(ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), ARG(5), (int)ARG(6), (int)ARG(7),
                 (int)ARG(8), (int)ARG(9), ARG(10)));
}

/* ---- DC state ---- */

#define DCARG(n) GdiDC *dc = (GdiDC *)handle_get(ARG(0), H_DC); if (!dc) RET(n, 0xFFFFFFFFu)
W32(SetBkColor) { uint32_t o; DCARG(2); o = dc->bk_color; dc->bk_color = ARG(1); RET(2, o); }
W32(GetBkColor) { DCARG(1); RET(1, dc->bk_color); }
W32(SetTextColor) { uint32_t o; DCARG(2); o = dc->text_color; dc->text_color = ARG(1); RET(2, o); }
W32(GetTextColor) { DCARG(1); RET(1, dc->text_color); }
W32(SetBkMode) { uint32_t o; DCARG(2); o = (uint32_t)dc->bk_mode; dc->bk_mode = (int)ARG(1); RET(2, o); }
W32(GetBkMode) { DCARG(1); RET(1, (uint32_t)dc->bk_mode); }
W32(SetStretchBltMode) { RET(2, 1); }
W32(SetROP2) { RET(2, 13); }
W32(SetTextAlign) { RET(2, 0); }

/* ---- icons and cursors from bitmaps: ICONINFO {fIcon, xHotspot, yHotspot, hbmMask, hbmColor} ---- */

W32(CreateIconIndirect)
{
    uint32_t ii = ARG(0), h = gdi_obj_new(MEM32(ii) ? GDI_ICON : GDI_CURSOR, 0, 0, 0);
    GdiObj *o = gdi_obj(h);
    o->hot_x = (int)MEM32(ii + 4);
    o->hot_y = (int)MEM32(ii + 8);
    o->mask_bm = MEM32(ii + 12);
    o->color_bm = MEM32(ii + 16);
    RET(1, h);
}

W32(GetIconInfo)
{
    GdiObj *o = gdi_obj(ARG(0));
    uint32_t ii = ARG(1);
    if (!o) RET(2, 0);
    MEM32(ii) = o->kind == GDI_ICON;
    MEM32(ii + 4) = (uint32_t)o->hot_x;
    MEM32(ii + 8) = (uint32_t)o->hot_y;
    MEM32(ii + 12) = o->mask_bm;
    MEM32(ii + 16) = o->color_bm;
    RET(2, 1);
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

/* TEXTMETRICA of the one font we have: the system dialog font's cell (8x16). No
   text is drawn through GDI; WA only measures with it. */
W32(GetTextMetricsA)
{
    uint8_t *tm = (uint8_t *)ARGP(1);
    int32_t v[11] = { 16, 13, 3, 3, 0, 7, 14, 400, 0, 96, 96 };
    memset(tm, 0, 56);
    memcpy(tm, v, sizeof(v));
    tm[44] = 0x20; tm[45] = 0xFF; tm[46] = 0x1F; tm[47] = 0x20;   /* first, last, default, break */
    tm[51] = 0x22;                                                  /* VARIABLE_PITCH | FF_SWISS */
    tm[52] = 0;                                                     /* ANSI_CHARSET */
    RET(2, 1);
}

const W32Export w32_gdi32_exports[] = {
    X(GetTextMetricsA, 2),
    X(GetDeviceCaps, 2), X(GetStockObject, 1), X(CreateSolidBrush, 1), X(CreatePen, 3),
    X(DeleteObject, 1), X(CreateDIBSection, 6), X(CreateCompatibleBitmap, 3), X(CreateBitmap, 5),
    X(GetObjectA, 3), X(CreateCompatibleDC, 1), X(DeleteDC, 1), X(SelectObject, 2),
    X(GetDIBColorTable, 4), X(SetDIBColorTable, 4), X(BitBlt, 9), X(StretchBlt, 11),
    X(SetBkColor, 2), X(GetBkColor, 1), X(SetTextColor, 2), X(GetTextColor, 1), X(SetBkMode, 2),
    X(GetBkMode, 1), X(SetStretchBltMode, 2), X(SetROP2, 2), X(SetTextAlign, 2),
    XEND
};

/* USER32 exports that live on GDI bitmaps. */
const W32Export w32_user32_exports_gdi[] = {
    X(CreateIconIndirect, 1), X(GetIconInfo, 2),
    XEND
};
