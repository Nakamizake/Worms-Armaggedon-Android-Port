/*
 * Portable host entry point.
 *
 *   wa_port [--game <dir>] [--data <dir>] [-- game arguments]
 *
 * --game: the folder holding WA.exe and the game data (read only on the
 *         desktop; defaults to the Steam install).
 * --data: where our own files live: settings, logs, and every file the game
 *         writes (defaults to "data" next to the executable).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>     /* Android: main becomes SDL_main, called by SDLActivity */
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "port.h"

/* Lifted code keeps one host C frame per guest frame, and WA recurses deep:
 * the game runs on a 64 MB host stack. The Windows build gets it from the
 * linker (port/CMakeLists.txt); elsewhere the main thread's stack is the
 * platform's (8 MB on Linux, ~1 MB for SDL's Java thread on Android). */
#define GAME_STACK (64u << 20)

char g_host_game_dir[1024] = "C:/Program Files (x86)/Steam/steamapps/common/Worms Armageddon";
char g_host_data_dir[1024];

extern char g_command_line[1024];
extern int w32_trace;
void w32_env_init(void);
void aim_install(void);
int settings_load(void);
void port_flush_settings(void);

static FILE *g_log;
static SDL_Mutex *g_log_lock;

void port_log(const char *fmt, ...)
{
    va_list ap;
    if (g_log_lock) SDL_LockMutex(g_log_lock);
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "WA", fmt, ap);
#else
    vfprintf(stderr, fmt, ap);
#endif
    va_end(ap);
    if (g_log) {
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fflush(g_log);
    }
    if (g_log_lock) SDL_UnlockMutex(g_log_lock);
}

void port_fatal(const char *fmt, ...)
{
    va_list ap;
    char buf[1024];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    port_log("%s", buf);
    port_log("[FATAL] stopping (guest esp %08X, eax %08X ecx %08X edx %08X ebx %08X esi %08X edi %08X)\n",
             g_esp, g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi);
    if (g_log) fclose(g_log);
    exit(3);
}

static void open_log(void)
{
    char path[1200], prev[1200];
    snprintf(path, sizeof(path), "%s/port_log.txt", g_host_data_dir);
    snprintf(prev, sizeof(prev), "%s/port_log.prev.txt", g_host_data_dir);
    remove(prev);
    rename(path, prev);
    g_log = fopen(path, "w");
}

#ifdef __ANDROID__
/* There is no shell to set test switches (WA_MUTE, WA_INPUT, ...) on a phone:
 * <files>/env.txt holds them, one NAME=value per line ('#' starts a comment). */
static void env_file_load(const char *path)
{
    char line[1024];
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq, *end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = 0;
        if (line[0] == '#' || !(eq = strchr(line, '='))) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
    }
    fclose(f);
}

/* A private test APK may carry the game folder (tools/apk.sh with WA_BUNDLE_GAME=1):
 * assets/game.tar, and assets/game.id naming that tar. It is unpacked into the app's
 * internal <dir> once per id (files of a later id are written over the old ones). */
static int read_asset_text(const char *name, char *out, size_t n)
{
    SDL_IOStream *io = SDL_IOFromFile(name, "rb");
    size_t got;
    if (!io) return 0;
    got = SDL_ReadIO(io, out, n - 1);
    SDL_CloseIO(io);
    out[got] = 0;
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r')) out[--got] = 0;
    return got > 0;
}

static uint64_t tar_octal(const char *p, int n)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < n && p[i]; i++)
        if (p[i] >= '0' && p[i] <= '7') v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

static void bundle_unpack(const char *dir)
{
    char id[128], have[128], mark[1200], path[2048], name[1024], hdr[512];
    static char buf[1 << 20];
    SDL_IOStream *tar, *out;
    uint64_t t0 = SDL_GetTicks(), files = 0, bytes = 0;
    if (!read_asset_text("game.id", id, sizeof(id))) return;     /* not a bundled APK */
    snprintf(mark, sizeof(mark), "%s/game.id", dir);
    {
        FILE *f = fopen(mark, "r");
        have[0] = 0;
        if (f) {
            if (!fgets(have, sizeof(have), f)) have[0] = 0;
            fclose(f);
            have[strcspn(have, "\r\n")] = 0;
        }
    }
    if (!strcmp(id, have)) return;
    tar = SDL_IOFromFile("game.tar", "rb");
    if (!tar) {
        port_log("[BOOT] bundled game: no game.tar asset (%s)\n", SDL_GetError());
        return;
    }
    port_log("[BOOT] unpacking the bundled game (%s) into %s\n", id, dir);
    name[0] = 0;
    while (SDL_ReadIO(tar, hdr, 512) == 512) {
        uint64_t size = tar_octal(hdr + 124, 12), left;
        char type = hdr[156];
        const char *rel;
        if (!hdr[0]) break;                                 /* end of archive */
        if (type == 'L') {                                  /* GNU long name: the next entry's */
            size_t n = (size_t)SDL_min(size, (uint64_t)sizeof(name) - 1);
            SDL_ReadIO(tar, name, n);
            name[n] = 0;
            SDL_SeekIO(tar, (Sint64)(((size + 511) & ~(uint64_t)511) - n), SDL_IO_SEEK_CUR);
            continue;
        }
        if (!name[0]) {
            if (!memcmp(hdr + 257, "ustar", 5) && hdr[345])
                snprintf(name, sizeof(name), "%.155s/%.100s", hdr + 345, hdr);
            else
                snprintf(name, sizeof(name), "%.100s", hdr);
        }
        rel = name;
        while (rel[0] == '.' && rel[1] == '/') rel += 2;
        snprintf(path, sizeof(path), "%s/%s", dir, rel);
        name[0] = 0;
        if (strstr(path, "/../")) {                         /* nothing outside dir */
            SDL_SeekIO(tar, (Sint64)((size + 511) & ~(uint64_t)511), SDL_IO_SEEK_CUR);
            continue;
        }
        if (type == '5') {
            SDL_CreateDirectory(path);
            continue;
        }
        if (type != '0' && type != 0) {                     /* links etc.: skipped */
            SDL_SeekIO(tar, (Sint64)((size + 511) & ~(uint64_t)511), SDL_IO_SEEK_CUR);
            continue;
        }
        {
            char *slash = strrchr(path, '/');
            if (slash) { *slash = 0; SDL_CreateDirectory(path); *slash = '/'; }
        }
        out = SDL_IOFromFile(path, "wb");
        if (!out) port_log("[BOOT] cannot write %s: %s\n", path, SDL_GetError());
        for (left = size; left;) {
            size_t n = (size_t)SDL_min(left, (uint64_t)sizeof(buf)), got = SDL_ReadIO(tar, buf, n);
            if (!got) break;
            if (out) SDL_WriteIO(out, buf, got);
            left -= got;
        }
        if (out) SDL_CloseIO(out);
        SDL_SeekIO(tar, (Sint64)(((size + 511) & ~(uint64_t)511) - size), SDL_IO_SEEK_CUR);
        files++;
        bytes += size;
    }
    SDL_CloseIO(tar);
    {
        FILE *f = fopen(mark, "w");
        if (f) { fprintf(f, "%s\n", id); fclose(f); }
    }
    port_log("[BOOT] bundled game unpacked: %llu files, %llu MB in %llu ms\n", (unsigned long long)files,
             (unsigned long long)(bytes >> 20), (unsigned long long)(SDL_GetTicks() - t0));
}
#endif

static int game_main(void)
{
    port_log("[BOOT] Worms Armageddon portable host. Game: %s, data: %s\n", g_host_game_dir,
             g_host_data_dir);
    if (!guest_mem_init()) return 1;
    {
        char exe[1200];
        snprintf(exe, sizeof(exe), "%s/WA.exe", g_host_game_dir);
        if (!pe_load(exe)) return 1;
    }
    w32_env_init();
    aim_install();                                          /* touch aiming (w32/aim.c) */
    if (!settings_load()) return 1;
    thread_init_guest_main();
    port_log("[BOOT] entering guest at 0x%08X\n", WA_ENTRY);
    guest_call(WA_ENTRY, 0, NULL);
    port_log("[BOOT] guest entry returned (eax %08X)\n", g_eax);
    port_flush_settings();
    return (int)g_eax;
}

#ifndef _WIN32
static int SDLCALL game_thread(void *unused)
{
    (void)unused;
    return game_main();
}
#endif

int main(int argc, char **argv)
{
    int i;
#ifdef __ANDROID__
    /* Android/data/<package>/files: data/ holds our own files (as --data), game/
     * may hold the copied game folder (WA.exe and its data). The app's internal
     * files/game is tried first: tools/android_run.sh copies the game there,
     * past the shared-storage layer (an emulator rebooted copying into it). */
    const char *files = SDL_GetAndroidExternalStoragePath();
    const char *internal = SDL_GetAndroidInternalStoragePath();
    char env[1200], probe[1200];
    if (!files) {
        __android_log_print(ANDROID_LOG_ERROR, "WA", "no external storage: %s", SDL_GetError());
        return 1;
    }
    snprintf(g_host_game_dir, sizeof(g_host_game_dir), "%s/game", files);
    snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%s/data", files);
    SDL_CreateDirectory(g_host_data_dir);
    {
        /* A folder left by an earlier install can belong to its old uid: then keep the
         * data (registry, ini, logs) in internal storage instead. */
        FILE *t;
        snprintf(probe, sizeof(probe), "%s/.write_test", g_host_data_dir);
        t = fopen(probe, "w");
        if (t) {
            fclose(t);
            remove(probe);
        } else if (internal) {
            snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%s/data", internal);
            SDL_CreateDirectory(g_host_data_dir);
        }
    }
    g_log_lock = SDL_CreateMutex();
    open_log();                                             /* the unpacking below logs too */
    if (internal) {
        snprintf(probe, sizeof(probe), "%s/game", internal);
        bundle_unpack(probe);
        snprintf(probe, sizeof(probe), "%s/game/WA.exe", internal);
        if (SDL_GetPathInfo(probe, NULL)) snprintf(g_host_game_dir, sizeof(g_host_game_dir), "%s/game", internal);
    }
    snprintf(env, sizeof(env), "%s/env.txt", files);
    env_file_load(env);
#else
    const char *base = SDL_GetBasePath();
    snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%sdata", base ? base : "./");
#endif
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) {
            snprintf(g_host_game_dir, sizeof(g_host_game_dir), "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--data") && i + 1 < argc) {
            snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--")) {
            for (i++; i < argc; i++) {
                size_t n = strlen(g_command_line);
                /* Quoted as the Windows command line would carry it: WA splits on spaces. */
                snprintf(g_command_line + n, sizeof(g_command_line) - n, strchr(argv[i], ' ') ? " \"%s\"" : " %s",
                         argv[i]);
            }
        }
    }
    if (!g_log) {                                           /* Android opened it already */
        SDL_CreateDirectory(g_host_data_dir);
        g_log_lock = SDL_CreateMutex();
        open_log();
    }
    w32_trace = getenv("WA_TRACE_CALLS") && atoi(getenv("WA_TRACE_CALLS"));
#ifdef _WIN32
    return game_main();
#else
    {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_Thread *t;
        int rc = 1;
        SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, (void *)game_thread);
        SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "wa_game");
        SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, GAME_STACK);
        t = SDL_CreateThreadWithProperties(props);
        SDL_DestroyProperties(props);
        if (!t) {
            port_log("[BOOT] cannot create the game thread: %s\n", SDL_GetError());
            return 1;
        }
        SDL_WaitThread(t, &rc);
        return rc;
    }
#endif
}
