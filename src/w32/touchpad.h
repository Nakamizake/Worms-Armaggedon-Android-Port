/* On-screen buttons for a match on a touch screen: touchpad.c. */
#pragma once
#include <stdint.h>
#include <SDL3/SDL.h>

/* A button to draw: window rectangle (SDL window units, top-down), atlas UVs, opacity. */
/* solid: a plain black quad (alpha its darkness), no texture. */
typedef struct { float x, y, w, h, u0, v0, u1, v1, alpha; int solid; } TouchQuad;

/* Called once per frame with the window size; 1 while the buttons are up (a match). */
int touchpad_update(float ww, float wh);
/* A finger event in window units: 1 if a button took it (else it is the mouse's). */
int touchpad_finger(int type, SDL_FingerID id, float x, float y);
void touchpad_release_all(void);
int touchpad_quads(TouchQuad *q, int max);
/* WA's boxes in a match: the weapon panel and the match menu (with the menu's "are you
 * sure?" box when it is up). opengl.c looks for them in each frame of a match
 * (touchpad_shown) and reports one (borders as frame pixels x0, y0, x1, y1 inclusive) or
 * none (kind 0). While one is up it is drawn large: up to 3 quads, the frame's own ones with
 * UVs in WA's frame texture (0 when none is up); a point on the screen as frame pixels. */
enum { TOUCH_BOX_PANEL = 1, TOUCH_BOX_MENU = 2 };
enum { TOUCH_HIT_NONE, TOUCH_HIT_ON, TOUCH_HIT_OFF };      /* OFF: on a line that takes no taps */
int touchpad_shown(void);
void touchpad_box_set(int kind, const int *rect, const int *sub);
int touchpad_box_rect(int *rect);
int touchpad_box_sub(int *rect);
int touchpad_box_open(void);
int touchpad_box_seen(void);             /* a box in this frame, still or not (TOUCH_BOX_*) */
int touchpad_box_dim(void);              /* the game is drawn dimmed: a box up or on its way */
int touchpad_box_quads(TouchQuad *q, int max);
int touchpad_box_hit(float x, float y, int *gx, int *gy);
/* The text box typed in, large above the on-screen keyboard (frontend): 2 quads or 0, the
 * second with UVs in WA's frame texture. */
int touchpad_text_quads(TouchQuad *q, int max);
/* The glyph atlas: RGBA, premultiplied alpha. */
const uint8_t *touchpad_atlas(int *w, int *h);
