/* kwm - минимальный X11 WM со встроенным баром и системным треем (XEMBED)
 * Зависимости: libX11, libXft, libXinerama, fontconfig
 */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/Xinerama.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>

#define LENGTH(x) ((int)(sizeof(x) / sizeof((x)[0])))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define NTAGS  9
#define MAXMON 8
#define OFFSCREEN (-30000)

enum { LEFT, CENTER, RIGHT };
typedef union { const char **com; int i; } Arg;
typedef struct { unsigned int mod; KeySym keysym; void (*func)(const Arg *); Arg arg; } Key;
typedef struct { int x, y, w, h; } Mon;

typedef struct Client Client;
struct Client {
    Window win;
    int x, y, w, h;          /* геометрия для floating (без рамки) */
    int gx, gy, gw, gh;      /* геометрия, посчитанная раскладкой */
    int mon, tag;
    int floating, fs;
    Client *next;
};

typedef struct Icon Icon;
struct Icon {
    Window win;
    int w, h;
    int mapped;
    Icon *next;
};

typedef struct Widget Widget;
struct Widget {
    const char *name;
    int enabled, pos, interval;
    int (*update)(char *buf, size_t n);
    void (*click)(Widget *w, int button);
    char text[96];
    time_t last;
    int hx, hw;
};
typedef struct { int nmaster; float mfact; } TagState;

/* виджеты, на которые ссылается config.h */
static int w_clock(char *, size_t), w_status(char *, size_t),
                  w_cpu(char *, size_t), w_mem(char *, size_t),
           w_brightness(char *, size_t), w_volume(char *, size_t),
           w_battery(char *, size_t), w_kbd(char *, size_t), w_mic(char *, size_t);
static void c_brightness(Widget *, int), c_volume(Widget *, int),
            c_kbd(Widget *, int), c_mic(Widget *, int);

/* действия, на которые ссылается config.h */
static void spawn(const Arg *a);
static void killclient(const Arg *a);
static void togglefs(const Arg *a);
static void togglefloat(const Arg *a);
static void togglebarpos(const Arg *a);
static void zoom(const Arg *a);
static void changemfact(const Arg *a);
static void incmaster(const Arg *a);
static void togglebar(const Arg *a);
static void focusnext(const Arg *a);
static void focusmon(const Arg *a);
static void movemon(const Arg *a);
static void rescan(const Arg *a);
static void quit(const Arg *a);
static void view(const Arg *a);
static void movetotag(const Arg *a);
static void runprompt(const Arg *a);

#include "config.h"

/* ---- глобальное состояние ---- */
static Display *dpy;
static Window root, barwin;
static int scr, depth, running = 1;
static Visual *vis;
static Colormap cmap;
static GC gc;
static Pixmap barpix;
static XftDraw *xftdraw;
static XftFont *font;
static XftColor cfg, cbg, csel_fg, csel_bg, cborder;
static int barh, iconsize, showbar = SHOW_BAR, bardirty = 1, traywidth;
static int tagx[NTAGS], tagw[NTAGS];
static Mon mons[MAXMON];
static int nmon;
static Client *clients, *cur, *tagfocus[NTAGS];
static Icon *icons;
static int curtag;
static unsigned int numlockmask;
static char status[256];
static int prompt_active;
static char prompt_text[512];
static char *prompt_matches[256];
static int prompt_nmatches, prompt_match_index = -1;
static char prompt_saved[512];
static TagState ts[NTAGS];
static int barbottom = BAR_BOTTOM;
static Atom wmprotocols, wmdelete, wmtakefocus, netwmname, utf8, netwmstate, netfullscreen,
            netactive, netsupported, netcheck, netclients, netclientsstacking, nettype, nettype_dialog, nettype_utility,
            nettype_splash, nettype_toolbar, nettype_menu, traysel, trayopcode, manager,
            xembed, xembedinfo, trayorient;
static struct { Client *c; int button, sx, sy, ox, oy, ow, oh; } drag;

static void updateclientlists(void);

/* ---- утилиты ---- */
static void die(const char *msg) { fprintf(stderr, "kwm: %s\n", msg); exit(1); }

static int xerror(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }
static int xerrorstart(Display *d, XErrorEvent *e) { (void)d; (void)e; die("другой оконный менеджер уже запущен"); return 0; }

static Client *wintoclient(Window w) {
    for (Client *c = clients; c; c = c->next) if (c->win == w) return c;
    return NULL;
}
static Icon *wintoicon(Window w) {
    for (Icon *i = icons; i; i = i->next) if (i->win == w) return i;
    return NULL;
}

/* EWMH client lists: mapping order and actual bottom-to-top stacking order. */
static void updateclientlists(void) {
    unsigned int nclients = 0;
    for (Client *c = clients; c; c = c->next) nclients++;

    Window *lists = nclients ? calloc((size_t)nclients * 2, sizeof *lists) : NULL;
    if (nclients && !lists) return;
    Window *mapped = lists;
    Window *stacking = lists ? lists + nclients : NULL;

    /* clients is newest-first, so reverse it for oldest-first mapping order. */
    unsigned int i = nclients;
    for (Client *c = clients; c; c = c->next) mapped[--i] = c->win;
    XChangeProperty(dpy, root, netclients, XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)mapped, (int)nclients);

    /* XQueryTree returns root children from bottom to top. */
    Window tree_root, parent, *children = NULL;
    unsigned int nchildren = 0, nstack = 0;
    if (XQueryTree(dpy, root, &tree_root, &parent, &children, &nchildren)) {
        for (i = 0; i < nchildren && nstack < nclients; i++)
            if (wintoclient(children[i])) stacking[nstack++] = children[i];
    }
    if (children) XFree(children);
    XChangeProperty(dpy, root, netclientsstacking, XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)stacking, (int)nstack);
    free(lists);
}
static int visible(Client *c) { return c->tag == curtag; }
static Client *firstvisible(void) {
    for (Client *c = clients; c; c = c->next) if (visible(c)) return c;
    return NULL;
}

static int monat(int x, int y) {
    for (int i = 0; i < nmon; i++)
        if (x >= mons[i].x && x < mons[i].x + mons[i].w && y >= mons[i].y && y < mons[i].y + mons[i].h)
            return i;
    return 0;
}
static int pointermon(void) {
    Window r, cw; int rx, ry, wx, wy; unsigned int m;
    if (XQueryPointer(dpy, root, &r, &cw, &rx, &ry, &wx, &wy, &m)) return monat(rx, ry);
    return 0;
}

static int hasatom(Window w, Atom prop, const Atom *list, int n) {
    Atom t; int f, ret = 0; unsigned long nit, b; unsigned char *p = NULL;
    if (XGetWindowProperty(dpy, w, prop, 0, 32, False, XA_ATOM, &t, &f, &nit, &b, &p) == Success && p) {
        Atom *a = (Atom *)p;
        for (unsigned long j = 0; j < nit; j++)
            for (int k = 0; k < n; k++) if (a[j] == list[k]) ret = 1;
        XFree(p);
    }
    return ret;
}

static int sendevent(Window w, Atom proto) {
    Atom *protos; int n, found = 0;
    if (XGetWMProtocols(dpy, w, &protos, &n)) {
        while (!found && n--) found = protos[n] == proto;
        XFree(protos);
    }
    if (found) {
        XEvent ev; memset(&ev, 0, sizeof ev);
        ev.type = ClientMessage; ev.xclient.window = w; ev.xclient.message_type = wmprotocols;
        ev.xclient.format = 32; ev.xclient.data.l[0] = proto; ev.xclient.data.l[1] = CurrentTime;
        XSendEvent(dpy, w, False, NoEventMask, &ev);
    }
    return found;
}

/* ---- геометрия окон ---- */
static void workarea(int m, int *x, int *y, int *w, int *h) {
    *x = mons[m].x; *y = mons[m].y; *w = mons[m].w; *h = mons[m].h;
    if (m == 0 && showbar) { *h -= barh; if (!barbottom) *y += barh; }
}

static void geom(Client *c, int *x, int *y, int *w, int *h, int *bw) {
    Mon *m = &mons[c->mon];
    if (c->fs) {
        *x = m->x; *y = m->y; *w = m->w; *h = m->h; *bw = 0;
    } else if (c->floating) {
        *x = c->x; *y = c->y; *w = c->w; *h = c->h; *bw = BORDER_SIZE;
    } else {
        *x = c->gx; *y = c->gy; *w = c->gw; *h = c->gh; *bw = BORDER_SIZE;
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

static void place(Client *c) {
    int x, y, w, h, bw;
    geom(c, &x, &y, &w, &h, &bw);
    XSetWindowBorderWidth(dpy, c->win, bw);
    XMoveResizeWindow(dpy, c->win, x, y, w, h);
}

static void hide(Client *c) { XMoveWindow(dpy, c->win, OFFSCREEN, OFFSCREEN); }

static void sendconfigure(Client *c) {
    int x, y, w, h, bw;
    XConfigureEvent ce;
    geom(c, &x, &y, &w, &h, &bw);
    memset(&ce, 0, sizeof ce);
    ce.type = ConfigureNotify; ce.display = dpy; ce.event = c->win; ce.window = c->win;
    ce.x = x; ce.y = y; ce.width = w; ce.height = h; ce.border_width = bw; ce.above = None;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ce);
}

static void centerfloat(Client *c) {
    int ax, ay, aw, ah;
    workarea(c->mon, &ax, &ay, &aw, &ah);
    c->w = MAX(50, MIN(c->w, MAX(50, aw - 2 * BORDER_SIZE)));
    c->h = MAX(50, MIN(c->h, MAX(50, ah - 2 * BORDER_SIZE)));
    c->x = ax + (aw - c->w - 2 * BORDER_SIZE) / 2;
    c->y = ay + (ah - c->h - 2 * BORDER_SIZE) / 2;
}

/* Назначает геометрию выбранному диапазону tiled-клиентов без временного массива. */
static void column_clients(int m, int start, int cnt, int x, int y, int w, int h, int g) {
    if (cnt <= 0) return;
    int slot = (h - (cnt - 1) * g) / cnt;
    int index = 0;
    for (Client *c = clients; c; c = c->next) {
        if (c->mon != m || !visible(c) || c->floating || c->fs) continue;
        if (index >= start && index < start + cnt) {
            int row = index - start;
            int cy = y + row * (slot + g);
            int ch = (row == cnt - 1) ? (y + h) - cy : slot;
            c->gx = x; c->gy = cy;
            c->gw = MAX(1, w - 2 * BORDER_SIZE);
            c->gh = MAX(1, ch - 2 * BORDER_SIZE);
        }
        if (++index >= start + cnt) break;
    }
}

static void layout(int m) {
    int n = 0;
    for (Client *c = clients; c; c = c->next)
        if (c->mon == m && visible(c) && !c->floating && !c->fs) n++;
    if (!n) return;

    TagState *t = &ts[curtag];
    int ax, ay, aw, ah;
    workarea(m, &ax, &ay, &aw, &ah);
    int g = GAP_SIZE, ix = ax + g, iy = ay + g, iw = aw - 2 * g, ih = ah - 2 * g;
    int nm = MIN(t->nmaster, n), ns = n - nm, mw, sx, sw;
    if (nm == 0)      { mw = 0;  sx = ix; sw = iw; }
    else if (ns == 0) { mw = iw; sx = ix; sw = 0; }
    else {
        mw = (int)(iw * t->mfact) - g / 2;
        sx = ix + mw + g; sw = iw - mw - g;
    }
    column_clients(m, 0, nm, ix, iy, mw, ih, g);
    column_clients(m, nm, ns, sx, iy, sw, ih, g);
}

static void arrange(void) {
    for (int m = 0; m < nmon; m++) layout(m);
    for (Client *c = clients; c; c = c->next) {
        if (visible(c)) place(c); else hide(c);
    }
    /* Плавающие окна поднимаются при фокусе, а не при каждом arrange(). */
    if (showbar && barwin) XRaiseWindow(dpy, barwin);
    int restacked = 0;
    for (Client *c = clients; c; c = c->next) {
        if (visible(c) && c->fs) {
            XRaiseWindow(dpy, c->win);
            restacked = 1;
        }
    }
    if (restacked) updateclientlists();
    bardirty = 1;
}

static void setfsprop(Client *c) {
    if (c->fs)
        XChangeProperty(dpy, c->win, netwmstate, XA_ATOM, 32, PropModeReplace, (unsigned char *)&netfullscreen, 1);
    else
        XChangeProperty(dpy, c->win, netwmstate, XA_ATOM, 32, PropModeReplace, NULL, 0);
}

static void focus(Client *c) {
    if (!c || !visible(c)) {
        cur = NULL;
        XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime);
        XDeleteProperty(dpy, root, netactive);
        bardirty = 1;
        return;
    }
    cur = c;
    tagfocus[c->tag] = c;
    XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
    XChangeProperty(dpy, root, netactive, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&c->win, 1);
    if (c->floating || c->fs) {
        XRaiseWindow(dpy, c->win);
        if (!c->fs && showbar) XRaiseWindow(dpy, barwin);
        updateclientlists();
    }
    sendevent(c->win, wmtakefocus);
    bardirty = 1;
}

static void setfullscreen(Client *c, int on) {
    c->fs = on;
    setfsprop(c);
    if (visible(c)) { arrange(); focus(c); }
}

static void manage(Window w) {
    XWindowAttributes wa;
    Window trans = None;
    if (!XGetWindowAttributes(dpy, w, &wa) || wa.override_redirect) return;
    if (w == barwin || wintoclient(w) || wintoicon(w)) return;

    Client *c = calloc(1, sizeof *c);
    if (!c) return;
    c->win = w; c->tag = curtag; c->mon = pointermon();
    c->x = wa.x; c->y = wa.y; c->w = wa.width; c->h = wa.height;

    const Atom floattypes[] = { nettype_dialog, nettype_utility, nettype_splash, nettype_toolbar, nettype_menu };
    int istrans = XGetTransientForHint(dpy, w, &trans);
    if (istrans || hasatom(w, nettype, floattypes, LENGTH(floattypes))) {
        Client *p = istrans ? wintoclient(trans) : NULL;
        if (p) { c->mon = p->mon; c->tag = p->tag; }
        c->floating = 1;
        if (c->w < 50) c->w = 400;
        if (c->h < 50) c->h = 300;
        centerfloat(c);
    }
    if (hasatom(w, netwmstate, &netfullscreen, 1)) c->fs = 1;

    c->next = clients;
    clients = c;
    XSelectInput(dpy, w, EnterWindowMask | FocusChangeMask | PropertyChangeMask | StructureNotifyMask);
    XSetWindowBorder(dpy, w, cborder.pixel);
    XMapWindow(dpy, w);
    if (c->fs) setfsprop(c);
    arrange();
    updateclientlists();
    if (visible(c)) focus(c);
    bardirty = 1;
}

static void unmanage(Client *c) {
    Client **pp;
    for (pp = &clients; *pp && *pp != c; pp = &(*pp)->next);
    if (*pp) *pp = c->next;
    if (tagfocus[c->tag] == c) tagfocus[c->tag] = NULL;
    if (drag.c == c) { XUngrabPointer(dpy, CurrentTime); drag.c = NULL; }
    int was = (c == cur);
    free(c);
    arrange();
    updateclientlists();
    if (was) { cur = NULL; focus(firstvisible()); }
    bardirty = 1;
}

/* ---- бар ---- */
static int textw(const char *s, int len) {
    XGlyphInfo ext;
    XftTextExtentsUtf8(dpy, font, (const FcChar8 *)s, len, &ext);
    return ext.xOff;
}
static int fitlen(const char *s, int len, int maxw) {
    while (len > 0 && textw(s, len) > maxw) {
        len--;
        while (len > 0 && (s[len] & 0xC0) == 0x80) len--;
    }
    return len;
}
static void drawtext(int x, int ty, const char *s, int len, XftColor *col) {
    if (len > 0) XftDrawStringUtf8(xftdraw, col, font, x, ty, (const FcChar8 *)s, len);
}
static void fillrect(int x, int w, XftColor *col) {
    XSetForeground(dpy, gc, col->pixel);
    XFillRectangle(dpy, barpix, gc, x, 0, w, barh);
}

static void gettitle(Window w, char *buf, size_t n) {
    Atom t; int f; unsigned long nit, b; unsigned char *p = NULL;
    buf[0] = 0;
    if (XGetWindowProperty(dpy, w, netwmname, 0, 256, False, utf8, &t, &f, &nit, &b, &p) == Success && p) {
        if (nit > 0) snprintf(buf, n, "%s", (char *)p);
        XFree(p);
    }
    if (!buf[0]) {
        char *nm = NULL;
        if (XFetchName(dpy, w, &nm) && nm) { snprintf(buf, n, "%s", nm); XFree(nm); }
    }
}

static void updatestatus(void) {
    char *nm = NULL;
    status[0] = 0;
    if (XFetchName(dpy, root, &nm) && nm) { snprintf(status, sizeof status, "%s", nm); XFree(nm); }
}

static int widgetwidth(Widget *w) {
    return w->text[0] ? textw(w->text, strlen(w->text)) + 2 * BAR_PAD : 0;
}
static int zonewidth(int pos) {
    int t = 0;
    for (int i = 0; i < LENGTH(widgets); i++)
        if (widgets[i].enabled && widgets[i].pos == pos) t += widgetwidth(&widgets[i]);
    return t;
}
static int drawzone(int pos, int x, int ty, int limit) {
    for (int i = 0; i < LENGTH(widgets); i++) {
        Widget *w = &widgets[i];
        if (!w->enabled || w->pos != pos || !w->text[0]) continue;
        int ww = widgetwidth(w);
        if (x + ww > limit) continue; /* не перекрываем соседнюю зону/трей */
        w->hx = x; w->hw = ww;
        drawtext(x + BAR_PAD, ty, w->text, strlen(w->text), &cfg);
        x += ww;
    }
    return x;
}

static void drawbar(void) {
    char buf[256];
    bardirty = 0;
    if (!showbar || !barwin) return;
    int bw = mons[0].w;
    int ty = (barh - (font->ascent + font->descent)) / 2 + font->ascent;
    unsigned int occ = 0;
    for (Client *c = clients; c; c = c->next) occ |= 1u << c->tag;
    for (int i = 0; i < LENGTH(widgets); i++) widgets[i].hw = 0;

    fillrect(0, bw, &cbg);
    int x = 0;
    for (int i = 0; i < NTAGS; i++) {
        tagw[i] = 0;
        if (i != curtag && !(occ & (1u << i))) continue;
        char l[2] = { (char)('1' + i), 0 };
        int w = textw(l, 1) + 2 * BAR_PAD;
        if (i == curtag) { fillrect(x, w, &csel_bg); drawtext(x + BAR_PAD, ty, l, 1, &csel_fg); }
        else drawtext(x + BAR_PAD, ty, l, 1, &cfg);
        tagx[i] = x; tagw[i] = w; x += w;
    }

    int cw = zonewidth(CENTER);
    int cstart = (bw - cw) / 2;                     /* часы остаются в геометрическом центре */
    int cend = cstart + cw;
    int rightedge = bw - traywidth;
    int rightstart = MAX(cend, rightedge - zonewidth(RIGHT));
    drawzone(RIGHT, rightstart, ty, rightedge);
    drawzone(CENTER, cstart, ty, rightedge);
    drawzone(LEFT, x, ty, MIN(cstart, rightstart));

    {
        int leftend = x + zonewidth(LEFT);
        int limit = cw ? cstart : rightstart;
        int textx = leftend + BAR_PAD, title_end = textx;
#if SHOW_TITLE
        if (cur && visible(cur)) {
            gettitle(cur->win, buf, sizeof buf);
            int reserve = prompt_active
                ? textw("exec: ", 6) + textw(prompt_text, strlen(prompt_text)) + textw("_", 1) + BAR_PAD
                : 0;
            int maxw = limit - textx - 2 * BAR_PAD - reserve;
            if (maxw > 0) {
                int len = fitlen(buf, strlen(buf), maxw);
                drawtext(textx, ty, buf, len, &cfg);
                title_end = textx + textw(buf, len) + BAR_PAD;
            }
        }
#else
        (void)buf;
#endif
        if (prompt_active) {
            char prompt[sizeof prompt_text + 8];
            int maxw = limit - title_end - BAR_PAD;
            if (maxw > 0) {
                snprintf(prompt, sizeof prompt, "exec: %s_", prompt_text);
                int len = fitlen(prompt, strlen(prompt), maxw);
                drawtext(title_end, ty, prompt, len, &cfg);
            }
        }
    }
    XCopyArea(dpy, barpix, barwin, gc, 0, 0, bw, barh, 0, 0);
    XFlush(dpy);
}

/* ---- системный трей (XEMBED) ---- */
static void sendxembed(Window w, long msg, long detail, long d1, long d2) {
    XEvent e; memset(&e, 0, sizeof e);
    e.xclient.type = ClientMessage; e.xclient.window = w; e.xclient.message_type = xembed;
    e.xclient.format = 32;
    e.xclient.data.l[0] = CurrentTime; e.xclient.data.l[1] = msg; e.xclient.data.l[2] = detail;
    e.xclient.data.l[3] = d1; e.xclient.data.l[4] = d2;
    XSendEvent(dpy, w, False, NoEventMask, &e);
}

static int xembedflags(Window w, long *flags) {
    Atom t; int f, ok = 0; unsigned long n, b; unsigned char *p = NULL;
    if (XGetWindowProperty(dpy, w, xembedinfo, 0, 2, False, xembedinfo, &t, &f, &n, &b, &p) == Success && p) {
        if (n >= 2) { *flags = ((long *)p)[1]; ok = 1; }
        XFree(p);
    }
    return ok;
}

static void iconratio(Icon *i, int w, int h) {
    i->h = iconsize;
    i->w = (h > 0 && w != h) ? iconsize * w / h : iconsize;
    if (i->w < 1) i->w = iconsize;
    if (i->w > iconsize * 4) i->w = iconsize * 4;
}

static void trayupdate(void) {
    int total = 0;
    for (Icon *i = icons; i; i = i->next) if (i->mapped) total += i->w + TRAY_SPACING;
    traywidth = total ? total + TRAY_SPACING : 0;
    int x = mons[0].w - traywidth + TRAY_SPACING;
    for (Icon *i = icons; i; i = i->next) {
        if (!i->mapped) continue;
        XMoveResizeWindow(dpy, i->win, x, (barh - i->h) / 2, i->w, i->h);
        x += i->w + TRAY_SPACING;
    }
    bardirty = 1;
}

static void trayadd(Window w) {
    XWindowAttributes wa;
    long fl;
    if (wintoicon(w) || !XGetWindowAttributes(dpy, w, &wa)) return;
    Icon *i = calloc(1, sizeof *i);
    if (!i) return;
    i->win = w; i->mapped = 1;
    if (xembedflags(w, &fl) && !(fl & 1)) i->mapped = 0;
    iconratio(i, wa.width, wa.height);
    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask | ResizeRedirectMask);
    XReparentWindow(dpy, w, barwin, 0, 0);
    XSetWindowBackground(dpy, w, cbg.pixel);
    i->next = icons; icons = i;
    sendxembed(w, 0 /* EMBEDDED_NOTIFY */, 0, (long)barwin, 0);
    if (i->mapped) XMapRaised(dpy, w);
    trayupdate();
}

static void trayremove(Icon *i) {
    Icon **pp;
    for (pp = &icons; *pp && *pp != i; pp = &(*pp)->next);
    if (*pp) *pp = i->next;
    free(i);
    trayupdate();
}

static void traysetup(void) {
    char name[48];
    snprintf(name, sizeof name, "_NET_SYSTEM_TRAY_S%d", scr);
    traysel = XInternAtom(dpy, name, False);
    XSetSelectionOwner(dpy, traysel, barwin, CurrentTime);
    if (XGetSelectionOwner(dpy, traysel) != barwin) {
        fprintf(stderr, "kwm: не удалось занять %s (уже есть другой трей?)\n", name);
        return;
    }
    long horz = 0;
    XChangeProperty(dpy, barwin, trayorient, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&horz, 1);
    XEvent ev; memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage; ev.xclient.window = root; ev.xclient.message_type = manager;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime; ev.xclient.data.l[1] = traysel; ev.xclient.data.l[2] = barwin;
    XSendEvent(dpy, root, False, StructureNotifyMask, &ev);
}

static int bary(void) { return barbottom ? mons[0].y + mons[0].h - barh : mons[0].y; }

static void setupbar(void) {
    int w = mons[0].w;
    if (!barwin) {
        XSetWindowAttributes wa;
        wa.override_redirect = True; wa.background_pixel = cbg.pixel;
        wa.event_mask = ButtonPressMask | ExposureMask;
        barwin = XCreateWindow(dpy, root, mons[0].x, bary(), w, barh, 0, depth, CopyFromParent, vis,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &wa);
        barpix = XCreatePixmap(dpy, barwin, w, barh, depth);
        xftdraw = XftDrawCreate(dpy, barpix, vis, cmap);
        if (showbar) XMapRaised(dpy, barwin);
    } else {
        XMoveResizeWindow(dpy, barwin, mons[0].x, bary(), w, barh);
        XFreePixmap(dpy, barpix);
        barpix = XCreatePixmap(dpy, barwin, w, barh, depth);
        XftDrawChange(xftdraw, barpix);
    }
    trayupdate();
}

/* ---- виджеты ---- */
static int readfile(const char *p, char *buf, size_t n) {
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    if (!fgets(buf, n, f)) { fclose(f); return 0; }
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return 1;
}
static long readlong(const char *p) {
    char b[64];
    return readfile(p, b, sizeof b) ? atol(b) : -1;
}
/* запустить команду в фоне */
static void runsh(const char *cmd) {
    if (fork() == 0) {
        if (dpy) close(ConnectionNumber(dpy));
        setsid();
        signal(SIGCHLD, SIG_DFL);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(1);
    }
}
static int w_clock(char *buf, size_t n) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    return tm && strftime(buf, n, CLOCK_FMT, tm) > 0;
}
static int w_status(char *buf, size_t n) { snprintf(buf, n, "%s", status); return status[0] != 0; }

static int w_cpu(char *buf, size_t n) {
    static unsigned long long pt, pi;
    unsigned long long u, ni, s, i, io, irq, sirq, st;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return 0;
    if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &u, &ni, &s, &i, &io, &irq, &sirq, &st) != 8) {
        fclose(f); return 0;
    }
    fclose(f);
    unsigned long long idle = i + io, tot = u + ni + s + i + io + irq + sirq + st;
    int pct = 0;
    if (pt && tot > pt && idle >= pi) {
        unsigned long long dt = tot - pt, di = idle - pi;
        pct = (int)(100.0 * (double)(dt > di ? dt - di : 0) / (double)dt);
    }
    pt = tot; pi = idle;
    snprintf(buf, n, "cpu %d%%", pct);
    return 1;
}

static int w_mem(char *buf, size_t n) {
    char line[160];
    long total = -1, available = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "MemTotal: %ld", &total) == 1) continue;
        if (sscanf(line, "MemAvailable: %ld", &available) == 1) continue;
        if (total > 0 && available >= 0) break;
    }
    fclose(f);
    if (total <= 0 || available < 0) return 0;
    long used = total - available;
    if (used < 0) used = 0;
    snprintf(buf, n, "mem %.1fG", used / 1048576.0);
    return 1;
}

static int w_brightness(char *buf, size_t n) {
    DIR *d = opendir("/sys/class/backlight");
    struct dirent *e;
    char p[320];
    long cur_, max_ = -1;
    if (!d) return 0;
    while ((e = readdir(d)) && e->d_name[0] == '.');
    if (!e) { closedir(d); return 0; }
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", e->d_name);
    cur_ = readlong(p);
    snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", e->d_name);
    max_ = readlong(p);
    closedir(d);
    if (cur_ < 0 || max_ <= 0) return 0;
    snprintf(buf, n, "bri %ld%%", cur_ * 100 / max_);
    return 1;
}
static void c_brightness(Widget *w, int b) {
    if (b == Button4) runsh(BRI_UP);
    else if (b == Button5) runsh(BRI_DOWN);
    w->last = 0;
}

static int w_battery(char *buf, size_t n) {
    static const char *names[] = { "BAT0", "BAT1", "BAT2" };
    char p[128], st[32];
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", names[i]);
        long cap = readlong(p);
        if (cap < 0) continue;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", names[i]);
        if (!readfile(p, st, sizeof st)) st[0] = 0;
        snprintf(buf, n, "bat %ld%%%s", cap, st[0] == 'C' ? "+" : (cap <= 15 && st[0] == 'D') ? "!" : "");
        return 1;
    }
    return 0;
}

static int w_volume(char *buf, size_t n) {
    char line[256];
    int vol = -1, muted = 0;
    FILE *f = popen(VOL_GET, "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char *v = strstr(line, "Volume:");
        if (v) {
            double level = 0.0;
            if (sscanf(v + 7, " %lf", &level) == 1) vol = (int)(level * 100.0 + 0.5);
            if (strstr(line, "[MUTED]")) muted = 1;
        }
        for (char *p = strchr(line, '['); p; p = strchr(p + 1, '[')) {
            char *q = p + 1;
            while (isdigit((unsigned char)*q)) q++;
            if (q > p + 1 && *q == '%') vol = atoi(p + 1);
            else if (!strncmp(p, "[off]", 5)) muted = 1;
        }
    }
    pclose(f);
    if (vol < 0) return 0;
    if (muted) snprintf(buf, n, "vol mute");
    else snprintf(buf, n, "vol %d%%", vol);
    return 1;
}
static void c_volume(Widget *w, int b) {
    if (b == Button1) runsh(VOL_MUTE);
    else if (b == Button3) runsh(VOL_MIXER);
    else if (b == Button4) runsh(VOL_UP);
    else if (b == Button5) runsh(VOL_DOWN);
    w->last = 0;
}

static int kbdinfo(int *grp, int *ng, char *out, size_t n) {
    XkbStateRec st;
    if (XkbGetState(dpy, XkbUseCoreKbd, &st) != Success) return 0;
    XkbDescPtr d = XkbAllocKeyboard();
    if (!d) return 0;
    if (XkbGetNames(dpy, XkbGroupNamesMask, d) != Success || !d->names) { XkbFreeKeyboard(d, 0, True); return 0; }
    int cnt = 0;
    for (int i = 0; i < XkbNumKbdGroups; i++) if (d->names->groups[i]) cnt = i + 1;
    *grp = st.group; *ng = cnt ? cnt : 1;
    char *nm = NULL;
    if (st.group < XkbNumKbdGroups && d->names->groups[st.group]) nm = XGetAtomName(dpy, d->names->groups[st.group]);
    if (!nm) snprintf(out, n, "%d", st.group + 1);
    else if (!strncasecmp(nm, "Eng", 3)) snprintf(out, n, "EN");
    else if (!strncasecmp(nm, "Ukr", 3)) snprintf(out, n, "UA");
    else if (!strncasecmp(nm, "Rus", 3)) snprintf(out, n, "RU");
    else snprintf(out, n, "%c%c", toupper((unsigned char)nm[0]), nm[1] ? toupper((unsigned char)nm[1]) : ' ');
    if (nm) XFree(nm);
    XkbFreeKeyboard(d, 0, True);
    return 1;
}
static int w_kbd(char *buf, size_t n) {
    int g, ng;
    return kbdinfo(&g, &ng, buf, n);
}
static void c_kbd(Widget *w, int b) {
    char tmp[16];
    int g, ng;
    (void)b;
    if (kbdinfo(&g, &ng, tmp, sizeof tmp) && ng > 1) {
        XkbLockGroup(dpy, XkbUseCoreKbd, (g + 1) % ng);
        XFlush(dpy);
    }
    w->last = 0;
}


static int getlevel(const char *cmd, char *buf, size_t n) {
    FILE *f = popen(cmd, "r");
    if (!f) return 0;
    int ok = fgets(buf, n, f) != NULL;
    pclose(f);
    if (!ok) return 0;
    buf[strcspn(buf, "\r\n")] = 0;
    return 1;
}

static int w_mic(char *buf, size_t n) {
    char line[128];
    if (!getlevel(MIC_GET, line, sizeof line)) return 0;
    char *p = strstr(line, "Volume:");
    if (p) {
        double v = 0.0;
        if (sscanf(p + 7, " %lf", &v) == 1) {
            snprintf(buf, n, "mic %d%%%s", (int)(v * 100.0 + 0.5), strstr(line, "[MUTED]") ? " mute" : "");
            return 1;
        }
    }
    int pct = -1;
    for (p = strchr(line, '['); p; p = strchr(p + 1, '['))
        if (sscanf(p, "[%d%%]", &pct) == 1) break;
    if (pct < 0) return 0;
    snprintf(buf, n, "mic %d%%%s", pct, strstr(line, "[off]") ? " mute" : "");
    return 1;
}

static void c_mic(Widget *w, int b) {
    if (b == Button1) runsh(MIC_MUTE);
    else if (b == Button3) runsh(MIC_MIXER);
    else if (b == Button4) runsh(MIC_UP);
    else if (b == Button5) runsh(MIC_DOWN);
    w->last = 0;
}

static void updatewidgets(void) {
    time_t now = time(NULL);
    char buf[sizeof widgets[0].text];
    for (int i = 0; i < LENGTH(widgets); i++) {
        Widget *w = &widgets[i];
        if (!w->enabled) continue;
        if (w->last && now - w->last < w->interval) continue;
        buf[0] = 0;
        if (!w->update(buf, sizeof buf)) buf[0] = 0;
        w->last = now;
        if (strcmp(buf, w->text)) { snprintf(w->text, sizeof w->text, "%s", buf); bardirty = 1; }
    }
}

/* ---- мониторы ---- */
static void updategeom(void) {
    int n = 0;
    XineramaScreenInfo *si = NULL;
    nmon = 0;
    if (XineramaIsActive(dpy) && (si = XineramaQueryScreens(dpy, &n))) {
        for (int i = 0; i < n && nmon < MAXMON; i++) {
            int dup = 0;
            for (int j = 0; j < nmon; j++)
                if (mons[j].x == si[i].x_org && mons[j].y == si[i].y_org) dup = 1;
            if (dup) continue;
            mons[nmon++] = (Mon){ si[i].x_org, si[i].y_org, si[i].width, si[i].height };
        }
        XFree(si);
    }
    if (!nmon) { mons[0] = (Mon){ 0, 0, DisplayWidth(dpy, scr), DisplayHeight(dpy, scr) }; nmon = 1; }
    /* слева направо: монитор 0 несёт бар */
    for (int i = 1; i < nmon; i++)
        for (int j = i; j > 0 && mons[j].x < mons[j - 1].x; j--) { Mon t = mons[j]; mons[j] = mons[j - 1]; mons[j - 1] = t; }
    for (Client *c = clients; c; c = c->next) if (c->mon >= nmon) c->mon = 0;
    setupbar();
    arrange();
}

/* ---- действия ---- */
static void spawn(const Arg *a) {
    if (fork() == 0) {
        if (dpy) close(ConnectionNumber(dpy));
        setsid();
        signal(SIGCHLD, SIG_DFL);
        execvp(a->com[0], (char *const *)a->com);
        _exit(1);
    }
}
static void clearcompletion(void) {
    for (int i = 0; i < prompt_nmatches; i++) free(prompt_matches[i]);
    prompt_nmatches = 0;
    prompt_match_index = -1;
}
static void addcompletion(const char *name, const char *prefix, const char *dir, int command) {
    if (strncmp(name, prefix, strlen(prefix)) || prompt_nmatches >= 256) return;
    char path[1024], value[1024];
    if (dir && *dir) snprintf(path, sizeof path, "%s/%s", dir, name);
    else snprintf(path, sizeof path, "%s", name);
    struct stat st;
    if (command) {
        if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || access(path, X_OK) < 0) return;
        snprintf(value, sizeof value, "%s", name);
    } else {
        snprintf(value, sizeof value, "%s", name);
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
            strncat(value, "/", sizeof value - strlen(value) - 1);
    }
    for (int i = 0; i < prompt_nmatches; i++)
        if (!strcmp(prompt_matches[i], value)) return;
    prompt_matches[prompt_nmatches++] = strdup(value);
}
static void collectdir(const char *dir, const char *prefix, int path_commands) {
    DIR *dp = opendir(dir && *dir ? dir : ".");
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (de->d_name[0] == '.' && prefix[0] != '.') continue;
        addcompletion(de->d_name, prefix, dir, path_commands);
    }
    closedir(dp);
}
static void completeprompt(void) {
    clearcompletion();
    size_t len = strlen(prompt_text), start = len;
    while (start && !isspace((unsigned char)prompt_text[start-1])) start--;
    char token[512];
    size_t plen = len - start;
    memcpy(token, prompt_text + start, plen);
    token[plen] = 0;
    int firstword = 1;
    for (size_t i = 0; i < start; i++)
        if (!isspace((unsigned char)prompt_text[i])) { firstword = 0; break; }
    if (firstword && !strchr(token, '/')) {
        const char *env = getenv("PATH");
        char *paths = env ? strdup(env) : NULL;
        if (paths) {
            char *save = NULL;
            for (char *d = strtok_r(paths, ":", &save); d; d = strtok_r(NULL, ":", &save))
                collectdir(d, token, 1);
            free(paths);
        }
    } else {
        char *slash = strrchr(token, '/');
        if (slash) {
            char dir[512], prefix[512];
            size_t dn = (size_t)(slash-token);
            if (!dn) strcpy(dir, "/");
            else { memcpy(dir, token, dn); dir[dn] = 0; }
            strcpy(prefix, slash+1);
            collectdir(dir, prefix, 0);
        } else collectdir(".", token, 0);
    }
    if (prompt_nmatches) {
        prompt_match_index = 0;
        snprintf(prompt_saved, sizeof prompt_saved, "%s", prompt_text);
        prompt_saved[start] = 0;
        /* Replace the partially typed token; do not append to it. */
        prompt_text[start] = '\0';
        strncat(prompt_text, prompt_matches[0], sizeof prompt_text-strlen(prompt_text)-1);
        if (prompt_nmatches == 1)
            strncat(prompt_text, " ", sizeof prompt_text-strlen(prompt_text)-1);
    }
}
static void runprompt(const Arg *a) {
    (void)a;
    prompt_active = 1;
    prompt_text[0] = '\0';
    clearcompletion();
    if (XGrabKeyboard(dpy, root, True, GrabModeAsync, GrabModeAsync, CurrentTime) != GrabSuccess) {
        prompt_active = 0;
        return;
    }
    bardirty = 1;
}
static void promptkey(XKeyEvent *ev) {
    KeySym ks = NoSymbol;
    char ch[32];
    int len = XLookupString(ev, ch, sizeof ch, &ks, NULL);
    if (ks == XK_Escape) {
        prompt_active = 0; clearcompletion();
        XUngrabKeyboard(dpy, CurrentTime);
    } else if (ks == XK_Return || ks == XK_KP_Enter) {
        if (prompt_text[0]) {
            pid_t pid = fork();
            if (pid == 0) {
                if (dpy) close(ConnectionNumber(dpy));
                setsid(); signal(SIGCHLD, SIG_DFL);
                execl("/bin/sh", "sh", "-c", prompt_text, (char *)NULL);
                _exit(127);
            }
        }
        prompt_active = 0; clearcompletion();
        XUngrabKeyboard(dpy, CurrentTime);
    } else if (ks == XK_Tab) {
        if (prompt_nmatches && prompt_match_index >= 0) {
            prompt_text[0] = 0;
            strncat(prompt_text, prompt_saved, sizeof prompt_text-1);
            prompt_match_index = (prompt_match_index+1) % prompt_nmatches;
            strncat(prompt_text, prompt_matches[prompt_match_index],
                    sizeof prompt_text-strlen(prompt_text)-1);
            if (prompt_nmatches == 1)
                strncat(prompt_text, " ", sizeof prompt_text-strlen(prompt_text)-1);
        } else completeprompt();
    } else if (ks == XK_BackSpace) {
        clearcompletion();
        size_t n = strlen(prompt_text);
        if (n) {
            do { n--; }
            while (n && (((unsigned char)prompt_text[n] & 0xC0) == 0x80));
            prompt_text[n] = '\0';
        }
    } else if (len > 0 && (unsigned char)ch[0] >= 32 && (unsigned char)ch[0] != 127) {
        clearcompletion();
        size_t n = strlen(prompt_text);
        if (n + (size_t)len < sizeof prompt_text) {
            memcpy(prompt_text+n, ch, (size_t)len);
            prompt_text[n+len] = '\0';
        }
    }
    bardirty = 1;
}
static void killclient(const Arg *a) {
    (void)a;
    if (cur && !sendevent(cur->win, wmdelete)) XKillClient(dpy, cur->win);
}
static void togglefs(const Arg *a) { (void)a; if (cur) setfullscreen(cur, !cur->fs); }
static void togglefloat(const Arg *a) {
    (void)a;
    if (!cur || cur->fs) return;
    if (!cur->floating) {
        int ax, ay, aw, ah;
        workarea(cur->mon, &ax, &ay, &aw, &ah);
        cur->w = aw * 6 / 10; cur->h = ah * 6 / 10;
        centerfloat(cur);
    }
    cur->floating = !cur->floating;
    arrange();
    focus(cur);
}
static void setbar(int on) {
    showbar = on;
    if (showbar) { XMapRaised(dpy, barwin); bardirty = 1; } else XUnmapWindow(dpy, barwin);
    arrange();
}
static void togglebar(const Arg *a) { (void)a; setbar(!showbar); }
static void setbarpos(int bottom) {
    barbottom = bottom;
    setupbar();
    arrange();
}
static void togglebarpos(const Arg *a) { (void)a; setbarpos(!barbottom); }

static void zoom(const Arg *a) {
    (void)a;
    if (!cur || cur->floating || cur->fs) return;
    Client *c = cur;
    if (c == clients) {
        Client *n;
        for (n = c->next; n && (!visible(n) || n->floating || n->fs || n->mon != c->mon); n = n->next);
        if (!n) return;
        c = n;
    }
    Client **pp;
    for (pp = &clients; *pp && *pp != c; pp = &(*pp)->next);
    if (*pp) *pp = c->next;
    c->next = clients; clients = c;
    arrange();
    updateclientlists();
    focus(c);
}
static void changemfact(const Arg *a) {
    TagState *t = &ts[curtag];
    t->mfact += a->i / 100.0f;
    if (t->mfact < 0.1f) t->mfact = 0.1f;
    if (t->mfact > 0.9f) t->mfact = 0.9f;
    arrange();
}
static void incmaster(const Arg *a) {
    TagState *t = &ts[curtag];
    t->nmaster += a->i;
    if (t->nmaster < 0) t->nmaster = 0;
    arrange();
}
static void focusnext(const Arg *a) {
    Client *c, *p = NULL;
    if (a->i > 0) {
        for (c = cur ? cur->next : clients; c && !visible(c); c = c->next);
        if (!c) for (c = clients; c && !visible(c); c = c->next);
        if (c) focus(c);
    } else {
        for (c = clients; c && c != cur; c = c->next) if (visible(c)) p = c;
        if (!p) for (c = cur ? cur->next : clients; c; c = c->next) if (visible(c)) p = c;
        if (p) focus(p);
    }
}
static void focusmon(const Arg *a) {
    (void)a;
    if (nmon < 2) return;
    int t = ((cur ? cur->mon : pointermon()) + 1) % nmon;
    Client *c;
    for (c = clients; c; c = c->next) if (visible(c) && c->mon == t) break;
    XWarpPointer(dpy, None, root, 0, 0, 0, 0, mons[t].x + mons[t].w / 2, mons[t].y + mons[t].h / 2);
    focus(c);
}
static void movemon(const Arg *a) {
    (void)a;
    if (!cur || nmon < 2) return;
    cur->mon = (cur->mon + 1) % nmon;
    if (cur->floating) centerfloat(cur);
    arrange();
    focus(cur);
}
static void rescan(const Arg *a) { (void)a; updategeom(); }
static void quit(const Arg *a) { (void)a; running = 0; }

static void view(const Arg *a) {
    int t = a->i;
    if (t < 0 || t >= NTAGS || t == curtag) return;
    curtag = t;
    arrange();
    Client *c = tagfocus[t];
    if (!c || c->tag != t) c = firstvisible();
    focus(c);
}
static void movetotag(const Arg *a) {
    int t = a->i;
    if (!cur || t < 0 || t >= NTAGS || t == curtag) return;
    Client *c = cur;
    if (tagfocus[c->tag] == c) tagfocus[c->tag] = NULL;
    c->tag = t;
    cur = NULL;
    arrange();
    focus(firstvisible());
}

/* ---- клавиши и кнопки ---- */
#define CLEAN(m) ((m) & ~(LockMask | numlockmask) & \
                  (ShiftMask | ControlMask | Mod1Mask | Mod2Mask | Mod3Mask | Mod4Mask | Mod5Mask))

static void updatenumlock(void) {
    numlockmask = 0;
    XModifierKeymap *m = XGetModifierMapping(dpy);
    if (!m) return;
    KeyCode nl = XKeysymToKeycode(dpy, XK_Num_Lock);
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < m->max_keypermod; j++)
            if (nl && m->modifiermap[i * m->max_keypermod + j] == nl) numlockmask = 1u << i;
    XFreeModifiermap(m);
}

static void grabkeys(void) {
    updatenumlock();
    unsigned int mods[] = { 0, LockMask, numlockmask, numlockmask | LockMask };
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    for (int k = 0; k < LENGTH(keys); k++) {
        KeyCode code = XKeysymToKeycode(dpy, keys[k].keysym);
        if (!code) continue;
        for (int m = 0; m < 4; m++)
            XGrabKey(dpy, code, keys[k].mod | mods[m], root, True, GrabModeAsync, GrabModeAsync);
    }
    XUngrabButton(dpy, AnyButton, AnyModifier, root);
    for (int b = 0; b < 2; b++)
        for (int m = 0; m < 4; m++)
            XGrabButton(dpy, b ? Button3 : Button1, MOD | mods[m], root, True,
                        ButtonPressMask | ButtonReleaseMask, GrabModeAsync, GrabModeAsync, None, None);
}

/* ---- обработчики событий ---- */
static void keypress(XEvent *e) {
    XKeyEvent *ev = &e->xkey;
    if (prompt_active) { promptkey(ev); return; }
    unsigned int st = CLEAN(ev->state);
    for (int k = 0; k < LENGTH(keys); k++)
        /* сравниваем по keycode: работает в любой раскладке (рус/укр тоже) */
        if (ev->keycode == XKeysymToKeycode(dpy, keys[k].keysym) && st == keys[k].mod)
            keys[k].func(&keys[k].arg);
}

static void barclick(XButtonEvent *ev) {
    if (ev->button == Button1) {
        for (int i = 0; i < NTAGS; i++)
            if (tagw[i] && ev->x >= tagx[i] && ev->x < tagx[i] + tagw[i]) {
                Arg a = { .i = i }; view(&a); return;
            }
    }
    for (int i = 0; i < LENGTH(widgets); i++) {
        Widget *w = &widgets[i];
        if (w->enabled && w->hw && ev->x >= w->hx && ev->x < w->hx + w->hw) {
            if (w->click) w->click(w, ev->button);
            return;
        }
    }
    if (ev->button == Button4) { Arg a = { .i = curtag - 1 }; view(&a); }
    else if (ev->button == Button5) { Arg a = { .i = curtag + 1 }; view(&a); }
}

static void buttonpress(XEvent *e) {
    XButtonEvent *ev = &e->xbutton;
    if (ev->window == barwin) { barclick(ev); return; }
    if (!ev->subwindow || (ev->button != Button1 && ev->button != Button3)) return;
    Client *c = wintoclient(ev->subwindow);
    if (!c || c->fs) return;
    focus(c);
    if (!c->floating) {
        int bw;
        geom(c, &c->x, &c->y, &c->w, &c->h, &bw);
        c->floating = 1;
        arrange();
        focus(c);
    }
    if (XGrabPointer(dpy, root, True, PointerMotionMask | ButtonReleaseMask,
                     GrabModeAsync, GrabModeAsync, None, None, CurrentTime) != GrabSuccess)
        return;
    drag.c = c; drag.button = ev->button;
    drag.sx = ev->x_root; drag.sy = ev->y_root;
    drag.ox = c->x; drag.oy = c->y; drag.ow = c->w; drag.oh = c->h;
}

static void motionnotify(XEvent *e) {
    if (!drag.c) return;
    while (XCheckTypedEvent(dpy, MotionNotify, e));
    XMotionEvent *ev = &e->xmotion;
    int dx = ev->x_root - drag.sx, dy = ev->y_root - drag.sy;
    Client *c = drag.c;
    if (drag.button == Button1) { c->x = drag.ox + dx; c->y = drag.oy + dy; }
    else { c->w = MAX(50, drag.ow + dx); c->h = MAX(50, drag.oh + dy); }
    place(c);
}

static void buttonrelease(XEvent *e) {
    (void)e;
    if (!drag.c) return;
    Client *c = drag.c;
    XUngrabPointer(dpy, CurrentTime);
    drag.c = NULL;
    c->mon = monat(c->x + c->w / 2, c->y + c->h / 2);
    arrange();
}

static void maprequest(XEvent *e) {
    Window w = e->xmaprequest.window;
    if (wintoclient(w)) return;
    manage(w);
}

static void configurerequest(XEvent *e) {
    XConfigureRequestEvent *ev = &e->xconfigurerequest;
    Client *c = wintoclient(ev->window);
    if (c) {
        if (c->floating && !c->fs) {
            if (ev->value_mask & CWWidth) c->w = ev->width;
            if (ev->value_mask & CWHeight) c->h = ev->height;
            if (ev->value_mask & CWX) c->x = ev->x;
            if (ev->value_mask & CWY) c->y = ev->y;
            if (visible(c)) place(c);
        } else sendconfigure(c);
    } else {
        XWindowChanges wc;
        wc.x = ev->x; wc.y = ev->y; wc.width = ev->width; wc.height = ev->height;
        wc.border_width = ev->border_width; wc.sibling = ev->above; wc.stack_mode = ev->detail;
        XConfigureWindow(dpy, ev->window, ev->value_mask, &wc);
    }
}

static void clientmessage(XEvent *e) {
    XClientMessageEvent *m = &e->xclient;
    if (m->window == barwin && m->message_type == trayopcode) {
        if (m->data.l[1] == 0) trayadd((Window)m->data.l[2]);
        return;
    }
    Client *c = wintoclient(m->window);
    if (!c) return;
    if (m->message_type == netwmstate) {
        if ((Atom)m->data.l[1] == netfullscreen || (Atom)m->data.l[2] == netfullscreen)
            setfullscreen(c, m->data.l[0] == 1 || (m->data.l[0] == 2 && !c->fs));
    } else if (m->message_type == netactive) {
        if (c->tag != curtag) { Arg a = { .i = c->tag }; view(&a); }
        focus(c);
    }
}

static void unmapnotify(XEvent *e) {
    Window w = e->xunmap.window;
    Client *c = wintoclient(w);
    Icon *i = wintoicon(w);
    if (c) unmanage(c);
    else if (i && i->mapped) XMapRaised(dpy, w); /* иконки иногда сами себя анмапят */
}

static void destroynotify(XEvent *e) {
    Window w = e->xdestroywindow.window;
    Client *c = wintoclient(w);
    Icon *i = wintoicon(w);
    if (c) unmanage(c);
    else if (i) trayremove(i);
}

static void reparentnotify(XEvent *e) {
    Icon *i = wintoicon(e->xreparent.window);
    if (i && e->xreparent.parent != barwin) trayremove(i);
}

static void resizerequest(XEvent *e) {
    Icon *i = wintoicon(e->xresizerequest.window);
    if (i) { iconratio(i, e->xresizerequest.width, e->xresizerequest.height); trayupdate(); }
}

static void enternotify(XEvent *e) {
    XCrossingEvent *ev = &e->xcrossing;
    if ((ev->mode != NotifyNormal || ev->detail == NotifyInferior) && ev->window != root) return;
    Client *c = wintoclient(ev->window);
    if (c && c != cur && visible(c)) focus(c);
}

static void focusin(XEvent *e) {
    if (cur && e->xfocus.window != cur->win)
        XSetInputFocus(dpy, cur->win, RevertToPointerRoot, CurrentTime);
}

static void propertynotify(XEvent *e) {
    XPropertyEvent *p = &e->xproperty;
    Icon *i;
    if (p->window == root && p->atom == XA_WM_NAME) {
        updatestatus(); bardirty = 1;
    } else if ((i = wintoicon(p->window)) && p->atom == xembedinfo) {
        long fl;
        if (xembedflags(i->win, &fl)) {
            int m = fl & 1;
            if (m != i->mapped) {
                i->mapped = m;
                if (m) XMapRaised(dpy, i->win); else XUnmapWindow(dpy, i->win);
                trayupdate();
            }
        }
    } else if (cur && p->window == cur->win && (p->atom == XA_WM_NAME || p->atom == netwmname)) {
        bardirty = 1;
    }
}

static void configurenotify(XEvent *e) {
    if (e->xconfigure.window == root) updategeom();
}

static void mappingnotify(XEvent *e) {
    XRefreshKeyboardMapping(&e->xmapping);
    if (e->xmapping.request == MappingKeyboard || e->xmapping.request == MappingModifier) grabkeys();
}

static void handle(XEvent *e) {
    switch (e->type) {
    case KeyPress:         keypress(e); break;
    case ButtonPress:      buttonpress(e); break;
    case ButtonRelease:    buttonrelease(e); break;
    case MotionNotify:     motionnotify(e); break;
    case MapRequest:       maprequest(e); break;
    case ConfigureRequest: configurerequest(e); break;
    case ConfigureNotify:  configurenotify(e); break;
    case ClientMessage:    clientmessage(e); break;
    case UnmapNotify:      unmapnotify(e); break;
    case DestroyNotify:    destroynotify(e); break;
    case ReparentNotify:   reparentnotify(e); break;
    case ResizeRequest:    resizerequest(e); break;
    case EnterNotify:      enternotify(e); break;
    case FocusIn:          focusin(e); break;
    case PropertyNotify:   propertynotify(e); break;
    case MappingNotify:    mappingnotify(e); break;
    case Expose:           if (e->xexpose.window == barwin) bardirty = 1; break;
    default: break;
    }
}

/* ---- инициализация ---- */
static void setupatoms(void) {
    wmprotocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    wmdelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    wmtakefocus = XInternAtom(dpy, "WM_TAKE_FOCUS", False);
    netwmname = XInternAtom(dpy, "_NET_WM_NAME", False);
    utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    netwmstate = XInternAtom(dpy, "_NET_WM_STATE", False);
    netfullscreen = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
    netactive = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    netclients = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
    netclientsstacking = XInternAtom(dpy, "_NET_CLIENT_LIST_STACKING", False);
    netsupported = XInternAtom(dpy, "_NET_SUPPORTED", False);
    netcheck = XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False);
    nettype = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    nettype_dialog = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    nettype_utility = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_UTILITY", False);
    nettype_splash = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_SPLASH", False);
    nettype_toolbar = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_TOOLBAR", False);
    nettype_menu = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_MENU", False);
    trayopcode = XInternAtom(dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
    manager = XInternAtom(dpy, "MANAGER", False);
    xembed = XInternAtom(dpy, "_XEMBED", False);
    xembedinfo = XInternAtom(dpy, "_XEMBED_INFO", False);
    trayorient = XInternAtom(dpy, "_NET_SYSTEM_TRAY_ORIENTATION", False);
}

static void setupewmh(void) {
    Window chk = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
    XChangeProperty(dpy, chk, netcheck, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&chk, 1);
    XChangeProperty(dpy, chk, netwmname, utf8, 8, PropModeReplace, (unsigned char *)"kwm", 3);
    XChangeProperty(dpy, root, netcheck, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&chk, 1);
    Atom sup[] = { netsupported, netcheck, netwmstate, netfullscreen, netactive,
                   netclients, netclientsstacking, netwmname };
    XChangeProperty(dpy, root, netsupported, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)sup, LENGTH(sup));
    updateclientlists();
}

static void scan(void) {
    Window d1, d2, *wins = NULL;
    unsigned int n;
    if (XQueryTree(dpy, root, &d1, &d2, &wins, &n)) {
        for (unsigned int i = 0; i < n; i++) {
            XWindowAttributes wa;
            if (!XGetWindowAttributes(dpy, wins[i], &wa) || wa.override_redirect || wa.map_state != IsViewable)
                continue;
            manage(wins[i]);
        }
        if (wins) XFree(wins);
    }
}

static void autostart(void) {
    const char *home = getenv("HOME");
    char path[512];
    if (!home) return;
    snprintf(path, sizeof path, "%s/.config/kwm/autostart.sh", home);
    if (access(path, X_OK) == 0) {
        const char *cmd[] = { path, NULL };
        Arg a = { .com = cmd };
        spawn(&a);
    }
}

static void cleanup(void) {
    /* вернуть иконки трея на root, иначе они умрут вместе с баром */
    for (Icon *i = icons; i; i = i->next) {
        XUnmapWindow(dpy, i->win);
        XReparentWindow(dpy, i->win, root, 0, 0);
    }
    for (Client *c = clients; c; c = c->next) {
        int x, y, w, h, bw;
        geom(c, &x, &y, &w, &h, &bw);
        XMoveWindow(dpy, c->win, visible(c) ? x : 0, visible(c) ? y : 0);
    }
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    XDeleteProperty(dpy, root, netactive);
    XDeleteProperty(dpy, root, netclients);
    XDeleteProperty(dpy, root, netclientsstacking);
    XDeleteProperty(dpy, root, netsupported);
    XDeleteProperty(dpy, root, netcheck);
    XSync(dpy, False);
}

static void sigchld(int sig) {
    int e = errno;
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0);
    errno = e;
}

int main(void) {
    struct sigaction sa;
    if (!(dpy = XOpenDisplay(NULL))) die("не удалось открыть дисплей");
    sa.sa_handler = sigchld; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    scr = DefaultScreen(dpy);
    root = RootWindow(dpy, scr);
    vis = DefaultVisual(dpy, scr);
    cmap = DefaultColormap(dpy, scr);
    depth = DefaultDepth(dpy, scr);

    XSetErrorHandler(xerrorstart);
    XSelectInput(dpy, root, SubstructureRedirectMask);
    XSync(dpy, False);
    XSetErrorHandler(xerror);

    setupatoms();
    for (int i = 0; i < NTAGS; i++) ts[i] = (TagState){ NMASTER, MFACT };

    font = XftFontOpenName(dpy, scr, BAR_FONT);
    if (!font) font = XftFontOpenName(dpy, scr, "fixed");
    if (!font) die("не удалось загрузить шрифт");
    barh = font->ascent + font->descent + 6;
    iconsize = MAX(8, barh - 4);

    if (!XftColorAllocName(dpy, vis, cmap, BAR_FG, &cfg) ||
        !XftColorAllocName(dpy, vis, cmap, BAR_BG, &cbg) ||
        !XftColorAllocName(dpy, vis, cmap, BAR_SEL_FG, &csel_fg) ||
        !XftColorAllocName(dpy, vis, cmap, BAR_SEL_BG, &csel_bg) ||
        !XftColorAllocName(dpy, vis, cmap, BORDER_COLOR, &cborder))
        die("не удалось выделить цвета");
    gc = XCreateGC(dpy, root, 0, NULL);

    XDefineCursor(dpy, root, XCreateFontCursor(dpy, XC_left_ptr));
    setupewmh();
    updatestatus();
    updategeom();
    traysetup();
    grabkeys();
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | StructureNotifyMask |
                            PropertyChangeMask);
    scan();
    autostart();
    focus(firstvisible());

    int xfd = ConnectionNumber(dpy);
    while (running) {
        XEvent ev;
        while (running && XPending(dpy)) {
            XNextEvent(dpy, &ev);
            handle(&ev);
        }
        updatewidgets();
        if (bardirty) drawbar();

        fd_set fds;
        struct timeval tv = { 1, 0 };
        FD_ZERO(&fds); FD_SET(xfd, &fds);
        select(xfd + 1, &fds, NULL, NULL, &tv);
    }
    cleanup();
    XCloseDisplay(dpy);
    return 0;
}
