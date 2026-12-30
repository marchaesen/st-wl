/* See LICENSE for license details. */
#include <errno.h>
#include <math.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>
#include <fcntl.h>
/* for BTN_* definitions */
#include <linux/input.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <wld/wld.h>
#include <wld/wayland.h>
#include <wchar.h>
#include <stdbool.h>

char *argv0;
#include "arg.h"
#include "st.h"
#include "win.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-protocol.h"
#include "primary-selection-client-protocol.h"

#if KITTY_GRAPHICS_PATCH
#include <wld/pixman.h>
#include "graphics.h"
#endif // KITTY_GRAPHICS_PATCH

static char *font = "JetBrainsMono Nerd Font:antialias=true:hintstyle=hintfull";

#if SIXEL_PATCH
#include "sixel.h"
#endif // SIXEL_PATCH

#define DRAW_BUF_SIZ  20*1024

typedef struct {
	uint mask;
	int axis;
	int dir;
	void (*func)(const Arg *);
  const Arg arg;
  int screen;
} Axiskey;

#if KITTY_GRAPHICS_PATCH
typedef struct {
	uint mask;
	uint32_t button;
	void (*func)(const Arg *);
	const Arg arg;
	uint release;
} Mousekey;
#endif // KITTY_GRAPHICS_PATCH

#if CSI_22_23_PATCH
/* size of title stack */
#define TITLESTACKSIZE 8
#endif // CSI_22_23_PATCH

/* Key modifiers */
#define MOD_MASK_ANY    UINT_MAX
#define MOD_MASK_NONE   0
#define MOD_MASK_CTRL   (1<<0)
#define MOD_MASK_ALT    (1<<1)
#define MOD_MASK_SHIFT  (1<<2)
#define MOD_MASK_LOGO   (1<<3)

#define AXIS_VERTICAL   WL_POINTER_AXIS_VERTICAL_SCROLL

/* Client-Side Decorations (CSD) */
#define CSD_TITLEBAR_HEIGHT 30
#define CSD_BORDER_WIDTH    4
#define CSD_BTN_W          30
#define CSD_CLOSE_BTN_W    CSD_BTN_W
#define CSD_MAXIMIZE_BTN_W CSD_BTN_W
#define CSD_MINIMIZE_BTN_W CSD_BTN_W
#define CSD_TITLEBAR_COLOR  0xFF333333
#define CSD_BORDER_COLOR    0xFF333333
#define CSD_TITLE_COLOR     0xFFCCCCCC
#define CSD_CLOSE_HOVER_BG  0xFFCC0000
#define CSD_BTN_HOVER_BG    0xFF555555
#define CSD_CLOSE_COLOR     0xFFCCCCCC
#define CSD_BTN_COLOR       0xFFCCCCCC

/* function definitions used in config.h */
static void clipcopy(const Arg *);
static void clippaste(const Arg *);
static void numlock(const Arg *);
static void selpaste(const Arg *);
static void ttysend(const Arg *);
static void zoom(const Arg *);
static void zoomabs(const Arg *);
static void zoomreset(const Arg *);
#if KITTY_GRAPHICS_PATCH
static void previewimage(const Arg *);
static void showimageinfo(const Arg *);
static void togglegrdebug(const Arg *);
static void dumpgrstate(const Arg *);
static void unloadimages(const Arg *);
static void toggleimages(const Arg *);
#endif // KITTY_GRAPHICS_PATCH

#include "patch/st_include.h"
#include "patch/x_include.h"

/* config.h for applying patches and the configuration. */
#include "config.h"

/* Macros */
#define IS_FLAG_SET(g, flag)		((g.mode & (flag)) != 0)
#define IS_SET(flag)		(IS_FLAG_SET(win, (flag)))

typedef struct {
	struct xkb_context *ctx;
	struct xkb_keymap *keymap;
	struct xkb_state *state;
	struct xkb_compose_table *compose_table;
	struct xkb_compose_state *compose_state;
	xkb_mod_index_t ctrl, alt, shift, logo;
	unsigned int mods;
} XKB;

typedef struct {
	struct wl_display *dpy;
	struct wl_compositor *cmp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_keyboard *keyboard;
	struct wl_pointer *pointer;
	struct wl_data_device_manager *datadevmanager;
	struct wl_data_device *datadev;
	struct wl_data_offer *seloffer;
	struct zwp_primary_selection_device_manager_v1 *primseldevmanager;
	struct zwp_primary_selection_device_v1 *primseldev;
	struct zwp_primary_selection_offer_v1 *primseloffer;
	struct wl_surface *surface;
	struct wl_buffer *buffer;
	struct xdg_wm_base *wm;
	struct xdg_surface *xdgsurface;
	struct xdg_toplevel *xdgtoplevel;
	struct zxdg_decoration_manager_v1 *decoration_manager;
	struct zxdg_toplevel_decoration_v1 *csd_decoration;
	XKB xkb;
	bool configured;
	int px, py; /* pointer x and y */
	struct wl_callback * framecb;
	uint32_t globalserial; /* global event serial */
	bool needdraw;
	bool resized;
	bool fullscreen_state;

	/* CSD related state */
	bool csd_enabled ;
	/* CSD state */
	char csd_title[256];
	bool csd_close_hover;
	bool csd_maximize_hover;
	bool csd_minimize_hover;
	bool csd_maximized;
	uint32_t csd_pointer_serial;
	struct wl_pointer *csd_pointer;

	/* CSD cursor types */
	struct wl_cursor *cursor_default;
	struct wl_cursor *cursor_top;
	struct wl_cursor *cursor_topbar;
	struct wl_cursor *cursor_bottom;
	struct wl_cursor *cursor_left;
	struct wl_cursor *cursor_right;
	struct wl_cursor *cursor_top_left;
	struct wl_cursor *cursor_top_right;
	struct wl_cursor *cursor_bottom_left;
	struct wl_cursor *cursor_bottom_right;
	struct wl_cursor *csd_current_cursor;
} Wayland;

typedef struct {
	struct wl_data_source *source;
	char *primary;
	uint32_t tclick1;
	uint32_t tclick2;
} WlSelection;

typedef struct {
	struct zwp_primary_selection_source_v1 *source;
	char *text;
} WlPrimSelection;

typedef struct {
	struct wl_cursor_theme *theme;
	struct wl_cursor *cursor;
	struct wl_surface *surface;
} Cursor;

typedef struct {
	struct wld_context *ctx;
	struct wld_font_context *fontctx;
	struct wld_renderer *renderer;
	struct wld_buffer *buffer;
} WLD;

typedef struct {
	char str[32];
	uint32_t key;
	int len;
	bool started;
	struct timespec last;
} Repeat;

static int evcol(int);
static int evrow(int);

static void wlmousereport(int, bool, int, int);
static void wlmousereportbutton(uint32_t, uint32_t);
static void wlmousereportmotion(wl_fixed_t, wl_fixed_t);
static void wlmousereportaxis(uint32_t, wl_fixed_t);
#if KITTY_GRAPHICS_PATCH
static int wlmouseaction(uint32_t, uint);
#endif // KITTY_GRAPHICS_PATCH
static void ptrenter(void *, struct wl_pointer *, uint32_t,
		struct wl_surface *, wl_fixed_t, wl_fixed_t);
static void ptrleave(void *, struct wl_pointer *, uint32_t,
		struct wl_surface *);
static void ptrmotion(void *, struct wl_pointer *, uint32_t,
		wl_fixed_t, wl_fixed_t);
static void ptrbutton(void *, struct wl_pointer *, uint32_t, uint32_t,
		uint32_t, uint32_t);
static void ptraxis(void *, struct wl_pointer *, uint32_t, uint32_t,
		wl_fixed_t);
static void mousesel(int);
static void wlclippaste(void);
static void wlprimselpaste(void);
static void setsel(char*, uint32_t);
static void setprimsel(char*, uint32_t);
static inline void selwritebuf(char *, int);

static int match(uint, uint);
static const char *kmap(xkb_keysym_t, uint);
static void kbdkeymap(void *, struct wl_keyboard *, uint32_t, int32_t,
		uint32_t);
static void kbdenter(void *, struct wl_keyboard *, uint32_t,
		struct wl_surface *, struct wl_array *);
static void kbdleave(void *, struct wl_keyboard *, uint32_t,
		struct wl_surface *);
static void kbdkey(void *, struct wl_keyboard *, uint32_t, uint32_t, uint32_t,
		uint32_t);
static void kbdmodifiers(void *, struct wl_keyboard *, uint32_t, uint32_t,
		uint32_t, uint32_t, uint32_t);
static void kbdrepeatinfo(void *, struct wl_keyboard *, int32_t, int32_t);

static void wlresize(int, int);
static void cresize(int, int);
static void surfenter(void *, struct wl_surface *, struct wl_output *);
static void surfleave(void *, struct wl_surface *, struct wl_output *);
static void xdgsurfconfigure(void *, struct xdg_surface *, uint32_t);
static void xdgtoplevelconfigure(void *, struct xdg_toplevel *,
		int32_t, int32_t, struct wl_array *);
static void xdgtoplevelclose(void *, struct xdg_toplevel *);
static void wmping(void *, struct xdg_wm_base *, uint32_t);
static void decconfigure(void *, struct zxdg_toplevel_decoration_v1 *, uint32_t);

static void wlloadfonts(char *, double);
static void wlunloadfonts(void);

static void regglobal(void *, struct wl_registry *, uint32_t, const char *,
		uint32_t);
static void regglobalremove(void *, struct wl_registry *, uint32_t);
static void datadevoffer(void *, struct wl_data_device *,
		struct wl_data_offer *);
static void datadeventer(void *, struct wl_data_device *, uint32_t,
		struct wl_surface *, wl_fixed_t, wl_fixed_t, struct wl_data_offer *);
static void datadevleave(void *, struct wl_data_device *);
static void datadevmotion(void *, struct wl_data_device *, uint32_t,
		wl_fixed_t x, wl_fixed_t y);
static void datadevdrop(void *, struct wl_data_device *);
static void datadevselection(void *, struct wl_data_device *,
		struct wl_data_offer *);
static void dataofferoffer(void *, struct wl_data_offer *, const char *);
static void datasrctarget(void *, struct wl_data_source *, const char *);
static void datasrcsend(void *, struct wl_data_source *, const char *,
		int32_t);
static void datasrccancelled(void *, struct wl_data_source *);

static void primseldevoffer(void *, struct zwp_primary_selection_device_v1 *,
		struct zwp_primary_selection_offer_v1 *);
static void primseldevselection(void *, struct zwp_primary_selection_device_v1 *,
		struct zwp_primary_selection_offer_v1 *);
static void primseloffer(void *, struct zwp_primary_selection_offer_v1 *,
		const char *);
static void primselsrcsend(void *, struct zwp_primary_selection_source_v1 *,
		const char *, int32_t);
static void primselsrccancelled(void *, struct zwp_primary_selection_source_v1 *);

static void wlinit(int, int);
static void run(void);
static void usage(void);

/* Globals */
DC dc;
static Wayland wl;
static WlSelection wlsel;
static WlPrimSelection wlprimsel;
TermWindow win;
static WLD wld;
static Cursor cursor;
static Repeat repeat;
static int oldx, oldy;

#if CSI_22_23_PATCH
static int tstki; /* title stack index */
static char *titlestack[TITLESTACKSIZE]; /* title stack */
#endif // CSI_22_23_PATCH

static struct wl_registry_listener reglistener = { regglobal,
		regglobalremove };
static struct wl_surface_listener surflistener = { surfenter, surfleave };
static struct wl_keyboard_listener kbdlistener = { kbdkeymap, kbdenter,
		kbdleave, kbdkey, kbdmodifiers, kbdrepeatinfo };
static struct wl_pointer_listener ptrlistener = { ptrenter, ptrleave,
		ptrmotion, ptrbutton, ptraxis};
static struct xdg_wm_base_listener wmlistener = { wmping };
static struct xdg_surface_listener xdgsurflistener = { xdgsurfconfigure };
static struct xdg_toplevel_listener xdgtoplevellistener = {
		xdgtoplevelconfigure, xdgtoplevelclose };
static struct wl_data_device_listener datadevlistener = { datadevoffer,
		datadeventer, datadevleave, datadevmotion, datadevdrop, datadevselection };
static struct wl_data_source_listener datasrclistener = { datasrctarget,
		datasrcsend, datasrccancelled };
static struct wl_data_offer_listener dataofferlistener = { dataofferoffer };
static struct zwp_primary_selection_device_v1_listener primseldevlistener = {
		primseldevoffer, primseldevselection };
static struct zwp_primary_selection_offer_v1_listener primselofferlistener = {
		primseloffer };
static struct zwp_primary_selection_source_v1_listener primselsrclistener = {
		primselsrcsend, primselsrccancelled };
static struct zxdg_toplevel_decoration_v1_listener decorlistener = { decconfigure };

/* Font Ring Cache */
enum {
	FRC_NORMAL,
	FRC_ITALIC,
	FRC_BOLD,
	FRC_ITALICBOLD
};

typedef struct {
	struct wld_font *font;
	int flags;
	Rune unicodep;
} Fontcache;

/* Fontcache is an array now. A new font will be appended to the array. */
static Fontcache *frc = NULL;
static int frclen = 0;
static int frccap = 0;
static char *usedfont = NULL;
static double usedfontsize = -1;
static double defaultfontsize = 0;

#if ALPHA_PATCH
static char *opt_alpha = NULL;
#if ALPHA_FOCUS_HIGHLIGHT_PATCH
static char *opt_alpha_unfocused = NULL;
#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
#endif // ALPHA_PATCH
static char *opt_class = NULL;
static char **opt_cmd  = NULL;
static char *opt_embed = NULL;
static char *opt_font  = NULL;
static char *opt_io    = NULL;
static char *opt_line  = NULL;
static char *opt_name  = NULL;
static char *opt_title = NULL;
#if WORKINGDIR_PATCH
static char *opt_dir   = NULL;
#endif // WORKINGDIR_PATCH

#if ALPHA_PATCH && ALPHA_FOCUS_HIGHLIGHT_PATCH
static int focused = 0;
static uint8_t term_alpha_unfocused = 255;
#if ALPHA_FOCUS_FADE_MS > 0
/* Focus-loss alpha fade: wall-clock driven so the end value is always exact. */
static uint8_t term_alpha_current = 255;
static int focus_fading = 0;
static struct timespec focus_fade_start;
#endif // ALPHA_FOCUS_FADE_MS
#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH

#if BLINKING_CURSOR_PATCH
static int cursorblinks = 0;
#endif // BLINKING_CURSOR_PATCH

static int oldbutton = 3; /* button event on startup: 3 = release */

static inline bool csd_visible(void) { return wl.csd_enabled && !wl.fullscreen_state; }
static inline int csd_dx(void) { return csd_visible() ? CSD_BORDER_WIDTH : 0; }
static inline int csd_dy(void) { return csd_visible() ? CSD_TITLEBAR_HEIGHT + CSD_BORDER_WIDTH : 0; }
static inline int csd_extra_w(void) { return csd_visible() ? 2 * CSD_BORDER_WIDTH : 0; }
static inline int csd_extra_h(void) { return csd_visible() ? CSD_TITLEBAR_HEIGHT + 2 * CSD_BORDER_WIDTH : 0; }

void
xbell(void)
{
	/* Do nothing, no bell in wayland. */
}

void
xsetpointermotion(int dummy)
{
	/* Do nothing, not required under wayland. */
}

void
xsetmode(int set, unsigned int flags)
{
	int mode = win.mode;
	MODBIT(win.mode, set, flags);
	if ((win.mode & MODE_REVERSE) != (mode & MODE_REVERSE))
		redraw();
}

void
numlock(const Arg *dummy)
{
	win.mode ^= MODE_NUMLOCK;
}

int
xsetcursor(int cursor)
{
	#if BLINKING_CURSOR_PATCH
	if (!BETWEEN(cursor, 0, 8)) /* 7-8: st extensions */
	#else
	if (!BETWEEN(cursor, 0, 7)) /* 7: st extension */
	#endif // BLINKING_CURSOR_PATCH
		return 1;
	#if DEFAULT_CURSOR_PATCH
	#if BLINKING_CURSOR_PATCH
	win.cursor = (cursor ? cursor : cursorstyle);
	#else
	win.cursor = (cursor ? cursor : cursorshape);
	#endif // BLINKING_CURSOR_PATCH
	#else
	win.cursor = cursor;
	#endif // DEFAULT_CURSOR_PATCH
	#if BLINKING_CURSOR_PATCH
	cursorblinks = win.cursor == 0 || win.cursor == 1 ||
	               win.cursor == 3 || win.cursor == 5 ||
	               win.cursor == 7;
	#endif // BLINKING_CURSOR_PATCH
	return 0;
}

int
evcol(int x)
{
	#if ANYSIZE_PATCH
	x -= win.hborderpx;
	#else
	x -= borderpx + csd_dx();
	#endif // ANYSIZE_PATCH
	LIMIT(x, 0, win.tw - 1);
	return x / win.cw;
}

int
evrow(int y)
{
	#if ANYSIZE_PATCH
	y -= win.vborderpx;
	#else
	y -= borderpx + csd_dy();
	#endif // ANYSIZE_PATCH
	LIMIT(y, 0, win.th - 1);
	return y / win.ch;
}

void
wlmousereport(int button, bool release, int x, int y)
{
	int len;
	char buf[40];

	if (!IS_SET(MODE_MOUSEX10)) {
		button += ((wl.xkb.mods & MOD_MASK_SHIFT) ? 4  : 0)
			+ ((wl.xkb.mods & MOD_MASK_LOGO ) ? 8  : 0)
			+ ((wl.xkb.mods & MOD_MASK_CTRL ) ? 16 : 0);
	}

	if (IS_SET(MODE_MOUSESGR)) {
		len = snprintf(buf, sizeof(buf), "\033[<%d;%d;%d%c",
				button, x+1, y+1, release ? 'm' : 'M');
	} else if (x < 223 && y < 223) {
		len = snprintf(buf, sizeof(buf), "\033[M%c%c%c",
				32+button, 32+x+1, 32+y+1);
	} else {
		return;
	}

	ttywrite(buf, len, 0);
}

void
wlmousereportbutton(uint32_t button, uint32_t state)
{
	bool release = state == WL_POINTER_BUTTON_STATE_RELEASED;

	if (!IS_SET(MODE_MOUSESGR) && release) {
		button = 3;
	} else {
		switch (button) {
			case BTN_LEFT:
				button = 0;
				break;
			case BTN_MIDDLE:
				button = 1;
				break;
			case BTN_RIGHT:
				button = 2;
				break;
		}
	}

	oldbutton = release ? 3 : button;

	/* don't report release events when in X10 mode */
	if (IS_SET(MODE_MOUSEX10) && release) {
		return;
	}

	wlmousereport(button, release, oldx, oldy);
}

void
wlmousereportmotion(wl_fixed_t fx, wl_fixed_t fy)
{
	int x = evcol(wl_fixed_to_int(fx)), y = evrow(wl_fixed_to_int(fy));

	if (x == oldx && y == oldy)
		return;

	oldx = x;
	oldy = y;

	if (!IS_SET(MODE_MOUSEMOTION) && !IS_SET(MODE_MOUSEMANY))
		return;
	/* MOUSE_MOTION: no reporting if no button is pressed */
	if (IS_SET(MODE_MOUSEMOTION) && oldbutton == 3)
		return;

	wlmousereport(oldbutton + 32, false, x, y);
}

void
wlmousereportaxis(uint32_t axis, wl_fixed_t amount)
{
	wlmousereport(64 + (axis == AXIS_VERTICAL ? 4 : 6)
			+ (amount > 0 ? 1 : 0) - 4, false, oldx, oldy);
}

void
ptrenter(void *data, struct wl_pointer *pointer, uint32_t serial,
		struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
	struct wl_cursor_image *img = cursor.cursor->images[0];
	struct wl_buffer *buffer;

	wl.px = wl_fixed_to_int(x);
	wl.py = wl_fixed_to_int(y);

	wl.csd_pointer_serial = serial;
	wl.csd_pointer = pointer;
	wl.csd_current_cursor = cursor.cursor;

	wl_pointer_set_cursor(pointer, serial, cursor.surface,
			img->hotspot_x, img->hotspot_y);
	buffer = wl_cursor_image_get_buffer(img);
	wl_surface_attach(cursor.surface, buffer, 0, 0);
	wl_surface_damage(cursor.surface, 0, 0, img->width, img->height);
	wl_surface_commit(cursor.surface);
}

void
ptrleave(void *data, struct wl_pointer *pointer, uint32_t serial,
		struct wl_surface *surface)
{
}

static void
csd_set_cursor(struct wl_cursor *new_cursor)
{
	if (!new_cursor || new_cursor == wl.csd_current_cursor)
		return;
	wl.csd_current_cursor = new_cursor;
	struct wl_cursor_image *img = new_cursor->images[0];
	struct wl_buffer *buffer = wl_cursor_image_get_buffer(img);
	wl_pointer_set_cursor(wl.csd_pointer, wl.csd_pointer_serial, cursor.surface,
			img->hotspot_x, img->hotspot_y);
	wl_surface_attach(cursor.surface, buffer, 0, 0);
	wl_surface_damage(cursor.surface, 0, 0, img->width, img->height);
	wl_surface_commit(cursor.surface);
}

void
ptrmotion(void *data, struct wl_pointer * pointer, uint32_t serial,
		wl_fixed_t x, wl_fixed_t y)
{
	wl.px = wl_fixed_to_int(x);
	wl.py = wl_fixed_to_int(y);

	/* CSD: track button hovers and resize cursor */
	if (csd_visible()) {
		bool in_titlebar = (wl.py >= CSD_BORDER_WIDTH &&
			wl.py < CSD_BORDER_WIDTH + CSD_TITLEBAR_HEIGHT);
		int btns_right = CSD_BORDER_WIDTH;

		/* Close button hover */
		bool close_hov = (in_titlebar &&
			wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W);
		/* Maximize button hover (next to close) */
		bool max_hov = (in_titlebar &&
			wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W &&
			wl.px < win.w - btns_right - CSD_CLOSE_BTN_W);
		/* Minimize button hover (next to maximize) */
		bool min_hov = (in_titlebar &&
			wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W - CSD_MINIMIZE_BTN_W &&
			wl.px < win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W);

		if (close_hov != wl.csd_close_hover || max_hov != wl.csd_maximize_hover ||
				min_hov != wl.csd_minimize_hover) {
			wl.csd_close_hover = close_hov;
			wl.csd_maximize_hover = max_hov;
			wl.csd_minimize_hover = min_hov;
			wl.needdraw = true;
		}

		/* Change cursor for border resize zones */
		bool on_top = wl.py < CSD_BORDER_WIDTH;
		bool on_bottom = wl.py >= win.h - CSD_BORDER_WIDTH;
		bool on_left = wl.px < CSD_BORDER_WIDTH;
		bool on_right = wl.px >= win.w - CSD_BORDER_WIDTH;

		struct wl_cursor *want = wl.cursor_default ? wl.cursor_default : cursor.cursor;
		if (on_top && on_left && wl.cursor_top_left)
			want = wl.cursor_top_left;
		else if (on_top && on_right && wl.cursor_top_right)
			want = wl.cursor_top_right;
		else if (on_bottom && on_left && wl.cursor_bottom_left)
			want = wl.cursor_bottom_left;
		else if (on_bottom && on_right && wl.cursor_bottom_right)
			want = wl.cursor_bottom_right;
		else if (on_top && wl.cursor_top)
			want = wl.cursor_top;
		else if (on_bottom && wl.cursor_bottom)
			want = wl.cursor_bottom;
		else if (on_left && wl.cursor_left)
			want = wl.cursor_left;
		else if (on_right && wl.cursor_right)
			want = wl.cursor_right;
		else
		{
			bool in_titlebar = (wl.py >= CSD_BORDER_WIDTH &&
			                    wl.py < CSD_BORDER_WIDTH + CSD_TITLEBAR_HEIGHT);
			if (in_titlebar && wl.cursor_topbar)
				want = wl.cursor_topbar;
		}

		csd_set_cursor(want);

		/* Don't pass motion in CSD areas to terminal */
		if (wl.py < csd_dy() || wl.px < csd_dx() ||
				wl.px >= win.w - csd_dx() || wl.py >= win.h - csd_dx())
			return;
	}

	if (IS_SET(MODE_MOUSE) && !(wl.xkb.mods & forceselmod)) {
		wlmousereportmotion(x, y);
		return;
	}

	mousesel(0);
}

void
ptrbutton(void * data, struct wl_pointer * pointer, uint32_t serial,
		uint32_t time, uint32_t button, uint32_t state)
{
	int snap;

	/* CSD: handle clicks in title bar and borders */
	if (csd_visible() && button == BTN_LEFT &&
			state == WL_POINTER_BUTTON_STATE_PRESSED) {
		bool in_titlebar = (wl.py >= CSD_BORDER_WIDTH &&
				wl.py < CSD_BORDER_WIDTH + CSD_TITLEBAR_HEIGHT);
		int btns_right = CSD_BORDER_WIDTH;

		/* Close button */
		if (in_titlebar &&
				wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W) {
			pid_t thispid = getpid();
			kill(thispid, SIGHUP);
			exit(0);
		}
		/* Maximize button */
		if (in_titlebar &&
				wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W &&
				wl.px < win.w - btns_right - CSD_CLOSE_BTN_W) {
			if (wl.csd_maximized)
				xdg_toplevel_unset_maximized(wl.xdgtoplevel);
			else
				xdg_toplevel_set_maximized(wl.xdgtoplevel);
			return;
		}
		/* Minimize button */
		if (in_titlebar &&
				wl.px >= win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W - CSD_MINIMIZE_BTN_W &&
				wl.px < win.w - btns_right - CSD_CLOSE_BTN_W - CSD_MAXIMIZE_BTN_W) {
			xdg_toplevel_set_minimized(wl.xdgtoplevel);
			return;
		}
		/* Title bar drag to move */
		if (in_titlebar) {
			xdg_toplevel_move(wl.xdgtoplevel, wl.seat, serial);
			return;
		}
		/* Border resize */
		if (wl.py < CSD_BORDER_WIDTH || wl.py >= win.h - CSD_BORDER_WIDTH ||
				wl.px < CSD_BORDER_WIDTH || wl.px >= win.w - CSD_BORDER_WIDTH) {
			uint32_t edge = 0;
			if (wl.py < CSD_BORDER_WIDTH)
				edge |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
			else if (wl.py >= win.h - CSD_BORDER_WIDTH)
				edge |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
			if (wl.px < CSD_BORDER_WIDTH)
				edge |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
			else if (wl.px >= win.w - CSD_BORDER_WIDTH)
				edge |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
			if (edge)
				xdg_toplevel_resize(wl.xdgtoplevel, wl.seat, serial, edge);
			return;
		}
	}

	if (IS_SET(MODE_MOUSE) && !(wl.xkb.mods & forceselmod)) {
		/* starting a new click elsewhere should drop any existing
		 * native selection, same as selstart() does for the
		 * non-mouse-mode path */
		if (button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED)
			selclear();
		wlmousereportbutton(button, state);
		return;
	}

	#if KITTY_GRAPHICS_PATCH
	if (wlmouseaction(button, state == WL_POINTER_BUTTON_STATE_RELEASED))
		return;
	#endif // KITTY_GRAPHICS_PATCH

	switch (state) {
		case WL_POINTER_BUTTON_STATE_RELEASED:
			if (button == BTN_MIDDLE) {
	#if CLIPBOARD_PATCH
	      clippaste(NULL);
	#else
				wlprimselpaste();
	#endif // CLIPBOARD_PATCH
			} else if (button == BTN_LEFT) {
				wl.globalserial = serial;
				mousesel(1);
			}
			break;

		case WL_POINTER_BUTTON_STATE_PRESSED:
			if (button == BTN_LEFT) {
				/*
				 * If the user clicks below predefined timeouts
				 * specific snapping behaviour is exposed.
				 */
				if (time - wlsel.tclick2 <= tripleclicktimeout) {
					snap = SNAP_LINE;
				} else if (time - wlsel.tclick1 <= doubleclicktimeout) {
					snap = SNAP_WORD;
				} else {
					snap = 0;
				}
				wlsel.tclick2 = wlsel.tclick1;
				wlsel.tclick1 = time;

				selstart(evcol(wl.px), evrow(wl.py), snap);
			}
			break;
	}
}

void
ptraxis(void * data, struct wl_pointer * pointer, uint32_t time, uint32_t axis,
		wl_fixed_t value)
{
	int dir = value > 0 ? +1 : -1;
	int screen = tisaltscr() ? S_ALT : S_PRI;

	if (IS_SET(MODE_MOUSE) && !(wl.xkb.mods & forceselmod)) {
		wlmousereportaxis(axis, value);
		return;
	}

	for (Axiskey *ak = ashortcuts; ak < ashortcuts + LEN(ashortcuts); ak++) {
		if (axis == ak->axis && dir == ak->dir
        && (!ak->screen || (ak->screen == screen))
				&& match(ak->mask, wl.xkb.mods)) {
			ak->func(&(ak->arg));
			return;
		}
	}
}

void
mousesel(int done)
{
	int type, seltype = SEL_REGULAR;
	uint state = wl.xkb.mods & ~forceselmod;

	for (type = 1; type < LEN(selmasks); ++type) {
		if (match(selmasks[type], state)) {
			seltype = type;
			break;
		}
	}

	selextend(evcol(wl.px), evrow(wl.py), seltype, done);
	if (done) {
		char *str = getsel();
		setprimsel(str, wl.globalserial);
		#if CLIPBOARD_PATCH
		if (str)
			setsel(xstrdup(str), wl.globalserial);
		#endif // CLIPBOARD_PATCH
	}
}


void
setsel(char *str, uint32_t serial)
{
	if (!str)
		return;

	free(wlsel.primary);
	wlsel.primary = str;

	wlsel.source = wl_data_device_manager_create_data_source(wl.datadevmanager);
	wl_data_source_add_listener(wlsel.source, &datasrclistener, NULL);
	wl_data_source_offer(wlsel.source, "text/plain");
	wl_data_source_offer(wlsel.source, "text/plain;charset=utf-8");
	wl_data_source_offer(wlsel.source, "TEXT");
	wl_data_source_offer(wlsel.source, "STRING");
	wl_data_source_offer(wlsel.source, "UTF8_STRING");
	wl_data_device_set_selection(wl.datadev, wlsel.source, serial);
	wl_display_roundtrip(wl.dpy);
}

void
setprimsel(char *str, uint32_t serial)
{
	if (!str)
		return;

	if (!wl.primseldevmanager) {
		/* Compositor has no primary-selection support (e.g. GNOME/Mutter);
		 * fall back to the clipboard so selecting text still copies it. */
		setsel(str, serial);
		return;
	}

	free(wlprimsel.text);
	wlprimsel.text = str;

	wlprimsel.source = zwp_primary_selection_device_manager_v1_create_source(
			wl.primseldevmanager);
	zwp_primary_selection_source_v1_add_listener(wlprimsel.source,
			&primselsrclistener, NULL);
	zwp_primary_selection_source_v1_offer(wlprimsel.source, "text/plain");
	zwp_primary_selection_source_v1_offer(wlprimsel.source,
			"text/plain;charset=utf-8");
	zwp_primary_selection_source_v1_offer(wlprimsel.source, "TEXT");
	zwp_primary_selection_source_v1_offer(wlprimsel.source, "STRING");
	zwp_primary_selection_source_v1_offer(wlprimsel.source, "UTF8_STRING");
	zwp_primary_selection_device_v1_set_selection(wl.primseldev,
			wlprimsel.source, serial);
	wl_display_roundtrip(wl.dpy);
}

void
selwritebuf(char *buf, int len)
{
	char *repl = buf;
	char *last = buf + len;

	/*
	 * As seen in getsel:
	 * Line endings are inconsistent in the terminal and GUI world
	 * copy and pasting. When receiving some selection data,
	 * replace all '\n' with '\r'.
	 * FIXME: Fix the computer world.
	 *
	 * Bound every scan by what is left of the buffer: passing the full
	 * len again after advancing repl walks memchr past the end of buf,
	 * and each '\n' it finds out there is also written back as '\r'.
	 */
	while ((repl = memchr(repl, '\n', last - repl))) {
		*repl++ = '\r';
	}

	ttywrite(buf, len, 1);
}

void
wlclippaste(void)
{
	int fds[2], len, left;
	char buf[BUFSIZ], *str, *copy;

	if (wl.seloffer) {
		if (IS_SET(MODE_BRCKTPASTE))
			ttywrite("\033[200~", 6, 0);
		/* check if we are pasting from ourselves */
		if (wlsel.primary) {
			/*
			 * selwritebuf -> ttywrite may reenter ttyread, whose
			 * output handling (e.g. OSC 52) can free wlsel.primary
			 * mid-loop; paste from a private copy instead.
			 */
			copy = str = xstrdup(wlsel.primary);
			left = strlen(str);
			while (left > 0) {
				len = MIN(sizeof buf, left);
				memcpy(buf, str, len);
				selwritebuf(buf, len);
				left -= len;
				str += len;
			}
			free(copy);
		} else {
			if (-1==pipe(fds))
				fprintf(stderr, "Error creating pipe");
			wl_data_offer_receive(wl.seloffer, "text/plain", fds[1]);
			wl_display_flush(wl.dpy);
			close(fds[1]);
			while ((len = read(fds[0], buf, sizeof buf)) > 0) {
				selwritebuf(buf, len);
			}
			close(fds[0]);
		}
		if (IS_SET(MODE_BRCKTPASTE))
			ttywrite("\033[201~", 6, 0);
	}
}

void
wlprimselpaste(void)
{
	int fds[2], len, left;
	char buf[BUFSIZ], *str, *copy;

	if (!wl.primseldevmanager) {
		/* no primary-selection support; the clipboard stood in for it */
		wlclippaste();
		return;
	}

	if (wl.primseloffer) {
		if (IS_SET(MODE_BRCKTPASTE))
			ttywrite("\033[200~", 6, 0);
		/* check if we are pasting from ourselves */
		if (wlprimsel.text) {
			/*
			 * selwritebuf -> ttywrite may reenter ttyread, whose
			 * output handling can trigger a roundtrip that frees
			 * wlprimsel.text mid-loop; paste from a private copy.
			 */
			copy = str = xstrdup(wlprimsel.text);
			left = strlen(str);
			while (left > 0) {
				len = MIN(sizeof buf, left);
				memcpy(buf, str, len);
				selwritebuf(buf, len);
				left -= len;
				str += len;
			}
			free(copy);
		} else {
			if (-1==pipe(fds))
				fprintf(stderr, "Error creating pipe");
			zwp_primary_selection_offer_v1_receive(wl.primseloffer,
					"text/plain", fds[1]);
			wl_display_flush(wl.dpy);
			close(fds[1]);
			while ((len = read(fds[0], buf, sizeof buf)) > 0) {
				selwritebuf(buf, len);
			}
			close(fds[0]);
		}
		if (IS_SET(MODE_BRCKTPASTE))
			ttywrite("\033[201~", 6, 0);
	}
}

#include "patch/x_include.c"

void
xclipcopy(void)
{
	clipcopy(NULL);
}

void
clipcopy(const Arg * dummy)
{
	setsel(getsel(), wl.globalserial);
}

void
clippaste(const Arg * dummy)
{
	wlclippaste();
}

void
selpaste(const Arg * dummy)
{
	wlprimselpaste();
}

void
xsetsel(char * buf)
{
	/*
	 * OSC 52 sets the *clipboard* selection (that is how tmux's
	 * set-clipboard integration copies out). Route it there - the
	 * following xclipcopy() in the OSC 52 handler is a no-op here
	 * because getsel() has no on-screen selection to read.
	 */
	setsel(buf, wl.globalserial);
}

int
match(uint mask, uint state)
{
	return mask == MOD_MASK_ANY || mask == (state & ~ignoremod);
}

const char*
kmap(xkb_keysym_t k, uint state)
{
	Key *kp;
	int i;

	/* Check for mapped keys out of X11 function keys. */
	for (i = 0; i < LEN(mappedkeys); i++) {
		if (mappedkeys[i] == k)
			break;
	}
	if (i == LEN(mappedkeys)) {
		if ((k & 0xFFFF) < 0xFD00)
			return NULL;
	}

	for (kp = key; kp < key + LEN(key); kp++) {
		if (kp->k != k)
			continue;

		if (!match(kp->mask, state))
			continue;

		if (IS_SET(MODE_APPKEYPAD) ? kp->appkey < 0 : kp->appkey > 0)
			continue;
		if (IS_SET(MODE_NUMLOCK) && kp->appkey == 2)
			continue;

		if (IS_SET(MODE_APPCURSOR) ? kp->appcursor < 0 : kp->appcursor > 0)
			continue;

		return kp->s;
	}

	return NULL;
}


void
kbdkeymap(void *data, struct wl_keyboard *keyboard, uint32_t format,
		int32_t fd, uint32_t size)
{
	char *string;
	struct xkb_compose_table *compose_table;
	struct xkb_compose_state *compose_state;

	if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
		close(fd);
		return;
	}

	string = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);

	if (string == MAP_FAILED) {
		close(fd);
		return;
	}

	wl.xkb.keymap = xkb_keymap_new_from_string(wl.xkb.ctx, string,
			XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(string, size);
	close(fd);
	wl.xkb.state = xkb_state_new(wl.xkb.keymap);

	/* Set up XKB compose table */
	compose_table =
		xkb_compose_table_new_from_locale(wl.xkb.ctx,
				getenv("LANG"),
				XKB_COMPOSE_COMPILE_NO_FLAGS);
	if (compose_table) {
		/* Set up XKB compose state */
		compose_state = xkb_compose_state_new(compose_table,
				XKB_COMPOSE_STATE_NO_FLAGS);
		if (compose_state) {
			xkb_compose_state_unref(wl.xkb.compose_state);
			xkb_compose_table_unref(wl.xkb.compose_table);
			wl.xkb.compose_state = compose_state;
			wl.xkb.compose_table = compose_table;
		} else {
			fprintf(stderr, "could not create XKB compose state.  "
					"Disabiling compose.\n");
			xkb_compose_table_unref(compose_table);
			compose_table = NULL;
		}
	} else {
		fprintf(stderr, "could not create XKB compose table for locale '%s'.  "
				"Disabiling compose\n", getenv("LANG"));
	}

	wl.xkb.ctrl = xkb_keymap_mod_get_index(wl.xkb.keymap, XKB_MOD_NAME_CTRL);
	wl.xkb.alt = xkb_keymap_mod_get_index(wl.xkb.keymap, XKB_MOD_NAME_ALT);
	wl.xkb.shift = xkb_keymap_mod_get_index(wl.xkb.keymap, XKB_MOD_NAME_SHIFT);
	wl.xkb.logo = xkb_keymap_mod_get_index(wl.xkb.keymap, XKB_MOD_NAME_LOGO);

	wl.xkb.mods = 0;
}

static xkb_keysym_t
processKey(Wayland wl, xkb_keysym_t sym)
{
	if (!wl.xkb.compose_state)
		return sym;
	if (sym == XKB_KEY_NoSymbol)
		return sym;
	if (xkb_compose_state_feed(wl.xkb.compose_state,
				sym) != XKB_COMPOSE_FEED_ACCEPTED)
		return sym;

	switch (xkb_compose_state_get_status(wl.xkb.compose_state)) {
		case XKB_COMPOSE_COMPOSING:
			return XKB_KEY_NoSymbol;
		case XKB_COMPOSE_COMPOSED:
			return xkb_compose_state_get_one_sym(wl.xkb.compose_state);
		case XKB_COMPOSE_CANCELLED:
			return XKB_KEY_NoSymbol;
		case XKB_COMPOSE_NOTHING:
			return sym;
		default:
			return sym;
	}
}

void
kbdenter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface, struct wl_array *keys)
{
	win.mode |= MODE_FOCUSED;
	if (IS_SET(MODE_FOCUS))
		ttywrite("\033[I", 3, 0);
	#if ALPHA_PATCH && ALPHA_FOCUS_HIGHLIGHT_PATCH
	/* snap to the focused alpha and repaint the full background */
	#if ALPHA_FOCUS_FADE_MS > 0
	focus_fading = 0;
	term_alpha_current = term_alpha;
	#endif // ALPHA_FOCUS_FADE_MS
	wl.resized = true;
	tfulldirt();
	#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
	/* need to redraw the cursor */
	wlneeddraw();
}

void
kbdleave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface)
{
	/* selection offers are invalidated when we lose keyboard focus */
	wl.seloffer = NULL;
	win.mode &= ~MODE_FOCUSED;
	if (IS_SET(MODE_FOCUS))
		ttywrite("\033[O", 3, 0);
	#if ALPHA_PATCH && ALPHA_FOCUS_HIGHLIGHT_PATCH
	/* fade (or switch) to the unfocused alpha and repaint the full background */
	#if ALPHA_FOCUS_FADE_MS > 0
	focus_fading = term_alpha != term_alpha_unfocused;
	term_alpha_current = term_alpha;
	clock_gettime(CLOCK_MONOTONIC, &focus_fade_start);
	#endif // ALPHA_FOCUS_FADE_MS
	wl.resized = true;
	tfulldirt();
	#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
	/* need to redraw the cursor */
	wlneeddraw();
	/* disable key repeat */
	repeat.len = 0;
}

void
kbdkey(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time,
		uint32_t key, uint32_t state)
{
	xkb_keysym_t ksym;
	const xkb_keysym_t *ksyms;
	uint32_t num_ksyms;
	char buf[32];
  const char *str;
	int len;
	Rune c;
	Shortcut *bp;

	#if HIDECURSOR_PATCH
	if (xw.pointerisvisible && hidecursor) {
		#if OPENURLONCLICK_PATCH
		#if ANYSIZE_PATCH
		int x = e->x - win.hborderpx;
		int y = e->y - win.vborderpx;
		#else
		int x = e->x - borderpx;
		int y = e->y - borderpx;
		#endif // ANYSIZE_PATCH
		LIMIT(x, 0, win.tw - 1);
		LIMIT(y, 0, win.th - 1);
		if (!detecturl(x / win.cw, y / win.ch, 0)) {
			XDefineCursor(xw.dpy, xw.win, xw.bpointer);
			xsetpointermotion(1);
			xw.pointerisvisible = 0;
		}
		#else
		XDefineCursor(xw.dpy, xw.win, xw.bpointer);
		xsetpointermotion(1);
		xw.pointerisvisible = 0;
		#endif // OPENURLONCLICK_PATCH
	}
	#endif // HIDECURSOR_PATCH

	if (IS_SET(MODE_KBDLOCK))
		return;

	if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
		if (repeat.key == key)
			repeat.len = 0;
		return;
	}

	wl.globalserial = serial;
	num_ksyms = xkb_state_key_get_syms(wl.xkb.state, key + 8, &ksyms); 

	ksym = XKB_KEY_NoSymbol;
	if (num_ksyms == 1)
		ksym = ksyms[0];

	ksym = processKey(wl, ksym);

	len = xkb_keysym_to_utf8(ksym, buf, sizeof buf);
	if (len > 0)
		--len;

	/* 1. shortcuts */
	for (bp = shortcuts; bp < shortcuts + LEN(shortcuts); bp++) {
		if (ksym == bp->keysym && match(bp->mod, wl.xkb.mods)) {
			bp->func(&(bp->arg));
			return;
		}
	}

	/* 2. custom keys from config.h */
	if ((str = kmap(ksym, wl.xkb.mods))) {
		len = strlen(str);
		goto send;
	}

	/* 3. composed string from input method */
	if (len == 0)
		return;
	if (len == 1 && wl.xkb.mods & MOD_MASK_ALT) {
		if (IS_SET(MODE_8BIT)) {
			if (*buf < 0177) {
				c = *buf | 0x80;
				len = utf8encode(c, buf);
			}
		} else {
			buf[1] = buf[0];
			buf[0] = '\033';
			len = 2;
		}
	}
	/* convert character to control character */
	else if (len == 1 && wl.xkb.mods & MOD_MASK_CTRL) {
		if ((*buf >= '@' && *buf < '\177') || *buf == ' ')
			*buf &= 0x1F;
		else if (*buf == '2') *buf = '\000';
		else if (*buf >= '3' && *buf <= '7')
			*buf -= ('3' - '\033');
		else if (*buf == '8') *buf = '\177';
		else if (*buf == '/') *buf = '_' & 0x1F;
	}

	str = buf;

send:
	memcpy(repeat.str, str, len);
	repeat.key = key;
	repeat.len = len;
	repeat.started = false;
	ttywrite(str, len, 1);
	clock_gettime(CLOCK_MONOTONIC, &repeat.last);
	wlneeddraw();
}

void
kbdmodifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group)
{
	xkb_mod_mask_t mod_mask;

	xkb_state_update_mask(wl.xkb.state, dep, lat, lck, group, 0, 0);

	mod_mask = xkb_state_serialize_mods(wl.xkb.state, XKB_STATE_MODS_EFFECTIVE);
	wl.xkb.mods = 0;

	if (mod_mask & (1 << wl.xkb.ctrl))
		wl.xkb.mods |= MOD_MASK_CTRL;
	if (mod_mask & (1 << wl.xkb.alt))
		wl.xkb.mods |= MOD_MASK_ALT;
	if (mod_mask & (1 << wl.xkb.shift))
		wl.xkb.mods |= MOD_MASK_SHIFT;
	if (mod_mask & (1 << wl.xkb.logo))
		wl.xkb.mods |= MOD_MASK_LOGO;
}

void
kbdrepeatinfo(void *data, struct wl_keyboard *keyboard, int32_t rate,
		int32_t delay)
{
	keyrepeatdelay = delay;
	keyrepeatinterval = (rate > 0) ? 1000 / rate : 0;
}

void
cresize(int width, int height)
{
	int col, row;

	if (width != 0)
		win.w = width;
	if (height != 0)
		win.h = height;

	int content_w = win.w - csd_extra_w();
	int content_h = win.h - csd_extra_h();

	col = (content_w - 2 * borderpx) / win.cw;
	row = (content_h - 2 * borderpx) / win.ch;
	col = MAX(1, col);
	row = MAX(1, row);

	#if ANYSIZE_PATCH
	win.hborderpx = (content_w - col * win.cw) / 2 + csd_dx();
	win.vborderpx = (content_h - row * win.ch) / 2 + csd_dy();
	#endif // ANYSIZE_PATCH

	tresize(col, row);
	wlresize(col, row);
	ttyresize(win.tw, win.th);
}

void
ttysend(const Arg *arg)
{
	ttywrite(arg->s, strlen(arg->s), 1);
}

#if KITTY_GRAPHICS_PATCH
/* Runs the first mouse shortcut matching the button, the modifiers and the
 * press/release state. The pointer position is used as the target cell.
 * Returns 1 if a shortcut was executed. */
static int
wlmouseaction(uint32_t button, uint release)
{
	Mousekey *ms;

	for (ms = mshortcuts; ms < mshortcuts + LEN(mshortcuts); ms++) {
		if (ms->release == release && ms->button == button &&
		    match(ms->mask, wl.xkb.mods)) {
			ms->func(&(ms->arg));
			return 1;
		}
	}
	return 0;
}

void
previewimage(const Arg *arg)
{
	Glyph g = getglyphat(evcol(wl.px), evrow(wl.py));
	if (g.mode & ATTR_IMAGE) {
		uint32_t image_id = tgetimgid(&g);
		fprintf(stderr, "Clicked on placeholder %u/%u, x=%d, y=%d\n",
			image_id, tgetimgplacementid(&g), tgetimgcol(&g),
			tgetimgrow(&g));
		gr_preview_image(image_id, arg->s);
	}
}

void
showimageinfo(const Arg *arg)
{
	Glyph g = getglyphat(evcol(wl.px), evrow(wl.py));
	if (g.mode & ATTR_IMAGE) {
		uint32_t image_id = tgetimgid(&g);
		fprintf(stderr, "Clicked on placeholder %u/%u, x=%d, y=%d\n",
			image_id, tgetimgplacementid(&g), tgetimgcol(&g),
			tgetimgrow(&g));
		gr_show_image_info(image_id, tgetimgplacementid(&g),
				   tgetimgcol(&g), tgetimgrow(&g),
				   tgetisclassicplaceholder(&g),
				   tgetimgdiacriticcount(&g), argv0);
	}
}

void
togglegrdebug(const Arg *arg)
{
	graphics_debug_mode = (graphics_debug_mode + 1) % 3;
	redraw();
}

void
dumpgrstate(const Arg *arg)
{
	gr_dump_state();
}

void
unloadimages(const Arg *arg)
{
	gr_unload_images_to_reduce_ram();
}

void
toggleimages(const Arg *arg)
{
	graphics_display_images = !graphics_display_images;
	redraw();
}
#endif // KITTY_GRAPHICS_PATCH

void
zoom(const Arg *arg)
{
	Arg larg;
	larg.f = usedfontsize + arg->f;
	#if SIXEL_PATCH
	if (larg.f >= 1.0)
		zoomabs(&larg);
	#else
	zoomabs(&larg);
  #endif
}

void
zoomabs(const Arg *arg)
{
	#if SIXEL_PATCH
	int i;
	ImageList *im;
	#endif // SIXEL_PATCH

	wlunloadfonts();
	wlloadfonts(usedfont, arg->f);

  #if SIXEL_PATCH
	/* delete old pixmaps so that xfinishdraw() can create new scaled ones */
	for (im = term.images, i = 0; i < 2; i++, im = term.images_alt) {
		for (; im; im = im->next) {
			if (im->pixmap)
				pixman_image_unref(im->pixmap);
			if (im->clipmask)
				pixman_image_unref(im->clipmask);
			im->pixmap = NULL;
			im->clipmask = NULL;
		}
	}
	#endif // SIXEL_PATCH

	wl_surface_damage(wl.surface, 0, 0, win.w, win.h);
	cresize(0, 0);
	redraw();
	/* XXX: Should the window size be updated here because wayland doesn't
	 *   * have a notion of hints?
	 *       * xhints(); */
}

void
zoomreset(const Arg *arg)
{
	Arg larg;
	if (defaultfontsize > 0) {
		larg.f = defaultfontsize;
		zoomabs(&larg);
	}
}

void
wlresize(int col, int row)
{
	union wld_object object;

	win.tw = col * win.cw;
	win.th = row * win.ch;

  if (wld.buffer) wld_buffer_unreference(wld.buffer);
	wld.buffer = wld_create_buffer(wld.ctx, win.w, win.h,
			WLD_FORMAT_ARGB8888, 0);
	wld_export(wld.buffer, WLD_WAYLAND_OBJECT_BUFFER, &object);
	wl.buffer = object.ptr;
  wl.resized = true;
}

#if CSI_22_23_PATCH
void
xsettitle(char *p, int pop)
{
	free(titlestack[tstki]);
	if (pop) {
		titlestack[tstki] = NULL;
		tstki = (tstki - 1 + TITLESTACKSIZE) % TITLESTACKSIZE;
		p = titlestack[tstki] ? titlestack[tstki] : opt_title;
	} else if (p && p[0] != '\0') {
		titlestack[tstki] = xstrdup(p);
	} else {
		titlestack[tstki] = NULL;
		p = opt_title;
	}
	xdg_toplevel_set_title(wl.xdgtoplevel, p);
	if (p) snprintf(wl.csd_title, sizeof(wl.csd_title), "%s", p);
	if (csd_visible()) { wl.needdraw = true; }
}

void
xpushtitle(void)
{
	int tstkin = (tstki + 1) % TITLESTACKSIZE;

	free(titlestack[tstkin]);
	titlestack[tstkin] = titlestack[tstki] ? xstrdup(titlestack[tstki]) : NULL;
	tstki = tstkin;
}

void
xfreetitlestack(void)
{
	for (int i = 0; i < LEN(titlestack); i++) {
		free(titlestack[i]);
		titlestack[i] = NULL;
	}
}
#else
void
xsettitle(char *title)
{
	DEFAULT(title, opt_title);
	xdg_toplevel_set_title(wl.xdgtoplevel, title);
	snprintf(wl.csd_title, sizeof(wl.csd_title), "%s", title);
	if (csd_visible()) { wl.needdraw = true; }
}
#endif

void
surfenter(void *data, struct wl_surface *surface, struct wl_output *output)
{
	if (!(IS_SET(MODE_VISIBLE)))
		win.mode |= MODE_VISIBLE;
}

void
surfleave(void *data, struct wl_surface *surface, struct wl_output *output)
{
	if(IS_SET(MODE_VISIBLE))
		win.mode &= ~MODE_VISIBLE;
}

void
xdgsurfconfigure(void *data, struct xdg_surface *surf, uint32_t serial)
{
	xdg_surface_ack_configure(surf, serial);
}

void
xdgtoplevelconfigure(void *data, struct xdg_toplevel *toplevel,
		int32_t w, int32_t h, struct wl_array *states)
{
	bool was_fullscreen = wl.fullscreen_state;
	bool was_maximized = wl.csd_maximized;
	wl.fullscreen_state = false;
	wl.csd_maximized = false;
	if (states)
	{
		uint32_t *state = states->data;
		for (int i = 0; i < states->size/4; i++)
		{
			if (state[i] == XDG_TOPLEVEL_STATE_FULLSCREEN)
				wl.fullscreen_state = true;
			if (state[i] == XDG_TOPLEVEL_STATE_MAXIMIZED)
				wl.csd_maximized = true;
		}
	}

	bool state_changed = (was_fullscreen != wl.fullscreen_state) ||
		(was_maximized != wl.csd_maximized);

	if (w == win.w && h == win.h && !state_changed)
		return;

	cresize(w, h);
	if (state_changed)
		wl.needdraw = true;
	if (!wl.configured)
		wl.configured = true;
}

static void xdgtoplevelclose(void *data, struct xdg_toplevel *toplevel)
{
	/* Send SIGHUP to shell */
	pid_t thispid = getpid();
	kill(thispid, SIGHUP);
	exit(0);
}

static void wmping(void *data, struct xdg_wm_base *wm, uint32_t serial)
{
	xdg_wm_base_pong(wm, serial);
}

static void decconfigure(void *data, struct zxdg_toplevel_decoration_v1 *deco,
		uint32_t mode)
{
	bool was_csd = wl.csd_enabled;
	wl.csd_enabled = (mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
	if (was_csd != wl.csd_enabled) {
		wl.needdraw = true;
		wl.resized = true;
		cresize(0, 0);
	}
}

static inline uchar sixd_to_8bit(int x)
{
	return x == 0 ? 0 : 0x37 + 0x28 * x;
}

static int wlloadcolor(int i, const char *name, uint32_t *color)
{
	if (!name) {
		if (BETWEEN(i, 16, 255)) { /* 256 color */
			if (i < 6*6*6+16) { /* same colors as xterm */
				*color = 0xff << 24 | sixd_to_8bit(((i-16)/36)%6) << 16
					| sixd_to_8bit(((i-16)/6)%6) << 8
					| sixd_to_8bit(((i-16)/1)%6);
			} else { /* greyscale */
				*color = 0xff << 24 | (0x8 + 0xa * (i-(6*6*6+16))) * 0x10101;
			}
			return true;
		} else
			name = colorname[i];
	}

	return wld_lookup_named_color(name, color);
}

void xloadcols(void)
{
	int i;
	static int loaded;

	if(!loaded) {
		dc.collen = MAX(LEN(colorname), 256);
		dc.col = xmalloc(dc.collen * sizeof(uint32_t));
	}

	for (i = 0; i < dc.collen; i++)
		if (!wlloadcolor(i, NULL, &dc.col[i])) {
			if (colorname[i])
				die("Could not allocate color '%s'\n", colorname[i]);
			else
				die("Could not allocate color %d\n", i);
		}

	#if ALPHA_PATCH
	/* set alpha value of bg color */
	/* apply the command line values once, so runtime changes stick */
	if (opt_alpha)
	{
		alpha = strtof(opt_alpha, NULL);
		opt_alpha = NULL;
	}
	term_alpha = (uint8_t)(alpha*255.0);
	#if ALPHA_FOCUS_HIGHLIGHT_PATCH
	if (opt_alpha_unfocused) {
		alphaUnfocused = strtof(opt_alpha_unfocused, NULL);
		opt_alpha_unfocused = NULL;
	}
	term_alpha_unfocused = (uint8_t)(alphaUnfocused*255.0);
	#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
	#endif // ALPHA_PATCH
	loaded = 1;
}

int xgetcolor(int x, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (!BETWEEN(x, 0, dc.collen))
		return 1;

	*r = (dc.col[x]>>16)&0xff;
	*g = (dc.col[x]>>8)&0xff;
	*b = dc.col[x]&0xff;

	return 0;
}

int xsetcolorname(int x, const char *name)
{
	uint32_t color;

	if (!BETWEEN(x, 0, dc.collen))
		return 1;


	if (!wlloadcolor(x, name, &color))
		return 1;

	dc.col[x] = color;

	return 0;
}

static int wlloadfont(Font *f, FcPattern *pattern, int type, int fontsize)
{
	FcPattern *configured=NULL;
	FcPattern *match=NULL;
	FcResult result;
	struct wld_extents extents;
	int wantattr, haveattr;

	if (pattern)
	{
		/*
		 * Manually configure instead of calling XftMatchFont
		 * so that we can use the configured pattern for
		 * "missing glyph" lookups.
		 */
		configured = FcPatternDuplicate(pattern);
		if (!configured)
			return 1;

		FcConfigSubstitute(NULL, configured, FcMatchPattern);
		FcDefaultSubstitute(configured);

		match = FcFontMatch(NULL, configured, &result);
		if (!match) {
			FcPatternDestroy(configured);
			return 1;
		}
	}
	else
		configured = FcNameParse((FcChar8 *)font);

	if (!(f->match = wld_font_open_pattern(wld.fontctx, match, type, fontsize))) {
		FcPatternDestroy(configured);
		FcPatternDestroy(match);
		return 1;
	}

	if ((FcPatternGetInteger(pattern, "slant", 0, &wantattr) ==
				FcResultMatch)) {
		/*
		 * Check if xft was unable to find a font with the appropriate
		 * slant but gave us one anyway. Try to mitigate.
		 */
		if ((FcPatternGetInteger(match, "slant", 0,
						&haveattr) != FcResultMatch) || haveattr < wantattr) {
			f->badslant = 1;
			fputs("font slant does not match\n", stderr);
		}
	}

	if ((FcPatternGetInteger(pattern, "weight", 0, &wantattr) ==
				FcResultMatch)) {
		if ((FcPatternGetInteger(match, "weight", 0,
						&haveattr) != FcResultMatch) || haveattr != wantattr) {
			f->badweight = 1;
			fputs("font weight does not match\n", stderr);
		}
	}


	wld_font_text_extents(f->match, ascii_printable, &extents);

	f->set = NULL;
	f->pattern = configured;

	f->ascent = f->match->ascent;
	f->descent = f->match->descent;
	f->lbearing = 0;
	f->rbearing = f->match->max_advance;

	f->height = f->ascent + f->descent;
	f->width = DIVCEIL(extents.advance, strlen(ascii_printable));

	return 0;
}

static void wlloadfonts(char *fontstr, double fontsize)
{
	FcPattern *pattern=NULL;
	double fontval;

	if (fontstr)
	{
		if (fontstr[0] == '-') {
			/* XXX: need XftXlfdParse equivalent */
			pattern = NULL;
		} else {
			pattern = FcNameParse((FcChar8 *)fontstr);
		}

		if (!pattern)
			die("can't open font %s\n", fontstr);

		if (fontsize > 1) {
			FcPatternDel(pattern, FC_PIXEL_SIZE);
			FcPatternDel(pattern, FC_SIZE);
			FcPatternAddDouble(pattern, FC_PIXEL_SIZE, (double)fontsize);
			usedfontsize = fontsize;
		} else {
			if (FcPatternGetDouble(pattern, FC_PIXEL_SIZE, 0, &fontval) ==
					FcResultMatch) {
				usedfontsize = fontval;
			} else if (FcPatternGetDouble(pattern, FC_SIZE, 0, &fontval) ==
					FcResultMatch) {
				usedfontsize = -1;
			} else {
				/*
				 * Default font size is DEFAULTFONTSIZE, if none given. This is to
				 * have a known usedfontsize value.
				 */
				FcPatternAddDouble(pattern, FC_PIXEL_SIZE, DEFAULTFONTSIZE);
				usedfontsize = DEFAULTFONTSIZE;
			}
			defaultfontsize = usedfontsize;
		}

		FcConfigSubstitute(0, pattern, FcMatchPattern);
		FcDefaultSubstitute(pattern);
	}

	if (wlloadfont(&dc.font, pattern, 0, fontsize))
		die("can't open font %s\n", fontstr);

	usedfontsize = fontsize;
	if (usedfontsize < 0) {
		defaultfontsize = fontsize;
	}

	/* Setting character width and height. */
	win.cw = ceilf(dc.font.width * cwscale);
	win.ch = ceilf(dc.font.height * chscale);

	if (pattern)
	{
		FcPatternDel(pattern, FC_SLANT);
		FcPatternAddInteger(pattern, FC_SLANT, FC_SLANT_ITALIC);
	}
	if (wlloadfont(&dc.ifont, pattern, 1, fontsize))
		die("can't open font %s\n", fontstr);

	if (pattern)
	{
		FcPatternDel(pattern, FC_WEIGHT);
		FcPatternAddInteger(pattern, FC_WEIGHT, FC_WEIGHT_BOLD);
	}
	if (wlloadfont(&dc.ibfont, pattern, 3, fontsize))
		die("can't open font %s\n", fontstr);

	if (pattern)
	{
		FcPatternDel(pattern, FC_SLANT);
		FcPatternAddInteger(pattern, FC_SLANT, FC_SLANT_ROMAN);
	}
	if (wlloadfont(&dc.bfont, pattern, 2, fontsize))
		die("can't open font %s\n", fontstr);

	FcPatternDestroy(pattern);
}

static void wlunloadfont(Font *f)
{
	wld_font_close(f->match);
	FcPatternDestroy(f->pattern);
	if (f->set)
		FcFontSetDestroy(f->set);
}

static void wlunloadfonts(void)
{
	/* Free the loaded fonts in the font cache.  */
	while (frclen > 0)
		wld_font_close(frc[--frclen].font);

	wlunloadfont(&dc.font);
	wlunloadfont(&dc.bfont);
	wlunloadfont(&dc.ifont);
	wlunloadfont(&dc.ibfont);
}

void
wlneeddraw(void)
{
	wl.needdraw = true;
}

#if ALPHA_PATCH
/* Background alpha for the current focus state. */
static uint8_t bgalpha(void)
{
	#if ALPHA_FOCUS_HIGHLIGHT_PATCH
	#if ALPHA_FOCUS_FADE_MS > 0
	if (focus_fading)
		return term_alpha_current;
	#endif // ALPHA_FOCUS_FADE_MS
	return IS_SET(MODE_FOCUSED) ? term_alpha : term_alpha_unfocused;
	#else
	return term_alpha;
	#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
}
#endif // ALPHA_PATCH

/*
 * Absolute coordinates.
 */
static void wlclear(int x1, int y1, int x2, int y2)
{
	uint32_t color = dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];
	color = (color & (uint32_t)bgalpha() << 24) | (color & 0x00FFFFFF);
	wld_fill_rectangle(wld.renderer, color, x1, y1, x2 - x1, y2 - y1);
}

int
xstartdraw(void)
{
	if(IS_SET(MODE_VISIBLE))
	{
		wld_set_target_buffer(wld.renderer, wld.buffer);
		if (wl.resized)
		{
			wl.resized = false;
			wlclear(0, 0, win.w, win.h);
		}
	}
	return IS_SET(MODE_VISIBLE);
}

void
xfinishdraw(void)
{
#if SIXEL_PATCH
	ImageList *im, *next;
	int width, height;
	int del, desty, mode, x1, x2, xend;
#if ANYSIZE_PATCH
	int bw = win.hborderpx, bh = win.vborderpx;
#else
	int bw = borderpx, bh = borderpx;
#endif // ANYSIZE_PATCH
	Line line;
#endif // SIXEL_PATCH

#if SIXEL_PATCH
	for (im = term.images; im; im = next) {
		next = im->next;

		/* do not draw or process the image, if it is not visible */
		if (im->x >= term.col || im->y >= term.row || im->y < 0)
			continue;

#if KEYBOARDSELECT_PATCH && REFLOW_PATCH
		/* do not draw the image on the search bar */
		if (im->y == term.row-1 && IS_SET(MODE_KBDSELECT) && kbds_issearchmode())
			continue;
#endif // KEYBOARDSELECT_PATCH

		/* scale the image */
		width = MAX(im->width * win.cw / im->cw, 1);
		height = MAX(im->height * win.ch / im->ch, 1);
		if (!im->pixmap) {
			im->pixmap = pixman_image_create_bits_no_clear(
			    PIXMAN_a8r8g8b8, width, height,
			    (uint32_t *)im->pixels, width * sizeof(uint32_t));
		}

		if (!im->pixmap)
			continue;

		/* draw only the parts of the image that are not erased */
		#if SCROLLBACK_PATCH || REFLOW_PATCH
		line = TLINE(im->y) + im->x;
		#else
		line = term.line[im->y] + im->x;
		#endif // SCROLLBACK_PATCH || REFLOW_PATCH
		xend = MIN(im->x + im->cols, term.col);
		for (del = 1, x1 = im->x; x1 < xend; x1 = x2) {
			mode = line->mode & ATTR_SIXEL;
			for (x2 = x1 + 1; x2 < xend; x2++) {
				if (((++line)->mode & ATTR_SIXEL) != mode)
					break;
			}
			if (mode) {
				wld_composite_image(wld.renderer, im->pixmap, NULL,
				                    bw + x1 * win.cw, bh + im->y * win.ch,
				                    (x1 - im->x) * win.cw, 0,
				                    MIN((x2 - x1) * win.cw, width - (x1 - im->x) * win.cw), height
				                   );
				del = 0;
			}
		}
		/* if all the parts are erased, we can delete the entire image */
		if (del && im->x + im->cols <= term.col)
			delete_image(im);
	}
#endif // SIXEL_PATCH

	wld_flush(wld.renderer);

	/* Draw CSD decorations after terminal content, before commit */
	if (csd_visible()) {
		wld_set_target_buffer(wld.renderer, wld.buffer);

		/* Top border */
		wld_fill_rectangle(wld.renderer, CSD_BORDER_COLOR,
			0, 0, win.w, CSD_BORDER_WIDTH);
		/* Left border */
		wld_fill_rectangle(wld.renderer, CSD_BORDER_COLOR,
			0, CSD_BORDER_WIDTH, CSD_BORDER_WIDTH, win.h - 2 * CSD_BORDER_WIDTH);
		/* Right border */
		wld_fill_rectangle(wld.renderer, CSD_BORDER_COLOR,
			win.w - CSD_BORDER_WIDTH, CSD_BORDER_WIDTH, CSD_BORDER_WIDTH,
			win.h - 2 * CSD_BORDER_WIDTH);
		/* Bottom border */
		wld_fill_rectangle(wld.renderer, CSD_BORDER_COLOR,
			0, win.h - CSD_BORDER_WIDTH, win.w, CSD_BORDER_WIDTH);

		/* Title bar background */
		wld_fill_rectangle(wld.renderer, CSD_TITLEBAR_COLOR,
			CSD_BORDER_WIDTH, CSD_BORDER_WIDTH,
			win.w - 2 * CSD_BORDER_WIDTH, CSD_TITLEBAR_HEIGHT);

		/* Title text (centered horizontally and vertically in title bar) */
		if (dc.font.match && wl.csd_title[0]) {
			int text_y = CSD_BORDER_WIDTH +
				(CSD_TITLEBAR_HEIGHT - dc.font.match->height) / 2 +
				dc.font.match->ascent;
			struct wld_extents title_ext;
			wld_font_text_extents_n(dc.font.match, wl.csd_title, strlen(wl.csd_title), &title_ext);
			int titlebar_w = win.w - 2 * CSD_BORDER_WIDTH;
			int text_x = CSD_BORDER_WIDTH + (titlebar_w - (int)title_ext.advance) / 2;
			if (text_x < CSD_BORDER_WIDTH + 8)
				text_x = CSD_BORDER_WIDTH + 8;
			wld_draw_text(wld.renderer, dc.font.match, CSD_TITLE_COLOR,
				text_x, text_y, wl.csd_title, strlen(wl.csd_title), NULL);
		}

		int btn_y = CSD_BORDER_WIDTH;
		int btn_text_y = CSD_BORDER_WIDTH +
			(dc.font.match ? (CSD_TITLEBAR_HEIGHT - dc.font.match->height) / 2 +
			dc.font.match->ascent : CSD_TITLEBAR_HEIGHT / 2);

		/* Close button */
		int close_x = win.w - CSD_BORDER_WIDTH - CSD_CLOSE_BTN_W;
		uint32_t close_bg = wl.csd_close_hover ? CSD_CLOSE_HOVER_BG : CSD_TITLEBAR_COLOR;
		wld_fill_rectangle(wld.renderer, close_bg,
			close_x, btn_y, CSD_CLOSE_BTN_W, CSD_TITLEBAR_HEIGHT);

		/* Draw X symbol for close button */
		if (dc.font.match) {
			struct wld_extents ext;
			wld_font_text_extents_n(dc.font.match, "\xc3\x97", 2, &ext);
			int x_x = close_x + (CSD_CLOSE_BTN_W - ext.advance) / 2;
			wld_draw_text(wld.renderer, dc.font.match, CSD_CLOSE_COLOR,
				x_x, btn_text_y, "\xc3\x97", 2, NULL);
		}

		/* Maximize button */
		int max_x = close_x - CSD_MAXIMIZE_BTN_W;
		uint32_t max_bg = wl.csd_maximize_hover ? CSD_BTN_HOVER_BG : CSD_TITLEBAR_COLOR;
		wld_fill_rectangle(wld.renderer, max_bg,
			max_x, btn_y, CSD_MAXIMIZE_BTN_W, CSD_TITLEBAR_HEIGHT);

		/* Draw maximize/restore symbol using rectangles */
		{
			int icon_sz = 10;
			int ix = max_x + (CSD_MAXIMIZE_BTN_W - icon_sz) / 2;
			int iy = btn_y + (CSD_TITLEBAR_HEIGHT - icon_sz) / 2;
			if (wl.csd_maximized) {
				/* Restore icon: two overlapping rectangles */
				int off = 3;
				int s = icon_sz - off;
				/* Back rectangle (offset) */
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + off, iy, s, 1);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + off, iy, 1, s);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + icon_sz - 1, iy, 1, s);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + off, iy + s - 1, s, 1);
				/* Front rectangle */
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy + off, s, 1);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy + off, 1, s);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + s - 1, iy + off, 1, s);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy + icon_sz - 1, s, 1);
			} else {
				/* Maximize icon: single rectangle outline */
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy, icon_sz, 1);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy, 1, icon_sz);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix + icon_sz - 1, iy, 1, icon_sz);
				wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, ix, iy + icon_sz - 1, icon_sz, 1);
			}
		}

		/* Minimize button */
		int min_x = max_x - CSD_MINIMIZE_BTN_W;
		uint32_t min_bg = wl.csd_minimize_hover ? CSD_BTN_HOVER_BG : CSD_TITLEBAR_COLOR;
		wld_fill_rectangle(wld.renderer, min_bg,
			min_x, btn_y, CSD_MINIMIZE_BTN_W, CSD_TITLEBAR_HEIGHT);

		/* Draw minimize symbol (horizontal line) */
		{
			int line_w = 10;
			int lx = min_x + (CSD_MINIMIZE_BTN_W - line_w) / 2;
			int ly = btn_y + CSD_TITLEBAR_HEIGHT / 2;
			wld_fill_rectangle(wld.renderer, CSD_BTN_COLOR, lx, ly, line_w, 1);
		}

		wld_flush(wld.renderer);
		wl_surface_damage(wl.surface, 0, 0, win.w, csd_dy());
		wl_surface_damage(wl.surface, 0, win.h - CSD_BORDER_WIDTH, win.w, CSD_BORDER_WIDTH);
		wl_surface_damage(wl.surface, 0, 0, CSD_BORDER_WIDTH, win.h);
		wl_surface_damage(wl.surface, win.w - CSD_BORDER_WIDTH, 0, CSD_BORDER_WIDTH, win.h);
	}

	wl_surface_attach(wl.surface, wl.buffer, 0, 0);
	wl_surface_commit(wl.surface);
	wl.needdraw = false;
}

void wltermclear(int col1, int row1, int col2, int row2)
{
	uint32_t color = dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];
	color = (color & (uint32_t)bgalpha() << 24) | (color & 0x00FFFFFF);
	#if ANYSIZE_PATCH
	wld_fill_rectangle(wld.renderer, color, win.hborderpx + col1 * win.cw,
	                   win.vborderpx + row1 * win.ch, (col2 - col1 + 1) * win.cw,
	                   (row2 - row1 + 1) * win.ch);
	#else
	wld_fill_rectangle(wld.renderer, color, borderpx + csd_dx() + col1 * win.cw,
	                   borderpx + csd_dy() + row1 * win.ch, (col2 - col1 + 1) * win.cw,
	                   (row2 - row1 + 1) * win.ch);
	#endif
}

static void wldrawCharacter(Glyph g, int x, int y)
{
	Font *font;
	uint32_t fg;
  uint32_t bg;

	static Font *prev_font;
	static uint32_t prev_mode=-1;
	static uint32_t prev_fg=-1;
	static uint32_t prev_bg=-1;

	if (g.mode==prev_mode && g.fg==prev_fg && g.bg==prev_bg)
	{
		fg=prev_fg;
		bg=prev_bg;
		font=prev_font;
	}
  else
	{
		/* Fallback on color display for attributes not supported by the font */
		if ((g.mode & (ATTR_ITALIC|ATTR_BOLD)) == (ATTR_ITALIC|ATTR_BOLD)) {
			if (dc.ibfont.badslant || dc.ibfont.badweight)
				g.fg = defaultattr;
			font = &dc.ibfont;
		} else if (g.mode & ATTR_ITALIC) {
			if (dc.ifont.badslant)
				g.fg = defaultattr;
			font = &dc.ifont;
		} else if (g.mode & ATTR_BOLD) {
			if (dc.bfont.badweight)
				g.fg = defaultattr;
			font = &dc.bfont;
		} else {
			font = &dc.font;
		}

		if (IS_TRUECOL(g.fg)) {
#if SELECTION_COLORS_PATCH
			if ((g.mode & ATTR_SELECTED))
				fg = dc.col[selectionfg] | 0xff000000;
			else
#endif // SELECTION_COLORS_PATCH
				fg = g.fg | 0xff000000;
		} else {
#if SELECTION_COLORS_PATCH
			if ((g.mode & ATTR_SELECTED))
				fg = dc.col[selectionfg];
			else
#endif // SELECTION_COLORS_PATCH
				fg = dc.col[g.fg];
		}

		if (IS_TRUECOL(g.bg)) {
#if SELECTION_COLORS_PATCH
			if (g.mode & ATTR_SELECTED)
				bg = dc.col[selectionbg] | 0xff000000;
			else
#endif // SELECTION_COLORS_PATCH
				bg = g.bg | 0xff000000;
		} else {
#if SELECTION_COLORS_PATCH
			if (g.mode & ATTR_SELECTED)
				bg = dc.col[selectionbg];
			else
#endif // SELECTION_COLORS_PATCH
				bg = dc.col[g.bg];
		}

		if (g.mode & ATTR_BOLD) {
			/*
			 * change basic system colors [0-7]
			 * to bright system colors [8-15]
			 */
#if SELECTION_COLORS_PATCH
			if (BETWEEN(selectionfg, 0, 7) && !(g.mode & ATTR_FAINT))
				fg = dc.col[selectionfg + 8];
#else
			if (BETWEEN(g.fg, 0, 7) && !(g.mode & ATTR_FAINT))
				fg = dc.col[g.fg + 8];
#endif // SELECTION_COLORS_PATCH
		}

		if (IS_SET(MODE_REVERSE)) {
			if (fg == dc.col[defaultfg]) {
				fg = dc.col[defaultbg];
			} else {
				fg = ~(fg & 0xffffff);
			}

			if (bg == dc.col[defaultbg]) {
				bg = dc.col[defaultfg];
			} else {
				bg = ~(bg & 0xffffff);
			}
		}

		if (g.mode & ATTR_REVERSE) {
#if SPOILER_PATCH
			if (bg == fg) {
				bg = dc.col[defaultfg];
				fg = dc.col[defaultbg];
			} else {
				uint32_t temp = fg;
				fg = bg;
				bg = temp;
			}
#else
			uint32_t temp = fg;
			fg = bg;
			bg = temp;
#endif // SPOILER_PATCH
		}

		if (g.mode & ATTR_FAINT && !(g.mode & ATTR_BOLD)) {
			fg = (fg & (0xff << 24))
				| ((((fg >> 16) & 0xff) / 2) << 16)
				| ((((fg >> 8) & 0xff) / 2) << 8)
				| ((fg & 0xff) / 2);
		}

		if (g.mode & ATTR_BLINK && win.mode & MODE_BLINK)
			fg = bg;

		if (g.mode & ATTR_INVISIBLE)
			fg = bg;

		prev_mode=g.mode;
		prev_fg=fg;
		prev_bg=fg;
		prev_font=font;
	}

	int charlen = g.mode & ATTR_WIDE ? 2 : 1;
	#if ANYSIZE_PATCH
	int winx = win.hborderpx + x * win.cw;
  int winy = win.vborderpx + y * win.ch;
	int width = charlen * win.cw;
	#else
	int winx = borderpx + csd_dx() + x * win.cw;
	int winy = borderpx + csd_dy() + y * win.ch;
	int width = charlen * win.cw;
	#endif // ANYSIZE_PATCH

	/* Intelligent cleaning up of the borders. */
	#if ANYSIZE_PATCH
	if (x == 0) {
		wlclear(0, (y == 0)? 0 : winy, win.hborderpx,
				((winy + win.ch >= win.vborderpx + win.th)? win.h : (winy + win.ch)));
	}
	if (winx + width >= win.hborderpx + win.tw) {
		wlclear(winx + width, (y == 0)? 0 : winy, win.w,
				((winy + win.ch >= win.vborderpx + win.th)? win.h : (winy + win.ch)));
	}
	if (y == 0)
		wlclear(winx, 0, winx + width, win.vborderpx);
	if (winy + win.ch >= win.vborderpx + win.th)
		wlclear(winx, winy + win.ch, winx + width, win.h);
	#else
	if (x == 0) {
		wlclear(0, (y == 0)? 0 : winy, borderpx + csd_dx(),
				((winy + win.ch >= borderpx + csd_dy() + win.th)? win.h : (winy + win.ch)));
	}
	if (winx + width >= borderpx + csd_dx() + win.tw) {
		wlclear(winx + width, (y == 0)? 0 : winy, win.w,
				((winy + win.ch >= borderpx + csd_dy() + win.th)? win.h : (winy + win.ch)));
	}
	if (y == 0)
		wlclear(winx, 0, winx + width, borderpx + csd_dy());
	if (winy + win.ch >= borderpx + csd_dy() + win.th)
		wlclear(winx, winy + win.ch, winx + width, win.h);
  #endif
	/* Clean up the region we want to draw to. */
	{
		uint32_t cellbg = bg;
		uint32_t cellalpha = bgalpha();
		#if ALPHA_PATCH && ALPHA_FOCUS_HIGHLIGHT_PATCH
		/* sentinel background, e.g. an inactive tmux pane */
		if (unfocusedpanebg >= 0 && (bg & 0x00FFFFFF) == (uint32_t)unfocusedpanebg) {
			cellbg = dc.col[defaultbg];
			cellalpha = MIN(cellalpha, term_alpha_unfocused);
		}
		#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
		wld_fill_rectangle(wld.renderer, (cellbg & (cellalpha << 24)) | (cellbg & 0x00FFFFFF), winx, winy, width, win.ch);
	}

	#if KITTY_GRAPHICS_PATCH
	/* Image placeholders are drawn as spaces, the images are drawn
	 * separately (see xdrawimages). */
	if (g.mode & ATTR_IMAGE)
		return;
	#endif // KITTY_GRAPHICS_PATCH

	/*
	 * Search for the range in the to be printed string of glyphs
	 * that are in the main font. Then print that range. If
	 * some glyph is found that is not in the font, do the
	 * fallback dance.
	 */
	char s[UTF_SIZ];
	utf8encode(g.u, s);
	Rune unicodep;
	int u8cblen = utf8decode(s, &unicodep, UTF_SIZ);

	if (wld_font_ensure_char(font->match, unicodep)) {
		wld_draw_text(wld.renderer,
				font->match, fg, winx,
				winy + font->ascent,
				s, u8cblen, NULL);
	}
	else
	{
		/* Fallback on color display for attributes not supported by the font */
		int frcflags;
		if ((g.mode & (ATTR_ITALIC|ATTR_BOLD)) == (ATTR_ITALIC|ATTR_BOLD)) {
			frcflags = FRC_ITALICBOLD;
		} else if (g.mode & ATTR_ITALIC) {
			frcflags = FRC_ITALIC;
		} else if (g.mode & ATTR_BOLD) {
			frcflags = FRC_BOLD;
		} else {
			frcflags = FRC_NORMAL;
		}

		/* Search the font cache. */
		int i=0;
		for (; i < frclen; i++) {
			bool charexists = wld_font_ensure_char(frc[i].font, unicodep);
			/* Everything correct. */
			if (charexists && frc[i].flags == frcflags)
				break;
			/* We got a default font for a not found glyph. */
			if (!charexists && frc[i].flags == frcflags && frc[i].unicodep == unicodep) {
				break;
			}
		}

		/* Nothing was found. */
		if (i >= frclen) {
			fprintf(stderr, "Missing for unicode character %x\n", unicodep);
      FcResult fcres;
			if (!font->set)
				font->set = FcFontSort(0, font->pattern, 1, 0, &fcres);
	    FcFontSet *fcsets[] = { font->set };

			/*
			 * Nothing was found in the cache. Now use
			 * some dozen of Fontconfig calls to get the
			 * font for one single character.
			 *
			 * Xft and fontconfig are design failures.
			 */
			FcPattern *fcpattern = FcPatternDuplicate(font->pattern);
			FcCharSet *fccharset = FcCharSetCreate();

			FcCharSetAddChar(fccharset, unicodep);
			FcPatternAddCharSet(fcpattern, FC_CHARSET, fccharset);
			FcPatternAddBool(fcpattern, FC_SCALABLE, 1);

			FcConfigSubstitute(0, fcpattern,
					FcMatchPattern);
			FcDefaultSubstitute(fcpattern);

			FcPattern *fontpattern = FcFontSetMatch(0, fcsets, 1,	fcpattern, &fcres);

			/*
			 * Overwrite or create the new cache entry.
			 */
			if (frclen >= frccap) {
				frccap += 16;
				frc = xrealloc(frc, frccap * sizeof(Fontcache));
			}

			frc[frclen].font = wld_font_open_pattern(wld.fontctx,	fontpattern, 0, usedfontsize);
			frc[frclen].flags = frcflags;
			frc[frclen].unicodep = unicodep;

			i = frclen;
			frclen++;

			FcPatternDestroy(fcpattern);
			FcCharSetDestroy(fccharset);
		}

		wld_draw_text(wld.renderer, frc[i].font, fg,
				winx, winy + frc[i].font->ascent,
				s, u8cblen, NULL);
	}

	if (g.mode & ATTR_UNDERLINE) {
		wld_fill_rectangle(wld.renderer, fg, winx, winy + font->ascent + 1,	width, 1);
	}

	if (g.mode & ATTR_STRUCK) {
		wld_fill_rectangle(wld.renderer, fg, winx, winy + 2 * font->ascent / 3,	width, 1);
	}

	#if OPENURLONCLICK_PATCH
	/* underline url (openurlonclick patch) */
	if (url_draw && y >= url_y1 && y <= url_y2) {
		int x1 = (y == url_y1) ? url_x1 : 0;
		int x2 = (y == url_y2) ? MIN(url_x2, term.col-1) : url_maxcol;
		if (x + charlen > x1 && x <= x2) {
			int xu = MAX(x, x1);
			int wu = (x2 - xu + 1) * win.cw;
			#if ANYSIZE_PATCH
			xu = win.hborderpx + xu * win.cw;
			#else
			xu = borderpx + csd_dx() + xu * win.cw;
			#endif // ANYSIZE_PATCH
			#if VERTCENTER_PATCH
			XftDrawRect(xw.draw, fg, xu, winy + win.cyo + dc.font.ascent * chscale + 2, wu, 1);
			#else
			XftDrawRect(xw.draw, fg, xu, winy + dc.font.ascent * chscale + 2, wu, 1);
			#endif // VERTCENTER_PATCH
			url_draw = (y != url_y2 || x + charlen <= x2);
		}
	}
	#endif // OPENURLONCLICK_PATCH
}

#if KITTY_GRAPHICS_PATCH
/* The frame buffer image that images are composited onto, valid between
 * xstartimagedraw() and xfinishimagedraw(). */
static pixman_image_t *grtarget = NULL;

/* Pixel coordinates of the top-left corner of the cell grid. */
static inline int
wlgridx(void)
{
	#if ANYSIZE_PATCH
	return win.hborderpx;
	#else
	return borderpx + csd_dx();
	#endif // ANYSIZE_PATCH
}

static inline int
wlgridy(void)
{
	#if ANYSIZE_PATCH
	return win.vborderpx;
	#else
	return borderpx + csd_dy();
	#endif // ANYSIZE_PATCH
}

/* Whether the image in the cell should be drawn with inverted colors. */
static int
wlimagereverse(Glyph g, int x, int y)
{
	return !!(g.mode & ATTR_REVERSE) ^ !!selected(x, y);
}

/* Draw (or queue for drawing) image cells between columns x1 and x2 assuming
 * that they have the same attributes (and thus the same lower 24 bits of the
 * image ID and the same placement ID). */
static void
xdrawimages(Glyph base, Line line, int x1, int y1, int x2, int reverse)
{
	int y_pix = wlgridy() + y1 * win.ch;
	uint32_t image_id_24bits = base.fg & 0xFFFFFF;
	uint32_t placement_id = tgetimgplacementid(&base);
	/* Columns and rows are 1-based, 0 means unspecified. */
	int last_col = 0;
	int last_row = 0;
	int last_start_col = 0;
	int last_start_x = x1;
	/* The most significant byte is also 1-base, subtract 1 before use. */
	uint32_t last_id_4thbyteplus1 = 0;
	/* We may need to inherit row/column/4th byte from the previous cell. */
	if (x1 > 0) {
		Glyph *prev = &line[x1 - 1];
		if ((prev->mode & ATTR_IMAGE) &&
		    (prev->fg & 0xFFFFFF) == image_id_24bits &&
		    prev->decor == base.decor) {
			last_row = tgetimgrow(prev);
			last_col = tgetimgcol(prev);
			last_id_4thbyteplus1 = tgetimgid4thbyteplus1(prev);
			last_start_col = last_col + 1;
		}
	}
	for (int x = x1; x < x2; ++x) {
		Glyph *g = &line[x];
		uint32_t cur_row = tgetimgrow(g);
		uint32_t cur_col = tgetimgcol(g);
		uint32_t cur_id_4thbyteplus1 = tgetimgid4thbyteplus1(g);
		uint32_t num_diacritics = tgetimgdiacriticcount(g);
		/* If the row is not specified, assume it's the same as the row
		 * of the previous cell. Note that `cur_row` may contain a
		 * value imputed earlier, which will be preserved if `last_row`
		 * is zero (i.e. we don't know the row of the previous cell). */
		if (last_row && (num_diacritics == 0 || !cur_row))
			cur_row = last_row;
		/* If the column is not specified and the row is the same as the
		 * row of the previous cell, then assume that the column is the
		 * next one. */
		if (last_col && (num_diacritics <= 1 || !cur_col) &&
		    cur_row == last_row)
			cur_col = last_col + 1;
		/* If the additional id byte is not specified and the
		 * coordinates are consecutive, assume the byte is also the
		 * same. */
		if (last_id_4thbyteplus1 &&
		    (num_diacritics <= 2 || !cur_id_4thbyteplus1) &&
		    cur_row == last_row && cur_col == last_col + 1)
			cur_id_4thbyteplus1 = last_id_4thbyteplus1;
		/* If we couldn't infer row and column, start from the top left
		 * corner. */
		if (cur_row == 0)
			cur_row = 1;
		if (cur_col == 0)
			cur_col = 1;
		/* If this cell breaks a contiguous stripe of image cells, draw
		 * that line and start a new one. */
		if (cur_col != last_col + 1 || cur_row != last_row ||
		    cur_id_4thbyteplus1 != last_id_4thbyteplus1) {
			uint32_t image_id = image_id_24bits;
			if (last_id_4thbyteplus1)
				image_id |= (last_id_4thbyteplus1 - 1) << 24;
			if (last_row != 0) {
				int x_pix = wlgridx() + last_start_x * win.cw;
				gr_append_imagerect(
					grtarget, image_id, placement_id,
					last_start_col - 1, last_col,
					last_row - 1, last_row, last_start_x,
					y1, x_pix, y_pix, win.cw, win.ch,
					reverse);
			}
			last_start_col = cur_col;
			last_start_x = x;
		}
		last_row = cur_row;
		last_col = cur_col;
		last_id_4thbyteplus1 = cur_id_4thbyteplus1;
		/* Populate the missing glyph data to enable inheritance between
		 * runs and support the naive implementation of tgetimgid. */
		if (!tgetimgrow(g))
			tsetimgrow(g, cur_row);
		/* We cannot save this information if there are > 511 cols. */
		if (!tgetimgcol(g) && (cur_col & ~0x1ff) == 0)
			tsetimgcol(g, cur_col);
		if (!tgetimgid4thbyteplus1(g))
			tsetimg4thbyteplus1(g, cur_id_4thbyteplus1);
	}
	uint32_t image_id = image_id_24bits;
	if (last_id_4thbyteplus1)
		image_id |= (last_id_4thbyteplus1 - 1) << 24;
	/* Draw the last contiguous stripe. */
	if (last_row != 0) {
		int x_pix = wlgridx() + last_start_x * win.cw;
		gr_append_imagerect(grtarget, image_id, placement_id,
				    last_start_col - 1, last_col, last_row - 1,
				    last_row, last_start_x, y1, x_pix, y_pix,
				    win.cw, win.ch, reverse);
	}
}

/* Draw just one image cell without inheriting attributes from the left. */
static void
xdrawoneimagecell(Glyph g, int x, int y)
{
	if (!(g.mode & ATTR_IMAGE))
		return;
	int x_pix = wlgridx() + x * win.cw;
	int y_pix = wlgridy() + y * win.ch;
	uint32_t row = tgetimgrow(&g) - 1;
	uint32_t col = tgetimgcol(&g) - 1;
	uint32_t placement_id = tgetimgplacementid(&g);
	uint32_t image_id = tgetimgid(&g);
	gr_append_imagerect(grtarget, image_id, placement_id, col, col + 1,
			    row, row + 1, x, y, x_pix, y_pix, win.cw, win.ch,
			    g.mode & ATTR_REVERSE);
}

/* Prepare for image drawing: get the pixman image of the frame buffer (the
 * renderer target set by xstartdraw()). If `dirty` is not NULL, rows with
 * animations that need to be redrawn are marked dirty. */
void
xstartimagedraw(int *dirty, int rows)
{
	union wld_object object;

	if (grtarget)
		pixman_image_unref(grtarget);
	grtarget = NULL;
	if (wld.buffer &&
	    wld_export(wld.buffer, WLD_PIXMAN_OBJECT_IMAGE, &object))
		grtarget = object.ptr;
	gr_start_drawing(grtarget, win.cw, win.ch);
	if (dirty)
		gr_mark_dirty_animations(dirty, rows);
}

/* Draw all queued image cells. The images are always drawn inside lines (or
 * the cursor cell) that are damaged by xdrawline() and xdrawcursor(). */
void
xfinishimagedraw(void)
{
	gr_finish_drawing(grtarget);
	/* The debug mode draws a marker in the top-left corner. */
	if (graphics_debug_mode)
		wl_surface_damage(wl.surface, 0, 0, 16, 16);
	if (grtarget)
		pixman_image_unref(grtarget);
	grtarget = NULL;
}
#endif // KITTY_GRAPHICS_PATCH

void xdrawline(Line line, int x1, int y, int x2)
{
	// Go from the end to the beginning to avoid parts of characters that are to wide to be overwritten
	for (int x = x2; x > x1;) {
		x--;
		Glyph new = line[x];
		if (new.mode == ATTR_WDUMMY)
			continue;
		if (selected(x, y))
		{
			#if SELECTION_COLORS_PATCH
			new.mode |= ATTR_SELECTED;
			#else
			new.mode ^= ATTR_REVERSE;
			#endif // SELECTION_COLORS_PATCH
		}

		wldrawCharacter(new, x, y);
	}

	#if KITTY_GRAPHICS_PATCH
	/* Queue the images of placeholder cells after the text of the line.
	 * Runs of cells with the same image attributes are drawn together. */
	for (int x = x1; x < x2;) {
		Glyph base = line[x];
		int reverse, xe;

		if (!(base.mode & ATTR_IMAGE)) {
			x++;
			continue;
		}
		reverse = wlimagereverse(base, x, y);
		for (xe = x + 1; xe < x2; xe++) {
			if (!(line[xe].mode & ATTR_IMAGE) ||
			    line[xe].fg != base.fg ||
			    line[xe].decor != base.decor ||
			    wlimagereverse(line[xe], xe, y) != reverse)
				break;
		}
		xdrawimages(base, line, x, y, xe, reverse);
		x = xe;
	}
	#endif // KITTY_GRAPHICS_PATCH

	#if ANYSIZE_PATCH
	wl_surface_damage(wl.surface, 0, win.vborderpx + y * win.ch, win.w, win.ch);
	#else
	wl_surface_damage(wl.surface, 0, borderpx + csd_dy() + y * win.ch, win.w, win.ch);
	#endif
}

static void wldrawglyph(Glyph g, int x, int y)
{
	g.mode &= ~ATTR_REVERSE; // This function is only used for the cursor, so the reverse attribute is not needed (otherwise the cursor stops blinking in certain cases)
	wldrawCharacter(g, x, y);
	#if KITTY_GRAPHICS_PATCH
	if (g.mode & ATTR_IMAGE) {
		xstartimagedraw(NULL, 0);
		xdrawoneimagecell(g, x, y);
		xfinishimagedraw();
	}
	#endif // KITTY_GRAPHICS_PATCH
}

static void wlloadcursor(void)
{
	char *names[] = { mouseshape, "xterm", "ibeam", "text" };
	int i;

	cursor.theme = wl_cursor_theme_load(NULL, 32, wl.shm);

	for (i = 0; !cursor.cursor && i < LEN(names); i++)
		cursor.cursor = wl_cursor_theme_get_cursor(cursor.theme, names[i]);

	cursor.surface = wl_compositor_create_surface(wl.cmp);

	if (wl.csd_enabled)
	{
		/* Load default cursor (same as text cursor) */
		wl.cursor_default = cursor.cursor;

		/* Load resize cursors for CSD borders */
		static const char *top_names[] = { "top_side", "n-resize", "ns-resize", NULL };
		static const char *bottom_names[] = { "bottom_side", "s-resize", "ns-resize", NULL };
		static const char *left_names[] = { "left_side", "w-resize", "ew-resize", NULL };
		static const char *right_names[] = { "right_side", "e-resize", "ew-resize", NULL };
		static const char *tl_names[] = { "top_left_corner", "nw-resize", "nwse-resize", NULL };
		static const char *tr_names[] = { "top_right_corner", "ne-resize", "nesw-resize", NULL };
		static const char *bl_names[] = { "bottom_left_corner", "sw-resize", "nesw-resize", NULL };
		static const char *br_names[] = { "bottom_right_corner", "se-resize", "nwse-resize", NULL };
		static const char *topbar_names[] = { "left_ptr", NULL };

		for (i = 0; top_names[i] && !wl.cursor_top; i++)
			wl.cursor_top = wl_cursor_theme_get_cursor(cursor.theme, top_names[i]);
		for (i = 0; bottom_names[i] && !wl.cursor_bottom; i++)
			wl.cursor_bottom = wl_cursor_theme_get_cursor(cursor.theme, bottom_names[i]);
		for (i = 0; left_names[i] && !wl.cursor_left; i++)
			wl.cursor_left = wl_cursor_theme_get_cursor(cursor.theme, left_names[i]);
		for (i = 0; right_names[i] && !wl.cursor_right; i++)
			wl.cursor_right = wl_cursor_theme_get_cursor(cursor.theme, right_names[i]);
		for (i = 0; tl_names[i] && !wl.cursor_top_left; i++)
			wl.cursor_top_left = wl_cursor_theme_get_cursor(cursor.theme, tl_names[i]);
		for (i = 0; tr_names[i] && !wl.cursor_top_right; i++)
			wl.cursor_top_right = wl_cursor_theme_get_cursor(cursor.theme, tr_names[i]);
		for (i = 0; bl_names[i] && !wl.cursor_bottom_left; i++)
			wl.cursor_bottom_left = wl_cursor_theme_get_cursor(cursor.theme, bl_names[i]);
		for (i = 0; br_names[i] && !wl.cursor_bottom_right; i++)
			wl.cursor_bottom_right = wl_cursor_theme_get_cursor(cursor.theme, br_names[i]);
		for (i = 0; topbar_names[i] && !wl.cursor_topbar; i++)
			wl.cursor_topbar = wl_cursor_theme_get_cursor(cursor.theme, topbar_names[i]);
	}
}

void xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og)
{
	uint32_t drawcol;

	#if !DYNAMIC_CURSOR_COLOR_PATCH
	/* remove the old cursor */
	if (selected(ox, oy))
		#if SELECTION_COLORS_PATCH
		og.mode |= ATTR_SELECTED;
		#else
		og.mode ^= ATTR_REVERSE;
		#endif // SELECTION_COLORS_PATCH
	#endif // DYNAMIC_CURSOR_COLOR_PATCH

	wldrawglyph(og, ox, oy);

	if (IS_SET(MODE_HIDE))
		return;

	#if KITTY_GRAPHICS_PATCH
	/* If it's an image, just draw a ballot box for simplicity. */
	if (g.mode & ATTR_IMAGE)
		g.u = 0x2610;
	#endif // KITTY_GRAPHICS_PATCH

	/*
	 * Select the right color for the right mode.
	 */
	g.mode &= ATTR_BOLD|ATTR_ITALIC|ATTR_UNDERLINE|ATTR_STRUCK|ATTR_WIDE
	#if BOXDRAW_PATCH
	|ATTR_BOXDRAW
	#endif // BOXDRAW_PATCH
//	#if DYNAMIC_CURSOR_COLOR_PATCH
//	|ATTR_REVERSE
//	#endif // DYNAMIC_CURSOR_COLOR_PATCH
	#if KEYBOARDSELECT_PATCH && REFLOW_PATCH
	|ATTR_HIGHLIGHT
	#endif // KEYBOARDSELECT_PATCH
	;

	if (ox != cx || oy != cy) {
	  #if ANYSIZE_PATCH
		wl_surface_damage(wl.surface, win.hborderpx + ox * win.cw,
				win.vborderpx + oy * win.ch, win.cw, win.ch);
		#else
		wl_surface_damage(wl.surface, borderpx + csd_dx() + ox * win.cw,
				borderpx + csd_dy() + oy * win.ch, win.cw, win.ch);
		#endif
	}

	if (IS_SET(MODE_REVERSE)) {
		g.mode |= ATTR_REVERSE;
		g.bg = defaultfg;
		#if SELECTION_COLORS_PATCH
		g.fg = defaultcs;
		drawcol = dc.col[defaultrcs];
		#else
		if (selected(cx, cy)) {
			drawcol = dc.col[defaultcs];
			g.fg = defaultrcs;
		} else {
			drawcol = dc.col[defaultrcs];
			g.fg = defaultcs;
		}
		#endif // SELECTION_COLORS_PATCH
	} else {
		#if SELECTION_COLORS_PATCH
		#if DYNAMIC_CURSOR_COLOR_PATCH
		unsigned int tmpcol = g.bg;
		g.bg = g.fg;
		g.fg = tmpcol;
		#else
		g.fg = defaultbg;
		g.bg = defaultcs;
		#endif // DYNAMIC_CURSOR_COLOR_PATCH
		drawcol = dc.col[defaultcs];
    #else
		if (selected(cx, cy)) {
			#if KEYBOARDSELECT_PATCH && REFLOW_PATCH
			g.mode &= ~(ATTR_REVERSE | ATTR_HIGHLIGHT);
			#elif DYNAMIC_CURSOR_COLOR_PATCH
			g.mode &= ~ATTR_REVERSE;
			#endif // DYNAMIC_CURSOR_COLOR_PATCH
			g.fg = defaultfg;
			g.bg = defaultrcs;
		} else {
			#if DYNAMIC_CURSOR_COLOR_PATCH
			unsigned int tmpcol = g.bg;
			g.bg = g.fg;
			g.fg = tmpcol;
			#else
			g.fg = defaultbg;
			g.bg = defaultcs;
			#endif // DYNAMIC_CURSOR_COLOR_PATCH
		}
		#if DYNAMIC_CURSOR_COLOR_PATCH
		if (IS_TRUECOL(g.bg))
			drawcol = g.bg;
		else
			drawcol = dc.col[g.bg];
		#else
		drawcol = dc.col[g.bg];
		#endif // DYNAMIC_CURSOR_COLOR_PATCH
    #endif // SELECTION_COLORS_PATCH
	}

	#if KEYBOARDSELECT_PATCH && REFLOW_PATCH
	if (g.mode & ATTR_HIGHLIGHT)
		g.mode ^= ATTR_REVERSE;
	#endif // KEYBOARDSELECT_PATCH

	/* draw the new one */
	if (IS_SET(MODE_FOCUSED)) {
		switch (win.cursor) {
		  #if !BLINKING_CURSOR_PATCH
			case 7: /* st-wl extension: snowman */
				g.u = 0x2603;
			/* FALLTHROUGH */
		  #endif // BLINKING_CURSOR_PATCH
			case 0: /* Blinking Block */
			case 1: /* Blinking Block (Default) */
			  #if BLINKING_CURSOR_PATCH
			  if (IS_SET(MODE_BLINK) == IS_FLAG_SET(g, ATTR_REVERSE))
				  break;
			  /* FALLTHROUGH */
			  #endif // BLINKING_CURSOR_PATCH
			case 2: /* Steady Block */
				wldrawglyph(g, cx, cy);
				break;
			case 3: /* Blinking Underline */
			  #if BLINKING_CURSOR_PATCH
			  if (IS_SET(MODE_BLINK) == IS_FLAG_SET(g, ATTR_REVERSE))
			  	break;
			  /* FALLTHROUGH */
			  #endif // BLINKING_CURSOR_PATCH
			case 4: /* Steady Underline */
			  #if ANYSIZE_PATCH
				wld_fill_rectangle(wld.renderer, drawcol,
						win.hborderpx + cx * win.cw,
						win.vborderpx + (cy + 1) * win.ch - cursorthickness,
						win.cw, cursorthickness);
			  #else
			  wld_fill_rectangle(wld.renderer, drawcol,
					borderpx + csd_dx() + cx * win.cw,
					borderpx + csd_dy() + (cy + 1) * win.ch - cursorthickness,
					win.cw, cursorthickness);
			  #endif // ANYSIZE_PATCH
				break;
			case 5: /* Blinking bar */
			#if BLINKING_CURSOR_PATCH
			  if (IS_SET(MODE_BLINK) == IS_FLAG_SET(g, ATTR_REVERSE))
					break;
			/* FALLTHROUGH */
			#endif // BLINKING_CURSOR_PATCH
			case 6: /* Steady bar */
				wld_fill_rectangle(wld.renderer, drawcol,
					  #if ANYSIZE_PATCH
  					win.hborderpx + cx * win.cw,
	  				win.vborderpx + cy * win.ch,
		  			#else
						borderpx + csd_dx() + cx * win.cw,
						borderpx + csd_dy() + cy * win.ch,
						#endif
						cursorthickness, win.ch);
				break;
			#if BLINKING_CURSOR_PATCH
			case 7: /* Blinking st cursor */
			  if (IS_SET(MODE_BLINK) == IS_FLAG_SET(g, ATTR_REVERSE))
					break;
				/* FALLTHROUGH */
			case 8: /* Steady st cursor */
				g.u = stcursor;
		    wldrawglyph(g, cx, cy);
				break;
			#endif // BLINKING_CURSOR_PATCH
		}
	} else {
		wld_fill_rectangle(wld.renderer, drawcol,
				#if ANYSIZE_PATCH
				win.hborderpx + cx * win.cw,
				win.vborderpx + cy * win.ch,
				#else
				borderpx + csd_dx() + cx * win.cw,
				borderpx + csd_dy() + cy * win.ch,
				#endif // ANYSIZE_PATCH
				win.cw - 1, 1);
		wld_fill_rectangle(wld.renderer, drawcol,
				#if ANYSIZE_PATCH
				win.hborderpx + cx * win.cw,
				win.vborderpx + cy * win.ch,
				#else
				borderpx + csd_dx() + cx * win.cw,
				borderpx + csd_dy() + cy * win.ch,
				#endif // ANYSIZE_PATCH
				1, win.ch - 1);
		wld_fill_rectangle(wld.renderer, drawcol,
				#if ANYSIZE_PATCH
				win.hborderpx + (cx + 1) * win.cw - 1,
				win.vborderpx + cy * win.ch,
				#else
				borderpx + csd_dx() + (cx + 1) * win.cw - 1,
				borderpx + csd_dy() + cy * win.ch,
				#endif // ANYSIZE_PATCH
				1, win.ch - 1);
		wld_fill_rectangle(wld.renderer, drawcol,
				#if ANYSIZE_PATCH
				win.hborderpx + cx * win.cw,
				win.vborderpx + (cy + 1) * win.ch - 1,
				#else
				borderpx + csd_dx() + cx * win.cw,
				borderpx + csd_dy() + (cy + 1) * win.ch - 1,
				#endif // ANYSIZE_PATCH
				win.cw, 1);
	}
	#if ANYSIZE_PATCH
	wl_surface_damage(wl.surface, win.hborderpx + cx * win.cw,
			win.vborderpx + cy * win.ch, win.cw, win.ch);
	#else
	wl_surface_damage(wl.surface, borderpx + csd_dx() + cx * win.cw,
			borderpx + csd_dy() + cy * win.ch, win.cw, win.ch);
	#endif
}

void
regglobal(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version)
{
	if (strcmp(interface, "wl_compositor") == 0)
	{
		wl.cmp = wl_registry_bind(registry, name, &wl_compositor_interface, 3);
	}
	else if (strcmp(interface, "xdg_wm_base") == 0)
	{
		wl.wm = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wl.wm, &wmlistener, NULL);
	}
	else if (strcmp(interface, "wl_shm") == 0)
	{
		wl.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	}
	else if (strcmp(interface, "wl_seat") == 0)
	{
		wl.seat = wl_registry_bind(registry, name, &wl_seat_interface, 4);
	}
	else if (strcmp(interface, "wl_data_device_manager") == 0)
	{
		wl.datadevmanager = wl_registry_bind(registry, name,
				&wl_data_device_manager_interface, 1);
	}
	else if (strcmp(interface, "zwp_primary_selection_device_manager_v1") == 0)
	{
		wl.primseldevmanager = wl_registry_bind(registry, name,
				&zwp_primary_selection_device_manager_v1_interface, 1);
	}
	else if (strcmp(interface, "wl_output") == 0)
	{
		/* bind to outputs so we can get surface enter events */
		wl_registry_bind(registry, name, &wl_output_interface, 2);
	}
	else if (strcmp(interface, "zxdg_decoration_manager_v1") == 0)
	{
		wl.decoration_manager=wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
	}
}

void
regglobalremove(void *data, struct wl_registry *registry, uint32_t name)
{
}

void
datadevoffer(void *data, struct wl_data_device *datadev,
		struct wl_data_offer *offer)
{
	wl_data_offer_add_listener(offer, &dataofferlistener, NULL);
}

void
datadeventer(void *data, struct wl_data_device *datadev, uint32_t serial,
		struct wl_surface *surf, wl_fixed_t x, wl_fixed_t y,
		struct wl_data_offer *offer)
{
}

void
datadevleave(void *data, struct wl_data_device *datadev)
{
}

void
datadevmotion(void *data, struct wl_data_device *datadev, uint32_t time,
		wl_fixed_t x, wl_fixed_t y)
{
}

void
datadevdrop(void *data, struct wl_data_device *datadev)
{
}

void
datadevselection(void *data, struct wl_data_device *datadev,
		struct wl_data_offer *offer)
{
	if (offer && (uintptr_t) wl_data_offer_get_user_data(offer) == 1)
		wl.seloffer = offer;
	else
		wl.seloffer = NULL;
}

void
dataofferoffer(void *data, struct wl_data_offer *offer, const char *mimetype)
{
	/* mark the offer as usable if it supports plain text */
	if (strncmp(mimetype, "text/plain", 10) == 0)
		wl_data_offer_set_user_data(offer, (void *)(uintptr_t) 1);
}

void
datasrctarget(void *data, struct wl_data_source *source, const char *mimetype)
{
}

static void
writeall(int fd, const char *buf, size_t len)
{
	ssize_t r;

	while (len > 0) {
		if ((r = write(fd, buf, len)) < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "write selection: %s\n", strerror(errno));
			return;
		}
		buf += r;
		len -= r;
	}
}

void
datasrcsend(void *data, struct wl_data_source *source, const char *mimetype,
		int32_t fd)
{
	if (wlsel.primary)
		writeall(fd, wlsel.primary, strlen(wlsel.primary));
	close(fd);
}

void
datasrccancelled(void *data, struct wl_data_source *source)
{
	if (wlsel.source == source) {
		wlsel.source = NULL;
		free(wlsel.primary);
		wlsel.primary = NULL;
		/*
		 * Losing clipboard ownership (e.g. because an unrelated tmux
		 * pane emitted an OSC 52 clipboard-set, or another app copied
		 * something) must not blow away the on-screen selection - that
		 * is what the primary selection is for. Only fall back to
		 * clearing it here when there is no primary-selection support
		 * and the clipboard is standing in for it (see setprimsel).
		 */
		if (!wl.primseldevmanager)
			selclear();
	}
	wl_data_source_destroy(source);
}

void
primseldevoffer(void *data, struct zwp_primary_selection_device_v1 *dev,
		struct zwp_primary_selection_offer_v1 *offer)
{
	zwp_primary_selection_offer_v1_add_listener(offer, &primselofferlistener,
			NULL);
}

void
primseldevselection(void *data, struct zwp_primary_selection_device_v1 *dev,
		struct zwp_primary_selection_offer_v1 *offer)
{
	if (offer && (uintptr_t) zwp_primary_selection_offer_v1_get_user_data(offer) == 1)
		wl.primseloffer = offer;
	else
		wl.primseloffer = NULL;
}

void
primseloffer(void *data, struct zwp_primary_selection_offer_v1 *offer,
		const char *mimetype)
{
	/* mark the offer as usable if it supports plain text */
	if (strncmp(mimetype, "text/plain", 10) == 0)
		zwp_primary_selection_offer_v1_set_user_data(offer, (void *)(uintptr_t) 1);
}

void
primselsrcsend(void *data, struct zwp_primary_selection_source_v1 *source,
		const char *mimetype, int32_t fd)
{
	if (wlprimsel.text)
		writeall(fd, wlprimsel.text, strlen(wlprimsel.text));
	close(fd);
}

void
primselsrccancelled(void *data, struct zwp_primary_selection_source_v1 *source)
{
	if (wlprimsel.source == source) {
		wlprimsel.source = NULL;
		free(wlprimsel.text);
		wlprimsel.text = NULL;
		selclear();
	}
	zwp_primary_selection_source_v1_destroy(source);
}

void
wlinit(int cols, int rows)
{
	wl.needdraw = true;
	wl.resized = true;
	strcpy(wl.csd_title, "st-wl");

	if (!(wl.dpy = wl_display_connect(NULL)))
		die("Can't open display\n");

	struct wl_registry *registry = wl_display_get_registry(wl.dpy);
	wl_registry_add_listener(registry, &reglistener, NULL);
	wld.ctx = wld_wayland_create_context(wl.dpy);
	wld.renderer = wld_create_renderer(wld.ctx);

	#if KITTY_GRAPHICS_PATCH
	/* Initialize the graphics (image display) module. It registers
	 * gr_deinit() with atexit(). */
	gr_init();
	#endif // KITTY_GRAPHICS_PATCH

	wl_display_roundtrip(wl.dpy);

	if (!wl.shm)
		die("Display has no SHM\n");
	if (!wl.seat)
		die("Display has no seat\n");
	if (!wl.datadevmanager)
		die("Display has no data device manager\n");
	if (!wl.wm)
		die("Display has no window manager\n");
	if (!wl.decoration_manager) {
		DEBUGPRNT("# Display has no decoration manager, using CSD\n");
		wl.csd_enabled = true;
	}

	wl.keyboard = wl_seat_get_keyboard(wl.seat);
	wl_keyboard_add_listener(wl.keyboard, &kbdlistener, NULL);
	wl.pointer = wl_seat_get_pointer(wl.seat);
	wl_pointer_add_listener(wl.pointer, &ptrlistener, NULL);
	wl.datadev = wl_data_device_manager_get_data_device(wl.datadevmanager,
			wl.seat);
	wl_data_device_add_listener(wl.datadev, &datadevlistener, NULL);

	if (wl.primseldevmanager) {
		wl.primseldev = zwp_primary_selection_device_manager_v1_get_device(
				wl.primseldevmanager, wl.seat);
		zwp_primary_selection_device_v1_add_listener(wl.primseldev,
				&primseldevlistener, NULL);
	} else {
		DEBUGPRNT("# Display has no primary selection support, "
				"falling back to clipboard for text selection\n");
	}

	/* font */
	if (!FcInit())
		die("Could not init fontconfig.\n");

	usedfont = opt_font ? opt_font : font;
	wld.fontctx = wld_font_create_context();
	wlloadfonts(usedfont, DEFAULTFONTSIZE);

	xloadcols();
	wlloadcursor();

	/* adjust fixed window geometry */
	#if ANYGEOMETRY_PATCH
	switch (geometry) {
	case CellGeometry:
		#if ANYSIZE_PATCH
		win.w = 2 * win.hborderpx + cols * win.cw + csd_extra_w();
		win.h = 2 * win.vborderpx + rows * win.ch + csd_extra_h();
		#else
		win.w = 2 * borderpx + cols * win.cw + csd_extra_w();
		win.h = 2 * borderpx + rows * win.ch + csd_extra_h();
		#endif // ANYGEOMETRY_PATCH | ANYSIZE_PATCH
		break;
	case PixelGeometry:
		win.w = cols;
		win.h = rows;
		cols = (win.w - 2 * borderpx - csd_extra_w()) / win.cw;
		rows = (win.h - 2 * borderpx - csd_extra_h()) / win.ch;
		break;
	}
	#elif ANYSIZE_PATCH
	win.w = 2 * win.hborderpx + cols * win.cw + csd_extra_w();
	win.h = 2 * win.vborderpx + rows * win.ch + csd_extra_h();
	#else
	win.w = 2 * borderpx + cols * win.cw + csd_extra_w();
	win.h = 2 * borderpx + rows * win.ch + csd_extra_h();
	#endif // ANYGEOMETRY_PATCH | ANYSIZE_PATCH

	wl.surface = wl_compositor_create_surface(wl.cmp);
	wl_surface_add_listener(wl.surface, &surflistener, NULL);

	wl.xdgsurface = xdg_wm_base_get_xdg_surface(wl.wm, wl.surface);
	xdg_surface_add_listener(wl.xdgsurface, &xdgsurflistener, NULL);
	wl.xdgtoplevel = xdg_surface_get_toplevel(wl.xdgsurface);
	xdg_toplevel_add_listener(wl.xdgtoplevel, &xdgtoplevellistener, NULL);
	xdg_toplevel_set_app_id(wl.xdgtoplevel, opt_class ? opt_class : termclass);

#if !NO_WINDOW_DECORATIONS_PATCH
	if (wl.decoration_manager)
	{
		wl.csd_decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(wl.decoration_manager, wl.xdgtoplevel);
		zxdg_toplevel_decoration_v1_add_listener(wl.csd_decoration, &decorlistener, NULL);
		zxdg_toplevel_decoration_v1_set_mode(wl.csd_decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
#endif

	wl_surface_commit(wl.surface);

	wl.xkb.ctx = xkb_context_new(0);

	win.mode = MODE_NUMLOCK;
	resettitle();

// Since this routine is only called at startup, and wlsel is a static variable, no need to initialize to zero
//	wlsel.tclick1 = 0;
//	wlsel.tclick2 = 0;
//	wlsel.primary = NULL;
//	wlsel.source = NULL;
}

void
run(void)
{
	fd_set rfd;
	int wlfd = wl_display_get_fd(wl.dpy), blinkset = 0;
	int ttyfd;
	int drawing;
	struct timespec drawtimeout, now, lastblink, trigger;
	long timeout;
	#if KITTY_GRAPHICS_PATCH
	struct timespec grlastdraw = {0};
	#endif // KITTY_GRAPHICS_PATCH

	/* Look for initial configure. */
	wl_display_roundtrip(wl.dpy);
	ttyfd = ttynew(opt_line, shell, opt_io, opt_cmd);
	cresize(win.w, win.h);

	if (!(IS_SET(MODE_VISIBLE)))
		win.mode |= MODE_VISIBLE;

	clock_gettime(CLOCK_MONOTONIC, &lastblink);

	drawtimeout.tv_sec = 0;

	for (drawing=0, timeout=0;;) {
		FD_ZERO(&rfd);
		FD_SET(ttyfd, &rfd);
		FD_SET(wlfd, &rfd);

		#if SYNC_PATCH
		if (ttyread_pending())
			timeout=0;
		#endif

		if (timeout<0)
			timeout=0;
		else if (timeout > 999) // We assume the timeout is always less the 1 sec (we set drawtimeout.tv_sec always to 0)
			timeout = 999;

		drawtimeout.tv_nsec = 1000000 * timeout;

		/* Dispatch any already-queued wayland events before blocking */
		wl_display_dispatch_pending(wl.dpy);
		if (wl_display_flush(wl.dpy) == -1 && errno != EAGAIN)
			break;

		/* Prepare for non-blocking read: must be done before pselect */
		while (wl_display_prepare_read(wl.dpy) != 0)
			wl_display_dispatch_pending(wl.dpy);

		if (pselect(MAX(wlfd, ttyfd)+1, &rfd, NULL, NULL, &drawtimeout, NULL) < 0) {
			wl_display_cancel_read(wl.dpy);
			if (errno == EINTR)
				continue;
			die("select failed: %s\n", strerror(errno));
		}

		if (FD_ISSET(wlfd, &rfd))
			wl_display_read_events(wl.dpy);
		else
			wl_display_cancel_read(wl.dpy);

		/* Dispatch any events that were read */
		wl_display_dispatch_pending(wl.dpy);

		#if SYNC_PATCH
		int ttyin = FD_ISSET(ttyfd, &rfd) || ttyread_pending();
		if (ttyin)
		#else
		if (FD_ISSET(ttyfd, &rfd))
		#endif
		{
			ttyread();
		}

		clock_gettime(CLOCK_MONOTONIC, &now);

		/* Process key repeat before drawing delay to prevent starvation */
		if (repeat.len > 0 && keyrepeatinterval > 0)
		{
			long timeDiff = TIMEDIFF(now, repeat.last);
			if ( !repeat.started)
			{
				if (timeDiff >= keyrepeatdelay)
				{
					repeat.started = true;
					repeat.last = now;
					ttywrite(repeat.str, repeat.len, 1);
					win.mode |= MODE_BLINK; // during repeat, disable blinking
					tsetdirtattr(ATTR_BLINK);
					lastblink = now;
					wlneeddraw();
				}
			}
			else
			{
				if (timeDiff >= keyrepeatinterval)
				{
					repeat.last = now;
					ttywrite(repeat.str, repeat.len, 1);
					win.mode |= MODE_BLINK; // during repeat, disable blinking
					tsetdirtattr(ATTR_BLINK);
					lastblink = now;
					wlneeddraw();
				}
			}
		}


		/*
		 * To reduce flicker and tearing, when new content or event
		 * triggers drawing, we first wait a bit to ensure we got
		 * everything, and if nothing new arrives - we draw.
		 * We start with trying to wait minlatency ms. If more content
		 * arrives sooner, we retry with shorter and shorter periods,
		 * and eventually draw even without idle after maxlatency ms.
		 * Typically this results in low latency while interacting,
		 * maximum latency intervals during `cat huge.txt`, and perfect
		 * sync with periodic updates from animations/key-repeats/etc.
		 */
		#if SYNC_PATCH
		if (ttyin)
		#else
		if (FD_ISSET(ttyfd, &rfd))
		#endif // SYNC_PATCH
		{
			if (!drawing) {
				trigger = now;
        drawing=1;
      }
			timeout = (maxlatency - TIMEDIFF(now, trigger));
			if (timeout > 0)
      {
				if (repeat.len > 0 && keyrepeatinterval > 0) {
					long rep_timeout;
					if (!repeat.started)
						rep_timeout = keyrepeatdelay - TIMEDIFF(now, repeat.last);
					else
						rep_timeout = keyrepeatinterval - TIMEDIFF(now, repeat.last);
					if (rep_timeout < timeout)
						timeout = rep_timeout;
				}
				continue;  /* we have time, try to find idle */
      }
		}

		#if SYNC_PATCH
		if (tinsync(su_timeout)) {
			/*
			 * on synchronized-update draw-suspension: don't reset
			 * drawing so that we draw ASAP once we can (just after
			 * ESU). it won't be too soon because we already can
			 * draw now but we skip. we set timeout > 0 to draw on
			 * SU-timeout even without new content.
			 */
			timeout = minlatency;
			if (repeat.len > 0 && keyrepeatinterval > 0) {
				long rep_timeout;
				if (!repeat.started)
					rep_timeout = keyrepeatdelay - TIMEDIFF(now, repeat.last);
				else
					rep_timeout = keyrepeatinterval - TIMEDIFF(now, repeat.last);
				if (rep_timeout < timeout)
					timeout = rep_timeout;
			}
			continue;
		}
		#endif // SYNC_PATCH

		timeout = maxlatency;

		#if BLINKING_CURSOR_PATCH
		if (blinktimeout && (cursorblinks || tattrset(ATTR_BLINK)))
		#else
		if (blinktimeout && tattrset(ATTR_BLINK))
		#endif // BLINKING_CURSOR_PATCH
		{
			long blinkDelay = blinktimeout - TIMEDIFF(now, lastblink);
			if (blinkDelay <= 0)
			{
				win.mode ^= MODE_BLINK;
				tsetdirtattr(ATTR_BLINK);
				lastblink = now;
				wlneeddraw();
			}
			else
			{
				timeout = blinkDelay;
			}
		}

		/* Set timeout for next repeat */
		if (repeat.len > 0 && keyrepeatinterval > 0)
		{
			long rep_timeout;
			if (!repeat.started)
				rep_timeout = keyrepeatdelay - TIMEDIFF(now, repeat.last);
			else
				rep_timeout = keyrepeatinterval - TIMEDIFF(now, repeat.last);
			if (rep_timeout < timeout)
				timeout = rep_timeout;
		}

		#if ALPHA_PATCH && ALPHA_FOCUS_HIGHLIGHT_PATCH && ALPHA_FOCUS_FADE_MS > 0
		/* Advance the focus-loss fade; time-based so it always ends at
		 * exactly term_alpha_unfocused. */
		if (focus_fading) {
			long elapsed = TIMEDIFF(now, focus_fade_start);
			if (elapsed >= ALPHA_FOCUS_FADE_MS) {
				focus_fading = 0;
				term_alpha_current = term_alpha_unfocused;
			} else {
				term_alpha_current = term_alpha
					+ ((int)term_alpha_unfocused - (int)term_alpha)
					* elapsed / ALPHA_FOCUS_FADE_MS;
				if (timeout > 16)
					timeout = 16;
			}
			wl.resized = true;
			tfulldirt();
			wlneeddraw();
		}
		#endif // ALPHA_FOCUS_FADE_MS

		#if KITTY_GRAPHICS_PATCH
		/* Schedule a redraw when an animation frame is due, and decrease
		 * the timeout accordingly. The animated rows are marked dirty by
		 * gr_mark_dirty_animations() in drawregion(). */
		if (graphics_next_redraw_delay != INT_MAX && IS_SET(MODE_VISIBLE)) {
			long grdelay = graphics_next_redraw_delay -
			               TIMEDIFF(now, grlastdraw);
			if (grdelay <= 0)
				wlneeddraw();
			else if (grdelay < timeout)
				timeout = grdelay;
		}
		#endif // KITTY_GRAPHICS_PATCH

		if (!wl.needdraw)
			continue;

		#if KITTY_GRAPHICS_PATCH
		grlastdraw = now;
		#endif // KITTY_GRAPHICS_PATCH
		draw();

//		wl_display_dispatch_pending(wl.dpy);
		wl_display_flush(wl.dpy);
		drawing = 0;
	}
}

void
usage(void)
{
	die("usage: %s [-av] [-A alpha] [-U alpha] [-c class] [-f font]"
			" [-n name] [-o file]\n"
			"          [-T title] [-t title] [-w windowid]"
			" [[-e] command [args ...]]\n"
			"       %s [-av] [-A alpha] [-U alpha] [-c class] [-f font]"
			" [-n name] [-o file]\n"
			"          [-T title] [-t title] [-w windowid] -l line"
			" [stty_args ...]\n", argv0, argv0);
}

int
main(int argc, char *argv[])
{
	// ignore broken pipe signal, happens a lot in the datasrcsend function....
	sigaction(SIGPIPE, &(struct sigaction){SIG_IGN}, NULL);
	#if BLINKING_CURSOR_PATCH
	xsetcursor(cursorstyle);
	#else
	xsetcursor(cursorshape);
	#endif // BLINKING_CURSOR_PATCH

	ARGBEGIN {
		case 'a':
			allowaltscreen = 0;
			break;
	#if ALPHA_PATCH
    case 'A':
      opt_alpha = EARGF(usage());
		break;
	#if ALPHA_FOCUS_HIGHLIGHT_PATCH
		case 'U':
			opt_alpha_unfocused = EARGF(usage());
			break;
	#endif // ALPHA_FOCUS_HIGHLIGHT_PATCH
	#endif // ALPHA_PATCH
		case 'c':
			opt_class = EARGF(usage());
			break;
		case 'e':
			if (argc > 0)
				--argc, ++argv;
			goto run;
		case 'f':
			opt_font = EARGF(usage());
			break;
		case 'o':
			opt_io = EARGF(usage());
			break;
		case 'l':
			opt_line = EARGF(usage());
			break;
		case 'n':
			opt_name = EARGF(usage());
			break;
		case 't':
		case 'T':
			opt_title = EARGF(usage());
			break;
		case 'w':
			opt_embed = EARGF(usage());
			break;
		case 'v':
			die("%s " VERSION "\n", argv0);
			break;
		default:
			usage();
	} ARGEND;

run:
	if (argc > 0) /* eat all remaining arguments */
		opt_cmd = argv;

	if (!opt_title)
		opt_title = (opt_line || !opt_cmd) ? "st-wl" : opt_cmd[0];

	setlocale(LC_CTYPE, "");
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	tnew(cols, rows);
	wlinit(cols, rows);
	selinit();
	run();

	return 0;
}
