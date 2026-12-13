/* TabWizDE Music Hub — the Galaxy Tab 2 Music Hub (tabs Featured | Genres | Playlists | My page, its own pictures from
 * the firmware) as a working music client. Samsung's store is gone; the music comes from YouTube through the same public
 * servers as TabWizDE YouTube (capps/youtube/servers.c: no account, no yt-dlp needed). Only the sound is fetched (AAC)
 * and played with GStreamer. Playlists, history and saved songs stay on the tablet (~/.local/share/goya-musichub, the
 * same files as the old Python Music Hub); saved songs go to ~/Music/Music Hub for the Music Player. */
#define _GNU_SOURCE
#include "tw.h"
#include "../youtube/yt.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MH "ics-mh_10_ics_tablet/"
#define MINI_H 78

/* ------------------------------------------------------------------ songs */
typedef struct { char id[16]; char *title, *artist; int len; char thumb[600]; char *file; cairo_surface_t *img; int img_state; } song;
typedef struct { song *s; int n, cap; } slist;
static void song_free(song *s) { free(s->title); free(s->artist); free(s->file); if (s->img) cairo_surface_destroy(s->img); memset(s, 0, sizeof *s); }
static void sl_free(slist *l) { for (int i = 0; i < l->n; i++) song_free(&l->s[i]); free(l->s); memset(l, 0, sizeof *l); }
static void sl_add(slist *l, const song *x) {
	if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->s = realloc(l->s, l->cap * sizeof *l->s); }
	song *d = &l->s[l->n++]; *d = *x;
	d->title = strdup(x->title ? x->title : ""); d->artist = strdup(x->artist ? x->artist : ""); d->file = x->file ? strdup(x->file) : NULL;
	d->img = NULL; d->img_state = 0;
}
static void sl_copy(slist *dst, const slist *src) { sl_free(dst); for (int i = 0; i < src->n; i++) sl_add(dst, &src->s[i]); }
/* YouTube names: "Artist - Topic", "ArtistVEVO" */
static void clean_artist(char *a) {
	char *p; if ((p = strstr(a, " - Topic"))) *p = 0;
	while ((p = strstr(a, "VEVO"))) memmove(p, p + 4, strlen(p + 4) + 1);
}
static void from_yt(const yt_list *l, slist *out) {
	for (int i = 0; i < l->n; i++) {
		yt_vid *v = &l->v[i];
		if (v->len < 60 || v->len > 900) continue;   /* songs, not mixes or clips */
		song s = { 0 }; snprintf(s.id, sizeof s.id, "%s", v->id); s.title = v->title; s.len = v->len; snprintf(s.thumb, sizeof s.thumb, "%s", v->thumb);
		char a[300]; snprintf(a, sizeof a, "%s", v->author ? v->author : ""); clean_artist(a); s.artist = a;
		sl_add(out, &s);
	}
}

/* ------------------------------------------------------------------ files (the old Music Hub's format) */
static char data_dir[PATH_MAX], save_dir[PATH_MAX];
static json_object *jload(const char *n, json_type t) {
	char p[PATH_MAX + 64]; snprintf(p, sizeof p, "%s/%s", data_dir, n);
	json_object *o = json_object_from_file(p);
	if (!o || !json_object_is_type(o, t)) { if (o) json_object_put(o); o = t == json_type_array ? json_object_new_array() : json_object_new_object(); }
	return o;
}
static void jsave(const char *n, json_object *o) {
	char p[PATH_MAX + 64], t[PATH_MAX + 80]; snprintf(p, sizeof p, "%s/%s", data_dir, n); snprintf(t, sizeof t, "%s.tmp", p);
	if (!json_object_to_file_ext(t, o, JSON_C_TO_STRING_PLAIN)) rename(t, p);
}
static const char *js(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_string(v) : ""; }
static json_object *song_json(const song *s) {
	json_object *o = json_object_new_object();
	json_object_object_add(o, "id", json_object_new_string(s->id)); json_object_object_add(o, "title", json_object_new_string(s->title));
	json_object_object_add(o, "artist", json_object_new_string(s->artist)); json_object_object_add(o, "len", json_object_new_int(s->len));
	json_object_object_add(o, "thumb", json_object_new_string(s->thumb));
	return o;
}
static void song_from_json(json_object *o, slist *out, const char *file) {
	song s = { 0 }; snprintf(s.id, sizeof s.id, "%s", js(o, "id")); s.title = (char *)js(o, "title"); s.artist = (char *)js(o, "artist");
	json_object *v; s.len = json_object_object_get_ex(o, "len", &v) ? json_object_get_int(v) : 0;
	snprintf(s.thumb, sizeof s.thumb, "%s", js(o, "thumb")); s.file = (char *)file;
	sl_add(out, &s);
}
static json_object *playlists;   /* { name: [song...] } */
static void pl_save(void) { jsave("playlists.json", playlists); }

/* ------------------------------------------------------------------ thumbnails: a few at a time */
static int thumbs_busy;
typedef struct { song *s; char id[16], url[600]; cairo_surface_t *img; unsigned gen; } tjob;
static unsigned gen;   /* pages change: results for songs that are gone are dropped */
static void thumb_work(void *d) { tjob *j = d; j->img = yt_thumb_load(j->id, j->url, 320, 180); }
static void thumb_done(void *d) {
	tjob *j = d; thumbs_busy--;
	if (j->gen == gen && j->s) { j->s->img = j->img; j->s->img_state = j->img ? 2 : 3; } else if (j->img) cairo_surface_destroy(j->img);
	free(j); tw_redraw();
}
static void want_thumb(song *s) {
	if (s->img_state || thumbs_busy >= 3 || !s->id[0] || (s->file && !s->thumb[0])) return;
	s->img_state = 1; thumbs_busy++;
	tjob *j = calloc(1, sizeof *j); j->s = s; j->gen = gen; snprintf(j->id, sizeof j->id, "%s", s->id); snprintf(j->url, sizeof j->url, "%s", s->thumb);
	tw_thread(thumb_work, thumb_done, j);
}
/* the middle square of the 16:9 picture, or the firmware's empty album art */
static void art(cairo_t *cr, song *s, tw_rect r) {
	if (s) want_thumb(s);
	if (s && s->img) {
		double iw = cairo_image_surface_get_width(s->img), ih = cairo_image_surface_get_height(s->img), side = fmin(iw, ih), k = r.w / side;
		cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
		cairo_translate(cr, r.x - (iw - side) / 2 * k, r.y - (ih - side) / 2 * k); cairo_scale(cr, k, k);
		tw_unflip_surface(cr, s->img); cairo_set_source_surface(cr, s->img, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	} else if (!tw_pic_fill(cr, MH "musichub_album_art_small", r)) tw_fill_rect(cr, r, 0x50555b);
}

/* ------------------------------------------------------------------ the player (sound only) */
static struct { slist q; int pos; tw_video *v; bool loading; int repeat; bool shuffle; char msg[200]; double msg_t; unsigned tok; } P;
static void mini_msg(const char *m) { snprintf(P.msg, sizeof P.msg, "%s", m); P.msg_t = tw_now(); tw_redraw(); }
static song *cur(void) { return P.pos >= 0 && P.pos < P.q.n ? &P.q.s[P.pos] : NULL; }
typedef struct { unsigned tok; char id[16]; char url[4096]; bool ok; } ajob;
static void audio_work(void *d) { ajob *j = d; j->ok = yt_audio_url(j->id, j->url, sizeof j->url); }
static void audio_done(void *d) {
	ajob *j = d;
	if (j->tok == P.tok) {
		P.loading = false;
		if (j->ok) { P.v = tw_video_new(j->url, NULL); tw_video_play(P.v, true); }
		else mini_msg("This song cannot be played right now (no server gave the sound).");
	}
	free(j); tw_redraw();
}
static void history_add(const song *s) {
	json_object *h = jload("history.json", json_type_array), *n = json_object_new_array();
	for (size_t i = 0; i < json_object_array_length(h); i++) { json_object *o = json_object_array_get_idx(h, i); if (strcmp(js(o, "id"), s->id)) json_object_array_add(n, json_object_get(o)); }
	while (json_object_array_length(n) > 99) json_object_array_del_idx(n, 0, 1);
	json_object_array_add(n, song_json(s)); jsave("history.json", n); json_object_put(n); json_object_put(h);
}
static void start(void) {
	song *s = cur(); if (!s) return;
	if (P.v) { tw_video_free(P.v); P.v = NULL; }
	P.tok++; P.msg[0] = 0; history_add(s);
	if (s->file && !access(s->file, R_OK)) {
		char *u = tw_strdup_printf("file://%s", s->file);   /* playbin wants a URI */
		P.v = tw_video_new(u, NULL); free(u); tw_video_play(P.v, true); P.loading = false;
	} else {
		P.loading = true;
		ajob *j = calloc(1, sizeof *j); j->tok = P.tok; snprintf(j->id, sizeof j->id, "%s", s->id);
		tw_thread(audio_work, audio_done, j);
	}
	tw_redraw();
}
static void play_list(const slist *l, int i) { sl_copy(&P.q, l); P.pos = i; start(); }
static void next(bool auto_) {
	if (!P.q.n) return;
	if (P.shuffle) P.pos = rand() % P.q.n;
	else if (P.pos + 1 < P.q.n) P.pos++;
	else if (P.repeat == 2 || !auto_) P.pos = 0;
	else { if (P.v) { tw_video_free(P.v); P.v = NULL; } tw_redraw(); return; }
	start();
}
static void prev(void) {
	if (P.v && tw_video_pos(P.v) > 4) { tw_video_seek(P.v, 0); return; }
	if (P.q.n) { P.pos = (P.pos - 1 + P.q.n) % P.q.n; start(); }
}
static void toggle(void) { if (!P.v) { if (cur() && !P.loading) start(); return; } tw_video_play(P.v, !tw_video_playing(P.v)); tw_redraw(); }
static void tick(void *u) {
	(void)u;
	if (P.v) {
		int st = tw_video_state(P.v);
		if (st == 2) { if (P.repeat == 1) start(); else next(true); }
		else if (st < 0) { mini_msg("Cannot play this song"); tw_video_free(P.v); P.v = NULL; }
		else if (tw_video_playing(P.v)) tw_redraw();
	}
	if (P.msg[0] && tw_now() - P.msg_t > 4000) { P.msg[0] = 0; tw_redraw(); }
}

/* ------------------------------------------------------------------ pages */
enum { PG_DISC, PG_FEAT, PG_GENRES, PG_PLISTS, PG_MINE, PG_LIST, PG_PLAYLIST };
typedef struct { int kind; char title[200]; slist a, b; bool loading; char err[200]; } page;
static page S[8]; static int ns;   /* the page stack; S[ns-1] is shown */
static int tab;
static const char *TABS[] = { "Featured", "Genres", "Playlists", "My page" };
static const char *GENRES[][2] = { { "Pop", "pop hits" }, { "Rock", "rock songs" }, { "Hip-Hop", "hip hop songs" }, { "Dance / Electronic", "electronic dance music" },
	{ "R&B / Soul", "rnb soul songs" }, { "Arabic", "اغاني عربية" }, { "Iraqi", "اغاني عراقية" }, { "Latin", "latin hits" },
	{ "Jazz", "jazz music" }, { "Classical", "classical music" }, { "K-Pop", "kpop songs" }, { "Metal", "metal songs" },
	{ "Country", "country songs" }, { "Reggae", "reggae songs" }, { "Soundtracks", "movie soundtrack" }, { "Kids", "kids songs" } };
#define NGEN (int)(sizeof GENRES / sizeof GENRES[0])
static page *top(void) { return ns ? &S[ns - 1] : NULL; }
static void page_clear(page *p) { sl_free(&p->a); sl_free(&p->b); memset(p, 0, sizeof *p); }
static void pop(void) { if (ns > 1) { page_clear(&S[--ns]); gen++; tw_redraw(); } }
static page *push(int kind, const char *title, bool replace_all) {
	if (replace_all) { while (ns) page_clear(&S[--ns]); }
	if (ns == 8) { page_clear(&S[1]); memmove(&S[1], &S[2], 6 * sizeof *S); ns--; }
	page *p = &S[ns++]; memset(p, 0, sizeof *p); p->kind = kind; snprintf(p->title, sizeof p->title, "%s", title ? title : "");
	gen++; tw_scroll_to(tw_id("body", ns), 0); tw_redraw(); return p;
}
/* fetching: the result goes to the page it was asked for, if it is still there */
typedef struct { int depth; unsigned g; int kind; char q[256], extra[96]; slist a, b; char err[200]; } fjob;
static unsigned fetch_gen;
static void fetch_work(void *d) {
	fjob *j = d; yt_list l = { 0 };
	for (int i = 0; i < 200 && !srv_ready(); i++) usleep(100000);   /* the first start: the server list is being checked */
	if (j->kind == PG_FEAT) {
		yt_query q1 = { .kind = "music" }; if (yt_feed(&q1, &l, j->err, sizeof j->err)) from_yt(&l, &j->b); yt_list_free(&l);
		yt_query q2 = { .kind = "search", .q = "official audio", .extra = "&date=week&sort_by=view_count" };
		memset(&l, 0, sizeof l); if (yt_feed(&q2, &l, j->err, sizeof j->err)) from_yt(&l, &j->a); yt_list_free(&l);
	} else {
		yt_query q = { .kind = "search" }; snprintf(q.q, sizeof q.q, "%s", j->q); snprintf(q.extra, sizeof q.extra, "%s", j->extra);
		if (yt_feed(&q, &l, j->err, sizeof j->err)) from_yt(&l, &j->a);
		yt_list_free(&l);
	}
}
static void fetch_done(void *d) {
	fjob *j = d;
	if (j->depth < ns && S[j->depth].loading && j->g == fetch_gen) {
		page *p = &S[j->depth]; p->loading = false; p->a = j->a; p->b = j->b; memset(&j->a, 0, sizeof j->a); memset(&j->b, 0, sizeof j->b);
		if (!p->a.n && !p->b.n) snprintf(p->err, sizeof p->err, "%s", j->err[0] ? j->err : "Nothing found");
	}
	sl_free(&j->a); sl_free(&j->b); free(j); tw_redraw();
}
static void fetch(page *p, const char *q, const char *extra) {
	p->loading = true; p->err[0] = 0;
	fjob *j = calloc(1, sizeof *j); j->depth = (int)(p - S); j->g = ++fetch_gen; j->kind = p->kind;
	snprintf(j->q, sizeof j->q, "%s", q ? q : ""); snprintf(j->extra, sizeof j->extra, "%s", extra ? extra : "");
	tw_thread(fetch_work, fetch_done, j);
}
static void load_mine(page *p) {
	json_object *h = jload("history.json", json_type_array);
	for (int i = (int)json_object_array_length(h) - 1, n = 0; i >= 0 && n < 30; i--, n++) song_from_json(json_object_array_get_idx(h, i), &p->b, NULL);
	json_object_put(h);
	/* saved songs, newest first */
	json_object *idx = jload("saved.json", json_type_object);
	DIR *d = opendir(save_dir);
	if (d) {
		struct dirent *e; struct { char n[NAME_MAX + 1]; time_t t; } F[400]; int nf = 0;
		while ((e = readdir(d)) && nf < 400) {
			if (e->d_name[0] == '.') continue;
			char fp[PATH_MAX]; snprintf(fp, sizeof fp, "%s/%s", save_dir, e->d_name); struct stat st; if (stat(fp, &st) || !S_ISREG(st.st_mode)) continue;
			snprintf(F[nf].n, sizeof F[nf].n, "%s", e->d_name); F[nf++].t = st.st_mtime;
		}
		closedir(d);
		for (int i = 1; i < nf; i++) for (int k = i; k > 0 && F[k].t > F[k - 1].t; k--) { typeof(F[0]) t = F[k]; F[k] = F[k - 1]; F[k - 1] = t; }
		for (int i = 0; i < nf; i++) {
			char fp[PATH_MAX]; snprintf(fp, sizeof fp, "%s/%s", save_dir, F[i].n);
			json_object *o; if (json_object_object_get_ex(idx, F[i].n, &o)) song_from_json(o, &p->a, fp);
			else { song s = { 0 }; char t[NAME_MAX + 1]; snprintf(t, sizeof t, "%s", F[i].n); char *dot = strrchr(t, '.'); if (dot) *dot = 0; s.title = t; s.artist = ""; s.file = fp; snprintf(s.id, sizeof s.id, "file%d", i); sl_add(&p->a, &s); }
		}
	}
	json_object_put(idx);
}
static void load_playlist(page *p) {
	json_object *l; if (!json_object_object_get_ex(playlists, p->title, &l) || !json_object_is_type(l, json_type_array)) return;
	for (size_t i = 0; i < json_object_array_length(l); i++) song_from_json(json_object_array_get_idx(l, i), &p->a, NULL);
}
static void show_tab(int t) {
	tab = t;
	page *p = push(t == 0 ? PG_FEAT : t == 1 ? PG_GENRES : t == 2 ? PG_PLISTS : PG_MINE, TABS[t], true);
	if (p->kind == PG_FEAT) fetch(p, NULL, NULL);
	else if (p->kind == PG_MINE) load_mine(p);
}

/* ------------------------------------------------------------------ dialogs */
static bool add_open, name_open, del_open; static song add_song; static char add_title[300], add_artist[300]; static char new_name[100];
static bool name_then_add;
static void add_to(const char *name) {
	json_object *l; if (!json_object_object_get_ex(playlists, name, &l) || !json_object_is_type(l, json_type_array)) { l = json_object_new_array(); json_object_object_add(playlists, name, l); }
	for (size_t i = 0; i < json_object_array_length(l); i++) if (!strcmp(js(json_object_array_get_idx(l, i), "id"), add_song.id)) { char t[200]; snprintf(t, sizeof t, "Already in %s", name); tw_toast(t); return; }
	song s = add_song; s.title = add_title; s.artist = add_artist;
	json_object_array_add(l, song_json(&s)); pl_save();
	char t[200]; snprintf(t, sizeof t, "Added to %s", name); tw_toast(t);
}
static void remove_from(const char *name, const char *id) {
	json_object *l; if (!json_object_object_get_ex(playlists, name, &l)) return;
	json_object *n = json_object_new_array();
	for (size_t i = 0; i < json_object_array_length(l); i++) { json_object *o = json_object_array_get_idx(l, i); if (strcmp(js(o, "id"), id)) json_object_array_add(n, json_object_get(o)); }
	json_object_object_add(playlists, name, n); pl_save();
}

/* ------------------------------------------------------------------ saving a song to the tablet */
typedef struct { song s; char title[300], artist[300], name[200], err[120]; bool ok; } djob;
static void dl_work(void *d) {
	djob *j = d; char url[4096];
	if (!yt_audio_url(j->s.id, url, sizeof url)) { snprintf(j->err, sizeof j->err, "Cannot save this song right now"); return; }
	char tmp[PATH_MAX + 220], dst[PATH_MAX + 220];
	snprintf(tmp, sizeof tmp, "%s/.%s.part", save_dir, j->name); snprintf(dst, sizeof dst, "%s/%s", save_dir, j->name);
	if (tw_download(url, tmp, NULL, NULL) && !rename(tmp, dst)) j->ok = true;
	else { unlink(tmp); snprintf(j->err, sizeof j->err, "Saving failed"); }
}
static void dl_done(void *d) {
	djob *j = d;
	if (j->ok) {
		json_object *idx = jload("saved.json", json_type_object); j->s.title = j->title; j->s.artist = j->artist;
		json_object_object_add(idx, j->name, song_json(&j->s)); jsave("saved.json", idx); json_object_put(idx);
		tw_toast("Saved to Music > Music Hub");
	} else tw_toast(j->err);
	free(j);
}
static void download(const song *s) {
	mkdir(save_dir, 0755);
	djob *j = calloc(1, sizeof *j); j->s = *s; j->s.img = NULL; j->s.file = NULL;
	snprintf(j->title, sizeof j->title, "%s", s->title); snprintf(j->artist, sizeof j->artist, "%s", s->artist);
	char n[300]; snprintf(n, sizeof n, "%s%s%s", s->artist, s->artist[0] ? " - " : "", s->title);
	size_t o = 0; for (char *c = n; *c && o < 90; c++) if (!strchr("/\\:*?\"<>|", *c)) j->name[o++] = *c;
	snprintf(j->name + o, sizeof j->name - o, ".m4a");
	char t[300]; snprintf(t, sizeof t, "Saving \"%s\"...", s->title); tw_toast(t);
	tw_thread(dl_work, dl_done, j);
}

/* ------------------------------------------------------------------ drawing */
static void section(cairo_t *cr, double x, double y, double w, const char *icon, const char *title) {
	double tx = x + 14;
	if (icon && tw_pic_fit(cr, icon, tw_r(tx, y + 8, 26, 26))) tx += 34;
	tw_text(cr, title, tw_r(tx, y, w - tx, 42), 17, 0xffffff, TW_MIDDLE);
}
static bool small_btn(cairo_t *cr, int id, tw_rect r, const char *pic) {
	bool t = tw_tap(id, r);
	if (tw_held(id, r)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); }
	tw_pic_fit(cr, pic, tw_r(r.x + (r.w - 32) / 2, r.y + (r.h - 32) / 2, 32, 32));
	return t;
}
/* a song list: Play all, then the rows; returns the height used */
static double track_list(cairo_t *cr, slist *l, double x, double y, double w, double clip_y, double clip_h, const char *playlist, int idbase) {
	double y0 = y;
	if (!l->n) { tw_text(cr, "No songs", tw_r(x, y + 20, w, 30), 17, 0xe8e8e8, TW_CENTER); return 70; }
	char t[60]; snprintf(t, sizeof t, "Play all (%d)", l->n);
	tw_rect ap = tw_r(x + 10, y + 2, tw_text_w(t, 14, 0) + 52, 38);
	if (tw_held(tw_id("all", idbase), ap)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(cr, ap.x, ap.y, ap.w, ap.h); cairo_fill(cr); }
	tw_pic_fit(cr, MH "musichub_btn_allplay", tw_r(ap.x + 4, ap.y + 4, 30, 30));
	tw_text(cr, t, tw_r(ap.x + 40, ap.y, ap.w - 40, ap.h), 14, 0xf2f2f2, TW_MIDDLE);
	if (tw_tap(tw_id("all", idbase), ap)) play_list(l, 0);
	y += 42;
	double rh = 62;
	for (int i = 0; i < l->n; i++, y += rh) {
		if (y + rh < clip_y || y > clip_y + clip_h) continue;
		song *s = &l->s[i]; int nb = playlist ? 3 : 2; double bw = 48;
		tw_rect row = tw_r(x, y, w - nb * bw - 8, rh);
		int id = tw_id("row", idbase * 1000 + i);
		if (tw_held(id, row)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.15); cairo_rectangle(cr, x, y, w, rh); cairo_fill(cr); }
		bool playing = cur() && !strcmp(cur()->id, s->id);
		char n[8]; snprintf(n, sizeof n, "%d", i + 1);
		tw_text(cr, n, tw_r(x + 6, y, 30, rh), 12, playing ? 0x33b5e5 : 0x9aa3ab, TW_MIDDLE | TW_RIGHT);
		art(cr, s, tw_r(x + 46, y + 7, 48, 48));
		char ln[16] = ""; if (s->len) tw_fmt_time(ln, sizeof ln, s->len);
		double tx = x + 106, tw = row.w - 106 - 60;
		tw_text(cr, s->title, tw_r(tx, y + 10, tw, 22), 14, playing ? 0x33b5e5 : 0xf2f2f2, 0);
		tw_text(cr, s->artist, tw_r(tx, y + 32, tw, 20), 12, 0x9aa3ab, 0);
		tw_text(cr, ln, tw_r(x + row.w - 60, y, 54, rh), 12, 0x9aa3ab, TW_MIDDLE | TW_RIGHT);
		if (tw_tap(id, row)) play_list(l, i);
		double bx = x + w - nb * bw;
		if (small_btn(cr, tw_id("plus", idbase * 1000 + i), tw_r(bx, y + 7, bw, 48), MH "musichub_btn_plus")) {
			add_song = *s; snprintf(add_title, sizeof add_title, "%s", s->title); snprintf(add_artist, sizeof add_artist, "%s", s->artist); add_open = true;
		}
		if (small_btn(cr, tw_id("dl", idbase * 1000 + i), tw_r(bx + bw, y + 7, bw, 48), MH "musichub_btn_download_normal")) {
			if (s->file) tw_toast("This song is already on the tablet"); else download(s);
		}
		if (playlist && small_btn(cr, tw_id("minus", idbase * 1000 + i), tw_r(bx + 2 * bw, y + 7, bw, 48), MH "musichub_btn_minus")) {
			remove_from(playlist, s->id); page *p = top(); sl_free(&p->a); gen++; load_playlist(p); tw_redraw(); return y - y0;
		}
		tw_fill_rect(cr, tw_r(x + 10, y + rh - 1, w - 20, 1), 0x3b4046);
	}
	return y - y0;
}
static double grid(cairo_t *cr, slist *l, double x, double y, double w, double clip_y, double clip_h) {
	int per = (int)fmax(3, floor((w - 20) / 144)); double cw = (w - 20) / per, ch = 160;
	int n = l->n < 12 ? l->n : 12;
	for (int i = 0; i < n; i++) {
		double cx = x + 10 + (i % per) * cw, cy = y + (i / per) * ch;
		if (cy + ch < clip_y || cy > clip_y + clip_h) continue;
		song *s = &l->s[i]; tw_rect c = tw_r(cx, cy, cw, ch); int id = tw_id("tile", i);
		tw_rect a = tw_r(cx + (cw - 112) / 2, cy + 4, 112, 112);
		art(cr, s, a);
		tw_pic_fill(cr, MH "musichub_frame_s", tw_r(a.x - 2, a.y - 2, 116, 116));
		if (tw_held(id, c)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(cr, a.x, a.y, a.w, a.h); cairo_fill(cr); }
		tw_text(cr, s->title, tw_r(a.x, cy + 120, 112 + (cw - 112) / 2, 18), 13, 0xf2f2f2, 0);
		tw_text(cr, s->artist, tw_r(a.x, cy + 138, 112 + (cw - 112) / 2, 16), 11, 0x9aa3ab, 0);
		if (tw_tap(id, c)) play_list(l, i);
	}
	return ((n + per - 1) / per) * ch;
}
static void body_bg(cairo_t *cr, tw_rect r) {
	cairo_pattern_t *p = cairo_pattern_create_linear(0, r.y, 0, r.y + r.h);
	cairo_pattern_add_color_stop_rgb(p, 0, 0x4a / 255.0, 0x4d / 255.0, 0x51 / 255.0); cairo_pattern_add_color_stop_rgb(p, 1, 0x2c / 255.0, 0x2e / 255.0, 0x31 / 255.0);
	cairo_set_source(cr, p); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); cairo_pattern_destroy(p);
}
static void message(cairo_t *cr, tw_rect r, const char *m, bool spin) {
	if (spin) { tw_spinner(cr, r.x + r.w / 2, r.y + 120, 40); tw_text(cr, m, tw_r(r.x + 20, r.y + 150, r.w - 40, 30), 18, 0xe8e8e8, TW_CENTER); }
	else tw_text(cr, m, tw_r(r.x + 40, r.y + 110, r.w - 80, 80), 18, 0xe8e8e8, TW_CENTER | TW_WRAP);
}
static bool skip90;
static void disclaimer(cairo_t *cr, tw_rect r) {
	double x = r.x + 24, y = r.y + 18, w = r.w - 48;
	tw_pic_fit(cr, MH "home_ic_music_hub", tw_r(x, y, 36, 36));
	tw_text(cr, "Disclaimer", tw_r(x + 46, y, w, 36), 18, 0xffffff, TW_MIDDLE);
	y += 52;
	y += tw_text(cr, "Music Hub plays music published on YouTube, through public servers run by volunteers. TouchWiz Next does not own or check this music "
		"and cannot promise that a song or a server will stay available. Songs you save are for your own listening. Respect the rights of the artists in your country.",
		tw_r(x, y, w, 300), 17, 0xe8e8e8, TW_WRAP) + 16;
	tw_check(tw_id("skip", 0), cr, tw_r(x, y, 40, 40), &skip90);
	tw_text(cr, "Skip this message for 90 days", tw_r(x + 48, y, w - 48, 40), 16, 0xffffff, TW_MIDDLE);
	if (tw_tap(tw_id("skipt", 0), tw_r(x + 48, y, 300, 40))) skip90 = !skip90;
	y += 60;
	if (tw_button(tw_id("confirm", 0), cr, tw_r(r.x + r.w / 2 - 160, y, 320, 48), "Confirm")) {
		if (skip90) { json_object *st = jload("state.json", json_type_object); json_object_object_add(st, "disclaimer", json_object_new_double((double)time(NULL))); jsave("state.json", st); json_object_put(st); }
		show_tab(0);
	}
}
static void body(cairo_t *cr, tw_rect r) {
	body_bg(cr, r);
	page *p = top(); if (!p) return;
	if (p->kind == PG_DISC) { disclaimer(cr, r); return; }
	if (p->loading) { message(cr, r, "Loading...", true); return; }
	if (p->err[0] && !p->a.n && !p->b.n) {
		char m[400]; snprintf(m, sizeof m, p->kind == PG_FEAT ? "Cannot reach the music servers (%s). Check the Wi-Fi connection." : "Nothing found (%s).", p->err);
		message(cr, r, m, false); return;
	}
	/* content height: drawn once off-screen to measure is costly; estimates are enough for the scroll */
	double rows = 62, est = 20;
	if (p->kind == PG_FEAT) { int per = (int)fmax(3, floor((r.w - 20) / 144)); est += 42 + ((p->a.n < 12 ? p->a.n : 12) + per - 1) / per * 160 + 42 + 42 + p->b.n * rows; }
	else if (p->kind == PG_GENRES) { int cols = r.w > 800 ? 4 : r.w > 500 ? 3 : 2; est += (NGEN + cols - 1) / cols * 74 + 20; }
	else if (p->kind == PG_PLISTS) est += 42 + (json_object_object_length(playlists) + 1) * 64 + 220;
	else if (p->kind == PG_MINE) est += 42 + 42 + (p->a.n ? p->a.n * rows : 70) + 42 + 42 + (p->b.n ? p->b.n * rows : 70);
	else est += 42 + 42 + (p->a.n ? p->a.n * rows : 70);
	double off = tw_scroll_begin(cr, tw_id("body", ns), r, est);
	double y = r.y + 4 - off, x = r.x, w = r.w;
	switch (p->kind) {
	case PG_FEAT:
		section(cr, x, y, w, MH "musichub_icon_new_release", "New releases"); y += 42;
		y += grid(cr, &p->a, x, y, w, r.y, r.h);
		section(cr, x, y, w, MH "musichub_icon_top_tracks", "Top tracks"); y += 42;
		track_list(cr, &p->b, x, y, w, r.y, r.h, NULL, 1);
		break;
	case PG_GENRES: {
		int cols = r.w > 800 ? 4 : r.w > 500 ? 3 : 2; double gw = (w - 32 - (cols - 1) * 10) / cols;
		for (int i = 0; i < NGEN; i++) {
			tw_rect b = tw_r(x + 16 + (i % cols) * (gw + 10), y + 16 + (i / cols) * 74, gw, 64); int id = tw_id("genre", i);
			if (!tw_9(cr, tw_held(id, b) ? MH "musichub_btn_tab_press" : MH "musichub_btn_tab", b)) tw_fill_rect(cr, b, tw_held(id, b) ? 0x115a8a : 0x3a4047);
			tw_text(cr, GENRES[i][0], b, 17, 0xffffff, TW_CENTER | TW_MIDDLE);
			if (tw_tap(id, b)) { page *np = push(PG_LIST, GENRES[i][0], false); fetch(np, GENRES[i][1], NULL); }
		}
		break; }
	case PG_PLISTS: {
		section(cr, x, y, w - 60, NULL, "My playlists");
		if (small_btn(cr, tw_id("newpl", 0), tw_r(x + w - 60, y, 48, 42), MH "musichub_btn_plus")) { name_then_add = false; snprintf(new_name, sizeof new_name, "Playlist %d", json_object_object_length(playlists) + 1); name_open = true; }
		y += 42;
		if (!json_object_object_length(playlists)) { tw_pic_fit(cr, MH "musichub_noplaylist", tw_r(x + w / 2 - 100, y + 30, 200, 200)); break; }
		int i = 0;
		json_object_object_foreach(playlists, name, items) {
			tw_rect row = tw_r(x, y, w, 64); int id = tw_id("pl", i++);
			if (tw_row(id, cr, row)) { page *np = push(PG_PLAYLIST, name, false); load_playlist(np); }
			tw_pic_fit(cr, MH "ic_menu_playlist", tw_r(x + 16, y + 14, 36, 36));
			tw_text(cr, name, tw_r(x + 64, y, w - 200, 64), 16, 0xf2f2f2, TW_MIDDLE);
			char c[40]; int n = json_object_is_type(items, json_type_array) ? (int)json_object_array_length(items) : 0; snprintf(c, sizeof c, "%d song%s", n, n == 1 ? "" : "s");
			tw_text(cr, c, tw_r(x + w - 130, y, 110, 64), 12, 0x9aa3ab, TW_MIDDLE | TW_RIGHT);
			y += 64;
		}
		break; }
	case PG_MINE:
		section(cr, x, y, w, MH "musichub_btn_download_normal", "Saved on this tablet"); y += 42;
		y += track_list(cr, &p->a, x, y, w, r.y, r.h, NULL, 2);
		section(cr, x, y, w, MH "ic_menu_playlist", "Recently played"); y += 42;
		track_list(cr, &p->b, x, y, w, r.y, r.h, NULL, 3);
		break;
	case PG_LIST: case PG_PLAYLIST:
		section(cr, x, y, w - 60, NULL, p->title);
		if (p->kind == PG_PLAYLIST && strcmp(p->title, "Favourites") && small_btn(cr, tw_id("delpl", 0), tw_r(x + w - 60, y, 48, 42), MH "ic_menu_delete")) del_open = true;
		y += 42;
		track_list(cr, &p->a, x, y, w, r.y, r.h, p->kind == PG_PLAYLIST ? p->title : NULL, 4);
		break;
	}
	tw_scroll_end(cr);
}
static bool search_open; static char search_q[200];
static void action_bar(cairo_t *cr, int w) {
	tw_rect r = tw_r(0, 0, w, TW_AB_H);
	tw_fill_rect(cr, r, 0x33373c);
	tw_pic_fill(cr, MH "tw_ab_transparent_dark_holo", r);
	double x = 4;
	bool back = ns > 1;
	tw_rect hb = tw_r(0, 0, back ? 72 : 56, TW_AB_H);
	if (back) { tw_pic_fit(cr, "ics-framework/ic_ab_back_holo_dark", tw_r(4, 16, 20, 24)); x = 22; }
	if (tw_held(tw_id("home", 0), hb)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(cr, hb.x, hb.y, hb.w, hb.h); cairo_fill(cr); }
	tw_pic_fit(cr, MH "home_ic_music_hub", tw_r(x + 4, 8, 40, 40));
	if (tw_tap(tw_id("home", 0), hb) && back) pop();
	x = hb.w + 6;
	bool narrow = w < 700;
	if (!search_open || !narrow)
		for (int i = 0; i < 4; i++) {
			double tw_ = narrow ? (w - x - 60) / 4 : tw_text_w(TABS[i], 18, 0) + 44;
			tw_rect t = tw_r(x, 0, tw_, TW_AB_H); int id = tw_id("tab", i);
			if (i) tw_fill_rect(cr, tw_r(x, 16, 1, TW_AB_H - 32), 0x4a5058);
			if (tw_tap(id, t) && top() && top()->kind != PG_DISC) show_tab(i);
			bool on = tab == i && top() && top()->kind != PG_DISC;
			if (on) tw_fill_rect(cr, tw_r(t.x, TW_AB_H - 4, t.w, 4), 0x33b5e5);
			tw_text(cr, TABS[i], t, narrow ? 15 : 18, on ? 0xffffff : 0xb9c0c7, TW_CENTER | TW_MIDDLE);
			x += tw_;
		}
	tw_rect sb = tw_r(w - 56, 0, 56, TW_AB_H);
	if (search_open) {
		double ex = narrow ? hb.w + 6 : x + 10, ew = w - 56 - ex - 6;
		tw_fill_rect(cr, tw_r(ex, 10, ew, 36), 0x22262a);
		if (tw_entry(tw_id("search", 0), tw_r(ex + 6, 10, ew - 12, 36), search_q, sizeof search_q, "Songs, artists", 16) && search_q[0]) {
			char t[260]; snprintf(t, sizeof t, "Search: %s", search_q);
			page *np = push(PG_LIST, t, false); fetch(np, search_q, NULL); search_open = false; tw_focus(0); tw_keyboard_show(false);
		}
	}
	if (small_btn(cr, tw_id("sbtn", 0), sb, MH "tw_ic_search_holo_dark")) {
		search_open = !search_open;
		if (search_open) { tw_focus(tw_id("search", 0)); tw_keyboard_show(true); } else { tw_focus(0); tw_keyboard_show(false); }
	}
}
static void mini(cairo_t *cr, int w, int h) {
	tw_rect r = tw_r(0, h - MINI_H, w, MINI_H);
	tw_fill_rect(cr, r, 0x1c1e21);   /* the picture is partly see-through */
	tw_pic_fill(cr, MH "music_mini_bg", r);
	song *s = cur();
	art(cr, s, tw_r(12, r.y + 9, 60, 60));
	double bw = 56, right = 2 * 52, ctl = 3 * bw;
	double tx = 84, tw = w - tx - ctl - right - 24;
	const char *t1 = s ? s->title : "Music Hub", *t2 = P.msg[0] ? P.msg : s ? (P.loading ? "Loading..." : s->artist) : "Choose a song";
	tw_text(cr, t1, tw_r(tx, r.y + 12, tw, 22), 15, 0xffffff, 0);
	tw_text(cr, t2, tw_r(tx, r.y + 34, tw, 20), 12, 0xaeb6bd, 0);
	tw_rect pr = tw_r(tx, r.y + 60, tw, 5);
	if (!tw_9(cr, MH "music_mini_progress_bg", pr)) tw_fill_rect(cr, pr, 0x50565c);
	double f = P.v && tw_video_len(P.v) > 0 ? fmin(1, tw_video_pos(P.v) / tw_video_len(P.v)) : 0;
	if (f > 0.01 && !tw_9(cr, MH "music_mini_progress_bar", tw_r(pr.x, pr.y, pr.w * f, pr.h))) tw_fill_rect(cr, tw_r(pr.x, pr.y, pr.w * f, pr.h), 0x33b5e5);
	double t; if (P.v && tw_track(tw_id("seek", 0), tw_r(pr.x, pr.y - 12, pr.w, 30), &t) && tw_video_len(P.v) > 0) tw_video_seek(P.v, t * tw_video_len(P.v));
	double bx = tx + tw + 12;
	bool playing = P.v && tw_video_playing(P.v);
	const char *pics[3] = { MH "music_mini_btn_rw", playing ? MH "music_mini_btn_pause" : MH "music_mini_btn_play", MH "music_mini_btn_fw" };
	const char *pr_[3] = { MH "music_mini_btn_rw_press", playing ? MH "music_mini_btn_pause_press" : MH "music_mini_btn_play_press", MH "music_mini_btn_fw_press" };
	for (int i = 0; i < 3; i++) {
		tw_rect b = tw_r(bx + i * bw, r.y + 11, bw, 56); int id = tw_id("mini", i);
		tw_pic_fit(cr, tw_held(id, b) ? pr_[i] : pics[i], b);
		if (tw_tap(id, b)) { if (i == 0) prev(); else if (i == 1) toggle(); else next(false); }
	}
	bx += ctl + 8;
	const char *rp[3] = { MH "music_repeat_none_normal", MH "music_repeat_1_normal", MH "music_repeat_all_normal" };
	tw_rect sh = tw_r(bx, r.y + 13, 52, 52), rpr = tw_r(bx + 52, r.y + 13, 52, 52);
	tw_pic_fit(cr, P.shuffle ? MH "music_shuffle_on_normal" : MH "music_shuffle_off_normal", sh);
	tw_pic_fit(cr, rp[P.repeat], rpr);
	if (tw_tap(tw_id("shuf", 0), sh)) P.shuffle = !P.shuffle;
	if (tw_tap(tw_id("rep", 0), rpr)) P.repeat = (P.repeat + 1) % 3;
}
static void frame(cairo_t *cr, int w, int h) {
	body(cr, tw_r(0, TW_AB_H, w, h - TW_AB_H - MINI_H));
	action_bar(cr, w);
	mini(cr, w, h);
	if (add_open) {
		const char *names[64]; int n = 0;
		json_object_object_foreach(playlists, name, v) { (void)v; if (n < 63) names[n++] = name; }
		names[n++] = "New playlist...";
		int c = tw_dialog_list(cr, &add_open, "Add to playlist", names, n, -3);
		if (c >= 0 && c == n - 1) { name_then_add = true; snprintf(new_name, sizeof new_name, "Playlist %d", json_object_object_length(playlists) + 1); name_open = true; }
		else if (c >= 0) add_to(names[c]);
	}
	if (name_open) {
		tw_layer_push(tw_r(0, 0, w, h));
		cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
		double dw = fmin(440, w - 40), dh = 190, dx = (w - dw) / 2, dy = fmax(20, h / 2 - dh - 20);
		if (!tw_9(cr, "ics-framework/dialog_full_holo_dark", tw_r(dx - 12, dy - 12, dw + 24, dh + 24))) tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0x282b2e);
		tw_text(cr, "New playlist", tw_r(dx + 20, dy, dw - 40, 56), 20, 0x33b5e5, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(dx, dy + 56, dw, 2), 0x33b5e5);
		tw_fill_rect(cr, tw_r(dx + 20, dy + 106, dw - 40, 2), 0x33b5e5);
		bool enter = tw_entry(tw_id("plname", 0), tw_r(dx + 20, dy + 68, dw - 40, 38), new_name, sizeof new_name, "Name", 17);
		if (tw_focused() != tw_id("plname", 0)) { tw_focus(tw_id("plname", 0)); tw_keyboard_show(true); }
		bool ok = tw_button(tw_id("plok", 0), cr, tw_r(dx + dw / 2, dy + dh - 56, dw / 2 - 10, 46), "Done") || enter;
		bool cancel = tw_button(tw_id("plcancel", 0), cr, tw_r(dx + 10, dy + dh - 56, dw / 2 - 10, 46), "Cancel");
		tw_layer_pop();
		if ((ok || cancel)) { name_open = false; tw_focus(0); tw_keyboard_show(false); }
		if (ok && new_name[0]) {
			json_object *l; if (!json_object_object_get_ex(playlists, new_name, &l)) { json_object_object_add(playlists, new_name, json_object_new_array()); pl_save(); }
			if (name_then_add) add_to(new_name);
			tw_redraw();
		}
	}
	if (del_open && top()) {
		char m[300]; snprintf(m, sizeof m, "Delete the playlist \"%s\"?", top()->title);
		const char *b[] = { "Cancel", "Delete" };
		if (tw_dialog(cr, &del_open, "Delete playlist", m, b, 2) == 1) { json_object_object_del(playlists, top()->title); pl_save(); pop(); }
	}
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (name_open) { name_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (add_open || del_open) { add_open = del_open = false; return true; }
	if (search_open) { search_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (ns > 1) { pop(); return true; }
	return false;
}
static bool on_close(void) { if (P.v) { tw_video_free(P.v); P.v = NULL; } return true; }

int main(int argc, char **argv) {
	const char *home = getenv("HOME") ? getenv("HOME") : "/tmp";
	snprintf(data_dir, sizeof data_dir, "%s/.local/share/goya-musichub", home);
	char t[PATH_MAX + 20]; snprintf(t, sizeof t, "mkdir -p '%s'", data_dir); if (system(t)) {}
	snprintf(save_dir, sizeof save_dir, "%s/Music/Music Hub", home);
	if (!tw_init(argc, argv, "goya-musichub", "Music Hub")) return 1;
	srand((unsigned)time(NULL));
	playlists = jload("playlists.json", json_type_object);
	if (!json_object_object_length(playlists)) json_object_object_add(playlists, "Favourites", json_object_new_array());
	P.pos = -1;
	srv_init();
	tw_on_back(on_back); tw_on_close(on_close);
	tw_timer(500, true, tick, NULL);
	json_object *st = jload("state.json", json_type_object), *v;
	double seen = json_object_object_get_ex(st, "disclaimer", &v) ? json_object_get_double(v) : 0;
	json_object_put(st);
	if (time(NULL) - seen > 90 * 86400) push(PG_DISC, "Disclaimer", true); else show_tab(0);
	tw_run(frame);
	if (P.v) tw_video_free(P.v);
	return 0;
}
