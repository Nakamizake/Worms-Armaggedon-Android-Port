/*
 * Guest CPU state and the helpers the lifted code links against, for the
 * portable host (the stage 1 version is src/runtime/cpu_state.c).
 *
 * Registers are thread-local: every host thread that runs guest code has its
 * own register file.
 */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "port.h"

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

int g_force_return = 0;
/* hi == 0 lets every indirect-call target through to the lookups; bridges
 * (0xFE000000+) are resolved by recomp_lookup_kernel. */
uint32_t g_xbox_code_lo = 0;
uint32_t g_xbox_code_hi = 0;

volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
volatile uint32_t g_icall_trace_idx;
volatile uint64_t g_icall_count;
volatile uint64_t g_icall_guard_hits;
volatile uint64_t g_icall_guard_misses;
int32_t g_xbox_guest_cpu_preempt = 0;

void xbox_GuestCpuPreempt(uint32_t va) { (void)va; }

/* The same CPU on every host: a Pentium-class Intel part with MMX and SSE but
 * no SSE2, so WA's CRT (MSVC 8) takes its x87 paths, as in stage 1 (whose replay
 * logs match the original). A fixed answer keeps arm64 and x86-64 hosts alike. */
void xbox_Cpuid(uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    (void)subleaf;
    memset(out, 0, 16);
    switch (leaf) {
    case 0:
        out[0] = 1;
        memcpy(&out[1], "Genu", 4);   /* ebx */
        memcpy(&out[3], "ineI", 4);   /* edx */
        memcpy(&out[2], "ntel", 4);   /* ecx */
        break;
    case 1:
        out[0] = 0x000006F6;          /* family 6 */
        out[3] = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) |
                 (1u << 24) | (1u << 25);   /* FPU TSC CX8 CMOV MMX FXSR SSE */
        break;
    default:
        break;
    }
}

uint64_t xbox_ReadTimeStampCounter(void) { return SDL_GetPerformanceCounter(); }

uint32_t xbox_PortIn(uint32_t port, int width)
{
    port_log("[CPU] in port 0x%X width %d ignored\n", port, width);
    return 0;
}

void xbox_PortOut(uint32_t port, uint32_t value, int width)
{
    port_log("[CPU] out port 0x%X = 0x%X width %d ignored\n", port, value, width);
}

void recomp_debug_service(uint32_t service, uint32_t arg_va)
{
    port_log("[CPU] int 2D service %u arg 0x%08X\n", service, arg_va);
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
    if (free_i < 0) port_fatal("[CPU] setjmp slots exhausted\n");
    g_sj[free_i].va = buf_va;
    return &g_sj[free_i].buf;
}

int recomp_guest_longjmp(uint32_t buf_va, uint32_t value)
{
    int i;
    for (i = 0; i < SJ_SLOTS; i++)
        if (g_sj[i].va == buf_va) longjmp(g_sj[i].buf, value ? (int)value : 1);
    port_log("[CPU] longjmp to unknown buffer 0x%08X\n", buf_va);
    return 0;
}

/* ---- diagnostics ---- */
void recomp_trace_enter(const char *name, uint32_t va) { port_log("> %s %08X\n", name, va); }
void recomp_trace_exit(const char *name, uint32_t va) { port_log("< %s %08X\n", name, va); }
void recomp_trace_esp(const char *name, const char *tag) { port_log("  %s %s esp=%08X\n", name, tag, g_esp); }
void recomp_call_profile_hit(uint32_t va) { (void)va; }

void recomp_unimpl(const char *text, uint32_t va)
{
    port_log("[UNIMPL] 0x%08X: %s\n", va, text);
}

void recomp_abi_violation_log(uint32_t va, uint32_t ebx0, uint32_t esi0,
                              uint32_t edi0, uint32_t esp0)
{
    port_log("[ABI] call 0x%08X broke callee-saved regs (ebx %08X->%08X esi %08X->%08X "
             "edi %08X->%08X esp %08X->%08X)\n", va, ebx0, g_ebx, esi0, g_esi, edi0, g_edi,
             esp0, g_esp);
}

void recomp_icall_not_code_log(uint32_t va)
{
    port_log("[ICALL] target 0x%08X is not code\n", va);
}

void recomp_icall_fail_log(uint32_t va)
{
    unsigned k;
    port_log("[ICALL] unresolved target 0x%08X (esp %08X, return to %08X); recent:", va, g_esp,
             g_esp ? MEM32(g_esp) : 0);
    for (k = 0; k < ICALL_TRACE_SIZE; k++)
        port_log(" %08X", g_icall_trace[(g_icall_trace_idx + k) & (ICALL_TRACE_SIZE - 1)]);
    port_log("\n");
    if (guest_vm_region(va, NULL)) {
        port_log("  target bytes:");
        for (k = 0; k < 16; k++) port_log(" %02X", MEM8(va + k));
        port_log("\n");
    }
}
