/*
 * Maps WA.exe into guest memory at its base and binds its imports to our
 * Win32 implementation (bridge.c). Delay-loaded imports need nothing here:
 * WA's own __delayLoadHelper2 (lifted) asks LoadLibraryA / GetProcAddress,
 * which are ours too. Also serves FindResource from the mapped .rsrc.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port.h"

void guest_vm_mark(uint32_t addr, uint32_t size);

static uint32_t g_image_size, g_rsrc_rva;

#define U16(p) (*(const uint16_t *)(p))
#define U32(p) (*(const uint32_t *)(p))

uint32_t pe_image_size(void) { return g_image_size; }

static void lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

int pe_load(const char *host_path)
{
    FILE *f = fopen(host_path, "rb");
    uint8_t *file;
    long len;
    uint32_t e, nsec, opt, i, imp_rva, nbound = 0, nmissing = 0;
    uint8_t *img;

    if (!f) { port_log("[PE] cannot open %s\n", host_path); return 0; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    file = (uint8_t *)malloc((size_t)len);
    if (!file || fread(file, 1, (size_t)len, f) != (size_t)len) { fclose(f); return 0; }
    fclose(f);

    e = U32(file + 0x3C);
    if (U32(file + e) != 0x4550 || U16(file + e + 4) != 0x14C) {
        port_log("[PE] %s is not a 32-bit x86 PE\n", host_path);
        return 0;
    }
    nsec = U16(file + e + 6);
    opt = U16(file + e + 20);
    if (U32(file + e + 24 + 28) != WA_IMAGE_BASE) {
        port_log("[PE] unexpected image base 0x%08X\n", U32(file + e + 24 + 28));
        return 0;
    }
    g_image_size = U32(file + e + 24 + 56);
    guest_vm_mark(WA_IMAGE_BASE, g_image_size);
    if (!guest_vm_alloc(WA_IMAGE_BASE, g_image_size, GMEM_COMMIT)) {
        port_log("[PE] cannot commit the image range\n");
        return 0;
    }
    img = (uint8_t *)G2H(WA_IMAGE_BASE);
    memcpy(img, file, U32(file + e + 24 + 60));                     /* SizeOfHeaders */
    for (i = 0; i < nsec; i++) {
        const uint8_t *s = file + e + 24 + opt + i * 40;
        uint32_t va = U32(s + 12), raw_size = U32(s + 16), raw = U32(s + 20);
        if (raw_size) memcpy(img + va, file + raw, raw_size);
    }
    free(file);

    /* Imports: fill each IAT slot with a bridge address. */
    imp_rva = U32(img + e + 24 + 96 + 8);
    for (; U32(img + imp_rva + 12); imp_rva += 20) {
        const uint8_t *d = img + imp_rva;
        char dll[64];
        uint32_t oft = U32(d), ft = U32(d + 16), k;
        snprintf(dll, sizeof(dll), "%s", (const char *)(img + U32(d + 12)));
        lower(dll);
        if (!oft) oft = ft;
        for (k = 0;; k++) {
            uint32_t t = U32(img + oft + k * 4), b;
            if (!t) break;
            if (t & 0x80000000u) b = bridge_for(dll, NULL, (uint16_t)t);
            else b = bridge_for(dll, (const char *)(img + t + 2), 0);
            MEM32(WA_IMAGE_BASE + ft + k * 4) = b;
            nbound++;
            if (!bridge_module_known(dll)) nmissing++;
        }
    }
    g_rsrc_rva = U32(img + e + 24 + 96 + 2 * 8);
    port_log("[PE] WA.exe mapped (0x%X bytes), %u imports bound (%u from DLLs we do not model)\n",
             g_image_size, nbound, nmissing);
    return 1;
}

/* ---- resources ---- */

static int name_matches(uint32_t entry_name, uint32_t want)
{
    const uint8_t *rs = (const uint8_t *)G2H(WA_IMAGE_BASE + g_rsrc_rva);
    if (want <= 0xFFFF) return !(entry_name & 0x80000000u) && (entry_name & 0xFFFF) == want;
    if (!(entry_name & 0x80000000u)) return 0;
    {
        const uint8_t *p = rs + (entry_name & 0x7FFFFFFFu);
        const char *w = GSTR(want);
        uint16_t n = U16(p), i;
        if (*w == '#') return 0;
        for (i = 0; i < n; i++, w++) {
            if (!*w) return 0;
            if (toupper(U16(p + 2 + i * 2) & 0xFF) != toupper((unsigned char)*w)) return 0;
        }
        return *w == 0;
    }
}

/* "#123" names are integer ids. */
static uint32_t normalize_id(uint32_t id)
{
    if (id > 0xFFFF && GSTR(id)[0] == '#') return (uint32_t)atoi(GSTR(id) + 1);
    return id;
}

static uint32_t dir_find(uint32_t dir_off, uint32_t want, int any)
{
    const uint8_t *rs = (const uint8_t *)G2H(WA_IMAGE_BASE + g_rsrc_rva);
    const uint8_t *d = rs + dir_off;
    uint32_t n = U16(d + 12) + U16(d + 14), i;
    for (i = 0; i < n; i++) {
        uint32_t nm = U32(d + 16 + i * 8), off = U32(d + 20 + i * 8);
        if (any || name_matches(nm, want)) return off;
    }
    return 0xFFFFFFFFu;
}

uint32_t pe_find_resource(uint32_t type, uint32_t name, uint32_t lang, uint32_t *size)
{
    uint32_t off;
    const uint8_t *rs;
    if (!g_rsrc_rva) return 0;
    rs = (const uint8_t *)G2H(WA_IMAGE_BASE + g_rsrc_rva);
    off = dir_find(0, normalize_id(type), 0);
    if (off == 0xFFFFFFFFu || !(off & 0x80000000u)) return 0;
    off = dir_find(off & 0x7FFFFFFFu, normalize_id(name), 0);
    if (off == 0xFFFFFFFFu || !(off & 0x80000000u)) return 0;
    {
        uint32_t dir = off & 0x7FFFFFFFu;
        off = lang ? dir_find(dir, lang, 0) : 0xFFFFFFFFu;
        if (off == 0xFFFFFFFFu) off = dir_find(dir, 0, 1);
    }
    if (off == 0xFFFFFFFFu || (off & 0x80000000u)) return 0;
    if (size) *size = U32(rs + off + 4);
    return WA_IMAGE_BASE + U32(rs + off);
}
