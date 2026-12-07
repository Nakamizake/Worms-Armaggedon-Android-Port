/*
 * The portable LMB codec (src/host/lmb.c) on files, to compare with lmbref:
 *   lmbtest enc <w> <h> <in.raw> <out.lmb>   (writes the 28-byte header too)
 *   lmbtest dec <in.lmb> <out.raw>
 * Same .raw layout as lmbref: top-down rows, DIB stride.
 * Build: clang -O2 tools/lmbref/lmbtest.c src/host/lmb.c -Isrc/host -o local/bin/lmbtest.exe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lmb.h"

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p;
    long len;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = malloc(len ? len : 1);
    *n = fread(p, 1, len, f);
    fclose(f);
    return p;
}

static void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

int main(int argc, char **argv)
{
    size_t n;
    if (argc == 6 && !strcmp(argv[1], "enc")) {
        int w = atoi(argv[2]), h = atoi(argv[3]), stride = (w + 31) / 32 * 4;
        uint8_t *raw = slurp(argv[4], &n), hdr[28] = { 'L', 'T', 'R', 'I', 0x41 }, *body;
        size_t size;
        FILE *f;
        if (!raw || n < (size_t)stride * h) { fprintf(stderr, "short input\n"); return 1; }
        body = lmb_encode(raw, w, h, stride, &size);
        if (!body) { fprintf(stderr, "encode failed\n"); return 1; }
        put16(hdr + 8, 1); put16(hdr + 10, w); put16(hdr + 12, h); put16(hdr + 18, 2);
        hdr[24] = hdr[25] = hdr[26] = 0xFF;
        f = fopen(argv[5], "wb");
        fwrite(hdr, 1, 28, f);
        fwrite(body, 1, size, f);
        fclose(f);
        printf("%zu\n", size + 28);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "dec")) {
        uint8_t *d = slurp(argv[2], &n), *bits;
        int w, h, stride;
        FILE *f;
        if (!d || n < 28 || memcmp(d, "LTRI", 4)) { fprintf(stderr, "not LTRI\n"); return 1; }
        w = d[10] | d[11] << 8;
        h = d[12] | d[13] << 8;
        stride = (w + 31) / 32 * 4;
        bits = malloc((size_t)stride * h);
        if (!lmb_decode(d + 28, n - 28, w, h, bits, stride)) { fprintf(stderr, "decode failed\n"); return 1; }
        f = fopen(argv[3], "wb");
        fwrite(bits, (size_t)stride, h, f);
        fclose(f);
        printf("%d %d\n", w, h);
        return 0;
    }
    fprintf(stderr, "usage: lmbtest enc <w> <h> <in.raw> <out.lmb> | dec <in.lmb> <out.raw>\n");
    return 1;
}
