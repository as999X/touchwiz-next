/* TabWizDE Gallery — the tablet Gallery (SecGallery2 pictures): albums, the album's pictures, the picture viewer
 * (swipe between pictures, double tap zooms, the filmstrip under it), slideshow, rotate, edit, delete, details,
 * set as wallpaper. Albums = folders with pictures or videos in Pictures, DCIM, Downloads, Videos, Movies.
 *   goya-gallery [FILE]   (a file: opens it in the viewer with the other pictures of its folder) */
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
#include <ctype.h>

#define GA "ics-secgallery2/"
typedef struct { char *path, *name; time_t mt; off_t size; bool video; cairo_surface_t *th; int ts; } item;
typedef struct { char *dir, *name; item *it; int n, cap; time_t newest; bool camera; } album;
static album *A; static int NA, CA; static bool scanned_ok;
static int cur_album = -1, cur_item = -1; static bool single_mode;   /* the screens: albums (-1, -1), album, viewer */

static bool ext_in(const char *n, const char *list) {
	const char *e = strrchr(n, '.'); if (!e) return false;
	char x[12]; snprintf(x, sizeof x, " %s ", e + 1); for (char *p = x; *p; p++) *p = tolower(*p);
	return strstr(list, x) != NULL;
}
#define PIC_EXT " jpg jpeg png gif bmp webp "
#define VID_EXT " mp4 mkv webm avi 3gp mov m4v "
static int by_time(const void *a, const void *b) { const item *x = a, *y = b; return (y->mt > x->mt) - (y->mt < x->mt); }
static int by_album(const void *a, const void *b) { const album *x = a, *y = b; if (x->camera != y->camera) return y->camera - x->camera; return (y->newest > x->newest) - (y->newest < x->newest); }

static void scan_dir(const char *d, int depth) {
	if (depth > 5) return;
	DIR *dd = opendir(d); if (!dd) return;
	album al = { 0 }; struct dirent *e;
	while ((e = readdir(dd))) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", d, e->d_name); struct stat st; if (stat(p, &st)) continue;
		if (S_ISDIR(st.st_mode)) { scan_dir(p, depth + 1); continue; }
		bool pic = ext_in(e->d_name, PIC_EXT), vid = ext_in(e->d_name, VID_EXT);
		if (!pic && !vid) continue;
		if (al.n == al.cap) al.it = realloc(al.it, (al.cap = al.cap ? al.cap * 2 : 32) * sizeof *al.it);
		item *it = &al.it[al.n++]; memset(it, 0, sizeof *it);
		it->path = strdup(p); it->name = strdup(e->d_name); it->mt = st.st_mtime; it->size = st.st_size; it->video = vid;
		if (st.st_mtime > al.newest) al.newest = st.st_mtime;
	}
	closedir(dd);
	if (!al.n) return;
	if ((al.n) > 0) qsort(al.it, al.n, sizeof *al.it, by_time);
	al.dir = strdup(d); const char *b = strrchr(d, '/'); al.name = strdup(b ? b + 1 : d);
	al.camera = strstr(d, "/DCIM") != NULL || !strcasecmp(al.name, "Camera");
	if (NA == CA) A = realloc(A, (CA = CA ? CA * 2 : 16) * sizeof *A);
	A[NA++] = al;
}
static void scan(void *ud) {
	(void)ud; const char *h = getenv("HOME");
	const char *dirs[] = { "Pictures", "DCIM", "Downloads", "Videos", "Movies" };
	for (int i = 0; i < 5; i++) { char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", h, dirs[i]); scan_dir(p, 0); }
	if ((NA) > 0) qsort(A, NA, sizeof *A, by_album);
}
static void scanned(void *ud) { (void)ud; scanned_ok = true; tw_redraw(); }

/* ------------------------------------------------------------------ EXIF orientation (camera photos) */
static int exif_orientation(const char *path) {
	FILE *f = fopen(path, "rb"); if (!f) return 1;
	unsigned char b[65536]; size_t n = fread(b, 1, sizeof b, f); fclose(f);
	if (n < 4 || b[0] != 0xff || b[1] != 0xd8) return 1;
	size_t i = 2;
	while (i + 4 < n && b[i] == 0xff) {
		int mk = b[i + 1]; size_t len = b[i + 2] << 8 | b[i + 3];
		if (mk == 0xe1 && i + 10 < n && !memcmp(b + i + 4, "Exif\0\0", 6)) {
			unsigned char *t = b + i + 10; size_t tn = n - (i + 10); if (tn < 8) return 1;
			bool le = t[0] == 'I';
			#define U16(p) (le ? (p)[0] | (p)[1] << 8 : (p)[0] << 8 | (p)[1])
			#define U32(p) (le ? (p)[0] | (p)[1] << 8 | (p)[2] << 16 | (unsigned)(p)[3] << 24 : (unsigned)(p)[0] << 24 | (p)[1] << 16 | (p)[2] << 8 | (p)[3])
			size_t ifd = U32(t + 4); if (ifd + 2 > tn) return 1;
			int cnt = U16(t + ifd);
			for (int k = 0; k < cnt; k++) {
				size_t e = ifd + 2 + k * 12; if (e + 12 > tn) break;
				if (U16(t + e) == 0x0112) { int o = U16(t + e + 8); return o >= 1 && o <= 8 ? o : 1; }
			}
			return 1;
		}
		if (mk == 0xda) break;
		i += 2 + len;
	}
	return 1;
}
/* a picture the right way up (orientations 3, 6, 8: the camera's rotations) */
static cairo_surface_t *load_upright(const char *path, int maxw, int maxh) {
	int o = ext_in(path, " jpg jpeg ") ? exif_orientation(path) : 1;
	bool swap = o == 6 || o == 8;
	cairo_surface_t *s = tw_load(path, swap ? maxh : maxw, swap ? maxw : maxh);
	if (!s || o == 1) return s;
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, swap ? h : w, swap ? w : h);
	cairo_t *cr = cairo_create(d);
	if (o == 3) { cairo_translate(cr, w, h); cairo_rotate(cr, M_PI); }
	else if (o == 6) { cairo_translate(cr, h, 0); cairo_rotate(cr, M_PI / 2); }
	else if (o == 8) { cairo_translate(cr, 0, w); cairo_rotate(cr, -M_PI / 2); }
	cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
	return d;
}

/* ------------------------------------------------------------------ thumbnails (one worker, newest request first) */
typedef struct { int a, i; char path[PATH_MAX]; bool video; cairo_surface_t *s; } tjob;
static bool tbusy;
static void thumb_work(void *ud) {
	tjob *j = ud;
	if (j->video) {
		unsigned h = 2166136261u; for (const char *p = j->path; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
		char out[PATH_MAX]; snprintf(out, sizeof out, "%s/vthumbs/%08x.jpg", tw_cache_dir(), h);
		if (access(out, R_OK)) {
			char d[PATH_MAX]; snprintf(d, sizeof d, "%s/vthumbs", tw_cache_dir()); mkdir(tw_cache_dir(), 0755); mkdir(d, 0755);
			char *a = tw_shq(j->path), *b = tw_shq(out); char *o = tw_sh_out("ffmpegthumbnailer -s 256 -q 6 -i %s -o %s 2>/dev/null", a, b); free(o); free(a); free(b);
		}
		j->s = tw_load(out, 256, 256);
	} else j->s = load_upright(j->path, 256, 256);
}
static void thumb_done(void *ud) {
	tjob *j = ud; tbusy = false;
	if (j->a < NA && j->i < A[j->a].n && !strcmp(A[j->a].it[j->i].path, j->path)) { A[j->a].it[j->i].th = j->s; A[j->a].it[j->i].ts = 2; }
	else if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want(int a, int i) {
	item *it = &A[a].it[i];
	if (it->ts || tbusy) return;
	it->ts = 1; tbusy = true;
	tjob *j = calloc(1, sizeof *j); j->a = a; j->i = i; j->video = it->video; snprintf(j->path, sizeof j->path, "%s", it->path);
	tw_thread(thumb_work, thumb_done, j);
}
/* keep memory low: thumbnails of albums not shown are dropped */
static void drop_thumbs(int keep) {
	for (int a = 0; a < NA; a++) if (a != keep) for (int i = 1; i < A[a].n; i++) if (A[a].it[i].th) { cairo_surface_destroy(A[a].it[i].th); A[a].it[i].th = NULL; A[a].it[i].ts = 0; }
}

static void paint_cover(cairo_t *cr, cairo_surface_t *s, tw_rect r) {
	double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s), k = fmax(r.w / iw, r.h / ih);
	cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
	cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
}

/* ------------------------------------------------------------------ viewer */
static cairo_surface_t *big; static int big_a = -1, big_i = -1; static bool big_busy;
static double pan_x, zoom = 1, zx, zy; static bool chrome = true; static double last_tap;
static bool slideshow; static double slide_t;
static bool menu_open, del_open, info_open;
typedef struct { int a, i; char path[PATH_MAX]; cairo_surface_t *s; } bjob;
static void big_work(void *ud) { bjob *j = ud; j->s = load_upright(j->path, 1600, 1600); }
static void big_done(void *ud) {
	bjob *j = ud; big_busy = false;
	if (j->a == cur_album && j->i == cur_item) { if (big) cairo_surface_destroy(big); big = j->s; big_a = j->a; big_i = j->i; }
	else if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want_big(void) {
	if (cur_album < 0 || cur_item < 0 || big_busy || (big_a == cur_album && big_i == cur_item)) return;
	item *it = &A[cur_album].it[cur_item]; if (it->video) return;
	big_busy = true; bjob *j = calloc(1, sizeof *j); j->a = cur_album; j->i = cur_item; snprintf(j->path, sizeof j->path, "%s", it->path);
	tw_thread(big_work, big_done, j);
}
static void open_item(int i) {
	item *it = &A[cur_album].it[i];
	if (it->video) { char *q = tw_shq(it->path); char *c = tw_strdup_printf("goya-video %s", q); tw_spawn(c); free(c); free(q); return; }
	cur_item = i; zoom = 1; pan_x = 0; chrome = true; tw_set_title(it->name); want_big(); tw_redraw();
}
static void go(int d) {
	int n = cur_item + d; if (n < 0 || n >= A[cur_album].n) { pan_x = 0; return; }
	cur_item = n; zoom = 1; pan_x = 0; tw_set_title(A[cur_album].it[n].name); want_big();
}
static void delete_current(void) {
	album *al = &A[cur_album]; item *it = &al->it[cur_item];
	if (unlink(it->path)) { tw_toast("Could not delete"); return; }
	free(it->path); free(it->name); if (it->th) cairo_surface_destroy(it->th);
	memmove(it, it + 1, (al->n - cur_item - 1) * sizeof *it); al->n--;
	big_a = -1; if (big) { cairo_surface_destroy(big); big = NULL; }
	if (!al->n) { cur_item = -1; cur_album = -1; return; }
	if (cur_item >= al->n) cur_item = al->n - 1;
	want_big(); tw_toast("Deleted");
}
static void rotate_current(int dir) {
	item *it = &A[cur_album].it[cur_item];
	cairo_surface_t *s = load_upright(it->path, 8192, 8192); if (!s) return;
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_surface_t *d = cairo_image_surface_create(CAIRO_FORMAT_RGB24, h, w); cairo_t *cr = cairo_create(d);
	if (dir > 0) { cairo_translate(cr, h, 0); cairo_rotate(cr, M_PI / 2); } else { cairo_translate(cr, 0, w); cairo_rotate(cr, -M_PI / 2); }
	cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
	/* JPEG stays JPEG (written again, without the EXIF turn); PNG and others are saved as a JPEG next to them */
	char out[PATH_MAX + 8]; snprintf(out, sizeof out, "%s", it->path);
	if (!ext_in(it->path, " jpg jpeg ")) { char *dot = strrchr(out, '.'); if (dot) strcpy(dot, ".jpg"); }
	if (tw_save_jpeg(d, out, 93)) { if (strcmp(out, it->path)) { free(it->path); it->path = strdup(out); } if (it->th) cairo_surface_destroy(it->th); it->th = NULL; it->ts = 0; big_a = -1; want_big(); }
	else tw_toast("Could not save");
	cairo_surface_destroy(d);
}

static void viewer(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	album *al = &A[cur_album]; item *it = &al->it[cur_item];
	tw_rect area = tw_r(0, 0, w, h);
	/* the picture (and its neighbours while swiping) */
	for (int d = -1; d <= 1; d++) {
		int k = cur_item + d; if (k < 0 || k >= al->n) continue;
		if (d && pan_x == 0) continue;
		cairo_surface_t *s = d == 0 && big && big_a == cur_album && big_i == cur_item ? big : al->it[k].th;
		if (!s) { if (d == 0) tw_spinner(cr, w / 2.0, h / 2.0, 48); want(cur_album, k); continue; }
		double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s);
		double fit = fmin((double)w / iw, (double)h / ih);
		if (s != big && big && d == 0) fit = fmin((double)w / iw, (double)h / ih);
		double kz = fit * (d == 0 ? zoom : 1);
		double cx = w / 2.0 + d * (w + 20) + pan_x - (d == 0 ? zx * (zoom - 1) : 0), cy = h / 2.0 - (d == 0 ? zy * (zoom - 1) : 0);
		cairo_save(cr); cairo_translate(cr, cx - iw * kz / 2, cy - ih * kz / 2); cairo_scale(cr, kz, kz);
		cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
		if (al->it[k].video) tw_pic_fit(cr, GA "ic_gallery_play", tw_r(cx - 48, cy - 48, 96, 96));
	}
	if (cur_item >= 0 && !(big && big_a == cur_album && big_i == cur_item)) want_big();
	/* touch: drag swipes (or pans when zoomed), tap shows / hides the bars, double tap zooms */
	double dx, dy; int id = tw_id("view", 0);
	if (tw_drag(id, area, &dx, &dy)) {
		if (zoom > 1) { zx -= dx / (zoom - 1); zy -= dy / (zoom - 1); }
		else pan_x += dx;
		tw_redraw();
	} else if (pan_x != 0) {
		if (pan_x < -w / 5.0) go(1); else if (pan_x > w / 5.0) go(-1); else pan_x = 0;
		pan_x = 0; tw_redraw();
	}
	bool tapped = tw_tap(id, area);
	/* top bar and filmstrip */
	if (chrome) {
		tw_rect top = tw_r(0, 0, w, TW_AB_H);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_rectangle(cr, 0, 0, w, TW_AB_H); cairo_fill(cr);
		if (tw_icon_button(tw_id("vback", 0), cr, tw_r(0, 0, 56, TW_AB_H), "ics-framework/ic_ab_back_holo_dark")) { cur_item = -1; tw_set_title("Gallery"); return; }
		tw_pic_fit(cr, GA "ic_launcher_gallery", tw_r(48, 8, 40, 40));
		tw_text(cr, it->name, tw_r(96, 0, w - 400, TW_AB_H), 18, 0xffffff, TW_MIDDLE);
		if (tw_icon_button(tw_id("vslide", 0), cr, tw_r(w - 240, 0, 56, TW_AB_H), slideshow ? GA "ic_menu_stopshow_light_n" : GA "ic_menu_slideshow_light_n")) { slideshow = !slideshow; slide_t = tw_now(); chrome = !slideshow; }
		if (tw_icon_button(tw_id("vedit", 0), cr, tw_r(w - 180, 0, 56, TW_AB_H), "ics-framework/ic_menu_edit")) { char *q = tw_shq(it->path); char *c = tw_strdup_printf("goya-photoeditor %s", q); tw_spawn(c); free(c); free(q); }
		if (tw_icon_button(tw_id("vdel", 0), cr, tw_r(w - 120, 0, 56, TW_AB_H), "ics-framework/ic_menu_delete")) del_open = true;
		if (tw_ab_overflow(tw_id("vmenu", 0), cr)) menu_open = true;
		(void)top;
		/* filmstrip */
		double fh = 72, fy = h - fh;
		tw_9(cr, GA "navstrip_translucent", tw_r(0, fy, w, fh));
		int shown = (int)(w / 66); int first = cur_item - shown / 2; if (first < 0) first = 0; if (first + shown > al->n) first = fmax(0, al->n - shown);
		for (int k = first; k < al->n && k < first + shown; k++) {
			tw_rect r = tw_r(4 + (k - first) * 66, fy + 6, 60, 60);
			want(cur_album, k);
			if (al->it[k].th) paint_cover(cr, al->it[k].th, r); else tw_fill_rect(cr, r, 0x303030);
			if (k == cur_item) tw_9(cr, GA "thumb_selected", tw_r(r.x - 3, r.y - 3, r.w + 6, r.h + 6));
			if (tw_tap(tw_id("film", k), r)) { cur_item = k; zoom = 1; tw_set_title(al->it[k].name); want_big(); }
		}
		char c[40]; snprintf(c, sizeof c, "%d/%d", cur_item + 1, al->n);
		tw_text(cr, c, tw_r(w - 110, TW_AB_H + 8, 100, 24), 15, 0xffffff, TW_RIGHT);
	}
	if (tapped) {
		double now = tw_now(), px, py; tw_pointer(&px, &py);
		if (now - last_tap < 330) {   /* double tap: zoom 2.5x on that spot / back */
			if (zoom > 1) { zoom = 1; zx = zy = 0; } else { zoom = 2.5; zx = px - w / 2.0; zy = py - h / 2.0; }   /* the tapped spot stays under the finger */
			last_tap = 0;
		} else { last_tap = now; if (it->video) open_item(cur_item); else chrome = !chrome; slideshow = false; }
	}
	if (slideshow && tw_now() - slide_t > 3000) { slide_t = tw_now(); if (cur_item + 1 < al->n) go(1); else slideshow = false; }
	if (menu_open) {
		const char *mi[] = { "Rotate left", "Rotate right", "Set as wallpaper", "Details", "Slideshow" };
		int c = tw_menu(cr, &menu_open, w - 260, TW_AB_H, mi, 5);
		if (c == 0) rotate_current(-1); else if (c == 1) rotate_current(1);
		else if (c == 2) { tw_cfg_set("wallpaper", it->path); tw_toast("Wallpaper set"); }
		else if (c == 3) info_open = true;
		else if (c == 4) { slideshow = true; slide_t = tw_now(); chrome = false; }
	}
	if (del_open) {
		const char *b[] = { "Cancel", "OK" };
		if (tw_dialog(cr, &del_open, "Delete", "The item will be deleted.", b, 2) == 1) delete_current();
	}
	if (info_open && cur_item >= 0) {
		char m[PATH_MAX + 200], sz[32], dt[40], res[32] = "-"; tw_fmt_size(sz, sizeof sz, it->size);
		struct tm tm; localtime_r(&it->mt, &tm); strftime(dt, sizeof dt, "%d/%m/%Y %H:%M", &tm);
		if (big && big_a == cur_album && big_i == cur_item) snprintf(res, sizeof res, "%dx%d (shown)", cairo_image_surface_get_width(big), cairo_image_surface_get_height(big));
		snprintf(m, sizeof m, "Title: %s\nSize: %s\nResolution: %s\nDate: %s\nLocation: %s", it->name, sz, res, dt, al->dir);
		const char *b[] = { "OK" };
		tw_dialog(cr, &info_open, "Details", m, b, 1);
	}
}

/* ------------------------------------------------------------------ album pages (scroll sideways, like the tablet) */
static void top_bar(cairo_t *cr, int w, const char *title, bool back) {
	if (tw_actionbar(cr, GA "ic_launcher_gallery", title, back)) { cur_album = -1; drop_thumbs(-1); tw_set_title("Gallery"); }
	if (tw_ab_action(tw_id("cam", 0), cr, 0, "ics-framework/ic_menu_camera")) tw_spawn("goya-camera");
	(void)w;
}
static void albums(cairo_t *cr, int w, int h) {
	top_bar(cr, w, "Gallery", false);
	if (!scanned_ok) { tw_spinner(cr, w / 2.0, h / 2.0, 48); return; }
	if (!NA) {
		tw_pic_fit(cr, GA "noitems_nodevice_based", tw_r(0, h / 2.0 - 100, w, 150));
		tw_text(cr, "No pictures or videos", tw_r(0, h / 2.0 + 60, w, 30), 18, 0xb8c0c8, TW_CENTER);
		return;
	}
	bool land = w > h; int rows = land ? 2 : 3;
	double top = TW_AB_H + 16, th = (h - top - 16) / rows, tw_ = th * (land ? 1.2 : 1.0);
	int cols = (NA + rows - 1) / rows;
	tw_rect area = tw_r(0, top - 8, w, h - top + 8);
	double off = tw_hscroll_begin(cr, tw_id("albums", 0), area, cols * tw_ + 24);
	for (int a = 0; a < NA; a++) {
		tw_rect r = tw_r(16 + (a / rows) * tw_ - off, top + (a % rows) * th, tw_ - 16, th - 16);
		if (r.x + r.w < 0 || r.x > w) continue;
		want(a, 0);
		if (A[a].it[0].th) paint_cover(cr, A[a].it[0].th, r); else tw_fill_rect(cr, r, 0x2a2e33);
		int id = tw_id("album", a);
		if (tw_held(id, r)) tw_9(cr, GA "grid_pressed", r);
		/* the label strip at the bottom: folder / camera icon, name and count */
		tw_rect sr = tw_r(r.x, r.y + r.h - 40, r.w, 40);
		tw_9(cr, GA "dark_strip", sr);
		tw_pic_fit(cr, A[a].camera ? GA "frame_overlay_gallery_camera" : GA "frame_overlay_gallery_folder", tw_r(sr.x + 4, sr.y + 4, 32, 32));
		char t[300]; snprintf(t, sizeof t, "%s (%d)", A[a].name, A[a].n);
		tw_text(cr, t, tw_r(sr.x + 42, sr.y, sr.w - 48, 40), 15, 0xffffff, TW_MIDDLE);
		if (tw_tap(id, r)) { cur_album = a; drop_thumbs(a); tw_scroll_to(tw_id("grid", 0), 0); tw_set_title(A[a].name); }
	}
	tw_scroll_end(cr);
}
static void grid(cairo_t *cr, int w, int h) {
	album *al = &A[cur_album];
	top_bar(cr, w, al->name, true);
	bool land = w > h; int rows = land ? 3 : 5;
	double top = TW_AB_H + 8, cs = (h - top - 8) / rows;
	int cols = (al->n + rows - 1) / rows;
	tw_rect area = tw_r(0, top, w, h - top);
	double off = tw_hscroll_begin(cr, tw_id("grid", 0), area, cols * cs + 16);
	for (int i = 0; i < al->n; i++) {
		tw_rect r = tw_r(8 + (i / rows) * cs - off, top + (i % rows) * cs, cs - 6, cs - 6);
		if (r.x + r.w < 0 || r.x > w) continue;
		want(cur_album, i);
		if (al->it[i].th) paint_cover(cr, al->it[i].th, r); else tw_fill_rect(cr, r, 0x2a2e33);
		if (al->it[i].video) tw_pic_fit(cr, GA "ic_gallery_thumb_play", tw_r(r.x + r.w / 2 - 24, r.y + r.h / 2 - 24, 48, 48));
		int id = tw_id("pic", i);
		if (tw_held(id, r)) tw_9(cr, GA "grid_pressed", r);
		if (tw_tap(id, r)) open_item(i);
	}
	tw_scroll_end(cr);
}

static void rescan(void);
static void slide_tick(void *ud) { (void)ud; if (slideshow) tw_redraw(); }
static bool on_back(void) {
	if (menu_open || del_open || info_open) { menu_open = del_open = info_open = false; tw_redraw(); return true; }
	if (cur_item >= 0) { cur_item = -1; slideshow = false; if (cur_album >= 0) tw_set_title(A[cur_album].name); tw_redraw(); return true; }
	if (cur_album >= 0) { cur_album = -1; tw_set_title("Gallery"); if (single_mode) rescan(); else drop_thumbs(-1); tw_redraw(); return true; }
	return false;
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	if (cur_item >= 0 && cur_album >= 0) viewer(cr, w, h);
	else {
		tw_pic_fill(cr, GA "background", tw_r(0, 0, w, h));
		if (cur_album >= 0) grid(cr, w, h); else albums(cr, w, h);
	}
	tw_key k;
	while (tw_next_key(&k)) {
		if (cur_item < 0) continue;
		if (k.sym == 0xff53 || k.sym == ' ') go(1); else if (k.sym == 0xff51) go(-1); else if (k.sym == 0xffff) del_open = true;
	}
	tw_toast_draw(cr);
}

/* opened with a file: its folder becomes the only album */
static char open_path[PATH_MAX];
static void open_file_work(void *ud) {
	(void)ud; char d[PATH_MAX]; snprintf(d, sizeof d, "%s", open_path); char *s = strrchr(d, '/'); if (s) *s = 0;
	scan_dir(d, 5);   /* depth 5: this folder only */
}
static void open_file_done(void *ud) {
	(void)ud; scanned_ok = true;
	for (int a = 0; a < NA; a++) for (int i = 0; i < A[a].n; i++) if (!strcmp(A[a].it[i].path, open_path)) { cur_album = a; open_item(i); }
	single_mode = true; tw_redraw();
}
/* Back from a single opened folder: all albums */
static void rescan(void) {
	for (int a = 0; a < NA; a++) { for (int i = 0; i < A[a].n; i++) { free(A[a].it[i].path); free(A[a].it[i].name); if (A[a].it[i].th) cairo_surface_destroy(A[a].it[i].th); } free(A[a].it); free(A[a].dir); free(A[a].name); }
	NA = 0; scanned_ok = false; single_mode = false; tw_thread(scan, scanned, NULL);
}

int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-gallery", "Gallery")) return 1;
	tw_on_back(on_back);
	tw_timer(1000, true, slide_tick, NULL);   /* slideshow clock */
	if (argc > 1 && argv[1][0] != '-' && realpath(argv[1], open_path)) tw_thread(open_file_work, open_file_done, NULL);
	else tw_thread(scan, scanned, NULL);
	tw_run(frame);
	return 0;
}
