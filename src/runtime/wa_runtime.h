/* Stage 1 runtime (Windows x86 host): shared declarations. */
#ifndef WA_RUNTIME_H
#define WA_RUNTIME_H

#include <stdint.h>

#define WA_IMAGE_BASE      0x00400000u
#define WA_TEXT_LO         0x00401000u
#define WA_TEXT_HI         (0x00401000u + 0x002184D3u)
/* Guest stack carved from the top of each host thread's stack; host C frames run below it. */
#define WA_GUEST_STACK_SIZE 0x00400000u

void wa_log(const char *fmt, ...);
void wa_side_path(char *out, size_t n, const char *name);

/* ai_coroutine.c: WA's AI coroutine (0x5646D0 start, 0x564730 yield, 0x564760 resume) */
void wa_ai_start(void);
void wa_ai_yield(void);
void wa_ai_resume(void);

/* main.c: full path of the user's WA.exe (what the game must see as its own path). */
extern char g_wa_exe_path[260];

/* native_call.c */
void wa_native_init(void);
/* Run fn on this thread with the guest stack starting at the current host stack top. */
void wa_run_guest_entry(void (*fn)(void));

/* manual.c */
int wa_install_hooks(void);

#endif
