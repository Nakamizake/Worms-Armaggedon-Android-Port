/* Colour reduction to an 8-bit palette, as LEADTOOLS 10's L_ColorResBitmap does it for
   WA (src/w32/lead.c). Display only: it need not match LEADTOOLS pixel for pixel. */
#ifndef WA_COLORRES_H
#define WA_COLORRES_H

#include <stdint.h>

/* rgb: w*h pixels 0x00RRGGBB, rows top-down. pal: 256 entries 0x00RRGGBB; entries with
   is_free[i] set are chosen here from the image's colours (5 bits a channel, scaled by
   255/31) and written to pal. out: w*h palette indexes. dither: Floyd-Steinberg.
   Returns 0 when out of memory. */
int colorres_8(const uint32_t *rgb, int w, int h, uint32_t pal[256], const uint8_t is_free[256],
               int dither, uint8_t *out);

#endif
