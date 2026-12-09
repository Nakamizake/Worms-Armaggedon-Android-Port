/*
 * On-screen buttons for a match on a touch screen (phase 7).
 *
 * WA plays a match with the keyboard: arrows walk and aim, Enter jumps, Backspace jumps
 * high (twice: back flip), Space fires (held: power), Tab picks the next worm, Esc opens
 * the match menu; the right mouse button opens the weapon panel. Each button here is one
 * of those keys, pressed while a finger is on it. Several fingers work at once (walk and
 * jump, aim and fire). A finger that lands outside the buttons is the mouse's
 * (message.c, touch_event).
 *
 * The buttons show while a match is up: WA hides the mouse cursor then and its window is
 * the match size, not the 640x480 frontend. opengl.c draws them over the frame, from an
 * atlas of glyphs drawn here once (no image files). The frontend has one button of its
 * own: the on-screen keyboard (typed names, chat, WA's secret codes), in the corner beside
 * its 640x480 picture.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "user.h"
#include "touchpad.h"
#include "settings.h"

enum { G_LEFT, G_RIGHT, G_UP, G_DOWN, G_FIRE, G_JUMP, G_HIGH, G_WEAPONS, G_MENU, G_NEXT,
       G_STICK, G_KNOB, G_FUSE, G_D1, G_D2, G_D3, G_D4, G_D5, G_TO_DPAD, G_TO_STICK, G_KEYBOARD,
       G_USE, G_LETGO, G_COUNT };

#define CELL 128                              /* atlas cell, pixels */
#define ATLAS_COLS 4
#define ATLAS_W (CELL * ATLAS_COLS)
#define ATLAS_H (CELL * ((G_COUNT + ATLAS_COLS - 1) / ATLAS_COLS))

/* Where a button sits: a corner of the screen, then an offset and a radius in units of
 * U = an eighth of the screen height. */
enum { A_BL, A_BR, A_TL, A_TR };
#define DPAD_X 2.0f
#define DPAD_Y 2.0f
#define DPAD_STEP 1.1f

typedef struct {
    int glyph, anchor;
    float dx, dy, r;
    SDL_Scancode key;                         /* 0: the right mouse button */
    int dpad;                                 /* one of the stick's arrows (touchpad_finger) */
    int show;                                 /* SHOW_*: when it is there */
    /* state */
    int down;
    int lifted;                               /* finger up, key still down until MIN_HOLD_MS */
    Uint64 t_down;
    SDL_FingerID finger;
} Button;

/* When a button is there (besides no box of WA's being up): always in a match; the fuse
 * button with a weapon that has a fuse, and its five seconds while it is open; the switch
 * between thumbstick and arrows while a worm is on the rope, bungee, parachute or jet pack;
 * the keyboard in the frontend only. */
enum { SHOW_MATCH, SHOW_FUSE, SHOW_DIGIT, SHOW_FLY, SHOW_FRONT };

/* WA reads the keys and buttons once a frame: a tap shorter than a frame or two would
 * come and go unseen, so a button stays down at least this long. */
#define MIN_HOLD_MS 90

static Button g_btn[] = {
    { G_LEFT, A_BL, DPAD_X - DPAD_STEP, DPAD_Y, 0.62f, SDL_SCANCODE_LEFT, 1 },
    { G_RIGHT, A_BL, DPAD_X + DPAD_STEP, DPAD_Y, 0.62f, SDL_SCANCODE_RIGHT, 1 },
    { G_UP, A_BL, DPAD_X, DPAD_Y + DPAD_STEP, 0.62f, SDL_SCANCODE_UP, 1 },
    { G_DOWN, A_BL, DPAD_X, DPAD_Y - DPAD_STEP, 0.62f, SDL_SCANCODE_DOWN, 1 },
    { G_FIRE, A_BR, 1.9f, 1.9f, 0.95f, SDL_SCANCODE_SPACE, 0 },
    { G_JUMP, A_BR, 4.0f, 1.0f, 0.6f, SDL_SCANCODE_RETURN, 0 },
    { G_HIGH, A_BR, 4.0f, 2.5f, 0.6f, SDL_SCANCODE_BACKSPACE, 0 },
    { G_WEAPONS, A_BR, 1.9f, 3.9f, 0.6f, SDL_SCANCODE_UNKNOWN, 0 },
    { G_MENU, A_TL, 1.0f, 1.0f, 0.45f, SDL_SCANCODE_ESCAPE, 0 },
    { G_NEXT, A_TR, 1.0f, 1.0f, 0.45f, SDL_SCANCODE_TAB, 0 },
    { G_FUSE, A_BR, 4.0f, 4.0f, 0.5f, SDL_SCANCODE_UNKNOWN, 0, SHOW_FUSE },
    { G_D1, A_BR, 8.6f, 4.0f, 0.42f, SDL_SCANCODE_1, 0, SHOW_DIGIT },
    { G_D2, A_BR, 7.7f, 4.0f, 0.42f, SDL_SCANCODE_2, 0, SHOW_DIGIT },
    { G_D3, A_BR, 6.8f, 4.0f, 0.42f, SDL_SCANCODE_3, 0, SHOW_DIGIT },
    { G_D4, A_BR, 5.9f, 4.0f, 0.42f, SDL_SCANCODE_4, 0, SHOW_DIGIT },
    { G_D5, A_BR, 5.0f, 4.0f, 0.42f, SDL_SCANCODE_5, 0, SHOW_DIGIT },
    { G_TO_DPAD, A_BL, 0.75f, 4.1f, 0.42f, SDL_SCANCODE_UNKNOWN, 0, SHOW_FLY },
    { G_KEYBOARD, A_TR, 1.75f, 0.75f, 0.5f, SDL_SCANCODE_UNKNOWN, 0, SHOW_FRONT },
};
#define N_BTN ((int)SDL_arraysize(g_btn))
static SDL_FingerID g_stick_f;                /* the finger on the arrows (touchpad_finger) */
static int g_stick_on;
static float g_stick_cx, g_stick_cy;          /* the middle its directions count from */
static float g_knob_x, g_knob_y;              /* the finger, for the drawn stick */
/* A worm on the ninja rope, bungee, parachute or jet pack (aim.c): the arrows are drawn as a
 * thumbstick instead, a ring with a knob under the thumb, and its middle is where the thumb
 * lands. The keys are the same (the 8 directions below); those are steered with them.
 * There WA's keys mean other things, and the two buttons show it: Space (fire) lets go of
 * the rope or gets off, Enter (jump) uses the weapon taken meanwhile from the panel (a
 * grenade, dynamite, a sheep... dropped from the rope; WA's update notes). The fuse stays
 * at hand for those. */
static int g_fly;
/* The player's choice for those moments (the switch beside the arrows, kept in the port's
 * settings): the thumbstick (1, the default) or the arrows as always. */
#define TOUCH_KEY "HKEY_CURRENT_USER\\Software\\WAPort\\Touch"
static int g_fly_stick = 1, g_fly_loaded;
static int stick_mode(void) { return g_fly && g_fly_stick; }

/* WA's fuse keys (1-5 seconds) for the weapons that have one: grenade, cluster bomb, banana
 * bomb (WA's weapon numbers 6, 7, 8). The fuse button opens a row of the five; a tap on one
 * presses that key, and WA says the fuse it took. */
static int g_fuse_open;
static int fuse_weapon(int w) { return w >= 6 && w <= 8; }

static float g_ww, g_wh;                      /* the window, in SDL window units */
static int g_shown;
static int g_front;                           /* the 640x480 frontend is up: its keyboard button */
static int g_weapon;                          /* the weapon in hand (aim_weapon) */
static int g_box;                             /* a box of WA's is up (TOUCH_BOX_*): the buttons step aside */
static int g_gw, g_gh;                        /* WA's frame, guest pixels */

static int visible(const Button *b)
{
    if (g_front) return b->show == SHOW_FRONT;
    if (g_box || (b->dpad && stick_mode())) return 0;
    switch (b->show) {
    case SHOW_FRONT: return 0;
    case SHOW_FUSE: return fuse_weapon(g_weapon);
    case SHOW_DIGIT: return g_fuse_open && fuse_weapon(g_weapon);
    case SHOW_FLY: return g_fly;
    }
    return 1;
}

/* WA's small boxes in a match, enlarged: the weapon panel (bottom-right corner of the frame)
 * and the match menu (Esc: at the left, with an "are you sure?" box below it at times).
 * opengl.c finds them in each frame of a match by their borders (touchpad_box_set), so
 * whether one is open and how large it is (the panel's rows vary with the game) come from
 * WA itself. On a phone the box is drawn again, whole and large: the panel at the right of
 * the screen, the menu in the middle. A tap on it is a click on the box itself (message.c
 * moves WA's cursor there). The menu's first line, "Minimise game", is dimmed and takes no
 * taps: a phone has no taskbar to bring the game back from. */
static int g_found;                           /* TOUCH_BOX_* in the last frame, 0 for none */
static int g_brect[4];                        /* its border, frame pixels: x0, y0, x1, y1 inclusive */
static int g_bsub[4], g_bsub_on;              /* the menu's "are you sure?" box, when up */
#define MENU_SUB_H 56                         /* room kept for that box below the menu */
#define MENU_LINE1 19                         /* the menu's first line: border to the line's end */

/* WA opens (and closes) its boxes with a short animation: the border is found every frame
 * but moves and grows, and a copy drawn from it jumps about. A box counts once it has kept
 * still for BOX_STILL frames; then it may move a little (WA's arrow on its border). */
#define BOX_STILL 3
#define BOX_SLACK 4                           /* pixels an edge may move and still be "still" */
static int g_cand_kind, g_cand[4], g_cand_n;  /* what the last frames showed, for how many */
static int g_seen_n, g_unseen_n;              /* frames in a row with a box (still or not), without */
static int g_dim;                             /* the game drawn dimmed: a box up or on its way */
static int g_sub_cand[4], g_sub_n;
#define BOX_GRACE 3                           /* frames a shown box may go unseen */
static int g_miss;

static int rect_near(const int *a, const int *b, int slack)
{
    int i;
    for (i = 0; i < 4; i++)
        if (SDL_abs(a[i] - b[i]) > slack) return 0;
    return 1;
}

void touchpad_box_set(int kind, const int *rect, const int *sub)
{
    int same = kind && kind == g_cand_kind && rect_near(rect, g_cand, BOX_SLACK);
    g_cand_n = same ? g_cand_n + 1 : (kind ? 1 : 0);
    g_seen_n = kind ? g_seen_n + 1 : 0;
    g_unseen_n = kind ? 0 : g_unseen_n + 1;
    /* Dimmed from a box's second frame on, and for 3 frames after the last (one frame of its
     * animation may go unseen). */
    g_dim = g_seen_n >= 2 || (g_dim && g_unseen_n < 3);
    g_cand_kind = kind;
    if (kind) memcpy(g_cand, rect, sizeof(g_cand));
    /* A box shown that is not found at all (WA closes its boxes with an animation, seen as a
     * box that moves: that drops it at once) stays for BOX_GRACE frames: one frame's miss
     * must not blink it (phone test, 2026-12-08). */
    g_miss = kind ? 0 : g_miss + 1;
    if (!kind && g_found && g_miss <= BOX_GRACE) return;
    if (!kind ||(g_cand_n < BOX_STILL && !(g_found == kind && rect_near(rect, g_brect, BOX_SLACK)))) {
        g_found = 0;
        g_bsub_on = 0;
        g_sub_n = 0;
        return;
    }
    g_found = kind;
    memcpy(g_brect, rect, sizeof(g_brect));
    g_sub_n = sub ? (g_sub_n && rect_near(sub, g_sub_cand, BOX_SLACK) ? g_sub_n + 1 : 1) : 0;
    if (sub) memcpy(g_sub_cand, sub, sizeof(g_sub_cand));
    if (g_sub_n >= BOX_STILL || (g_bsub_on && sub && rect_near(sub, g_bsub, BOX_SLACK))) {
        g_bsub_on = 1;
        memcpy(g_bsub, sub, sizeof(g_bsub));
    } else {
        g_bsub_on = 0;
    }
}

int touchpad_box_rect(int *rect)
{
    if (g_found) memcpy(rect, g_brect, sizeof(g_brect));
    return g_found;
}

/* Where the box goes on the screen: its frame area (the menu's with the room below it)
 * at sc window units per frame pixel, top-left at (x0, y0). */
static float box_scale(float *x0, float *y0)
{
    float pw = (float)(g_brect[2] - g_brect[0] + 1), ph = (float)(g_brect[3] - g_brect[1] + 1), sc;
    if (g_found == TOUCH_BOX_PANEL) {
        sc = SDL_min(g_wh * 0.96f / ph, g_ww * 0.5f / pw);
        *x0 = g_ww - pw * sc - g_wh * 0.02f;
        *y0 = (g_wh - ph * sc) * 0.5f;
        return sc;
    }
    ph += MENU_SUB_H;
    sc = SDL_min(g_wh * 0.9f / ph, g_ww * 0.7f / pw);
    *x0 = (g_ww - pw * sc) * 0.5f;
    *y0 = (g_wh - ph * sc) * 0.5f;
    return sc;
}

static void frame_quad(TouchQuad *q, const int *r, float x0, float y0, float sc)
{
    q->x = x0 + (float)(r[0] - g_brect[0]) * sc;
    q->y = y0 + (float)(r[1] - g_brect[1]) * sc;
    q->w = (float)(r[2] - r[0] + 1) * sc;
    q->h = (float)(r[3] - r[1] + 1) * sc;
    q->u0 = (float)r[0] / (float)g_gw;                 /* WA's frame: bottom-up texture */
    q->u1 = (float)(r[2] + 1) / (float)g_gw;
    q->v0 = 1.0f - (float)r[1] / (float)g_gh;
    q->v1 = 1.0f - (float)(r[3] + 1) / (float)g_gh;
    q->alpha = 1.0f;
    q->solid = 0;
}

int touchpad_box_quads(TouchQuad *q, int max)
{
    float x0, y0, sc;
    int n = 0;
    if (!g_box || g_gw <= 0 || g_gh <= 0 || max < 3) return 0;
    sc = box_scale(&x0, &y0);
    frame_quad(&q[n++], g_brect, x0, y0, sc);
    if (g_box == TOUCH_BOX_MENU) {
        q[n] = q[0];                                   /* "Minimise game", dimmed */
        q[n].y = y0 + 2.0f * sc;
        q[n].x += 2.0f * sc;
        q[n].w -= 4.0f * sc;
        q[n].h = (float)(MENU_LINE1 - 2) * sc;
        q[n].alpha = 0.6f;
        q[n].solid = 1;
        n++;
        if (g_bsub_on) frame_quad(&q[n++], g_bsub, x0, y0, sc);
    }
    return n;
}

/* A point on the screen: on the box (frame pixels in gx, gy), on its dimmed line, or not. */
int touchpad_box_hit(float x, float y, int *gx, int *gy)
{
    float x0, y0, sc;
    const int *r = g_brect;
    if (!g_found) return TOUCH_HIT_NONE;
    sc = box_scale(&x0, &y0);
    if (x < x0 || y < y0) return TOUCH_HIT_NONE;
    *gx = g_brect[0] + (int)((x - x0) / sc);
    *gy = g_brect[1] + (int)((y - y0) / sc);
    if (g_found == TOUCH_BOX_MENU && g_bsub_on && *gy > g_brect[3]) r = g_bsub;
    if (*gx < r[0] || *gx > r[2] || *gy < r[1] || *gy > r[3]) return TOUCH_HIT_NONE;
    if (g_found == TOUCH_BOX_MENU && g_bsub_on && r == g_brect) return TOUCH_HIT_OFF;   /* WA waits for an answer */
    if (g_found == TOUCH_BOX_MENU && r == g_brect && *gy < g_brect[1] + MENU_LINE1) return TOUCH_HIT_OFF;
    return TOUCH_HIT_ON;
}

int touchpad_box_sub(int *rect)
{
    if (g_found == TOUCH_BOX_MENU && g_bsub_on) memcpy(rect, g_bsub, sizeof(g_bsub));
    return g_found == TOUCH_BOX_MENU && g_bsub_on;
}

/* The text box typed in, drawn large over the top of the screen while the on-screen keyboard
 * is up in the frontend (the keyboard hides the lower half, WA's chat lines among it): a dark
 * band, then the box's own pixels, at most 3 times the frontend's own scale and within its
 * picture's width. A box already in the top 40% of the screen is left where it is. */
int touchpad_text_quads(TouchQuad *q, int max)
{
    int r[4];
    float vx, vy, vw, vh, vs, bw, bh, sc, x0, y0, pad;
    if (!g_front || max < 2 || g_gw <= 0 || g_gh <= 0 || !user_keyboard_shown() || !user_text_box(r)) return 0;
    user_view_rect(&vx, &vy, &vw, &vh);
    vs = vw / (float)g_gw;
    if (vy + (float)(r[3] + 1) * vs < g_wh * 0.4f) return 0;
    r[0] = SDL_max(r[0] - 2, 0);                         /* a little of what is around it */
    r[1] = SDL_max(r[1] - 2, 0);
    r[2] = SDL_min(r[2] + 2, g_gw - 1);
    r[3] = SDL_min(r[3] + 2, g_gh - 1);
    bw = (float)(r[2] - r[0] + 1);
    bh = (float)(r[3] - r[1] + 1);
    sc = SDL_min(SDL_min(vw * 0.96f / bw, g_wh * 0.22f / bh), vs * 3.0f);
    pad = g_wh * 0.02f;
    x0 = (g_ww - bw * sc) * 0.5f;
    y0 = pad * 2.0f;
    q[0].x = x0 - pad; q[0].y = y0 - pad; q[0].w = bw * sc + pad * 2.0f; q[0].h = bh * sc + pad * 2.0f;
    q[0].u0 = q[0].v0 = 0; q[0].u1 = q[0].v1 = 1;
    q[0].alpha = 0.85f;
    q[0].solid = 1;
    q[1].x = x0; q[1].y = y0; q[1].w = bw * sc; q[1].h = bh * sc;
    q[1].u0 = (float)r[0] / (float)g_gw;                 /* WA's frame: bottom-up texture */
    q[1].u1 = (float)(r[2] + 1) / (float)g_gw;
    q[1].v0 = 1.0f - (float)r[1] / (float)g_gh;
    q[1].v1 = 1.0f - (float)(r[3] + 1) / (float)g_gh;
    q[1].alpha = 1.0f;
    q[1].solid = 0;
    return 2;
}

int touchpad_box_open(void) { return g_box; }
int touchpad_box_seen(void) { return g_cand_kind; }
int touchpad_box_dim(void) { return g_shown && (g_box || g_dim); }
int touchpad_shown(void) { return g_shown; }

/* ------------------------------------------------------------------ */
/* Glyphs                                                              */
/* ------------------------------------------------------------------ */

static int in_tri(float px, float py, float ax, float ay, float bx, float by, float cx, float cy)
{
    float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
    float d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
    float d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
    int neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}

static int near_seg(float px, float py, float ax, float ay, float bx, float by, float t)
{
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float L = vx * vx + vy * vy, k = L > 0 ? (wx * vx + wy * vy) / L : 0;
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    wx = px - (ax + k * vx);
    wy = py - (ay + k * vy);
    return wx * wx + wy * wy <= t * t;
}

/* Is (x, y) in [-1, 1]^2 (y down) part of glyph g's white mark? */
static int glyph_mark(int g, float x, float y)
{
    const float t = 0.09f;
    int i, j;
    switch (g) {
    case G_LEFT: return in_tri(x, y, -0.5f, 0, 0.3f, -0.48f, 0.3f, 0.48f);
    case G_RIGHT: return in_tri(x, y, 0.5f, 0, -0.3f, -0.48f, -0.3f, 0.48f);
    case G_UP: return in_tri(x, y, 0, -0.5f, -0.48f, 0.3f, 0.48f, 0.3f);
    case G_DOWN: return in_tri(x, y, 0, 0.5f, -0.48f, -0.3f, 0.48f, -0.3f);
    case G_FIRE: {
        float r = sqrtf(x * x + y * y);
        return r < 0.2f || (r > 0.42f && r < 0.54f) || ((SDL_fabsf(x) < 0.06f || SDL_fabsf(y) < 0.06f) && r > 0.3f && r < 0.66f);
    }
    case G_JUMP:                              /* an arrow up and forward */
        return near_seg(x, y, -0.42f, 0.42f, 0.2f, -0.2f, t) || in_tri(x, y, 0.45f, -0.45f, 0.0f, -0.36f, 0.36f, 0.0f);
    case G_HIGH:                              /* two chevrons up */
        return near_seg(x, y, -0.4f, 0.0f, 0, -0.4f, t) || near_seg(x, y, 0, -0.4f, 0.4f, 0.0f, t) ||
               near_seg(x, y, -0.4f, 0.4f, 0, 0.0f, t) || near_seg(x, y, 0, 0.0f, 0.4f, 0.4f, t);
    case G_WEAPONS:                           /* a 3x3 grid, like WA's panel */
        for (i = -1; i <= 1; i++)
            for (j = -1; j <= 1; j++)
                if (SDL_fabsf(x - 0.32f * i) < 0.11f && SDL_fabsf(y - 0.32f * j) < 0.11f) return 1;
        return 0;
    case G_MENU:                              /* three bars */
        return near_seg(x, y, -0.38f, -0.3f, 0.38f, -0.3f, t) || near_seg(x, y, -0.38f, 0, 0.38f, 0, t) ||
               near_seg(x, y, -0.38f, 0.3f, 0.38f, 0.3f, t);
    case G_STICK:                             /* four small arrowheads inside the ring */
        return in_tri(x, y, 0, -0.78f, -0.1f, -0.62f, 0.1f, -0.62f) ||
               in_tri(x, y, 0, 0.78f, -0.1f, 0.62f, 0.1f, 0.62f) ||
               in_tri(x, y, -0.78f, 0, -0.62f, -0.1f, -0.62f, 0.1f) ||
               in_tri(x, y, 0.78f, 0, 0.62f, -0.1f, 0.62f, 0.1f);
    case G_KNOB:                              /* a light disc */
        return x * x + y * y < 0.6f * 0.6f;
    case G_FUSE: {                            /* a stopwatch */
        float r = sqrtf(x * x + (y - 0.06f) * (y - 0.06f));
        return (r > 0.38f && r < 0.5f) || (SDL_fabsf(x) < 0.09f && y > -0.66f && y < -0.44f) ||
               near_seg(x, y, 0, 0.06f, 0, -0.22f, 0.07f) || near_seg(x, y, 0, 0.06f, 0.18f, 0.16f, 0.07f);
    }
    case G_D1: case G_D2: case G_D3: case G_D4: case G_D5: {   /* seven segments */
        static const uint8_t seg[5] = { 0x06, 0x5B, 0x4F, 0x66, 0x6D };   /* bits a..g */
        static const float s7[7][4] = {
            { -0.24f, -0.5f, 0.24f, -0.5f }, { 0.24f, -0.5f, 0.24f, 0 }, { 0.24f, 0, 0.24f, 0.5f },
            { -0.24f, 0.5f, 0.24f, 0.5f }, { -0.24f, 0, -0.24f, 0.5f }, { -0.24f, -0.5f, -0.24f, 0 },
            { -0.24f, 0, 0.24f, 0 },
        };
        int k = g - G_D1;
        if (k == 0) return near_seg(x, y, 0.04f, -0.5f, 0.04f, 0.5f, 0.1f) || near_seg(x, y, 0.04f, -0.5f, -0.16f, -0.32f, 0.08f);
        for (i = 0; i < 7; i++)
            if ((seg[k] >> i) & 1 && near_seg(x, y, s7[i][0], s7[i][1], s7[i][2], s7[i][3], 0.1f)) return 1;
        return 0;
    }
    case G_TO_DPAD:                           /* the arrows (switch to them) */
        return in_tri(x, y, 0, -0.56f, -0.2f, -0.24f, 0.2f, -0.24f) ||
               in_tri(x, y, 0, 0.56f, -0.2f, 0.24f, 0.2f, 0.24f) ||
               in_tri(x, y, -0.56f, 0, -0.24f, -0.2f, -0.24f, 0.2f) ||
               in_tri(x, y, 0.56f, 0, 0.24f, -0.2f, 0.24f, 0.2f);
    case G_TO_STICK: {                        /* a ring with a knob (switch to the thumbstick) */
        float r = sqrtf(x * x + y * y);
        return (r > 0.44f && r < 0.54f) || r < 0.24f;
    }
    case G_KEYBOARD:                          /* a keyboard: its outline, two rows of keys, the space bar */
        if (SDL_fabsf(x) < 0.6f && SDL_fabsf(y) < 0.38f && (SDL_fabsf(x) > 0.52f || SDL_fabsf(y) > 0.3f)) return 1;
        for (j = 0; j < 2; j++)
            for (i = -2; i <= 2; i++)
                if (SDL_fabsf(x - 0.19f * i) < 0.065f && SDL_fabsf(y - (-0.15f + 0.15f * j)) < 0.05f) return 1;
        return SDL_fabsf(x) < 0.25f && SDL_fabsf(y - 0.16f) < 0.045f;
    case G_USE: {                             /* a bomb with a lit fuse: use the weapon (Enter) */
        float bx = x + 0.1f, by = y - 0.14f;
        return bx * bx + by * by < 0.34f * 0.34f || near_seg(x, y, 0.1f, -0.16f, 0.26f, -0.4f, 0.06f) ||
               near_seg(x, y, 0.32f, -0.58f, 0.44f, -0.46f, 0.04f) || near_seg(x, y, 0.32f, -0.46f, 0.44f, -0.58f, 0.04f);
    }
    case G_LETGO:                             /* a bar and an arrow down from it: let go (Space) */
        return near_seg(x, y, -0.42f, -0.46f, 0.42f, -0.46f, t) || near_seg(x, y, 0, -0.2f, 0, 0.26f, t) ||
               in_tri(x, y, 0, 0.56f, -0.26f, 0.2f, 0.26f, 0.2f);
    case G_NEXT:                              /* two chevrons forward */
        return near_seg(x, y, -0.42f, -0.36f, -0.06f, 0, t) || near_seg(x, y, -0.06f, 0, -0.42f, 0.36f, t) ||
               near_seg(x, y, 0.06f, -0.36f, 0.42f, 0, t) || near_seg(x, y, 0.42f, 0, 0.06f, 0.36f, t);
    }
    return 0;
}

/* RGBA, premultiplied alpha: a dark disc, a white ring, the white glyph; 4x4 samples. */
const uint8_t *touchpad_atlas(int *w, int *h)
{
    static uint8_t *px;
    int g, x, y, sx, sy;
    *w = ATLAS_W;
    *h = ATLAS_H;
    if (px) return px;
    px = (uint8_t *)calloc((size_t)ATLAS_W * ATLAS_H, 4);
    if (!px) return NULL;
    for (g = 0; g < G_COUNT; g++) {
        int ox = (g % ATLAS_COLS) * CELL, oy = (g / ATLAS_COLS) * CELL;
        for (y = 0; y < CELL; y++)
            for (x = 0; x < CELL; x++) {
                float acc[4] = { 0, 0, 0, 0 };
                uint8_t *p = px + ((size_t)(oy + y) * ATLAS_W + ox + x) * 4;
                for (sy = 0; sy < 4; sy++)
                    for (sx = 0; sx < 4; sx++) {
                        float fx = ((float)x + (sx + 0.5f) / 4.0f) / CELL * 2.0f - 1.0f;
                        float fy = ((float)y + (sy + 0.5f) / 4.0f) / CELL * 2.0f - 1.0f;
                        float r = sqrtf(fx * fx + fy * fy), c[4] = { 0, 0, 0, 0 };
                        if (r < 0.94f) {
                            if (glyph_mark(g, fx, fy) || r > 0.84f) { c[0] = c[1] = c[2] = 0.92f; c[3] = 0.92f; }
                            else { c[0] = 0.05f * 0.55f; c[1] = 0.05f * 0.55f; c[2] = 0.1f * 0.55f; c[3] = 0.55f; }
                        }
                        acc[0] += c[0]; acc[1] += c[1]; acc[2] += c[2]; acc[3] += c[3];
                    }
                p[0] = (uint8_t)(acc[0] / 16.0f * 255.0f + 0.5f);
                p[1] = (uint8_t)(acc[1] / 16.0f * 255.0f + 0.5f);
                p[2] = (uint8_t)(acc[2] / 16.0f * 255.0f + 0.5f);
                p[3] = (uint8_t)(acc[3] / 16.0f * 255.0f + 0.5f);
            }
    }
    return px;
}

/* ------------------------------------------------------------------ */
/* Layout and fingers                                                  */
/* ------------------------------------------------------------------ */

static void centre(const Button *b, float *cx, float *cy, float *r)
{
    float u = g_wh / 8.0f;
    *r = b->r * u;
    *cx = (b->anchor == A_BL || b->anchor == A_TL) ? b->dx * u : g_ww - b->dx * u;
    *cy = (b->anchor == A_TL || b->anchor == A_TR) ? b->dy * u : g_wh - b->dy * u;
}

static void press(Button *b, int down)
{
    b->lifted = 0;
    if (b->down == down) return;
    b->down = down;
    if (down) b->t_down = SDL_GetTicks();
    if (b->show == SHOW_FUSE) {                         /* opens or closes the row */
        if (down) g_fuse_open = !g_fuse_open;
        return;
    }
    if (b->show == SHOW_FRONT) {                        /* the on-screen keyboard, up or down */
        if (down) user_keyboard_toggle();
        return;
    }
    if (b->show == SHOW_FLY) {                          /* thumbstick <-> arrows, kept */
        if (down) {
            uint32_t v;
            g_fly_stick = !g_fly_stick;
            v = (uint32_t)g_fly_stick;
            reg_value_set(TOUCH_KEY, "FlyStick", 4, &v, 4);   /* REG_DWORD */
            touchpad_release_all();
        }
        return;
    }
    if (b->key) user_key(b->key, down);
    else user_mouse_button(2, down);
    if (!down && b->show == SHOW_DIGIT) g_fuse_open = 0;   /* a fuse taken: the row goes */
}

void touchpad_release_all(void)
{
    int i;
    for (i = 0; i < N_BTN; i++)
        if (g_btn[i].show != SHOW_FLY) press(&g_btn[i], 0);
    g_stick_on = 0;
}

/* The button under (x, y), a little more generous than its disc; -1 if none. */
static int hit(float x, float y, int dpad_only)
{
    int i, best = -1;
    float bestd = 0;
    for (i = 0; i < N_BTN; i++) {
        float cx, cy, r, d;
        if ((dpad_only && !g_btn[i].dpad) || !visible(&g_btn[i])) continue;
        centre(&g_btn[i], &cx, &cy, &r);
        d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
        if (d < r * 1.25f && (best < 0 || d < bestd)) { best = i; bestd = d; }
    }
    return best;
}

int touchpad_update(float ww, float wh)
{
    int cw, ch, shown, front;
    user_client_size(&cw, &ch);
    shown = user_cursor_hidden() && !(cw == 640 && ch == 480) && cw > 1;
    g_ww = ww;
    g_wh = wh;
    g_gw = cw;
    g_gh = ch;
    if (!shown && g_shown) touchpad_release_all();
    g_shown = shown;
    front = !shown && cw == 640 && ch == 480;
    if (front != g_front) {
        touchpad_release_all();
        if (!front) user_keyboard_hide();               /* a match: keys are WA's controls again */
    }
    g_front = front;
    g_box = shown ? g_found : 0;
    g_fly = shown && aim_worm_flying();
    g_weapon = shown ? aim_weapon() : 0;
    if (!fuse_weapon(g_weapon)) g_fuse_open = 0;
    if (!g_fly_loaded) {
        uint32_t v = 1, size = 4, type = 0;
        g_fly_loaded = 1;
        if (reg_value_get(TOUCH_KEY, "FlyStick", &type, &v, &size) == 0 && type == 4) g_fly_stick = v != 0;
    }
    for (int i = 0; i < N_BTN; i++)
        if (g_btn[i].lifted && SDL_GetTicks() - g_btn[i].t_down >= MIN_HOLD_MS) press(&g_btn[i], 0);
    return shown || front;
}

/* The four arrows are one stick: a finger on them keeps the arrows of its direction from
 * the middle down, diagonals included (two arrows: the jet pack, the rope, aiming while
 * walking), wherever it slides. Straight directions get the wider share. */
#define STICK_DEAD 0.3f                       /* the middle, in units U: no arrow */

static void stick_centre(float *cx, float *cy, float *reach)
{
    float u = g_wh / 8.0f;
    *cx = DPAD_X * u;
    *cy = g_wh - DPAD_Y * u;
    *reach = (DPAD_STEP + 0.62f * 1.25f) * u;
}

/* Arrows for a point, as bits of the d-pad buttons (0 left, 1 right, 2 up, 3 down). */
static int stick_dir(float x, float y)
{
    /* From 0 degrees (right) counter-clockwise: 60 degrees per straight direction, 30 per
     * diagonal. */
    static const struct { float to; int mask; } dirs[] = {
        { 30, 2 }, { 60, 2 | 4 }, { 120, 4 }, { 150, 1 | 4 }, { 210, 1 }, { 240, 1 | 8 },
        { 300, 8 }, { 330, 2 | 8 }, { 360, 2 },
    };
    float cx, cy, reach, a, dx, dy;
    int i;
    stick_centre(&cx, &cy, &reach);
    if (g_stick_on) { cx = g_stick_cx; cy = g_stick_cy; }
    dx = x - cx;
    dy = y - cy;
    if (sqrtf(dx * dx + dy * dy) < STICK_DEAD * g_wh / 8.0f) return 0;
    a = atan2f(-dy, dx) * 180.0f / 3.14159265f;              /* 0 right, 90 up */
    if (a < 0) a += 360.0f;
    for (i = 0; a >= dirs[i].to && i < (int)SDL_arraysize(dirs) - 1; i++) {}
    return dirs[i].mask;
}

static void stick_apply(SDL_FingerID id, int mask)
{
    int k;
    for (k = 0; k < 4; k++) {
        Button *b = &g_btn[k];
        int want = (mask >> k) & 1;
        if (want && (!b->down || b->lifted)) {
            b->finger = id;
            if (b->lifted) b->lifted = 0;
            else press(b, 1);
        } else if (!want && b->down && !b->lifted) {
            if (SDL_GetTicks() - b->t_down < MIN_HOLD_MS) b->lifted = 1;   /* touchpad_update */
            else press(b, 0);
        }
    }
}

int touchpad_finger(int type, SDL_FingerID id, float x, float y)
{
    int i, j;
    if (!g_shown && !g_front) return 0;
    if (g_stick_on && id == g_stick_f) {
        if (type == SDL_EVENT_FINGER_MOTION && !g_box) {
            g_knob_x = x;
            g_knob_y = y;
            stick_apply(id, stick_dir(x, y));
        } else if (type != SDL_EVENT_FINGER_MOTION) {
            stick_apply(id, 0);
            g_stick_on = 0;
        }
        return 1;
    }
    if (type == SDL_EVENT_FINGER_DOWN && g_shown && !g_stick_on && !g_box) {
        float cx, cy, reach;
        stick_centre(&cx, &cy, &reach);
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= reach * reach) {
            g_stick_on = 1;
            g_stick_f = id;
            g_stick_cx = stick_mode() ? x : cx;       /* the thumbstick: where the thumb lands */
            g_stick_cy = stick_mode() ? y : cy;
            g_knob_x = x;
            g_knob_y = y;
            stick_apply(id, stick_dir(x, y));
            return 1;
        }
    }
    for (i = 0; i < N_BTN; i++)
        if (g_btn[i].down && !g_btn[i].lifted && g_btn[i].finger == id) break;
    if (type == SDL_EVENT_FINGER_DOWN) {
        if (i < N_BTN) return 1;
        j = hit(x, y, 0);
        if (j < 0 || (g_btn[j].down && !g_btn[j].lifted)) return 0;   /* the mouse's finger */
        g_btn[j].finger = id;
        if (g_btn[j].lifted) g_btn[j].lifted = 0;          /* tapped again inside MIN_HOLD_MS */
        else press(&g_btn[j], 1);
        return 1;
    }
    if (i == N_BTN) return 0;
    if (type == SDL_EVENT_FINGER_MOTION) return 1;
    if (SDL_GetTicks() - g_btn[i].t_down < MIN_HOLD_MS) g_btn[i].lifted = 1;   /* touchpad_update */
    else press(&g_btn[i], 0);                               /* up or cancelled */
    return 1;
}

static void glyph_quad(TouchQuad *q, int g, float cx, float cy, float r, float alpha)
{
    q->x = cx - r;
    q->y = cy - r;
    q->w = q->h = 2 * r;
    q->u0 = (float)((g % ATLAS_COLS) * CELL) / ATLAS_W;
    q->v0 = (float)((g / ATLAS_COLS) * CELL) / ATLAS_H;
    q->u1 = q->u0 + (float)CELL / ATLAS_W;
    q->v1 = q->v0 + (float)CELL / ATLAS_H;
    q->alpha = alpha;
    q->solid = 0;
}

int touchpad_quads(TouchQuad *q, int max)
{
    int i, n = 0;
    if (!g_shown && !g_front) return 0;
    if (g_shown && stick_mode() && !g_box && max >= 2) {           /* the thumbstick */
        float cx, cy, reach, u = g_wh / 8.0f, br = 1.35f * u, kr = 0.6f * u, kx, ky, dx, dy, d;
        stick_centre(&cx, &cy, &reach);                 /* (it takes touches over all its reach) */
        if (g_stick_on) { cx = g_stick_cx; cy = g_stick_cy; }
        kx = g_stick_on ? g_knob_x : cx;
        ky = g_stick_on ? g_knob_y : cy;
        dx = kx - cx;
        dy = ky - cy;
        d = sqrtf(dx * dx + dy * dy);
        if (d > br - kr * 0.5f) { kx = cx + dx * (br - kr * 0.5f) / d; ky = cy + dy * (br - kr * 0.5f) / d; }
        glyph_quad(&q[n++], G_STICK, cx, cy, br, g_stick_on ? 0.7f : 0.5f);
        glyph_quad(&q[n++], G_KNOB, kx, ky, kr, g_stick_on ? 0.95f : 0.6f);
    }
    for (i = 0; i < N_BTN && n < max; i++) {
        float cx, cy, r;
        int g = g_btn[i].glyph;
        if (!visible(&g_btn[i])) continue;
        if (g_btn[i].show == SHOW_FLY) g = g_fly_stick ? G_TO_DPAD : G_TO_STICK;   /* what a tap gives */
        if (g_fly && g == G_FIRE) g = G_LETGO;
        if (g_fly && g == G_JUMP) g = G_USE;
        centre(&g_btn[i], &cx, &cy, &r);
        if (g_btn[i].show == SHOW_FRONT && user_keyboard_shown()) { glyph_quad(&q[n++], g, cx, cy, r, 0.9f); continue; }
        glyph_quad(&q[n++], g, cx, cy, r, g_btn[i].down ? 0.9f : 0.5f);
    }
    return n;
}
