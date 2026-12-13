/* Goya Desktop shell in the style of a 2013 TouchWiz tablet: system bar at the bottom (back / home / recent apps /
 * screenshot, mini-app tray, clock + status), home pages with widgets on a 6x6 grid and a hotseat, apps + widgets
 * screen, recent apps, notification + quick settings panel.
 * Artwork: when the user imported the pictures of their own TouchWiz APKs (tools/goya-import-touchwiz) they are
 * used through tw_*(); otherwise everything is drawn here. Goya itself ships no Samsung files. */
#include "goya.h"
#include "../lib/tw_aosp_scroll.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <dirent.h>
#include <strings.h>
#include <ctype.h>
#include <sys/statvfs.h>
#include <sys/stat.h>
#include <drm_fourcc.h>
#include <pango/pangocairo.h>
#include <linux/input-event-codes.h>
#include <wlr/interfaces/wlr_buffer.h>

#define ICON 60                        /* home + hotseat icons */
#define ICON_D 72                      /* apps screen icons (menu_icon_size 72dip) */
#define FONT "Roboto, Noto Sans, Noto Sans Arabic, DejaVu Sans"
#define CLOCKFONT "HelveticaNeueNum, Samsung Sans Num35, Roboto"
#define HS_SLOTS 6                     /* hotseat cells (hotseat_cellCount 6, the last one is Apps) */
#define HOLO 0.20, 0.71, 0.90          /* highlight blue */
#define TW_GREEN 0.55, 0.78, 0.25      /* active-toggle green */
#define TOP_H 56                       /* apps screen tab bar */
#define DRAG_H 80                      /* remove bar while dragging (home_editDragBarSize) */
#define MAX_ITEMS 160

/* ================================================================== cairo-backed buffers */
static void cbuf_destroy(struct wlr_buffer *b) { struct cbuf *c = wl_container_of(b, c, base); cairo_surface_destroy(c->cs); free(c); }
static bool cbuf_access(struct wlr_buffer *b, uint32_t flags, void **data, uint32_t *fmt, size_t *stride) {
	struct cbuf *c = wl_container_of(b, c, base);
	*data = cairo_image_surface_get_data(c->cs); *fmt = DRM_FORMAT_ARGB8888; *stride = cairo_image_surface_get_stride(c->cs);
	return true;
}
static void cbuf_end(struct wlr_buffer *b) {}
static const struct wlr_buffer_impl cbuf_impl = { .destroy = cbuf_destroy, .begin_data_ptr_access = cbuf_access, .end_data_ptr_access = cbuf_end };
struct wlr_buffer *cbuf_from_surface(cairo_surface_t *cs) {
	struct cbuf *c = calloc(1, sizeof *c);
	cairo_surface_flush(cs);
	c->cs = cairo_surface_reference(cs);
	wlr_buffer_init(&c->base, &cbuf_impl, cairo_image_surface_get_width(cs), cairo_image_surface_get_height(cs));
	return &c->base;
}
struct cbuf *cbuf_create(int w, int h) {
	struct cbuf *c = calloc(1, sizeof *c);
	c->cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w < 1 ? 1 : w, h < 1 ? 1 : h);
	wlr_buffer_init(&c->base, &cbuf_impl, w < 1 ? 1 : w, h < 1 ? 1 : h);
	return c;
}
cairo_t *cbuf_cairo(struct cbuf *b) { return cairo_create(b->cs); }
static struct wlr_scene_buffer *sbuf_set(struct wlr_scene_buffer *sb, struct wlr_scene_tree *parent, cairo_surface_t *cs) {
	struct wlr_buffer *b = cbuf_from_surface(cs);
	if (!sb) sb = wlr_scene_buffer_create(parent, b); else wlr_scene_buffer_set_buffer(sb, b);
	wlr_buffer_drop(b);
	return sb;
}
static cairo_surface_t *surf(int w, int h) { return cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w < 1 ? 1 : w, h < 1 ? 1 : h); }
/* draw into a new surface and put it into a scene buffer at (x, y) */
#define PAINT(sb, parent, W_, H_, X_, Y_, ...) do { cairo_surface_t *_cs = surf(W_, H_); cairo_t *cr = cairo_create(_cs); __VA_ARGS__; \
	cairo_destroy(cr); sb = sbuf_set(sb, parent, _cs); cairo_surface_destroy(_cs); wlr_scene_node_set_position(&(sb)->node, X_, Y_); } while (0)

/* ================================================================== drawing helpers */
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
	if (r > w / 2) r = w / 2;
	if (r > h / 2) r = h / 2;
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}
/* weight: 0 light, 1 regular, 2 bold. align: 0 left 1 centre 2 right. returns pixel width */
static int text(cairo_t *cr, const char *s, double size, int weight, double x, double y, double w, int align,
		double r, double g, double b, double a, bool shadow) {
	PangoLayout *L = pango_cairo_create_layout(cr);
	char font[160]; snprintf(font, sizeof font, "%s %s %.1fpx", FONT, weight == 0 ? "Light" : weight == 2 ? "Bold" : "", size);
	PangoFontDescription *fd = pango_font_description_from_string(font);
	pango_layout_set_font_description(L, fd); pango_font_description_free(fd);
	pango_layout_set_text(L, tw_tr(s), -1);   /* the chosen language (lib/tw_i18n.c) */
	if (w > 0) {
		pango_layout_set_width(L, w * PANGO_SCALE); pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
		pango_layout_set_alignment(L, align == 1 ? PANGO_ALIGN_CENTER : align == 2 ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
	}
	int tw, th; pango_layout_get_pixel_size(L, &tw, &th);
	double dx = x;
	if (w <= 0 && align == 1) dx = x - tw / 2.0;
	if (w <= 0 && align == 2) dx = x - tw;
	if (shadow) { cairo_set_source_rgba(cr, 0, 0, 0, 0.7 * a); cairo_move_to(cr, dx + 1, y + 1); pango_cairo_show_layout(cr, L); }
	cairo_set_source_rgba(cr, r, g, b, a); cairo_move_to(cr, dx, y); pango_cairo_show_layout(cr, L);
	g_object_unref(L);
	return tw;
}
static int text_w(const char *s, double size, int weight) {
	cairo_surface_t *cs = surf(1, 1); cairo_t *cr = cairo_create(cs);
	int w = text(cr, s, size, weight, 0, 0, 0, 0, 0, 0, 0, 0, false);
	cairo_destroy(cr); cairo_surface_destroy(cs);
	return w;
}
static void paint_surface(cairo_t *cr, cairo_surface_t *s, double x, double y, double size) {
	if (!s) return;
	double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s);
	double sc = size / fmax(iw, ih);
	cairo_save(cr); cairo_translate(cr, x + (size - iw * sc) / 2, y + (size - ih * sc) / 2); cairo_scale(cr, sc, sc);
	cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_restore(cr);
}
static void line(cairo_t *cr, double x0, double y0, double x1, double y1) { cairo_move_to(cr, x0, y0); cairo_line_to(cr, x1, y1); cairo_stroke(cr); }


/* the Windows 7 icon of a program that is not TabWizDE's own: its own icon name, the name without the reverse-DNS
 * part, a few known programs, then a picture for its kind (Categories) */
static cairo_surface_t *other_icon(struct app *a) {
	static const char *ALIAS[][2] = { { "firefox", "mozilla-firefox" }, { "firefox-esr", "mozilla-firefox" }, { "org.mozilla.firefox", "mozilla-firefox" },
		{ "org.gnome.Calculator", "accessories-calculator" }, { "galculator", "accessories-calculator" }, { "org.xfce.mousepad", "accessories-text-editor" },
		{ "org.gnome.TextEditor", "accessories-text-editor" }, { "org.gnome.Terminal", "gnome-terminal" }, { "foot", "utilities-terminal" },
		{ "mini.xterm", "utilities-terminal" }, { "xterm", "utilities-terminal" }, { "org.xfce.ristretto", "eog" }, { "org.gnome.eog", "eog" },
		{ "org.gnome.Loupe", "eog" }, { "org.gnome.Nautilus", "nautilus" }, { "org.xfce.thunar", "file-manager" }, { "thunar", "file-manager" },
		{ "org.gnome.Totem", "totem" }, { "org.xfce.taskmanager", "utilities-system-monitor" }, { "xfce4-taskmanager", "utilities-system-monitor" },
		{ "org.gnome.SystemMonitor", "utilities-system-monitor" }, { "libreoffice-startcenter", "ooo-writer" }, { "libreoffice-calc", "ooo-calc" },
		{ "libreoffice-impress", "ooo-impress" }, { "chromium", "web-browser" }, { "org.gimp.GIMP", "gimp" }, { "org.videolan.VLC", "vlc" } };
	static const char *CAT[][2] = { { "TerminalEmulator", "utilities-terminal" }, { "TextEditor", "accessories-text-editor" }, { "Calculator", "accessories-calculator" },
		{ "WebBrowser", "web-browser" }, { "FileManager", "system-file-manager" }, { "WordProcessor", "x-office-document" }, { "Spreadsheet", "x-office-spreadsheet" },
		{ "Presentation", "x-office-presentation" }, { "Monitor", "utilities-system-monitor" }, { "Settings", "preferences-system" }, { "PackageManager", "system-software-install" },
		{ "Game", "applications-games" }, { "Office", "applications-office" }, { "Graphics", "applications-graphics" }, { "AudioVideo", "applications-multimedia" },
		{ "Network", "applications-internet" }, { "Development", "applications-development" }, { "System", "applications-system" }, { "Utility", "applications-utilities" } };
	const char *icon = a->icon && *a->icon ? a->icon : a->id;
	cairo_surface_t *ic = icon_load_theme("Adwaita", icon, ICON_D);
	if (!ic) { const char *d = strrchr(icon, '.'); if (d && d[1] && icon[0] != '/') { char l[128]; snprintf(l, sizeof l, "%s", d + 1); for (char *c = l; *c; c++) *c = tolower((unsigned char)*c); ic = icon_load_theme("Adwaita", l, ICON_D); } }
	for (size_t i = 0; !ic && i < sizeof ALIAS / sizeof ALIAS[0]; i++) if (!strcmp(icon, ALIAS[i][0]) || !strcmp(a->id, ALIAS[i][0])) ic = icon_load_theme("Adwaita", ALIAS[i][1], ICON_D);
	int own = -1;   /* the broad kinds (Office, Game...) only for a program without a picture of its own */
	if (a->cats) for (size_t i = 0; !ic && i < sizeof CAT / sizeof CAT[0]; i++) {
		char k[64]; snprintf(k, sizeof k, "%s;", CAT[i][0]); if (!strstr(a->cats, k)) continue;
		if (i >= 10 && own < 0) { cairo_surface_t *t = icon_load(a->icon, 16); own = t != NULL; if (t) cairo_surface_destroy(t); }
		if (i < 10 || !own) ic = icon_load_theme("Adwaita", CAT[i][1], ICON_D);
	}
	return ic;
}

/* app icon without a tile (icons stand on their own in this style) */
static cairo_surface_t *app_icon(struct app *a) {
	if (a->tile) return a->tile;
	cairo_surface_t *ic = NULL;
	char ov[600];
	/* 0. an icon pack from the Themes app replaces every icon, TabWizDE's own too ("touchwiz" = back to these) */
	const char *pack = cfg_get("icon_pack", "");
	if (pack[0] && strcmp(pack, "touchwiz")) ic = icon_pack_app(pack, a->id, a->icon, ICON_D);
	if (ic) { a->tile = ic; return ic; }
	/* 1. icons taken from the user's own TouchWiz APKs (tools/goya-import-touchwiz) */
	snprintf(ov, sizeof ov, "app-icons/%s.png", a->id);
	const char *tp = tw_path(ov);
	if (tp) { char p[600]; snprintf(p, sizeof p, "%s", tp); ic = image_load(p, ICON_D, ICON_D, false); }
	/* 2. a program that is not TabWizDE's own: the Windows 7 icons (Settings > TouchWiz look > Other programs) */
	if (!ic && strncmp(a->id, "goya-", 5) && strncmp(a->id, "org.goya.", 9) && strcmp(cfg_get("other_icons", "windows7"), "own"))
		ic = other_icon(a);
	/* 3. otherwise it keeps its own icon (like an Android app); 4. the Android default icon */
	if (!ic) ic = icon_load(a->icon, ICON_D);
	if (!ic && (tp = tw_path("app-icons/_default.png"))) { char p[600]; snprintf(p, sizeof p, "%s", tp); ic = image_load(p, ICON_D, ICON_D, false); }
	if (!ic) ic = surf(ICON_D, ICON_D);   /* nothing imported yet: empty */
	a->tile = ic;
	return ic;
}

/* ================================================================== glyphs for the system bar and panels */
static void glyph(cairo_t *cr, const char *g, double cx, double cy, double s) {
	cairo_set_line_width(cr, s * 0.085); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(g, "back")) {
		cairo_move_to(cr, cx - s * 0.32, cy - s * 0.05); cairo_line_to(cr, cx + s * 0.18, cy - s * 0.05);
		cairo_arc(cr, cx + s * 0.18, cy + s * 0.12, s * 0.17, -M_PI / 2, M_PI / 2); cairo_line_to(cr, cx - s * 0.1, cy + s * 0.29); cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.17, cy - s * 0.2); cairo_line_to(cr, cx - s * 0.33, cy - s * 0.05); cairo_line_to(cr, cx - s * 0.17, cy + s * 0.1); cairo_stroke(cr);
	} else if (!strcmp(g, "home")) {
		cairo_move_to(cr, cx - s * 0.36, cy - s * 0.02); cairo_line_to(cr, cx, cy - s * 0.32); cairo_line_to(cr, cx + s * 0.36, cy - s * 0.02); cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.25, cy - s * 0.1); cairo_line_to(cr, cx - s * 0.25, cy + s * 0.28);
		cairo_line_to(cr, cx + s * 0.25, cy + s * 0.28); cairo_line_to(cr, cx + s * 0.25, cy - s * 0.1); cairo_stroke(cr);
	} else if (!strcmp(g, "recent")) {
		cairo_rectangle(cr, cx - s * 0.3, cy - s * 0.12, s * 0.5, s * 0.36); cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.2, cy - s * 0.22); cairo_line_to(cr, cx + s * 0.3, cy - s * 0.22); cairo_line_to(cr, cx + s * 0.3, cy + s * 0.12); cairo_stroke(cr);
	} else if (!strcmp(g, "shot")) {
		double a = s * 0.3, b = s * 0.12;
		for (int i = 0; i < 4; i++) {
			double sx = i % 2 ? 1 : -1, sy = i / 2 ? 1 : -1;
			cairo_move_to(cr, cx + sx * a, cy + sy * (a - b) * 0.75); cairo_line_to(cr, cx + sx * a, cy + sy * a * 0.75);
			cairo_line_to(cr, cx + sx * (a - b), cy + sy * a * 0.75); cairo_stroke(cr);
		}
	} else if (!strcmp(g, "caret")) {
		cairo_move_to(cr, cx - s * 0.25, cy + s * 0.1); cairo_line_to(cr, cx, cy - s * 0.12); cairo_line_to(cr, cx + s * 0.25, cy + s * 0.1); cairo_stroke(cr);
	} else if (!strcmp(g, "wifi")) {
		for (int i = 0; i < 3; i++) { cairo_arc(cr, cx, cy + s * 0.3, s * (0.18 + 0.2 * i), -M_PI * 0.75, -M_PI * 0.25); cairo_stroke(cr); }
		cairo_arc(cr, cx, cy + s * 0.28, s * 0.07, 0, 2 * M_PI); cairo_fill(cr);
	} else if (!strcmp(g, "bt")) {
		cairo_move_to(cr, cx - s * 0.2, cy - s * 0.17); cairo_line_to(cr, cx + s * 0.18, cy + s * 0.19); cairo_line_to(cr, cx, cy + s * 0.36);
		cairo_line_to(cr, cx, cy - s * 0.36); cairo_line_to(cr, cx + s * 0.18, cy - s * 0.19); cairo_line_to(cr, cx - s * 0.2, cy + s * 0.17); cairo_stroke(cr);
	} else if (!strcmp(g, "sound")) {
		cairo_move_to(cr, cx - s * 0.3, cy - s * 0.1); cairo_line_to(cr, cx - s * 0.15, cy - s * 0.1); cairo_line_to(cr, cx + s * 0.03, cy - s * 0.27);
		cairo_line_to(cr, cx + s * 0.03, cy + s * 0.27); cairo_line_to(cr, cx - s * 0.15, cy + s * 0.1); cairo_line_to(cr, cx - s * 0.3, cy + s * 0.1); cairo_close_path(cr); cairo_stroke(cr);
		cairo_arc(cr, cx + s * 0.05, cy, s * 0.2, -M_PI / 3.5, M_PI / 3.5); cairo_stroke(cr);
	} else if (!strcmp(g, "rotate")) {
		cairo_arc(cr, cx, cy, s * 0.28, -M_PI * 0.3, M_PI * 1.35); cairo_stroke(cr);
		cairo_move_to(cr, cx + s * 0.3, cy - s * 0.42); cairo_line_to(cr, cx + s * 0.24, cy - s * 0.15); cairo_line_to(cr, cx - s * 0.02, cy - s * 0.22); cairo_stroke(cr);
	} else if (!strcmp(g, "kbd")) {
		rrect(cr, cx - s * 0.36, cy - s * 0.22, s * 0.72, s * 0.44, s * 0.06); cairo_stroke(cr);
		for (int r = 0; r < 2; r++) for (int c = 0; c < 4; c++) { cairo_arc(cr, cx - s * 0.21 + c * s * 0.14, cy - s * 0.07 + r * s * 0.13, s * 0.03, 0, 2 * M_PI); cairo_fill(cr); }
		line(cr, cx - s * 0.14, cy + s * 0.13, cx + s * 0.14, cy + s * 0.13);
	} else if (!strcmp(g, "gear")) {
		for (int i = 0; i < 8; i++) { double an = i * M_PI / 4; line(cr, cx + cos(an) * s * 0.2, cy + sin(an) * s * 0.2, cx + cos(an) * s * 0.33, cy + sin(an) * s * 0.33); }
		cairo_arc(cr, cx, cy, s * 0.2, 0, 2 * M_PI); cairo_stroke(cr); cairo_arc(cr, cx, cy, s * 0.07, 0, 2 * M_PI); cairo_fill(cr);
	} else if (!strcmp(g, "sun")) {
		cairo_arc(cr, cx, cy, s * 0.15, 0, 2 * M_PI); cairo_stroke(cr);
		for (int i = 0; i < 8; i++) { double an = i * M_PI / 4; line(cr, cx + cos(an) * s * 0.25, cy + sin(an) * s * 0.25, cx + cos(an) * s * 0.34, cy + sin(an) * s * 0.34); }
	} else if (!strcmp(g, "close")) {
		line(cr, cx - s * 0.25, cy - s * 0.25, cx + s * 0.25, cy + s * 0.25); line(cr, cx + s * 0.25, cy - s * 0.25, cx - s * 0.25, cy + s * 0.25);
	} else if (!strcmp(g, "search")) {
		cairo_arc(cr, cx - s * 0.07, cy - s * 0.07, s * 0.22, 0, 2 * M_PI); cairo_stroke(cr);
		line(cr, cx + s * 0.09, cy + s * 0.09, cx + s * 0.3, cy + s * 0.3);
	} else if (!strcmp(g, "apps")) {
		for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { cairo_rectangle(cr, cx - s * 0.33 + c * s * 0.24, cy - s * 0.33 + r * s * 0.24, s * 0.18, s * 0.18); cairo_fill(cr); }
	} else if (!strcmp(g, "plus")) {
		line(cr, cx - s * 0.32, cy, cx + s * 0.32, cy); line(cr, cx, cy - s * 0.32, cx, cy + s * 0.32);
	} else if (!strcmp(g, "bag")) {
		rrect(cr, cx - s * 0.32, cy - s * 0.15, s * 0.64, s * 0.5, s * 0.06); cairo_fill(cr);
		cairo_arc(cr, cx, cy - s * 0.15, s * 0.16, M_PI, 2 * M_PI); cairo_stroke(cr);
	}
}

/* ================================================================== state */
enum itype { IT_APP, IT_CLOCK, IT_PHOTO, IT_SYSINFO, IT_MONITOR, IT_WEATHER, IT_CALENDAR, IT_WORLDCLOCK, IT_TASKS,
	IT_GAMEHUB, IT_MUSICHUB, IT_VIDEOS, IT_SSUGGEST, IT_N };
static const char *itype_name[IT_N] = { "app", "clock", "photo", "sysinfo", "monitor", "weather", "calendar", "worldclock", "tasks",
	"gamehub", "musichub", "videos", "ssuggest" };
static const char *itype_title[IT_N] = { "", "Digital clock", "Photo frame", "System info", "Resource monitor",
	"Weather & clock", "Calendar", "World clock", "Active applications", "Game Hub", "Music Hub", "Videos", "S Suggest" };
/* default spans: landscape w,h then portrait w,h (the grid is 6 x 6 in both) */
static const int itype_span[IT_N][4] = { { 1, 1, 1, 1 }, { 3, 1, 3, 1 }, { 3, 2, 3, 2 }, { 4, 1, 6, 1 }, { 3, 2, 3, 1 },
	{ 3, 2, 3, 2 }, { 2, 2, 3, 2 }, { 3, 2, 6, 1 }, { 2, 2, 3, 2 },
	{ 3, 2, 3, 2 }, { 3, 2, 3, 2 }, { 3, 2, 3, 2 }, { 3, 3, 3, 2 } };
static const enum itype widget_order[] = { IT_WEATHER, IT_CLOCK, IT_CALENDAR, IT_WORLDCLOCK, IT_GAMEHUB, IT_MUSICHUB, IT_VIDEOS,
	IT_TASKS, IT_PHOTO, IT_MONITOR, IT_SYSINFO };
#define N_WIDGETS 11
struct hitem { int page, col, row, w, h; enum itype type; char val[128]; struct wlr_scene_buffer *sb; };

enum ov { OV_NONE, OV_RECENTS, OV_PANEL, OV_TRAY, OV_MENU, OV_POWER, OV_VOL };
enum tk { T_NONE, T_BAR, T_HOME, T_DRAWER, T_RECENTS, T_PANEL, T_TRAY, T_MENU, T_EAT, T_DRAG, T_HOTSEAT, T_RESIZE, T_FLOAT, T_POWER, T_VOL, T_GUP, T_GBACK, T_GSW };
static struct {
	int id; enum tk kind; double sx, sy, x, y, t0; struct aosp_vt vt;
	bool moved, paging, long_fired; int hit; int bar_btn; int rec; double rec_dx;
	struct view *fv; struct wlr_box fb0; int fpart;   /* pop-up window being moved / resized / pressed */
	struct wl_event_source *long_timer;
	bool gcard, grec; double gstill_t, gpx, gpy; enum mode gmode;   /* navigation gestures: the app card follows the finger */
} g = { .kind = T_NONE };

struct box { double x, y, w, h, a; };
static int nsw_i = -1; static double nsw_dx;     /* notification swiped left / right (dismiss one) */
static void overlay_close(void);
static struct view *bar_float_v[8]; static int bar_float_x[8], n_bar_float;   /* minimised pop-ups in the bar */
static void bar_floats_collect(void);

static struct {
	/* home */
	int pages, page, cols, rows, cell_w, cell_h, grid_y, ind_y;
	/* hotseat: right edge in landscape, bottom in portrait */
	char hs[HS_SLOTS][128]; struct wlr_scene_buffer *hotseat, *indicator; struct wlr_box hs_box; bool hs_vertical;
	double home_a, home_z;           /* home fade/zoom when the apps screen opens (exit_home_view) */
	/* widget resize frame */
	int rs_item, rs_edge; struct wlr_scene_buffer *rs_buf; struct wlr_box rs_box; bool rs_ok;
	struct hitem items[MAX_ITEMS]; int nitems;
	struct wlr_scene_tree *home;
	struct wlr_scene_tree *ptree[9], *ptree_b[9];   /* ptree_b: the page's items behind the depth wallpaper's subject */
	struct wlr_scene_buffer *front;                  /* the depth wallpaper's subject (front.png) over the back picture */
	struct wlr_scene_buffer *topbar, *press, *removebar;
	double home_off;
	int photo_idx; char photo_path[512]; cairo_surface_t *photo_img; char photo_key[600];
	/* drag and drop on the home screen */
	int drag; struct wlr_scene_buffer *dragbuf, *drop_buf; struct wlr_scene_rect *drop_rect;
	double drag_ox, drag_oy, edge_since; int drop_col, drop_row, drop_hs, drag_from_hs; bool drop_ok, over_remove, over_uninst, drag_new;
	double lid; int bulge_frame; struct wl_event_source *bulge_timer;
	/* TouchWiz edit mode (touch and hold an item): the page shrinks, the edit bar (Create folder, Add page, App info,
	 * Remove) on top, the page dots under it; ek 0..1 */
	double pz;   /* TouchWiz page swipe: the pages zoom out to 80 % while they move (the user's photo), 0..1 */
	double ek; bool ed_tw; int ed_hot; double dfx, dfy; int dw, dh;
	struct wlr_scene_buffer *editbar; struct wlr_scene_rect *edpanel;
	/* resource monitor samples */
	double cpu_hist[90]; int nhist; unsigned long long cpu_prev[2]; int cpu_pct, ncpu, cpu_core[4];
	struct wl_event_source *mon_timer;
	/* drawer */
	struct wlr_scene_tree *drawer; struct wlr_scene_rect *drawer_dim; bool gps;
	struct wlr_scene_buffer *drawer_top, *drawer_pages[16], *drawer_dots;
	int dpages, dpage, dcols, drows, dcell_w, dcell_h, dgrid_y, dtab; bool my_apps; double drawer_off;
	double drawer_p;                   /* 0 closed .. 1 open: enter_tabcontent alpha/scale/translationY */
	int wcols, wrows;
	struct app *dlist[MAX_APPS]; int ndlist;
	/* system bar */
	struct wlr_scene_buffer *bar, *ticker, *toast;
	struct wl_event_source *toast_timer, *ticker_timer;
	/* overlays */
	enum ov ov;
	struct wlr_scene_rect *dim;
	struct wlr_scene_tree *rec_tree;
	struct rc { struct view *v; struct wlr_scene_tree *t; struct wlr_scene_buffer *img, *label, *frame; double dx, a, ox; } rc[24]; int nrc;
	double rec_scroll, rec_p;
	struct wlr_scene_buffer *panel, *bri, *tray, *menu, *rec_shade, *rec_btns, *power, *vol;
	struct wlr_box power_box, vol_box; int power_n; bool airplane, silent; double vol_v; bool vol_mute; struct wl_event_source *vol_timer;
	double panel_p;
	int panel_x, panel_w, panel_h, toggles_y, bri_y, settings_y, notif_y, card_y; bool panel_ux;
	bool wifi, bt, mute, kb; double brightness;
	int menu_kind; /* 0 add-menu, 1 remove item */ int menu_item; int menu_x, menu_y, menu_w, menu_h, menu_n;
	struct app *tray_apps[8]; int ntray;
	/* app open/close card */
	struct wlr_scene_tree *card_tree; struct wlr_scene_buffer *card, *card_icon; struct wlr_scene_rect *card_rect;
	struct box cb; double cb_t; struct view *ou_wait; bool card_on; struct view *card_view; struct app *card_app;
	/* 0.14: the P3110's own app transition (filmed): the home items grow a little and fade while the app fades in */
	struct wlr_scene_tree *hz_tree; struct wlr_scene_buffer *hz; double hz_s, hz_a; bool hz_on; struct wlr_scene_tree *hz_src; tween_done_fn hz_done, hz_after, hz_open_done;
	bool splash; struct app *pending; pid_t pending_pid; double pending_t; bool pending_float;
	double last_bri_t;
} U;

/* ================================================================== config: home layout */
static bool wide(void) { return G.W >= G.H; }
static void home_path_o(char *p, int n, bool land) {
	snprintf(p, n, "%s/.config/goya/home-%s.conf", getenv("HOME") ? getenv("HOME") : "/tmp", land ? "land" : "port");
}
static void home_save(void) {
	char p[512]; home_path_o(p, sizeof p, wide());
	char tmp[520]; snprintf(tmp, sizeof tmp, "%s.tmp", p);
	FILE *f = fopen(tmp, "w"); if (!f) return;
	for (int i = 0; i < U.nitems; i++) {
		struct hitem *it = &U.items[i];
		fprintf(f, "%d %d %d %d %d %s %s\n", it->page, it->col, it->row, it->w, it->h, itype_name[it->type], it->val[0] ? it->val : "-");
	}
	fclose(f); rename(tmp, p);
}
static void hs_save(void) {
	char p[512]; snprintf(p, sizeof p, "%s/.config/goya/hotseat.conf", getenv("HOME") ? getenv("HOME") : "/tmp");
	FILE *f = fopen(p, "w"); if (!f) return;
	for (int i = 0; i < HS_SLOTS - 1; i++) fprintf(f, "%s\n", U.hs[i][0] ? U.hs[i] : "-");
	fclose(f);
}
static void hs_load(void) {
	memset(U.hs, 0, sizeof U.hs);
	char p[512]; snprintf(p, sizeof p, "%s/.config/goya/hotseat.conf", getenv("HOME") ? getenv("HOME") : "/tmp");
	FILE *f = fopen(p, "r");
	if (f) {
		char l[200]; int i = 0;
		while (i < HS_SLOTS - 1 && fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; snprintf(U.hs[i++], 128, "%s", strcmp(l, "-") ? l : ""); }
		fclose(f); return;
	}
	char buf[512]; snprintf(buf, sizeof buf, "%s", cfg_get("hotseat", "org.goya.browser;goya-store;goya-settings;xfce4-terminal"));
	int i = 0;
	for (char *t = strtok(buf, ";"); t && i < HS_SLOTS - 1; t = strtok(NULL, ";")) if (app_find(t)) snprintf(U.hs[i++], 128, "%s", t);
	hs_save();
}
static bool cell_free(int page, int c, int r, int w, int h, int skip) {
	if (c < 0 || r < 0 || c + w > U.cols || r + h > U.rows) return false;
	for (int i = 0; i < U.nitems; i++) {
		struct hitem *it = &U.items[i];
		if (i == skip || it->page != page) continue;
		if (c < it->col + it->w && it->col < c + w && r < it->row + it->h && it->row < r + h) return false;
	}
	return true;
}
static bool home_add_ex(int page, enum itype t, const char *val, int w, int h, bool save) {
	if (U.nitems >= MAX_ITEMS) return false;
	if (w > U.cols) w = U.cols;
	if (h > U.rows) h = U.rows;
	for (int pp = 0; pp < U.pages; pp++) {
		int p = (page + pp) % U.pages;
		for (int r = 0; r < U.rows; r++) for (int c = 0; c < U.cols; c++)
			if (cell_free(p, c, r, w, h, -1)) {
				U.items[U.nitems++] = (struct hitem){ p, c, r, w, h, t, "", NULL };
				snprintf(U.items[U.nitems - 1].val, sizeof U.items[0].val, "%s", val ? val : "");
				if (save) home_save();
				return true;
			}
	}
	return false;
}
static bool home_add(int page, enum itype t, const char *val, int w, int h) { return home_add_ex(page, t, val, w, h, true); }
static void span_of(enum itype t, int *w, int *h) { int o = wide() ? 0 : 2; *w = itype_span[t][o]; *h = itype_span[t][o + 1]; }
static void home_defaults(void) {
	U.nitems = 0;
	int mid = U.pages / 2, w, h;
	enum itype left[] = { IT_TASKS, IT_MONITOR, IT_CALENDAR };
	/* the P3110 home page of the photos (home-edit-mode, home-widgets): weather and Videos on top, Game Hub and Music
	 * Hub under them, a row of apps at the bottom; S Suggest on the next page */
	if (wide()) {
		U.items[U.nitems++] = (struct hitem){ mid, 0, 0, 3, 2, IT_WEATHER, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 3, 0, 3, 2, IT_VIDEOS, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 0, 2, 3, 2, IT_GAMEHUB, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 3, 2, 3, 2, IT_MUSICHUB, "", NULL };
	} else {
		U.items[U.nitems++] = (struct hitem){ mid, 0, 0, 3, 2, IT_WEATHER, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 3, 0, 3, 2, IT_VIDEOS, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 0, 2, 3, 2, IT_GAMEHUB, "", NULL };
		U.items[U.nitems++] = (struct hitem){ mid, 3, 2, 3, 2, IT_MUSICHUB, "", NULL };
	}
	for (int i = 0; i < 3 && mid > 0; i++) { span_of(left[i], &w, &h); home_add_ex(mid - 1, left[i], "", w, h, false); }
	if (mid + 2 < U.pages) { span_of(IT_WORLDCLOCK, &w, &h); home_add_ex(mid + 2, IT_WORLDCLOCK, "", w, h, false); }
	char buf[512]; snprintf(buf, sizeof buf, "%s", cfg_get("home_apps",
		"goya-youtube;org.goya.browser;goya-store;goya-musichub"));
	int c = 0;
	for (char *t = strtok(buf, ";"); t && c < U.cols; t = strtok(NULL, ";"))
		if (app_find(t) && cell_free(mid, c, U.rows - 1, 1, 1, -1)) {
			U.items[U.nitems++] = (struct hitem){ mid, c++, U.rows - 1, 1, 1, IT_APP, "", NULL };
			snprintf(U.items[U.nitems - 1].val, 128, "%s", t);
		}
	home_save();
}
static int home_read(const char *p, struct hitem *out, int max) {
	FILE *f = fopen(p, "r"); if (!f) return -1;
	int n = 0; char line_[300];
	while (fgets(line_, sizeof line_, f) && n < max) {
		struct hitem it = { 0 }; char tn[16], val[128];
		if (sscanf(line_, "%d %d %d %d %d %15s %127s", &it.page, &it.col, &it.row, &it.w, &it.h, tn, val) != 7) continue;
		if (!strcmp(tn, "feed") || !strcmp(tn, "buddies")) continue;   /* the Social Hub widgets are gone */
		it.type = IT_APP;
		for (int t = 1; t < IT_N; t++) if (!strcmp(tn, itype_name[t])) it.type = t;
		snprintf(it.val, sizeof it.val, "%s", strcmp(val, "-") ? val : "");
		out[n++] = it;
	}
	fclose(f); return n;
}
static void home_load(void) {
	char p[512]; home_path_o(p, sizeof p, wide());
	static struct hitem tmp[MAX_ITEMS];
	/* 0.8: the home pages of the P3110 photos replace the older default pages once */
	if (strcmp(cfg_get("home_layout", ""), "p3110b")) {
		char q[512]; home_path_o(q, sizeof q, !wide()); unlink(p); unlink(q);
		cfg_set("home_layout", "p3110b"); cfg_save(); home_defaults(); return;
	}
	int n = home_read(p, tmp, MAX_ITEMS);
	if (n >= 0) {
		U.nitems = 0;
		for (int i = 0; i < n; i++) { struct hitem *it = &tmp[i]; if (it->page < U.pages && it->col + it->w <= U.cols && it->row + it->h <= U.rows) U.items[U.nitems++] = *it; }
		return;
	}
	/* first time in this orientation: reflow the other orientation's pages, item by item in reading order */
	home_path_o(p, sizeof p, !wide());
	n = home_read(p, tmp, MAX_ITEMS);
	if (n <= 0) { home_defaults(); return; }
	for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
		struct hitem *a = &tmp[i], *b = &tmp[j];
		if (b->page < a->page || (b->page == a->page && (b->row < a->row || (b->row == a->row && b->col < a->col)))) { struct hitem t = *a; *a = *b; *b = t; }
	}
	U.nitems = 0;
	for (int i = 0; i < n; i++) {
		int w = tmp[i].w, h = tmp[i].h;
		if (tmp[i].type != IT_APP) span_of(tmp[i].type, &w, &h);
		home_add_ex(tmp[i].page < U.pages ? tmp[i].page : U.pages - 1, tmp[i].type, tmp[i].val, w, h, false);
	}
	home_save();
}

/* ================================================================== wallpaper */
static struct wlr_scene_buffer *bg;
static void draw_default_wallpaper(cairo_t *cr, int w, int h) { cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr); }   /* nothing imported yet */
/* the depth wallpaper on the home screen (Settings > Wallpaper or the long press: home_depth = a folder with back.jpg
 * and front.png, as on the lock screen); home_depth_items: "widgets" (the widgets stand behind the subject, the icons
 * in front), "all", or "none" */
static bool home_depth(char *back, size_t bn, char *front, size_t fn) {
	const char *d = cfg_get("home_depth", ""); if (!d[0]) return false;
	snprintf(back, bn, "%s/back.jpg", d); if (access(back, R_OK)) snprintf(back, bn, "%s/back.png", d);
	snprintf(front, fn, "%s/front.png", d);
	return access(back, R_OK) == 0 && access(front, R_OK) == 0;
}
static bool item_behind(enum itype t) {
	char b[700], f[700]; if (!U.front || !home_depth(b, sizeof b, f, sizeof f)) return false;
	const char *m = cfg_get("home_depth_items", "widgets");
	return !strcmp(m, "all") || (!strcmp(m, "widgets") && t != IT_APP);
}
static void depth_order(void) {   /* behind trees, then the subject, then everything else of the home screen */
	if (!U.front) return;
	wlr_scene_node_lower_to_bottom(&U.front->node);
	for (int p = 8; p >= 0; p--) if (U.ptree_b[p]) wlr_scene_node_lower_to_bottom(&U.ptree_b[p]->node);
}
static void draw_pages(void);
void ui_wallpaper_reload(void) {
	if (!G.W) return;
	char back[700], front[700];
	if (home_depth(back, sizeof back, front, sizeof front)) {
		cairo_surface_t *b = image_load(back, G.W, G.H, true), *f = image_load(front, G.W, G.H, true);
		if (b && f) {
			/* the background is the whole picture (the apps screen and the open apps show it); the subject is drawn
			 * once more over the items that stand behind it */
			cairo_t *c = cairo_create(b); cairo_set_source_surface(c, f, 0, 0); cairo_paint(c); cairo_destroy(c);
			bg = sbuf_set(bg, G.t_bg, b);
			bool had = U.front != NULL;
			U.front = sbuf_set(U.front, U.home, f); wlr_scene_node_set_position(&U.front->node, 0, 0);
			cairo_surface_destroy(b); cairo_surface_destroy(f);
			if (!had && U.pages) draw_pages();   /* items move to their layers */
			depth_order();
			return;
		}
		if (b) cairo_surface_destroy(b);
		if (f) cairo_surface_destroy(f);
	}
	if (U.front) { wlr_scene_node_destroy(&U.front->node); U.front = NULL; if (U.pages) draw_pages(); }
	char path[600]; snprintf(path, sizeof path, "%s", cfg_get("wallpaper", ""));   /* default: the firmware wallpaper */
	if (access(path, R_OK) != 0 && tw_path("wallpaper.png")) snprintf(path, sizeof path, "%s", tw_path("wallpaper.png"));
	cairo_surface_t *img = access(path, R_OK) == 0 ? image_load(path, G.W, G.H, true) : NULL;
	if (!img) { img = surf(G.W, G.H); cairo_t *cr = cairo_create(img); draw_default_wallpaper(cr, G.W, G.H); cairo_destroy(cr); }
	bg = sbuf_set(bg, G.t_bg, img);
	cairo_surface_destroy(img);
}

/* ================================================================== system info */
static int read_int(const char *path, int def) { FILE *f = fopen(path, "r"); if (!f) return def; int v = def; if (fscanf(f, "%d", &v) != 1) v = def; fclose(f); return v; }
static bool read_str(const char *path, char *out, int n) { FILE *f = fopen(path, "r"); if (!f) return false; bool ok = fgets(out, n, f) != NULL; fclose(f); if (ok) out[strcspn(out, "\n")] = 0; return ok; }
static int wifi_quality(void) {
	FILE *f = fopen("/proc/net/wireless", "r"); if (!f) return -1;
	char l[256]; int q = -1, n = 0;
	while (fgets(l, sizeof l, f)) { if (n++ < 2) continue; char ifc[32]; int st; float ql; if (sscanf(l, " %31[^:]: %x %f", ifc, &st, &ql) == 3) { q = ql; break; } }
	fclose(f); return q;
}
static long meminfo_kb(const char *key) {
	FILE *f = fopen("/proc/meminfo", "r"); if (!f) return 0;
	char l[128]; long v = 0; size_t k = strlen(key);
	while (fgets(l, sizeof l, f)) if (!strncmp(l, key, k) && l[k] == ':') { v = atol(l + k + 1); break; }
	fclose(f); return v;
}
static char wifi_name[64];
static void wifi_name_done(const char *out, void *d) {
	wifi_name[0] = 0;
	const char *p = out;
	while (*p) { if (!strncmp(p, "yes:", 4)) { sscanf(p + 4, "%63[^\n]", wifi_name); break; } p = strchr(p, '\n'); if (!p) break; p++; }
}

/* ================================================================== layout */
static void layout(void) {
	bool w = wide();
	U.pages = atoi(cfg_get("home_pages", "5")); if (U.pages < 1) U.pages = 1; if (U.pages > 9) U.pages = 9;
	/* TouchWiz UX (SecLauncher2, sw600dp): 6 x 5 cells, a top bar (Google search, page dots, Apps), no hotseat */
	U.cols = 6; U.rows = 5;
	U.hs_vertical = w;
	U.hs_box = (struct wlr_box){ 0 };
	int area_h = G.H - BAR_H;
	U.grid_y = TOP_H;
	U.cell_w = (G.W - 8) / U.cols;
	U.cell_h = (area_h - U.grid_y - 6) / U.rows;
	U.ind_y = 0;
	U.dcols = w ? 6 : 4; U.drows = w ? 4 : 6;      /* menuAppsGrid_cellCount */
	U.wcols = w ? 3 : 2; U.wrows = w ? 2 : 3;      /* menuWidgets_cellCount */
	U.dgrid_y = TOP_H + 10;
	U.dcell_w = (G.W - 40) / U.dcols;
	U.dcell_h = (G.H - BAR_H - U.dgrid_y - 34) / U.drows;
	U.panel_w = G.W < 470 ? G.W : 430;
	U.panel_x = G.W - U.panel_w;
	U.panel_h = G.H - BAR_H;
}
static struct wlr_box item_box(struct hitem *it, double off) {
	int x = it->page * G.W + (int)off + 4 + it->col * U.cell_w, y = U.grid_y + it->row * U.cell_h;
	return (struct wlr_box){ x, y, it->w * U.cell_w, it->h * U.cell_h };
}
static struct wlr_box app_icon_rect(struct wlr_box cell) {
	return (struct wlr_box){ cell.x + (cell.width - ICON) / 2, cell.y + (cell.height - ICON - 20) / 2, ICON, ICON };
}
static struct wlr_box hs_slot_box(int i) {
	if (U.hs_vertical) { int ch = U.hs_box.height / HS_SLOTS; return (struct wlr_box){ U.hs_box.x, U.hs_box.y + i * ch, U.hs_box.width, ch }; }
	int cw = U.hs_box.width / HS_SLOTS; return (struct wlr_box){ U.hs_box.x + i * cw, U.hs_box.y, cw, U.hs_box.height };
}

/* ================================================================== widgets */
/* translucent dark card used by the information widgets */
static void glass(cairo_t *cr, double x, double y, double w, double h) {
	rrect(cr, x, y, w, h, 5);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.16); cairo_set_line_width(cr, 1.2); cairo_stroke(cr);
}
static void glass_blue(cairo_t *cr, double x, double y, double w, double h) { glass(cr, x, y, w, h); }
static int text_f(cairo_t *cr, const char *font, const char *s, double size, double x, double y, int align, double r, double g, double b, double a, bool shadow) {
	PangoLayout *L = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", font, size);
	PangoFontDescription *fd = pango_font_description_from_string(f);
	pango_layout_set_font_description(L, fd); pango_font_description_free(fd);
	pango_layout_set_text(L, tw_tr(s), -1);
	int tw, th; pango_layout_get_pixel_size(L, &tw, &th);
	double dx = align == 1 ? x - tw / 2.0 : align == 2 ? x - tw : x;
	if (shadow) { cairo_set_source_rgba(cr, 0, 0, 0, 0.55 * a); cairo_move_to(cr, dx + 1, y + 1.5); pango_cairo_show_layout(cr, L); }
	cairo_set_source_rgba(cr, r, g, b, a); cairo_move_to(cr, dx, y); pango_cairo_show_layout(cr, L);
	g_object_unref(L);
	return tw;
}
static double text_wd(const char *font, const char *s, double size) {
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1); cairo_t *cr = cairo_create(cs);
	PangoLayout *L = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", font, size);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(L, fd); pango_font_description_free(fd);
	pango_layout_set_text(L, tw_tr(s), -1); int tw, th; pango_layout_get_pixel_size(L, &tw, &th);
	g_object_unref(L); cairo_destroy(cr); cairo_surface_destroy(cs);
	return tw;
}
/* alpha4: a text size no bigger than size that keeps the text inside maxw (widgets never draw out of their box) */
static double fit_size(const char *font, const char *s, double size, double maxw) {
	if (maxw <= 4) return size;
	double w = text_wd(font, s, size);
	return w > maxw ? fmax(6, size * maxw / w) : size;
}
static bool clock24(void) { return cfg_get("clock24", "1")[0] == '1'; }
/* big digital clock, the way the TouchWiz clock widgets draw it: thin numerals, AM/PM beside, date under */
static void draw_time(cairo_t *cr, double x, double y, double fs, int align, bool shadow) {
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char tb[16]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
	char *p = tb; while (*p == ' ') p++;
	PangoLayout *L = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, CLOCKFONT " Light %.1fpx", fs);
	PangoFontDescription *fd = pango_font_description_from_string(f);
	pango_layout_set_font_description(L, fd); pango_font_description_free(fd);
	pango_layout_set_text(L, tw_tr(p), -1);
	int tw, th; pango_layout_get_pixel_size(L, &tw, &th);
	double ampm = clock24() ? 0 : fs * 0.42;
	double dx = align == 1 ? x - (tw + ampm) / 2 : align == 2 ? x - tw - ampm : x;
	g_object_unref(L);
	text_f(cr, CLOCKFONT " Light", p, fs, dx, y, 0, 1, 1, 1, 1, shadow);
	if (!clock24()) text_f(cr, FONT, tm.tm_hour < 12 ? "AM" : "PM", fs * 0.24, dx + tw + 4, y + fs * 0.72, 0, 1, 1, 1, 1, shadow);
}
/* SecTabletDigitalClock: the clock digits are pictures (singleclock_time_0..9 and the dot) */
static bool widget_clock_ux(cairo_t *cr, double x, double y, double w, double h) {
	cairo_surface_t *d0 = tw_img("ics-sectabletdigitalclock/singleclock_time_0");
	if (!d0) return false;
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char tb[8]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
	char *p = tb; while (*p == ' ') p++;
	cairo_surface_t *g[8]; int n = 0; double tw = 0, dh = cairo_image_surface_get_height(d0);
	for (; *p && n < 8; p++) {
		char nm[80];
		if (*p == ':') snprintf(nm, sizeof nm, "ics-sectabletdigitalclock/singleclock_time_dot");
		else snprintf(nm, sizeof nm, "ics-sectabletdigitalclock/singleclock_time_%c", *p);
		g[n] = tw_img(nm); if (!g[n]) return false;
		tw += cairo_image_surface_get_width(g[n]); n++;
	}
	double ampm = clock24() ? 0 : 50;
	double k = fmin((h * 0.66) / dh, (w - 30 - ampm) / tw);
	if (k * dh > h * 0.66) k = h * 0.66 / dh;
	double gx = x + (w - tw * k - ampm * k) / 2, gy = y + h * 0.06;
	for (int i = 0; i < n; i++) {
		double gw = cairo_image_surface_get_width(g[i]);
		cairo_save(cr); cairo_translate(cr, gx, gy); cairo_scale(cr, k, k);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45); cairo_mask_surface(cr, g[i], 1.5, 2);
		cairo_set_source_surface(cr, g[i], 0, 0); cairo_paint(cr); cairo_restore(cr);
		gx += gw * k;
	}
	if (!clock24()) text_f(cr, FONT, tm.tm_hour < 12 ? "AM" : "PM", 30 * k, gx + 4, gy + dh * k * 0.5, 0, 1, 1, 1, 1, true);
	char date[48]; strftime(date, sizeof date, "%a.%e %b", &tm);
	double dx0 = x + (w - tw * k - ampm * k) / 2 + 4, dsz = fit_size(FONT " Bold", date, fmin(h * 0.16, 20), x + w - 6 - dx0);
	text_f(cr, FONT " Bold", date, dsz, dx0, gy + dh * k + 2, 0, 1, 1, 1, 1, true);
	return true;
}
static void widget_clock(cairo_t *cr, double x, double y, double w, double h) {
	if (widget_clock_ux(cr, x, y, w, h)) return;
	double fs = fmin(h * 0.62, w * (clock24() ? 0.3 : 0.24));
	{ double tw_ = text_wd(CLOCKFONT " Light", "00:00", fs) + (clock24() ? 0 : fs * 0.42);   /* the widest time */
	  if (tw_ > w - 12) fs *= (w - 12) / tw_; }
	draw_time(cr, x + w / 2, y + h * 0.04, fs, 1, true);
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char date[64]; strftime(date, sizeof date, "%A, %e %B", &tm);
	char *dd = strstr(date, "  "); if (dd) memmove(dd, dd + 1, strlen(dd));
	text_f(cr, FONT, date, fit_size(FONT, date, fmin(h * 0.12, 19), w - 12), x + w / 2, y + h * 0.04 + fs * 1.08, 1, 1, 1, 1, 1, true);
}
static bool is_img(const char *n) {
	const char *e = strrchr(n, '.'); if (!e) return false;
	return !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".png");
}
static void photo_pick(void) {
	char dir[512]; snprintf(dir, sizeof dir, "%s/Pictures", getenv("HOME") ? getenv("HOME") : "/tmp");
	const char *pd = cfg_get("photo_dir", ""); if (pd[0]) snprintf(dir, sizeof dir, "%s", pd);   /* chosen in the picker */
	DIR *d = opendir(dir); U.photo_path[0] = 0;
	if (!d) return;
	struct dirent *e; int n = 0;
	char names[64][256];
	while ((e = readdir(d)) && n < 64) if (e->d_name[0] != '.' && is_img(e->d_name)) snprintf(names[n++], 256, "%s", e->d_name);
	closedir(d);
	if (n) snprintf(U.photo_path, sizeof U.photo_path, "%s/%s", dir, names[U.photo_idx % n]);
}
/* Gallery's photo frame widget (SecGallery2: border_photo_frame_widget_holo around the picture); empty: Gallery's icon */
static void widget_photo(cairo_t *cr, double x, double y, double w, double h) {
	double ix = x + 14, iy = y + 14, iw = w - 28, ih = h - 28;
	char key[600]; snprintf(key, sizeof key, "%s@%dx%d", U.photo_path, (int)iw, (int)ih);
	if (strcmp(key, U.photo_key)) {
		if (U.photo_img) cairo_surface_destroy(U.photo_img);
		U.photo_img = U.photo_path[0] ? image_load(U.photo_path, iw, ih, true) : NULL;
		snprintf(U.photo_key, sizeof U.photo_key, "%s", key);
	}
	cairo_surface_t *img = U.photo_img;
	/* Galaxy Tab 2 Gallery picture frame: appwidget_photo_border round a picture, pictureframe_blank_bg + add button empty */
	if (img) { if (!tw_9pad(cr, "ics-secgallery2/appwidget_photo_border", ix, iy, iw, ih)) { cairo_rectangle(cr, ix - 4, iy - 4, iw + 8, ih + 8); cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_fill(cr); } }
	else if (!tw_9(cr, "ics-secgallery2/pictureframe_blank_bg", ix, iy, iw, ih)) { cairo_rectangle(cr, ix, iy, iw, ih); cairo_set_source_rgb(cr, 0.12, 0.12, 0.12); cairo_fill(cr); }
	if (img) {
		cairo_save(cr); cairo_rectangle(cr, ix, iy, iw, ih); cairo_clip(cr); cairo_set_source_surface(cr, img, ix, iy); cairo_paint(cr); cairo_restore(cr);
		tw_fit(cr, "ics-launcher2/homescreen_quick_view_add", ix + iw - 42, iy + ih - 42, 38, 38);
	} else {
		cairo_surface_t *ab = tw_img("ics-secgallery2/pictureframe_blank_btn_add_normal");
		if (ab) { int aw = cairo_image_surface_get_width(ab), ah = cairo_image_surface_get_height(ab); cairo_set_source_surface(cr, ab, ix + (iw - aw) / 2.0, iy + (ih - ah) / 2.0 - 12); cairo_paint(cr);
			text(cr, "Tap to add images", 15, 1, ix, iy + (ih + ah) / 2.0 - 4, iw, 1, 1, 1, 1, 0.9, false); }
		else text(cr, "Tap to add images", 16, 1, ix, iy + ih / 2 - 10, iw, 1, 1, 1, 1, 0.9, false);
	}
}
static void widget_sysinfo(cairo_t *cr, double x, double y, double w, double h) {
	glass(cr, x + 6, y + 6, w - 12, h - 12);
	int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
	char st[32] = ""; read_str("/sys/class/power_supply/battery/status", st, sizeof st);
	long tot = meminfo_kb("MemTotal") / 1024, av = meminfo_kb("MemAvailable") / 1024;
	struct statvfs sv; double free_gb = 0; if (statvfs("/", &sv) == 0) free_gb = sv.f_bavail * (double)sv.f_frsize / 1e9;
	char cols[4][80];
	snprintf(cols[0], 80, "Battery\n%s", cap >= 0 ? "" : "--");
	if (cap >= 0) snprintf(cols[0], 80, "Battery\n%d%%%s", cap, !strcmp(st, "Charging") ? " ⚡" : "");
	snprintf(cols[1], 80, "Memory\n%ld / %ld MB", tot - av, tot);
	snprintf(cols[2], 80, "Storage\n%.1f GB free", free_gb);
	snprintf(cols[3], 80, "Wi-Fi\n%s", wifi_name[0] ? wifi_name : "Not connected");
	int n = w > 500 ? 4 : 3;
	double cw = (w - 24) / n;
	for (int i = 0; i < n; i++) {
		text(cr, cols[i], fmin(h * 0.2, 17), 1, x + 18 + i * cw, y + h * 0.2, cw - 10, 0, 1, 1, 1, 1, true);
		if (i) { cairo_set_source_rgba(cr, 1, 1, 1, 0.25); cairo_set_line_width(cr, 1); line(cr, x + 12 + i * cw, y + 16, x + 12 + i * cw, y + h - 16); }
	}
}

/* ------------------------------------------------------------------ resource monitor widget */
static long devfreq_mhz(const char *match) {
	DIR *d = opendir("/sys/class/devfreq"); if (!d) return -1;
	struct dirent *e; long best = -1;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char p[300], name[64] = ""; snprintf(p, sizeof p, "/sys/class/devfreq/%s/name", e->d_name);
		read_str(p, name, sizeof name);
		if (match && !strstr(name, match) && !strstr(e->d_name, match)) continue;
		snprintf(p, sizeof p, "/sys/class/devfreq/%s/cur_freq", e->d_name);
		long f = read_int(p, -1); if (f > 0) { best = f / 1000000; break; }
	}
	closedir(d); return best;
}
static void mon_sample(void) {
	FILE *f = fopen("/proc/stat", "r"); if (!f) return;
	char l[256]; int core = 0;
	while (fgets(l, sizeof l, f)) {
		if (strncmp(l, "cpu", 3)) break;
		unsigned long long v[8] = { 0 };
		sscanf(l + (l[3] == ' ' ? 4 : 5), "%llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
		unsigned long long tot = 0; for (int i = 0; i < 8; i++) tot += v[i];
		unsigned long long idle = v[3] + v[4];
		static unsigned long long pt[5], pi[5];
		int k = l[3] == ' ' ? 0 : 1 + (core++);
		if (k > 4) continue;
		int pct = tot > pt[k] ? (int)(100 * ((tot - pt[k]) - (idle - pi[k])) / (tot - pt[k])) : 0;
		pt[k] = tot; pi[k] = idle;
		if (k == 0) U.cpu_pct = pct; else U.cpu_core[k - 1] = pct;
	}
	fclose(f);
	U.ncpu = core;
	memmove(U.cpu_hist, U.cpu_hist + 1, sizeof U.cpu_hist - sizeof U.cpu_hist[0]);
	U.cpu_hist[89] = U.cpu_pct; if (U.nhist < 90) U.nhist++;
}
static void bar_meter(cairo_t *cr, double x, double y, double w, double h, double frac, double r, double g, double b) {
	rrect(cr, x, y, w, h, h / 2); cairo_set_source_rgba(cr, 0, 0, 0, 0.35); cairo_fill(cr);
	if (frac > 0.005) { rrect(cr, x, y, fmax(h, w * fmin(frac, 1)), h, h / 2); cairo_set_source_rgb(cr, r, g, b); cairo_fill(cr); }
}
static void widget_monitor(cairo_t *cr, double x, double y, double w, double h) {
	glass_blue(cr, x + 6, y + 6, w - 12, h - 12);
	double px = x + 18, pw = w - 36, py = y + 14;
	text(cr, "System monitor", 15, 2, px, py, 0, 0, 1, 1, 1, 1, true);
	int t = read_int("/sys/class/thermal/thermal_zone0/temp", -1);
	char tt[32] = ""; if (t > 0) snprintf(tt, sizeof tt, "%d °C", t / 1000);
	text(cr, tt, 14, 1, px + pw, py + 1, 0, 2, 0.85, 0.92, 1, 1, true);
	long mt = meminfo_kb("MemTotal"), ma = meminfo_kb("MemAvailable"), st = meminfo_kb("SwapTotal"), sf = meminfo_kb("SwapFree");
	long gpu = devfreq_mhz("gpu"); if (gpu < 0) gpu = devfreq_mhz("gc"); if (gpu < 0) gpu = devfreq_mhz(NULL);
	int cpumhz = read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", -1) / 1000;
	char l1[64], l2[64], l3[64], l4[64];
	snprintf(l1, sizeof l1, "CPU %d%%%s", U.cpu_pct, cpumhz > 0 ? "" : "");
	if (cpumhz > 0) snprintf(l1, sizeof l1, "CPU %d%%  %d MHz", U.cpu_pct, cpumhz);
	snprintf(l2, sizeof l2, "RAM %ld / %ld MB", (mt - ma) / 1024, mt / 1024);
	snprintf(l3, sizeof l3, "zram %ld / %ld MB", (st - sf) / 1024, st / 1024);
	if (gpu > 0) snprintf(l4, sizeof l4, "GPU %ld MHz", gpu); else snprintf(l4, sizeof l4, "GPU --");
	double rowh = (h - 60) / 3.0, ly = py + 26;
	double gw = pw * 0.42, lw = pw - gw - 14;
	/* left: meters */
	text(cr, l1, 13, 1, px, ly, lw, 0, 1, 1, 1, 1, true);
	double cw = (lw - 6 * (U.ncpu - 1)) / (U.ncpu ? U.ncpu : 1);
	for (int i = 0; i < U.ncpu && i < 4; i++) bar_meter(cr, px + i * (cw + 6), ly + 18, cw, 7, U.cpu_core[i] / 100.0, 0.55, 0.85, 0.30);
	ly += rowh;
	text(cr, l2, 13, 1, px, ly, lw, 0, 1, 1, 1, 1, true);
	bar_meter(cr, px, ly + 18, lw, 7, mt ? (double)(mt - ma) / mt : 0, 0.98, 0.75, 0.25);
	ly += rowh;
	text(cr, st > 0 ? l3 : l4, 13, 1, px, ly, lw, 0, 1, 1, 1, 1, true);
	bar_meter(cr, px, ly + 18, lw, 7, st > 0 ? (double)(st - sf) / st : 0, 0.75, 0.55, 1.0);
	/* right: CPU history graph */
	double gx = px + lw + 14, gy = py + 26, gh = h - 50;
	rrect(cr, gx, gy, gw, gh, 4); cairo_set_source_rgba(cr, 0, 0, 0, 0.3); cairo_fill(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.12); cairo_set_line_width(cr, 1);
	for (int i = 1; i < 4; i++) line(cr, gx, gy + gh * i / 4, gx + gw, gy + gh * i / 4);
	if (U.nhist > 1) {
		cairo_move_to(cr, gx, gy + gh);
		for (int i = 90 - U.nhist; i < 90; i++) cairo_line_to(cr, gx + gw * (i - (90 - U.nhist)) / 89.0 * (U.nhist / 90.0) + gw * (1 - U.nhist / 90.0), gy + gh - gh * U.cpu_hist[i] / 100.0);
		cairo_line_to(cr, gx + gw, gy + gh); cairo_close_path(cr);
		cairo_set_source_rgba(cr, 0.55, 0.85, 0.30, 0.35); cairo_fill_preserve(cr);
		cairo_new_path(cr);
		for (int i = 90 - U.nhist; i < 90; i++) cairo_line_to(cr, gx + gw * (i - (90 - U.nhist)) / 89.0 * (U.nhist / 90.0) + gw * (1 - U.nhist / 90.0), gy + gh - gh * U.cpu_hist[i] / 100.0);
		cairo_set_source_rgb(cr, 0.65, 0.95, 0.35); cairo_set_line_width(cr, 2); cairo_stroke(cr);
	}
	text(cr, gpu > 0 && st > 0 ? l4 : "CPU, last 3 min", 11.5, 1, gx + 4, gy + gh - 16, gw - 8, 0, 1, 1, 1, 0.8, true);
}

/* ------------------------------------------------------------------ weather (data from Open-Meteo via goya-weather --fetch) */
static struct wx { bool ok; char city[80]; double temp, hi, lo; int code, is_day; long updated; char unit[4]; time_t mtime;
	int nd; char dday[7][12]; int dcode[7]; double dhi[7], dlo[7]; } WX;
static void wx_path(char *p, int n) { snprintf(p, n, "%s/.cache/goya-weather/now.txt", getenv("HOME") ? getenv("HOME") : "/tmp"); }
static bool wx_load(void) {
	char p[512]; wx_path(p, sizeof p);
	struct stat st; if (stat(p, &st) != 0) { bool had = WX.ok; WX.ok = false; WX.mtime = 0; return had; }
	if (st.st_mtime == WX.mtime) return false;
	WX.mtime = st.st_mtime;
	FILE *f = fopen(p, "r"); if (!f) return false;
	char l[256]; WX.ok = false; WX.nd = 0; snprintf(WX.unit, sizeof WX.unit, "C");
	while (fgets(l, sizeof l, f)) {
		l[strcspn(l, "\n")] = 0; char *v = strchr(l, '='); if (!v) continue; *v++ = 0;
		if (!strcmp(l, "city")) snprintf(WX.city, sizeof WX.city, "%s", v);
		else if (!strcmp(l, "temp")) { WX.temp = atof(v); WX.ok = true; }
		else if (!strcmp(l, "hi")) WX.hi = atof(v);
		else if (!strcmp(l, "lo")) WX.lo = atof(v);
		else if (!strcmp(l, "code")) WX.code = atoi(v);
		else if (!strcmp(l, "is_day")) WX.is_day = atoi(v);
		else if (!strcmp(l, "updated")) WX.updated = atol(v);
		else if (!strcmp(l, "unit")) snprintf(WX.unit, sizeof WX.unit, "%s", v);
		else if (l[0] == 'd' && l[1] >= '0' && l[1] <= '6' && !l[2] && WX.nd < 7) {
			int y, m, dd, c; double hi, lo;
			if (sscanf(v, "%d-%d-%d,%d,%lf,%lf", &y, &m, &dd, &c, &hi, &lo) == 6) {
				struct tm tm = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = dd, .tm_hour = 12 }; mktime(&tm);
				strftime(WX.dday[WX.nd], 12, "%a", &tm); WX.dcode[WX.nd] = c; WX.dhi[WX.nd] = hi; WX.dlo[WX.nd] = lo; WX.nd++;
			}
		}
	}
	fclose(f);
	return true;
}
/* WMO weather code -> AccuWeather icon number (weather_icon_b_NN) and widget background */
static int wx_icon(int c, bool day) {
	if (c == 0) return day ? 1 : 18;
	if (c <= 2) return day ? 2 : 19;
	if (c == 3) return 3;
	if (c == 45 || c == 48) return 5;
	if (c >= 51 && c <= 57) return 6;
	if (c == 66 || c == 67) return 13;
	if (c >= 61 && c <= 65) return 4;
	if (c >= 71 && c <= 77) return 12;
	if (c >= 80 && c <= 82) return day ? 7 : 6;
	if (c == 85 || c == 86) return day ? 11 : 10;
	if (c >= 95) return day && c == 95 ? 9 : 8;
	return 3;
}
static const char *wx_bg(int c, bool day) {
	const char *k = c == 0 ? "sunny_01" : c <= 2 ? (day ? "sunny_cloudy_01" : "cloudy_01") : c <= 48 ? "cloudy_01" :
		(c >= 71 && c <= 77) || c == 85 || c == 86 ? "snow_01" : c >= 95 ? "lighting" : "rain_01";
	static char b[80]; snprintf(b, sizeof b, "accuweather/%s_%s_n_4x2", day ? "day" : "night", k);
	return b;
}
static const char *wx_text(int c) {
	if (c == 0) return "Clear";
	if (c <= 2) return "Partly cloudy";
	if (c == 3) return "Cloudy";
	if (c <= 48) return "Fog";
	if (c <= 57) return "Drizzle";
	if (c <= 67) return "Rain";
	if (c <= 77) return "Snow";
	if (c <= 82) return "Showers";
	if (c <= 86) return "Snow showers";
	return "Thunderstorm";
}
static void wx_icon_draw(cairo_t *cr, int n, double x, double y, double s, const char *set) {
	char nm[64]; snprintf(nm, sizeof nm, "accuweather/weather_icon_%s_%02d", set, n);
	if (tw_fit(cr, nm, x, y, s, s)) return;
	/* built-in: sun or cloud outline */
	cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, s * 0.05);
	if (n == 1 || n == 18) glyph(cr, "sun", x + s / 2, y + s / 2, s * 1.2);
	else { cairo_new_path(cr); cairo_arc(cr, x + s * 0.38, y + s * 0.55, s * 0.18, M_PI * 0.5, M_PI * 1.5); cairo_arc(cr, x + s * 0.55, y + s * 0.42, s * 0.22, M_PI, 0);
		cairo_arc(cr, x + s * 0.72, y + s * 0.58, s * 0.15, M_PI * 1.5, M_PI * 0.5); cairo_close_path(cr); cairo_stroke(cr); }
}
bool ui_weather_now(double *temp, char *unit, char *city, size_t cn, int *code) {
	wx_load(); if (!WX.ok) return false;
	*temp = WX.temp; snprintf(unit, 4, "%s", WX.unit); snprintf(city, cn, "%s", WX.city); *code = WX.code; return true;
}
void ui_weather_icon(cairo_t *cr, double x, double y, double s) { wx_load(); wx_icon_draw(cr, wx_icon(WX.code, WX.is_day), x, y, s, "b"); }
/* WMO weather code -> AccuWeather icon number, the numbering of SamsungWidget_WeatherClock (widget_weather_NN_..) */
static int wx_accu(int c, bool day) {
	if (c == 0) return day ? 1 : 33;
	if (c == 1) return day ? 2 : 34;
	if (c == 2) return day ? 3 : 35;
	if (c == 3) return day ? 7 : 38;
	if (c == 45 || c == 48) return 11;
	if (c >= 51 && c <= 57) return day ? 12 : 40;
	if (c == 66 || c == 67) return 26;
	if (c >= 61 && c <= 65) return 18;
	if (c >= 71 && c <= 77) return day ? 22 : 44;
	if (c >= 80 && c <= 82) return day ? 14 : 39;
	if (c == 85 || c == 86) return day ? 21 : 43;
	if (c == 95) return day ? 17 : 41;
	if (c >= 96) return 15;
	return 7;
}
static const char *accu_sets[] = { "01_02", "03_04_05", "06_07_08", "11", "12_13_39_40", "14", "15_41_42", "16_17", "18", "19_43", "20_21",
	"22_23_44", "24_25_26", "29", "30", "31", "32", "33", "34_35_36_37", "38", NULL };
static const char *accu_file(int n) {
	for (int i = 0; accu_sets[i]; i++) {
		char b[24]; snprintf(b, sizeof b, "_%s_", accu_sets[i]);
		char k[8]; snprintf(k, sizeof k, "_%02d_", n);
		if (strstr(b, k)) return accu_sets[i];
	}
	return "06_07_08";
}
/* SamsungWidget_WeatherClock (TouchWiz UX): sky background for the widget size, big AccuWeather picture, 5 days */
static bool widget_weather_ux(cairo_t *cr, double x, double y, double w, double h) {
	if (!tw_img("ics-accuweather/widget_main_3x2_bg_day")) return false;
	double X = x + 6, Y = y + 6, W = w - 12, H = h - 12;
	bool day = WX.ok ? WX.is_day : true;
	int code = WX.ok ? WX.code : 1;
	const char *kind = !day ? "night" : code >= 3 ? "cloudy" : "day";
	static const char *sz[] = { "2x2", "2x3", "3x2", "3x3", "4x2", "4x3" };
	static const double asp[] = { 194 / 224.0, 194 / 352.0, 288 / 224.0, 288 / 352.0, 390 / 224.0, 390 / 352.0 };
	int best = 2; for (int i = 0; i < 6; i++) if (fabs(asp[i] - W / H) < fabs(asp[best] - W / H)) best = i;
	char bn[96]; snprintf(bn, sizeof bn, "ics-accuweather/widget_main_%s_bg_%s", sz[best], kind);
	if (!tw_fill(cr, bn, X, Y, W, H)) return false;
	double k = fmin(W / 288, H / 224);
	if (!WX.ok) {
		tw_fit(cr, "ics-accuweather/widget_weather_01_02", X + W * 0.35, Y + H * 0.05, W * 0.6, H * 0.5);
		text(cr, cfg_get("weather_city", "")[0] ? "Updating…" : "Tap to set your city", 16 * k + 2, 2, X + 14, Y + H * 0.6, W - 28, 0, 1, 1, 1, 1, true);
		return true;
	}
	char pic[96]; snprintf(pic, sizeof pic, "ics-accuweather/widget_weather_%s", accu_file(wx_accu(code, day)));
	tw_fit(cr, pic, X + W * 0.42, Y + 4, W * 0.56, H * 0.5);
	char tb[16]; snprintf(tb, sizeof tb, "%.0f°%s", WX.temp, WX.unit[0] == 'F' ? "F" : "C");
	if (!strncmp(tb, "-0°", 4)) memmove(tb, tb + 1, strlen(tb));
	double tfs = fmin(46 * k, H * 0.24);
	int tw = text_f(cr, FONT, tb, tfs, X + 12, Y + 8, 0, 1, 1, 1, 1, true);
	char hl[32]; snprintf(hl, sizeof hl, "%.0f°/%.0f°", WX.hi, WX.lo);
	text_f(cr, FONT, hl, tfs * 0.34, X + 16 + tw, Y + 8 + tfs * 0.22, 0, 1, 1, 1, 1, true);
	text(cr, WX.city, fmin(18 * k + 2, 20), 2, X + 14, Y + 8 + tfs * 1.25, W * 0.5, 0, 1, 1, 1, 1, true);
	text(cr, wx_text(code), fmin(15 * k + 2, 17), 1, X + 14, Y + 8 + tfs * 1.25 + 22 * k + 4, W * 0.55, 0, 1, 1, 1, 1, true);
	/* the next days */
	int nd = WX.nd > 1 ? (W > H * 1.1 ? 5 : 3) : 0;
	if (nd > WX.nd - 1) nd = WX.nd - 1;
	double rowy = Y + H * 0.6, cw = (W - 16) / (nd ? nd : 1);
	for (int i = 0; i < nd && rowy + 60 * k < Y + H; i++) {
		double cx = X + 8 + i * cw;
		text(cr, WX.dday[i + 1], 13 * k + 3, 2, cx, rowy, cw, 1, 1, 1, 1, 1, true);
		char sn[96]; snprintf(sn, sizeof sn, "ics-accuweather/weather_2_%s", accu_file(wx_accu(WX.dcode[i + 1], true)));
		tw_fit(cr, sn, cx + 2, rowy + 16 * k + 4, cw - 4, 30 * k + 6);
		char t2[24]; snprintf(t2, sizeof t2, "%.0f°/%.0f°", WX.dhi[i + 1], WX.dlo[i + 1]);
		text(cr, t2, 12 * k + 3, 1, cx, rowy + 50 * k + 10, cw, 1, 1, 1, 1, 1, true);
	}
	if (WX.updated) {
		time_t u = WX.updated; struct tm ut; localtime_r(&u, &ut); char ub[40]; strftime(ub, sizeof ub, "Open-Meteo %H:%M", &ut);
		text(cr, ub, 10, 1, X + W - 8, Y + H - 15, 0, 2, 1, 1, 1, 0.8, true);
	}
	return true;
}
static void widget_weather(cairo_t *cr, double x, double y, double w, double h) {
	if (widget_weather_ux(cr, x, y, w, h)) return;
	double X = x + 6, Y = y + 6, W = w - 12, H = h - 12;
	bool day = WX.ok ? WX.is_day : true;
	cairo_save(cr); rrect(cr, X, Y, W, H, 6); cairo_clip(cr);
	cairo_surface_t *bgs = tw_img(wx_bg(WX.ok ? WX.code : 2, day));
	if (bgs) {   /* cover */
		double sw = cairo_image_surface_get_width(bgs), sh = cairo_image_surface_get_height(bgs), k = fmax(W / sw, H / sh);
		cairo_translate(cr, X + (W - sw * k) / 2, Y + (H - sh * k) / 2); cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, bgs, 0, 0); cairo_paint(cr);
	} else {
		cairo_pattern_t *p = cairo_pattern_create_linear(0, Y, 0, Y + H);
		cairo_pattern_add_color_stop_rgb(p, 0, day ? 0.15 : 0.03, day ? 0.42 : 0.08, day ? 0.78 : 0.22);
		cairo_pattern_add_color_stop_rgb(p, 1, day ? 0.55 : 0.10, day ? 0.78 : 0.18, day ? 0.95 : 0.38);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
	}
	cairo_restore(cr);
	tw_9(cr, "accuweather/widget_shadow", X - 2, Y - 2, W + 4, H + 4);
	bool split = W > H * 1.3;
	double lw = split ? W * 0.52 : W;
	/* clock side */
	double fs = fmin(H * (split ? 0.42 : 0.3), lw * (clock24() ? 0.34 : 0.27));
	draw_time(cr, X + 16, Y + H * (split ? 0.12 : 0.04), fs, 0, true);
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char date[64]; strftime(date, sizeof date, "%a, %e %B", &tm);
	text_f(cr, FONT, date, fmin(H * 0.1, 18), X + 18, Y + H * (split ? 0.12 : 0.04) + fs * 1.12, 0, 1, 1, 1, 1, true);
	if (split && !tw_fill(cr, "accuweather/widget_hero_divider", X + lw, Y + H * 0.15, 2, H * 0.7)) {
		cairo_set_source_rgba(cr, 1, 1, 1, 0.35); cairo_rectangle(cr, X + lw, Y + H * 0.15, 1, H * 0.7); cairo_fill(cr);
	}
	/* weather side */
	double rx = split ? X + lw + 12 : X + 16, ry = split ? Y + H * 0.1 : Y + H * 0.52, rw = split ? W - lw - 24 : W - 32;
	double is = fmin(split ? H * 0.42 : H * 0.36, 110);
	if (!WX.ok) {
		wx_icon_draw(cr, 2, rx, ry, is, "b");
		text_f(cr, FONT, cfg_get("weather_city", "")[0] ? "Updating…" : "Tap to set your city", 15, rx, ry + is + 6, 0, 1, 1, 1, 1, true);
		return;
	}
	wx_icon_draw(cr, wx_icon(WX.code, WX.is_day), rx, ry, is, "b");
	char tb[16]; snprintf(tb, sizeof tb, "%.0f", WX.temp);
	if (!strcmp(tb, "-0")) snprintf(tb, sizeof tb, "0");
	double tfs = fmin(is * 0.62, 64);
	int tw = text_f(cr, CLOCKFONT " Light", tb, tfs, rx + is + 10, ry + is * 0.12, 0, 1, 1, 1, 1, true);
	if (!tw_tint(cr, WX.unit[0] == 'F' ? "accuweather/widget_hero_icon_fahrenheit" : "accuweather/widget_hero_icon_celsius", rx + is + 12 + tw, ry + is * 0.18, 1, 1, 1, 1))
		text_f(cr, FONT, WX.unit[0] == 'F' ? "°F" : "°C", tfs * 0.4, rx + is + 12 + tw, ry + is * 0.18, 0, 1, 1, 1, 1, true);
	double cy = ry + is + 4;
	double lx = rx;
	if (tw_fit(cr, "accuweather/widget_hero_ic_current_location", lx, cy + 1, 18, 18)) lx += 22;
	text(cr, WX.city, 16, 2, lx, cy, rw - (lx - rx), 0, 1, 1, 1, 1, true);
	char hl[64]; snprintf(hl, sizeof hl, "%.0f°", WX.hi);
	double hx = rx, hy = cy + 24;
	if (tw_fit(cr, "accuweather/widget_hero_icon_temperature_best", hx, hy + 4, 10, 10)) hx += 13;
	hx += text(cr, hl, 14, 1, hx, hy, 0, 0, 1, 1, 1, 1, true) + 12;
	snprintf(hl, sizeof hl, "%.0f°", WX.lo);
	if (tw_fit(cr, "accuweather/widget_hero_icon_temperature_low", hx, hy + 4, 10, 10)) hx += 13;
	hx += text(cr, hl, 14, 1, hx, hy, 0, 0, 1, 1, 1, 1, true) + 12;
	text(cr, wx_text(WX.code), 14, 1, hx, hy, rx + rw - hx, 0, 1, 1, 1, 0.9, true);
	if (WX.updated) {
		time_t u = WX.updated; struct tm ut; localtime_r(&u, &ut); char ub[40]; strftime(ub, sizeof ub, "Open-Meteo · %H:%M", &ut);
		text(cr, ub, 11, 1, X + W - 10, Y + H - 18, 0, 2, 1, 1, 1, 0.75, true);
	}
}

/* ------------------------------------------------------------------ calendar */
/* S Planner month widget (SPlannerAppWidget, month_theme.xml): dark top bar (month_widget_top_bg) with the "+" and
 * refresh buttons, the light planner body (widget_planner_bg) with "November 2026" between the month arrows, weekday
 * row, Sunday in #9c0b0b, Saturday in #3373cc, today in calendar_today_background */
#define SPW "ics-splannerappwidget/"
static void widget_calendar(cairo_t *cr, double x, double y, double w, double h) {
	double X = x + 6, Y = y + 6, W = w - 12, H = h - 12;
	double th = fmin(46, H * 0.16);
	if (!tw_fill(cr, SPW "month_widget_top_bg", X, Y, W, th)) { rrect(cr, X, Y, W, th, 4); cairo_set_source_rgb(cr, 0.16, 0.16, 0.17); cairo_fill(cr); }
	text(cr, "Month", fmin(18, th * 0.42), 1, X + 14, Y + th * 0.25, W * 0.5, 0, 1, 1, 1, 1, false);
	tw_fit(cr, SPW "widget_planner_ic_refresh", X + W - th - 4, Y + 4, th - 8, th - 8);
	tw_fit(cr, SPW "widget_planner_ic_add", X + W - 2 * th - 8, Y + 4, th * 1.2, th - 8);
	double by = Y + th - 2, bh = H - th + 2;
	if (!tw_9(cr, SPW "widget_planner_bg", X, by, W, bh)) { cairo_rectangle(cr, X, by, W, bh); cairo_set_source_rgb(cr, 0.97, 0.97, 0.96); cairo_fill(cr); }
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char hd[64]; strftime(hd, sizeof hd, "%B %Y", &tm);
	double mth = fmin(44, bh * 0.17), px = X + 12, pw = W - 24;
	tw_fit(cr, SPW "widget_planner_btn_arrow_left", px, by + (mth - 24) / 2 + 4, 24, 24);
	cairo_save(cr); cairo_translate(cr, px + pw, by + mth / 2 + 4); cairo_scale(cr, -1, 1);
	tw_fit(cr, SPW "widget_planner_btn_arrow_left", 0, -12, 24, 24); cairo_restore(cr);
	text(cr, hd, fmin(mth * 0.55, 22), 2, X, by + (mth - fmin(mth * 0.55, 22)) / 2 + 2, W, 1, 0.2, 0.2, 0.216, 1, false);
	const char *wd[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
	int first_dow = atoi(cfg_get("week_start", "0"));     /* the tablet starts the week on Sunday */
	double cw = pw / 7, top = by + mth + 6, wh = 18, rh = (by + bh - 8 - top - wh) / 6;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.12); cairo_rectangle(cr, px, top + wh, pw, 1); cairo_fill(cr);
	for (int i = 0; i < 7; i++) {
		int d = (i + first_dow) % 7;
		double r = d == 0 ? 0.61 : d == 6 ? 0.2 : 0.4, g2 = d == 0 ? 0.04 : d == 6 ? 0.45 : 0.4, b2 = d == 0 ? 0.04 : d == 6 ? 0.8 : 0.4;
		text(cr, cw < 40 ? (char[]){ wd[d][0], 0 } : wd[d], 11, 1, px + i * cw, top + 1, cw, 1, r, g2, b2, 1, false);
	}
	struct tm f = tm; f.tm_mday = 1; mktime(&f);
	struct tm nx = tm; nx.tm_mon++; nx.tm_mday = 0; mktime(&nx);
	int days = nx.tm_mday, off = (f.tm_wday - first_dow + 7) % 7;
	double fs = fmin(rh * 0.5, 18);
	for (int r = 1; r < 6; r++) { cairo_set_source_rgba(cr, 0, 0, 0, 0.06); cairo_rectangle(cr, px, top + wh + r * rh, pw, 1); cairo_fill(cr); }
	for (int d = 1; d <= days; d++) {
		int k = off + d - 1, c = k % 7, r = k / 7, dow = (c + first_dow) % 7;
		double cx = px + c * cw + cw / 2, cy = top + wh + r * rh + rh / 2;
		char b[4]; snprintf(b, sizeof b, "%d", d);
		bool today = d == tm.tm_mday;
		if (today && !tw_fit(cr, SPW "calendar_today_background", cx - fmin(cw, rh * 1.15) / 2, cy - rh * 0.48, fmin(cw, rh * 1.15), rh * 0.96)) {
			cairo_set_source_rgb(cr, 0.2, 0.5, 0.85); cairo_set_line_width(cr, 2); cairo_arc(cr, cx, cy, rh * 0.42, 0, 2 * M_PI); cairo_stroke(cr); }
		double cr_ = dow == 0 ? 0.61 : dow == 6 ? 0.2 : 0.243, cg = dow == 0 ? 0.04 : dow == 6 ? 0.45 : 0.239, cb = dow == 0 ? 0.04 : dow == 6 ? 0.8 : 0.227;
		text(cr, b, fs, today ? 2 : 1, cx, cy - fs * 0.62, 0, 1, cr_, cg, cb, 1, false);
	}
}

/* ------------------------------------------------------------------ world clock: map with day/night and city time boxes */
struct wcity { char name[48], tz[64]; double lat, lon; };
static int wc_cities(struct wcity *c, int max) {
	char buf[1024]; snprintf(buf, sizeof buf, "%s", cfg_get("worldclocks",
		"London|Europe/London|51.5|-0.1;New York|America/New_York|40.7|-74.0;Dubai|Asia/Dubai|25.2|55.3;Tokyo|Asia/Tokyo|35.7|139.7"));
	int n = 0; char *save = NULL;
	for (char *t = strtok_r(buf, ";", &save); t && n < max; t = strtok_r(NULL, ";", &save)) {
		struct wcity *w = &c[n];
		if (sscanf(t, "%47[^|]|%63[^|]|%lf|%lf", w->name, w->tz, &w->lat, &w->lon) == 4) n++;
	}
	return n;
}
static void tz_time(const char *tz, struct tm *out) {
	char old[128] = ""; const char *o = getenv("TZ"); if (o) snprintf(old, sizeof old, "%s", o);
	setenv("TZ", tz, 1); tzset();
	time_t t = time(NULL); localtime_r(&t, out);
	if (o) setenv("TZ", old, 1); else unsetenv("TZ");
	tzset();
}
/* World clock widget, like the P3110 World clock: the map (cover) with the night side and a dot per city, the cities'
 * names and times in a dark strip along the bottom (worldclock_bottom_box_bg) so the labels never overlap */
static void widget_worldclock(cairo_t *cr, double x, double y, double w, double h) {
	double X = x + 6, Y = y + 6, W = w - 12, H = h - 12;
	static cairo_surface_t *map; static int mw, mh;
	struct wcity c[6]; int n = wc_cities(c, 6);
	int show = n > 4 ? 4 : n; if (W < 330 && show > 3) show = 3;
	double SB = show ? fmin(58, H * 0.36) : 0, MH = H - SB;
	cairo_save(cr); rrect(cr, X, Y, W, H, 6); cairo_clip(cr);
	double mapw = W, maph = W * 630.0 / 1280.0;
	if (maph < MH) { maph = MH; mapw = MH * 1280.0 / 630.0; }
	double mx = X + (W - mapw) / 2, my = Y + (MH - maph) / 2;
	if (maph > MH + 1) {	/* short box: keep the cities' latitude band in view */
		double clat = 25; if (n) { clat = 0; for (int i = 0; i < n; i++) clat += c[i].lat; clat /= n; }
		my = Y + MH / 2 - maph * (90 - clat) / 180;
		if (my > Y) my = Y;
		if (my + maph < Y + MH) my = Y + MH - maph;
	}
	if (!map || mw != (int)mapw || mh != (int)maph) {
		if (map) cairo_surface_destroy(map);
		map = NULL;
		const char *p = tw_path("ics-worldclock/map.png"); if (!p) p = tw_path("worldclock/map.png");
		if (p) { char pp[600]; snprintf(pp, sizeof pp, "%s", p); map = image_load(pp, (int)mapw, (int)maph, false); }
		mw = mapw; mh = maph;
	}
	cairo_save(cr); cairo_rectangle(cr, X, Y, W, MH); cairo_clip(cr);
	if (map) { cairo_set_source_surface(cr, map, mx, my); cairo_paint(cr); }
	else { cairo_set_source_rgb(cr, 0.10, 0.30, 0.52); cairo_paint(cr); }
	time_t now = time(NULL); struct tm u; gmtime_r(&now, &u);
	double decl = -23.44 * cos(2 * M_PI / 365.0 * (u.tm_yday + 10)) * M_PI / 180;
	double sublon = -15.0 * (u.tm_hour + u.tm_min / 60.0 - 12);
	cairo_new_path(cr);
	int steps = 72;
	for (int i = 0; i <= steps; i++) {
		double lon = -180 + 360.0 * i / steps, H_ = (lon - sublon) * M_PI / 180;
		double lat = atan(-cos(H_) / tan(fabs(decl) < 1e-4 ? 1e-4 : decl)) * 180 / M_PI;
		double px = mx + mapw * i / steps, py = my + maph * (90 - lat) / 180;
		if (i == 0) cairo_move_to(cr, px, py); else cairo_line_to(cr, px, py);
	}
	double edge = decl > 0 ? my + maph : my;
	cairo_line_to(cr, mx + mapw, edge); cairo_line_to(cr, mx, edge); cairo_close_path(cr);
	cairo_set_source_rgba(cr, 0.0, 0.03, 0.12, 0.45); cairo_fill(cr);
	for (int i = 0; i < n; i++) {
		double px = mx + mapw * (c[i].lon + 180) / 360, py = my + maph * (90 - c[i].lat) / 180;
		if (!tw_fit(cr, "ics-worldclock/worldclock_nation_point", px - 9, py - 9, 18, 18)) {
			cairo_arc(cr, px, py, 5, 0, 2 * M_PI); cairo_set_source_rgb(cr, 1, 0.6, 0.1); cairo_fill(cr); }
		if (i < show) { double ly = py - 8; if (ly < Y + 2) ly = py + 6; if (ly > Y + MH - 16) ly = Y + MH - 16;
			double lx = px + 9; if (lx + 60 > X + W) lx = px - 69;
			text(cr, c[i].name, 11, 2, lx, ly, 60, lx < px ? 2 : 0, 1, 1, 1, 1, true); }
	}
	cairo_restore(cr);
	/* the strip of city boxes */
	double bw = show ? W / show : W;
	for (int i = 0; i < show; i++) {
		double bx = X + i * bw, by = Y + MH;
		if (!tw_9(cr, "ics-worldclock/worldclock_bottom_box_bg", bx, by, bw, SB)) { cairo_rectangle(cr, bx, by, bw, SB); cairo_set_source_rgba(cr, 0.14, 0.16, 0.17, 0.95); cairo_fill(cr); }
		if (i) { cairo_set_source_rgba(cr, 1, 1, 1, 0.15); cairo_rectangle(cr, bx, by + 8, 1, SB - 16); cairo_fill(cr); }
		struct tm tm; tz_time(c[i].tz, &tm);
		char tb[16]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
		char db[24]; strftime(db, sizeof db, "%a %d/%m", &tm);
		text(cr, c[i].name, 12, 2, bx + 8, by + 8, bw * 0.45, 0, 1, 1, 1, 1, false);
		text(cr, db, 10, 1, bx + 8, by + 26, bw * 0.45, 0, 0.7, 0.85, 0.95, 1, false);
		double fs = fmin(24, SB * 0.45), rx = bx + bw - 8;
		if (!clock24()) { int aw = text(cr, tm.tm_hour < 12 ? "AM" : "PM", 10, 1, rx, by + SB / 2 + fs * 0.2, 0, 2, 1, 1, 1, 1, false); rx -= aw + 3; }
		text(cr, tb[0] == ' ' ? tb + 1 : tb, fs, 0, rx, by + (SB - fs) / 2 - 2, 0, 2, 1, 1, 1, 1, false);
	}
	cairo_restore(cr);
	tw_9(cr, "accuweather/widget_shadow", X - 2, Y - 2, W + 4, H + 4);
}

/* ------------------------------------------------------------------ active applications (task manager) */
static struct { int y0, y1; struct view *v; } task_rows[12]; static int n_task_rows, task_endall_x, task_head_h;
static void widget_tasks(cairo_t *cr, double x, double y, double w, double h) {
	double X = x + 6, Y = y + 6, W = w - 12, H = h - 12;
	glass(cr, X, Y, W, H);
	struct view *roots[24]; int n = views_roots(roots, 24);
	char hd[64]; snprintf(hd, sizeof hd, "Active applications (%d)", n);
	text(cr, hd, 15, 2, X + 12, Y + 10, W - 90, 0, 1, 1, 1, 1, true);
	task_head_h = 40; task_endall_x = (int)(W - 70);
	double bx = X + W - 72, by = Y + 6;
	if (!tw_9(cr, "twframework/btn_default_normal", bx, by, 64, 30)) { rrect(cr, bx, by, 64, 30, 4); cairo_set_source_rgb(cr, 0.85, 0.85, 0.85); cairo_fill(cr); }
	text(cr, "End all", 13, 1, bx, by + 7, 64, 1, 0.1, 0.1, 0.1, 1, false);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.2); cairo_rectangle(cr, X + 8, Y + 42, W - 16, 1); cairo_fill(cr);
	double ry = Y + 48, rh = 46; n_task_rows = 0;
	if (!n) text(cr, "No applications running", 14, 1, X, ry + 12, W, 1, 1, 1, 1, 0.75, true);
	for (int i = 0; i < n && ry + rh <= Y + H - 34 && n_task_rows < 12; i++) {
		struct view *v = roots[i];
		if (v->app) paint_surface(cr, app_icon(v->app), X + 10, ry + 5, 36);
		text(cr, view_title(v), 14, 1, X + 54, ry + 13, W - 54 - 70, 0, 1, 1, 1, 1, true);
		double ex = X + W - 62, ey = ry + 8;
		if (!tw_9(cr, "twframework/btn_default_normal", ex, ey, 54, 30)) { rrect(cr, ex, ey, 54, 30, 4); cairo_set_source_rgb(cr, 0.85, 0.85, 0.85); cairo_fill(cr); }
		text(cr, "End", 13, 1, ex, ey + 7, 54, 1, 0.1, 0.1, 0.1, 1, false);
		task_rows[n_task_rows].y0 = ry - y; task_rows[n_task_rows].y1 = ry + rh - y; task_rows[n_task_rows].v = v; n_task_rows++;
		ry += rh;
	}
	long mt = meminfo_kb("MemTotal"), ma = meminfo_kb("MemAvailable");
	char rb[64]; snprintf(rb, sizeof rb, "RAM  %ld MB used / %ld MB", (mt - ma) / 1024, mt / 1024);
	double my = Y + H - 30;
	text(cr, rb, 12, 1, X + 12, my - 2, W - 24, 0, 1, 1, 1, 0.9, true);
	double frac = mt ? (double)(mt - ma) / mt : 0;
	if (!tw_9(cr, "twframework/tw_progressbar_bg", X + 12, my + 15, W - 24, 8)) { rrect(cr, X + 12, my + 15, W - 24, 6, 3); cairo_set_source_rgba(cr, 1, 1, 1, 0.2); cairo_fill(cr); }
	if (!tw_9(cr, "twframework/tw_progressbar", X + 12, my + 15, (W - 24) * frac, 8)) { rrect(cr, X + 12, my + 15, (W - 24) * frac, 6, 3); cairo_set_source_rgb(cr, HOLO); cairo_fill(cr); }
}

/* Game Hub, Music Hub, S Suggest and Videos widgets as the P3110 shows them with their services gone (photos
 * home-edit-mode / home-widgets-ssuggest): dark card, title, a picture and a line of text, "Tap to access ..." below */
static void widget_promo(cairo_t *cr, double w, double h, enum itype t) {
	const char *apk = t == IT_GAMEHUB ? "ics-gamehub_2.0_ics_note/" : t == IT_MUSICHUB ? "ics-mh_10_ics_tablet/" : t == IT_SSUGGEST ? "ics-ssuggest/" : "ics-sectabletvideoplayer/";
	char n[128]; double m = 6, bh = t == IT_VIDEOS ? 0 : 40, th = 44;
	snprintf(n, sizeof n, "%s%s", apk, t == IT_SSUGGEST ? "widget_background" : "widget_bg");
	if (!tw_9(cr, n, m, m, w - 2 * m, h - 2 * m)) { rrect(cr, m, m, w - 2 * m, h - 2 * m, 4); cairo_set_source_rgba(cr, 0.13, 0.15, 0.17, 0.92); cairo_fill(cr); }
	if (t == IT_VIDEOS) {
		text(cr, "Tap to add", 22, 1, m + 18, m + 16, w - 40, 0, 1, 1, 1, 1, true);
		text(cr, "Videos", 22, 1, m + 18, m + 44, w - 40, 0, 1, 1, 1, 1, true);
		double bs = 52, bx = w - m - bs - 16, by = h - m - bs - 16;
		snprintf(n, sizeof n, "%swidget_frame", apk);
		if (!tw_9(cr, n, bx, by, bs, bs)) { rrect(cr, bx, by, bs, bs, 3); cairo_set_source_rgba(cr, 1, 1, 1, 0.25); cairo_fill(cr); }
		snprintf(n, sizeof n, "%swidget_video_default_add", apk);
		if (!tw_fit(cr, n, bx + 10, by + 10, bs - 20, bs - 20)) text(cr, "+", 30, 1, bx + bs / 2, by + 6, 0, 1, 1, 1, 1, 1, false);
		return;
	}
	const char *title = t == IT_GAMEHUB ? "Game Hub" : t == IT_MUSICHUB ? "Music Hub" : "S Suggest";
	const char *line = t == IT_GAMEHUB ? "This is an invitation to an amazing world of games" : t == IT_MUSICHUB ? "Discover, buy, and listen to a variety of music!"
		: "This widget will recommend popular applications when connected by Wi-Fi network. All recommended applications are guaranteed to be compatible with your device";
	text(cr, title, 19, 2, m + 14, m + 10, w - 40, 0, 1, 1, 1, 1, false);
	double cy = m + th, ch = h - 2 * m - th - bh;
	const char *pic = t == IT_GAMEHUB ? "widget_preview" : t == IT_MUSICHUB ? "musichub_ex_img" : "widget_default";
	snprintf(n, sizeof n, "%s%s", apk, pic);
	double pw = t == IT_SSUGGEST ? (w - 2 * m) * 0.5 : fmin((w - 2 * m) * 0.42, ch * 1.25);
	if (t == IT_SSUGGEST) tw_fit(cr, n, w - m - pw - 6, cy + 6, pw, ch - 12);
	else tw_fit(cr, n, m + 14, cy + 6, pw, ch - 12);
	/* the line of text, wrapped */
	PangoLayout *L = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT " 13px"); pango_layout_set_font_description(L, fd); pango_font_description_free(fd);
	double tx = t == IT_SSUGGEST ? m + 14 : m + 14 + pw + 14, tw = t == IT_SSUGGEST ? w - 2 * m - pw - 34 : w - m - 14 - tx;
	pango_layout_set_width(L, tw * PANGO_SCALE); pango_layout_set_wrap(L, PANGO_WRAP_WORD); pango_layout_set_text(L, tw_tr(line), -1);
	pango_layout_set_height(L, -(t == IT_SSUGGEST ? 7 : 4)); pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
	cairo_set_source_rgb(cr, 0.85, 0.87, 0.89); cairo_move_to(cr, tx, cy + 10); pango_cairo_show_layout(cr, L); g_object_unref(L);
	/* bottom bar */
	snprintf(n, sizeof n, "%s%s", apk, t == IT_SSUGGEST ? "bg_widget_bottom" : "widget_bottom_bg");
	double by = h - m - bh;
	if (!tw_9(cr, n, m, by, w - 2 * m, bh)) { cairo_rectangle(cr, m, by, w - 2 * m, bh); cairo_set_source_rgb(cr, 0.86, 0.86, 0.86); cairo_fill(cr); }
	char tap[64]; snprintf(tap, sizeof tap, "Tap to access %s", title);
	text(cr, tap, 14, 1, m + 14, by + bh / 2 - 9, w - 2 * m - 28, 0, 0.25, 0.25, 0.27, 1, false);
}

/* ================================================================== home pages: one scene buffer per item */
static cairo_surface_t *render_item(struct hitem *it) {
	int w = it->w * U.cell_w, h = it->h * U.cell_h;
	cairo_surface_t *cs = surf(w, h); cairo_t *cr = cairo_create(cs);
	cairo_rectangle(cr, 0, 0, w, h); cairo_clip(cr);   /* alpha4: nothing is drawn out of the widget's box */
	switch (it->type) {
	case IT_CLOCK: widget_clock(cr, 0, 0, w, h); break;
	case IT_PHOTO: widget_photo(cr, 0, 0, w, h); break;
	case IT_SYSINFO: widget_sysinfo(cr, 0, 0, w, h); break;
	case IT_MONITOR: widget_monitor(cr, 0, 0, w, h); break;
	case IT_WEATHER: wx_load(); widget_weather(cr, 0, 0, w, h); break;
	case IT_CALENDAR: widget_calendar(cr, 0, 0, w, h); break;
	case IT_WORLDCLOCK: widget_worldclock(cr, 0, 0, w, h); break;
	case IT_TASKS: widget_tasks(cr, 0, 0, w, h); break;
	case IT_GAMEHUB: case IT_MUSICHUB: case IT_VIDEOS: case IT_SSUGGEST: widget_promo(cr, w, h, it->type); break;
	case IT_APP: {
		struct app *a = app_find(it->val); if (!a) break;
		struct wlr_box r = app_icon_rect((struct wlr_box){ 0, 0, w, h });
		paint_surface(cr, app_icon(a), r.x, r.y, ICON);
		text(cr, a->name, 14, 1, 2, r.y + ICON + 3, w - 4, 1, 1, 1, 1, 1, true);
		break;
	}
	default: break;
	}
	cairo_destroy(cr);
	return cs;
}
static void draw_item(int i) {
	struct hitem *it = &U.items[i];
	if (it->page < 0 || it->page >= U.pages || !U.ptree[it->page]) return;
	cairo_surface_t *cs = render_item(it);
	struct wlr_scene_tree *par = item_behind(it->type) && U.ptree_b[it->page] ? U.ptree_b[it->page] : U.ptree[it->page];
	if (it->sb && it->sb->node.parent != par) { wlr_scene_node_destroy(&it->sb->node); it->sb = NULL; }
	it->sb = sbuf_set(it->sb, par, cs);
	cairo_surface_destroy(cs);
	wlr_scene_node_set_position(&it->sb->node, 4 + it->col * U.cell_w, it->row * U.cell_h);
	wlr_scene_node_set_enabled(&it->sb->node, !(g.kind == T_DRAG && U.drag == i));
}
static void draw_page(int p) { for (int i = 0; i < U.nitems; i++) if (U.items[i].page == p) draw_item(i); }
static void draw_pages(void) {
	for (int p = 0; p < 9; p++) {
		if (U.ptree[p]) { wlr_scene_node_destroy(&U.ptree[p]->node); U.ptree[p] = NULL; }
		if (U.ptree_b[p]) { wlr_scene_node_destroy(&U.ptree_b[p]->node); U.ptree_b[p] = NULL; }
		if (p < U.pages) { U.ptree[p] = wlr_scene_tree_create(U.home); U.ptree_b[p] = wlr_scene_tree_create(U.home); }
	}
	depth_order();
	for (int i = 0; i < U.nitems; i++) { U.items[i].sb = NULL; draw_item(i); }
}
static void redraw_type(enum itype t) {
	for (int i = 0; i < U.nitems; i++) if (U.items[i].type == t && U.items[i].page == U.page) draw_item(i);
}
static bool have_type(enum itype t) { for (int i = 0; i < U.nitems; i++) if (U.items[i].type == t) return true; return false; }
static void wx_fetch_done(const char *out, void *d) { if (wx_load()) redraw_type(IT_WEATHER); schedule_frame(); }
static void wx_maybe_fetch(bool force) {
	static double last;
	if (!have_type(IT_WEATHER) || !cfg_get("weather_city", "")[0]) return;
	char p[512]; wx_path(p, sizeof p); struct stat st;
	bool stale = stat(p, &st) != 0 || time(NULL) - st.st_mtime > 60 * atoi(cfg_get("weather_refresh_min", "30"));
	if ((force || stale) && now_ms() - last > (force ? 5000 : 300000)) { last = now_ms(); run_cmd("goya-weather --fetch 2>&1", wx_fetch_done, NULL); }
}
static int mon_tick(void *d) {
	static int n;
	mon_sample(); n++;
	if (G.mode == MODE_HOME && !U.card_on) {
		redraw_type(IT_MONITOR);
		if (wx_load()) redraw_type(IT_WEATHER);
		if (n % 15 == 0) redraw_type(IT_TASKS);
	}
	if (n % 30 == 1) wx_maybe_fetch(false);
	wl_event_source_timer_update(U.mon_timer, 2000);
	return 0;
}
/* page dots of the TouchWiz UX top bar: small dots, the current page a bright rounded square */
static void dots(cairo_t *cr, double cx, double cy, int n, int cur) {
	double gap = 26, x0 = cx - (n - 1) * gap / 2;
	for (int i = 0; i < n; i++) {
		double x = x0 + i * gap;
		if (i == cur) { rrect(cr, x - 6, cy - 6, 12, 12, 2.5); cairo_set_source_rgba(cr, 1, 1, 1, 0.95); cairo_fill(cr); }
		else { cairo_arc(cr, x, cy, 3, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.55); cairo_fill(cr); }
	}
}
/* top bar: Google search (+ voice) on the left, page dots in the middle, Apps (and + in landscape) on the right */
static int top_hit(double x, double y) {
	if (y > TOP_H) return -1;
	if (x < 230) return x > 175 ? 3 : 0;      /* 0 search, 3 voice */
	/* 4.0.4: no + on the home top bar */
	if (x > G.W - 80) return 1;  /* apps */
	return -1;
}
static void draw_indicator(void) {
	PAINT(U.indicator, U.home, G.W, TOP_H, 0, 0, {
		double cy = TOP_H / 2.0;
		if (!tw_fit(cr, "ics-googlequicksearchbox/ic_home_search_normal_holo", 16, cy - 16, 32, 32)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "search", 32, cy, 28); }
		if (!tw_put(cr, "ics-googlequicksearchbox/ic_home_google_logo_normal_holo", 52, cy - 16)) text(cr, "Google", 22, 1, 54, cy - 13, 0, 0, 1, 1, 1, 1, true);
		tw_fit(cr, "ics-googlequicksearchbox/ic_voice_search_launcher", 186, cy - 16, 32, 32);
		dots(cr, G.W / 2.0, cy, U.pages, U.page);
		/* 4.0.4 home: only the apps grid at the top right (SecLauncher2 homescreen_apps_icon) */
		double ax = G.W - 64;
		if (!tw_fit(cr, "ics-launcher2/homescreen_apps_icon", ax, cy - 22, 44, 44)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "apps", ax + 22, cy, 28); }
	});
}

/* ------------------------------------------------------------------ hotseat */
static void draw_hotseat(void) {
	struct wlr_box hb = U.hs_box;
	if (hb.width <= 0) { if (U.hotseat) wlr_scene_node_set_enabled(&U.hotseat->node, false); return; }
	PAINT(U.hotseat, U.home, hb.width, hb.height, hb.x, hb.y, {
		if (!tw_fill(cr, "launcher/bottom_bar", 0, 0, hb.width, hb.height)) {
			cairo_pattern_t *p = U.hs_vertical ? cairo_pattern_create_linear(0, 0, hb.width, 0) : cairo_pattern_create_linear(0, 0, 0, hb.height);
			cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0.0); cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, 0.45);
			cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
		}
		for (int i = 0; i < HS_SLOTS; i++) {
			struct wlr_box b = hs_slot_box(i); b.x -= hb.x; b.y -= hb.y;
			double ix = b.x + (b.width - ICON) / 2.0, iy = b.y + (b.height - ICON - 18) / 2.0;
			if (i == HS_SLOTS - 1) {
				if (!tw_fit(cr, "launcher/ic_allapps", ix, iy, ICON, ICON)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "apps", ix + ICON / 2.0, iy + ICON / 2.0, ICON * 0.7); }
				text(cr, "Apps", 13.5, 1, b.x + 2, iy + ICON + 2, b.width - 4, 1, 1, 1, 1, 1, true);
				continue;
			}
			struct app *a = U.hs[i][0] ? app_find(U.hs[i]) : NULL;
			if (!a) continue;
			if (U.drag_from_hs == i && g.kind == T_DRAG) continue;
			paint_surface(cr, app_icon(a), ix, iy, ICON);
			text(cr, a->name, 13.5, 1, b.x + 2, iy + ICON + 2, b.width - 4, 1, 1, 1, 1, 1, true);
		}
	});
}
static int hs_hit(double x, double y) {
	struct wlr_box hb = U.hs_box;
	if (hb.width <= 0) return -1;
	if (x < hb.x || x >= hb.x + hb.width || y < hb.y || y >= hb.y + hb.height) return -1;
	for (int i = 0; i < HS_SLOTS; i++) { struct wlr_box b = hs_slot_box(i); if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height) return i; }
	return -1;
}

/* ================================================================== drawer */
static bool store_installed(const char *id) {
	char p[512]; snprintf(p, sizeof p, "%s/.local/share/goya/store-installed", getenv("HOME") ? getenv("HOME") : "/tmp");
	FILE *f = fopen(p, "r"); if (!f) return false;
	char l[256]; bool found = false;
	while (fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; if (!strcmp(l, id)) { found = true; break; } }
	fclose(f); return found;
}
static int tab_x[4], n_tabs = 2;
static const char *tab_name[2] = { "Apps", "Widgets" };   /* 4.0.4 SecLauncher2: Apps | Widgets */
static const int tab_id[2] = { 0, 2 };
static void widget_preview(cairo_t *cr, enum itype t, double x, double y, double w, double h) {
	int sw, sh; span_of(t, &sw, &sh);
	double ww = sw * U.cell_w, wh = sh * U.cell_h, k = fmin(w / ww, h / wh);
	struct hitem tmp = { 0, 0, 0, sw, sh, t, "", NULL };
	/* rendering a preview must not disturb the tap areas of the real widgets */
	static __typeof__(task_rows) tr; int ntr = n_task_rows;
	memcpy(tr, task_rows, sizeof tr);
	cairo_surface_t *cs = render_item(&tmp);
	memcpy(task_rows, tr, sizeof tr); n_task_rows = ntr;
	cairo_save(cr); cairo_translate(cr, x + (w - ww * k) / 2, y + (h - wh * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, cs, 0, 0); cairo_paint(cr); cairo_restore(cr);
	cairo_surface_destroy(cs);
}
static void drawer_build(void) {
	U.ndlist = 0;
	U.my_apps = U.dtab == 1;
	if (U.dtab != 2) for (int i = 0; i < n_apps; i++) if ((!U.my_apps || store_installed(apps[i]->id) || apps[i]->not_samsung)) U.dlist[U.ndlist++] = apps[i];
	int per = U.dtab == 2 ? U.wcols * U.wrows : U.dcols * U.drows, count = U.dtab == 2 ? N_WIDGETS : U.ndlist;
	U.dpages = (count + per - 1) / per; if (U.dpages < 1) U.dpages = 1; if (U.dpages > 16) U.dpages = 16;
	if (U.dpage >= U.dpages) U.dpage = 0;
	PAINT(U.drawer_top, U.drawer, G.W, TOP_H, 0, 0, {
		double tx = 20;
		for (int i = 0; i < n_tabs; i++) {
			int tw = text_w(tab_name[i], 19, 1) + 44;
			bool sel = tab_id[i] == U.dtab;
			tab_x[i] = tx;
			if (!tw_9(cr, sel ? "launcher/tw_tab_selected_bar_holo" : "launcher/tw_tab_unselected_bar_holo", tx, 4, tw, TOP_H - 4) && sel) {
				cairo_set_source_rgb(cr, HOLO); cairo_rectangle(cr, tx, TOP_H - 6, tw, 4); cairo_fill(cr);
			}
			text(cr, tab_name[i], 19, sel ? 2 : 1, tx, 16, tw, 1, 1, 1, 1, sel ? 1 : 0.7, true);
			tx += tw + 2;
			if (i < n_tabs - 1 && !tw_fill(cr, "launcher/tw_tab_divider_holo", tx - 2, 14, 1, TOP_H - 26)) {
				cairo_set_source_rgba(cr, 1, 1, 1, 0.3); cairo_rectangle(cr, tx - 2, 14, 1, TOP_H - 26); cairo_fill(cr);
			}
		}
		tab_x[n_tabs] = tx;
		/* right: the overflow menu of the P3110 apps screen (photo drawer-p2-menu) */
		if (!tw_fit(cr, "ics-framework/tw_ic_menu_moreoverflow_normal_holo_dark", G.W - 56, 10, 36, 36))
			tw_fit(cr, "ics-framework/ic_menu_moreoverflow_normal_holo_dark", G.W - 56, 10, 36, 36);
	});
	int h = G.H - BAR_H - U.dgrid_y - 30;
	for (int p = 0; p < 16; p++) {
		if (p >= U.dpages) { if (U.drawer_pages[p]) { wlr_scene_node_destroy(&U.drawer_pages[p]->node); U.drawer_pages[p] = NULL; } continue; }
		PAINT(U.drawer_pages[p], U.drawer, G.W, h, 0, 0, {
			if (U.dtab == 2) {
				double cw = (G.W - 40.0) / U.wcols, ch = (double)h / U.wrows;
				for (int k = 0; k < per; k++) {
					int i = p * per + k; if (i >= N_WIDGETS) break;
					double x = 20 + (k % U.wcols) * cw, y = (k / U.wcols) * ch;
					enum itype t = widget_order[i];
					/* 4.0.4: name and size above the preview, on the wallpaper */
					int sw, sh; span_of(t, &sw, &sh);
					text(cr, itype_title[t], 16, 1, x + 10, y + 4, cw - 20, 0, 1, 1, 1, 1, true);
					char lab[40]; snprintf(lab, sizeof lab, "%d x %d", sw, sh);
					text(cr, lab, 13, 1, x + 10, y + 24, cw - 20, 0, 1, 1, 1, 0.85, true);
					widget_preview(cr, t, x + 10, y + 46, cw - 20, ch - 56);
				}
			} else {
				for (int k = 0; k < per; k++) {
					int i = p * per + k; if (i >= U.ndlist) break;
					double x = 20 + (k % U.dcols) * U.dcell_w, y = (k / U.dcols) * U.dcell_h;
					paint_surface(cr, app_icon(U.dlist[i]), x + (U.dcell_w - ICON_D) / 2.0, y + 4, ICON_D);
					text(cr, U.dlist[i]->name, 15, 1, x + 2, y + ICON_D + 8, U.dcell_w - 4, 1, 1, 1, 1, 1, true);
				}
				if (U.ndlist == 0 && p == 0)
					text(cr, U.my_apps ? "Apps you install from the Store appear here" : "No apps", 18, 1, 0, h / 3.0, G.W, 1, 1, 1, 1, 0.8, true);
			}
		});
	}
	PAINT(U.drawer_dots, U.drawer, G.W, 24, 0, G.H - BAR_H - 28, { if (U.dpages > 1) dots(cr, G.W / 2.0, 12, U.dpages, U.dpage); });
}
static int drawer_hit(double x, double y) {
	if (y < U.dgrid_y) return -1;
	if (U.dtab == 2) {
		double cw = (G.W - 40.0) / U.wcols, ch = (double)(G.H - BAR_H - U.dgrid_y - 30) / U.wrows;
		int c = (x - 20) / cw, r = (y - U.dgrid_y) / ch;
		if (x < 20 || c >= U.wcols || r >= U.wrows) return -1;
		int i = U.dpage * U.wcols * U.wrows + r * U.wcols + c;
		return i < N_WIDGETS ? i : -1;
	}
	int c = (x - 20) / U.dcell_w, r = (y - U.dgrid_y) / U.dcell_h;
	if (x < 20 || c >= U.dcols || r >= U.drows) return -1;
	int i = U.dpage * U.dcols * U.drows + r * U.dcols + c;
	return i < U.ndlist ? i : -1;
}
static struct wlr_box drawer_icon_box(int i) {
	if (U.dtab == 2) {
		int per = U.wcols * U.wrows, k = i % per;
		double cw = (G.W - 40.0) / U.wcols, ch = (double)(G.H - BAR_H - U.dgrid_y - 30) / U.wrows;
		return (struct wlr_box){ 20 + (k % U.wcols) * cw + 10, U.dgrid_y + (k / U.wcols) * ch + 6, cw - 20, ch - 40 };
	}
	int per = U.dcols * U.drows, k = i % per;
	return (struct wlr_box){ 20 + (k % U.dcols) * U.dcell_w + (U.dcell_w - ICON_D) / 2, U.dgrid_y + (k / U.dcols) * U.dcell_h + 4, ICON_D, ICON_D };
}

/* ================================================================== system bar */
static int bar_btn_x[5];
static bool bar_bt_on, bar_muted;
/* TouchWiz UX system bar (SystemUI of the Galaxy Tab 10.1): back, home, recent, capture, the ^ tray handle in the
 * middle, notifications + time with a small AM/PM + wifi + battery on the right */
/* the right end of the TouchWiz UX bar (battery, Wi-Fi, BT, silent, time, notifications); the lock screen's bar
 * uses this same drawing, so both look alike; returns where the icons end */
static double bar_status_ux(cairo_t *cr, int W) {
	/* right side, from the edge inwards: battery, wifi, AM/PM, time, notifications */
	double sx = W - 10;
	int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
	char st[32] = ""; read_str("/sys/class/power_supply/battery/status", st, sizeof st);
	bool chg = !strcmp(st, "Charging");
	if (cap >= 0) {
		static const int lv[] = { 0, 15, 28, 43, 57, 71, 85, 100 };
		int l = 0; for (int i = 0; i < 8; i++) if (cap >= lv[i]) l = lv[i];
		char n[96]; if (!strcmp(st, "Full")) snprintf(n, sizeof n, "ics-systemui/stat_sys_battery_full");
		else snprintf(n, sizeof n, "ics-systemui/stat_sys_battery_%s%d", chg ? "charge_anim" : "", l);
		if (tw_put(cr, n, sx - 16, 12)) sx -= 22;
	}
	int q = wifi_quality();
	if (q >= 0) {
		int bars = q > 55 ? 4 : q > 40 ? 3 : q > 25 ? 2 : q > 10 ? 1 : 0;
		char n[96]; snprintf(n, sizeof n, "ics-systemui/stat_sys_wifi_signal_%d_fully", bars);
		if (tw_put(cr, n, sx - 26, 12) || (snprintf(n, sizeof n, "ics-systemui/stat_sys_wifi_signal_%d", bars), tw_put(cr, n, sx - 26, 12))) sx -= 30;
	}
	if (bar_bt_on && tw_put(cr, "ics-systemui/stat_sys_data_bluetooth", sx - 24, 12)) sx -= 28;
	if (bar_muted && tw_put(cr, "ics-systemui/stat_sys_ringer_silent", sx - 24, 12)) sx -= 28;
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char tb[16]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
	if (!clock24()) { int aw = text(cr, tm.tm_hour < 12 ? "AM" : "PM", 14, 1, sx - 2, 20, 0, 2, 1, 1, 1, 1, false); sx -= aw + 5; }
	int tw = text(cr, tb[0] == ' ' ? tb + 1 : tb, 30, 0, sx, 4, 0, 2, 1, 1, 1, 1, false);
	sx -= tw + 12;
	for (int i = 0; i < n_notifs && i < 4; i++) {
		if (notifs[i].img) paint_surface(cr, notifs[i].img, sx - 26, 12, 24);
		else if (!tw_put(cr, "ics-systemui/stat_notify_more", sx - 24, 12)) { cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); cairo_arc(cr, sx - 13, 24, 6, 0, 2 * M_PI); cairo_fill(cr); }
		sx -= 30;
	}
	return sx;
}
static bool draw_bar_ux(void) {
	if (!tw_img("ics-systemui/tw_ic_sysbar_back_normal")) return false;
	int x0 = 36, step = 74;
	for (int i = 0; i < 4; i++) bar_btn_x[i] = x0 + i * step;
	bar_btn_x[4] = G.W / 2 > x0 + 4 * step + 30 ? G.W / 2 : x0 + 4 * step + 30;
	PAINT(U.bar, G.t_ui, G.W, BAR_H, 0, G.H - BAR_H, {
		cairo_surface_t *tile = tw_img("ics-systemui/status_bar_bg_tile");
		if (tile) { cairo_set_source_surface(cr, tile, 0, 0); cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_REPEAT); cairo_paint(cr); }
		else { cairo_set_source_rgb(cr, 0.05, 0.05, 0.05); cairo_paint(cr); }
		bool pr[5] = { 0 };
		if (g.kind == T_BAR && g.bar_btn >= 0 && g.bar_btn < 5 && !g.moved) pr[g.bar_btn] = true;
		const char *nm[4] = { "back", "home", "recent", "capture" };
		for (int i = 0; i < 4; i++) {
			char n[96]; snprintf(n, sizeof n, "ics-systemui/tw_ic_sysbar_%s_%s", nm[i], pr[i] ? "press" : "normal");
			if (i == 0 && osk_visible()) snprintf(n, sizeof n, "ics-systemui/tw_ic_sysbar_back_ime_%s", pr[i] ? "press" : "default");
			if (!tw_put(cr, n, bar_btn_x[i] - 28, 0)) { cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); glyph(cr, i == 3 ? "shot" : nm[i], bar_btn_x[i], BAR_H / 2.0, 32); }
		}
		const char *hn = pr[4] || U.ov == OV_TRAY ? "ics-systemui/traybar_handler_pressd" : "ics-systemui/traybar_handler_normal";
		if (!tw_put(cr, hn, bar_btn_x[4] - 16, 8)) { cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); glyph(cr, "caret", bar_btn_x[4], BAR_H / 2.0, 30); }
		bar_floats_collect();
		for (int i = 0; i < n_bar_float; i++) {
			bar_float_x[i] = bar_btn_x[4] + 64 + i * 48;
			struct view *fv = bar_float_v[i];
			bool fp = g.kind == T_BAR && g.bar_btn == 10 + i && !g.moved;
			if (fp) { cairo_set_source_rgba(cr, HOLO, 0.4); cairo_arc(cr, bar_float_x[i], BAR_H / 2.0, 22, 0, 2 * M_PI); cairo_fill(cr); }
			if (fv->app) paint_surface(cr, app_icon(fv->app), bar_float_x[i] - 16, BAR_H / 2.0 - 18, 32);
			else { cairo_set_source_rgba(cr, 1, 1, 1, 0.8); cairo_rectangle(cr, bar_float_x[i] - 12, BAR_H / 2.0 - 12, 24, 20); cairo_stroke(cr); }
			cairo_set_source_rgba(cr, HOLO, 1); cairo_rectangle(cr, bar_float_x[i] - 10, BAR_H - 6, 20, 3); cairo_fill(cr);
		}
		double sx = bar_status_ux(cr, G.W);
		if (osk_visible()) tw_put(cr, "ics-systemui/ic_sysbar_ime_default", sx - 32, 10);   /* keyboard in use (photos) */
	});
	return true;
}
/* the system bar while the screen is locked (Android 4 tablet, from the user's photos): no navigation keys and no
 * clock; the keyboard-hide arrow on the left while the password keyboard is up; notifications, the network state and
 * the battery on the right */
/* clock, battery, Wi-Fi, Bluetooth, silent, notification icons: the right end of the system bar; the lock screen's
 * bar uses the same (it said "No Internet connection" whenever the Wi-Fi driver was not up yet when it was drawn) */
static void bar_status(cairo_t *cr, int w) {
	/* clock + status */
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char tb[16]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
	int tw = text(cr, tb[0] == ' ' ? tb + 1 : tb, 26, 1, w - 14, 9, 0, 2, 1, 1, 1, 1, false);
	double sx = w - 22 - tw;
	int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
	char st[32] = ""; read_str("/sys/class/power_supply/battery/status", st, sizeof st);
	bool chg = !strcmp(st, "Charging") || !strcmp(st, "Full");
	if (cap >= 0) {
		static const int lv[] = { 4, 10, 20, 34, 49, 64, 79, 94, 100 };
		int l = 4; for (int i = 0; i < 9; i++) if (cap >= lv[i]) l = lv[i];
		char nm[80]; snprintf(nm, sizeof nm, "systemui/tw_stat_sys_battery_%s%d", chg ? "charge_" : "", l);
		if (tw_put(cr, nm, sx - 21, 12)) sx -= 27;
		else {
			double bx = sx - 12, by = 12;
			cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); cairo_set_line_width(cr, 1.5);
			cairo_rectangle(cr, bx, by + 3, 12, 22); cairo_stroke(cr); cairo_rectangle(cr, bx + 3.5, by, 5, 3); cairo_fill(cr);
			double fh = 20 * cap / 100.0;
			if (chg) cairo_set_source_rgb(cr, TW_GREEN); else if (cap <= 15) cairo_set_source_rgb(cr, 0.95, 0.2, 0.15); else cairo_set_source_rgb(cr, 0.2, 0.71, 0.9);
			cairo_rectangle(cr, bx + 1.5, by + 4 + 20 - fh, 9, fh); cairo_fill(cr);
			sx = bx - 10;
		}
	}
	int q = wifi_quality();
	if (q >= 0) {
		int bars = q > 55 ? 4 : q > 40 ? 3 : q > 25 ? 2 : q > 10 ? 1 : 0;
		char nm[80]; snprintf(nm, sizeof nm, "systemui/stat_sys_wifi_signal_%d", bars);
		if (tw_put(cr, nm, sx - 27, 12)) sx -= 31;
		else {
			double x = sx - 22, y = 34;
			cairo_move_to(cr, x, y); cairo_line_to(cr, x + 22, y); cairo_line_to(cr, x + 11, y - 22); cairo_close_path(cr);
			cairo_set_source_rgba(cr, 0.8, 0.8, 0.8, 0.3); cairo_fill(cr);
			double f = bars / 4.0;
			cairo_move_to(cr, x + 11 - 11 * f, y); cairo_line_to(cr, x + 11 + 11 * f, y); cairo_line_to(cr, x + 11, y - 22 * f); cairo_close_path(cr);
			cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_fill(cr);
			sx = x - 10;
		}
	}
	if (bar_bt_on && tw_put(cr, "systemui/stat_sys_data_bluetooth", sx - 24, 12)) sx -= 28;
	if (bar_muted && tw_put(cr, "systemui/stat_sys_ringer_silent", sx - 24, 12)) sx -= 28;
	/* notification icons */
	for (int i = 0; i < n_notifs && i < 4; i++) {
		if (notifs[i].img) paint_surface(cr, notifs[i].img, sx - 30, 11, 26);
		else if (!tw_fit(cr, "systemui/stat_notify_more", sx - 30, 11, 26, 26)) { cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); cairo_arc(cr, sx - 17, 24, 7, 0, 2 * M_PI); cairo_fill(cr); }
		sx -= 32;
	}
}
void ui_lock_bar(cairo_t *cr, int w, bool ime) {
	cairo_save(cr);
	cairo_rectangle(cr, 0, 0, w, BAR_H); cairo_clip(cr);
	bool ux = tw_img("ics-systemui/tw_ic_sysbar_back_normal") != NULL;
	if (ux || !tw_fill(cr, wide() ? "systemui/tw_navigationbar_bg_land" : "systemui/tw_navigationbar_bg", 0, 0, w, BAR_H)) {
		cairo_surface_t *tile = tw_img("ics-systemui/status_bar_bg_tile");
		if (tile) { cairo_set_source_surface(cr, tile, 0, 0); cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_REPEAT); cairo_paint(cr); }
		else { cairo_set_source_rgb(cr, 0.05, 0.05, 0.05); cairo_paint(cr); }
	}
	if (ime && !tw_put(cr, "ics-systemui/ic_sysbar_back_ime_default", 0, 0)) { cairo_set_source_rgb(cr, 0.8, 0.8, 0.8); glyph(cr, "caret", 36, BAR_H / 2.0, 26); }
	if (ux) bar_status_ux(cr, w);   /* the same right end as after unlocking */
	else bar_status(cr, w);
	cairo_restore(cr);
}
static void draw_bar(void) {
	if (draw_bar_ux()) return;
	int x0 = 40, step = 80;
	for (int i = 0; i < 4; i++) bar_btn_x[i] = x0 + i * step;
	bar_btn_x[4] = G.W >= 700 ? G.W / 2 : 380;
	PAINT(U.bar, G.t_ui, G.W, BAR_H, 0, G.H - BAR_H, {
		if (!tw_fill(cr, wide() ? "systemui/tw_navigationbar_bg_land" : "systemui/tw_navigationbar_bg", 0, 0, G.W, BAR_H)) {
			cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, BAR_H);
			cairo_pattern_add_color_stop_rgb(p, 0, 0.17, 0.17, 0.17); cairo_pattern_add_color_stop_rgb(p, 1, 0.03, 0.03, 0.03);
			cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.12); cairo_rectangle(cr, 0, 0, G.W, 1); cairo_fill(cr);
		}
		bool pressed[5] = { 0 };
		if (g.kind == T_BAR && g.bar_btn >= 0 && g.bar_btn < 5 && !g.moved) pressed[g.bar_btn] = true;
		const char *img[5] = { "back", "home", "recent", NULL, NULL };
		const char *gs[5] = { "back", "home", "recent", "shot", "caret" };
		for (int i = 0; i < 5; i++) {
			char nm[96]; bool done = false;
			if (img[i]) { snprintf(nm, sizeof nm, "systemui/tw_navigationbar_%s_%s", img[i], pressed[i] ? "pressed" : "normal"); done = tw_put(cr, nm, bar_btn_x[i] - 40, 0); }
			else if (i == 3) done = tw_fit(cr, "settings/assistant_menu_icon_screen_capture", bar_btn_x[i] - 16, 8, 32, 32);
			else { snprintf(nm, sizeof nm, "systemui/miniapp_traybar_handler_%s", pressed[i] || U.ov == OV_TRAY ? "pressd" : "normal");
				cairo_surface_t *hs = tw_img(nm); if (hs) { tw_put(cr, nm, bar_btn_x[i] - cairo_image_surface_get_width(hs) / 2.0, 0); done = true; } }
			if (done && pressed[i] && !img[i]) {
				cairo_pattern_t *gl = cairo_pattern_create_radial(bar_btn_x[i], BAR_H / 2.0, 2, bar_btn_x[i], BAR_H / 2.0, 30);
				cairo_pattern_add_color_stop_rgba(gl, 0, HOLO, 0.6); cairo_pattern_add_color_stop_rgba(gl, 1, HOLO, 0);
				cairo_set_source(cr, gl); cairo_paint(cr); cairo_pattern_destroy(gl);
			}
			if (done) continue;
			if (pressed[i]) {
				cairo_pattern_t *gl = cairo_pattern_create_radial(bar_btn_x[i], BAR_H / 2.0, 2, bar_btn_x[i], BAR_H / 2.0, 34);
				cairo_pattern_add_color_stop_rgba(gl, 0, HOLO, 0.7); cairo_pattern_add_color_stop_rgba(gl, 1, HOLO, 0);
				cairo_set_source(cr, gl); cairo_paint(cr); cairo_pattern_destroy(gl);
			}
			cairo_set_source_rgb(cr, 0.82, 0.82, 0.82);
			glyph(cr, gs[i], bar_btn_x[i], BAR_H / 2.0, i == 4 ? 30 : 34);
		}
		bar_status(cr, G.W);
	});
}
static void battery_watch(void) {
	static char last[32]; static int warned = 100;
	char st[32] = ""; read_str("/sys/class/power_supply/battery/status", st, sizeof st);
	int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
	bool chg = !strcmp(st, "Charging") || !strcmp(st, "Full");
	if (last[0] && strcmp(last, st)) {
		bool was = !strcmp(last, "Charging") || !strcmp(last, "Full");
		if (chg && !was) { sound_play("charger"); ui_toast("Charging"); }
	}
	snprintf(last, sizeof last, "%s", st);
	if (!chg && cap >= 0 && cap <= 15 && cap < warned - 4) { warned = cap; sound_play("lowbattery"); ui_toast("Battery low - connect the charger"); }
	if (chg) warned = 100;
}
void ui_status_update(void) {
	if (!G.W) return;
	draw_bar();
	if (lock_active()) lock_bar_update();   /* the lock screen's bar shows the same, live */
	battery_watch();
	run_cmd("nmcli -t -f ACTIVE,SSID dev wifi 2>/dev/null", wifi_name_done, NULL);
	/* widgets on the visible home page that show the time: only when the minute changed */
	static int last_min = -1;
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	if (tm.tm_min != last_min) { last_min = tm.tm_min; redraw_type(IT_CLOCK); redraw_type(IT_WEATHER); redraw_type(IT_WORLDCLOCK); if (tm.tm_min == 0) redraw_type(IT_CALENDAR); }
	redraw_type(IT_SYSINFO);
}

/* ================================================================== toast + ticker */
static int toast_off(void *d) { if (U.toast) wlr_scene_node_set_enabled(&U.toast->node, false); return 0; }
void ui_toast(const char *msg) {
	int w = text_w(msg, 16, 1) + 40, h = 42;
	PAINT(U.toast, G.t_ui, w, h, (G.W - w) / 2, G.H - BAR_H - h - 30, {
		if (!tw_9(cr, "framework/tw_toast_frame_holo", 0, 0, w, h)) {
			rrect(cr, 0, 0, w, h, 6); cairo_set_source_rgba(cr, 0.15, 0.15, 0.15, 0.92); cairo_fill_preserve(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.2); cairo_set_line_width(cr, 1); cairo_stroke(cr);
		}
		text(cr, msg, 16, 1, 20, 10, 0, 0, 1, 1, 1, 1, false);
	});
	wlr_scene_node_set_enabled(&U.toast->node, true);
	wlr_scene_node_raise_to_top(&U.toast->node);
	if (!U.toast_timer) U.toast_timer = wl_event_loop_add_timer(G.loop, toast_off, NULL);
	wl_event_source_timer_update(U.toast_timer, 2200);
}
static int ticker_off(void *d) { if (U.ticker) wlr_scene_node_set_enabled(&U.ticker->node, false); return 0; }
static void show_ticker(struct notif *n) {
	int w = G.W / 2 - 60, h = BAR_H;
	char msg[600]; snprintf(msg, sizeof msg, "%s%s%s", n->summary, n->body[0] ? "  " : "", n->body);
	for (char *p = msg; *p; p++) if (*p == '\n') *p = ' ';
	PAINT(U.ticker, G.t_ui, w, h, G.W - w, G.H - BAR_H, {
		cairo_set_source_rgb(cr, 0.05, 0.05, 0.05); cairo_paint(cr);
		if (n->img) paint_surface(cr, n->img, 10, 8, 32);
		text(cr, msg, 17, 1, 52, 13, w - 60, 0, 1, 1, 1, 1, false);
	});
	wlr_scene_node_set_enabled(&U.ticker->node, true);
	if (!U.ticker_timer) U.ticker_timer = wl_event_loop_add_timer(G.loop, ticker_off, NULL);
	wl_event_source_timer_update(U.ticker_timer, 4500);
}

/* ================================================================== notification + quick settings panel */
static void panel_draw(void);
static double last_seen_notif;
void ui_notify_event(void) {
	if (n_notifs && notifs[0].t > last_seen_notif) { last_seen_notif = notifs[0].t; show_ticker(&notifs[0]); if (!notifs[0].quiet) sound_play("notify"); }
	draw_bar(); lock_notify_changed();
	if (U.ov == OV_PANEL) panel_draw();
	schedule_frame();
}

static const char *toggle_name[5] = { "Wi-Fi", "Bluetooth", "Sound", "Screen rotation", "Keyboard" };
static const char *toggle_glyph[5] = { "wifi", "bt", "sound", "rotate", "kbd" };
#define TOG_H 112
/* Galaxy Tab 10.1 (TouchWiz UX) panel, as in the video: a card above the clock with the big time + date and a
 * close button, Wi-Fi name and battery, a row of quick settings with green bars, brightness, Settings,
 * then the notifications */
/* the app that plays sound: a row at the top of the notifications (picture, app, title, Previous / Play-Pause / Next) */
#define MEDIA_H 64
static void media_row(cairo_t *cr, int y, int w) {
	cairo_set_source_rgba(cr, 1, 1, 1, 0.05); cairo_rectangle(cr, 0, y, w, MEDIA_H); cairo_fill(cr);
	cairo_surface_t *art = MEDIA.art[0] ? image_load(MEDIA.art, 48, 48, true) : NULL;
	if (art) { paint_surface(cr, art, 12, y + 8, 48); cairo_surface_destroy(art); }
	else if (!tw_fit(cr, "ics-framework/keyguard_controller_thumb_01", 12, y + 8, 48, 48)) { cairo_set_source_rgba(cr, 1, 1, 1, 0.15); cairo_rectangle(cr, 12, y + 8, 48, 48); cairo_fill(cr); }
	int bx = w - 3 * 52 - 8;
	text(cr, MEDIA.title, 16, 2, 70, y + 8, bx - 78, 0, 1, 1, 1, 1, false);
	char sub[300]; snprintf(sub, sizeof sub, "%s%s%s", MEDIA.app, MEDIA.artist[0] ? " - " : "", MEDIA.artist);
	text(cr, sub, 13, 1, 70, y + 34, bx - 78, 0, 0.7, 0.7, 0.7, 1, false);
	const char *ic[3] = { "ics-framework/ic_media_previous", MEDIA.state == 1 ? "ics-framework/ic_media_pause" : "ics-framework/ic_media_play", "ics-framework/ic_media_next" };
	for (int i = 0; i < 3; i++) {
		bool en = i == 1 || (i == 0 ? MEDIA.prev : MEDIA.next);
		cairo_push_group(cr);
		if (!tw_fit(cr, ic[i], bx + i * 52 + 4, y + 10, 44, 44)) { cairo_set_source_rgb(cr, 1, 1, 1); cairo_arc(cr, bx + i * 52 + 26, y + 32, 12, 0, 2 * M_PI); cairo_fill(cr); }
		cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, en ? 1 : 0.3);
	}
	cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_rectangle(cr, 12, y + MEDIA_H - 1, w - 24, 1); cairo_fill(cr);
}
static bool panel_draw_ux(void) {
	if (!tw_img("ics-systemui/tw_quick_panel_icon_wifi_on")) return false;
	int w = U.panel_w, h = U.panel_h;
	int nshow = n_notifs > 4 ? 4 : n_notifs;
	int hh = 104, sh = 36, th = 100, bh = 56, seth = 48, nh = 36 + (nshow ? nshow * 64 : 50);
	int ch = hh + sh + th + bh + seth + nh;
	if (ch > h - 8) ch = h - 8;
	int y0 = h - ch;
	U.card_y = y0; U.toggles_y = y0 + hh + sh; U.bri_y = U.toggles_y + th; U.settings_y = U.bri_y + bh; U.notif_y = U.settings_y + seth;
	U.panel_ux = true;
	PAINT(U.panel, G.t_ui, w, h, U.panel_x, 0, {
		cairo_rectangle(cr, 0, y0, w, ch); cairo_set_source_rgba(cr, 0.07, 0.08, 0.09, 0.97); cairo_fill(cr);
		/* header */
		if (!tw_9(cr, "ics-systemui/notify_panel_clock_bg_normal", 0, y0, w, hh)) {
			cairo_pattern_t *p = cairo_pattern_create_linear(0, y0, 0, y0 + hh);
			cairo_pattern_add_color_stop_rgb(p, 0, 0.22, 0.47, 0.58); cairo_pattern_add_color_stop_rgb(p, 1, 0.10, 0.27, 0.36);
			cairo_rectangle(cr, 0, y0, w, hh); cairo_set_source(cr, p); cairo_fill(cr); cairo_pattern_destroy(p);
		}
		time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
		char tb[16], db[64]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm); strftime(db, sizeof db, "%A, %B %e, %Y", &tm);
		int tw = text(cr, tb[0] == ' ' ? tb + 1 : tb, 52, 1, 22, y0 + 8, 0, 0, 1, 1, 1, 1, false);
		if (!clock24()) text(cr, tm.tm_hour < 12 ? "AM" : "PM", 24, 1, 28 + tw, y0 + 32, 0, 0, 1, 1, 1, 1, false);
		text(cr, db, 16, 1, 24, y0 + 72, w - 80, 0, 1, 1, 1, 1, false);
		if (!tw_put(cr, "ics-systemui/tw_quick_panel_notification_panel_close_normal", w - 52, y0 + 10)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "close", w - 30, y0 + 30, 28); }
		/* Wi-Fi + battery */
		int sy = y0 + hh;
		cairo_rectangle(cr, 0, sy, w, sh); cairo_set_source_rgb(cr, 0.12, 0.13, 0.14); cairo_fill(cr);
		tw_put(cr, "ics-systemui/stat_sys_wifi_signal_4_fully", 14, sy + 6);
		text(cr, wifi_name[0] ? wifi_name : "Not connected", 16, 1, 46, sy + 8, w - 170, 0, 1, 1, 1, 1, false);
		int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
		if (cap >= 0) {
			char b[16]; snprintf(b, sizeof b, "%d%%", cap);
			int bw = text(cr, b, 16, 1, w - 14, sy + 8, 0, 2, 1, 1, 1, 1, false);
			static const int lv[] = { 0, 15, 28, 43, 57, 71, 85, 100 }; int l = 0; for (int i = 0; i < 8; i++) if (cap >= lv[i]) l = lv[i];
			char n[80]; snprintf(n, sizeof n, "ics-systemui/stat_sys_battery_%d", l); tw_put(cr, n, w - 22 - bw - 16, sy + 6);
		}
		/* quick settings */
		/* 4.0.4 quick panel order: Wi-Fi, GPS, Sound, Screen rotation, Bluetooth */
		bool on[5] = { U.wifi, U.gps, !U.mute, G.rotation == 0 || G.rotation == 180, U.bt };
		const char *ic[5][2] = { { "wifi_on", "wifi_off" }, { "gps_on", "gps_off" }, { "silent_off", "silent_on" }, { "rotation_on", "rotation_off" }, { "bluetooth_on", "bluetooth_off" } };
		const char *lab[5] = { "Wi-Fi", "GPS", on[2] ? "Sound" : "Mute", "Screen\nrotation", "Bluetooth" };
		double tw5 = w / 5.0, ty = U.toggles_y;
		cairo_rectangle(cr, 0, ty, w, th); cairo_set_source_rgb(cr, 0.16, 0.17, 0.18); cairo_fill(cr);
		for (int i = 0; i < 5; i++) {
			double x = i * tw5;
			bool pr = g.kind == T_PANEL && g.hit == i && !g.moved;
			if (pr) { cairo_rectangle(cr, x, ty, tw5, th); cairo_set_source_rgba(cr, 0.2, 0.6, 0.85, 0.35); cairo_fill(cr); }
			if (i) { cairo_rectangle(cr, x, ty + 8, 1, th - 16); cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_fill(cr); }
			char n[96]; bool img = false;
			if (ic[i][0]) { snprintf(n, sizeof n, "ics-systemui/tw_quick_panel_icon_%s", ic[i][on[i] ? 0 : 1]); img = tw_fit(cr, n, x + 4, ty + 6, tw5 - 8, 44); }
			if (!img) { if (on[i]) cairo_set_source_rgb(cr, 0.35, 0.85, 0.15); else cairo_set_source_rgb(cr, 0.55, 0.58, 0.6); glyph(cr, toggle_glyph[i], x + tw5 / 2, ty + 28, 36); }
			text(cr, lab[i], 12.5, 1, x + 2, ty + 52, tw5 - 4, 1, 1, 1, 1, 1, false);
			if (!tw_9(cr, on[i] ? "ics-systemui/tw_quick_panel_on" : "ics-systemui/tw_quick_panel_off", x + 8, ty + th - 10, tw5 - 16, 5)) {
				if (on[i]) cairo_set_source_rgb(cr, 0.35, 0.85, 0.15); else cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
				cairo_rectangle(cr, x + 8, ty + th - 10, tw5 - 16, 4); cairo_fill(cr);
			}
		}
		/* brightness: thin blue bar */
		double by = U.bri_y + bh / 2.0;
		if (!tw_fit(cr, "ics-systemui/tw_quickpanel_icon_brightness", 10, by - 22, 44, 44)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "sun", 32, by, 30); }
		double sx0 = 76, sx1 = w - 26, kx = sx0 + (sx1 - sx0) * U.brightness;
		cairo_set_source_rgb(cr, 0.28, 0.29, 0.30); cairo_rectangle(cr, sx0, by - 2, sx1 - sx0, 4); cairo_fill(cr);
		cairo_set_source_rgb(cr, 0.16, 0.62, 0.86); cairo_rectangle(cr, sx0, by - 2, kx - sx0, 4); cairo_fill(cr);
		cairo_arc(cr, kx, by, 9, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.25, 0.70, 0.93); cairo_fill(cr);
		cairo_arc(cr, kx, by, 4, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.85, 0.95, 1); cairo_fill(cr);
		/* settings */
		cairo_rectangle(cr, 0, U.settings_y, w, 1); cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_fill(cr);
		if (!tw_fit(cr, "ics-systemui/tw_quickpanel_icon_settings", 10, U.settings_y + 4, 40, 40)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "gear", 30, U.settings_y + 24, 30); }
		text(cr, "Settings", 19, 1, 60, U.settings_y + 12, 0, 0, 1, 1, 1, 1, false);
		/* notifications */
		int y = U.notif_y;
		cairo_rectangle(cr, 0, y, w, 34); cairo_set_source_rgb(cr, 0.20, 0.21, 0.22); cairo_fill(cr);
		text(cr, "Notifications", 15, 2, 16, y + 8, 0, 0, 1, 1, 1, 1, false);
		if (n_notifs) {
			if (!tw_9(cr, "ics-systemui/tw_quick_panel_clearbtn_normal", w - 92, y + 3, 80, 28)) { rrect(cr, w - 92, y + 3, 80, 28, 3); cairo_set_source_rgb(cr, 0.3, 0.3, 0.3); cairo_fill(cr); }
			text(cr, "Clear", 14, 1, w - 92, y + 8, 80, 1, 1, 1, 1, 1, false);
		}
		y += 36;
		if (MEDIA.on) { media_row(cr, y, w); y += MEDIA_H; }
		if (!n_notifs && !MEDIA.on) text(cr, "No notifications", 15, 1, 0, y + 14, w, 1, 0.6, 0.6, 0.6, 1, false);
		for (int i = 0; i < nshow && y + 64 <= h; i++) {
			struct notif *n = &notifs[i];
			bool sw_ = i == nsw_i; if (sw_) cairo_push_group(cr);   /* a notification being swiped away */
			if (n->img) paint_surface(cr, n->img, 14, y + 10, 40);
			text(cr, n->summary, 16, 2, 66, y + 8, w - 140, 0, 1, 1, 1, 1, false);
			text(cr, n->body, 14, 1, 66, y + 32, w - 86, 0, 0.75, 0.75, 0.75, 1, false);
			int mins = (now_ms() - n->t) / 60000;
			char ago[24]; if (mins < 1) snprintf(ago, sizeof ago, "now"); else if (mins < 60) snprintf(ago, sizeof ago, "%d min", mins); else snprintf(ago, sizeof ago, "%d h", mins / 60);
			text(cr, ago, 12, 1, w - 14, y + 10, 0, 2, 0.6, 0.6, 0.6, 1, false);
			cairo_rectangle(cr, 10, y + 63, w - 20, 1); cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_fill(cr);
			if (sw_) { cairo_pattern_t *gp = cairo_pop_group(cr); cairo_save(cr); cairo_translate(cr, nsw_dx, 0); cairo_set_source(cr, gp);
				cairo_paint_with_alpha(cr, fmax(0.15, 1 - fabs(nsw_dx) / w)); cairo_restore(cr); cairo_pattern_destroy(gp); }
			y += 64;
		}
	});
	return true;
}
static void panel_draw(void) {
	if (panel_draw_ux()) return;
	U.panel_ux = false; U.card_y = 0;
	int w = U.panel_w, h = U.panel_h;
	U.toggles_y = 96; U.bri_y = U.toggles_y + TOG_H + 6; U.settings_y = U.bri_y + 60; U.notif_y = U.settings_y;
	PAINT(U.panel, G.t_ui, w, h, U.panel_x, 0, {
		if (!tw_9pad(cr, "ics-systemui/tw_quick_panel_notification_panel_bg", 0, 0, w, h) && !tw_9pad(cr, "systemui/notification_panel_bg", 0, 0, w, h)) {
			cairo_set_source_rgba(cr, 0.07, 0.07, 0.07, 0.97); cairo_paint(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.15); cairo_rectangle(cr, 0, 0, 1.5, h); cairo_fill(cr);
		}

		time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
		char tb[16], db[64]; strftime(tb, sizeof tb, clock24() ? "%H:%M" : "%l:%M", &tm);
		strftime(db, sizeof db, "%A\n%e %B %Y", &tm);
		int tw = text_f(cr, CLOCKFONT " Light", tb[0] == ' ' ? tb + 1 : tb, 58, 20, 8, 0, 1, 1, 1, 1, false);
		text(cr, db, 15, 1, 32 + tw, 22, 0, 0, 0.85, 0.85, 0.85, 1, false);
		char st[96]; int cap = read_int("/sys/class/power_supply/battery/capacity", -1);
		if (cap >= 0) snprintf(st, sizeof st, "%s  ·  %d%%", wifi_name[0] ? wifi_name : "Not connected", cap);
		else snprintf(st, sizeof st, "%s", wifi_name[0] ? wifi_name : "Not connected");
		text(cr, st, 13, 1, 22, 72, w - 110, 0, 0.7, 0.7, 0.7, 1, false);
		if (!tw_tint(cr, "systemui/ic_notify_settings_normal", w - 52, 30, 1, 1, 1, 0.9)) { cairo_set_source_rgb(cr, 1, 1, 1); glyph(cr, "gear", w - 35, 47, 32); }
		/* quick setting buttons */
		bool on[5] = { U.wifi, U.bt, !U.mute, G.rotation == 0 || G.rotation == 180, U.kb };
		const char *ic[5][2] = { { "wifi_on", "wifi_off" }, { "bluetooth_on", "bluetooth_off" }, { "silent_off", "mute_on" }, { "rotation_on", "rotation_off" }, { NULL, NULL } };
		double tw5 = w / 5.0, ty = U.toggles_y;
		for (int i = 0; i < 5; i++) {
			double x = i * tw5;
			bool pr = g.kind == T_PANEL && g.hit == i && !g.moved;
			bool light = tw_np("systemui/tw_quick_panel_quick_setting_button_bg_normal") != NULL && !tw_img("ics-systemui/tw_quick_panel_quick_setting_button_bg_normal");
			if (!tw_9(cr, pr ? "systemui/tw_quick_panel_quick_setting_button_bg_pressed" : "systemui/tw_quick_panel_quick_setting_button_bg_normal", x, ty, tw5, TOG_H)) {
				cairo_set_source_rgb(cr, pr ? 0.25 : 0.16, pr ? 0.25 : 0.16, pr ? 0.27 : 0.17); cairo_rectangle(cr, x, ty, tw5, TOG_H); cairo_fill(cr);
			}
			if (i && !tw_fill(cr, "systemui/quick_setting_button_divider_bg", x - 1, ty, 2, TOG_H)) { cairo_set_source_rgb(cr, 0.05, 0.05, 0.05); cairo_rectangle(cr, x - 1, ty, 2, TOG_H); cairo_fill(cr); }
			char nm[96]; bool img = false;
			if (ic[i][0]) { snprintf(nm, sizeof nm, "systemui/tw_quick_panel_icon_%s", on[i] || i == 2 ? ic[i][on[i] ? 0 : 1] : ic[i][1]); img = tw_fit(cr, nm, x + tw5 / 2 - 26, ty + 10, 52, 52); }
			if (!img) {
				if (on[i]) cairo_set_source_rgb(cr, 0.25, 0.92, 0.12); else cairo_set_source_rgb(cr, 0.45, 0.5, 0.55);
				glyph(cr, toggle_glyph[i], x + tw5 / 2, ty + 36, 40);
			}
			const char *lab = i == 2 ? (on[2] ? "Sound" : "Mute") : i == 3 ? (on[3] ? "Landscape" : "Portrait") : toggle_name[i];
			if (light) text(cr, lab, 12.5, 1, x + 2, ty + 66, tw5 - 4, 1, 0.2, 0.2, 0.2, 1, false);
			else text(cr, lab, 12.5, 1, x + 2, ty + 66, tw5 - 4, 1, 1, 1, 1, 1, false);
			if (!tw_9(cr, on[i] ? "systemui/tw_quick_panel_on" : "systemui/tw_quick_panel_off", x + 10, ty + TOG_H - 14, tw5 - 20, 6)) {
				if (on[i]) cairo_set_source_rgb(cr, 0.25, 0.85, 0.12); else cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
				cairo_rectangle(cr, x + 10, ty + TOG_H - 13, tw5 - 20, 4); cairo_fill(cr);
			}
		}
		/* brightness */
		double by = U.bri_y + 30;
		if (!tw_tint(cr, "systemui/ic_qs_brightness_auto_off", 14, U.bri_y + 7, 1, 1, 1, 0.85)) { cairo_set_source_rgb(cr, 0.85, 0.85, 0.85); glyph(cr, "sun", 36, by, 34); }
		double sx0 = 76, sx1 = w - 30, kx = sx0 + (sx1 - sx0) * U.brightness;
		if (!tw_9(cr, "twframework/progress_slider_bar_bg", sx0, by - 10, sx1 - sx0, 21)) {
			cairo_set_line_width(cr, 6); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_source_rgb(cr, 0.3, 0.3, 0.3); line(cr, sx0, by, sx1, by);
		}
		if (!tw_9(cr, "twframework/progress_slider_bar", sx0, by - 10, kx - sx0, 21)) {
			cairo_set_line_width(cr, 6); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_source_rgb(cr, 0.2, 0.62, 0.2); line(cr, sx0, by, kx, by);
		}
		if (!tw_put(cr, "twframework/progress_button", kx - 23, by - 24)) {
			cairo_arc(cr, kx, by, 14, 0, 2 * M_PI);
			cairo_pattern_t *kp = cairo_pattern_create_radial(kx - 4, by - 4, 2, kx, by, 14);
			cairo_pattern_add_color_stop_rgb(kp, 0, 1, 1, 1); cairo_pattern_add_color_stop_rgb(kp, 1, 0.75, 0.75, 0.75);
			cairo_set_source(cr, kp); cairo_fill(cr); cairo_pattern_destroy(kp);
		}
		/* notifications */
		int y = U.notif_y + 4;
		cairo_set_source_rgba(cr, 1, 1, 1, 0.07); cairo_rectangle(cr, 0, y - 2, w, 36); cairo_fill(cr);
		text(cr, "Notifications", 15, 2, 18, y + 7, 0, 0, 1, 1, 1, 1, false);
		if (n_notifs) {
			if (!tw_9(cr, "systemui/quick_panel_clearbtn_normal", w - 96, y + 1, 80, 30)) { rrect(cr, w - 96, y + 1, 80, 30, 4); cairo_set_source_rgb(cr, 0.3, 0.3, 0.3); cairo_fill(cr); }
			text(cr, "Clear", 14, 1, w - 96, y + 7, 80, 1, 1, 1, 1, 1, false);
		}
		y += 36;
		if (MEDIA.on) { media_row(cr, y, w); y += MEDIA_H; }
		if (!n_notifs && !MEDIA.on) text(cr, "No notifications", 15, 1, 0, y + 24, w, 1, 0.6, 0.6, 0.6, 1, false);
		for (int i = 0; i < n_notifs && y + 64 <= h; i++) {
			struct notif *n = &notifs[i];
			bool sw_ = i == nsw_i; if (sw_) cairo_push_group(cr);   /* a notification being swiped away */
			if (n->img) paint_surface(cr, n->img, 16, y + 10, 40);
			text(cr, n->summary, 16, 2, 68, y + 8, w - 140, 0, 1, 1, 1, 1, false);
			text(cr, n->body, 14, 1, 68, y + 32, w - 90, 0, 0.75, 0.75, 0.75, 1, false);
			int mins = (now_ms() - n->t) / 60000;
			char ago[24]; if (mins < 1) snprintf(ago, sizeof ago, "now"); else if (mins < 60) snprintf(ago, sizeof ago, "%d min", mins); else snprintf(ago, sizeof ago, "%d h", mins / 60);
			text(cr, ago, 12, 1, w - 16, y + 10, 0, 2, 0.6, 0.6, 0.6, 1, false);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_rectangle(cr, 12, y + 63, w - 24, 1); cairo_fill(cr);
			if (sw_) { cairo_pattern_t *gp = cairo_pop_group(cr); cairo_save(cr); cairo_translate(cr, nsw_dx, 0); cairo_set_source(cr, gp);
				cairo_paint_with_alpha(cr, fmax(0.15, 1 - fabs(nsw_dx) / w)); cairo_restore(cr); cairo_pattern_destroy(gp); }
			y += 64;
		}
	});
}
/* panel hit test, panel coordinates: 0..4 toggles, 10 brightness, 11 settings, 13 clear, 100+i notification */
static int panel_hit(double x, double y) {
	x -= U.panel_x; if (x < 0) return -1;
	if (U.panel_ux) {
		if (y < U.card_y) return -1;
		if (y < U.card_y + 60 && x > U.panel_w - 70) return 12;            /* close */
		if (y < U.card_y + 60 && x > U.panel_w - 112) return 14;           /* power menu */
		if (y >= U.settings_y && y < U.notif_y) return 11;
	} else if (y < U.toggles_y && x > U.panel_w - 70) return 11;
	if (y >= U.toggles_y && y < U.toggles_y + TOG_H) return (int)(x / (U.panel_w / 5.0));
	if (y >= U.bri_y && y < U.bri_y + 58) return 10;
	int ny = U.notif_y + 4;
	if (n_notifs && y >= ny && y < ny + 34 && x > U.panel_w - 100) return 13;
	ny += 36;
	if (MEDIA.on) {   /* 20 previous, 21 play / pause, 22 next, 23 the app */
		if (y >= ny && y < ny + MEDIA_H) { int bx = U.panel_w - 3 * 52 - 8; if (x >= bx) return 20 + (int)fmin(2, (x - bx) / 52); return 23; }
		ny += MEDIA_H;
	}
	if (y >= ny) { int i = (y - ny) / 64; if (i < n_notifs) return 100 + i; }
	return -2;   /* inside, nothing */
}

/* ================================================================== mini-app tray */
/* the ^ mini-app tray (P3110 ICS style): mini apps open as pop-up windows; the last cell shows / hides the keyboard */
static const char *tray_thumb(struct app *a) {
	static const char *map[][2] = {
		{ "calc", "ics-seccalculator2/traybar_icon_calculator" }, { "Calculator", "ics-seccalculator2/traybar_icon_calculator" },
		{ "worldclock", "ics-worldclock/traybar_icon_worldclock" }, { "calendar", "ics-seccalendar_tablet/traybar_icon_calendar" },
		{ "orage", "ics-seccalendar_tablet/traybar_icon_calendar" }, { "music", "ics-sectabletminimusicplayer/traybar_icon_music" },
		{ "alarm", "ics-sectabletalarmclock/traybar_icon_alarm_land" } };
	for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (strstr(a->id, map[i][0]) && tw_img(map[i][1])) return map[i][1];
	return NULL;
}
#define TRAY_CW 112
#define TRAY_H 158
static void tray_draw(void) {
	U.ntray = 0;
	char buf[512]; snprintf(buf, sizeof buf, "%s", cfg_get("tray",
		"xfce4-taskmanager;goya-calculator|org.gnome.Calculator|galculator;goya-worldclock;goya-memo|org.xfce.mousepad;goya-music;goya-calendar|orage"));
	/* ';' separates slots, '|' lists alternatives for one slot (first installed wins) */
	char *save = NULL;
	for (char *t = strtok_r(buf, ";", &save); t && U.ntray < 7; t = strtok_r(NULL, ";", &save)) {
		char *s2 = NULL;
		for (char *alt = strtok_r(t, "|", &s2); alt; alt = strtok_r(NULL, "|", &s2)) { struct app *a = app_find(alt); if (a) { U.tray_apps[U.ntray++] = a; break; } }
	}
	int n = U.ntray + 1, w = n * TRAY_CW + 20, h = TRAY_H;
	PAINT(U.tray, G.t_ui, w, h, (G.W - w) / 2, G.H - BAR_H - h, {
		if (!tw_9(cr, "ics-systemui/traybar_edit_bg", 0, 0, w, h + 10)) {
			rrect(cr, 0, 0, w, h + 12, 10); cairo_set_source_rgba(cr, 0.08, 0.08, 0.08, 0.95); cairo_fill_preserve(cr);
			cairo_set_source_rgba(cr, HOLO, 0.6); cairo_set_line_width(cr, 1.5); cairo_stroke(cr);
		}
		for (int i = 0; i < U.ntray; i++) {
			double x = 10 + i * TRAY_CW; bool pr = g.kind == T_TRAY && g.hit == i && !g.moved;
			const char *th = tray_thumb(U.tray_apps[i]);
			if (th) {   /* the mini app's own tray thumbnail (traybar_icon_*, with its reflection); _focus while pressed */
				char nm[160]; snprintf(nm, sizeof nm, "%s_focus", th);
				if (!(pr && tw_put(cr, nm, x, 6))) tw_put(cr, th, x, 6);
			} else {
				if (pr) { cairo_set_source_rgba(cr, HOLO, 0.35); rrect(cr, x + 4, 8, TRAY_CW - 8, 110, 4); cairo_fill(cr); }
				paint_surface(cr, app_icon(U.tray_apps[i]), x + (TRAY_CW - 64) / 2.0, 26, 64);
			}
			text(cr, U.tray_apps[i]->name, 12.5, 1, x + 2, 124, TRAY_CW - 4, 1, 1, 1, 1, 1, true);
		}
		/* keyboard show / hide */
		if (osk_native()) U.kb = osk_visible();
		double kx = 10 + U.ntray * TRAY_CW;
		if (U.kb) { cairo_set_source_rgba(cr, HOLO, 0.35); rrect(cr, kx + 6, 8, TRAY_CW - 12, 110, 4); cairo_fill(cr); }
		double ox = kx + (TRAY_CW - 64) / 2.0;
		if (!tw_fit(cr, "ics-framework/ic_lockscreen_ime", ox, 30, 64, 62)) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.95); cairo_set_line_width(cr, 2);
			rrect(cr, ox, 40, 64, 42, 5); cairo_stroke(cr); }
		text(cr, U.kb ? "Hide keyboard" : "Keyboard", 12.5, 1, kx + 2, 124, TRAY_CW - 4, 1, 1, 1, 1, 1, true);
	});
}
static int tray_hit(double x, double y) {
	struct wlr_box b = { U.tray->node.x, U.tray->node.y, 0, 0 };
	if (y < b.y || x < b.x + 10) return -2;
	int i = (x - b.x - 10) / TRAY_CW;
	if (i == U.ntray) return 100;              /* keyboard */
	return i < U.ntray ? i : -2;
}


/* ================================================================== Device options (power key held, or the panel's power button)
 * TouchWiz global actions dialog: dark holo dialog, "Device options", rows with the framework icons */
static const char *power_rows[] = { "Power off", "Restart", "Log out", "Airplane mode", "Silent mode" };
#define POWER_ROW 72
/* its own top tree with its own shade: above the lock screen's tree (lock.c raises that over the shell) */
static struct wlr_scene_tree *pw_top; static struct wlr_scene_rect *pw_dim;
static void power_draw(void) {
	if (!pw_top) { pw_top = wlr_scene_tree_create(&G.scene->tree); float c[4] = { 0, 0, 0, 0.45 }; pw_dim = wlr_scene_rect_create(pw_top, 1, 1, c); }
	wlr_scene_rect_set_size(pw_dim, G.W, G.H);
	wlr_scene_node_raise_to_top(&pw_top->node);
	int n = 5, w = 440, h = 64 + n * POWER_ROW + 8;
	int x = (G.W - w) / 2, y = (G.H - BAR_H - h) / 2; if (y < 8) y = 8;
	U.power_box = (struct wlr_box){ x, y, w, h }; U.power_n = n;
	PAINT(U.power, pw_top, w, h, x, y, {
		if (!tw_9(cr, "ics-framework/dialog_full_holo_dark", 0, 0, w, h)) {
			rrect(cr, 0, 0, w, h, 4); cairo_set_source_rgba(cr, 0.10, 0.11, 0.12, 0.98); cairo_fill(cr); }
		text(cr, "Device options", 22, 1, 24, 16, w - 48, 0, HOLO, 1, false);
		cairo_set_source_rgba(cr, HOLO, 1); cairo_rectangle(cr, 8, 60, w - 16, 2); cairo_fill(cr);
		static const char *ic[][2] = { { "ics-framework/tw_ic_lock_power_off", "ics-framework/ic_lock_power_off" },
			{ "ics-framework/tw_ic_lock_restart", "ics-framework/ic_lock_power_off" }, { "ics-framework/ic_lock_lock", "ics-framework/ic_lock_idle_lock" },
			{ NULL, NULL }, { NULL, NULL } };
		for (int i = 0; i < n; i++) {
			double ry = 64 + i * POWER_ROW;
			if (g.kind == T_POWER && g.hit == i && !g.moved) { cairo_set_source_rgba(cr, HOLO, 0.4); cairo_rectangle(cr, 8, ry, w - 16, POWER_ROW); cairo_fill(cr); }
			const char *a = ic[i][0], *b = ic[i][1];
			if (i == 3) { a = U.airplane ? "ics-framework/tw_ic_lock_airplane_mode" : "ics-framework/tw_ic_lock_airplane_mode_off"; b = U.airplane ? "ics-framework/ic_lock_airplane_mode" : "ics-framework/ic_lock_airplane_mode_off"; }
			if (i == 4) { a = U.silent ? "ics-framework/tw_ic_lock_silent_mode" : "ics-framework/tw_ic_lock_silent_mode_off"; b = U.silent ? "ics-framework/ic_lock_silent_mode" : "ics-framework/ic_lock_silent_mode_off"; }
			if (!tw_fit(cr, a, 22, ry + 12, 48, 48)) tw_fit(cr, b, 22, ry + 12, 48, 48);
			text(cr, power_rows[i], 20, 1, 86, ry + 14, w - 110, 0, 1, 1, 1, i == 2 && (lock_active() || G.setup) ? 0.35 : 1, false);
			if (i >= 3) text(cr, i == 3 ? (U.airplane ? "Airplane mode is ON" : "Airplane mode is OFF") : (U.silent ? "Sound is OFF" : "Sound is ON"),
				14, 1, 86, ry + 42, w - 110, 0, 0.7, 0.7, 0.7, 1, false);
			if (i < n - 1) { cairo_set_source_rgba(cr, 1, 1, 1, 0.1); cairo_rectangle(cr, 16, ry + POWER_ROW - 1, w - 32, 1); cairo_fill(cr); }
		}
	});
	wlr_scene_node_raise_to_top(&U.power->node);
}
static void airplane_done(const char *out, void *d) { U.airplane = out && strstr(out, "blocked") && !strstr(out, "unblocked"); if (U.ov == OV_POWER) { power_draw(); schedule_frame(); } }
void ui_power_menu(void) {   /* also over the lock screen and the first-boot setup (Android: power key held) */
	if (U.ov != OV_NONE) overlay_close();
	U.silent = U.mute;
	run_cmd("rfkill list wifi | grep -m1 'Soft blocked: yes' >/dev/null && echo blocked || echo unblocked", airplane_done, NULL);
	power_draw(); U.ov = OV_POWER; ui_apply(); schedule_frame();
}
static int power_hit(double x, double y) {
	struct wlr_box b = U.power_box;
	if (x < b.x || x >= b.x + b.width || y < b.y || y >= b.y + b.height) return -2;
	int i = (y - b.y - 64) / POWER_ROW;
	return y >= b.y + 64 && i < U.power_n ? i : -1;
}
static void power_tap(int i) {
	switch (i) {
	case 0: overlay_close(); ui_toast("Shutting down…"); run_cmd("sleep 1; systemctl poweroff || loginctl poweroff", NULL, NULL); break;
	case 1: overlay_close(); ui_toast("Restarting…"); run_cmd("sleep 1; systemctl reboot || loginctl reboot", NULL, NULL); break;
	case 2: if (lock_active() || G.setup) break;   /* no log out from the lock screen or the setup */
		overlay_close(); wl_display_terminate(G.display); break;
	case 3: U.airplane = !U.airplane;
		run_cmd(U.airplane ? "rfkill block all" : "rfkill unblock all", NULL, NULL);
		U.wifi = U.bt = !U.airplane; overlay_close(); ui_toast(U.airplane ? "Airplane mode is on" : "Airplane mode is off"); break;
	case 4: U.silent = U.mute = !U.mute;
		run_cmd(U.mute ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1" : "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0", NULL, NULL);
		overlay_close(); draw_bar(); break;
	}
}

/* ================================================================== volume panel (volume keys)
 * TouchWiz: light dialog at the top centre (tw_dialog_full_holo_light_volumebg) with the speaker icon, a holo scrubber
 * and the settings button; the settings button opens goya-volume (apps, outputs, Bluetooth) as a pop-up */
#define VOL_W 520
#define VOL_H 92
static void vol_draw(void) {
	int x = (G.W - VOL_W) / 2, y = 40;
	U.vol_box = (struct wlr_box){ x, y, VOL_W, VOL_H };
	PAINT(U.vol, G.t_ui, VOL_W, VOL_H, x, y, {
		if (!tw_9(cr, "ics-framework/tw_dialog_full_holo_light_volumebg", 0, 0, VOL_W, VOL_H)) {
			rrect(cr, 0, 0, VOL_W, VOL_H, 4); cairo_set_source_rgba(cr, 0.96, 0.96, 0.96, 0.98); cairo_fill(cr); }
		const char *ic = U.vol_mute || U.vol_v <= 0.001 ? "ics-framework/ic_audio_vol_mute" : "ics-framework/ic_audio_vol";
		if (!tw_fit(cr, ic, 18, (VOL_H - 48) / 2.0, 48, 48)) { cairo_set_source_rgb(cr, 0.3, 0.3, 0.3); glyph(cr, "back", 42, VOL_H / 2.0, 30); }
		double sx = 84, sw = VOL_W - 84 - 90, cy = VOL_H / 2.0;
		if (!tw_9(cr, "ics-framework/scrubber_track_holo_dark", sx, cy - 8, sw, 16)) {
			cairo_set_source_rgba(cr, 0.6, 0.6, 0.6, 1); cairo_rectangle(cr, sx, cy - 2, sw, 4); cairo_fill(cr); }
		double fw = sw * U.vol_v;
		if (fw > 1 && !tw_9(cr, "ics-framework/scrubber_primary_holo", sx, cy - 8, fw, 16)) {
			cairo_set_source_rgba(cr, HOLO, 1); cairo_rectangle(cr, sx, cy - 2, fw, 4); cairo_fill(cr); }
		const char *th = g.kind == T_VOL && g.hit == 1 ? "ics-framework/tw_scrubber_control_pressed_holo" : "ics-framework/tw_scrubber_control_holo";
		if (!tw_fit(cr, th, sx + fw - 22, cy - 22, 44, 44)) { cairo_set_source_rgba(cr, HOLO, 1); cairo_arc(cr, sx + fw, cy, 10, 0, 2 * M_PI); cairo_fill(cr); }
		char pc[8]; snprintf(pc, sizeof pc, "%d", (int)(U.vol_v * 15 + 0.5));
		text(cr, pc, 16, 1, VOL_W - 86, cy - 11, 30, 1, 0.25, 0.25, 0.25, 1, false);
		/* settings: the other volumes */
		cairo_set_source_rgba(cr, 0, 0, 0, 0.15); cairo_rectangle(cr, VOL_W - 56, 14, 1, VOL_H - 28); cairo_fill(cr);
		if (!tw_fit(cr, "ics-systemui/tw_quickpanel_icon_settings", VOL_W - 50, cy - 20, 40, 40)) {
			cairo_set_source_rgba(cr, 0.3, 0.3, 0.3, 1); cairo_set_line_width(cr, 3); cairo_arc(cr, VOL_W - 30, cy, 9, 0, 2 * M_PI); cairo_stroke(cr);
			for (int k = 0; k < 8; k++) { double an = k * M_PI / 4; cairo_move_to(cr, VOL_W - 30 + cos(an) * 10, cy + sin(an) * 10); cairo_line_to(cr, VOL_W - 30 + cos(an) * 14, cy + sin(an) * 14); cairo_stroke(cr); } }
	});
	wlr_scene_node_raise_to_top(&U.vol->node);
}
static int vol_hide_cb(void *d) { if (U.ov == OV_VOL && g.kind != T_VOL) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); } return 0; }
static void vol_keep(void) {
	if (!U.vol_timer) U.vol_timer = wl_event_loop_add_timer(G.loop, vol_hide_cb, NULL);
	wl_event_source_timer_update(U.vol_timer, 3000);
}
static void vol_set(double v) {
	if (v < 0) v = 0;
	if (v > 1) v = 1;
	U.vol_v = v;
	char cmd[128]; snprintf(cmd, sizeof cmd, "wpctl set-volume @DEFAULT_AUDIO_SINK@ %.2f; wpctl set-mute @DEFAULT_AUDIO_SINK@ 0", v);
	run_cmd(cmd, NULL, NULL); U.vol_mute = false;
}
/* volume key: step one of 15 (as on the tablet), show the panel */
static bool vol_known; static int vol_pending;
static void vol_step(int dir) {
	double v = round(U.vol_v * 15) + dir; if (v < 0) v = 0; if (v > 15) v = 15;
	vol_set(v / 15.0);
	U.ov = OV_VOL; vol_draw(); vol_keep(); ui_apply(); schedule_frame();
	sound_play("volume");
}
static void vol_first_done(const char *out, void *d) {
	double v = 0; if (out && sscanf(out, "Volume: %lf", &v) == 1) U.vol_v = v > 1 ? 1 : v;
	vol_known = true; int dir = vol_pending; vol_pending = 0;
	if (U.ov != OV_NONE && U.ov != OV_VOL) overlay_close();
	vol_step(dir);
}
/* volume key: one of 15 steps (as on the tablet), and the panel */
void ui_volume_key(int dir) {
	if (lock_active()) { /* still change the volume, no panel over the lock screen */ }
	if (!vol_known) { vol_pending += dir; if (vol_pending == dir) run_cmd("wpctl get-volume @DEFAULT_AUDIO_SINK@", vol_first_done, NULL); return; }
	if (U.ov != OV_NONE && U.ov != OV_VOL) overlay_close();
	vol_step(dir);
}
static int vol_hit(double x, double y) {
	struct wlr_box b = U.vol_box;
	if (x < b.x || x >= b.x + b.width || y < b.y || y >= b.y + b.height) return -2;
	if (x >= b.x + VOL_W - 56) return 2;
	if (x >= b.x + 64 && x < b.x + VOL_W - 60) return 1;
	return 0;
}
static void vol_drag(double x) { double sx = U.vol_box.x + 84, sw = VOL_W - 84 - 90; vol_set((x - sx) / sw); vol_draw(); schedule_frame(); }

/* ================================================================== pop-up (floating) windows
 * A window taken out of full screen (from Recents, or a mini app from the ^ tray) gets a holo dialog frame with
 * a title bar: icon, name, minimise, maximise (back to full screen), close. Drag the title to move it, the
 * bottom-right corner to resize it. Minimised pop-ups sit as icons in the system bar. */
enum { FP_NONE, FP_BODY, FP_TITLE, FP_MIN, FP_MAX, FP_CLOSE, FP_SIZE };
static bool float_focused(struct view *v) {
	struct view *o; wl_list_for_each(o, &G.views, link) if (o->mapped) return view_root(o) == v;
	return false;
}
/* the frame of the Samsung mini apps (popup_window.xml of SecTabletCalculator): common_title_bg title bar with the
 * arrow (back to full screen) on the left, the name, then minimise and close on the right; dark rounded body */
#define MINI_PKG "ics-seccalculator2/"
void ui_float_frame(struct view *v) {
	if (!v->ftree) return;
	struct wlr_box b = v->fb; bool foc = float_focused(v);
	int pr = (g.kind == T_FLOAT && g.fv == v && !g.moved) ? g.fpart : FP_NONE;
	PAINT(v->frame, v->ftree, b.width, b.height, b.x, b.y, {
		rrect(cr, 0, 0, b.width, b.height, 5); cairo_set_source_rgba(cr, 0.105, 0.105, 0.105, 0.98); cairo_fill(cr);
		rrect(cr, 0.5, 0.5, b.width - 1, b.height - 1, 5); cairo_set_source_rgba(cr, foc ? 0.35 : 0.25, foc ? 0.38 : 0.25, foc ? 0.42 : 0.25, 1);
		cairo_set_line_width(cr, 1); cairo_stroke(cr);
		double ty = 2, th = FLOAT_TH - 4, bw = th * 57.0 / 54.0;
		if (!tw_9(cr, MINI_PKG "common_title_bg", 2, ty, b.width - 4, th)) {
			cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, FLOAT_TH);
			cairo_pattern_add_color_stop_rgba(p, 0, 0.22, 0.24, 0.27, 1); cairo_pattern_add_color_stop_rgba(p, 1, 0.09, 0.10, 0.11, 1);
			cairo_rectangle(cr, 2, ty, b.width - 4, th); cairo_set_source(cr, p); cairo_fill(cr); cairo_pattern_destroy(p);
		}
		/* arrow = full screen */
		if (!tw_fill(cr, pr == FP_MAX ? MINI_PKG "common_title_btn_arrow_press" : MINI_PKG "common_title_btn_arrow_normal", 2, ty, bw, th)) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_set_line_width(cr, 2);
			cairo_move_to(cr, 14, ty + th - 12); cairo_line_to(cr, bw - 12, ty + 12); cairo_stroke(cr);
		}
		/* minimise + close */
		double cx = b.width - 2 - bw, mx = cx - bw;
		if (!tw_fill(cr, pr == FP_CLOSE ? MINI_PKG "common_title_btn_close_press" : MINI_PKG "common_title_btn_close_normal", cx, ty, bw, th)) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_set_line_width(cr, 2);
			cairo_move_to(cr, cx + bw / 2 - 7, ty + th / 2 - 7); cairo_line_to(cr, cx + bw / 2 + 7, ty + th / 2 + 7);
			cairo_move_to(cr, cx + bw / 2 + 7, ty + th / 2 - 7); cairo_line_to(cr, cx + bw / 2 - 7, ty + th / 2 + 7); cairo_stroke(cr);
		}
		if (pr == FP_MIN) { cairo_set_source_rgba(cr, HOLO, 0.45); cairo_rectangle(cr, mx, ty, bw, th); cairo_fill(cr); }
		cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_rectangle(cr, mx, ty + 6, 1, th - 12); cairo_fill(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.12); cairo_rectangle(cr, mx + 1, ty + 6, 1, th - 12); cairo_fill(cr);
		if (!tw_fit(cr, "ics-worldclock/ic_menu_min_icon", mx + (bw - 30) / 2, ty + (th - 30) / 2, 30, 30)) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.92); cairo_set_line_width(cr, 2.5);
			cairo_move_to(cr, mx + bw / 2 - 8, ty + th / 2 + 6); cairo_line_to(cr, mx + bw / 2 + 8, ty + th / 2 + 6); cairo_stroke(cr); }
		/* the name */
		if (v->app) paint_surface(cr, app_icon(v->app), bw + 8, ty + (th - 24) / 2, 24);
		text(cr, view_title(v), 16, 1, bw + 38, ty + th / 2 - 10, mx - bw - 44, 0, 1, 1, 1, foc ? 1 : 0.7, true);
		/* resize grip */
		cairo_set_source_rgba(cr, 1, 1, 1, foc ? 0.55 : 0.3); cairo_set_line_width(cr, 1.5);
		for (int k = 0; k < 3; k++) { double o = 5 + k * 5; cairo_move_to(cr, b.width - 2 - o, b.height - 2); cairo_line_to(cr, b.width - 2, b.height - 2 - o); cairo_stroke(cr); }
	});
	wlr_scene_node_lower_to_bottom(&v->frame->node);
}
/* which pop-up (top-most first) and which part of it is at (x, y) */
static int float_at(double x, double y, struct view **out) {
	struct view *v;
	wl_list_for_each(v, &G.views, link) {
		if (!v->mapped || v->parent || !v->floating || v->minimized || !v->ftree) continue;
		struct wlr_box b = v->fb;
		if (x >= b.x + b.width - 30 && x < b.x + b.width + 8 && y >= b.y + b.height - 30 && y < b.y + b.height + 8) { *out = v; return FP_SIZE; }
		if (x < b.x || x >= b.x + b.width || y < b.y || y >= b.y + b.height) continue;
		*out = v;
		if (y >= b.y + FLOAT_TH) return FP_BODY;
		double bw = (FLOAT_TH - 4) * 57.0 / 54.0, rx = b.x + b.width - 2 - x;
		if (x < b.x + 2 + bw) return FP_MAX;
		if (rx < bw) return FP_CLOSE;
		if (rx < 2 * bw) return FP_MIN;
		return FP_TITLE;
	}
	return FP_NONE;
}
static void float_any_redraw(void) {
	struct view *v; wl_list_for_each(v, &G.views, link) if (v->mapped && !v->parent && v->floating && v->ftree) ui_float_frame(v);
}
static void draw_bar(void);
/* minimised pop-ups, as icons in the system bar between the ^ handle and the clock */
static void bar_floats_collect(void) {
	n_bar_float = 0; struct view *v;
	wl_list_for_each_reverse(v, &G.views, link)
		if (v->mapped && !v->parent && v->floating && v->minimized && n_bar_float < 8) bar_float_v[n_bar_float++] = v;
}
static void float_minimise(struct view *v) {
	v->minimized = true; views_arrange();
	struct view *a = view_active(); if (G.mode == MODE_APP && a) view_focus(a); else focus_clear();
	sound_play("tray_close"); draw_bar();
}
static void float_restore(struct view *v) {
	v->minimized = false; views_arrange(); view_focus(v); float_any_redraw(); draw_bar(); sound_play("tray_open");
}
static void float_maximise(struct view *v) {
	view_set_floating(v, false);
	wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
	views_arrange(); view_focus(v); ui_set_mode(MODE_APP); draw_bar();
}

/* ================================================================== popup menu (home "+" and long-press) */
static const char *add_menu[] = { "Apps and widgets", "Set wallpaper", "Lock screen", "Settings" };
#define MENU_ROW 54
#define MENU_HEAD 58
/* the apps screen menu (photo drawer-p2-menu): white drop-down at the top right, an icon per line; grey = not on Goya */
static const char *dmenu[][2] = { { "Edit", "edit" }, { "Uninstall", "uninstall" }, { "Downloaded apps", "download" },
	{ "View type", "setting" }, { "Share app", "share" }, { "Hide applications", "hidden" }, { "Show hidden applications", "showhidden" } };
static const bool dmenu_on[] = { false, true, true, false, false, false, false };
#define DMENU_ROW 48
static void menu_show(int kind, int item, int x, int y) {
	U.menu_kind = kind; U.menu_item = item;
	if (kind == 2) {
		U.menu_n = 7; U.menu_w = 320; U.menu_h = U.menu_n * DMENU_ROW + 8;
		U.menu_x = G.W - U.menu_w - 6; U.menu_y = TOP_H - 2;
		PAINT(U.menu, G.t_ui, U.menu_w + 24, U.menu_h + 24, U.menu_x - 12, U.menu_y - 6, {
			cairo_translate(cr, 12, 6);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.25); cairo_rectangle(cr, 2, 3, U.menu_w, U.menu_h); cairo_fill(cr);
			cairo_set_source_rgb(cr, 0.98, 0.98, 0.98); cairo_rectangle(cr, 0, 0, U.menu_w, U.menu_h); cairo_fill(cr);
			for (int i = 0; i < U.menu_n; i++) {
				double y0 = 4 + i * DMENU_ROW, a = dmenu_on[i] ? 1 : 0.4;
				char n[128]; snprintf(n, sizeof n, "launcher/tw_action_bar_icon_%s_holo_dark", dmenu[i][1]);
				cairo_surface_t *im = tw_img(n);
				if (im) {
					double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), k = 28 / fmax(iw, ih);
					cairo_save(cr); cairo_translate(cr, 16, y0 + 10); cairo_scale(cr, k, k);
					cairo_set_source_rgba(cr, 0.15, 0.15, 0.15, a); cairo_mask_surface(cr, im, 0, 0); cairo_restore(cr);
				}
				text(cr, dmenu[i][0], 17, 1, 58, y0 + 13, U.menu_w - 70, 0, 0.12, 0.12, 0.12, a, false);
				if (i) { cairo_set_source_rgba(cr, 0, 0, 0, 0.1); cairo_rectangle(cr, 8, y0, U.menu_w - 16, 1); cairo_fill(cr); }
			}
		});
		wlr_scene_node_set_enabled(&U.menu->node, true); wlr_scene_node_raise_to_top(&U.menu->node);
		U.ov = OV_MENU; return;
	}
	const char *rm[] = { "Remove from Home screen", "Resize" };
	const char **items = kind == 0 ? add_menu : rm;
	U.menu_n = kind == 0 ? 4 : (item >= 0 && U.items[item].type != IT_APP ? 2 : 1);
	U.menu_w = 340; U.menu_h = MENU_HEAD + U.menu_n * MENU_ROW + 12;
	U.menu_x = (G.W - U.menu_w) / 2; U.menu_y = (G.H - BAR_H - U.menu_h) / 2;   /* TouchWiz popups are centred */
	PAINT(U.menu, G.t_ui, U.menu_w + 48, U.menu_h + 48, U.menu_x - 24, U.menu_y - 24, {
		cairo_translate(cr, 24, 24);
		if (!tw_9pad(cr, "twframework/tw_popup_full_bright", 0, 0, U.menu_w, U.menu_h)) {
			rrect(cr, 0, 0, U.menu_w, U.menu_h, 5); cairo_set_source_rgb(cr, 0.97, 0.97, 0.97); cairo_fill(cr);
		}
		const char *title = kind == 0 ? "Home screen" : item >= 0 && U.items[item].type == IT_APP ? "Shortcut" : itype_title[U.items[item].type];
		text(cr, title, 20, 1, 22, 16, U.menu_w - 40, 0, 0.1, 0.1, 0.1, 1, false);
		cairo_set_source_rgb(cr, HOLO); cairo_rectangle(cr, 8, MENU_HEAD - 3, U.menu_w - 16, 2); cairo_fill(cr);
		for (int i = 0; i < U.menu_n; i++) {
			double y0 = MENU_HEAD + i * MENU_ROW;
			text(cr, items[i], 17, 1, 24, y0 + 16, U.menu_w - 40, 0, 0.12, 0.12, 0.12, 1, false);
			if (i) { cairo_set_source_rgba(cr, 0, 0, 0, 0.12); cairo_rectangle(cr, 12, y0, U.menu_w - 24, 1); cairo_fill(cr); }
		}
	});
	wlr_scene_node_set_enabled(&U.menu->node, true);
	wlr_scene_node_raise_to_top(&U.menu->node);
	U.ov = OV_MENU;
}
static int menu_row_at(double x, double y) {
	if (U.menu_kind == 2) {
		if (x < U.menu_x || x >= U.menu_x + U.menu_w || y < U.menu_y + 4 || y >= U.menu_y + U.menu_h) return -1;
		int i = (y - U.menu_y - 4) / DMENU_ROW; return i < U.menu_n ? i : -1;
	}
	if (x < U.menu_x || x >= U.menu_x + U.menu_w || y < U.menu_y + MENU_HEAD || y >= U.menu_y + U.menu_h) return -1;
	int i = (y - U.menu_y - MENU_HEAD) / MENU_ROW;
	return i < U.menu_n ? i : -1;
}

/* ================================================================== recents column */
/* Settings > Display > Recent apps: One UI (Samsung One UI 6-9: a row of big cards, the latest in the middle,
 * older ones to the left, the icon over each card, Close all at the bottom, swipe a card up to close it) or the
 * P3110's TouchWiz column */
static bool oneui(void) { return strcmp(cfg_get("recents_style", "touchwiz"), "oneui") == 0; }   /* default: the P3110 column */
#define OU_GAP (G.W >= G.H ? 34 : 26)
static double rec_s0; static struct wlr_scene_rect *ou_dim;
static struct view *rec_gone[8]; static double rec_gone_t[8];   /* closed from the recents, still shutting down */
static bool rec_is_gone(struct view *v) { for (int i = 0; i < 8; i++) if (rec_gone[i] == v && now_ms() - rec_gone_t[i] < 10000) return true; return false; }
static void rec_clear(void) { for (int i = 0; i < U.nrc; i++) wlr_scene_node_destroy(&U.rc[i].t->node); U.nrc = 0; }
static void rec_size(int *w, int *h) {
	if (oneui()) {
		int avail = G.H - BAR_H;
		*h = avail * (G.W >= G.H ? 0.62 : 0.6);
		*w = G.area.height ? *h * G.area.width / G.area.height : *h;
		if (*w > G.W * 0.62) { *w = G.W * 0.62; *h = G.area.width ? *w * G.area.height / G.area.width : *w; }
		return;
	}
	*w = G.W >= G.H ? 230 : 200;
	*h = G.area.width ? *w * G.area.height / G.area.width : *w;
	int hm = G.W >= G.H ? 170 : 230;     /* portrait thumbnails are tall: give them more height */
	if (*h > hm) { *h = hm; *w = *h * G.area.width / (G.area.height ? G.area.height : 1); }
}
static void rec_build(void) {
	rec_clear();
	struct view *roots[24]; int n = views_roots(roots, 24);
	int w, h; rec_size(&w, &h);
	for (int i = 0; i < n; i++) {
		struct view *v = roots[i]; if (rec_is_gone(v)) continue;
		struct rc *c = &U.rc[U.nrc++];
		c->v = v; c->dx = 0; c->a = 1; c->ox = 0;
		c->t = wlr_scene_tree_create(U.rec_tree);
		c->frame = NULL;
		struct np *fr = tw_np("systemui/recents_thumbnail_bg");
		if (fr) {
			cairo_surface_t *fs = surf(w + fr->pl + fr->pr, h + fr->pt + fr->pb); cairo_t *fc = cairo_create(fs);
			np_paint(fc, fr, 0, 0, w + fr->pl + fr->pr, h + fr->pt + fr->pb); cairo_destroy(fc);
			c->frame = sbuf_set(NULL, c->t, fs); cairo_surface_destroy(fs);
			wlr_scene_node_set_position(&c->frame->node, -fr->pl, -fr->pt);
		}
		if (v->thumb) { c->img = wlr_scene_buffer_create(c->t, v->thumb); wlr_scene_buffer_set_dest_size(c->img, w, h); }
		else {
			cairo_surface_t *cs = surf(w, h); cairo_t *cr = cairo_create(cs);
			cairo_set_source_rgb(cr, 0.2, 0.2, 0.2); cairo_paint(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.12); cairo_rectangle(cr, 0.5, 0.5, w - 1, h - 1); cairo_stroke(cr);   /* the icon is already on the card's edge */
			cairo_destroy(cr); c->img = sbuf_set(NULL, c->t, cs); cairo_surface_destroy(cs);
		}
		if (oneui()) {          /* One UI: only the app's icon, centred over the card */
			if (c->frame) { wlr_scene_node_destroy(&c->frame->node); c->frame = NULL; }
			cairo_surface_t *ls = surf(44, 44); cairo_t *cr = cairo_create(ls);
			if (v->app) paint_surface(cr, app_icon(v->app), 0, 0, 44);
			else { cairo_arc(cr, 22, 22, 20, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.4, 0.4, 0.45); cairo_fill(cr); }
			cairo_destroy(cr); c->label = sbuf_set(NULL, c->t, ls); cairo_surface_destroy(ls);
			wlr_scene_node_set_position(&c->label->node, w / 2 - 22, -56);
			continue;
		}
		/* TouchWiz UX recents: the app name on the left with a line under it, the icon over the thumbnail's edge */
		cairo_surface_t *ls = surf(196, 100); cairo_t *cr = cairo_create(ls);
		const char *nm = v->app ? v->app->name : view_title(v);
		text(cr, nm, 17, 1, 4, 14, 128, 2, 1, 1, 1, 1, true);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.55); cairo_rectangle(cr, 10, 40, 124, 1.5); cairo_fill(cr);
		if (v->app) paint_surface(cr, app_icon(v->app), 144, 6, 52);
		/* pop-up / full screen switch */
		if (!tw_9(cr, "ics-systemui/tw_btn_default_normal_holo_recent_button", 12, 56, 122, 36)) {
			rrect(cr, 12, 56, 122, 36, 3); cairo_set_source_rgba(cr, 0.25, 0.25, 0.25, 0.95); cairo_fill(cr); }
		cairo_set_source_rgba(cr, 1, 1, 1, 0.95); cairo_set_line_width(cr, 1.6);
		if (v->floating) { cairo_rectangle(cr, 22, 65, 20, 17); cairo_stroke(cr); cairo_rectangle(cr, 22, 65, 20, 4); cairo_fill(cr); }
		else { cairo_rectangle(cr, 21, 70, 15, 12); cairo_stroke(cr); cairo_rectangle(cr, 27, 64, 15, 12); cairo_stroke(cr); }
		text(cr, v->floating ? "Full screen" : "Pop-up", 14, 1, 46, 65, 86, 0, 1, 1, 1, 1, false);
		cairo_destroy(cr); c->label = sbuf_set(NULL, c->t, ls); cairo_surface_destroy(ls);
		wlr_scene_node_set_position(&c->label->node, -170, h / 2 - 32);
	}
	if (oneui()) {
		double max = (U.nrc - 1) * (double)(w + OU_GAP); if (max < 0) max = 0;
		if (U.rec_scroll > max) U.rec_scroll = max;
		if (U.rec_scroll < 0) U.rec_scroll = 0;
		/* the background: the wallpaper and the home screen, blurred (a picture 1/12 the size, shown full size) and dimmed */
		struct wlr_scene_tree *ts[2] = { G.t_bg, U.home };
		bool hz = U.hz_on; if (hz) wlr_scene_node_set_enabled(&U.home->node, true);
		struct wlr_buffer *bb = trees_snapshot(ts, 2, U.front, 1.0 / 16);
		if (hz) wlr_scene_node_set_enabled(&U.home->node, false);
		if (U.rec_shade) { wlr_scene_node_destroy(&U.rec_shade->node); U.rec_shade = NULL; }
		if (bb) { U.rec_shade = wlr_scene_buffer_create(U.rec_tree, bb); wlr_buffer_drop(bb);
			wlr_scene_buffer_set_filter_mode(U.rec_shade, WLR_SCALE_FILTER_BILINEAR); wlr_scene_buffer_set_dest_size(U.rec_shade, G.W, G.H); }
		else { cairo_surface_t *cs = surf(4, 4); cairo_t *cr = cairo_create(cs); cairo_set_source_rgb(cr, 0.1, 0.1, 0.12); cairo_paint(cr); cairo_destroy(cr);
			U.rec_shade = sbuf_set(NULL, U.rec_tree, cs); cairo_surface_destroy(cs); wlr_scene_buffer_set_dest_size(U.rec_shade, G.W, G.H); }
		wlr_scene_node_lower_to_bottom(&U.rec_shade->node);
		{ float d[4] = { 0, 0, 0, 0.42 }; if (ou_dim) wlr_scene_node_destroy(&ou_dim->node);
		  ou_dim = wlr_scene_rect_create(U.rec_tree, G.W, G.H, d); wlr_scene_node_place_above(&ou_dim->node, &U.rec_shade->node); }
		PAINT(U.rec_btns, U.rec_tree, 200, 44, (G.W - 200) / 2, G.H - BAR_H - 58, {
			if (U.nrc) text(cr, "Close all", 18, 1, 0, 10, 200, 1, 1, 1, 1, 1, true);
			else text(cr, "No recent apps", 18, 1, 0, 10, 200, 1, 1, 1, 1, 0.8, true);
		});
		return;
	}
	if (ou_dim) { wlr_scene_node_destroy(&ou_dim->node); ou_dim = NULL; }
	U.rec_scroll = 0;
	/* left shade + Task manager / Clear all buttons */
	int bw = 520, bh = G.H - BAR_H;
	PAINT(U.rec_shade, U.rec_tree, bw, bh, 0, 0, {
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, bw, 0);
		cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0.92); cairo_pattern_add_color_stop_rgba(p, 0.55, 0, 0, 0, 0.75); cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, 0);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
	});
	wlr_scene_node_lower_to_bottom(&U.rec_shade->node);
	PAINT(U.rec_btns, U.rec_tree, 330, 46, 20, G.H - BAR_H - 54, {
		const char *lab[2] = { "Task manager", "Remove all" };
		for (int i = 0; i < 2; i++) {
			double x = i * 170;
			if (!tw_9(cr, "ics-systemui/tw_btn_default_normal_holo_recent_button", x, 2, 158, 42)) {
				rrect(cr, x, 2, 158, 42, 3); cairo_set_source_rgba(cr, 0.25, 0.25, 0.25, 0.95); cairo_fill(cr);
			}
			text(cr, lab[i], 16, 1, x, 13, 158, 1, 1, 1, 1, 1, true);
		}
	});
}
/* One UI: a card swiped away; the older ones slide over to close the gap */
static int rec_dismissed = -1;
static void rec_dismiss_done(void *d) {
	if (U.ov != OV_RECENTS || rec_dismissed < 0) return;
	int i0 = rec_dismissed, w, h; rec_dismissed = -1; rec_size(&w, &h); double step = w + OU_GAP;
	rec_build();
	if (!U.nrc) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_HOME); return; }
	for (int j = i0; j < U.nrc; j++) { U.rc[j].ox = -step; tween(&U.rc[j].ox, 0, 240, NULL, NULL); }
	double max = (U.nrc - 1) * step; if (U.rec_scroll > max) tween(&U.rec_scroll, max, 240, NULL, NULL);
	ui_apply(); schedule_frame();
}
static int rec_button_at(double x, double y) {
	if (oneui()) return (U.nrc && y >= G.H - BAR_H - 62 && y < G.H - BAR_H - 8 && fabs(x - G.W / 2.0) < 100) ? 1 : -1;
	if (y < G.H - BAR_H - 54 || y > G.H - BAR_H - 6) return -1;
	if (x >= 20 && x < 178) return 0;
	if (x >= 190 && x < 348) return 1;
	return -1;
}
static struct wlr_box rec_box(int i) {
	int w, h; rec_size(&w, &h);
	if (oneui()) {             /* i = 0 is the latest app, in the middle; older ones to the left */
		int x = (G.W - w) / 2 - i * (w + OU_GAP) + (int)U.rec_scroll;
		int y = (G.H - BAR_H - h) / 2 + 18;
		return (struct wlr_box){ x + (int)U.rc[i].ox, y + (int)U.rc[i].dx, w, h };
	}
	int y = G.H - BAR_H - 70 - (i + 1) * (h + 18) + (int)U.rec_scroll;
	return (struct wlr_box){ 190 + (int)U.rc[i].dx, y, w, h };
}

/* ================================================================== apply animated values */
static void drawer_open(bool open);
static void resize_end(void);
static void trash_apply(void);
static void card_hide(void) {
	U.card_on = false;
	wlr_scene_node_set_enabled(&U.card_tree->node, false);
	if (U.card) { wlr_scene_node_destroy(&U.card->node); U.card = NULL; }
	U.card_view = NULL; U.card_app = NULL;
}
/* screen off: a black cover over everything fades in, then the backlight goes off (main.c) */
static struct wlr_scene_rect *sfade; static double sfade_a;
void ui_screen_fade_out(tween_done_fn done) {
	if (!sfade) { float c[4] = { 0, 0, 0, 0 }; sfade = wlr_scene_rect_create(&G.scene->tree, 8192, 8192, c); }
	wlr_scene_node_raise_to_top(&sfade->node);
	sfade_a = 0; tween(&sfade_a, 1, 130, done, NULL);
}
void ui_screen_fade(int v) {           /* -1: off now (the cover is no longer needed under a black screen), 0: gone */
	tween_stop(&sfade_a); sfade_a = 0; ui_apply(); schedule_frame();
}
static void sfade_apply(void) {
	if (!sfade) return;
	wlr_scene_node_set_enabled(&sfade->node, sfade_a > 0.001);
	float c[4] = { 0, 0, 0, sfade_a > 1 ? 1 : sfade_a }; wlr_scene_rect_set_color(sfade, c);
}
static void hz_apply(void);
static void gsw_apply(void);
static void ed_apply(void);
static void ed_map(double x, double y, double *X, double *Y);
static double ed_k(void);
void ui_apply(void) {
	if (!G.W) return;
	if (U.bar) wlr_scene_node_set_enabled(&U.bar->node, !fs_hides_bar() && !G.setup);
	if (G.setup) wlr_scene_node_set_enabled(&G.t_bg->node, false);   /* setup: only its window, on black */
	for (int p = 0; p < U.pages; p++) if (U.ptree[p]) wlr_scene_node_set_position(&U.ptree[p]->node, p * G.W + (int)U.home_off, U.grid_y);
	for (int p = 0; p < U.pages; p++) if (U.ptree_b[p]) wlr_scene_node_set_position(&U.ptree_b[p]->node, p * G.W + (int)U.home_off, U.grid_y);
	/* apps screen in/out: enter_tabcontent (alpha 0->1, scale 0.9->1, translationY 150->0) over exit_home_view
	 * (alpha 1->0, scale 1->0.8). Only existing buffers are scaled and faded, nothing is redrawn. */
	double dp = U.drawer_p;
	double hz = 1 - 0.2 * dp, ha = 1 - dp, cx = G.W / 2.0, cy = (G.H - BAR_H) / 2.0;
	bool zoom = dp > 0.001 && dp < 0.999;
	for (int i = 0; i < U.nitems; i++) {
		struct hitem *it = &U.items[i];
		if (!it->sb) continue;
		if (it->page != U.page && !(U.pz > 0.001 && !zoom)) {   /* back to full size after a page swipe */
			if (it->sb->dst_width) { wlr_scene_buffer_set_dest_size(it->sb, 0, 0); wlr_scene_node_set_position(&it->sb->node, 4 + it->col * U.cell_w, it->row * U.cell_h); }
			continue;
		}
		int w = it->w * U.cell_w, h = it->h * U.cell_h;
		if (U.pz > 0.001 && !zoom && U.ek < 0.001) {   /* page swipe: each page shrinks around its own centre */
			double pk = 1 - 0.2 * U.pz, pcx = it->page * G.W + U.home_off + G.W / 2.0, pcy = U.grid_y + (G.H - BAR_H - U.grid_y) / 2.0;
			double ax = it->page * G.W + U.home_off + 4 + it->col * U.cell_w, ay = U.grid_y + it->row * U.cell_h;
			wlr_scene_buffer_set_dest_size(it->sb, w * pk < 1 ? 1 : w * pk, h * pk < 1 ? 1 : h * pk);
			wlr_scene_node_set_position(&it->sb->node, pcx + (ax - pcx) * pk - (it->page * G.W + U.home_off), pcy + (ay - pcy) * pk - U.grid_y);
			wlr_scene_buffer_set_opacity(it->sb, ha);
			continue;
		}
		double ax = U.page * G.W + U.home_off + 4 + it->col * U.cell_w, ay = U.grid_y + it->row * U.cell_h;
		double tx = U.page * G.W + U.home_off, ty = U.grid_y;
		if (zoom) {
			wlr_scene_buffer_set_dest_size(it->sb, w * hz < 1 ? 1 : w * hz, h * hz < 1 ? 1 : h * hz);
			wlr_scene_node_set_position(&it->sb->node, cx + (ax - cx) * hz - tx, cy + (ay - cy) * hz - ty);
		} else if (U.ek > 0.001) {   /* TouchWiz edit mode: the page at its small size */
			double X, Y, k = ed_k(); ed_map(ax, ay, &X, &Y);
			wlr_scene_buffer_set_dest_size(it->sb, w * k < 1 ? 1 : w * k, h * k < 1 ? 1 : h * k);
			wlr_scene_node_set_position(&it->sb->node, X - tx, Y - ty);
		} else {
			wlr_scene_buffer_set_dest_size(it->sb, 0, 0);
			wlr_scene_node_set_position(&it->sb->node, ax - tx, ay - ty);
		}
		wlr_scene_buffer_set_opacity(it->sb, ha);
	}
	/* edit mode: the other pages stay hidden (the photo: only the small page between the edges) */
	for (int i = 0; i < U.nitems; i++) if (U.items[i].sb && U.items[i].page != U.page && !(g.kind == T_DRAG && U.drag == i))
		wlr_scene_node_set_enabled(&U.items[i].sb->node, U.ek < 0.001);
	struct wlr_scene_buffer *fixed[2] = { U.hotseat, U.indicator };
	for (int k = 0; k < 2; k++) if (fixed[k]) {
		struct wlr_box b = k == 0 ? U.hs_box : (struct wlr_box){ 0, 0, G.W, TOP_H };
		if (b.width <= 0) continue;
		if (zoom) { wlr_scene_buffer_set_dest_size(fixed[k], b.width * hz, b.height * hz); wlr_scene_node_set_position(&fixed[k]->node, cx + (b.x - cx) * hz, cy + (b.y - cy) * hz); }
		else { wlr_scene_buffer_set_dest_size(fixed[k], 0, 0); wlr_scene_node_set_position(&fixed[k]->node, b.x, b.y); }
		wlr_scene_buffer_set_opacity(fixed[k], ha);
	}
	ed_apply();
	double dz = 0.9 + 0.1 * dp, dty = 150 * (1 - dp);
	int dh = G.H - BAR_H - U.dgrid_y - 30;
	for (int p = 0; p < U.dpages; p++) if (U.drawer_pages[p]) {
		double px = p * G.W + U.drawer_off;
		if (zoom) { wlr_scene_buffer_set_dest_size(U.drawer_pages[p], G.W * dz, dh * dz); wlr_scene_node_set_position(&U.drawer_pages[p]->node, px + G.W * (1 - dz) / 2, U.dgrid_y + dty + dh * (1 - dz) / 2); }
		else if (U.pz > 0.001) { double pk = 1 - 0.2 * U.pz; wlr_scene_buffer_set_dest_size(U.drawer_pages[p], G.W * pk, dh * pk); wlr_scene_node_set_position(&U.drawer_pages[p]->node, px + G.W * (1 - pk) / 2, U.dgrid_y + dh * (1 - pk) / 2); }
		else { wlr_scene_buffer_set_dest_size(U.drawer_pages[p], 0, 0); wlr_scene_node_set_position(&U.drawer_pages[p]->node, (int)px, U.dgrid_y); }
		wlr_scene_buffer_set_opacity(U.drawer_pages[p], dp);
	}
	if (U.drawer_top) wlr_scene_buffer_set_opacity(U.drawer_top, dp);
	if (U.drawer_dots) wlr_scene_buffer_set_opacity(U.drawer_dots, dp);
	{ float d[4] = { 0, 0, 0, 0.12 * dp }; wlr_scene_rect_set_color(U.drawer_dim, d); }   /* 4.0.4: the apps stand on the wallpaper */
	wlr_scene_node_set_enabled(&U.home->node, !G.setup && (((G.mode == MODE_HOME || G.mode == MODE_DRAWER) && dp < 0.999) || (U.card_on && G.mode != MODE_DRAWER)));
	wlr_scene_node_set_enabled(&U.drawer->node, dp > 0.001 && G.mode != MODE_APP);
	if (U.card_on) {
		double w = U.cb.w < 1 ? 1 : U.cb.w, h = U.cb.h < 1 ? 1 : U.cb.h;
		wlr_scene_node_set_enabled(&U.card_tree->node, true);
		wlr_scene_node_set_position(&U.card_tree->node, U.cb.x, U.cb.y);
		if (U.card) { wlr_scene_buffer_set_dest_size(U.card, w, h); wlr_scene_buffer_set_opacity(U.card, U.cb.a); }
		bool colour = !U.card;
		wlr_scene_node_set_enabled(&U.card_rect->node, colour);
		wlr_scene_node_set_enabled(&U.card_icon->node, colour);
		if (colour) {
			wlr_scene_rect_set_size(U.card_rect, w, h);
			float c[4] = { 0.08 * U.cb.a, 0.08 * U.cb.a, 0.08 * U.cb.a, U.cb.a };
			wlr_scene_rect_set_color(U.card_rect, c);
			double is = fmin(ICON, fmin(w, h));
			wlr_scene_buffer_set_dest_size(U.card_icon, is < 1 ? 1 : is, is < 1 ? 1 : is);
			wlr_scene_buffer_set_opacity(U.card_icon, U.cb.a);
			wlr_scene_node_set_position(&U.card_icon->node, (w - is) / 2, (h - is) / 2);
		}
	} else wlr_scene_node_set_enabled(&U.card_tree->node, false);
	/* overlays */
	bool rec = U.rec_p > 0.001;
	wlr_scene_node_set_enabled(&U.rec_tree->node, rec);
	if (rec && oneui()) for (int i = 0; i < U.nrc; i++) {
		struct wlr_box b = rec_box(i);
		wlr_scene_node_set_position(&U.rc[i].t->node, b.x, b.y + (1 - U.rec_p) * 40);
		double a = U.rc[i].a * U.rec_p;
		wlr_scene_buffer_set_opacity(U.rc[i].img, a); wlr_scene_buffer_set_opacity(U.rc[i].label, a);
	}
	else if (rec) for (int i = 0; i < U.nrc; i++) {
		struct wlr_box b = rec_box(i);
		wlr_scene_node_set_position(&U.rc[i].t->node, b.x - (1 - U.rec_p) * 300, b.y);
		double a = U.rc[i].a * U.rec_p;
		wlr_scene_buffer_set_opacity(U.rc[i].img, a); wlr_scene_buffer_set_opacity(U.rc[i].label, a);
		if (U.rc[i].frame) wlr_scene_buffer_set_opacity(U.rc[i].frame, a);
	}
	if (U.panel) {
		wlr_scene_node_set_enabled(&U.panel->node, U.panel_p > 0.001);
		wlr_scene_node_set_position(&U.panel->node, U.panel_x, (int)((1 - U.panel_p) * (U.panel_h + 10)));
	}
	if (U.rec_shade) wlr_scene_buffer_set_opacity(U.rec_shade, U.rec_p);
	if (U.rec_btns && oneui()) { wlr_scene_buffer_set_opacity(U.rec_btns, U.rec_p);
		if (ou_dim) { float d[4] = { 0, 0, 0, 0.42 * U.rec_p }; wlr_scene_rect_set_color(ou_dim, d); } }
	else if (U.rec_btns) { wlr_scene_buffer_set_opacity(U.rec_btns, U.rec_p); wlr_scene_node_set_position(&U.rec_btns->node, 20 - (1 - U.rec_p) * 300, G.H - BAR_H - 54); }
	double dim = fmax(oneui() ? 0 : U.rec_p * 0.15, U.panel_p * 0.35);
	if (G.mode == MODE_DRAWER) dim = fmax(dim, 0);
	wlr_scene_node_set_enabled(&U.dim->node, dim > 0.001);
	float dc[4] = { 0, 0, 0, dim }; wlr_scene_rect_set_color(U.dim, dc);
	if (U.tray) wlr_scene_node_set_enabled(&U.tray->node, U.ov == OV_TRAY);
	trash_apply();
	lock_apply();
	osk_frame();
	if (U.menu) wlr_scene_node_set_enabled(&U.menu->node, U.ov == OV_MENU);
	if (U.power) wlr_scene_node_set_enabled(&U.power->node, U.ov == OV_POWER);
	if (U.vol) wlr_scene_node_set_enabled(&U.vol->node, U.ov == OV_VOL);
	if (pw_top) { wlr_scene_node_set_enabled(&pw_top->node, U.ov == OV_POWER); if (U.ov == OV_POWER) wlr_scene_node_raise_to_top(&pw_top->node); }
	hz_apply();
	sfade_apply();
	gsw_apply();
}

/* ================================================================== modes */
static void overlay_close(void) {
	if (U.ov == OV_RECENTS) { tween(&U.rec_p, 0, 180, NULL, NULL); }
	if (U.ov == OV_PANEL) { tween(&U.panel_p, 0, 200, NULL, NULL); sound_play("tray_close"); }
	if (U.ov == OV_TRAY) { sound_play("tray_close"); U.ov = OV_NONE; draw_bar(); }
	U.ov = OV_NONE;
	ui_apply(); schedule_frame();
}
bool ui_overlay_open(void) { return U.ov != OV_NONE; }
bool ui_power_open(void) { return U.ov == OV_POWER; }
void ui_power_close(void) { if (U.ov == OV_POWER) overlay_close(); }
void ui_set_mode(enum mode m) {
	G.mode = m;
	if (m != MODE_APP && osk_visible()) osk_show(false);    /* home, recents, lock: the keyboard goes away with the app */
	if (m == MODE_APP) { tween_stop(&U.drawer_p); U.drawer_p = 0; }
	views_arrange();
	if (m == MODE_APP) {
		struct view *r = view_active(), *v, *f = r;
		wl_list_for_each(v, &G.views, link) if (v->mapped && view_root(v) == r) { f = v; break; }
		if (f) view_focus(f);
	} else focus_clear();
	ui_apply(); schedule_frame();
}
static void card_set_view(struct view *v, struct wlr_buffer *buf) {
	if (U.card) { wlr_scene_node_destroy(&U.card->node); U.card = NULL; }
	U.card_view = v; U.card_app = v ? v->app : NULL;
	if (buf) { U.card = wlr_scene_buffer_create(U.card_tree, buf); wlr_scene_node_lower_to_bottom(&U.card->node); }
	U.card_on = true;
}
static void card_animate_to(struct wlr_box to, double alpha, int ms, tween_done_fn done) {
	tween(&U.cb.x, to.x, ms, NULL, NULL); tween(&U.cb.y, to.y, ms, NULL, NULL);
	tween(&U.cb.w, to.width, ms, NULL, NULL); tween(&U.cb.h, to.height, ms, NULL, NULL);
	tween(&U.cb.a, alpha, ms, done, NULL);
}
/* alpha5, One UI 8/9: the window follows a spring from / to its icon (the alpha settles faster) */
static void card_spring_to(struct wlr_box to, double alpha, int ms, tween_done_fn done) {
	tween_ease(&U.cb.x, to.x, ms, EASE_SPRING, NULL, NULL); tween_ease(&U.cb.y, to.y, ms, EASE_SPRING, NULL, NULL);
	tween_ease(&U.cb.w, to.width, ms, EASE_SPRING, NULL, NULL); tween_ease(&U.cb.h, to.height, ms, EASE_SPRING, NULL, NULL);
	tween_ease(&U.cb.a, alpha, alpha < 0.5 ? ms * 7 / 10 : ms * 2 / 3, EASE_OUT, NULL, NULL);
	U.cb_t = 0; tween_ease(&U.cb_t, 1, ms, EASE_LINEAR, done, NULL);   /* "done" when the spring has settled */
}
/* Settings > Display > Transition: how an app comes in and goes away (zoom from its icon is TouchWiz's own) */
static int anim_style(void) {
	const char *s = cfg_get("anim_style", "touchwiz");
	return !strcmp(s, "fade") ? 1 : !strcmp(s, "slide") ? 2 : !strcmp(s, "side") ? 3 : !strcmp(s, "pop") ? 4 : !strcmp(s, "none") ? 5 : !strcmp(s, "zoom") ? 0 : !strcmp(s, "oneui") ? 7 : 6;
}
static struct box open_from(struct wlr_box icon, double a) {   /* where the card starts */
	struct wlr_box A = G.area;
	switch (anim_style()) {
	case 1: return (struct box){ A.x, A.y, A.width, A.height, 0 };
	case 2: return (struct box){ A.x, A.y + A.height, A.width, A.height, 1 };
	case 3: return (struct box){ A.x + A.width, A.y, A.width, A.height, 1 };
	case 4: return (struct box){ A.x + A.width * 0.1, A.y + A.height * 0.1, A.width * 0.8, A.height * 0.8, 0 };
	case 5: return (struct box){ A.x, A.y, A.width, A.height, 1 };
	case 6: return (struct box){ A.x, A.y, A.width, A.height, 0 };
	case 7: if (icon.width > 0) return (struct box){ icon.x, icon.y, icon.width, icon.height, 1 };
		return (struct box){ A.x + A.width * 0.35, A.y + A.height * 0.35, A.width * 0.3, A.height * 0.3, 0.6 };
	default: return (struct box){ icon.x, icon.y, icon.width, icon.height, a };
	}
}
static void hz_in_start(void *d);
static bool hz_grab(void);
static void hz_end(void *d);
static struct wlr_box find_icon_box(struct app *a);
/* One UI: the home screen goes back a little (smaller, darker) while the app grows out of its icon, and comes
 * forward again while the app flies back into it */
#define OU_MS 480
static void ou_home(bool out) {
	if (G.mode == MODE_APP || !hz_grab()) return;
	if (out) { U.hz_s = 1; U.hz_a = 1; tween_ease(&U.hz_s, 0.92, OU_MS, EASE_OUT, NULL, NULL); tween_ease(&U.hz_a, 0, OU_MS * 3 / 4, EASE_OUT, hz_end, NULL); }
	else { U.hz_s = 0.92; U.hz_a = 0.25; tween_ease(&U.hz_s, 1, OU_MS, EASE_SPRING, NULL, NULL); tween_ease(&U.hz_a, 1, OU_MS * 2 / 3, EASE_OUT, hz_end, NULL); }
}
static void splash_fade_done(void *d);
static void ou_open_done(void *d) {   /* the spring has settled: the window that came meanwhile takes the screen */
	struct view *v = U.ou_wait; U.ou_wait = NULL;
	if (!v || !v->mapped) return;
	wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
	if (U.hz_on) { tween_stop(&U.hz_a); tween_stop(&U.hz_s); hz_end(NULL); }
	if (U.ov != OV_NONE) overlay_close();
	views_arrange(); view_focus(v); ui_set_mode(MODE_APP);
	U.card_on = true; tween(&U.cb.a, 0, 160, splash_fade_done, NULL);
}
static void card_open(int ms, tween_done_fn done) {
	if (anim_style() == 7) { ou_home(true); card_spring_to(G.area, 1, OU_MS, done ? done : ou_open_done); return; }
	card_animate_to(G.area, 1, anim_style() == 5 ? 0 : ms, done);
}
static void card_close(int ms, tween_done_fn done) {   /* the card goes away (home, the app closed itself) */
	if (anim_style() == 6 && G.mode != MODE_APP && hz_grab()) {
		U.hz_s = 1.1; U.hz_a = 0;
		card_animate_to(G.area, 0, 90, hz_in_start); U.hz_done = done;
		return;
	}
	struct wlr_box A = G.area, c = { A.x + A.width / 4, A.y + A.height / 4, A.width / 2, A.height / 2 };
	double a = 0;
	if (anim_style() == 7) {   /* One UI: back into the icon (or the middle, smaller, when it has none on this page) */
		struct wlr_box ic = find_icon_box(U.card_app);
		if (!ic.width) ic = (struct wlr_box){ A.x + A.width * 3 / 8, A.y + A.height * 3 / 8, A.width / 4, A.height / 4 };
		ou_home(false); card_spring_to(ic, 0, OU_MS, done); return;
	}
	switch (anim_style()) {
	case 1: c = A; break;
	case 2: c = (struct wlr_box){ A.x, A.y + A.height, A.width, A.height }; a = 1; break;
	case 3: c = (struct wlr_box){ A.x + A.width, A.y, A.width, A.height }; a = 1; break;
	case 4: c = (struct wlr_box){ A.x + A.width / 10, A.y + A.height / 10, A.width * 8 / 10, A.height * 8 / 10 }; break;
	case 5: ms = 0; break;
	case 6: c = A; ms = 90; break;
	}
	card_animate_to(c, a, ms, done);
}
/* ---- the P3110 transition (0.14, from a slow-motion film of the tablet):
 * open:  the home items grow to 110 % and fade out in ~130 ms; the app fades in over them at full size (~100 ms)
 * close: the app fades out (~90 ms), the wallpaper shows alone a moment, then the items come back from 110 % to 100 % (~200 ms) */
static void hz_end(void *d) {
	U.hz_on = false;
	if (U.hz) { wlr_scene_node_destroy(&U.hz->node); U.hz = NULL; }
	ui_apply(); schedule_frame();
}
static bool hz_grab(void) {             /* a picture of what is on the screen under the app: the home page or the apps screen */
	if (!U.hz_tree) { U.hz_tree = wlr_scene_tree_create(&G.scene->tree); wlr_scene_node_place_above(&U.hz_tree->node, &G.t_home->node); }
	struct wlr_scene_tree *src = G.mode == MODE_DRAWER ? U.drawer : U.home;
	struct wlr_buffer *b = tree_snapshot(src, src == U.home ? (void *)U.front : NULL);
	if (!b) return false;
	if (U.hz) wlr_scene_node_destroy(&U.hz->node);
	U.hz = wlr_scene_buffer_create(U.hz_tree, b); wlr_buffer_drop(b);
	U.hz_src = src; U.hz_on = true;
	return true;
}
static void hz_open_finish(void *d) {
	tween_done_fn f = U.hz_after; U.hz_after = NULL;
	hz_end(NULL);
	if (f) f(NULL);
}
static void hz_card_in(void *d) {         /* the items are gone: the app fades in over the bare wallpaper */
	tween_done_fn f = U.hz_open_done; U.hz_open_done = NULL;
	if (!U.card_on || (!U.splash && !f)) { hz_end(NULL); return; }   /* the app was quicker: it is already in front */
	U.hz_after = f;
	card_open(110, hz_open_finish);
}
static bool hz_out(tween_done_fn open_done_fn) {   /* app opening: the items go, then the app fades in */
	if (!hz_grab()) return false;
	U.hz_open_done = open_done_fn;
	U.hz_s = 1; U.hz_a = 1;
	tween(&U.hz_s, 1.1, 130, NULL, NULL); tween(&U.hz_a, 0, 120, hz_card_in, NULL);
	return true;
}
static void hz_in_start(void *d) {
	tween_done_fn done = U.hz_done; U.hz_done = NULL;
	if (done) done(NULL);
	if (!U.hz_on) return;
	tween(&U.hz_s, 1, 220, NULL, NULL); tween(&U.hz_a, 1, 200, hz_end, NULL);
}
static void hz_apply(void) {
	if (!U.hz_tree) return;
	wlr_scene_node_set_enabled(&U.hz_tree->node, U.hz_on && U.hz);
	if (!U.hz_on || !U.hz) return;
	wlr_scene_node_set_enabled(&U.hz_src->node, false);
	int w = G.W * U.hz_s, h = G.H * U.hz_s;
	wlr_scene_buffer_set_dest_size(U.hz, w, h);
	wlr_scene_node_set_position(&U.hz->node, (G.W - w) / 2, (G.H - h) / 2);
	wlr_scene_buffer_set_opacity(U.hz, U.hz_a < 0 ? 0 : U.hz_a > 1 ? 1 : U.hz_a);
}
static void open_done(void *d) {
	struct view *v = U.card_view; card_hide();
	if (v && v->mapped) { view_focus(v); ui_set_mode(MODE_APP); } else if (!U.splash) ui_set_mode(MODE_HOME);
}
static void home_done(void *d) { card_hide(); ui_apply(); }
static struct wlr_box centre_box(void) { return (struct wlr_box){ G.area.x + G.area.width / 4, G.area.y + G.area.height / 4, G.area.width / 2, G.area.height / 2 }; }

void ui_go_home(void) {
	if (U.ov != OV_NONE) overlay_close();
	resize_end();
	if (G.mode == MODE_DRAWER) { drawer_open(false); return; }
	if (U.splash) {
		/* home while the app is still opening (before its window was drawn): the opening animation is stopped
		 * completely; its "done" steps would otherwise never run and the home items stay hidden (only the wallpaper) */
		U.splash = false; U.pending = NULL; U.ou_wait = NULL;
		tween_stop(&U.cb_t); tween_stop(&U.cb.x); tween_stop(&U.cb.y); tween_stop(&U.cb.w); tween_stop(&U.cb.h);
		if (U.hz_on) { tween_stop(&U.hz_a); tween_stop(&U.hz_s); U.hz_open_done = U.hz_after = NULL; U.hz_s = 1; U.hz_a = 1; hz_end(NULL); }
		tween(&U.cb.a, 0, 180, home_done, NULL); ui_set_mode(MODE_HOME); return;
	}
	if (G.mode == MODE_APP) {
		struct view *v = view_active();
		if (v) {
			view_take_thumb(v);
			struct wlr_buffer *b = view_snapshot(v, 1.0);
			card_set_view(v, b); if (b) wlr_buffer_drop(b);
			U.cb = (struct box){ G.area.x, G.area.y, G.area.width, G.area.height, 1 };
			ui_set_mode(MODE_HOME);
			card_close(230, home_done);
			return;
		}
	}
	if (G.mode == MODE_HOME) {     /* home again: back to the middle page */
		int mid = U.pages / 2;
		if (U.page != mid) { U.page = mid; tween(&U.home_off, -mid * G.W, 300, NULL, NULL); draw_indicator(); }
	}
	ui_set_mode(MODE_HOME);
}
void ui_go_recents(void) {
	if (U.ov == OV_RECENTS) { overlay_close(); return; }
	if (U.ov != OV_NONE) overlay_close();
	struct view *v = view_active();
	if (G.mode == MODE_APP && v) view_take_thumb(v);
	U.rec_scroll = 0;
	rec_build();
	U.ov = OV_RECENTS;
	wlr_scene_node_raise_to_top(&U.rec_tree->node);
	if (U.bar && oneui()) wlr_scene_node_raise_to_top(&U.bar->node);   /* One UI keeps the navigation bar */
	tween(&U.rec_p, 1, 220, NULL, NULL);
	if (G.mode == MODE_APP) focus_clear();
}
static void drawer_open(bool open) {
	if (open) {
		if (G.mode != MODE_DRAWER) { drawer_build(); U.drawer_off = -U.dpage * G.W; }
		ui_set_mode(MODE_DRAWER);
		tween(&U.drawer_p, 1, 300, NULL, NULL);          /* config_workspaceUnshrinkTime 300 */
	} else {
		ui_set_mode(MODE_HOME);
		tween(&U.drawer_p, 0, 260, NULL, NULL);
	}
}
void ui_bar_redraw(void) { if (G.W) draw_bar(); }
void ui_back_key(void) {
	if (osk_visible() && !lock_active()) { osk_show(false); return; }   /* Android: back hides the keyboard first */
	if (U.ov != OV_NONE) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); return; }
	if (G.mode == MODE_DRAWER) { drawer_open(false); return; }
	struct view *r = NULL, *v; bool dialog = false;
	wl_list_for_each(v, &G.views, link) if (v->mapped) { r = view_root(v); break; }
	if (r && r->floating && !r->minimized) {            /* a pop-up window has the focus: back goes to it */
		wl_list_for_each(v, &G.views, link) if (v->mapped && v->parent && view_root(v) == r) dialog = true;
		send_key(dialog ? KEY_ESC : KEY_BACK); return;
	}
	if (G.mode != MODE_APP) return;
	r = view_active();
	wl_list_for_each(v, &G.views, link) if (v->mapped && v->parent && view_root(v) == r) dialog = true;
	send_key(dialog ? KEY_ESC : KEY_BACK);
}

static void panel_states_done(const char *out, void *d) { U.wifi = strstr(out, "enabled") != NULL; panel_draw(); schedule_frame(); }
static void mute_done(const char *out, void *d) { U.mute = strstr(out, "MUTED") != NULL; panel_draw(); schedule_frame(); }
static void panel_open(void) {
	if (U.ov == OV_PANEL) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); return; }
	if (U.ov != OV_NONE) overlay_close();
	int max = 255, b = backlight_get(&max); if (b >= 0 && max > 0) U.brightness = (double)b / max;
	U.bt = false;
	for (int i = 0; i < 16; i++) {
		char p[128], t[32]; snprintf(p, sizeof p, "/sys/class/rfkill/rfkill%d/type", i);
		if (!read_str(p, t, sizeof t)) continue;
		if (!strcmp(t, "bluetooth")) { snprintf(p, sizeof p, "/sys/class/rfkill/rfkill%d/soft", i); U.bt = read_int(p, 1) == 0; }
	}
	panel_draw();
	U.ov = OV_PANEL;
	wlr_scene_node_raise_to_top(&U.panel->node);
	if (U.bar) wlr_scene_node_raise_to_top(&U.bar->node);   /* the panel slides out from under the bar (Android 4 tablet) */
	tween(&U.panel_p, 1, 220, NULL, NULL);
	sound_play("tray_open");
	run_cmd("nmcli -t -f WIFI radio", panel_states_done, NULL);
	run_cmd("wpctl get-volume @DEFAULT_AUDIO_SINK@", mute_done, NULL);
	run_cmd("nmcli -t -f ACTIVE,SSID dev wifi", wifi_name_done, NULL);
}

/* ================================================================== launching */
static struct wl_event_source *splash_timer;
static int splash_check(void *d) {
	if (!U.splash) return 0;
	static double gone_t;   /* when the started process ended */
	bool dead = U.pending_pid > 0 && kill(U.pending_pid, 0) != 0;
	if (dead) { U.pending_pid = -1; gone_t = now_ms(); }
	/* a launcher script may hand over to another process: give that one 6 s to show a window, not 90 */
	bool gone_long = U.pending_pid < 0 && gone_t > U.pending_t && now_ms() - gone_t > 6000;
	if (gone_long || now_ms() - U.pending_t > 90000) {
		wlr_log(WLR_INFO, "%s did not open a window", U.pending ? U.pending->name : "app");
		ui_go_home();
		ui_toast("The app did not start");
		return 0;
	}
	wl_event_source_timer_update(splash_timer, 1000);
	return 0;
}
static void launch_ex(struct app *a, struct wlr_box from, const char *override) {
	if (U.ov != OV_NONE) overlay_close();
	struct view *roots[24]; int n = views_roots(roots, 24);
	for (int i = 0; i < n; i++) if (roots[i]->app && !strcmp(roots[i]->app->id, a->id)) {
		struct view *v = roots[i];
		if (override) { char c[1100]; snprintf(c, sizeof c, "exec %s", override); spawn(c); }   /* single-instance apps take the arguments */
		if (v->floating) { float_restore(v); return; }
		card_set_view(v, v->thumb);
		U.cb = open_from(from, 0.2);
		wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
		bool tz = anim_style() == 6 && G.mode != MODE_APP && hz_out(open_done);
		G.mode = MODE_HOME; ui_apply();
		if (!tz) card_open(220, open_done);
		return;
	}
	char cmd[1200];
	if (override) snprintf(cmd, sizeof cmd, "exec %s", override);
	else if (a->terminal) snprintf(cmd, sizeof cmd, "exec x-terminal-emulator -e %s", a->exec);
	else snprintf(cmd, sizeof cmd, "exec %s", a->exec);
	U.pending = a; U.pending_t = now_ms(); U.pending_pid = spawn(cmd); U.pending_float = false;
	card_set_view(NULL, NULL); U.card_app = a;
	U.card_icon = sbuf_set(U.card_icon, U.card_tree, app_icon(a));
	U.cb = open_from(from, 0.3);
	if (!(anim_style() == 6 && G.mode != MODE_APP && hz_out(NULL))) card_open(220, NULL);
	U.splash = true;
	ui_apply();
	if (!splash_timer) splash_timer = wl_event_loop_add_timer(G.loop, splash_check, NULL);
	wl_event_source_timer_update(splash_timer, 1000);
}
static void launch(struct app *a, struct wlr_box from) { launch_ex(a, from, NULL); }
bool ui_pending_float(void) { return U.pending && U.pending_float && now_ms() - U.pending_t < 60000; }
/* a mini app: opens (or comes back) as a pop-up window, without the full-screen opening card */
static void launch_float(struct app *a) {
	if (U.ov != OV_NONE) overlay_close();
	struct view *roots[24]; int n = views_roots(roots, 24);
	for (int i = 0; i < n; i++) if (roots[i]->app && !strcmp(roots[i]->app->id, a->id)) {
		struct view *v = roots[i];
		if (!v->floating && G.mode == MODE_APP && view_active() == v) return;   /* already in front, full screen */
		view_set_floating(v, true); float_any_redraw();
		if (G.mode == MODE_APP && !view_active()) ui_set_mode(MODE_HOME);
		draw_bar(); return;
	}
	char cmd[1200];
	if (a->terminal) snprintf(cmd, sizeof cmd, "exec x-terminal-emulator -e %s", a->exec);
	else snprintf(cmd, sizeof cmd, "exec %s", a->exec);
	U.pending = a; U.pending_t = now_ms(); U.pending_pid = spawn(cmd); U.pending_float = true;
	sound_play("tray_open");
}
static void launch_id(const char *id) {
	struct app *a = app_find(id);
	if (a) launch(a, centre_box());
	else { char c[300]; snprintf(c, sizeof c, "exec %s", id); spawn(c); }
}
void ui_launch_id(const char *id) { if (U.ov != OV_NONE) overlay_close(); launch_id(id); }
/* test hook: open any command like an app (full-screen card) */
void ui_launch_cmd(const char *cmd) {
	static struct app t[8]; static int ti;
	struct app *a = app_find(cmd);
	if (!a) {
		a = &t[ti++ & 7]; free(a->id); free(a->exec);
		char id[200]; snprintf(id, sizeof id, "%s", cmd); id[strcspn(id, " ")] = 0;
		a->id = strdup(id); a->exec = strdup(cmd); a->name = a->id; a->icon = (char *)"application-x-executable";
	}
	if (U.ov != OV_NONE) overlay_close();
	launch(a, centre_box());
}
static void splash_fade_done(void *d) { card_hide(); ui_apply(); }

void ui_view_mapped(struct view *v) {
	if (v->parent) { views_arrange(); if (G.mode == MODE_APP && view_root(v) == view_active()) view_focus(v); return; }
	bool wanted = false, was_splash = U.splash;
	if (U.pending && U.pending_float && (v->app == U.pending || (U.pending_pid > 0 && v->pid == U.pending_pid) || (!v->app && now_ms() - U.pending_t < 120000))) {
		if (!v->app) v->app = U.pending;
		U.pending = NULL; U.pending_float = false;
		view_set_floating(v, true); float_any_redraw();
		if (U.ov == OV_RECENTS) { rec_build(); ui_apply(); }
		redraw_type(IT_TASKS);
		return;
	}
	if (U.pending && (v->app == U.pending || (U.pending_pid > 0 && v->pid == U.pending_pid) || (!v->app && now_ms() - U.pending_t < 120000))) {
		if (!v->app) v->app = U.pending;
		wanted = U.splash; U.pending = NULL;
	} else if (G.mode == MODE_APP || G.kiosk) wanted = true;   /* setup / second desktop: its window is the screen */
	else {
		extern pid_t closing_pid; extern double closing_t;
		if (v->pid > 0 && v->pid == closing_pid && now_ms() - closing_t < 8000) { wanted = true; card_hide(); }
	}
	if (wanted && was_splash && anim_style() == 7 && U.card_on && U.cb_t < 0.999) {
		/* One UI: the window is still growing out of the icon: it takes over when the spring has settled */
		U.splash = false; U.ou_wait = v; views_arrange(); redraw_type(IT_TASKS); return;
	}
	if (wanted) {
		wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
		U.splash = false;
		if (U.hz_on) { tween_stop(&U.hz_a); tween_stop(&U.hz_s); U.hz_open_done = U.hz_after = NULL; hz_end(NULL); }
		if (U.ov != OV_NONE) overlay_close();
		views_arrange(); view_focus(v); ui_set_mode(MODE_APP);
		if (was_splash) { U.card_on = true; tween(&U.cb.a, 0, 200, splash_fade_done, NULL); }
	} else views_arrange();
	if (U.ov == OV_RECENTS) { rec_build(); ui_apply(); }
	redraw_type(IT_TASKS);
}
void ui_view_gone(struct view *v) {
	redraw_type(IT_TASKS);
	if (g.kind == T_FLOAT && g.fv == v) { g.kind = T_EAT; g.fv = NULL; }
	if (v->floating) draw_bar();
	if (U.card_view == v) U.card_view = NULL;
	if (U.ou_wait == v) U.ou_wait = NULL;
	if (U.ov == OV_RECENTS) { for (int i = 0; i < U.nrc; i++) if (U.rc[i].v == v) { g.kind = T_NONE; rec_build(); ui_apply(); break; } }
	if (G.mode == MODE_APP && !v->parent) {
		struct view *a = view_active();
		if (!a || a == v) {
			/* the app closed itself (Back on its first page, its own Quit): it goes at once, its card shrinks away */
			if (v->app && !v->floating && !U.card_on && cfg_get("close_anim", "1")[0] == '1') {
				card_set_view(NULL, NULL); U.card_app = v->app;
				U.card_icon = sbuf_set(U.card_icon, U.card_tree, app_icon(v->app));
				U.cb = (struct box){ G.area.x, G.area.y, G.area.width, G.area.height, 1 };
				ui_set_mode(MODE_HOME);
				card_close(170, home_done);
				return;
			}
			ui_set_mode(MODE_HOME);
		} else views_arrange();
	} else views_arrange();
}

/* an app uses more memory than the limit (main.c): ask in a pop-up whether to close it */
void ui_ram_warn(struct view *v, long mb) {
	static struct app ra = { .id = "goya-ramwarn", .name = "Memory", .icon = "goya-settings" };
	static char exec[700]; char *q = NULL;
	{ const char *n = v->app->name ? v->app->name : v->app->id; size_t l = strlen(n); q = malloc(l * 4 + 3); char *o = q; *o++ = '\'';
	  for (const char *c = n; *c; c++) { if (*c == '\'') { memcpy(o, "'\\''", 4); o += 4; } else *o++ = *c; } *o++ = '\''; *o = 0; }
	snprintf(exec, sizeof exec, "goya-ramwarn %s %d %ld %s", v->app->id, (int)v->pid, mb, q); free(q);
	ra.exec = exec;
	wlr_log(WLR_INFO, "%s uses %ld MB: asking", v->app->id, mb);
	launch_float(&ra);
}

/* ================================================================== actions */
static int shot_cb(void *d);
static struct wl_event_source *shot_timer;
static int shot_cb(void *d) {
	run_cmd("mkdir -p \"$HOME/Pictures/Screenshots\" && grim \"$HOME/Pictures/Screenshots/Screenshot-$(date +%Y%m%d-%H%M%S).png\" && echo ok", NULL, NULL);
	sound_play("screenshot");
	ui_toast("Screenshot saved to Pictures/Screenshots");
	return 0;
}
static void bri_set(double v, bool force) {
	if (v < 0.03) v = 0.03;
	if (v > 1) v = 1;
	U.brightness = v;
	double t = now_ms();
	if (force || t - U.last_bri_t > 70) { int max = 255; backlight_get(&max); backlight_set((int)(v * max + 0.5)); U.last_bri_t = t; }
}
static void panel_tap(int h, double x, double y) {
	switch (h) {
	case 0: U.wifi = !U.wifi; run_cmd(U.wifi ? "nmcli radio wifi on" : "nmcli radio wifi off", NULL, NULL); break;
	case 1: U.gps = !U.gps; cfg_set("gps", U.gps ? "1" : "0"); break;   /* no GPS chip: the location setting used by weather */
	case 2: U.mute = !U.mute; run_cmd(U.mute ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1" : "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0", NULL, NULL); break;
	case 3: overlay_close(); U.panel_p = 0; set_rotation(G.rotation == 0 || G.rotation == 180 ? 90 : 0); return;
	case 4: U.bt = !U.bt; run_cmd(U.bt ? "systemctl start bluetooth; rfkill unblock bluetooth; sleep 1; bluetoothctl power on" : "bluetoothctl power off; rfkill block bluetooth; systemctl stop bluetooth", NULL, NULL);   /* bluetoothd runs only while Bluetooth is on */ break;
	case 11: overlay_close(); launch_id(cfg_get("settings_app", "goya-settings")); return;
	case 12: overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); return;
	case 14: overlay_close(); ui_power_menu(); return;
	case 13: notify_clear_all(); break;
	case 20: if (MEDIA.prev) media_cmd("Previous"); break;
	case 21: media_cmd("PlayPause"); break;
	case 22: if (MEDIA.next) media_cmd("Next"); break;
	case 23: if (MEDIA.desktop[0]) { struct app *a = app_find(MEDIA.desktop); overlay_close(); if (a) launch(a, centre_box()); } break;
	default:
		if (h >= 100) {
			struct notif *n = &notifs[h - 100];
			char de[128]; snprintf(de, sizeof de, "%s", n->desktop);
			notify_dismiss(h - 100, true);
			overlay_close();
			if (de[0]) { struct app *a = app_find(de); if (a) launch(a, centre_box()); }
			else if (G.mode == MODE_APP) ui_set_mode(MODE_APP);
			return;
		}
		return;
	}
	panel_draw(); schedule_frame();
}
static void resize_start(int i);
static void menu_tap(int i) {
	overlay_close();
	if (U.menu_kind == 2) {
		if (i < 0 || !dmenu_on[i]) { if (i >= 0) ui_toast("Not available on Goya"); return; }
		if (i == 1) ui_toast("Touch and hold an app, then drag it to Uninstall");
		else if (i == 2) { U.dtab = U.dtab == 1 ? 0 : 1; U.dpage = 0; drawer_open(true); }
		return;
	}
	if (U.menu_kind == 1) {
		int it = U.menu_item;
		if (i == 0 && it >= 0 && it < U.nitems) {
			if (U.items[it].sb) wlr_scene_node_destroy(&U.items[it].sb->node);
			memmove(&U.items[it], &U.items[it + 1], (U.nitems - it - 1) * sizeof U.items[0]);
			U.nitems--; home_save(); draw_pages(); ui_apply();
		} else if (i == 1 && it >= 0) resize_start(it);
		return;
	}
	struct app *st = app_find("goya-settings");
	switch (i) {
	case 0: U.dtab = 2; U.dpage = 0; drawer_open(true); break;
	case 1: if (access("/usr/local/bin/goya-wallpaper", X_OK) == 0) ui_launch_cmd("goya-wallpaper"); else if (st) launch_ex(st, centre_box(), "goya-settings wallpaper"); break;
	case 2: if (st) launch_ex(st, centre_box(), "goya-settings lockscreen"); break;
	case 3: launch_id(cfg_get("settings_app", "goya-settings")); break;
	}
}

/* ================================================================== touch */
/* the speed of a flick: Android 4's VelocityTracker itself (lsq2, tw_aosp_scroll.h) on the touch's own time stamps;
 * px per ms for the shell's gestures */
static double up_t;
static void sample(double x, double y, uint32_t t) { aosp_vt_add(&g.vt, t, (float)x, (float)y); }
static void velocity(double *vx, double *vy) {
	float fx, fy; aosp_vt_velocity(&g.vt, &fx, &fy); *vx = fx / 1000.0; *vy = fy / 1000.0;
}
static int home_item_at(double x, double y) {
	for (int i = U.nitems - 1; i >= 0; i--) {
		if (U.items[i].page != U.page) continue;
		struct wlr_box b = item_box(&U.items[i], -U.page * G.W);
		if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height) return i;
	}
	return -1;
}
/* pressed state: the icon darkened through its own alpha (TouchWiz pressed icons), drawn over it */
static void press_icon(cairo_surface_t *ic, struct wlr_box b) {
	if (!ic || b.width <= 0) { if (U.press) wlr_scene_node_set_enabled(&U.press->node, false); return; }
	PAINT(U.press, G.t_ui, b.width, b.height, b.x, b.y, {
		double iw = cairo_image_surface_get_width(ic), ih = cairo_image_surface_get_height(ic), k = fmin(b.width / iw, b.height / ih);
		cairo_translate(cr, (b.width - iw * k) / 2, (b.height - ih * k) / 2); cairo_scale(cr, k, k);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45); cairo_mask_surface(cr, ic, 0, 0);
	});
	wlr_scene_node_set_enabled(&U.press->node, true);
	wlr_scene_node_raise_to_top(&U.press->node);
}
static void press_item(int i, bool on) { if (i >= 0 && i < U.nitems && U.items[i].sb) wlr_scene_buffer_set_opacity(U.items[i].sb, on ? 0.5 : 1); }
static int bar_button_at(double x) {
	for (int i = 0; i < n_bar_float; i++) if (fabs(x - bar_float_x[i]) < 24) return 10 + i;
	for (int i = 0; i < 5; i++) if (fabs(x - bar_btn_x[i]) < 38) return i;
	if (x > G.W - 300) return 5;      /* clock / notification area */
	return -1;
}

/* ------------------------------------------------------------------ remove bar + trash can (toolbar_ic_delete_*) */
static struct wlr_scene_buffer *trash_bin, *trash_lid;
static void removebar_draw(bool hot) {
	int w = G.W;
	PAINT(U.removebar, G.t_ui, w, DRAG_H, 0, 0, {
		if (!tw_fill(cr, "launcher/menu_edit_top_bg", 0, 0, w, DRAG_H)) {
			cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, DRAG_H);
			cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0.75); cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, 0.0);
			cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
		}
		bool app = U.drag >= 0 && U.drag < U.nitems && U.items[U.drag].type == IT_APP;
		if (hot && !U.over_uninst) { cairo_set_source_rgba(cr, 0.85, 0.15, 0.1, 0.25); cairo_rectangle(cr, 0, 0, app ? w * 0.62 : w, DRAG_H); cairo_fill(cr); }
		text(cr, "Remove", 20, 1, w / 2.0 + 34 - (app ? w * 0.12 : 0), DRAG_H / 2.0 - 13, 0, 0, 1, hot && !U.over_uninst ? 0.6 : 1, hot && !U.over_uninst ? 0.55 : 1, 1, true);
		if (app) {      /* ICS launcher: dragging an app also offers Uninstall */
			if (U.over_uninst) { cairo_set_source_rgba(cr, 0.85, 0.15, 0.1, 0.25); cairo_rectangle(cr, w * 0.62, 0, w * 0.38, DRAG_H); cairo_fill(cr); }
			cairo_set_source_rgba(cr, 1, 1, 1, 0.25); cairo_rectangle(cr, w * 0.62, 10, 1, DRAG_H - 20); cairo_fill(cr);
			text(cr, "Uninstall", 20, 1, w * 0.81, DRAG_H / 2.0 - 13, 0, 1, 1, U.over_uninst ? 0.6 : 1, U.over_uninst ? 0.55 : 1, 1, true);
		}
	});
	wlr_scene_node_raise_to_top(&U.removebar->node);
	double bx = w / 2.0 - 40 - (U.drag >= 0 && U.drag < U.nitems && U.items[U.drag].type == IT_APP ? w * 0.12 : 0), by = DRAG_H / 2.0 - 26;
	cairo_surface_t *bin = tw_img(hot ? "ics-launcher2/ic_delete_focus" : "ics-launcher2/ic_delete_normal");
	if (!bin) bin = tw_img(hot ? "launcher/toolbar_ic_delete_bin" : "launcher/toolbar_ic_delete_normal");
	if (bin) {
		if (trash_bin) wlr_scene_buffer_set_buffer(trash_bin, NULL);
		trash_bin = sbuf_set(trash_bin, G.t_ui, bin);
		wlr_scene_node_set_position(&trash_bin->node, bx, by);
		wlr_scene_node_set_enabled(&trash_bin->node, true);
		wlr_scene_node_raise_to_top(&trash_bin->node);
		cairo_surface_t *lid = tw_img("launcher/toolbar_ic_delete_lid");
		if (lid && hot) {
			trash_lid = sbuf_set(trash_lid, G.t_ui, lid);
			wlr_scene_node_set_enabled(&trash_lid->node, true);
			wlr_scene_node_raise_to_top(&trash_lid->node);
		} else if (trash_lid) wlr_scene_node_set_enabled(&trash_lid->node, false);
	} else {
		cairo_surface_t *cs = surf(52, 52); cairo_t *cr = cairo_create(cs);
		cairo_set_source_rgb(cr, 1, hot ? 0.4 : 1, hot ? 0.4 : 1); glyph(cr, "close", 26, 26, 30); cairo_destroy(cr);
		trash_bin = sbuf_set(trash_bin, G.t_ui, cs); cairo_surface_destroy(cs);
		wlr_scene_node_set_position(&trash_bin->node, bx, by); wlr_scene_node_set_enabled(&trash_bin->node, true);
		wlr_scene_node_raise_to_top(&trash_bin->node);
	}
}
static void trash_apply(void) {
	if (!trash_lid || !trash_bin) return;
	/* trashcan_lid_up: the lid lifts and tips (150 ms) */
	wlr_scene_node_set_position(&trash_lid->node, trash_bin->node.x + 4 * U.lid, trash_bin->node.y - 10 * U.lid);
}
static void trash_hide(void) {
	if (U.removebar) wlr_scene_node_set_enabled(&U.removebar->node, false);
	if (trash_bin) wlr_scene_node_set_enabled(&trash_bin->node, false);
	if (trash_lid) wlr_scene_node_set_enabled(&trash_lid->node, false);
}
static int bulge_step(void *d) {
	/* toolbar_ic_delete_bulge01..06: the can swallows the item */
	U.bulge_frame++;
	if (U.bulge_frame > 6) { trash_hide(); return 0; }
	char nm[80]; snprintf(nm, sizeof nm, "launcher/toolbar_ic_delete_bulge%02d", U.bulge_frame);
	cairo_surface_t *s = tw_img(nm);
	if (!s || !trash_bin) { trash_hide(); return 0; }
	trash_bin = sbuf_set(trash_bin, G.t_ui, s);
	if (trash_lid) wlr_scene_node_set_enabled(&trash_lid->node, false);
	wl_event_source_timer_update(U.bulge_timer, 45);
	schedule_frame();
	return 0;
}

/* ------------------------------------------------------------------ TouchWiz edit mode (SecLauncher2, the user's photo)
 * home_editbar_bg_normal across the top with home_ic_create_folder / create_page / info / ic_delete, a focus glow
 * (home_editbar_bg_*_focus) under the item held over one; the page dots below; the page at 70 % under them */
#define ED_BAR 60
static const double ed_cx[4] = { 182 / 1024.0, 398 / 1024.0, 643 / 1024.0, 844 / 1024.0 };
static bool ed_available(void) { return tw_img("ics-launcher2/land/home_editbar_bg_normal") != NULL; }
static double ed_top(void) { return ED_BAR + 40; }
static double ed_scale(void) {
	double ph = (G.H - BAR_H) - U.grid_y, av = (G.H - BAR_H - 8) - ed_top();
	double k = ph > 0 ? av / ph : 0.7; return k > 0.7 ? 0.7 : k < 0.4 ? 0.4 : k;
}
/* a point of the current page (screen coordinates at full size) -> where it is drawn now */
static void ed_map(double x, double y, double *X, double *Y) {
	double ke = ed_scale(), e = U.ek;
	double xe = G.W / 2.0 + (x - G.W / 2.0) * ke, ye = ed_top() + (y - U.grid_y) * ke;
	*X = x + (xe - x) * e; *Y = y + (ye - y) * e;
}
static double ed_k(void) { return 1 - (1 - ed_scale()) * U.ek; }
static void ed_unmap(double X, double Y, double *x, double *y) {   /* the inverse of ed_map */
	double ke = ed_scale(), e = U.ek, k = 1 - (1 - ke) * e;
	*x = (X - e * (1 - ke) * G.W / 2.0) / k;
	*y = (Y - e * (ed_top() - ke * U.grid_y)) / k;
}
static int ed_slot(double x, double y) {
	if (y >= ED_BAR + 6) return -1;
	double f = x / G.W;
	return f < (ed_cx[0] + ed_cx[1]) / 2 ? 0 : f < (ed_cx[1] + ed_cx[2]) / 2 ? 1 : f < (ed_cx[2] + ed_cx[3]) / 2 ? 2 : 3;
}
static bool ed_slot_ok(int i) {
	bool app = U.drag >= 0 && U.drag < U.nitems && U.items[U.drag].type == IT_APP;
	return i == 3 || (i == 1 && U.pages < 9) || (i == 2 && app);   /* folders: not yet */
}
static void editbar_draw(void) {
	int w = G.W, h = ED_BAR + 40;
	PAINT(U.editbar, G.t_ui, w, h, 0, 0, {
		tw_fill(cr, "ics-launcher2/land/home_editbar_bg_normal", 0, 0, w, ED_BAR);
		static const char *glow[4] = { "folder", "page", "info", "delete" };
		if (U.ed_hot >= 0 && ed_slot_ok(U.ed_hot)) { char n[96]; snprintf(n, sizeof n, "ics-launcher2/land/home_editbar_bg_%s_focus", glow[U.ed_hot]); tw_fill(cr, n, 0, 0, w, ED_BAR); }
		static const char *ic[4] = { "ics-launcher2/home_ic_create_folder", "ics-launcher2/home_ic_create_page", "ics-launcher2/home_ic_info", "ics-launcher2/ic_delete" };
		for (int i = 0; i < 4; i++) {
			char n[96]; snprintf(n, sizeof n, "%s_%s", ic[i], !ed_slot_ok(i) ? "disable" : U.ed_hot == i ? "focus" : "normal");
			cairo_surface_t *im = tw_img(n); if (!im) continue;
			double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im);
			tw_put(cr, n, w * ed_cx[i] - iw / 2, ED_BAR / 2.0 - ih / 2);
		}
		dots(cr, w / 2.0, ED_BAR + 20, U.pages, U.page);
	});
	wlr_scene_node_raise_to_top(&U.editbar->node);
	if (U.dragbuf) wlr_scene_node_raise_to_top(&U.dragbuf->node);
}
static void drag_place(void) {   /* the lifted item under the finger, at the size of the page now */
	if (!U.dragbuf) return;
	double k = U.ed_tw ? ed_k() : 1, s = 1.08 * k;
	wlr_scene_buffer_set_dest_size(U.dragbuf, U.dw * s < 1 ? 1 : U.dw * s, U.dh * s < 1 ? 1 : U.dh * s);
	wlr_scene_node_set_position(&U.dragbuf->node, U.dfx - U.drag_ox * s, U.dfy - U.drag_oy * s);
}
static void ed_apply(void) {   /* ui_apply: the edit bar, the page panel and the lifted item follow ek */
	bool on = U.ek > 0.001;
	if (U.editbar) { wlr_scene_node_set_enabled(&U.editbar->node, on); wlr_scene_buffer_set_opacity(U.editbar, U.ek); }
	if (on && !U.edpanel) { float c[4] = { 0 }; U.edpanel = wlr_scene_rect_create(U.home, 1, 1, c); }
	if (U.edpanel) {
		wlr_scene_node_set_enabled(&U.edpanel->node, on);
		if (on) {
			double x0, y0, x1, y1; ed_map(0, U.grid_y, &x0, &y0); ed_map(G.W, G.H - BAR_H, &x1, &y1);
			wlr_scene_rect_set_size(U.edpanel, x1 - x0, y1 - y0); wlr_scene_node_set_position(&U.edpanel->node, x0, y0);
			float a = 0.12 * U.ek, c[4] = { a, a, a, a }; wlr_scene_rect_set_color(U.edpanel, c);
			wlr_scene_node_lower_to_bottom(&U.edpanel->node);
		}
	}
	if (U.indicator && U.ek > 0) wlr_scene_buffer_set_opacity(U.indicator, 1 - U.ek);
	if (U.hotseat && U.ek > 0) wlr_scene_buffer_set_opacity(U.hotseat, 1 - U.ek);
	drag_place();
}
static void ed_closed(void *d) { if (U.editbar) wlr_scene_node_set_enabled(&U.editbar->node, false); U.ed_tw = false; ui_apply(); }
static void ed_end(void) { if (U.ed_tw) tween(&U.ek, 0, 220, ed_closed, NULL); }
static bool ed_free_cell(int page, struct hitem *it, int *c, int *r) {
	for (int rr = 0; rr + it->h <= U.rows; rr++) for (int cc = 0; cc + it->w <= U.cols; cc++)
		if (cell_free(page, cc, rr, it->w, it->h, U.drag)) { *c = cc; *r = rr; return true; }
	return false;
}

/* ------------------------------------------------------------------ drag and drop (touch and hold an item) */
static void drag_start(int i, double x, double y) {
	struct hitem *it = &U.items[i];
	U.drag = i; g.kind = T_DRAG; U.drop_hs = -1;
	struct wlr_box b = item_box(it, -U.page * G.W);
	U.drag_ox = x - b.x; U.drag_oy = y - b.y;
	if (U.drag_new) { U.drag_ox = b.width / 2; U.drag_oy = b.height / 2; }
	cairo_surface_t *cs = render_item(it);
	if (U.dragbuf) wlr_scene_node_destroy(&U.dragbuf->node);
	U.dragbuf = sbuf_set(NULL, G.t_ui, cs);
	U.drop_buf = sbuf_set(U.drop_buf, G.t_home, cs);           /* drag outline at the drop place */
	cairo_surface_destroy(cs);
	wlr_scene_buffer_set_opacity(U.drop_buf, 0.35);
	wlr_scene_node_set_enabled(&U.drop_buf->node, false);
	wlr_scene_buffer_set_opacity(U.dragbuf, 0.85);
	wlr_scene_buffer_set_dest_size(U.dragbuf, b.width * 1.08, b.height * 1.08);
	wlr_scene_node_set_position(&U.dragbuf->node, x - U.drag_ox * 1.08, y - U.drag_oy * 1.08);
	if (it->sb) wlr_scene_node_set_enabled(&it->sb->node, false);
	if (!U.drop_rect) { float c[4] = { 0.2 * 0.35, 0.71 * 0.35, 0.9 * 0.35, 0.35 }; U.drop_rect = wlr_scene_rect_create(G.t_home, 1, 1, c); }
	wlr_scene_node_set_enabled(&U.drop_rect->node, false);
	U.over_remove = U.over_uninst = false; U.lid = 0;
	U.dw = b.width; U.dh = b.height; U.dfx = x; U.dfy = y;
	U.ed_tw = ed_available() && U.drop_hs < 0 && U.drag_from_hs < 0;
	if (U.ed_tw) {         /* TouchWiz: the page shrinks under the edit bar */
		U.ed_hot = -1; tween_stop(&U.ek); editbar_draw(); tween(&U.ek, 1, 250, NULL, NULL);
	} else { removebar_draw(false); wlr_scene_node_set_enabled(&U.removebar->node, true); }
	wlr_scene_node_raise_to_top(&U.dragbuf->node);
	U.edge_since = 0;
	if (U.drag_from_hs >= 0) draw_hotseat();
}
static void drag_move(double x, double y) {
	struct hitem *it = &U.items[U.drag];
	double nx = x - U.drag_ox, ny = y - U.drag_oy;
	U.dfx = x; U.dfy = y;
	if (U.ed_tw) {
		drag_place();
		double k = ed_k(); ed_unmap(x - U.drag_ox * k, y - U.drag_oy * k, &nx, &ny);
		int hot = ed_slot(x, y);
		if (hot != U.ed_hot) { U.ed_hot = hot; editbar_draw(); }
		U.over_remove = hot == 3; U.over_uninst = false;
		/* hold beside the small page: the page before / after it */
		double pl = G.W * (1 - ed_scale()) / 2;
		if (hot < 0 && (x < pl || x > G.W - pl)) {
			if (!U.edge_since) U.edge_since = now_ms();
			else if (now_ms() - U.edge_since > 600) {
				int p = U.page + (x < pl ? -1 : 1);
				if (p >= 0 && p < U.pages) { U.page = p; tween_stop(&U.home_off); U.home_off = -p * G.W; draw_indicator(); editbar_draw(); ui_apply(); sound_play("touch"); }
				U.edge_since = now_ms();
			}
		} else U.edge_since = 0;
		int c = (int)floor((nx - 4) / U.cell_w + 0.5), r = (int)floor((ny - U.grid_y) / U.cell_h + 0.5);
		U.drop_col = c; U.drop_row = r; U.drop_hs = -1;
		U.drop_ok = hot < 0 && cell_free(U.page, c, r, it->w, it->h, U.drag);
		wlr_scene_node_set_enabled(&U.drop_buf->node, U.drop_ok);
		if (U.drop_ok) {
			double X, Y; ed_map(4 + c * U.cell_w, U.grid_y + r * U.cell_h, &X, &Y); double kk = ed_k();
			wlr_scene_buffer_set_dest_size(U.drop_buf, it->w * U.cell_w * kk, it->h * U.cell_h * kk);
			wlr_scene_node_set_position(&U.drop_buf->node, X, Y);
			wlr_scene_node_raise_to_top(&U.drop_buf->node);
		}
		return;
	}
	wlr_scene_buffer_set_dest_size(U.drop_buf, 0, 0);
	wlr_scene_node_set_position(&U.dragbuf->node, nx - U.drag_ox * 0.08, ny - U.drag_oy * 0.08);
	bool rm = y < DRAG_H, un = rm && it->type == IT_APP && x > G.W * 0.62;
	if (rm != U.over_remove || un != U.over_uninst) {
		U.over_remove = rm; U.over_uninst = un; removebar_draw(rm);
		tween(&U.lid, rm ? 1 : 0, 150, NULL, NULL);
		wlr_scene_node_raise_to_top(&U.dragbuf->node);
	}
	/* hotseat */
	int hs = it->type == IT_APP ? hs_hit(x, y) : -1;
	U.drop_hs = hs >= 0 && hs < HS_SLOTS - 1 ? hs : -1;
	/* hold at the left/right edge of the pages to move to the next page */
	int right_edge = U.hs_vertical ? U.hs_box.x : G.W;
	if ((x < 24 || (x > right_edge - 24 && x < right_edge)) && U.drop_hs < 0) {
		if (!U.edge_since) U.edge_since = now_ms();
		else if (now_ms() - U.edge_since > 550) {
			int p = U.page + (x < 24 ? -1 : 1);
			if (p >= 0 && p < U.pages) { U.page = p; tween(&U.home_off, -p * G.W, 250, NULL, NULL); draw_indicator(); }
			U.edge_since = now_ms();
		}
	} else U.edge_since = 0;
	int c = (int)floor((nx - 4) / U.cell_w + 0.5), r = (int)floor((ny - U.grid_y) / U.cell_h + 0.5);
	U.drop_col = c; U.drop_row = r;
	U.drop_ok = !rm && U.drop_hs < 0 && cell_free(U.page, c, r, it->w, it->h, U.drag);
	wlr_scene_node_set_enabled(&U.drop_buf->node, U.drop_ok);
	if (U.drop_ok) {
		wlr_scene_node_set_position(&U.drop_buf->node, 4 + c * U.cell_w, U.grid_y + r * U.cell_h);
		wlr_scene_node_raise_to_top(&U.drop_buf->node);
	}
	wlr_scene_node_set_enabled(&U.drop_rect->node, U.drop_hs >= 0);
	if (U.drop_hs >= 0) {
		struct wlr_box b = hs_slot_box(U.drop_hs);
		wlr_scene_rect_set_size(U.drop_rect, b.width - 8, b.height - 8);
		wlr_scene_node_set_position(&U.drop_rect->node, b.x + 4, b.y + 4);
		wlr_scene_node_raise_to_top(&U.drop_rect->node);
	}
}
static void drag_end(void) {
	struct hitem *it = &U.items[U.drag];
	int resize_after = -1;
	if (U.ed_tw && U.ed_hot >= 0 && U.ed_hot != 3) {   /* dropped on Create folder / Add page / App info */
		int hot = U.ed_hot; U.ed_hot = -1;
		if (hot == 1 && ed_slot_ok(1)) {   /* a new page at the end, the item on it */
			U.pages++; char v[8]; snprintf(v, sizeof v, "%d", U.pages); cfg_set("home_pages", v);
			int np = U.pages - 1; draw_pages();
			it = &U.items[U.drag]; int c = 0, r = 0;
			if (ed_free_cell(np, it, &c, &r)) { it->page = np; it->col = c; it->row = r; }
			U.page = np; tween_stop(&U.home_off); U.home_off = -np * G.W;
			sound_play("touch");
		} else if (hot == 2 && ed_slot_ok(2)) {   /* App info: Settings > Apps for this app; the item stays */
			struct app *st = app_find("goya-settings");
			char c[300]; if (st && !strchr(it->val, '\'')) { snprintf(c, sizeof c, "goya-settings appinfo '%s'", it->val); launch_ex(st, centre_box(), c); }
		}
		U.drop_ok = false; U.over_remove = false;
		if (it->sb) wlr_scene_node_set_enabled(&it->sb->node, true);
		U.drag = -1; U.drag_new = false; U.drag_from_hs = -1;
		if (U.dragbuf) { wlr_scene_node_destroy(&U.dragbuf->node); U.dragbuf = NULL; }
		if (U.drop_buf) wlr_scene_node_set_enabled(&U.drop_buf->node, false);
		home_save(); draw_pages(); draw_hotseat(); draw_indicator(); ed_end(); ui_apply();
		return;
	}
	if (U.ed_tw && U.over_remove) {   /* Remove: no trash can animation in this look, the bar closes with the page */
		if (it->sb) wlr_scene_node_destroy(&it->sb->node);
		memmove(&U.items[U.drag], &U.items[U.drag + 1], (U.nitems - U.drag - 1) * sizeof U.items[0]);
		U.nitems--; sound_play("touch");
		ui_toast(U.drag_new ? "Cancelled" : "Removed from Home screen");
		U.over_remove = false; U.drop_ok = false; U.drag_new = false;
		U.drag = -1; U.drag_from_hs = -1;
		if (U.dragbuf) { wlr_scene_node_destroy(&U.dragbuf->node); U.dragbuf = NULL; }
		if (U.drop_buf) wlr_scene_node_set_enabled(&U.drop_buf->node, false);
		home_save(); draw_pages(); draw_hotseat(); ed_end(); ui_apply();
		return;
	}
	if (U.over_remove && U.over_uninst) {
		char c[300]; snprintf(c, sizeof c, "goya-settings uninstall '%s'", it->val);
		bool ok_id = !strchr(it->val, '\'');
		bool keep = !U.drag_new && U.drag_from_hs < 0;
		if (!keep) { if (it->sb) wlr_scene_node_destroy(&it->sb->node); memmove(&U.items[U.drag], &U.items[U.drag + 1], (U.nitems - U.drag - 1) * sizeof U.items[0]); U.nitems--; }
		else if (it->sb) wlr_scene_node_set_enabled(&it->sb->node, true);
		struct app *st = app_find("goya-settings");
		trash_hide();
		if (ok_id && st) launch_ex(st, centre_box(), c);
		U.over_remove = false;
	} else if (U.over_remove) {
		if (it->sb) wlr_scene_node_destroy(&it->sb->node);
		memmove(&U.items[U.drag], &U.items[U.drag + 1], (U.nitems - U.drag - 1) * sizeof U.items[0]);
		U.nitems--;
		ui_toast(U.drag_new && U.drag_from_hs < 0 ? "Cancelled" : "Removed from Home screen");
		U.bulge_frame = 0;
		if (!U.bulge_timer) U.bulge_timer = wl_event_loop_add_timer(G.loop, bulge_step, NULL);
		wl_event_source_timer_update(U.bulge_timer, 120);
	} else if (U.drop_hs >= 0) {
		char prev[128]; snprintf(prev, sizeof prev, "%s", U.hs[U.drop_hs]);
		{ char v[128]; snprintf(v, sizeof v, "%s", it->val); memcpy(U.hs[U.drop_hs], v, sizeof v); }   /* it->val may live inside U */
		if (U.drag_from_hs >= 0 && U.drag_from_hs != U.drop_hs) snprintf(U.hs[U.drag_from_hs], 128, "%s", prev);   /* swap */
		else if (prev[0] && U.drag_from_hs < 0 && !U.drag_new) { snprintf(it->val, sizeof it->val, "%s", prev); it = NULL; }   /* displaced app takes the dragged item's cell */
		if (it) { if (it->sb) wlr_scene_node_destroy(&it->sb->node); memmove(&U.items[U.drag], &U.items[U.drag + 1], (U.nitems - U.drag - 1) * sizeof U.items[0]); U.nitems--; }
		hs_save();
		trash_hide();
	} else if (U.drop_ok) {
		it->page = U.page; it->col = U.drop_col; it->row = U.drop_row;
		if (it->type != IT_APP) resize_after = U.drag;
		trash_hide();
	} else if (U.drag_from_hs >= 0) {     /* back to its hotseat cell */
		{ char v[128]; snprintf(v, sizeof v, "%s", it->val); memcpy(U.hs[U.drag_from_hs], v, sizeof v); }
		if (it->sb) wlr_scene_node_destroy(&it->sb->node);
		U.nitems--;
		trash_hide();
	} else if (U.drag_new) {      /* dropped on a bad spot: put it on the first free cell */
		struct hitem keep = *it; U.nitems--;
		if (!home_add(U.page, keep.type, keep.val, keep.w, keep.h)) ui_toast("No room on the Home screen");
		else if (keep.type != IT_APP && U.items[U.nitems - 1].page == U.page) resize_after = U.nitems - 1;
		trash_hide();
	} else trash_hide();
	if (U.drag_from_hs >= 0) hs_save();
	U.drag = -1; U.drag_new = false; U.drag_from_hs = -1;
	if (U.dragbuf) { wlr_scene_node_destroy(&U.dragbuf->node); U.dragbuf = NULL; }
	if (U.drop_buf) wlr_scene_node_set_enabled(&U.drop_buf->node, false);
	if (U.drop_rect) wlr_scene_node_set_enabled(&U.drop_rect->node, false);
	if (U.removebar && !U.over_remove) wlr_scene_node_set_enabled(&U.removebar->node, false);
	home_save();
	draw_pages(); draw_hotseat();
	if (U.ed_tw) { if (U.drop_buf) wlr_scene_buffer_set_dest_size(U.drop_buf, 0, 0); ed_end(); }
	if (resize_after >= 0) resize_start(resize_after);
	ui_apply();
}

/* ------------------------------------------------------------------ widget resize frame (widget_resize_frame + handles) */
static void resize_draw(void) {
	struct wlr_box b = U.rs_box;
	int pad = 14;
	PAINT(U.rs_buf, G.t_ui, b.width + 2 * pad, b.height + 2 * pad, b.x - pad, b.y - pad, {
		const char *fr = U.rs_ok ? "launcher/widget_resize_frame" : "launcher/widget_resize_frame_invalid";
		if (!tw_9(cr, fr, pad - 6, pad - 6, b.width + 12, b.height + 12)) {
			rrect(cr, pad - 2, pad - 2, b.width + 4, b.height + 4, 4);
			if (U.rs_ok) cairo_set_source_rgb(cr, 0.98, 0.70, 0.10); else cairo_set_source_rgb(cr, 0.9, 0.15, 0.1);
			cairo_set_line_width(cr, 3); cairo_stroke(cr);
		}
		const char *hn = U.rs_ok ? "launcher/widget_resize_handle" : "launcher/widget_resize_handle_invalid";
		double hx[4] = { pad, pad + b.width / 2.0, pad + b.width, pad + b.width / 2.0 }, hy[4] = { pad + b.height / 2.0, pad, pad + b.height / 2.0, pad + b.height };
		for (int i = 0; i < 4; i++) {
			cairo_surface_t *hs = tw_img(hn);
			if (hs) { double w = cairo_image_surface_get_width(hs), h = cairo_image_surface_get_height(hs); cairo_set_source_surface(cr, hs, hx[i] - w / 2, hy[i] - h / 2); cairo_paint(cr); }
			else { cairo_arc(cr, hx[i], hy[i], 8, 0, 2 * M_PI); if (U.rs_ok) cairo_set_source_rgb(cr, 0.98, 0.70, 0.10); else cairo_set_source_rgb(cr, 0.9, 0.15, 0.1); cairo_fill(cr); }
		}
	});
	wlr_scene_node_set_enabled(&U.rs_buf->node, true);
	wlr_scene_node_raise_to_top(&U.rs_buf->node);
}
static void resize_start(int i) {
	if (i < 0 || i >= U.nitems || U.items[i].type == IT_APP) return;
	U.rs_item = i; U.rs_ok = true;
	U.rs_box = item_box(&U.items[i], -U.page * G.W);
	resize_draw();
}
static void resize_end(void) {
	U.rs_item = -1;
	if (U.rs_buf) wlr_scene_node_set_enabled(&U.rs_buf->node, false);
}
static int resize_handle_at(double x, double y) {
	struct wlr_box b = U.rs_box;
	double hx[4] = { b.x, b.x + b.width / 2.0, b.x + b.width, b.x + b.width / 2.0 }, hy[4] = { b.y + b.height / 2.0, b.y, b.y + b.height / 2.0, b.y + b.height };
	for (int i = 0; i < 4; i++) if (fabs(x - hx[i]) < 34 && fabs(y - hy[i]) < 34) return i;
	return -1;
}
static void resize_motion(double x, double y) {
	struct hitem *it = &U.items[U.rs_item];
	int c0 = it->col, r0 = it->row, c1 = it->col + it->w, r1 = it->row + it->h;
	int cx = (int)floor((x - 4) / U.cell_w + 0.5), ry = (int)floor((y - U.grid_y) / U.cell_h + 0.5);
	switch (U.rs_edge) {
	case 0: c0 = cx < c1 - 1 ? cx : c1 - 1; break;
	case 1: r0 = ry < r1 - 1 ? ry : r1 - 1; break;
	case 2: c1 = cx > c0 + 1 ? cx : c0 + 1; break;
	case 3: r1 = ry > r0 + 1 ? ry : r0 + 1; break;
	}
	U.rs_ok = cell_free(it->page, c0, r0, c1 - c0, r1 - r0, U.rs_item);
	/* the frame follows the finger, snapped to cells */
	U.rs_box = (struct wlr_box){ 4 + c0 * U.cell_w, U.grid_y + r0 * U.cell_h, (c1 - c0) * U.cell_w, (r1 - r0) * U.cell_h };
	resize_draw();
	if (U.rs_ok && (c0 != it->col || r0 != it->row || c1 - c0 != it->w || r1 - r0 != it->h)) {
		it->col = c0; it->row = r0; it->w = c1 - c0; it->h = r1 - r0;
		draw_item(U.rs_item); ui_apply();
	}
}

static int long_press(void *d) {
	if (g.kind == T_NONE || g.moved) return 0;
	g.long_fired = true;
	press_icon(NULL, (struct wlr_box){ 0 });
	press_item(g.hit, false);
	if (g.kind == T_HOME) {
		int i = g.hit;
		if (i >= 0) { resize_end(); drag_start(i, g.x, g.y); schedule_frame(); return 0; }
		menu_show(0, -1, g.sx, g.sy);
	} else if (g.kind == T_HOTSEAT && g.hit >= 0 && g.hit < HS_SLOTS - 1 && U.hs[g.hit][0] && U.nitems < MAX_ITEMS) {
		struct hitem *it = &U.items[U.nitems++];
		*it = (struct hitem){ U.page, 0, 0, 1, 1, IT_APP, "", NULL };
		{ char v[128]; snprintf(v, sizeof v, "%s", U.hs[g.hit]); snprintf(it->val, sizeof it->val, "%s", v); }
		U.drag_from_hs = g.hit; U.hs[g.hit][0] = 0;
		U.drag_new = true;
		drag_start(U.nitems - 1, g.x, g.y); drag_move(g.x, g.y);
		ui_apply(); schedule_frame();
		return 0;
	} else if (g.kind == T_DRAWER && g.hit >= 0 && U.nitems < MAX_ITEMS) {
		/* pick the app or widget up and carry it to the home screen */
		struct hitem *it = &U.items[U.nitems++];
		if (U.dtab == 2) { enum itype t = widget_order[g.hit]; int w, h; span_of(t, &w, &h); *it = (struct hitem){ U.page, 0, 0, w, h, t, "", NULL }; }
		else { *it = (struct hitem){ U.page, 0, 0, 1, 1, IT_APP, "", NULL }; snprintf(it->val, sizeof it->val, "%s", U.dlist[g.hit]->id); }
		drawer_open(false);
		U.drag_new = true;
		drag_start(U.nitems - 1, g.x, g.y);
		drag_move(g.x, g.y);
		ui_apply(); schedule_frame();
		return 0;
	} else if (g.kind == T_BAR && g.bar_btn == 1) {
		ui_go_recents();
	}
	g.kind = T_EAT;
	draw_bar(); ui_apply(); schedule_frame();
	return 0;
}

/* ================================================================== navigation gestures (Settings > Display)
 * swipe up from the bottom bar: Home (the app shrinks away with the finger), stop and hold: Recent apps;
 * swipe in from the left or right edge: Back. The Back, Home and Recent buttons keep working. */
static bool gestures_on(void) { return cfg_get("gestures", "1")[0] == '1'; }
#define GEDGE 18
static struct wlr_scene_buffer *garrow; static double garrow_p = -1;
static void garrow_show(double x, double y, double p, bool left) {
	if (p < 0) { if (garrow) wlr_scene_node_set_enabled(&garrow->node, false); garrow_p = -1; return; }
	int S = 56; cairo_surface_t *cs = surf(S, S); cairo_t *cr = cairo_create(cs);
	double a = fmin(1, p), r = 14 + 12 * a;
	cairo_arc(cr, S / 2.0, S / 2.0, r, 0, 2 * M_PI); cairo_set_source_rgba(cr, 0.12, 0.12, 0.12, 0.75 * a); cairo_fill(cr);
	cairo_set_line_width(cr, 3); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (p >= 1) cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); else cairo_set_source_rgba(cr, 1, 1, 1, a);
	double c = S / 2.0, k = 7 * a + 3;
	cairo_move_to(cr, c + k * 0.5, c - k); cairo_line_to(cr, c - k * 0.5, c); cairo_line_to(cr, c + k * 0.5, c + k); cairo_stroke(cr);
	cairo_destroy(cr);
	garrow = sbuf_set(garrow, G.t_ui, cs); cairo_surface_destroy(cs);
	wlr_scene_node_raise_to_top(&garrow->node); wlr_scene_node_set_enabled(&garrow->node, true);
	double off = fmin(p, 1) * 60;
	wlr_scene_node_set_position(&garrow->node, left ? off - S / 2.0 + 6 : G.W - off - S / 2.0 - 6, y - S / 2.0);
	garrow_p = p; schedule_frame();
}
/* One UI (6-9) navigation gestures, as Samsung does them:
 * - up from the bottom: the app shrinks with the finger and follows it; let go (or fling) and it flies into its
 *   icon on the home screen while the home screen comes in from a little smaller
 * - up and hold: the recent apps come in under the finger (the app card becomes the middle card)
 * - sideways along the bottom: the previous / next app slides in (the order holds still for a few seconds,
 *   so going back and forth works like on the phone) */
static struct wl_event_source *ghold_timer;
static struct wlr_box gicon;           /* where the app's icon is on the home page (or none) */
static struct wlr_box find_icon_box(struct app *a) {
	if (a) for (int i = 0; i < U.nitems; i++) {
		struct hitem *it = &U.items[i];
		if (it->type == IT_APP && it->page == U.page && !strcmp(it->val, a->id)) return app_icon_rect(item_box(it, -U.page * G.W));
	}
	if (a) for (int i = 0; i < HS_SLOTS; i++) if (U.hs[i][0] && !strcmp(U.hs[i], a->id)) {
		struct wlr_box b = hs_slot_box(i); return (struct wlr_box){ b.x + (b.width - ICON) / 2, b.y + (b.height - ICON - 18) / 2, ICON, ICON };
	}
	return (struct wlr_box){ 0 };
}
static void gup_to_recents(void) {
	g.grec = true; sound_play("touch");
	U.rec_scroll = 0;
	rec_build();
	U.ov = OV_RECENTS; U.rec_p = 0;
	wlr_scene_node_raise_to_top(&U.rec_tree->node);
	if (U.bar && oneui()) wlr_scene_node_raise_to_top(&U.bar->node);
	tween(&U.rec_p, 1, 200, NULL, NULL);
	if (g.gcard) {           /* the card the finger holds lands as the middle card */
		wlr_scene_node_raise_to_top(&U.card_tree->node);
		struct wlr_box b = U.nrc ? rec_box(0) : centre_box();
		card_animate_to(b, 1, 200, home_done);
	}
	if (U.hz_on) { tween_stop(&U.hz_a); hz_end(NULL); }
}
static int ghold_fire(void *d) {
	if (g.kind == T_GUP && !g.grec && g.gmode == MODE_APP && g.sy - g.y > 60) gup_to_recents();
	return 0;
}
static void gup_begin(void) {
	g.kind = T_GUP; g.gcard = false; g.grec = false; g.gmode = G.mode; g.gstill_t = now_ms(); g.gpx = g.x; g.gpy = g.y;
	draw_bar();
	if (G.mode == MODE_APP && U.ov == OV_NONE) {
		struct view *v = view_active();
		if (v) {
			view_take_thumb(v);
			struct wlr_buffer *b = view_snapshot(v, 1.0);
			card_set_view(v, b); if (b) wlr_buffer_drop(b);
			U.cb = (struct box){ G.area.x, G.area.y, G.area.width, G.area.height, 1 };
			ui_set_mode(MODE_HOME); g.gcard = true;
			gicon = find_icon_box(v->app);
			if (hz_grab()) { U.hz_s = 0.9; U.hz_a = 0; }       /* the home screen waits behind, hidden */
		}
	}
	if (!ghold_timer) ghold_timer = wl_event_loop_add_timer(G.loop, ghold_fire, NULL);
}
static void gup_motion(double x, double y) {
	if (fabs(x - g.gpx) > 10 || fabs(y - g.gpy) > 10) { g.gstill_t = now_ms(); g.gpx = x; g.gpy = y; }
	if (g.grec || !g.gcard) return;
	if (ghold_timer) wl_event_source_timer_update(ghold_timer, 150);   /* the finger stops: recent apps */
	double up = fmax(0, g.sy - y), p = fmin(1, up / (G.H * 0.6)), sc = 1 - 0.55 * p;
	double w = G.area.width * sc, h = G.area.height * sc;
	U.cb.w = w; U.cb.h = h; U.cb.a = 1;
	U.cb.x = G.area.x + (G.area.width - w) / 2 + (x - g.sx);
	U.cb.y = G.area.y + (G.area.height - h) / 2 - up * 0.55;
	if (U.hz_on) { U.hz_a = 0.35 * p; U.hz_s = 0.9 + 0.03 * p; }   /* the home screen shows through a little */
	ui_apply(); schedule_frame();
}
static void gup_end(double vy) {
	if (ghold_timer) wl_event_source_timer_update(ghold_timer, 0);
	if (g.grec) return;                     /* already in the recent apps */
	double up = g.sy - g.y; bool still = now_ms() - g.gstill_t > 280 && up > 70;
	bool home = !still && (up > G.H * 0.12 || vy < -0.5) && up > 24;
	if (still) {          /* stopped on the way up: the recent apps */
		if (g.gcard) { gup_to_recents(); return; }
		if (g.gcard) { card_hide(); }
		if (U.hz_on) hz_end(NULL);
		ui_go_recents(); return;
	}
	if (home) {
		sound_play("touch");
		if (g.gcard) {
			struct wlr_box to = gicon.width ? gicon : (struct wlr_box){ G.W / 2 - ICON / 2, G.H / 2 - ICON / 2, ICON, ICON };
			if (anim_style() == 7) {
				card_spring_to(to, 0, OU_MS, home_done);
				if (U.hz_on) { tween_ease(&U.hz_s, 1, OU_MS, EASE_SPRING, NULL, NULL); tween_ease(&U.hz_a, 1, OU_MS * 2 / 3, EASE_OUT, hz_end, NULL); }
				return;
			}
			card_animate_to(to, 0, 300, home_done);
			if (U.hz_on) { tween(&U.hz_s, 1, 320, NULL, NULL); tween(&U.hz_a, 1, 260, hz_end, NULL); }
			return;
		}
		ui_go_home(); return;
	}
	if (U.hz_on) { tween(&U.hz_a, 0, 120, hz_end, NULL); }
	if (g.gcard) card_animate_to(G.area, 1, 180, open_done);   /* not far enough: the app comes back */
}

/* sideways along the bar: the previous / next app */
static struct { struct wlr_scene_tree *t; struct wlr_scene_rect *bg; struct wlr_scene_buffer *cur, *nxt; double off; int dir, idx, tgt;
	struct view *order[24]; int n; double last_t; bool from_home, active; } SW;
static void gsw_apply(void) {
	if (!SW.t) return;
	bool on = SW.active;
	wlr_scene_node_set_enabled(&SW.t->node, on);
	if (!on) return;
	struct wlr_box A = G.area; double step = A.width + 24;
	wlr_scene_node_set_enabled(&SW.bg->node, !SW.from_home);
	if (SW.cur) wlr_scene_node_set_position(&SW.cur->node, A.x + SW.off, A.y);
	if (SW.nxt) wlr_scene_node_set_position(&SW.nxt->node, A.x + SW.off - SW.dir * step, A.y);
}
static bool sw_alive(struct view *v) {
	struct view *r[24]; int n = views_roots(r, 24);
	for (int i = 0; i < n; i++) if (r[i] == v && !v->floating) return true;
	return false;
}
static void gsw_set_target(int dir) {
	SW.dir = dir; SW.tgt = SW.idx + dir;
	if (SW.tgt < 0 || SW.tgt >= SW.n || !sw_alive(SW.order[SW.tgt])) { SW.tgt = -1; if (SW.nxt) wlr_scene_node_set_enabled(&SW.nxt->node, false); return; }
	struct view *v = SW.order[SW.tgt];
	if (!v->thumb) view_take_thumb(v);
	if (SW.nxt) wlr_scene_node_destroy(&SW.nxt->node);
	SW.nxt = v->thumb ? wlr_scene_buffer_create(SW.t, v->thumb) : NULL;
	if (SW.nxt) wlr_scene_buffer_set_dest_size(SW.nxt, G.area.width, G.area.height);
}
static void gsw_begin(void) {
	struct view *roots[24]; int n = views_roots(roots, 24), m = 0;
	struct view *act = G.mode == MODE_APP ? view_active() : NULL;
	if (now_ms() - SW.last_t > 4000 || SW.n == 0 || (act && (SW.idx < 0 || SW.idx >= SW.n || SW.order[SW.idx] != act))) {
		for (int i = 0; i < n; i++) if (!roots[i]->floating) SW.order[m++] = roots[i];
		SW.n = m; SW.idx = act ? 0 : -1;
	}
	if (!SW.n) return;
	g.kind = T_GSW; SW.active = true; SW.from_home = !act; SW.off = 0; SW.dir = 0;
	if (!SW.t) { SW.t = wlr_scene_tree_create(G.t_ui); float b[4] = { 0, 0, 0, 1 }; SW.bg = wlr_scene_rect_create(SW.t, 1, 1, b); }
	wlr_scene_node_raise_to_top(&SW.t->node);
	if (U.bar) wlr_scene_node_raise_to_top(&U.bar->node);
	wlr_scene_rect_set_size(SW.bg, G.W, G.H); wlr_scene_node_set_position(&SW.bg->node, 0, 0);
	if (SW.cur) { wlr_scene_node_destroy(&SW.cur->node); SW.cur = NULL; }
	if (SW.nxt) { wlr_scene_node_destroy(&SW.nxt->node); SW.nxt = NULL; }
	if (act) { struct wlr_buffer *b = view_snapshot(act, 1.0); if (b) { SW.cur = wlr_scene_buffer_create(SW.t, b); wlr_buffer_drop(b); } view_take_thumb(act); }
}
static void gsw_motion(double dx) {
	int dir = dx > 0 ? 1 : -1;                /* to the right: an older app comes in from the left */
	if (dir != SW.dir) gsw_set_target(dir);
	SW.off = SW.tgt < 0 ? dx * 0.25 : dx;
	ui_apply(); schedule_frame();
}
static void gsw_done(void *d) {
	if (SW.dir && SW.tgt >= 0 && fabs(SW.off) > 10) {
		struct view *v = SW.order[SW.tgt];
		SW.idx = SW.tgt; SW.last_t = now_ms();
		if (sw_alive(v)) { wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link); views_arrange(); view_focus(v); ui_set_mode(MODE_APP); }
	}
	SW.dir = 0; SW.off = 0; SW.active = false;
	if (SW.t) wlr_scene_node_set_enabled(&SW.t->node, false);
	ui_apply(); schedule_frame();
}
static void gsw_end(double vx) {
	double step = G.area.width + 24;
	bool go = SW.tgt >= 0 && (fabs(SW.off) > G.area.width * 0.22 || vx * SW.dir > 0.45) && SW.off * SW.dir > 20;
	if (go) { sound_play("touch"); tween(&SW.off, SW.dir * step, 220, gsw_done, NULL); }
	else { SW.tgt = -1; tween(&SW.off, 0, 180, gsw_done, NULL); }
	SW.last_t = now_ms();
}

bool ui_touch_down(int id, double x, double y, uint32_t t) {
	bool pw = U.ov == OV_POWER && (lock_active() || G.setup);   /* Device options over the lock screen / setup */
	if (lock_active() && !pw) { g.id = id; g.kind = T_EAT; lock_touch_down(x, y); return true; }
	if (G.setup && !pw) return false;            /* first-boot setup: no bar, edges or gestures, only the setup window */
	if (g.kind != T_NONE) return id != g.id ? (G.mode != MODE_APP || U.ov != OV_NONE) : true;
	g.id = id; g.sx = g.x = x; g.sy = g.y = y; g.t0 = now_ms(); aosp_vt_clear(&g.vt); g.moved = g.paging = g.long_fired = false;
	g.hit = -1; g.bar_btn = -1; g.rec = -1;
	sample(x, y, t);
	if (!g.long_timer) g.long_timer = wl_event_loop_add_timer(G.loop, long_press, NULL);
	DBG("touch down %.0f,%.0f mode=%d ov=%d", x, y, G.mode, U.ov);
	if (pw) { g.kind = T_POWER; g.hit = power_hit(x, y); power_draw(); schedule_frame(); return true; }

	if (gestures_on() && U.ov == OV_NONE && (x < GEDGE || x > G.W - GEDGE) && y < G.H - BAR_H && y > 24 && g.kind == T_NONE && !U.splash) {
		g.kind = T_GBACK; return true;                          /* in from the edge: Back */
	}
	if (fs_hides_bar()) {                                      /* a full-screen game: the bottom edge brings the bar */
		if (y >= G.H - 18) { g.kind = T_EAT; fs_peek(); return true; }
		return false;
	}
	if (y >= G.H - BAR_H) {                                    /* system bar: always the shell */
		g.kind = T_BAR; g.bar_btn = bar_button_at(x);
		if (g.bar_btn == 1) wl_event_source_timer_update(g.long_timer, 650);
		draw_bar(); return true;
	}
	switch (U.ov) {
	case OV_PANEL: g.kind = T_PANEL; g.hit = panel_hit(x, y); if (g.hit >= 0 && g.hit < 5) panel_draw(); return true;
	case OV_TRAY: g.kind = T_TRAY; g.hit = tray_hit(x, y); if (g.hit >= 0 && g.hit < 100) tray_draw(); return true;
	case OV_POWER: g.kind = T_POWER; g.hit = power_hit(x, y); power_draw(); return true;
	case OV_VOL:
		g.hit = vol_hit(x, y);
		if (g.hit == -2) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); break; }   /* outside: closes and the touch goes on */
		g.kind = T_VOL; if (g.hit == 1) vol_drag(x); vol_keep(); return true;
	case OV_MENU: g.kind = T_MENU;
		g.hit = (x >= U.menu_x && x < U.menu_x + U.menu_w && y >= U.menu_y && y < U.menu_y + U.menu_h) ? menu_row_at(x, y) : -2;
		return true;
	case OV_RECENTS:
		g.kind = T_RECENTS;
		if (oneui()) {
			rec_s0 = U.rec_scroll; tween_stop(&U.rec_scroll);
			for (int i = 0; i < U.nrc; i++) { struct wlr_box b = rec_box(i);
				if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height) g.rec = i;
				else if (fabs(x - (b.x + b.width / 2.0)) < 30 && y >= b.y - 62 && y < b.y - 6) g.rec = -100 - i; }
			if (rec_button_at(x, y) == 1) g.rec = -11;
			return true;
		}
		for (int i = 0; i < U.nrc; i++) { struct wlr_box b = rec_box(i); if (x >= b.x - 180 && x < b.x + b.width && y >= b.y && y < b.y + b.height) g.rec = i; }
		{ int rb = rec_button_at(x, y); if (rb >= 0) g.rec = -10 - rb; }
		for (int i = 0; i < U.nrc; i++) { struct wlr_box b = rec_box(i);
			double ly = b.y + b.height / 2 - 32 + 56, lx = b.x - 170 + 12;
			if (x >= lx && x < lx + 122 && y >= ly && y < ly + 36) g.rec = -100 - i; }
		return true;
	default: break;
	}
	if (U.splash) { g.kind = T_EAT; return true; }
	if (G.mode != MODE_DRAWER) {
		struct view *fv = NULL; int part = float_at(x, y, &fv);
		if (part == FP_BODY) return false;              /* the app's own content: the client gets the touch */
		if (part != FP_NONE) {
			g.kind = T_FLOAT; g.fv = fv; g.fpart = part; g.fb0 = fv->fb;
			if (!float_focused(fv)) { view_focus(fv); float_any_redraw(); }
			ui_float_frame(fv);
			return true;
		}
	}
	switch (G.mode) {
	case MODE_APP: return false;
	case MODE_DRAWER:
		g.kind = T_DRAWER;
		g.hit = drawer_hit(x, y);
		if (g.hit >= 0) {
			if (U.dtab != 2) press_icon(app_icon(U.dlist[g.hit]), drawer_icon_box(g.hit));
			wl_event_source_timer_update(g.long_timer, 600);
		}
		tween_stop(&U.drawer_off);
		return true;
	case MODE_HOME:
		if (U.rs_item >= 0) {
			int e = resize_handle_at(x, y);
			if (e >= 0) { g.kind = T_RESIZE; U.rs_edge = e; return true; }
			resize_end();
		}
		g.hit = hs_hit(x, y);
		if (g.hit >= 0) {
			g.kind = T_HOTSEAT;
			struct wlr_box b = hs_slot_box(g.hit);
			struct app *a = g.hit < HS_SLOTS - 1 && U.hs[g.hit][0] ? app_find(U.hs[g.hit]) : NULL;
			struct wlr_box ib = { b.x + (b.width - ICON) / 2, b.y + (b.height - ICON - 18) / 2, ICON, ICON };
			if (a) press_icon(app_icon(a), ib);
			else if (g.hit == HS_SLOTS - 1) press_icon(tw_img("launcher/ic_allapps"), ib);
			wl_event_source_timer_update(g.long_timer, 600);
			return true;
		}
		g.kind = T_HOME;
		g.hit = y < TOP_H ? -1 : home_item_at(x, y);
		if (g.hit >= 0 && U.items[g.hit].type == IT_APP) press_item(g.hit, true);
		if (y >= TOP_H) wl_event_source_timer_update(g.long_timer, 600);
		tween_stop(&U.home_off);
		return true;
	}
	return false;
}

void ui_touch_motion(int id, double x, double y, uint32_t t) {
	if (lock_active() && g.kind != T_POWER) { if (id == g.id) lock_touch_motion(x, y); return; }
	if (id != g.id || g.kind == T_NONE) return;
	double dx = x - g.sx, dy = y - g.sy;
	g.x = x; g.y = y; sample(x, y, t);
	if (!g.moved && (fabs(dx) > 14 || fabs(dy) > 14)) {
		g.moved = true;
		if (g.kind != T_DRAG) wl_event_source_timer_update(g.long_timer, 0);
		press_icon(NULL, (struct wlr_box){ 0 });
		if (g.kind == T_HOME) press_item(g.hit, false);
		if (g.kind == T_HOME || g.kind == T_DRAWER) g.paging = fabs(dx) > fabs(dy);
		if (g.paging) tween(&U.pz, 1, 180, NULL, NULL);   /* TouchWiz: the pages zoom out under the finger */
		if (g.kind == T_BAR) draw_bar();
		if (g.kind == T_PANEL && g.hit >= 0 && g.hit < 5) panel_draw();
	}
	if (g.kind == T_BAR && gestures_on() && dy < -22 && fabs(dy) > fabs(dx) * 1.2) gup_begin();   /* up from the bar */
	else if (g.kind == T_BAR && gestures_on() && U.ov == OV_NONE && fabs(dx) > 30 && fabs(dx) > fabs(dy) * 1.6 && !U.splash) {   /* along the bar: switch apps */
		wl_event_source_timer_update(g.long_timer, 0); gsw_begin(); if (g.kind == T_GSW) { gsw_motion(dx); return; } }
	if (g.kind == T_GUP) { gup_motion(x, y); return; }
	if (g.kind == T_GSW) { gsw_motion(x - g.sx); return; }
	if (g.kind == T_GBACK) { double in = g.sx < G.W / 2 ? dx : -dx; garrow_show(x, y, in / 110.0, g.sx < G.W / 2); return; }
	if (g.kind == T_DRAG) { drag_move(x, y); return; }
	if (g.kind == T_RESIZE) { resize_motion(x, y); return; }
	if (!g.moved) return;
	if (g.kind == T_VOL && g.hit == 1) { vol_drag(x); vol_keep(); return; }
	if (g.kind == T_POWER) { power_draw(); schedule_frame(); return; }
	if (g.kind == T_FLOAT && g.fv) {
		if (g.fpart == FP_TITLE) { g.fv->fb.x = g.fb0.x + dx; g.fv->fb.y = g.fb0.y + dy; view_float_moved(g.fv); }
		else if (g.fpart == FP_SIZE) {            /* the frame follows the finger; the app gets its new size on release */
			g.fv->fb.width = g.fb0.width + dx; g.fv->fb.height = g.fb0.height + dy;
			if (g.fv->fb.width < 260) g.fv->fb.width = 260;
			if (g.fv->fb.height < 180) g.fv->fb.height = 180;
			ui_float_frame(g.fv);
		}
		schedule_frame(); return;
	}
	switch (g.kind) {
	case T_HOME:
		if (g.paging) {
			double off = -U.page * G.W + dx, min = -(U.pages - 1) * G.W;
			if (off > 0) off *= 0.3;
			if (off < min) off = min + (off - min) * 0.3;
			U.home_off = off; ui_apply();
		}
		break;
	case T_DRAWER:
		if (g.paging) {
			double off = -U.dpage * G.W + dx, min = -(U.dpages - 1) * G.W;
			if (off > 0) off *= 0.3;
			if (off < min) off = min + (off - min) * 0.3;
			U.drawer_off = off; ui_apply();
		}
		break;
	case T_RECENTS:
		if (oneui()) {
			int w, h; rec_size(&w, &h);
			if (g.rec >= 0 && (U.rc[g.rec].dx < 0 || (dy < -12 && fabs(dy) > fabs(dx) * 1.3))) {   /* a card going up: closing */
				U.rc[g.rec].dx = fmin(0, dy); U.rc[g.rec].a = 1 - fmin(-U.rc[g.rec].dx / (h * 1.1), 0.9);
			} else if (fabs(dx) > 8) {
				double max = (U.nrc - 1) * (double)(w + OU_GAP), v = rec_s0 + dx;
				if (v < 0) v *= 0.35;
				if (v > max) v = max + (v - max) * 0.35;      /* the ends pull back */
				U.rec_scroll = v;
			}
			ui_apply(); break;
		}
		if (g.rec >= 0 && fabs(dx) > fabs(dy) * 1.2) { U.rc[g.rec].dx = dx > 0 ? dx : 0; U.rc[g.rec].a = 1 - fmin(fabs(U.rc[g.rec].dx) / 400.0, 0.8); }
		else {
			int w, h; rec_size(&w, &h);
			double max = U.nrc * (h + 18) - (G.H - BAR_H - 40); if (max < 0) max = 0;
			U.rec_scroll = fmin(fmax(dy, 0), max);
		}
		ui_apply();
		break;
	case T_PANEL:
		if (g.hit == 10) {
			double sx0 = U.panel_x + 76, sx1 = U.panel_x + U.panel_w - 30;
			bri_set((x - sx0) / (sx1 - sx0), false); panel_draw();
		} else if (g.hit >= 100 && g.hit - 100 < n_notifs && (nsw_i >= 0 || (fabs(x - g.sx) > 14 && fabs(x - g.sx) > fabs(y - g.sy)))) {
			nsw_i = g.hit - 100; nsw_dx = x - g.sx; panel_draw(); schedule_frame();
		}
		break;
	default: break;
	}
}

static void widget_tap(struct hitem *it, struct wlr_box b) {
	int ly = g.sy - b.y, lx = g.sx - b.x;
	switch (it->type) {
	case IT_PHOTO:
		/* tap: next picture; tap the lower-right corner (or an empty frame): choose pictures */
		if (U.photo_path[0] && !(lx > b.width - 80 && ly > b.height - 60)) { U.photo_idx++; photo_pick(); draw_page(U.page); }
		else { static struct app pp = { .id = "goya-photopick", .name = "Photo frame", .exec = "goya-photopick", .icon = "image-x-generic" }; launch_float(&pp); }
		break;
	case IT_CLOCK: launch_id("goya-worldclock"); break;
	case IT_WORLDCLOCK: launch_id("goya-worldclock"); break;
	case IT_WEATHER:
		if (WX.ok && lx < b.width * 0.5 && b.width > b.height * 1.3) launch_id("goya-worldclock");
		else { struct app *a = app_find("goya-weather"); if (a) launch(a, b); wx_maybe_fetch(true); }
		break;
	case IT_CALENDAR: { struct app *a = app_find("goya-calendar"); if (!a) a = app_find("org.gnome.Calendar"); if (!a) a = app_find("orage"); if (a) launch(a, b); else ui_toast("No calendar app installed - see the Store"); break; }
	case IT_SYSINFO: launch_id(cfg_get("settings_app", "goya-settings")); break;
	case IT_MONITOR: launch_id("xfce4-taskmanager"); break;
	case IT_TASKS: {
		if (ly < task_head_h) {
			if (lx > task_endall_x) { struct view *roots[24]; int n = views_roots(roots, 24); for (int k = 0; k < n; k++) view_close(roots[k]); ui_toast("Ending all applications"); }
			break;
		}
		for (int k = 0; k < n_task_rows; k++) if (ly >= task_rows[k].y0 && ly < task_rows[k].y1) {
			struct view *v = task_rows[k].v;
			if (lx > b.width - 72) { view_close(v); }
			else if (v->app) launch(v->app, b);
			break;
		}
		break;
	}
	case IT_GAMEHUB: case IT_MUSICHUB: case IT_VIDEOS: case IT_SSUGGEST: {
		static const char *ids[][3] = { { "goya-gamehub", "", "" }, { "goya-musichub", "", "" }, { "goya-video", "mpv", "org.xfce.parole" }, { "goya-ssuggest", "goya-store", "" } };
		int k = it->type - IT_GAMEHUB;
		for (int j = 0; j < 3; j++) { struct app *a = ids[k][j][0] ? app_find(ids[k][j]) : NULL; if (a) { launch(a, b); break; } }
		break;
	}
	default: break;
	}
}

void ui_touch_up(int id, uint32_t t) {
	if (lock_active() && g.kind != T_POWER) { if (id == g.id) { lock_touch_up(); g.kind = T_NONE; } return; }
	if (id != g.id || g.kind == T_NONE) return;
	wl_event_source_timer_update(g.long_timer, 0);
	up_t = t; double vx, vy; velocity(&vx, &vy);
	double dx = g.x - g.sx;
	bool tap = !g.moved && !g.long_fired;
	enum tk k = g.kind; g.kind = T_NONE;
	if (U.pz > 0.001 && !g.paging) tween(&U.pz, 0, 200, NULL, NULL);
	if (k == T_GUP) { gup_end(vy); draw_bar(); schedule_frame(); return; }
	if (k == T_GSW) { gsw_end(vx); draw_bar(); schedule_frame(); return; }
	if (k == T_GBACK) {
		bool go = garrow_p >= 1; garrow_show(0, 0, -1, true);
		if (go) { sound_play("touch"); ui_back_key(); }
		schedule_frame(); return;
	}
	if (k == T_DRAG) { drag_end(); schedule_frame(); return; }
	if (k == T_RESIZE) { if (U.rs_item >= 0) { U.rs_box = item_box(&U.items[U.rs_item], -U.page * G.W); U.rs_ok = true; resize_draw(); home_save(); } schedule_frame(); return; }
	press_icon(NULL, (struct wlr_box){ 0 });
	if (k == T_HOME) press_item(g.hit, false);
	DBG("touch up kind=%d tap=%d hit=%d btn=%d", k, tap, g.hit, g.bar_btn);
	switch (k) {
	case T_BAR:
		draw_bar();
		if (!tap) break;
		if (g.bar_btn >= 0 && g.bar_btn < 3) sound_play("touch");
		switch (g.bar_btn) {
		case 0: ui_back_key(); break;
		case 1: ui_go_home(); break;
		case 2: ui_go_recents(); break;
		case 3:
			if (U.ov != OV_NONE) overlay_close();
			if (!shot_timer) shot_timer = wl_event_loop_add_timer(G.loop, shot_cb, NULL);
			wl_event_source_timer_update(shot_timer, 300);
			break;
		case 4:
			if (U.ov == OV_TRAY) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); }
			else { if (U.ov != OV_NONE) overlay_close(); tray_draw(); U.ov = OV_TRAY; wlr_scene_node_raise_to_top(&U.tray->node); sound_play("tray_open"); }
			draw_bar();
			break;
		case 5: panel_open(); break;
		default:
			if (g.bar_btn >= 10 && g.bar_btn - 10 < n_bar_float) { if (U.ov != OV_NONE) overlay_close(); float_restore(bar_float_v[g.bar_btn - 10]); }
			break;
		}
		break;
	case T_POWER:
		if (!tap) { power_draw(); break; }
		if (g.hit == -2) { overlay_close(); if (G.mode == MODE_APP && !lock_active() && !G.setup) ui_set_mode(MODE_APP); }
		else if (g.hit >= 0) power_tap(g.hit);
		schedule_frame();
		break;
	case T_VOL:
		vol_keep();
		if (g.hit == 1) { vol_draw(); sound_play("volume"); }
		if (tap && g.hit == 2) {
			static struct app vol_app = { .id = "goya-volume", .name = "Volume", .exec = "goya-volume", .icon = "audio-volume-high" };
			overlay_close(); struct app *va = app_find("goya-volume"); launch_float(va ? va : &vol_app);
		}
		break;
	case T_FLOAT:
		if (g.fv && (g.fpart == FP_TITLE || g.fpart == FP_SIZE) && g.moved) { view_float_moved(g.fv); float_any_redraw(); break; }
		if (g.fv) ui_float_frame(g.fv);
		if (!tap || !g.fv) break;
		if (g.fpart == FP_MIN) float_minimise(g.fv);
		else if (g.fpart == FP_MAX) float_maximise(g.fv);
		else if (g.fpart == FP_CLOSE) view_close(g.fv);
		break;
	case T_PANEL:
		if (g.hit == 10) { double sx0 = U.panel_x + 76, sx1 = U.panel_x + U.panel_w - 30; bri_set((g.x - sx0) / (sx1 - sx0), true); panel_draw(); break; }
		if (nsw_i >= 0) {        /* swiped far enough: that notification goes, without opening its app */
			int k = nsw_i; double dx = nsw_dx; nsw_i = -1; nsw_dx = 0;
			if (fabs(dx) > 110 && k < n_notifs) { notify_dismiss(k, false); sound_play("touch"); }
			panel_draw(); schedule_frame(); break;
		}
		if (g.hit >= 0 && g.hit < 5) panel_draw();
		if (!tap) break;
		if (g.hit == -1) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); }
		else panel_tap(g.hit, g.x, g.y);
		break;
	case T_TRAY:
		if (!tap) break;
		if (g.hit == 100) {
			overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP);
			if (osk_native()) { osk_show(!osk_visible()); U.kb = osk_visible(); }      /* the Samsung keyboard, by hand */
			else {
				U.kb = !U.kb;
				run_cmd(U.kb ? "busctl --user call sm.puri.OSK0 /sm/puri/OSK0 sm.puri.OSK0 SetVisible b true"
					: "busctl --user call sm.puri.OSK0 /sm/puri/OSK0 sm.puri.OSK0 SetVisible b false", NULL, NULL);
			}
		} else if (g.hit >= 0) { struct app *a = U.tray_apps[g.hit]; overlay_close(); launch_float(a); }
		else if (g.hit == -2) { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); }
		break;
	case T_MENU:
		if (!tap) break;
		if (g.hit >= 0 && g.hit < U.menu_n) menu_tap(g.hit); else if (g.hit == -2) overlay_close();
		break;
	case T_RECENTS:
		if (oneui()) {
			int w, h; rec_size(&w, &h); double step = w + OU_GAP;
			if (g.rec >= 0 && U.rc[g.rec].dx < 0) {
				if (U.rc[g.rec].dx < -h * 0.3 || vy < -0.7) {
					static int gi; rec_gone[gi % 8] = U.rc[g.rec].v; rec_gone_t[gi++ % 8] = now_ms();
					view_close(U.rc[g.rec].v); rec_dismissed = g.rec;
					tween(&U.rc[g.rec].dx, -G.H * 0.8, 200, rec_dismiss_done, NULL); tween(&U.rc[g.rec].a, 0, 180, NULL, NULL); sound_play("touch"); }
				else { tween(&U.rc[g.rec].dx, 0, 180, NULL, NULL); tween(&U.rc[g.rec].a, 1, 180, NULL, NULL); }
				break;
			}
			if (!tap) {          /* fling and settle on a card */
				double t = U.rec_scroll + vx * 180; int k = (int)lround(t / step);
				if (k < 0) k = 0;
				if (k > U.nrc - 1) k = U.nrc - 1 < 0 ? 0 : U.nrc - 1;
				tween(&U.rec_scroll, k * step, 260, NULL, NULL); break;
			}
			if (g.rec == -11) {
				for (int i = 0; i < U.nrc; i++) { view_close(U.rc[i].v); tween(&U.rc[i].dx, -G.H, 240, NULL, NULL); tween(&U.rc[i].a, 0, 220, NULL, NULL); }
				overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_HOME);
				break;
			}
			if (g.rec <= -100 && -100 - g.rec < U.nrc) {   /* the icon: the app in a pop-up window (One UI: Open in pop-up view) */
				struct view *v = U.rc[-100 - g.rec].v; overlay_close();
				if (v->floating) float_maximise(v);
				else { view_set_floating(v, true); float_any_redraw(); if (G.mode == MODE_APP && !view_active()) ui_set_mode(MODE_HOME); else views_arrange(); sound_play("tray_open"); }
				draw_bar(); break;
			}
			if (g.rec >= 0 && U.rc[g.rec].v->floating) { struct view *v = U.rc[g.rec].v; overlay_close(); float_restore(v); break; }
			if (g.rec >= 0) {
				struct view *v = U.rc[g.rec].v; struct wlr_box b = rec_box(g.rec);
				card_set_view(v, v->thumb);
				U.cb = (struct box){ b.x, b.y, b.width, b.height, 1 };
				wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
				U.ov = OV_NONE; tween(&U.rec_p, 0, 200, NULL, NULL);
				G.mode = MODE_HOME; ui_apply();
				card_animate_to(G.area, 1, 240, open_done);
				break;
			}
			overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP);   /* the empty space: back where it was */
			break;
		}
		if (g.rec >= 0 && U.rc[g.rec].dx > 0) {
			if (U.rc[g.rec].dx > 140 || vx > 0.8) { view_close(U.rc[g.rec].v); tween(&U.rc[g.rec].dx, G.W, 200, NULL, NULL); tween(&U.rc[g.rec].a, 0, 200, NULL, NULL); }
			else { tween(&U.rc[g.rec].dx, 0, 160, NULL, NULL); tween(&U.rc[g.rec].a, 1, 160, NULL, NULL); }
			break;
		}
		if (!tap) break;
		if (g.rec == -10) { overlay_close(); launch_id("xfce4-taskmanager"); break; }
		if (g.rec == -11) {
			for (int i = 0; i < U.nrc; i++) { view_close(U.rc[i].v); tween(&U.rc[i].dx, G.W, 220, NULL, NULL); tween(&U.rc[i].a, 0, 220, NULL, NULL); }
			ui_toast("Closing all applications"); overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_HOME);
			break;
		}
		if (g.rec <= -100 && -100 - g.rec < U.nrc) {
			struct view *v = U.rc[-100 - g.rec].v;
			overlay_close();
			if (v->floating) float_maximise(v);
			else {
				if (G.mode == MODE_APP && view_active() == v) view_take_thumb(v);
				view_set_floating(v, true); float_any_redraw();
				if (G.mode == MODE_APP && !view_active()) ui_set_mode(MODE_HOME); else views_arrange();
				sound_play("tray_open");
			}
			draw_bar();
			break;
		}
		if (g.rec >= 0 && U.rc[g.rec].v->floating) { struct view *v = U.rc[g.rec].v; overlay_close(); float_restore(v); break; }
		if (g.rec >= 0) {
			struct view *v = U.rc[g.rec].v; struct wlr_box b = rec_box(g.rec);
			card_set_view(v, v->thumb);
			U.cb = (struct box){ b.x, b.y, b.width, b.height, 1 };
			wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
			U.ov = OV_NONE; tween(&U.rec_p, 0, 160, NULL, NULL);
			G.mode = MODE_HOME; ui_apply();
			card_animate_to(G.area, 1, 220, open_done);
		} else { overlay_close(); if (G.mode == MODE_APP) ui_set_mode(MODE_APP); }
		break;
	case T_HOTSEAT:
		if (!tap || g.hit < 0) break;
		if (g.hit == HS_SLOTS - 1) { U.dtab = 0; U.dpage = 0; drawer_open(true); break; }
		if (U.hs[g.hit][0]) { struct app *a = app_find(U.hs[g.hit]); struct wlr_box b = hs_slot_box(g.hit);
			if (a) launch(a, (struct wlr_box){ b.x + (b.width - ICON) / 2, b.y + (b.height - ICON - 18) / 2, ICON, ICON }); }
		break;
	case T_HOME:
		if (g.paging) {
			int p = U.page;
			if (dx < -G.W * 0.25 || vx < -0.4) p++;
			if (dx > G.W * 0.25 || vx > 0.4) p--;
			if (p < 0) p = 0;
			if (p >= U.pages) p = U.pages - 1;
			U.page = p;
			tween(&U.home_off, -p * G.W, 250, NULL, NULL); tween(&U.pz, 0, 300, NULL, NULL);
			draw_indicator(); draw_page(p);
			break;
		}
		if (!tap) break;
		if (g.sy < TOP_H) {
			int th = top_hit(g.sx, g.sy);
			if (th == 0 || th == 3) { struct app *b = app_find("goya-search"); if (b) launch(b, (struct wlr_box){ 16, 8, 40, 40 });
				else if ((b = app_find("org.goya.browser"))) launch_ex(b, (struct wlr_box){ 16, 8, 40, 40 }, "goya-browser https://www.google.com/"); }
			else if (th == 1) { U.dtab = 0; U.dpage = 0; drawer_open(true); }
			else if (th == 2) menu_show(0, -1, G.W - 310, TOP_H);
			break;
		}
		if (g.hit >= 0) {
			struct hitem *it = &U.items[g.hit];
			struct wlr_box b = item_box(it, -U.page * G.W);
			if (it->type == IT_APP) { struct app *a = app_find(it->val); if (a) launch(a, app_icon_rect(b)); }
			else widget_tap(it, b);
		}
		break;
	case T_DRAWER:
		if (g.paging) {
			int p = U.dpage;
			if (dx < -G.W * 0.25 || vx < -0.4) p++;
			if (dx > G.W * 0.25 || vx > 0.4) p--;
			if (p < 0) p = 0;
			if (p >= U.dpages) p = U.dpages - 1;
			U.dpage = p;
			tween(&U.drawer_off, -p * G.W, 250, NULL, NULL); tween(&U.pz, 0, 300, NULL, NULL);
			PAINT(U.drawer_dots, U.drawer, G.W, 24, 0, G.H - BAR_H - 28, { if (U.dpages > 1) dots(cr, G.W / 2.0, 12, U.dpages, U.dpage); });
			break;
		}
		if (!tap) break;
		if (g.sy < TOP_H) {
			if (g.sx > G.W - 72) menu_show(2, -1, 0, 0);
			else for (int i = 0; i < n_tabs; i++) if (g.sx >= tab_x[i] && g.sx < tab_x[i + 1]) {
				if (U.dtab != tab_id[i]) { U.dtab = tab_id[i]; U.dpage = 0; drawer_build(); U.drawer_off = 0; }
				break;
			}
			ui_apply();
			break;
		}
		if (g.hit >= 0 && U.dtab != 2) launch(U.dlist[g.hit], drawer_icon_box(g.hit));
		else if (g.hit >= 0) ui_toast("Touch and hold a widget to add it to the Home screen");
		break;
	default: break;
	}
	ui_apply(); schedule_frame();
}

/* ================================================================== init / relayout */
void ui_relayout(void) {
	if (!G.W) return;
	photo_pick(); U.photo_key[0] = 0;
	layout();
	if (U.page >= U.pages || !G.area.width) U.page = U.pages / 2;
	G.area = (struct wlr_box){ 0, 0, G.W, G.H - BAR_H };
	ui_wallpaper_reload();
	wlr_scene_rect_set_size(U.dim, G.W, G.H - BAR_H);
	resize_end();
	hs_load();
	home_load();
	photo_pick();
	U.home_off = -U.page * G.W;
	draw_pages(); draw_indicator(); draw_hotseat();
	if (G.mode == MODE_DRAWER) drawer_build();
	draw_bar();
	if (U.panel) panel_draw();
	if (U.ov == OV_RECENTS) rec_build();
	wlr_scene_node_raise_to_top(&U.rec_tree->node);
	if (U.panel) wlr_scene_node_raise_to_top(&U.panel->node);
	wlr_scene_node_raise_to_top(&U.bar->node);
	lock_relayout();
	osk_relayout();
	boot_start();
	static bool first = true;
	if (first) { first = false; if (cfg_get("lock_on_boot", "1")[0] == '1') lock_show(); }
	ui_apply();
}
void ui_init(void) {
	U.home = G.t_home;
	U.drawer = wlr_scene_tree_create(G.t_ui);
	float d[4] = { 0, 0, 0, 0.55 };
	U.drawer_dim = wlr_scene_rect_create(U.drawer, 4096, 4096, d);
	wlr_scene_node_set_enabled(&U.drawer->node, false);
	float z[4] = { 0, 0, 0, 0 };
	U.dim = wlr_scene_rect_create(G.t_ui, 1, 1, z);
	U.card_tree = wlr_scene_tree_create(G.t_ui);
	float w[4] = { 0, 0, 0, 1 };
	U.card_rect = wlr_scene_rect_create(U.card_tree, 1, 1, w);
	cairo_surface_t *cs = surf(1, 1); U.card_icon = sbuf_set(NULL, U.card_tree, cs); cairo_surface_destroy(cs);
	wlr_scene_node_set_enabled(&U.card_tree->node, false);
	U.rec_tree = wlr_scene_tree_create(G.t_ui);
	wlr_scene_node_set_enabled(&U.rec_tree->node, false);
	U.brightness = 0.6;
	U.drag = -1; U.drag_from_hs = -1; U.drop_hs = -1; U.rs_item = -1; U.drawer_p = 0;
	G.mode = MODE_HOME;
	lock_init();
	mon_sample();
	U.mon_timer = wl_event_loop_add_timer(G.loop, mon_tick, NULL);
	wl_event_source_timer_update(U.mon_timer, 2000);
}
