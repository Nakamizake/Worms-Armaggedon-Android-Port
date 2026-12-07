/*
 * Import bridges: every function the game can reach outside its own code gets
 * a guest address 0xFE000000 + 4 * i. The lifted code ends every indirect call
 * it cannot resolve in recomp_lookup_kernel, which returns our handler (or a
 * stub that names what is missing and stops: the surface is found by running).
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "port.h"
#include "../w32/w32.h"

#define BRIDGE_BASE 0xFE000000u
#define BRIDGE_MAX  8192

typedef struct {
    char dll[32];
    const char *name;
    uint16_t ordinal;
    uint8_t nargs;
    w32_handler fn;
} Bridge;

static Bridge g_bridge[BRIDGE_MAX];
static int g_nbridge;
static RECOMP_TLS int t_bridge;

static const W32Module *module_find(const char *dll)
{
    const W32Module *const *m;
    for (m = w32_modules; *m; m++)
        if (!strcmp((*m)->dll, dll)) return *m;
    return NULL;
}

int bridge_module_known(const char *dll) { return module_find(dll) != NULL; }

static const W32Export *table_find(const W32Export *x, const char *name, uint16_t ordinal)
{
    if (!x) return NULL;
    for (; x->name || x->ordinal; x++) {
        if (name && x->name && !strcmp(x->name, name)) return x;
        if (!name && ordinal && x->ordinal == ordinal) return x;
    }
    return NULL;
}

static const W32Export *export_find(const W32Module *m, const char *name, uint16_t ordinal)
{
    int i;
    if (!m) return NULL;
    for (i = 0; i < 6; i++) {
        const W32Export *x = table_find(m->tables[i], name, ordinal);
        if (x) return x;
    }
    return NULL;
}

int bridge_has_export(const char *dll, const char *name, uint16_t ordinal)
{
    return export_find(module_find(dll), name, ordinal) != NULL;
}

uint32_t bridge_for(const char *dll_in, const char *name, uint16_t ordinal)
{
    char dll[32];
    const W32Export *x;
    int i;
    snprintf(dll, sizeof(dll), "%s", dll_in);
    for (i = 0; dll[i]; i++) dll[i] = (char)tolower((unsigned char)dll[i]);
    if (!strchr(dll, '.')) snprintf(dll + strlen(dll), sizeof(dll) - strlen(dll), ".dll");
    x = export_find(module_find(dll), name, ordinal);
    if (x && x->name) name = x->name;
    for (i = 0; i < g_nbridge; i++) {
        Bridge *b = &g_bridge[i];
        if (strcmp(b->dll, dll)) continue;
        if (name ? (b->name && !strcmp(b->name, name)) : (b->ordinal == ordinal && !b->name))
            return BRIDGE_BASE + 4u * (uint32_t)i;
    }
    if (g_nbridge >= BRIDGE_MAX) port_fatal("[W32] too many bridges\n");
    i = g_nbridge++;
    snprintf(g_bridge[i].dll, sizeof(g_bridge[i].dll), "%s", dll);
    g_bridge[i].name = name ? strdup(name) : NULL;
    g_bridge[i].ordinal = x ? x->ordinal : ordinal;
    g_bridge[i].nargs = x ? x->nargs : 0;
    g_bridge[i].fn = x ? x->fn : NULL;
    return BRIDGE_BASE + 4u * (uint32_t)i;
}

uint32_t bridge_for_host(w32_handler fn, const char *label, uint8_t nargs)
{
    int i;
    for (i = 0; i < g_nbridge; i++)
        if (fn && g_bridge[i].fn == fn && !strcmp(g_bridge[i].dll, "<host>")) return BRIDGE_BASE + 4u * (uint32_t)i;
    if (g_nbridge >= BRIDGE_MAX) port_fatal("[W32] too many bridges\n");
    i = g_nbridge++;
    snprintf(g_bridge[i].dll, sizeof(g_bridge[i].dll), "<host>");
    g_bridge[i].name = label;
    g_bridge[i].nargs = nargs;
    g_bridge[i].fn = fn;
    return BRIDGE_BASE + 4u * (uint32_t)i;
}

const char *bridge_name(uint32_t va)
{
    static RECOMP_TLS char buf[96];
    uint32_t i = (va - BRIDGE_BASE) / 4;
    if (va < BRIDGE_BASE || i >= (uint32_t)g_nbridge) return "?";
    if (g_bridge[i].name) snprintf(buf, sizeof(buf), "%s!%s", g_bridge[i].dll, g_bridge[i].name);
    else snprintf(buf, sizeof(buf), "%s!#%u", g_bridge[i].dll, g_bridge[i].ordinal);
    return buf;
}

static void bridge_missing(void)
{
    uint32_t va = BRIDGE_BASE + 4u * (uint32_t)t_bridge;
    port_fatal("[W32] not implemented: %s (called from 0x%08X, args %08X %08X %08X %08X)\n",
               bridge_name(va), MEM32(g_esp), MEM32(g_esp + 4), MEM32(g_esp + 8),
               MEM32(g_esp + 12), MEM32(g_esp + 16));
}

recomp_func_t recomp_lookup_kernel(uint32_t va)
{
    uint32_t i;
    if (va < BRIDGE_BASE || (va & 3)) return NULL;
    i = (va - BRIDGE_BASE) / 4;
    if (i >= (uint32_t)g_nbridge) return NULL;
    t_bridge = (int)i;
    if (w32_trace) port_log("[CALL] %s from 0x%08X\n", bridge_name(va), MEM32(g_esp));
    return g_bridge[i].fn ? g_bridge[i].fn : bridge_missing;
}

/* ---- host -> guest ---- */

#define RETURN_SENTINEL 0xFFFFFFF0u

uint32_t guest_call(uint32_t va, int nargs, const uint32_t *args)
{
    recomp_func_t fn = recomp_lookup_manual(va);
    uint32_t esp0 = g_esp;
    int i;
    if (!fn) fn = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_kernel(va);     /* a host bridge (our window procedures) */
    if (!fn) port_fatal("[CALL] guest function 0x%08X is not lifted\n", va);
    for (i = nargs - 1; i >= 0; i--) { g_esp -= 4; MEM32(g_esp) = args[i]; }
    g_esp -= 4;
    MEM32(g_esp) = RETURN_SENTINEL;
    fn();
    g_esp = esp0;
    return g_eax;
}
