/*
 * OPENGL32 + WGL + the GDI pixel format calls, for WA's OPENGL_SHADER renderer
 * (Options\Renderer = 6): an 8-bit frame texture and a palette texture drawn
 * by a small shader on one quad.
 *
 * Desktop host: every call goes to the real GL of an SDL compatibility context
 * on the SDL window. Android will translate the same calls to GLES 2 here.
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"
#include "gdi.h"

#include <SDL3/SDL_opengl.h>

#ifndef APIENTRY
#define APIENTRY
#endif

static void *gp(uint32_t va) { return va ? G2H(va) : NULL; }
static float argf(int n) { uint32_t v = ARG(n); float f; memcpy(&f, &v, 4); return f; }
static double argd(int n)
{
    uint64_t v = (uint64_t)ARG(n) | ((uint64_t)ARG(n + 1) << 32);
    double d;
    memcpy(&d, &v, 8);
    return d;
}

/* ---- host GL entry points, loaded once a context exists ---- */

#define GL_FUNCS(F) \
    F(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    F(void, glTexImage1D, (GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const void *)) \
    F(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    F(void, glTexSubImage1D, (GLenum, GLint, GLint, GLsizei, GLenum, GLenum, const void *)) \
    F(void, glFlush, (void)) \
    F(void, glPixelStorei, (GLenum, GLint)) \
    F(void, glGenTextures, (GLsizei, GLuint *)) \
    F(void, glDeleteTextures, (GLsizei, const GLuint *)) \
    F(void, glBegin, (GLenum)) \
    F(void, glEnd, (void)) \
    F(void, glHint, (GLenum, GLenum)) \
    F(void, glLoadIdentity, (void)) \
    F(void, glBindTexture, (GLenum, GLuint)) \
    F(void, glVertex2i, (GLint, GLint)) \
    F(GLenum, glGetError, (void)) \
    F(void, glEnable, (GLenum)) \
    F(void, glDisable, (GLenum)) \
    F(void, glTexCoord2f, (GLfloat, GLfloat)) \
    F(void, glOrtho, (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble)) \
    F(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) \
    F(void, glMatrixMode, (GLenum)) \
    F(void, glTexParameteri, (GLenum, GLenum, GLint)) \
    F(void, glEnableClientState, (GLenum)) \
    F(const GLubyte *, glGetString, (GLenum)) \
    F(void, glGetIntegerv, (GLenum, GLint *)) \
    F(void, glClear, (GLbitfield)) \
    F(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))     F(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    F(GLuint, glCreateShader, (GLenum)) \
    F(void, glShaderSource, (GLuint, GLsizei, const char *const *, const GLint *)) \
    F(void, glCompileShader, (GLuint)) \
    F(void, glGetShaderiv, (GLuint, GLenum, GLint *)) \
    F(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, char *)) \
    F(GLuint, glCreateProgram, (void)) \
    F(void, glAttachShader, (GLuint, GLuint)) \
    F(void, glDetachShader, (GLuint, GLuint)) \
    F(void, glLinkProgram, (GLuint)) \
    F(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    F(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, char *)) \
    F(GLint, glGetUniformLocation, (GLuint, const char *)) \
    F(void, glUniform1i, (GLint, GLint)) \
    F(void, glUniform1f, (GLint, GLfloat)) \
    F(void, glUniform2f, (GLint, GLfloat, GLfloat)) \
    F(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    F(void, glUseProgram, (GLuint)) \
    F(void, glActiveTexture, (GLenum)) \
    F(void, glDeleteShader, (GLuint)) \
    F(void, glDeleteProgram, (GLuint))

#define F_DECL(ret, name, params) typedef ret (APIENTRY *PF_##name) params; static PF_##name p_##name;
GL_FUNCS(F_DECL)

static int g_gl_loaded;

static void gl_load(void)
{
    if (g_gl_loaded) return;
#define F_LOAD(ret, name, params) p_##name = (PF_##name)SDL_GL_GetProcAddress(#name);
    GL_FUNCS(F_LOAD)
    g_gl_loaded = 1;
    port_log("[GL] %s / %s / %s\n", (const char *)p_glGetString(GL_VENDOR), (const char *)p_glGetString(GL_RENDERER),
             (const char *)p_glGetString(GL_VERSION));
}

#define NEED(name) do { if (!p_##name) port_fatal("[GL] %s is not available on this host\n", #name); } while (0)

/* ---- contexts ---- */

#define GLRC_MAX 4
static struct { SDL_GLContext ctx; SDL_Window *win; uint32_t hwnd; } g_rc[GLRC_MAX];
static RECOMP_TLS uint32_t t_cur_dc, t_cur_rc;

static SDL_Window *dc_window(uint32_t hdc, uint32_t *hwnd_out)
{
    GdiDC *dc = (GdiDC *)handle_get(hdc, H_DC);
    uint32_t top;
    SDL_Window *win;
    if (!dc) return NULL;
    top = wnd_top_level(dc->hwnd);
    if (dc->hwnd != top) port_log("[GL] drawing into child window %08X of %08X\n", dc->hwnd, top);
    win = user_bind_sdl(top);
    if (!win && top == user_sdl_hwnd()) win = user_sdl_window();
    if (hwnd_out) *hwnd_out = top;
    return win;
}

W32(wglCreateContext)
{
    uint32_t hwnd;
    SDL_Window *win = dc_window(ARG(0), &hwnd);
    int i;
    if (!win) {
        port_log("[GL] wglCreateContext(%08X): no SDL window for it\n", ARG(0));
        set_last_error(2000);                               /* ERROR_INVALID_PIXEL_FORMAT */
        RET(1, 0);
    }
    for (i = 0; i < GLRC_MAX && g_rc[i].ctx; i++) {}
    if (i == GLRC_MAX) port_fatal("[GL] too many contexts\n");
    g_rc[i].ctx = SDL_GL_CreateContext(win);
    if (!g_rc[i].ctx) {
        port_log("[GL] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        RET(1, 0);
    }
    g_rc[i].win = win;
    g_rc[i].hwnd = hwnd;
    SDL_GL_MakeCurrent(win, NULL);
    port_log("[GL] context %d for window %08X\n", i + 1, hwnd);
    RET(1, 0x00D00000u + (uint32_t)i + 1);
}

W32(wglMakeCurrent)
{
    uint32_t i = ARG(1) - 0x00D00001u;
    if (!ARG(1)) {
        if (t_cur_rc) SDL_GL_MakeCurrent(g_rc[t_cur_rc - 1].win, NULL);
        t_cur_dc = t_cur_rc = 0;
        RET(2, 1);
    }
    if (i >= GLRC_MAX || !g_rc[i].ctx) { set_last_error(6); RET(2, 0); }
    if (!SDL_GL_MakeCurrent(g_rc[i].win, g_rc[i].ctx)) {
        port_log("[GL] SDL_GL_MakeCurrent failed: %s\n", SDL_GetError());
        RET(2, 0);
    }
    t_cur_dc = ARG(0);
    t_cur_rc = i + 1;
    gl_load();
    RET(2, 1);
}

W32(wglDeleteContext)
{
    uint32_t i = ARG(0) - 0x00D00001u;
    if (i >= GLRC_MAX || !g_rc[i].ctx) RET(1, 0);
    if (t_cur_rc == i + 1) { SDL_GL_MakeCurrent(g_rc[i].win, NULL); t_cur_rc = t_cur_dc = 0; }
    SDL_GL_DestroyContext(g_rc[i].ctx);
    g_rc[i].ctx = NULL;
    RET(1, 1);
}

W32(wglGetCurrentDC) { RET(0, t_cur_dc); }
W32(wglGetCurrentContext) { RET(0, t_cur_rc ? 0x00D00000u + t_cur_rc : 0); }

/* ---- 1.1 calls ---- */

W32(glTexImage2D)
{
    NEED(glTexImage2D);
    p_glTexImage2D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), (GLsizei)ARG(4), (GLint)ARG(5), ARG(6),
                   ARG(7), gp(ARG(8)));
    RET(9, 0);
}
W32(glTexImage1D)
{
    NEED(glTexImage1D);
    p_glTexImage1D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), (GLint)ARG(4), ARG(5), ARG(6), gp(ARG(7)));
    RET(8, 0);
}
W32(glTexSubImage2D)
{
    NEED(glTexSubImage2D);
    p_glTexSubImage2D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLint)ARG(3), (GLsizei)ARG(4), (GLsizei)ARG(5), ARG(6),
                      ARG(7), gp(ARG(8)));
    RET(9, 0);
}
W32(glTexSubImage1D)
{
    NEED(glTexSubImage1D);
    p_glTexSubImage1D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), ARG(4), ARG(5), gp(ARG(6)));
    RET(7, 0);
}
W32(glFlush) { NEED(glFlush); p_glFlush(); RET(0, 0); }
W32(glPixelStorei) { NEED(glPixelStorei); p_glPixelStorei(ARG(0), (GLint)ARG(1)); RET(2, 0); }
W32(glGenTextures) { NEED(glGenTextures); p_glGenTextures((GLsizei)ARG(0), (GLuint *)gp(ARG(1))); RET(2, 0); }
W32(glDeleteTextures) { NEED(glDeleteTextures); p_glDeleteTextures((GLsizei)ARG(0), (const GLuint *)gp(ARG(1))); RET(2, 0); }
W32(glBegin) { NEED(glBegin); p_glBegin(ARG(0)); RET(1, 0); }
W32(glEnd) { NEED(glEnd); p_glEnd(); RET(0, 0); }
W32(glHint) { NEED(glHint); p_glHint(ARG(0), ARG(1)); RET(2, 0); }
W32(glLoadIdentity) { NEED(glLoadIdentity); p_glLoadIdentity(); RET(0, 0); }
W32(glBindTexture) { NEED(glBindTexture); p_glBindTexture(ARG(0), ARG(1)); RET(2, 0); }
W32(glVertex2i) { NEED(glVertex2i); p_glVertex2i((GLint)ARG(0), (GLint)ARG(1)); RET(2, 0); }
W32(glGetError) { RET(0, p_glGetError ? p_glGetError() : 0); }
W32(glEnable) { NEED(glEnable); p_glEnable(ARG(0)); RET(1, 0); }
W32(glDisable) { NEED(glDisable); p_glDisable(ARG(0)); RET(1, 0); }
W32(glTexCoord2f) { NEED(glTexCoord2f); p_glTexCoord2f(argf(0), argf(1)); RET(2, 0); }
W32(glOrtho) { NEED(glOrtho); p_glOrtho(argd(0), argd(2), argd(4), argd(6), argd(8), argd(10)); RET(12, 0); }
W32(glViewport) { NEED(glViewport); p_glViewport((GLint)ARG(0), (GLint)ARG(1), (GLsizei)ARG(2), (GLsizei)ARG(3)); RET(4, 0); }
W32(glMatrixMode) { NEED(glMatrixMode); p_glMatrixMode(ARG(0)); RET(1, 0); }
W32(glTexParameteri) { NEED(glTexParameteri); p_glTexParameteri(ARG(0), ARG(1), (GLint)ARG(2)); RET(3, 0); }
W32(glEnableClientState) { NEED(glEnableClientState); p_glEnableClientState(ARG(0)); RET(1, 0); }
W32(glGetIntegerv) { NEED(glGetIntegerv); p_glGetIntegerv(ARG(0), (GLint *)gp(ARG(1))); RET(2, 0); }
W32(glClear) { NEED(glClear); p_glClear(ARG(0)); RET(1, 0); }
W32(glClearColor) { NEED(glClearColor); p_glClearColor(argf(0), argf(1), argf(2), argf(3)); RET(4, 0); }

/* Strings live in guest memory, one copy per name. */
W32(glGetString)
{
    static struct { uint32_t name, va; } cache[8];
    const GLubyte *s;
    int i;
    for (i = 0; i < 8 && cache[i].va; i++)
        if (cache[i].name == ARG(0)) RET(1, cache[i].va);
    NEED(glGetString);
    s = p_glGetString(ARG(0));
    if (!s) RET(1, 0);
    if (i == 8) i = 7;
    cache[i].name = ARG(0);
    cache[i].va = guest_strdup((const char *)s);
    RET(1, cache[i].va);
}

/* ---- 2.0 calls, handed out by wglGetProcAddress ---- */

W32(glCreateShader) { NEED(glCreateShader); RET(1, p_glCreateShader(ARG(0))); }
W32(glShaderSource)
{
    uint32_t n = ARG(1), i;
    const char **v = (const char **)SDL_malloc(sizeof(char *) * (n ? n : 1));
    for (i = 0; i < n; i++) v[i] = (const char *)gp(MEM32(ARG(2) + 4 * i));
    NEED(glShaderSource);
    p_glShaderSource(ARG(0), (GLsizei)n, v, (const GLint *)gp(ARG(3)));
    SDL_free(v);
    RET(4, 0);
}
W32(glCompileShader) { NEED(glCompileShader); p_glCompileShader(ARG(0)); RET(1, 0); }
W32(glGetShaderiv) { NEED(glGetShaderiv); p_glGetShaderiv(ARG(0), ARG(1), (GLint *)gp(ARG(2))); RET(3, 0); }
W32(glGetShaderInfoLog)
{
    NEED(glGetShaderInfoLog);
    p_glGetShaderInfoLog(ARG(0), (GLsizei)ARG(1), (GLsizei *)gp(ARG(2)), (char *)gp(ARG(3)));
    RET(4, 0);
}
W32(glCreateProgram) { NEED(glCreateProgram); RET(0, p_glCreateProgram()); }
W32(glAttachShader) { NEED(glAttachShader); p_glAttachShader(ARG(0), ARG(1)); RET(2, 0); }
W32(glDetachShader) { NEED(glDetachShader); p_glDetachShader(ARG(0), ARG(1)); RET(2, 0); }
W32(glLinkProgram) { NEED(glLinkProgram); p_glLinkProgram(ARG(0)); RET(1, 0); }
W32(glGetProgramiv) { NEED(glGetProgramiv); p_glGetProgramiv(ARG(0), ARG(1), (GLint *)gp(ARG(2))); RET(3, 0); }
W32(glGetProgramInfoLog)
{
    NEED(glGetProgramInfoLog);
    p_glGetProgramInfoLog(ARG(0), (GLsizei)ARG(1), (GLsizei *)gp(ARG(2)), (char *)gp(ARG(3)));
    RET(4, 0);
}
W32(glGetUniformLocation) { NEED(glGetUniformLocation); RET(2, (uint32_t)p_glGetUniformLocation(ARG(0), (const char *)gp(ARG(1)))); }
W32(glUniform1i) { NEED(glUniform1i); p_glUniform1i((GLint)ARG(0), (GLint)ARG(1)); RET(2, 0); }
W32(glUniform1f) { NEED(glUniform1f); p_glUniform1f((GLint)ARG(0), argf(1)); RET(2, 0); }
W32(glUniform2f) { NEED(glUniform2f); p_glUniform2f((GLint)ARG(0), argf(1), argf(2)); RET(3, 0); }
W32(glUniform4f) { NEED(glUniform4f); p_glUniform4f((GLint)ARG(0), argf(1), argf(2), argf(3), argf(4)); RET(5, 0); }
W32(glUseProgram) { NEED(glUseProgram); p_glUseProgram(ARG(0)); RET(1, 0); }
W32(glActiveTexture) { NEED(glActiveTexture); p_glActiveTexture(ARG(0)); RET(1, 0); }
W32(glDeleteShader) { NEED(glDeleteShader); p_glDeleteShader(ARG(0)); RET(1, 0); }
W32(glDeleteProgram) { NEED(glDeleteProgram); p_glDeleteProgram(ARG(0)); RET(1, 0); }

W32(wglSwapIntervalEXT)
{
    if (!SDL_GL_SetSwapInterval((int)ARG(0))) port_log("[GL] swap interval %d: %s\n", (int)ARG(0), SDL_GetError());
    RET(1, 1);
}
W32(wglGetSwapIntervalEXT)
{
    int v = 0;
    SDL_GL_GetSwapInterval(&v);
    RET(0, (uint32_t)v);
}
static uint32_t wgl_extensions(void)
{
    static uint32_t s;
    if (!s) s = guest_strdup("WGL_EXT_swap_control WGL_EXT_extensions_string WGL_ARB_extensions_string");
    return s;
}
W32(wglGetExtensionsStringEXT) { RET(0, wgl_extensions()); }
W32(wglGetExtensionsStringARB) { RET(1, wgl_extensions()); }

typedef struct { const char *name; w32_handler fn; uint8_t nargs; } GLExt;
static const GLExt g_ext[] = {
    { "glCreateShader", w_glCreateShader, 1 }, { "glShaderSource", w_glShaderSource, 4 },
    { "glCompileShader", w_glCompileShader, 1 }, { "glGetShaderiv", w_glGetShaderiv, 3 },
    { "glGetShaderInfoLog", w_glGetShaderInfoLog, 4 }, { "glCreateProgram", w_glCreateProgram, 0 },
    { "glAttachShader", w_glAttachShader, 2 }, { "glDetachShader", w_glDetachShader, 2 },
    { "glLinkProgram", w_glLinkProgram, 1 }, { "glGetProgramiv", w_glGetProgramiv, 3 },
    { "glGetProgramInfoLog", w_glGetProgramInfoLog, 4 }, { "glGetUniformLocation", w_glGetUniformLocation, 2 },
    { "glUniform1i", w_glUniform1i, 2 }, { "glUniform1f", w_glUniform1f, 2 }, { "glUniform2f", w_glUniform2f, 3 },
    { "glUniform4f", w_glUniform4f, 5 }, { "glUseProgram", w_glUseProgram, 1 },
    { "glActiveTexture", w_glActiveTexture, 1 }, { "glActiveTextureARB", w_glActiveTexture, 1 },
    { "glDeleteShader", w_glDeleteShader, 1 }, { "glDeleteProgram", w_glDeleteProgram, 1 },
    { "wglSwapIntervalEXT", w_wglSwapIntervalEXT, 1 }, { "wglGetSwapIntervalEXT", w_wglGetSwapIntervalEXT, 0 },
    { "wglGetExtensionsStringEXT", w_wglGetExtensionsStringEXT, 0 },
    { "wglGetExtensionsStringARB", w_wglGetExtensionsStringARB, 1 },
};

W32(wglGetProcAddress)
{
    const char *name = ARGS(0);
    size_t i;
    for (i = 0; i < SDL_arraysize(g_ext); i++)
        if (!strcmp(g_ext[i].name, name)) RET(1, bridge_for_host(g_ext[i].fn, g_ext[i].name, g_ext[i].nargs));
    port_log("[GL] wglGetProcAddress(%s): not provided\n", name);
    RET(1, 0);
}

/* ---- GDI side: one pixel format, double-buffered RGBA ---- */

W32(ChoosePixelFormat) { RET(2, 1); }
W32(SetPixelFormat) { RET(3, 1); }
W32(GetPixelFormat) { RET(1, 1); }

/* PIXELFORMATDESCRIPTOR (40 bytes): 32-bit RGBA, 24-bit depth, 8-bit stencil, double buffer. */
W32(DescribePixelFormat)
{
    uint32_t p = ARG(3);
    if (p && ARG(2) >= 40) {
        memset(G2H(p), 0, 40);
        MEM16(p) = 40;
        MEM16(p + 2) = 1;
        MEM32(p + 4) = 0x25u;                               /* DRAW_TO_WINDOW | SUPPORT_OPENGL | DOUBLEBUFFER */
        MEM8(p + 8) = 0;                                    /* PFD_TYPE_RGBA */
        MEM8(p + 9) = 32;
        MEM8(p + 10) = 8; MEM8(p + 11) = 16;
        MEM8(p + 12) = 8; MEM8(p + 13) = 8;
        MEM8(p + 14) = 8; MEM8(p + 15) = 0;
        MEM8(p + 16) = 8; MEM8(p + 17) = 24;
        MEM8(p + 23) = 24;
        MEM8(p + 24) = 8;
    }
    RET(4, 1);
}

/* Tests: WA_SHOT=N saves the back buffer to <data>/shot.bmp every N frames; the log gets
 * the frame rate every 5 s. */
static void test_shot(SDL_Window *win)
{
    static int every = -1;
    static uint64_t frames, t0, f0, last;
    uint64_t now = SDL_GetTicks();
    frames++;
    if (last && now - last >= 1000)                     /* a stall: which call came before it? */
        port_log("[GL] no frame for %llu ms (at %llu ms)\n", (unsigned long long)(now - last),
                 (unsigned long long)now);
    last = now;
    if (!t0) t0 = now;
    if (now - t0 >= 5000) {
        port_log("[GL] %.1f frames/s\n", (double)(frames - f0) * 1000.0 / (double)(now - t0));
        t0 = now;
        f0 = frames;
    }
    if (every < 0) every = getenv("WA_SHOT") ? atoi(getenv("WA_SHOT")) : 0;
    if (every > 0 && frames % (uint64_t)every == 0 && p_glReadPixels) {
        int w, h, y;
        SDL_Surface *sf;
        char path[1100];
        SDL_GetWindowSizeInPixels(win, &w, &h);
        sf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ABGR8888);
        if (!sf) return;
        p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, sf->pixels);
        for (y = 0; y < h / 2; y++) {                       /* GL rows are bottom-up */
            uint8_t tmp[16384], *a = (uint8_t *)sf->pixels + (size_t)y * (size_t)sf->pitch,
                    *b = (uint8_t *)sf->pixels + (size_t)(h - 1 - y) * (size_t)sf->pitch;
            size_t n = SDL_min((size_t)sf->pitch, sizeof(tmp));
            memcpy(tmp, a, n); memcpy(a, b, n); memcpy(b, tmp, n);
        }
        if (getenv("WA_SHOT_KEEP"))
            snprintf(path, sizeof(path), "%s/shot_%05llu.bmp", g_host_data_dir, (unsigned long long)frames);
        else
            snprintf(path, sizeof(path), "%s/shot.bmp", g_host_data_dir);
        SDL_SaveBMP(sf, path);
        SDL_DestroySurface(sf);
    }
}

W32(SwapBuffers)
{
    SDL_Window *win = dc_window(ARG(0), NULL);
    if (win) {
        test_shot(win);
        SDL_GL_SwapWindow(win);
    }
    RET(1, 1);
}

const W32Export w32_opengl32_exports[] = {
    X(wglCreateContext, 1), X(wglMakeCurrent, 2), X(wglDeleteContext, 1), X(wglGetCurrentDC, 0),
    X(wglGetCurrentContext, 0), X(wglGetProcAddress, 1),
    X(glTexImage2D, 9), X(glTexImage1D, 8), X(glTexSubImage2D, 9), X(glTexSubImage1D, 7), X(glFlush, 0),
    X(glPixelStorei, 2), X(glGenTextures, 2), X(glDeleteTextures, 2), X(glBegin, 1), X(glEnd, 0),
    X(glHint, 2), X(glLoadIdentity, 0), X(glBindTexture, 2), X(glVertex2i, 2), X(glGetError, 0),
    X(glEnable, 1), X(glDisable, 1), X(glTexCoord2f, 2), X(glOrtho, 12), X(glViewport, 4),
    X(glMatrixMode, 1), X(glTexParameteri, 3), X(glEnableClientState, 1), X(glGetString, 1),
    X(glGetIntegerv, 2), X(glClear, 1), X(glClearColor, 4),
    XEND
};

const W32Export w32_gdi32_exports_gl[] = {
    X(ChoosePixelFormat, 2), X(SetPixelFormat, 3), X(GetPixelFormat, 1), X(DescribePixelFormat, 4),
    X(SwapBuffers, 1),
    XEND
};
