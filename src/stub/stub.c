/*
 * wa_recomp.exe: a stub whose only job is to own 0x400000..0xD90000.
 *
 * WA.exe's image must sit at 0x400000 (guest memory is mapped 1:1), but the
 * Windows loader puts heaps, mapped files and stacks into low memory before
 * any of our code runs, so a host exe elsewhere never finds the range free.
 * This exe is linked fixed at 0x400000 with a reservation as big as WA.exe's
 * image. wa_core.dll then copies WA.exe over this image (headers included, so
 * GetModuleHandle(NULL) and resource lookups see WA.exe) and never returns
 * here: this code is overwritten.
 *
 * No CRT: entry point stub_entry, kernel32 only.
 */
#include <windows.h>

/* WA.exe 3.8.1 spans 0x400000..0x984000 (SizeOfImage 0x584000); keep a margin. */
static volatile char g_reserve[0x990000]; /* .bss: no file space */

typedef void (__cdecl *core_main_t)(void);

void __cdecl stub_entry(void)
{
    HMODULE core;
    core_main_t core_main;

    g_reserve[0] = 0; /* referenced, so the linker keeps it */
    core = LoadLibraryA("wa_core.dll");
    if (!core) ExitProcess(0xC0DE0001u);
    core_main = (core_main_t)GetProcAddress(core, "wa_core_main");
    if (!core_main) ExitProcess(0xC0DE0002u);
    core_main(); /* does not return */
    ExitProcess(0xC0DE0003u);
}
