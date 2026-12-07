/*
 * LEAD 1-bit ("LMB", LEADTOOLS 10 lflmb10N.dll) codec, rewritten from the
 * filter's machine code so the port can read and write the map thumbnails WA
 * exchanges in network games.
 *
 * The format is CCITT G4 (two-dimensional fax coding, as libtiff's
 * Fax3Encode2DRow) whose codes are replaced by symbols of an adaptive
 * arithmetic coder (Witten, Neal and Cleary, CACM 1987) with 17-bit
 * registers:
 *  - the mode (0 horizontal, 1..7 vertical with a1 = b1 + 4 - s, 8 pass) uses
 *    one of 81 nine-symbol models, chosen by the two previous modes;
 *  - horizontal runs use a 104-symbol model per colour: symbols 0..63 end a
 *    run, symbol k >= 64 adds (k - 63) * 64.
 * The encoder ends with the usual two-bit flush followed by 22 zero bits, cut
 * to whole bytes. Encoder and decoder follow the DLL step by step: the
 * encoder's output must match the DLL's byte for byte (tools/lmbref checks).
 */
#include <stdlib.h>
#include <string.h>
#include "lmb.h"

#define HALF   0x10000u
#define QUART  0x8000u
#define THREEQ 0x18000u
#define TOP    0x20000u
#define MAXFREQ 0x7FFFu
#define BORDER 30000

typedef struct {
    int n;
    int *c2i;            /* symbol -> index (n) */
    int *i2c;            /* index -> symbol (n + 1) */
    uint32_t *freq;      /* n + 1 */
    uint32_t *cum;       /* n + 1 */
} Model;

typedef struct {
    Model mode[81], white, black;
    int p1, p2;                         /* the two previous modes */
    uint32_t low, high, value;
    int follow;
    /* bit input */
    const uint8_t *in;
    size_t in_n, in_pos;
    uint8_t in_byte, in_mask;
    /* bit output */
    uint8_t *out;
    size_t out_n, out_cap;
    uint8_t out_byte, out_mask;
    int oom;
} Coder;

static int model_init(Model *m, int n)
{
    int i;
    m->n = n;
    m->c2i = malloc(sizeof(int) * n);
    m->i2c = malloc(sizeof(int) * (n + 1));
    m->freq = malloc(sizeof(uint32_t) * (n + 1));
    m->cum = malloc(sizeof(uint32_t) * (n + 1));
    if (!m->c2i || !m->i2c || !m->freq || !m->cum) return 0;
    m->cum[n] = 0;
    for (i = n; i >= 1; i--) {
        m->c2i[i - 1] = i;
        m->i2c[i] = i - 1;
        m->freq[i] = 1;
        m->cum[i - 1] = m->cum[i] + 1;
    }
    m->freq[0] = 0;
    m->i2c[0] = 0;
    return 1;
}

static void model_free(Model *m)
{
    free(m->c2i); free(m->i2c); free(m->freq); free(m->cum);
}

static void model_update(Model *m, int idx)
{
    int i;
    if (m->cum[0] >= MAXFREQ) {
        uint32_t c = 0;
        for (i = m->n; i > 0; i--) {
            m->cum[i] = c;
            m->freq[i] = (m->freq[i] + 1) >> 1;
            c += m->freq[i];
        }
        m->cum[0] = c;
    }
    for (i = idx; m->freq[i] == m->freq[i - 1]; i--) ;
    if (i < idx) {
        int ci = m->i2c[i], cs = m->i2c[idx];
        m->i2c[i] = cs;
        m->i2c[idx] = ci;
        m->c2i[ci] = idx;
        m->c2i[cs] = i;
    }
    m->freq[i]++;
    while (i > 0) m->cum[--i]++;
}

static int coder_init(Coder *c)
{
    int i, ok = 1;
    memset(c, 0, sizeof(*c));
    for (i = 0; i < 81; i++) ok &= model_init(&c->mode[i], 9);
    ok &= model_init(&c->black, 0x68);
    ok &= model_init(&c->white, 0x68);
    c->high = TOP;
    c->p1 = c->p2 = 4;
    return ok;
}

static void coder_free(Coder *c)
{
    int i;
    for (i = 0; i < 81; i++) model_free(&c->mode[i]);
    model_free(&c->black);
    model_free(&c->white);
}

static Model *mode_model(Coder *c) { return &c->mode[c->p2 * 9 + c->p1]; }
static void mode_seen(Coder *c, int s) { c->p2 = c->p1; c->p1 = s; }

/* ---- decoding ---- */

static unsigned in_bit(Coder *c)
{
    c->in_mask >>= 1;
    if (!c->in_mask) {
        /* The DLL fails past the end; valid streams never get there. */
        c->in_byte = c->in_pos < c->in_n ? c->in[c->in_pos] : 0;
        c->in_pos++;
        c->in_mask = 0x80;
    }
    return (c->in_byte & c->in_mask) != 0;
}

static int decode_symbol(Coder *c, Model *m)
{
    uint32_t range = c->high - c->low, *cum = m->cum;
    int lo = 1, hi = m->n, sym;
    if (hi > 1) {
        uint32_t target = ((c->value - c->low + 1) * cum[0] - 1) / range;
        do {
            int mid = (lo + hi) / 2;
            if (cum[mid] > target) lo = mid + 1;
            else hi = mid;
        } while (hi > lo);
    }
    c->high = c->low + cum[lo - 1] * range / cum[0];
    c->low = c->low + cum[lo] * range / cum[0];
    for (;;) {
        if (c->low >= HALF) {
            c->value -= HALF; c->high -= HALF; c->low -= HALF;
        } else if (c->low >= QUART && c->high <= THREEQ) {
            c->low -= QUART; c->high -= QUART; c->value -= QUART;
        } else if (c->high > HALF) {
            break;
        }
        c->low <<= 1;
        c->high <<= 1;
        c->value = 2 * c->value + in_bit(c);
    }
    sym = m->i2c[lo];
    model_update(m, lo);
    return sym;
}

static int decode_run(Coder *c, Model *m)
{
    int run = 0, s;
    do {
        s = decode_symbol(c, m);
        run += s >= 64 ? (s - 63) << 6 : s;
    } while (s >= 64);
    return run;
}

/* Record the colour-1 run [s, e) in the changing-element list. */
static void record(int *cur, int *cp, int s, int e)
{
    if (cur[*cp - 1] == s) cur[*cp - 1] = e;
    else { cur[(*cp)++] = s; cur[(*cp)++] = e; }
}

/* b1: the first changing element of the reference line right of a0 that
   starts a run of the colour opposite to the current one. */
static int find_b1(const int *ref, int *e, int a0, int color)
{
    if (ref[*e] > a0) { do (*e)--; while (ref[*e] > a0); }
    do (*e)++; while (ref[*e] <= a0);
    if ((~*e & 1) != color) (*e)++;
    return *e;
}

int lmb_decode(const uint8_t *data, size_t n, int w, int h, uint8_t *bits, int stride)
{
    Coder c;
    int *ref, *cur, y, i, ok = 0;
    size_t cap = (size_t)w * 2 + 16;
    if (w <= 0 || h <= 0) return 0;
    ref = malloc(sizeof(int) * cap);
    cur = malloc(sizeof(int) * cap);
    if (!ref || !cur || !coder_init(&c)) goto done;
    c.in = data;
    c.in_n = n;
    for (i = 0; i < 17; i++) c.value = 2 * c.value + in_bit(&c);
    ref[0] = -BORDER; ref[1] = ref[2] = ref[3] = BORDER;
    for (y = 0; y < h; y++) {
        int a0 = -1, color = 0, cp = 1, e = 1, *t;
        uint8_t *row = bits + (size_t)y * stride;
        cur[0] = -BORDER;
        do {
            int s = decode_symbol(&c, mode_model(&c));
            mode_seen(&c, s);
            if (cp + 4 > (int)cap) goto done;           /* corrupt stream */
            if (s == 0) {
                int r1 = decode_run(&c, color ? &c.black : &c.white);
                int r2 = decode_run(&c, color ? &c.white : &c.black);
                if (a0 < 0) a0 = 0;
                if (a0 + r1 > w) r1 = w - a0;
                if (color) record(cur, &cp, a0, a0 + r1);
                a0 += r1;
                if (a0 + r2 > w) r2 = w - a0;
                if (!color) record(cur, &cp, a0, a0 + r2);
                a0 += r2;
            } else if (s <= 7) {
                int b1 = ref[find_b1(ref, &e, a0, color)], a1;
                if (b1 > w) b1 = w;
                a1 = b1 + 4 - s;
                if (color) {
                    if (a0 < 0) a0 = 0;
                    record(cur, &cp, a0, a1);
                }
                color ^= 1;
                a0 = a1;
            } else {
                int b2 = ref[find_b1(ref, &e, a0, color) + 1];
                e++;
                if (b2 > w) b2 = w;
                if (color) {
                    if (a0 < 0) a0 = 0;
                    record(cur, &cp, a0, b2);
                }
                a0 = b2;
            }
        } while (a0 < w);
        cur[cp] = cur[cp + 1] = cur[cp + 2] = BORDER;
        memset(row, 0, stride);
        for (i = 1; cur[i] < BORDER; i += 2) {
            int x, x0 = cur[i] < 0 ? 0 : cur[i], x1 = cur[i + 1] > w ? w : cur[i + 1];
            for (x = x0; x < x1; x++) row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
        }
        t = ref; ref = cur; cur = t;
    }
    ok = 1;
done:
    coder_free(&c);
    free(ref);
    free(cur);
    return ok;
}

/* ---- encoding ---- */

static void out_put(Coder *c, int bit)
{
    if (bit) c->out_byte |= c->out_mask;
    c->out_mask >>= 1;
    if (!c->out_mask) {
        if (c->out_n == c->out_cap) {
            size_t cap = c->out_cap ? c->out_cap * 2 : 4096;
            uint8_t *p = realloc(c->out, cap);
            if (!p) { c->oom = 1; c->out_n = 0; }
            else { c->out = p; c->out_cap = cap; }
        }
        if (c->out_cap) c->out[c->out_n++] = c->out_byte;
        c->out_byte = 0;
        c->out_mask = 0x80;
    }
}

static void bit_plus_follow(Coder *c, int bit)
{
    out_put(c, bit);
    for (; c->follow > 0; c->follow--) out_put(c, !bit);
}

static void encode_symbol(Coder *c, Model *m, int sym)
{
    int idx = m->c2i[sym];
    uint32_t range = c->high - c->low;
    c->high = c->low + m->cum[idx - 1] * range / m->cum[0];
    c->low = c->low + m->cum[idx] * range / m->cum[0];
    for (;;) {
        if (c->high <= HALF) {
            bit_plus_follow(c, 0);
        } else if (c->low >= HALF) {
            bit_plus_follow(c, 1);
            c->low -= HALF; c->high -= HALF;
        } else if (c->low >= QUART && c->high <= THREEQ) {
            c->follow++;
            c->low -= QUART; c->high -= QUART;
        } else {
            break;
        }
        c->low <<= 1;
        c->high <<= 1;
    }
    model_update(m, idx);
}

static void encode_span(Coder *c, Model *m, int span)
{
    while (span >= 0xA40) { encode_symbol(c, m, 0x67); span -= 0xA00; }
    if (span >= 64) { encode_symbol(c, m, (span >> 6) + 0x3F); span &= 0x3F; }
    encode_symbol(c, m, span);
}

static int pixel(const uint8_t *row, int x) { return (row[x >> 3] >> (7 - (x & 7))) & 1; }

/* Length of the run of `color` pixels from x (at most to w). */
static int span(const uint8_t *row, int x, int w, int color)
{
    int n = 0;
    while (x + n < w && pixel(row, x + n) == color) n++;
    return n;
}

static void encode_row(Coder *c, const uint8_t *bp, const uint8_t *rp, int w)
{
    int a0 = 0, a1, b1, b2;
    a1 = pixel(bp, 0) ? 0 : span(bp, 0, w, 0);
    b1 = pixel(rp, 0) ? 0 : span(rp, 0, w, 0);
    for (;;) {
        b2 = b1 >= w ? w : b1 + span(rp, b1, w, pixel(rp, b1));
        if (a1 > b2) {                                          /* pass */
            encode_symbol(c, mode_model(c), 8);
            mode_seen(c, 8);
            a0 = b2;
        } else if (b1 - a1 >= -3 && b1 - a1 <= 3) {            /* vertical */
            int s = b1 - a1 + 4;
            encode_symbol(c, mode_model(c), s);
            mode_seen(c, s);
            a0 = a1;
        } else {                                                /* horizontal */
            int a2 = a1 == w ? w : a1 + span(bp, a1, w, pixel(bp, a1));
            encode_symbol(c, mode_model(c), 0);
            mode_seen(c, 0);
            if (a0 + a1 == 0 || !pixel(bp, a0)) {
                encode_span(c, &c->white, a1 - a0);
                encode_span(c, &c->black, a2 - a1);
            } else {
                encode_span(c, &c->black, a1 - a0);
                encode_span(c, &c->white, a2 - a1);
            }
            a0 = a2;
        }
        if (a0 >= w) break;
        {
            int col = pixel(bp, a0);
            a1 = a0 + span(bp, a0, w, col);
            b1 = a0 + span(rp, a0, w, !col);
            b1 = b1 + span(rp, b1, w, col);
        }
    }
}

uint8_t *lmb_encode(const uint8_t *bits, int w, int h, int stride, size_t *size)
{
    Coder c;
    int y, i, bpr = (w + 7) / 8;
    uint8_t *ref = calloc(1, (size_t)bpr + 4);
    *size = 0;
    if (!ref || w <= 0 || h <= 0 || !coder_init(&c)) { free(ref); return NULL; }
    c.out_mask = 0x80;
    for (y = 0; y < h; y++) {
        const uint8_t *row = bits + (size_t)y * stride;
        encode_row(&c, row, ref, w);
        memcpy(ref, row, bpr);
    }
    c.follow++;
    bit_plus_follow(&c, c.low >= QUART);
    for (i = 0; i < 22; i++) out_put(&c, 0);   /* the DLL only shifts: same thing */
    coder_free(&c);
    free(ref);
    if (c.oom) { free(c.out); return NULL; }
    *size = c.out_n;
    return c.out;
}
