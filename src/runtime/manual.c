/*
 * Hand-written overrides.
 *
 * recomp_lookup_manual: guest functions replaced by host code. Each must also
 * be listed in config/manual_functions.json, so the lifter leaves its body out
 * and routes direct calls here too.
 *
 * IAT hooks: WA.exe is a real loaded module, so the Windows loader filled its
 * IAT with real function addresses and lifted calls through it go straight to
 * Windows. A slot is hooked by writing a host function there: guest calls reach
 * it through the same native-call path as any API.
 */
#include <windows.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "wa_runtime.h"

recomp_func_t recomp_lookup_manual(uint32_t va)
{
    switch (va) {
    case 0x005646D0u: return wa_ai_start;   /* ai_coroutine.c */
    case 0x00564730u: return wa_ai_yield;
    case 0x00564760u: return wa_ai_resume;
    default: return NULL;
    }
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

/* The module at 0x400000 is the stub exe (wa_recomp.exe) carrying WA.exe's
 * image; the game must see the real WA.exe path to find its data. */
static int is_wa_module(HMODULE m)
{
    return !m || (uintptr_t)m == WA_IMAGE_BASE;
}

static DWORD WINAPI hk_GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD n)
{
    size_t len;
    if (!is_wa_module(m)) return GetModuleFileNameA(m, buf, n);
    len = strlen(g_wa_exe_path);
    if (!n) return 0;
    if (len >= n) {
        memcpy(buf, g_wa_exe_path, n - 1);
        buf[n - 1] = 0;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return n;
    }
    memcpy(buf, g_wa_exe_path, len + 1);
    return (DWORD)len;
}

static DWORD WINAPI hk_GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n)
{
    int len;
    if (!is_wa_module(m)) return GetModuleFileNameW(m, buf, n);
    if (!n) return 0;
    len = MultiByteToWideChar(CP_ACP, 0, g_wa_exe_path, -1, buf, (int)n);
    if (!len) { buf[n - 1] = 0; SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
    return (DWORD)(len - 1);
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

/* With the user's Options\LoadWormKitModules = 1 the game tries every wk*.dll
 * and shows a warning box for each refused one; read the option as 0 here
 * (hk_RegSetValueExA keeps the game from saving that 0 back). */
static int g_trace_gpa; /* WA_TRACE_GPA=1: log what the game looks up */
/* WA_RENDERER=n: read Options\Renderer as n for this run (never saved back). */
static int g_renderer_override = -1;

/* Values the recomp reads differently from the registry; never written back. */
static int option_override(LPCSTR name, DWORD *value)
{
    if (!name) return 0;
    if (!_stricmp(name, "LoadWormKitModules")) { *value = 0; return 1; }
    if (g_renderer_override >= 0 && !_stricmp(name, "Renderer")) {
        *value = (DWORD)g_renderer_override;
        return 1;
    }
    return 0;
}

static LONG WINAPI hk_RegQueryValueExA(HKEY key, LPCSTR name, LPDWORD reserved,
                                       LPDWORD type, LPBYTE data, LPDWORD size)
{
    DWORD forced;
    if (option_override(name, &forced)) {
        if (type) *type = REG_DWORD;
        if (data) {
            if (!size || *size < 4) { if (size) *size = 4; return ERROR_MORE_DATA; }
            *(DWORD *)data = forced;
        }
        if (size) *size = 4;
        return ERROR_SUCCESS;
    }
    {
        LONG r = RegQueryValueExA(key, name, reserved, type, data, size);
        if (g_trace_gpa && name && data && size && r == ERROR_SUCCESS)
            wa_log("[REG] %s type %lu size %lu: %.*s / 0x%08lX\n", name, type ? *type : 0,
                   *size, (int)*size, (const char *)data, *size >= 4 ? *(DWORD *)data : 0);
        else if (g_trace_gpa && name)
            wa_log("[REG] %s -> %ld\n", name, r);
        return r;
    }
}

/* The game writes all its options back when it closes; without this it stored
 * the 0 read above in the user's registry and switched WormKit off for the
 * original WA.exe too. */
static LONG WINAPI hk_RegSetValueExA(HKEY key, LPCSTR name, DWORD reserved, DWORD type,
                                     const BYTE *data, DWORD size)
{
    DWORD forced;
    if (option_override(name, &forced)) return ERROR_SUCCESS;
    return RegSetValueExA(key, name, reserved, type, data, size);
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

/* The Steam build loads steam_api.dll itself and calls
 * SteamAPI_RestartAppIfNecessary(217200). Started outside Steam, that asks
 * Steam to launch the original WA.exe and tells the caller to quit (boot 11
 * "exited cleanly" while Steam opened the real game). Answer "no restart". */
#define WA_STEAM_APP_ID "217200"

static int __cdecl hk_SteamAPI_RestartAppIfNecessary(uint32_t app_id)
{
    wa_log("[HOOK] SteamAPI_RestartAppIfNecessary(%u) -> false\n", app_id);
    return 0;
}


static FARPROC WINAPI hk_GetProcAddress(HMODULE m, LPCSTR name)
{
    if (g_trace_gpa) {
        char mod[MAX_PATH] = "?";
        GetModuleFileNameA(m, mod, sizeof(mod));
        if ((uintptr_t)name > 0xFFFF) wa_log("[GPA] %s!%s\n", strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod, name);
        else wa_log("[GPA] %s!#%u\n", strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod, (unsigned)(uintptr_t)name);
    }
    if ((uintptr_t)name > 0xFFFF && !strcmp(name, "SteamAPI_RestartAppIfNecessary"))
        return (FARPROC)hk_SteamAPI_RestartAppIfNecessary;
    return GetProcAddress(m, name);
}

/* A guest thread's stack holds the guest stack (WA_GUEST_STACK_SIZE) and the
 * host frames below it (native_call.c), so every thread the game creates gets
 * a large reservation; pages are committed only as they are used. */
#define WA_THREAD_STACK_RESERVE 0x00800000u

static HANDLE WINAPI hk_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T size,
                                     LPTHREAD_START_ROUTINE start, LPVOID param,
                                     DWORD flags, LPDWORD tid)
{
    (void)size;
    return CreateThread(sa, WA_THREAD_STACK_RESERVE, start, param,
                        flags | STACK_SIZE_PARAM_IS_A_RESERVATION, tid);
}

/* Test mode (WA_TEST_FOCUS=1): the game believes its window is in front, so
 * tests can drive it with posted input (tools/poke.ps1) while the user keeps
 * the real focus. WA ignores input while it is not the foreground window. */
static int g_test_focus;

static BOOL CALLBACK find_game_window(HWND h, LPARAM out)
{
    DWORD pid = 0;
    char cls[16];
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) &&
        GetClassNameA(h, cls, sizeof(cls)) && !strncmp(cls, "Afx:00400000", 12)) {
        *(HWND *)out = h;
        return FALSE;
    }
    return TRUE;
}

static HWND game_window(void)
{
    HWND h = NULL;
    EnumWindows(find_game_window, (LPARAM)&h);
    return h;
}

static HWND WINAPI hk_GetForegroundWindow(void)
{
    HWND h;
    if (g_test_focus && (h = game_window()) != NULL) return h;
    return GetForegroundWindow();
}

static HWND WINAPI hk_GetActiveWindow(void)
{
    HWND h;
    if (g_test_focus && (h = game_window()) != NULL) return h;
    return GetActiveWindow();
}

/* WA allows one instance: it creates the semaphore "Worms Armageddon" at
 * startup (0x004E7CF0) and quits when it already exists. The recomp uses its
 * own name, so it can run next to the original WA.exe (LAN cross-play tests
 * on one PC). */
static HANDLE WINAPI hk_CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max,
                                         LPCSTR name)
{
    if (name && !strcmp(name, "Worms Armageddon"))
        name = "Worms Armageddon (recomp)";
    return CreateSemaphoreA(sa, initial, max, name);
}

/* Test mode (WA_PLAYER_NAME=name): the recomp and the original share win.ini
 * (VirtualStore), so on one PC both would join a LAN game under the same name,
 * which the host refuses. Read NetSettings\PlayerName as this name and never
 * write it back. */
static const char *g_player_name;

static int is_player_name(LPCSTR app, LPCSTR key)
{
    return g_player_name && app && key && !_stricmp(app, "NetSettings") &&
           !_stricmp(key, "PlayerName");
}

static DWORD WINAPI hk_GetProfileStringA(LPCSTR app, LPCSTR key, LPCSTR def, LPSTR out,
                                         DWORD size)
{
    if (is_player_name(app, key) && out && size) {
        lstrcpynA(out, g_player_name, (int)size);
        return (DWORD)lstrlenA(out);
    }
    return GetProfileStringA(app, key, def, out, size);
}

static BOOL WINAPI hk_WriteProfileStringA(LPCSTR app, LPCSTR key, LPCSTR value)
{
    if (is_player_name(app, key)) return TRUE;
    return WriteProfileStringA(app, key, value);
}

static const struct { const char *dll, *fn; void *hook; } g_hooks[] = {
    { "KERNEL32.dll", "GetProfileStringA", (void *)hk_GetProfileStringA },
    { "KERNEL32.dll", "WriteProfileStringA", (void *)hk_WriteProfileStringA },
    { "KERNEL32.dll", "CreateSemaphoreA", (void *)hk_CreateSemaphoreA },
    { "USER32.dll", "GetForegroundWindow", (void *)hk_GetForegroundWindow },
    { "USER32.dll", "GetActiveWindow", (void *)hk_GetActiveWindow },
    { "KERNEL32.dll", "GetProcAddress", (void *)hk_GetProcAddress },
    { "KERNEL32.dll", "CreateThread", (void *)hk_CreateThread },
    { "ADVAPI32.dll", "RegQueryValueExA", (void *)hk_RegQueryValueExA },
    { "ADVAPI32.dll", "RegSetValueExA", (void *)hk_RegSetValueExA },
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
    /* What Steam sets for a game it launches; SteamAPI_Init reads the app id
     * from it when there is no steam_appid.txt. */
    SetEnvironmentVariableA("SteamAppId", WA_STEAM_APP_ID);
    SetEnvironmentVariableA("SteamGameId", WA_STEAM_APP_ID);
    g_trace_gpa = getenv("WA_TRACE_GPA") && atoi(getenv("WA_TRACE_GPA"));
    g_player_name = getenv("WA_PLAYER_NAME");
    if (g_player_name) wa_log("[HOOK] LAN player name forced for this run\n");
    if (getenv("WA_RENDERER")) {
        g_renderer_override = atoi(getenv("WA_RENDERER"));
        wa_log("[HOOK] renderer forced to %d for this run\n", g_renderer_override);
    }
    g_test_focus = getenv("WA_TEST_FOCUS") && atoi(getenv("WA_TEST_FOCUS"));
    if (g_test_focus) wa_log("[HOOK] test mode: the game window always counts as foreground\n");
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
