/* TabWizDE Translate — like Google Translate on Android 4: two languages with the swap arrow, the text, the
 * translation in a card, and speech for both with an exact speed from 1 % to 100 % (100 % = normal speed,
 * 1 % = a tenth of it; the pitch stays: GStreamer scaletempo).
 * Online: Google's public translate endpoint (client=gtx) and its voice (translate_tts). Offline speech:
 * espeak-ng with the same speed scale. History: ~/.config/goya/translate.json. */
#define _GNU_SOURCE
#include "tw.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <time.h>

static const char *LC[] = { "auto", "ar", "en", "de", "fr", "es", "it", "pt", "ru", "tr", "fa", "ku", "ckb", "ur", "hi", "zh-CN", "ja", "ko",
	"hu", "nl", "pl", "sv", "el", "he", "uk", "ro", "cs", "id", "ms", "th", "vi" };
static const char *LN[] = { "Detect language", "Arabic", "English", "German", "French", "Spanish", "Italian", "Portuguese", "Russian", "Turkish",
	"Persian", "Kurdish (Kurmanji)", "Kurdish (Sorani)", "Urdu", "Hindi", "Chinese", "Japanese", "Korean", "Hungarian", "Dutch", "Polish",
	"Swedish", "Greek", "Hebrew", "Ukrainian", "Romanian", "Czech", "Indonesian", "Malay", "Thai", "Vietnamese" };
#define NL (int)(sizeof LC / sizeof *LC)
static int src = 0, dst = 2;
static char text[5000], result[10000], detected[16], err[200];
static bool busy, pick_src, pick_dst;
static double speed = 1.0;    /* 0..1 -> 1 % .. 100 % */
static GstElement *player;

static int pct(void) { return 1 + (int)lround(speed * 99); }
static double rate(void) { return 0.1 + 0.9 * (pct() - 1) / 99.0; }

/* ------------------------------------------------------------------ translate (worker thread) */
static size_t wr(char *p, size_t s, size_t n, void *u) { FILE *f = u; return fwrite(p, s, n, f); }
static char why[160];   /* the real reason of the last failure (it used to say "Internet?" for everything) */
static char *fetch(const char *url, size_t *len) {
	char *b = NULL; size_t l = 0; FILE *f = open_memstream(&b, &l);
	CURL *c = curl_easy_init();
	curl_easy_setopt(c, CURLOPT_URL, url); curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr); curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, 25L); curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L); curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);   /* a worker thread: no SIGALRM for the name lookup */
	curl_easy_setopt(c, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux armv7l) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36");
	CURLcode rc = curl_easy_perform(c); long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_cleanup(c); fclose(f);
	if (rc != CURLE_OK) snprintf(why, sizeof why, "%s", curl_easy_strerror(rc));
	else if (code != 200) snprintf(why, sizeof why, "the server answered %ld", code);
	if (rc != CURLE_OK || code != 200) { free(b); return NULL; }
	if (len) *len = l;
	return b;
}
static char job[5000];   /* the text as it was when Translate was pressed (the field may change meanwhile) */
static void tr_work(void *d) {
	char *q = curl_easy_escape(NULL, job, 0);
	/* the same Google service under two addresses: when one refuses (429 / blocked), the other often answers */
	static const char *ep[] = { "https://translate.googleapis.com/translate_a/single?client=gtx&sl=%s&tl=%s&dt=t&q=%s",
		"https://translate.google.com/translate_a/single?client=gtx&ie=UTF-8&oe=UTF-8&sl=%s&tl=%s&dt=t&q=%s" };
	char *b = NULL; why[0] = 0;
	for (int i = 0; i < 2 && !b; i++) { char *url = tw_strdup_printf(ep[i], LC[src], LC[dst], q); b = fetch(url, NULL); free(url); }
	curl_free(q);
	result[0] = 0; detected[0] = 0;
	if (!b) {
		/* the tablet's clock before the network time: every https certificate looks "not yet valid" */
		bool clock = time(NULL) < 1767225600;   /* before 2026 */
		snprintf(err, sizeof err, "Could not reach the translator: %s%s", why[0] ? why : "no answer", clock ? "\nThe date of the tablet is wrong: set it in Settings > Date and time." : "");
		return; }
	json_object *o = json_tokener_parse(b); free(b);
	if (!o || !json_object_is_type(o, json_type_array)) { snprintf(err, sizeof err, "The translator gave an unexpected answer"); if (o) json_object_put(o); return; }
	json_object *segs = json_object_array_get_idx(o, 0);
	size_t n = segs && json_object_is_type(segs, json_type_array) ? json_object_array_length(segs) : 0;
	for (size_t i = 0; i < n; i++) { json_object *s = json_object_array_get_idx(segs, i), *t = s ? json_object_array_get_idx(s, 0) : NULL;
		if (t && json_object_get_string(t)) strncat(result, json_object_get_string(t), sizeof result - strlen(result) - 1); }
	json_object *dl = json_object_array_get_idx(o, 2); if (dl && json_object_get_string(dl)) snprintf(detected, sizeof detected, "%s", json_object_get_string(dl));
	json_object_put(o); err[0] = 0;
}
static void tr_done(void *d) { busy = false; tw_redraw(); }
static void translate(void) { if (busy || !text[0]) return; busy = true; err[0] = 0; snprintf(job, sizeof job, "%s", text); tw_thread(tr_work, tr_done, NULL); }

/* ------------------------------------------------------------------ speech */
static char say_text[1200], say_lang[16]; static bool say_busy;
static void play_file(const char *f) {
	if (player) { gst_element_set_state(player, GST_STATE_NULL); gst_object_unref(player); player = NULL; }
	player = gst_element_factory_make("playbin", NULL); if (!player) return;
	GstElement *st = gst_element_factory_make("scaletempo", NULL); if (st) g_object_set(player, "audio-filter", st, NULL);   /* the pitch stays */
	char *u = tw_strdup_printf("file://%s", f); g_object_set(player, "uri", u, NULL); free(u);
	gst_element_set_state(player, GST_STATE_PAUSED);
	gst_element_get_state(player, NULL, NULL, 3 * GST_SECOND);
	gst_element_seek(player, rate(), GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE, GST_SEEK_TYPE_SET, 0, GST_SEEK_TYPE_NONE, 0);
	gst_element_set_state(player, GST_STATE_PLAYING);
}
static bool say_online;
static void say_work(void *d) {
	char out[256]; snprintf(out, sizeof out, "/tmp/goya-tts-%d.mp3", getuid());
	char *q = curl_easy_escape(NULL, say_text, 0);
	char *url = tw_strdup_printf("https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl=%s&q=%s", say_lang, q); curl_free(q);
	size_t l = 0; char *b = fetch(url, &l); free(url);
	say_online = b && l > 500;
	if (say_online) { FILE *f = fopen(out, "wb"); if (f) { fwrite(b, 1, l, f); fclose(f); } }
	free(b);
	if (!say_online) {   /* offline: espeak-ng, words per minute on the same scale (normal 165) */
		char wav[256]; snprintf(wav, sizeof wav, "/tmp/goya-tts-%d.wav", getuid());
		char *t = tw_shq(say_text), *lg = tw_shq(say_lang);
		char *c = tw_strdup_printf("espeak-ng -v %s -s %d -w %s %s 2>/dev/null || espeak-ng -s %d -w %s %s", lg, (int)fmax(16, 165 * rate()), wav, t, (int)fmax(16, 165 * rate()), wav, t);
		if (system(c)) {}
		free(c); free(t); free(lg);
	}
}
static void say_done(void *d) {
	say_busy = false;
	char f[256]; snprintf(f, sizeof f, say_online ? "/tmp/goya-tts-%d.mp3" : "/tmp/goya-tts-%d.wav", getuid());
	if (!access(f, R_OK)) { if (!say_online) { if (player) { gst_element_set_state(player, GST_STATE_NULL); gst_object_unref(player); player = NULL; } play_file(f);
		/* espeak already speaks at the speed: play at 1x */ gst_element_seek(player, 1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, 0, GST_SEEK_TYPE_NONE, 0); }
		else play_file(f); }
	else tw_toast("No voice: no Internet and espeak-ng is not installed");
	tw_redraw();
}
static void say(const char *t, const char *lang) {
	if (say_busy || !t[0]) return;
	snprintf(say_text, sizeof say_text, "%.190s", t);   /* the voice takes about 200 characters */
	snprintf(say_lang, sizeof say_lang, "%s", !strcmp(lang, "auto") ? (detected[0] ? detected : "en") : lang);
	say_busy = true; tw_thread(say_work, say_done, NULL);
}

/* ------------------------------------------------------------------ UI */
static void lang_btn(cairo_t *cr, int id, tw_rect r, int l, bool *open) {
	char b[80]; snprintf(b, sizeof b, "%s  ▾", l == 0 && detected[0] && src == 0 ? "Detect language" : LN[l]);
	if (tw_button(id, cr, r, b)) *open = true;
}
static bool speaker(cairo_t *cr, int id, tw_rect r) {
	bool t = tw_tap(id, r);
	cairo_save(cr); cairo_set_source_rgb(cr, 0.2, 0.71, 0.9);
	double x = r.x + r.w / 2 - 10, y = r.y + r.h / 2;
	cairo_rectangle(cr, x - 6, y - 5, 6, 10); cairo_fill(cr);
	cairo_move_to(cr, x, y - 5); cairo_line_to(cr, x + 8, y - 11); cairo_line_to(cr, x + 8, y + 11); cairo_line_to(cr, x, y + 5); cairo_close_path(cr); cairo_fill(cr);
	cairo_set_line_width(cr, 2); cairo_arc(cr, x + 10, y, 7, -0.8, 0.8); cairo_stroke(cr); cairo_arc(cr, x + 10, y, 12, -0.8, 0.8); cairo_stroke(cr);
	cairo_restore(cr);
	return t;
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false); tw_background(cr);
	tw_actionbar(cr, "ics-framework/ic_menu_translate", "Translate", false);
	double y = TW_AB_H + 12, pad = 16, cw = w - 2 * pad;
	double lb = (cw - 70) / 2;
	/* the keyboard up: the window is only the part above it (the old layout then gave the text box a negative
	 * height, so what you typed was not seen); the speed row goes, the boxes take what is left */
	bool compact = h < 460; double lh = compact ? 42 : 50;
	lang_btn(cr, tw_id("src", 0), tw_r(pad, y, lb, lh), src, &pick_src);
	if (tw_button(tw_id("swap", 0), cr, tw_r(pad + lb + 10, y, 50, lh), "⇄") && src) { int t = src; src = dst; dst = t;
		if (result[0]) { snprintf(text, sizeof text, "%s", result); result[0] = 0; translate(); } }
	lang_btn(cr, tw_id("dst", 0), tw_r(pad + lb + 70, y, lb, lh), dst, &pick_dst);
	y += lh + (compact ? 8 : 12);
	bool land = w > h * 1.1;
	double avail = h - y - (compact ? 10 : 84);
	double bh = fmax(100, land ? avail : (avail - 12) / 2);
	double bw = land ? (cw - 12) / 2 : cw;
	/* the text */
	cairo_set_source_rgb(cr, 1, 1, 1); cairo_rectangle(cr, pad, y, bw, bh); cairo_fill(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.15); cairo_rectangle(cr, pad + 0.5, y + 0.5, bw - 1, bh - 1); cairo_stroke(cr);
	if (tw_textarea(tw_id("text", 0), tw_r(pad + 10, y + 8, bw - 20, bh - 60), text, sizeof text, "Type or paste text", 20, 28, 0x222222)) result[0] = 0;
	if (speaker(cr, tw_id("say1", 0), tw_r(pad + 8, y + bh - 50, 46, 44))) say(text, LC[src]);
	if (tw_button(tw_id("go", 0), cr, tw_r(pad + bw - 150, y + bh - 52, 140, 46), busy ? "…" : "Translate")) translate();
	/* the translation */
	double ry = land ? y : y + bh + 12, rx = land ? pad + bw + 12 : pad;
	cairo_set_source_rgb(cr, 0.93, 0.95, 0.98); cairo_rectangle(cr, rx, ry, bw, bh); cairo_fill(cr);
	cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, rx, ry, 4, bh); cairo_fill(cr);
	if (busy) tw_spinner(cr, rx + bw / 2, ry + bh / 2, 40);
	else if (err[0]) tw_text(cr, err, tw_r(rx + 18, ry + 14, bw - 30, bh - 70), 17, 0xb00000, TW_WRAP);
	else {
		double sy = tw_scroll_begin(cr, tw_id("res", 0), tw_r(rx, ry, bw, bh - 56), tw_text_h(result, bw - 36, 22, TW_WRAP) + 28);
		tw_text(cr, result, tw_r(rx + 18, ry + 14 - sy, bw - 36, 4000), 22, 0x1a1a1a, TW_WRAP);
		tw_scroll_end(cr);
		if (src == 0 && detected[0]) { char b[60]; snprintf(b, sizeof b, "From: %s", detected); tw_text(cr, b, tw_r(rx + 60, ry + bh - 40, 200, 24), 13, 0x777777, 0); }
	}
	if (speaker(cr, tw_id("say2", 0), tw_r(rx + 8, ry + bh - 50, 46, 44))) say(result, LC[dst]);
	if (result[0] && tw_button(tw_id("copy", 0), cr, tw_r(rx + bw - 110, ry + bh - 52, 100, 46), "Copy")) { tw_clip_set(result); tw_toast("Copied"); }
	/* speech speed */
	if (compact) goto dialogs;
	double sy2 = h - 70;
	char lab[80]; snprintf(lab, sizeof lab, "Speech speed: %d %%%s", pct(), pct() == 100 ? " (normal)" : "");
	tw_text(cr, lab, tw_r(pad, sy2 - 6, 300, 24), 15, 0x333333, 0);
	tw_slider(tw_id("speed", 0), cr, tw_r(pad + 250, sy2 - 14, cw - 250 - 130, 40), &speed);
	if (tw_button(tw_id("m1", 0), cr, tw_r(w - pad - 120, sy2 - 12, 56, 40), "−") && pct() > 1) speed = (pct() - 2) / 99.0;
	if (tw_button(tw_id("p1", 0), cr, tw_r(w - pad - 58, sy2 - 12, 56, 40), "+") && pct() < 100) speed = pct() / 99.0;
	{ static int last = -1; if (last != pct()) { char v[8]; snprintf(v, sizeof v, "%d", pct()); tw_cfg_set("tr_speed", v); last = pct(); } }
dialogs:
	if (pick_src) { int k = tw_dialog_list(cr, &pick_src, "Translate from", LN, NL, src); if (k >= 0) { src = k; result[0] = 0; } }
	if (pick_dst) { int k = tw_dialog_list(cr, &pick_dst, "Translate to", LN + 1, NL - 1, dst - 1); if (k >= 0) { dst = k + 1; if (text[0]) translate(); } }
	tw_toast_draw(cr);
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-translate", "Translate")) return 1;
	gst_init(NULL, NULL); curl_global_init(CURL_GLOBAL_DEFAULT);
	speed = (atoi(tw_cfg("tr_speed", "100")) - 1) / 99.0; if (speed < 0) speed = 0; if (speed > 1) speed = 1;
	if (argc > 1) snprintf(text, sizeof text, "%s", argv[1]);
	tw_run(frame);
	return 0;
}
