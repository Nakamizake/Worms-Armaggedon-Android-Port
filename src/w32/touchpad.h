/* On-screen buttons for a match on a touch screen: touchpad.c. */
#pragma once
#include <stdint.h>
#include <SDL3/SDL.h>

/* A button to draw: window rectangle (SDL window units, top-down), atlas UVs, opacity. */
typedef struct { float x, y, w, h, u0, v0, u1, v1, alpha; } TouchQuad;

/* Called once per frame with the window size; 1 while the buttons are up (a match). */
int touchpad_update(float ww, float wh);
/* A finger event in window units: 1 if a button took it (else it is the mouse's). */
int touchpad_finger(int type, SDL_FingerID id, float x, float y);
void touchpad_release_all(void);
int touchpad_quads(TouchQuad *q, int max);
/* The weapon panel. opengl.c looks for it in each frame of a match (touchpad_shown) and
 * reports its border (frame pixels x0, y0, x1, y1 inclusive) or its absence. While it is
 * up it is drawn large: 1 quad whose UVs are in WA's frame texture (0 when closed); a
 * point on it as frame pixels (1) or not on it (0). */
int touchpad_shown(void);
void touchpad_panel_set(int found, const int *rect);
int touchpad_panel_rect(int *rect);
int touchpad_panel_open(void);
int touchpad_panel_quads(TouchQuad *q);
int touchpad_panel_hit(float x, float y, int *gx, int *gy);
/* The glyph atlas: RGBA, premultiplied alpha. */
const uint8_t *touchpad_atlas(int *w, int *h);
