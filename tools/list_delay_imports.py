"""List the delay-loaded imports of a PE32 file (WA.exe): python list_delay_imports.py WA.exe"""
import struct
import sys

data = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', data, 0x3C)[0]
nsec = struct.unpack_from('<H', data, pe + 6)[0]
opt = pe + 24
optsize = struct.unpack_from('<H', data, pe + 20)[0]
base = struct.unpack_from('<I', data, opt + 28)[0]
secs = []
for i in range(nsec):
    s = pe + 24 + optsize + 40 * i
    vsize, va, rsize, raw = struct.unpack_from('<IIII', data, s + 8)
    secs.append((va, max(vsize, rsize), raw))


def off(rva):
    for va, size, raw in secs:
        if va <= rva < va + size:
            return raw + rva - va
    raise ValueError(hex(rva))


def cstr(rva):
    o = off(rva)
    return data[o:data.index(b'\0', o)].decode('latin-1')


drva = struct.unpack_from('<I', data, opt + 96 + 13 * 8)[0]
o = off(drva)
while True:
    attrs, name, hmod, iat, int_, bound, unload, stamp = struct.unpack_from('<8I', data, o)
    if not name:
        break
    fix = (lambda r: r) if attrs & 1 else (lambda r: r - base)
    funcs = []
    p = off(fix(int_))
    while True:
        t = struct.unpack_from('<I', data, p)[0]
        if not t:
            break
        funcs.append('#%d' % (t & 0xFFFF) if t & 0x80000000 else cstr(fix(t) + 2))
        p += 4
    print(cstr(fix(name)), len(funcs), ' '.join(funcs))
    o += 32
