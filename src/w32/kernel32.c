/*
 * KERNEL32: process, memory, heaps, TLS, synchronisation, time, modules.
 * Files, profiles and console live in kernel32_file.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "w32.h"

/* ------------------------------------------------------------------ */
/* Process                                                             */
/* ------------------------------------------------------------------ */

#define FAKE_PID 0x1000u
#define PSEUDO_PROCESS 0xFFFFFFFFu
#define PSEUDO_THREAD  0xFFFFFFFEu

char g_command_line[1024] = "\"" WA_GUEST_ROOT "\\WA.exe\"";
static uint32_t g_cmdline_va, g_cmdline_w_va;

void port_flush_settings(void);

W32(ExitProcess)
{
    port_log("[K32] ExitProcess(%u)\n", ARG(0));
    port_flush_settings();
    exit((int)ARG(0));
}
W32(TerminateProcess)
{
    port_log("[K32] TerminateProcess(%u)\n", ARG(1));
    port_flush_settings();
    exit((int)ARG(1));
}
W32(GetCurrentProcess) { RET(0, PSEUDO_PROCESS); }
W32(GetCurrentProcessId) { RET(0, FAKE_PID); }
W32(GetCurrentThread) { RET(0, PSEUDO_THREAD); }
W32(GetCurrentThreadId) { RET(0, MEM32(g_fs_base + TIB_TID)); }
W32(GetCommandLineA)
{
    if (!g_cmdline_va) g_cmdline_va = guest_strdup(g_command_line);
    RET(0, g_cmdline_va);
}
W32(GetCommandLineW)
{
    if (!g_cmdline_w_va) {
        uint32_t n = (uint32_t)strlen(g_command_line) + 1;
        g_cmdline_w_va = guest_static_alloc(n * 2);
        w32_a2w(g_command_line, g_cmdline_w_va, n);
    }
    RET(0, g_cmdline_w_va);
}
W32(GetStartupInfoA)
{
    uint8_t *si = (uint8_t *)ARGP(0);
    memset(si, 0, 0x44);
    *(uint32_t *)si = 0x44;
    RET(1, 0);
}
W32(GetVersion)
{
    /* Windows 10 as WA.exe sees it with its manifest: build << 16 | minor << 8 | major. */
    RET(0, (19045u << 16) | (0u << 8) | 10u);
}
W32(GetVersionExA)
{
    uint8_t *v = (uint8_t *)ARGP(0);
    uint32_t size = *(uint32_t *)v;
    memset(v + 4, 0, size - 4);
    *(uint32_t *)(v + 4) = 10;       /* major */
    *(uint32_t *)(v + 8) = 0;        /* minor */
    *(uint32_t *)(v + 12) = 19045;   /* build */
    *(uint32_t *)(v + 16) = 2;       /* VER_PLATFORM_WIN32_NT */
    if (size >= 0x9C) *(uint16_t *)(v + 0x9A) = 1;   /* wProductType: workstation */
    RET(1, 1);
}
W32(SetErrorMode) { RET(1, 0); }
W32(SetUnhandledExceptionFilter) { RET(1, 0); }
W32(UnhandledExceptionFilter)
{
    port_fatal("[K32] UnhandledExceptionFilter(0x%08X) from 0x%08X\n", ARG(0), MEM32(g_esp));
}
W32(IsDebuggerPresent) { RET(0, 0); }
/* SSE2 is hidden from the guest (see cpu.c), so report no processor features. */
W32(IsProcessorFeaturePresent) { RET(1, 0); }
W32(OutputDebugStringA) { port_log("[DBG] %s", ARGS(0)); RET(1, 0); }
W32(RaiseException)
{
    /* Diagnostics until guest SEH dispatch exists: the C++ type thrown and the
       code addresses on the stack (callers, most recent first). */
    if (ARG(0) == 0xE06D7363u && ARG(2) >= 3 && ARG(3)) {
        uint32_t ti = MEM32(ARG(3) + 8), cta, i, n;
        if (ti && (cta = MEM32(ti + 12)) != 0) {
            n = MEM32(cta);
            for (i = 0; i < n && i < 4; i++) {
                uint32_t ct = MEM32(cta + 4 + 4 * i), td = ct ? MEM32(ct + 4) : 0;
                if (td) port_log("[K32] C++ throw: type %s (object 0x%08X)\n", GSTR(td + 8), MEM32(ARG(3) + 4));
            }
        }
    }
    {
        uint32_t p, shown = 0;
        for (p = g_esp; p < g_esp + 0x800 && shown < 24; p += 4) {
            uint32_t v = MEM32(p);
            if (v >= 0x401000u && v < 0x400000u + pe_image_size()) {
                port_log("[K32]   stack %08X: %08X\n", p, v);
                shown++;
            }
        }
    }
    port_fatal("[K32] RaiseException(0x%08X, flags %u, %u args at 0x%08X) from 0x%08X\n",
               ARG(0), ARG(1), ARG(2), ARG(3), MEM32(g_esp));
}
W32(RtlUnwind)
{
    port_fatal("[K32] RtlUnwind(frame 0x%08X, target 0x%08X) from 0x%08X\n", ARG(0), ARG(1),
               MEM32(g_esp));
}
W32(GetSystemInfo)
{
    uint8_t *si = (uint8_t *)ARGP(0);
    memset(si, 0, 36);
    *(uint32_t *)(si + 4) = 0x1000;          /* page size */
    *(uint32_t *)(si + 8) = 0x00010000;      /* lowest address */
    *(uint32_t *)(si + 12) = 0x7FFEFFFF;     /* highest address */
    *(uint32_t *)(si + 16) = 0xF;            /* active processor mask */
    *(uint32_t *)(si + 20) = 4;              /* processors */
    *(uint32_t *)(si + 24) = 586;            /* PROCESSOR_INTEL_PENTIUM */
    *(uint32_t *)(si + 28) = 0x10000;        /* allocation granularity */
    *(uint16_t *)(si + 32) = 6;              /* level */
    RET(1, 0);
}
W32(GlobalMemoryStatus)
{
    uint8_t *ms = (uint8_t *)ARGP(0);
    uint32_t *f = (uint32_t *)ms;
    f[0] = 32;
    f[1] = 30;                     /* memory load % */
    f[2] = 0x7FFFFFFF; f[3] = 0x60000000;
    f[4] = 0x7FFFFFFF; f[5] = 0x60000000;
    f[6] = 0x7FFE0000; f[7] = 0x70000000;
    RET(1, 0);
}

/* ---- environment ---- */
#define ENV_MAX 64
static char *g_env[ENV_MAX];

static int env_find(const char *name)
{
    size_t n = strlen(name);
    int i;
    for (i = 0; i < ENV_MAX; i++)
        if (g_env[i] && !SDL_strncasecmp(g_env[i], name, n) && g_env[i][n] == '=') return i;
    return -1;
}

static void env_set(const char *name, const char *value)
{
    int i = env_find(name);
    if (i >= 0) { free(g_env[i]); g_env[i] = NULL; }
    if (!value) return;
    for (i = 0; i < ENV_MAX; i++)
        if (!g_env[i]) {
            size_t n = strlen(name) + strlen(value) + 2;
            g_env[i] = (char *)malloc(n);
            snprintf(g_env[i], n, "%s=%s", name, value);
            return;
        }
}

void w32_env_init(void)
{
    env_set("SystemRoot", "C:\\WINDOWS");
    env_set("windir", "C:\\WINDOWS");
    env_set("TEMP", WA_GUEST_ROOT "\\Temp");
    env_set("TMP", WA_GUEST_ROOT "\\Temp");
}

static uint32_t env_block(int wide)
{
    size_t total = 1;
    uint32_t va, p;
    int i;
    for (i = 0; i < ENV_MAX; i++) if (g_env[i]) total += strlen(g_env[i]) + 1;
    va = guest_malloc((uint32_t)(total * (wide ? 2 : 1)), 1);
    p = va;
    for (i = 0; i < ENV_MAX; i++)
        if (g_env[i]) {
            uint32_t n = (uint32_t)strlen(g_env[i]) + 1;
            if (wide) { w32_a2w(g_env[i], p, n); p += n * 2; }
            else { memcpy(G2H(p), g_env[i], n); p += n; }
        }
    return va;
}

W32(GetEnvironmentStrings) { RET(0, env_block(0)); }
W32(GetEnvironmentStringsW) { RET(0, env_block(1)); }
W32(FreeEnvironmentStringsA) { guest_free(ARG(0)); RET(1, 1); }
W32(FreeEnvironmentStringsW) { guest_free(ARG(0)); RET(1, 1); }
W32(SetEnvironmentVariableA)
{
    env_set(ARGS(0), ARG(1) ? ARGS(1) : NULL);
    RET(2, 1);
}
W32(GetEnvironmentVariableA)
{
    int i = env_find(ARGS(0));
    const char *v;
    uint32_t n;
    if (i < 0) { set_last_error(203); RET(3, 0); }   /* ERROR_ENVVAR_NOT_FOUND */
    v = strchr(g_env[i], '=') + 1;
    n = (uint32_t)strlen(v);
    if (n + 1 > ARG(2)) RET(3, n + 1);
    memcpy(ARGP(1), v, n + 1);
    RET(3, n);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

#define HEAP_ZERO_MEMORY            0x08u
#define HEAP_REALLOC_IN_PLACE_ONLY  0x10u
static uint32_t g_process_heap;

uint32_t w32_process_heap(void)
{
    if (!g_process_heap) g_process_heap = guest_static_alloc(16);
    return g_process_heap;
}

W32(GetProcessHeap) { RET(0, w32_process_heap()); }
W32(HeapCreate) { RET(3, guest_static_alloc(16)); }
W32(HeapDestroy) { RET(1, 1); }
W32(HeapAlloc)
{
    uint32_t p = guest_malloc(ARG(2), (ARG(1) & HEAP_ZERO_MEMORY) != 0);
    if (!p) {
        port_log("[K32] HeapAlloc(%u bytes) failed (caller %08X)\n", ARG(2), MEM32(g_esp));
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    }
    RET(3, p);
}
W32(HeapFree) { guest_free(ARG(2)); RET(3, 1); }
W32(HeapReAlloc)
{
    uint32_t p = guest_realloc(ARG(2), ARG(3), (ARG(1) & HEAP_ZERO_MEMORY) != 0,
                               (ARG(1) & HEAP_REALLOC_IN_PLACE_ONLY) != 0);
    RET(4, p);
}
W32(HeapSize) { RET(3, guest_msize(ARG(2))); }
W32(HeapValidate) { RET(3, 1); }

#define GMEM_ZEROINIT 0x40u
W32(GlobalAlloc) { RET(2, guest_malloc(ARG(1) ? ARG(1) : 1, (ARG(0) & GMEM_ZEROINIT) != 0)); }
W32(GlobalReAlloc) { RET(3, guest_realloc(ARG(0), ARG(1), (ARG(2) & GMEM_ZEROINIT) != 0, 0)); }
W32(GlobalFree) { guest_free(ARG(0)); RET(1, 0); }
W32(GlobalLock) { RET(1, ARG(0)); }
W32(GlobalUnlock) { RET(1, 0); }
W32(GlobalHandle) { RET(1, ARG(0)); }
W32(GlobalFlags) { RET(1, 0); }
W32(GlobalSize) { RET(1, guest_msize(ARG(0))); }
W32(LocalAlloc) { RET(2, guest_malloc(ARG(1) ? ARG(1) : 1, (ARG(0) & GMEM_ZEROINIT) != 0)); }
W32(LocalReAlloc) { RET(3, guest_realloc(ARG(0), ARG(1), (ARG(2) & GMEM_ZEROINIT) != 0, 0)); }
W32(LocalFree) { guest_free(ARG(0)); RET(1, 0); }

/* Global atoms share USER32's name table (user32.c). "#123" is the integer atom 123. */
uint32_t user_register_name(const char *name);
uint32_t user_find_name(const char *name);
const char *user_atom_name(uint32_t atom);

static int int_atom(uint32_t p, uint32_t *atom)
{
    const char *s;
    if (p <= 0xFFFF) { *atom = p; return 1; }
    s = GSTR(p);
    if (s[0] == '#') { *atom = (uint32_t)strtoul(s + 1, NULL, 10) & 0xFFFF; return 1; }
    return 0;
}
W32(GlobalAddAtomA) { uint32_t a; RET(1, int_atom(ARG(0), &a) ? a : user_register_name(ARGS(0))); }
W32(GlobalFindAtomA)
{
    uint32_t a;
    if (int_atom(ARG(0), &a)) RET(1, a);
    a = user_find_name(ARGS(0));
    if (!a) set_last_error(2);
    RET(1, a);
}
W32(GlobalDeleteAtom) { RET(1, 0); }
W32(GlobalGetAtomNameA)
{
    const char *n = user_atom_name(ARG(0));
    char num[8];
    uint32_t L;
    if (!n) {
        if (ARG(0) >= 0xC000u || !ARG(0)) { set_last_error(87); RET(3, 0); }
        snprintf(num, sizeof(num), "#%u", ARG(0));
        n = num;
    }
    L = (uint32_t)strlen(n);
    if (!ARG(2)) RET(3, 0);
    if (L >= ARG(2)) L = ARG(2) - 1;
    memcpy(ARGP(1), n, L);
    MEM8(ARG(1) + L) = 0;
    RET(3, L);
}

/* Toolhelp: there is no process or module list to walk here; the snapshot fails as on a
   system that refuses it (INVALID_HANDLE_VALUE, ERROR_ACCESS_DENIED). */
W32(CreateToolhelp32Snapshot)
{
    port_log("[K32] CreateToolhelp32Snapshot(flags %X, pid %X): refused\n", ARG(0), ARG(1));
    set_last_error(5);
    RET(2, 0xFFFFFFFFu);
}
W32(Module32First) { set_last_error(18); RET(2, 0); }      /* ERROR_NO_MORE_FILES */
W32(Module32Next) { set_last_error(18); RET(2, 0); }
W32(Process32First) { set_last_error(18); RET(2, 0); }
W32(Process32Next) { set_last_error(18); RET(2, 0); }

/* FormatMessageA: system messages only, as "Error 0xNNNNNNNN." (no message tables here). */
W32(FormatMessageA)
{
    uint32_t flags = ARG(0), code = ARG(2), buf = ARG(4), size = ARG(5), p;
    char text[64];
    uint32_t n;
    if (!(flags & 0x1000u)) {
        port_log("[K32] FormatMessageA flags %X: only FROM_SYSTEM is done\n", flags);
        set_last_error(87);
        RET(7, 0);
    }
    n = (uint32_t)snprintf(text, sizeof(text), "Error 0x%08X.\r\n", code);
    if (flags & 0x100u) {                                   /* ALLOCATE_BUFFER */
        p = guest_malloc(SDL_max(n + 1, size), 0);
        MEM32(buf) = p;
    } else {
        if (size < n + 1) { set_last_error(122); RET(7, 0); }
        p = buf;
    }
    memcpy(G2H(p), text, n + 1);
    RET(7, n);
}

W32(VirtualAlloc)
{
    uint32_t p = guest_vm_alloc(ARG(0), ARG(1), ARG(2) & (GMEM_RESERVE | GMEM_COMMIT));
    if (!p) set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    RET(4, p);
}
W32(VirtualFree)
{
    /* MEM_DECOMMIT (0x4000) keeps the reservation: nothing to do for us. */
    if (ARG(2) & 0x8000u) RET(3, guest_vm_free(ARG(0)));
    RET(3, 1);
}
W32(VirtualQuery)
{
    uint8_t *mbi = (uint8_t *)ARGP(1);
    uint32_t size, base = guest_vm_region(ARG(0), &size);
    memset(mbi, 0, 28);
    if (base) {
        *(uint32_t *)(mbi + 0) = ARG(0) & ~0xFFFu;      /* BaseAddress */
        *(uint32_t *)(mbi + 4) = base;                   /* AllocationBase */
        *(uint32_t *)(mbi + 8) = 0x04;                   /* PAGE_READWRITE */
        *(uint32_t *)(mbi + 12) = base + size - (ARG(0) & ~0xFFFu);
        *(uint32_t *)(mbi + 16) = 0x1000;                /* MEM_COMMIT */
        *(uint32_t *)(mbi + 20) = 0x04;
        *(uint32_t *)(mbi + 24) = 0x20000;               /* MEM_PRIVATE */
    } else {
        *(uint32_t *)(mbi + 0) = ARG(0) & ~0xFFFu;
        *(uint32_t *)(mbi + 12) = 0x10000;
        *(uint32_t *)(mbi + 16) = 0x10000;               /* MEM_FREE */
        *(uint32_t *)(mbi + 20) = 0x01;
    }
    RET(3, 28);
}

/* ------------------------------------------------------------------ */
/* TLS / FLS: slots in the guest TIB                                   */
/* ------------------------------------------------------------------ */

static SDL_AtomicInt g_tls_used[TLS_SLOTS], g_fls_used[TLS_SLOTS];

static uint32_t slot_alloc(SDL_AtomicInt *used)
{
    int i;
    for (i = 0; i < TLS_SLOTS; i++)
        if (SDL_CompareAndSwapAtomicInt(&used[i], 0, 1)) return (uint32_t)i;
    return 0xFFFFFFFFu;
}

W32(TlsAlloc) { RET(0, slot_alloc(g_tls_used)); }
W32(TlsFree) { if (ARG(0) < TLS_SLOTS) SDL_SetAtomicInt(&g_tls_used[ARG(0)], 0); RET(1, 1); }
W32(TlsGetValue)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) { set_last_error(ERROR_INVALID_PARAMETER); RET(1, 0); }
    set_last_error(0);
    RET(1, MEM32(g_fs_base + TIB_TLS_SLOTS + 4 * i));
}
W32(TlsSetValue)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) RET(2, 0);
    MEM32(g_fs_base + TIB_TLS_SLOTS + 4 * i) = ARG(1);
    RET(2, 1);
}
W32(FlsAlloc) { RET(1, slot_alloc(g_fls_used)); }
W32(FlsFree) { if (ARG(0) < TLS_SLOTS) SDL_SetAtomicInt(&g_fls_used[ARG(0)], 0); RET(1, 1); }
W32(FlsGetValue)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) RET(1, 0);
    RET(1, MEM32(g_fs_base + TIB_FLS_SLOTS + 4 * i));
}
W32(FlsSetValue)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) RET(2, 0);
    MEM32(g_fs_base + TIB_FLS_SLOTS + 4 * i) = ARG(1);
    RET(2, 1);
}
W32(EncodePointer) { RET(1, ARG(0)); }
W32(DecodePointer) { RET(1, ARG(0)); }

W32(GetLastError) { RET(0, MEM32(g_fs_base + TIB_LAST_ERROR)); }
W32(SetLastError) { set_last_error(ARG(0)); RET(1, 0); }

/* ------------------------------------------------------------------ */
/* Synchronisation                                                     */
/* ------------------------------------------------------------------ */

/* A CRITICAL_SECTION (24 bytes) is ours to lay out: +0x10 (LockSemaphore)
 * holds the index + 1 of a host recursive mutex. */
#define CS_MAX 4096
static SDL_Mutex *g_cs[CS_MAX];
static SDL_AtomicInt g_cs_next;
static SDL_Mutex *g_cs_init_lock;

static SDL_Mutex *cs_mutex(uint32_t cs)
{
    uint32_t idx = MEM32(cs + 0x10);
    if (!idx || idx > CS_MAX || !g_cs[idx - 1]) {
        if (!g_cs_init_lock) g_cs_init_lock = SDL_CreateMutex();
        SDL_LockMutex(g_cs_init_lock);
        idx = MEM32(cs + 0x10);
        if (!idx || idx > CS_MAX || !g_cs[idx - 1]) {
            int i = SDL_AddAtomicInt(&g_cs_next, 1);
            if (i >= CS_MAX) port_fatal("[K32] too many critical sections\n");
            g_cs[i] = SDL_CreateMutex();
            idx = (uint32_t)i + 1;
            MEM32(cs + 0x10) = idx;
        }
        SDL_UnlockMutex(g_cs_init_lock);
    }
    return g_cs[idx - 1];
}

static void cs_init(uint32_t cs)
{
    memset(G2H(cs), 0, 24);
    MEM32(cs + 4) = 0xFFFFFFFFu;   /* LockCount, as Windows initialises it */
    cs_mutex(cs);
}

W32(InitializeCriticalSection) { cs_init(ARG(0)); RET(1, 0); }
W32(InitializeCriticalSectionAndSpinCount) { cs_init(ARG(0)); RET(2, 1); }
W32(DeleteCriticalSection) { RET(1, 0); }   /* mutexes are reused by address */
W32(EnterCriticalSection) { SDL_LockMutex(cs_mutex(ARG(0))); RET(1, 0); }
W32(LeaveCriticalSection) { SDL_UnlockMutex(cs_mutex(ARG(0))); RET(1, 0); }
W32(TryEnterCriticalSection) { RET(1, SDL_TryLockMutex(cs_mutex(ARG(0))) ? 1 : 0); }

W32(InterlockedIncrement)
{
    RET(1, RECOMP_ATOMIC_ADD32(G2H(ARG(0)), 1) + 1);
}
W32(InterlockedDecrement)
{
    RET(1, RECOMP_ATOMIC_ADD32(G2H(ARG(0)), (uint32_t)-1) - 1);
}
W32(InterlockedExchange)
{
    volatile uint32_t *p = (volatile uint32_t *)ARGP(0);
    RET(2, __atomic_exchange_n(p, ARG(1), __ATOMIC_SEQ_CST));
}
W32(InterlockedCompareExchange)
{
    RET(3, RECOMP_ATOMIC_CAS32(ARGP(0), ARG(2), ARG(1)));
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

/* FILETIME: 100 ns since 1601-01-01; SDL_Time: ns since 1970-01-01. */
#define FT_EPOCH_DIFF 116444736000000000ull

static uint64_t now_filetime(void)
{
    SDL_Time t = 0;
    SDL_GetCurrentTime(&t);
    return (uint64_t)(t / 100) + FT_EPOCH_DIFF;
}

static void put_systemtime(uint32_t va, const SDL_DateTime *dt)
{
    uint16_t *st = (uint16_t *)G2H(va);
    st[0] = (uint16_t)dt->year; st[1] = (uint16_t)dt->month; st[2] = (uint16_t)dt->day_of_week;
    st[3] = (uint16_t)dt->day; st[4] = (uint16_t)dt->hour; st[5] = (uint16_t)dt->minute;
    st[6] = (uint16_t)dt->second; st[7] = (uint16_t)(dt->nanosecond / 1000000);
}

W32(GetTickCount) { RET(0, (uint32_t)SDL_GetTicks()); }
W32(QueryPerformanceCounter)
{
    *(uint64_t *)ARGP(0) = SDL_GetPerformanceCounter();
    RET(1, 1);
}
W32(QueryPerformanceFrequency)
{
    *(uint64_t *)ARGP(0) = SDL_GetPerformanceFrequency();
    RET(1, 1);
}
W32(GetSystemTimeAsFileTime)
{
    *(uint64_t *)ARGP(0) = now_filetime();
    RET(1, 0);
}
W32(GetLocalTime)
{
    SDL_Time t = 0;
    SDL_DateTime dt;
    SDL_GetCurrentTime(&t);
    SDL_TimeToDateTime(t, &dt, true);
    put_systemtime(ARG(0), &dt);
    RET(1, 0);
}
W32(GetSystemTime)
{
    SDL_Time t = 0;
    SDL_DateTime dt;
    SDL_GetCurrentTime(&t);
    SDL_TimeToDateTime(t, &dt, false);
    put_systemtime(ARG(0), &dt);
    RET(1, 0);
}
W32(GetTimeZoneInformation)
{
    SDL_Time t = 0;
    SDL_DateTime dt;
    uint8_t *tz = (uint8_t *)ARGP(0);
    SDL_GetCurrentTime(&t);
    SDL_TimeToDateTime(t, &dt, true);
    memset(tz, 0, 172);
    *(int32_t *)tz = -dt.utc_offset / 60;          /* Bias, minutes: UTC = local + bias */
    RET(1, 0);                                     /* TIME_ZONE_ID_UNKNOWN */
}
W32(FileTimeToLocalFileTime)
{
    SDL_Time t = 0;
    SDL_DateTime dt;
    SDL_GetCurrentTime(&t);
    SDL_TimeToDateTime(t, &dt, true);
    *(uint64_t *)ARGP(1) = *(uint64_t *)ARGP(0) + (int64_t)dt.utc_offset * 10000000ll;
    RET(2, 1);
}
W32(FileTimeToSystemTime)
{
    uint64_t ft = *(uint64_t *)ARGP(0);
    SDL_DateTime dt;
    SDL_Time t = (SDL_Time)((ft - FT_EPOCH_DIFF) * 100);
    SDL_TimeToDateTime(t, &dt, false);
    put_systemtime(ARG(1), &dt);
    RET(2, 1);
}
W32(FileTimeToDosDateTime)
{
    uint64_t ft = *(uint64_t *)ARGP(0);
    SDL_DateTime dt;
    SDL_TimeToDateTime((SDL_Time)((ft - FT_EPOCH_DIFF) * 100), &dt, false);
    *(uint16_t *)ARGP(1) = (uint16_t)(((dt.year - 1980) << 9) | (dt.month << 5) | dt.day);
    *(uint16_t *)ARGP(2) = (uint16_t)((dt.hour << 11) | (dt.minute << 5) | (dt.second / 2));
    RET(3, 1);
}
W32(Sleep) { SDL_Delay(ARG(0)); RET(1, 0); }
W32(MulDiv)
{
    int64_t r;
    if (!ARG(2)) RET(3, (uint32_t)-1);
    r = (int64_t)(int32_t)ARG(0) * (int32_t)ARG(1);
    /* Rounded to nearest, halves away from zero, as Windows does. */
    r = (r >= 0) == ((int32_t)ARG(2) >= 0) ? (r + (int32_t)ARG(2) / 2) / (int32_t)ARG(2)
                                           : (r - (int32_t)ARG(2) / 2) / (int32_t)ARG(2);
    RET(3, (uint32_t)(int32_t)r);
}

/* ------------------------------------------------------------------ */
/* Modules                                                             */
/* ------------------------------------------------------------------ */

/* Our DLLs need a handle that GetProcAddress can turn back into a name, and
 * code that peeks at a module's headers must find some. Each module we hand out
 * gets 64 KB of guest memory with a minimal MZ/PE header. */
#define MOD_MAX 48
static struct { char name[32]; uint32_t base; } g_mods[MOD_MAX];
static int g_nmods;

static void dll_name(const char *in, char *out, size_t n)
{
    const char *s = strrchr(in, '\\'), *t = strrchr(in, '/');
    size_t i;
    if (t && (!s || t > s)) s = t;
    s = s ? s + 1 : in;
    for (i = 0; i + 1 < n && s[i]; i++) out[i] = (char)SDL_tolower((unsigned char)s[i]);
    out[i] = 0;
    if (!strchr(out, '.') && i + 4 < n) strcat(out, ".dll");
}

static uint32_t module_handle(const char *dll)
{
    int i;
    uint8_t *h;
    for (i = 0; i < g_nmods; i++) if (!strcmp(g_mods[i].name, dll)) return g_mods[i].base;
    if (g_nmods >= MOD_MAX) port_fatal("[K32] too many modules\n");
    i = g_nmods++;
    snprintf(g_mods[i].name, sizeof(g_mods[i].name), "%s", dll);
    g_mods[i].base = guest_vm_alloc(0, 0x10000, GMEM_RESERVE | GMEM_COMMIT);
    h = (uint8_t *)G2H(g_mods[i].base);
    h[0] = 'M'; h[1] = 'Z';
    *(uint32_t *)(h + 0x3C) = 0x80;
    *(uint32_t *)(h + 0x80) = 0x4550;
    *(uint16_t *)(h + 0x84) = 0x14C;
    return g_mods[i].base;
}

static const char *module_name_of(uint32_t base)
{
    int i;
    for (i = 0; i < g_nmods; i++) if (g_mods[i].base == base) return g_mods[i].name;
    return NULL;
}

/* DLLs that exist for the game: ours, plus system ones it only probes. */
static int dll_available(const char *dll)
{
    static const char *const absent[] = {
        "lfcmp10n.dll", "wkSuperFrontend.dll", NULL
    };
    int i;
    if (!strncmp(dll, "wk", 2)) return 0;
    for (i = 0; absent[i]; i++) if (!SDL_strcasecmp(dll, absent[i])) return 0;
    return bridge_module_known(dll);
}

W32(GetModuleHandleA)
{
    char dll[32];
    if (!ARG(0)) RET(1, WA_IMAGE_BASE);
    dll_name(ARGS(0), dll, sizeof(dll));
    if (!dll_available(dll)) { set_last_error(ERROR_MOD_NOT_FOUND); RET(1, 0); }
    RET(1, module_handle(dll));
}
W32(GetModuleHandleW)
{
    char a[260], dll[32];
    if (!ARG(0)) RET(1, WA_IMAGE_BASE);
    w32_w2a(ARG(0), a, sizeof(a));
    dll_name(a, dll, sizeof(dll));
    if (!dll_available(dll)) { set_last_error(ERROR_MOD_NOT_FOUND); RET(1, 0); }
    RET(1, module_handle(dll));
}
W32(LoadLibraryA)
{
    char dll[32];
    dll_name(ARGS(0), dll, sizeof(dll));
    if (!dll_available(dll)) {
        port_log("[K32] LoadLibraryA(%s): not available\n", ARGS(0));
        set_last_error(ERROR_MOD_NOT_FOUND);
        RET(1, 0);
    }
    RET(1, module_handle(dll));
}
W32(LoadLibraryExA)
{
    char dll[32];
    dll_name(ARGS(0), dll, sizeof(dll));
    if (!dll_available(dll)) { set_last_error(ERROR_MOD_NOT_FOUND); RET(3, 0); }
    RET(3, module_handle(dll));
}
W32(FreeLibrary) { RET(1, 1); }
W32(GetProcAddress)
{
    const char *dll = module_name_of(ARG(0));
    uint32_t name = ARG(1);
    if (!dll) {
        port_log("[K32] GetProcAddress on unknown module 0x%08X\n", ARG(0));
        set_last_error(ERROR_PROC_NOT_FOUND);
        RET(2, 0);
    }
    /* Only names we list exist: the game probes for optional functions
     * (FlsAlloc, wine_get_version...) and must see the absent ones as absent. */
    if (name <= 0xFFFF ? !bridge_has_export(dll, NULL, (uint16_t)name)
                       : !bridge_has_export(dll, GSTR(name), 0)) {
        if (name <= 0xFFFF) port_log("[K32] GetProcAddress(%s, #%u): not provided\n", dll, name);
        else port_log("[K32] GetProcAddress(%s, %s): not provided\n", dll, GSTR(name));
        set_last_error(ERROR_PROC_NOT_FOUND);
        RET(2, 0);
    }
    RET(2, name <= 0xFFFF ? bridge_for(dll, NULL, (uint16_t)name) : bridge_for(dll, GSTR(name), 0));
}

/* The game's own path, as it must see it. */
#define GUEST_EXE WA_GUEST_ROOT "\\WA.exe"

W32(GetModuleFileNameA)
{
    const char *path = GUEST_EXE;
    char buf[300];
    uint32_t n;
    if (ARG(0) && ARG(0) != WA_IMAGE_BASE) {
        const char *dll = module_name_of(ARG(0));
        snprintf(buf, sizeof(buf), "C:\\WINDOWS\\system32\\%s", dll ? dll : "unknown.dll");
        path = buf;
    }
    n = (uint32_t)strlen(path);
    if (n >= ARG(2)) {
        memcpy(ARGP(1), path, ARG(2));
        if (ARG(2)) ((char *)ARGP(1))[ARG(2) - 1] = 0;
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        RET(3, ARG(2));
    }
    memcpy(ARGP(1), path, n + 1);
    RET(3, n);
}
W32(GetModuleFileNameW)
{
    const char *path = GUEST_EXE;
    uint32_t n = (uint32_t)strlen(path);
    if (n >= ARG(2)) RET(3, 0);
    RET(3, w32_a2w(path, ARG(1), ARG(2)));
}

/* ---- resources ---- */
W32(FindResourceA)
{
    uint32_t size, data = pe_find_resource(ARG(2), ARG(1), 0, &size);
    if (ARG(0) && ARG(0) != WA_IMAGE_BASE) RET(3, 0);
    if (!data) { set_last_error(1813); RET(3, 0); }   /* ERROR_RESOURCE_TYPE_NOT_FOUND */
    {
        /* HRSRC: two words (data, size) in guest memory. */
        uint32_t h = guest_malloc(8, 0);
        MEM32(h) = data;
        MEM32(h + 4) = size;
        RET(3, h);
    }
}
W32(LoadResource) { RET(2, ARG(1) ? MEM32(ARG(1)) : 0); }
W32(LockResource) { RET(1, ARG(0)); }
W32(SizeofResource) { RET(2, ARG(1) ? MEM32(ARG(1) + 4) : 0); }
W32(FreeResource) { RET(1, 0); }

/* ------------------------------------------------------------------ */
/* Locale and code pages (Windows-1252, pt-BR as on the user's PC)     */
/* ------------------------------------------------------------------ */

#define USER_LCID 0x0416u

W32(GetACP) { RET(0, 1252); }
W32(GetOEMCP) { RET(0, 850); }
W32(IsValidCodePage) { RET(1, ARG(0) == 1252 || ARG(0) == 850 || ARG(0) == 437 || ARG(0) == 65001); }
W32(GetCPInfo)
{
    uint8_t *ci = (uint8_t *)ARGP(1);
    memset(ci, 0, 20);
    *(uint32_t *)ci = 1;          /* MaxCharSize */
    ci[4] = '?';                  /* DefaultChar */
    RET(2, 1);
}
W32(GetUserDefaultLCID) { RET(0, USER_LCID); }
W32(GetSystemDefaultLCID) { RET(0, USER_LCID); }
W32(GetThreadLocale) { RET(0, USER_LCID); }
W32(ConvertDefaultLocale) { RET(1, ARG(0) ? ARG(0) : USER_LCID); }
W32(IsValidLocale) { RET(2, 1); }

/* GetComputerNameA: the host's name on the PC, "WA-PORT" elsewhere (WA shows it in LAN games). */
W32(GetComputerNameA)
{
    const char *name = getenv("COMPUTERNAME");
    uint32_t n, cap = MEM32(ARG(1));
    if (!name || !*name) name = "WA-PORT";
    n = (uint32_t)SDL_strlen(name);
    if (n > 15) n = 15;                                     /* MAX_COMPUTERNAME_LENGTH */
    if (cap < n + 1) { MEM32(ARG(1)) = n + 1; set_last_error(111); RET(2, 0); }   /* ERROR_BUFFER_OVERFLOW */
    memcpy(ARGP(0), name, n);
    MEM8(ARG(0) + n) = 0;
    MEM32(ARG(1)) = n;
    RET(2, 1);
}

/* GetLocaleInfoA: the values of the one locale we report (pt-BR, ANSI 1252). The CRT asks
   for the ANSI code page when text is typed (chat). */
W32(GetLocaleInfoA)
{
    static const struct { uint32_t type; const char *v; } info[] = {
        { 0x0001, "0416" },  /* LOCALE_ILANGUAGE */
        { 0x0003, "PTB" },   /* LOCALE_SABBREVLANGNAME */
        { 0x0007, "BRA" },   /* LOCALE_SABBREVCTRYNAME */
        { 0x000B, "850" },   /* LOCALE_IDEFAULTCODEPAGE */
        { 0x000E, "," },     /* LOCALE_SDECIMAL */
        { 0x000F, "." },     /* LOCALE_STHOUSAND */
        { 0x0059, "pt" },    /* LOCALE_SISO639LANGNAME */
        { 0x005A, "BR" },    /* LOCALE_SISO3166CTRYNAME */
        { 0x1004, "1252" },  /* LOCALE_IDEFAULTANSICODEPAGE */
    };
    uint32_t type = ARG(1) & ~0x80000000u, i, n;
    const char *v = NULL;
    for (i = 0; i < sizeof(info) / sizeof(info[0]); i++) if (info[i].type == type) v = info[i].v;
    if (!v) {
        port_log("[K32] GetLocaleInfoA(%04X, %X): not provided\n", ARG(0), ARG(1));
        set_last_error(1004);                                   /* ERROR_INVALID_FLAGS */
        RET(4, 0);
    }
    n = (uint32_t)strlen(v) + 1;
    if (!ARG(3)) RET(4, n);
    if (ARG(3) < n) { set_last_error(122); RET(4, 0); }        /* ERROR_INSUFFICIENT_BUFFER */
    memcpy(ARGP(2), v, n);
    RET(4, n);
}

/* Code page text: guest bytes are Windows-1252; host and UTF-16 use the same
 * values for 0x00-0x7F and 0xA0-0xFF (the 0x80-0x9F range is left as is). */
W32(MultiByteToWideChar)
{
    const uint8_t *s = (const uint8_t *)ARGP(2);
    int32_t n = (int32_t)ARG(3), i;
    uint32_t out = ARG(4), outn = ARG(5);
    if (n < 0) n = (int32_t)strlen((const char *)s) + 1;
    if (!outn) RET(6, (uint32_t)n);
    if ((uint32_t)n > outn) { set_last_error(ERROR_INSUFFICIENT_BUFFER); RET(6, 0); }
    for (i = 0; i < n; i++) MEM16(out + 2u * (uint32_t)i) = s[i];
    RET(6, (uint32_t)n);
}
W32(WideCharToMultiByte)
{
    uint32_t s = ARG(2), out = ARG(4), outn = ARG(5);
    int32_t n = (int32_t)ARG(3), i;
    if (n < 0) n = (int32_t)w32_wcslen(s) + 1;
    if (!outn) RET(8, (uint32_t)n);
    if ((uint32_t)n > outn) { set_last_error(ERROR_INSUFFICIENT_BUFFER); RET(8, 0); }
    for (i = 0; i < n; i++) {
        uint16_t c = MEM16(s + 2u * (uint32_t)i);
        MEM8(out + (uint32_t)i) = c < 256 ? (uint8_t)c : '?';
    }
    RET(8, (uint32_t)n);
}

/* C1_UPPER 1, C1_LOWER 2, C1_DIGIT 4, C1_SPACE 8, C1_PUNCT 0x10, C1_CNTRL 0x20,
 * C1_BLANK 0x40, C1_XDIGIT 0x80, C1_ALPHA 0x100 */
static uint16_t ctype1(unsigned c)
{
    uint16_t t = 0;
    if (c < 0x20 || c == 0x7F) t |= 0x20;
    if (c == ' ' || (c >= 9 && c <= 13)) t |= 0x08;
    if (c == ' ' || c == 9) t |= 0x40;
    if (c >= '0' && c <= '9') t |= 0x04 | 0x80;
    if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= 0x80;
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) t |= 0x01 | 0x100;
    if ((c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7)) t |= 0x02 | 0x100;
    if ((c > 0x20 && c < 0x7F && !(t & 0x104)) || (c >= 0xA1 && c <= 0xBF) || c == 0xD7 || c == 0xF7)
        t |= 0x10;
    return t;
}
W32(GetStringTypeW)
{
    uint32_t s = ARG(1), out = ARG(3), i;
    int32_t n = (int32_t)ARG(2);
    if (n < 0) n = (int32_t)w32_wcslen(s) + 1;
    for (i = 0; i < (uint32_t)n; i++) {
        uint16_t c = MEM16(s + 2 * i);
        MEM16(out + 2 * i) = ARG(0) == 1 && c < 256 ? ctype1(c) : 0;
    }
    RET(4, 1);
}
W32(GetStringTypeA)
{
    uint32_t s = ARG(2), out = ARG(4), i;
    int32_t n = (int32_t)ARG(3);
    if (n < 0) n = (int32_t)strlen(GSTR(s)) + 1;
    for (i = 0; i < (uint32_t)n; i++) MEM16(out + 2 * i) = ARG(1) == 1 ? ctype1(MEM8(s + i)) : 0;
    RET(5, 1);
}

static unsigned up1252(unsigned c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    return c;
}
static unsigned low1252(unsigned c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    return c;
}
#define LCMAP_LOWERCASE 0x100u
#define LCMAP_UPPERCASE 0x200u
W32(LCMapStringW)
{
    uint32_t flags = ARG(1), s = ARG(2), out = ARG(4), outn = ARG(5), i;
    int32_t n = (int32_t)ARG(3);
    if (n < 0) n = (int32_t)w32_wcslen(s) + 1;
    if (!outn) RET(6, (uint32_t)n);
    if ((uint32_t)n > outn) { set_last_error(ERROR_INSUFFICIENT_BUFFER); RET(6, 0); }
    for (i = 0; i < (uint32_t)n; i++) {
        unsigned c = MEM16(s + 2 * i);
        if (c < 256) c = (flags & LCMAP_UPPERCASE) ? up1252(c) : (flags & LCMAP_LOWERCASE) ? low1252(c) : c;
        MEM16(out + 2 * i) = (uint16_t)c;
    }
    RET(6, (uint32_t)n);
}
W32(LCMapStringA)
{
    uint32_t flags = ARG(1), s = ARG(2), out = ARG(4), outn = ARG(5), i;
    int32_t n = (int32_t)ARG(3);
    if (n < 0) n = (int32_t)strlen(GSTR(s)) + 1;
    if (!outn) RET(6, (uint32_t)n);
    if ((uint32_t)n > outn) { set_last_error(ERROR_INSUFFICIENT_BUFFER); RET(6, 0); }
    for (i = 0; i < (uint32_t)n; i++) {
        unsigned c = MEM8(s + i);
        MEM8(out + i) = (uint8_t)((flags & LCMAP_UPPERCASE) ? up1252(c) : (flags & LCMAP_LOWERCASE) ? low1252(c) : c);
    }
    RET(6, (uint32_t)n);
}

/* ---- lstr* ---- */
W32(lstrlenA) { RET(1, ARG(0) ? (uint32_t)strlen(ARGS(0)) : 0); }
W32(lstrcpyA) { strcpy((char *)ARGP(0), ARGS(1)); RET(2, ARG(0)); }
W32(lstrcpynA)
{
    uint32_t n = ARG(2);
    if (n) { strncpy((char *)ARGP(0), ARGS(1), n - 1); ((char *)ARGP(0))[n - 1] = 0; }
    RET(3, ARG(0));
}
W32(lstrcatA) { strcat((char *)ARGP(0), ARGS(1)); RET(2, ARG(0)); }
static int cmp_1252(const char *a, const char *b, int nocase)
{
    for (;; a++, b++) {
        unsigned ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (nocase) { ca = low1252(ca); cb = low1252(cb); }
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!ca) return 0;
    }
}
W32(lstrcmpA) { RET(2, (uint32_t)cmp_1252(ARGS(0), ARGS(1), 0)); }
W32(lstrcmpiA) { RET(2, (uint32_t)cmp_1252(ARGS(0), ARGS(1), 1)); }

/* ------------------------------------------------------------------ */

int w32_trace;

const W32Export w32_kernel32_exports_core[] = {
    X(ExitProcess, 1), X(TerminateProcess, 2), X(GetCurrentProcess, 0),
    X(GetCurrentProcessId, 0), X(GetCurrentThread, 0), X(GetCurrentThreadId, 0),
    X(GetCommandLineA, 0), X(GetCommandLineW, 0), X(GetStartupInfoA, 1), X(GetVersion, 0),
    X(GetVersionExA, 1), X(SetErrorMode, 1), X(SetUnhandledExceptionFilter, 1),
    X(UnhandledExceptionFilter, 1), X(IsDebuggerPresent, 0), X(IsProcessorFeaturePresent, 1),
    X(OutputDebugStringA, 1), X(RaiseException, 4), X(RtlUnwind, 4), X(GetSystemInfo, 1),
    X(GlobalMemoryStatus, 1),
    X(GetEnvironmentStrings, 0), X(GetEnvironmentStringsW, 0), X(FreeEnvironmentStringsA, 1),
    X(FreeEnvironmentStringsW, 1), X(SetEnvironmentVariableA, 2), X(GetEnvironmentVariableA, 3),
    X(GetProcessHeap, 0), X(HeapCreate, 3), X(HeapDestroy, 1), X(HeapAlloc, 3), X(HeapFree, 3),
    X(HeapReAlloc, 4), X(HeapSize, 3), X(HeapValidate, 3),
    X(GlobalAlloc, 2), X(GlobalReAlloc, 3), X(GlobalFree, 1), X(GlobalLock, 1),
    X(GlobalUnlock, 1), X(GlobalHandle, 1), X(GlobalFlags, 1), X(GlobalSize, 1),
    X(LocalAlloc, 2), X(LocalReAlloc, 3), X(LocalFree, 1), X(FormatMessageA, 7), X(CreateToolhelp32Snapshot, 2), X(Module32First, 2), X(Module32Next, 2),
    X(GlobalAddAtomA, 1), X(GlobalFindAtomA, 1), X(GlobalDeleteAtom, 1), X(GlobalGetAtomNameA, 3),
    X(Process32First, 2), X(Process32Next, 2),
    X(VirtualAlloc, 4), X(VirtualFree, 3), X(VirtualQuery, 3),
    X(TlsAlloc, 0), X(TlsFree, 1), X(TlsGetValue, 1), X(TlsSetValue, 2),
    X(FlsAlloc, 1), X(FlsFree, 1), X(FlsGetValue, 1), X(FlsSetValue, 2),
    X(EncodePointer, 1), X(DecodePointer, 1), X(GetLastError, 0), X(SetLastError, 1),
    X(InitializeCriticalSection, 1), X(InitializeCriticalSectionAndSpinCount, 2),
    X(DeleteCriticalSection, 1), X(EnterCriticalSection, 1), X(LeaveCriticalSection, 1),
    X(TryEnterCriticalSection, 1),
    X(InterlockedIncrement, 1), X(InterlockedDecrement, 1), X(InterlockedExchange, 2),
    X(InterlockedCompareExchange, 3),
    X(GetTickCount, 0), X(QueryPerformanceCounter, 1), X(QueryPerformanceFrequency, 1),
    X(GetSystemTimeAsFileTime, 1), X(GetLocalTime, 1), X(GetSystemTime, 1),
    X(GetTimeZoneInformation, 1), X(FileTimeToLocalFileTime, 2), X(FileTimeToSystemTime, 2),
    X(FileTimeToDosDateTime, 3), X(Sleep, 1), X(MulDiv, 3),
    X(GetModuleHandleA, 1), X(GetModuleHandleW, 1), X(LoadLibraryA, 1), X(LoadLibraryExA, 3),
    X(FreeLibrary, 1), X(GetProcAddress, 2), X(GetModuleFileNameA, 3), X(GetModuleFileNameW, 3),
    X(FindResourceA, 3), X(LoadResource, 2), X(LockResource, 1), X(SizeofResource, 2),
    X(FreeResource, 1),
    X(GetACP, 0), X(GetOEMCP, 0), X(IsValidCodePage, 1), X(GetCPInfo, 2),
    X(GetUserDefaultLCID, 0), X(GetSystemDefaultLCID, 0), X(GetThreadLocale, 0), X(GetLocaleInfoA, 4),
    X(GetComputerNameA, 2),
    X(ConvertDefaultLocale, 1), X(IsValidLocale, 2),
    X(MultiByteToWideChar, 6), X(WideCharToMultiByte, 8), X(GetStringTypeW, 4),
    X(GetStringTypeA, 5), X(LCMapStringW, 6), X(LCMapStringA, 6),
    X(lstrlenA, 1), X(lstrcpyA, 2), X(lstrcpynA, 3), X(lstrcatA, 2), X(lstrcmpA, 2),
    X(lstrcmpiA, 2),
    XEND
};
