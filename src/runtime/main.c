/*
 * Worms Armageddon 3.8.1, statically recompiled: stage 1 host (Windows x86).
 *
 * wa_core.dll holds the runtime and the lifted code. wa_recomp.exe (src/stub)
 * owns 0x400000..0xD90000 and calls wa_core_main, which copies the user's own
 * WA.exe over that image, resolves its imports and runs the lifted entry point.
 *
 * Game dir: WA_DIR, else the Steam install. It must hold WA.exe 3.8.1 and its
 * data. Nothing from the game ships with this program.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "wa_runtime.h"

extern void xbe_entry_point(void);

#define DEFAULT_GAME_DIR "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Worms Armageddon"
#define WA_SIZE_OF_IMAGE 0x00584000u /* image spans 0x400000..0x984000 */

char g_wa_exe_path[MAX_PATH];

/* Path next to wa_recomp.exe (the build folder), for the log and crash dumps. */
void wa_side_path(char *out, size_t n, const char *name)
{
    char *slash;
    GetModuleFileNameA(NULL, out, (DWORD)n);
    slash = strrchr(out, '\\');
    if (slash && (size_t)(slash + 1 - out) + strlen(name) < n) strcpy(slash + 1, name);
    else lstrcpynA(out, name, (int)n);
}

/* The log goes to stderr and to wa_log.txt (the previous run's is kept as
 * wa_log.prev.txt): when the game dies, its console window closes with it. */
void wa_log(const char *fmt, ...)
{
    static FILE *f;
    static int tried;
    va_list ap;
    if (!tried) {
        char path[MAX_PATH], prev[MAX_PATH];
        tried = 1;
        wa_side_path(path, sizeof(path), "wa_log.txt");
        wa_side_path(prev, sizeof(prev), "wa_log.prev.txt");
        MoveFileExA(path, prev, MOVEFILE_REPLACE_EXISTING);
        f = fopen(path, "w");
    }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
    if (f) {
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fflush(f);
    }
}

static void die(const char *what)
{
    wa_log("[BOOT] %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

static uint8_t *read_file(const char *path, DWORD *size)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    uint8_t *buf;
    DWORD got = 0;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    *size = GetFileSize(f, NULL);
    buf = (uint8_t *)malloc(*size);
    if (!buf || !ReadFile(f, buf, *size, &got, NULL) || got != *size) { CloseHandle(f); return NULL; }
    CloseHandle(f);
    return buf;
}

/* Copy WA.exe over the stub's image at 0x400000 and resolve its imports. */
static void map_wa_image(const uint8_t *file, DWORD file_size)
{
    uint8_t *base = (uint8_t *)(uintptr_t)WA_IMAGE_BASE;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)file;
    const IMAGE_NT_HEADERS32 *nt;
    const IMAGE_SECTION_HEADER *sec;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    MEMORY_BASIC_INFORMATION mbi;
    DWORD old, i;

    if (file_size < 0x400 || dos->e_magic != IMAGE_DOS_SIGNATURE) die("WA.exe is not a PE file");
    nt = (const IMAGE_NT_HEADERS32 *)(file + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.ImageBase != WA_IMAGE_BASE ||
        nt->OptionalHeader.SizeOfImage != WA_SIZE_OF_IMAGE ||
        nt->OptionalHeader.AddressOfEntryPoint != 0x001D8B6Cu)
        die("this WA.exe is not the 3.8.1 build the code was lifted from");

    /* The stub's image must cover the whole range. */
    if (!VirtualQuery(base, &mbi, sizeof(mbi)) || mbi.AllocationBase != base ||
        (HMODULE)base != GetModuleHandleA(NULL))
        die("0x400000 is not the stub's image: run wa_recomp.exe");
    for (i = 0; i < WA_SIZE_OF_IMAGE; i += (DWORD)mbi.RegionSize) {
        if (!VirtualQuery(base + i, &mbi, sizeof(mbi)) || mbi.AllocationBase != base)
            die("the stub's image is smaller than WA.exe's");
        mbi.RegionSize -= (base + i) - (uint8_t *)mbi.BaseAddress;
    }

    if (!VirtualProtect(base, WA_SIZE_OF_IMAGE, PAGE_READWRITE, &old))
        die("cannot unprotect the stub's image");
    memset(base, 0, WA_SIZE_OF_IMAGE);
    memcpy(base, file, nt->OptionalHeader.SizeOfHeaders);
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        DWORD n = sec->SizeOfRawData;
        if (n > sec->Misc.VirtualSize && sec->Misc.VirtualSize) n = sec->Misc.VirtualSize;
        if (sec->PointerToRawData + n > file_size) die("WA.exe is truncated");
        memcpy(base + sec->VirtualAddress, file + sec->PointerToRawData, n);
    }

    /* Imports: the IAT is filled with real addresses, as the loader would. */
    imp = (IMAGE_IMPORT_DESCRIPTOR *)(base +
          nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; imp->Name; imp++) {
        const char *dll = (const char *)(base + imp->Name);
        HMODULE h = LoadLibraryA(dll);
        uint32_t *names = (uint32_t *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk
                                                                       : imp->FirstThunk));
        uint32_t *slots = (uint32_t *)(base + imp->FirstThunk);
        if (!h) { wa_log("[BOOT] cannot load %s\n", dll); die("import failed"); }
        for (; *names; names++, slots++) {
            FARPROC p;
            if (*names & 0x80000000u)
                p = GetProcAddress(h, (LPCSTR)(uintptr_t)(*names & 0xFFFFu));
            else
                p = GetProcAddress(h, (const char *)(base + *names + 2));
            if (!p) {
                wa_log("[BOOT] %s: missing import %s\n", dll, (*names & 0x80000000u) ? "(ordinal)" :
                       (const char *)(base + *names + 2));
                die("import failed");
            }
            *slots = (uint32_t)(uintptr_t)p;
        }
    }
}

__declspec(dllexport) void __cdecl wa_core_main(void)
{
    char dir[MAX_PATH];
    const char *env = getenv("WA_DIR");
    uint8_t *file;
    DWORD size = 0, old;

    setvbuf(stderr, NULL, _IONBF, 0);
    snprintf(dir, sizeof(dir), "%s", env ? env : DEFAULT_GAME_DIR);
    snprintf(g_wa_exe_path, sizeof(g_wa_exe_path), "%s\\WA.exe", dir);
    wa_log("[BOOT] Worms Armageddon recomp, stage 1. Game: %s\n", dir);

    if (!SetCurrentDirectoryA(dir)) die("cannot enter the game directory");
    SetDllDirectoryA(dir); /* LeadTools DLLs live beside WA.exe */

    file = read_file(g_wa_exe_path, &size);
    if (!file) die("cannot read WA.exe");
    wa_native_init();
    map_wa_image(file, size);
    free(file);
    wa_log("[BOOT] WA.exe mapped at 0x00400000, imports resolved, %d hooks\n", wa_install_hooks());

    /* Original machine code must never run: Windows calling into it faults
     * and the fault handler runs the lifted function instead. */
    if (!VirtualProtect((void *)(uintptr_t)WA_TEXT_LO, WA_TEXT_HI - WA_TEXT_LO, PAGE_READONLY, &old))
        die("cannot make WA.exe .text non-executable");

    if (!recomp_dispatch_init()) wa_log("[BOOT] flat dispatch table unavailable\n");

    wa_log("[BOOT] entering guest at 0x005D8B6C\n");
    wa_run_guest_entry(xbe_entry_point);
    wa_log("[BOOT] guest entry returned (eax %08X)\n", g_eax);
    ExitProcess(g_eax);
}
