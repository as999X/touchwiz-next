/* Photo frame widget: choose the pictures it shows — a whole folder, or single pictures (copied into
 * ~/Pictures/Photo frame). Sets photo_dir in desktop.conf (the desktop reloads). Opens as a pop-up. */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>

typedef struct { char *name; bool dir, sel; cairo_surface_t *thumb; int ts; } ent;
static ent E[2000]; static int NE; static char cwd[PATH_MAX];

static bool is_pic(const char *n) { const char *e = strrchr(n, '.'); return e && (!strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".png")); }
static int cmp(const void *a, const void *b) { const ent *x = a, *y = b; if (x->dir != y->dir) return y->dir - x->dir; return strcasecmp(x->name, y->name); }
static void load(void) {
	for (int i = 0; i < NE; i++) { free(E[i].name); if (E[i].thumb) cairo_surface_destroy(E[i].thumb); }
	NE = 0; DIR *d = opendir(cwd); if (!d) return; struct dirent *e;
	while ((e = readdir(d)) && NE < 2000) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, e->d_name); struct stat st; if (stat(p, &st)) continue;
		bool dir = S_ISDIR(st.st_mode); if (!dir && !is_pic(e->d_name)) continue;
		E[NE] = (ent){ strdup(e->d_name), dir, false, NULL, 0 }; NE++;
	}
	closedir(d); if ((NE) > 0) qsort(E, NE, sizeof *E, cmp); tw_scroll_to(tw_id("grid", 0), 0); tw_redraw();
}
static bool thumb_busy;
typedef struct { int i; char p[PATH_MAX]; cairo_surface_t *s; } job;
static void tw_(void *u) { job *j = u; j->s = tw_load(j->p, 160, 160); }
static void td(void *u) { job *j = u; thumb_busy = false; if (j->i < NE && !E[j->i].thumb && E[j->i].ts == 1) { E[j->i].thumb = j->s; E[j->i].ts = 2; } else if (j->s) cairo_surface_destroy(j->s); free(j); tw_redraw(); }
static void want(int i) {
	if (E[i].dir || E[i].ts || thumb_busy) return;
	E[i].ts = 1; thumb_busy = true; job *j = calloc(1, sizeof *j); j->i = i; snprintf(j->p, sizeof j->p, "%s/%s", cwd, E[i].name); tw_thread(tw_, td, j);
}
static void set_dir(const char *d) { tw_cfg_set("photo_dir", d); tw_quit(); }
static bool copy(const char *a, const char *b) {
	FILE *i = fopen(a, "rb"), *o = i ? fopen(b, "wb") : NULL; if (!o) { if (i) fclose(i); return false; }
	char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof buf, i)) > 0) fwrite(buf, 1, n, o);
	fclose(i); fclose(o); return true;
}
static void use_selected(void) {
	char dst[PATH_MAX]; snprintf(dst, sizeof dst, "%s/Pictures/Photo frame", getenv("HOME"));
	char pics[PATH_MAX]; snprintf(pics, sizeof pics, "%s/Pictures", getenv("HOME")); mkdir(pics, 0755); mkdir(dst, 0755);
	for (int i = 0; i < NE; i++) if (E[i].sel) { char a[PATH_MAX * 2], b[PATH_MAX * 2]; snprintf(a, sizeof a, "%s/%s", cwd, E[i].name); snprintf(b, sizeof b, "%s/%s", dst, E[i].name); copy(a, b); }
	set_dir(dst);
}
static bool on_back(void) {
	if (strcmp(cwd, "/")) { char *s = strrchr(cwd, '/'); if (s && s != cwd) *s = 0; else strcpy(cwd, "/"); load(); return true; }
	return false;
}

static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	if (tw_actionbar(cr, "app-icons/goya-gallery", "Photo frame", true)) { if (!on_back()) tw_quit(); }
	int nsel = 0, npic = 0; for (int i = 0; i < NE; i++) { nsel += E[i].sel; npic += !E[i].dir; }
	tw_text(cr, cwd, tw_r(12, TW_AB_H + 4, w - 24, 26), 14, 0x666666, 0);
	double gy = TW_AB_H + 32, by = h - 64;
	int cols = (w - 16) / 120; if (cols < 2) cols = 2;
	double cw = (w - 16.0) / cols, chh = cw + 22;
	tw_rect area = tw_r(0, gy, w, by - gy);
	double off = tw_scroll_begin(cr, tw_id("grid", 0), area, ((NE + cols - 1) / cols) * chh + 8);
	for (int i = 0; i < NE; i++) {
		double x = 8 + (i % cols) * cw, y = gy + 4 + (i / cols) * chh - off;
		if (y + chh < gy || y > by) continue;
		tw_rect r = tw_r(x + 4, y + 2, cw - 8, cw - 8); int id = tw_id("e", i);
		if (tw_held(id, r)) tw_9(cr, "ics-framework/list_pressed_holo_light", r);
		if (E[i].dir) tw_pic_fit(cr, "ics-sectabletmyfiles/myfiles_icon_folder", tw_r(r.x + 10, r.y + 10, r.w - 20, r.h - 20));
		else {
			want(i);
			if (E[i].thumb) {
				double iw = cairo_image_surface_get_width(E[i].thumb), ih = cairo_image_surface_get_height(E[i].thumb), k = fmin(r.w / iw, r.h / ih);
				cairo_save(cr); cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
				cairo_set_source_surface(cr, E[i].thumb, 0, 0); cairo_paint(cr); cairo_restore(cr);
			} else tw_fill_rect(cr, r, 0xdddddd);
			bool on = E[i].sel; tw_check(id + 1, cr, tw_r(r.x + r.w - 44, r.y + 2, 42, 42), &on); E[i].sel = on;
		}
		tw_text(cr, E[i].name, tw_r(x + 4, y + cw - 4, cw - 8, 18), 12, 0x333333, TW_CENTER);
		if (tw_tap(id, r)) {
			if (E[i].dir) { char p[PATH_MAX * 2]; snprintf(p, sizeof p, "%s/%s", strcmp(cwd, "/") ? cwd : "", E[i].name); snprintf(cwd, sizeof cwd, "%s", p); load(); return; }
			E[i].sel = !E[i].sel;
		}
	}
	tw_scroll_end(cr);
	tw_fill_rect(cr, tw_r(0, by, w, 1), 0x30000000);
	char l[60]; snprintf(l, sizeof l, "Use selected (%d)", nsel);
	if (tw_button(tw_id("folder", 0), cr, tw_r(12, by + 8, (w - 36) / 2.0, 48), npic ? "Use this folder" : "Open a folder") && npic) set_dir(cwd);
	if (tw_button(tw_id("sel", 0), cr, tw_r(24 + (w - 36) / 2.0, by + 8, (w - 36) / 2.0, 48), l) && nsel) use_selected();
}

int main(int argc, char **argv) {
	snprintf(cwd, sizeof cwd, "%s/Pictures", getenv("HOME"));
	if (access(cwd, R_OK)) snprintf(cwd, sizeof cwd, "%s", getenv("HOME"));
	if (!tw_init(argc, argv, "goya-photopick", "Photo frame")) return 1;
	tw_set_dark(false); tw_on_back(on_back);
	load(); tw_run(frame);
	return 0;
}
