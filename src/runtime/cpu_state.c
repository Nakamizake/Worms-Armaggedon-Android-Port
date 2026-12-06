/*
 * Guest CPU state and the small helpers the lifted code links against.
 *
 * Registers are thread-local: every host thread that runs guest code has its
 * own register file, as every Win32 thread has its own CPU context.
 */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>

#include "recomp_types.h"
#include "wa_runtime.h"

/* ---- register file ---- */
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
RECOMP_TLS uint32_t g_ebx, g_esi, g_edi, g_ebp;
RECOMP_TLS uint32_t g_fs_base;
RECOMP_TLS uint32_t g_seh_ebp;
RECOMP_TLS int g_df;
RECOMP_TLS uint32_t g_eflags = 0x202;
RECOMP_TLS double g_fp_stack[8];
RECOMP_TLS int g_fp_top;
RECOMP_TLS uint16_t g_fp_control_word = 0x027F;
RECOMP_TLS int g_fp_cmp;
RECOMP_TLS uint16_t g_fp_cc;
RECOMP_TLS uint32_t g_mxcsr = 0x1F80;
RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3;
RECOMP_TLS RecompXmm g_xmm4, g_xmm5, g_xmm6, g_xmm7;
/* MMX registers: mmx_state.c (their type is only visible to generated code). */

/* Stage 1 maps guest memory 1:1 (guest pointers are host pointers). */
ptrdiff_t g_xbox_mem_offset = 0;
int g_force_return = 0;
/* hi == 0 lets every indirect-call target through to the lookups: calls to
 * native code (IAT entries, COM vtables) are resolved by recomp_lookup_kernel.
 * wa_text_lo/hi hold the real code range for our own checks. */
uint32_t g_xbox_code_lo = 0;
uint32_t g_xbox_code_hi = 0;

volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
volatile uint32_t g_icall_trace_idx;
volatile uint64_t g_icall_count;
volatile uint64_t g_icall_guard_hits;
volatile uint64_t g_icall_guard_misses;
int32_t g_xbox_guest_cpu_preempt = 0;

void xbox_GuestCpuPreempt(uint32_t va) { (void)va; }

/* ---- CPU instructions with no portable C form ---- */
/* The guest sees no SSE2. WA.exe's CRT (MSVC 8, sub_005EC81D) tests CPUID.1:EDX
 * bit 26 to pick SSE2 versions of memset/memcpy and its math library (pow,
 * exp, log...), which use packed-double and integer SSE2 forms the lifter does
 * not translate. Without the bit it takes the x87 paths, which it does.
 * Cross-play note: the original on a modern PC takes the SSE2 math paths; if
 * game logic depends on those functions, results may differ in the last bits. */
void xbox_Cpuid(uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    int r[4];
    __cpuidex(r, (int)leaf, (int)subleaf);
    if (leaf == 1) {
        r[3] &= ~(1 << 26);                                   /* EDX.SSE2 */
        r[2] &= ~((1 << 0) | (1 << 9) | (1 << 19) | (1 << 20)); /* ECX.SSE3/SSSE3/SSE4.1/4.2 */
    }
    memcpy(out, r, sizeof(r));
}

uint64_t xbox_ReadTimeStampCounter(void) { return __rdtsc(); }

uint32_t xbox_PortIn(uint32_t port, int width)
{
    wa_log("[CPU] in port 0x%X width %d ignored\n", port, width);
    return 0;
}

void xbox_PortOut(uint32_t port, uint32_t value, int width)
{
    wa_log("[CPU] out port 0x%X = 0x%X width %d ignored\n", port, value, width);
}

void recomp_debug_service(uint32_t service, uint32_t arg_va)
{
    wa_log("[CPU] int 2D service %u arg 0x%08X\n", service, arg_va);
}

/* ---- guest setjmp/longjmp: one host jmp_buf per guest buffer address ---- */
#define SJ_SLOTS 64
static struct { uint32_t va; jmp_buf buf; } g_sj[SJ_SLOTS];

jmp_buf *recomp_setjmp_slot(uint32_t buf_va)
{
    int i, free_i = -1;
    for (i = 0; i < SJ_SLOTS; i++) {
        if (g_sj[i].va == buf_va) return &g_sj[i].buf;
        if (!g_sj[i].va && free_i < 0) free_i = i;
    }
    if (free_i < 0) { wa_log("[CPU] setjmp slots exhausted\n"); abort(); }
    g_sj[free_i].va = buf_va;
    return &g_sj[free_i].buf;
}

int recomp_guest_longjmp(uint32_t buf_va, uint32_t value)
{
    int i;
    for (i = 0; i < SJ_SLOTS; i++)
        if (g_sj[i].va == buf_va) longjmp(g_sj[i].buf, value ? (int)value : 1);
    wa_log("[CPU] longjmp to unknown buffer 0x%08X\n", buf_va);
    return 0;
}

/* ---- diagnostics ---- */
void recomp_trace_enter(const char *name, uint32_t va) { wa_log("> %s %08X\n", name, va); }
void recomp_trace_exit(const char *name, uint32_t va) { wa_log("< %s %08X\n", name, va); }
void recomp_trace_esp(const char *name, const char *tag) { wa_log("  %s %s esp=%08X\n", name, tag, g_esp); }
void recomp_call_profile_hit(uint32_t va) { (void)va; }

void recomp_unimpl(const char *text, uint32_t va)
{
    wa_log("[UNIMPL] 0x%08X: %s\n", va, text);
}

void recomp_abi_violation_log(uint32_t va, uint32_t ebx0, uint32_t esi0,
                              uint32_t edi0, uint32_t esp0)
{
    wa_log("[ABI] call 0x%08X broke callee-saved regs (ebx %08X->%08X esi %08X->%08X "
           "edi %08X->%08X esp %08X->%08X)\n", va, ebx0, g_ebx, esi0, g_esi, edi0, g_edi,
           esp0, g_esp);
}

void recomp_icall_not_code_log(uint32_t va)
{
    wa_log("[ICALL] target 0x%08X is not code\n", va);
}

void recomp_icall_fail_log(uint32_t va)
{
    unsigned k;
    wa_log("[ICALL] unresolved target 0x%08X (esp %08X, return to %08X); recent:", va, g_esp,
           g_esp ? MEM32(g_esp) : 0);
    for (k = 0; k < ICALL_TRACE_SIZE; k++)
        wa_log(" %08X", g_icall_trace[(g_icall_trace_idx + k) & (ICALL_TRACE_SIZE - 1)]);
    wa_log("\n");
    if (!IsBadReadPtr((const void *)(uintptr_t)va, 16)) {
        const uint8_t *b = (const uint8_t *)(uintptr_t)va;
        wa_log("  target bytes:");
        for (k = 0; k < 16; k++) wa_log(" %02X", b[k]);
        wa_log("\n");
    }
}
