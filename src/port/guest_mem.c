/*
 * Guest memory: one 4 GB reservation, a page allocator on top of it
 * (VirtualAlloc) and the heap behind HeapAlloc / LocalAlloc / GlobalAlloc.
 *
 * Every guest address is a 32-bit offset into the reservation, so lifted code
 * and our Win32 implementation share pointers through G2H / H2G.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"
#include "../host/host.h"

#define GUEST_SPACE   0x100000000ull
#define GRANULE       0x10000u          /* allocation granularity, as on Windows */
#define PAGE          0x1000u
#define NGRANULES     (uint32_t)(GUEST_SPACE / GRANULE)
#define VM_LO         0x00010000u       /* lowest address handed out on request */
#define VM_HINT_START 0x01000000u       /* where "anywhere" allocations start */
#define VM_HI         0xF0000000u       /* above: reserved for bridges and the like */

ptrdiff_t g_xbox_mem_offset;

static SDL_Mutex *g_vm_lock;
/* Per granule: 0 free, else the region's first granule + 1 (so 0 stays "free"). */
static uint32_t *g_owner;
static uint32_t *g_region_len;          /* granules, valid at the first granule */
static uint32_t g_hint = VM_HINT_START / GRANULE;

int guest_mem_init(void)
{
    void *base = host_reserve((size_t)GUEST_SPACE);
    if (!base) { port_log("[MEM] cannot reserve 4 GB of address space\n"); return 0; }
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)base;
    g_owner = (uint32_t *)calloc(NGRANULES, sizeof(uint32_t));
    g_region_len = (uint32_t *)calloc(NGRANULES, sizeof(uint32_t));
    g_vm_lock = SDL_CreateMutex();
    if (!g_owner || !g_region_len || !g_vm_lock) return 0;
    port_log("[MEM] guest space at host %p\n", base);
    return 1;
}

static int range_free(uint32_t g, uint32_t n)
{
    uint32_t i;
    if (g < VM_LO / GRANULE || g + n > VM_HI / GRANULE) return 0;
    for (i = 0; i < n; i++)
        if (g_owner[g + i]) return 0;
    return 1;
}

static void range_take(uint32_t g, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) g_owner[g + i] = g + 1;
    g_region_len[g] = n;
}

uint32_t guest_vm_alloc(uint32_t addr, uint32_t size, uint32_t type)
{
    uint32_t n, g, result = 0;
    if (!size) return 0;
    SDL_LockMutex(g_vm_lock);
    if (addr && g_owner[addr / GRANULE] && !(type & GMEM_RESERVE)) {
        /* Commit inside a region reserved earlier. */
        uint32_t lo = addr & ~(PAGE - 1);
        uint32_t hi = (addr + size + PAGE - 1) & ~(PAGE - 1);
        if (host_commit(G2H(lo), hi - lo)) result = lo;
        SDL_UnlockMutex(g_vm_lock);
        return result;
    }
    n = (size + GRANULE - 1) / GRANULE;
    if (addr) {
        g = addr / GRANULE;
        if (!range_free(g, n)) { SDL_UnlockMutex(g_vm_lock); return 0; }
    } else {
        uint32_t start = g_hint, tries = 0;
        g = start;
        for (;;) {
            if (g + n > VM_HI / GRANULE) g = VM_HINT_START / GRANULE;
            if (range_free(g, n)) break;
            g += g_owner[g] ? g_region_len[g_owner[g] - 1] - (g - (g_owner[g] - 1)) : 1;
            if (++tries > NGRANULES) { SDL_UnlockMutex(g_vm_lock); return 0; }
        }
        g_hint = g + n;
    }
    range_take(g, n);
    result = g * GRANULE;
    if ((type & GMEM_COMMIT) && !host_commit(G2H(result), n * GRANULE)) {
        uint32_t i;
        for (i = 0; i < n; i++) g_owner[g + i] = 0;
        result = 0;
    }
    SDL_UnlockMutex(g_vm_lock);
    return result;
}

int guest_vm_free(uint32_t addr)
{
    uint32_t g = addr / GRANULE, n, i;
    SDL_LockMutex(g_vm_lock);
    if (!g_owner[g] || g_owner[g] - 1 != g) { SDL_UnlockMutex(g_vm_lock); return 0; }
    n = g_region_len[g];
    host_decommit(G2H(addr), (size_t)n * GRANULE);
    for (i = 0; i < n; i++) g_owner[g + i] = 0;
    g_region_len[g] = 0;
    SDL_UnlockMutex(g_vm_lock);
    return 1;
}

uint32_t guest_vm_region(uint32_t addr, uint32_t *size)
{
    uint32_t g = addr / GRANULE, head;
    if (!g_owner[g]) { if (size) *size = 0; return 0; }
    head = g_owner[g] - 1;
    if (size) *size = g_region_len[head] * GRANULE;
    return head * GRANULE;
}

/* Called by the loader for WA.exe's own range, which is not handed out. */
void guest_vm_mark(uint32_t addr, uint32_t size)
{
    uint32_t g = addr / GRANULE, n = (size + GRANULE - 1) / GRANULE;
    SDL_LockMutex(g_vm_lock);
    range_take(g, n);
    SDL_UnlockMutex(g_vm_lock);
}

/* ------------------------------------------------------------------ */
/* Heap                                                                */
/* ------------------------------------------------------------------ */
/*
 * Size classes: 16-byte steps up to 1 KB, then four steps per doubling up to
 * 512 KB. Freed blocks go on a per-class list (next pointer in the first word);
 * new blocks are carved from 1 MB chunks. Larger blocks get their own pages.
 * Each block has an 8-byte header right before the user pointer: the requested
 * size and a tag (magic + class). User pointers are 16-byte aligned.
 */
#define HEAP_MAGIC   0x48500000u
#define HEAP_FREED   0x46520000u
#define CLASS_LARGE  0xFFFFu
#define CHUNK_SIZE   0x00100000u
#define LARGE_MIN    0x00080000u
#define LARGE_PAD    16u
#define MAX_CLASSES  128

static SDL_Mutex *g_heap_lock;
static uint32_t g_class_cap[MAX_CLASSES];
static uint32_t g_class_free[MAX_CLASSES];
static int g_nclasses;
static uint32_t g_chunk_cur, g_chunk_end;
#define MAX_CHUNKS 4096
static uint32_t g_chunks[MAX_CHUNKS];   /* every chunk carved from, for guest_heap_dump */
static int g_nchunks;

static void heap_init_classes(void)
{
    uint32_t cap;
    int n = 0;
    for (cap = 16; cap <= 1024; cap += 16) g_class_cap[n++] = cap;
    for (cap = 1024; cap < LARGE_MIN; cap *= 2) {
        g_class_cap[n++] = cap + cap / 4;
        g_class_cap[n++] = cap + cap / 2;
        g_class_cap[n++] = cap + cap * 3 / 4;
        g_class_cap[n++] = cap * 2;
    }
    g_nclasses = n;
}

static int class_of(uint32_t size)
{
    int lo = 0, hi = g_nclasses - 1;
    if (size > g_class_cap[hi]) return -1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (g_class_cap[mid] >= size) hi = mid; else lo = mid + 1;
    }
    return lo;
}

static uint32_t carve(uint32_t total)
{
    uint32_t p;
    /* Keep user pointers 16-aligned: blocks start at 8 mod 16. */
    uint32_t start = ((g_chunk_cur + 8 + 15) & ~15u) - 8;
    if (!g_chunk_cur || start + total > g_chunk_end) {
        uint32_t c = guest_vm_alloc(0, CHUNK_SIZE, GMEM_RESERVE | GMEM_COMMIT);
        if (!c) return 0;
        if (g_nchunks < MAX_CHUNKS) g_chunks[g_nchunks++] = c;
        g_chunk_cur = c;
        g_chunk_end = c + CHUNK_SIZE;
        start = c + 8;
    }
    p = start;
    g_chunk_cur = start + total;
    return p;
}

uint32_t guest_malloc(uint32_t size, int zero)
{
    uint32_t user;
    int cls;
    if (!g_heap_lock) { g_heap_lock = SDL_CreateMutex(); heap_init_classes(); }
    cls = class_of(size ? size : 1);
    if (cls < 0) {
        uint32_t base = guest_vm_alloc(0, size + LARGE_PAD, GMEM_RESERVE | GMEM_COMMIT);
        if (!base) return 0;
        user = base + LARGE_PAD;
        MEM32(user - 8) = size;
        MEM32(user - 4) = HEAP_MAGIC | CLASS_LARGE;
        return user;   /* fresh pages are zero */
    }
    SDL_LockMutex(g_heap_lock);
    user = g_class_free[cls];
    if (user) {
        g_class_free[cls] = MEM32(user);
    } else {
        uint32_t block = carve(g_class_cap[cls] + 8);
        if (!block) { SDL_UnlockMutex(g_heap_lock); return 0; }
        user = block + 8;
    }
    MEM32(user - 8) = size;
    MEM32(user - 4) = HEAP_MAGIC | (uint32_t)cls;
    SDL_UnlockMutex(g_heap_lock);
    if (zero) memset(G2H(user), 0, size);
    return user;
}

/* Tests (WA_MEMSNAP, opengl.c): WA.exe's image and the heap's chunks (not the large blocks)
 * to a file, each as base, length, bytes (little-endian 32-bit words). */
int guest_heap_dump(const char *path)
{
    FILE *f = fopen(path, "wb");
    uint32_t img, len;
    int i;
    if (!f) return 0;
    img = guest_vm_region(0x400000u, &len);
    if (img && (MEM32(img) & 0xFFFFu) == 0x5A4Du) len = MEM32(img + MEM32(img + 0x3C) + 0x50);   /* SizeOfImage */
    if (img && len) {
        fwrite(&img, 4, 1, f);
        fwrite(&len, 4, 1, f);
        fwrite(G2H(img), 1, len, f);
    }
    if (g_heap_lock) SDL_LockMutex(g_heap_lock);
    for (i = 0; i < g_nchunks; i++) {
        uint32_t b = g_chunks[i], n = CHUNK_SIZE;
        fwrite(&b, 4, 1, f);
        fwrite(&n, 4, 1, f);
        fwrite(G2H(b), 1, n, f);
    }
    if (g_heap_lock) SDL_UnlockMutex(g_heap_lock);
    fclose(f);
    return 1;
}

/* The live heap blocks of `size` bytes whose first word is `first` (a C++ class's vtable),
 * up to max of them into out; how many. Large blocks are not looked at. */
int guest_heap_find(uint32_t first, uint32_t size, uint32_t *out, int max)
{
    int i, n = 0, cls;
    if (!g_heap_lock || (cls = class_of(size)) < 0) return 0;
    SDL_LockMutex(g_heap_lock);
    for (i = 0; i < g_nchunks && n < max; i++) {
        const uint32_t *w = (const uint32_t *)G2H(g_chunks[i]);
        uint32_t k, tag = HEAP_MAGIC | (uint32_t)cls;
        for (k = 4; k < CHUNK_SIZE / 4 && n < max; k += 4)         /* user pointers: 16-aligned */
            if (w[k] == first && w[k - 1] == tag && w[k - 2] == size) out[n++] = g_chunks[i] + k * 4;
    }
    SDL_UnlockMutex(g_heap_lock);
    return n;
}

int guest_is_heap_block(uint32_t va)
{
    if (va < 0x10000u || (va & 7)) return 0;
    if (!guest_vm_region(va - 8, NULL)) return 0;
    return (MEM32(va - 4) & 0xFFFF0000u) == HEAP_MAGIC;
}

void guest_free(uint32_t va)
{
    uint32_t tag;
    if (!va) return;
    if (!guest_is_heap_block(va)) { port_log("[HEAP] free of a non-heap pointer 0x%08X\n", va); return; }
    tag = MEM32(va - 4);
    if ((tag & 0xFFFFu) == CLASS_LARGE) {
        MEM32(va - 4) = HEAP_FREED;
        guest_vm_free(va - LARGE_PAD);
        return;
    }
    SDL_LockMutex(g_heap_lock);
    MEM32(va - 4) = HEAP_FREED | (tag & 0xFFFFu);
    MEM32(va) = g_class_free[tag & 0xFFFFu];
    g_class_free[tag & 0xFFFFu] = va;
    SDL_UnlockMutex(g_heap_lock);
}

uint32_t guest_msize(uint32_t va)
{
    return guest_is_heap_block(va) ? MEM32(va - 8) : 0xFFFFFFFFu;
}

static uint32_t block_capacity(uint32_t va)
{
    uint32_t tag = MEM32(va - 4) & 0xFFFFu, size;
    if (tag != CLASS_LARGE) return g_class_cap[tag];
    guest_vm_region(va - LARGE_PAD, &size);
    return size - LARGE_PAD;
}

uint32_t guest_realloc(uint32_t va, uint32_t size, int zero, int in_place_only)
{
    uint32_t old, nva;
    if (!va) return in_place_only ? 0 : guest_malloc(size, zero);
    if (!guest_is_heap_block(va)) { port_log("[HEAP] realloc of a non-heap pointer 0x%08X\n", va); return 0; }
    old = MEM32(va - 8);
    if (size <= block_capacity(va)) {
        if (zero && size > old) memset((uint8_t *)G2H(va) + old, 0, size - old);
        MEM32(va - 8) = size;
        return va;
    }
    if (in_place_only) return 0;
    nva = guest_malloc(size, 0);
    if (!nva) return 0;
    memcpy(G2H(nva), G2H(va), old);
    if (zero) memset((uint8_t *)G2H(nva) + old, 0, size - old);
    guest_free(va);
    return nva;
}

/* ---- permanent runtime allocations ---- */
static uint32_t g_static_cur, g_static_end;

uint32_t guest_static_alloc(uint32_t size)
{
    uint32_t p;
    size = (size + 15) & ~15u;
    if (!g_static_cur || g_static_cur + size > g_static_end) {
        uint32_t len = size > CHUNK_SIZE ? size : CHUNK_SIZE;
        g_static_cur = guest_vm_alloc(0, len, GMEM_RESERVE | GMEM_COMMIT);
        if (!g_static_cur) port_fatal("[MEM] out of guest memory\n");
        g_static_end = g_static_cur + len;
    }
    p = g_static_cur;
    g_static_cur += size;
    return p;
}

uint32_t guest_strdup(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, p = guest_static_alloc(n);
    memcpy(G2H(p), s, n);
    return p;
}

uint32_t guest_heap_strdup(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, p = guest_malloc(n, 0);
    if (p) memcpy(G2H(p), s, n);
    return p;
}
