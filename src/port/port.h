/*
 * Portable host (stage 2): shared declarations.
 *
 * Guest memory is a 4 GB reservation; a guest address va lives at host
 * address g_xbox_mem_offset + va. Nothing here includes windows.h: the Win32
 * API the game sees is ours (src/w32), the platform below is SDL3 plus a few
 * host calls (src/host).
 */
#ifndef WA_PORT_H
#define WA_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "recomp_types.h"

#define WA_IMAGE_BASE 0x00400000u
#define WA_ENTRY      0x005D8B6Cu

/* ---- logging ---- */
void port_log(const char *fmt, ...);
void port_fatal(const char *fmt, ...);

/* ---- guest <-> host pointers ---- */
#define G2H(va) ((void *)((uintptr_t)(uint32_t)(va) + (uintptr_t)g_xbox_mem_offset))
#define H2G(p)  ((uint32_t)((uintptr_t)(p) - (uintptr_t)g_xbox_mem_offset))
#define GSTR(va) ((const char *)G2H(va))

/* ---- guest memory (guest_mem.c) ---- */
int guest_mem_init(void);
/* Page allocator (VirtualAlloc): granularity 64 KB, pages 4 KB. addr 0 = anywhere.
 * Returns the guest address or 0. */
#define GMEM_RESERVE 0x2000u
#define GMEM_COMMIT  0x1000u
uint32_t guest_vm_alloc(uint32_t addr, uint32_t size, uint32_t type);
int guest_vm_free(uint32_t addr);
/* Base and size of the reservation holding addr (VirtualQuery); 0 if free. */
uint32_t guest_vm_region(uint32_t addr, uint32_t *size);
/* Marks a range as taken without committing (the loader, for WA.exe). */
void guest_vm_mark(uint32_t addr, uint32_t size);
/* Heap (HeapAlloc and friends). One allocator serves every heap handle. */
uint32_t guest_malloc(uint32_t size, int zero);
void guest_free(uint32_t va);
uint32_t guest_realloc(uint32_t va, uint32_t size, int zero, int in_place_only);
uint32_t guest_msize(uint32_t va);
int guest_is_heap_block(uint32_t va);
int guest_heap_find(uint32_t first, uint32_t size, uint32_t *out, int max);
/* Small permanent guest allocations for the runtime itself (strings, structs). */
uint32_t guest_static_alloc(uint32_t size);
uint32_t guest_strdup(const char *s);
/* A heap copy, freed with guest_free. */
uint32_t guest_heap_strdup(const char *s);

/* ---- PE image (loader.c) ---- */
int pe_load(const char *host_path);
/* Resource lookup in WA.exe's .rsrc: type/name are either an integer id
 * (<= 0xFFFF) or a guest string. Returns the guest address of the data. */
uint32_t pe_find_resource(uint32_t type, uint32_t name, uint32_t lang, uint32_t *size);
uint32_t pe_image_size(void);

/* ---- import bridges (bridge.c) ---- */
/* A handler reads its arguments from the guest stack: [esp] is the return
 * address, [esp+4] the first argument; it sets g_eax (and g_edx) and pops what
 * the callee owns (RET_STD). */
typedef void (*w32_handler)(void);
typedef struct {
    const char *name;   /* NULL for ordinal-only exports */
    uint16_t ordinal;   /* 0 if none */
    uint8_t nargs;      /* stdcall argument count; 0xFF = cdecl */
    w32_handler fn;     /* NULL = known but not implemented yet */
} W32Export;
typedef struct {
    const char *dll;    /* lower case, with .dll */
    const W32Export *tables[6];  /* a DLL split over files; unused slots NULL */
} W32Module;

uint32_t bridge_for(const char *dll, const char *name, uint16_t ordinal);
uint32_t bridge_for_host(w32_handler fn, const char *label, uint8_t nargs);
int bridge_module_known(const char *dll);
/* Is name (or ordinal) an export we list for dll, implemented or not? */
int bridge_has_export(const char *dll, const char *name, uint16_t ordinal);
const char *bridge_name(uint32_t va);

/* ---- calling guest code from the host ---- */
/* Pushes args (stdcall order), a return address and runs the lifted function at
 * va on this thread. Returns eax. */
uint32_t guest_call(uint32_t va, int nargs, const uint32_t *args);

/* ---- threads (thread.c) ---- */
void thread_init_guest_main(void);
uint32_t guest_tib(void);

/* ---- paths (files.c) ---- */
/* Guest root of the game, as the game sees it ("C:\WA"). */
#define WA_GUEST_ROOT "C:\\WA"
extern char g_host_game_dir[1024];
extern char g_host_data_dir[1024];

#endif
