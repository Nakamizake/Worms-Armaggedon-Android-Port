"""Draw the port's own launcher icon (a hand grenade) as PNGs, no third-party modules.

    python tools/make_icon.py legacy SIZE out.png      rounded dark square with the grenade
    python tools/make_icon.py fg SIZE out.png          adaptive icon foreground (transparent,
                                                       the grenade inside the 66% safe zone)

Used by tools/apk.sh for the public APK (WA_RELEASE=1), which carries none of the game's
artwork; private builds take the icon from WA.exe instead (tools/exe_icon.py).
"""
import struct
import sys
import zlib

BG = (0x1C, 0x1C, 0x24)


def png(w, h, rgba, dst):
    def chunk(t, d):
        c = t + d
        return struct.pack('>I', len(d)) + c + struct.pack('>I', zlib.crc32(c) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    with open(dst, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def ellipse(x, y, cx, cy, rx, ry):
    dx, dy = (x - cx) / rx, (y - cy) / ry
    return dx * dx + dy * dy <= 1


def polygon(x, y, pts):
    inside = False
    j = len(pts) - 1
    for i in range(len(pts)):
        xi, yi = pts[i]
        xj, yj = pts[j]
        if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi) + xi:
            inside = not inside
        j = i
    return inside


def grenade(x, y):
    """Colour of the grenade at (x, y) in its own 0..1 box, or None (transparent)."""
    col = None
    if ellipse(x, y, 0.34, 0.20, 0.095, 0.095) and not ellipse(x, y, 0.34, 0.20, 0.06, 0.06):
        col = (0xE8, 0xB8, 0x3C)                                  # pin ring
    if 0.37 <= x <= 0.63 and 0.17 <= y <= 0.31:
        col = (0x8E, 0x95, 0x9E) if y < 0.20 else (0xB4, 0xBA, 0xC2)   # fuse head
    if ellipse(x, y, 0.5, 0.61, 0.33, 0.35):
        col = (0x12, 0x14, 0x10)                                  # outline
    if ellipse(x, y, 0.5, 0.61, 0.30, 0.32):
        col = (0x4E, 0x6E, 0x2A)                                  # body
        if ellipse(x, y, 0.40, 0.50, 0.15, 0.12):
            col = (0x7A, 0x9C, 0x44)                              # light
        for gx in (0.38, 0.5, 0.62):                              # grooves
            if abs(x - gx) < 0.014:
                col = (0x33, 0x4A, 0x1B)
        for gy in (0.47, 0.61, 0.75):
            if abs(y - gy) < 0.014:
                col = (0x33, 0x4A, 0x1B)
    if polygon(x, y, [(0.55, 0.18), (0.68, 0.18), (0.86, 0.52), (0.79, 0.56), (0.62, 0.27)]):
        col = (0xD2, 0xD6, 0xDC)                                  # lever
    return col


def draw(size, legacy):
    ss = 3
    out = bytearray(size * size * 4)
    # The grenade's box: most of a legacy icon, the safe zone (~66%, a bit less) of a foreground.
    box = 0.78 if legacy else 0.56
    off = (1 - box) / 2
    r = 0.2                                                       # corner radius (legacy)
    for py in range(size):
        for px in range(size):
            acc = [0, 0, 0, 0]
            for sy in range(ss):
                for sx in range(ss):
                    u = (px + (sx + 0.5) / ss) / size
                    v = (py + (sy + 0.5) / ss) / size
                    c = grenade((u - off) / box, (v - off) / box)
                    a = 255
                    if c is None:
                        if legacy:
                            cx = min(max(u, r), 1 - r)
                            cy = min(max(v, r), 1 - r)
                            if (u - cx) ** 2 + (v - cy) ** 2 <= r * r:
                                c = BG
                        if c is None:
                            c, a = (0, 0, 0), 0
                    acc[0] += c[0] * a
                    acc[1] += c[1] * a
                    acc[2] += c[2] * a
                    acc[3] += a
            o = (py * size + px) * 4
            if acc[3]:
                out[o:o + 3] = bytes(min(255, round(acc[i] / acc[3])) for i in range(3))
            out[o + 3] = round(acc[3] / (ss * ss))
    return out


def main():
    kind, size, dst = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    png(size, size, draw(size, kind == 'legacy'), dst)


if __name__ == '__main__':
    main()
