/*
 * WA's AI coroutine on the portable host (stage 1: src/runtime/ai_coroutine.c,
 * which explains the guest side: start 0x5646D0, yield 0x564730,
 * resume 0x564760).
 *
 * Lifted code keeps a host C frame per guest frame, so the AI needs a host
 * stack of its own. Stage 1 used a Windows fiber; here each coroutine runs on a
 * host thread and the two sides hand control over with semaphores, so exactly
 * one of them runs at a time. The guest CPU is one CPU: what x86 keeps across
 * a longjmp (x87 and SSE state, flags, fs:) goes along with every handoff;
 * callee-saved registers, esp and the guest SEH head are saved and restored as
 * the CRT's setjmp/longjmp would.
 */
#define RECOMP_GENERATED_CODE
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"

#define AI_RESUME_RET   0x005647EBu
#define AI_BODY_RET     0x00564706u
#define AI_HOST_STACK   (64u << 20)

typedef struct {
    uint32_t esp, ebp, ebx, esi, edi, seh_ebp, seh_head;
} GuestRegs;

/* Shared CPU state that travels with the handoff. */
typedef struct {
    uint32_t eax, ecx, edx, fs_base, eflags, mxcsr;
    int df, fp_top, fp_cmp;
    uint16_t fp_cw, fp_cc;
    double fp[8];
    RecompXmm xmm[8];
    RecompMmx mm[8];
} CpuSnap;

/* The jump back to the AI thread's base. The builtin pair does no unwinding
 * (MinGW's longjmp walks SEH unwind data); it exists on x86 only, and on
 * other hosts the C library's pair is as plain. */
#if defined(__x86_64__) || defined(__i386__)
typedef void *ExitJb[5];
#define EXIT_SETJMP(jb)  __builtin_setjmp(jb)
#define EXIT_LONGJMP(jb) __builtin_longjmp(jb, 1)
#else
typedef jmp_buf ExitJb;
#define EXIT_SETJMP(jb)  setjmp(jb)
#define EXIT_LONGJMP(jb) longjmp(jb, 1)
#endif

typedef struct {
    uint32_t ctx;
    SDL_Thread *thread;
    SDL_Semaphore *to_ai, *to_main;
    GuestRegs main, ai;
    CpuSnap snap;
    int done;
    int abandoned;      /* restarted by the game: the parked thread is to leave */
    ExitJb exit_jb;     /* jump buffer at the base of the AI thread */
} Coro;

#define CORO_MAX 16
static Coro *g_coro[CORO_MAX];
static SDL_Mutex *g_coro_lock;

static void snap_save(CpuSnap *s)
{
    s->eax = g_eax; s->ecx = g_ecx; s->edx = g_edx;
    s->fs_base = g_fs_base; s->eflags = g_eflags; s->mxcsr = g_mxcsr;
    s->df = g_df; s->fp_top = g_fp_top; s->fp_cmp = g_fp_cmp;
    s->fp_cw = g_fp_control_word; s->fp_cc = g_fp_cc;
    memcpy(s->fp, g_fp_stack, sizeof(s->fp));
    s->xmm[0] = g_xmm0; s->xmm[1] = g_xmm1; s->xmm[2] = g_xmm2; s->xmm[3] = g_xmm3;
    s->xmm[4] = g_xmm4; s->xmm[5] = g_xmm5; s->xmm[6] = g_xmm6; s->xmm[7] = g_xmm7;
    s->mm[0] = g_mm0; s->mm[1] = g_mm1; s->mm[2] = g_mm2; s->mm[3] = g_mm3;
    s->mm[4] = g_mm4; s->mm[5] = g_mm5; s->mm[6] = g_mm6; s->mm[7] = g_mm7;
}

static void snap_load(const CpuSnap *s)
{
    g_eax = s->eax; g_ecx = s->ecx; g_edx = s->edx;
    g_fs_base = s->fs_base; g_eflags = s->eflags; g_mxcsr = s->mxcsr;
    g_df = s->df; g_fp_top = s->fp_top; g_fp_cmp = s->fp_cmp;
    g_fp_control_word = s->fp_cw; g_fp_cc = s->fp_cc;
    memcpy(g_fp_stack, s->fp, sizeof(s->fp));
    g_xmm0 = s->xmm[0]; g_xmm1 = s->xmm[1]; g_xmm2 = s->xmm[2]; g_xmm3 = s->xmm[3];
    g_xmm4 = s->xmm[4]; g_xmm5 = s->xmm[5]; g_xmm6 = s->xmm[6]; g_xmm7 = s->xmm[7];
    g_mm0 = s->mm[0]; g_mm1 = s->mm[1]; g_mm2 = s->mm[2]; g_mm3 = s->mm[3];
    g_mm4 = s->mm[4]; g_mm5 = s->mm[5]; g_mm6 = s->mm[6]; g_mm7 = s->mm[7];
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

static void coro_free(Coro *c)
{
    if (c->thread) SDL_WaitThread(c->thread, NULL);
    if (c->to_ai) SDL_DestroySemaphore(c->to_ai);
    if (c->to_main) SDL_DestroySemaphore(c->to_main);
    SDL_free(c);
}

/* A coroutine the game starts again before it finished (a turn cut short) is
 * parked in a yield, or not started yet. Its thread is woken to leave: it
 * jumps back to its base without touching guest state, and its slot is freed. */
static void coro_abandon(Coro *c)
{
    c->abandoned = 1;
    if (c->thread) SDL_SignalSemaphore(c->to_ai);
    coro_free(c);
}

static Coro *coro_get(uint32_t ctx, int fresh)
{
    int i, free_i = -1;
    Coro *c;
    if (!g_coro_lock) g_coro_lock = SDL_CreateMutex();
    SDL_LockMutex(g_coro_lock);
    for (i = 0; i < CORO_MAX; i++) {
        if (g_coro[i] && g_coro[i]->ctx == ctx) {
            if (!fresh) { SDL_UnlockMutex(g_coro_lock); return g_coro[i]; }
            coro_abandon(g_coro[i]);
            g_coro[i] = NULL;
        }
        if (!g_coro[i] && free_i < 0) free_i = i;
    }
    if (free_i < 0) port_fatal("[AI] too many coroutines\n");
    c = (Coro *)SDL_calloc(1, sizeof(Coro));
    c->ctx = ctx;
    g_coro[free_i] = c;
    SDL_UnlockMutex(g_coro_lock);
    return c;
}

/* Hands the CPU to the other side and waits until it comes back. */
static void handoff(Coro *c, SDL_Semaphore *wake, SDL_Semaphore *wait)
{
    snap_save(&c->snap);
    SDL_SignalSemaphore(wake);
    SDL_WaitSemaphore(wait);
    if (wait == c->to_ai && c->abandoned) EXIT_LONGJMP(c->exit_jb);
    snap_load(&c->snap);
}

static void main_resumed(Coro *c)
{
    regs_load(&c->main);
    g_eax = 1;
    if (c->done) {
        int i;
        SDL_LockMutex(g_coro_lock);
        for (i = 0; i < CORO_MAX; i++) if (g_coro[i] == c) g_coro[i] = NULL;
        SDL_UnlockMutex(g_coro_lock);
        coro_free(c);
    }
}

static int SDLCALL ai_thread(void *arg)
{
    Coro *c = (Coro *)arg;
    uint32_t ctx = c->ctx, target;
    recomp_func_t body;

    SDL_WaitSemaphore(c->to_ai);
    if (c->abandoned) return 0;
    /* Lifted frames are plain C frames: jumping over them unwinds nothing. */
    if (EXIT_SETJMP(c->exit_jb)) return 0;
    snap_load(&c->snap);
    regs_load(&c->ai);
    MEM32(ctx + 0x34) = 1;
    MEM32(ctx + 0xB8) = 1;
    target = MEM32(MEM32(ctx) + 0x1C);
    body = recomp_lookup(target);
    if (!body) port_fatal("[AI] body 0x%08X is not lifted\n", target);
    g_ecx = ctx;
    g_esp -= 4;
    MEM32(g_esp) = AI_BODY_RET;
    body();
    MEM32(ctx + 0xB8) = 0;
    MEM32(ctx + 0x34) = 2;
    c->done = 1;
    snap_save(&c->snap);
    SDL_SignalSemaphore(c->to_main);
    return 0;
}

/* 0x005646D0 start(ctx), stdcall, called on the far side of the stack gap. */
void wa_ai_start(void)
{
    uint32_t entry = g_esp, ctx = MEM32(entry + 4);
    Coro *c = coro_get(ctx, 1);
    SDL_PropertiesID props;

    regs_save(&c->main, entry + 8);
    MEM32(entry - 4) = g_ebp;
    MEM32(entry - 8) = g_esi;
    regs_save(&c->ai, entry - 8);
    c->ai.ebp = entry - 4;
    c->ai.esi = ctx;
    c->to_ai = SDL_CreateSemaphore(0);
    c->to_main = SDL_CreateSemaphore(0);
    props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, (void *)ai_thread);
    SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "wa_ai");
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_USERDATA_POINTER, c);
    SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, AI_HOST_STACK);
    c->thread = SDL_CreateThreadWithProperties(props);
    SDL_DestroyProperties(props);
    if (!c->thread) port_fatal("[AI] cannot create the AI thread: %s\n", SDL_GetError());
    handoff(c, c->to_ai, c->to_main);
    main_resumed(c);
}

/* 0x00564730 yield(ctx), stdcall, on the AI side. */
void wa_ai_yield(void)
{
    uint32_t entry = g_esp, ctx = MEM32(entry + 4);
    Coro *c = coro_get(ctx, 0);

    regs_save(&c->ai, entry + 8);
    handoff(c, c->to_main, c->to_ai);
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
            if (!carve) port_fatal("[AI] 0x00564650 is not lifted\n");
            carve();
        }
        g_eax = 1;
        g_esp = entry + 8;
        return;
    case 1:
        c = coro_get(ctx, 0);
        if (!c->thread) port_fatal("[AI] resume of 0x%08X with no coroutine\n", ctx);
        regs_save(&c->main, entry + 8);
        MEM32(ctx + 0xB8) = 1;
        handoff(c, c->to_ai, c->to_main);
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

recomp_func_t recomp_lookup_manual(uint32_t va)
{
    switch (va) {
    case 0x005646D0u: return wa_ai_start;
    case 0x00564730u: return wa_ai_yield;
    case 0x00564760u: return wa_ai_resume;
    default: return NULL;
    }
}
