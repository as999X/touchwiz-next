/* goya-lockstyle — the lock screen style editor (opened by a long press on the lock screen, after unlocking, or from
 * Settings > Lock screen). Two looks:
 *   TouchWiz  the 4.0.4 keyguard (its wallpaper, the AndroidClock digits)
 *   Depth     a two-layer picture: the same lock screen clock stands between the back picture and the front one
 * and the clock: font (the system's fonts), size and colour. Everything is saved at once in
 * desktop.conf (lock_style, lock_depth, lock_clock_*); the lock screen draws itself from it. */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct { char name[120], dir[PATH_MAX]; cairo_surface_t *back, *front; int st; } pair;
static pair PR[40]; static int npr;
static char HOME_[PATH_MAX];
static void add_dir(const char *d) {
	DIR *D = opendir(d); if (!D) return; struct dirent *e;
	while ((e = readdir(D)) && npr < 40) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX + 300]; snprintf(p, sizeof p, "%s/%s/back.jpg", d, e->d_name);
		if (access(p, R_OK)) { snprintf(p, sizeof p, "%s/%s/back.png", d, e->d_name); if (access(p, R_OK)) continue; }
		snprintf(PR[npr].name, sizeof PR[npr].name, "%s", e->d_name); snprintf(PR[npr].dir, PATH_MAX, "%s/%s", d, e->d_name); npr++;
	}
	closedir(D);
}
static int pr_cmp(const void *a, const void *b) { return strcasecmp(((const pair *)a)->name, ((const pair *)b)->name); }
typedef struct { int i; char dir[PATH_MAX]; cairo_surface_t *b, *f; } ljob;
static void l_work(void *d) {
	ljob *j = d; char p[PATH_MAX + 20];
	snprintf(p, sizeof p, "%s/back.jpg", j->dir); if (access(p, R_OK)) snprintf(p, sizeof p, "%s/back.png", j->dir);
	j->b = tw_load(p, 640, 640); snprintf(p, sizeof p, "%s/front.png", j->dir); j->f = tw_load(p, 640, 640);
}
static void l_done(void *d) { ljob *j = d; PR[j->i].back = j->b; PR[j->i].front = j->f; PR[j->i].st = 2; free(j); tw_redraw(); }
static void want(int i) { if (PR[i].st) return; PR[i].st = 1; ljob *j = calloc(1, sizeof *j); j->i = i; snprintf(j->dir, PATH_MAX, "%s", PR[i].dir); tw_thread(l_work, l_done, j); }

/* the fonts of the system (fc-list), in a thread */
static char *FONTS[300]; static int nfonts = -1;
static void f_work(void *d) {
	char **o = d; *o = tw_sh_out("fc-list : family 2>/dev/null | cut -d, -f1 | sort -u | head -300");
}
static void f_done(void *d) {
	char **o = d; nfonts = 0;
	if (*o) for (char *l = strtok(*o, "\n"); l && nfonts < 300; l = strtok(NULL, "\n")) if (*l) FONTS[nfonts++] = strdup(l);
	free(*o); free(o); tw_redraw();
}

static cairo_surface_t *classic_bg;
static void paint_cover(cairo_t *cr, cairo_surface_t *s, tw_rect r) {
	double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s), k = fmax(r.w / iw, r.h / ih);
	cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
	cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
	tw_unflip_surface(cr, s); cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_restore(cr);
}
static int cur_pair(void) { const char *d = tw_cfg("lock_depth", ""); for (int i = 0; i < npr; i++) if (!strcmp(PR[i].dir, d)) return i; return -1; }
static void rgb(cairo_t *cr, uint32_t c, double a) { cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a); }

/* the clock as the lock screen draws it, scaled into the preview (sw = the screen width it stands for) */
static void preview_clock(cairo_t *cr, tw_rect r, bool depth) {
	double k = r.w / 1024.0;   /* the preview is a 1024 x 600 screen */
	const char *st = "", *cf = tw_cfg("lock_clock_font", "");
	double size = fmax(0.5, fmin(2.2, atof(tw_cfg("lock_clock_size", "1")))); uint32_t col = strtoul(tw_cfg("lock_clock_color", "ffffff"), NULL, 16);
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); bool h24 = tw_cfg("clock24", "1")[0] == '1';
	char hh[8], mm[8], one[16]; strftime(hh, sizeof hh, h24 ? "%H" : "%I", &tm); strftime(mm, sizeof mm, "%M", &tm); snprintf(one, sizeof one, "%s:%s", hh, mm);
	(void)depth; (void)st;
	PangoLayout *ly = pango_cairo_create_layout(cr); char f[300];
	{
		double D = 75 * size * k;   /* digit height, like the 4.0.4 keyguard (75 px at 1024 x 600) */
		snprintf(f, sizeof f, "%s %.1fpx", cf[0] ? cf : "AndroidClock-Large, Roboto Light", D / 0.72);
		PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
		pango_layout_set_text(ly, one[0] == '0' && !h24 ? one + 1 : one, -1);
		PangoRectangle ink; pango_layout_get_pixel_extents(ly, &ink, NULL);
		rgb(cr, col, 1); cairo_move_to(cr, r.x + 59 * k, r.y + 48 * k - ink.y); pango_cairo_show_layout(cr, ly);
		char db[64]; strftime(db, sizeof db, "%a, %e %b", &tm);
		tw_text(cr, db, tw_r(r.x + 66 * k, r.y + 48 * k + D * 1.15, r.w, 30 * k), 26 * k, 0xffffff, 0);
	}
	g_object_unref(ly);
}
static void preview(cairo_t *cr, tw_rect r) {
	bool depth = !strcmp(tw_cfg("lock_style", "touchwiz"), "depth"); int pi = cur_pair();
	tw_fill_rect(cr, r, 0x000000);
	if (depth && pi >= 0) {
		want(pi);
		if (PR[pi].back) paint_cover(cr, PR[pi].back, r);
		preview_clock(cr, r, true);
		if (PR[pi].front) paint_cover(cr, PR[pi].front, r);
	} else {
		if (classic_bg) paint_cover(cr, classic_bg, r);
		preview_clock(cr, r, false);
	}
	tw_text(cr, "Swipe screen to unlock", tw_r(r.x, r.y + r.h * 0.83, r.w, 20), 11, 0xffffff, TW_CENTER);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.5); cairo_set_line_width(cr, 1); cairo_rectangle(cr, r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1); cairo_stroke(cr);
}

/* ------------------------------------------------------------------ the list, in the look of TouchWiz's Settings (Android 4) */
static const uint32_t COLS[] = { 0xffffff, 0x000000, 0x33b5e5, 0xffd54f, 0xff8a80, 0x80cbc4, 0xb39ddb, 0xffab40, 0xa5d6a7, 0xf48fb1 };
static const char *EF_K[] = { "circle", "light", "bubbles", "slide", "ring", "padlock" },
	*EF_N[] = { "Circle (Galaxy Tab 2)", "Light effect", "Bubbles", "Slide to unlock", "Android 4 ring", "Padlock (TouchWiz)" };
static const char *LV_P[] = { "", "/usr/local/share/goya/live/bubbles", "/usr/local/share/goya/live/aurora", "/usr/local/share/goya/live/stardust",
	"/usr/local/share/goya/touchwiz/live/phasebeam", "/usr/local/share/goya/touchwiz/live/noisefield" },
	*LV_N[] = { "None (the picture)", "Bubbles", "Aurora", "Stardust", "Phase Beam (Android 4)", "Noise Field (Android 4)" };
static bool font_open, style_open, eff_open, live_open;
static int lv_map[8], nlv;
static double RX, RY, RW; static cairo_t *CR; static int RID;
static void section(const char *t) {
	tw_rect r = tw_r(RX, RY + 8, RW, 26);
	if (!tw_9(CR, "ics-framework/tw_list_section_divider_holo_light", r)) tw_fill_rect(CR, r, 0x5a6670);
	tw_text(CR, t, tw_r(r.x + 10, r.y, r.w - 20, r.h), 13, 0xffffff, TW_MIDDLE | TW_BOLD);
	RY += 38;
}
static bool row(const char *title, const char *sub, double right) {
	double h = sub && *sub ? 64 : 56;
	if (sub && *sub) { double sh = tw_text_h(sub, RW - 24 - right, 12.5, TW_WRAP); if (sh > 18) h = 46 + sh; }
	tw_rect r = tw_r(RX, RY, RW, h); bool t = tw_row(tw_id("row", ++RID), CR, r);
	tw_text(CR, title, tw_r(RX + 12, RY + (sub && *sub ? 10 : 0), RW - 24 - right, sub && *sub ? 24 : h), 16.5, 0x1e1e1e, sub && *sub ? 0 : TW_MIDDLE);
	if (sub && *sub) tw_text(CR, sub, tw_r(RX + 12, RY + 36, RW - 24 - right, h - 40), 12.5, 0x7c7c7c, TW_WRAP);
	tw_fill_rect(CR, tw_r(RX, RY + h - 1, RW, 1), 0xe1e1e1);
	RY += h; return t;
}
static void check(const char *title, const char *sub, const char *key, const char *def) {
	double y = RY; bool v = tw_cfg(key, def)[0] == '1';
	bool t = row(title, sub, 56); double h = RY - y;
	bool old = v; tw_check(tw_id("chk", RID), CR, tw_r(RX + RW - 56, y + (h - 48) / 2, 48, 48), &v);
	if (t) v = !v;
	if (v != old) tw_cfg_set(key, v ? "1" : "0");
}
/* ---- your own depth picture: choose the photo, then its cut-out subject (a transparent PNG) ---- */
typedef struct { char path[PATH_MAX]; cairo_surface_t *th; int st; } pick;
static pick PK[400]; static int npk = -1, pk_step;           /* 0 off, 1 the photo, 2 the cut-out */
static char pk_photo[PATH_MAX]; static bool rm_open;
static void q(char *o, size_t n, const char *s) {           /* 'shell quoted' */
	size_t k = 0; o[k++] = '\'';
	for (; *s && k + 6 < n; s++) { if (*s == '\'') { memcpy(o + k, "'\\''", 4); k += 4; } else o[k++] = *s; }
	o[k++] = '\''; o[k] = 0;
}
static void pk_clear(void) { for (int i = 0; i < npk; i++) if (PK[i].th) cairo_surface_destroy(PK[i].th); npk = -1; }
static void pks_work(void *d) {
	char **o = d, h[PATH_MAX + 8]; q(h, sizeof h, HOME_);
	*o = tw_sh_out("cd %s && find Pictures Downloads DCIM Documents -maxdepth 4 -type f \\( -iname '*.jpg' -o -iname '*.jpeg' -o -iname '*.png' \\) "
		"-not -path '*/Lock screen layers/*' -printf '%%T@ %%p\\n' 2>/dev/null | sort -rn | head -400 | cut -d' ' -f2-", h);
}
static void pks_done(void *d) {
	char **o = d; npk = 0;
	if (*o) for (char *l = strtok(*o, "\n"); l && npk < 400; l = strtok(NULL, "\n")) {
		if (pk_step == 2) { const char *e = strrchr(l, '.'); if (!e || strcasecmp(e, ".png")) continue; }
		snprintf(PK[npk].path, PATH_MAX, "%s/%s", HOME_, l); PK[npk].th = NULL; PK[npk].st = 0; npk++;
	}
	free(*o); free(o); tw_redraw();
}
static void pk_open(int step) { pk_clear(); pk_step = step; char **o = calloc(1, sizeof *o); tw_thread(pks_work, pks_done, o); }
typedef struct { int i; char path[PATH_MAX]; cairo_surface_t *s; } tjob;
static void t_work(void *d) { tjob *j = d; j->s = tw_load(j->path, 200, 200); }
static void t_done(void *d) { tjob *j = d; if (j->i < npk && !strcmp(PK[j->i].path, j->path)) { PK[j->i].th = j->s; PK[j->i].st = 2; } else if (j->s) cairo_surface_destroy(j->s); free(j); tw_redraw(); }
typedef struct { char photo[PATH_MAX], cut[PATH_MAX], dir[PATH_MAX], name[120]; int ok; } addjob;
static void add_work(void *d) {
	addjob *j = d; char a[PATH_MAX + 8], b[PATH_MAX + 8], c[PATH_MAX + 8];
	const char *e = strrchr(j->photo, '.'); bool png = e && !strcasecmp(e, ".png");
	q(a, sizeof a, j->dir); q(b, sizeof b, j->photo);
	char *o = tw_sh_out("mkdir -p %s && cp -f %s %s/back.%s && echo ok", a, b, a, png ? "png" : "jpg");
	j->ok = o && strstr(o, "ok"); free(o);
	if (j->ok && j->cut[0]) { q(c, sizeof c, j->cut); o = tw_sh_out("cp -f %s %s/front.png && echo ok", c, a); j->ok = o && strstr(o, "ok"); free(o); }
}
static void add_done(void *d) {
	addjob *j = d;
	if (j->ok) {
		int k = -1; for (int i = 0; i < npr; i++) if (!strcmp(PR[i].dir, j->dir)) k = i;
		if (k < 0 && npr < 40) { k = npr++; memset(&PR[k], 0, sizeof PR[k]); snprintf(PR[k].name, sizeof PR[k].name, "%s", j->name); snprintf(PR[k].dir, PATH_MAX, "%s", j->dir); }
		else if (k >= 0) { if (PR[k].back) cairo_surface_destroy(PR[k].back); if (PR[k].front) cairo_surface_destroy(PR[k].front); PR[k].back = PR[k].front = NULL; PR[k].st = 0; }
		tw_cfg_set("lock_style", "depth"); tw_cfg_set("lock_depth", j->dir);
		tw_toast(j->cut[0] ? "Your picture is on the lock screen" : "Your picture is on the lock screen (no cut-out: the clock stays in front)");
	} else tw_toast("Could not copy the picture");
	free(j); tw_redraw();
}
static void pk_finish(const char *cut) {
	addjob *j = calloc(1, sizeof *j); snprintf(j->photo, PATH_MAX, "%s", pk_photo); snprintf(j->cut, PATH_MAX, "%s", cut ? cut : "");
	const char *b = strrchr(pk_photo, '/'); b = b ? b + 1 : pk_photo;
	snprintf(j->name, sizeof j->name, "%.100s", b); char *dot = strrchr(j->name, '.'); if (dot) *dot = 0;
	snprintf(j->dir, PATH_MAX, "%s/Pictures/Lock screen layers/%s", HOME_, j->name);
	pk_step = 0; pk_clear(); tw_thread(add_work, add_done, j);
}
static bool own_pair(int i) { char d[PATH_MAX + 40]; snprintf(d, sizeof d, "%s/Pictures/Lock screen layers/", HOME_); return i >= 0 && !strncmp(PR[i].dir, d, strlen(d)); }
static void rm_work(void *d) { char *dir = d, a[PATH_MAX + 8]; q(a, sizeof a, dir); free(tw_sh_out("rm -rf %s", a)); }
static void rm_done(void *d) {
	char *dir = d;
	for (int i = 0; i < npr; i++) if (!strcmp(PR[i].dir, dir)) {
		if (PR[i].back) cairo_surface_destroy(PR[i].back);
		if (PR[i].front) cairo_surface_destroy(PR[i].front);
		memmove(&PR[i], &PR[i + 1], (size_t)(npr - i - 1) * sizeof *PR); npr--; break;
	}
	tw_cfg_set("lock_depth", npr ? PR[0].dir : ""); free(dir); tw_toast("Removed"); tw_redraw();
}
static void picker(cairo_t *cr, int w, int h) {
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0xf2f2f2);
	tw_fill_rect(cr, tw_r(0, 0, w, 56), 0x262626);
	tw_text(cr, pk_step == 1 ? "1/2  Choose the photo" : "2/2  Choose its cut-out subject (a transparent PNG)", tw_r(16, 0, w - 140, 56), 17, 0xffffff, TW_MIDDLE);
	if (tw_button(tw_id("pkx", 0), cr, tw_r(w - 116, 8, 104, 40), "Cancel")) { pk_step = 0; pk_clear(); return; }
	tw_rect body = tw_r(0, 56, w, h - 56);
	int cols = (int)fmax(3, floor((w - 16) / 150)); double tw_ = (w - 16 - (cols - 1) * 8) / cols, th = tw_;
	int extra = pk_step == 2 ? 1 : 0, n = (npk < 0 ? 0 : npk) + extra;
	static double ch; double off = tw_scroll_begin(cr, tw_id("pks", pk_step), body, ch);
	double y0 = body.y + 8 - off;
	if (npk < 0) tw_text(cr, "Looking in Pictures, Downloads, Camera and Documents...", tw_r(16, y0, w - 32, 40), 14, 0x6d6d6d, 0);
	else if (n == 0) tw_text(cr, "No pictures in Pictures, Downloads, Camera or Documents.", tw_r(16, y0, w - 32, 40), 14, 0x6d6d6d, 0);
	for (int k = 0; k < n; k++) {
		tw_rect r = tw_r(8 + (k % cols) * (tw_ + 8), y0 + (k / cols) * (th + 30), tw_, th);
		if (r.y + r.h < body.y || r.y > body.y + body.h) continue;
		if (extra && k == 0) {
			tw_fill_rect(cr, r, 0xdcdcdc);
			tw_text(cr, "No cut-out\n(the clock in front)", r, 13, 0x3a3a3a, TW_CENTER | TW_MIDDLE | TW_WRAP);
			if (tw_tap(tw_id("pkn", 0), r)) { pk_finish(NULL); return; }
			continue;
		}
		pick *p = &PK[k - extra];
		if (!p->st) { p->st = 1; tjob *j = calloc(1, sizeof *j); j->i = k - extra; snprintf(j->path, PATH_MAX, "%s", p->path); tw_thread(t_work, t_done, j); }
		if (pk_step == 2) {                                  /* a checkerboard shows what is transparent */
			for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) tw_fill_rect(cr, tw_r(r.x + xx * r.w / 8, r.y + yy * r.h / 8, r.w / 8 + 1, r.h / 8 + 1), (xx + yy) & 1 ? 0xcfcfcf : 0xf5f5f5);
		} else tw_fill_rect(cr, r, 0xdcdcdc);
		if (p->th) { double iw = cairo_image_surface_get_width(p->th), ih = cairo_image_surface_get_height(p->th), s = fmin(r.w / iw, r.h / ih);
			cairo_save(cr); cairo_translate(cr, r.x + (r.w - iw * s) / 2, r.y + (r.h - ih * s) / 2); cairo_scale(cr, s, s); tw_unflip_surface(cr, p->th); cairo_set_source_surface(cr, p->th, 0, 0); cairo_paint(cr); cairo_restore(cr); }
		const char *b = strrchr(p->path, '/'); tw_text(cr, b ? b + 1 : p->path, tw_r(r.x, r.y + r.h + 2, r.w, 22), 11, 0x3a3a3a, TW_CENTER);
		if (tw_tap(tw_id("pk", k), r)) {
			if (pk_step == 1) { snprintf(pk_photo, PATH_MAX, "%s", p->path); pk_open(2); }
			else pk_finish(p->path);
			return;
		}
	}
	ch = 16 + ((n + cols - 1) / cols) * (th + 30);
	tw_scroll_end(cr);
}

static int idx_of(const char **k, int n, const char *v) { for (int i = 0; i < n; i++) if (!strcmp(k[i], v)) return i; return 0; }
static double controls(cairo_t *cr, double x, double y, double w) {
	CR = cr; RX = x; RY = y; RW = w; RID = 0;
	bool depth = !strcmp(tw_cfg("lock_style", "touchwiz"), "depth");
	section("Lock screen");
	if (row("Lock screen style", depth ? "Depth (two layers: the clock between the photo and its subject)" : "TouchWiz", 0)) style_open = true;
	int e = idx_of(EF_K, 6, tw_cfg("lock_effect", "circle"));
	if (row("Unlock effect", EF_N[e], 0)) eff_open = true;
	const char *lv = tw_cfg("lock_live", ""); const char *lvn = "None (the picture)";
	for (int i = 1; i < 6; i++) if (!strcmp(lv, LV_P[i])) lvn = LV_N[i];
	if (lv[0] && !strcmp(lvn, "None (the picture)")) { const char *b = strrchr(lv, '/'); lvn = b ? b + 1 : lv; }
	if (row("Live wallpaper", lvn, 0)) { nlv = 0; for (int i = 0; i < 6; i++) if (!i || !access(LV_P[i], R_OK)) lv_map[nlv++] = i; live_open = true; }
	check("Widgets behind the picture", "With a depth picture: the clock and widgets stand between the photo and its subject (each widget can be set on the lock screen)", "lock_widgets_depth", "1");
	row("Edit on the lock screen", "Touch and hold the lock screen: move, size and turn the clock and widgets, add widgets", 0);
	if (depth) {
		section("Depth picture");
		int cols = (int)fmax(2, floor((w - 24) / 120)); double tw_ = (w - 24 - (cols - 1) * 8) / cols, th = tw_ * 1.1;
		int cp = cur_pair(); double gy = RY + 10;
		for (int i = 0; i < npr; i++) {
			tw_rect r = tw_r(x + 12 + (i % cols) * (tw_ + 8), gy + (i / cols) * (th + 26), tw_, th); want(i);
			if (PR[i].back) paint_cover(cr, PR[i].back, r); else tw_fill_rect(cr, r, 0xcccccc);
			if (PR[i].front) paint_cover(cr, PR[i].front, r);
			if (i == cp) { cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_set_line_width(cr, 4); cairo_rectangle(cr, r.x + 2, r.y + 2, r.w - 4, r.h - 4); cairo_stroke(cr); }
			tw_text(cr, PR[i].name, tw_r(r.x, r.y + r.h + 2, r.w, 20), 11.5, 0x3a3a3a, TW_CENTER);
			if (tw_tap(tw_id("pr", i), r)) tw_cfg_set("lock_depth", PR[i].dir);
		}
		RY = gy + ((npr + cols - 1) / cols) * (th + 26);
		if (row("Add your own picture", "Choose a photo, then its subject cut out (a transparent PNG of the same size, e.g. from a background remover)", 0)) pk_open(1);
		if (own_pair(cp) && row("Remove this picture", PR[cp].name, 0)) rm_open = true;
	}
	section("Clock");
	const char *cf = tw_cfg("lock_clock_font", "");
	if (row("Font", cf[0] ? cf : "TouchWiz (AndroidClock)", 0)) { font_open = true; if (nfonts < 0) { nfonts = 0; char **o = calloc(1, sizeof *o); tw_thread(f_work, f_done, o); } }
	char szs[40]; double szv = atof(tw_cfg("lock_clock_size", "1")); snprintf(szs, sizeof szs, "%.0f%%", szv * 100);
	tw_text(cr, "Size", tw_r(RX + 12, RY + 8, RW - 120, 24), 16.5, 0x1e1e1e, 0); tw_text(cr, szs, tw_r(RX + RW - 112, RY + 8, 100, 24), 13, 0x7c7c7c, TW_RIGHT);
	double sz = fmax(0, fmin(1, (szv - 0.5) / 1.7));
	if (tw_slider(tw_id("sz", 0), cr, tw_r(RX + 12, RY + 34, RW - 24, 36), &sz)) { char t[16]; snprintf(t, sizeof t, "%.2f", 0.5 + sz * 1.7); tw_cfg_set("lock_clock_size", t); }
	RY += 78; tw_fill_rect(cr, tw_r(RX, RY - 1, RW, 1), 0xe1e1e1);
	tw_text(cr, "Colour", tw_r(RX + 12, RY + 8, RW, 24), 16.5, 0x1e1e1e, 0);
	uint32_t cc = strtoul(tw_cfg("lock_clock_color", "ffffff"), NULL, 16); int n = sizeof COLS / sizeof COLS[0]; double d = fmin(40, (RW - 24 - (n - 1) * 6) / n), cy0 = RY + 40;
	for (int i = 0; i < n; i++) {
		double cx = RX + 12 + i * (d + 6) + d / 2, cy = cy0 + d / 2; tw_rect r = tw_r(cx - d / 2, cy - d / 2, d, d);
		cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, d / 2 - 2, 0, 2 * M_PI); rgb(cr, COLS[i], 1); cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, COLS[i] == cc ? 1 : 0); cairo_set_line_width(cr, 4); cairo_stroke_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, COLS[i] == cc ? 0 : 0.25); cairo_set_line_width(cr, 1); cairo_stroke(cr);
		if (tw_tap(tw_id("col", i), r)) { char t[12]; snprintf(t, sizeof t, "%06x", COLS[i]); tw_cfg_set("lock_clock_color", t); }
	}
	RY = cy0 + d + 14; tw_fill_rect(cr, tw_r(RX, RY - 1, RW, 1), 0xe1e1e1);
	section("Reset");
	if (row("Back to the TouchWiz lock screen", "Style, clock, effect, live wallpaper and widgets as on the Galaxy Tab 2", 0)) {
		tw_cfg_set("lock_style", "touchwiz"); tw_cfg_set("lock_clock_font", ""); tw_cfg_set("lock_clock_size", "1"); tw_cfg_set("lock_clock_color", "ffffff");
		tw_cfg_set("lock_effect", "circle"); tw_cfg_set("lock_live", ""); tw_cfg_set("lock_widgets_land", ""); tw_cfg_set("lock_widgets_port", "");
		tw_toast("TouchWiz lock screen again");
	}
	return RY + 20;
}
static double ctl_h = 900;
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false); tw_background(cr);
	if (tw_actionbar(cr, "app-icons/goya-settings", "Lock screen style", true)) exit(0);
	tw_rect body = tw_r(0, TW_AB_H, w, h - TW_AB_H);
	bool land = w > h;
	tw_rect pv, cr_;
	if (land) {   /* the preview on the left, on the grey of the Settings categories; the list on the right */
		double lw = fmin(w * 0.42, 420); tw_fill_rect(cr, tw_r(0, body.y, lw, body.h), 0xe9ebec);
		double pw = lw - 40; pv = tw_r(20, body.y + 20, pw, pw * 600 / 1024); cr_ = tw_r(lw, body.y, w - lw, body.h);
	} else { tw_fill_rect(cr, tw_r(0, body.y, w, w * 0.5 + 40), 0xe9ebec); double pw = w * 0.8; pv = tw_r((w - pw) / 2, body.y + 14, pw, pw * 600 / 1024); cr_ = tw_r(0, pv.y + pv.h + 30, w, h - pv.y - pv.h - 30); }
	cairo_set_source_rgba(cr, 0, 0, 0, 0.25); cairo_rectangle(cr, pv.x + 2, pv.y + 3, pv.w, pv.h); cairo_fill(cr);
	preview(cr, pv);
	tw_text(cr, "Preview", tw_r(pv.x, pv.y + pv.h + 6, pv.w, 18), 12, 0x6d6d6d, TW_CENTER);
	double off = tw_scroll_begin(cr, tw_id("ctl", 0), cr_, ctl_h);
	ctl_h = controls(cr, cr_.x, cr_.y - off, cr_.w) - (cr_.y - off);
	tw_scroll_end(cr);
	if (style_open) {
		const char *it[] = { "TouchWiz", "Depth (two layers)" };
		int c = tw_dialog_list(cr, &style_open, "Lock screen style", it, 2, !strcmp(tw_cfg("lock_style", "touchwiz"), "depth"));
		if (c == 0) tw_cfg_set("lock_style", "touchwiz");
		if (c == 1) { tw_cfg_set("lock_style", "depth"); if (cur_pair() < 0 && npr) { int k = 0; for (int i = 0; i < npr; i++) if (strstr(PR[i].name, "Mountains")) k = i; tw_cfg_set("lock_depth", PR[k].dir); } }
	}
	if (eff_open) { int c = tw_dialog_list(cr, &eff_open, "Unlock effect", EF_N, 6, idx_of(EF_K, 6, tw_cfg("lock_effect", "circle"))); if (c >= 0) tw_cfg_set("lock_effect", EF_K[c]); }
	if (live_open) {
		const char *it[8]; int cur = 0; const char *lv = tw_cfg("lock_live", "");
		for (int i = 0; i < nlv; i++) { it[i] = LV_N[lv_map[i]]; if (!strcmp(lv, LV_P[lv_map[i]])) cur = i; }
		int c = tw_dialog_list(cr, &live_open, "Live wallpaper (your videos: Settings > Lock screen)", it, nlv, cur);
		if (c >= 0) tw_cfg_set("lock_live", LV_P[lv_map[c]]);
	}
	if (font_open) {
		const char *items[301]; int n = 0; items[n++] = "TouchWiz (AndroidClock)";
		for (int i = 0; i < nfonts && n < 301; i++) items[n++] = FONTS[i];
		int c = tw_dialog_list(cr, &font_open, nfonts <= 0 ? "Fonts (reading...)" : "Font of the clock", items, n, -1);
		if (c == 0) tw_cfg_set("lock_clock_font", ""); else if (c > 0) tw_cfg_set("lock_clock_font", items[c]);
	}
	if (rm_open) {
		int cp = cur_pair(); const char *bt[] = { "Cancel", "Remove" };
		int c = own_pair(cp) ? tw_dialog(cr, &rm_open, "Remove this picture?", PR[cp].name, bt, 2) : (rm_open = false, -1);
		if (c == 1) tw_thread(rm_work, rm_done, strdup(PR[cp].dir));
	}
	if (pk_step) picker(cr, w, h);
	tw_toast_draw(cr);
	static double tick; if (tw_now() - tick > 30000) { tick = tw_now(); tw_redraw(); }
}
static bool on_back(void) { if (pk_step) { pk_step = pk_step == 2 ? (pk_open(1), 1) : 0; if (!pk_step) pk_clear(); return true; } if (font_open || style_open || eff_open || live_open) { font_open = style_open = eff_open = live_open = false; return true; } return false; }
int main(int argc, char **argv) {
	snprintf(HOME_, sizeof HOME_, "%s", getenv("HOME") ? getenv("HOME") : "/tmp");
	add_dir("/usr/local/share/tabwiz/lockdepth");
	char d[PATH_MAX + 40]; snprintf(d, sizeof d, "%s/Pictures/Lock screen layers", HOME_); add_dir(d);
	if ((npr) > 0) qsort(PR, npr, sizeof *PR, pr_cmp);
	if (!tw_init(argc, argv, "goya-lockstyle", "Lock screen style")) return 1;
	const char *c = tw_cfg("lock_wallpaper", "");
	classic_bg = c[0] ? tw_load(c, 1024, 600) : NULL;
	if (!classic_bg) { cairo_surface_t *s = tw_img("ics-framework/keyguard_default_wallpaper"); if (s) classic_bg = cairo_surface_reference(s); }
	tw_on_back(on_back);
	tw_run(frame);
	return 0;
}
