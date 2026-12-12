/* TabWizDE Power Cloud — programs of a Google Colab session or of your PC, on the tablet as apps.
 * The other side runs cloud/tabwiz-stream-server.py (Colab: the TabWizDE-PowerCloud notebook, "Run all"):
 * the picture comes as H.264 in MPEG-TS over HTTP (GStreamer: souphttpsrc ! tsdemux ! avdec_h264 ! appsink, with
 * the sound if there is some), the touches and keys go back as small HTTP posts.
 * Pairing: the 8-letter code the notebook prints (ntfy.sh carries the address), or the address and token by hand.
 * "Add to Home screen" makes a cloud program a real app (a .desktop file with its own icon: goya-powercloud --app).
 * A PC on Wayland (Fedora GNOME): "PC (Remote Desktop)" uses GNOME's own RDP server with FreeRDP.
 * The pictures of the Dropbox app (from your firmware, if imported) dress the screens. */
#define _GNU_SOURCE
#include "tw.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <glib.h>
#include <pthread.h>
#include <xkbcommon/xkbcommon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>

#define DB "ics-dropbox/"      /* the firmware's Dropbox pictures (goya-import-touchwiz), if there */
typedef struct { char name[80], url[300], token[64]; int rdp; char user[64]; } pc;
static pc PC[16]; static int NPC, cur = -1;
typedef struct { char id[120], name[120]; cairo_surface_t *icon; } capp;
static capp AP[200]; static int NAP; static char cat_pkg[40][40], cat_name[40][60]; static int NCAT;
static int screen;            /* 0 computers, 1 apps, 2 picture */
static char err[300]; static bool busy;
static int srv_w = 1280, srv_h = 752, fps_i = 1, q_i = 1;
static const int FPS[] = { 20, 30, 45, 60 }; static const int KBPS[] = { 1200, 2500, 4500, 8000 };
static const char *FPS_N[] = { "20 fps", "30 fps", "45 fps", "60 fps" }, *Q_N[] = { "Slow Internet (1.2 Mb/s)", "Normal (2.5 Mb/s)", "Good (4.5 Mb/s)", "Wi-Fi at home (8 Mb/s)" };

static const char *conf(void) { static char p[600]; snprintf(p, sizeof p, "%s/powercloud.json", tw_config_dir()); return p; }
static void save(void) {
	json_object *a = json_object_new_array();
	for (int i = 0; i < NPC; i++) { json_object *o = json_object_new_object();
		json_object_object_add(o, "name", json_object_new_string(PC[i].name)); json_object_object_add(o, "url", json_object_new_string(PC[i].url));
		json_object_object_add(o, "token", json_object_new_string(PC[i].token)); json_object_object_add(o, "rdp", json_object_new_int(PC[i].rdp));
		json_object_object_add(o, "user", json_object_new_string(PC[i].user)); json_object_array_add(a, o); }
	json_object_to_file(conf(), a); chmod(conf(), 0600); json_object_put(a);
}
static void load(void) {
	json_object *a = json_object_from_file(conf()); if (!a) return;
	for (size_t i = 0; i < json_object_array_length(a) && NPC < 16; i++) { json_object *o = json_object_array_get_idx(a, i), *v; pc *p = &PC[NPC++];
		if (json_object_object_get_ex(o, "name", &v)) snprintf(p->name, sizeof p->name, "%s", json_object_get_string(v));
		if (json_object_object_get_ex(o, "url", &v)) snprintf(p->url, sizeof p->url, "%s", json_object_get_string(v));
		if (json_object_object_get_ex(o, "token", &v)) snprintf(p->token, sizeof p->token, "%s", json_object_get_string(v));
		if (json_object_object_get_ex(o, "rdp", &v)) p->rdp = json_object_get_int(v);
		if (json_object_object_get_ex(o, "user", &v)) snprintf(p->user, sizeof p->user, "%s", json_object_get_string(v)); }
	json_object_put(a);
}

/* ------------------------------------------------------------------ HTTP */
static size_t wr(char *p, size_t s, size_t n, void *u) { return fwrite(p, s, n, (FILE *)u); }
static char *http(const char *url, const char *post, long *code) {
	char *b = NULL; size_t l = 0; FILE *f = open_memstream(&b, &l); CURL *c = curl_easy_init(); struct curl_slist *h = NULL;
	curl_easy_setopt(c, CURLOPT_URL, url); curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr); curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, post && strstr(url, "/install") ? 900L : 25L);
	if (post) { h = curl_slist_append(h, "Content-Type: application/json"); curl_easy_setopt(c, CURLOPT_HTTPHEADER, h); curl_easy_setopt(c, CURLOPT_POSTFIELDS, post); }
	CURLcode rc = curl_easy_perform(c); long cd = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &cd); if (code) *code = rc == CURLE_OK ? cd : 0;
	curl_slist_free_all(h); curl_easy_cleanup(c); fclose(f);
	return b;
}
static char *api(const char *path, const char *post, long *code) {
	char u[600]; snprintf(u, sizeof u, "%s%s%ctoken=%s", PC[cur].url, path, strchr(path, '?') ? '&' : '?', PC[cur].token);
	return http(u, post, code);
}

/* pairing: the notebook posted {url, token} to ntfy.sh/tabwiz-CODE */
static char pair_code[16];
static void pair_work(void *d) {
	char u[200]; snprintf(u, sizeof u, "https://ntfy.sh/tabwiz-%s/json?poll=1&since=12h", pair_code);
	long code; char *b = http(u, NULL, &code); err[0] = 0;
	if (!b || code != 200) { snprintf(err, sizeof err, "No answer from the pairing service (Internet?)"); free(b); return; }
	char *last = NULL; for (char *l = strtok(b, "\n"); l; l = strtok(NULL, "\n")) last = l;
	json_object *o = last ? json_tokener_parse(last) : NULL, *m, *x, *v;
	if (o && json_object_object_get_ex(o, "message", &m) && (x = json_tokener_parse(json_object_get_string(m)))) {
		if (NPC < 16) { pc *p = &PC[NPC++]; memset(p, 0, sizeof *p); snprintf(p->name, sizeof p->name, "Colab %s", pair_code);
			if (json_object_object_get_ex(x, "url", &v)) snprintf(p->url, sizeof p->url, "%s", json_object_get_string(v));
			if (json_object_object_get_ex(x, "token", &v)) snprintf(p->token, sizeof p->token, "%s", json_object_get_string(v)); }
		json_object_put(x);
	} else snprintf(err, sizeof err, "Code not found: is the notebook still running? (codes last 12 hours)");
	if (o) json_object_put(o);
	free(b);
}
static void pair_done(void *d) { busy = false; save(); tw_redraw(); }

/* the programs of the computer */
static void apps_work(void *d) {
	long code; char *b = api("/hello", NULL, &code); json_object *o, *v;
	if (!b || code != 200) { snprintf(err, sizeof err, code == 403 ? "Wrong token" : "The computer does not answer (is the server / notebook still running?)"); free(b); return; }
	if ((o = json_tokener_parse(b)) && json_object_object_get_ex(o, "size", &v)) { srv_w = json_object_get_int(json_object_array_get_idx(v, 0)); srv_h = json_object_get_int(json_object_array_get_idx(v, 1)); }
	if (o) json_object_put(o);
	free(b);
	b = api("/apps", NULL, &code); o = b ? json_tokener_parse(b) : NULL; free(b);
	for (int i = 0; i < NAP; i++) if (AP[i].icon) cairo_surface_destroy(AP[i].icon);
	NAP = 0; NCAT = 0;
	if (o && json_object_object_get_ex(o, "apps", &v)) for (size_t i = 0; i < json_object_array_length(v) && NAP < 200; i++) {
		json_object *a = json_object_array_get_idx(v, i), *x; capp *c = &AP[NAP++]; memset(c, 0, sizeof *c);
		if (json_object_object_get_ex(a, "id", &x)) snprintf(c->id, sizeof c->id, "%s", json_object_get_string(x));
		if (json_object_object_get_ex(a, "name", &x)) snprintf(c->name, sizeof c->name, "%s", json_object_get_string(x));
		if (json_object_object_get_ex(a, "icon", &x) && json_object_get_string_len(x)) {
			gsize n; guchar *png = g_base64_decode(json_object_get_string(x), &n);
			char f[300]; snprintf(f, sizeof f, "%s/.cache/goya-powercloud", getenv("HOME")); mkdir(f, 0755);
			snprintf(f + strlen(f), sizeof f - strlen(f), "/%s.png", c->id);
			FILE *fp = fopen(f, "wb"); if (fp) { fwrite(png, 1, n, fp); fclose(fp); c->icon = tw_load(f, 64, 64); } g_free(png);
		}
	}
	if (o && json_object_object_get_ex(o, "catalog", &v)) for (size_t i = 0; i < json_object_array_length(v) && NCAT < 40; i++) {
		json_object *a = json_object_array_get_idx(v, i), *x;
		if (json_object_object_get_ex(a, "pkg", &x)) snprintf(cat_pkg[NCAT], 40, "%s", json_object_get_string(x));
		if (json_object_object_get_ex(a, "name", &x)) snprintf(cat_name[NCAT], 60, "%s", json_object_get_string(x));
		NCAT++;
	}
	if (o) json_object_put(o);
	err[0] = 0;
}
static void apps_done(void *d) { busy = false; if (!err[0]) screen = 1; tw_redraw(); }
static void open_pc(int i) {
	cur = i; err[0] = 0;
	if (PC[i].rdp) {   /* GNOME Remote Desktop / Windows RDP through FreeRDP, full screen */
		char *h = tw_shq(PC[i].url), *u = tw_shq(PC[i].user);
		char *c = tw_strdup_printf("(command -v sdl-freerdp3 >/dev/null && exec sdl-freerdp3 /v:%s /u:%s /f /dynamic-resolution /cert:tofu) || "
			"(command -v wlfreerdp3 >/dev/null && exec wlfreerdp3 /v:%s /u:%s /f /dynamic-resolution /cert:tofu) || "
			"exec xfreerdp /v:%s /u:%s /f /dynamic-resolution /cert:tofu", h, u, h, u, h, u);
		tw_spawn(c); free(c); free(h); free(u); return;
	}
	busy = true; tw_thread(apps_work, apps_done, NULL);
}

/* ------------------------------------------------------------------ the picture */
static GstElement *pipe_; static GstElement *sink; static cairo_surface_t *pic; static double last_pic, view_t0;
static void stream_stop(void) {
	if (pipe_) { gst_element_set_state(pipe_, GST_STATE_NULL); gst_object_unref(pipe_); pipe_ = NULL; sink = NULL; }
	if (pic) { cairo_surface_destroy(pic); pic = NULL; }
}
/* the sound, when the stream has some: its own branch, so a tablet without a working sound output still shows the picture */
static void audio_pad(GstElement *dm, GstPad *pad, gpointer pl) {
	if (strncmp(GST_PAD_NAME(pad), "audio", 5)) return;
	GstElement *b = gst_parse_bin_from_description("queue max-size-time=500000000 leaky=downstream ! aacparse ! avdec_aac ! audioconvert ! audioresample ! autoaudiosink sync=false", TRUE, NULL);
	if (!b) return;
	gst_bin_add(GST_BIN(pl), b);
	if (!gst_element_sync_state_with_parent(b)) { gst_element_set_state(b, GST_STATE_NULL); gst_bin_remove(GST_BIN(pl), b); return; }
	GstPad *sp = gst_element_get_static_pad(b, "sink"); gst_pad_link(pad, sp); gst_object_unref(sp);
}
static void stream_start(int w, int h) {
	stream_stop();
	double k = fmin((double)w / srv_w, (double)h / srv_h); int sw = (int)(srv_w * k) / 2 * 2, sh = (int)(srv_h * k) / 2 * 2;
	char *loc = tw_strdup_printf("%s/video.ts?token=%s&w=%d&h=%d&fps=%d&kbps=%d&audio=1", PC[cur].url, PC[cur].token, sw, sh, FPS[fps_i], KBPS[q_i]);
	char *d = tw_strdup_printf("souphttpsrc location=\"%s\" is-live=true keep-alive=true timeout=20 ! tsdemux latency=0 name=d "
		"d. ! queue max-size-buffers=8 max-size-time=0 max-size-bytes=0 leaky=downstream ! h264parse ! avdec_h264 max-threads=2 ! videoconvert ! "
		"video/x-raw,format=BGRx ! appsink name=s sync=false drop=true max-buffers=1", loc);
	GError *e = NULL; pipe_ = gst_parse_launch(d, &e); free(d); free(loc);
	if (!pipe_) { snprintf(err, sizeof err, "GStreamer: %s", e ? e->message : "?"); if (e) g_error_free(e); return; }
	sink = gst_bin_get_by_name(GST_BIN(pipe_), "s"); gst_object_unref(sink);
	GstElement *dm = gst_bin_get_by_name(GST_BIN(pipe_), "d"); g_signal_connect(dm, "pad-added", G_CALLBACK(audio_pad), pipe_); gst_object_unref(dm);
	gst_element_set_state(pipe_, GST_STATE_PLAYING); last_pic = tw_now(); if (screen != 2 || !view_t0) view_t0 = tw_now();
}
static void pull(void) {
	if (!sink) return;
	GstSample *s; while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0))) {
		GstCaps *c = gst_sample_get_caps(s); GstStructure *st = gst_caps_get_structure(c, 0); int w = 0, h = 0;
		gst_structure_get_int(st, "width", &w); gst_structure_get_int(st, "height", &h);
		GstBuffer *b = gst_sample_get_buffer(s); GstMapInfo m;
		if (w > 0 && h > 0 && gst_buffer_map(b, &m, GST_MAP_READ)) {
			if (!pic || cairo_image_surface_get_width(pic) != w || cairo_image_surface_get_height(pic) != h) { if (pic) cairo_surface_destroy(pic); pic = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h); }
			cairo_surface_flush(pic); int st2 = cairo_image_surface_get_stride(pic), ss = (int)(m.size / h);
			for (int y = 0; y < h; y++) memcpy(cairo_image_surface_get_data(pic) + y * st2, m.data + y * ss, (size_t)w * 4);
			cairo_surface_mark_dirty(pic); gst_buffer_unmap(b, &m); last_pic = tw_now();
		}
		gst_sample_unref(s);
	}
}

/* ------------------------------------------------------------------ input: batched posts, ~30 a second */
static pthread_mutex_t qm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t qc = PTHREAD_COND_INITIALIZER;
static char *q; static size_t ql;
static void ev(const char *json) {
	pthread_mutex_lock(&qm);
	size_t n = strlen(json); q = realloc(q, ql + n + 2); if (ql) q[ql++] = ','; memcpy(q + ql, json, n); ql += n; q[ql] = 0;
	pthread_cond_signal(&qc); pthread_mutex_unlock(&qm);
}
static void *sender(void *d) {
	CURL *c = curl_easy_init(); struct curl_slist *h = curl_slist_append(NULL, "Content-Type: application/json");
	for (;;) {
		pthread_mutex_lock(&qm); while (!ql) pthread_cond_wait(&qc, &qm);
		char *body = tw_strdup_printf("{\"ev\":[%s]}", q); ql = 0; int ci = cur; pthread_mutex_unlock(&qm);
		if (ci >= 0) { char u[600]; snprintf(u, sizeof u, "%s/input?token=%s", PC[ci].url, PC[ci].token);
			FILE *null = fopen("/dev/null", "w");
			curl_easy_setopt(c, CURLOPT_URL, u); curl_easy_setopt(c, CURLOPT_HTTPHEADER, h); curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
			curl_easy_setopt(c, CURLOPT_WRITEDATA, null); curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L); curl_easy_perform(c); fclose(null); }
		free(body); usleep(30000);
	}
	return NULL;
}

/* ------------------------------------------------------------------ add a cloud program as an app of the tablet */
static void add_home(int i) {
	char d[600], f[700]; snprintf(d, sizeof d, "%s/.local/share/applications", getenv("HOME")); mkdir(d, 0755);
	snprintf(f, sizeof f, "%s/powercloud-%d-%s.desktop", d, cur, AP[i].id);
	FILE *fp = fopen(f, "w"); if (!fp) return;
	fprintf(fp, "[Desktop Entry]\nType=Application\nName=%s\nComment=%s on %s (Power Cloud)\nExec=goya-powercloud --pc %d --app %s\nIcon=%s/.cache/goya-powercloud/%s.png\nCategories=Network;\n",
		AP[i].name, AP[i].name, PC[cur].name, cur, AP[i].id, getenv("HOME"), AP[i].id);
	fclose(fp); tw_toast("Added to the apps: it opens like a tablet app");
}
static char launch_id[120];
static void launch_work(void *d) { char b[200]; snprintf(b, sizeof b, "{\"id\":\"%s\"}", launch_id); long c; free(api("/launch", b, &c)); }
static void launch_done(void *d) { busy = false; screen = 2; stream_start(tw_w(), tw_h()); tw_redraw(); }
static char inst_pkg[40], inst_res[400];
static void inst_work(void *d) { char b[100]; snprintf(b, sizeof b, "{\"pkg\":\"%s\"}", inst_pkg); long c; char *r = api("/install", b, &c);
	json_object *o = r ? json_tokener_parse(r) : NULL, *v; snprintf(inst_res, sizeof inst_res, "%s", o && json_object_object_get_ex(o, "result", &v) ? json_object_get_string(v) : "no answer");
	if (o) json_object_put(o);
	free(r); }
static void inst_done(void *d) { busy = false; tw_toast(!strcmp(inst_res, "ok") ? "Installed" : inst_res); tw_thread(apps_work, apps_done, NULL); busy = true; }

/* ------------------------------------------------------------------ screens */
static bool add_code_open, add_addr_open, add_rdp_open, set_open, cat_open, app_menu_open; static int app_menu_i;
static char f1[300], f2[300], f3[100];
static void head(cairo_t *cr, int w, const char *title, bool up) {
	if (tw_actionbar(cr, tw_img(DB "ic_launcher") ? DB "ic_launcher" : "ics-framework/ic_menu_upload", title, up)) { screen = 0; stream_stop(); }
}
static void pc_screen(cairo_t *cr, int w, int h) {
	head(cr, w, "Power Cloud", false);
	double y = TW_AB_H;
	tw_section(cr, tw_r(0, y, w, 36), "YOUR COMPUTERS"); y += 36;
	for (int i = 0; i < NPC; i++) {
		tw_rect r = tw_r(0, y, w, TW_ROW_H);
		if (tw_row(tw_id("pc", i), cr, r) && !busy) open_pc(i);
		tw_text(cr, PC[i].name, tw_r(20, y + 10, w - 140, 24), 18, 0xffffff, 0);
		tw_text(cr, PC[i].rdp ? "Remote Desktop (RDP)" : PC[i].url, tw_r(20, y + 36, w - 140, 20), 13, 0x9a9a9a, 0);
		if (tw_button(tw_id("pcdel", i), cr, tw_r(w - 110, y + 12, 96, 40), "Remove")) { memmove(&PC[i], &PC[i + 1], (NPC - i - 1) * sizeof *PC); NPC--; save(); }
		y += TW_ROW_H;
	}
	if (!NPC) { tw_text(cr, "Colab: open TabWizDE-PowerCloud.ipynb in Google Colab, choose a GPU, Runtime > Run all, then type the code it shows here.\n"
		"Your PC: run tabwiz-pc-server.sh (Linux X11, Windows), or turn on Remote Desktop (GNOME on Wayland, Windows Pro).",
		tw_r(24, y + 16, w - 48, 120), 15, 0xbbbbbb, TW_WRAP); y += 140; }
	double bw = fmin(300, (w - 64) / 3.0);
	if (tw_button(tw_id("addc", 0), cr, tw_r(16, y + 16, bw, 52), "Pairing code")) { add_code_open = true; f1[0] = 0; }
	if (tw_button(tw_id("adda", 0), cr, tw_r(32 + bw, y + 16, bw, 52), "Address + token")) { add_addr_open = true; f1[0] = f2[0] = 0; }
	if (tw_button(tw_id("addr", 0), cr, tw_r(48 + 2 * bw, y + 16, bw, 52), "PC (Remote Desktop)")) { add_rdp_open = true; f1[0] = f3[0] = 0; }
	if (busy) tw_spinner(cr, w / 2.0, h - 60, 40);
	if (err[0]) tw_text(cr, err, tw_r(20, h - 50, w - 40, 40), 15, 0xff6060, TW_WRAP);
}
static void apps_screen(cairo_t *cr, int w, int h) {
	head(cr, w, PC[cur].name, true);
	if (tw_ab_action(tw_id("desk", 0), cr, 0, "ics-framework/ic_menu_view")) { screen = 2; stream_start(w, h); }
	if (NCAT && tw_ab_action(tw_id("inst", 0), cr, 1, "ics-framework/ic_menu_add")) cat_open = true;
	if (tw_ab_action(tw_id("set", 0), cr, 2, "ics-framework/ic_menu_preferences")) set_open = true;
	double cell = 150, top = TW_AB_H + 8; int cols = (int)(w / cell); if (cols < 2) cols = 2; double cwid = (double)w / cols;
	int rows = (NAP + cols - 1) / cols;
	double sy = tw_scroll_begin(cr, tw_id("apps", 0), tw_r(0, top, w, h - top), rows * 130 + 20);
	for (int i = 0; i < NAP; i++) {
		tw_rect r = tw_r((i % cols) * cwid, top + (i / cols) * 130 - sy, cwid, 124);
		int id = tw_id("app", i);
		if (tw_tap(id, r) && !busy) { snprintf(launch_id, sizeof launch_id, "%s", AP[i].id); busy = true; tw_thread(launch_work, launch_done, NULL); }
		if (tw_longpress(id, r)) { app_menu_open = true; app_menu_i = i; }
		if (AP[i].icon) { cairo_save(cr); cairo_set_source_surface(cr, AP[i].icon, r.x + (r.w - 64) / 2, r.y + 10); cairo_paint(cr); cairo_restore(cr); }
		else tw_pic_fit(cr, "ics-framework/sym_def_app_icon", tw_r(r.x + (r.w - 64) / 2, r.y + 10, 64, 64));
		tw_text(cr, AP[i].name, tw_r(r.x + 6, r.y + 80, r.w - 12, 40), 14, 0xffffff, TW_CENTER | TW_WRAP);
	}
	tw_scroll_end(cr);
	if (busy) tw_spinner(cr, w / 2.0, h / 2.0, 48);
	if (app_menu_open) { const char *it[] = { "Open", "Add to the apps of the tablet" };
		int k = tw_menu(cr, &app_menu_open, w / 2.0 - 150, h / 2.0 - 60, it, 2);
		if (k == 0) { snprintf(launch_id, sizeof launch_id, "%s", AP[app_menu_i].id); busy = true; tw_thread(launch_work, launch_done, NULL); }
		if (k == 1) add_home(app_menu_i); }
	if (cat_open) { const char *n[40]; for (int i = 0; i < NCAT; i++) n[i] = cat_name[i];
		int k = tw_dialog_list(cr, &cat_open, "Install in the Colab session", n, NCAT, -1);
		if (k >= 0) { snprintf(inst_pkg, sizeof inst_pkg, "%s", cat_pkg[k]); busy = true; tw_toast("Installing… (a few minutes)"); tw_thread(inst_work, inst_done, NULL); } }
}
static bool was_down, moved_; static double dx0, dy0, down_t, last_mv; static bool kb_on, rclick_sent;
static void view_screen(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	pull(); tw_animate();
	double k = 1, ox = 0, oy = 0;
	if (pic) {
		int pw = cairo_image_surface_get_width(pic), ph = cairo_image_surface_get_height(pic);
		k = fmin((double)w / pw, (double)h / ph); ox = (w - pw * k) / 2; oy = (h - ph * k) / 2;
		cairo_save(cr); cairo_translate(cr, ox, oy); cairo_scale(cr, k, k); cairo_set_source_surface(cr, pic, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), fabs(k - 1) < 0.01 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_FAST); cairo_paint(cr); cairo_restore(cr);
		k = k * pw / srv_w;    /* tablet pixels per remote pixel */
	} else { tw_spinner(cr, w / 2.0, h / 2.0, 56); tw_text(cr, "Connecting…", tw_r(0, h / 2.0 + 50, w, 30), 17, 0xcccccc, TW_CENTER); }
	if (pic && tw_now() - last_pic > 8000) { tw_text(cr, "The picture stopped: reconnecting…", tw_r(0, 20, w, 30), 16, 0xffcc66, TW_CENTER); if (tw_now() - last_pic > 12000) stream_start(w, h); }
	/* the corner buttons: keyboard, back to the list */
	tw_rect kb = tw_r(w - 112, 6, 50, 40), bx = tw_r(w - 56, 6, 50, 40);
	bool on_btn = false; double px, py; bool down = tw_pointer(&px, &py);
	if (tw_now() - view_t0 < 500) { was_down = down; return; }   /* the finger that opened the picture is not a touch in it */
	if (down && (tw_in(kb, px, py) || tw_in(bx, px, py))) on_btn = true;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.35); cairo_rectangle(cr, kb.x, kb.y, kb.w * 2 + 6, kb.h); cairo_fill(cr);
	tw_text(cr, "⌨", kb, 22, 0xffffff, TW_CENTER | TW_MIDDLE); tw_text(cr, "✕", bx, 22, 0xffffff, TW_CENTER | TW_MIDDLE);
	if (tw_tap(tw_id("kb", 0), kb)) { kb_on = !kb_on; tw_keyboard_show(kb_on); }
	if (tw_tap(tw_id("x", 0), bx)) { stream_stop(); view_t0 = 0; screen = NAP ? 1 : 0; tw_keyboard_show(false); return; }
	/* touch: move, press, release; hold still for 0.6 s = right click */
	if (!on_btn && pic) {
		double rx = (px - ox) / k, ry = (py - oy) / k; char b[120];
		if (down && !was_down) { dx0 = px; dy0 = py; down_t = tw_now(); moved_ = false; rclick_sent = false;
			snprintf(b, sizeof b, "{\"t\":\"d\",\"x\":%.0f,\"y\":%.0f,\"b\":1}", rx, ry); ev(b); }
		else if (down) {
			if (hypot(px - dx0, py - dy0) > 8) moved_ = true;
			if (moved_ && tw_now() - last_mv > 33) { snprintf(b, sizeof b, "{\"t\":\"m\",\"x\":%.0f,\"y\":%.0f}", rx, ry); ev(b); last_mv = tw_now(); }
			if (!moved_ && !rclick_sent && tw_now() - down_t > 600) { rclick_sent = true;
				snprintf(b, sizeof b, "{\"t\":\"u\",\"x\":%.0f,\"y\":%.0f,\"b\":1},{\"t\":\"d\",\"x\":%.0f,\"y\":%.0f,\"b\":3},{\"t\":\"u\",\"x\":%.0f,\"y\":%.0f,\"b\":3}", rx, ry, rx, ry, rx, ry); ev(b); }
		} else if (was_down && !rclick_sent) {
			static double lx, ly; tw_pointer(NULL, NULL); lx = (dx0 - ox) / k; ly = (dy0 - oy) / k; (void)lx; (void)ly;
			snprintf(b, sizeof b, "{\"t\":\"u\",\"x\":%.0f,\"y\":%.0f,\"b\":1}", rx, ry); ev(b);
		}
		static double lpx, lpy; if (down) { lpx = px; lpy = py; } (void)lpx; (void)lpy;
	}
	was_down = down && !on_btn;
	tw_key key; while (tw_next_key(&key)) {
		char b[200], name[64] = "";
		if (key.text[0] && (unsigned char)key.text[0] >= 0x20 && !(key.mods & TW_MOD_CTRL)) {
			json_object *s = json_object_new_string(key.text); snprintf(b, sizeof b, "{\"t\":\"text\",\"s\":%s}", json_object_to_json_string(s)); json_object_put(s); ev(b);
		} else if (xkb_keysym_get_name(key.sym, name, sizeof name) > 0) {
			char combo[120]; snprintf(combo, sizeof combo, "%s%s%s%s", key.mods & TW_MOD_CTRL ? "ctrl+" : "", key.mods & TW_MOD_ALT ? "alt+" : "", key.mods & TW_MOD_SHIFT ? "shift+" : "", name);
			snprintf(b, sizeof b, "{\"t\":\"k\",\"key\":\"%s\",\"down\":true},{\"t\":\"k\",\"key\":\"%s\",\"down\":false}", combo, combo); ev(b);
		}
	}
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true); tw_background(cr);
	if (screen == 0) pc_screen(cr, w, h); else if (screen == 1) apps_screen(cr, w, h); else view_screen(cr, w, h);
	/* dialogs */
	if (add_code_open || add_addr_open || add_rdp_open || set_open) {
		tw_rect pr = tw_r(fmax(10, w / 2.0 - 280), fmax(10, h / 2.0 - 170), fmin(560, w - 20), 300);
		tw_layer_push(tw_r(0, 0, w, h)); cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr); tw_tap(tw_id("dlg", 0), pr);
		cairo_set_source_rgb(cr, 0.16, 0.16, 0.17); cairo_rectangle(cr, pr.x, pr.y, pr.w, pr.h); cairo_fill(cr);
		cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, pr.x, pr.y + 54, pr.w, 2); cairo_fill(cr);
		const char *t = add_code_open ? "Pairing code" : add_addr_open ? "Address and token" : add_rdp_open ? "PC (Remote Desktop)" : "Picture";
		tw_text(cr, t, tw_r(pr.x + 20, pr.y + 14, pr.w - 40, 28), 20, 0x33b5e5, 0);
		bool ok = false, cancel = false;
		if (set_open) {
			if (tw_button(tw_id("fps", 0), cr, tw_r(pr.x + 20, pr.y + 80, pr.w - 40, 50), FPS_N[fps_i])) fps_i = (fps_i + 1) % 4;
			if (tw_button(tw_id("q", 0), cr, tw_r(pr.x + 20, pr.y + 140, pr.w - 40, 50), Q_N[q_i])) q_i = (q_i + 1) % 4;
		} else {
			tw_entry(tw_id("f1", 0), tw_r(pr.x + 20, pr.y + 76, pr.w - 40, 48), f1, add_code_open ? 12 : sizeof f1,
				add_code_open ? "8 letters, e.g. K7Q2XMPA" : add_addr_open ? "https://….trycloudflare.com or http://192.168.0.5:8722" : "PC address, e.g. 192.168.0.10", 17);
			if (add_addr_open) tw_entry(tw_id("f2", 0), tw_r(pr.x + 20, pr.y + 134, pr.w - 40, 48), f2, 64, "token", 17);
			if (add_rdp_open) tw_entry(tw_id("f3", 0), tw_r(pr.x + 20, pr.y + 134, pr.w - 40, 48), f3, sizeof f3, "user name on the PC", 17);
		}
		if (tw_button(tw_id("dc", 0), cr, tw_r(pr.x + 20, pr.y + pr.h - 66, (pr.w - 60) / 2, 48), "Cancel")) cancel = true;
		if (tw_button(tw_id("do", 0), cr, tw_r(pr.x + pr.w / 2 + 10, pr.y + pr.h - 66, (pr.w - 60) / 2, 48), "OK")) ok = true;
		tw_layer_pop();
		if (ok && add_code_open && strlen(f1) >= 6) { for (char *c = f1; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32; snprintf(pair_code, sizeof pair_code, "%s", f1); busy = true; tw_thread(pair_work, pair_done, NULL); }
		if (ok && add_addr_open && f1[0] && NPC < 16) { pc *p = &PC[NPC++]; memset(p, 0, sizeof *p); size_t l = strlen(f1); while (l && f1[l - 1] == '/') f1[--l] = 0;
			snprintf(p->url, sizeof p->url, "%s%s", strstr(f1, "://") ? "" : "http://", f1); snprintf(p->token, sizeof p->token, "%s", f2); snprintf(p->name, sizeof p->name, "%s", strstr(f1, "trycloudflare") ? "Computer (Internet)" : f1); save(); }
		if (ok && add_rdp_open && f1[0] && NPC < 16) { pc *p = &PC[NPC++]; memset(p, 0, sizeof *p); p->rdp = 1; snprintf(p->url, sizeof p->url, "%s", f1); snprintf(p->user, sizeof p->user, "%s", f3); snprintf(p->name, sizeof p->name, "%s (Remote Desktop)", f1); save(); }
		if (ok && set_open) { char v[8]; snprintf(v, sizeof v, "%d", fps_i); tw_cfg_set("pc_fps", v); snprintf(v, sizeof v, "%d", q_i); tw_cfg_set("pc_q", v); if (screen == 2) stream_start(w, h); }
		if (ok || cancel) add_code_open = add_addr_open = add_rdp_open = set_open = false;
	}
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (add_code_open || add_addr_open || add_rdp_open || set_open || cat_open || app_menu_open) { add_code_open = add_addr_open = add_rdp_open = set_open = cat_open = app_menu_open = false; return true; }
	if (screen == 2) { stream_stop(); view_t0 = 0; screen = NAP ? 1 : 0; return true; }
	if (screen == 1) { screen = 0; return true; }
	return false;
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-powercloud", "Power Cloud")) return 1;
	gst_init(NULL, NULL); curl_global_init(CURL_GLOBAL_DEFAULT);
	load(); fps_i = atoi(tw_cfg("pc_fps", "1")) % 4; q_i = atoi(tw_cfg("pc_q", "1")) % 4;
	pthread_t t; pthread_create(&t, NULL, sender, NULL); pthread_detach(t);
	for (int i = 1; i + 1 < argc; i++) {   /* a cloud program added as an app: straight to it */
		if (!strcmp(argv[i], "--pc")) cur = atoi(argv[i + 1]);
		if (!strcmp(argv[i], "--app")) snprintf(launch_id, sizeof launch_id, "%s", argv[i + 1]);
	}
	if (cur >= 0 && cur < NPC && launch_id[0]) { apps_work(NULL); if (!err[0]) { busy = true; tw_thread(launch_work, launch_done, NULL); } }
	else cur = -1;
	tw_on_back(on_back);
	tw_run(frame);
	stream_stop();
	return 0;
}
