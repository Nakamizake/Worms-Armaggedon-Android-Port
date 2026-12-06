/*
 * Hand-written overrides.
 *
 * recomp_lookup_manual: guest functions replaced by host code (none yet).
 *
 * IAT hooks: WA.exe is a real loaded module, so the Windows loader filled its
 * IAT with real function addresses and lifted calls through it go straight to
 * Windows. A slot is hooked by writing a host function there: guest calls reach
 * it through the same native-call path as any API.
 */
#include <windows.h>
#include <ctype.h>
#include <string.h>

#include "recomp_types.h"
#include "wa_runtime.h"

recomp_func_t recomp_lookup_manual(uint32_t va)
{
    (void)va;
    return NULL;
}

/* ---- hooks ---- */

static HMODULE WINAPI hk_GetModuleHandleA(LPCSTR name)
{
    return name ? GetModuleHandleA(name) : (HMODULE)(uintptr_t)WA_IMAGE_BASE;
}

static HMODULE WINAPI hk_GetModuleHandleW(LPCWSTR name)
{
    return name ? GetModuleHandleW(name) : (HMODULE)(uintptr_t)WA_IMAGE_BASE;
}

static DWORD WINAPI hk_GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD n)
{
    return GetModuleFileNameA(m ? m : (HMODULE)(uintptr_t)WA_IMAGE_BASE, buf, n);
}

static DWORD WINAPI hk_GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n)
{
    return GetModuleFileNameW(m ? m : (HMODULE)(uintptr_t)WA_IMAGE_BASE, buf, n);
}

/* WormKit modules (wk*.dll) patch WA.exe's machine code in memory. That code
 * never runs here, and its .text is read-only, so refuse them. */
static int is_wormkit(const char *path)
{
    const char *base = path, *p;
    for (p = path; *p; p++)
        if (*p == '\\' || *p == '/') base = p + 1;
    return tolower((unsigned char)base[0]) == 'w' && tolower((unsigned char)base[1]) == 'k';
}

static HMODULE WINAPI hk_LoadLibraryA(LPCSTR name)
{
    if (name && is_wormkit(name)) {
        wa_log("[HOOK] refused WormKit module %s\n", name);
        SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    return LoadLibraryA(name);
}

static HMODULE WINAPI hk_LoadLibraryExA(LPCSTR name, HANDLE f, DWORD flags)
{
    if (name && is_wormkit(name)) {
        wa_log("[HOOK] refused WormKit module %s\n", name);
        SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    return LoadLibraryExA(name, f, flags);
}

static const struct { const char *dll, *fn; void *hook; } g_hooks[] = {
    { "KERNEL32.dll", "GetModuleHandleA", (void *)hk_GetModuleHandleA },
    { "KERNEL32.dll", "GetModuleHandleW", (void *)hk_GetModuleHandleW },
    { "KERNEL32.dll", "GetModuleFileNameA", (void *)hk_GetModuleFileNameA },
    { "KERNEL32.dll", "GetModuleFileNameW", (void *)hk_GetModuleFileNameW },
    { "KERNEL32.dll", "LoadLibraryA", (void *)hk_LoadLibraryA },
    { "KERNEL32.dll", "LoadLibraryExA", (void *)hk_LoadLibraryExA },
};

/* Find the IAT slot of dll!fn in WA.exe's import table. */
static uint32_t *iat_slot(const char *dll, const char *fn)
{
    uint8_t *base = (uint8_t *)(uintptr_t)WA_IMAGE_BASE;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);
    for (; d->Name; d++) {
        uint32_t *names, *slots;
        if (_stricmp((char *)(base + d->Name), dll)) continue;
        names = (uint32_t *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        slots = (uint32_t *)(base + d->FirstThunk);
        for (; *names; names++, slots++) {
            if (*names & 0x80000000u) continue;
            if (!strcmp((char *)(base + *names + 2), fn)) return slots;
        }
    }
    return NULL;
}

int wa_install_hooks(void)
{
    size_t i;
    int n = 0;
    for (i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
        uint32_t *slot = iat_slot(g_hooks[i].dll, g_hooks[i].fn);
        DWORD old;
        if (!slot) continue; /* WA.exe does not import it */
        VirtualProtect(slot, 4, PAGE_READWRITE, &old);
        *slot = (uint32_t)(uintptr_t)g_hooks[i].hook;
        VirtualProtect(slot, 4, old, &old);
        n++;
    }
    return n;
}
