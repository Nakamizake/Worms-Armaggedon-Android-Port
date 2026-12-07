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
 * atlas of glyphs drawn here once (no image files).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "user.h"
#include "touchpad.h"

enum { G_LEFT, G_RIGHT, G_UP, G_DOWN, G_FIRE, G_JUMP, G_HIGH, G_WEAPONS, G_MENU, G_NEXT, G_COUNT };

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
    int dpad;                                 /* a finger can slide between these */
    /* state */
    int down;
    int lifted;                               /* finger up, key still down until MIN_HOLD_MS */
    Uint64 t_down;
    SDL_FingerID finger;
} Button;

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
};
#define N_BTN ((int)SDL_arraysize(g_btn))

static float g_ww, g_wh;                      /* the window, in SDL window units */
static int g_shown;
static int g_panel;                           /* the weapon panel is up: the buttons step aside */
static int g_gw, g_gh;                        /* WA's frame, guest pixels */

static int visible(const Button *b) { (void)b; return !g_panel; }

/* The weapon panel, enlarged. WA draws it small at the frame's bottom-right corner;
 * opengl.c finds it in each frame of a match (its grey border, touchpad_panel_set), so
 * whether it is open and how tall it is (rows and the bottom line vary with the game)
 * come from WA itself. On a phone it is drawn again at the right of the screen, whole,
 * as large as the screen's height allows; a tap on it is a click on the panel itself
 * (message.c moves WA's cursor there). */
static int g_found;                           /* the panel is in the last frame */
static int g_prect[4];                        /* its border, frame pixels: x0, y0, x1, y1 inclusive */

void touchpad_panel_set(int found, const int *rect)
{
    g_found = found;
    if (found) memcpy(g_prect, rect, sizeof(g_prect));
}

int touchpad_panel_rect(int *rect)
{
    if (!g_found) return 0;
    memcpy(rect, g_prect, sizeof(g_prect));
    return 1;
}

static float panel_scale(float *x0, float *y0)
{
    float pw = (float)(g_prect[2] - g_prect[0] + 1), ph = (float)(g_prect[3] - g_prect[1] + 1);
    float sc = SDL_min(g_wh * 0.96f / ph, g_ww * 0.5f / pw);
    *x0 = g_ww - pw * sc - g_wh * 0.02f;
    *y0 = (g_wh - ph * sc) * 0.5f;
    return sc;
}

int touchpad_panel_quads(TouchQuad *q)
{
    float x0, y0, sc;
    if (!g_panel || g_gw <= 0 || g_gh <= 0) return 0;
    sc = panel_scale(&x0, &y0);
    q->x = x0;
    q->y = y0;
    q->w = (float)(g_prect[2] - g_prect[0] + 1) * sc;
    q->h = (float)(g_prect[3] - g_prect[1] + 1) * sc;
    q->u0 = (float)g_prect[0] / (float)g_gw;          /* WA's frame: bottom-up texture */
    q->u1 = (float)(g_prect[2] + 1) / (float)g_gw;
    q->v0 = 1.0f - (float)g_prect[1] / (float)g_gh;
    q->v1 = 1.0f - (float)(g_prect[3] + 1) / (float)g_gh;
    q->alpha = 1.0f;
    return 1;
}

int touchpad_panel_hit(float x, float y, int *gx, int *gy)
{
    float x0, y0, sc;
    if (!g_found) return 0;
    sc = panel_scale(&x0, &y0);
    if (x < x0 || y < y0) return 0;
    *gx = g_prect[0] + (int)((x - x0) / sc);
    *gy = g_prect[1] + (int)((y - y0) / sc);
    return *gx <= g_prect[2] && *gy <= g_prect[3];
}

int touchpad_panel_open(void) { return g_panel; }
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
    if (b->key) user_key(b->key, down);
    else user_mouse_button(2, down);
}

void touchpad_release_all(void)
{
    int i;
    for (i = 0; i < N_BTN; i++) press(&g_btn[i], 0);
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
    int cw, ch, shown;
    user_client_size(&cw, &ch);
    shown = user_cursor_hidden() && !(cw == 640 && ch == 480) && cw > 1;
    g_ww = ww;
    g_wh = wh;
    g_gw = cw;
    g_gh = ch;
    if (!shown && g_shown) touchpad_release_all();
    g_shown = shown;
    g_panel = shown && g_found;
    for (int i = 0; i < N_BTN; i++)
        if (g_btn[i].lifted && SDL_GetTicks() - g_btn[i].t_down >= MIN_HOLD_MS) press(&g_btn[i], 0);
    return shown;
}

int touchpad_finger(int type, SDL_FingerID id, float x, float y)
{
    int i, j;
    if (!g_shown) return 0;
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
    if (type == SDL_EVENT_FINGER_MOTION) {
        if (g_btn[i].dpad) {                                /* slide from one arrow to another */
            j = hit(x, y, 1);
            if (j >= 0 && j != i && (!g_btn[j].down || g_btn[j].lifted)) {
                press(&g_btn[i], 0);
                g_btn[j].finger = id;
                press(&g_btn[j], 1);
            }
        }
        return 1;
    }
    if (SDL_GetTicks() - g_btn[i].t_down < MIN_HOLD_MS) g_btn[i].lifted = 1;   /* touchpad_update */
    else press(&g_btn[i], 0);                               /* up or cancelled */
    return 1;
}

int touchpad_quads(TouchQuad *q, int max)
{
    int i, n = 0;
    if (!g_shown) return 0;
    for (i = 0; i < N_BTN && n < max; i++) {
        float cx, cy, r;
        int g = g_btn[i].glyph;
        if (!visible(&g_btn[i])) continue;
        centre(&g_btn[i], &cx, &cy, &r);
        q[n].x = cx - r;
        q[n].y = cy - r;
        q[n].w = q[n].h = 2 * r;
        q[n].u0 = (float)((g % ATLAS_COLS) * CELL) / ATLAS_W;
        q[n].v0 = (float)((g / ATLAS_COLS) * CELL) / ATLAS_H;
        q[n].u1 = q[n].u0 + (float)CELL / ATLAS_W;
        q[n].v1 = q[n].v0 + (float)CELL / ATLAS_H;
        q[n].alpha = g_btn[i].down ? 0.9f : 0.5f;
        n++;
    }
    return n;
}
