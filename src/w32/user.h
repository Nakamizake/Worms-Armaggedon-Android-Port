/*
 * USER32 internals shared by user32.c (misc), window.c (window tree, classes,
 * hooks), message.c (queues, timers, input) and dialog.c (dialogs, controls).
 */
#ifndef WA_USER_H
#define WA_USER_H

#include <stdint.h>

#include <SDL3/SDL.h>

#include "w32.h"

/* ---- messages ---- */
#define WM_NULL            0x0000u
#define WM_CREATE          0x0001u
#define WM_DESTROY         0x0002u
#define WM_MOVE            0x0003u
#define WM_SIZE            0x0005u
#define WM_ACTIVATE        0x0006u
#define WM_SETFOCUS        0x0007u
#define WM_KILLFOCUS       0x0008u
#define WM_ENABLE          0x000Au
#define WM_SETREDRAW       0x000Bu
#define WM_SETTEXT         0x000Cu
#define WM_GETTEXT         0x000Du
#define WM_GETTEXTLENGTH   0x000Eu
#define WM_PAINT           0x000Fu
#define WM_CLOSE           0x0010u
#define WM_QUIT            0x0012u
#define WM_ERASEBKGND      0x0014u
#define WM_SHOWWINDOW      0x0018u
#define WM_ACTIVATEAPP     0x001Cu
#define WM_CANCELMODE      0x001Fu
#define WM_SETCURSOR       0x0020u
#define WM_MOUSEACTIVATE   0x0021u
#define WM_GETMINMAXINFO   0x0024u
#define WM_NEXTDLGCTL      0x0028u
#define WM_SETFONT         0x0030u
#define WM_GETFONT         0x0031u
#define WM_WINDOWPOSCHANGING 0x0046u
#define WM_WINDOWPOSCHANGED  0x0047u
#define WM_STYLECHANGING   0x007Cu
#define WM_STYLECHANGED    0x007Du
#define WM_NCCREATE        0x0081u
#define WM_NCDESTROY       0x0082u
#define WM_NCCALCSIZE      0x0083u
#define WM_NCHITTEST       0x0084u
#define WM_NCPAINT         0x0085u
#define WM_NCACTIVATE      0x0086u
#define WM_GETDLGCODE      0x0087u
#define WM_KEYDOWN         0x0100u
#define WM_KEYUP           0x0101u
#define WM_CHAR            0x0102u
#define WM_SYSKEYDOWN      0x0104u
#define WM_SYSKEYUP        0x0105u
#define WM_SYSCHAR         0x0106u
#define WM_INITDIALOG      0x0110u
#define WM_COMMAND         0x0111u
#define WM_SYSCOMMAND      0x0112u
#define WM_TIMER           0x0113u
#define WM_ENTERIDLE       0x0121u
#define WM_CTLCOLORMSGBOX  0x0132u
#define WM_CTLCOLORSTATIC  0x0138u
#define WM_MOUSEMOVE       0x0200u
#define WM_LBUTTONDOWN     0x0201u
#define WM_LBUTTONUP       0x0202u
#define WM_LBUTTONDBLCLK   0x0203u
#define WM_RBUTTONDOWN     0x0204u
#define WM_RBUTTONUP       0x0205u
#define WM_MBUTTONDOWN     0x0207u
#define WM_MBUTTONUP       0x0208u
#define WM_MOUSEWHEEL      0x020Au
#define WM_PARENTNOTIFY    0x0210u
#define WM_CAPTURECHANGED  0x0215u

/* ---- styles ---- */
#define WS_POPUP        0x80000000u
#define WS_CHILD        0x40000000u
#define WS_MINIMIZE     0x20000000u
#define WS_VISIBLE      0x10000000u
#define WS_DISABLED     0x08000000u
#define WS_CLIPSIBLINGS 0x04000000u
#define WS_MAXIMIZE     0x01000000u
#define WS_CAPTION      0x00C00000u
#define WS_TABSTOP      0x00010000u
#define WS_GROUP        0x00020000u

/* ---- classes ---- */
typedef struct {
    uint32_t atom;
    char name[128];
    uint32_t style, wndproc, cls_extra, wnd_extra, inst, icon, cursor, brush, menu;
    int builtin;            /* our own control classes */
} WndClass;

WndClass *class_find(uint32_t name_or_atom);           /* guest string or atom */
WndClass *class_find_host(const char *name);
WndClass *class_add_builtin(const char *name, w32_handler proc, uint32_t wnd_extra, uint32_t style);

/* ---- windows ---- */
#define WND_PROP_MAX 8
typedef struct Wnd {
    uint32_t hwnd;
    WndClass *cls;
    uint32_t style, exstyle;
    uint32_t parent, owner;     /* hwnds; parent only for WS_CHILD */
    uint32_t first_child, next_sibling;   /* z-order: first child on top */
    int x, y, w, h;             /* window rect: parent client coords (children) or screen */
    int bl, bt, br, bb;         /* frame insets: client = (bl, bt)..(w - br, h - bb) */
    uint32_t id;                /* GWL_ID (children) or the menu */
    uint32_t wndproc, userdata, inst;
    uint8_t *extra;             /* GWL positive offsets (class wnd_extra bytes) */
    uint32_t nextra;
    char text[512];
    uint32_t tid;               /* owning thread */
    uint32_t font;
    int invalid;                /* needs WM_PAINT */
    int destroying;
    struct { uint32_t atom; uint32_t value; } props[WND_PROP_MAX];
    void *ctl;                  /* control state (dialog.c) */
    /* dialogs */
    int is_dialog, dlg_ended;
    uint32_t dlg_result;
} Wnd;

#define HWND_DESKTOP_VALUE 0x00010010u
Wnd *wnd_get(uint32_t hwnd);                 /* NULL for the desktop and bad handles */
int wnd_valid(uint32_t hwnd);                /* includes the desktop */
uint32_t wnd_create(uint32_t ex, WndClass *cls, const char *title, uint32_t style, int x, int y,
                    int w, int h, uint32_t parent, uint32_t menu, uint32_t inst, uint32_t param);
void wnd_destroy(uint32_t hwnd);
void wnd_screen_origin(Wnd *w, int *x, int *y);        /* window rect origin, screen */
void wnd_client_origin(Wnd *w, int *x, int *y);        /* client origin, screen */
uint32_t wnd_top_level(uint32_t hwnd);
int wnd_is_visible(uint32_t hwnd);                     /* it and every parent */
uint32_t wnd_from_point(int sx, int sy);               /* deepest visible enabled window */
void wnd_set_pos(Wnd *w, int x, int y, int cx, int cy, uint32_t flags);
void wnd_show(Wnd *w, int show);
uint32_t wnd_child_by_id(uint32_t parent, uint32_t id);
int wnd_is_child_of(uint32_t parent, uint32_t h);
uint32_t user_register_name(const char *name);
int wnd_top_levels(uint32_t *out, int max);
void wnd_dump(void);            /* topmost first */
uint32_t wnd_find_paint(uint32_t tid, uint32_t within); /* a visible window that needs WM_PAINT */
void user_set_cursor(uint32_t hcursor);
void user_warp_mouse(int32_t sx, int32_t sy);
void port_flush_settings(void);
uint32_t msg_dispatch(uint32_t msgp);
int msg_translate(uint32_t msgp);
uint8_t cp1252_upper(uint8_t c);
uint8_t cp1252_lower(uint8_t c);
uint32_t wnd_next_tab(uint32_t hdlg, uint32_t from, int prev);
int msg_get(uint32_t msgp);                   /* waits; 0 on WM_QUIT (left in the queue) */
void wnd_frame_insets(Wnd *w);

/* ---- calls into window procedures (guest code or host bridges) ---- */
uint32_t call_wndproc(uint32_t proc, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
int post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t def_window_proc(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
int call_hook(int id, uint32_t code, uint32_t wp, uint32_t lp, int *called);

/* ---- focus, activation, capture (message.c) ---- */
extern uint32_t g_focus, g_active, g_capture;
uint32_t set_focus(uint32_t hwnd);
void set_active(uint32_t hwnd);

/* ---- the SDL window ---- */
void w32_video_init(void);
void w32_screen_size(int *w, int *h);
void w32_screen_shape(int lines, int *w, int *h);  /* the screen's shape at that many lines */
int w32_screen_mode_ok(int w, int h);   /* one of the sizes EnumDisplaySettings lists */
SDL_Window *user_sdl_window(void);
uint32_t user_sdl_hwnd(void);
SDL_Window *user_bind_sdl(uint32_t hwnd);    /* creates the SDL window for a top-level window */
void user_sdl_sync(Wnd *w);                  /* size/visibility follow the window */

/* ---- input state ---- */
extern int32_t g_mouse_x, g_mouse_y;          /* screen */
extern uint8_t g_key_state[256];

/* ---- dialogs (dialog.c) ---- */
void dialog_init_classes(void);
uint32_t dialog_create(uint32_t inst, uint32_t tmpl, uint32_t parent, uint32_t proc, uint32_t param);
int dialog_is_message(uint32_t hdlg, uint32_t msg_va);

/* rect helpers on guest RECTs */
#define RL(va) (*(int32_t *)G2H(va))
#define RT_(va) (*(int32_t *)G2H((va) + 4))
#define RR(va) (*(int32_t *)G2H((va) + 8))
#define RB(va) (*(int32_t *)G2H((va) + 12))
static inline void rect_set(uint32_t r, int32_t l, int32_t t, int32_t rr, int32_t b)
{
    RL(r) = l; RT_(r) = t; RR(r) = rr; RB(r) = b;
}

void user_view_rect(float *x, float *y, float *w, float *h); /* guest client area in the SDL window */
void user_client_size(int *w, int *h);                       /* guest client size in pixels */
int user_cursor_hidden(void);
void user_key(SDL_Scancode sc, int down);                    /* touchpad.c's buttons */
void user_mouse_button(int b, int down);                     /* 0 left, 1 middle, 2 right */
int user_box_open(void);
int user_keyboard_shown(void);           /* the on-screen keyboard (Android) is up */
void user_keyboard_toggle(void);
void user_keyboard_hide(void);
/* The text box typed in: the focused Edit, not read-only, as client pixels x0, y0, x1, y1
 * (inclusive) of the SDL window's guest. 0 if none. */
int user_text_box(int *r);
/* aim.c: WA's mouse reader, for touch in a match */
int aim_ready(void);                    /* hooked, and a match's camera seen */
int aim_targeting(void);                /* a weapon's cursor is reading the mouse */
void aim_tap(float gx, float gy);       /* put that cursor on the client point gx, gy */
void aim_pan(float dx, float dy);       /* move the camera's target, map pixels */
int aim_click_due(void);                /* the tap's move is in: click now */
int aim_busy(void);
int aim_view_max(int *w, int *h);       /* the match's frame: the largest view */
void aim_view_size(int w, int h);       /* WA lays out its view and HUD for w x h */
int aim_view_zoomed(void);              /* a view smaller than the frame is on */
void aim_match_end(void);               /* out of a match: no camera, no closer view */
int aim_worm_flying(void);               /* a worm on the rope, bungee, parachute or jet pack */
int aim_weapon(void);                    /* the weapon in hand (WA's number), 0 if unknown */
void user_zoom_box(void);               /* opengl.c: a box of WA's is up in a closer view */
void user_restore_later(uint32_t hwnd);                                     /* a box of WA's is up in a match (TOUCH_BOX_*) */
int gl_use_gles(void);                 /* opengl.c: GL calls translated to OpenGL ES 2.0 */

#endif
