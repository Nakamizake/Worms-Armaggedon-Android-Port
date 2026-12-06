"""
Find function starts in WA.exe that the disassembler missed and write them as
seeds (config/seed_hidden.json), so tools/regen.sh lifts them.

A function only reached through a pointer (an MFC "create" callback passed as
an argument, a table entry) is easy to miss, and calling it at run time then
fails with "[ICALL] unresolved target". Three high-confidence sources:

  1. Exception-frame entries. A function using __EH_prolog3* or __SEH_prolog*
     must start with the helper's setup, since the helper builds its frame:
       push N / push imm32 ; mov eax, handler ; call __EH_prolog3*
       push N / push imm32 ; push scopetable  ; call __SEH_prolog*
  2. Dwords in .rdata/.data pointing into .text at a typical prologue.
  3. push imm32 / mov reg, imm32 in .text pointing into .text at a prologue.

Usage: python tools/find_hidden_funcs.py   (from the repo root, after a regen)
"""
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "local" / "game" / "WA.exe"
FUNCS = ROOT / "lib" / "xboxrecomp" / "tools" / "disasm" / "output" / "functions.json"
OUT = ROOT / "config" / "seed_hidden.json"

BASE = 0x400000
EH_PROLOG3 = {0x5D957A, 0x5D95AD, 0x5D95E3}
SEH_PROLOG = {0x5D91EC, 0x5D96FC, 0x5D99AC}
# CRT x87 math dispatchers: `mov edx, offset table; call _trandispN`, then
# `jmp [edx + 0x10 + class]` into small fragments per operand class (zero,
# infinity, NaN...). One-operand tables have 4 entries, two-operand ones 16.
TRANDISP = {0x5E9CD0: 4, 0x5E9D37: 16}


def sections(data):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    out = {}
    for i in range(nsec):
        o = pe + 24 + opt_size + 40 * i
        name = data[o:o + 8].rstrip(b"\0").decode()
        vsize, rva, raw_size, raw_off = struct.unpack_from("<IIII", data, o + 8)
        out[name] = (BASE + rva, vsize, raw_off, raw_size)
    return out


def main():
    data = EXE.read_bytes()
    secs = sections(data)
    t_va, t_size, t_off, t_raw = secs[".text"]
    text = data[t_off:t_off + min(t_size, t_raw)]
    t_end = t_va + len(text)
    # Seeds come back as "seed_vtable_thunk"; they must not count as found.
    known = {int(f["start"], 16) for f in json.loads(FUNCS.read_text())
             if f.get("detection_method") != "seed_vtable_thunk"}

    def at(va, n):
        o = va - t_va
        return text[o:o + n] if 0 <= o and o + n <= len(text) else b""

    def boundary(va):
        # A real start follows padding (or int3 after a noreturn call) or the
        # previous function's ret; this rejects pointers that land inside an
        # instruction (0x00415241).
        before = at(va - 3, 3)
        return len(before) == 3 and (before[2] in (0xCC, 0x90, 0xC3) or before[0] == 0xC2)

    def prologue(va):
        b = at(va, 8)
        if len(b) < 8 or not boundary(va):
            return False
        if b[:3] == b"\x55\x8b\xec" or b[:4] == b"\x8b\xff\x55\x8b":     # push ebp; mov ebp,esp
            return True
        if b[0] == 0x6A and b[2] in (0x68, 0xB8):                         # push ib; push/mov imm
            return True
        if b[0] == 0x68 and b[5] in (0x68, 0xB8):                         # push id; push/mov imm
            return True
        if b[:2] == b"\x83\xec" or b[:2] == b"\x81\xec":                  # sub esp, N
            return True
        return False

    found = {}

    # 1. Exception-frame entries.
    for i in range(len(text) - 16):
        if text[i] == 0x6A:
            j = i + 2
        elif text[i] == 0x68:
            j = i + 5
        else:
            continue
        if text[j] not in (0xB8, 0x68) or text[j + 5] != 0xE8:
            continue
        call_va = t_va + j + 5
        target = (call_va + 5 + struct.unpack_from("<i", text, j + 6)[0]) & 0xFFFFFFFF
        helpers = EH_PROLOG3 if text[j] == 0xB8 else SEH_PROLOG
        if target in helpers:
            start = t_va + i
            # Large-frame variant: the function first builds its own frame and
            # /GS cookie (push ebp; sub esp, N; lea ebp, [esp-4]; ...), then
            # calls the helper, so the start is up to ~30 bytes earlier.
            for back in range(10, 32):
                h = at(start - back, 7)
                if (len(h) == 7 and h[0] == 0x55 and h[1] in (0x81, 0x83) and h[2] == 0xEC
                        and at(start - back + (7 if h[1] == 0x81 else 4), 3) == b"\x8d\x6c\x24"):
                    start -= back
                    break
            found.setdefault(start, "starts with an exception-frame prolog call")

    # 2. Data pointers into .text.
    for name in (".rdata", ".data"):
        va, vsize, off, raw = secs[name]
        blob = data[off:off + min(vsize, raw)]
        for k in range(0, len(blob) - 3, 4):
            p = struct.unpack_from("<I", blob, k)[0]
            if t_va <= p < t_end and p not in known and prologue(p):
                found.setdefault(p, f"pointer in {name} at 0x{va + k:08X}")

    # 3. push imm32 / mov reg, imm32 in code. A pushed code address is a
    #    callback argument, so any start shape counts (0x005CA19B is a 4-insn
    #    thunk with no prologue); a moved one still needs a prologue.
    for i in range(len(text) - 5):
        op = text[i]
        if op == 0x68 or 0xB8 <= op <= 0xBF:
            p = struct.unpack_from("<I", text, i + 1)[0]
            ok = boundary(p) if op == 0x68 else prologue(p)
            if t_va <= p < t_end and p not in known and ok:
                found.setdefault(p, f"immediate at 0x{t_va + i:08X}")

    # 4. CRT math dispatch tables (unaligned records in .data/.rdata).
    def data_dword(va):
        for s_va, s_vsize, s_off, s_raw in secs.values():
            if s_va <= va and va + 4 <= s_va + min(s_vsize, s_raw):
                return struct.unpack_from("<I", data, s_off + va - s_va)[0]
        return None

    #    The table reaches edx one level up (_CIexp: mov edx, offset table;
    #    then the shared body calls _trandispN), so take every `mov edx, imm32`
    #    whose record holds at least 4 consecutive code pointers at +0x10.
    for i in range(len(text) - 5):
        if text[i] != 0xBA:                                         # mov edx, imm32
            continue
        table = struct.unpack_from("<I", text, i + 1)[0]
        if t_va <= table < t_end:
            continue
        ptrs = []
        for k in range(max(TRANDISP.values())):
            p = data_dword(table + 0x10 + 4 * k)
            if p is None or not (t_va <= p < t_end):
                break
            ptrs.append(p)
        if len(ptrs) in TRANDISP.values() or len(ptrs) >= 4:
            for p in ptrs:
                found.setdefault(p, f"math dispatch table at 0x{table:08X}")

    missing = {va: why for va, why in found.items() if va not in known}
    seeds = [{"start": f"0x{va:08X}", "note": why} for va, why in sorted(missing.items())]
    OUT.parent.mkdir(exist_ok=True)
    OUT.write_text(json.dumps(seeds, indent=1) + "\n")
    by_kind = {}
    for why in missing.values():
        k = why.split(" at ")[0]
        by_kind[k] = by_kind.get(k, 0) + 1
    print(f"{len(known)} known functions; {len(missing)} hidden starts -> {OUT.name}")
    for k, n in sorted(by_kind.items(), key=lambda x: -x[1]):
        print(f"  {n:5d}  {k}")
    print(f"{len(seeds)} seeds in {OUT.name}")


if __name__ == "__main__":
    sys.exit(main())
