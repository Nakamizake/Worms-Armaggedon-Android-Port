/*
 * Reference LMB (LEAD 1-bit) encoder/decoder: the real LEADTOOLS 10 DLLs from
 * the game folder, for checking the portable codec (src/host/lmb.c).
 * 32-bit Windows only. Build (stage 1 toolchain, x86 MSVC environment):
 *   tools\cl32.bat local\bin\clang-cl --target=i686-pc-windows-msvc
 *       /clang:-resource-dir=C:/msys64/clang64/lib/clang/23 /O2
 *       tools\lmbref\lmbref.c /Fe:local\bin\lmbref.exe
 * Run it from the game folder (ltfil10n loads the lflmb filter by name):
 *   lmbref enc <w> <h> <in.raw> <out.lmb>
 *   lmbref dec <in.lmb> <out.raw>       (prints w h)
 * .raw = 1-bit rows top-down, MSB first, (w+31)/32*4 bytes a row (DIB stride).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef int(__stdcall *LoadOfs)(HANDLE, LONG, LONG, void *, int, int, unsigned, void *, void *);
typedef int(__stdcall *SaveOfs)(HANDLE, LONG, LONG *, void *, int, int, int, unsigned, void *, void *);
typedef int(__stdcall *FromDib)(void *, BITMAPINFO *, BYTE *);
typedef HGLOBAL(__stdcall *ToDib)(void *);
typedef int(__stdcall *FreeBmp)(void *);

static FARPROC need(HMODULE m, int ord)
{
    FARPROC p = m ? GetProcAddress(m, MAKEINTRESOURCEA(ord)) : NULL;
    if (!p) { fprintf(stderr, "missing ordinal %d\n", ord); exit(2); }
    return p;
}

int main(int argc, char **argv)
{
    HMODULE krn = LoadLibraryA("ltkrn10N.dll"), fil = LoadLibraryA("ltfil10N.dll");
    LoadOfs load = (LoadOfs)need(fil, 113);
    SaveOfs save = (SaveOfs)need(fil, 112);
    FromDib from = (FromDib)need(krn, 110);
    ToDib to = (ToDib)need(krn, 111);
    FreeBmp freebmp = (FreeBmp)need(krn, 125);
    static BYTE bmp[4096];
    if (argc == 6 && !strcmp(argv[1], "enc")) {
        int w = atoi(argv[2]), h = atoi(argv[3]), stride = (w + 31) / 32 * 4, y, r;
        BYTE *raw = malloc((size_t)stride * h), *bits = malloc((size_t)stride * h);
        struct { BITMAPINFOHEADER h; RGBQUAD pal[2]; } bi = { 0 };
        FILE *f = fopen(argv[4], "rb");
        HANDLE out;
        LONG size = 0;
        if (!f || fread(raw, stride, h, f) != (size_t)h) { fprintf(stderr, "short input\n"); return 1; }
        fclose(f);
        for (y = 0; y < h; y++) memcpy(bits + (size_t)(h - 1 - y) * stride, raw + (size_t)y * stride, stride);
        bi.h.biSize = 40; bi.h.biWidth = w; bi.h.biHeight = h; bi.h.biPlanes = 1; bi.h.biBitCount = 1;
        bi.h.biClrUsed = 2;
        *(DWORD *)&bi.pal[1] = 0xFFFFFF;
        r = from(bmp, (BITMAPINFO *)&bi, bits);
        if (r != 1) { fprintf(stderr, "L_ConvertFromDIB %d\n", r); return 1; }
        out = CreateFileA(argv[5], GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        r = save(out, 0, &size, bmp, 0x1a, 1, 2, 0, NULL, NULL);
        CloseHandle(out);
        freebmp(bmp);
        if (r != 1) { fprintf(stderr, "L_SaveFileOffset %d\n", r); return 1; }
        printf("%ld\n", (long)size);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "dec")) {
        HANDLE in = CreateFileA(argv[2], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        DWORD n = GetFileSize(in, NULL);
        HGLOBAL g;
        BITMAPINFOHEADER *bh;
        BYTE *bits;
        int r = load(in, 0, (LONG)n, bmp, 0, 0, 3, NULL, NULL), y, stride, h;
        FILE *f;
        CloseHandle(in);
        if (r != 1) { fprintf(stderr, "L_LoadFileOffset %d\n", r); return 1; }
        g = to(bmp);
        bh = GlobalLock(g);
        stride = (bh->biWidth * bh->biBitCount + 31) / 32 * 4;
        h = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight;
        bits = (BYTE *)bh + bh->biSize + 4 * (bh->biClrUsed ? bh->biClrUsed : 1u << bh->biBitCount);
        printf("%ld %d bpp %d pal %08lX %08lX\n", (long)bh->biWidth, h, bh->biBitCount,
               ((DWORD *)((BYTE *)bh + bh->biSize))[0], ((DWORD *)((BYTE *)bh + bh->biSize))[1]);
        f = fopen(argv[3], "wb");
        for (y = 0; y < h; y++)
            fwrite(bits + (size_t)(bh->biHeight < 0 ? y : h - 1 - y) * stride, stride, 1, f);
        fclose(f);
        GlobalUnlock(g);
        GlobalFree(g);
        freebmp(bmp);
        return 0;
    }
    if (argc == 8 && !strcmp(argv[1], "cres")) {
        /* cres <w> <h> <in.bgr> <pal.bin> <flags hex> <out.raw8>: a 24-bit image (BGR rows
           top-down, (w*3+3)&~3 bytes a row) through L_ColorResBitmap to 8 bits with a
           256-entry RGBQUAD palette, as WA does for a colour map's preview. */
        typedef int(__stdcall *ColorRes)(void *, void *, int, unsigned, RGBQUAD *, unsigned, void *, void *);
        ColorRes cres = (ColorRes)need(krn, 108);
        static BYTE dst[4096];
        static RGBQUAD pal[256];
        int w = atoi(argv[2]), h = atoi(argv[3]), stride = (w * 3 + 3) & ~3, y, r, ostride;
        unsigned flags = (unsigned)strtoul(argv[6], NULL, 16);
        BYTE *raw = malloc((size_t)stride * h), *bits = malloc((size_t)stride * h), *obits;
        BITMAPINFOHEADER bi = { 0 }, *bh;
        HGLOBAL g;
        FILE *f = fopen(argv[4], "rb");
        if (!f || fread(raw, stride, h, f) != (size_t)h) { fprintf(stderr, "short input\n"); return 1; }
        fclose(f);
        f = fopen(argv[5], "rb");
        if (!f || fread(pal, 4, 256, f) != 256) { fprintf(stderr, "short palette\n"); return 1; }
        fclose(f);
        for (y = 0; y < h; y++) memcpy(bits + (size_t)(h - 1 - y) * stride, raw + (size_t)y * stride, stride);
        bi.biSize = 40; bi.biWidth = w; bi.biHeight = h; bi.biPlanes = 1; bi.biBitCount = 24;
        r = from(bmp, (BITMAPINFO *)&bi, bits);
        if (r != 1) { fprintf(stderr, "L_ConvertFromDIB %d\n", r); return 1; }
        r = cres(bmp, dst, 8, flags, pal, 256, NULL, NULL);
        if (r != 1) { fprintf(stderr, "L_ColorResBitmap %d\n", r); return 1; }
        g = to(dst);
        bh = GlobalLock(g);
        ostride = (bh->biWidth * bh->biBitCount + 31) / 32 * 4;
        obits = (BYTE *)bh + bh->biSize + 4 * (bh->biClrUsed ? bh->biClrUsed : 1u << bh->biBitCount);
        printf("%ld x %ld, %d bpp, %lu colours, pal[0] %08lX pal[160] %08lX\n", (long)bh->biWidth,
               (long)bh->biHeight, bh->biBitCount, (unsigned long)bh->biClrUsed,
               ((DWORD *)((BYTE *)bh + bh->biSize))[0], ((DWORD *)((BYTE *)bh + bh->biSize))[160]);
        f = fopen(argv[7], "wb");
        for (y = 0; y < h; y++) fwrite(obits + (size_t)(bh->biHeight < 0 ? y : h - 1 - y) * ostride, w, 1, f);
        fclose(f);
        {   /* the result's own palette, beside the bits: <out>.pal */
            char pn[MAX_PATH];
            snprintf(pn, sizeof(pn), "%s.pal", argv[7]);
            f = fopen(pn, "wb");
            fwrite((BYTE *)bh + bh->biSize, 4, bh->biClrUsed ? bh->biClrUsed : 256, f);
            fclose(f);
            snprintf(pn, sizeof(pn), "%s.upal", argv[7]);      /* the caller's palette afterwards */
            f = fopen(pn, "wb");
            fwrite(pal, 4, 256, f);
            fclose(f);
        }
        GlobalUnlock(g);
        GlobalFree(g);
        freebmp(bmp);
        freebmp(dst);
        return 0;
    }
    fprintf(stderr, "usage: lmbref enc <w> <h> <in.raw> <out.lmb> | dec <in.lmb> <out.raw>\n"
                    "       lmbref cres <w> <h> <in.bgr> <pal.bin> <flags hex> <out.raw8>\n");
    return 1;
}
