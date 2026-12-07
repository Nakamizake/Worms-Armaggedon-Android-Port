/*
 * USER32: dialogs from templates and the standard controls.
 *
 * WA draws its whole interface itself (8-bit frame through OpenGL), so the
 * controls here keep state and send the notifications; they never paint.
 * Window procedures of our classes are host functions reached through bridges,
 * so MFC can subclass them like real ones (CallWindowProc on the old proc).
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"
#include "gdi.h"

#define DWL_MSGRESULT 0
#define DWL_DLGPROC   4
#define DWL_USER      8
#define DLGWINDOWEXTRA 30

#define DS_SETFONT   0x40u
#define DS_CENTER    0x800u
#define DS_CONTROL   0x400u

#define WM_DRAWITEM  0x002Bu
#define WM_MEASUREITEM 0x002Cu
#define WM_CTLCOLORFIRST 0x0132u
#define WM_CTLCOLORLAST  0x0138u
#define DM_GETDEFID  0x0400u
#define DM_SETDEFID  0x0401u

#define DLGC_WANTARROWS 0x0001u
#define DLGC_WANTTAB    0x0002u
#define DLGC_WANTALLKEYS 0x0004u
#define DLGC_WANTMESSAGE 0x0004u
#define DLGC_HASSETSEL  0x0008u
#define DLGC_DEFPUSHBUTTON 0x0010u
#define DLGC_UNDEFPUSHBUTTON 0x0020u
#define DLGC_RADIOBUTTON 0x0040u
#define DLGC_WANTCHARS  0x0080u
#define DLGC_STATIC     0x0100u
#define DLGC_BUTTON     0x2000u

/* ------------------------------------------------------------------ */
/* Control state                                                       */
/* ------------------------------------------------------------------ */

typedef struct { char *text; uint32_t data; int sel; } Item;

typedef struct {
    /* buttons */
    int check, pushed;
    uint32_t image;
    /* list boxes and combo boxes */
    Item *items;
    int nitems, cap, cur, top, item_h, dropped;
    /* edits */
    int sel_start, sel_end, limit, modified, readonly;
    uint32_t pwchar;
    /* scroll bars */
    int pos, min, max, page;
    /* dialogs */
    int bux, buy;
    uint32_t saved_focus, defid;
} Ctl;

static Ctl *ctl_of(Wnd *w)
{
    if (!w->ctl) {
        Ctl *c = (Ctl *)SDL_calloc(1, sizeof(Ctl));
        c->cur = -1;
        c->item_h = 16;
        c->limit = 30000;
        c->max = 100;
        c->bux = 6;
        c->buy = 13;
        c->defid = 1;
        w->ctl = c;
    }
    return (Ctl *)w->ctl;
}

static void notify(Wnd *w, uint32_t code)
{
    uint32_t parent = (w->style & WS_CHILD) ? w->parent : w->owner;
    if (wnd_get(parent)) send_message(parent, WM_COMMAND, (w->id & 0xFFFF) | (code << 16), w->hwnd);
}

static void set_text(Wnd *w, const char *s)
{
    snprintf(w->text, sizeof(w->text), "%s", s ? s : "");
}

/* ------------------------------------------------------------------ */
/* Item lists (ListBox, ComboBox)                                      */
/* ------------------------------------------------------------------ */

static int has_strings(Wnd *w, int combo)
{
    /* Owner-drawn lists without HASSTRINGS keep the lParam as data. */
    uint32_t od = combo ? 0x30u : 0x30u, hs = combo ? 0x200u : 0x40u;
    return !(w->style & od) || (w->style & hs);
}

static int item_insert(Wnd *w, int at, uint32_t lp, int combo, int sorted)
{
    Ctl *c = ctl_of(w);
    int strings = has_strings(w, combo);
    const char *s = strings && lp ? GSTR(lp) : "";
    if (c->nitems == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 16;
        c->items = (Item *)SDL_realloc(c->items, sizeof(Item) * (size_t)c->cap);
    }
    if (sorted && strings) {
        for (at = 0; at < c->nitems; at++)
            if (SDL_strcasecmp(c->items[at].text, s) > 0) break;
    } else if (at < 0 || at > c->nitems) {
        at = c->nitems;
    }
    memmove(c->items + at + 1, c->items + at, sizeof(Item) * (size_t)(c->nitems - at));
    c->items[at].text = SDL_strdup(s);
    c->items[at].data = strings ? 0 : lp;
    c->items[at].sel = 0;
    c->nitems++;
    if (c->cur >= at) c->cur++;
    return at;
}

static int item_delete(Wnd *w, int i)
{
    Ctl *c = ctl_of(w);
    if (i < 0 || i >= c->nitems) return -1;
    SDL_free(c->items[i].text);
    memmove(c->items + i, c->items + i + 1, sizeof(Item) * (size_t)(c->nitems - i - 1));
    c->nitems--;
    if (c->cur == i) c->cur = -1;
    else if (c->cur > i) c->cur--;
    return c->nitems;
}

static void items_clear(Wnd *w)
{
    Ctl *c = ctl_of(w);
    int i;
    for (i = 0; i < c->nitems; i++) SDL_free(c->items[i].text);
    c->nitems = 0;
    c->cur = -1;
    c->top = 0;
}

static int item_find(Wnd *w, int after, uint32_t lp, int exact)
{
    Ctl *c = ctl_of(w);
    const char *s = lp ? GSTR(lp) : "";
    size_t L = strlen(s);
    int n = c->nitems, k;
    if (!n) return -1;
    for (k = 1; k <= n; k++) {
        int i = (after + k) % n;
        if (i < 0) i += n;
        if (exact ? !SDL_strcasecmp(c->items[i].text, s) : !SDL_strncasecmp(c->items[i].text, s, L))
            return i;
    }
    return -1;
}

static uint32_t item_text(Wnd *w, int i, uint32_t out)
{
    Ctl *c = ctl_of(w);
    size_t L;
    if (i < 0 || i >= c->nitems) return 0xFFFFFFFFu;
    if (!has_strings(w, 0) && !(w->cls && !SDL_strcasecmp(w->cls->name, "ComboBox"))) {
        MEM32(out) = c->items[i].data;
        return 4;
    }
    L = strlen(c->items[i].text);
    memcpy(G2H(out), c->items[i].text, L + 1);
    return (uint32_t)L;
}

/* ------------------------------------------------------------------ */
/* Button                                                              */
/* ------------------------------------------------------------------ */

static uint32_t btn_type(Wnd *w) { return w->style & 0x0Fu; }

static void btn_click(Wnd *w)
{
    Ctl *c = ctl_of(w);
    uint32_t t = btn_type(w);
    if (t == 3 || t == 6) c->check = t == 6 ? (c->check + 1) % 3 : !c->check;   /* AUTOCHECKBOX, AUTO3STATE */
    if (t == 9) {                                                          /* AUTORADIOBUTTON */
        uint32_t h;
        Wnd *p = wnd_get(w->parent);
        if (p)
            for (h = p->first_child; h; h = wnd_get(h)->next_sibling) {
                Wnd *s = wnd_get(h);
                if (s != w && s->cls == w->cls && btn_type(s) == 9 && s->ctl) ((Ctl *)s->ctl)->check = 0;
            }
        c->check = 1;
    }
    notify(w, 0);                                                          /* BN_CLICKED */
}

static void w_button_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    switch (msg) {
    case 0x00F0: RET(4, (uint32_t)c->check);                               /* BM_GETCHECK */
    case 0x00F1: c->check = (int)wp; RET(4, 0);                            /* BM_SETCHECK */
    case 0x00F2: RET(4, (uint32_t)c->check | (c->pushed ? 4u : 0u) | (g_focus == h ? 8u : 0u));
    case 0x00F3: c->pushed = wp != 0; RET(4, 0);                           /* BM_SETSTATE */
    case 0x00F4: w->style = (w->style & ~0xFFFFu) | (wp & 0xFFFFu); RET(4, 0);
    case 0x00F5: btn_click(w); RET(4, 0);                                  /* BM_CLICK */
    case 0x00F6: RET(4, c->image);                                         /* BM_GETIMAGE */
    case 0x00F7: { uint32_t o = c->image; c->image = lp; RET(4, o); }      /* BM_SETIMAGE */
    case WM_GETDLGCODE: {
        uint32_t t = btn_type(w);
        if (t == 1) RET(4, DLGC_BUTTON | DLGC_DEFPUSHBUTTON);
        if (t == 0) RET(4, DLGC_BUTTON | DLGC_UNDEFPUSHBUTTON);
        if (t == 4 || t == 9) RET(4, DLGC_BUTTON | DLGC_RADIOBUTTON);
        if (t == 7) RET(4, DLGC_STATIC);
        RET(4, DLGC_BUTTON);
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (btn_type(w) == 7) break;
        c->pushed = 1;
        set_focus(h);
        g_capture = h;
        RET(4, 0);
    case WM_LBUTTONUP:
        if (g_capture == h) g_capture = 0;
        if (c->pushed) {
            int x = (int16_t)(lp & 0xFFFF), y = (int16_t)(lp >> 16);
            c->pushed = 0;
            if (x >= 0 && y >= 0 && x < w->w && y < w->h) btn_click(w);
        }
        RET(4, 0);
    case WM_KEYUP:
        if (wp == 0x20) { btn_click(w); RET(4, 0); }
        break;
    case WM_SETFOCUS: notify(w, 6); break;                                 /* BN_SETFOCUS (if BS_NOTIFY) */
    case WM_KILLFOCUS: c->pushed = 0; break;
    case WM_NCHITTEST:
        if (btn_type(w) == 7) RET(4, 0xFFFFFFFFu);                         /* group box: HTTRANSPARENT */
        break;
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* Static                                                              */
/* ------------------------------------------------------------------ */

static void w_static_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    switch (msg) {
    case 0x0170: case 0x0172: { uint32_t o = c->image; c->image = msg == 0x0170 ? wp : lp; RET(4, o); }  /* STM_SETICON/IMAGE */
    case 0x0171: case 0x0173: RET(4, c->image);
    case WM_GETDLGCODE: RET(4, DLGC_STATIC);
    case WM_NCHITTEST: RET(4, (w->style & 0x100u) ? 1u : 0xFFFFFFFFu);    /* SS_NOTIFY or transparent */
    case WM_LBUTTONDOWN: if (w->style & 0x100u) notify(w, 0); RET(4, 0);  /* STN_CLICKED */
    case WM_LBUTTONDBLCLK: if (w->style & 0x100u) notify(w, 1); RET(4, 0);
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* Edit                                                                */
/* ------------------------------------------------------------------ */

static void edit_replace(Wnd *w, const char *s, int user)
{
    Ctl *c = ctl_of(w);
    int L = (int)strlen(w->text), a = SDL_min(c->sel_start, c->sel_end), b = SDL_max(c->sel_start, c->sel_end);
    int ins = (int)strlen(s);
    char tmp[512];
    if (a < 0) a = 0;
    if (b > L) b = L;
    if (a > L) a = L;
    if (user && L - (b - a) + ins > c->limit) ins = SDL_max(0, c->limit - (L - (b - a)));
    if (L - (b - a) + ins > (int)sizeof(tmp) - 1) ins = (int)sizeof(tmp) - 1 - (L - (b - a));
    if (ins < 0) ins = 0;
    memcpy(tmp, w->text, (size_t)a);
    memcpy(tmp + a, s, (size_t)ins);
    memcpy(tmp + a + ins, w->text + b, (size_t)(L - b));
    tmp[L - (b - a) + ins] = 0;
    memcpy(w->text, tmp, strlen(tmp) + 1);
    c->sel_start = c->sel_end = a + ins;
    c->modified = 1;
}

static void w_edit_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    int L;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    L = (int)strlen(w->text);
    switch (msg) {
    case WM_SETTEXT:
        set_text(w, lp ? GSTR(lp) : "");
        c->sel_start = c->sel_end = 0;
        c->modified = 0;
        notify(w, 0x300);                                                  /* EN_CHANGE */
        RET(4, 1);
    case 0x00B0:                                                           /* EM_GETSEL */
        if (wp) MEM32(wp) = (uint32_t)c->sel_start;
        if (lp) MEM32(lp) = (uint32_t)c->sel_end;
        RET(4, (uint32_t)(c->sel_start & 0xFFFF) | ((uint32_t)c->sel_end << 16));
    case 0x00B1: {                                                         /* EM_SETSEL */
        int a = (int)wp, b = (int)lp;
        if (a < 0) { c->sel_start = c->sel_end = L; RET(4, 1); }
        if (b < 0 || b > L) b = L;
        if (a > L) a = L;
        c->sel_start = a;
        c->sel_end = b;
        RET(4, 1);
    }
    case 0x00C2: edit_replace(w, lp ? GSTR(lp) : "", 0); notify(w, 0x300); RET(4, 0);   /* EM_REPLACESEL */
    case 0x00C5: c->limit = wp ? (int)wp : 30000; RET(4, 0);              /* EM_LIMITTEXT */
    case 0x00D5: RET(4, (uint32_t)c->limit);                               /* EM_GETLIMITTEXT */
    case 0x00B8: RET(4, (uint32_t)c->modified);                            /* EM_GETMODIFY */
    case 0x00B9: c->modified = wp != 0; RET(4, 0);                         /* EM_SETMODIFY */
    case 0x00CF: c->readonly = wp != 0; if (wp) w->style |= 0x800u; else w->style &= ~0x800u; RET(4, 1);
    case 0x00CC: c->pwchar = wp; RET(4, 0);                                /* EM_SETPASSWORDCHAR */
    case 0x00D2: RET(4, c->pwchar);                                        /* EM_GETPASSWORDCHAR */
    case 0x00BA: RET(4, 1);                                                /* EM_GETLINECOUNT */
    case 0x00BB: RET(4, 0);                                                /* EM_LINEINDEX */
    case 0x00C1: RET(4, (uint32_t)L);                                      /* EM_LINELENGTH */
    case 0x00C4: {                                                         /* EM_GETLINE */
        uint32_t max = MEM16(lp), n = (uint32_t)L < max ? (uint32_t)L : max;
        memcpy(G2H(lp), w->text, n);
        RET(4, n);
    }
    case 0x00B6: case 0x00B7: case 0x00C6: case 0x00CD: case 0x00D3: case 0x00C7: RET(4, 0);
    case WM_GETDLGCODE: {
        uint32_t r = DLGC_WANTCHARS | DLGC_HASSETSEL | DLGC_WANTARROWS;
        if ((w->style & 0x4u) && (w->style & 0x1000u)) r |= DLGC_WANTALLKEYS;   /* multiline + wantreturn */
        RET(4, r);
    }
    case WM_CHAR:
        if (c->readonly) RET(4, 0);
        if (wp == 8) {
            if (c->sel_start == c->sel_end && c->sel_start > 0) c->sel_start--;
            edit_replace(w, "", 1);
        } else if (wp >= 0x20 && wp != 0x7F) {
            char s[2] = { (char)wp, 0 };
            if ((w->style & 0x2000u) && (wp < '0' || wp > '9')) RET(4, 0);   /* ES_NUMBER */
            if (w->style & 0x8u) s[0] = (char)cp1252_upper((uint8_t)wp);     /* ES_UPPERCASE */
            if (w->style & 0x10u) s[0] = (char)cp1252_lower((uint8_t)wp);    /* ES_LOWERCASE */
            edit_replace(w, s, 1);
        } else {
            RET(4, 0);
        }
        notify(w, 0x400);                                                  /* EN_UPDATE */
        notify(w, 0x300);                                                  /* EN_CHANGE */
        RET(4, 0);
    case WM_KEYDOWN: {
        int shift = (g_key_state[0x10] & 0x80) != 0;
        int caret = c->sel_end;
        switch (wp) {
        case 0x25: caret = caret > 0 ? caret - 1 : 0; break;               /* left */
        case 0x27: caret = caret < L ? caret + 1 : L; break;               /* right */
        case 0x24: caret = 0; break;                                       /* home */
        case 0x23: caret = L; break;                                       /* end */
        case 0x2E:                                                         /* delete */
            if (c->readonly) RET(4, 0);
            if (c->sel_start == c->sel_end && c->sel_end < L) c->sel_end++;
            edit_replace(w, "", 1);
            notify(w, 0x400);
            notify(w, 0x300);
            RET(4, 0);
        default: RET(4, 0);
        }
        c->sel_end = caret;
        if (!shift) c->sel_start = caret;
        RET(4, 0);
    }
    case WM_LBUTTONDOWN:
        set_focus(h);
        RET(4, 0);
    case WM_SETFOCUS: notify(w, 0x100); RET(4, 0);                         /* EN_SETFOCUS */
    case WM_KILLFOCUS: notify(w, 0x200); RET(4, 0);                        /* EN_KILLFOCUS */
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* ListBox                                                             */
/* ------------------------------------------------------------------ */

static int lb_multi(Wnd *w) { return (w->style & 0x0808u) != 0; }      /* MULTIPLESEL, EXTENDEDSEL */

static void w_listbox_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    int i;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    switch (msg) {
    case 0x0180: RET(4, (uint32_t)item_insert(w, -1, lp, 0, (w->style & 2u) != 0));   /* LB_ADDSTRING */
    case 0x0181: RET(4, (uint32_t)item_insert(w, (int)wp, lp, 0, 0));      /* LB_INSERTSTRING */
    case 0x0182: RET(4, (uint32_t)item_delete(w, (int)wp));                /* LB_DELETESTRING */
    case 0x0184: items_clear(w); RET(4, 0);                                /* LB_RESETCONTENT */
    case 0x0185:                                                           /* LB_SETSEL */
        if ((int)lp == -1) { for (i = 0; i < c->nitems; i++) c->items[i].sel = wp != 0; RET(4, 0); }
        if ((int)lp < 0 || (int)lp >= c->nitems) RET(4, 0xFFFFFFFFu);
        c->items[lp].sel = wp != 0;
        RET(4, 0);
    case 0x0186:                                                           /* LB_SETCURSEL */
        if ((int)wp < -1 || (int)wp >= c->nitems) { c->cur = -1; RET(4, 0xFFFFFFFFu); }
        c->cur = (int)wp;
        RET(4, wp);
    case 0x0187:                                                           /* LB_GETSEL */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        RET(4, lb_multi(w) ? (uint32_t)c->items[wp].sel : (uint32_t)(c->cur == (int)wp));
    case 0x0188: case 0x019F: RET(4, (uint32_t)c->cur);                    /* LB_GETCURSEL, GETCARETINDEX */
    case 0x019E: c->cur = (int)wp; RET(4, 0);                              /* LB_SETCARETINDEX */
    case 0x0189: RET(4, item_text(w, (int)wp, lp));                        /* LB_GETTEXT */
    case 0x018A:                                                           /* LB_GETTEXTLEN */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        RET(4, (uint32_t)strlen(c->items[wp].text));
    case 0x018B: RET(4, (uint32_t)c->nitems);                              /* LB_GETCOUNT */
    case 0x018C:                                                           /* LB_SELECTSTRING */
        i = item_find(w, (int)wp, lp, 0);
        if (i >= 0) c->cur = i;
        RET(4, (uint32_t)i);
    case 0x018E: RET(4, (uint32_t)c->top);                                 /* LB_GETTOPINDEX */
    case 0x0197: c->top = (int)wp; RET(4, 0);                              /* LB_SETTOPINDEX */
    case 0x018F: RET(4, (uint32_t)item_find(w, (int)wp, lp, 0));           /* LB_FINDSTRING */
    case 0x01A2: RET(4, (uint32_t)item_find(w, (int)wp, lp, 1));           /* LB_FINDSTRINGEXACT */
    case 0x0190: {                                                         /* LB_GETSELCOUNT */
        int n = 0;
        if (!lb_multi(w)) RET(4, 0xFFFFFFFFu);
        for (i = 0; i < c->nitems; i++) n += c->items[i].sel;
        RET(4, (uint32_t)n);
    }
    case 0x0191: {                                                         /* LB_GETSELITEMS */
        uint32_t n = 0;
        for (i = 0; i < c->nitems && n < wp; i++)
            if (c->items[i].sel) MEM32(lp + 4 * n++) = (uint32_t)i;
        RET(4, n);
    }
    case 0x0198:                                                           /* LB_GETITEMRECT */
        rect_set(lp, 0, ((int)wp - c->top) * c->item_h, w->w, ((int)wp - c->top + 1) * c->item_h);
        RET(4, 1);
    case 0x0199:                                                           /* LB_GETITEMDATA */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        RET(4, c->items[wp].data);
    case 0x019A:                                                           /* LB_SETITEMDATA */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        c->items[wp].data = lp;
        RET(4, 1);
    case 0x01A0: c->item_h = (int)(lp & 0xFFFF); RET(4, 0);               /* LB_SETITEMHEIGHT */
    case 0x01A1: RET(4, (uint32_t)c->item_h);                              /* LB_GETITEMHEIGHT */
    case 0x01A8: RET(4, (uint32_t)c->nitems);                              /* LB_INITSTORAGE */
    case 0x01A9: {                                                         /* LB_ITEMFROMPOINT */
        int y = (int16_t)(lp >> 16), it = c->top + y / SDL_max(1, c->item_h);
        if (it >= c->nitems) RET(4, 0x10000u | (uint32_t)SDL_max(0, c->nitems - 1));
        RET(4, (uint32_t)it);
    }
    case 0x0195: case 0x0196: case 0x0193: case 0x0194: RET(4, 0);         /* horizontal extent, tab stops */
    case WM_GETDLGCODE: RET(4, DLGC_WANTARROWS | DLGC_WANTCHARS);
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int y = (int16_t)(lp >> 16), it = c->top + y / SDL_max(1, c->item_h);
        set_focus(h);
        if (it < 0 || it >= c->nitems) RET(4, 0);
        if (lb_multi(w)) c->items[it].sel = !c->items[it].sel;
        c->cur = it;
        if (w->style & 1u) notify(w, msg == WM_LBUTTONDBLCLK ? 2u : 1u);   /* LBN_DBLCLK / SELCHANGE */
        RET(4, 0);
    }
    case WM_KEYDOWN: {
        int old = c->cur;
        if (wp == 0x26 && c->cur > 0) c->cur--;
        else if (wp == 0x28 && c->cur < c->nitems - 1) c->cur++;
        if (c->cur != old && (w->style & 1u)) notify(w, 1);
        RET(4, 0);
    }
    case WM_NCDESTROY: items_clear(w); SDL_free(c->items); c->items = NULL; c->cap = 0; break;
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* ComboBox                                                            */
/* ------------------------------------------------------------------ */

static void combo_sync_text(Wnd *w)
{
    Ctl *c = ctl_of(w);
    if (c->cur >= 0 && c->cur < c->nitems) set_text(w, c->items[c->cur].text);
    else if ((w->style & 3u) == 3u) set_text(w, "");               /* CBS_DROPDOWNLIST */
}

static void w_combo_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    int i;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    switch (msg) {
    case 0x0143: RET(4, (uint32_t)item_insert(w, -1, lp, 1, (w->style & 0x100u) != 0));   /* CB_ADDSTRING */
    case 0x014A: RET(4, (uint32_t)item_insert(w, (int)wp, lp, 1, 0));      /* CB_INSERTSTRING */
    case 0x0144: i = item_delete(w, (int)wp); combo_sync_text(w); RET(4, (uint32_t)i);
    case 0x014B: items_clear(w); combo_sync_text(w); RET(4, 0);            /* CB_RESETCONTENT */
    case 0x0146: RET(4, (uint32_t)c->nitems);                              /* CB_GETCOUNT */
    case 0x0147: RET(4, (uint32_t)c->cur);                                 /* CB_GETCURSEL */
    case 0x014E:                                                           /* CB_SETCURSEL */
        if ((int)wp < -1 || (int)wp >= c->nitems) { c->cur = -1; combo_sync_text(w); RET(4, 0xFFFFFFFFu); }
        c->cur = (int)wp;
        combo_sync_text(w);
        RET(4, wp);
    case 0x0148: RET(4, item_text(w, (int)wp, lp));                        /* CB_GETLBTEXT */
    case 0x0149:                                                           /* CB_GETLBTEXTLEN */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        RET(4, (uint32_t)strlen(c->items[wp].text));
    case 0x014C: RET(4, (uint32_t)item_find(w, (int)wp, lp, 0));           /* CB_FINDSTRING */
    case 0x0158: RET(4, (uint32_t)item_find(w, (int)wp, lp, 1));           /* CB_FINDSTRINGEXACT */
    case 0x014D:                                                           /* CB_SELECTSTRING */
        i = item_find(w, (int)wp, lp, 0);
        if (i >= 0) { c->cur = i; combo_sync_text(w); }
        RET(4, (uint32_t)i);
    case 0x0150:                                                           /* CB_GETITEMDATA */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        RET(4, c->items[wp].data);
    case 0x0151:                                                           /* CB_SETITEMDATA */
        if ((int)wp < 0 || (int)wp >= c->nitems) RET(4, 0xFFFFFFFFu);
        c->items[wp].data = lp;
        RET(4, 1);
    case 0x014F:                                                           /* CB_SHOWDROPDOWN */
        if (c->dropped != (wp != 0)) { c->dropped = wp != 0; notify(w, wp ? 7u : 8u); }
        RET(4, 1);
    case 0x0157: RET(4, (uint32_t)c->dropped);                             /* CB_GETDROPPEDSTATE */
    case 0x0152: {                                                         /* CB_GETDROPPEDCONTROLRECT */
        int x, y;
        wnd_screen_origin(w, &x, &y);
        rect_set(lp, x, y, x + w->w, y + w->h + c->item_h * SDL_min(8, SDL_max(1, c->nitems)));
        RET(4, 1);
    }
    case 0x0153: c->item_h = (int)(lp & 0xFFFF); RET(4, 0);               /* CB_SETITEMHEIGHT */
    case 0x0154: RET(4, (uint32_t)c->item_h);                              /* CB_GETITEMHEIGHT */
    case 0x0140: RET(4, 0);                                                /* CB_GETEDITSEL */
    case 0x0141: case 0x0142: case 0x0155: case 0x0156: case 0x0160: case 0x0161: RET(4, 1);
    case 0x015B: RET(4, 0);                                                /* CB_GETTOPINDEX */
    case 0x015F: RET(4, (uint32_t)w->w);                                   /* CB_GETDROPPEDWIDTH */
    case WM_GETDLGCODE: RET(4, DLGC_WANTARROWS | DLGC_WANTCHARS);
    case WM_LBUTTONDOWN:
        set_focus(h);
        c->dropped = !c->dropped;
        notify(w, c->dropped ? 7u : 8u);                                   /* CBN_DROPDOWN / CLOSEUP */
        RET(4, 0);
    case WM_KEYDOWN: {
        int old = c->cur;
        if (wp == 0x26 && c->cur > 0) c->cur--;
        else if (wp == 0x28 && c->cur < c->nitems - 1) c->cur++;
        if (c->cur != old) { combo_sync_text(w); notify(w, 1); }           /* CBN_SELCHANGE */
        RET(4, 0);
    }
    case WM_SETFOCUS: notify(w, 3); break;                                 /* CBN_SETFOCUS */
    case WM_KILLFOCUS:
        if (c->dropped) { c->dropped = 0; notify(w, 8); }
        notify(w, 4);                                                      /* CBN_KILLFOCUS */
        break;
    case WM_NCDESTROY: items_clear(w); SDL_free(c->items); c->items = NULL; c->cap = 0; break;
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* ScrollBar                                                           */
/* ------------------------------------------------------------------ */

static void w_scrollbar_proc(void)
{
    uint32_t h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd_get(h);
    Ctl *c;
    if (!w) RET(4, 0);
    c = ctl_of(w);
    switch (msg) {
    case 0x00E0: { int o = c->pos; c->pos = SDL_clamp((int)wp, c->min, c->max); RET(4, (uint32_t)o); }
    case 0x00E1: RET(4, (uint32_t)c->pos);
    case 0x00E2: case 0x00E6: c->min = (int)wp; c->max = (int)lp; c->pos = SDL_clamp(c->pos, c->min, c->max); RET(4, 0);
    case 0x00E3: if (wp) MEM32(wp) = (uint32_t)c->min; if (lp) MEM32(lp) = (uint32_t)c->max; RET(4, 0);
    case 0x00E9: {                                                         /* SBM_SETSCROLLINFO */
        uint32_t m = MEM32(lp + 4);
        if (m & 1u) { c->min = (int32_t)MEM32(lp + 8); c->max = (int32_t)MEM32(lp + 12); }
        if (m & 2u) c->page = (int)MEM32(lp + 16);
        if (m & 4u) c->pos = (int32_t)MEM32(lp + 20);
        RET(4, (uint32_t)c->pos);
    }
    case 0x00EA: {                                                         /* SBM_GETSCROLLINFO */
        MEM32(lp + 8) = (uint32_t)c->min;
        MEM32(lp + 12) = (uint32_t)c->max;
        MEM32(lp + 16) = (uint32_t)c->page;
        MEM32(lp + 20) = (uint32_t)c->pos;
        MEM32(lp + 24) = (uint32_t)c->pos;
        RET(4, 1);
    }
    }
    RET(4, def_window_proc(h, msg, wp, lp));
}

/* ------------------------------------------------------------------ */
/* The dialog class and DefDlgProc                                     */
/* ------------------------------------------------------------------ */

static RECOMP_TLS uint32_t t_pending_dlgproc;

static uint32_t dlg_long(Wnd *w, int off) { return w->nextra >= (uint32_t)off + 4 ? *(uint32_t *)(w->extra + off) : 0; }
static void dlg_set_long(Wnd *w, int off, uint32_t v) { if (w->nextra >= (uint32_t)off + 4) *(uint32_t *)(w->extra + off) = v; }

static uint32_t first_tab_item(uint32_t hdlg);

static uint32_t def_dlg_default(uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Wnd *w = wnd_get(h);
    Ctl *c;
    if (!w) return 0;
    c = ctl_of(w);
    switch (msg) {
    case WM_NCCREATE:
        if (t_pending_dlgproc) { dlg_set_long(w, DWL_DLGPROC, t_pending_dlgproc); t_pending_dlgproc = 0; }
        w->is_dialog = 1;
        return def_window_proc(h, msg, wp, lp);
    case WM_CLOSE: {
        uint32_t cancel = wnd_child_by_id(h, 2);
        Wnd *cw = wnd_get(cancel);
        if (!cw || !(cw->style & WS_DISABLED)) post_message(h, WM_COMMAND, 2, cancel);   /* IDCANCEL */
        return 0;
    }
    case WM_ACTIVATE:
        if (wp & 0xFFFF) {
            uint32_t f = wnd_get(c->saved_focus) ? c->saved_focus : first_tab_item(h);
            set_focus(f ? f : h);
        } else if (g_focus && wnd_is_child_of(h, g_focus)) {
            c->saved_focus = g_focus;
        }
        return 0;
    case WM_SETFOCUS: {
        uint32_t f = wnd_get(c->saved_focus) ? c->saved_focus : first_tab_item(h);
        if (f) set_focus(f);
        return 0;
    }
    case WM_NEXTDLGCTL: {
        uint32_t t;
        if (lp & 0xFFFF) t = wp;
        else t = wnd_next_tab(h, g_focus, wp != 0);
        if (wnd_get(t)) set_focus(t);
        return 0;
    }
    case DM_GETDEFID: return (c->defid & 0xFFFF) | (0x534Bu << 16);
    case DM_SETDEFID: c->defid = wp; return 1;
    case WM_ERASEBKGND: return 1;
    case WM_INITDIALOG: case WM_GETDLGCODE: return 0;
    case WM_SHOWWINDOW:
        if (!wp && g_focus && wnd_is_child_of(h, g_focus)) c->saved_focus = g_focus;
        return def_window_proc(h, msg, wp, lp);
    default:
        if (msg >= WM_CTLCOLORFIRST && msg <= WM_CTLCOLORLAST) return 0;
        return def_window_proc(h, msg, wp, lp);
    }
}

static uint32_t def_dlg_proc(uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Wnd *w = wnd_get(h);
    uint32_t proc, r;
    if (!w) return 0;
    if (msg == WM_NCCREATE && t_pending_dlgproc) {
        dlg_set_long(w, DWL_DLGPROC, t_pending_dlgproc);
        t_pending_dlgproc = 0;
    }
    proc = dlg_long(w, DWL_DLGPROC);
    if (proc) {
        uint32_t a[4] = { h, msg, wp, lp };
        dlg_set_long(w, DWL_MSGRESULT, 0);
        r = guest_call(proc, 4, a);
        if (!(w = wnd_get(h))) return r;
        if (r) {
            if ((msg >= WM_CTLCOLORFIRST && msg <= WM_CTLCOLORLAST) || msg == WM_INITDIALOG ||
                msg == 0x0039 || msg == 0x002E || msg == 0x002F || msg == 0x0037)   /* COMPAREITEM, VKEY/CHARTOITEM, QUERYDRAGICON */
                return r;
            return dlg_long(w, DWL_MSGRESULT);
        }
    }
    return def_dlg_default(h, msg, wp, lp);
}

static void w_def_dlg_proc(void) { RET(4, def_dlg_proc(ARG(0), ARG(1), ARG(2), ARG(3))); }
W32(DefDlgProcA) { RET(4, def_dlg_proc(ARG(0), ARG(1), ARG(2), ARG(3))); }

void dialog_init_classes(void)
{
    class_add_builtin("#32770", w_def_dlg_proc, DLGWINDOWEXTRA, 0x8u);
    class_add_builtin("Button", w_button_proc, 0, 0x8u);
    class_add_builtin("Edit", w_edit_proc, 0, 0x8u);
    class_add_builtin("Static", w_static_proc, 0, 0);
    class_add_builtin("ListBox", w_listbox_proc, 0, 0x8u);
    class_add_builtin("ComboBox", w_combo_proc, 0, 0x8u);
    class_add_builtin("ScrollBar", w_scrollbar_proc, 0, 0x8u);
}

/* ------------------------------------------------------------------ */
/* Tab order                                                           */
/* ------------------------------------------------------------------ */

static int tab_ok(Wnd *c) { return (c->style & WS_TABSTOP) && (c->style & WS_VISIBLE) && !(c->style & WS_DISABLED); }

static uint32_t first_tab_item(uint32_t hdlg)
{
    Wnd *d = wnd_get(hdlg);
    uint32_t h;
    if (!d) return 0;
    for (h = d->first_child; h; h = wnd_get(h)->next_sibling)
        if (tab_ok(wnd_get(h))) return h;
    return 0;
}

uint32_t wnd_next_tab(uint32_t hdlg, uint32_t from, int prev)
{
    Wnd *d = wnd_get(hdlg);
    uint32_t list[512], h;
    int n = 0, i, at = -1;
    if (!d) return 0;
    for (h = d->first_child; h && n < 512; h = wnd_get(h)->next_sibling) {
        if (h == from) at = n;
        list[n++] = h;
    }
    if (!n) return 0;
    for (i = 1; i <= n; i++) {
        int k = at < 0 ? (prev ? n - i : i - 1) : (prev ? (at - i + n * 2) % n : (at + i) % n);
        if (tab_ok(wnd_get(list[k]))) return list[k];
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Templates                                                           */
/* ------------------------------------------------------------------ */

/* A UTF-16 string at p into s (Latin-1); returns the address after it. */
static uint32_t read_wstr(uint32_t p, char *s, size_t n)
{
    size_t k = 0;
    uint16_t c;
    while ((c = MEM16(p)) != 0) {
        if (k + 1 < n) s[k++] = c < 0x100 ? (char)c : '?';
        p += 2;
    }
    if (n) s[k] = 0;
    return p + 2;
}

/* sz_Or_Ord: 0 = none, 0xFFFF id, or a string. *ord gets the id. */
static uint32_t read_sz_or_ord(uint32_t p, char *s, size_t n, uint32_t *ord)
{
    *ord = 0;
    if (n) s[0] = 0;
    if (MEM16(p) == 0) return p + 2;
    if (MEM16(p) == 0xFFFF) { *ord = MEM16(p + 2); return p + 4; }
    return read_wstr(p, s, n);
}

static int dlu_x(Ctl *c, int v) { return (v * c->bux + 2) / 4; }
static int dlu_y(Ctl *c, int v) { return (v * c->buy + 4) / 8; }

static const char *const g_atom_classes[] = { "Button", "Edit", "Static", "ListBox", "ScrollBar", "ComboBox" };

uint32_t dialog_create(uint32_t inst, uint32_t t, uint32_t parent, uint32_t proc, uint32_t param)
{
    int ex_t = MEM16(t) == 1 && MEM16(t + 2) == 0xFFFF;
    uint32_t style, exstyle, p, ord, hdlg, font = 0, focus;
    int nitems, x, y, cx, cy, i, pt = 0;
    char menu[64], cls_name[128], title[256], face[64];
    WndClass *cls;
    Wnd *d, *pw;
    Ctl *dc;
    Ctl tmpc;

    if (ex_t) {
        exstyle = MEM32(t + 8);
        style = MEM32(t + 12);
        nitems = MEM16(t + 16);
        x = (int16_t)MEM16(t + 18); y = (int16_t)MEM16(t + 20);
        cx = (int16_t)MEM16(t + 22); cy = (int16_t)MEM16(t + 24);
        p = t + 26;
    } else {
        style = MEM32(t);
        exstyle = MEM32(t + 4);
        nitems = MEM16(t + 8);
        x = (int16_t)MEM16(t + 10); y = (int16_t)MEM16(t + 12);
        cx = (int16_t)MEM16(t + 14); cy = (int16_t)MEM16(t + 16);
        p = t + 18;
    }
    p = read_sz_or_ord(p, menu, sizeof(menu), &ord);
    p = read_sz_or_ord(p, cls_name, sizeof(cls_name), &ord);
    if (ord) snprintf(cls_name, sizeof(cls_name), "#%u", ord);
    p = read_wstr(p, title, sizeof(title));
    face[0] = 0;
    if (style & DS_SETFONT) {
        pt = MEM16(p);
        p += ex_t ? 6 : 2;
        p = read_wstr(p, face, sizeof(face));
    }

    /* Base units: 6x13 for the usual 8 pt dialog fonts, 8x16 for the system font. */
    SDL_zero(tmpc);
    tmpc.bux = (style & DS_SETFONT) ? 6 : 8;
    tmpc.buy = (style & DS_SETFONT) ? 13 : 16;
    if ((style & DS_SETFONT) && pt >= 9) { tmpc.bux = 7; tmpc.buy = 15; }

    cls = cls_name[0] ? class_find_host(cls_name) : NULL;
    if (!cls) cls = class_find_host("#32770");
    {
        /* Client rect in pixels -> window rect. */
        Wnd tmp;
        int px = 0, py = 0;
        SDL_zero(tmp);
        tmp.style = style;
        tmp.exstyle = exstyle;
        wnd_frame_insets(&tmp);
        x = dlu_x(&tmpc, x);
        y = dlu_y(&tmpc, y);
        cx = dlu_x(&tmpc, cx) + tmp.bl + tmp.br;
        cy = dlu_y(&tmpc, cy) + tmp.bt + tmp.bb;
        pw = wnd_get(parent);
        if (!(style & WS_CHILD) && pw) {
            wnd_client_origin(wnd_get(wnd_top_level(parent)), &px, &py);
            x += px;
            y += py;
        }
        if (style & DS_CENTER) {
            int sw, sh;
            if (pw && !(style & WS_CHILD)) {
                Wnd *top = wnd_get(wnd_top_level(parent));
                wnd_screen_origin(top, &px, &py);
                x = px + (top->w - cx) / 2;
                y = py + (top->h - cy) / 2;
            } else if (!(style & WS_CHILD)) {
                w32_screen_size(&sw, &sh);
                x = (sw - cx) / 2;
                y = (sh - cy) / 2;
            }
        }
    }

    if (w32_trace || getenv("WA_TRACE_DIALOGS"))
        port_log("[USER] dialog %08X class %s \"%s\" style %08X %d items %d,%d %dx%d parent %08X proc %08X\n",
                 t, cls->name, title, style, nitems, x, y, cx, cy, parent, proc);

    t_pending_dlgproc = proc;
    hdlg = wnd_create(exstyle, cls, title, style & ~WS_VISIBLE, x, y, cx, cy, parent, 0, inst, param);
    t_pending_dlgproc = 0;
    if (!hdlg) return 0;
    d = wnd_get(hdlg);
    d->is_dialog = 1;
    if (proc && !dlg_long(d, DWL_DLGPROC)) dlg_set_long(d, DWL_DLGPROC, proc);
    dc = ctl_of(d);
    dc->bux = tmpc.bux;
    dc->buy = tmpc.buy;
    if (style & DS_SETFONT) {
        font = gdi_obj_new(GDI_FONT, 0, pt, 0);
        send_message(hdlg, WM_SETFONT, font, 0);
        if (!(d = wnd_get(hdlg))) return 0;
    }

    for (i = 0; i < nitems; i++) {
        uint32_t ist, iex, id, cls_ord, title_ord, extra, ch;
        int ix, iy, icx, icy;
        char icls[128], ititle[256];
        WndClass *ic;
        p = (p + 3) & ~3u;
        if (ex_t) {
            iex = MEM32(p + 4);
            ist = MEM32(p + 8);
            ix = (int16_t)MEM16(p + 12); iy = (int16_t)MEM16(p + 14);
            icx = (int16_t)MEM16(p + 16); icy = (int16_t)MEM16(p + 18);
            id = MEM32(p + 20);
            p += 24;
        } else {
            ist = MEM32(p);
            iex = MEM32(p + 4);
            ix = (int16_t)MEM16(p + 8); iy = (int16_t)MEM16(p + 10);
            icx = (int16_t)MEM16(p + 12); icy = (int16_t)MEM16(p + 14);
            id = MEM16(p + 16);
            p += 18;
        }
        p = read_sz_or_ord(p, icls, sizeof(icls), &cls_ord);
        if (cls_ord >= 0x80 && cls_ord <= 0x85) snprintf(icls, sizeof(icls), "%s", g_atom_classes[cls_ord - 0x80]);
        p = read_sz_or_ord(p, ititle, sizeof(ititle), &title_ord);
        extra = MEM16(p);
        p += 2;
        ch = 0;
        if (extra) { ch = p - 2; p += extra; }
        ic = class_find_host(icls);
        if (!ic) {
            port_log("[USER] dialog item %u: unknown class %s\n", id, icls);
            continue;
        }
        if (title_ord) snprintf(ititle, sizeof(ititle), "#%u", title_ord);
        if (w32_trace || getenv("WA_TRACE_DIALOGS"))
            port_log("[USER]   item %u %s \"%s\" style %08X %d,%d %dx%d dlu\n", id, icls, ititle, ist, ix, iy, icx, icy);
        ch = wnd_create(iex | 4u, ic, ititle, (ist | WS_CHILD), dlu_x(dc, ix), dlu_y(dc, iy),
                        dlu_x(dc, icx), dlu_y(dc, icy), hdlg, id, inst, ch);
        if (!wnd_get(hdlg)) return 0;
        if (ch && font) send_message(ch, WM_SETFONT, font, 0);
        if ((ist & 0x0Fu) == 1u && ic == class_find_host("Button")) dc->defid = id;   /* BS_DEFPUSHBUTTON */
    }

    /* As Windows: TRUE from WM_INITDIALOG gives the focus to the first tab stop (found again:
       the dialog may have changed its controls), even while the dialog is still hidden; only a
       hidden DS_CONTROL dialog leaves the focus alone. */
    focus = first_tab_item(hdlg);
    if (send_message(hdlg, WM_INITDIALOG, focus, param) && wnd_get(hdlg) &&
        (!(style & DS_CONTROL) || (style & WS_VISIBLE))) {
        focus = first_tab_item(hdlg);
        if (focus) set_focus(focus);
        else if (!(style & WS_CHILD)) set_focus(hdlg);
    }
    if (!(d = wnd_get(hdlg))) return 0;
    if ((style & WS_VISIBLE) && !(d->style & WS_VISIBLE)) {
        wnd_show(d, 1);
        if (!(style & WS_CHILD) && wnd_get(hdlg)) set_active(hdlg);
    }
    return wnd_get(hdlg) ? hdlg : 0;
}

W32(CreateDialogIndirectParamA) { RET(5, dialog_create(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4))); }

W32(CreateDialogParamA)
{
    uint32_t size, t = pe_find_resource(5, ARG(1), 0, &size);                      /* RT_DIALOG */
    if (!t) { set_last_error(1813); RET(5, 0); }
    RET(5, dialog_create(ARG(0), t, ARG(2), ARG(3), ARG(4)));
}

/* Modal: the owner is disabled while the dialog runs its own loop. */
static uint32_t dialog_modal(uint32_t inst, uint32_t t, uint32_t owner, uint32_t proc, uint32_t param)
{
    uint32_t hdlg, msgp, r;
    Wnd *d;
    int owner_was_enabled = 0;
    Wnd *ow = wnd_get(wnd_top_level(owner));
    hdlg = dialog_create(inst, t, owner, proc, param);
    if (!hdlg) return 0xFFFFFFFFu;
    if (ow && !(ow->style & WS_DISABLED)) { owner_was_enabled = 1; ow->style |= WS_DISABLED; }
    d = wnd_get(hdlg);
    if (d && !d->dlg_ended && !(d->style & WS_VISIBLE)) { wnd_show(d, 1); if (wnd_get(hdlg)) set_active(hdlg); }
    g_esp -= 32;
    msgp = g_esp;
    while ((d = wnd_get(hdlg)) && !d->dlg_ended) {
        if (!msg_get(msgp)) break;
        if (call_hook(-1, 0, 0, msgp, NULL)) continue;                     /* WH_MSGFILTER, MSGF_DIALOGBOX */
        if (!dialog_is_message(hdlg, msgp)) {
            msg_translate(msgp);
            msg_dispatch(msgp);
        }
    }
    g_esp += 32;
    r = (d = wnd_get(hdlg)) ? d->dlg_result : 0;
    if (owner_was_enabled && (ow = wnd_get(wnd_top_level(owner)))) ow->style &= ~WS_DISABLED;
    if (wnd_get(hdlg)) wnd_destroy(hdlg);
    if (wnd_get(owner)) set_active(wnd_top_level(owner));
    return r;
}

W32(DialogBoxParamA)
{
    uint32_t size, t = pe_find_resource(5, ARG(1), 0, &size);
    if (!t) { set_last_error(1813); RET(5, 0xFFFFFFFFu); }
    RET(5, dialog_modal(ARG(0), t, ARG(2), ARG(3), ARG(4)));
}
W32(DialogBoxIndirectParamA) { RET(5, dialog_modal(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4))); }

W32(EndDialog)
{
    Wnd *d = wnd_get(ARG(0));
    if (!d) RET(2, 0);
    d->dlg_ended = 1;
    d->dlg_result = ARG(1);
    if (d->style & WS_VISIBLE) wnd_show(d, 0);
    if ((d = wnd_get(ARG(0)))) post_message(ARG(0), WM_NULL, 0, 0);
    RET(2, 1);
}

/* Keyboard navigation; everything else is translated and dispatched here. */
int dialog_is_message(uint32_t hdlg, uint32_t m)
{
    uint32_t hwnd = MEM32(m), msg = MEM32(m + 4), wp = MEM32(m + 8), code = 0;
    Wnd *d = wnd_get(hdlg);
    if (!d || (hwnd != hdlg && !wnd_is_child_of(hdlg, hwnd))) return 0;
    if (hwnd && (msg == WM_KEYDOWN || msg == WM_CHAR))
        code = send_message(hwnd, WM_GETDLGCODE, wp, m);
    if (msg == WM_KEYDOWN && !(code & (DLGC_WANTALLKEYS | DLGC_WANTMESSAGE))) {
        switch (wp) {
        case 0x09:                                                         /* Tab */
            if (code & DLGC_WANTTAB) break;
            {
                uint32_t t = wnd_next_tab(hdlg, g_focus, (g_key_state[0x10] & 0x80) != 0);
                if (t) set_focus(t);
            }
            return 1;
        case 0x0D: {                                                       /* Enter: default button */
            Ctl *c = ctl_of(d);
            uint32_t id = c->defid & 0xFFFF;
            Wnd *fw = wnd_get(g_focus);
            if (fw && (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON))) id = fw->id;
            send_message(hdlg, WM_COMMAND, id, wnd_child_by_id(hdlg, id));
            return 1;
        }
        case 0x1B:                                                         /* Esc */
            send_message(hdlg, WM_COMMAND, 2, wnd_child_by_id(hdlg, 2));
            return 1;
        default:
            break;
        }
    }
    if (msg == WM_CHAR && (wp == 0x09 || wp == 0x0D || wp == 0x1B) && !(code & (DLGC_WANTALLKEYS | DLGC_WANTCHARS)))
        return 1;
    msg_translate(m);
    msg_dispatch(m);
    return 1;
}

W32(IsDialogMessageA) { RET(2, (uint32_t)dialog_is_message(ARG(0), ARG(1))); }

W32(GetDlgItem) { RET(2, wnd_child_by_id(ARG(0), ARG(1))); }
W32(GetDlgCtrlID) { Wnd *w = wnd_get(ARG(0)); RET(1, w ? w->id : 0); }

W32(SetDlgItemTextA)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1));
    if (!h) RET(3, 0);
    RET(3, send_message(h, WM_SETTEXT, 0, ARG(2)));
}

W32(GetDlgItemTextA)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1));
    if (!h) { if (ARG(3)) MEM8(ARG(2)) = 0; RET(4, 0); }
    RET(4, send_message(h, WM_GETTEXT, ARG(3), ARG(2)));
}

W32(SetDlgItemInt)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1)), s;
    char buf[16];
    if (!h) RET(4, 0);
    snprintf(buf, sizeof(buf), ARG(3) ? "%d" : "%u", ARG(2));
    s = guest_heap_strdup(buf);
    send_message(h, WM_SETTEXT, 0, s);
    guest_free(s);
    RET(4, 1);
}

W32(GetDlgItemInt)
{
    Wnd *w = wnd_get(wnd_child_by_id(ARG(0), ARG(1)));
    char *end;
    long v;
    if (!w) { if (ARG(2)) MEM32(ARG(2)) = 0; RET(4, 0); }
    v = strtol(w->text, &end, 10);
    if (ARG(2)) MEM32(ARG(2)) = end != w->text;
    RET(4, (uint32_t)v);
}

W32(SendDlgItemMessageA)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1));
    if (!h) RET(5, 0);
    RET(5, send_message(h, ARG(2), ARG(3), ARG(4)));
}

W32(CheckDlgButton)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1));
    if (h) send_message(h, 0x00F1, ARG(2), 0);
    RET(3, h != 0);
}

W32(IsDlgButtonChecked)
{
    uint32_t h = wnd_child_by_id(ARG(0), ARG(1));
    RET(2, h ? send_message(h, 0x00F0, 0, 0) : 0);
}

W32(CheckRadioButton)
{
    uint32_t i;
    for (i = ARG(1); i <= ARG(2); i++) {
        uint32_t h = wnd_child_by_id(ARG(0), i);
        if (h) send_message(h, 0x00F1, i == ARG(3), 0);
    }
    RET(4, 1);
}

W32(MapDialogRect)
{
    Wnd *d = wnd_get(ARG(0));
    Ctl *c, tmp;
    uint32_t r = ARG(1);
    if (d && d->ctl) c = (Ctl *)d->ctl;
    else { SDL_zero(tmp); tmp.bux = 6; tmp.buy = 13; c = &tmp; }
    rect_set(r, dlu_x(c, RL(r)), dlu_y(c, RT_(r)), dlu_x(c, RR(r)), dlu_y(c, RB(r)));
    RET(2, 1);
}

W32(GetDialogBaseUnits) { RET(0, 8u | (16u << 16)); }

W32(GetNextDlgTabItem) { RET(3, wnd_next_tab(ARG(0), ARG(1), ARG(2) != 0)); }
W32(GetNextDlgGroupItem) { RET(3, wnd_next_tab(ARG(0), ARG(1), ARG(2) != 0)); }

const W32Export w32_user32_exports_dialog[] = {
    X(DefDlgProcA, 4), X(CreateDialogIndirectParamA, 5), X(CreateDialogParamA, 5),
    { "IsDialogMessage", 0, 2, w_IsDialogMessageA },
    X(DialogBoxParamA, 5), X(DialogBoxIndirectParamA, 5), X(EndDialog, 2), X(IsDialogMessageA, 2),
    X(GetDlgItem, 2), X(GetDlgCtrlID, 1), X(SetDlgItemTextA, 3), X(GetDlgItemTextA, 4),
    X(SetDlgItemInt, 4), X(GetDlgItemInt, 4), X(SendDlgItemMessageA, 5), X(CheckDlgButton, 3),
    X(IsDlgButtonChecked, 2), X(CheckRadioButton, 4), X(MapDialogRect, 2), X(GetDialogBaseUnits, 0),
    X(GetNextDlgTabItem, 3), X(GetNextDlgGroupItem, 3),
    XEND
};
