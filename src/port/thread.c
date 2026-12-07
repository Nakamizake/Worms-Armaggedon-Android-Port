/*
 * Guest threads: each host thread that runs guest code has its own guest stack
 * and TIB (fs:), both in guest memory.
 */
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"
#include "../w32/w32.h"

#define GUEST_STACK_SIZE 0x00400000u
#define TIB_SIZE         0x00001000u

static uint32_t g_peb;
static SDL_AtomicInt g_next_tid;

uint32_t guest_tib(void) { return g_fs_base; }

/* Sets up guest state for the calling host thread. */
void thread_init_guest(void)
{
    uint32_t stack = guest_vm_alloc(0, GUEST_STACK_SIZE, GMEM_RESERVE | GMEM_COMMIT);
    uint32_t tib = guest_vm_alloc(0, 0x10000, GMEM_RESERVE | GMEM_COMMIT);
    if (!stack || !tib) port_fatal("[THREAD] out of guest memory for a thread\n");
    if (!g_peb) {
        g_peb = guest_static_alloc(0x1000);
        MEM32(g_peb + 0x08) = WA_IMAGE_BASE;          /* ImageBaseAddress */
        MEM32(g_peb + 0x18) = w32_process_heap();     /* ProcessHeap */
        MEM32(g_peb + 0xA4) = 10;                     /* OSMajorVersion */
        MEM16(g_peb + 0xAC) = 19045;                  /* OSBuildNumber */
        MEM32(g_peb + 0xB0) = 2;                      /* OSPlatformId */
    }
    MEM32(tib + TIB_SEH) = 0xFFFFFFFFu;
    MEM32(tib + TIB_STACK_BASE) = stack + GUEST_STACK_SIZE;
    MEM32(tib + TIB_STACK_LIMIT) = stack;
    MEM32(tib + TIB_SELF) = tib;
    MEM32(tib + TIB_PID) = 0x1000u;
    MEM32(tib + TIB_TID) = 0x2000u + 4u * (uint32_t)SDL_AddAtomicInt(&g_next_tid, 1);
    MEM32(tib + TIB_PEB) = g_peb;
    g_fs_base = tib;
    g_esp = stack + GUEST_STACK_SIZE - 16;
    g_fp_top = 0;
    g_fp_control_word = 0x027F;
    g_mxcsr = 0x1F80;
    g_eflags = 0x202;
    g_df = 0;
}

void thread_init_guest_main(void) { thread_init_guest(); }
