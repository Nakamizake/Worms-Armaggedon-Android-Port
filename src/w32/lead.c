/*
 * LEADTOOLS 10 (LTKRN10N / LTFIL10N): the part WA uses for network map
 * thumbnails. The host saves the map as a 1920x696 1-bit LEAD file
 * (format 0x1A, "LTRI" + LMB stream, src/host/lmb.c) behind its own 0x2C-byte
 * header in data\current.thm; joiners load it and take it back as a DIB.
 *
 * A BITMAPHANDLE stays opaque to the game (it only passes it back to us): we
 * keep a tag and the index of our own bitmap in its first two words.
 * L_ColorResBitmap reduces a colour map's preview (24 bits) to 8 bits for the lobby.
 * Image import (L_FileInfo / L_LoadFile, resampling) is not here yet: those calls stop
 * with "not implemented".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "w32.h"
#include "lmb.h"
#include "colorres.h"

SDL_IOStream *w32_file_io(uint32_t h, const char **host);

#define L_OK          1
#define L_ERR_NOMEM  (-1)
#define L_ERR_FORMAT (-9)
#define L_ERR_FILE   (-7)
#define L_ERR_BPP    (-27)
#define TAG 0x4844414Cu          /* "LADH" */
#define LMB_FORMAT 0x1A
#define BMP_MAX 16

typedef struct {
    int used, w, h, bpp, stride;    /* 1, 8 or 24 bits per pixel, rows top-down */
    uint32_t pal[256];              /* RGBQUAD, for 1 and 8 bpp */
    uint8_t *bits;
} Bmp;

static Bmp g_bmp[BMP_MAX];

static Bmp *bmp_get(uint32_t handle)
{
    uint32_t i;
    if (!handle || MEM32(handle) != TAG) return NULL;
    i = MEM32(handle + 4) - 1;
    return i < BMP_MAX && g_bmp[i].used ? &g_bmp[i] : NULL;
}

static void bmp_drop(uint32_t handle)
{
    Bmp *b = bmp_get(handle);
    if (b) { free(b->bits); memset(b, 0, sizeof(*b)); }
    if (handle) MEM32(handle) = MEM32(handle + 4) = 0;
}

static Bmp *bmp_new(uint32_t handle, int w, int h, int bpp)
{
    int i;
    bmp_drop(handle);
    for (i = 0; i < BMP_MAX; i++) if (!g_bmp[i].used) break;
    if (i == BMP_MAX) { port_log("[LEAD] too many bitmaps\n"); return NULL; }
    g_bmp[i].stride = (w * bpp + 31) / 32 * 4;
    g_bmp[i].bpp = bpp;
    g_bmp[i].bits = calloc((size_t)g_bmp[i].stride, (size_t)h);
    if (!g_bmp[i].bits) return NULL;
    g_bmp[i].used = 1;
    g_bmp[i].w = w;
    g_bmp[i].h = h;
    MEM32(handle) = TAG;
    MEM32(handle + 4) = (uint32_t)i + 1;
    return &g_bmp[i];
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* L_LoadFileOffset(fd, offset, bytes, pBitmap, bpp, order, flags, callback, user) */
W32(L_LoadFileOffset)
{
    SDL_IOStream *io = w32_file_io(ARG(0), NULL);
    uint32_t n = ARG(2), flags;
    uint8_t *d;
    Bmp *b;
    int w, h, y, ok;
    if (!io || n < 28 || SDL_SeekIO(io, ARG(1), SDL_IO_SEEK_SET) < 0) RET(9, L_ERR_FILE);
    if (!(d = malloc(n))) RET(9, L_ERR_NOMEM);
    if (SDL_ReadIO(io, d, n) != n) { free(d); RET(9, L_ERR_FILE); }
    flags = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
    w = rd16(d + 10);
    h = rd16(d + 12);
    if (memcmp(d, "LTRI", 4) || rd16(d + 8) != 1 || !w || !h) {
        port_log("[LEAD] only LEAD 1-bit files are supported (%.4s, %d bpp)\n", d, rd16(d + 8));
        free(d);
        RET(9, L_ERR_FORMAT);
    }
    if (!(b = bmp_new(ARG(3), w, h, 1))) { free(d); RET(9, L_ERR_NOMEM); }
    b->pal[0] = (uint32_t)d[20] << 16 | d[21] << 8 | d[22];      /* stored as R, G, B */
    b->pal[1] = (uint32_t)d[24] << 16 | d[25] << 8 | d[26];
    ok = lmb_decode(d + 28, n - 28, w, h, b->bits, b->stride);
    free(d);
    if (!ok) { bmp_drop(ARG(3)); RET(9, L_ERR_FORMAT); }
    if (flags & 0x40) {                     /* rows were stored bottom-up */
        uint8_t *tmp = malloc(b->stride);
        for (y = 0; tmp && y < h / 2; y++) {
            uint8_t *a = b->bits + (size_t)y * b->stride, *z = b->bits + (size_t)(h - 1 - y) * b->stride;
            memcpy(tmp, a, b->stride); memcpy(a, z, b->stride); memcpy(z, tmp, b->stride);
        }
        free(tmp);
    }
    RET(9, L_OK);
}

/* L_SaveFileOffset(fd, offset, pSizeWritten, pBitmap, format, bpp, quality, flags, callback, user):
   as LEADTOOLS 10 writes a bitmap made from a DIB (rows bottom-up, flag 0x40). */
W32(L_SaveFileOffset)
{
    SDL_IOStream *io = w32_file_io(ARG(0), NULL);
    Bmp *b = bmp_get(ARG(3));
    uint8_t hdr[28] = { 'L', 'T', 'R', 'I', 0x41 }, *flip, *body;
    size_t size;
    int y, i;
    if (ARG(4) != LMB_FORMAT || (ARG(5) != 1 && ARG(5) != 0)) {
        port_log("[LEAD] save format %u / %u bpp is not supported\n", ARG(4), ARG(5));
        RET(10, L_ERR_FORMAT);
    }
    if (!b || b->bpp != 1) RET(10, L_ERR_FORMAT);
    if (!io || SDL_SeekIO(io, ARG(1), SDL_IO_SEEK_SET) < 0) RET(10, L_ERR_FILE);
    if (!(flip = malloc((size_t)b->stride * b->h))) RET(10, L_ERR_NOMEM);
    for (y = 0; y < b->h; y++)
        memcpy(flip + (size_t)y * b->stride, b->bits + (size_t)(b->h - 1 - y) * b->stride, b->stride);
    body = lmb_encode(flip, b->w, b->h, b->stride, &size);
    free(flip);
    if (!body) RET(10, L_ERR_NOMEM);
    wr16(hdr + 8, 1);
    wr16(hdr + 10, b->w);
    wr16(hdr + 12, b->h);
    /* +14/+16: resolution, left 0 (joiners only check that both agree) */
    wr16(hdr + 18, 2);
    for (i = 0; i < 2; i++) {
        hdr[20 + 4 * i] = (uint8_t)(b->pal[i] >> 16);
        hdr[21 + 4 * i] = (uint8_t)(b->pal[i] >> 8);
        hdr[22 + 4 * i] = (uint8_t)b->pal[i];
    }
    if (SDL_WriteIO(io, hdr, 28) != 28 || SDL_WriteIO(io, body, size) != size) {
        free(body);
        RET(10, L_ERR_FILE);
    }
    free(body);
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)(28 + size);
    RET(10, L_OK);
}

/* L_ConvertFromDIB(pBitmap, BITMAPINFO *, bits): 1, 8 or 24 bits per pixel, uncompressed. */
W32(L_ConvertFromDIB)
{
    uint32_t bi = ARG(1), size = MEM32(bi), ncol;
    int32_t w = (int32_t)MEM32(bi + 4), h = (int32_t)MEM32(bi + 8);
    int bpp = MEM16(bi + 14), y, i, top_down = h < 0;
    const uint8_t *src;
    Bmp *b;
    if ((bpp != 1 && bpp != 8 && bpp != 24) || MEM32(bi + 16) != 0) {
        port_log("[LEAD] L_ConvertFromDIB: %d bpp / compression %u is not supported\n", bpp, MEM32(bi + 16));
        RET(3, L_ERR_BPP);
    }
    if (h < 0) h = -h;
    if (w <= 0 || !h || !(b = bmp_new(ARG(0), w, h, bpp))) RET(3, L_ERR_NOMEM);
    ncol = bpp > 8 ? 0 : MEM32(bi + 32) ? SDL_min(MEM32(bi + 32), 1u << bpp) : 1u << bpp;
    for (i = 0; i < (int)ncol; i++) b->pal[i] = MEM32(bi + size + 4 * i) & 0xFFFFFF;
    src = ARG(2) ? (const uint8_t *)G2H(ARG(2)) : (const uint8_t *)G2H(bi + size + 4 * ncol);
    for (y = 0; y < h; y++)
        memcpy(b->bits + (size_t)y * b->stride, src + (size_t)(top_down ? y : h - 1 - y) * b->stride, b->stride);
    RET(3, L_OK);
}

/* L_ConvertToDIB(pBitmap): a packed bottom-up DIB in GlobalAlloc memory. */
W32(L_ConvertToDIB)
{
    Bmp *b = bmp_get(ARG(0));
    uint32_t img, va, ncol, i;
    uint8_t *p;
    int y;
    if (!b) RET(1, 0);
    ncol = b->bpp <= 8 ? 1u << b->bpp : 0;
    img = (uint32_t)b->stride * (uint32_t)b->h;
    if (!(va = guest_malloc(40 + 4 * ncol + img, 1))) RET(1, 0);
    p = (uint8_t *)G2H(va) + 40 + 4 * ncol;
    MEM32(va) = 40;
    MEM32(va + 4) = (uint32_t)b->w;
    MEM32(va + 8) = (uint32_t)b->h;
    MEM16(va + 12) = 1;
    MEM16(va + 14) = (uint16_t)b->bpp;
    MEM32(va + 20) = img;
    MEM32(va + 32) = ncol;
    for (i = 0; i < ncol; i++) MEM32(va + 40 + 4 * i) = b->pal[i];
    for (y = 0; y < b->h; y++)
        memcpy(p + (size_t)y * b->stride, b->bits + (size_t)(b->h - 1 - y) * b->stride, b->stride);
    RET(1, va);
}

static uint32_t bmp_rgb(const Bmp *b, int x, int y)
{
    const uint8_t *row = b->bits + (size_t)y * b->stride;
    switch (b->bpp) {
    case 1: return b->pal[row[x >> 3] >> (7 - (x & 7)) & 1];
    case 8: return b->pal[row[x]];
    default: return (uint32_t)row[3 * x + 2] << 16 | (uint32_t)row[3 * x + 1] << 8 | row[3 * x];
    }
}

/* L_ColorResBitmap(src, dst, bpp, flags, RGBQUAD *palette, colours, callback, user), as WA
 * uses it for a colour map's preview in a network lobby: to 8 bits, into the caller's
 * palette. Entries whose rgbReserved is 2 are free: like LEADTOOLS, we fill them with
 * colours of the image and write them back to the caller's palette (rgbReserved 0).
 * Flag 0x10000 = Floyd-Steinberg dithering. Display only (src/host/colorres.c). */
W32(L_ColorResBitmap)
{
    Bmp *s = bmp_get(ARG(0)), *d;
    uint32_t upal = ARG(4), ncol = ARG(5) ? SDL_min(ARG(5), 256u) : 256u, *rgb;
    uint8_t is_free[256] = { 0 }, *out;
    int x, y, i, ok;
    if (!s || ARG(2) != 8) {
        port_log("[LEAD] L_ColorResBitmap to %u bpp is not supported\n", ARG(2));
        RET(8, L_ERR_BPP);
    }
    rgb = (uint32_t *)malloc((size_t)s->w * s->h * 4);
    out = (uint8_t *)malloc((size_t)s->w * s->h);
    if (!rgb || !out) { free(rgb); free(out); RET(8, L_ERR_NOMEM); }
    for (y = 0; y < s->h; y++)
        for (x = 0; x < s->w; x++) rgb[(size_t)y * s->w + x] = bmp_rgb(s, x, y);
    if (!(d = bmp_new(ARG(1), s->w, s->h, 8))) { free(rgb); free(out); RET(8, L_ERR_NOMEM); }
    for (i = 0; i < 256; i++) {
        if (i >= (int)ncol) continue;
        if (upal && MEM8(upal + 4 * i + 3) != 2) d->pal[i] = MEM32(upal + 4 * i) & 0xFFFFFF;
        else is_free[i] = 1;
    }
    ok = colorres_8(rgb, s->w, s->h, d->pal, is_free, (ARG(3) & 0x10000u) != 0, out);
    for (y = 0; ok && y < d->h; y++) memcpy(d->bits + (size_t)y * d->stride, out + (size_t)y * d->w, d->w);
    for (i = 0; ok && upal && i < 256; i++) if (is_free[i]) MEM32(upal + 4 * i) = d->pal[i];
    free(rgb);
    free(out);
    RET(8, ok ? L_OK : L_ERR_NOMEM);
}

W32(L_FreeBitmap) { bmp_drop(ARG(0)); RET(1, L_OK); }

const W32Export w32_ltfil10n_exports[] = {
    XO(L_SaveFileOffset, 112, 10), XO(L_LoadFileOffset, 113, 9),
    XEND
};
const W32Export w32_ltkrn10n_exports[] = {
    XO(L_ColorResBitmap, 108, 8), XO(L_ConvertFromDIB, 110, 3), XO(L_ConvertToDIB, 111, 1), XO(L_FreeBitmap, 125, 1),
    XEND
};
