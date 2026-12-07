/* GDI objects shared by gdi32.c and user32.c. */
#ifndef WA_GDI_H
#define WA_GDI_H

#include <stdint.h>

typedef struct {
    uint32_t hwnd;          /* 0: the screen */
    uint32_t bitmap, brush, pen, font, palette;
    uint32_t text_color, bk_color;
    int bk_mode;
} GdiDC;

/* Pens, brushes, fonts, bitmaps, palettes: one H_GDI handle type. */
enum { GDI_BRUSH = 1, GDI_PEN, GDI_FONT, GDI_BITMAP, GDI_PALETTE, GDI_CURSOR, GDI_ICON };
typedef struct {
    int kind;
    int stock;              /* stock objects are never freed */
    uint32_t color;         /* brushes and pens: COLORREF */
    int style, width;       /* pens: style, width; brushes: style */
} GdiObj;

uint32_t gdi_obj_new(int kind, uint32_t color, int style, int width);
GdiObj *gdi_obj(uint32_t h);
uint32_t gdi_sys_color(uint32_t index);

uint32_t gdi_dc_new(uint32_t hwnd);
void gdi_dc_free(uint32_t hdc);

#endif
