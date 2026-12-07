/*
 * WA's AI coroutine, by hand.
 *
 * The CPU player thinks inside a coroutine built from setjmp/longjmp
 * (WA.exe 3.8.1):
 *
 *   0x00564760  resume(ctx)  state 0: start it (0x564650 leaves a gap of
 *                            ctx[0xC4] bytes on the stack, then 0x5646D0);
 *                            state 1: setjmp(ctx+0x38), longjmp(ctx+0x78)
 *   0x005646D0  start(ctx)   setjmp(ctx+0x38); run the AI body
 *                            (ctx->vtbl[0x1C]); mark done; longjmp(ctx+0x38)
 *   0x00564730  yield(ctx)   setjmp(ctx+0x78), longjmp(ctx+0x38)
 *
 * On x86 the AI's frames survive in the stack gap while the main side runs.
 * Lifted code also has a host C frame per guest frame, and the host stack has
 * no gap: the main side overwrote the AI's host frames and resuming the AI
 * came back to garbage (esi = ebp = FFFFFFFF in sub_0054B770). Here the AI
 * runs on a Windows fiber with its own host stack; each switch saves and
 * restores the guest state the CRT's setjmp/longjmp would (callee-saved
 * registers, esp, the guest SEH chain), and the guest stack itself is left
 * exactly where the game put it.
 */
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "wa_runtime.h"

#define AI_RESUME_RET   0x005647EBu  /* return address of resume's start call */
#define AI_BODY_RET     0x00564706u  /* return address of start's body call */
#define AI_FIBER_RESERVE 0x01000000u

typedef struct {
    uint32_t esp, ebp, ebx, esi, edi, seh_ebp, seh_head;
} GuestRegs;

typedef struct {
    uint32_t ctx;
    LPVOID fiber, main_fiber;
    GuestRegs main, ai;
    void *main_stack_lo, *main_stack_hi;
    int done;
} Coro;

#define CORO_MAX 16
static Coro g_coro[CORO_MAX];

static Coro *coro_get(uint32_t ctx)
{
    int i, free_i = -1;
    for (i = 0; i < CORO_MAX; i++) {
        if (g_coro[i].ctx == ctx) return &g_coro[i];
        if (!g_coro[i].ctx && free_i < 0) free_i = i;
    }
    if (free_i < 0) { wa_log("[AI] too many coroutines\n"); abort(); }
    memset(&g_coro[free_i], 0, sizeof(Coro));
    g_coro[free_i].ctx = ctx;
    return &g_coro[free_i];
}

static void regs_save(GuestRegs *r, uint32_t esp_after)
{
    r->esp = esp_after;
    r->ebp = g_ebp;
    r->ebx = g_ebx;
    r->esi = g_esi;
    r->edi = g_edi;
    r->seh_ebp = g_seh_ebp;
    r->seh_head = MEM32(g_fs_base);
}

static void regs_load(const GuestRegs *r)
{
    g_esp = r->esp;
    g_ebp = r->ebp;
    g_ebx = r->ebx;
    g_esi = r->esi;
    g_edi = r->edi;
    g_seh_ebp = r->seh_ebp;
    MEM32(g_fs_base) = r->seh_head;
}

static LPVOID current_fiber(void)
{
    if (!IsThreadAFiber()) return ConvertThreadToFiber(NULL);
    return GetCurrentFiber();
}

/* Back on the main side after the AI yielded or finished. */
static void main_resumed(Coro *c)
{
    regs_load(&c->main);
    g_eax = 1;
    if (c->done) {
        DeleteFiber(c->fiber);
        c->fiber = NULL;
        c->ctx = 0;
    }
}

static void CALLBACK ai_fiber(LPVOID arg)
{
    Coro *c = (Coro *)arg;
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    uint32_t ctx = c->ctx, target;
    recomp_func_t body;

    /* Native calls made by the AI run on the guest stack, which lives in the
     * thread's own stack; let the TEB limits cover it as well as this fiber's
     * host stack (the fiber switch keeps them per fiber). */
    if (tib->StackLimit > c->main_stack_lo) tib->StackLimit = c->main_stack_lo;
    if (tib->StackBase < c->main_stack_hi) tib->StackBase = c->main_stack_hi;

    regs_load(&c->ai);
    MEM32(ctx + 0x34) = 1;
    MEM32(ctx + 0xB8) = 1;
    target = MEM32(MEM32(ctx) + 0x1C);
    body = recomp_lookup(target);
    if (!body) { wa_log("[AI] body 0x%08X is not lifted\n", target); abort(); }
    g_ecx = ctx;
    g_esp -= 4;
    MEM32(g_esp) = AI_BODY_RET;
    body();
    MEM32(ctx + 0xB8) = 0;
    MEM32(ctx + 0x34) = 2;
    c->done = 1;
    SwitchToFiber(c->main_fiber);
    wa_log("[AI] finished coroutine resumed\n");
    abort();
}

/* 0x005646D0 start(ctx), stdcall, called on the far side of the stack gap. */
void wa_ai_start(void)
{
    uint32_t entry = g_esp, ctx = MEM32(entry + 4);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    Coro *c = coro_get(ctx);

    if (c->fiber) DeleteFiber(c->fiber);
    c->done = 0;
    c->main_fiber = current_fiber();
    c->main_stack_lo = tib->StackLimit;
    c->main_stack_hi = tib->StackBase;
    /* After the longjmp back, start returns: ret 4, registers as on entry. */
    regs_save(&c->main, entry + 8);
    /* The AI body starts where start's own frame would leave esp: saved
     * ebp and esi pushed, setjmp's arguments popped. */
    MEM32(entry - 4) = g_ebp;
    MEM32(entry - 8) = g_esi;
    regs_save(&c->ai, entry - 8);
    c->ai.ebp = entry - 4;
    c->ai.esi = ctx;
    c->fiber = CreateFiberEx(0x10000, AI_FIBER_RESERVE, 0, ai_fiber, c);
    if (!c->fiber) { wa_log("[AI] CreateFiberEx failed (%lu)\n", GetLastError()); abort(); }
    SwitchToFiber(c->fiber);
    main_resumed(c);
}

/* 0x00564730 yield(ctx), stdcall, on the AI side. */
void wa_ai_yield(void)
{
    uint32_t entry = g_esp, ctx = MEM32(entry + 4);
    Coro *c = coro_get(ctx);

    regs_save(&c->ai, entry + 8);
    SwitchToFiber(c->main_fiber);
    regs_load(&c->ai);
    g_eax = 1;
}

/* 0x00564760 resume(ctx), stdcall, on the main side. */
void wa_ai_resume(void)
{
    uint32_t entry = g_esp, ctx = MEM32(entry + 4);
    Coro *c;

    switch (MEM32(ctx + 0x34)) {
    case 0:
        MEM32(ctx + 0xC0) = 0;
        MEM32(ctx + 0xBC) = 0;
        g_esp -= 4;
        MEM32(g_esp) = MEM32(ctx + 0xC4);
        g_esp -= 4;
        MEM32(g_esp) = AI_RESUME_RET;
        g_ecx = ctx;
        {
            recomp_func_t carve = recomp_lookup(0x00564650u);
            if (!carve) { wa_log("[AI] 0x00564650 is not lifted\n"); abort(); }
            carve();
        }
        g_eax = 1;
        g_esp = entry + 8;
        return;
    case 1:
        c = coro_get(ctx);
        if (!c->fiber) { wa_log("[AI] resume of 0x%08X with no coroutine\n", ctx); abort(); }
        c->main_fiber = current_fiber();
        regs_save(&c->main, entry + 8);
        MEM32(ctx + 0xB8) = 1;
        SwitchToFiber(c->fiber);
        main_resumed(c);
        MEM32(ctx + 0xB8) = 0;
        return;
    case 2:
        g_eax = 0;
        g_esp = entry + 8;
        return;
    default:
        MEM32(ctx + 0x34) = 2;
        g_eax = 1;
        g_esp = entry + 8;
        return;
    }
}
