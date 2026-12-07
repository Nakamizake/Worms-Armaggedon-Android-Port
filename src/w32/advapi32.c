/* ADVAPI32: the registry (on settings.c's store), random numbers, user name. */
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "w32.h"
#include "settings.h"

#define REG_PATH_MAX 1024

/* Full path of an open key (predefined roots or our handles). */
static int key_path(uint32_t hkey, char *out)
{
    const char *root = reg_root_path(hkey);
    const char *p = root ? root : (const char *)handle_get(hkey, H_REGKEY);
    if (!p) return 0;
    snprintf(out, REG_PATH_MAX, "%s", p);
    return 1;
}

static uint32_t new_key_handle(const char *path)
{
    return handle_new(H_REGKEY, SDL_strdup(path));
}

static uint32_t open_key(uint32_t hkey, uint32_t sub_va, uint32_t out_va, int create, uint32_t disp_va)
{
    char base[REG_PATH_MAX], path[REG_PATH_MAX];
    int existed;
    if (!out_va) return ERROR_INVALID_PARAMETER;
    if (!key_path(hkey, base)) return ERROR_INVALID_HANDLE;
    reg_join(base, sub_va ? GSTR(sub_va) : NULL, path, sizeof(path));
    existed = reg_key_exists(path);
    if (!existed && !create) {
        if (w32_trace) port_log("[REG] open %s: not found\n", path);
        return ERROR_FILE_NOT_FOUND;
    }
    if (!existed) reg_key_create(path);
    if (disp_va) MEM32(disp_va) = existed ? 2u : 1u;   /* OPENED_EXISTING / CREATED_NEW */
    MEM32(out_va) = new_key_handle(path);
    if (w32_trace) port_log("[REG] %s %s -> %08X\n", create ? "create" : "open", path, MEM32(out_va));
    return ERROR_SUCCESS;
}

W32(RegOpenKeyA) { RET(3, open_key(ARG(0), ARG(1), ARG(2), 0, 0)); }
W32(RegOpenKeyExA) { RET(5, open_key(ARG(0), ARG(1), ARG(4), 0, 0)); }
W32(RegCreateKeyA) { RET(3, open_key(ARG(0), ARG(1), ARG(2), 1, 0)); }
W32(RegCreateKeyExA) { RET(9, open_key(ARG(0), ARG(1), ARG(7), 1, ARG(8))); }

W32(RegCloseKey)
{
    char *p;
    if (reg_root_path(ARG(0))) RET(1, ERROR_SUCCESS);
    p = (char *)handle_get(ARG(0), H_REGKEY);
    if (!p) RET(1, ERROR_INVALID_HANDLE);
    SDL_free(p);
    handle_free(ARG(0));
    RET(1, ERROR_SUCCESS);
}

W32(RegQueryValueExA)
{
    char path[REG_PATH_MAX];
    uint32_t type = 0, size = ARG(5) ? MEM32(ARG(5)) : 0, r;
    if (!key_path(ARG(0), path)) RET(6, ERROR_INVALID_HANDLE);
    if (ARG(4) && !ARG(5)) RET(6, ERROR_INVALID_PARAMETER);
    r = (uint32_t)reg_value_get(path, ARG(1) ? ARGS(1) : "", &type, ARG(4) ? ARGP(4) : NULL,
                                ARG(5) ? &size : NULL);
    if (w32_trace) port_log("[REG] query %s\\%s -> %u\n", path, ARG(1) ? ARGS(1) : "@", r);
    if (r == ERROR_FILE_NOT_FOUND) RET(6, r);
    if (ARG(3)) MEM32(ARG(3)) = type;
    if (ARG(5)) MEM32(ARG(5)) = size;
    RET(6, r);
}

W32(RegSetValueExA)
{
    char path[REG_PATH_MAX];
    if (!key_path(ARG(0), path)) RET(6, ERROR_INVALID_HANDLE);
    reg_value_set(path, ARG(1) ? ARGS(1) : "", ARG(3), ARG(4) ? ARGP(4) : "", ARG(4) ? ARG(5) : 0);
    if (w32_trace) port_log("[REG] set %s\\%s (%u bytes)\n", path, ARG(1) ? ARGS(1) : "@", ARG(5));
    RET(6, ERROR_SUCCESS);
}

/* RegQueryValue / RegSetValue: the default value of a subkey, REG_SZ. */
W32(RegQueryValueA)
{
    char base[REG_PATH_MAX], path[REG_PATH_MAX];
    uint32_t size = ARG(3) ? MEM32(ARG(3)) : 0, r;
    if (!key_path(ARG(0), base)) RET(4, ERROR_INVALID_HANDLE);
    reg_join(base, ARG(1) ? ARGS(1) : NULL, path, sizeof(path));
    if (!reg_key_exists(path)) RET(4, ERROR_FILE_NOT_FOUND);
    r = (uint32_t)reg_value_get(path, "", NULL, ARG(2) ? ARGP(2) : NULL, ARG(3) ? &size : NULL);
    if (r == ERROR_FILE_NOT_FOUND) {            /* an unset default reads as "" */
        if (ARG(2) && size) MEM8(ARG(2)) = 0;
        size = 1;
        r = 0;
    }
    if (ARG(3)) MEM32(ARG(3)) = size;
    RET(4, r);
}

W32(RegSetValueA)
{
    char base[REG_PATH_MAX], path[REG_PATH_MAX];
    if (!key_path(ARG(0), base)) RET(5, ERROR_INVALID_HANDLE);
    reg_join(base, ARG(1) ? ARGS(1) : NULL, path, sizeof(path));
    reg_value_set(path, "", 1, ARGS(3), (uint32_t)strlen(ARGS(3)) + 1);
    RET(5, ERROR_SUCCESS);
}

W32(RegDeleteValueA)
{
    char path[REG_PATH_MAX];
    if (!key_path(ARG(0), path)) RET(2, ERROR_INVALID_HANDLE);
    RET(2, (uint32_t)reg_value_delete(path, ARG(1) ? ARGS(1) : ""));
}

W32(RegDeleteKeyA)
{
    char base[REG_PATH_MAX], path[REG_PATH_MAX];
    if (!key_path(ARG(0), base)) RET(2, ERROR_INVALID_HANDLE);
    reg_join(base, ARG(1) ? ARGS(1) : NULL, path, sizeof(path));
    RET(2, (uint32_t)reg_key_delete(path));
}

W32(RegEnumKeyA)
{
    char path[REG_PATH_MAX], name[512];
    uint32_t r;
    if (!key_path(ARG(0), path)) RET(4, ERROR_INVALID_HANDLE);
    r = (uint32_t)reg_enum_subkey(path, ARG(1), name, sizeof(name));
    if (r) RET(4, r);
    if (strlen(name) + 1 > ARG(3)) RET(4, ERROR_MORE_DATA);
    memcpy(ARGP(2), name, strlen(name) + 1);
    RET(4, ERROR_SUCCESS);
}

W32(RegEnumKeyExA)
{
    char path[REG_PATH_MAX], name[512];
    uint32_t r, len;
    if (!key_path(ARG(0), path)) RET(8, ERROR_INVALID_HANDLE);
    r = (uint32_t)reg_enum_subkey(path, ARG(1), name, sizeof(name));
    if (r) RET(8, r);
    len = (uint32_t)strlen(name);
    if (len + 1 > MEM32(ARG(3))) RET(8, ERROR_MORE_DATA);
    memcpy(ARGP(2), name, len + 1);
    MEM32(ARG(3)) = len;
    if (ARG(5) && ARG(6) && MEM32(ARG(6))) { MEM8(ARG(5)) = 0; MEM32(ARG(6)) = 0; }
    if (ARG(7)) { MEM32(ARG(7)) = 0; MEM32(ARG(7) + 4) = 0; }
    RET(8, ERROR_SUCCESS);
}

/* ---- crypto: only random bytes ---- */

W32(CryptAcquireContextA)
{
    if (ARG(0)) MEM32(ARG(0)) = 0xC0DE0001u;
    RET(5, 1);
}

W32(CryptGenRandom)
{
    uint32_t i, n = ARG(1);
    uint8_t *p = (uint8_t *)ARGP(2);
    for (i = 0; i < n; i++) p[i] = (uint8_t)SDL_rand_bits();
    RET(3, 1);
}

W32(CryptReleaseContext) { RET(2, 1); }

W32(GetUserNameA)
{
    static const char name[] = "Player";
    if (!ARG(1)) RET(2, 0);
    if (MEM32(ARG(1)) < sizeof(name)) {
        MEM32(ARG(1)) = sizeof(name);
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        RET(2, 0);
    }
    memcpy(ARGP(0), name, sizeof(name));
    MEM32(ARG(1)) = sizeof(name);
    RET(2, 1);
}

const W32Export w32_advapi32_exports[] = {
    X(RegOpenKeyA, 3), X(RegOpenKeyExA, 5), X(RegCreateKeyA, 3), X(RegCreateKeyExA, 9),
    X(RegCloseKey, 1), X(RegQueryValueExA, 6), X(RegSetValueExA, 6), X(RegQueryValueA, 4),
    X(RegSetValueA, 5), X(RegDeleteValueA, 2), X(RegDeleteKeyA, 2), X(RegEnumKeyA, 4),
    X(RegEnumKeyExA, 8), X(CryptAcquireContextA, 5), X(CryptGenRandom, 3),
    X(CryptReleaseContext, 2), X(GetUserNameA, 2),
    XEND
};
