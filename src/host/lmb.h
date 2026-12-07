/*
 * LEAD 1-bit (LMB) codec: the compressed stream after the 28-byte "LTRI" file
 * header. Bitmaps are 1 bit per pixel, rows top-down, most significant bit
 * first; a set bit is colour 1 (palette entry 1).
 */
#ifndef WA_LMB_H
#define WA_LMB_H

#include <stddef.h>
#include <stdint.h>

/* Decode w x h pixels into bits (stride bytes a row). 1 on success. */
int lmb_decode(const uint8_t *data, size_t n, int w, int h, uint8_t *bits, int stride);
/* Encode; returns a malloc'd stream and its size, NULL on failure. */
uint8_t *lmb_encode(const uint8_t *bits, int w, int h, int stride, size_t *size);

#endif
