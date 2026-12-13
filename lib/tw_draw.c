/* libtw: TouchWiz pictures (imported from the user's P3110 firmware), any picture file, text. */
#define _GNU_SOURCE
#include "tw_priv.h"
#include <pango/pangocairo.h>
#include <jpeglib.h>
#include <setjmp.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

/* ------------------------------------------------------------------ pictures */
struct np { int x0, x1, y0, y1, pl, pt, pr, pb; };
#define NC 512
static struct pic { char *key; cairo_surface_t *s; struct np *np; bool tried; } pc[NC];
static bool land;
void tw_pics_orientation(bool l) { if (l != land) { land = l; } }

static unsigned h33(const char *s) { unsigned h = 5381; while (*s) h = h * 33 + (unsigned char)*s++; return h; }
static const char *base(int i) {
	static char home[400];
	if (i == 0) { snprintf(home, sizeof home, "%s/.local/share/goya/touchwiz", getenv("HOME") ? getenv("HOME") : "/nonexistent"); return home; }
	return "/usr/local/share/goya/touchwiz";
}
/* a file of the firmware's TouchWiz set (sounds/x.ogg, fonts/...): its path, or NULL */
const char *tw_path(const char *rel) {
	static char out[600];
	for (int i = 0; i < 2; i++) { snprintf(out, sizeof out, "%s/%s", base(i), rel); if (access(out, R_OK) == 0) return out; }
	return NULL;
}
static struct pic *slot(const char *key) {
	unsigned h = h33(key) % NC;
	for (int k = 0; k < NC; k++) {
		struct pic *e = &pc[(h + k) % NC];
		if (!e->key) { e->key = strdup(key); return e; }
		if (!strcmp(e->key, key)) return e;
	}
	struct pic *e = &pc[h];   /* full: reuse */
	if (e->s) cairo_surface_destroy(e->s);
	free(e->np); free(e->key); memset(e, 0, sizeof *e); e->key = strdup(key);
	return e;
}
void tw_cache_drop(void) {
	for (int i = 0; i < NC; i++) { if (pc[i].s) cairo_surface_destroy(pc[i].s); free(pc[i].np); free(pc[i].key); }
	memset(pc, 0, sizeof pc);
}

static cairo_surface_t *load_png(const char *p) {
	cairo_surface_t *s = cairo_image_surface_create_from_png(p);
	if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
	cairo_surface_destroy(s); return NULL;
}

struct jerr { struct jpeg_error_mgr m; jmp_buf jb; };
static void jexit(j_common_ptr c) { longjmp(((struct jerr *)c->err)->jb, 1); }
/* JPEG decoded straight to the wanted size (libjpeg scales by 1/2, 1/4, 1/8 for free) */
static cairo_surface_t *load_jpeg_mem(const unsigned char *data, size_t len, int max_w, int max_h) {
	struct jpeg_decompress_struct c; struct jerr e;
	c.err = jpeg_std_error(&e.m); e.m.error_exit = jexit;
	cairo_surface_t *s = NULL;
	if (setjmp(e.jb)) { jpeg_destroy_decompress(&c); if (s) cairo_surface_destroy(s); return NULL; }
	jpeg_create_decompress(&c);
	jpeg_mem_src(&c, data, len);
	jpeg_read_header(&c, TRUE);
	c.out_color_space = JCS_RGB;
	if (max_w > 0 && max_h > 0) {
		int d = 1; while (d < 8 && (int)c.image_width / (d * 2) >= max_w && (int)c.image_height / (d * 2) >= max_h) d *= 2;
		c.scale_num = 1; c.scale_denom = d;
	}
	jpeg_start_decompress(&c);
	s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, c.output_width, c.output_height);
	unsigned char *dst = cairo_image_surface_get_data(s); int stride = cairo_image_surface_get_stride(s);
	unsigned char *row = malloc(c.output_width * 3);
	while (c.output_scanline < c.output_height) {
		int y = c.output_scanline; JSAMPROW rp = row; jpeg_read_scanlines(&c, &rp, 1);
		uint32_t *o = (uint32_t *)(dst + y * stride);
		for (unsigned x = 0; x < c.output_width; x++) o[x] = 0xff000000u | row[x * 3] << 16 | row[x * 3 + 1] << 8 | row[x * 3 + 2];
	}
	free(row);
	cairo_surface_mark_dirty(s);
	jpeg_finish_decompress(&c); jpeg_destroy_decompress(&c);
	return s;
}
cairo_surface_t *tw_load_mem(const void *data, size_t len, int max_w, int max_h);
cairo_surface_t *tw_load_mem(const void *data, size_t len, int max_w, int max_h) {
	const unsigned char *d = data;
	if (len > 3 && d[0] == 0xff && d[1] == 0xd8) return load_jpeg_mem(d, len, max_w, max_h);
	if (len > 8 && !memcmp(d, "\x89PNG", 4)) {
		char tmp[] = "/tmp/tw-pngXXXXXX"; int fd = mkstemp(tmp);
		if (fd < 0) return NULL;
		if (write(fd, d, len) != (ssize_t)len) {}
		close(fd); cairo_surface_t *s = load_png(tmp); unlink(tmp); return s;
	}
	return NULL;
}
static cairo_surface_t *scale_down(cairo_surface_t *s, int max_w, int max_h) {
	if (!s || max_w <= 0 || max_h <= 0) return s;
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	double k = fmin((double)max_w / w, (double)max_h / h);
	if (k >= 1) return s;
	int nw = fmax(1, round(w * k)), nh = fmax(1, round(h * k));
	cairo_surface_t *o = cairo_image_surface_create(cairo_image_surface_get_format(s), nw, nh);
	cairo_t *cr = cairo_create(o); cairo_scale(cr, k, k); cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_destroy(cr);
	cairo_surface_destroy(s); return o;
}
cairo_surface_t *tw_load(const char *path, int max_w, int max_h) {
	size_t n = strlen(path);
	if (n > 4 && !strcasecmp(path + n - 4, ".png")) return scale_down(load_png(path), max_w, max_h);
	size_t len; char *data = tw_read_file(path, &len);
	if (!data) return NULL;
	cairo_surface_t *s = tw_load_mem(data, len, max_w, max_h); free(data);
	return scale_down(s, max_w, max_h);
}

/* alpha5: the GNOME and Plasma looks use no Samsung file but the apps' own icons. Every other firmware picture
 * ("ics-...") is not there for them: the app draws its own plain version; an action icon (search, delete, back...)
 * becomes the system's symbolic icon (Adwaita, or Breeze for Plasma), in the look's text colour. */
static bool look_allows(const char *name) {
	if (!tw__adw || strncmp(name, "ics-", 4)) return true;
	const char *b = strrchr(name, '/'); b = b ? b + 1 : name;
	return !strncmp(b, "ic_launcher", 11) || !strcmp(b, "icon") || !strcmp(b, "sym_def_app_icon") || strstr(b, "app_icon") != NULL || !strncmp(b, "home_icon_", 10);   /* the app's own icon */
}
static const struct { const char *kw, *icon; } SYM[] = {   /* the first keyword found in the picture's name wins */
	{ "search", "system-search" }, { "zoom_in", "zoom-in" }, { "zoom_out", "zoom-out" },
	{ "delete", "user-trash" }, { "trash", "user-trash" }, { "discard", "user-trash" }, { "_del", "user-trash" },
	{ "add", "list-add" }, { "new", "list-add" }, { "plus", "list-add" }, { "create", "list-add" },
	{ "edit", "document-edit" }, { "compose", "document-edit" }, { "save", "document-save" },
	{ "back", "go-previous" }, { "arrow_left", "go-previous" }, { "arrow_right", "go-next" }, { "forward", "go-next" },
	{ "close", "window-close" }, { "cancel", "window-close" }, { "clear", "edit-clear" },
	{ "preferences", "emblem-system" }, { "settings", "emblem-system" }, { "setting", "emblem-system" },
	{ "undo", "edit-undo" }, { "redo", "edit-redo" }, { "revert", "view-refresh" }, { "refresh", "view-refresh" }, { "reload", "view-refresh" },
	{ "sort", "view-sort-ascending" }, { "view", "view-grid" }, { "grid", "view-grid" }, { "list", "view-list" },
	{ "camera", "camera-photo" }, { "agenda", "x-office-calendar" }, { "calendar", "x-office-calendar" }, { "today", "x-office-calendar" },
	{ "share", "send-to" }, { "send", "mail-send" }, { "upload", "go-up" }, { "download", "folder-download" },
	{ "slideshow", "media-playback-start" }, { "stopshow", "media-playback-stop" },
	{ "pause", "media-playback-pause" }, { "play", "media-playback-start" }, { "stop", "media-playback-stop" },
	{ "next", "media-skip-forward" }, { "ff", "media-seek-forward" }, { "prev", "media-skip-backward" }, { "rew", "media-seek-backward" },
	{ "repeat", "media-playlist-repeat" }, { "shuffle", "media-playlist-shuffle" },
	{ "mute", "audio-volume-muted" }, { "vol", "audio-volume-high" }, { "sound", "audio-volume-high" },
	{ "fullscreen", "view-fullscreen" }, { "folder", "folder" }, { "home", "go-home" }, { "info", "help-about" }, { "help", "help-browser" },
	{ "star", "starred" }, { "favor", "starred" }, { "bookmark", "user-bookmarks" }, { "lock", "system-lock-screen" },
	{ "mic", "audio-input-microphone" }, { "keyboard", "input-keyboard" }, { "copy", "edit-copy" }, { "paste", "edit-paste" }, { "cut", "edit-cut" },
	{ "select", "edit-select-all" }, { "overflow", "view-more" }, { "menu_more", "view-more" }, { "more", "view-more" },
	{ "wifi", "network-wireless" }, { "bluetooth", "bluetooth" }, { "battery", "battery-good" }, { "alarm", "alarm" }, { "clock", "alarm" },
	{ "music", "folder-music" }, { "video", "folder-videos" }, { "photo", "image-x-generic" }, { "picture", "image-x-generic" }, { "gallery", "image-x-generic" },
	{ "print", "document-print" }, { "mail", "mail-unread" }, { "contact", "avatar-default" }, { "account", "avatar-default" },
	{ "rotate", "object-rotate-right" }, { "crop", "edit-cut" }, { "location", "find-location" }, { "map", "find-location" },
	{ "cc", "media-view-subtitles" }, { "hq", "emblem-system" }, { "translate", "preferences-desktop-locale" },
};
static const char *sym_dirs[] = { "/usr/share/icons/breeze/actions/22", "/usr/share/icons/breeze/places/22", "/usr/share/icons/breeze/status/22",
	"/usr/share/icons/breeze/devices/22", "/usr/share/icons/breeze/apps/22", "/usr/share/icons/breeze/actions/symbolic",
	"/usr/share/icons/Adwaita/symbolic/actions", "/usr/share/icons/Adwaita/symbolic/places", "/usr/share/icons/Adwaita/symbolic/status",
	"/usr/share/icons/Adwaita/symbolic/devices", "/usr/share/icons/Adwaita/symbolic/apps", "/usr/share/icons/Adwaita/symbolic/mimetypes",
	"/usr/share/icons/Adwaita/symbolic/emblems", "/usr/share/icons/Adwaita/symbolic/categories", "/usr/share/icons/Adwaita/symbolic/legacy" };
static cairo_surface_t *sym_load(const char *icon, int px, uint32_t col) {
	char p[400]; GdkPixbuf *pb = NULL;
	for (size_t i = tw__flavor == 1 ? 0 : 6; i < sizeof sym_dirs / sizeof *sym_dirs && !pb; i++) {
		snprintf(p, sizeof p, "%s/%s%s.svg", sym_dirs[i], icon, i < 5 ? "" : "-symbolic");
		if (access(p, R_OK) == 0) pb = gdk_pixbuf_new_from_file_at_size(p, px, px, NULL);
	}
	if (!pb) return NULL;
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), st = gdk_pixbuf_get_rowstride(pb), ch = gdk_pixbuf_get_n_channels(pb);
	const guchar *px_ = gdk_pixbuf_read_pixels(pb);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	unsigned char *d = cairo_image_surface_get_data(s); int ds = cairo_image_surface_get_stride(s);
	unsigned r = col >> 16 & 255, g = col >> 8 & 255, b = col & 255;
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {   /* the icon's shape, in the look's colour (premultiplied) */
		unsigned a = ch == 4 ? px_[y * st + x * 4 + 3] : 255;
		uint32_t *o = (uint32_t *)(d + y * ds + x * 4);
		*o = a << 24 | (r * a / 255) << 16 | (g * a / 255) << 8 | (b * a / 255);
	}
	cairo_surface_mark_dirty(s); g_object_unref(pb);
	return s;
}
static cairo_surface_t *sym_for(const char *name) {
	const char *b = strrchr(name, '/'); b = b ? b + 1 : name;
	if (strncmp(b, "ic_", 3) && strncmp(b, "btn_", 4) && strncmp(b, "title_ic", 8) && !strstr(b, "_ic_") && !strstr(b, "icon")) return NULL;
	char low[160]; snprintf(low, sizeof low, "%s", b); for (char *c = low; *c; c++) *c = (char)tolower((unsigned char)*c);
	const char *icon = NULL;
	for (size_t i = 0; i < sizeof SYM / sizeof *SYM && !icon; i++) if (strstr(low, SYM[i].kw)) icon = SYM[i].icon;
	if (!icon) return NULL;
	uint32_t col = tw__fgcolor();
	char key[220]; snprintf(key, sizeof key, "S%06x%d%s", col, tw__flavor, icon);
	struct pic *e = slot(key);
	if (!e->tried) { e->tried = true; e->s = sym_load(icon, 24, col); }
	return e->s;
}
static struct pic nopic;   /* what a look without Samsung files gets for a firmware picture */
static cairo_surface_t *sym_cached(const char *icon, int px, uint32_t col) {
	char key[220]; snprintf(key, sizeof key, "Y%06x%d%d%s", col & 0xffffff, px, tw__flavor, icon);
	struct pic *e = slot(key);
	if (!e->tried) { e->tried = true; e->s = sym_load(icon, px, col); }
	return e->s;
}
static bool tw_sym_(cairo_t *cr, const char *icon, tw_rect r, uint32_t color);
static bool keep_dir(const char *n);
bool tw_sym(cairo_t *cr, const char *icon, tw_rect r, uint32_t color) {
	if (!keep_dir(icon)) return tw_sym_(cr, icon, r, color);
	cairo_save(cr); tw_unflip(cr, r.x, r.w); bool ok = tw_sym_(cr, icon, r, color); cairo_restore(cr); return ok;
}
static bool tw_sym_(cairo_t *cr, const char *icon, tw_rect r, uint32_t color) {
	/* GNOME draws its symbolic icons at 16 px, Breeze its toolbar icons at 22 px; only a big empty-state picture is drawn big */
	int px = (int)fmin(r.w, r.h); if (px < 8) return false;
	if (px <= 56) px = tw__flavor == 1 ? (px >= 22 ? 22 : 16) : (px > 40 ? 20 : 16); else px = (int)fmin(px, 96);
	cairo_surface_t *s = sym_cached(icon, px, color); if (!s) return false;
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), a = (color >> 24) ? (color >> 24) / 255.0 : 1;
	cairo_set_source_surface(cr, s, round(r.x + (r.w - w) / 2), round(r.y + (r.h - h) / 2)); cairo_paint_with_alpha(cr, a);
	return true;
}
static const char *full_dirs[][2] = { { "/usr/share/icons/breeze/places/64", "" }, { "/usr/share/icons/breeze/mimetypes/64", "" }, { "/usr/share/icons/breeze/devices/64", "" },
	{ "/usr/share/icons/Adwaita/scalable/places", "" }, { "/usr/share/icons/Adwaita/scalable/mimetypes", "" }, { "/usr/share/icons/Adwaita/scalable/devices", "" },
	{ "/usr/share/icons/Adwaita/scalable/apps", "" }, { "/usr/share/icons/hicolor/scalable/apps", "" } };
static bool tw_theme_icon_(cairo_t *cr, const char *icon, tw_rect r);
bool tw_theme_icon(cairo_t *cr, const char *icon, tw_rect r) {
	if (!keep_dir(icon)) return tw_theme_icon_(cr, icon, r);
	cairo_save(cr); tw_unflip(cr, r.x, r.w); bool ok = tw_theme_icon_(cr, icon, r); cairo_restore(cr); return ok;
}
static bool tw_theme_icon_(cairo_t *cr, const char *icon, tw_rect r) {
	int px = (int)fmin(r.w, r.h); if (px < 8) return false;
	char key[220]; snprintf(key, sizeof key, "F%d%d%s", px, tw__flavor, icon);
	struct pic *e = slot(key);
	if (!e->tried) {
		e->tried = true;
		for (size_t i = tw__flavor == 1 ? 0 : 3; i < sizeof full_dirs / sizeof *full_dirs && !e->s; i++) {
			char p[400]; snprintf(p, sizeof p, "%s/%s.svg", full_dirs[i][0], icon); if (access(p, R_OK)) continue;
			GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_size(p, px, px, NULL); if (!pb) continue;
			int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), st = gdk_pixbuf_get_rowstride(pb), ch = gdk_pixbuf_get_n_channels(pb);
			const guchar *sp = gdk_pixbuf_read_pixels(pb);
			e->s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
			unsigned char *d = cairo_image_surface_get_data(e->s); int ds = cairo_image_surface_get_stride(e->s);
			for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {   /* RGBA -> premultiplied ARGB */
				const guchar *q = sp + y * st + x * ch; unsigned a = ch == 4 ? q[3] : 255;
				*(uint32_t *)(d + y * ds + x * 4) = a << 24 | (q[0] * a / 255) << 16 | (q[1] * a / 255) << 8 | (q[2] * a / 255);
			}
			cairo_surface_mark_dirty(e->s); g_object_unref(pb);
		}
	}
	if (!e->s) return false;
	double w = cairo_image_surface_get_width(e->s), h = cairo_image_surface_get_height(e->s);
	cairo_set_source_surface(cr, e->s, round(r.x + (r.w - w) / 2), round(r.y + (r.h - h) / 2)); cairo_paint(cr);
	return true;
}

/* "ics-<apk>/name": the landscape variant (ics-<apk>/land/name) wins in landscape */
static struct pic *get_(const char *name);
static struct pic *get(const char *name) {
	if (!look_allows(name)) { nopic.s = sym_for(name); return &nopic; }
	/* dark mode: a light app's holo_light pictures are taken in their holo_dark form when the firmware has it */
	if (tw__night && strstr(name, "holo_light")) {
		char d[300]; snprintf(d, sizeof d, "%s", name); char *h = strstr(d, "holo_light");
		memmove(h + 9, h + 10, strlen(h + 10) + 1); memcpy(h, "holo_dark", 9);
		struct pic *e = get_(d); if (e->s) return e;
	}
	return get_(name);
}
static struct pic *get_(const char *name) {
	char key[300]; snprintf(key, sizeof key, "%c%s", land ? 'L' : 'P', name);
	struct pic *e = slot(key);
	if (e->tried) return e;
	e->tried = true;
	const char *sl = strchr(name, '/');
	char cand[2][300]; int nc = 0;
	if (land && sl) snprintf(cand[nc++], 300, "%.*s/land/%s", (int)(sl - name), name, sl + 1);
	snprintf(cand[nc++], 300, "%s", name);
	for (int c = 0; c < nc && !e->s; c++)
		for (int b = 0; b < 2 && !e->s; b++)
			for (int x = 0; x < 2 && !e->s; x++) {
				char p[700]; snprintf(p, sizeof p, "%s/%s%s", base(b), cand[c], x ? ".jpg" : ".png");
				if (access(p, R_OK)) continue;
				e->s = x ? tw_load(p, 0, 0) : load_png(p);
				if (!e->s) continue;
				char npf[720]; snprintf(npf, sizeof npf, "%s/%s.9", base(b), cand[c]);
				FILE *f = fopen(npf, "r");
				if (f) {
					struct np n;
					if (fscanf(f, "%d %d %d %d %d %d %d %d", &n.x0, &n.x1, &n.y0, &n.y1, &n.pl, &n.pt, &n.pr, &n.pb) == 8) { e->np = malloc(sizeof n); *e->np = n; }
					fclose(f);
				}
			}
	return e;
}
cairo_surface_t *tw_img(const char *name) { return get(name)->s; }
int tw_img_w(const char *name) { cairo_surface_t *s = tw_img(name); return s ? cairo_image_surface_get_width(s) : 0; }
int tw_img_h(const char *name) { cairo_surface_t *s = tw_img(name); return s ? cairo_image_surface_get_height(s) : 0; }

/* a mirrored layout keeps pictures as they are, except the ones that point a way (back, next, arrows), as Android's
 * autoMirrored drawables */
static bool points_a_way(const char *n) { return n && (strstr(n, "back") || strstr(n, "arrow") || strstr(n, "_next") || strstr(n, "_prev") || strstr(n, "forward") || strstr(n, "expander") || strstr(n, "navigate")); }
static bool keep_dir(const char *n) { return tw__rtl && !tw__unflipped && !points_a_way(n); }
bool tw_pic(cairo_t *cr, const char *name, double x, double y) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	if (keep_dir(name)) { cairo_save(cr); tw_unflip(cr, round(x), cairo_image_surface_get_width(s)); }
	cairo_set_source_surface(cr, s, round(x), round(y)); cairo_paint(cr);
	if (keep_dir(name)) cairo_restore(cr);
	return true;
}
bool tw_pic_fill(cairo_t *cr, const char *name, tw_rect r) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_save(cr); cairo_translate(cr, r.x, r.y); cairo_scale(cr, r.w / w, r.h / h);
	cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	return true;
}
static bool tw_pic_fit_(cairo_t *cr, const char *name, tw_rect r);
bool tw_pic_fit(cairo_t *cr, const char *name, tw_rect r) {
	if (!keep_dir(name)) return tw_pic_fit_(cr, name, r);
	cairo_save(cr); tw_unflip(cr, r.x, r.w); bool ok = tw_pic_fit_(cr, name, r); cairo_restore(cr); return ok;
}
static bool tw_pic_fit_(cairo_t *cr, const char *name, tw_rect r) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), k = fmin(1.0, fmin(r.w / w, r.h / h));
	if (k >= 1) { cairo_set_source_surface(cr, s, round(r.x + (r.w - w) / 2), round(r.y + (r.h - h) / 2)); cairo_paint(cr); return true; }
	cairo_save(cr); cairo_translate(cr, r.x + (r.w - w * k) / 2, r.y + (r.h - h * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	return true;
}
static void part(cairo_t *cr, cairo_surface_t *s, double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh) {
	if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
	cairo_save(cr); cairo_rectangle(cr, dx, dy, dw, dh); cairo_clip(cr);
	cairo_translate(cr, dx, dy); cairo_scale(cr, dw / sw, dh / sh);
	cairo_set_source_surface(cr, s, -sx, -sy);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr); cairo_restore(cr);
}
bool tw_9(cairo_t *cr, const char *name, tw_rect r) {
	struct pic *e = get(name); if (!e->s) return false;
	if (!e->np) return tw_pic_fill(cr, name, r);
	struct np *n = e->np; cairo_surface_t *s = e->s;
	double W = cairo_image_surface_get_width(s), H = cairo_image_surface_get_height(s);
	double l = n->x0, rr = W - n->x1, t = n->y0, b = H - n->y1;
	if (l + rr > r.w) { double k = r.w / (l + rr); l *= k; rr *= k; }
	if (t + b > r.h) { double k = r.h / (t + b); t *= k; b *= k; }
	double x = round(r.x), y = round(r.y), w = round(r.w), h = round(r.h);
	double xs[4] = { x, x + l, x + w - rr, x + w }, ys[4] = { y, y + t, y + h - b, y + h };
	double us[4] = { 0, n->x0, n->x1, W }, vs[4] = { 0, n->y0, n->y1, H };
	for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++)
		part(cr, s, us[j], vs[i], us[j + 1] - us[j], vs[i + 1] - vs[i], xs[j], ys[i], xs[j + 1] - xs[j], ys[i + 1] - ys[i]);
	return true;
}
bool tw_9pad(const char *name, double *l, double *t, double *r, double *b) {
	struct pic *e = get(name); if (!e->np) { *l = *t = *r = *b = 0; return false; }
	*l = e->np->pl; *t = e->np->pt; *r = e->np->pr; *b = e->np->pb; return true;
}

/* ------------------------------------------------------------------ colours, shapes */
void tw_rgb(cairo_t *cr, uint32_t c) {
	c = tw__map(c);
	double a = (c >> 24) ? ((c >> 24) & 255) / 255.0 : 1.0;
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}
void tw_fill_rect(cairo_t *cr, tw_rect r, uint32_t c) { tw_rgb(cr, c); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); }
void tw_round_rect(cairo_t *cr, tw_rect r, double rad) {
	cairo_new_sub_path(cr);
	cairo_arc(cr, r.x + r.w - rad, r.y + rad, rad, -M_PI / 2, 0);
	cairo_arc(cr, r.x + r.w - rad, r.y + r.h - rad, rad, 0, M_PI / 2);
	cairo_arc(cr, r.x + rad, r.y + r.h - rad, rad, M_PI / 2, M_PI);
	cairo_arc(cr, r.x + rad, r.y + rad, rad, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}

/* ------------------------------------------------------------------ text */
#define FONT "Roboto, Noto Sans, Noto Sans Arabic, DejaVu Sans"
const char *tw__palfont(void);
const char *tw__font(void) { return tw__adw ? tw__palfont() : FONT; }
static PangoContext *pctx;
#define layout tw__layout   /* also used by tw_textarea */
PangoLayout *tw__layout(const char *s, double size, int flags, double w);
PangoLayout *tw__layout(const char *s, double size, int flags, double w) {
	if (!pctx) { PangoFontMap *fm = pango_cairo_font_map_get_default(); pctx = pango_font_map_create_context(fm); }
	PangoLayout *ly = pango_layout_new(pctx);
	char f[200]; snprintf(f, sizeof f, "%s %s%.1fpx", tw__font(), flags & TW_BOLD ? "Bold " : flags & TW_LIGHT ? "Light " : "", size);
	PangoFontDescription *fd = pango_font_description_from_string(f);
	pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, s ? s : "", -1);
	if (w > 0) {
		pango_layout_set_width(ly, (int)(w * PANGO_SCALE));
		if (flags & TW_WRAP) pango_layout_set_wrap(ly, PANGO_WRAP_WORD_CHAR);
		else if (!(flags & TW_NOELLIPSIS)) pango_layout_set_ellipsize(ly, PANGO_ELLIPSIZE_END);
	}
	pango_layout_set_alignment(ly, (flags & 3) == TW_CENTER ? PANGO_ALIGN_CENTER : (flags & 3) == TW_RIGHT ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
	pango_layout_set_auto_dir(ly, TRUE);
	return ly;
}
int tw__unflipped;   /* > 0: inside a part already drawn in its own direction (a text field) */
double tw_text(cairo_t *cr, const char *s, tw_rect r, double size, uint32_t color, int flags) {
	if (!s || !*s) return 0;
	s = tw_tr(s);
	bool mir = tw__rtl && !tw__unflipped;
	PangoLayout *ly = layout(s, size, flags, r.w);
	if (mir) {   /* the mirrored layout: the text reads from its start side, which is now the right */
		pango_layout_set_auto_dir(ly, FALSE);
		PangoContext *pc = pango_layout_get_context(ly); pango_context_set_base_dir(pc, PANGO_DIRECTION_RTL); pango_layout_context_changed(ly);
		if (r.w > 0) pango_layout_set_alignment(ly, (flags & 3) == TW_CENTER ? PANGO_ALIGN_CENTER : (flags & 3) == TW_RIGHT ? PANGO_ALIGN_LEFT : PANGO_ALIGN_RIGHT);
	}
	pango_cairo_update_context(cr, pctx);
	int lw, lh; pango_layout_get_pixel_size(ly, &lw, &lh);
	double y = r.y;
	if (flags & TW_MIDDLE) y = r.y + (r.h - lh) / 2;
	cairo_save(cr);
	if (mir) tw_unflip(cr, r.x, r.w > 0 ? r.w : lw);
	if (r.h > 0 && (flags & TW_WRAP)) { cairo_rectangle(cr, r.x - 2, r.y, r.w + 4, r.h); cairo_clip(cr); }
	tw_rgb(cr, color); cairo_move_to(cr, round(r.x), round(y)); pango_cairo_show_layout(cr, ly);
	cairo_restore(cr);
	g_object_unref(ly);
	return lh;
}
double tw_text_w(const char *s, double size, int flags) {
	s = tw_tr(s);
	PangoLayout *ly = layout(s, size, flags, 0); int w, h; pango_layout_get_pixel_size(ly, &w, &h); g_object_unref(ly); return w;
}
/* where the caret stands before byte idx (Arabic, Hebrew: the text runs right to left, the caret goes with it) */
double tw_text_caret_x(const char *s, size_t idx, double size, int flags) {
	if (!s || !*s) return 0;
	PangoLayout *ly = layout(s, size, flags, 0); PangoRectangle st;
	pango_layout_get_cursor_pos(ly, (int)idx, &st, NULL); g_object_unref(ly);
	return PANGO_PIXELS(st.x);
}
bool tw_text_rtl(const char *s) {   /* the first strong letter decides (what pango_find_base_dir did) */
	for (const char *p = s; p && *p; p = g_utf8_next_char(p)) {
		switch (g_unichar_get_script(g_utf8_get_char(p))) {
		case G_UNICODE_SCRIPT_ARABIC: case G_UNICODE_SCRIPT_HEBREW: case G_UNICODE_SCRIPT_SYRIAC: case G_UNICODE_SCRIPT_THAANA: case G_UNICODE_SCRIPT_NKO: return true;
		case G_UNICODE_SCRIPT_COMMON: case G_UNICODE_SCRIPT_INHERITED: case G_UNICODE_SCRIPT_UNKNOWN: continue;
		default: return false;
		}
	}
	return false;
}
double tw_text_h(const char *s, double w, double size, int flags) {
	s = tw_tr(s);
	PangoLayout *ly = layout(s, size, flags | TW_WRAP, w); int lw, h; pango_layout_get_pixel_size(ly, &lw, &h); g_object_unref(ly); return h;
}

/* save a picture as JPEG (photos: camera, photo editor) */
bool tw_save_jpeg(cairo_surface_t *s, const char *path, int quality) {
	if (!s || cairo_surface_status(s)) return false;
	cairo_surface_flush(s);
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
	cairo_format_t f = cairo_image_surface_get_format(s);
	if (f != CAIRO_FORMAT_RGB24 && f != CAIRO_FORMAT_ARGB32) return false;
	FILE *fp = fopen(path, "wb"); if (!fp) return false;
	struct jpeg_compress_struct c; struct jerr e;
	c.err = jpeg_std_error(&e.m); e.m.error_exit = jexit;
	unsigned char *row = malloc((size_t)w * 3);
	if (setjmp(e.jb)) { jpeg_destroy_compress(&c); fclose(fp); free(row); return false; }
	jpeg_create_compress(&c); jpeg_stdio_dest(&c, fp);
	c.image_width = w; c.image_height = h; c.input_components = 3; c.in_color_space = JCS_RGB;
	jpeg_set_defaults(&c); jpeg_set_quality(&c, quality, TRUE); jpeg_start_compress(&c, TRUE);
	const unsigned char *d = cairo_image_surface_get_data(s);
	while (c.next_scanline < (unsigned)h) {
		const uint32_t *p = (const uint32_t *)(d + (size_t)c.next_scanline * st);
		for (int x = 0; x < w; x++) {
			uint32_t v = p[x]; unsigned a = f == CAIRO_FORMAT_ARGB32 ? v >> 24 : 255;
			unsigned r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
			if (a && a < 255) { r = r * 255 / a; g = g * 255 / a; b = b * 255 / a; }   /* un-premultiply */
			if (!a) r = g = b = 255;
			row[x * 3] = r; row[x * 3 + 1] = g; row[x * 3 + 2] = b;
		}
		JSAMPROW rp = row; jpeg_write_scanlines(&c, &rp, 1);
	}
	jpeg_finish_compress(&c); jpeg_destroy_compress(&c); fclose(fp); free(row);
	return true;
}
