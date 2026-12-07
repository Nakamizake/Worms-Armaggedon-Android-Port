/*
 * Crossing between lifted guest code and native Windows code (stage 1, x86 host).
 *
 * Memory is mapped 1:1, so a guest pointer is a host pointer and native
 * functions take guest arguments as they are. Only the stacks need care:
 *
 *   host thread stack (fully committed, inside the TEB limits)
 *   +--------------------+  top
 *   | guest stack 4 MB   |  g_esp lives here; native calls run here too
 *   +--------------------+
 *   | host C frames      |  lifted functions, this runtime
 *   +--------------------+  bottom
 *
 * Guest -> native: an indirect call whose target is outside guest code ends in
 * recomp_lookup_kernel, which returns native_trampoline. That switches esp to
 * the guest stack (so the callee finds its arguments) and calls the target.
 * The callee pops what it owns; esp after the call is the new guest esp.
 *
 * Native -> guest: WA.exe's .text is not executable. When Windows calls a
 * guest address (WndProc, DlgProc, thread start, timers, enum callbacks), the
 * execute fault reaches veh_handler, which sends the thread to cb_tramp. That
 * moves esp back to the host area, runs the lifted function with g_esp at the
 * native caller's frame, and returns to Windows with the stack the guest left.
 */
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "wa_runtime.h"

/* Native target picked by recomp_lookup_kernel, used by the very next call. */
static RECOMP_TLS uint32_t t_native_target;
/* Host esp to resume on when native code calls back into the guest; 0 = none. */
static RECOMP_TLS uint32_t t_host_resume;
/* Callback in flight: guest function and the native caller's esp at entry. */
static RECOMP_TLS uint32_t t_cb_target;
static RECOMP_TLS uint32_t t_cb_entry;
static RECOMP_TLS int t_thread_ready;

static void sample_register(void);

/* ------------------------------------------------------------------ */
/* Per-thread guest setup                                              */
/* ------------------------------------------------------------------ */

/* The guest reads fs:[n] through g_fs_base. Give it its own TIB so guest SEH
 * frames never enter the real chain, with the fields the MSVC CRT reads. */
static void thread_init_guest(uint32_t guest_stack_top)
{
    uint8_t *teb = (uint8_t *)NtCurrentTeb();
    uint32_t *tib = (uint32_t *)VirtualAlloc(NULL, 0x1000, MEM_COMMIT | MEM_RESERVE,
                                             PAGE_READWRITE);
    if (!tib) { wa_log("[RT] cannot allocate guest TIB\n"); abort(); }
    memcpy(tib, teb, 0xFC0);
    tib[0x00 / 4] = 0xFFFFFFFFu;                        /* SEH chain end */
    tib[0x04 / 4] = guest_stack_top;                    /* StackBase */
    tib[0x08 / 4] = guest_stack_top - WA_GUEST_STACK_SIZE; /* StackLimit */
    tib[0x18 / 4] = (uint32_t)(uintptr_t)tib;           /* Self */
    g_fs_base = (uint32_t)(uintptr_t)tib;
    g_fp_top = 0;
    g_fp_control_word = 0x027F;
    g_mxcsr = 0x1F80;
    g_eflags = 0x202;
    g_df = 0;
    t_thread_ready = 1;
}

/* Make [lo, top) of this thread's stack committed and tell the TEB, so host
 * frames far below the current esp are valid stack memory. */
static int commit_thread_stack(uint32_t lo, uint32_t top)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    uint32_t dealloc = *(uint32_t *)((uint8_t *)NtCurrentTeb() + 0xE0C); /* DeallocationStack */
    if (lo < dealloc + 0x10000) return 0;
    if (!VirtualAlloc((void *)(uintptr_t)lo, top - lo, MEM_COMMIT, PAGE_READWRITE)) return 0;
    if ((uint32_t)(uintptr_t)tib->StackLimit > lo) tib->StackLimit = (void *)(uintptr_t)lo;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Guest -> native                                                     */
/* ------------------------------------------------------------------ */

/* Calls fn with esp = guest_esp + 4 (the guest's return-address slot is where
 * this call's own return address goes) and ecx = in_ecx. Returns eax; edx and
 * the esp left by the callee come back through the pointers. */
__declspec(naked) static uint32_t __cdecl native_invoke(uint32_t fn, uint32_t guest_esp,
                                                         uint32_t in_ecx, uint32_t *out_edx,
                                                         uint32_t *out_esp)
{
    __asm {
        push ebp
        mov  ebp, esp
        push ebx
        push esi
        push edi
        mov  eax, [ebp + 8]
        mov  edx, [ebp + 12]
        mov  ecx, [ebp + 16]
        mov  esi, esp
        lea  esp, [edx + 4]
        call eax
        mov  ecx, esp
        mov  esp, esi
        mov  esi, [ebp + 20]
        mov  [esi], edx
        mov  esi, [ebp + 24]
        mov  [esi], ecx
        pop  edi
        pop  esi
        pop  ebx
        pop  ebp
        ret
    }
}

static void native_trampoline(void)
{
    uint32_t target = t_native_target;
    uint32_t saved_resume = t_host_resume;
    uint32_t edx = 0, nesp = 0, eax;
    volatile uint32_t marker = 0;

    /* Callbacks during this call run below this frame and native_invoke's. */
    t_host_resume = ((uint32_t)(uintptr_t)&marker - 0x400u) & ~15u;
    eax = native_invoke(target, g_esp, g_ecx, &edx, &nesp);
    t_host_resume = saved_resume;
    g_eax = eax;
    g_edx = edx;
    g_esp = nesp;
}

static int is_native_code(uint32_t va)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (va >= WA_TEXT_LO && va < WA_TEXT_HI) return 0;
    if (!VirtualQuery((void *)(uintptr_t)va, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    return (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                           PAGE_EXECUTE_WRITECOPY)) != 0;
}

/* ---- inventory (WA_INVENTORY=1): which native code does the game use? ----
 * Counts calls per native target (guest -> native) and per callback target
 * (native -> guest), with the guest return address of the first call, so a COM
 * method (not exported) can be named from its call site. inventory_thread
 * rewrites build32/inventory.txt every few seconds. */
#define INV_SIZE 4096
typedef struct { volatile LONG va; volatile LONG count; uint32_t site; int callback; } InvEntry;
static InvEntry g_inv[INV_SIZE];
static int g_inventory;

static void inventory_note(uint32_t va, uint32_t site, int callback)
{
    uint32_t h = (va * 2654435761u) >> 20, i;
    for (i = 0; i < INV_SIZE; i++) {
        InvEntry *e = &g_inv[(h + i) & (INV_SIZE - 1)];
        LONG cur = e->va;
        if (cur == (LONG)va) { InterlockedIncrement(&e->count); return; }
        if (cur == 0) {
            if (InterlockedCompareExchange(&e->va, (LONG)va, 0) == 0) {
                e->site = site;
                e->callback = callback;
                InterlockedIncrement(&e->count);
                return;
            }
            if (e->va == (LONG)va) { InterlockedIncrement(&e->count); return; }
        }
    }
}

static void inventory_name(uint32_t va, char *out, size_t n)
{
    char buf[sizeof(SYMBOL_INFO) + 128], mod[MAX_PATH] = "?";
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;
    HMODULE hm = NULL;
    const char *base;

    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)va, &hm))
        GetModuleFileNameA(hm, mod, sizeof(mod));
    base = strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod;
    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 127;
    if (SymFromAddr(GetCurrentProcess(), va, &disp, sym) && disp == 0)
        _snprintf(out, n, "%s!%s", base, sym->Name);
    else
        _snprintf(out, n, "%s+0x%X", base, (unsigned)(va - (uint32_t)(uintptr_t)hm));
    out[n - 1] = 0;
}

static DWORD WINAPI inventory_thread(LPVOID arg)
{
    char path[MAX_PATH], name[200];
    (void)arg;
    wa_side_path(path, sizeof(path), "inventory.txt");
    for (;;) {
        FILE *f;
        int i;
        Sleep(3000);
        SymRefreshModuleList(GetCurrentProcess());
        f = fopen(path, "w");
        if (!f) continue;
        fprintf(f, "# kind count target name first-guest-return\n");
        for (i = 0; i < INV_SIZE; i++) {
            InvEntry *e = &g_inv[i];
            if (!e->va) continue;
            if (e->callback) _snprintf(name, sizeof(name), "guest");
            else inventory_name((uint32_t)e->va, name, sizeof(name));
            name[sizeof(name) - 1] = 0;
            fprintf(f, "%s %ld %08X %s %08X\n", e->callback ? "CB" : "CALL", e->count,
                    (uint32_t)e->va, name, e->site);
        }
        fclose(f);
    }
}

static void inventory_start(void)
{
    const char *s = getenv("WA_INVENTORY");
    if (!s || !atoi(s)) return;
    g_inventory = 1;
    CreateThread(NULL, 0, inventory_thread, NULL, 0, NULL);
    wa_log("[RT] inventory of native calls -> inventory.txt\n");
}

/* Last stop of every indirect call that is not lifted guest code. */
recomp_func_t recomp_lookup_kernel(uint32_t va)
{
    if (!is_native_code(va)) return NULL;
    if (g_inventory) inventory_note(va, MEM32(g_esp), 0);
    t_native_target = va;
    return native_trampoline;
}

/* ------------------------------------------------------------------ */
/* Native -> guest                                                     */
/* ------------------------------------------------------------------ */

/* Host frames of a thread whose stack is too small for the split (see below). */
static RECOMP_TLS uint32_t t_alt_host_top;
#define WA_ALT_HOST_STACK 0x00400000u

/* Threads the game did not create (audio, timer and DLL threads calling a
 * guest callback) keep the guest stack where it is, on their own stack below
 * the native caller's frame, and run host frames on a separate region. The TEB
 * limits are widened to cover both, so code that validates stack addresses
 * (SEH dispatch) accepts either. */
static uint32_t alt_host_stack(void)
{
    if (!t_alt_host_top) {
        NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
        uint8_t *p = (uint8_t *)VirtualAlloc(NULL, WA_ALT_HOST_STACK, MEM_RESERVE | MEM_COMMIT,
                                             PAGE_READWRITE);
        if (!p) {
            wa_log("[RT] thread %lu: cannot allocate a host stack\n", GetCurrentThreadId());
            abort();
        }
        if ((uint8_t *)tib->StackLimit > p) tib->StackLimit = p;
        if ((uint8_t *)tib->StackBase < p + WA_ALT_HOST_STACK)
            tib->StackBase = p + WA_ALT_HOST_STACK;
        t_alt_host_top = ((uint32_t)(uintptr_t)p + WA_ALT_HOST_STACK - 0x40u) & ~15u;
        wa_log("[RT] thread %lu (not the game's, callback 0x%08X): host frames on a separate stack\n",
               GetCurrentThreadId(), t_cb_target);
    }
    return t_alt_host_top;
}

static uint32_t __cdecl cb_pick_host_stack(uint32_t entry_esp)
{
    t_cb_entry = entry_esp;
    if (t_host_resume) return (t_host_resume - 0x40u) & ~15u;
    if (t_alt_host_top) return t_alt_host_top;
    /* No guest frame on this thread yet (a thread the guest created, with a
     * large stack: hk_CreateThread): the guest stack starts here and host
     * frames go below it. */
    {
        uint32_t host_top = (entry_esp - WA_GUEST_STACK_SIZE) & ~15u;
        if (entry_esp < WA_GUEST_STACK_SIZE + 0x200000u ||
            !commit_thread_stack(host_top - 0x200000u, entry_esp))
            return alt_host_stack();
        return host_top;
    }
}

static uint64_t __cdecl cb_run(uint32_t in_ecx, uint32_t in_edx)
{
    uint32_t entry = t_cb_entry, va = t_cb_target;
    uint32_t saved_resume = t_host_resume;
    uint32_t ret_addr = MEM32(entry);
    recomp_func_t fn = recomp_lookup(va);
    uint32_t nesp;

    if (!t_thread_ready) {
        wa_log("[RT] thread %lu enters guest at 0x%08X\n", GetCurrentThreadId(), va);
        thread_init_guest(entry);
        sample_register();
    }
    if (!fn) { wa_log("[RT] callback to 0x%08X: no lifted function\n", va); abort(); }
    if (g_inventory) inventory_note(va, ret_addr, 1);

    t_host_resume = 0;
    g_ecx = in_ecx;
    g_edx = in_edx;
    g_esp = entry;
    fn();
    nesp = g_esp;
    MEM32(nesp - 4) = ret_addr;
    t_host_resume = saved_resume;
    return ((uint64_t)nesp << 32) | g_eax;
}

__declspec(naked) static void cb_tramp(void)
{
    __asm {
        push ecx
        push edx
        lea  eax, [esp + 8]
        push eax
        call cb_pick_host_stack
        add  esp, 4
        pop  edx
        pop  ecx
        mov  esp, eax
        push edx
        push ecx
        call cb_run
        lea  esp, [edx - 4]
        ret
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

static void crash_report(PEXCEPTION_POINTERS ep)
{
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;
    const uint32_t *sp;
    int i, shown = 0;

    wa_log("[CRASH] code 0x%08lX at eip 0x%08lX, info %08lX %08lX, thread %lu\n",
           ep->ExceptionRecord->ExceptionCode, ep->ContextRecord->Eip,
           (unsigned long)ep->ExceptionRecord->ExceptionInformation[0],
           (unsigned long)ep->ExceptionRecord->ExceptionInformation[1], GetCurrentThreadId());
    wa_log("  guest eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
           g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    if (SymFromAddr(GetCurrentProcess(), ep->ContextRecord->Eip, &disp, sym))
        wa_log("  in %s+0x%llX\n", sym->Name, (unsigned long long)disp);
    if (g_esp) {
        sp = (const uint32_t *)(uintptr_t)g_esp;
        wa_log("  guest return addresses:");
        for (i = 0; i < 512 && shown < 16; i++)
            if (sp[i] >= WA_TEXT_LO && sp[i] < WA_TEXT_HI) { wa_log(" %08X", sp[i]); shown++; }
        wa_log("\n");
    }
}

static LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep)
{
    PEXCEPTION_RECORD rec = ep->ExceptionRecord;
    DWORD code = rec->ExceptionCode;

    if (code == EXCEPTION_ACCESS_VIOLATION && rec->ExceptionInformation[0] == 8) {
        uint32_t va = (uint32_t)rec->ExceptionInformation[1];
        if (va >= WA_TEXT_LO && va < WA_TEXT_HI && ep->ContextRecord->Eip == va &&
            recomp_lookup(va)) {
            t_cb_target = va;
            ep->ContextRecord->Eip = (DWORD)(uintptr_t)cb_tramp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_PRIV_INSTRUCTION)
        crash_report(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ------------------------------------------------------------------ */
/* Startup                                                             */
/* ------------------------------------------------------------------ */

/* ---- sampler (WA_SAMPLE=<ms>): where is each guest thread? ----
 * Every period each thread that entered guest code is suspended just long
 * enough to copy its stacks; symbols are looked up after it resumes (dbghelp
 * and the heap take locks the suspended thread may hold). Logs the innermost
 * host frames (lifted functions and runtime) and guest return addresses. */
#define SAMPLE_MAX 32
static struct { HANDLE h; DWORD tid; volatile uint32_t *esp; } g_sample[SAMPLE_MAX];
static volatile LONG g_sample_n;
static int g_sampling;

static void sample_register(void)
{
    LONG i;
    if (!g_sampling) return;
    i = InterlockedIncrement(&g_sample_n) - 1;
    if (i >= SAMPLE_MAX) return;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                    &g_sample[i].h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_sample[i].esp = &g_esp;
    g_sample[i].tid = GetCurrentThreadId();
}

static void sample_symbol(uint32_t a, char *out, size_t n)
{
    char buf[sizeof(SYMBOL_INFO) + 128];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;
    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 127;
    if (SymFromAddr(GetCurrentProcess(), a, &disp, sym))
        _snprintf(out, n, "%s+%llX", sym->Name, (unsigned long long)disp);
    else
        _snprintf(out, n, "%08X", a);
    out[n - 1] = 0;
}

static DWORD WINAPI sampler_thread(LPVOID arg)
{
    DWORD period = (DWORD)(uintptr_t)arg;
    uint8_t *core = (uint8_t *)GetModuleHandleA("wa_core.dll");
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(core + ((IMAGE_DOS_HEADER *)core)->e_lfanew);
    uint32_t core_lo = (uint32_t)(uintptr_t)core, core_hi = core_lo + nt->OptionalHeader.SizeOfImage;
    static uint32_t host[0x2000], guest[0x800];
    char name[160];
    LONG t = 0;
    for (;;) {
        CONTEXT ctx;
        uint32_t gesp, hn, gn, i, shown;
        LONG n = g_sample_n < SAMPLE_MAX ? g_sample_n : SAMPLE_MAX;
        if (t == 0) Sleep(period);
        if (t >= n || !g_sample[t].h) { t = 0; continue; }
        if (SuspendThread(g_sample[t].h) == (DWORD)-1) { t++; continue; }
        ctx.ContextFlags = CONTEXT_CONTROL;
        GetThreadContext(g_sample[t].h, &ctx);
        gesp = *g_sample[t].esp;
        hn = (uint32_t)sizeof(host);
        gn = (uint32_t)sizeof(guest);
        if (IsBadReadPtr((void *)(uintptr_t)ctx.Esp, hn)) hn = 0x400;
        if (IsBadReadPtr((void *)(uintptr_t)gesp, gn)) gn = 0;
        memcpy(host, (void *)(uintptr_t)ctx.Esp, hn);
        if (gn) memcpy(guest, (void *)(uintptr_t)gesp, gn);
        ResumeThread(g_sample[t].h);

        sample_symbol(ctx.Eip, name, sizeof(name));
        wa_log("[SAMPLE] thread %lu eip %s | host:", g_sample[t].tid, name);
        t++;
        for (i = 0, shown = 0; i < hn / 4 && shown < 10; i++)
            if (host[i] >= core_lo && host[i] < core_hi) {
                sample_symbol(host[i], name, sizeof(name));
                wa_log(" %s", name);
                shown++;
            }
        wa_log("\n  guest esp %08X:", gesp);
        for (i = 0, shown = 0; i < gn / 4 && shown < 12; i++)
            if (guest[i] >= WA_TEXT_LO && guest[i] < WA_TEXT_HI) { wa_log(" %08X", guest[i]); shown++; }
        wa_log("\n");
    }
}

static void sampler_start(void)
{
    const char *s = getenv("WA_SAMPLE");
    if (!s || !atoi(s)) return;
    g_sampling = 1;
    sample_register();
    CreateThread(NULL, 0, sampler_thread, (LPVOID)(uintptr_t)atoi(s), 0, NULL);
    wa_log("[RT] sampling guest threads every %d ms\n", atoi(s));
}

void wa_native_init(void)
{
    SetProcessDEPPolicy(PROCESS_DEP_ENABLE);
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    AddVectoredExceptionHandler(1, veh_handler);
}

__declspec(naked) static void __cdecl call_on_stack(void (*fn)(void), uint32_t new_esp)
{
    __asm {
        push ebp
        mov  ebp, esp
        mov  eax, [ebp + 8]
        mov  esp, [ebp + 12]
        call eax
        mov  esp, ebp
        pop  ebp
        ret
    }
}

void wa_run_guest_entry(void (*fn)(void))
{
    volatile uint32_t marker = 0;
    uint32_t top = ((uint32_t)(uintptr_t)&marker - 0x1000u) & ~15u;
    uint32_t host_top = (top - WA_GUEST_STACK_SIZE) & ~15u;

    if (!commit_thread_stack(host_top - 0x200000u, top)) {
        wa_log("[RT] main thread stack too small for the guest/host split\n");
        abort();
    }
    thread_init_guest(top);
    g_esp = top - 16;
    sampler_start();
    inventory_start();
    PUSH32(g_esp, 0); /* return address of the entry point: never used */
    call_on_stack(fn, host_top);
}
