/*
 * Touch in a match: aiming with WA's own cursor, and moving the camera.
 *
 * In a match WA adds up the mouse's motion in its input state (WA_INPUT +0x78/+0x7C, from
 * WM_MOUSEMOVE) and its mouse object hands that to whoever reads it each frame (the object's
 * second method, MOUSE_GET). Two kinds of readers matter here:
 * - the camera (return address RET_CAMERA): outside aiming, the motion moves the camera's
 *   target (DDGame +0x8CBC/+0x8CC0, 16.16 map pixels; the camera itself, +0x8CCC/+0x8CD0, is
 *   eased towards it and is the middle of the screen);
 * - the cursor of a weapon that needs a target (teleport, air strike, girder...; RET_CURSOR_*):
 *   the motion moves WA's cursor (DDGame +0x7380/+0x7384, 16.16 map pixels) and the camera
 *   follows it to the screen's edges. Only the local player's turn reads it.
 * So a finger, which knows only where it is on the screen, could not put that cursor
 * somewhere: relative motion from an unknown place.
 *
 * MOUSE_GET's slot in the object's table is a host function that does what WA's does (same
 * results, same side effects) and, on the way, sees who reads:
 * - a reader of the cursor this frame means WA is aiming (aim_targeting);
 * - a tap while aiming (aim_tap) hands the cursor's reader, once, the exact motion from the
 *   cursor to the map point under the finger; a frame later message.c clicks;
 * - a drag (aim_pan) moves the camera's target as the mouse would outside aiming (and sets
 *   the camera's "moved by hand" count as WA does), never the cursor and without a click.
 * The cursor and the camera are the local player's view; what reaches the other players is
 * the click, as from a mouse.
 *
 * The slot is taken only if it holds WA 3.8.1's function (aim_install).
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"

#define MOUSE_GET_SLOT 0x0066A2E8u     /* the mouse object's table, second method */
#define MOUSE_GET      0x0056D2E0u
#define WA_INPUT       0x007A0884u     /* -> +0x78/+0x7C motion this frame, +0x88 buttons */
#define RET_CAMERA     0x005542F7u
#define RET_CURSOR_A   0x0055A2DEu
#define RET_CURSOR_B   0x00559A9Cu
#define DD_MOUSE       0x10u           /* DDGame: the mouse object */
#define DD_CURSOR      0x7380u         /* x, y: 16.16 map pixels */
#define DD_CAM_TARGET  0x8CBCu
#define DD_CAM         0x8CCCu
#define CAM_HAND       0x98u           /* camera task: frames left of "moved by hand" (WA sets 100) */
#define AIM_LIVE_MS    250             /* a cursor reader this recently: aiming */
#define AIM_WAIT_MS    300             /* a tap's move not taken by then: dropped */

static int g_installed;
static uint32_t g_dd;                  /* DDGame, from the camera's reader */
static uint64_t g_cursor_at;           /* when a cursor reader last ran */
static uint32_t g_cursor_reads;
static int g_trace;

enum { AIM_NONE, AIM_MOVE, AIM_MOVED };
static int g_aim;
static int32_t g_aim_x, g_aim_y;       /* the map point to put the cursor on */
static uint64_t g_aim_t;
static uint32_t g_aim_read;            /* g_cursor_reads when the move went out */
static float g_pan_x, g_pan_y;         /* camera motion still to give, map pixels */
static void view_install(void);         /* the closer view (below) */

static int32_t sat_add(int32_t a, int32_t b)
{
    int64_t s = (int64_t)a + b;
    return s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s;
}

static void hk_mouse_get(void)
{
    uint32_t ret = MEM32(g_esp), in = MEM32(WA_INPUT), self = g_ecx, b;
    int32_t dx, dy;
    b = MEM32(in + 0x88);
    dx = (int32_t)MEM32(in + 0x78);
    dy = (int32_t)MEM32(in + 0x7C);
    if (ret == RET_CAMERA) {
        /* The camera reader's caller (0x5542D0) has, above our 3 arguments, its own 4 pushes,
         * 8 bytes of locals and its return address; then its argument, the camera task. */
        uint32_t task = MEM32(g_esp + 0x2Cu), dd = task ? MEM32(task + 0x2Cu) : 0;
        if (dd && MEM32(dd + DD_MOUSE) == self) {
            int px = (int)g_pan_x, py = (int)g_pan_y;
            g_dd = dd;
            if (px || py) {
                g_pan_x -= (float)px;
                g_pan_y -= (float)py;
                MEM32(dd + DD_CAM_TARGET) = (uint32_t)sat_add((int32_t)MEM32(dd + DD_CAM_TARGET), px * 65536);
                MEM32(dd + DD_CAM_TARGET + 4) = (uint32_t)sat_add((int32_t)MEM32(dd + DD_CAM_TARGET + 4), py * 65536);
                MEM32(task + CAM_HAND) = 100;
            }
        }
    } else if (ret == RET_CURSOR_A || ret == RET_CURSOR_B) {
        if (g_trace && SDL_GetTicks() - g_cursor_at >= AIM_LIVE_MS) port_log("[AIM] aiming (%08X)\n", ret);
        g_cursor_at = SDL_GetTicks();
        g_cursor_reads++;
        if (g_aim == AIM_MOVE && g_dd) {
            int32_t cx = (int32_t)MEM32(g_dd + DD_CURSOR) >> 16, cy = (int32_t)MEM32(g_dd + DD_CURSOR + 4) >> 16;
            dx = g_aim_x - cx;
            dy = g_aim_y - cy;
            g_aim = AIM_MOVED;
            g_aim_read = g_cursor_reads;
            if (g_trace) port_log("[AIM] cursor %d,%d -> %d,%d (move %d,%d)\n", cx, cy, g_aim_x, g_aim_y, dx, dy);
        }
    }
    MEM32(ARG(0)) = (uint32_t)dx;
    MEM32(ARG(1)) = (uint32_t)dy;
    g_edx = MEM32(self + 4) & b;
    MEM32(ARG(2)) = g_edx;
    MEM32(self + 4) |= ~b;
    RET(3, ~b);
}

/* The worms of a match (WA 3.8.1's worm task: its own heap block of WORM_SIZE bytes, WORM_VT
 * first), found by a scan of the heap now and then (aim_worm_flying). A worm's state, +0x44:
 * 0x65 waiting, 0x67 its turn, 0x78 on the jet pack, 0x7B on the ninja rope (read from
 * memory while doing those, WA_TRACE_WORM), 0x7C on the bungee and 0x7D under the parachute
 * (from WA's code: it tests 0x7C beside the rope and 0x7D beside the jet pack, where the
 * update notes give the rope and bungee, and the jet pack and parachute, the same rules).
 * Only read, never written: nothing reaches the game. */
#define WORM_VT      0x006644C8u
#define WORM_SIZE    0x41Cu
#define WORM_STATE   0x44u
#define WS_WAITING   0x65u
#define WS_TURN      0x67u
#define WS_JETPACK   0x78u
#define WS_ROPE      0x7Bu
#define WS_BUNGEE    0x7Cu
#define WS_PARACHUTE 0x7Du
#define WORMS_MAX    64
#define WORMS_SCAN_MS 2000
static uint32_t g_worms[WORMS_MAX];
static int g_nworms;
static uint64_t g_worms_at;
/* A turn begins when a waiting worm gets its turn (0x65 -> 0x67) and it is not the worm that
 * had the last one: the worm on its turn passes through 0x65 too, when it lets go of the rope
 * (0x7B -> 0x65 -> 0x67, emulator test 2026-12-08). Counted for aim_weapon. */
static uint32_t g_prev_worm[WORMS_MAX], g_prev_state[WORMS_MAX], g_turn_worm;
static unsigned g_turns;

int aim_worm_flying(void)
{
    uint64_t now = SDL_GetTicks();
    int i, stale = 0, flying = 0;
    if (!aim_ready()) { g_nworms = 0; return 0; }
    if (!g_worms_at || now - g_worms_at >= WORMS_SCAN_MS) {
        g_nworms = guest_heap_find(WORM_VT, WORM_SIZE, g_worms, WORMS_MAX);
        g_worms_at = now;
        if (g_trace) {
            static int last = -1;
            if (g_nworms != last) port_log("[AIM] %d worms\n", g_nworms);
            last = g_nworms;
        }
    }
    if (getenv("WA_TRACE_WORM")) {
        /* Tests: each worm's state changes, and the dwords of its block that change now and
         * then (an offset that changed 12 times is no longer logged: positions, timers). */
        static uint32_t last[WORMS_MAX][WORM_SIZE / 4], seen[WORMS_MAX];
        static uint8_t count[WORM_SIZE / 4];
        for (i = 0; i < g_nworms; i++) {
            uint32_t w = g_worms[i], k;
            if (MEM32(w) != WORM_VT) continue;
            for (k = 1; k < WORM_SIZE / 4; k++) {
                uint32_t v = MEM32(w + 4 * k);
                if (seen[i] == w && v != last[i][k]) {
                    if (k == WORM_STATE / 4)
                        port_log("[WORM] %d state %X -> %X\n", i, last[i][k], v);
                    else if (count[k] < 12 && ++count[k])
                        port_log("[WORM] %d +%X %X -> %X\n", i, 4 * k, last[i][k], v);
                }
                last[i][k] = v;
            }
            seen[i] = w;
        }
    }
    for (i = 0; i < g_nworms; i++) {
        uint32_t w = g_worms[i], s;
        if (MEM32(w) != WORM_VT) { stale = 1; continue; }             /* gone (freed) */
        s = MEM32(w + WORM_STATE);
        if (g_prev_worm[i] == w && g_prev_state[i] == WS_WAITING && s == WS_TURN && w != g_turn_worm) {
            g_turn_worm = w;
            g_turns++;
        }
        g_prev_worm[i] = w;
        g_prev_state[i] = s;
        if (s == WS_ROPE || s == WS_JETPACK || s == WS_BUNGEE || s == WS_PARACHUTE) flying = 1;
    }
    if (stale) g_worms_at = 0;
    return flying;
}

/* The weapon in hand: DDGame +0x548 points to a block (0x208 bytes) whose +0x1BC is the
 * weapon WA's panel last gave (1 bazooka, 6 grenade, 7 cluster bomb, 0x25 ninja rope, 0x3E jet
 * pack...: memory snapshots of those choices). The panel sets it to 0 as it opens, then to the
 * weapon taken. It is not the worm's weapon, though: the next turn begins with another one in
 * hand and the field unchanged (a grenade's fuse button stayed into the next turn, with the
 * bazooka: phone test, 2026-12-08). So it counts from a change of it (a weapon taken) until the
 * next turn begins (aim_worm_flying, which touchpad_update calls first). 0 if unknown. Only
 * read. */
#define DD_WEAPONS     0x548u
#define WEAPONS_SIZE   0x208u
#define WEAPON_SEL     0x1BCu
int aim_weapon(void)
{
    uint32_t w;
    if (!aim_ready()) return 0;
    w = MEM32(g_dd + DD_WEAPONS);
    if (!w || !guest_is_heap_block(w) || guest_msize(w) < WEAPONS_SIZE) return 0;
    if (getenv("WA_TRACE_WEAPON")) {                   /* what changes in that block */
        static uint32_t last[WEAPONS_SIZE / 4], at;
        for (uint32_t i = 0; i < WEAPONS_SIZE / 4; i++) {
            uint32_t v = MEM32(w + 4 * i);
            if (at == w && v != last[i]) port_log("[WEAPON] +%X %X -> %X\n", 4 * i, last[i], v);
            last[i] = v;
        }
        at = w;
    }
    {
        static uint32_t at, sel_last, turns_seen;
        static int taken;
        uint32_t sel = MEM32(w + WEAPON_SEL);
        if (at != w) { at = w; sel_last = sel; turns_seen = g_turns; taken = 0; }   /* a new match */
        if (turns_seen != g_turns) { turns_seen = g_turns; taken = 0; }
        if (sel != sel_last) { sel_last = sel; taken = sel != 0; }
        return taken ? (int)sel : 0;
    }
}

void aim_install(void)
{
    g_trace = getenv("WA_TRACE_AIM") != NULL;
    if (MEM32(MOUSE_GET_SLOT) != MOUSE_GET) {
        port_log("[AIM] not WA 3.8.1's mouse table (%08X): touch aiming off\n", MEM32(MOUSE_GET_SLOT));
        return;
    }
    MEM32(MOUSE_GET_SLOT) = bridge_for_host(hk_mouse_get, "WA mouse read", 3);
    g_installed = 1;
    view_install();
}

int aim_ready(void) { return g_installed && g_dd; }

int aim_targeting(void) { return aim_ready() && SDL_GetTicks() - g_cursor_at < AIM_LIVE_MS; }

/* Map pixels under a point of the guest's client area (gx, gy). */
static void client_to_map(float gx, float gy, int32_t *mx, int32_t *my)
{
    int cw = 1, ch = 1;
    user_client_size(&cw, &ch);
    *mx = (int32_t)SDL_floorf((float)(int32_t)MEM32(g_dd + DD_CAM) / 65536.0f + gx - (float)cw / 2.0f);
    *my = (int32_t)SDL_floorf((float)(int32_t)MEM32(g_dd + DD_CAM + 4) / 65536.0f + gy - (float)ch / 2.0f);
}

void aim_tap(float gx, float gy)
{
    if (!aim_ready()) return;
    client_to_map(gx, gy, &g_aim_x, &g_aim_y);
    g_aim = AIM_MOVE;
    g_aim_t = SDL_GetTicks();
    if (g_trace) port_log("[AIM] tap at %.0f,%.0f -> map %d,%d\n", gx, gy, g_aim_x, g_aim_y);
}

void aim_pan(float dx, float dy)
{
    g_pan_x += dx;
    g_pan_y += dy;
}

int aim_click_due(void)
{
    if (g_aim == AIM_MOVE && SDL_GetTicks() - g_aim_t > AIM_WAIT_MS) g_aim = AIM_NONE;   /* aiming ended */
    if (g_aim != AIM_MOVED) return 0;
    if (g_cursor_reads == g_aim_read) {                                 /* not yet a frame later */
        if (SDL_GetTicks() - g_aim_t > AIM_WAIT_MS) g_aim = AIM_NONE;
        return 0;
    }
    g_aim = AIM_NONE;
    return 1;
}

int aim_busy(void) { return g_aim != AIM_NONE; }

/*
 * A closer view (pinch zoom, message.c). WA's display object (DDGame +4) is made for the
 * window's size when a match starts: a frame of that size, which WA lays out each frame from
 * what the object answers for its size (GetSize: the camera's view, the HUD at the edges),
 * drawing around an origin and inside a clip rectangle it sets from that size. A few things
 * keep their place on the frame from the match's start (the team bars).
 *
 * So a closer view keeps the frame and its middle: the object answers a smaller size, and
 * the origin and clip rectangle WA sets go to the middle of the frame (by half the
 * difference), where the view and its HUD are drawn and the things that kept their place
 * still are. The window is that size too, and opengl.c shows the frame's middle in it.
 */
#define DD_DISPLAY     0x4u
#define DISP_SIZE      0x3548u         /* the frame: w, h */
#define DISP_GET_SIZE  0x0056A460u     /* its methods, and their slots in its table */
#define DISP_SET_ORIGIN 0x0056CC40u
#define DISP_SET_CLIP  0x0056CC60u
#define SLOT_GET_SIZE  0x0066A21Cu
#define SLOT_SET_ORIGIN 0x0066A284u
#define SLOT_SET_CLIP  0x0066A288u
static int g_view_hooked;
static uint32_t g_view_disp;           /* the display shown closer (0: none) */
static int g_view_w, g_view_h;

/* The display self, shown closer: the offset of its view in the frame. */
static int view_offset(uint32_t self, int32_t *ox, int32_t *oy)
{
    if (!g_view_disp || self != g_view_disp) return 0;
    *ox = ((int32_t)MEM32(self + DISP_SIZE) - g_view_w) / 2;
    *oy = ((int32_t)MEM32(self + DISP_SIZE + 4) - g_view_h) / 2;
    return *ox >= 0 && *oy >= 0;
}

static void hk_get_size(void)          /* thiscall (int *w, int *h) */
{
    uint32_t self = g_ecx, pw = ARG(0), ph = ARG(1);
    int32_t ox, oy, w = (int32_t)MEM32(self + DISP_SIZE), h = (int32_t)MEM32(self + DISP_SIZE + 4);
    if (view_offset(self, &ox, &oy)) { w = g_view_w; h = g_view_h; }
    MEM32(pw) = (uint32_t)w;
    MEM32(ph) = (uint32_t)h;
    g_edx = pw;
    g_ecx = ph;
    RET(2, (uint32_t)h);
}

static void hk_set_origin(void)        /* thiscall (x, y), 16.16 */
{
    uint32_t self = g_ecx, a[2] = { ARG(0), ARG(1) };
    int32_t ox, oy;
    if (view_offset(self, &ox, &oy)) { a[0] += (uint32_t)ox << 16; a[1] += (uint32_t)oy << 16; }
    g_ecx = self;
    guest_call(DISP_SET_ORIGIN, 2, a);
    g_esp += 4u + 8u;
}

static void hk_set_clip(void)          /* thiscall (x0, y0, x1, y1), 16.16 */
{
    uint32_t self = g_ecx, a[4] = { ARG(0), ARG(1), ARG(2), ARG(3) };
    int32_t ox, oy;
    if (view_offset(self, &ox, &oy)) {
        a[0] += (uint32_t)ox << 16; a[1] += (uint32_t)oy << 16;
        a[2] += (uint32_t)ox << 16; a[3] += (uint32_t)oy << 16;
    }
    g_ecx = self;
    guest_call(DISP_SET_CLIP, 4, a);
    g_esp += 4u + 16u;
}

static void view_install(void)
{
    if (MEM32(SLOT_GET_SIZE) != DISP_GET_SIZE || MEM32(SLOT_SET_ORIGIN) != DISP_SET_ORIGIN ||
        MEM32(SLOT_SET_CLIP) != DISP_SET_CLIP) {
        port_log("[AIM] not WA 3.8.1's display table: pinch zoom off\n");
        return;
    }
    MEM32(SLOT_GET_SIZE) = bridge_for_host(hk_get_size, "WA display size", 2);
    MEM32(SLOT_SET_ORIGIN) = bridge_for_host(hk_set_origin, "WA display origin", 2);
    MEM32(SLOT_SET_CLIP) = bridge_for_host(hk_set_clip, "WA display clip", 4);
    g_view_hooked = 1;
}

static uint32_t view_display(void)
{
    uint32_t d;
    if (!g_view_hooked || !aim_ready() || !(d = MEM32(g_dd + DD_DISPLAY))) return 0;
    return (int32_t)MEM32(d + DISP_SIZE) > 0 && (int32_t)MEM32(d + DISP_SIZE + 4) > 0 ? d : 0;
}

int aim_view_zoomed(void) { return g_view_disp && view_display() == g_view_disp; }

void aim_match_end(void)
{
    g_view_disp = 0;
    g_dd = 0;
    g_nworms = 0;
    g_worms_at = 0;
}

int aim_view_max(int *w, int *h)
{
    uint32_t d = view_display();
    if (!d) return 0;
    *w = (int)MEM32(d + DISP_SIZE);
    *h = (int)MEM32(d + DISP_SIZE + 4);
    return 1;
}

void aim_view_size(int w, int h)
{
    uint32_t d = view_display();
    if (!d) return;
    if (w >= (int)MEM32(d + DISP_SIZE) && h >= (int)MEM32(d + DISP_SIZE + 4)) {
        g_view_disp = 0;                                    /* the whole frame */
        return;
    }
    g_view_w = SDL_min(w, (int)MEM32(d + DISP_SIZE));
    g_view_h = SDL_min(h, (int)MEM32(d + DISP_SIZE + 4));
    g_view_disp = d;
}
