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

#include "port.h"

char g_host_game_dir[1024] = "C:/Program Files (x86)/Steam/steamapps/common/Worms Armageddon";
char g_host_data_dir[1024];

extern char g_command_line[1024];
extern int w32_trace;
void w32_env_init(void);
int settings_load(void);
void port_flush_settings(void);

static FILE *g_log;
static SDL_Mutex *g_log_lock;

void port_log(const char *fmt, ...)
{
    va_list ap;
    if (g_log_lock) SDL_LockMutex(g_log_lock);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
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

int main(int argc, char **argv)
{
    int i;
    const char *base = SDL_GetBasePath();
    snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%sdata", base ? base : "./");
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
    SDL_CreateDirectory(g_host_data_dir);
    g_log_lock = SDL_CreateMutex();
    open_log();
    w32_trace = getenv("WA_TRACE_CALLS") && atoi(getenv("WA_TRACE_CALLS"));
    port_log("[BOOT] Worms Armageddon portable host. Game: %s, data: %s\n", g_host_game_dir,
             g_host_data_dir);

    if (!guest_mem_init()) return 1;
    {
        char exe[1200];
        snprintf(exe, sizeof(exe), "%s/WA.exe", g_host_game_dir);
        if (!pe_load(exe)) return 1;
    }
    w32_env_init();
    if (!settings_load()) return 1;
    thread_init_guest_main();
    port_log("[BOOT] entering guest at 0x%08X\n", WA_ENTRY);
    guest_call(WA_ENTRY, 0, NULL);
    port_log("[BOOT] guest entry returned (eax %08X)\n", g_eax);
    port_flush_settings();
    return (int)g_eax;
}
