# Design

## Lifter

`lib/xboxrecomp` (MIT, upstream v0.18.0, 37b61d5) lifts x86 to C. It only knew XBE files; the PE
front end (`tools/xbe_parser/pe_loader.py` plus four small hooks) makes `XBEParser(path).parse()`
return the same `XBEFile` shape for a PE32 i386 image. Toolkit changes live in
`patches/xboxrecomp/*.patch`, never committed inside the submodule.

PE imports are reported as kernel imports: one per IAT slot, ordinal = slot index, name
`DLL!Function`. `kernel_thunk_addr` = IAT start (0x61A000 for WA.exe 3.8.1).

Generated code reaches guest memory through `MEM32(va) = *(va + g_xbox_mem_offset)`.

## Stage 1: Windows x86 host (validation)

Goal: prove the lifted code and the lockstep (LAN game against the original WA.exe) before any
Android work. Everything Windows-side stays real.

- Host exe is 32-bit, linked away from 0x400000. `g_xbox_mem_offset = 0`: guest pointers are host
  pointers, so APIs take them as they are.
- WA.exe is loaded with LoadLibrary at its preferred base 0x400000: a real module, so resources
  (dialogs, bitmaps, strings) and the IAT work as Windows expects. Its `.text` is made
  non-executable afterwards.
- Guest -> native: an indirect call to an address outside guest code (IAT entries, COM vtables,
  GetProcAddress results) goes through one thunk that switches esp to the guest stack and calls
  the native function. The callee pops its own args; the new guest esp is read back from esp.
- Native -> guest: Windows calling a guest address (WndProc, DlgProc, thread start, timer,
  enum callbacks) faults on the non-executable `.text`; a vectored handler sends the thread to a
  trampoline that runs the lifted function on the host stack, then returns to Windows with the
  stack the guest function left (stdcall or cdecl alike).
- Guest stacks live inside each host thread's real stack (fully committed), so the TEB stack
  limits hold for API code and SEH validation.
- Intercepted: GetModuleHandle(NULL) -> 0x400000, GetModuleFileName(NULL) -> the real WA.exe path,
  LoadLibrary of WormKit modules (wk*.dll) refused.

## Stage 2: Android (arm64)

Same generated code. `g_xbox_mem_offset` = base of a 4 GB reservation; IAT slots get bridge
addresses (0xFE000000 + 4*i) that dispatch to our own implementations of the Win32 surface WA uses
(see docs/triage.md). LeadTools DLLs and anything else native must be replaced or lifted too.
