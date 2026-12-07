/* GDI objects shared by gdi32.c and user32.c. */
#ifndef WA_GDI_H
#define WA_GDI_H

#include <stdint.h>

typedef struct {
    uint32_t hwnd;          /* 0: the screen */
    uint32_t bitmap, brush, pen, font, palette;
    uint32_t text_color, bk_color;
    int bk_mode;
    int cur_x, cur_y;       /* MoveToEx / LineTo */
    void *saved;            /* SaveDC stack: GdiDC copies */
    int nsaved;
} GdiDC;

/* Pens, brushes, fonts, bitmaps, palettes: one H_GDI handle type. */
enum { GDI_BRUSH = 1, GDI_PEN, GDI_FONT, GDI_BITMAP, GDI_PALETTE, GDI_CURSOR, GDI_ICON };
typedef struct {
    int kind;
    int stock;              /* stock objects are never freed */
    uint32_t color;         /* brushes and pens: COLORREF */
    int style, width;       /* pens: style, width; brushes: style */
    /* bitmaps: a DIB in guest memory (DDBs too; they just do not show their bits) */
    int bw, bh, bpp, pitch, top_down, dib;
    uint32_t bits;
    uint32_t colors[256];   /* RGBQUAD */
    int ncolors;
    /* icons and cursors made by CreateIconIndirect */
    uint32_t mask_bm, color_bm;
    int hot_x, hot_y;
} GdiObj;

uint32_t gdi_obj_new(int kind, uint32_t color, int style, int width);
/* A bitmap from a BITMAPINFO in guest memory; bits copied from src_bits when not 0. */
uint32_t gdi_bitmap_from_info(uint32_t bmi, uint32_t src_bits, int dib);
GdiObj *gdi_obj(uint32_t h);
uint32_t gdi_sys_color(uint32_t index);

uint32_t gdi_dc_new(uint32_t hwnd);
void gdi_dc_free(uint32_t hdc);

#endif
