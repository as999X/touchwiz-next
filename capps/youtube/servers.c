/* TabWizDE YouTube: servers, feeds, video info, streams.
 * The server LISTS come from notPipe.json (http://144.31.189.129/notPipe.json). The logic that checks and picks
 * servers is Goya's own (no notPipe code): a ranked pool per kind, a server is put aside only for connection errors
 * while the tablet itself is online, every stream is checked (its first bytes) before the player gets it. */
#define _GNU_SOURCE
#include "yt.h"
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LIST_URL "http://144.31.189.129/notPipe.json"

typedef struct { int kind; char url[256], proxy[256]; double rtt, ok_t, dead_until, won_t; int fails; bool probed; } srv;   /* won_t: last real answer (feed, info, stream) */
static srv P[256]; static int NP;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static double fetched_t; static char status_s[200] = "Finding servers…"; static bool ready, refreshing;

static double now_s(void) { return (double)time(NULL); }
static const char *region(void) {
	static char r[8]; if (r[0]) return r;
	const char *e = getenv("GOYA_YT_REGION"); if (e && strlen(e) == 2) { snprintf(r, sizeof r, "%s", e); return r; }
	const char *c = tw_cfg("yt_region", ""); if (strlen(c) == 2) { snprintf(r, sizeof r, "%s", c); return r; }
	const char *l = getenv("LANG"); if (l && strlen(l) >= 5 && l[2] == '_') { r[0] = l[3]; r[1] = l[4]; r[2] = 0; return r; }
	snprintf(r, sizeof r, "US"); return r;
}
void yt_list_free(yt_list *l) {
	for (int i = 0; i < l->n; i++) { free(l->v[i].title); free(l->v[i].author); free(l->v[i].when); if (l->v[i].img) cairo_surface_destroy(l->v[i].img); }
	free(l->v); memset(l, 0, sizeof *l);
}
void yt_list_add(yt_list *l, yt_vid *v) {
	if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->v = realloc(l->v, l->cap * sizeof *l->v); }
	l->v[l->n++] = *v;
}

/* ------------------------------------------------------------------ pool, cache file */
static char cache_path[600];
static void save_cache(void) {
	json_object *o = json_object_new_object(), *a = json_object_new_array();
	pthread_mutex_lock(&mx);
	json_object_object_add(o, "fetched", json_object_new_double(fetched_t));
	for (int i = 0; i < NP; i++) {
		json_object *s = json_object_new_object();
		json_object_object_add(s, "k", json_object_new_int(P[i].kind));
		json_object_object_add(s, "u", json_object_new_string(P[i].url));
		json_object_object_add(s, "p", json_object_new_string(P[i].proxy));
		json_object_object_add(s, "rtt", json_object_new_double(P[i].rtt));
		json_object_object_add(s, "ok", json_object_new_double(P[i].ok_t));
		json_object_object_add(s, "dead", json_object_new_double(P[i].dead_until));
		json_object_object_add(s, "f", json_object_new_int(P[i].fails));
		json_object_object_add(s, "w", json_object_new_double(P[i].won_t));
		json_object_array_add(a, s);
	}
	pthread_mutex_unlock(&mx);
	json_object_object_add(o, "servers", a);
	const char *txt = json_object_to_json_string(o);
	tw_write_file(cache_path, txt, strlen(txt));
	json_object_put(o);
}
static void load_cache(void) {
	char *t = tw_read_file(cache_path, NULL); if (!t) return;
	json_object *o = json_tokener_parse(t); free(t); if (!o) return;
	json_object *a, *v;
	if (json_object_object_get_ex(o, "fetched", &v)) fetched_t = json_object_get_double(v);
	if (json_object_object_get_ex(o, "servers", &a) && json_object_is_type(a, json_type_array))
		for (size_t i = 0; i < json_object_array_length(a) && NP < 256; i++) {
			json_object *s = json_object_array_get_idx(a, i); srv x = { 0 };
			if (json_object_object_get_ex(s, "k", &v)) x.kind = json_object_get_int(v);
			if (json_object_object_get_ex(s, "u", &v)) snprintf(x.url, sizeof x.url, "%s", json_object_get_string(v));
			if (json_object_object_get_ex(s, "p", &v)) snprintf(x.proxy, sizeof x.proxy, "%s", json_object_get_string(v));
			if (json_object_object_get_ex(s, "rtt", &v)) x.rtt = json_object_get_double(v);
			if (json_object_object_get_ex(s, "ok", &v)) x.ok_t = json_object_get_double(v);
			if (json_object_object_get_ex(s, "dead", &v)) x.dead_until = json_object_get_double(v);
			if (json_object_object_get_ex(s, "f", &v)) x.fails = json_object_get_int(v);
			if (json_object_object_get_ex(s, "w", &v)) x.won_t = json_object_get_double(v);
			x.probed = x.ok_t > 0 || x.dead_until > 0;
			if (x.url[0]) P[NP++] = x;
		}
	json_object_put(o);
}
static bool usable(const srv *s) { return s->probed && s->dead_until < now_s() && s->ok_t > 0; }
int srv_alive(int kind) { int n = 0; pthread_mutex_lock(&mx); for (int i = 0; i < NP; i++) if (P[i].kind == kind && usable(&P[i])) n++; pthread_mutex_unlock(&mx); return n; }
const char *srv_status(void) { return status_s; }
bool srv_ready(void) { return ready; }

/* the usable servers of a kind, best first (fewest recent failures, then fastest) */
static int cmp_srv(const void *a, const void *b) {
	const srv *x = a, *y = b;
	if (x->fails != y->fails) return x->fails - y->fails;
	/* the server that answered last is asked first (less waiting); then the fastest */
	if (x->won_t != y->won_t) return x->won_t > y->won_t ? -1 : 1;
	return x->rtt < y->rtt ? -1 : x->rtt > y->rtt;
}
static int pick(int kind, srv *out, int max) {
	/* all usable ones into a local list first: the caller's array holds only max (it overflowed with many servers) */
	srv *all = malloc(256 * sizeof *all); int n = 0;
	if (!all) return 0;
	pthread_mutex_lock(&mx);
	for (int i = 0; i < NP && n < 256; i++) if (P[i].kind == kind && usable(&P[i])) all[n++] = P[i];
	pthread_mutex_unlock(&mx);
	if ((n) > 0) qsort(all, n, sizeof *all, cmp_srv);
	if (n > max) n = max;
	memcpy(out, all, n * sizeof *all); free(all);
	return n;
}
static srv *find(const char *url) { for (int i = 0; i < NP; i++) if (!strcmp(P[i].url, url)) return &P[i]; return NULL; }
void yt_mark_good(const char *url) {
	pthread_mutex_lock(&mx); srv *s = find(url); bool save = false;
	if (s) { s->fails = 0; s->ok_t = now_s(); s->dead_until = 0; save = now_s() - s->won_t > 60; s->won_t = now_s(); }
	pthread_mutex_unlock(&mx);
	if (save) save_cache();   /* kept for the next start */
}
void yt_mark_bad(const char *url, bool conn) {
	/* only a connection error while the tablet itself is online puts a server aside (for 30 min) */
	bool online = tw_online();
	pthread_mutex_lock(&mx);
	srv *s = find(url);
	if (s) { if (conn && online) s->dead_until = now_s() + 1800; else s->fails++; }
	pthread_mutex_unlock(&mx);
}

/* the tablet has no clock battery: before the time is set from the internet it believes it is 1970 or the build
 * day, and every HTTPS check fails on the certificate dates. Then no server is put aside. */
static bool clock_wrong(void) { return now_s() < 1767225600; /* 2026-01-01 */ }

/* ------------------------------------------------------------------ probing */
static void probe_one(srv *s) {
	char u[600]; tw_resp *r = NULL; bool ok = false;
	if (s->kind == SRV_INV) {
		snprintf(u, sizeof u, "%s/api/v1/stats", s->url); r = tw_http_get_sync(u, 7);
		ok = r->status == 200 && strstr(r->body, "software");
		if (!ok && r->status != 0) { tw_resp_free(r); snprintf(u, sizeof u, "%s/api/v1/trending?region=%s", s->url, region()); r = tw_http_get_sync(u, 9); ok = r->status == 200 && r->body[0] == '['; }
	} else if (s->kind == SRV_PIPED) {
		snprintf(u, sizeof u, "%s/healthcheck", s->url); r = tw_http_get_sync(u, 7); ok = r->status == 200;
	} else {
		snprintf(u, sizeof u, "%s/", s->url); r = tw_http_get_sync(u, 7); ok = r->status == 200;
	}
	pthread_mutex_lock(&mx);
	s->probed = true;
	if (!ok && clock_wrong()) { s->probed = false; pthread_mutex_unlock(&mx); tw_resp_free(r); return; }
	if (ok) { s->rtt = r->secs; s->ok_t = now_s(); s->dead_until = 0; s->fails = 0; }
	else { s->ok_t = 0; s->dead_until = now_s() + (r->status == 0 ? 3600 : 1800); }
	pthread_mutex_unlock(&mx);
	tw_resp_free(r);
}
struct pjob { int from, step; };
static void *probe_thread(void *a) {
	struct pjob *j = a;
	for (int i = j->from; i < NP; i += j->step) probe_one(&P[i]);
	return NULL;
}
static void probe_all(void) {
	enum { NT = 10 }; pthread_t t[NT]; struct pjob j[NT];
	for (int i = 0; i < NT; i++) { j[i] = (struct pjob){ i, NT }; pthread_create(&t[i], NULL, probe_thread, &j[i]); }
	for (int i = 0; i < NT; i++) pthread_join(t[i], NULL);
}
static void add_srv(int kind, const char *url, const char *proxy) {
	char u[256]; snprintf(u, sizeof u, "%s", url); size_t n = strlen(u); while (n && (u[n - 1] == '/' || isspace((unsigned char)u[n - 1]))) u[--n] = 0;
	if (!n) return;
	srv *e = find(u);
	if (e) { e->kind = kind; if (proxy) snprintf(e->proxy, sizeof e->proxy, "%s", proxy); return; }
	if (NP < 256) { srv s = { .kind = kind }; snprintf(s.url, sizeof s.url, "%s", u); if (proxy) snprintf(s.proxy, sizeof s.proxy, "%s", proxy); P[NP++] = s; }
}
static void set_status(void) {
	int a = srv_alive(SRV_INV), b = srv_alive(SRV_PIPED), c = srv_alive(SRV_YT2009);
	snprintf(status_s, sizeof status_s, a + b + c ? "%d Invidious, %d Piped, %d yt2009 servers answer" : "No server answers right now", a, b, c);
}
static void refresh_work(void *d) {
	tw_resp *r = tw_http_get_sync(LIST_URL, 20);
	if (r->status == 200) {
		json_object *o = json_tokener_parse(r->body);
		if (o) {
			json_object *a;
			pthread_mutex_lock(&mx);
			if (json_object_object_get_ex(o, "invidious", &a) && json_object_is_type(a, json_type_array))
				for (size_t i = 0; i < json_object_array_length(a); i++) add_srv(SRV_INV, json_object_get_string(json_object_array_get_idx(a, i)), NULL);
			if (json_object_object_get_ex(o, "piped", &a) && json_object_is_type(a, json_type_array))
				for (size_t i = 0; i < json_object_array_length(a); i++) {
					char b[600]; snprintf(b, sizeof b, "%s", json_object_get_string(json_object_array_get_idx(a, i)));
					char *c = strchr(b, ','); if (c) *c++ = 0;
					add_srv(SRV_PIPED, b, c);
				}
			if (json_object_object_get_ex(o, "yt2009", &a) && json_object_is_type(a, json_type_array))
				for (size_t i = 0; i < json_object_array_length(a); i++) add_srv(SRV_YT2009, json_object_get_string(json_object_array_get_idx(a, i)), NULL);
			fetched_t = now_s();
			pthread_mutex_unlock(&mx);
			json_object_put(o);
		}
	} else tw_log("server list: %s %d %s", LIST_URL, r->status, r->err);
	tw_resp_free(r);
	snprintf(status_s, sizeof status_s, "Checking %d servers…", NP);
	probe_all();
	save_cache(); set_status();
	ready = true;
}
static void refresh_done(void *d) { refreshing = false; tw_redraw(); }
void srv_refresh_now(void) { if (refreshing) return; refreshing = true; tw_thread(refresh_work, refresh_done, NULL); }
void srv_init(void) {
	snprintf(cache_path, sizeof cache_path, "%s/yt-servers.json", tw_cache_dir());
	load_cache();
	int alive = srv_alive(SRV_INV) + srv_alive(SRV_PIPED);
	if (alive) { ready = true; set_status(); }
	if (!alive || now_s() - fetched_t > 6 * 3600) srv_refresh_now();
	/* old thumbnails: keep a week */
	char d[600]; snprintf(d, sizeof d, "%s/yt-thumbs", tw_cache_dir()); mkdir(d, 0755);
	DIR *dir = opendir(d);
	if (dir) { struct dirent *e; while ((e = readdir(dir))) { char p[1200]; struct stat st; snprintf(p, sizeof p, "%s/%s", d, e->d_name); if (e->d_name[0] != '.' && !stat(p, &st) && now_s() - st.st_mtime > 7 * 86400) unlink(p); } closedir(dir); }
}

/* ------------------------------------------------------------------ JSON helpers */
static const char *js(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_string(v) : ""; }
static long jl(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_int64(v) : 0; }
static void urlenc(const char *s, char *out, size_t n) {
	size_t o = 0;
	for (; *s && o + 4 < n; s++) {
		unsigned char c = *s;
		if (isalnum(c) || strchr("-_.~", c)) out[o++] = c; else o += snprintf(out + o, n - o, "%%%02X", c);
	}
	out[o] = 0;
}
static void vid_from_inv(json_object *v, const char *base, yt_list *out) {
	const char *type = js(v, "type"); if (type[0] && strcmp(type, "video") && strcmp(type, "shortVideo")) return;
	const char *id = js(v, "videoId"); if (strlen(id) != 11) return;
	yt_vid x = { 0 }; snprintf(x.id, sizeof x.id, "%s", id);
	x.title = strdup(js(v, "title")); x.author = strdup(js(v, "author")); x.when = strdup(js(v, "publishedText"));
	x.views = jl(v, "viewCount"); x.len = (int)jl(v, "lengthSeconds");
	snprintf(x.thumb, sizeof x.thumb, "%s/vi/%s/mqdefault.jpg", base, id);
	snprintf(x.srv, sizeof x.srv, "%s", base);
	yt_list_add(out, &x);
}
static void vid_from_piped(json_object *v, const char *api, yt_list *out) {
	const char *type = js(v, "type"); if (type[0] && strcmp(type, "stream")) return;
	const char *u = js(v, "url"), *p = strstr(u, "v="); if (!p || strlen(p + 2) < 11) return;
	yt_vid x = { 0 }; snprintf(x.id, sizeof x.id, "%.11s", p + 2);
	x.title = strdup(js(v, "title")); x.author = strdup(js(v, "uploaderName")); x.when = strdup(js(v, "uploadedDate"));
	x.views = jl(v, "views"); x.len = (int)jl(v, "duration");
	snprintf(x.thumb, sizeof x.thumb, "%s", js(v, "thumbnail"));
	snprintf(x.srv, sizeof x.srv, "%s", api);
	yt_list_add(out, &x);
}

/* ------------------------------------------------------------------ feeds */
bool yt_feed(const yt_query *q, yt_list *out, char *err, size_t errn) {
	srv inv[8], pip[4]; int ni = pick(SRV_INV, inv, 6), np = pick(SRV_PIPED, pip, 3);
	const char *cat = !strcmp(q->kind, "music") ? "Music" : !strcmp(q->kind, "gaming") ? "Gaming" : !strcmp(q->kind, "news") ? "News" : !strcmp(q->kind, "movies") ? "Movies" : NULL;
	char qe[800]; urlenc(q->q, qe, sizeof qe);
	snprintf(err, errn, ni + np ? "No server answered" : "No server answers right now");
	for (int i = 0; i < ni + np; i++) {
		bool isinv = i < ni; srv *s = isinv ? &inv[i] : &pip[i - ni];
		char u[1200];
		if (isinv) {
			if (!strcmp(q->kind, "search")) snprintf(u, sizeof u, "%s/api/v1/search?q=%s&type=video&page=%d%s", s->url, qe, q->page + 1, q->extra);
			else if (!strcmp(q->kind, "popular")) snprintf(u, sizeof u, "%s/api/v1/popular", s->url);
			else if (cat) snprintf(u, sizeof u, "%s/api/v1/trending?region=%s&type=%s", s->url, region(), cat);
			else snprintf(u, sizeof u, "%s/api/v1/trending?region=%s", s->url, region());
		} else {
			if (!strcmp(q->kind, "search")) snprintf(u, sizeof u, "%s/search?q=%s&filter=videos", s->url, qe);
			else snprintf(u, sizeof u, "%s/trending?region=%s", s->url, region());
		}
		tw_resp *r = tw_http_get_sync(u, 12);
		if (r->status == 200) {
			json_object *o = json_tokener_parse(r->body);
			json_object *arr = o;
			if (o && !isinv && json_object_is_type(o, json_type_object)) json_object_object_get_ex(o, "items", &arr);
			if (arr && json_object_is_type(arr, json_type_array)) {
				for (size_t k = 0; k < json_object_array_length(arr); k++) {
					json_object *v = json_object_array_get_idx(arr, k);
					if (isinv) vid_from_inv(v, s->url, out); else vid_from_piped(v, s->url, out);
				}
			}
			if (o) json_object_put(o);
			if (out->n) { yt_mark_good(s->url); tw_resp_free(r); return true; }
			/* "popular" is switched off on many servers: try trending there */
			if (isinv && !strcmp(q->kind, "popular")) {
				tw_resp_free(r); snprintf(u, sizeof u, "%s/api/v1/trending?region=%s", s->url, region()); r = tw_http_get_sync(u, 12);
				json_object *o2 = r->status == 200 ? json_tokener_parse(r->body) : NULL;
				if (o2 && json_object_is_type(o2, json_type_array)) for (size_t k = 0; k < json_object_array_length(o2); k++) vid_from_inv(json_object_array_get_idx(o2, k), s->url, out);
				if (o2) json_object_put(o2);
				if (out->n) { yt_mark_good(s->url); tw_resp_free(r); return true; }
			}
		}
		tw_log("feed %s on %s: HTTP %d %s", q->kind, s->url, r->status, r->err);
		yt_mark_bad(s->url, r->status == 0);
		snprintf(err, errn, "%s answered %d", s->url, r->status);
		tw_resp_free(r);
	}
	return false;
}

/* ------------------------------------------------------------------ video info */
void yt_info_free(yt_info *i) { free(i->title); free(i->author); free(i->desc); free(i->when); yt_list_free(&i->related); memset(i, 0, sizeof *i); }
static char *strip_html(const char *s) {
	char *o = malloc(strlen(s) + 1); size_t n = 0; bool tag = false;
	for (; *s; s++) {
		if (*s == '<') { if (!strncasecmp(s, "<br", 3)) o[n++] = '\n'; tag = true; continue; }
		if (*s == '>') { tag = false; continue; }
		if (tag) continue;
		if (!strncmp(s, "&amp;", 5)) { o[n++] = '&'; s += 4; } else if (!strncmp(s, "&quot;", 6)) { o[n++] = '"'; s += 5; }
		else if (!strncmp(s, "&#39;", 5)) { o[n++] = '\''; s += 4; } else if (!strncmp(s, "&lt;", 4)) { o[n++] = '<'; s += 3; } else if (!strncmp(s, "&gt;", 4)) { o[n++] = '>'; s += 3; }
		else o[n++] = *s;
	}
	o[n] = 0; return o;
}
bool yt_video_info(const char *id, yt_info *out, char *err, size_t errn) {
	srv inv[8], pip[4]; int ni = pick(SRV_INV, inv, 5), np = pick(SRV_PIPED, pip, 3);
	snprintf(out->id, sizeof out->id, "%s", id);
	snprintf(err, errn, "No server answered");
	for (int i = 0; i < ni + np; i++) {
		bool isinv = i < ni; srv *s = isinv ? &inv[i] : &pip[i - ni];
		char u[800];
		if (isinv) snprintf(u, sizeof u, "%s/api/v1/videos/%s", s->url, id); else snprintf(u, sizeof u, "%s/streams/%s", s->url, id);
		tw_resp *r = tw_http_get_sync(u, 15);
		json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL;
		if (o && json_object_is_type(o, json_type_object) && js(o, "title")[0]) {
			out->title = strdup(js(o, "title"));
			out->author = strdup(js(o, isinv ? "author" : "uploader"));
			out->views = jl(o, isinv ? "viewCount" : "views"); out->likes = jl(o, isinv ? "likeCount" : "likes");
			out->len = (int)jl(o, isinv ? "lengthSeconds" : "duration");
			out->when = strdup(js(o, isinv ? "publishedText" : "uploadDate"));
			out->desc = isinv ? strdup(js(o, "description")) : strip_html(js(o, "description"));
			snprintf(out->srv, sizeof out->srv, "%s", s->url); out->srv_kind = isinv ? SRV_INV : SRV_PIPED;
			json_object *rel;
			if (json_object_object_get_ex(o, isinv ? "recommendedVideos" : "relatedStreams", &rel) && json_object_is_type(rel, json_type_array))
				for (size_t k = 0; k < json_object_array_length(rel); k++) {
					json_object *v = json_object_array_get_idx(rel, k);
					if (isinv) vid_from_inv(v, s->url, &out->related); else vid_from_piped(v, s->url, &out->related);
				}
			json_object_put(o); tw_resp_free(r); yt_mark_good(s->url);
			return true;
		}
		if (o) json_object_put(o);
		tw_log("info %s on %s: HTTP %d %s", id, s->url, r->status, r->err);
		yt_mark_bad(s->url, r->status == 0);
		tw_resp_free(r);
	}
	return false;
}

/* ------------------------------------------------------------------ streams */
struct yt_streams {
	char id[16], meta[256]; bool hq; int len;
	int step;                    /* position in the plan */
	srv inv[8], pip[4], y9[4]; int ni, np, ny;
};
yt_streams *yt_streams_new(const char *id, const char *meta, bool hq, int len_s) {
	yt_streams *s = calloc(1, sizeof *s);
	snprintf(s->id, sizeof s->id, "%s", id); snprintf(s->meta, sizeof s->meta, "%s", meta ? meta : "");
	s->hq = hq && len_s < 3600; s->len = len_s;     /* more than an hour: 360p */
	s->ni = pick(SRV_INV, s->inv, 6); s->np = pick(SRV_PIPED, s->pip, 4); s->ny = pick(SRV_YT2009, s->y9, 3);
	/* the server that gave the video's information goes first */
	for (int i = 0; i < s->ni; i++) if (!strcmp(s->inv[i].url, s->meta) && i) { srv t = s->inv[i]; memmove(&s->inv[1], &s->inv[0], i * sizeof t); s->inv[0] = t; }
	return s;
}
void yt_streams_free(yt_streams *s) { free(s); }

static bool media_ok(tw_resp *r) {
	if (r->status != 200 && r->status != 206) return false;
	if (r->len < 64) return false;
	const char *c = r->ctype;
	if (!strncmp(c, "video/", 6) || !strncmp(c, "audio/", 6) || strstr(c, "octet-stream") || strstr(c, "mpegurl")) return true;
	/* some servers send no type: an MP4 starts with ....ftyp, WebM with 1A 45 DF A3, HLS with #EXTM3U */
	return (r->len > 8 && !memcmp(r->body + 4, "ftyp", 4)) || !memcmp(r->body, "\x1a\x45\xdf\xa3", 4) || !strncmp(r->body, "#EXTM3U", 7);
}
static bool check(const char *url, const char *srvurl) {
	tw_resp *r = tw_http_probe_sync(url, 12);
	bool ok = media_ok(r);
	tw_log("stream check %s: HTTP %d, %s, %zu bytes%s%s", url, r->status, r->ctype[0] ? r->ctype : "no type", r->len, r->err[0] ? ", " : "", r->err);
	if (srvurl) { if (ok) yt_mark_good(srvurl); else yt_mark_bad(srvurl, r->status == 0); }
	tw_resp_free(r);
	return ok;
}
/* HQ: H.264 video up to 480p + AAC sound from the server's own proxy (two streams, one clock in the player) */
static bool hq_pair(yt_streams *s, srv *v, char *video, size_t vn, char *audio, size_t an) {
	char u[600]; snprintf(u, sizeof u, "%s/api/v1/videos/%s?local=true", v->url, s->id);
	tw_resp *r = tw_http_get_sync(u, 15); bool ok = false;
	json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *ad;
	if (o && json_object_object_get_ex(o, "adaptiveFormats", &ad) && json_object_is_type(ad, json_type_array)) {
		const char *bv = NULL, *ba = NULL; int bh = 0;
		for (size_t i = 0; i < json_object_array_length(ad); i++) {
			json_object *f = json_object_array_get_idx(ad, i); const char *type = js(f, "type"), *url = js(f, "url");
			if (!url[0]) continue;
			int h = atoi(js(f, "resolution"));
			if (!strncmp(type, "video/mp4", 9) && strstr(type, "avc1") && h <= 480 && h > bh) { bh = h; bv = url; }
			if (!strncmp(type, "audio/mp4", 9) && (!ba || !strcmp(js(f, "itag"), "140"))) ba = url;
		}
		if (bv && ba && bh > 360) {
			snprintf(video, vn, "%s%s", bv[0] == '/' ? v->url : "", bv); snprintf(audio, an, "%s%s", ba[0] == '/' ? v->url : "", ba);
			ok = check(video, v->url) && check(audio, NULL);
		}
	}
	if (o) json_object_put(o);
	tw_resp_free(r);
	return ok;
}
static bool piped_stream(yt_streams *s, srv *p, char *video, size_t vn) {
	char u[600]; snprintf(u, sizeof u, "%s/streams/%s", p->url, s->id);
	tw_resp *r = tw_http_get_sync(u, 15); bool ok = false;
	json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *vs;
	if (o && json_object_object_get_ex(o, "videoStreams", &vs) && json_object_is_type(vs, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(vs) && !ok; i++) {
			json_object *f = json_object_array_get_idx(vs, i), *vo;
			bool only = json_object_object_get_ex(f, "videoOnly", &vo) && json_object_get_boolean(vo);
			if (only || !js(f, "url")[0]) continue;
			snprintf(video, vn, "%s", js(f, "url"));
			ok = check(video, p->url);
		}
		if (!ok && js(o, "hls")[0]) { snprintf(video, vn, "%s", js(o, "hls")); ok = check(video, p->url); }
	} else yt_mark_bad(p->url, r->status == 0);
	if (o) json_object_put(o);
	tw_resp_free(r);
	return ok;
}
static bool ytdlp(yt_streams *s, char *video, size_t vn) {
	if (access("/usr/bin/yt-dlp", X_OK) && access("/usr/local/bin/yt-dlp", X_OK)) return false;
	char cmd[400]; snprintf(cmd, sizeof cmd, "timeout 90 yt-dlp -g --no-warnings --socket-timeout 15 -f '18/best[height<=360][acodec!=none][vcodec!=none]' 'https://www.youtube.com/watch?v=%s' 2>/dev/null", s->id);
	FILE *f = popen(cmd, "r"); if (!f) return false;
	bool ok = false;
	if (fgets(video, vn, f)) { video[strcspn(video, "\r\n")] = 0; ok = !strncmp(video, "http", 4) && check(video, NULL); }
	pclose(f); return ok;
}
/* the plan: HQ pair (if asked), every Invidious (360p through its proxy), Piped (its proxy), yt2009, yt-dlp */
bool yt_streams_next(yt_streams *s, char *video, size_t vn, char *audio, size_t an, char *label, size_t ln) {
	audio[0] = 0;
	for (;;) {
		int st = s->step++;
		int base = 0;
		if (s->hq) { if (st == 0) { if (s->ni && hq_pair(s, &s->inv[0], video, vn, audio, an)) { snprintf(label, ln, "%s (480p)", s->inv[0].url); return true; } audio[0] = 0; continue; } base = 1; }
		int k = st - base;
		if (k < s->ni) {
			srv *v = &s->inv[k];
			snprintf(video, vn, "%s/latest_version?id=%s&itag=%s&local=true", v->url, s->id, s->hq ? "22" : "18");
			if (check(video, v->url)) { snprintf(label, ln, "%s", v->url); return true; }
			if (s->hq) { snprintf(video, vn, "%s/latest_version?id=%s&itag=18&local=true", v->url, s->id); if (check(video, v->url)) { snprintf(label, ln, "%s", v->url); return true; } }
			continue;
		}
		k -= s->ni;
		if (k < s->np) { if (piped_stream(s, &s->pip[k], video, vn)) { snprintf(label, ln, "%s", s->pip[k].url); return true; } continue; }
		k -= s->np;
		if (k < s->ny) {
			srv *y = &s->y9[k];
			snprintf(video, vn, "%s/get_video?video_id=%s&fmt=%s", y->url, s->id, s->hq ? "22" : "18");
			if (check(video, y->url)) { snprintf(label, ln, "%s", y->url); return true; }
			continue;
		}
		k -= s->ny;
		if (k == 0) { if (ytdlp(s, video, vn)) { snprintf(label, ln, "yt-dlp"); return true; } continue; }
		return false;
	}
}

/* ------------------------------------------------------------------ the sound only (Music Hub) */
bool yt_audio_url(const char *id, char *out, size_t n) {
	srv inv[6], pip[3]; int ni = pick(SRV_INV, inv, 5), np = pick(SRV_PIPED, pip, 3);
	for (int i = 0; i < ni; i++) {
		char u[600]; snprintf(u, sizeof u, "%s/api/v1/videos/%s?local=true&fields=adaptiveFormats", inv[i].url, id);
		tw_resp *r = tw_http_get_sync(u, 12);
		json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *ad; const char *best = NULL;
		if (o && json_object_object_get_ex(o, "adaptiveFormats", &ad) && json_object_is_type(ad, json_type_array))
			for (size_t k = 0; k < json_object_array_length(ad); k++) {
				json_object *f = json_object_array_get_idx(ad, k); const char *t = js(f, "type"), *url = js(f, "url");
				if (!url[0] || strncmp(t, "audio/", 6)) continue;
				if (!strcmp(js(f, "itag"), "140")) { best = url; break; }
				if (!best && strstr(t, "mp4")) best = url;
			}
		bool ok = false;
		if (best) { snprintf(out, n, "%s%s", best[0] == '/' ? inv[i].url : "", best); ok = check(out, inv[i].url); }
		if (o) json_object_put(o);
		if (!ok && r->status != 200) yt_mark_bad(inv[i].url, r->status == 0);
		tw_resp_free(r);
		if (ok) return true;
		/* the server's own redirect to the sound */
		snprintf(out, n, "%s/latest_version?id=%s&itag=140&local=true", inv[i].url, id);
		if (check(out, inv[i].url)) return true;
	}
	for (int i = 0; i < np; i++) {
		char u[600]; snprintf(u, sizeof u, "%s/streams/%s", pip[i].url, id);
		tw_resp *r = tw_http_get_sync(u, 15); bool ok = false;
		json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL, *as;
		if (o && json_object_object_get_ex(o, "audioStreams", &as) && json_object_is_type(as, json_type_array))
			for (size_t k = 0; k < json_object_array_length(as) && !ok; k++) {
				json_object *f = json_object_array_get_idx(as, k);
				if (!strstr(js(f, "mimeType"), "mp4") || !js(f, "url")[0]) continue;
				snprintf(out, n, "%s", js(f, "url")); ok = check(out, pip[i].url);
			}
		if (o) json_object_put(o);
		tw_resp_free(r);
		if (ok) return true;
	}
	return false;
}

/* ------------------------------------------------------------------ thumbnails */
cairo_surface_t *yt_thumb_load(const char *id, const char *url, int w, int h) {
	char p[700]; snprintf(p, sizeof p, "%s/yt-thumbs/%s.jpg", tw_cache_dir(), id);
	if (access(p, R_OK)) {
		char tries[4][700]; int nt = 0;
		if (url[0]) snprintf(tries[nt++], 700, "%s", url);
		srv inv[2]; int ni = pick(SRV_INV, inv, 2);
		for (int i = 0; i < ni; i++) snprintf(tries[nt++], 700, "%s/vi/%s/mqdefault.jpg", inv[i].url, id);
		snprintf(tries[nt++], 700, "https://i.ytimg.com/vi/%s/mqdefault.jpg", id);
		for (int i = 0; i < nt; i++) {
			tw_resp *r = tw_http_get_sync(tries[i], 12);
			bool ok = r->status == 200 && r->len > 500 && (unsigned char)r->body[0] == 0xff;
			if (ok) tw_write_file(p, r->body, r->len);
			tw_resp_free(r);
			if (ok) break;
		}
	}
	return tw_load(p, w, h);
}

/* goya-youtube --probe: the whole chain in a terminal (over ssh), no window */
int srv_probe_cli(bool refresh) {
	snprintf(cache_path, sizeof cache_path, "%s/yt-servers.json", tw_cache_dir());
	load_cache();
	printf("cached servers: %d (list fetched %.0f min ago)\n", NP, fetched_t ? (now_s() - fetched_t) / 60 : -1);
	if (refresh || !srv_alive(SRV_INV) + srv_alive(SRV_PIPED)) { printf("downloading %s and checking every server…\n", LIST_URL); refresh_work(NULL); }
	set_status(); printf("%s\n", status_s);
	srv b[8]; int n = pick(SRV_INV, b, 8);
	for (int i = 0; i < n; i++) printf("  invidious %-45s %.2fs\n", b[i].url, b[i].rtt);
	n = pick(SRV_PIPED, b, 4); for (int i = 0; i < n; i++) printf("  piped     %-45s %.2fs\n", b[i].url, b[i].rtt);
	n = pick(SRV_YT2009, b, 4); for (int i = 0; i < n; i++) printf("  yt2009    %-45s %.2fs\n", b[i].url, b[i].rtt);
	yt_query q = { "trending", "", 0 }; yt_list l = { 0 }; char err[300];
	bool ok = yt_feed(&q, &l, err, sizeof err);
	printf("trending: %d videos%s%s\n", l.n, ok ? "" : " — ", ok ? "" : err);
	if (l.n) {
		printf("stream for %s (%s):\n", l.v[0].id, l.v[0].title);
		yt_streams *s = yt_streams_new(l.v[0].id, l.v[0].srv, false, l.v[0].len);
		char v[2048], a[2048], lb[300];
		if (yt_streams_next(s, v, sizeof v, a, sizeof a, lb, sizeof lb)) printf("  OK via %s\n  %s\n", lb, v); else printf("  no working stream\n");
		yt_streams_free(s);
	}
	save_cache();
	printf("details: ~/.cache/goya-apps.log\n");
	return 0;
}
