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

- 32-bit host, `g_xbox_mem_offset = 0`: guest pointers are host pointers, so APIs take them as
  they are.
- WA.exe needs 0x400000-0x984000, and Windows fills that range (main stack, heaps, mapped files)
  before any code of ours runs. So the process exe is a tiny stub (`src/stub/stub.c`, no CRT)
  fixed at 0x400000 whose image is WA's size (a 0x990000 `.bss`). It loads `wa_core.dll`
  (runtime + lifted code, base 0x10000000) and calls `wa_core_main`, which copies WA.exe's headers
  and sections over the stub image, resolves the imports itself, installs the IAT hooks, makes
  `.text` non-executable and enters the guest entry point. `GetModuleHandle(NULL)` is then the
  stub module, whose resources Windows reads from the image in memory: WA's own.
- The guest sees no SSE2 (`xbox_Cpuid` masks it): the CRT then takes its x87 paths, which the
  lifter translates. Possible cross-play risk if game logic uses CRT math (see cpu_state.c).
- Functions reached only through pointers can be missed by the disassembler; run
  `tools/find_hidden_funcs.py` after a regen to write `config/seed_hidden.json`, then regen again.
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
  LoadLibrary of WormKit modules (wk*.dll) refused, LoadWormKitModules read as 0 and never written
  back (WA saves all options on exit), the single-instance semaphore renamed so the original can
  run beside the recomp.
- The stub's manifest matches WA.exe's: no UAC `trustInfo`, so file virtualization stays on. WA
  keeps its network settings (player name, `Location` = nation flag, addresses) in win.ini via
  WriteProfileStringA; for WA.exe they live in `%LOCALAPPDATA%\VirtualStore\Windows\win.ini`.
  A stub with `requestedExecutionLevel` read the real (empty) win.ini and showed a default flag.
  Android needs its own place for these settings.

## Stage 2: Android (arm64)

Same generated code. `g_xbox_mem_offset` = base of a 4 GB reservation; IAT slots get bridge
addresses (0xFE000000 + 4*i) that dispatch to our own implementations of the Win32 surface WA uses
(see docs/triage.md). LeadTools DLLs and anything else native must be replaced or lifted too.
