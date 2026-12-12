/* TabWizDE Photo editor — the tablet Photo editor (photoretouching pictures): Select picture / Take picture, then
 * Rotation (rotate, flip), Crop (ratios), Colour (auto adjust, brightness, contrast, saturation, greyscale), Effect
 * (sepia, negative, blur, sharpen); undo / redo; Save keeps the original and writes a copy.  goya-photoeditor [FILE] */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define R "ics-photoretouching_espresso/"
#define MAXPX 1600       /* work size: keeps RAM low on the tablet */
#define NUNDO 4

/* ------------------------------------------------------------------ pictures list */
typedef struct { char *path; time_t mt; cairo_surface_t *th; int ts; } pic;
static pic P[3000]; static int NP; static bool listed;
static bool is_pic(const char *n) { const char *e = strrchr(n, '.'); return e && (!strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".png")); }
static void walk(const char *d, int depth) {
	if (depth > 4) return;
	DIR *dd = opendir(d);
	if (!dd) return;
	struct dirent *e;
	while ((e = readdir(dd)) && NP < 3000) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", d, e->d_name); struct stat st; if (stat(p, &st)) continue;
		if (S_ISDIR(st.st_mode)) walk(p, depth + 1);
		else if (is_pic(e->d_name)) { P[NP].path = strdup(p); P[NP].mt = st.st_mtime; P[NP].th = NULL; P[NP].ts = 0; NP++; }
	}
	closedir(dd);
}
static int by_mt(const void *a, const void *b) { const pic *x = a, *y = b; return (y->mt > x->mt) - (y->mt < x->mt); }
static void scan(void *u) { (void)u; const char *dirs[] = { "Pictures", "DCIM", "Downloads" }; for (int i = 0; i < 3; i++) { char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", getenv("HOME"), dirs[i]); walk(p, 0); } if ((NP) > 0) qsort(P, NP, sizeof *P, by_mt); }
static void scanned(void *u) { (void)u; listed = true; tw_redraw(); }
static bool tbusy;
typedef struct { int i; cairo_surface_t *s; } tj;
static void tw_th(void *u) { tj *j = u; j->s = tw_load(P[j->i].path, 200, 150); }
static void td_th(void *u) { tj *j = u; P[j->i].th = j->s; P[j->i].ts = 2; tbusy = false; free(j); tw_redraw(); }

/* ------------------------------------------------------------------ the picture being edited */
static cairo_surface_t *img, *undo_[NUNDO], *redo_[NUNDO]; static int nu, nr;
static char path[PATH_MAX];
static int screen;   /* 0 start, 1 choose, 2 edit */

static cairo_surface_t *dup_s(cairo_surface_t *s) {
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h); cairo_t *c = cairo_create(d);
	cairo_set_source_surface(c, s, 0, 0); cairo_paint(c); cairo_destroy(c); return d;
}
static void push_undo(void) {
	if (nu == NUNDO) { cairo_surface_destroy(undo_[0]); memmove(undo_, undo_ + 1, sizeof *undo_ * (NUNDO - 1)); nu--; }
	undo_[nu++] = dup_s(img);
	while (nr) cairo_surface_destroy(redo_[--nr]);
}
static void set_img(cairo_surface_t *n) { cairo_surface_destroy(img); img = n; tw_redraw(); }
static void do_undo(void) { if (!nu) return; if (nr < NUNDO) redo_[nr++] = img; else cairo_surface_destroy(img); img = undo_[--nu]; tw_redraw(); }
static void do_redo(void) { if (!nr) return; if (nu < NUNDO) undo_[nu++] = img; else cairo_surface_destroy(img); img = redo_[--nr]; tw_redraw(); }

static void open_pic(const char *p) {
	cairo_surface_t *s = tw_load(p, MAXPX, MAXPX);
	if (!s) { tw_toast("Cannot open this picture"); return; }
	if (img) cairo_surface_destroy(img);
	img = dup_s(s); cairo_surface_destroy(s);
	while (nu) cairo_surface_destroy(undo_[--nu]);
	while (nr) cairo_surface_destroy(redo_[--nr]);
	snprintf(path, sizeof path, "%s", p); screen = 2;
	const char *b = strrchr(p, '/'); tw_set_title(b ? b + 1 : p); tw_redraw();
}

/* geometry */
static void rotate(int dir) {
	push_undo();
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_RGB24, h, w); cairo_t *c = cairo_create(d);
	if (dir > 0) { cairo_translate(c, h, 0); cairo_rotate(c, M_PI / 2); } else { cairo_translate(c, 0, w); cairo_rotate(c, -M_PI / 2); }
	cairo_set_source_surface(c, img, 0, 0); cairo_paint(c); cairo_destroy(c); set_img(d);
}
static void flip(bool horiz) {
	push_undo();
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h); cairo_t *c = cairo_create(d);
	if (horiz) { cairo_translate(c, w, 0); cairo_scale(c, -1, 1); } else { cairo_translate(c, 0, h); cairo_scale(c, 1, -1); }
	cairo_set_source_surface(c, img, 0, 0); cairo_paint(c); cairo_destroy(c); set_img(d);
}
static void crop(double r) {
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img), nw = w, nh = h, x = 0, y = 0;
	if ((double)w / h > r) { nw = (int)(h * r); x = (w - nw) / 2; } else { nh = (int)(w / r); y = (h - nh) / 2; }
	if (nw == w && nh == h) return;
	push_undo();
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_RGB24, nw, nh); cairo_t *c = cairo_create(d);
	cairo_set_source_surface(c, img, -x, -y); cairo_paint(c); cairo_destroy(c); set_img(d);
}

/* colour: per pixel on RGB24 */
static inline int clampi(double v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5); }
typedef void (*pxfn)(int *r, int *g, int *b, void *ud);
static void each(cairo_surface_t *s, pxfn f, void *ud) {
	cairo_surface_flush(s);
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	for (int y = 0; y < h; y++) { uint32_t *p = (uint32_t *)(d + (size_t)y * st);
		for (int x = 0; x < w; x++) { int r = (p[x] >> 16) & 255, g = (p[x] >> 8) & 255, b = p[x] & 255; f(&r, &g, &b, ud); p[x] = 0xff000000u | r << 16 | g << 8 | b; } }
	cairo_surface_mark_dirty(s);
}
typedef struct { double br, ct, sat; } adj;
static void f_adj(int *r, int *g, int *b, void *u) {
	adj *a = u; double R_ = *r, G = *g, B = *b, l = 0.299 * R_ + 0.587 * G + 0.114 * B;
	R_ = l + (R_ - l) * a->sat; G = l + (G - l) * a->sat; B = l + (B - l) * a->sat;
	R_ = (R_ - 128) * a->ct + 128; G = (G - 128) * a->ct + 128; B = (B - 128) * a->ct + 128;
	*r = clampi(R_ * a->br); *g = clampi(G * a->br); *b = clampi(B * a->br);
}
static void f_grey(int *r, int *g, int *b, void *u) { (void)u; int l = clampi(0.299 * *r + 0.587 * *g + 0.114 * *b); *r = *g = *b = l; }
static void f_sepia(int *r, int *g, int *b, void *u) { (void)u; double l = (0.299 * *r + 0.587 * *g + 0.114 * *b) / 255; *r = clampi(0x2a + (0xf0 - 0x2a) * l); *g = clampi(0x1a + (0xdc - 0x1a) * l); *b = clampi(0x05 + (0xb4 - 0x05) * l); }
static void f_neg(int *r, int *g, int *b, void *u) { (void)u; *r = 255 - *r; *g = 255 - *g; *b = 255 - *b; }
typedef struct { int lo[3], hi[3]; } lv;
static void f_lv(int *r, int *g, int *b, void *u) { lv *l = u; int *c[3] = { r, g, b }; for (int i = 0; i < 3; i++) *c[i] = l->hi[i] > l->lo[i] ? clampi((*c[i] - l->lo[i]) * 255.0 / (l->hi[i] - l->lo[i])) : *c[i]; }
static void auto_adjust(void) {
	int hist[3][256] = { { 0 } }; cairo_surface_flush(img);
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img), st = cairo_image_surface_get_stride(img);
	unsigned char *d = cairo_image_surface_get_data(img);
	for (int y = 0; y < h; y += 2) for (int x = 0; x < w; x += 2) { uint32_t p = ((uint32_t *)(d + (size_t)y * st))[x]; hist[0][(p >> 16) & 255]++; hist[1][(p >> 8) & 255]++; hist[2][p & 255]++; }
	int n = ((h + 1) / 2) * ((w + 1) / 2), cut = n / 200; lv l;
	for (int c = 0; c < 3; c++) { int s = 0, i = 0; while (i < 255 && (s += hist[c][i]) <= cut) i++; l.lo[c] = i; s = 0; i = 255; while (i > 0 && (s += hist[c][i]) <= cut) i--; l.hi[c] = i; }
	push_undo(); each(img, f_lv, &l); tw_redraw();
}
static void filter(int kind) {   /* 0 blur, 1 sharpen: 3x3 (twice for blur) */
	push_undo();
	for (int pass = 0; pass < (kind ? 1 : 2); pass++) {
		cairo_surface_t *src = dup_s(img); cairo_surface_flush(src); cairo_surface_flush(img);
		int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img), st = cairo_image_surface_get_stride(img);
		unsigned char *s = cairo_image_surface_get_data(src), *d = cairo_image_surface_get_data(img);
		for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) {
			int acc[3] = { 0 }, cnt = 0;
			for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
				uint32_t p = ((uint32_t *)(s + (size_t)(y + dy) * st))[x + dx];
				int k = kind ? (dx || dy ? -1 : 9) : (dx || dy ? 1 : 2); cnt += k;
				acc[0] += k * (int)((p >> 16) & 255); acc[1] += k * (int)((p >> 8) & 255); acc[2] += k * (int)(p & 255);
			}
			((uint32_t *)(d + (size_t)y * st))[x] = 0xff000000u | clampi(acc[0] / (double)cnt) << 16 | clampi(acc[1] / (double)cnt) << 8 | clampi(acc[2] / (double)cnt);
		}
		cairo_surface_mark_dirty(img); cairo_surface_destroy(src);
	}
	tw_redraw();
}
static void save(void) {
	char out[PATH_MAX + 64]; char base[PATH_MAX]; snprintf(base, sizeof base, "%s", path);
	char *dot = strrchr(base, '.'); if (dot && dot > strrchr(base, '/')) *dot = 0;
	time_t n = time(NULL); struct tm t; localtime_r(&n, &t); char ts[40]; strftime(ts, sizeof ts, "_edit_%Y%m%d_%H%M%S.jpg", &t);
	snprintf(out, sizeof out, "%s%s", base, ts);
	if (tw_save_jpeg(img, out, 92)) { char m[PATH_MAX + 80]; const char *b = strrchr(out, '/'); snprintf(m, sizeof m, "Saved as %s", b ? b + 1 : out); tw_toast(m); }
	else tw_toast("Could not save");
}

/* ------------------------------------------------------------------ screens */
static int menu = -1;                 /* open sub menu: 0 rotation, 1 crop, 2 colour, 3 effect */
static bool adj_open, looks_open; static adj A = { 1, 1, 1 }; static cairo_surface_t *preview;
static double sl[3] = { 0.5, 0.5, 0.5 };

static bool big_button(int id, cairo_t *cr, tw_rect r, const char *icon, const char *label) {
	bool h = tw_held(id, r);
	tw_pic_fill(cr, h ? R "photoeditor_btn_main_p" : R "photoeditor_btn_main", r);
	tw_pic_fit(cr, icon, tw_r(r.x + 20, r.y + 6, 50, r.h - 12));
	tw_text(cr, label, tw_r(r.x + 80, r.y, r.w - 100, r.h), 20, 0xffffff, TW_MIDDLE);
	return tw_tap(id, r);
}
static void start(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, R "photoeditor_main_bg", tw_r(0, 0, w, h));
	tw_pic_fill(cr, R "photo_editor_top_bg", tw_r(0, 0, w, 56));
	tw_pic_fit(cr, R "icon", tw_r(8, 4, 48, 48));
	tw_text(cr, "Photo editor", tw_r(64, 0, w - 80, 56), 21, 0xffffff, TW_MIDDLE);
	double bw = fmin(411, w - 60), x = (w - bw) / 2, y = h / 2.0 - 70;
	if (big_button(tw_id("sel", 0), cr, tw_r(x, y, bw, 62), R "photoeditor_icon_select_image", "Select picture")) { screen = 1; if (!listed && !NP) tw_thread(scan, scanned, NULL); }
	if (big_button(tw_id("cam", 0), cr, tw_r(x, y + 84, bw, 62), R "photoeditor_icon_capture_image", "Take picture")) tw_spawn("goya-camera");
}
static void choose(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0.07, 0.075, 0.08); cairo_paint(cr);
	tw_pic_fill(cr, R "photo_editor_top_bg", tw_r(0, 0, w, 56));
	if (tw_icon_button(tw_id("back", 0), cr, tw_r(0, 0, 56, 56), R "photoeditor_icon_back_arrow")) { screen = 0; return; }
	tw_text(cr, "Select picture", tw_r(64, 0, w - 80, 56), 21, 0xffffff, TW_MIDDLE);
	if (!listed) { tw_spinner(cr, w / 2.0, h / 2.0, 48); return; }
	if (!NP) { tw_text(cr, "No pictures in Pictures, DCIM or Downloads.", tw_r(0, h / 2.0, w, 30), 17, 0x9aa3ab, TW_CENTER); return; }
	int cols = (int)fmax(2, (w - 16) / 170); double cw = (w - 16.0) / cols, ch = cw * 0.75;
	tw_rect area = tw_r(0, 56, w, h - 56);
	double off = tw_scroll_begin(cr, tw_id("grid", 0), area, ((NP + cols - 1) / cols) * ch + 16);
	for (int i = 0; i < NP; i++) {
		tw_rect r = tw_r(8 + (i % cols) * cw + 3, 64 + (i / cols) * ch - off + 3, cw - 6, ch - 6);
		if (r.y + r.h < 56 || r.y > h) continue;
		if (!P[i].ts && !tbusy) { P[i].ts = 1; tbusy = true; tj *j = calloc(1, sizeof *j); j->i = i; tw_thread(tw_th, td_th, j); }
		tw_pic_fill(cr, R "photoeditor_image_frame_bg", r);
		if (P[i].th) {
			double iw = cairo_image_surface_get_width(P[i].th), ih = cairo_image_surface_get_height(P[i].th), k = fmin((r.w - 12) / iw, (r.h - 12) / ih);
			cairo_save(cr); cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, P[i].th, 0, 0); cairo_paint(cr); cairo_restore(cr);
		}
		int id = tw_id("p", i);
		if (tw_held(id, r)) { cairo_set_source_rgba(cr, 0.2, 0.7, 0.9, 0.35); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); }
		if (tw_tap(id, r)) open_pic(P[i].path);
	}
	tw_scroll_end(cr);
}

static bool tool(int id, cairo_t *cr, tw_rect r, const char *icon, const char *label) {
	bool h = tw_held(id, r);
	if (h) tw_pic_fill(cr, R "photoeditor_menu_press_bg", r);
	tw_pic_fit(cr, icon, tw_r(r.x, r.y + 4, r.w, r.h - 26));
	tw_text(cr, label, tw_r(r.x, r.y + r.h - 22, r.w, 20), 12, 0xffffff, TW_CENTER);
	return tw_tap(id, r);
}
static void editor(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0.1, 0.1, 0.11); cairo_paint(cr);
	double top = 56, bot = 76;
	/* the picture (preview while adjusting colour) */
	cairo_surface_t *show = adj_open && preview ? preview : img;
	double iw = cairo_image_surface_get_width(show), ih = cairo_image_surface_get_height(show);
	double k = fmin((w - 20) / iw, (h - top - bot - 20) / ih);
	cairo_save(cr); cairo_translate(cr, round((w - iw * k) / 2), round(top + (h - top - bot - ih * k) / 2)); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, show, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	/* top bar: back, title, undo, redo, save */
	tw_pic_fill(cr, R "photo_editor_top_bg", tw_r(0, 0, w, top));
	if (tw_icon_button(tw_id("eback", 0), cr, tw_r(0, 0, 56, 56), R "photoeditor_icon_back_arrow")) { screen = 1; if (!listed) tw_thread(scan, scanned, NULL); tw_set_title("Photo editor"); return; }
	const char *b = strrchr(path, '/');
	tw_text(cr, b ? b + 1 : path, tw_r(64, 0, w - 300, top), 18, 0xffffff, TW_MIDDLE);
	if (tw_icon_button(tw_id("undo", 0), cr, tw_r(w - 180, 0, 56, 56), nu ? R "ic_menu_undo" : R "ic_menu_undo_dim")) do_undo();
	if (tw_icon_button(tw_id("redo", 0), cr, tw_r(w - 120, 0, 56, 56), nr ? R "ic_menu_redo" : R "ic_menu_redo_dim")) do_redo();
	if (tw_icon_button(tw_id("save", 0), cr, tw_r(w - 60, 0, 56, 56), R "ic_menu_save")) save();
	/* bottom menu */
	tw_rect mb = tw_r(0, h - bot, w, bot);
	tw_9(cr, R "photoeditor_menu_bg", mb);
	static const char *mi[4][2] = { { R "photoeditor_menu_ic_rotation_normal", "Rotation" }, { R "photoeditor_menu_ic_crop_normal", "Crop" },
		{ R "photoeditor_menu_ic_color_normal", "Colour" }, { R "photoeditor_menu_ic_effect_normal", "Effect" } };
	double tw = fmin(130, w / 4.0), tx = (w - 4 * tw) / 2;
	for (int i = 0; i < 4; i++) {
		tw_rect r = tw_r(tx + i * tw, mb.y + 2, tw, bot - 4);
		if (menu == i) tw_pic_fill(cr, R "photoeditor_menu_select_bg", r);
		if (tool(tw_id("menu", i), cr, r, mi[i][0], mi[i][1])) menu = menu == i ? -1 : i;
	}
	/* sub menu above the bar */
	if (menu >= 0) {
		static const char *items[4][6][2] = {
			{ { R "photoeditor_ic_ccw", "Rotate left" }, { R "photoeditor_ic_cw", "Rotate right" }, { R "photoeditor_ic_flip_h", "Flip horizontal" }, { R "photoeditor_ic_flip_v", "Flip vertical" } },
			{ { R "photoeditor_menu_ic_crop_normal", "1:1" }, { R "photoeditor_menu_ic_crop_normal", "4:3" }, { R "photoeditor_menu_ic_crop_normal", "16:9" }, { R "photoeditor_menu_ic_crop_normal", "3:4" } },
			{ { R "photoeditor_ic_auto_adjust", "Auto adjust" }, { R "photoeditor_ic_brightness", "Adjust" }, { R "photoeditor_ic_grayscale", "Greyscale" } },
			{ { R "photoeditor_ic_filter", "Sepia" }, { R "photoeditor_ic_hue", "Negative" }, { R "photoeditor_ic_blur", "Blur" }, { R "photoeditor_ic_distort", "Sharpen" }, { R "photoeditor_ic_filter", "Looks..." } } };
		int n = menu == 2 ? 3 : menu == 3 ? 5 : 4;
		double iw2 = 110, pw = n * iw2 + 20, px = fmin(fmax(10, tx + menu * tw + tw / 2 - pw / 2), w - pw - 10), py = mb.y - 104;
		tw_9(cr, R "photoeditor_option_popup_bg", tw_r(px, py, pw, 100));
		for (int i = 0; i < n; i++) {
			if (!tool(tw_id("sub", menu * 10 + i), cr, tw_r(px + 10 + i * iw2, py + 8, iw2, 84), items[menu][i][0], items[menu][i][1])) continue;
			int m = menu;
			if (m == 0) { if (i < 2) rotate(i ? 1 : -1); else flip(i == 2); }
			else if (m == 1) { static const double r[4] = { 1, 4 / 3.0, 16 / 9.0, 3 / 4.0 }; crop(r[i]); }
			else if (m == 2) {
				if (i == 0) auto_adjust();
				else if (i == 1) { adj_open = true; sl[0] = sl[1] = sl[2] = 0.5; if (preview) cairo_surface_destroy(preview); preview = dup_s(img); }
				else { push_undo(); each(img, f_grey, NULL); tw_redraw(); }
			} else {
				if (i == 0) { push_undo(); each(img, f_sepia, NULL); }
				else if (i == 1) { push_undo(); each(img, f_neg, NULL); }
				else if (i == 4) { looks_open = true; }
				else filter(i == 2 ? 0 : 1);
				tw_redraw();
			}
			menu = -1; tw_redraw(); break;
		}
	}
	/* 0.14: Looks: Frutiger Aero, 2000s digicam, 1990s film, Cinema, VHS, B&W film, Sunset (tw_looks.c) */
	if (looks_open) {
		int n = TW_LOOKS - 1; double rw = 300, rh = 52, ph = n * rh + 70;
		tw_rect pr = tw_r(w / 2.0 - rw / 2, fmax(10, (h - ph) / 2), rw, ph);
		tw_layer_push(tw_r(0, 0, w, h));
		if (tw_tap(tw_id("looks-out", 0), tw_r(0, 0, w, h))) looks_open = false;
		tw_tap(tw_id("looks-box", 0), pr);
		tw_9(cr, R "photoeditor_popup_bg", pr);
		tw_text(cr, "Looks", tw_r(pr.x + 20, pr.y + 12, rw - 40, 30), 18, 0xffffff, TW_BOLD);
		for (int i = 1; i <= n; i++) {
			tw_rect r = tw_r(pr.x + 12, pr.y + 52 + (i - 1) * rh, rw - 24, rh - 6);
			if (tw_button(tw_id("look", i), cr, r, tw_look_names[i])) { push_undo(); tw_look_apply(img, i); looks_open = false; tw_redraw(); }
		}
		tw_layer_pop();
	}
	/* colour adjust pop-up: brightness, contrast, saturation */
	if (adj_open) {
		tw_rect pr = tw_r(w / 2.0 - 230, top + 20, 460, 260);
		tw_layer_push(tw_r(0, 0, w, h));
		tw_9(cr, R "photoeditor_popup_bg", pr);
		static const char *nm[3] = { "Brightness", "Contrast", "Saturation" };
		bool moved = false;
		for (int i = 0; i < 3; i++) {
			tw_text(cr, nm[i], tw_r(pr.x + 24, pr.y + 16 + i * 62, 200, 22), 15, 0xffffff, 0);
			moved |= tw_slider(tw_id("adj", i), cr, tw_r(pr.x + 16, pr.y + 36 + i * 62, pr.w - 32, 40), &sl[i]);
		}
		if (moved || !tw_pointer(NULL, NULL)) {
			static double done_[3] = { -1, -1, -1 };
			if (moved || done_[0] != sl[0] || done_[1] != sl[1] || done_[2] != sl[2]) {
				/* preview on the (small) display copy only when the finger stops, the real picture at Done */
				adj a = { 0.4 + sl[0] * 1.2, 0.4 + sl[1] * 1.2, sl[2] * 2 };
				if (!tw_pointer(NULL, NULL)) {
					cairo_surface_destroy(preview); preview = dup_s(img); each(preview, f_adj, &a);
					done_[0] = sl[0]; done_[1] = sl[1]; done_[2] = sl[2];
				}
				A = a;
			}
		}
		double by = pr.y + pr.h - 54;
		if (tw_button(tw_id("acancel", 0), cr, tw_r(pr.x + 16, by, pr.w / 2 - 24, 44), "Cancel")) adj_open = false;
		if (tw_button(tw_id("adone", 0), cr, tw_r(pr.x + pr.w / 2 + 8, by, pr.w / 2 - 24, 44), "Done")) {
			adj a = { 0.4 + sl[0] * 1.2, 0.4 + sl[1] * 1.2, sl[2] * 2 };
			push_undo(); each(img, f_adj, &a); adj_open = false; tw_redraw();
		}
		tw_layer_pop();
	}
}

static bool on_back(void) {
	if (looks_open) { looks_open = false; tw_redraw(); return true; }
	if (adj_open) { adj_open = false; tw_redraw(); return true; }
	if (menu >= 0) { menu = -1; tw_redraw(); return true; }
	if (screen > 0) { screen--; if (screen == 1 && !listed) tw_thread(scan, scanned, NULL); tw_redraw(); return true; }
	return false;
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	if (screen == 0) start(cr, w, h); else if (screen == 1) choose(cr, w, h); else editor(cr, w, h);
	if (screen == 2) { if (tw_shortcut('z', TW_MOD_CTRL)) do_undo(); if (tw_shortcut('y', TW_MOD_CTRL)) do_redo(); if (tw_shortcut('s', TW_MOD_CTRL)) save(); }
	tw_toast_draw(cr);
}

int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-photoeditor", "Photo editor")) return 1;
	tw_on_back(on_back);
	if (argc > 1 && !access(argv[1], R_OK)) open_pic(argv[1]);
	tw_run(frame);
	return 0;
}
