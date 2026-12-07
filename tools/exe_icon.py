"""Extract the largest icon from a Windows executable as a PNG (no third-party modules).

    python tools/exe_icon.py WA.exe out.png [min_size [canvas]]
    python tools/exe_icon.py --solid RRGGBB size out.png

Reads the PE resource tree (RT_GROUP_ICON -> RT_ICON), picks the largest and deepest image,
decodes it (PNG as is, or a DIB at 1/4/8/24/32 bits with its AND mask) and scales it up by a
whole factor (nearest neighbour, so the pixels stay sharp) until it is at least min_size
(default 192, Android's xxxhdpi launcher icon); with a canvas size it is centred on a
transparent square that big (an adaptive icon's foreground). --solid writes a plain square
(its background). Used by tools/apk.sh for the app icon; the output stays in local/ (it is
the game's own artwork).
"""
import struct
import sys
import zlib

RT_ICON, RT_GROUP_ICON = 3, 14


def pe_resources(data):
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        raise ValueError('not a PE file')
    nsec, opt_size = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from('<H', data, opt)[0]
    dirs = opt + (96 if magic == 0x10B else 112)
    rva, size = struct.unpack_from('<II', data, dirs + 2 * 8)
    secs = []
    for i in range(nsec):
        s = opt + opt_size + i * 40
        vsize, vaddr, rsize, raddr = struct.unpack_from('<IIII', data, s + 8)
        secs.append((vaddr, max(vsize, rsize), raddr))

    def off(r):
        for vaddr, vs, raddr in secs:
            if vaddr <= r < vaddr + vs:
                return r - vaddr + raddr
        raise ValueError('rva %x outside the sections' % r)

    base = off(rva)

    def walk(o):
        named, ids = struct.unpack_from('<HH', data, o + 12)
        out = []
        for i in range(named + ids):
            name, target = struct.unpack_from('<II', data, o + 16 + i * 8)
            out.append((name, target))
        return out

    res = {}
    for typ, t in walk(base):
        if typ & 0x80000000 or not t & 0x80000000:
            continue
        for name, n in walk(base + (t & 0x7FFFFFFF)):
            if not n & 0x80000000:
                continue
            for _lang, l in walk(base + (n & 0x7FFFFFFF)):
                drva, dsize = struct.unpack_from('<II', data, base + l)
                res.setdefault(typ, {}).setdefault(name, data[off(drva):off(drva) + dsize])
    return res


def png(w, h, rgba):
    raw = b''.join(b'\0' + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def png_size(d):
    return struct.unpack_from('>II', d, 16)


def dib_rgba(d):
    hsize, w, h2, _planes, bpp = struct.unpack_from('<IiiHH', d, 0)
    h = h2 // 2
    ncol = struct.unpack_from('<I', d, 32)[0] or (1 << bpp if bpp <= 8 else 0)
    pal = [d[hsize + i * 4:hsize + i * 4 + 4] for i in range(ncol)]
    px = hsize + ncol * 4
    stride = ((w * bpp + 31) // 32) * 4
    mstride = ((w + 31) // 32) * 4
    mask = px + stride * h
    out = bytearray(w * h * 4)
    alpha_seen = False
    for y in range(h):
        row = px + (h - 1 - y) * stride
        mrow = mask + (h - 1 - y) * mstride
        for x in range(w):
            if bpp == 32:
                b, g, r, a = d[row + x * 4:row + x * 4 + 4]
                alpha_seen |= a != 0
            elif bpp == 24:
                b, g, r = d[row + x * 3:row + x * 3 + 3]
                a = 255
            else:
                bit = x * bpp
                v = (d[row + bit // 8] >> (8 - bpp - bit % 8)) & ((1 << bpp) - 1)
                b, g, r = pal[v][:3]
                a = 255
            if bpp != 32 or not alpha_seen:
                if mrow + x // 8 < len(d) and d[mrow + x // 8] >> (7 - x % 8) & 1:
                    a = 0
            out[(y * w + x) * 4:(y * w + x) * 4 + 4] = bytes((r, g, b, a))
    if bpp == 32 and not alpha_seen:      # old 32-bit icons: the mask is the alpha
        return dib_rgba_masked(d, w, h, out, mask, mstride)
    return w, h, bytes(out)


def dib_rgba_masked(d, w, h, out, mask, mstride):
    for y in range(h):
        mrow = mask + (h - 1 - y) * mstride
        for x in range(w):
            out[(y * w + x) * 4 + 3] = 0 if d[mrow + x // 8] >> (7 - x % 8) & 1 else 255
    return w, h, bytes(out)


def png_decode(d):
    """8-bit RGBA/RGB non-interlaced PNGs only (what icon editors write)."""
    w, h = png_size(d)
    depth, ctype, _c, _f, inter = d[24:29]
    if depth != 8 or ctype not in (2, 6) or inter:
        raise ValueError('unsupported PNG icon')
    o, idat = 8, b''
    while o < len(d):
        n = struct.unpack_from('>I', d, o)[0]
        if d[o + 4:o + 8] == b'IDAT':
            idat += d[o + 8:o + 8 + n]
        o += 12 + n
    bpp = 4 if ctype == 6 else 3
    raw, stride = zlib.decompress(idat), w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    if bpp == 4:
        return w, h, b''.join(rows)
    return w, h, b''.join(bytes(r[i:i + 3]) + b'\xff' for r in rows for i in range(0, stride, 3))


def scale(w, h, rgba, k):
    out = bytearray()
    for y in range(h * k):
        src = rgba[(y // k) * w * 4:(y // k + 1) * w * 4]
        out += b''.join(src[x * 4:x * 4 + 4] * k for x in range(w))
    return w * k, h * k, bytes(out)


def solid(size, rgb, dst):
    open(dst, 'wb').write(png(size, size, (bytes(rgb) + b'\xff') * (size * size)))


def main():
    if sys.argv[1] == '--solid':                 # --solid RRGGBB size out.png (adaptive background)
        solid(int(sys.argv[3]), bytes.fromhex(sys.argv[2]), sys.argv[4])
        return
    exe, dst = sys.argv[1], sys.argv[2]
    min_size = int(sys.argv[3]) if len(sys.argv) > 3 else 192
    canvas = int(sys.argv[4]) if len(sys.argv) > 4 else 0     # adaptive foreground: centred
    res = pe_resources(open(exe, 'rb').read())
    icons = res.get(RT_ICON, {})
    best = None
    for _name, grp in sorted(res.get(RT_GROUP_ICON, {}).items()):
        count = struct.unpack_from('<H', grp, 4)[0]
        for i in range(count):
            w, h, _c, _r, _p, bits, _sz, iid = struct.unpack_from('<BBBBHHIH', grp, 6 + i * 14)
            d = icons.get(iid)
            if d is None:
                continue
            if d[:8] == b'\x89PNG\r\n\x1a\n':
                w, h = png_size(d)
            else:
                w, h = w or 256, h or 256
                bits = struct.unpack_from('<H', d, 14)[0]
            key = (w * h, bits)
            if best is None or key > best[0]:
                best = (key, d)
        break                                  # the first group is the program's icon
    if best is None:
        sys.exit('no icon in ' + exe)
    d = best[1]
    w, h, rgba = png_decode(d) if d[:4] == b'\x89PNG' else dib_rgba(d)
    k = max(1, -(-min_size // w))
    iw, ih = w, h
    w, h, rgba = scale(w, h, rgba, k)
    if canvas > w and canvas > h:
        ox, oy = (canvas - w) // 2, (canvas - h) // 2
        out = bytearray(canvas * canvas * 4)
        for y in range(h):
            o = ((oy + y) * canvas + ox) * 4
            out[o:o + w * 4] = rgba[y * w * 4:(y + 1) * w * 4]
        w = h = canvas
        rgba = bytes(out)
    open(dst, 'wb').write(png(w, h, rgba))
    print('%s: %dx%d icon (x%d) -> %s' % (exe, iw, ih, k, dst))


if __name__ == '__main__':
    main()
