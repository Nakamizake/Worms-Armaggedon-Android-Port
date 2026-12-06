/*
 * Worms Armageddon 3.8.1, statically recompiled: stage 1 host (Windows x86).
 *
 * Usage: wa_recomp.exe [game dir]
 * The game dir (default: WA_DIR, else the Steam install) must hold the user's
 * own WA.exe 3.8.1 and data. Nothing from the game ships with this program.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "recomp_types.h"
#include "wa_runtime.h"

extern void xbe_entry_point(void);

#define DEFAULT_GAME_DIR "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Worms Armageddon"

void wa_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

static int fail(const char *what)
{
    wa_log("[BOOT] %s (error %lu)\n", what, GetLastError());
    return 1;
}

/* The loader fills a resolved IAT slot with an address; an unresolved one
 * still holds the RVA of its hint/name entry, which is small. */
static int iat_resolved(void)
{
    const uint32_t *slot = (const uint32_t *)(uintptr_t)0x0061A000u;
    return *slot > 0x01000000u;
}

int main(int argc, char **argv)
{
    char dir[MAX_PATH], exe[MAX_PATH];
    const char *env = getenv("WA_DIR");
    HMODULE wa;
    DWORD old;

    setvbuf(stderr, NULL, _IONBF, 0);
    snprintf(dir, sizeof(dir), "%s", argc > 1 ? argv[1] : env ? env : DEFAULT_GAME_DIR);
    snprintf(exe, sizeof(exe), "%s\\WA.exe", dir);
    wa_log("[BOOT] Worms Armageddon recomp, stage 1. Game: %s\n", dir);

    if (!SetCurrentDirectoryA(dir)) return fail("cannot enter the game directory");
    SetDllDirectoryA(dir); /* LeadTools DLLs live beside WA.exe */

    wa_native_init();

    /* A real module at its preferred base: resources and the IAT work as in
     * the original process, and guest addresses need no relocation. */
    wa = LoadLibraryExA(exe, NULL, 0);
    if (!wa) return fail("cannot load WA.exe");
    if ((uintptr_t)wa != WA_IMAGE_BASE) {
        wa_log("[BOOT] WA.exe loaded at %p, not 0x00400000: the range was taken\n", (void *)wa);
        return 1;
    }
    if (!iat_resolved()) {
        wa_log("[BOOT] the loader did not resolve WA.exe's imports\n");
        return 1;
    }
    wa_log("[BOOT] WA.exe mapped at 0x00400000, imports resolved, %d hooks\n", wa_install_hooks());

    /* Original machine code must never run: Windows calling into it faults
     * and the fault handler runs the lifted function instead. */
    if (!VirtualProtect((void *)(uintptr_t)WA_TEXT_LO, WA_TEXT_HI - WA_TEXT_LO, PAGE_READONLY, &old))
        return fail("cannot make WA.exe .text non-executable");

    if (!recomp_dispatch_init()) wa_log("[BOOT] flat dispatch table unavailable\n");

    wa_log("[BOOT] entering guest at 0x005D8B6C\n");
    wa_run_guest_entry(xbe_entry_point);
    wa_log("[BOOT] guest entry returned (eax %08X)\n", g_eax);
    return (int)g_eax;
}
