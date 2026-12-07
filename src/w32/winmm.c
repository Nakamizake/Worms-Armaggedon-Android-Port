/*
 * WINMM: the clock and multimedia timers. A timer is a host thread that runs
 * as a guest thread and calls the callback (id, 0, user, 0, 0) on time, like
 * the WINMM timer thread does on Windows (WA's sound mixer tick lives there).
 * mmio (WAV loading) comes with the audio phase.
 */
#include <stdio.h>

#include <SDL3/SDL.h>

#include "w32.h"

void thread_init_guest(void);

#define MMTIMER_MAX 16
typedef struct {
    uint32_t id, delay, cb, user, flags;
    SDL_AtomicInt stop;
    SDL_Thread *thread;
    int used;
} MMTimer;

static MMTimer g_mmt[MMTIMER_MAX];
static SDL_Mutex *g_mmt_lock;
static RECOMP_TLS MMTimer *t_mmt_self;

static int SDLCALL mmtimer_main(void *arg)
{
    MMTimer *t = (MMTimer *)arg;
    uint64_t next = SDL_GetTicksNS() + (uint64_t)t->delay * 1000000u;
    thread_init_guest();
    t_mmt_self = t;
    for (;;) {
        uint64_t now = SDL_GetTicksNS();
        uint32_t a[5];
        if (next > now) SDL_DelayPrecise(next - now);
        if (SDL_GetAtomicInt(&t->stop)) break;
        a[0] = t->id; a[1] = 0; a[2] = t->user; a[3] = 0; a[4] = 0;
        guest_call(t->cb, 5, a);
        if (!(t->flags & 1u)) break;                        /* TIME_ONESHOT */
        next += (uint64_t)t->delay * 1000000u;
        now = SDL_GetTicksNS();
        if (next + 200000000u < now) next = now;            /* fell far behind: do not burst */
    }
    return 0;
}

/* timeSetEvent(delay, resolution, proc, user, flags) */
W32(timeSetEvent)
{
    int i;
    MMTimer *t = NULL;
    if (!g_mmt_lock) g_mmt_lock = SDL_CreateMutex();
    if (ARG(4) & 0x30u) {                                   /* TIME_CALLBACK_EVENT_SET / PULSE */
        port_log("[WINMM] timeSetEvent with an event callback (flags %X) not supported\n", ARG(4));
        RET(5, 0);
    }
    SDL_LockMutex(g_mmt_lock);
    for (i = 0; i < MMTIMER_MAX; i++)
        if (!g_mmt[i].used) { t = &g_mmt[i]; break; }
    if (!t) port_fatal("[WINMM] too many timers\n");
    if (t->thread) { SDL_WaitThread(t->thread, NULL); t->thread = NULL; }
    t->used = 1;
    t->id = (uint32_t)i + 1;
    t->delay = ARG(0) ? ARG(0) : 1;
    t->cb = ARG(2);
    t->user = ARG(3);
    t->flags = ARG(4);
    SDL_SetAtomicInt(&t->stop, 0);
    SDL_UnlockMutex(g_mmt_lock);
    {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, (void *)mmtimer_main);
        SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "wa_mmtimer");
        SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_USERDATA_POINTER, t);
        SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, 16u << 20);
        t->thread = SDL_CreateThreadWithProperties(props);
        SDL_DestroyProperties(props);
    }
    if (!t->thread) port_fatal("[WINMM] timer thread: %s\n", SDL_GetError());
    port_log("[WINMM] timeSetEvent(%u ms, proc %08X, user %08X, flags %X) -> %u\n", ARG(0), ARG(2), ARG(3), ARG(4), t->id);
    RET(5, t->id);
}

W32(timeKillEvent)
{
    uint32_t i = ARG(0) - 1;
    MMTimer *t;
    if (i >= MMTIMER_MAX || !g_mmt[i].used) RET(1, 97);    /* MMSYSERR_INVALPARAM */
    t = &g_mmt[i];
    SDL_SetAtomicInt(&t->stop, 1);
    if (t_mmt_self != t && t->thread) {                     /* from its own callback: it ends by itself */
        SDL_WaitThread(t->thread, NULL);
        t->thread = NULL;
    }
    SDL_LockMutex(g_mmt_lock);
    t->used = 0;
    SDL_UnlockMutex(g_mmt_lock);
    RET(1, 0);
}

W32(timeGetTime) { RET(0, (uint32_t)SDL_GetTicks()); }
W32(timeBeginPeriod) { RET(1, 0); }
W32(timeEndPeriod) { RET(1, 0); }
W32(timeGetDevCaps)
{
    if (ARG(1) < 8) RET(2, 97);
    MEM32(ARG(0)) = 1;
    MEM32(ARG(0) + 4) = 1000000;
    RET(2, 0);
}

/* MMTIME {type, value}: milliseconds. */
W32(timeGetSystemTime)
{
    MEM32(ARG(0)) = 1;                                      /* TIME_MS */
    MEM32(ARG(0) + 4) = (uint32_t)SDL_GetTicks();
    RET(2, 0);
}

const W32Export w32_winmm_exports[] = {
    X(timeSetEvent, 5), X(timeKillEvent, 1), X(timeGetTime, 0), X(timeBeginPeriod, 1),
    X(timeEndPeriod, 1), X(timeGetDevCaps, 2), X(timeGetSystemTime, 2),
    XEND
};
