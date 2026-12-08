/*
 * Small shell-side DLLs: SHLWAPI (paths, colours), SHELL32, OLE32/OLEAUT32
 * (initialisation only), COMCTL32, WTSAPI32, VERSION, COMDLG32.
 */
#include <stdio.h>

#include <SDL3/SDL.h>

#include "w32.h"
#include "files.h"

#define E_NOINTERFACE         0x80004002u
#define REGDB_E_CLASSNOTREG   0x80040154u

/* ---- SHLWAPI: paths ---- */

W32(PathFindExtensionA)
{
    uint32_t p = ARG(0), dot = 0;
    if (!p) RET(1, 0);
    for (; MEM8(p); p++) {
        if (MEM8(p) == '\\' || MEM8(p) == ' ') dot = 0;
        else if (MEM8(p) == '.') dot = p;
    }
    RET(1, dot ? dot : p);
}

W32(PathFindFileNameA)
{
    uint32_t p = ARG(0), last = ARG(0);
    if (!p) RET(1, 0);
    for (; MEM8(p); p++) {
        uint8_t c = MEM8(p), n = MEM8(p + 1);
        if ((c == '\\' || c == '/' || c == ':') && n && n != '\\' && n != '/') last = p + 1;
    }
    RET(1, last);
}

W32(PathIsUNCA)
{
    const char *s = ARG(0) ? ARGS(0) : "";
    RET(1, s[0] == '\\' && s[1] == '\\' && s[2] != '?');
}

W32(PathStripToRootA)
{
    char *s = (char *)ARGP(0);
    if (!ARG(0) || !*s) RET(1, 0);
    if (s[0] && s[1] == ':') { s[2] = s[2] == '\\' ? '\\' : 0; if (s[2]) s[3] = 0; RET(1, 1); }
    if (s[0] == '\\' && s[1] == '\\') {
        /* \\server\share */
        char *a = strchr(s + 2, '\\'), *b = a ? strchr(a + 1, '\\') : NULL;
        if (b) *b = 0;
        RET(1, 1);
    }
    if (s[0] == '\\') { s[1] = 0; RET(1, 1); }
    *s = 0;
    RET(1, 0);
}

W32(PathMatchSpecA)
{
    char spec[1024], *part, *save = NULL;
    const char *name;
    if (!ARG(0) || !ARG(1)) RET(2, 0);
    name = ARGS(0);
    snprintf(spec, sizeof(spec), "%s", ARGS(1));
    for (part = SDL_strtok_r(spec, ";", &save); part; part = SDL_strtok_r(NULL, ";", &save)) {
        size_t L;
        while (*part == ' ') part++;
        L = strlen(part);
        while (L && part[L - 1] == ' ') part[--L] = 0;
        if (*part && path_wild_match(part, name)) RET(2, 1);
    }
    RET(2, 0);
}

W32(PathFileExistsA)
{
    char gabs[GPATH_MAX], host[GPATH_MAX * 2];
    if (!ARG(0) || !path_guest_abs(ARGS(0), gabs, sizeof(gabs))) RET(1, 0);
    RET(1, path_lookup(gabs, host, sizeof(host)) != PATH_NONE);
}

/* ---- SHLWAPI: colours, hue/luminance/saturation in 0..240 ---- */

static int hls_part(int m1, int m2, int hue)
{
    if (hue > 240) hue -= 240;
    if (hue < 0) hue += 240;
    if (hue < 40) return m1 + ((m2 - m1) * hue + 20) / 40;
    if (hue < 120) return m2;
    if (hue < 160) return m1 + ((m2 - m1) * (160 - hue) + 20) / 40;
    return m1;
}

W32(ColorHLSToRGB)
{
    int h = (int)(uint16_t)ARG(0), l = (int)(uint16_t)ARG(1), s = (int)(uint16_t)ARG(2);
    int r, g, b;
    if (!s) {
        r = g = b = l * 255 / 240;
    } else {
        int m2 = l <= 120 ? (l * (240 + s) + 120) / 240 : l + s - (l * s + 120) / 240;
        int m1 = 2 * l - m2;
        r = (hls_part(m1, m2, h + 80) * 255 + 120) / 240;
        g = (hls_part(m1, m2, h) * 255 + 120) / 240;
        b = (hls_part(m1, m2, h - 80) * 255 + 120) / 240;
    }
    RET(3, (uint32_t)(r & 255) | ((uint32_t)(g & 255) << 8) | ((uint32_t)(b & 255) << 16));
}

W32(ColorRGBToHLS)
{
    uint32_t c = ARG(0);
    int r = (int)(c & 255), g = (int)((c >> 8) & 255), b = (int)((c >> 16) & 255);
    int mx = SDL_max(r, SDL_max(g, b)), mn = SDL_min(r, SDL_min(g, b));
    int l = ((mx + mn) * 240 + 255) / 510, h = 160, s = 0;
    if (mx != mn) {
        int d = mx - mn, rn, gn, bn;
        s = l <= 120 ? (d * 240 + (mx + mn) / 2) / (mx + mn)
                     : (d * 240 + (510 - mx - mn) / 2) / (510 - mx - mn);
        rn = ((mx - r) * 40 + d / 2) / d;
        gn = ((mx - g) * 40 + d / 2) / d;
        bn = ((mx - b) * 40 + d / 2) / d;
        if (r == mx) h = bn - gn;
        else if (g == mx) h = 80 + rn - bn;
        else h = 160 + gn - rn;
        if (h < 0) h += 240;
        if (h > 240) h -= 240;
    }
    if (ARG(1)) MEM16(ARG(1)) = (uint16_t)h;
    if (ARG(2)) MEM16(ARG(2)) = (uint16_t)l;
    if (ARG(3)) MEM16(ARG(3)) = (uint16_t)s;
    RET(4, 0);
}

const W32Export w32_shlwapi_exports[] = {
    X(PathFindExtensionA, 1), X(PathFindFileNameA, 1), X(PathIsUNCA, 1), X(PathStripToRootA, 1),
    X(PathMatchSpecA, 2), X(PathFileExistsA, 1), X(ColorHLSToRGB, 3), X(ColorRGBToHLS, 4),
    XEND
};

/* ---- SHELL32 ---- */

W32(ShellExecuteA)
{
    port_log("[SHELL] ShellExecute %s \"%s\" ignored\n", ARG(1) ? ARGS(1) : "open", ARG(2) ? ARGS(2) : "");
    RET(6, 2);   /* SE_ERR_FILENOTFOUND */
}

const W32Export w32_shell32_exports[] = {
    X(ShellExecuteA, 6),
    XEND
};

/* ---- OLE32 / OLEAUT32: initialisation only; no COM objects ---- */

W32(CoInitialize) { RET(1, 0); }
W32(CoUninitialize) { RET(0, 0); }
W32(OleInitialize) { RET(1, 0); }
W32(OleUninitialize) { RET(0, 0); }
W32(CoRegisterMessageFilter) { if (ARG(1)) MEM32(ARG(1)) = 0; RET(2, 0); }
W32(CoFreeUnusedLibraries) { RET(0, 0); }
W32(CoRevokeClassObject) { RET(1, 0); }
W32(OleFlushClipboard) { RET(0, 0); }
W32(OleIsCurrentClipboard) { RET(1, 1); }   /* S_FALSE */
W32(CoCreateInstance)
{
    port_log("[OLE] CoCreateInstance refused (no COM here)\n");
    if (ARG(4)) MEM32(ARG(4)) = 0;
    RET(5, REGDB_E_CLASSNOTREG);
}

const W32Export w32_ole32_exports[] = {
    X(CoInitialize, 1), X(CoUninitialize, 0), X(OleInitialize, 1), X(OleUninitialize, 0),
    X(CoRegisterMessageFilter, 2), X(CoFreeUnusedLibraries, 0), X(CoRevokeClassObject, 1),
    X(OleFlushClipboard, 0), X(OleIsCurrentClipboard, 1), X(CoCreateInstance, 5),
    XEND
};

/* OLEAUT32 by ordinal: 8 VariantInit, 9 VariantClear, 12 VariantChangeType. */
W32(VariantInit) { memset(ARGP(0), 0, 16); RET(1, 0); }
W32(VariantClear) { MEM16(ARG(0)) = 0; RET(1, 0); }
W32(VariantChangeType) { RET(4, 0x80020005u); }   /* DISP_E_TYPEMISMATCH */

const W32Export w32_oleaut32_exports[] = {
    XO(VariantInit, 8, 1), XO(VariantClear, 9, 1), XO(VariantChangeType, 12, 4),
    XEND
};

/* ---- COMCTL32, WTSAPI32 ---- */

W32(InitCommonControlsEx) { RET(1, 1); }
W32(InitCommonControls) { RET(0, 0); }

const W32Export w32_comctl32_exports[] = {
    X(InitCommonControlsEx, 1), XO(InitCommonControls, 17, 0),
    XEND
};

W32(WTSRegisterSessionNotification) { RET(2, 1); }
W32(WTSUnRegisterSessionNotification) { RET(1, 1); }

const W32Export w32_wtsapi32_exports[] = {
    X(WTSRegisterSessionNotification, 2), X(WTSUnRegisterSessionNotification, 1),
    XEND
};

/* ---- VERSION: no version resources for anything ---- */

W32(GetFileVersionInfoSizeA) { if (ARG(1)) MEM32(ARG(1)) = 0; set_last_error(1813); RET(2, 0); }
W32(GetFileVersionInfoA) { set_last_error(1813); RET(4, 0); }
W32(VerQueryValueA) { RET(4, 0); }

const W32Export w32_version_exports[] = {
    X(GetFileVersionInfoSizeA, 2), X(GetFileVersionInfoA, 4), X(VerQueryValueA, 4),
    XEND
};

/* ---- COMDLG32 ---- */

W32(GetFileTitleA)
{
    const char *p = ARGS(0), *s = strrchr(p, '\\');
    char t[GPATH_MAX];
    size_t L;
    snprintf(t, sizeof(t), "%s", s ? s + 1 : p);
    L = strlen(t);
    if (L + 1 > (uint16_t)ARG(2)) RET(3, (uint32_t)L + 1);
    memcpy(ARGP(1), t, L + 1);
    RET(3, 0);
}

const W32Export w32_comdlg32_exports[] = {
    X(GetFileTitleA, 3),
    XEND
};

/* ---- steam_api: there is no Steam client here (Android). The Steam build of
 * WA quits when SteamAPI_Init fails, so Init succeeds and the interfaces are
 * guest objects whose vtables point at host bridges. A slot not implemented
 * stops with its interface name and index. All exports are cdecl; interface
 * methods are thiscall (this in ecx, callee pops). ---- */

#define STEAM_SLOTS 48

static uint32_t steam_iface(const char *name, const w32_handler *impl, const uint8_t *nargs)
{
    uint32_t obj = guest_static_alloc(8 + 4 * STEAM_SLOTS), vt = obj + 8, i;
    MEM32(obj) = vt;
    for (i = 0; i < STEAM_SLOTS; i++) {
        char label[64];
        snprintf(label, sizeof(label), "steam %s slot %u", name, i);
        MEM32(vt + 4 * i) = bridge_for_host(impl ? impl[i] : NULL, SDL_strdup(label), nargs ? nargs[i] : 0);
    }
    return obj;
}

/* ISteamApps: 6 = BIsSubscribedApp(appid). The copy is the user's own Steam
 * purchase; on this host there is no client to ask. */
W32(steam_apps_subscribed_app) { RET(1, 1); }
/* ISteamUtils: 10 = SetOverlayNotificationPosition(pos); nothing to place. */
W32(steam_utils_overlay_pos) { RET(1, 0); }
/* ISteamFriends: 0 = GetPersonaName(), the Steam name. WA asks for it when the network menu
 * opens with no player name saved yet (a fresh install), and copes with NULL: it falls back
 * as the non-Steam build does (0x4A8B64). */
W32(steam_friends_persona_name) { RET(0, 0); }

static uint32_t g_steam_apps, g_steam_utils, g_steam_friends;

static void steam_objects(void)
{
    static w32_handler apps[STEAM_SLOTS], utils[STEAM_SLOTS], friends[STEAM_SLOTS];
    static uint8_t apps_n[STEAM_SLOTS], utils_n[STEAM_SLOTS], friends_n[STEAM_SLOTS];
    if (g_steam_apps) return;
    apps[6] = w_steam_apps_subscribed_app; apps_n[6] = 1;
    utils[10] = w_steam_utils_overlay_pos; utils_n[10] = 1;
    friends[0] = w_steam_friends_persona_name;
    g_steam_apps = steam_iface("ISteamApps", apps, apps_n);
    g_steam_utils = steam_iface("ISteamUtils", utils, utils_n);
    g_steam_friends = steam_iface("ISteamFriends", friends, friends_n);
}

W32(SteamAPI_RestartAppIfNecessary) { RET_C(0); }
W32(SteamAPI_Init)
{
    port_log("[STEAM] SteamAPI_Init: no Steam client; local interfaces\n");
    steam_objects();
    RET_C(1);
}
W32(SteamApps) { steam_objects(); RET_C(g_steam_apps); }
W32(SteamFriends) { steam_objects(); RET_C(g_steam_friends); }
W32(SteamUtils) { steam_objects(); RET_C(g_steam_utils); }

const W32Export w32_steam_api_exports[] = {
    X(SteamAPI_RestartAppIfNecessary, 0xFF), X(SteamAPI_Init, 0xFF), X(SteamApps, 0xFF),
    X(SteamFriends, 0xFF), X(SteamUtils, 0xFF),
    XEND
};
