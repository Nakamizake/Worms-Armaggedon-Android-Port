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
/* The glyph atlas: RGBA, premultiplied alpha. */
const uint8_t *touchpad_atlas(int *w, int *h);
