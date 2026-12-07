/*
 * Our Win32: what WA.exe calls, implemented on the portable host.
 *
 * A handler is `void f(void)`: arguments are on the guest stack ([esp] is the
 * return address, ARG(0) the first argument), the result goes to g_eax, and
 * the handler pops what a stdcall callee pops (RET) or only the return
 * address for cdecl (RET_C).
 */
#ifndef WA_W32_H
#define WA_W32_H

#include <string.h>

#include "../port/port.h"

#define ARG(n)   MEM32(g_esp + 4u + 4u * (uint32_t)(n))
#define ARGP(n)  G2H(ARG(n))
#define ARGS(n)  GSTR(ARG(n))
#define RET(nargs, v)  do { g_eax = (uint32_t)(v); g_esp += 4u + 4u * (uint32_t)(nargs); return; } while (0)
#define RET_C(v)       do { g_eax = (uint32_t)(v); g_esp += 4u; return; } while (0)

#define W32(name) static void w_##name(void)
/* Export table entries. */
#define X(name, nargs)      { #name, 0, nargs, w_##name }
#define XO(name, ord, nargs) { #name, ord, nargs, w_##name }
/* Known export, not implemented yet: calling it stops with its name. */
#define XN(name)            { #name, 0, 0, NULL }
#define XEND                { NULL, 0, 0, NULL }

extern const W32Module *const w32_modules[];   /* NULL-terminated, modules.c */
extern int w32_trace;                           /* WA_TRACE_CALLS=1: log every import call */

/* Guest-visible error codes we use. */
#define ERROR_SUCCESS            0u
#define ERROR_FILE_NOT_FOUND     2u
#define ERROR_PATH_NOT_FOUND     3u
#define ERROR_ACCESS_DENIED      5u
#define ERROR_INVALID_HANDLE     6u
#define ERROR_NOT_ENOUGH_MEMORY  8u
#define ERROR_NO_MORE_FILES      18u
#define ERROR_HANDLE_EOF         38u
#define ERROR_NOT_SUPPORTED      50u
#define ERROR_FILE_EXISTS        80u
#define ERROR_INVALID_PARAMETER  87u
#define ERROR_INSUFFICIENT_BUFFER 122u
#define ERROR_MOD_NOT_FOUND      126u
#define ERROR_PROC_NOT_FOUND     127u
#define ERROR_ALREADY_EXISTS     183u
#define ERROR_MORE_DATA          234u
#define ERROR_NO_MORE_ITEMS      259u

/* Thread environment block fields we keep (thread.c). */
#define TIB_SEH          0x00u
#define TIB_STACK_BASE   0x04u
#define TIB_STACK_LIMIT  0x08u
#define TIB_SELF         0x18u
#define TIB_PID          0x20u
#define TIB_TID          0x24u
#define TIB_PEB          0x30u
#define TIB_LAST_ERROR   0x34u
#define TIB_TLS_SLOTS    0xE10u   /* 64 slots, as Windows */
#define TIB_FLS_SLOTS    0xF10u   /* ours: 64 more for FlsAlloc */
#define TLS_SLOTS        64

static inline void set_last_error(uint32_t e) { MEM32(g_fs_base + TIB_LAST_ERROR) = e; }

/* kernel32.c */
uint32_t w32_process_heap(void);
/* Handles (handles.c): small integers, typed. */
enum { H_FREE, H_FILE, H_FIND, H_EVENT, H_MUTEX, H_SEMAPHORE, H_THREAD, H_MAPPING, H_REGKEY,
       H_DC, H_GDI };
uint32_t handle_new(int type, void *obj);
void *handle_get(uint32_t h, int type);
int handle_type(uint32_t h);
void handle_free(uint32_t h);
/* CloseHandle for types other files own: the closer frees obj; the handle is freed after. */
void handle_set_closer(int type, void (*fn)(uint32_t h, void *obj));
int handle_close_other(uint32_t h);

/* Text helpers: guest UTF-16 <-> host. */
size_t w32_wcslen(uint32_t wva);
/* Copies a guest UTF-16 string to host 8-bit text (Latin-1 for now). */
void w32_w2a(uint32_t wva, char *out, size_t n);
/* Writes host text as UTF-16 into guest memory (n in characters, incl. the
 * terminator). Returns characters written without the terminator. */
uint32_t w32_a2w(const char *s, uint32_t wva, uint32_t n);

#endif
