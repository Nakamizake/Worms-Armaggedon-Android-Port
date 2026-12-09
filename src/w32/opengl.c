/*
 * OPENGL32 + WGL + the GDI pixel format calls, for WA's OPENGL_SHADER renderer
 * (Options\Renderer = 6): an 8-bit frame texture and a palette texture drawn
 * by a small shader on one quad.
 *
 * Desktop host: every call goes to the real GL of an SDL compatibility context
 * on the SDL window.
 *
 * GLES mode (Android always; the desktop with WA_GLES=1, to test it there):
 * an OpenGL ES 2.0 context, and the GL 1.x/2.0 calls WA makes translated:
 *  - immediate mode (glBegin/glTexCoord2f/glVertex2i/glEnd) is collected and
 *    drawn with glDrawArrays (quads become triangles);
 *  - the fixed-function vertex stage (glMatrixMode/glLoadIdentity/glOrtho) is
 *    a projection and a modelview matrix kept here, applied by a vertex
 *    shader of ours that is linked into WA's program (WA brings only a
 *    fragment shader, and a fallback program covers drawing without one);
 *  - WA's fragment shader is rewritten to GLSL ES 1.00: 1D samplers and
 *    texture1D become 2D ones on a one-row texture;
 *  - 1D textures are one-row 2D ones; formats ES 2.0 lacks (BGRA, RED,
 *    sized internal formats) are converted; unpack row length is applied here.
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"
#include "gdi.h"
#include "touchpad.h"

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
    F(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    F(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    F(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
    F(void, glDrawElements, (GLenum, GLsizei, GLenum, const void *)) \
    F(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    F(void, glEnableVertexAttribArray, (GLuint)) \
    F(void, glBindAttribLocation, (GLuint, GLuint, const char *)) \
    F(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *)) \
    F(void, glBindBuffer, (GLenum, GLuint)) \
    F(void, glGenFramebuffers, (GLsizei, GLuint *)) \
    F(void, glBindFramebuffer, (GLenum, GLuint)) \
    F(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    F(GLenum, glCheckFramebufferStatus, (GLenum)) \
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
    F(void, glDeleteProgram, (GLuint)) \
    F(void, glBlendFunc, (GLenum, GLenum))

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

static int g_gles = -1;
static void gles_reset(void);
static void gles_fbo_bind(void);

/* GLES mode: WA draws into a buffer of its window's size; SwapBuffers scales
 * that to the screen (user_view_rect: fitted, centred). On a phone the window
 * is the whole screen, whatever size WA asked for. */
static GLuint g_fbo, g_fbo_tex;
static int g_fbo_w, g_fbo_h;
static GLint g_vp[4];                   /* WA's viewport, put back after the blit */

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
    if (g_gles) gles_fbo_bind();
    RET(2, 1);
}

W32(wglDeleteContext)
{
    uint32_t i = ARG(0) - 0x00D00001u;
    if (i >= GLRC_MAX || !g_rc[i].ctx) RET(1, 0);
    if (t_cur_rc == i + 1) { SDL_GL_MakeCurrent(g_rc[i].win, NULL); t_cur_rc = t_cur_dc = 0; }
    SDL_GL_DestroyContext(g_rc[i].ctx);
    g_rc[i].ctx = NULL;
    gles_reset();                                           /* its objects went with it */
    RET(1, 1);
}

W32(wglGetCurrentDC) { RET(0, t_cur_dc); }
W32(wglGetCurrentContext) { RET(0, t_cur_rc ? 0x00D00000u + t_cur_rc : 0); }

/* ---- GLES mode state ---- */

/* Asked by message.c before it creates the GL window: the context attributes
 * depend on it. */
int gl_use_gles(void)
{
    if (g_gles < 0) {
#ifdef __ANDROID__
        g_gles = 1;
#else
        g_gles = getenv("WA_GLES") && atoi(getenv("WA_GLES"));
#endif
    }
    return g_gles;
}

#define GL_TEXTURE_1D_ 0x0DE0
#define GL_QUADS_ 0x0007
#define GL_QUAD_STRIP_ 0x0008
#define GL_POLYGON_ 0x0009
#define GL_MODELVIEW_ 0x1700
#define GL_PROJECTION_ 0x1701
#define GL_CLAMP_ 0x2900
#define GL_BGR_ 0x80E0
#define GL_BGRA_ 0x80E1
#define GL_RED_ 0x1903
#define GL_COLOR_INDEX_ 0x1900
#define GL_UNSIGNED_INT_8_8_8_8_REV_ 0x8367
#define GL_UNPACK_ROW_LENGTH_ 0x0CF2
#define GL_UNPACK_SKIP_ROWS_ 0x0CF3
#define GL_UNPACK_SKIP_PIXELS_ 0x0CF4
#define GL_MAX_TEXTURE_UNITS_ 0x84E2
#define GL_SHADING_LANGUAGE_VERSION_ 0x8B8C
#define GL_FRAGMENT_SHADER_ 0x8B30
#define GL_VERTEX_SHADER_ 0x8B31
#define GL_LINK_STATUS_ 0x8B82

typedef struct { float x, y, s, t; } GVert;
static GVert *g_vtx;
static int g_nvtx, g_cap_vtx;
static GLenum g_begin_mode;
static float g_cur_s, g_cur_t;
static float g_proj[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static float g_mv[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static GLenum g_mat_mode = GL_MODELVIEW_;
static int g_tex2d_on;
static GLuint g_cur_prog;
static int g_unpack_align = 4, g_unpack_row_len, g_unpack_skip_rows, g_unpack_skip_px;

/* Shader types (WA's ids are the host's), and programs: whether WA attached a
 * vertex shader of its own, and where our matrix uniform landed at link. */
#define GL_TRACK 64
#define MAX_1D 4
static struct { GLuint id; GLenum type; char names1d[MAX_1D][32]; } g_shaders[GL_TRACK];
static struct {
    GLuint id; int has_vs; GLint mvp;
    GLuint attached[4];
    GLint loc1d[MAX_1D];        /* uniforms that were sampler1D, and the unit each was given */
    int unit1d[MAX_1D];
} g_progs[GL_TRACK];
static GLuint g_our_vs, g_fallback_prog;
static GLint g_fallback_mvp, g_fallback_tex_on, g_fallback_alpha;
static GLuint g_pad_tex;      /* touch buttons' atlas (touchpad.c) */
static int g_blend_on;         /* WA's GL_BLEND, put back after the buttons */

/* Desktop GL binds a 1D and a 2D texture on each unit at once (WA keeps its
 * palette and its frame on one unit while it uploads them); ES has one. What
 * WA bound is kept here, the real binding follows each use. */
#define UNITS 8
static GLuint g_bind1d[UNITS], g_bind2d[UNITS], g_real[UNITS];
static uint8_t g_tex_opaque[4096];
static int g_unit;

static void gles_reset(void)
{
    memset(g_shaders, 0, sizeof(g_shaders));
    memset(g_progs, 0, sizeof(g_progs));
    memset(g_bind1d, 0, sizeof(g_bind1d));
    memset(g_bind2d, 0, sizeof(g_bind2d));
    memset(g_real, 0, sizeof(g_real));
    g_unit = 0;
    g_our_vs = g_fallback_prog = 0;
    g_cur_prog = 0;
    g_fbo = g_fbo_tex = 0;
    g_fbo_w = g_fbo_h = 0;
    g_pad_tex = 0;
}

static void gles_fbo_bind(void)
{
    int w, h;
    user_client_size(&w, &h);
    if (w < 1 || h < 1) return;
    /* A match seen closer (pinch zoom: message.c, aim.c): WA keeps drawing its whole frame,
     * the view in its middle, for a smaller window. The buffer stays at the frame's size (WA's
     * viewport) and the window shows its middle (gles_crop). */
    if (g_vp[2] > w && g_vp[3] > h && aim_view_zoomed()) { w = g_vp[2]; h = g_vp[3]; }
    if (!g_fbo || w != g_fbo_w || h != g_fbo_h) {
        GLint prev_unit = g_unit;
        if (!g_fbo) p_glGenFramebuffers(1, &g_fbo);
        if (!g_fbo_tex) p_glGenTextures(1, &g_fbo_tex);
        p_glActiveTexture(GL_TEXTURE0);
        p_glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
        p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g_real[0] = g_fbo_tex;
        if (prev_unit != 0) p_glActiveTexture(GL_TEXTURE0 + prev_unit);
        p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
        p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_fbo_tex, 0);
        if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            port_log("[GL] ES: frame buffer %dx%d incomplete\n", w, h);
        else
            port_log("[GL] ES: drawing at %dx%d, scaled to the window\n", w, h);
        g_fbo_w = w;
        g_fbo_h = h;
    }
    p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
}

/* What of the buffer the window shows (top-down, buffer pixels): all of it, or the middle
 * of a frame seen closer, as aim.c lays the view out. 1 if that is not all of it. */
static int gles_crop(int *x, int *y, int *w, int *h)
{
    int cw, ch;
    user_client_size(&cw, &ch);
    *x = *y = 0;
    *w = g_fbo_w;
    *h = g_fbo_h;
    if (cw < 1 || ch < 1 || cw >= g_fbo_w || ch >= g_fbo_h) return 0;
    *x = (g_fbo_w - cw) / 2;
    *y = (g_fbo_h - ch) / 2;
    *w = cw;
    *h = ch;
    return 1;
}

/* Puts the texture WA addresses through target (1D or 2D) of the active unit
 * on the real binding. */
static void gles_target(GLenum target)
{
    GLuint want = target == GL_TEXTURE_1D_ ? g_bind1d[g_unit] : g_bind2d[g_unit];
    if (g_real[g_unit] != want) {
        p_glBindTexture(GL_TEXTURE_2D, want);
        g_real[g_unit] = want;
    }
}

static void mat_identity(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat_mul(float *out, const float *a, const float *b)   /* out = a * b, column-major */
{
    float r[16];
    int i, j, k;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) {
            float s = 0.0f;
            for (k = 0; k < 4; k++) s += a[k * 4 + i] * b[j * 4 + k];
            r[j * 4 + i] = s;
        }
    memcpy(out, r, sizeof(r));
}

static float *mat_cur(void) { return g_mat_mode == GL_PROJECTION_ ? g_proj : g_mv; }

static GLenum shader_type(GLuint id)
{
    int i;
    for (i = 0; i < GL_TRACK; i++) if (g_shaders[i].id == id) return g_shaders[i].type;
    return 0;
}

static int prog_slot(GLuint id, int add)
{
    int i, free_i = -1;
    for (i = 0; i < GL_TRACK; i++) {
        if (g_progs[i].id == id) return i;
        if (!g_progs[i].id && free_i < 0) free_i = i;
    }
    if (!add || free_i < 0) return -1;
    memset(&g_progs[free_i], 0, sizeof(g_progs[free_i]));
    g_progs[free_i].id = id;
    g_progs[free_i].mvp = -1;
    for (i = 0; i < MAX_1D; i++) g_progs[free_i].loc1d[i] = -1;
    return free_i;
}

static int shader_slot(GLuint id)
{
    int i;
    for (i = 0; i < GL_TRACK; i++) if (g_shaders[i].id == id) return i;
    return -1;
}

static GLuint compile_one(GLenum type, const char *src)
{
    GLuint s = p_glCreateShader(type);
    GLint ok = 0;
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        p_glGetShaderInfoLog(s, sizeof(log), NULL, log);
        port_log("[GL] our %s shader failed: %s\n", type == GL_VERTEX_SHADER_ ? "vertex" : "fragment", log);
    }
    return s;
}

static const char k_vs[] =
    "attribute vec4 wa_Vertex;\n"
    "attribute vec4 wa_TexCoord;\n"
    "uniform mat4 wa_MVP;\n"
    "varying vec4 wa_tc;\n"
    "void main() { gl_Position = wa_MVP * wa_Vertex; wa_tc = wa_TexCoord; }\n";

static const char k_fallback_fs[] =
    "precision mediump float;\n"
    "uniform sampler2D wa_tex;\n"
    "uniform float wa_tex_on;\n"
    "uniform float wa_alpha;\n"               /* touch buttons: premultiplied, faded */
    "varying vec4 wa_tc;\n"
    "void main() { gl_FragColor = (wa_tex_on > 0.5 ? texture2D(wa_tex, wa_tc.xy) : vec4(1.0)) * wa_alpha; }\n";

static void gles_init_programs(void)
{
    GLuint fs;
    GLint ok = 0;
    if (g_our_vs) return;
    g_our_vs = compile_one(GL_VERTEX_SHADER_, k_vs);
    fs = compile_one(GL_FRAGMENT_SHADER_, k_fallback_fs);
    g_fallback_prog = p_glCreateProgram();
    p_glAttachShader(g_fallback_prog, g_our_vs);
    p_glAttachShader(g_fallback_prog, fs);
    p_glBindAttribLocation(g_fallback_prog, 0, "wa_Vertex");
    p_glBindAttribLocation(g_fallback_prog, 1, "wa_TexCoord");
    p_glLinkProgram(g_fallback_prog);
    p_glGetProgramiv(g_fallback_prog, GL_LINK_STATUS_, &ok);
    if (!ok) port_log("[GL] fallback program did not link\n");
    p_glDeleteShader(fs);
    g_fallback_mvp = p_glGetUniformLocation(g_fallback_prog, "wa_MVP");
    g_fallback_tex_on = p_glGetUniformLocation(g_fallback_prog, "wa_tex_on");
    g_fallback_alpha = p_glGetUniformLocation(g_fallback_prog, "wa_alpha");
    p_glUseProgram(g_fallback_prog);
    p_glUniform1f(g_fallback_alpha, 1.0f);
    p_glUseProgram(g_cur_prog);
}

/* WA's GLSL 1.10 fragment shader as GLSL ES 1.00. */
static char *gles_rewrite_fs(GLuint id, const char *src)
{
    int slot = shader_slot(id), n1d = 0;
    static const char head[] =
        "#version 100\n"
        "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n"
        "#else\n"
        "precision mediump float;\n"
        "#endif\n"
        "vec4 wa_tex1D(sampler2D s, float x) { return texture2D(s, vec2(x, 0.5)); }\n";
    size_t n = strlen(src), cap = sizeof(head) + n * 2 + 64, o;
    char *out = (char *)SDL_malloc(cap);
    const char *p = src;
    memcpy(out, head, sizeof(head) - 1);
    o = sizeof(head) - 1;
    while (*p) {
        if (!strncmp(p, "#version", 8)) {                   /* ours replaces it */
            while (*p && *p != '\n') p++;
            continue;
        }
        if (!strncmp(p, "sampler1D", 9)) {
            const char *q = p + 9;
            size_t L = 0;
            memcpy(out + o, "sampler2D", 9); o += 9; p += 9;
            while (*q == ' ' || *q == '\t') q++;
            while ((q[L] >= 'a' && q[L] <= 'z') || (q[L] >= 'A' && q[L] <= 'Z') || (q[L] >= '0' && q[L] <= '9') ||
                   q[L] == '_')
                L++;
            if (slot >= 0 && n1d < MAX_1D && L && L < sizeof(g_shaders[0].names1d[0])) {
                memcpy(g_shaders[slot].names1d[n1d], q, L);
                g_shaders[slot].names1d[n1d][L] = 0;
                n1d++;
            }
            continue;
        }
        if (!strncmp(p, "texture1D", 9)) { memcpy(out + o, "wa_tex1D", 8); o += 8; p += 9; continue; }
        out[o++] = *p++;
    }
    out[o] = 0;
    return out;
}

/* Pixels in a format ES 2.0 takes. Returns the data to upload (data itself,
 * or a converted copy in *tmp to free) and sets *ofmt and *otype. */
static const void *gles_pixels(int opaque, GLenum format, GLenum type, int w, int h, const void *data,
                               GLenum *ofmt, GLenum *otype, void **tmp)
{
    int bpp, comp, row_px, x, y;
    size_t src_stride, dst_stride;
    const uint8_t *src = (const uint8_t *)data;
    uint8_t *dst;
    int swap = 0;
    *tmp = NULL;
    *otype = type;
    switch (format) {
    case GL_BGRA_: *ofmt = GL_RGBA; comp = 4; swap = 1; break;
    case GL_BGR_: *ofmt = GL_RGB; comp = 3; swap = 1; break;
    case GL_RGBA: *ofmt = GL_RGBA; comp = 4; break;
    case GL_RGB: *ofmt = GL_RGB; comp = 3; break;
    case GL_ALPHA: *ofmt = GL_ALPHA; comp = 1; break;
    case GL_LUMINANCE_ALPHA: *ofmt = GL_LUMINANCE_ALPHA; comp = 2; break;
    case GL_RED_: case GL_COLOR_INDEX_: case GL_LUMINANCE: *ofmt = GL_LUMINANCE; comp = 1; break;
    default:
        port_log("[GL] ES: texture format %04X not handled\n", format);
        *ofmt = format;
        return data;
    }
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV_ && comp == 4) type = GL_UNSIGNED_BYTE;
    if (type != GL_UNSIGNED_BYTE) {
        port_log("[GL] ES: texture type %04X not handled\n", type);
        return data;
    }
    *otype = GL_UNSIGNED_BYTE;
    if (!data) return NULL;
    bpp = comp;
    row_px = g_unpack_row_len > 0 ? g_unpack_row_len : w;
    src_stride = ((size_t)row_px * (size_t)bpp + (size_t)g_unpack_align - 1) & ~((size_t)g_unpack_align - 1);
    src += (size_t)g_unpack_skip_rows * src_stride + (size_t)g_unpack_skip_px * (size_t)bpp;
    if (comp != 4) opaque = 0;
    if (!swap && !opaque && row_px == w && !g_unpack_skip_rows && !g_unpack_skip_px) return data;
    /* Repacked tight, rows aligned the way the upload below expects (4). */
    dst_stride = ((size_t)w * (size_t)bpp + 3) & ~(size_t)3;
    dst = (uint8_t *)SDL_malloc(dst_stride * (size_t)(h > 0 ? h : 1));
    if (!dst) return data;
    for (y = 0; y < h; y++) {
        const uint8_t *s = src + (size_t)y * src_stride;
        uint8_t *d = dst + (size_t)y * dst_stride;
        if (!swap) {
            memcpy(d, s, (size_t)w * (size_t)bpp);
            if (opaque) for (x = 0; x < w; x++) d[4 * x + 3] = 255;
            continue;
        }
        for (x = 0; x < w; x++, s += bpp, d += bpp) {
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
            if (bpp == 4) d[3] = opaque ? 255 : s[3];
        }
    }
    *tmp = dst;
    return dst;
}

static void gles_tex_image(GLenum target, GLint level, GLint internal, int w, int h, GLenum format, GLenum type,
                           const void *data, int sub, int xo, int yo)
{
    static int traced;
    GLenum f, t;
    void *tmp;
    if (traced < 8) {
        traced++;
        port_log("[GL] ES: tex%s %04X lvl %d int %04X %dx%d at %d,%d fmt %04X type %04X unit %d row %d align %d\n",
                 sub ? "sub" : "img", target, level, internal, w, h, xo, yo, format, type, g_unit, g_unpack_row_len,
                 g_unpack_align);
    }
    const void *px;
    GLuint tex;
    gles_target(target);
    /* A texture made without alpha (WA's palette is GL_RGB8 fed BGRA) reads
     * alpha 1 on desktop GL; ES keeps what it was given. */
    tex = g_real[g_unit];
    if (!sub && tex < sizeof(g_tex_opaque))
        g_tex_opaque[tex] = internal == GL_RGB || internal == 3 || internal == 0x8051 /* RGB8 */ ||
                            internal == 0x8050 /* RGB5 */ || internal == 0x804F /* RGB4 */;
    px = gles_pixels(tex < sizeof(g_tex_opaque) && g_tex_opaque[tex], format, type, w, h, data, &f, &t, &tmp);
    if (sub) p_glTexSubImage2D(GL_TEXTURE_2D, level, xo, yo, w, h, f, t, px);
    else p_glTexImage2D(GL_TEXTURE_2D, level, (GLint)f, w, h, 0, f, t, px);
    if (tmp) {
        p_glPixelStorei(GL_UNPACK_ALIGNMENT, g_unpack_align);
        SDL_free(tmp);
    }
}

static void gles_vertex(float x, float y)
{
    if (g_nvtx == g_cap_vtx) {
        g_cap_vtx = g_cap_vtx ? g_cap_vtx * 2 : 64;
        g_vtx = (GVert *)SDL_realloc(g_vtx, sizeof(GVert) * (size_t)g_cap_vtx);
    }
    g_vtx[g_nvtx].x = x;
    g_vtx[g_nvtx].y = y;
    g_vtx[g_nvtx].s = g_cur_s;
    g_vtx[g_nvtx].t = g_cur_t;
    g_nvtx++;
}

static void gles_end(void)
{
    static GLushort *idx;
    static int cap_idx;
    float mvp[16];
    GLint loc = -1;
    GLenum mode = g_begin_mode;
    int n = g_nvtx, slot = -1;
    g_nvtx = 0;
    if (n <= 0) return;
    gles_init_programs();
    gles_fbo_bind();                                        /* follows a window resize */
    mat_mul(mvp, g_proj, g_mv);
    if (g_cur_prog) {
        slot = prog_slot(g_cur_prog, 0);
        if (slot >= 0) loc = g_progs[slot].mvp;
    } else {
        p_glUseProgram(g_fallback_prog);
        loc = g_fallback_mvp;
        p_glUniform1f(g_fallback_tex_on, g_tex2d_on ? 1.0f : 0.0f);
    }
    if (loc >= 0) p_glUniformMatrix4fv(loc, 1, GL_FALSE, mvp);
    {
        /* Each unit gets the texture its sampler reads: the 1D one for a
         * sampler that was 1D in WA's shader, else the 2D one. */
        int u, k, unit0 = g_unit;
        for (u = 0; u < UNITS; u++) {
            int is1d = 0;
            GLuint want;
            if (g_cur_prog && slot >= 0)
                for (k = 0; k < MAX_1D; k++)
                    if (g_progs[slot].loc1d[k] >= 0 && g_progs[slot].unit1d[k] == u) is1d = 1;
            want = is1d ? g_bind1d[u] : g_bind2d[u];
            if (!want || want == g_real[u]) continue;
            if (g_unit != u) { p_glActiveTexture(GL_TEXTURE0 + u); g_unit = u; }
            p_glBindTexture(GL_TEXTURE_2D, want);
            g_real[u] = want;
        }
        if (g_unit != unit0) { p_glActiveTexture(GL_TEXTURE0 + unit0); g_unit = unit0; }
    }
    p_glBindBuffer(GL_ARRAY_BUFFER, 0);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &g_vtx[0].x);
    p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &g_vtx[0].s);
    p_glEnableVertexAttribArray(0);
    p_glEnableVertexAttribArray(1);
    if (mode == GL_QUADS_) {
        int q, k = 0;
        if (cap_idx < n / 4 * 6) {
            cap_idx = n / 4 * 6;
            idx = (GLushort *)SDL_realloc(idx, sizeof(GLushort) * (size_t)cap_idx);
        }
        for (q = 0; q + 3 < n; q += 4) {
            idx[k++] = (GLushort)q; idx[k++] = (GLushort)(q + 1); idx[k++] = (GLushort)(q + 2);
            idx[k++] = (GLushort)q; idx[k++] = (GLushort)(q + 2); idx[k++] = (GLushort)(q + 3);
        }
        p_glDrawElements(GL_TRIANGLES, k, GL_UNSIGNED_SHORT, idx);
    } else {
        if (mode == GL_QUAD_STRIP_) mode = GL_TRIANGLE_STRIP;
        else if (mode == GL_POLYGON_) mode = GL_TRIANGLE_FAN;
        p_glDrawArrays(mode, 0, n);
    }
    if (!g_cur_prog) p_glUseProgram(0);
}

/* ---- 1.1 calls ---- */

W32(glTexImage2D)
{
    if (g_gles) {
        gles_tex_image(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (int)ARG(3), (int)ARG(4), ARG(6), ARG(7), gp(ARG(8)), 0, 0, 0);
        RET(9, 0);
    }
    NEED(glTexImage2D);
    p_glTexImage2D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), (GLsizei)ARG(4), (GLint)ARG(5), ARG(6),
                   ARG(7), gp(ARG(8)));
    RET(9, 0);
}
W32(glTexImage1D)
{
    if (g_gles) {
        gles_tex_image(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (int)ARG(3), 1, ARG(5), ARG(6), gp(ARG(7)), 0, 0, 0);
        RET(8, 0);
    }
    NEED(glTexImage1D);
    p_glTexImage1D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), (GLint)ARG(4), ARG(5), ARG(6), gp(ARG(7)));
    RET(8, 0);
}
W32(glTexSubImage2D)
{
    if (g_gles) {
        gles_tex_image(ARG(0), (GLint)ARG(1), 0, (int)ARG(4), (int)ARG(5), ARG(6), ARG(7), gp(ARG(8)), 1,
                       (int)ARG(2), (int)ARG(3));
        RET(9, 0);
    }
    NEED(glTexSubImage2D);
    p_glTexSubImage2D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLint)ARG(3), (GLsizei)ARG(4), (GLsizei)ARG(5), ARG(6),
                      ARG(7), gp(ARG(8)));
    RET(9, 0);
}
W32(glTexSubImage1D)
{
    if (g_gles) {
        gles_tex_image(ARG(0), (GLint)ARG(1), 0, (int)ARG(3), 1, ARG(4), ARG(5), gp(ARG(6)), 1, (int)ARG(2), 0);
        RET(7, 0);
    }
    NEED(glTexSubImage1D);
    p_glTexSubImage1D(ARG(0), (GLint)ARG(1), (GLint)ARG(2), (GLsizei)ARG(3), ARG(4), ARG(5), gp(ARG(6)));
    RET(7, 0);
}
W32(glFlush) { NEED(glFlush); p_glFlush(); RET(0, 0); }
W32(glPixelStorei)
{
    if (g_gles) {
        GLint v = (GLint)ARG(1);
        switch (ARG(0)) {
        case GL_UNPACK_ALIGNMENT: g_unpack_align = v > 0 ? v : 4; p_glPixelStorei(GL_UNPACK_ALIGNMENT, v); break;
        case GL_UNPACK_ROW_LENGTH_: g_unpack_row_len = v; break;
        case GL_UNPACK_SKIP_ROWS_: g_unpack_skip_rows = v; break;
        case GL_UNPACK_SKIP_PIXELS_: g_unpack_skip_px = v; break;
        case GL_PACK_ALIGNMENT: p_glPixelStorei(GL_PACK_ALIGNMENT, v); break;
        default: break;                                     /* not in ES 2.0 */
        }
        RET(2, 0);
    }
    NEED(glPixelStorei);
    p_glPixelStorei(ARG(0), (GLint)ARG(1));
    RET(2, 0);
}
W32(glGenTextures) { NEED(glGenTextures); p_glGenTextures((GLsizei)ARG(0), (GLuint *)gp(ARG(1))); RET(2, 0); }
W32(glDeleteTextures)
{
    NEED(glDeleteTextures);
    if (g_gles && ARG(1)) {
        uint32_t i;
        int u;
        for (i = 0; i < ARG(0); i++) {
            GLuint t = MEM32(ARG(1) + 4 * i);
            for (u = 0; u < UNITS; u++) {
                if (g_bind1d[u] == t) g_bind1d[u] = 0;
                if (g_bind2d[u] == t) g_bind2d[u] = 0;
                if (g_real[u] == t) g_real[u] = 0;
            }
        }
    }
    p_glDeleteTextures((GLsizei)ARG(0), (const GLuint *)gp(ARG(1)));
    RET(2, 0);
}
W32(glBegin)
{
    if (g_gles) { g_begin_mode = ARG(0); g_nvtx = 0; RET(1, 0); }
    NEED(glBegin);
    p_glBegin(ARG(0));
    RET(1, 0);
}
W32(glEnd)
{
    if (g_gles) { gles_end(); RET(0, 0); }
    NEED(glEnd);
    p_glEnd();
    RET(0, 0);
}
W32(glHint)
{
    if (g_gles) RET(2, 0);                                  /* WA's hints are fixed-function ones */
    NEED(glHint);
    p_glHint(ARG(0), ARG(1));
    RET(2, 0);
}
W32(glLoadIdentity)
{
    if (g_gles) { mat_identity(mat_cur()); RET(0, 0); }
    NEED(glLoadIdentity);
    p_glLoadIdentity();
    RET(0, 0);
}
W32(glBindTexture)
{
    NEED(glBindTexture);
    if (g_gles) {
        if (ARG(0) == GL_TEXTURE_1D_) g_bind1d[g_unit] = ARG(1);
        else g_bind2d[g_unit] = ARG(1);
        gles_target(ARG(0));
        RET(2, 0);
    }
    p_glBindTexture(ARG(0), ARG(1));
    RET(2, 0);
}
W32(glVertex2i)
{
    if (g_gles) { gles_vertex((float)(int32_t)ARG(0), (float)(int32_t)ARG(1)); RET(2, 0); }
    NEED(glVertex2i);
    p_glVertex2i((GLint)ARG(0), (GLint)ARG(1));
    RET(2, 0);
}
W32(glGetError)
{
    GLenum e = p_glGetError ? p_glGetError() : 0;
    if (e) port_log("[GL] glGetError -> %04X (caller %08X)\n", e, MEM32(g_esp));
    RET(0, e);
}
W32(glEnable)
{
    if (g_gles) {
        if (ARG(0) == GL_TEXTURE_2D || ARG(0) == GL_TEXTURE_1D_) { g_tex2d_on = 1; RET(1, 0); }
        if (ARG(0) == GL_BLEND) g_blend_on = 1;
        if (ARG(0) == GL_BLEND || ARG(0) == GL_SCISSOR_TEST || ARG(0) == GL_DEPTH_TEST || ARG(0) == GL_CULL_FACE ||
            ARG(0) == GL_DITHER || ARG(0) == GL_STENCIL_TEST)
            p_glEnable(ARG(0));
        RET(1, 0);
    }
    NEED(glEnable);
    p_glEnable(ARG(0));
    RET(1, 0);
}
W32(glDisable)
{
    if (g_gles) {
        if (ARG(0) == GL_TEXTURE_2D || ARG(0) == GL_TEXTURE_1D_) { g_tex2d_on = 0; RET(1, 0); }
        if (ARG(0) == GL_BLEND) g_blend_on = 0;
        if (ARG(0) == GL_BLEND || ARG(0) == GL_SCISSOR_TEST || ARG(0) == GL_DEPTH_TEST || ARG(0) == GL_CULL_FACE ||
            ARG(0) == GL_DITHER || ARG(0) == GL_STENCIL_TEST)
            p_glDisable(ARG(0));
        RET(1, 0);
    }
    NEED(glDisable);
    p_glDisable(ARG(0));
    RET(1, 0);
}
W32(glTexCoord2f)
{
    if (g_gles) { g_cur_s = argf(0); g_cur_t = argf(1); RET(2, 0); }
    NEED(glTexCoord2f);
    p_glTexCoord2f(argf(0), argf(1));
    RET(2, 0);
}
W32(glOrtho)
{
    if (g_gles) {
        double l = argd(0), r = argd(2), b = argd(4), t = argd(6), n = argd(8), f = argd(10);
        float o[16];
        memset(o, 0, sizeof(o));
        o[0] = (float)(2.0 / (r - l));
        o[5] = (float)(2.0 / (t - b));
        o[10] = (float)(-2.0 / (f - n));
        o[12] = (float)(-(r + l) / (r - l));
        o[13] = (float)(-(t + b) / (t - b));
        o[14] = (float)(-(f + n) / (f - n));
        o[15] = 1.0f;
        mat_mul(mat_cur(), mat_cur(), o);
        RET(12, 0);
    }
    NEED(glOrtho);
    p_glOrtho(argd(0), argd(2), argd(4), argd(6), argd(8), argd(10));
    RET(12, 0);
}
W32(glViewport)
{
    NEED(glViewport);
    g_vp[0] = (GLint)ARG(0); g_vp[1] = (GLint)ARG(1); g_vp[2] = (GLint)ARG(2); g_vp[3] = (GLint)ARG(3);
    p_glViewport(g_vp[0], g_vp[1], g_vp[2], g_vp[3]);
    RET(4, 0);
}
W32(glMatrixMode)
{
    if (g_gles) { g_mat_mode = ARG(0); RET(1, 0); }
    NEED(glMatrixMode);
    p_glMatrixMode(ARG(0));
    RET(1, 0);
}
W32(glTexParameteri)
{
    GLenum target = ARG(0), pname = ARG(1);
    GLint v = (GLint)ARG(2);
    if (g_gles) {
        gles_target(target);
        target = GL_TEXTURE_2D;
        if (pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T) {
            /* WA samples in screen space inside [0,1]; ES 2.0 only allows
             * non-power-of-two textures clamped to the edge. */
            v = GL_CLAMP_TO_EDGE;
        } else if (pname != GL_TEXTURE_MIN_FILTER && pname != GL_TEXTURE_MAG_FILTER) {
            RET(3, 0);
        }
    }
    NEED(glTexParameteri);
    p_glTexParameteri(target, pname, v);
    RET(3, 0);
}
W32(glEnableClientState)
{
    if (g_gles) RET(1, 0);
    NEED(glEnableClientState);
    p_glEnableClientState(ARG(0));
    RET(1, 0);
}
W32(glGetIntegerv)
{
    if (g_gles && ARG(0) == GL_MAX_TEXTURE_UNITS_) {
        if (ARG(1)) MEM32(ARG(1)) = 8;
        RET(2, 0);
    }
    NEED(glGetIntegerv);
    p_glGetIntegerv(ARG(0), (GLint *)gp(ARG(1)));
    RET(2, 0);
}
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
    if (g_gles) {
        /* What WA reads is the desktop GL 2.1 it was written for, which this
         * layer provides; the ES strings themselves go to our log. */
        port_log("[GL] ES string %04X: %s\n", ARG(0), s ? (const char *)s : "(none)");
        if (ARG(0) == GL_VERSION) s = (const GLubyte *)"2.1 WA port on OpenGL ES";
        else if (ARG(0) == GL_SHADING_LANGUAGE_VERSION_) s = (const GLubyte *)"1.20";
        else if (ARG(0) == GL_EXTENSIONS)
            s = (const GLubyte *)"GL_ARB_multitexture GL_ARB_texture_non_power_of_two GL_ARB_shader_objects "
                                 "GL_ARB_fragment_shader GL_ARB_vertex_shader GL_ARB_shading_language_100 "
                                 "GL_EXT_bgra GL_EXT_texture_edge_clamp GL_SGIS_texture_edge_clamp";
    }
    if (!s) RET(1, 0);
    if (i == 8) i = 7;
    cache[i].name = ARG(0);
    cache[i].va = guest_strdup((const char *)s);
    RET(1, cache[i].va);
}

/* ---- 2.0 calls, handed out by wglGetProcAddress ---- */

W32(glCreateShader)
{
    GLuint id;
    NEED(glCreateShader);
    id = p_glCreateShader(ARG(0));
    if (g_gles && id) {
        int i;
        for (i = 0; i < GL_TRACK; i++)
            if (!g_shaders[i].id || g_shaders[i].id == id) { g_shaders[i].id = id; g_shaders[i].type = ARG(0); break; }
    }
    RET(1, id);
}
W32(glShaderSource)
{
    uint32_t n = ARG(1), i;
    const char **v = (const char **)SDL_malloc(sizeof(char *) * (n ? n : 1));
    for (i = 0; i < n; i++) v[i] = (const char *)gp(MEM32(ARG(2) + 4 * i));
    NEED(glShaderSource);
    if (g_gles) {
        /* One string, with the lengths applied, then rewritten. */
        const uint32_t lens = ARG(3);
        size_t total = 0, o = 0;
        char *all, *es;
        for (i = 0; i < n; i++) total += lens && (int32_t)MEM32(lens + 4 * i) >= 0 ? MEM32(lens + 4 * i) : strlen(v[i]);
        all = (char *)SDL_malloc(total + 1);
        for (i = 0; i < n; i++) {
            size_t L = lens && (int32_t)MEM32(lens + 4 * i) >= 0 ? MEM32(lens + 4 * i) : strlen(v[i]);
            memcpy(all + o, v[i], L);
            o += L;
        }
        all[o] = 0;
        if (shader_type(ARG(0)) == GL_FRAGMENT_SHADER_) {
            es = gles_rewrite_fs(ARG(0), all);
        } else {
            port_log("[GL] ES: WA vertex shader left as is:\n%s\n", all);
            es = SDL_strdup(all);
        }
        {
            const char *one = es;
            p_glShaderSource(ARG(0), 1, &one, NULL);
        }
        SDL_free(es);
        SDL_free(all);
        SDL_free(v);
        RET(4, 0);
    }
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
W32(glAttachShader)
{
    NEED(glAttachShader);
    p_glAttachShader(ARG(0), ARG(1));
    if (g_gles) {
        int slot = prog_slot(ARG(0), 1), k;
        if (slot >= 0) {
            if (shader_type(ARG(1)) == GL_VERTEX_SHADER_) g_progs[slot].has_vs = 1;
            for (k = 0; k < 4; k++)
                if (!g_progs[slot].attached[k]) { g_progs[slot].attached[k] = ARG(1); break; }
        }
    }
    RET(2, 0);
}
W32(glDetachShader) { NEED(glDetachShader); p_glDetachShader(ARG(0), ARG(1)); RET(2, 0); }
W32(glLinkProgram)
{
    NEED(glLinkProgram);
    if (g_gles) {
        int slot = prog_slot(ARG(0), 1);
        GLint ok = 0;
        gles_init_programs();
        if (slot >= 0 && !g_progs[slot].has_vs) p_glAttachShader(ARG(0), g_our_vs);
        p_glBindAttribLocation(ARG(0), 0, "wa_Vertex");
        p_glBindAttribLocation(ARG(0), 1, "wa_TexCoord");
        p_glLinkProgram(ARG(0));
        p_glGetProgramiv(ARG(0), GL_LINK_STATUS_, &ok);
        if (slot >= 0) {
            int k, j, m = 0;
            g_progs[slot].mvp = p_glGetUniformLocation(ARG(0), "wa_MVP");
            for (k = 0; k < 4; k++) {
                int ss = g_progs[slot].attached[k] ? shader_slot(g_progs[slot].attached[k]) : -1;
                if (ss < 0) continue;
                for (j = 0; j < MAX_1D && g_shaders[ss].names1d[j][0] && m < MAX_1D; j++) {
                    g_progs[slot].loc1d[m] = p_glGetUniformLocation(ARG(0), g_shaders[ss].names1d[j]);
                    g_progs[slot].unit1d[m] = 0;
                    m++;
                }
            }
        }
        if (!ok) {
            char log[1024];
            p_glGetProgramInfoLog(ARG(0), sizeof(log), NULL, log);
            port_log("[GL] ES: program %u did not link: %s\n", ARG(0), log);
        }
        RET(1, 0);
    }
    p_glLinkProgram(ARG(0));
    RET(1, 0);
}
W32(glGetProgramiv) { NEED(glGetProgramiv); p_glGetProgramiv(ARG(0), ARG(1), (GLint *)gp(ARG(2))); RET(3, 0); }
W32(glGetProgramInfoLog)
{
    NEED(glGetProgramInfoLog);
    p_glGetProgramInfoLog(ARG(0), (GLsizei)ARG(1), (GLsizei *)gp(ARG(2)), (char *)gp(ARG(3)));
    RET(4, 0);
}
W32(glGetUniformLocation) { NEED(glGetUniformLocation); RET(2, (uint32_t)p_glGetUniformLocation(ARG(0), (const char *)gp(ARG(1)))); }
W32(glUniform1i)
{
    NEED(glUniform1i);
    if (g_gles && g_cur_prog) {
        int slot = prog_slot(g_cur_prog, 0), k;
        if (slot >= 0)
            for (k = 0; k < MAX_1D; k++)
                if (g_progs[slot].loc1d[k] == (GLint)ARG(0)) g_progs[slot].unit1d[k] = (int)ARG(1);
    }
    p_glUniform1i((GLint)ARG(0), (GLint)ARG(1));
    RET(2, 0);
}
W32(glUniform1f) { NEED(glUniform1f); p_glUniform1f((GLint)ARG(0), argf(1)); RET(2, 0); }
W32(glUniform2f) { NEED(glUniform2f); p_glUniform2f((GLint)ARG(0), argf(1), argf(2)); RET(3, 0); }
W32(glUniform4f) { NEED(glUniform4f); p_glUniform4f((GLint)ARG(0), argf(1), argf(2), argf(3), argf(4)); RET(5, 0); }
W32(glUseProgram) { NEED(glUseProgram); p_glUseProgram(ARG(0)); g_cur_prog = ARG(0); RET(1, 0); }
W32(glActiveTexture)
{
    NEED(glActiveTexture);
    if (g_gles) {
        uint32_t u = ARG(0) - GL_TEXTURE0;
        if (u >= UNITS) { port_log("[GL] ES: texture unit %u not tracked\n", u); u = UNITS - 1; }
        g_unit = (int)u;
    }
    p_glActiveTexture(ARG(0));
    RET(1, 0);
}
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
        if (g_gles && g_fbo) user_client_size(&w, &h);
        else SDL_GetWindowSizeInPixels(win, &w, &h);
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

/* WA's boxes in its frame (bound g_fbo), found each frame of a match for touchpad.c, which
 * draws the one that is up large. Both have a 2-pixel border of one grey around black:
 * the weapon panel hangs from the frame's bottom-right corner, the match menu (Esc) sits at
 * the left edge. The menu's "are you sure?" box (a yellow border) comes centred below it.
 * WA's own arrow cursor may lie on any border: short gaps are allowed. */
static int box_grey(const uint8_t *p)
{
    return SDL_abs(p[0] - 156) <= 8 && SDL_abs(p[1] - 157) <= 8 && SDL_abs(p[2] - 156) <= 8;
}

static int box_yellow(const uint8_t *p)
{
    return SDL_abs(p[0] - 252) <= 8 && SDL_abs(p[1] - 254) <= 8 && SDL_abs(p[2] - 128) <= 8;
}

static int box_black(const uint8_t *p) { return p[0] < 12 && p[1] < 12 && p[2] < 12; }

enum { BOX_STRIP = 32 };
static uint8_t *g_box_buf;
static int g_box_cap;
static int g_box_ox, g_box_oy;          /* the part shown, in the buffer (GL rows, bottom-up) */
#define BOX_READ(x, y, w, h) \
    p_glReadPixels((x) + g_box_ox, (y) + g_box_oy, w, h, GL_RGBA, GL_UNSIGNED_BYTE, g_box_buf)
#define BOX_LINE_PCT 85                 /* a border line: this share of it grey at least */

static int box_buf_need(size_t bytes)
{
    if (bytes > (size_t)g_box_cap) {
        uint8_t *nb = (uint8_t *)realloc(g_box_buf, bytes);
        if (!nb) return 0;
        g_box_buf = nb;
        g_box_cap = (int)bytes;
    }
    return 1;
}

/* In a strip of BOX_STRIP columns (g_box_buf, rows bottom-up), from column x0 towards x0 +
 * dir: the first long grey vertical line with black on its inner side (dir: towards the
 * inside). Its column, top and length; -1 if none. */
static int strip_line(int h, int x0, int dir, int min_len, int max_gap, int *top, int *len)
{
    int x, y;
    for (x = x0; x >= 0 && x < BOX_STRIP; x += dir) {
        int best = 0, bt = 0, start = -1, last = -1000, xi = x + 2 * dir, black = 0;
        if (xi < 0 || xi >= BOX_STRIP) break;
        for (y = 0; y < h; y++) {
            if (!box_grey(g_box_buf + ((size_t)(h - 1 - y) * BOX_STRIP + (size_t)x) * 4)) continue;
            if (y - last > max_gap) start = y;
            last = y;
            if (last - start + 1 > best) { best = last - start + 1; bt = start; }
        }
        if (best < min_len) continue;
        for (y = bt + 2; y < bt + best - 2; y++)          /* the inside: black, not grey terrain */
            black += box_black(g_box_buf + ((size_t)(h - 1 - y) * BOX_STRIP + (size_t)xi) * 4);
        if (black * 10 < (best - 4) * 6) continue;
        *top = bt;
        *len = best;
        return x;
    }
    return -1;
}

/* Grey share (percent) of a straight line of the frame, (x0, y0) to (x1, y1). */
static int line_grey(int h, int x0, int y0, int x1, int y1)
{
    int n, i, g = 0;
    if (y0 == y1) {
        n = x1 - x0 + 1;
        if (n <= 0 || !box_buf_need((size_t)n * 4)) return 0;
        BOX_READ(x0, h - 1 - y0, n, 1);
    } else {
        n = y1 - y0 + 1;
        if (n <= 0 || !box_buf_need((size_t)n * 4)) return 0;
        BOX_READ(x0, h - 1 - y1, 1, n);
    }
    for (i = 0; i < n; i++) g += box_grey(g_box_buf + (size_t)i * 4);
    return g * 100 / n;
}

/* The box found in the last frames is still there, all four borders in place. Checked
 * first: a box that keeps still is kept whatever moves beside it. */
static int box_still_there(int w, int h, const int *r)
{
    if (r[0] < 0 || r[1] < 0 || r[2] >= w || r[3] >= h || r[2] - r[0] < 16 || r[3] - r[1] < 16) return 0;
    return line_grey(h, r[0], r[1], r[2], r[1]) >= BOX_LINE_PCT &&
           line_grey(h, r[0], r[3], r[2], r[3]) >= BOX_LINE_PCT &&
           line_grey(h, r[0], r[1], r[0], r[3]) >= BOX_LINE_PCT &&
           line_grey(h, r[2], r[1], r[2], r[3]) >= BOX_LINE_PCT;
}

/* A box shown last frame that failed its check: why, in the port's log (port_log.txt, which
 * a phone keeps in the app's data folder), a few hundred times a run at most. Its borders'
 * grey shares, and what the search found instead. */
static void box_lost_log(int w, int h, int prev, const int *was, int kind, const int *r)
{
    static int n;
    int t = 0, b = 0, l = 0, rt = 0;
    if (n >= 300) return;
    n++;
    if (was[0] >= 0 && was[1] >= 0 && was[2] < w && was[3] < h && was[2] > was[0] && was[3] > was[1]) {
        t = line_grey(h, was[0], was[1], was[2], was[1]);
        b = line_grey(h, was[0], was[3], was[2], was[3]);
        l = line_grey(h, was[0], was[1], was[0], was[3]);
        rt = line_grey(h, was[2], was[1], was[2], was[3]);
    }
    port_log("[BOX] lost %d %d,%d..%d,%d (grey %% top %d bottom %d left %d right %d, frame %dx%d)"
             " -> %d %d,%d..%d,%d\n", prev, was[0], was[1], was[2], was[3], t, b, l, rt, w, h,
             kind, kind ? r[0] : 0, kind ? r[1] : 0, kind ? r[2] : 0, kind ? r[3] : 0);
}

/* A box roughly found by one side (the right one, r[2], if dir < 0; else the left one,
 * r[0]) and that side's grey run r[1]..r[3]: its top and bottom are the first and last rows
 * whose grey line runs from that side for min_w pixels at least (gaps of 16), and its far
 * side the farthest column, within the longest of those lines (WA's cursor may cut one),
 * grey almost all the way down.
 * Grey things of the game beside the box (labels, girders, the wind bar) then neither
 * stretch nor shrink it from one frame to the next. */
static int box_refine(int w, int h, int *r, int dir, int min_w)
{
    int xk = dir < 0 ? r[2] : r[0], xf, x0, rw, rh, x, y, top = -1, bot = -1, run_far = xk, edge = -1;
    (void)h;
    xf = dir < 0 ? SDL_max(0, xk - 420) : SDL_min(w - 1, xk + 420);
    x0 = SDL_min(xk, xf);
    rw = SDL_abs(xf - xk) + 1;
    rh = r[3] - r[1] + 1;
    if (rw < min_w || rh < 16 || !box_buf_need((size_t)rw * (size_t)rh * 4)) return 0;
    BOX_READ(x0, h - 1 - r[3], rw, rh);                       /* buffer row 0 = frame row r[3] */
#define BOX_PX(fx, fy) (g_box_buf + ((size_t)(r[3] - (fy)) * (size_t)rw + (size_t)((fx) - x0)) * 4)
    for (y = r[1]; y <= r[3]; y++) {
        int last = xk, gap = 0;
        for (x = xk; x != xf + dir; x += dir) {
            if (box_grey(BOX_PX(x, y))) { last = x; gap = 0; }
            else if (++gap > 16) break;            /* WA's cursor on the line */
        }
        if (SDL_abs(last - xk) + 1 >= min_w) {
            if (top < 0) top = y;
            if (SDL_abs(last - xk) > SDL_abs(run_far - xk)) run_far = last;
            bot = y;
        }
    }
    if (top < 0 || bot - top < 16) return 0;
    for (x = run_far; x != xk; x -= dir) {                    /* from the far end inwards */
        int g = 0;
        for (y = top; y <= bot; y++) g += box_grey(BOX_PX(x, y));
        if (g * 100 >= BOX_LINE_PCT * (bot - top + 1)) { edge = x; break; }
    }
#undef BOX_PX
    if (edge < 0 || SDL_abs(edge - xk) + 1 < min_w) return 0;
    r[1] = top;
    r[3] = bot;
    if (dir < 0) r[0] = edge; else r[2] = edge;
    return 1;
}

/* The panel: from 40 lines (one row of weapons, as in the training) up. */
static int find_panel(int w, int h, int *r)
{
    int x, top, len;
    BOX_READ(w - BOX_STRIP, 0, BOX_STRIP, h);
    x = strip_line(h, BOX_STRIP - 1, -1, 40, 40, &top, &len);
    if (x < 0) return 0;
    r[1] = top;
    r[2] = w - BOX_STRIP + x;
    r[3] = top + len - 1;
    r[0] = r[2];
    return box_refine(w, h, r, -1, 80);
}

static int find_menu(int w, int h, int *r)
{
    int x, top, len;
    BOX_READ(0, 0, BOX_STRIP, h);
    x = strip_line(h, 0, 1, 40, 24, &top, &len);
    if (x < 0) return 0;
    r[0] = x;
    r[1] = top;
    r[3] = top + len - 1;
    r[2] = x;
    return box_refine(w, h, r, 1, 120);
}

/* The menu's "are you sure?" box: its top, middle and bottom lines cross the menu's middle
 * column just below it; its sides from its top line. */
static void find_menu_sub(int w, int h, const int *r, int *sub, int *sub_on)
{
    int y, xc, t = -1, b = -1;
    *sub_on = 0;
    xc = (r[0] + r[2]) / 2;
    BOX_READ(xc, 0, 1, h);
    for (y = r[3] + 1; y < h && y <= r[3] + 64; y++)
        if (box_yellow(g_box_buf + (size_t)(h - 1 - y) * 4)) { if (t < 0) t = y; b = y; }
    if (t >= 0 && b - t >= 16) {
        int x0 = xc, x1 = xc;
        BOX_READ(0, h - 1 - t, w, 1);
        while (x0 > 0 && box_yellow(g_box_buf + (size_t)(x0 - 1) * 4)) x0--;
        while (x1 < w - 1 && box_yellow(g_box_buf + (size_t)(x1 + 1) * 4)) x1++;
        sub[0] = x0; sub[1] = t; sub[2] = x1; sub[3] = b;
        *sub_on = x1 - x0 >= 40;
    }
}

static void gles_find_box(void)
{
    int x, y, w, h, r[4], sub[4], sub_on = 0, kind = 0, zoomed = gles_crop(&x, &y, &w, &h), prev;
    g_box_ox = x;
    g_box_oy = g_fbo_h - y - h;
    if (w <= 2 * BOX_STRIP || h <= 0 || !touchpad_shown()) { touchpad_box_set(0, NULL, NULL); return; }
    if (!box_buf_need((size_t)SDL_max(BOX_STRIP * h, w) * 4)) { touchpad_box_set(0, NULL, NULL); return; }
    p_glPixelStorei(GL_PACK_ALIGNMENT, 4);
    prev = zoomed ? 0 : touchpad_box_rect(r);
    if (prev && box_still_there(w, h, r)) {
        kind = prev;
    } else {
        int was[4];
        memcpy(was, r, sizeof(was));
        if (find_panel(w, h, r)) kind = TOUCH_BOX_PANEL;
        else if (find_menu(w, h, r)) kind = TOUCH_BOX_MENU;
        if (prev) box_lost_log(w, h, prev, was, kind, r);
    }
    if (kind == TOUCH_BOX_MENU) find_menu_sub(w, h, r, sub, &sub_on);
    if (kind && zoomed) {               /* a box comes up in the full view (message.c) */
        user_zoom_box();
        kind = 0;
    }
    touchpad_box_set(kind, kind ? r : NULL, kind == TOUCH_BOX_MENU && sub_on ? sub : NULL);
    if (getenv("WA_TRACE_BOX")) {                      /* what each frame shows */
        static int last[6];
        int now[6] = { kind, kind ? r[0] : 0, kind ? r[1] : 0, kind ? r[2] : 0, kind ? r[3] : 0,
                       kind == TOUCH_BOX_MENU && sub_on };
        if (memcmp(now, last, sizeof(now)))
            port_log("[BOX] kind %d %d,%d..%d,%d sub %d -> shown %d\n", now[0], now[1], now[2], now[3],
                     now[4], now[5], touchpad_box_rect(r));
        memcpy(last, now, sizeof(now));
    }
}

/* The touch buttons over the frame (window units, top-down), on unit 0, with
 * the fallback program bound. */
static void pad_quad(GVert *q, const TouchQuad *t, int ww, int wh)
{
    float x0 = t->x / (float)ww * 2.0f - 1.0f, x1 = (t->x + t->w) / (float)ww * 2.0f - 1.0f;
    float yt = 1.0f - t->y / (float)wh * 2.0f, yb = 1.0f - (t->y + t->h) / (float)wh * 2.0f;
    q[0].x = x0; q[0].y = yb; q[0].s = t->u0; q[0].t = t->v1;
    q[1].x = x1; q[1].y = yb; q[1].s = t->u1; q[1].t = t->v1;
    q[2].x = x0; q[2].y = yt; q[2].s = t->u0; q[2].t = t->v0;
    q[3].x = x1; q[3].y = yt; q[3].s = t->u1; q[3].t = t->v0;
    p_glUniform1f(g_fallback_alpha, t->alpha);
    p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void gles_draw_pad(int ww, int wh)
{
    TouchQuad tq[24], pq[3], xq[2];
    GVert q[4];
    int i, n, np, nx;
    touchpad_update((float)ww, (float)wh);      /* every frame: it also hides them */
    n = touchpad_quads(tq, 24);
    np = touchpad_box_quads(pq, 3);             /* gles_find_box ran on this frame */
    nx = touchpad_text_quads(xq, 2);            /* the text box typed in, above the keyboard */
    if ((n <= 0 && np <= 0 && nx <= 0 && !touchpad_box_dim()) || ww <= 0 || wh <= 0) return;
    p_glEnable(GL_BLEND);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &q[0].x);
    p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &q[0].s);
    if (np > 0 || touchpad_box_dim()) {
        /* WA's box, large: the game dimmed behind it, its pixels kept sharp; solid quads
         * darken (a line that takes no taps). While WA slides a box in or out, the dimmed
         * game alone. */
        TouchQuad dim = { 0, 0, (float)ww, (float)wh, 0, 0, 1, 1, 0.6f, 1 };
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (i = -1; i < np; i++) {
            const TouchQuad *t = i < 0 ? &dim : &pq[i];
            p_glUniform1f(g_fallback_tex_on, t->solid ? 0.0f : 1.0f);
            if (t->solid) p_glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
            else p_glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            pad_quad(q, t, ww, wh);
        }
        p_glUniform1f(g_fallback_tex_on, 1.0f);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    if (nx > 0) {                               /* a dark band, then the box's pixels, sharp */
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (i = 0; i < nx; i++) {
            p_glUniform1f(g_fallback_tex_on, xq[i].solid ? 0.0f : 1.0f);
            if (xq[i].solid) p_glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
            else p_glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            pad_quad(q, &xq[i], ww, wh);
        }
        p_glUniform1f(g_fallback_tex_on, 1.0f);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    if (n <= 0) goto done;
    if (!g_pad_tex) {
        int aw, ah;
        const uint8_t *px = touchpad_atlas(&aw, &ah);
        if (!px) return;
        p_glGenTextures(1, &g_pad_tex);
        p_glBindTexture(GL_TEXTURE_2D, g_pad_tex);
        p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, aw, ah, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    p_glBindTexture(GL_TEXTURE_2D, g_pad_tex);
    p_glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);    /* premultiplied */
    for (i = 0; i < n; i++) pad_quad(q, &tq[i], ww, wh);
done:
    p_glUniform1f(g_fallback_alpha, 1.0f);
    if (!g_blend_on) p_glDisable(GL_BLEND);
    p_glBindTexture(GL_TEXTURE_2D, g_fbo_tex);        /* g_real[0] */
}

/* Tests: WA_MEMSNAP=1 and a file <data>/snap_req holding a tag: the next frame writes WA's
 * memory to <data>/snap_<tag>.bin (guest_heap_dump) and removes the request. */
int guest_heap_dump(const char *path);
static void test_memsnap(void)
{
    static int on = -1, frame;
    char req[1200], out[1300], tag[32] = { 0 };
    FILE *f;
    size_t n;
    if (on < 0) on = getenv("WA_MEMSNAP") != NULL;
    if (!on || ++frame % 10) return;
    snprintf(req, sizeof(req), "%s/snap_req", g_host_data_dir);
    if (!(f = fopen(req, "rb"))) return;
    n = fread(tag, 1, sizeof(tag) - 1, f);
    fclose(f);
    remove(req);
    while (n && (tag[n - 1] == '\n' || tag[n - 1] == '\r' || tag[n - 1] == ' ')) tag[--n] = 0;
    for (size_t i = 0; i < n; i++)  /* a file name, never a path */
        if (!((tag[i] >= '0' && tag[i] <= '9') || ((tag[i] | 32) >= 'a' && (tag[i] | 32) <= 'z')
              || tag[i] == '-')) tag[i] = '_';
    snprintf(out, sizeof(out), "%s/snap_%s.bin", g_host_data_dir, n ? tag : "x");
    port_log("[SNAP] %s: %d\n", out, guest_heap_dump(out));
}

/* GLES mode: WA's frame (in g_fbo) onto the window, fitted, black bars. */
static void gles_present(SDL_Window *win)
{
    static const float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    GVert q[4];
    float vx, vy, vw, vh, x0, y0, x1, y1, s0, t0, s1, t1;
    int pw, ph, ww, wh, cx, cy, cw, ch;
    if (!g_fbo) return;
    gles_init_programs();
    test_memsnap();
    gles_find_box();                            /* WA's buffer is still the bound one */
    SDL_GetWindowSizeInPixels(win, &pw, &ph);
    SDL_GetWindowSize(win, &ww, &wh);
    user_view_rect(&vx, &vy, &vw, &vh);
    /* window coordinates (top-down) to NDC (bottom-up) */
    x0 = vx / (float)(ww > 0 ? ww : 1) * 2.0f - 1.0f;
    x1 = (vx + vw) / (float)(ww > 0 ? ww : 1) * 2.0f - 1.0f;
    y1 = 1.0f - vy / (float)(wh > 0 ? wh : 1) * 2.0f;
    y0 = 1.0f - (vy + vh) / (float)(wh > 0 ? wh : 1) * 2.0f;
    gles_crop(&cx, &cy, &cw, &ch);              /* the buffer is bottom-up */
    s0 = (float)cx / (float)g_fbo_w;
    s1 = (float)(cx + cw) / (float)g_fbo_w;
    t0 = (float)(g_fbo_h - cy - ch) / (float)g_fbo_h;
    t1 = (float)(g_fbo_h - cy) / (float)g_fbo_h;
    q[0].x = x0; q[0].y = y0; q[0].s = s0; q[0].t = t0;
    q[1].x = x1; q[1].y = y0; q[1].s = s1; q[1].t = t0;
    q[2].x = x0; q[2].y = y1; q[2].s = s0; q[2].t = t1;
    q[3].x = x1; q[3].y = y1; q[3].s = s1; q[3].t = t1;
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, pw, ph);
    p_glClearColor(0, 0, 0, 1);
    p_glClear(GL_COLOR_BUFFER_BIT);
    p_glUseProgram(g_fallback_prog);
    p_glUniformMatrix4fv(g_fallback_mvp, 1, GL_FALSE, ident);
    p_glUniform1f(g_fallback_tex_on, 1.0f);
    p_glActiveTexture(GL_TEXTURE0);
    p_glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    g_real[0] = g_fbo_tex;
    p_glBindBuffer(GL_ARRAY_BUFFER, 0);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &q[0].x);
    p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(GVert), &q[0].s);
    p_glEnableVertexAttribArray(0);
    p_glEnableVertexAttribArray(1);
    if (g_blend_on) p_glDisable(GL_BLEND);
    p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gles_draw_pad(ww, wh);
    if (g_blend_on) p_glEnable(GL_BLEND);
    if (g_unit != 0) p_glActiveTexture(GL_TEXTURE0 + g_unit);
    SDL_GL_SwapWindow(win);
    /* WA's state back: its buffer, viewport and program. */
    gles_fbo_bind();
    p_glViewport(g_vp[0], g_vp[1], g_vp[2], g_vp[3]);
    p_glUseProgram(g_cur_prog);
}

W32(SwapBuffers)
{
    SDL_Window *win = dc_window(ARG(0), NULL);
    if (win) {
        test_shot(win);
        if (g_gles && g_fbo) gles_present(win);
        else SDL_GL_SwapWindow(win);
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
