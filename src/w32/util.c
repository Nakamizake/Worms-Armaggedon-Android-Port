/* Handles and text helpers shared by the Win32 modules. */
#include <SDL3/SDL.h>

#include "w32.h"

/* ---- handles: (index + 1) * 4, so they look like Windows handles ---- */
#define HANDLE_MAX 4096
static struct { int type; void *obj; } g_handles[HANDLE_MAX];
static SDL_Mutex *g_handle_lock;

uint32_t handle_new(int type, void *obj)
{
    int i;
    if (!g_handle_lock) g_handle_lock = SDL_CreateMutex();
    SDL_LockMutex(g_handle_lock);
    for (i = 0; i < HANDLE_MAX; i++)
        if (g_handles[i].type == H_FREE) {
            g_handles[i].type = type;
            g_handles[i].obj = obj;
            SDL_UnlockMutex(g_handle_lock);
            return (uint32_t)(i + 1) * 4u;
        }
    SDL_UnlockMutex(g_handle_lock);
    port_fatal("[W32] out of handles\n");
    return 0;
}

static int handle_index(uint32_t h)
{
    if (!h || (h & 3) || h / 4 > HANDLE_MAX) return -1;
    return (int)(h / 4) - 1;
}

void *handle_get(uint32_t h, int type)
{
    int i = handle_index(h);
    if (i < 0 || g_handles[i].type != type) return NULL;
    return g_handles[i].obj;
}

int handle_type(uint32_t h)
{
    int i = handle_index(h);
    return i < 0 ? H_FREE : g_handles[i].type;
}

void handle_free(uint32_t h)
{
    int i = handle_index(h);
    if (i < 0) return;
    SDL_LockMutex(g_handle_lock);
    g_handles[i].type = H_FREE;
    g_handles[i].obj = NULL;
    SDL_UnlockMutex(g_handle_lock);
}

/* ---- text ---- */

size_t w32_wcslen(uint32_t wva)
{
    size_t n = 0;
    while (MEM16(wva + 2 * n)) n++;
    return n;
}

void w32_w2a(uint32_t wva, char *out, size_t n)
{
    size_t i;
    if (!n) return;
    for (i = 0; i + 1 < n; i++) {
        uint16_t c = MEM16(wva + 2 * i);
        if (!c) break;
        out[i] = c < 256 ? (char)c : '?';
    }
    out[i] = 0;
}

uint32_t w32_a2w(const char *s, uint32_t wva, uint32_t n)
{
    uint32_t i;
    if (!n) return 0;
    for (i = 0; i + 1 < n && s[i]; i++) MEM16(wva + 2 * i) = (uint8_t)s[i];
    MEM16(wva + 2 * i) = 0;
    return i;
}

/* ---- closers for handle types owned by other files (threads, events...) ---- */
static void (*g_closers[16])(uint32_t h, void *obj);

void handle_set_closer(int type, void (*fn)(uint32_t h, void *obj))
{
    if (type > 0 && type < 16) g_closers[type] = fn;
}

int handle_close_other(uint32_t h)
{
    int t = handle_type(h);
    if (t <= 0 || t >= 16 || !g_closers[t]) return 0;
    g_closers[t](h, handle_get(h, t));
    handle_free(h);
    return 1;
}
