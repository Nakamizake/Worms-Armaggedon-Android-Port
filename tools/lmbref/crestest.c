/*
 * The port's colour reduction (src/host/colorres.c) with lmbref's "cres" command line,
 * to compare against the real L_ColorResBitmap:
 *   crestest cres <w> <h> <in.bgr> <pal.bin> <flags hex> <out.raw8>
 * Writes <out.raw8>.upal, the palette afterwards (RGBQUAD, free entries filled).
 * Build: clang -O2 tools/lmbref/crestest.c src/host/colorres.c -Isrc/host -o local/bin/crestest.exe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "colorres.h"

int main(int argc, char **argv)
{
    int w, h, stride, x, y, i;
    unsigned flags;
    unsigned char *raw, q[1024], is_free[256];
    uint32_t *rgb, pal[256];
    uint8_t *out;
    char pn[1024];
    FILE *f;
    if (argc != 8 || strcmp(argv[1], "cres")) {
        fprintf(stderr, "usage: crestest cres <w> <h> <in.bgr> <pal.bin> <flags hex> <out.raw8>\n");
        return 1;
    }
    w = atoi(argv[2]); h = atoi(argv[3]); stride = (w * 3 + 3) & ~3;
    flags = (unsigned)strtoul(argv[6], NULL, 16);
    raw = malloc((size_t)stride * h); rgb = malloc((size_t)w * h * 4); out = malloc((size_t)w * h);
    f = fopen(argv[4], "rb");
    if (!f || fread(raw, stride, h, f) != (size_t)h) { fprintf(stderr, "short input\n"); return 1; }
    fclose(f);
    f = fopen(argv[5], "rb");
    if (!f || fread(q, 4, 256, f) != 256) { fprintf(stderr, "short palette\n"); return 1; }
    fclose(f);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned char *p = raw + (size_t)y * stride + 3 * x;
            rgb[(size_t)y * w + x] = (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        }
    for (i = 0; i < 256; i++) {
        pal[i] = (uint32_t)q[4 * i + 2] << 16 | (uint32_t)q[4 * i + 1] << 8 | q[4 * i];
        is_free[i] = (flags & 2) && q[4 * i + 3] == 2;
    }
    if (!colorres_8(rgb, w, h, pal, is_free, (flags & 0x10000) != 0, out)) { fprintf(stderr, "no memory\n"); return 1; }
    f = fopen(argv[7], "wb");
    fwrite(out, 1, (size_t)w * h, f);
    fclose(f);
    snprintf(pn, sizeof(pn), "%s.upal", argv[7]);
    f = fopen(pn, "wb");
    for (i = 0; i < 256; i++) {
        unsigned char e[4] = { (unsigned char)pal[i], (unsigned char)(pal[i] >> 8), (unsigned char)(pal[i] >> 16), 0 };
        fwrite(e, 4, 1, f);
    }
    fclose(f);
    return 0;
}
