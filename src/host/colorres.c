/* Colour reduction to an 8-bit palette (see colorres.h). */
#include <stdlib.h>
#include <string.h>
#include "colorres.h"

static int nearest(const uint32_t *pal, const uint8_t *usable, int r, int g, int b)
{
    int i, best = 0;
    long bd = 0x7FFFFFFF;
    for (i = 0; i < 256; i++) {
        long dr, dg, db, d;
        if (!usable[i]) continue;
        dr = (long)(pal[i] >> 16 & 255) - r;
        dg = (long)(pal[i] >> 8 & 255) - g;
        db = (long)(pal[i] & 255) - b;
        d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static int lvl(uint32_t v5) { return (int)(v5 * 255 / 31); }

/* Free entries: again and again the 5-bit colour with the largest count * distance^2 to
   the palette so far (each colour's distance kept and lowered as entries are added). */
static int fill_free(const uint32_t *rgb, size_t n, uint32_t *pal, uint8_t *usable, const uint8_t *is_free)
{
    uint32_t *hist = (uint32_t *)calloc(32768, 4), *keys = (uint32_t *)malloc(32768 * 4), nk = 0, k, j;
    long *dist = (long *)malloc(32768 * sizeof(long));
    size_t p;
    int i, any = 0;
    if (!hist || !keys || !dist) { free(hist); free(keys); free(dist); return 0; }
    for (i = 0; i < 256; i++) any |= usable[i];
    for (p = 0; p < n; p++)
        hist[(rgb[p] >> 19 & 31) << 10 | (rgb[p] >> 11 & 31) << 5 | (rgb[p] >> 3 & 31)]++;
    for (k = 0; k < 32768; k++) {
        int r = lvl(k >> 10), g = lvl(k >> 5 & 31), b = lvl(k & 31), m;
        long dr, dg, db;
        if (!hist[k]) continue;
        m = nearest(pal, usable, r, g, b);
        dr = (long)(pal[m] >> 16 & 255) - r;
        dg = (long)(pal[m] >> 8 & 255) - g;
        db = (long)(pal[m] & 255) - b;
        keys[nk] = k;
        dist[nk++] = any ? dr * dr + dg * dg + db * db : 0x7FFFFFFF;
    }
    for (i = 0; i < 256; i++) {
        uint32_t best = 0;
        double bscore = -1;
        int r, g, b;
        if (!is_free[i]) continue;
        for (j = 0; j < nk; j++) {
            double score = (double)hist[keys[j]] * (double)dist[j];
            if (score > bscore) { bscore = score; best = keys[j]; }
        }
        r = lvl(best >> 10); g = lvl(best >> 5 & 31); b = lvl(best & 31);
        pal[i] = (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
        usable[i] = 1;
        for (j = 0; j < nk; j++) {
            long dr = lvl(keys[j] >> 10) - r, dg = lvl(keys[j] >> 5 & 31) - g, db = lvl(keys[j] & 31) - b;
            long dd = dr * dr + dg * dg + db * db;
            if (dd < dist[j]) dist[j] = dd;
        }
    }
    free(hist); free(keys); free(dist);
    return 1;
}

int colorres_8(const uint32_t *rgb, int w, int h, uint32_t pal[256], const uint8_t is_free[256],
               int dither, uint8_t *out)
{
    uint8_t usable[256];
    int *err = NULL, x, y, i, nfree = 0;
    for (i = 0; i < 256; i++) { usable[i] = !is_free[i]; nfree += is_free[i] != 0; }
    if (nfree && !fill_free(rgb, (size_t)w * h, pal, usable, is_free)) return 0;
    if (!nfree) usable[0] = 1;
    if (dither && !(err = (int *)calloc((size_t)(w + 2) * 2 * 3, sizeof(int)))) return 0;
    for (y = 0; y < h; y++) {
        int *cur = err ? err + (y & 1) * (w + 2) * 3 : NULL;
        int *nxt = err ? err + ((y + 1) & 1) * (w + 2) * 3 : NULL;
        if (nxt) memset(nxt, 0, (size_t)(w + 2) * 3 * sizeof(int));
        for (x = 0; x < w; x++) {
            uint32_t c = rgb[(size_t)y * w + x];
            int v[3] = { (int)(c >> 16 & 255), (int)(c >> 8 & 255), (int)(c & 255) }, m, k;
            if (cur)
                for (k = 0; k < 3; k++) {
                    v[k] += cur[(x + 1) * 3 + k] / 16;
                    v[k] = v[k] < 0 ? 0 : v[k] > 255 ? 255 : v[k];
                }
            m = nearest(pal, usable, v[0], v[1], v[2]);
            out[(size_t)y * w + x] = (uint8_t)m;
            if (!cur) continue;
            for (k = 0; k < 3; k++) {
                int e = v[k] - (int)(pal[m] >> (16 - 8 * k) & 255);
                cur[(x + 2) * 3 + k] += e * 7;
                nxt[x * 3 + k] += e * 3;
                nxt[(x + 1) * 3 + k] += e * 5;
                nxt[(x + 2) * 3 + k] += e;
            }
        }
    }
    free(err);
    return 1;
}
