/*
 * KERNEL32: threads and waitable objects (threads, semaphores, events, mutexes).
 *
 * Every waitable is one Waitable: a mutex and condition variable around its
 * state. A guest thread is a host thread with its own guest stack and TIB
 * (thread.c) and a large host stack (lifted code keeps a host frame per guest
 * frame).
 */
#include <SDL3/SDL.h>

#include "w32.h"

#define WAIT_OBJECT_0  0x000u
#define WAIT_TIMEOUT   0x102u
#define WAIT_FAILED    0xFFFFFFFFu
#define STILL_ACTIVE   259u
#define INFINITE_WAIT  0xFFFFFFFFu
#define THREAD_HOST_STACK (64u << 20)

typedef struct {
    int type;               /* H_THREAD, H_SEMAPHORE, H_EVENT, H_MUTEX */
    SDL_Mutex *m;
    SDL_Condition *c;
    int refs;               /* handles open on it, plus 1 while a thread runs */
    int32_t count, max;     /* semaphore count; event/thread: signaled 0/1 */
    int manual_reset;       /* events */
    uint32_t owner;         /* mutex: owner TID */
    int recursion;
    uint32_t exit_code;     /* threads */
    uint32_t start, param;  /* threads */
    SDL_Thread *thread;
    SDL_Semaphore *resume;  /* CREATE_SUSPENDED */
} Waitable;

static SDL_Mutex *g_ref_lock;
static RECOMP_TLS Waitable *t_self;   /* this thread's own object, if anyone asked for one */

void thread_init_guest(void);

static Waitable *wait_new(int type)
{
    Waitable *w = (Waitable *)SDL_calloc(1, sizeof(*w));
    if (!g_ref_lock) g_ref_lock = SDL_CreateMutex();
    w->type = type;
    w->m = SDL_CreateMutex();
    w->c = SDL_CreateCondition();
    w->refs = 1;
    return w;
}

static void wait_unref(Waitable *w)
{
    int left;
    SDL_LockMutex(g_ref_lock);
    left = --w->refs;
    SDL_UnlockMutex(g_ref_lock);
    if (left) return;
    if (w->thread) SDL_DetachThread(w->thread);
    if (w->resume) SDL_DestroySemaphore(w->resume);
    SDL_DestroyCondition(w->c);
    SDL_DestroyMutex(w->m);
    SDL_free(w);
}

static void wait_ref(Waitable *w)
{
    SDL_LockMutex(g_ref_lock);
    w->refs++;
    SDL_UnlockMutex(g_ref_lock);
}

static void closer(uint32_t h, void *obj) { (void)h; wait_unref((Waitable *)obj); }

static void closers_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    handle_set_closer(H_THREAD, closer);
    handle_set_closer(H_SEMAPHORE, closer);
    handle_set_closer(H_EVENT, closer);
    handle_set_closer(H_MUTEX, closer);
}

static uint32_t wait_handle(Waitable *w)
{
    closers_init();
    return handle_new(w->type, w);
}

static Waitable *wait_get(uint32_t h)
{
    int t = handle_type(h);
    if (t == H_THREAD || t == H_SEMAPHORE || t == H_EVENT || t == H_MUTEX)
        return (Waitable *)handle_get(h, t);
    return NULL;
}

/* ---- threads ---- */

static int SDLCALL thread_main(void *arg)
{
    Waitable *w = (Waitable *)arg;
    uint32_t code;
    thread_init_guest();
    t_self = w;
    if (w->resume) SDL_WaitSemaphore(w->resume);
    code = guest_call(w->start, 1, &w->param);
    SDL_LockMutex(w->m);
    w->exit_code = code;
    w->count = 1;
    SDL_BroadcastCondition(w->c);
    SDL_UnlockMutex(w->m);
    wait_unref(w);
    return 0;
}

/* CreateThread(sa, stack, start, param, flags, tid*) */
W32(CreateThread)
{
    Waitable *w = wait_new(H_THREAD);
    SDL_PropertiesID props;
    uint32_t h;
    w->start = ARG(2);
    w->param = ARG(3);
    w->exit_code = STILL_ACTIVE;
    w->refs = 2;                           /* the handle and the running thread */
    if (ARG(4) & 4u) w->resume = SDL_CreateSemaphore(0);
    h = wait_handle(w);
    props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, (void *)thread_main);
    SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "wa_guest");
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_USERDATA_POINTER, w);
    SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, THREAD_HOST_STACK);
    w->thread = SDL_CreateThreadWithProperties(props);
    SDL_DestroyProperties(props);
    if (!w->thread) port_fatal("[K32] CreateThread: %s\n", SDL_GetError());
    if (ARG(5)) MEM32(ARG(5)) = (uint32_t)SDL_GetThreadID(w->thread);
    if (w32_trace) port_log("[K32] thread %08X start %08X param %08X\n", h, ARG(2), ARG(3));
    RET(6, h);
}

W32(ResumeThread)
{
    Waitable *w = (Waitable *)handle_get(ARG(0), H_THREAD);
    if (!w) RET(1, 0xFFFFFFFFu);
    if (w->resume) { SDL_SignalSemaphore(w->resume); RET(1, 1); }
    RET(1, 0);
}

W32(GetExitCodeThread)
{
    Waitable *w = (Waitable *)handle_get(ARG(0), H_THREAD);
    if (!w) { set_last_error(ERROR_INVALID_HANDLE); RET(2, 0); }
    SDL_LockMutex(w->m);
    MEM32(ARG(1)) = w->exit_code;
    SDL_UnlockMutex(w->m);
    RET(2, 1);
}

W32(SetThreadPriority) { RET(2, 1); }
W32(GetThreadPriority) { RET(1, 0); }

/* DuplicateHandle(srcProc, src, dstProc, dst*, access, inherit, options) */
W32(DuplicateHandle)
{
    uint32_t src = ARG(1), h;
    Waitable *w;
    if (src == 0xFFFFFFFEu) {
        /* The current thread: give it an object (it cannot be waited on to end
         * unless created by CreateThread). */
        if (!t_self) { t_self = wait_new(H_THREAD); t_self->exit_code = STILL_ACTIVE; }
        w = t_self;
        wait_ref(w);
    } else if (src == 0xFFFFFFFFu) {
        port_log("[K32] DuplicateHandle of the process handle\n");
        if (ARG(3)) MEM32(ARG(3)) = 0xFFFFFFFFu;
        RET(7, 1);
    } else {
        w = wait_get(src);
        if (!w) port_fatal("[K32] DuplicateHandle of handle %08X (type %d)\n", src, handle_type(src));
        wait_ref(w);
    }
    h = wait_handle(w);
    if (ARG(3)) MEM32(ARG(3)) = h;
    if (ARG(6) & 1u) {                      /* DUPLICATE_CLOSE_SOURCE */
        if (src < 0xFFFFFFFEu) { wait_unref(w); handle_free(src); }
    }
    RET(7, 1);
}

/* ---- semaphores, events, mutexes ---- */

W32(CreateSemaphoreA)
{
    Waitable *w = wait_new(H_SEMAPHORE);
    w->count = (int32_t)ARG(1);
    w->max = (int32_t)ARG(2);
    if (ARG(3)) port_log("[K32] named semaphore %s is private here\n", ARGS(3));
    set_last_error(0);
    RET(4, wait_handle(w));
}

W32(ReleaseSemaphore)
{
    Waitable *w = (Waitable *)handle_get(ARG(0), H_SEMAPHORE);
    if (!w) { set_last_error(ERROR_INVALID_HANDLE); RET(3, 0); }
    SDL_LockMutex(w->m);
    if (w->count + (int32_t)ARG(1) > w->max) {
        SDL_UnlockMutex(w->m);
        set_last_error(298);                /* ERROR_TOO_MANY_POSTS */
        RET(3, 0);
    }
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)w->count;
    w->count += (int32_t)ARG(1);
    SDL_BroadcastCondition(w->c);
    SDL_UnlockMutex(w->m);
    RET(3, 1);
}

W32(CreateEventA)
{
    Waitable *w = wait_new(H_EVENT);
    w->manual_reset = ARG(1) != 0;
    w->count = ARG(2) != 0;
    if (ARG(3)) port_log("[K32] named event %s is private here\n", ARGS(3));
    set_last_error(0);
    RET(4, wait_handle(w));
}

static int event_set(uint32_t h, int value)
{
    Waitable *w = (Waitable *)handle_get(h, H_EVENT);
    if (!w) return 0;
    SDL_LockMutex(w->m);
    w->count = value;
    if (value) SDL_BroadcastCondition(w->c);
    SDL_UnlockMutex(w->m);
    return 1;
}

W32(SetEvent) { RET(1, event_set(ARG(0), 1)); }
W32(ResetEvent) { RET(1, event_set(ARG(0), 0)); }

W32(CreateMutexA)
{
    Waitable *w = wait_new(H_MUTEX);
    if (ARG(1)) { w->owner = MEM32(g_fs_base + TIB_TID); w->recursion = 1; }
    if (ARG(2)) port_log("[K32] named mutex %s is private here\n", ARGS(2));
    set_last_error(0);
    RET(3, wait_handle(w));
}

W32(ReleaseMutex)
{
    Waitable *w = (Waitable *)handle_get(ARG(0), H_MUTEX);
    uint32_t me = MEM32(g_fs_base + TIB_TID);
    if (!w) { set_last_error(ERROR_INVALID_HANDLE); RET(1, 0); }
    SDL_LockMutex(w->m);
    if (w->owner != me) { SDL_UnlockMutex(w->m); set_last_error(288); RET(1, 0); }
    if (!--w->recursion) { w->owner = 0; SDL_BroadcastCondition(w->c); }
    SDL_UnlockMutex(w->m);
    RET(1, 1);
}

/* ---- waiting ---- */

/* Takes the object if it is signaled (w->m held). */
static int try_take(Waitable *w, uint32_t me)
{
    switch (w->type) {
    case H_SEMAPHORE:
        if (w->count > 0) { w->count--; return 1; }
        return 0;
    case H_EVENT:
        if (!w->count) return 0;
        if (!w->manual_reset) w->count = 0;
        return 1;
    case H_MUTEX:
        if (w->owner && w->owner != me) return 0;
        w->owner = me;
        w->recursion++;
        return 1;
    default:                                /* threads: signaled once ended */
        return w->count != 0;
    }
}

static uint32_t wait_one(Waitable *w, uint32_t ms)
{
    uint32_t me = MEM32(g_fs_base + TIB_TID), r = WAIT_OBJECT_0;
    uint64_t deadline = SDL_GetTicks() + ms;
    SDL_LockMutex(w->m);
    while (!try_take(w, me)) {
        if (ms == 0) { r = WAIT_TIMEOUT; break; }
        if (ms == INFINITE_WAIT) {
            SDL_WaitCondition(w->c, w->m);
        } else {
            uint64_t now = SDL_GetTicks();
            if (now >= deadline) { r = WAIT_TIMEOUT; break; }
            SDL_WaitConditionTimeout(w->c, w->m, (Sint32)(deadline - now));
        }
    }
    SDL_UnlockMutex(w->m);
    return r;
}

W32(WaitForSingleObject)
{
    Waitable *w = wait_get(ARG(0));
    if (!w) {
        port_log("[K32] WaitForSingleObject on %08X (type %d)\n", ARG(0), handle_type(ARG(0)));
        set_last_error(ERROR_INVALID_HANDLE);
        RET(2, WAIT_FAILED);
    }
    RET(2, wait_one(w, ARG(1)));
}

/* Polls (1 ms steps): only used if the game asks for it by name. */
W32(WaitForMultipleObjects)
{
    uint32_t n = ARG(0), arr = ARG(1), all = ARG(2), ms = ARG(3), i;
    uint64_t deadline = SDL_GetTicks() + ms;
    if (all) port_fatal("[K32] WaitForMultipleObjects(wait all) is not implemented\n");
    for (;;) {
        for (i = 0; i < n; i++) {
            Waitable *w = wait_get(MEM32(arr + 4 * i));
            if (w && wait_one(w, 0) == WAIT_OBJECT_0) RET(4, WAIT_OBJECT_0 + i);
        }
        if (ms != INFINITE_WAIT && SDL_GetTicks() >= deadline) RET(4, WAIT_TIMEOUT);
        SDL_Delay(1);
    }
}

const W32Export w32_kernel32_exports_sync[] = {
    X(CreateThread, 6), X(ResumeThread, 1), X(GetExitCodeThread, 2), X(SetThreadPriority, 2),
    X(GetThreadPriority, 1), X(DuplicateHandle, 7),
    X(CreateSemaphoreA, 4), X(ReleaseSemaphore, 3), X(CreateEventA, 4), X(SetEvent, 1),
    X(ResetEvent, 1), X(CreateMutexA, 3), X(ReleaseMutex, 1),
    X(WaitForSingleObject, 2), X(WaitForMultipleObjects, 4),
    XEND
};
