/*
 * USER32: message queues, sent messages, timers, DefWindowProc, focus and
 * activation, and the SDL window with its input.
 *
 * Each guest thread that touches messages has a queue. Posted and input
 * messages share one FIFO; WM_QUIT, WM_PAINT and WM_TIMER are made when the
 * queue has nothing else, as on Windows. A message sent to a window of another
 * thread waits in the target's queue until that thread looks at its messages.
 *
 * One top-level window (the first visible unowned one: WA's main frame) is an
 * SDL window whose drawable is the window's client area. Screen coordinates are
 * the guest's own: a pixel of the SDL window is client origin + pixel.
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"
#include "touchpad.h"

/* ------------------------------------------------------------------ */
/* Queues                                                              */
/* ------------------------------------------------------------------ */

typedef struct { uint32_t hwnd, msg, wp, lp, time; int32_t x, y; } QMsg;

typedef struct SendReq {
    uint32_t hwnd, msg, wp, lp, result;
    int done;
    struct MsgQueue *from;
    struct SendReq *next;
} SendReq;

typedef struct MsgQueue {
    uint32_t tid;
    SDL_Condition *cond;
    QMsg *q;
    int count, cap;
    int quit;
    uint32_t quit_code;
    SendReq *sends;
    uint32_t last_time;
    int32_t last_x, last_y;
} MsgQueue;

#define QUEUE_MAX 32
static MsgQueue g_queues[QUEUE_MAX];
static int g_nqueues;
static SDL_Mutex *g_mq_lock;
static uint32_t g_wake_event;

static uint32_t g_sdl_tid;           /* the thread that owns the SDL window (pumps events) */

static uint32_t cur_tid(void) { return MEM32(g_fs_base + TIB_TID); }

static void mq_init(void)
{
    if (g_mq_lock) return;
    g_mq_lock = SDL_CreateMutex();
}

/* Caller holds g_mq_lock. */
static MsgQueue *queue_for(uint32_t tid)
{
    int i;
    for (i = 0; i < g_nqueues; i++)
        if (g_queues[i].tid == tid) return &g_queues[i];
    if (g_nqueues == QUEUE_MAX) port_fatal("[USER] too many message queues\n");
    g_queues[g_nqueues].tid = tid;
    g_queues[g_nqueues].cond = SDL_CreateCondition();
    return &g_queues[g_nqueues++];
}

static void wake(MsgQueue *q)
{
    SDL_BroadcastCondition(q->cond);
    if (q->tid == g_sdl_tid && g_wake_event) {
        SDL_Event e;
        SDL_zero(e);
        e.type = g_wake_event;
        SDL_PushEvent(&e);
    }
}

/* Caller holds g_mq_lock. front = put it first (TranslateMessage's WM_CHAR). */
static void enqueue(MsgQueue *q, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp, int front)
{
    QMsg *m;
    if (q->count == q->cap) {
        q->cap = q->cap ? q->cap * 2 : 64;
        if (q->cap > 65536) {
            port_log("[USER] queue of thread %X is full; dropping %04X\n", q->tid, msg);
            q->cap /= 2;
            return;
        }
        q->q = (QMsg *)SDL_realloc(q->q, sizeof(QMsg) * (size_t)q->cap);
    }
    if (front) {
        memmove(q->q + 1, q->q, sizeof(QMsg) * (size_t)q->count);
        m = q->q;
    } else {
        m = q->q + q->count;
    }
    q->count++;
    m->hwnd = hwnd;
    m->msg = msg;
    m->wp = wp;
    m->lp = lp;
    m->time = (uint32_t)SDL_GetTicks();
    m->x = g_mouse_x;
    m->y = g_mouse_y;
    wake(q);
}

int post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Wnd *w = NULL;
    uint32_t tid;
    mq_init();
    if (hwnd) {
        w = wnd_get(hwnd);
        if (!w) { set_last_error(1400); return 0; }
        tid = w->tid;
    } else {
        tid = cur_tid();
    }
    SDL_LockMutex(g_mq_lock);
    enqueue(queue_for(tid), hwnd, msg, wp, lp, 0);
    SDL_UnlockMutex(g_mq_lock);
    return 1;
}

/* Runs the messages other threads sent to this one. Caller holds g_mq_lock. */
static void run_sends(MsgQueue *q)
{
    while (q->sends) {
        SendReq *r = q->sends;
        Wnd *w;
        q->sends = r->next;
        SDL_UnlockMutex(g_mq_lock);
        w = wnd_get(r->hwnd);
        r->result = w ? call_wndproc(w->wndproc, r->hwnd, r->msg, r->wp, r->lp) : 0;
        SDL_LockMutex(g_mq_lock);
        r->done = 1;
        wake(r->from);
    }
}

uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Wnd *w = wnd_get(hwnd);
    uint32_t me;
    SendReq r;
    MsgQueue *mine, *target;
    if (!w) return 0;
    me = cur_tid();
    if (w->tid == me) return call_wndproc(w->wndproc, hwnd, msg, wp, lp);

    /* Another thread's window: queue it there and wait, running what others send us. */
    mq_init();
    SDL_zero(r);
    r.hwnd = hwnd; r.msg = msg; r.wp = wp; r.lp = lp;
    SDL_LockMutex(g_mq_lock);
    mine = queue_for(me);
    target = queue_for(w->tid);
    r.from = mine;
    {
        SendReq **pp = &target->sends;
        while (*pp) pp = &(*pp)->next;
        *pp = &r;
    }
    wake(target);
    while (!r.done) {
        run_sends(mine);
        if (!r.done) SDL_WaitConditionTimeout(mine->cond, g_mq_lock, 20);
    }
    SDL_UnlockMutex(g_mq_lock);
    return r.result;
}

/* ------------------------------------------------------------------ */
/* Timers                                                              */
/* ------------------------------------------------------------------ */

#define TIMER_MAX 64
typedef struct { uint32_t hwnd, id, proc, tid, elapse; uint64_t due; int used; } Timer;
static Timer g_timers[TIMER_MAX];
static uint32_t g_next_timer_id = 0x7F00;

W32(SetTimer)
{
    uint32_t hwnd = ARG(0), id = ARG(1), elapse = ARG(2), proc = ARG(3);
    int i, free_i = -1;
    Wnd *w = wnd_get(hwnd);
    if (hwnd && !w) { set_last_error(1400); RET(4, 0); }
    if (elapse < 10) elapse = 10;
    mq_init();
    SDL_LockMutex(g_mq_lock);
    if (!hwnd) id = g_next_timer_id++;
    for (i = 0; i < TIMER_MAX; i++) {
        if (g_timers[i].used && hwnd && g_timers[i].hwnd == hwnd && g_timers[i].id == id) { free_i = i; break; }
        if (!g_timers[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) port_fatal("[USER] too many timers\n");
    g_timers[free_i].used = 1;
    g_timers[free_i].hwnd = hwnd;
    g_timers[free_i].id = id;
    g_timers[free_i].proc = proc;
    g_timers[free_i].tid = w ? w->tid : cur_tid();
    g_timers[free_i].elapse = elapse;
    g_timers[free_i].due = SDL_GetTicks() + elapse;
    SDL_UnlockMutex(g_mq_lock);
    if (w32_trace) port_log("[USER] SetTimer(%08X, %u, %u ms, proc %08X)\n", hwnd, id, elapse, proc);
    RET(4, id ? id : 1);
}

W32(KillTimer)
{
    int i, found = 0;
    mq_init();
    SDL_LockMutex(g_mq_lock);
    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].used && g_timers[i].hwnd == ARG(0) && g_timers[i].id == ARG(1)) {
            g_timers[i].used = 0;
            found = 1;
        }
    SDL_UnlockMutex(g_mq_lock);
    RET(2, found);
}

static int timer_proc_known(uint32_t proc)
{
    int i;
    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].used && g_timers[i].proc == proc) return 1;
    return 0;
}

/* ms until this thread's next timer (capped). Caller holds g_mq_lock. */
static uint32_t next_timer_ms(uint32_t tid, uint32_t cap)
{
    uint64_t now = SDL_GetTicks();
    int i;
    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].used && g_timers[i].tid == tid) {
            uint64_t d = g_timers[i].due > now ? g_timers[i].due - now : 0;
            if (d < cap) cap = (uint32_t)d;
        }
    return cap;
}

/* ------------------------------------------------------------------ */
/* Focus, activation, capture                                          */
/* ------------------------------------------------------------------ */

uint32_t g_focus, g_active, g_capture;
static int g_app_active;
static int g_kb_auto;
static int text_edit(uint32_t h);

uint32_t set_focus(uint32_t h)
{
    uint32_t old = g_focus;
    if (h && !wnd_get(h)) return 0;
    if (h == old) return old;
    if (h) {
        uint32_t top = wnd_top_level(h);
        if (top != g_active) {
            set_active(top);
            if (g_focus == h) return old;
        }
    }
    g_focus = h;
    if (old && wnd_get(old)) send_message(old, WM_KILLFOCUS, h, 0);
    if (h && g_focus == h && wnd_get(h)) send_message(h, WM_SETFOCUS, old, 0);
    if (g_kb_auto && h && g_focus == h && !text_edit(h)) user_keyboard_hide();   /* left the text boxes */
    return old;
}

static void activate_app(int on)
{
    uint32_t tops[256];
    int n, i;
    if (g_app_active == on) return;
    g_app_active = on;
    n = wnd_top_levels(tops, 256);
    for (i = 0; i < n; i++)
        if (wnd_get(tops[i])) send_message(tops[i], WM_ACTIVATEAPP, (uint32_t)on, on ? cur_tid() : 0);
}

void set_active(uint32_t h)
{
    uint32_t old = g_active;
    if (h && !wnd_get(h)) return;
    if (h == old) return;
    g_active = h;
    if (h) activate_app(1);
    if (old && wnd_get(old)) {
        send_message(old, WM_NCACTIVATE, 0, 0);
        if (wnd_get(old)) send_message(old, WM_ACTIVATE, 0, h);
    }
    if (!h) {
        set_focus(0);
        activate_app(0);
        return;
    }
    if (g_active == h && wnd_get(h)) {
        Wnd *w = wnd_get(h);
        send_message(h, WM_NCACTIVATE, 1, 0);
        if (wnd_get(h)) send_message(h, WM_ACTIVATE, (w->style & WS_MINIMIZE) ? 0x10001u : 1u, old);
    }
}

W32(SetFocus) { RET(1, set_focus(ARG(0) == HWND_DESKTOP_VALUE ? 0 : ARG(0))); }
W32(GetFocus) { RET(0, g_focus); }
W32(SetActiveWindow)
{
    uint32_t old = g_active;
    set_active(wnd_top_level(ARG(0)));
    RET(1, old);
}
W32(GetActiveWindow) { RET(0, g_active); }
W32(GetForegroundWindow) { RET(0, g_active); }
W32(SetForegroundWindow) { set_active(wnd_top_level(ARG(0))); RET(1, 1); }

W32(SetCapture)
{
    uint32_t old = g_capture;
    g_capture = ARG(0);
    if (old && old != g_capture && wnd_get(old)) send_message(old, WM_CAPTURECHANGED, 0, g_capture);
    if (user_sdl_window()) SDL_CaptureMouse(g_capture != 0);
    RET(1, old);
}
W32(GetCapture) { RET(0, g_capture); }
W32(ReleaseCapture)
{
    uint32_t old = g_capture;
    g_capture = 0;
    if (old && wnd_get(old)) send_message(old, WM_CAPTURECHANGED, 0, 0);
    if (user_sdl_window()) SDL_CaptureMouse(false);
    RET(0, 1);
}
W32(ClipCursor) { RET(1, 1); }   /* the SDL window keeps the mouse well enough */

/* ------------------------------------------------------------------ */
/* DefWindowProc                                                       */
/* ------------------------------------------------------------------ */

uint32_t def_window_proc(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Wnd *w = wnd_get(hwnd);
    if (!w) return 0;
    switch (msg) {
    case WM_NCCREATE:
        return 1;
    case WM_SETTEXT:
        snprintf(w->text, sizeof(w->text), "%s", lp ? GSTR(lp) : "");
        if (hwnd == user_sdl_hwnd()) user_sdl_sync(w);
        return 1;
    case WM_GETTEXT: {
        size_t L = strlen(w->text);
        if (!wp) return 0;
        if (L >= wp) L = wp - 1;
        memcpy(G2H(lp), w->text, L);
        MEM8(lp + L) = 0;
        return (uint32_t)L;
    }
    case WM_GETTEXTLENGTH:
        return (uint32_t)strlen(w->text);
    case WM_CLOSE:
        wnd_destroy(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        w->invalid = 0;
        return 0;
    case WM_NCHITTEST:
        return 1;                                       /* HTCLIENT */
    case WM_SETCURSOR:
        if ((w->style & WS_CHILD) && wnd_get(w->parent) &&
            send_message(w->parent, WM_SETCURSOR, wp, lp))
            return 1;
        if ((lp & 0xFFFF) == 1 && w->cls->cursor) user_set_cursor(w->cls->cursor);
        return 0;
    case WM_NCACTIVATE:
        return 1;
    case WM_MOUSEACTIVATE:
        if ((w->style & WS_CHILD) && wnd_get(w->parent)) {
            uint32_t r = send_message(w->parent, WM_MOUSEACTIVATE, wp, lp);
            if (r) return r;
        }
        return 1;                                       /* MA_ACTIVATE */
    case WM_ACTIVATE:
        if ((wp & 0xFFFF) && !(wp >> 16)) set_focus(hwnd);
        return 0;
    case WM_WINDOWPOSCHANGED: {
        uint32_t flags = MEM32(lp + 24);
        if (!(flags & 0x800u))
            send_message(hwnd, WM_MOVE, 0, (uint32_t)(uint16_t)(w->x + w->bl) | ((uint32_t)(uint16_t)(w->y + w->bt) << 16));
        if (!(flags & 0x1000u) && wnd_get(hwnd))
            send_message(hwnd, WM_SIZE, 0, (uint32_t)(w->w - w->bl - w->br) | ((uint32_t)(w->h - w->bt - w->bb) << 16));
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0u) == 0xF060u) send_message(hwnd, WM_CLOSE, 0, 0);   /* SC_CLOSE */
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == 0x73 && (lp & 0x20000000u))                              /* Alt+F4 */
            post_message(wnd_top_level(hwnd), WM_SYSCOMMAND, 0xF060u, 0);
        return 0;
    case WM_CANCELMODE:
        if (g_capture == hwnd) g_capture = 0;
        return 0;
    case WM_SETFONT:
        w->font = wp;
        return 0;
    case WM_GETFONT:
        return w->font;
    case WM_MOUSEWHEEL:
        if ((w->style & WS_CHILD) && wnd_get(w->parent)) return send_message(w->parent, msg, wp, lp);
        return 0;
    case 0x0011:                                        /* WM_QUERYENDSESSION */
    case 0x0013:                                        /* WM_QUERYOPEN */
        return 1;
    default:
        return 0;
    }
}

W32(DefWindowProcA) { RET(4, def_window_proc(ARG(0), ARG(1), ARG(2), ARG(3))); }
W32(CallWindowProcA) { RET(5, call_wndproc(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4))); }

W32(SendMessageA)
{
    if (ARG(0) == 0xFFFFu) {                            /* HWND_BROADCAST */
        uint32_t tops[256];
        int n = wnd_top_levels(tops, 256), i;
        for (i = 0; i < n; i++) send_message(tops[i], ARG(1), ARG(2), ARG(3));
        RET(4, 1);
    }
    RET(4, send_message(ARG(0), ARG(1), ARG(2), ARG(3)));
}

W32(PostMessageA)
{
    if (ARG(0) == 0xFFFFu) {
        uint32_t tops[256];
        int n = wnd_top_levels(tops, 256), i;
        for (i = 0; i < n; i++) post_message(tops[i], ARG(1), ARG(2), ARG(3));
        RET(4, 1);
    }
    RET(4, post_message(ARG(0), ARG(1), ARG(2), ARG(3)));
}

W32(PostThreadMessageA)
{
    mq_init();
    SDL_LockMutex(g_mq_lock);
    enqueue(queue_for(ARG(0)), 0, ARG(1), ARG(2), ARG(3), 0);
    SDL_UnlockMutex(g_mq_lock);
    RET(4, 1);
}

W32(PostQuitMessage)
{
    MsgQueue *q;
    mq_init();
    SDL_LockMutex(g_mq_lock);
    q = queue_for(cur_tid());
    q->quit = 1;
    q->quit_code = ARG(0);
    wake(q);
    SDL_UnlockMutex(g_mq_lock);
    port_log("[USER] PostQuitMessage(%d)\n", (int)ARG(0));
    RET(1, 0);
}

W32(InSendMessage) { RET(0, 0); }

/* ------------------------------------------------------------------ */
/* Keyboard tables                                                     */
/* ------------------------------------------------------------------ */

typedef struct { uint16_t sc; uint8_t vk, scan, ext, lrvk; } KeyMap;

static const KeyMap g_keys[] = {
    { SDL_SCANCODE_A, 'A', 0x1E, 0, 0 }, { SDL_SCANCODE_B, 'B', 0x30, 0, 0 }, { SDL_SCANCODE_C, 'C', 0x2E, 0, 0 },
    { SDL_SCANCODE_D, 'D', 0x20, 0, 0 }, { SDL_SCANCODE_E, 'E', 0x12, 0, 0 }, { SDL_SCANCODE_F, 'F', 0x21, 0, 0 },
    { SDL_SCANCODE_G, 'G', 0x22, 0, 0 }, { SDL_SCANCODE_H, 'H', 0x23, 0, 0 }, { SDL_SCANCODE_I, 'I', 0x17, 0, 0 },
    { SDL_SCANCODE_J, 'J', 0x24, 0, 0 }, { SDL_SCANCODE_K, 'K', 0x25, 0, 0 }, { SDL_SCANCODE_L, 'L', 0x26, 0, 0 },
    { SDL_SCANCODE_M, 'M', 0x32, 0, 0 }, { SDL_SCANCODE_N, 'N', 0x31, 0, 0 }, { SDL_SCANCODE_O, 'O', 0x18, 0, 0 },
    { SDL_SCANCODE_P, 'P', 0x19, 0, 0 }, { SDL_SCANCODE_Q, 'Q', 0x10, 0, 0 }, { SDL_SCANCODE_R, 'R', 0x13, 0, 0 },
    { SDL_SCANCODE_S, 'S', 0x1F, 0, 0 }, { SDL_SCANCODE_T, 'T', 0x14, 0, 0 }, { SDL_SCANCODE_U, 'U', 0x16, 0, 0 },
    { SDL_SCANCODE_V, 'V', 0x2F, 0, 0 }, { SDL_SCANCODE_W, 'W', 0x11, 0, 0 }, { SDL_SCANCODE_X, 'X', 0x2D, 0, 0 },
    { SDL_SCANCODE_Y, 'Y', 0x15, 0, 0 }, { SDL_SCANCODE_Z, 'Z', 0x2C, 0, 0 },
    { SDL_SCANCODE_1, '1', 0x02, 0, 0 }, { SDL_SCANCODE_2, '2', 0x03, 0, 0 }, { SDL_SCANCODE_3, '3', 0x04, 0, 0 },
    { SDL_SCANCODE_4, '4', 0x05, 0, 0 }, { SDL_SCANCODE_5, '5', 0x06, 0, 0 }, { SDL_SCANCODE_6, '6', 0x07, 0, 0 },
    { SDL_SCANCODE_7, '7', 0x08, 0, 0 }, { SDL_SCANCODE_8, '8', 0x09, 0, 0 }, { SDL_SCANCODE_9, '9', 0x0A, 0, 0 },
    { SDL_SCANCODE_0, '0', 0x0B, 0, 0 },
    { SDL_SCANCODE_RETURN, 0x0D, 0x1C, 0, 0 }, { SDL_SCANCODE_ESCAPE, 0x1B, 0x01, 0, 0 },
    { SDL_SCANCODE_BACKSPACE, 0x08, 0x0E, 0, 0 }, { SDL_SCANCODE_TAB, 0x09, 0x0F, 0, 0 },
    { SDL_SCANCODE_SPACE, 0x20, 0x39, 0, 0 },
    { SDL_SCANCODE_MINUS, 0xBD, 0x0C, 0, 0 }, { SDL_SCANCODE_EQUALS, 0xBB, 0x0D, 0, 0 },
    { SDL_SCANCODE_LEFTBRACKET, 0xDB, 0x1A, 0, 0 }, { SDL_SCANCODE_RIGHTBRACKET, 0xDD, 0x1B, 0, 0 },
    { SDL_SCANCODE_BACKSLASH, 0xDC, 0x2B, 0, 0 }, { SDL_SCANCODE_SEMICOLON, 0xBA, 0x27, 0, 0 },
    { SDL_SCANCODE_APOSTROPHE, 0xDE, 0x28, 0, 0 }, { SDL_SCANCODE_GRAVE, 0xC0, 0x29, 0, 0 },
    { SDL_SCANCODE_COMMA, 0xBC, 0x33, 0, 0 }, { SDL_SCANCODE_PERIOD, 0xBE, 0x34, 0, 0 },
    { SDL_SCANCODE_SLASH, 0xBF, 0x35, 0, 0 }, { SDL_SCANCODE_CAPSLOCK, 0x14, 0x3A, 0, 0 },
    { SDL_SCANCODE_NONUSBACKSLASH, 0xE2, 0x56, 0, 0 }, { SDL_SCANCODE_INTERNATIONAL1, 0xC1, 0x73, 0, 0 },
    { SDL_SCANCODE_KP_COMMA, 0xC2, 0x7E, 0, 0 },
    { SDL_SCANCODE_F1, 0x70, 0x3B, 0, 0 }, { SDL_SCANCODE_F2, 0x71, 0x3C, 0, 0 }, { SDL_SCANCODE_F3, 0x72, 0x3D, 0, 0 },
    { SDL_SCANCODE_F4, 0x73, 0x3E, 0, 0 }, { SDL_SCANCODE_F5, 0x74, 0x3F, 0, 0 }, { SDL_SCANCODE_F6, 0x75, 0x40, 0, 0 },
    { SDL_SCANCODE_F7, 0x76, 0x41, 0, 0 }, { SDL_SCANCODE_F8, 0x77, 0x42, 0, 0 }, { SDL_SCANCODE_F9, 0x78, 0x43, 0, 0 },
    { SDL_SCANCODE_F10, 0x79, 0x44, 0, 0 }, { SDL_SCANCODE_F11, 0x7A, 0x57, 0, 0 }, { SDL_SCANCODE_F12, 0x7B, 0x58, 0, 0 },
    { SDL_SCANCODE_PRINTSCREEN, 0x2C, 0x37, 1, 0 }, { SDL_SCANCODE_SCROLLLOCK, 0x91, 0x46, 0, 0 },
    { SDL_SCANCODE_PAUSE, 0x13, 0x45, 0, 0 },
    { SDL_SCANCODE_INSERT, 0x2D, 0x52, 1, 0 }, { SDL_SCANCODE_HOME, 0x24, 0x47, 1, 0 },
    { SDL_SCANCODE_PAGEUP, 0x21, 0x49, 1, 0 }, { SDL_SCANCODE_DELETE, 0x2E, 0x53, 1, 0 },
    { SDL_SCANCODE_END, 0x23, 0x4F, 1, 0 }, { SDL_SCANCODE_PAGEDOWN, 0x22, 0x51, 1, 0 },
    { SDL_SCANCODE_RIGHT, 0x27, 0x4D, 1, 0 }, { SDL_SCANCODE_LEFT, 0x25, 0x4B, 1, 0 },
    { SDL_SCANCODE_DOWN, 0x28, 0x50, 1, 0 }, { SDL_SCANCODE_UP, 0x26, 0x48, 1, 0 },
    { SDL_SCANCODE_NUMLOCKCLEAR, 0x90, 0x45, 1, 0 }, { SDL_SCANCODE_KP_DIVIDE, 0x6F, 0x35, 1, 0 },
    { SDL_SCANCODE_KP_MULTIPLY, 0x6A, 0x37, 0, 0 }, { SDL_SCANCODE_KP_MINUS, 0x6D, 0x4A, 0, 0 },
    { SDL_SCANCODE_KP_PLUS, 0x6B, 0x4E, 0, 0 }, { SDL_SCANCODE_KP_ENTER, 0x0D, 0x1C, 1, 0 },
    { SDL_SCANCODE_KP_1, 0x61, 0x4F, 0, 0 }, { SDL_SCANCODE_KP_2, 0x62, 0x50, 0, 0 }, { SDL_SCANCODE_KP_3, 0x63, 0x51, 0, 0 },
    { SDL_SCANCODE_KP_4, 0x64, 0x4B, 0, 0 }, { SDL_SCANCODE_KP_5, 0x65, 0x4C, 0, 0 }, { SDL_SCANCODE_KP_6, 0x66, 0x4D, 0, 0 },
    { SDL_SCANCODE_KP_7, 0x67, 0x47, 0, 0 }, { SDL_SCANCODE_KP_8, 0x68, 0x48, 0, 0 }, { SDL_SCANCODE_KP_9, 0x69, 0x49, 0, 0 },
    { SDL_SCANCODE_KP_0, 0x60, 0x52, 0, 0 }, { SDL_SCANCODE_KP_PERIOD, 0x6E, 0x53, 0, 0 },
    { SDL_SCANCODE_LCTRL, 0x11, 0x1D, 0, 0xA2 }, { SDL_SCANCODE_LSHIFT, 0x10, 0x2A, 0, 0xA0 },
    { SDL_SCANCODE_LALT, 0x12, 0x38, 0, 0xA4 }, { SDL_SCANCODE_LGUI, 0x5B, 0x5B, 1, 0 },
    { SDL_SCANCODE_RCTRL, 0x11, 0x1D, 1, 0xA3 }, { SDL_SCANCODE_RSHIFT, 0x10, 0x36, 0, 0xA1 },
    { SDL_SCANCODE_RALT, 0x12, 0x38, 1, 0xA5 }, { SDL_SCANCODE_RGUI, 0x5C, 0x5C, 1, 0 },
    { SDL_SCANCODE_APPLICATION, 0x5D, 0x5D, 1, 0 },
};

static const KeyMap *key_by_sc(SDL_Scancode sc)
{
    size_t i;
    for (i = 0; i < SDL_arraysize(g_keys); i++)
        if (g_keys[i].sc == sc) return &g_keys[i];
    return NULL;
}

/* MapVirtualKeyA(code, type): 0 vk->scan, 1 scan->vk, 2 vk->char, 3 scan->vk (left/right). */
W32(MapVirtualKeyA)
{
    uint32_t code = ARG(0), type = ARG(1);
    size_t i;
    for (i = 0; i < SDL_arraysize(g_keys); i++) {
        const KeyMap *k = &g_keys[i];
        switch (type) {
        case 0: if (k->vk == code || (k->lrvk && k->lrvk == code)) RET(2, k->scan); break;
        case 1: if (k->scan == code && !k->ext) RET(2, k->vk); break;
        case 3: if (k->scan == code && !k->ext) RET(2, k->lrvk ? k->lrvk : k->vk); break;
        case 2:
            if (code >= 'A' && code <= 'Z') RET(2, code);
            if (code >= '0' && code <= '9') RET(2, code);
            if (code == 0x20 || code == 0x0D || code == 0x08 || code == 0x09 || code == 0x1B) RET(2, code);
            if (code >= 0x60 && code <= 0x69) RET(2, '0' + code - 0x60);
            switch (code) {
            case 0xBD: RET(2, '-'); case 0xBB: RET(2, '='); case 0xDB: RET(2, '[');
            case 0xDD: RET(2, ']'); case 0xDC: RET(2, '\\'); case 0xBA: RET(2, ';');
            case 0xDE: RET(2, '\''); case 0xC0: RET(2, '`'); case 0xBC: RET(2, ',');
            case 0xBE: RET(2, '.'); case 0xBF: RET(2, '/');
            default: RET(2, 0);
            }
        default: RET(2, 0);
        }
    }
    RET(2, 0);
}

/* VkKeyScanA(ch): low byte vk, high byte shift state (1 = shift). US layout. */
W32(VkKeyScanA)
{
    static const char shifted_digits[] = ")!@#$%^&*(";
    static const struct { char c; uint8_t vk, shift; } sym[] = {
        { '-', 0xBD, 0 }, { '_', 0xBD, 1 }, { '=', 0xBB, 0 }, { '+', 0xBB, 1 }, { '[', 0xDB, 0 },
        { '{', 0xDB, 1 }, { ']', 0xDD, 0 }, { '}', 0xDD, 1 }, { '\\', 0xDC, 0 }, { '|', 0xDC, 1 },
        { ';', 0xBA, 0 }, { ':', 0xBA, 1 }, { '\'', 0xDE, 0 }, { '"', 0xDE, 1 }, { '`', 0xC0, 0 },
        { '~', 0xC0, 1 }, { ',', 0xBC, 0 }, { '<', 0xBC, 1 }, { '.', 0xBE, 0 }, { '>', 0xBE, 1 },
        { '/', 0xBF, 0 }, { '?', 0xBF, 1 }, { ' ', 0x20, 0 }, { '\r', 0x0D, 0 }, { '\t', 0x09, 0 },
        { 8, 0x08, 0 }, { 27, 0x1B, 0 },
    };
    char c = (char)ARG(0);
    const char *p;
    size_t i;
    if (c >= 'a' && c <= 'z') RET(1, (uint32_t)(c - 'a' + 'A'));
    if (c >= 'A' && c <= 'Z') RET(1, 0x100u | (uint32_t)c);
    if (c >= '0' && c <= '9') RET(1, (uint32_t)c);
    if (c && (p = strchr(shifted_digits, c))) RET(1, 0x100u | (uint32_t)('0' + (p - shifted_digits)));
    for (i = 0; i < SDL_arraysize(sym); i++)
        if (sym[i].c == c) RET(1, sym[i].vk | (sym[i].shift ? 0x100u : 0u));
    RET(1, 0xFFFFu);
}

W32(GetAsyncKeyState) { RET(1, (g_key_state[ARG(0) & 255] & 0x80) ? 0x8000u : 0u); }

/* ------------------------------------------------------------------ */
/* The SDL window                                                      */
/* ------------------------------------------------------------------ */

static SDL_Window *g_sdl_win;
static uint32_t g_sdl_hwnd;
static int g_sdl_w, g_sdl_h, g_sdl_shown;

SDL_Window *user_sdl_window(void) { return g_sdl_win; }
uint32_t user_sdl_hwnd(void) { return g_sdl_hwnd; }

static void client_size(Wnd *w, int *cw, int *ch)
{
    *cw = SDL_max(1, w->w - w->bl - w->br);
    *ch = SDL_max(1, w->h - w->bt - w->bb);
}

SDL_Window *user_bind_sdl(uint32_t hwnd)
{
    Wnd *w = wnd_get(hwnd);
    int cw, ch;
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN;
    if (g_sdl_win) return g_sdl_hwnd == hwnd ? g_sdl_win : NULL;
    if (!w) return NULL;
    w32_video_init();
    client_size(w, &cw, &ch);
    if (!(w->style & WS_CAPTION)) flags |= SDL_WINDOW_BORDERLESS;
#ifdef __ANDROID__
    /* The whole screen: SDL hides the system bars (immersive) and lets the window run
     * under the camera cutout; the guest's client area is scaled into it (opengl.c). */
    flags |= SDL_WINDOW_FULLSCREEN;
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");          /* touch_event() does it */
#endif
    if (gl_use_gles()) {                                    /* opengl.c translates to ES 2.0 */
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    } else {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    }
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    g_sdl_win = SDL_CreateWindow(w->text[0] ? w->text : "Worms Armageddon", cw, ch, flags);
    if (!g_sdl_win) port_fatal("[USER] SDL_CreateWindow failed: %s\n", SDL_GetError());
    g_sdl_hwnd = hwnd;
    g_sdl_tid = w->tid;
    g_sdl_w = cw;
    g_sdl_h = ch;
    if (!g_wake_event) g_wake_event = SDL_RegisterEvents(1);
#ifndef __ANDROID__
    SDL_StartTextInput(g_sdl_win);      /* on Android this opens the on-screen keyboard: phase 7 */
#endif
    port_log("[USER] SDL window for %08X \"%s\": %dx%d\n", hwnd, w->text, cw, ch);
    return g_sdl_win;
}

void user_sdl_sync(Wnd *w)
{
    int cw, ch;
    if (w->hwnd != g_sdl_hwnd) {
        if (!g_sdl_win && !(w->style & WS_CHILD) && !w->owner && (w->style & WS_VISIBLE))
            user_bind_sdl(w->hwnd);
        if (w->hwnd != g_sdl_hwnd) return;
    }
    client_size(w, &cw, &ch);
    if (cw != g_sdl_w || ch != g_sdl_h) {
#ifndef __ANDROID__                                         /* there the window is the screen */
        float d = SDL_GetWindowPixelDensity(g_sdl_win);
        if (d <= 0) d = 1;
        SDL_SetWindowSize(g_sdl_win, (int)(cw / d + 0.5f), (int)(ch / d + 0.5f));
#endif
        g_sdl_w = cw;
        g_sdl_h = ch;
        port_log("[USER] SDL window size %dx%d\n", cw, ch);
    }
    if ((w->style & WS_VISIBLE) && !g_sdl_shown) { SDL_ShowWindow(g_sdl_win); g_sdl_shown = 1; }
    else if (!(w->style & WS_VISIBLE) && g_sdl_shown) { SDL_HideWindow(g_sdl_win); g_sdl_shown = 0; }
    SDL_SetWindowTitle(g_sdl_win, w->text[0] ? w->text : "Worms Armageddon");
}

/* Where the guest's client area shows in the SDL window, in window coordinates:
 * all of it on the desktop, where the window is the guest's size; on a phone,
 * whose window is the screen, scaled to fit and centred (opengl.c draws it so). */
void user_view_rect(float *x, float *y, float *w, float *h)
{
    int ww = 1, wh = 1;
    float sc;
    if (g_sdl_win) SDL_GetWindowSize(g_sdl_win, &ww, &wh);
    if (ww < 1) ww = 1;
    if (wh < 1) wh = 1;
    if (g_sdl_w < 1 || g_sdl_h < 1) { *x = *y = 0; *w = (float)ww; *h = (float)wh; return; }
    sc = SDL_min((float)ww / (float)g_sdl_w, (float)wh / (float)g_sdl_h);
    *w = (float)g_sdl_w * sc;
    *h = (float)g_sdl_h * sc;
    *x = ((float)ww - *w) * 0.5f;
    *y = ((float)wh - *h) * 0.5f;
}

void user_client_size(int *w, int *h)
{
    *w = g_sdl_w;
    *h = g_sdl_h;
}

/* SDL window point -> guest screen coordinates (a point on the bars goes to the edge). */
static void sdl_to_screen(float fx, float fy, int32_t *sx, int32_t *sy)
{
    Wnd *w = wnd_get(g_sdl_hwnd);
    int ox = 0, oy = 0;
    float vx, vy, vw, vh;
    int32_t x, y;
    if (w) wnd_client_origin(w, &ox, &oy);
    user_view_rect(&vx, &vy, &vw, &vh);
    x = (int32_t)((fx - vx) * (float)g_sdl_w / vw);
    y = (int32_t)((fy - vy) * (float)g_sdl_h / vh);
    *sx = ox + SDL_clamp(x, 0, SDL_max(g_sdl_w - 1, 0));
    *sy = oy + SDL_clamp(y, 0, SDL_max(g_sdl_h - 1, 0));
}

/* Relative mouse: in a match WA hides the cursor, reads GetCursorPos every frame and puts
 * the cursor back in the middle with SetCursorPos. Warping the real mouse for that loses
 * to motion events already queued (the game saw huge jumps: a fast mouse stuck in a box).
 * So while the cursor is hidden and the window has the focus, SDL gives us deltas, the
 * cursor position is ours alone and SetCursorPos only moves it. */
static int g_rel;
static float g_rel_fx, g_rel_fy;
int user_cursor_hidden(void);
static void mouse_button(int b, int down);
static int g_touch_up_b = -1;
static uint64_t g_touch_up_at;
#define TOUCH_UP_MS    60                  /* a tap's release: WA also polls GetKeyState */

/* WA's boxes in a match (the weapon panel, the match menu: touchpad.c draws them large),
 * for touch. WA's cursor there is its own: it adds up our relative moves and stops at the
 * box's edges, the "are you sure?" box's while that is up), so where it is we cannot know. A
 * tap on a box pushes it into a known corner, moves it from there to the finger and clicks:
 * the panel's bottom-right corner (just inside the border that opengl.c finds in the frame),
 * the top-left one of the menu or of its "are you sure?" box (on the border's outer edge). In a match WA takes the mouse from WM_MOUSEMOVE (it
 * calls SetCursorPos now and then to put it back in the middle): each step is one move, a
 * frame or two apart. */
#define PANEL_IN 2                         /* the panel's corner: pixels inside the border's outer edge */
static int g_pq[16][2], g_pq_n, g_pq_i;    /* moves, then the press */
static uint64_t g_pq_at;                   /* when the next step is due */
#define PANEL_STEP_MS 40
static void mouse_moved(void);
static SDL_Scancode g_key_up;              /* a key to let go of at g_key_up_at */
static uint64_t g_key_up_at;
#define KEY_UP_MS 90                       /* WA reads keys once a frame */

int user_box_open(void) { return g_rel ? touchpad_box_open() : 0; }

/*
 * The on-screen keyboard (Android: SDL text input opens it), from the frontend's keyboard
 * button (touchpad.c): names, chat, WA's secret codes typed in its menus. Its keys arrive
 * as on a PC: SDL sends a key down and up for each character typed plus the text
 * (WM_KEYDOWN/WM_KEYUP and WM_CHAR, text_event). No suggestions or autocorrection: those
 * retype whole words, and a secret code is not a word. Android's back key may hide the
 * keyboard on its own, so whether it shows is asked each time, not remembered.
 *
 * A tap on a text box (an Edit that takes typing) opens it too (mouse_button), and it closes
 * again when the focus leaves the text boxes (set_focus); one opened by the button stays.
 * While it is up, the box typed in is drawn large above it (touchpad_text_quads): the
 * keyboard covers the lower half of the screen, where WA's chat lines are.
 */
static int text_edit(uint32_t h)
{
    Wnd *w = wnd_get(h);
    return w && w->cls && !SDL_strcasecmp(w->cls->name, "Edit") && !(w->style & 0x08000800u)   /* disabled, read-only */
        && wnd_is_visible(h);
}

int user_text_box(int *r)
{
    Wnd *w, *top;
    int sx, sy, ox, oy;
    if (!text_edit(g_focus) || !(w = wnd_get(g_focus)) || !(top = wnd_get(g_sdl_hwnd))) return 0;
    if (wnd_top_level(g_focus) != g_sdl_hwnd) return 0;
    wnd_screen_origin(w, &sx, &sy);
    wnd_client_origin(top, &ox, &oy);
    r[0] = SDL_max(sx - ox, 0);
    r[1] = SDL_max(sy - oy, 0);
    r[2] = SDL_min(sx - ox + w->w - 1, g_sdl_w - 1);
    r[3] = SDL_min(sy - oy + w->h - 1, g_sdl_h - 1);
    return r[2] > r[0] && r[3] > r[1];
}

int user_keyboard_shown(void)
{
    return g_sdl_win && SDL_TextInputActive(g_sdl_win) && SDL_ScreenKeyboardShown(g_sdl_win);
}

void user_keyboard_hide(void)
{
#ifndef __ANDROID__
    return;                                             /* a PC keeps text input on (user_sdl_window) */
#endif
    g_kb_auto = 0;
    if (g_sdl_win && SDL_TextInputActive(g_sdl_win)) SDL_StopTextInput(g_sdl_win);
}

static void keyboard_open(int from_box)
{
    SDL_PropertiesID props;
#ifndef __ANDROID__
    (void)from_box;
    return;
#endif
    if (!g_sdl_win) return;
    if (user_keyboard_shown()) { if (!from_box) g_kb_auto = 0; return; }
    user_keyboard_hide();                               /* hidden by the back key: start again */
    g_kb_auto = from_box;
    props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER, SDL_TEXTINPUT_TYPE_TEXT);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
    SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
    SDL_StartTextInputWithProperties(g_sdl_win, props);
    SDL_DestroyProperties(props);
}

void user_keyboard_toggle(void)
{
    if (user_keyboard_shown()) user_keyboard_hide();
    else keyboard_open(0);
}

/* WA's "minimise" on Android (window.c): the window stays up, WA loses the focus as if it
 * had gone to the taskbar and gets it back RESTORE_MS later as if restored from there (WA
 * stops drawing until then). */
static uint32_t g_restore_h;
static uint64_t g_restore_at;
#define RESTORE_MS 300

void user_restore_later(uint32_t hwnd)
{
    g_restore_h = hwnd;
    g_restore_at = SDL_GetTicks() + RESTORE_MS;
    set_active(0);                                       /* gone, as a minimised window is */
}

/* A move WA sees whole: from the middle (where it puts the cursor back) to inside the
 * window, so a long one goes in steps. */
static void panel_move(int dx, int dy)
{
    int mx = SDL_max(g_sdl_w / 2 - 2, 1), my = SDL_max(g_sdl_h / 2 - 2, 1);
    while ((dx || dy) && g_pq_n < (int)SDL_arraysize(g_pq)) {
        int sx = SDL_clamp(dx, -mx, mx), sy = SDL_clamp(dy, -my, my);
        g_pq[g_pq_n][0] = sx;
        g_pq[g_pq_n][1] = sy;
        g_pq_n++;
        dx -= sx;
        dy -= sy;
    }
}

static void box_click(int32_t tx, int32_t ty)
{
    int r[4], kind = touchpad_box_rect(r);
    if (!kind) return;
    g_pq_n = g_pq_i = 0;
    if (kind == TOUCH_BOX_PANEL) {
        panel_move(2 * g_sdl_w, 2 * g_sdl_h);                        /* into the corner, from anywhere */
        panel_move(tx - (r[2] - PANEL_IN), ty - (r[3] - PANEL_IN));   /* from there to the finger */
    } else {
        if (touchpad_box_sub(r) && ty <= r[1]) return;
        panel_move(-(r[2] - r[0] + 8), -(r[3] - r[1] + 8));          /* the menu holds the cursor */
        panel_move(tx - r[0], ty - r[1]);
    }
    g_pq_at = SDL_GetTicks();
}

/* A tap beside the box: the panel closes on a right click, the menu on Esc. */
static void box_close(void)
{
    if (touchpad_box_open() == TOUCH_BOX_PANEL) {
        mouse_button(2, 1);
        g_touch_up_b = 2;
        g_touch_up_at = SDL_GetTicks() + TOUCH_UP_MS;
        return;
    }
    user_key(SDL_SCANCODE_ESCAPE, 1);
    g_key_up = SDL_SCANCODE_ESCAPE;
    g_key_up_at = SDL_GetTicks() + KEY_UP_MS;
}

static void panel_step(void)
{
    g_pq_at = SDL_GetTicks() + PANEL_STEP_MS;
    if (g_pq_i < g_pq_n) {
        Wnd *w = wnd_get(g_sdl_hwnd);
        int ox = 0, oy = 0;
        if (w) wnd_client_origin(w, &ox, &oy);
        g_mouse_x = SDL_clamp(g_mouse_x + g_pq[g_pq_i][0], ox, ox + g_sdl_w - 1);
        g_mouse_y = SDL_clamp(g_mouse_y + g_pq[g_pq_i][1], oy, oy + g_sdl_h - 1);
        if (getenv("WA_TRACE_CURSOR")) port_log("[CUR] panel step %d -> %d,%d\n", g_pq_i, g_mouse_x, g_mouse_y);
        g_pq_i++;
        mouse_moved();
    } else {                               /* WA has taken the last move: press */
        g_pq_n = g_pq_i = 0;
        mouse_button(0, 1);
        g_touch_up_b = 0;
        g_touch_up_at = SDL_GetTicks() + TOUCH_UP_MS;
    }
}

static void warp_real_mouse(int32_t sx, int32_t sy)
{
    Wnd *w = wnd_get(g_sdl_hwnd);
    int ox, oy;
    float vx, vy, vw, vh;
    if (!w || !g_sdl_win || !(SDL_GetWindowFlags(g_sdl_win) & SDL_WINDOW_INPUT_FOCUS)) return;
    wnd_client_origin(w, &ox, &oy);
    user_view_rect(&vx, &vy, &vw, &vh);
    SDL_WarpMouseInWindow(g_sdl_win, vx + (float)(sx - ox) * vw / (float)g_sdl_w,
                          vy + (float)(sy - oy) * vh / (float)g_sdl_h);
}

static void match_zoom_end(void);

void mouse_mode_update(void)
{
    int want = g_sdl_win && user_cursor_hidden() &&
               (SDL_GetWindowFlags(g_sdl_win) & SDL_WINDOW_INPUT_FOCUS);
    if (!user_cursor_hidden()) match_zoom_end();          /* WA's cursor: out of a match */
    if (want == g_rel) return;
    g_rel = want;
    g_rel_fx = g_rel_fy = 0;
    g_pq_n = g_pq_i = 0;
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");    /* the desktop's speed and acceleration */
    SDL_SetWindowRelativeMouseMode(g_sdl_win, want);
    if (!want) warp_real_mouse(g_mouse_x, g_mouse_y);
    if (getenv("WA_TRACE_INPUT")) port_log("[USER] relative mouse %s\n", want ? "on" : "off");
}

static void relative_motion(float dx, float dy)
{
    Wnd *w = wnd_get(g_sdl_hwnd);
    int ox = 0, oy = 0, ix, iy;
    float vx, vy, vw, vh;
    if (w) wnd_client_origin(w, &ox, &oy);
    user_view_rect(&vx, &vy, &vw, &vh);
    g_rel_fx += dx * (float)g_sdl_w / vw;
    g_rel_fy += dy * (float)g_sdl_h / vh;
    ix = (int)g_rel_fx;
    iy = (int)g_rel_fy;
    g_rel_fx -= (float)ix;
    g_rel_fy -= (float)iy;
    g_mouse_x = SDL_clamp(g_mouse_x + ix, ox, ox + g_sdl_w - 1);
    g_mouse_y = SDL_clamp(g_mouse_y + iy, oy, oy + g_sdl_h - 1);
}

/* SetCursorPos: the game re-centres the mouse. */
void user_warp_mouse(int32_t sx, int32_t sy)
{
    g_mouse_x = sx;
    g_mouse_y = sy;
    if (!g_rel) warp_real_mouse(sx, sy);
}

static uint32_t mouse_keys(void)
{
    uint32_t k = 0;
    if (g_key_state[0x01] & 0x80) k |= 0x01;
    if (g_key_state[0x02] & 0x80) k |= 0x02;
    if (g_key_state[0x10] & 0x80) k |= 0x04;
    if (g_key_state[0x11] & 0x80) k |= 0x08;
    if (g_key_state[0x04] & 0x80) k |= 0x10;
    return k;
}

static void key_set(uint8_t vk, int down)
{
    if (down) {
        if (!(g_key_state[vk] & 0x80)) g_key_state[vk] ^= 1;    /* toggle on each press */
        g_key_state[vk] |= 0x80;
    } else {
        g_key_state[vk] &= (uint8_t)~0x80;
    }
}

static void post_to(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    if (hwnd && wnd_get(hwnd)) post_message(hwnd, msg, wp, lp);
}

/* Double clicks: per button, the last press. */
static struct { uint64_t t; int32_t x, y; uint32_t hwnd; } g_last_down[3];

/* The window under the mouse. In a match the mouse is WA's to re-centre, and a match seen
 * closer (pinch zoom) has a smaller window than the one WA centres it in: it counts as on
 * the window, at its nearest point. */
static uint32_t mouse_target(void)
{
    int x = g_mouse_x, y = g_mouse_y, ox = 0, oy = 0;
    Wnd *w;
    if (g_capture) return g_capture;
    if (g_rel && (w = wnd_get(g_sdl_hwnd))) {
        wnd_client_origin(w, &ox, &oy);
        x = SDL_clamp(x, ox, ox + g_sdl_w - 1);
        y = SDL_clamp(y, oy, oy + g_sdl_h - 1);
    }
    return wnd_from_point(x, y);
}

static void mouse_button(int b, int down)
{
    static const uint8_t vks[3] = { 0x01, 0x04, 0x02 };     /* SDL left, middle, right */
    static const uint32_t msgs[3][2] = { { WM_LBUTTONUP, WM_LBUTTONDOWN }, { WM_MBUTTONUP, WM_MBUTTONDOWN },
                                         { WM_RBUTTONUP, WM_RBUTTONDOWN } };
    uint32_t target, msg = msgs[b][down];
    Wnd *t;
    int cx, cy;
    key_set(vks[b], down);
    target = mouse_target();
    t = wnd_get(target);
    if (!t) return;
    if (down) {
        uint32_t top = wnd_top_level(target);
        uint64_t now = SDL_GetTicks();
        if (top != g_active) {
            uint32_t r = send_message(target, WM_MOUSEACTIVATE, top, 1u | (msg << 16));
            if (r != 3 && r != 4) set_active(top);         /* not MA_NOACTIVATE(ANDEAT) */
        }
        if (!(t = wnd_get(target))) return;
        if (b == 0 && text_edit(target)) keyboard_open(1);   /* a tap on a text box */
        if ((t->cls->style & 8u) && g_last_down[b].hwnd == target && now - g_last_down[b].t < 500 &&
            SDL_abs(g_last_down[b].x - g_mouse_x) <= 4 && SDL_abs(g_last_down[b].y - g_mouse_y) <= 4) {
            msg += 2;                                       /* xBUTTONDBLCLK */
            g_last_down[b].t = 0;
        } else {
            g_last_down[b].t = now;
            g_last_down[b].x = g_mouse_x;
            g_last_down[b].y = g_mouse_y;
            g_last_down[b].hwnd = target;
        }
    }
    wnd_client_origin(t, &cx, &cy);
    if (getenv("WA_TRACE_INPUT"))
        port_log("[INPUT] %04X at %d,%d -> %08X class %s id %u style %08X (client %d,%d)\n", msg, g_mouse_x, g_mouse_y,
                 target, t->cls->name, t->id, t->style, g_mouse_x - cx, g_mouse_y - cy);
    post_to(target, msg, mouse_keys(),
            (uint32_t)(uint16_t)(g_mouse_x - cx) | ((uint32_t)(uint16_t)(g_mouse_y - cy) << 16));
}

static void mouse_moved(void)
{
    uint32_t target = mouse_target();
    Wnd *t = wnd_get(target);
    int cx, cy;
    if (!t) return;
    if (!g_capture) {
        send_message(target, WM_SETCURSOR, target, 1u | (WM_MOUSEMOVE << 16));
        if (!(t = wnd_get(target))) return;
    }
    wnd_client_origin(t, &cx, &cy);
    post_to(target, WM_MOUSEMOVE, mouse_keys(),
            (uint32_t)(uint16_t)(g_mouse_x - cx) | ((uint32_t)(uint16_t)(g_mouse_y - cy) << 16));
}

static void key_post(const SDL_KeyboardEvent *e)
{
    const KeyMap *k = key_by_sc(e->scancode);
    uint32_t target = g_focus ? g_focus : g_active, lp, msg;
    int alt;
    uint8_t vk;
    int was_down;
    if (!k) return;
    vk = k->vk;
    was_down = (g_key_state[vk] & 0x80) != 0;
    if (k->lrvk) {
        uint8_t other = (uint8_t)(k->lrvk ^ 1);             /* the other side's vk */
        key_set(k->lrvk, e->down);
        key_set(vk, e->down || (g_key_state[other] & 0x80));
    } else {
        key_set(vk, e->down);
    }
    alt = (g_key_state[0x12] & 0x80) != 0;
    lp = 1u | ((uint32_t)k->scan << 16) | (k->ext ? 0x01000000u : 0u) | (alt ? 0x20000000u : 0u);
    if (!e->down) lp |= 0xC0000000u;
    else if (was_down) lp |= 0x40000000u;
    if (vk == 0x12 || vk == 0x79 || (alt && !(g_key_state[0x11] & 0x80)))
        msg = e->down ? WM_SYSKEYDOWN : WM_SYSKEYUP;
    else
        msg = e->down ? WM_KEYDOWN : WM_KEYUP;
    if (getenv("WA_TRACE_INPUT")) {
        Wnd *w = wnd_get(target);
        port_log("[INPUT] %04X vk %02X -> %08X class %s id %u (focus %08X active %08X)\n", msg, vk, target,
                 w && w->cls ? w->cls->name : "-", w ? w->id : 0, g_focus, g_active);
    }
    if (!target) return;
    post_to(target, msg, vk, lp);
}

/*
 * The on-screen keyboard (Android) sends each typed character's key down and up at the same
 * moment, before its text: a reader of the key's state (GetAsyncKeyState, once a frame) would
 * never see it down, and Windows would give WM_CHAR between the two. Such an up (under 5 ms
 * after its down) is held back KEY_HOLD_MS, as a finger on a real key would hold it; the same
 * key pressed again first lets it go.
 */
#define KEY_HOLD_MS 80
static struct { SDL_KeyboardEvent e; uint64_t at; } g_kup[8];
static int g_kup_n;
static uint64_t g_kdown_at[SDL_SCANCODE_COUNT];

static void key_event(const SDL_KeyboardEvent *e)
{
    uint64_t now = SDL_GetTicks();
    int i;
    if ((unsigned)e->scancode >= SDL_SCANCODE_COUNT) { key_post(e); return; }
    for (i = 0; i < g_kup_n; i++)
        if (g_kup[i].e.scancode == e->scancode) {
            SDL_KeyboardEvent up = g_kup[i].e;
            memmove(&g_kup[i], &g_kup[i + 1], (size_t)(g_kup_n - i - 1) * sizeof(g_kup[0]));
            g_kup_n--;
            key_post(&up);
            break;
        }
    if (e->down) g_kdown_at[e->scancode] = now;
    else if (now - g_kdown_at[e->scancode] < 5 && g_kup_n < (int)SDL_arraysize(g_kup)) {
        g_kup[g_kup_n].e = *e;
        g_kup[g_kup_n++].at = now + KEY_HOLD_MS;
        return;
    }
    key_post(e);
}

/* The held-back ups that are due; ms to the next one. */
static uint32_t key_up_tick(uint64_t now)
{
    while (g_kup_n && now >= g_kup[0].at) {
        SDL_KeyboardEvent up = g_kup[0].e;
        memmove(&g_kup[0], &g_kup[1], (size_t)(g_kup_n - 1) * sizeof(g_kup[0]));
        g_kup_n--;
        key_post(&up);
    }
    return g_kup_n ? (uint32_t)(g_kup[0].at - now) : 0xFFFFFFFFu;
}

/* UTF-8 text -> WM_CHAR in code page 1252 (Latin-1 part). */
static void text_event(const char *s)
{
    uint32_t target = g_focus ? g_focus : g_active;
    while (*s) {
        Uint32 cp = SDL_StepUTF8(&s, NULL);
        if (!cp) break;
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0) || cp > 0xFF) continue;
        post_to(target, WM_CHAR, cp, 1u);
    }
}

static int g_quit_posted;

/*
 * Touch as a mouse (Android; SDL's own touch-to-mouse is off there). One finger:
 * - a tap is a left click where it lands;
 * - held still for TOUCH_HOLD_MS and lifted there, it is a right click (WA's options step
 *   back with it); in a match nothing (it opened the weapon panel by accident: the weapons
 *   button does that);
 * - moved, at once or after a hold, it is a left-button drag from where it landed (a scroll
 *   bar's thumb: a held finger used to become the right button there).
 * In a match (WA hides the cursor and reads relative motion; aim.c has its mouse reader):
 * - a drag moves the camera, the map following the finger, and clicks nothing;
 * - a tap while a weapon wants a target (teleport, air strike, girder...) puts WA's cursor
 *   under the finger and clicks there (aim.c); otherwise it is a click;
 * - a second finger makes a pinch: spreading the fingers zooms in, closing them zooms out,
 *   around the point between them, and that point drags the map too (match_zoom).
 */
#define TOUCH_HOLD_MS  450
/* T_HELD: a finger kept still past TOUCH_HOLD_MS, nothing pressed yet: lifted there it is
 * the right button (a click) outside a match and nothing in one (the weapons button opens
 * the panel); moved, it is a left drag from where it landed (WA's scroll bars) or the
 * camera in a match. */
enum { T_NONE, T_PENDING, T_LEFT, T_RIGHT, T_PAN, T_PINCH, T_PINCH_END, T_HELD };
static int g_touch;
static SDL_FingerID g_touch_finger;
static float g_touch_x0, g_touch_y0, g_touch_x, g_touch_y;
static uint64_t g_touch_t0;

/* Pinch zoom. A match is drawn one game pixel per pixel of its frame, and opengl.c scales
 * what the window shows to the screen: a smaller window is a closer view. WA keeps the frame
 * it made at the match's start; aim.c has it lay its view and HUD out for the smaller size
 * in the frame's middle, and opengl.c shows that middle. The zoom is the window's height in
 * lines, of the screen's shape, between ZOOM_MIN_LINES and the frame's own. It lasts the
 * match: the next one opens at the size WA's options give. */
#define ZOOM_MIN_LINES 296
#define ZOOM_STEP_MS   50                  /* at most one resize this often */
static SDL_FingerID g_pinch_finger;
static float g_pinch_x, g_pinch_y;         /* the second finger */
static float g_pinch_d0;                   /* the fingers' distance at the start */
static int g_pinch_h0;                     /* lines at the start */
static float g_pinch_mx, g_pinch_my;       /* the point between them, last seen */
static int g_zoom_want;                    /* lines to go to (0: none) */
static uint64_t g_zoom_at;                 /* the last resize */

static void match_zoom_apply(void)
{
    Wnd *w = wnd_get(g_sdl_hwnd);
    int nw, nh, mw, mh;
    float vx, vy, vw, vh;
    if (!w || !g_zoom_want) return;
    w32_screen_shape(g_zoom_want, &nw, &nh);
    g_zoom_want = 0;
    if (!aim_view_max(&mw, &mh)) return;
    if (nh >= mh) { nw = mw; nh = mh; }                   /* not past the match's frame */
    if (nw == g_sdl_w && nh == g_sdl_h) return;
    /* The map point under the fingers' middle stays there: as a share of the view from its
     * middle, it is that share of the old size away from the camera and of the new one. */
    user_view_rect(&vx, &vy, &vw, &vh);
    aim_pan((g_pinch_mx - (vx + vw / 2.0f)) / vw * (float)(g_sdl_w - nw),
            (g_pinch_my - (vy + vh / 2.0f)) / vh * (float)(g_sdl_h - nh));
    g_zoom_at = SDL_GetTicks();
    if (getenv("WA_TRACE_AIM")) port_log("[ZOOM] %dx%d -> %dx%d\n", g_sdl_w, g_sdl_h, nw, nh);
    wnd_set_pos(w, 0, 0, nw + w->bl + w->br, nh + w->bt + w->bb, 2u | 4u);   /* NOMOVE, NOZORDER */
    aim_view_size(nw, nh);
}

/* WA lays its boxes (weapon panel, match menu) out for the whole frame, and opens no weapon
 * panel in a view shorter than it: the right button in a closer view brings the whole view
 * back first and goes down once WA draws at that size (ZOOM_RB_MS on), and a box seen in a
 * closer view (opengl.c) brings it back too. The closer view returns ZOOM_BOX_MS after the
 * box is gone. */
#define ZOOM_BOX_MS 500
#define ZOOM_RB_MS  120
static int g_zoom_back;                    /* lines to go back to (0: none) */
static uint64_t g_zoom_box_at;             /* the box last seen (or asked for) */
static int g_rb_held;                      /* the right button: 1 down to send, 2 down and up */

static void zoom_at_middle(void)           /* the next resize keeps the view's middle */
{
    float vx, vy, vw, vh;
    user_view_rect(&vx, &vy, &vw, &vh);
    g_pinch_mx = vx + vw / 2.0f;
    g_pinch_my = vy + vh / 2.0f;
}

void user_zoom_box(void)
{
    if (!g_zoom_back) g_zoom_back = g_sdl_h;
    g_zoom_box_at = SDL_GetTicks();
    g_zoom_want = 1 << 16;                 /* the whole frame (match_zoom_apply caps it) */
    zoom_at_middle();
}

static void right_button(int down)
{
    if (down && g_rel && aim_view_zoomed()) {
        user_zoom_box();
        g_rb_held = 1;
        return;
    }
    if (g_rb_held) {
        if (!down) g_rb_held = 2;
        return;
    }
    mouse_button(2, down);
}

static void match_zoom_end(void)
{
    g_zoom_want = g_zoom_back = g_rb_held = 0;
    aim_match_end();
}

static uint32_t zoom_box_tick(uint64_t now)
{
    if (g_rb_held) {                       /* the right button, once the whole view is in */
        if (!aim_ready()) {
            g_rb_held = 0;
        } else if (g_zoom_want || aim_view_zoomed() || now < g_zoom_at + ZOOM_RB_MS) {
            return 16;
        } else {
            mouse_button(2, 1);
            if (g_rb_held == 2) {
                g_touch_up_b = 2;
                g_touch_up_at = now + TOUCH_UP_MS;
            }
            g_rb_held = 0;
            g_zoom_box_at = now;
        }
    }
    if (!g_zoom_back) return 0xFFFFFFFFu;
    if (!aim_ready() || g_touch == T_PINCH) { g_zoom_back = 0; return 0xFFFFFFFFu; }
    if (user_box_open() || touchpad_box_seen()) g_zoom_box_at = now;    /* (or sliding in) */
    if (now < g_zoom_box_at + ZOOM_BOX_MS) return (uint32_t)(g_zoom_box_at + ZOOM_BOX_MS - now);
    g_zoom_want = g_zoom_back;
    g_zoom_back = 0;
    zoom_at_middle();
    return 0;
}

static void pinch_update(void)
{
    float dx = g_pinch_x - g_touch_x, dy = g_pinch_y - g_touch_y;
    float d = SDL_max(SDL_sqrtf(dx * dx + dy * dy), 1.0f);
    float mx = (g_touch_x + g_pinch_x) / 2.0f, my = (g_touch_y + g_pinch_y) / 2.0f;
    float vx, vy, vw, vh;
    int lines = (int)((float)g_pinch_h0 * g_pinch_d0 / d);
    user_view_rect(&vx, &vy, &vw, &vh);
    aim_pan((g_pinch_mx - mx) * (float)g_sdl_w / vw, (g_pinch_my - my) * (float)g_sdl_h / vh);
    g_pinch_mx = mx;
    g_pinch_my = my;
    lines = (SDL_max(lines, ZOOM_MIN_LINES) + 4) / 8 * 8;
    if (lines == g_sdl_h) return;
    g_zoom_want = lines;
    if (SDL_GetTicks() >= g_zoom_at + ZOOM_STEP_MS) match_zoom_apply();     /* else touch_tick */
}

static void touch_point(float x, float y)
{
    g_touch_x = x;
    g_touch_y = y;
    if (!g_rel) sdl_to_screen(x, y, &g_mouse_x, &g_mouse_y);
    mouse_moved();
}

static void touch_event(const SDL_TouchFingerEvent *f)
{
    int ww = 1, wh = 1;
    float x, y, slop;
    if (!g_sdl_win || f->touchID == SDL_MOUSE_TOUCHID) return;   /* a real mouse has its own events */
    SDL_GetWindowSize(g_sdl_win, &ww, &wh);
    x = f->x * (float)ww;
    y = f->y * (float)wh;
    if (getenv("WA_TRACE_TOUCH") && f->type != SDL_EVENT_FINGER_MOTION)
        port_log("[TOUCH] %s finger %d at %.0f,%.0f (state %d)\n", f->type == SDL_EVENT_FINGER_DOWN ? "down" : "up",
                 (int)f->fingerID, x, y, g_touch);
    if (touchpad_finger(f->type, f->fingerID, x, y)) return;   /* an on-screen button's */
    slop = (float)wh * 0.03f;                                 /* a finger's wobble */
    if (f->type == SDL_EVENT_FINGER_DOWN) {
        if (g_touch == T_NONE) {
            g_touch = T_PENDING;
            g_touch_finger = f->fingerID;
            g_touch_t0 = SDL_GetTicks();
            g_touch_x0 = g_touch_x = x;
            g_touch_y0 = g_touch_y = y;
            if (!g_rel) touch_point(x, y);
        } else if ((g_touch == T_PENDING || g_touch == T_PAN || g_touch == T_HELD) && g_rel && aim_ready() &&
                   !user_box_open()) {
            float dx = x - g_touch_x, dy = y - g_touch_y;
            g_touch = T_PINCH;                                /* a second finger on the map */
            g_pinch_finger = f->fingerID;
            g_pinch_x = x;
            g_pinch_y = y;
            g_pinch_d0 = SDL_max(SDL_sqrtf(dx * dx + dy * dy), 1.0f);
            g_pinch_h0 = g_sdl_h;
            g_pinch_mx = (g_touch_x + x) / 2.0f;
            g_pinch_my = (g_touch_y + y) / 2.0f;
        }
        return;                                               /* (more fingers: nothing) */
    }
    if (g_touch == T_PINCH || g_touch == T_PINCH_END) {
        int first = f->fingerID == g_touch_finger, second = g_touch == T_PINCH && f->fingerID == g_pinch_finger;
        if (!first && !second) return;
        if (f->type == SDL_EVENT_FINGER_MOTION) {
            if (g_touch != T_PINCH) return;
            if (first) { g_touch_x = x; g_touch_y = y; }
            else { g_pinch_x = x; g_pinch_y = y; }
            pinch_update();
            return;
        }
        if (g_touch == T_PINCH) {                             /* one lifted: done when the other is */
            if (first) g_touch_finger = g_pinch_finger;
            g_touch = T_PINCH_END;
        } else {
            g_touch = T_NONE;
        }
        return;
    }
    if (g_touch == T_NONE || f->fingerID != g_touch_finger) return;
    if (f->type == SDL_EVENT_FINGER_MOTION) {
        if (user_box_open()) {                                /* a box: where it lifts counts */
            if ((g_touch == T_PENDING || g_touch == T_HELD) &&
                (SDL_fabsf(x - g_touch_x0) >= slop || SDL_fabsf(y - g_touch_y0) >= slop))
                g_touch = T_LEFT;
            g_touch_x = x;
            g_touch_y = y;
            return;
        }
        if (g_touch == T_PENDING || g_touch == T_HELD) {
            if (SDL_fabsf(x - g_touch_x0) < slop && SDL_fabsf(y - g_touch_y0) < slop) return;
            if (g_rel && aim_ready()) {
                g_touch = T_PAN;                              /* a match: the camera, no click */
            } else {
                g_touch = T_LEFT;                             /* a drag: press where it landed */
                mouse_button(0, 1);
            }
        }
        /* In a match the map follows the finger (the camera goes the other way). */
        if (g_touch == T_PAN) {
            float vx, vy, vw, vh;
            user_view_rect(&vx, &vy, &vw, &vh);
            aim_pan((g_touch_x - x) * (float)g_sdl_w / vw, (g_touch_y - y) * (float)g_sdl_h / vh);
            g_touch_x = x;
            g_touch_y = y;
            return;
        }
        if (g_rel) relative_motion(g_touch_x - x, g_touch_y - y);
        touch_point(x, y);
        return;
    }
    /* Lifted (or cancelled). */
    if (user_box_open() && g_touch != T_RIGHT) {
        int sx, sy, hit = touchpad_box_hit(x, y, &sx, &sy);
        if (hit == TOUCH_HIT_ON) box_click(sx, sy);                /* on the large copy */
        else if (hit == TOUCH_HIT_NONE) box_close();                /* beside it */
        g_touch = T_NONE;                                         /* (a dimmed line: nothing) */
        return;
    }
    if (g_touch == T_HELD) {                                  /* held still, lifted */
        if (g_rel && aim_ready()) {
            if (aim_targeting()) {                                /* (a slow tap while aiming) */
                float vx, vy, vw, vh;
                user_view_rect(&vx, &vy, &vw, &vh);
                if (!aim_busy()) aim_tap((x - vx) * (float)g_sdl_w / vw, (y - vy) * (float)g_sdl_h / vh);
            }
        } else {
            right_button(1);                                      /* a right click */
            g_touch_up_b = 2;
            g_touch_up_at = SDL_GetTicks() + TOUCH_UP_MS;
        }
    } else if (g_touch == T_PENDING && g_rel && aim_targeting()) {  /* a tap while aiming: there */
        float vx, vy, vw, vh;
        user_view_rect(&vx, &vy, &vw, &vh);
        if (!aim_busy()) aim_tap((x - vx) * (float)g_sdl_w / vw, (y - vy) * (float)g_sdl_h / vh);
    } else if (g_touch == T_PENDING) {                        /* a tap */
        mouse_button(0, 1);
        g_touch_up_b = 0;
        g_touch_up_at = SDL_GetTicks() + TOUCH_UP_MS;
    } else if (g_touch != T_PAN) {
        if (g_touch == T_RIGHT) right_button(0);
        else mouse_button(0, 0);
    }
    g_touch = T_NONE;
}

/* For touchpad.c: a key or a mouse button, as if from the keyboard or mouse. */
void user_key(SDL_Scancode sc, int down)
{
    SDL_KeyboardEvent e;
    SDL_zero(e);
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.scancode = sc;
    e.down = down != 0;
    key_event(&e);
}

void user_mouse_button(int b, int down) { if (b == 2) right_button(down); else mouse_button(b, down); }

/* Time-driven steps (the hold turning into the right button, a tap's release);
 * the most ms until the next one. */
static uint32_t touch_tick(void)
{
    uint64_t now = SDL_GetTicks();
    uint32_t next = 0xFFFFFFFFu;
    if (g_pq_n) {
        if (now >= g_pq_at) panel_step();
        if (g_pq_n) next = (uint32_t)(g_pq_at > now ? g_pq_at - now : 0);
    }
    next = SDL_min(next, key_up_tick(now));
    if (g_restore_h) {
        if (now >= g_restore_at) {
            uint32_t h = g_restore_h;
            Wnd *w = wnd_get(h);
            g_restore_h = 0;
            if (w) {                                     /* what Windows sends on a restore */
                send_message(h, WM_SYSCOMMAND, 0xF120u, 0);      /* SC_RESTORE */
                if (wnd_get(h)) set_active(h);
                if ((w = wnd_get(h)))                            /* SIZE_RESTORED */
                    send_message(h, WM_SIZE, 0, (uint32_t)(w->w - w->bl - w->br) |
                                                ((uint32_t)(w->h - w->bt - w->bb) << 16));
            }
        } else {
            next = SDL_min(next, (uint32_t)(g_restore_at - now));
        }
    }
    if (g_key_up) {
        if (now >= g_key_up_at) {
            SDL_Scancode k = g_key_up;
            g_key_up = SDL_SCANCODE_UNKNOWN;
            user_key(k, 0);
        } else {
            next = SDL_min(next, (uint32_t)(g_key_up_at - now));
        }
    }
    if (g_touch_up_b >= 0) {
        if (now >= g_touch_up_at) {
            int b = g_touch_up_b;
            g_touch_up_b = -1;
            mouse_button(b, 0);
        } else {
            next = (uint32_t)(g_touch_up_at - now);
        }
    }
    next = SDL_min(next, zoom_box_tick(now));
    if (g_zoom_want) {                                       /* a pinch's resize, held back */
        if (now >= g_zoom_at + ZOOM_STEP_MS) match_zoom_apply();
        else next = SDL_min(next, (uint32_t)(g_zoom_at + ZOOM_STEP_MS - now));
    }
    if (aim_click_due()) {                                   /* a tap's aim is in: fire */
        if (getenv("WA_TRACE_AIM")) port_log("[AIM] click at %d,%d\n", g_mouse_x, g_mouse_y);
        mouse_button(0, 1);
        g_touch_up_b = 0;
        g_touch_up_at = now + TOUCH_UP_MS;
        next = SDL_min(next, (uint32_t)TOUCH_UP_MS);
    } else if (aim_busy()) {
        next = SDL_min(next, 8u);                            /* waiting for WA's next frame */
    }
    if (g_touch == T_PENDING) {
        if (now >= g_touch_t0 + TOUCH_HOLD_MS) {
            g_touch = T_HELD;                                /* the lift (or a move) says what */
        } else {
            next = SDL_min(next, (uint32_t)(g_touch_t0 + TOUCH_HOLD_MS - now));
        }
    }
    return next;
}

static void handle_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
#ifdef __ANDROID__
        if (e->tfinger.windowID == SDL_GetWindowID(g_sdl_win)) touch_event(&e->tfinger);
#else
        (void)touch_event;                                  /* the desktop: SDL's touch-as-mouse */
#endif
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e->motion.windowID != SDL_GetWindowID(g_sdl_win)) break;
        if (g_rel) relative_motion(e->motion.xrel, e->motion.yrel);
        else sdl_to_screen(e->motion.x, e->motion.y, &g_mouse_x, &g_mouse_y);
        mouse_moved();
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button < 1 || e->button.button > 3) break;
        if (!g_rel) sdl_to_screen(e->button.x, e->button.y, &g_mouse_x, &g_mouse_y);
        mouse_button(e->button.button - 1, e->button.down);
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        uint32_t target = g_focus ? g_focus : g_active;
        int delta = (int)(e->wheel.y * 120.0f);
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) delta = -delta;
        if (delta)
            post_to(target, WM_MOUSEWHEEL, ((uint32_t)(uint16_t)delta << 16) | mouse_keys(),
                    (uint32_t)(uint16_t)g_mouse_x | ((uint32_t)(uint16_t)g_mouse_y << 16));
        break;
    }
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        key_event(&e->key);
        break;
    case SDL_EVENT_TEXT_INPUT:
        text_event(e->text.text);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        if (g_sdl_hwnd && wnd_get(g_sdl_hwnd)) set_active(g_sdl_hwnd);
        mouse_mode_update();
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        mouse_mode_update();
        if (getenv("WA_KEEP_FOCUS")) break;             /* tests: stay active in the background */
        memset(g_key_state, 0, sizeof(g_key_state));
        set_active(0);
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
    case SDL_EVENT_QUIT:
        if (!g_quit_posted && g_sdl_hwnd) {
            g_quit_posted = 1;
            post_to(g_sdl_hwnd, WM_SYSCOMMAND, 0xF060u, 0);
        } else if (e->type == SDL_EVENT_QUIT || g_quit_posted++ > 3) {
            port_log("[USER] closed by the user\n");
            port_flush_settings();
            exit(0);
        }
        break;
    default:
        break;
    }
}

/*
 * Tests: WA_INPUT="ms:action;..." plays input at times after the SDL window
 * appears. Actions: "click X Y" / "rclick X Y" (client pixels of the SDL window),
 * "move X Y", "key VK" (hex virtual key, pressed and released), "text STRING".
 */
static int g_up_button = -1;
static unsigned g_up_vk, g_up_sc;
static uint64_t g_up_at;

static void test_input(void)
{
    static const char *script;
    static int started;
    static uint64_t t0;
    static char *buf, *cur;
    uint64_t now;
    if (!started) {
        started = 1;
        script = getenv("WA_INPUT");
        if (script) { buf = SDL_strdup(script); cur = buf; }
        t0 = SDL_GetTicks();
    }
    now = SDL_GetTicks() - t0;
    if (g_up_button >= 0 && now >= g_up_at) {          /* the release of a click, held ~150 ms */
        int b = g_up_button;
        g_up_button = -1;                               /* before: guest code may pump again */
        mouse_button(b, 0);
    }
    if (g_up_vk && now >= g_up_at) {
        SDL_KeyboardEvent k;
        SDL_zero(k);
        k.scancode = (SDL_Scancode)g_up_sc;
        g_up_vk = 0;
        key_event(&k);
    }
    if (!cur || !*cur) return;
    while (cur && *cur) {
        char *end = strchr(cur, ';'), act[16] = "";
        unsigned long at = strtoul(cur, NULL, 10);
        const char *a = strchr(cur, ':');
        int x = 0, y = 0;
        unsigned vk = 0;
        if (at > now) return;
        if (end) *end = 0;
        cur = end ? end + 1 : NULL;                     /* before acting: guest code may pump again */
        if (a) {
            sscanf(a + 1, "%15s", act);
            if (!strcmp(act, "click") || !strcmp(act, "rclick") || !strcmp(act, "move")) {
                Wnd *w = wnd_get(g_sdl_hwnd);
                int ox = 0, oy = 0;
                sscanf(a + 1, "%*s %d %d", &x, &y);
                if (w) wnd_client_origin(w, &ox, &oy);
                g_mouse_x = ox + x;
                g_mouse_y = oy + y;
                mouse_moved();
                if (act[0] != 'm') {
                    g_up_button = act[0] == 'r' ? 2 : 0;
                    mouse_button(g_up_button, 1);
                    g_up_at = now + 150;
                }
            } else if (!strcmp(act, "key")) {
                SDL_KeyboardEvent k;
                size_t i;
                sscanf(a + 1, "%*s %x", &vk);
                SDL_zero(k);
                for (i = 0; i < SDL_arraysize(g_keys); i++)
                    if (g_keys[i].vk == vk) { k.scancode = (SDL_Scancode)g_keys[i].sc; break; }
                k.down = true;
                key_event(&k);
                g_up_vk = vk;
                g_up_sc = k.scancode;
                g_up_at = now + 150;
            } else if (!strcmp(act, "dump")) {
                wnd_dump();
            } else if (!strcmp(act, "text")) {
                const char *t = strstr(a + 1, "text ");
                if (t) text_event(t + 5);
            }
            port_log("[TEST] input %s at %lu ms\n", a + 1, at);
        }
    }
}

static void pump_sdl(void)
{
    SDL_Event e;
    if (!g_sdl_win || cur_tid() != g_sdl_tid) return;
    while (SDL_PollEvent(&e)) handle_event(&e);
    touch_tick();
    test_input();
}

/* ------------------------------------------------------------------ */
/* Getting messages                                                    */
/* ------------------------------------------------------------------ */

static int filter_ok(const QMsg *m, uint32_t hwnd, uint32_t mn, uint32_t mx)
{
    if ((mn || mx) && (m->msg < mn || m->msg > mx)) return 0;
    if (!hwnd) return 1;
    if (hwnd == 0xFFFFFFFFu) return m->hwnd == 0;
    return m->hwnd == hwnd || wnd_is_child_of(hwnd, m->hwnd);
}

static void write_msg(uint32_t va, const QMsg *m)
{
    MEM32(va) = m->hwnd;
    MEM32(va + 4) = m->msg;
    MEM32(va + 8) = m->wp;
    MEM32(va + 12) = m->lp;
    MEM32(va + 16) = m->time;
    MEM32(va + 20) = (uint32_t)m->x;
    MEM32(va + 24) = (uint32_t)m->y;
}

/* One message for this thread, or 0. remove: PM_REMOVE. Caller holds g_mq_lock. */
static int fetch(MsgQueue *q, QMsg *out, uint32_t hwnd, uint32_t mn, uint32_t mx, int remove)
{
    int i;
    uint32_t h;
    uint64_t now;

    run_sends(q);
    for (i = 0; i < q->count; i++) {
        if (!filter_ok(&q->q[i], hwnd, mn, mx)) continue;
        *out = q->q[i];
        if (remove) {
            q->count--;
            memmove(q->q + i, q->q + i + 1, sizeof(QMsg) * (size_t)(q->count - i));
        }
        return 1;
    }
    if (q->quit && (!(mn || mx) || (WM_QUIT >= mn && WM_QUIT <= mx))) {
        SDL_zero(*out);
        out->msg = WM_QUIT;
        out->wp = q->quit_code;
        out->time = (uint32_t)SDL_GetTicks();
        if (remove) q->quit = 0;
        return 1;
    }
    if ((!(mn || mx) || (WM_PAINT >= mn && WM_PAINT <= mx)) &&
        (h = wnd_find_paint(q->tid, hwnd == 0xFFFFFFFFu ? 0 : hwnd)) != 0) {
        SDL_zero(*out);
        out->hwnd = h;
        out->msg = WM_PAINT;
        out->time = (uint32_t)SDL_GetTicks();
        out->x = g_mouse_x;
        out->y = g_mouse_y;
        return 1;
    }
    if (!(mn || mx) || (WM_TIMER >= mn && WM_TIMER <= mx)) {
        now = SDL_GetTicks();
        for (i = 0; i < TIMER_MAX; i++) {
            Timer *t = &g_timers[i];
            QMsg m;
            if (!t->used || t->tid != q->tid || t->due > now) continue;
            SDL_zero(m);
            m.hwnd = t->hwnd;
            m.msg = WM_TIMER;
            m.wp = t->id;
            m.lp = t->proc;
            m.time = (uint32_t)now;
            m.x = g_mouse_x;
            m.y = g_mouse_y;
            if (!filter_ok(&m, hwnd, mn, mx)) continue;
            if (remove) t->due = now + t->elapse;
            *out = m;
            return 1;
        }
    }
    return 0;
}

/* Waits up to ms for something to arrive. Caller holds g_mq_lock. */
static void wait_for(MsgQueue *q, uint32_t ms)
{
    ms = next_timer_ms(q->tid, ms);
    if (!ms) return;
    if (q->tid == g_sdl_tid && g_sdl_win) {
        SDL_Event e;
        SDL_UnlockMutex(g_mq_lock);
        ms = SDL_min(ms, touch_tick());                     /* a held finger turns into a right click */
        if (ms && SDL_WaitEventTimeout(&e, (Sint32)SDL_min(ms, 0x7FFFFFFFu))) handle_event(&e);
        touch_tick();
        SDL_LockMutex(g_mq_lock);
    } else {
        SDL_WaitConditionTimeout(q->cond, g_mq_lock, (Sint32)ms);
    }
}

static int is_key_msg(uint32_t msg) { return msg >= WM_KEYDOWN && msg <= 0x0108u; }

/* Get/Peek: hooks see what is taken out. 1 = got one (keyboard hooks may eat it). */
static int get_one(uint32_t msgp, uint32_t hwnd, uint32_t mn, uint32_t mx, int remove, int wait)
{
    MsgQueue *q;
    QMsg m;
    mq_init();
    for (;;) {
        int got;
        pump_sdl();
        SDL_LockMutex(g_mq_lock);
        q = queue_for(cur_tid());
        got = fetch(q, &m, hwnd, mn, mx, remove);
        if (!got && wait) wait_for(q, 50);
        SDL_UnlockMutex(g_mq_lock);
        if (!got) {
            if (wait) continue;
            return 0;
        }
        if (is_key_msg(m.msg)) {
            int called;
            if (call_hook(2, remove ? 0u : 3u, m.wp, m.lp, &called) && called && remove) continue;
        } else if (m.msg >= WM_MOUSEMOVE && m.msg <= 0x020Du) {
            /* WH_MOUSE with MOUSEHOOKSTRUCT {pt, hwnd, hit test, extra}. */
            int called, eat;
            uint32_t mh;
            g_esp -= 20;
            mh = g_esp;
            MEM32(mh) = (uint32_t)m.x;
            MEM32(mh + 4) = (uint32_t)m.y;
            MEM32(mh + 8) = m.hwnd;
            MEM32(mh + 12) = 1;                                         /* HTCLIENT */
            MEM32(mh + 16) = 0;
            eat = call_hook(7, remove ? 0u : 3u, m.msg, mh, &called) && called && remove;
            g_esp += 20;
            if (eat) continue;
        }
        write_msg(msgp, &m);
        q->last_time = m.time;
        q->last_x = m.x;
        q->last_y = m.y;
        if (remove) call_hook(3, 0, 1, msgp, NULL);                     /* WH_GETMESSAGE, PM_REMOVE */
        return 1;
    }
}

W32(PeekMessageA)
{
    RET(5, get_one(ARG(0), ARG(1), ARG(2), ARG(3), (ARG(4) & 1) != 0, 0));
}

W32(GetMessageA)
{
    get_one(ARG(0), ARG(1), ARG(2), ARG(3), 1, 1);
    RET(4, MEM32(ARG(0) + 4) != WM_QUIT);
}

W32(WaitMessage)
{
    MsgQueue *q;
    QMsg m;
    mq_init();
    for (;;) {
        int got;
        pump_sdl();
        SDL_LockMutex(g_mq_lock);
        q = queue_for(cur_tid());
        got = fetch(q, &m, 0, 0, 0, 0);
        if (!got) wait_for(q, 50);
        SDL_UnlockMutex(g_mq_lock);
        if (got) RET(0, 1);
    }
}

W32(GetQueueStatus)
{
    MsgQueue *q;
    uint32_t r = 0;
    mq_init();
    pump_sdl();
    SDL_LockMutex(g_mq_lock);
    q = queue_for(cur_tid());
    if (q->count) r |= 0x08u;                           /* QS_POSTMESSAGE (input is mixed in) */
    if (q->sends) r |= 0x40u;                           /* QS_SENDMESSAGE */
    if (next_timer_ms(q->tid, 1) == 0) r |= 0x10u;      /* QS_TIMER */
    SDL_UnlockMutex(g_mq_lock);
    if (wnd_find_paint(cur_tid(), 0)) r |= 0x20u;       /* QS_PAINT */
    r &= ARG(0);
    RET(1, (r << 16) | r);
}

uint32_t msg_dispatch(uint32_t m)
{
    uint32_t hwnd = MEM32(m), msg = MEM32(m + 4), r;
    Wnd *w;
    if (msg == WM_TIMER && MEM32(m + 12) && timer_proc_known(MEM32(m + 12))) {
        uint32_t a[4] = { hwnd, WM_TIMER, MEM32(m + 8), (uint32_t)SDL_GetTicks() };
        guest_call(MEM32(m + 12), 4, a);
        return 0;
    }
    w = wnd_get(hwnd);
    if (!w) return 0;
    r = call_wndproc(w->wndproc, hwnd, msg, MEM32(m + 8), MEM32(m + 12));
    if (msg == WM_PAINT && (w = wnd_get(hwnd)) && w->invalid) w->invalid = 0;   /* no BeginPaint */
    return r;
}

W32(DispatchMessageA) { RET(1, msg_dispatch(ARG(0))); }

/* WM_CHAR for the keys SDL gives no text for; printable text comes from SDL text input. */
int msg_translate(uint32_t m)
{
    uint32_t msg = MEM32(m + 4), vk = MEM32(m + 8), ch = 0;
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return 0;
    switch (vk) {
    case 0x0D: case 0x08: case 0x09: case 0x1B: ch = vk; break;
    default:
        if ((g_key_state[0x11] & 0x80) && !(g_key_state[0x12] & 0x80) && vk >= 'A' && vk <= 'Z')
            ch = vk - 'A' + 1;                          /* Ctrl+letter */
        break;
    }
    if (!ch) return 0;
    mq_init();
    SDL_LockMutex(g_mq_lock);
    enqueue(queue_for(cur_tid()), MEM32(m), msg == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR, ch, MEM32(m + 12), 1);
    SDL_UnlockMutex(g_mq_lock);
    return 1;
}

W32(TranslateMessage) { RET(1, msg_translate(ARG(0))); }

static void post_quit_again(uint32_t code)
{
    MsgQueue *q;
    SDL_LockMutex(g_mq_lock);
    q = queue_for(cur_tid());
    q->quit = 1;
    q->quit_code = code;
    SDL_UnlockMutex(g_mq_lock);
}

/* For modal loops: 1 = got one into msgp (WM_QUIT included: 0 after it is put back). */
int msg_get(uint32_t msgp)
{
    get_one(msgp, 0, 0, 0, 1, 1);
    if (MEM32(msgp + 4) == WM_QUIT) {
        post_quit_again(MEM32(msgp + 8));
        return 0;
    }
    return 1;
}

/* ---- the session is never locked ---- */
W32(OpenInputDesktop) { RET(3, 0x00B00001u); }
W32(CloseDesktop) { RET(1, 1); }
W32(MessageBeep) { RET(1, 1); }

const W32Export w32_user32_exports_message[] = {
    X(SetTimer, 4), X(KillTimer, 2),
    X(SetFocus, 1), X(GetFocus, 0), X(SetActiveWindow, 1), X(GetActiveWindow, 0),
    X(GetForegroundWindow, 0), X(SetForegroundWindow, 1), X(SetCapture, 1), X(GetCapture, 0),
    X(ReleaseCapture, 0), X(ClipCursor, 1),
    X(DefWindowProcA, 4), X(CallWindowProcA, 5), X(SendMessageA, 4), X(PostMessageA, 4),
    X(PostThreadMessageA, 4), X(PostQuitMessage, 1), X(InSendMessage, 0),
    X(MapVirtualKeyA, 2), X(VkKeyScanA, 1), X(GetAsyncKeyState, 1),
    X(PeekMessageA, 5), X(GetMessageA, 4), X(WaitMessage, 0), X(GetQueueStatus, 1),
    X(DispatchMessageA, 1), X(TranslateMessage, 1),
    X(OpenInputDesktop, 3), X(CloseDesktop, 1), X(MessageBeep, 1),
    XEND
};
