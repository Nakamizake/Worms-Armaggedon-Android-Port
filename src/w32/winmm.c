/*
 * WINMM: the clock and multimedia timers. A timer is a host thread that runs
 * as a guest thread and calls the callback (id, 0, user, 0, 0) on time, like
 * the WINMM timer thread does on Windows (WA's sound mixer tick lives there).
 * mmio reads RIFF files (WA loads its WAVs with it).
 */
#include <stdio.h>

#include <SDL3/SDL.h>

#include "w32.h"
#include "../port/files.h"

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

/* ---- mmio: RIFF reading over host files (WA loads its WAVs this way) ----
 * MMCKINFO = {ckid, cksize, fccType, dwDataOffset, dwFlags}. Chunk search
 * follows Windows: a RIFF/LIST descend leaves the file after the form type,
 * any other chunk after its size field. */

#define MMIO_MAX 64
#define MMIO_BASE 0x00E00001u
#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define MMIOERR_FILENOTFOUND   257u
#define MMIOERR_CHUNKNOTFOUND  265u
#define MMIOERR_CANNOTSEEK     266u

static SDL_IOStream *g_mmio[MMIO_MAX];

static SDL_IOStream *mmio_get(uint32_t h)
{
    uint32_t i = h - MMIO_BASE;
    return i < MMIO_MAX ? g_mmio[i] : NULL;
}

/* mmioOpenA(name, MMIOINFO*, flags): read-only files. */
W32(mmioOpenA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX];
    uint32_t info = ARG(1), flags = ARG(2), i;
    SDL_IOStream *io = NULL;
    if (info && (MEM32(info + 4) || MEM32(info + 8) || MEM32(info + 16))) {
        port_log("[WINMM] mmioOpenA with a custom I/O procedure or memory file (flags %X)\n", flags);
        RET(3, 0);
    }
    if ((flags & 3u) || !ARG(0) || !path_guest_abs(ARGS(0), gabs, sizeof(gabs)) ||
        path_lookup(gabs, host, sizeof(host)) != PATH_FILE || !(io = SDL_IOFromFile(host, "rb"))) {
        if ((flags & 3u)) port_log("[WINMM] mmioOpenA(%s, flags %X): only reading is supported\n", ARG(0) ? ARGS(0) : "", flags);
        if (info) MEM32(info + 12) = MMIOERR_FILENOTFOUND;     /* wErrorRet */
        RET(3, 0);
    }
    for (i = 0; i < MMIO_MAX; i++) if (!g_mmio[i]) break;
    if (i == MMIO_MAX) { SDL_CloseIO(io); port_log("[WINMM] too many mmio files\n"); RET(3, 0); }
    g_mmio[i] = io;
    if (info) MEM32(info + 12) = 0;
    RET(3, MMIO_BASE + i);
}

W32(mmioClose)
{
    uint32_t i = ARG(0) - MMIO_BASE;
    if (i < MMIO_MAX && g_mmio[i]) { SDL_CloseIO(g_mmio[i]); g_mmio[i] = NULL; }
    RET(2, 0);
}

W32(mmioRead)
{
    SDL_IOStream *io = mmio_get(ARG(0));
    int32_t n = (int32_t)ARG(2);
    if (!io || n < 0) RET(3, 0xFFFFFFFFu);
    RET(3, n ? (uint32_t)SDL_ReadIO(io, ARGP(1), (size_t)n) : 0u);
}

W32(mmioSeek)
{
    SDL_IOStream *io = mmio_get(ARG(0));
    Sint64 r;
    if (!io || ARG(2) > 2) RET(3, 0xFFFFFFFFu);
    r = SDL_SeekIO(io, (Sint64)(int32_t)ARG(1), (SDL_IOWhence)ARG(2));
    RET(3, r < 0 ? 0xFFFFFFFFu : (uint32_t)r);
}

/* mmioDescend(h, ck, parent, flags) */
W32(mmioDescend)
{
    SDL_IOStream *io = mmio_get(ARG(0));
    uint32_t ck = ARG(1), parent = ARG(2), flags = ARG(3), want_id = 0, want_type = 0, hdr[3];
    Sint64 pos, end = -1;
    if (!io || !ck) RET(4, MMIOERR_CHUNKNOTFOUND);
    if (parent) end = (Sint64)MEM32(parent + 12) + MEM32(parent + 4);
    if (flags & 0x10u) want_id = MEM32(ck);                                            /* FINDCHUNK */
    else if (flags & 0x20u) { want_id = FOURCC('R','I','F','F'); want_type = MEM32(ck + 8); } /* FINDRIFF */
    else if (flags & 0x40u) { want_id = FOURCC('L','I','S','T'); want_type = MEM32(ck + 8); } /* FINDLIST */
    pos = SDL_TellIO(io);
    for (;;) {
        size_t got;
        if (end >= 0 && pos + 8 > end) break;
        SDL_SeekIO(io, pos, SDL_IO_SEEK_SET);
        got = SDL_ReadIO(io, hdr, 12);
        if (got < 8) break;
        if (!want_id || (hdr[0] == want_id && (!want_type || (got >= 12 && hdr[2] == want_type)))) {
            int form = hdr[0] == FOURCC('R','I','F','F') || hdr[0] == FOURCC('L','I','S','T');
            MEM32(ck) = hdr[0];
            MEM32(ck + 4) = hdr[1];
            MEM32(ck + 8) = form ? hdr[2] : 0;
            MEM32(ck + 12) = (uint32_t)pos + 8;
            MEM32(ck + 16) = 0;
            SDL_SeekIO(io, pos + 8 + (form ? 4 : 0), SDL_IO_SEEK_SET);
            RET(4, 0);
        }
        pos += 8 + (((Sint64)hdr[1] + 1) & ~(Sint64)1);
    }
    RET(4, MMIOERR_CHUNKNOTFOUND);
}

/* mmioAscend(h, ck, flags): past the chunk (and its pad byte). */
W32(mmioAscend)
{
    SDL_IOStream *io = mmio_get(ARG(0));
    uint32_t ck = ARG(1);
    if (!io || !ck) RET(3, MMIOERR_CANNOTSEEK);
    SDL_SeekIO(io, (Sint64)MEM32(ck + 12) + (((Sint64)MEM32(ck + 4) + 1) & ~(Sint64)1), SDL_IO_SEEK_SET);
    RET(3, 0);
}

const W32Export w32_winmm_exports[] = {
    X(timeSetEvent, 5), X(timeKillEvent, 1), X(timeGetTime, 0), X(timeBeginPeriod, 1),
    X(timeEndPeriod, 1), X(timeGetDevCaps, 2), X(timeGetSystemTime, 2),
    X(mmioOpenA, 3), X(mmioClose, 2), X(mmioRead, 3), X(mmioSeek, 3), X(mmioDescend, 4),
    X(mmioAscend, 3),
    XEND
};
