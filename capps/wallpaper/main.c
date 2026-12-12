/* goya-wallpaper: "Set wallpaper" of the P3110 home screen (long press, or the menu): Home screen / Lock screen /
 * Home and lock screens, then Gallery / Live wallpapers / Wallpapers / Depth wallpapers, then the chooser of the
 * firmware (SecWallpaperChooser): the picture large, a strip of small pictures under it, "Set wallpaper".
 * goya-wallpaper [home|lock|both] */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { ST_TARGET, ST_SOURCE, ST_PICK, ST_LIVE };
enum { K_PICS, K_GALLERY, K_DEPTH };
static int st = ST_TARGET, target = -1, kind;   /* target: 0 home, 1 lock, 2 both */
#define MAXP 400
static struct pic { char path[PATH_MAX], thumb[PATH_MAX], name[96]; cairo_surface_t *s, *big; int state; } P[MAXP];
static int np, cur;
static const char *HOME_;

static bool is_pic(const char *n) { const char *e = strrchr(n, '.'); return e && (!strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".png") || !strcasecmp(e, ".webp")); }
static void add(const char *path, const char *thumb, const char *name) {
	if (np >= MAXP) return;
	for (int i = 0; i < np; i++) if (!strcmp(P[i].path, path)) return;
	struct pic *p = &P[np++]; memset(p, 0, sizeof *p);
	snprintf(p->path, sizeof p->path, "%s", path); snprintf(p->thumb, sizeof p->thumb, "%s", thumb ? thumb : path); snprintf(p->name, sizeof p->name, "%s", name ? name : "");
}
static void scan(const char *d, int depth) {
	DIR *dp = opendir(d); if (!dp) return;
	struct dirent *e; char p[PATH_MAX];
	while ((e = readdir(dp))) {
		if (e->d_name[0] == '.') continue;
		snprintf(p, sizeof p, "%s/%s", d, e->d_name);
		struct stat sb; if (stat(p, &sb)) continue;
		if (S_ISDIR(sb.st_mode)) { if (depth > 0) scan(p, depth - 1); }
		else if (is_pic(e->d_name) && !strstr(e->d_name, "_small.")) add(p, NULL, NULL);
	}
	closedir(dp);
}
static void load_pictures(void) {
	np = 0; char d[PATH_MAX];
	if (kind == K_PICS) {
		/* the firmware's wallpapers with their small pictures, then TabWizDE's, then the user's */
		const char *tw = "/usr/local/share/goya/touchwiz/ics-secwallpaperchooser";
		DIR *dp = opendir(tw);
		if (dp) { struct dirent *e; char names[64][128]; int n = 0;
			while ((e = readdir(dp)) && n < 64) if (!strncmp(e->d_name, "tablet_", 7) && is_pic(e->d_name) && !strstr(e->d_name, "_small")) snprintf(names[n++], 128, "%s", e->d_name);
			closedir(dp);
			for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (strcmp(names[i], names[j]) > 0) { char t[128]; memcpy(t, names[i], 128); memcpy(names[i], names[j], 128); memcpy(names[j], t, 128); }
			for (int i = 0; i < n; i++) {
				char p[PATH_MAX], th[PATH_MAX], b[128]; snprintf(p, sizeof p, "%s/%s", tw, names[i]);
				snprintf(b, sizeof b, "%s", names[i]); char *dot = strrchr(b, '.'); if (dot) *dot = 0;
				snprintf(th, sizeof th, "%s/%s_small.jpg", tw, b); if (access(th, R_OK)) snprintf(th, sizeof th, "%s/%s_small.png", tw, b);
				add(p, access(th, R_OK) == 0 ? th : NULL, NULL);
			}
		}
		scan("/usr/local/share/tabwiz/wallpapers", 0);
		snprintf(d, sizeof d, "%s/Pictures/Wallpapers", HOME_); scan(d, 1);
	} else if (kind == K_GALLERY) {
		const char *sub[] = { "Pictures", "DCIM", "Downloads", "Download" };
		for (int i = 0; i < 4; i++) { snprintf(d, sizeof d, "%s/%s", HOME_, sub[i]); scan(d, 3); }
	} else {
		const char *dirs[2] = { "/usr/local/share/tabwiz/lockdepth", NULL }; char mine[PATH_MAX];
		snprintf(mine, sizeof mine, "%s/Pictures/Lock screen layers", HOME_); dirs[1] = mine;
		for (int k = 0; k < 2; k++) {
			DIR *dp = opendir(dirs[k]); if (!dp) continue; struct dirent *e;
			while ((e = readdir(dp))) {
				if (e->d_name[0] == '.') continue;
				char p[PATH_MAX], f[PATH_MAX + 20]; snprintf(p, sizeof p, "%s/%s", dirs[k], e->d_name);
				snprintf(f, sizeof f, "%s/front.png", p); if (access(f, R_OK)) continue;
				add(p, NULL, e->d_name);
			}
			closedir(dp);
		}
	}
	cur = 0;
	/* the one in use first in view */
	const char *now = kind == K_DEPTH ? tw_cfg(target == 1 ? "lock_depth" : "home_depth", "") : tw_cfg(target == 1 ? "lock_wallpaper" : "wallpaper", "");
	for (int i = 0; i < np; i++) if (!strcmp(P[i].path, now)) cur = i;
}
/* pictures are read in a thread: the small one for the strip, the big one for the preview */
typedef struct { int i; bool big; char path[PATH_MAX], front[PATH_MAX + 20]; int w, h; cairo_surface_t *s; } job;
static int busy;
static cairo_surface_t *depth_pic(const char *dir, int w, int h) {
	char b[PATH_MAX + 20], f[PATH_MAX + 20]; snprintf(b, sizeof b, "%s/back.jpg", dir); if (access(b, R_OK)) snprintf(b, sizeof b, "%s/back.png", dir);
	snprintf(f, sizeof f, "%s/front.png", dir);
	cairo_surface_t *bs = tw_load(b, w, h), *fs = tw_load(f, w, h);
	if (bs && fs) { cairo_t *c = cairo_create(bs); double k = (double)cairo_image_surface_get_width(bs) / cairo_image_surface_get_width(fs);
		cairo_scale(c, k, k); cairo_set_source_surface(c, fs, 0, 0); cairo_paint(c); cairo_destroy(c); }
	if (fs) cairo_surface_destroy(fs);
	return bs;
}
static void work(void *d) {
	job *j = d;
	j->s = kind == K_DEPTH ? depth_pic(j->path, j->w, j->h) : tw_load(j->path, j->w, j->h);
}
static void done(void *d) {
	job *j = d; busy--;
	if (j->i < np) { struct pic *p = &P[j->i]; if (j->big) { if (p->big) cairo_surface_destroy(p->big); p->big = j->s; } else { if (p->s) cairo_surface_destroy(p->s); p->s = j->s; p->state = 2; } }
	else if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want(int i, bool big) {
	if (i < 0 || i >= np || busy > 2) return;
	struct pic *p = &P[i];
	if (big ? p->big != NULL || p->state == 3 : p->state != 0) return;
	job *j = calloc(1, sizeof *j); j->i = i; j->big = big;
	snprintf(j->path, sizeof j->path, "%s", big || kind == K_DEPTH ? p->path : p->thumb);
	j->w = big ? 1024 : 200; j->h = big ? 1024 : 200;
	if (big) p->state = p->state == 2 ? 3 : p->state; else p->state = 1;
	busy++; tw_thread(work, done, j);
}
static void paint_cover(cairo_t *cr, cairo_surface_t *s, tw_rect r) {
	double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s), k = fmax(r.w / iw, r.h / ih);
	cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
	cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_restore(cr);
}

static void apply(void) {
	struct pic *p = &P[cur]; bool home = target != 1, lock = target != 0;
	if (kind == K_DEPTH) {
		if (home) tw_cfg_set("home_depth", p->path);
		if (lock) { tw_cfg_set("lock_style", "depth"); tw_cfg_set("lock_depth", p->path); tw_cfg_set("lock_live", ""); }
	} else {
		if (home) { tw_cfg_set("home_depth", ""); tw_cfg_set("wallpaper", p->path); }
		if (lock) { tw_cfg_set("lock_style", "touchwiz"); tw_cfg_set("lock_wallpaper", p->path); tw_cfg_set("lock_live", ""); }
	}
	exit(0);
}

/* ------------------------------------------------------------------ the two lists (TouchWiz dialogs) */
static int dialog(cairo_t *cr, int w, int h, const char *title, const char **rows, const char **icons, int n) {
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0x99000000);
	double dw = fmin(w - 40, 480), rh = icons ? 64 : 58, dh = 62 + n * rh, dx = (w - dw) / 2, dy = fmax(20, (h - dh) / 2);
	tw_layer_push(tw_r(0, 0, w, h));
	bool out = tw_tap(tw_id("dlg-out", 0), tw_r(0, 0, w, h));   /* first: the rows drawn after it win the press */
	tw_tap(tw_id("dlg-box", 0), tw_r(dx, dy, dw, dh));            /* the dialog itself is not "outside" */
	if (!tw_9(cr, "ics-framework/dialog_full_holo_light", tw_r(dx - 12, dy - 12, dw + 24, dh + 24))) tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0xf7f7f7);
	tw_text(cr, title, tw_r(dx + 18, dy, dw - 36, 58), 20, 0x33b5e5, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(dx, dy + 58, dw, 2), 0x33b5e5);
	int hit = -1;
	for (int i = 0; i < n; i++) {
		tw_rect r = tw_r(dx, dy + 62 + i * rh, dw, rh);
		if (tw_row(tw_id(title, i), cr, r)) hit = i;
		double tx = dx + 18;
		if (icons && icons[i]) { tw_pic_fit(cr, icons[i], tw_r(dx + 14, r.y + 8, rh - 16, rh - 16)); tx = dx + rh + 14; }
		tw_text(cr, rows[i], tw_r(tx, r.y, dw - (tx - dx) - 12, rh), 18, 0x222222, TW_MIDDLE);
		if (i < n - 1) tw_fill_rect(cr, tw_r(dx + 10, r.y + rh - 1, dw - 20, 1), 0x22000000);
	}
	if (hit < 0 && out) hit = -2;
	tw_layer_pop();
	return hit;
}

/* ------------------------------------------------------------------ live wallpapers (the lock screen) */
static const char *LIVE_P[] = { "/usr/local/share/goya/live/bubbles", "/usr/local/share/goya/live/aurora", "/usr/local/share/goya/live/stardust",
	"/usr/local/share/goya/touchwiz/live/phasebeam", "/usr/local/share/goya/touchwiz/live/noisefield" },
	*LIVE_N[] = { "Bubbles", "Aurora", "Stardust", "Phase Beam", "Noise Field" };

static bool on_back(void) {
	if (st == ST_PICK || st == ST_LIVE) { st = ST_SOURCE; tw_redraw(); return true; }
	if (st == ST_SOURCE && target >= 0 && !getenv("TW_WP_FIXED")) { st = ST_TARGET; tw_redraw(); return true; }
	exit(0);
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	static cairo_surface_t *home; static bool home_tried;   /* behind the first lists: the wallpaper, as on the tablet */
	if (!home_tried) { home_tried = true; home = tw_load(tw_cfg("wallpaper", ""), 1024, 1024);
		if (!home) home = tw_load("/usr/local/share/goya/touchwiz/wallpaper.png", 1024, 1024); }
	if (st != ST_PICK) { if (home) paint_cover(cr, home, tw_r(0, 0, w, h)); else tw_fill_rect(cr, tw_r(0, 0, w, h), 0x202020); }
	if (st == ST_TARGET) {
		const char *rows[] = { "Home screen", "Lock screen", "Home and lock screens" };
		int c = dialog(cr, w, h, "Set wallpaper", rows, NULL, 3);
		if (c == -2) exit(0);
		if (c >= 0) { target = c; st = ST_SOURCE; tw_redraw(); }
		return;
	}
	if (st == ST_SOURCE) {
		const char *rows[4] = { "Gallery", "Wallpapers", "Depth wallpapers (layered)", "Live wallpapers" };
		const char *ic[4] = { "ics-sec_gallery/ic_launcher_gallery", "ics-secwallpaperchooser/ic_launcher_wallpaper", "ics-secwallpaperchooser/ic_launcher_wallpaper", "ics-seclivewallpaperspicker/ic_launcher_live_wallpaper" };
		if (!tw_img(ic[0])) ic[0] = "app-icons/goya-gallery";
		int n = target == 0 ? 3 : 4;   /* live wallpapers move on the lock screen only */
		int c = dialog(cr, w, h, "Select wallpaper from", rows, ic, n);
		if (c == -2) { on_back(); return; }
		if (c == 3) { st = ST_LIVE; tw_redraw(); return; }
		if (c >= 0) { kind = c == 0 ? K_GALLERY : c == 1 ? K_PICS : K_DEPTH; load_pictures(); st = ST_PICK; tw_redraw(); }
		return;
	}
	if (st == ST_LIVE) {
		const char *rows[6]; int map[6], n = 0;
		for (int i = 0; i < 5; i++) if (!access(LIVE_P[i], R_OK)) { map[n] = i; rows[n++] = LIVE_N[i]; }
		rows[n] = "None (a still picture)"; map[n++] = -1;
		int c = dialog(cr, w, h, "Live wallpapers (lock screen)", rows, NULL, n);
		if (c == -2) { on_back(); return; }
		if (c >= 0) { tw_cfg_set("lock_live", map[c] >= 0 ? LIVE_P[map[c]] : ""); exit(0); }
		return;
	}
	/* the chooser: the picture large (as it will look), the strip under it, Set wallpaper */
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0x000000);
	double sh = fmin(150, h * 0.24), ph = h - sh - TW_AB_H;
	if (!np) {
		tw_text(cr, kind == K_GALLERY ? "No pictures in Pictures, DCIM or Downloads" : "No pictures found", tw_r(0, TW_AB_H, w, ph), 18, 0xcccccc, TW_CENTER | TW_MIDDLE);
	} else {
		want(cur, true);
		struct pic *p = &P[cur];
		if (p->big) paint_cover(cr, p->big, tw_r(0, TW_AB_H, w, ph));
		else if (p->s) paint_cover(cr, p->s, tw_r(0, TW_AB_H, w, ph));
		/* the strip */
		double tw_ = sh * 1.45, gap = 6, total = np * (tw_ + gap) + gap;
		tw_rect sr = tw_r(0, h - sh, w, sh);
		tw_fill_rect(cr, sr, 0xe0101010);
		double off = tw_hscroll_begin(cr, tw_id("strip", 0), sr, total);
		for (int i = 0; i < np; i++) {
			tw_rect r = tw_r(gap + i * (tw_ + gap) - off, sr.y + 8, tw_, sh - 16);
			if (r.x + r.w < 0 || r.x > w) continue;
			want(i, false);
			if (P[i].s) paint_cover(cr, P[i].s, r); else tw_fill_rect(cr, r, 0x333333);
			if (i == cur && !tw_9(cr, "ics-secwallpaperchooser/grid_selected", tw_r(r.x - 4, r.y - 4, r.w + 8, r.h + 8))) {
				cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_set_line_width(cr, 4); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_stroke(cr); }
			if (P[i].name[0]) { tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 24, r.w, 24), 0x99000000); tw_text(cr, P[i].name, tw_r(r.x + 6, r.y + r.h - 24, r.w - 12, 24), 12, 0xffffff, TW_MIDDLE); }
			if (tw_tap(tw_id("th", i), r)) { cur = i; tw_redraw(); }
		}
		tw_scroll_end(cr);
	}
	/* the action bar: back, title, the depth choice for the home screen, Set wallpaper */
	tw_set_dark(true);
	const char *title = target == 0 ? "Home screen wallpaper" : target == 1 ? "Lock screen wallpaper" : "Home and lock screens";
	if (tw_actionbar(cr, "ics-secwallpaperchooser/ic_launcher_wallpaper", title, true)) { on_back(); return; }
	double bw = 190;
	if (np && tw_button(tw_id("set", 0), cr, tw_r(w - bw - 8, 6, bw, TW_AB_H - 12), "Set wallpaper")) apply();
	if (kind == K_DEPTH && target != 1) {
		static const char *M[] = { "widgets", "all", "none" }, *MN[] = { "Widgets behind it", "Widgets and icons behind it", "Nothing behind it" };
		int m = 0; for (int i = 0; i < 3; i++) if (!strcmp(tw_cfg("home_depth_items", "widgets"), M[i])) m = i;
		double mw = 250;
		if (tw_button(tw_id("depth-mode", 0), cr, tw_r(w - bw - mw - 16, 6, mw, TW_AB_H - 12), MN[m])) tw_cfg_set("home_depth_items", M[(m + 1) % 3]);
	}
}
int main(int argc, char **argv) {
	HOME_ = getenv("HOME") ? getenv("HOME") : "/tmp";
	if (argc > 1) { if (!strcmp(argv[1], "home")) target = 0; else if (!strcmp(argv[1], "lock")) target = 1; else if (!strcmp(argv[1], "both")) target = 2; }
	if (target >= 0) { st = ST_SOURCE; setenv("TW_WP_FIXED", "1", 1); }
	if (!tw_init(argc, argv, "goya-wallpaper", "Set wallpaper")) return 1;
	tw_on_back(on_back);
	tw_run(frame);
	return 0;
}
