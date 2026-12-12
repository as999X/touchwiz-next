/* TabWizDE Video Hub — the P3110 Video Hub (Home | Movies | TV shows | My videos, its own pictures) with free films and
 * TV from the Internet Archive (public domain, no account). Films play in the Video player (goya-video). */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <json-c/json.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define VH "ics-videohub/"
static const char *base(void) { const char *b = getenv("GOYA_ARCHIVE"); return b && *b ? b : "https://archive.org"; }   /* tests point it elsewhere */
typedef struct { char *title, *sub, *id, *file; cairo_surface_t *img; int img_state; } item;
typedef struct { item *v; int n, cap; } ilist;
static void il_add(ilist *l, const char *t, const char *s, const char *id, const char *file) {
	if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->v = realloc(l->v, l->cap * sizeof *l->v); }
	l->v[l->n++] = (item){ strdup(t), strdup(s), id ? strdup(id) : NULL, file ? strdup(file) : NULL, NULL, 0 };
}
static void il_free(ilist *l) { for (int i = 0; i < l->n; i++) { free(l->v[i].title); free(l->v[i].sub); free(l->v[i].id); free(l->v[i].file); if (l->v[i].img) cairo_surface_destroy(l->v[i].img); } free(l->v); memset(l, 0, sizeof *l); }

static void urlenc(const char *s, char *o, size_t n) {
	size_t k = 0;
	for (; *s && k + 4 < n; s++) { unsigned char c = *s; if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || strchr("-_.~", c)) o[k++] = c; else k += snprintf(o + k, n - k, "%%%02X", c); }
	o[k] = 0;
}
static const char *first_str(json_object *o, const char *k) {
	json_object *v; if (!json_object_object_get_ex(o, k, &v) || !v) return "";
	if (json_object_is_type(v, json_type_array)) return json_object_array_length(v) ? json_object_get_string(json_object_array_get_idx(v, 0)) : "";
	return json_object_get_string(v);
}
/* the Internet Archive's search */
static bool archive(const char *coll, const char *q, int rows, ilist *out) {
	char query[600], qe[1400], u[2000];
	if (q && *q) snprintf(query, sizeof query, "(%s) AND collection:(%s) AND mediatype:movies", q, coll); else snprintf(query, sizeof query, "collection:(%s) AND mediatype:movies", coll);
	urlenc(query, qe, sizeof qe);
	snprintf(u, sizeof u, "%s/advancedsearch.php?q=%s&fl[]=identifier&fl[]=title&fl[]=creator&fl[]=year&rows=%d&sort[]=downloads+desc&output=json", base(), qe, rows);
	tw_resp *r = tw_http_get_sync(u, 25);
	json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *resp, *docs; bool ok = false;
	if (o && json_object_object_get_ex(o, "response", &resp) && json_object_object_get_ex(resp, "docs", &docs) && json_object_is_type(docs, json_type_array)) {
		ok = true;
		for (size_t i = 0; i < json_object_array_length(docs); i++) {
			json_object *d = json_object_array_get_idx(docs, i); const char *id = first_str(d, "identifier"), *t = first_str(d, "title"), *c = first_str(d, "creator"), *y = first_str(d, "year");
			char sub[300]; snprintf(sub, sizeof sub, "%s%s%s", c, y[0] ? (c[0] ? " - " : "") : "", y);
			il_add(out, t[0] ? t : id, sub, id, NULL);
		}
	}
	if (o) json_object_put(o);
	tw_resp_free(r); return ok;
}
static int cmp_item(const void *a, const void *b) { return strcasecmp(((const item *)a)->title, ((const item *)b)->title); }
static void local_videos(ilist *out) {
	const char *dirs[] = { "Videos", "Downloads", "Movies", "DCIM/Camera" };
	for (int k = 0; k < 4; k++) {
		char d[PATH_MAX]; snprintf(d, sizeof d, "%s/%s", getenv("HOME"), dirs[k]);
		DIR *dir = opendir(d); if (!dir) continue; struct dirent *e;
		while ((e = readdir(dir))) {
			const char *x = strrchr(e->d_name, '.'); if (!x || e->d_name[0] == '.') continue;
			if (!strcasestr(".mp4 .mkv .webm .avi .ogv .3gp .mov .m4v", x)) continue;
			char p[PATH_MAX], t[NAME_MAX + 1]; snprintf(p, sizeof p, "%s/%s", d, e->d_name); snprintf(t, sizeof t, "%.*s", (int)(x - e->d_name), e->d_name);
			il_add(out, t, dirs[k], NULL, p);
		}
		closedir(dir);
	}
	if ((out->n) > 0) qsort(out->v, out->n, sizeof *out->v, cmp_item);
}

/* ------------------------------------------------------------------ pages */
enum { HOME, MOVIES, TV, MINE, SEARCH };
static const char *TABS[] = { "Home", "Movies", "TV shows", "My videos" };
static int tab; static ilist L; static bool loading; static char err[200], title[200]; static unsigned gen;
typedef struct { unsigned g; int kind; char q[200]; ilist l; bool ok; } fjob;
static void fetch_work(void *d) {
	fjob *j = d;
	switch (j->kind) {
	case HOME: j->ok = archive("feature_films", NULL, 16, &j->l); j->ok |= archive("classic_tv", NULL, 12, &j->l); break;
	case MOVIES: j->ok = archive("feature_films", NULL, 40, &j->l); break;
	case TV: j->ok = archive("classic_tv OR classic_cartoons", NULL, 40, &j->l); break;
	case MINE: local_videos(&j->l); j->ok = true; break;
	default: j->ok = archive("feature_films OR classic_tv OR animationandcartoons", j->q, 40, &j->l); break;
	}
}
static void fetch_done(void *d) {
	fjob *j = d;
	if (j->g == gen) { il_free(&L); L = j->l; loading = false; if (!j->ok) snprintf(err, sizeof err, "Cannot reach the free library right now. Check the Wi-Fi connection."); }
	else il_free(&j->l);
	free(j); tw_redraw();
}
static void show(int kind, const char *q) {
	gen++; il_free(&L); loading = true; err[0] = 0;
	if (kind < SEARCH) { tab = kind; snprintf(title, sizeof title, "%s", kind == HOME ? "What's new" : TABS[kind]); }
	else snprintf(title, sizeof title, "Search: %s", q);
	fjob *j = calloc(1, sizeof *j); j->g = gen; j->kind = kind; snprintf(j->q, sizeof j->q, "%s", q ? q : "");
	tw_scroll_to(tw_id("body", 0), 0);
	tw_thread(fetch_work, fetch_done, j);
}
/* thumbnails (archive.org/services/img/ID), cached */
static int thumbs_busy;
typedef struct { item *it; unsigned g; char id[200]; cairo_surface_t *img; } tjob;
static void thumb_work(void *d) {
	tjob *j = d; char p[PATH_MAX]; snprintf(p, sizeof p, "%s/vhub-%s.jpg", tw_cache_dir(), j->id);
	for (char *c = p + strlen(tw_cache_dir()) + 1; *c; c++) if (*c == '/') *c = '_';
	if (access(p, R_OK)) { char u[400]; snprintf(u, sizeof u, "%s/services/img/%s", base(), j->id); tw_resp *r = tw_http_get_sync(u, 15); if (r->status == 200 && r->len > 200) tw_write_file(p, r->body, r->len); tw_resp_free(r); }
	j->img = tw_load(p, 352, 264);
}
static void thumb_done(void *d) { tjob *j = d; thumbs_busy--; if (j->g == gen) { j->it->img = j->img; j->it->img_state = j->img ? 2 : 3; } else if (j->img) cairo_surface_destroy(j->img); free(j); tw_redraw(); }
static void want(item *it) {
	if (it->img_state || !it->id || thumbs_busy >= 3) return;
	it->img_state = 1; thumbs_busy++; tjob *j = calloc(1, sizeof *j); j->it = it; j->g = gen; snprintf(j->id, sizeof j->id, "%s", it->id);
	tw_thread(thumb_work, thumb_done, j);
}
/* playing: an Internet Archive item -> its small MP4 */
typedef struct { char id[200], t[300], url[1200]; } pjob;
static void play_work(void *d) {
	pjob *j = d; char u[400]; snprintf(u, sizeof u, "%s/metadata/%s", base(), j->id);
	tw_resp *r = tw_http_get_sync(u, 20); json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *fs;
	char best[600] = ""; bool small = false;
	if (o && json_object_object_get_ex(o, "files", &fs) && json_object_is_type(fs, json_type_array))
		for (size_t i = 0; i < json_object_array_length(fs); i++) {
			const char *n = first_str(json_object_array_get_idx(fs, i), "name"); const char *x = strrchr(n, '.');
			if (!x || (strcasecmp(x, ".mp4") && strcasecmp(x, ".ogv"))) continue;
			bool s = strcasestr(n, "512kb") != NULL;   /* the small encodes first: the tablet decodes them easily */
			if (!best[0] || (s && !small)) { snprintf(best, sizeof best, "%s", n); small = s; }
		}
	if (best[0]) { char e[1200]; urlenc(best, e, sizeof e); snprintf(j->url, sizeof j->url, "%s/download/%s/%s", base(), j->id, e); }
	if (o) json_object_put(o);
	tw_resp_free(r);
}
static void play_done(void *d) {
	pjob *j = d;
	if (j->url[0]) { char *a = tw_shq(j->url), *b = tw_shq(j->t), *c = tw_strdup_printf("goya-video %s --title %s", a, b); tw_spawn(c); free(a); free(b); free(c); }
	else tw_toast("No playable file in this item");
	free(j);
}
static void open_item(item *it) {
	if (it->file) { char *a = tw_shq(it->file), *c = tw_strdup_printf("goya-video %s", a); tw_spawn(c); free(a); free(c); return; }
	char t[340]; snprintf(t, sizeof t, "Opening \"%s\"...", it->title); tw_toast(t);
	pjob *j = calloc(1, sizeof *j); snprintf(j->id, sizeof j->id, "%s", it->id); snprintf(j->t, sizeof j->t, "%s", it->title);
	tw_thread(play_work, play_done, j);
}

/* ------------------------------------------------------------------ drawing */
static bool search_open; static char sq[200];
static void frame(cairo_t *cr, int w, int h) {
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0x15181b);
	double bh = 50; tw_rect body = tw_r(0, bh, w, h - bh);
	/* the list */
	if (loading) { tw_spinner(cr, w / 2.0, bh + 130, 40); tw_text(cr, "Loading...", tw_r(0, bh + 160, w, 30), 17, 0xf0f0f0, TW_CENTER); }
	else {
		bool list = tab == MINE && strncmp(title, "Search", 6);
		int cols = (int)fmax(2, floor((w - 24) / (176 + 22))); double cw = (w - 28) / cols, ch = 132 + 52;
		double content = 56 + (L.n ? (list ? L.n * 58 : ((L.n + cols - 1) / cols) * ch) : 140);
		double off = tw_scroll_begin(cr, tw_id("body", 0), body, content);
		double y = bh - off;
		tw_text(cr, title, tw_r(16, y + 8, w - 32, 40), 20, 0xffffff, TW_MIDDLE); y += 52;
		if (!L.n) {
			const char *m = err[0] ? err : tab == MINE ? "No videos in Videos, Downloads, Movies or the camera folder." : "Nothing found.";
			tw_text(cr, m, tw_r(40, y + 50, w - 80, 60), 17, 0xf0f0f0, TW_CENTER | TW_WRAP);
		} else if (list) {
			for (int i = 0; i < L.n; i++, y += 58) {
				if (y + 58 < bh || y > h) continue;
				tw_rect r = tw_r(0, y, w, 58);
				if (tw_row(tw_id("row", i), cr, r)) open_item(&L.v[i]);
				tw_pic_fit(cr, VH "default_thumail_list", tw_r(12, y + 7, 60, 44));
				tw_text(cr, L.v[i].title, tw_r(86, y + 8, w - 100, 22), 14, 0xffffff, 0);
				tw_text(cr, L.v[i].sub, tw_r(86, y + 31, w - 100, 18), 12, 0xc9c2b5, 0);
				tw_fill_rect(cr, tw_r(16, y + 57, w - 32, 1), 0x1fffffff);
			}
		} else {
			for (int i = 0; i < L.n; i++) {
				double x = 14 + (i % cols) * cw, yy = y + (i / cols) * ch;
				if (yy + ch < bh || yy > h) continue;
				item *it = &L.v[i]; tw_rect c = tw_r(x, yy, cw, ch); int id = tw_id("tile", i);
				tw_rect im = tw_r(x + 6, yy + 6, cw - 12, 132);
				want(it);
				if (it->img) {
					double iw = cairo_image_surface_get_width(it->img), ih = cairo_image_surface_get_height(it->img), k = fmax(im.w / iw, im.h / ih);
					cairo_save(cr); cairo_rectangle(cr, im.x, im.y, im.w, im.h); cairo_clip(cr);
					cairo_translate(cr, im.x + (im.w - iw * k) / 2, im.y + (im.h - ih * k) / 2); cairo_scale(cr, k, k);
					cairo_set_source_surface(cr, it->img, 0, 0); cairo_paint(cr); cairo_restore(cr);
				} else tw_pic_fill(cr, VH "default_thumnail_grid_view", im);
				if (tw_held(id, c)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(cr, im.x, im.y, im.w, im.h); cairo_fill(cr); }
				tw_text(cr, it->title, tw_r(x + 6, yy + 142, cw - 12, 20), 13, 0xffffff, 0);
				tw_text(cr, it->sub, tw_r(x + 6, yy + 162, cw - 12, 18), 11.5, 0xc9c2b5, 0);
				if (tw_tap(id, c)) open_item(it);
			}
		}
		tw_scroll_end(cr);
	}
	/* the bar: icon + name, the tabs, search */
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, bh);
	cairo_pattern_add_color_stop_rgb(p, 0, 0x2e / 255.0, 0x32 / 255.0, 0x36 / 255.0); cairo_pattern_add_color_stop_rgb(p, 1, 0x1c / 255.0, 0x1f / 255.0, 0x22 / 255.0);
	cairo_set_source(cr, p); cairo_rectangle(cr, 0, 0, w, bh); cairo_fill(cr); cairo_pattern_destroy(p);
	bool narrow = w < 800;
	tw_pic_fit(cr, VH "icon", tw_r(10, 7, 36, 36));
	if (!narrow) tw_text(cr, "Video Hub", tw_r(54, 0, 160, bh), 19, 0xffffff, TW_MIDDLE);
	double sw = narrow ? 48 : 230, x = w - sw - 8;
	for (int i = 3; i >= 0; i--) {
		double tw_ = tw_text_w(TABS[i], narrow ? 15 : 18, 0) + (narrow ? 18 : 40); x -= tw_;
		tw_rect t = tw_r(x, 0, tw_, bh); int id = tw_id("tab", i);
		bool on = tab == i && strncmp(title, "Search", 6);
		if (tw_tap(id, t)) show(i, NULL);
		if (on) tw_fill_rect(cr, tw_r(t.x, bh - 4, t.w, 4), 0x33b5e5);
		tw_text(cr, TABS[i], t, narrow ? 15 : 18, on ? 0xffffff : 0xc8ccd0, TW_CENTER | TW_MIDDLE);
	}
	tw_rect sr = tw_r(w - sw - 4, 8, sw, 34);
	if (narrow && !search_open) {
		if (tw_icon_button(tw_id("sbtn", 0), cr, sr, "ics-framework/ic_menu_search_holo_dark")) { search_open = true; tw_focus(tw_id("sq", 0)); tw_keyboard_show(true); }
	} else {
		tw_rect er = narrow ? tw_r(60, 8, w - 70, 34) : sr;
		if (narrow) tw_fill_rect(cr, tw_r(54, 0, w - 54, bh), 0x1c1f22);
		tw_fill_rect(cr, er, 0x0dffffff); tw_fill_rect(cr, tw_r(er.x, er.y + er.h - 2, er.w, 2), 0x33b5e5);
		if (tw_entry(tw_id("sq", 0), tw_r(er.x + 6, er.y, er.w - 12, er.h), sq, sizeof sq, "Search", 15) && sq[0]) { show(SEARCH, sq); search_open = false; tw_focus(0); tw_keyboard_show(false); }
	}
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (search_open) { search_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (!strncmp(title, "Search", 6) || tab != HOME) { show(HOME, NULL); return true; }
	return false;
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-videohub", "Video Hub")) return 1;
	tw_on_back(on_back);
	show(HOME, NULL);
	tw_run(frame);
	return 0;
}
