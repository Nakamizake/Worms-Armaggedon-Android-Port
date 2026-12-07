/*
 * The DLLs the game sees. A module listed here exists (LoadLibrary works); its
 * exports are whatever its tables list. Tables start empty and grow as running
 * the game shows what it calls (an unlisted import stops with its name).
 */
#include "w32.h"

extern const W32Export w32_kernel32_exports_core[];
extern const W32Export w32_kernel32_exports_file[];
extern const W32Export w32_kernel32_exports_sync[];
extern const W32Export w32_advapi32_exports[];
extern const W32Export w32_user32_exports[], w32_user32_exports_window[], w32_user32_exports_message[],
    w32_user32_exports_dialog[], w32_user32_exports_gdi[];
extern const W32Export w32_gdi32_exports[], w32_gdi32_exports_gl[], w32_opengl32_exports[];
extern const W32Export w32_shlwapi_exports[], w32_shell32_exports[], w32_ole32_exports[],
    w32_oleaut32_exports[], w32_comctl32_exports[], w32_wtsapi32_exports[], w32_version_exports[],
    w32_comdlg32_exports[], w32_steam_api_exports[], w32_wsock32_exports[], w32_ws2_32_exports[], w32_dsound_exports[],
    w32_winmm_exports[], w32_ltfil10n_exports[], w32_ltkrn10n_exports[], w32_wininet_exports[];

static const W32Export none[] = { XEND };

static const W32Module m_kernel32 = { "kernel32.dll", { w32_kernel32_exports_core, w32_kernel32_exports_file,
                                      w32_kernel32_exports_sync } };
static const W32Module m_advapi32 = { "advapi32.dll", { w32_advapi32_exports } };
static const W32Module m_user32 = { "user32.dll", { w32_user32_exports, w32_user32_exports_window,
                                    w32_user32_exports_message, w32_user32_exports_dialog,
                                    w32_user32_exports_gdi } };
static const W32Module m_gdi32 = { "gdi32.dll", { w32_gdi32_exports, w32_gdi32_exports_gl } };
static const W32Module m_ntdll = { "ntdll.dll", { none } };
static const W32Module m_winmm = { "winmm.dll", { w32_winmm_exports } };
static const W32Module m_dsound = { "dsound.dll", { w32_dsound_exports } };
static const W32Module m_wsock32 = { "wsock32.dll", { w32_wsock32_exports } };
static const W32Module m_ws2_32 = { "ws2_32.dll", { w32_ws2_32_exports } };
static const W32Module m_opengl32 = { "opengl32.dll", { w32_opengl32_exports } };
static const W32Module m_shell32 = { "shell32.dll", { w32_shell32_exports } };
static const W32Module m_shlwapi = { "shlwapi.dll", { w32_shlwapi_exports } };
static const W32Module m_ole32 = { "ole32.dll", { w32_ole32_exports } };
static const W32Module m_oleaut32 = { "oleaut32.dll", { w32_oleaut32_exports } };
static const W32Module m_comctl32 = { "comctl32.dll", { w32_comctl32_exports } };
static const W32Module m_comdlg32 = { "comdlg32.dll", { w32_comdlg32_exports } };
static const W32Module m_version = { "version.dll", { w32_version_exports } };
static const W32Module m_wininet = { "wininet.dll", { w32_wininet_exports } };
static const W32Module m_steam_api = { "steam_api.dll", { w32_steam_api_exports } };
static const W32Module m_ltfil10n = { "ltfil10n.dll", { w32_ltfil10n_exports } };
static const W32Module m_ltkrn10n = { "ltkrn10n.dll", { w32_ltkrn10n_exports } };
static const W32Module m_wtsapi32 = { "wtsapi32.dll", { w32_wtsapi32_exports } };

const W32Module *const w32_modules[] = {
    &m_kernel32, &m_advapi32, &m_user32, &m_gdi32, &m_ntdll, &m_winmm, &m_dsound,
    &m_wsock32, &m_ws2_32, &m_opengl32, &m_shell32, &m_shlwapi, &m_ole32, &m_oleaut32,
    &m_comctl32, &m_comdlg32, &m_version, &m_wininet, &m_wtsapi32, &m_steam_api, &m_ltfil10n, &m_ltkrn10n,
    NULL
};
