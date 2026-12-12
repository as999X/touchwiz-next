/* TabWizDE AI — ChatGPT, Claude and Gemini in one Android 4 (holo dark) app.
 * Two ways to use your account:
 *  - with your API key (Settings in the app): the app talks to the provider's API itself, the answer comes in word by
 *    word (OpenAI chat completions, Anthropic messages, Google Gemini streamGenerateContent; server-sent events)
 *  - "Open the website": chatgpt.com / claude.ai / gemini.google.com in TabWizDE's browser, signed in as usual
 * Chats are kept in ~/.config/goya/ai/chats.json, the keys in ~/.config/goya/ai/keys.json (only you can read it). */
#define _GNU_SOURCE
#include "tw.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>

enum { P_OPENAI, P_CLAUDE, P_GEMINI, NP };
static const char *PNAME[NP] = { "ChatGPT", "Claude", "Gemini" };
static const char *PSITE[NP] = { "https://chatgpt.com", "https://claude.ai", "https://gemini.google.com" };
static const char *PKEYURL[NP] = { "platform.openai.com/api-keys", "console.anthropic.com (API keys)", "aistudio.google.com/apikey" };
static const char *PDEFM[NP] = { "gpt-4o-mini", "claude-haiku-5-5", "gemini-2.5-flash" };
static char key[NP][200], model[NP][80];

#define MAXM 200
typedef struct { bool user; char *text; } msg;
typedef struct { char title[80]; int prov; msg m[MAXM]; int n; } chat;
static chat C[60]; static int NC, cur = -1;
static char input[4000];

/* streaming state (a worker thread fills it) */
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static char *sbuf; static size_t slen, scap; static bool busy, sdone; static char serr[300]; static unsigned stimer;
static volatile bool stop_req;

static char dir_[600];
static const char *path(const char *f) { static char p[700]; snprintf(p, sizeof p, "%s/%s", dir_, f); return p; }

/* ------------------------------------------------------------------ storage */
static void save_keys(void) {
	json_object *o = json_object_new_object();
	for (int i = 0; i < NP; i++) { json_object *p = json_object_new_object();
		json_object_object_add(p, "key", json_object_new_string(key[i])); json_object_object_add(p, "model", json_object_new_string(model[i]));
		json_object_object_add(o, PNAME[i], p); }
	json_object_to_file_ext(path("keys.json"), o, JSON_C_TO_STRING_PRETTY); chmod(path("keys.json"), 0600); json_object_put(o);
}
static void load_keys(void) {
	for (int i = 0; i < NP; i++) snprintf(model[i], sizeof model[i], "%s", PDEFM[i]);
	json_object *o = json_object_from_file(path("keys.json")); if (!o) return;
	for (int i = 0; i < NP; i++) { json_object *p, *v;
		if (json_object_object_get_ex(o, PNAME[i], &p)) {
			if (json_object_object_get_ex(p, "key", &v)) snprintf(key[i], sizeof key[i], "%s", json_object_get_string(v));
			if (json_object_object_get_ex(p, "model", &v) && json_object_get_string_len(v)) snprintf(model[i], sizeof model[i], "%s", json_object_get_string(v));
		} }
	json_object_put(o);
}
static void save_chats(void) {
	json_object *a = json_object_new_array();
	for (int i = 0; i < NC; i++) {
		json_object *c = json_object_new_object(), *ms = json_object_new_array();
		json_object_object_add(c, "title", json_object_new_string(C[i].title)); json_object_object_add(c, "prov", json_object_new_int(C[i].prov));
		for (int k = 0; k < C[i].n; k++) { json_object *m = json_object_new_object();
			json_object_object_add(m, "user", json_object_new_boolean(C[i].m[k].user)); json_object_object_add(m, "text", json_object_new_string(C[i].m[k].text ? C[i].m[k].text : ""));
			json_object_array_add(ms, m); }
		json_object_object_add(c, "msgs", ms); json_object_array_add(a, c);
	}
	json_object_to_file_ext(path("chats.json"), a, JSON_C_TO_STRING_PLAIN); chmod(path("chats.json"), 0600); json_object_put(a);
}
static void load_chats(void) {
	json_object *a = json_object_from_file(path("chats.json")); if (!a) return;
	for (size_t i = 0; i < json_object_array_length(a) && NC < 60; i++) {
		json_object *c = json_object_array_get_idx(a, i), *v, *ms; chat *ch = &C[NC++];
		if (json_object_object_get_ex(c, "title", &v)) snprintf(ch->title, sizeof ch->title, "%s", json_object_get_string(v));
		if (json_object_object_get_ex(c, "prov", &v)) ch->prov = json_object_get_int(v) % NP;
		if (json_object_object_get_ex(c, "msgs", &ms)) for (size_t k = 0; k < json_object_array_length(ms) && ch->n < MAXM; k++) {
			json_object *m = json_object_array_get_idx(ms, k), *u, *t;
			ch->m[ch->n].user = json_object_object_get_ex(m, "user", &u) && json_object_get_boolean(u);
			ch->m[ch->n].text = strdup(json_object_object_get_ex(m, "text", &t) ? json_object_get_string(t) : ""); ch->n++;
		}
	}
	json_object_put(a);
}
static void new_chat(int prov) {
	if (NC == 60) { for (int k = 0; k < C[59].n; k++) free(C[59].m[k].text); NC--; }
	memmove(&C[1], &C[0], NC * sizeof *C); NC++;
	memset(&C[0], 0, sizeof C[0]); C[0].prov = prov; snprintf(C[0].title, sizeof C[0].title, "New chat");
	cur = 0;
}

/* ------------------------------------------------------------------ the request (worker thread) */
static void s_add(const char *t, size_t n) {
	pthread_mutex_lock(&mx);
	if (slen + n + 1 > scap) { scap = (slen + n + 1) * 2; sbuf = realloc(sbuf, scap); }
	memcpy(sbuf + slen, t, n); slen += n; sbuf[slen] = 0;
	pthread_mutex_unlock(&mx);
}
typedef struct { int prov; char line[65536]; size_t ll; char raw[4096]; size_t rl; } rx;
static void sse_line(rx *r, const char *ln) {
	if (strncmp(ln, "data:", 5)) return;
	const char *d = ln + 5; while (*d == ' ') d++;
	if (!strcmp(d, "[DONE]")) return;
	json_object *o = json_tokener_parse(d); if (!o) return;
	json_object *a, *b, *c, *t;
	if (r->prov == P_OPENAI) {
		if (json_object_object_get_ex(o, "choices", &a) && (b = json_object_array_get_idx(a, 0)) && json_object_object_get_ex(b, "delta", &c) && json_object_object_get_ex(c, "content", &t) && json_object_get_string(t))
			s_add(json_object_get_string(t), json_object_get_string_len(t));
	} else if (r->prov == P_CLAUDE) {
		if (json_object_object_get_ex(o, "delta", &a) && json_object_object_get_ex(a, "text", &t)) s_add(json_object_get_string(t), json_object_get_string_len(t));
		if (json_object_object_get_ex(o, "error", &a) && json_object_object_get_ex(a, "message", &t)) { pthread_mutex_lock(&mx); snprintf(serr, sizeof serr, "%s", json_object_get_string(t)); pthread_mutex_unlock(&mx); }
	} else {
		if (json_object_object_get_ex(o, "candidates", &a) && (b = json_object_array_get_idx(a, 0)) && json_object_object_get_ex(b, "content", &c) && json_object_object_get_ex(c, "parts", &a))
			for (size_t i = 0; i < json_object_array_length(a); i++) if (json_object_object_get_ex(json_object_array_get_idx(a, i), "text", &t)) s_add(json_object_get_string(t), json_object_get_string_len(t));
	}
	json_object_put(o);
}
static size_t on_data(char *p, size_t sz, size_t nm, void *ud) {
	rx *r = ud; size_t n = sz * nm;
	if (r->rl + n < sizeof r->raw) { memcpy(r->raw + r->rl, p, n); r->rl += n; }   /* the start of a non-stream error reply */
	for (size_t i = 0; i < n; i++) {
		if (p[i] == '\n') { r->line[r->ll] = 0; if (r->ll && r->line[r->ll - 1] == '\r') r->line[r->ll - 1] = 0; sse_line(r, r->line); r->ll = 0; }
		else if (r->ll < sizeof r->line - 1) r->line[r->ll++] = p[i];
	}
	return stop_req ? 0 : n;
}
typedef struct { int prov; char *body; char url[600]; char hdr[3][300]; } job;
static void work(void *d) {
	job *j = d; rx *r = calloc(1, sizeof *r); r->prov = j->prov;
	CURL *c = curl_easy_init(); struct curl_slist *h = NULL;
	for (int i = 0; i < 3; i++) if (j->hdr[i][0]) h = curl_slist_append(h, j->hdr[i]);
	h = curl_slist_append(h, "Content-Type: application/json");
	curl_easy_setopt(c, CURLOPT_URL, j->url); curl_easy_setopt(c, CURLOPT_HTTPHEADER, h); curl_easy_setopt(c, CURLOPT_POSTFIELDS, j->body);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data); curl_easy_setopt(c, CURLOPT_WRITEDATA, r);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L); curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L); curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 90L);
	CURLcode rc = curl_easy_perform(c); long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
	if (r->ll) { r->line[r->ll] = 0; sse_line(r, r->line); }
	pthread_mutex_lock(&mx);
	if (rc != CURLE_OK && !stop_req) snprintf(serr, sizeof serr, "No connection: %s", curl_easy_strerror(rc));
	else if (code >= 400) {   /* the provider's message, e.g. a wrong key or model */
		r->raw[r->rl < sizeof r->raw ? r->rl : sizeof r->raw - 1] = 0; json_object *o = json_tokener_parse(r->raw), *e, *m;
		const char *t = NULL;
		if (o && json_object_object_get_ex(o, "error", &e)) t = json_object_object_get_ex(e, "message", &m) ? json_object_get_string(m) : json_object_get_string(e);
		snprintf(serr, sizeof serr, "%s answered %ld: %s", PNAME[j->prov], code, t ? t : r->raw);
		if (o) json_object_put(o);
	}
	sdone = true; pthread_mutex_unlock(&mx);
	curl_slist_free_all(h); curl_easy_cleanup(c); free(r);
}
static void work_done(void *d) { job *j = d; free(j->body); free(j); }

static void send_msg(void) {
	if (busy || !input[0] || cur < 0) return;
	chat *ch = &C[cur]; int p = ch->prov;
	if (!key[p][0]) { tw_toast("Add your API key first (Settings), or open the website"); return; }
	if (ch->n >= MAXM - 2) { tw_toast("This chat is full: start a new one"); return; }
	ch->m[ch->n++] = (msg){ true, strdup(input) };
	if (ch->n == 1) { snprintf(ch->title, sizeof ch->title, "%.70s", input); }
	input[0] = 0;
	json_object *b = json_object_new_object(), *arr = json_object_new_array();
	for (int k = 0; k < ch->n; k++) {
		json_object *m = json_object_new_object();
		if (p == P_GEMINI) {
			json_object_object_add(m, "role", json_object_new_string(ch->m[k].user ? "user" : "model"));
			json_object *parts = json_object_new_array(), *pt = json_object_new_object();
			json_object_object_add(pt, "text", json_object_new_string(ch->m[k].text)); json_object_array_add(parts, pt);
			json_object_object_add(m, "parts", parts);
		} else {
			json_object_object_add(m, "role", json_object_new_string(ch->m[k].user ? "user" : "assistant"));
			json_object_object_add(m, "content", json_object_new_string(ch->m[k].text));
		}
		json_object_array_add(arr, m);
	}
	job *j = calloc(1, sizeof *j); j->prov = p;
	if (p == P_OPENAI) {
		json_object_object_add(b, "model", json_object_new_string(model[p])); json_object_object_add(b, "messages", arr); json_object_object_add(b, "stream", json_object_new_boolean(1));
		snprintf(j->url, sizeof j->url, "https://api.openai.com/v1/chat/completions"); snprintf(j->hdr[0], sizeof j->hdr[0], "Authorization: Bearer %s", key[p]);
	} else if (p == P_CLAUDE) {
		json_object_object_add(b, "model", json_object_new_string(model[p])); json_object_object_add(b, "max_tokens", json_object_new_int(2048));
		json_object_object_add(b, "messages", arr); json_object_object_add(b, "stream", json_object_new_boolean(1));
		snprintf(j->url, sizeof j->url, "https://api.anthropic.com/v1/messages"); snprintf(j->hdr[0], sizeof j->hdr[0], "x-api-key: %s", key[p]);
		snprintf(j->hdr[1], sizeof j->hdr[1], "anthropic-version: 2023-06-01");
	} else {
		json_object_object_add(b, "contents", arr);
		snprintf(j->url, sizeof j->url, "https://generativelanguage.googleapis.com/v1beta/models/%s:streamGenerateContent?alt=sse", model[p]);
		snprintf(j->hdr[0], sizeof j->hdr[0], "x-goog-api-key: %s", key[p]);
	}
	j->body = strdup(json_object_to_json_string_ext(b, JSON_C_TO_STRING_PLAIN)); json_object_put(b);
	pthread_mutex_lock(&mx); slen = 0; if (sbuf) sbuf[0] = 0; serr[0] = 0; sdone = false; pthread_mutex_unlock(&mx);
	ch->m[ch->n++] = (msg){ false, strdup("") };
	busy = true; stop_req = false;
	tw_thread(work, work_done, j);
	tw_scroll_to(tw_id("chat", 0), 1e9);
	save_chats();
}
static void poll_stream(void *d) {
	if (!busy || cur < 0) return;
	chat *ch = &C[cur]; msg *m = &ch->m[ch->n - 1];
	pthread_mutex_lock(&mx);
	if (sbuf && strcmp(m->text, sbuf)) { free(m->text); m->text = strdup(sbuf); tw_scroll_to(tw_id("chat", 0), 1e9); }
	bool done = sdone; char e[300]; snprintf(e, sizeof e, "%s", serr);
	pthread_mutex_unlock(&mx);
	if (done) {
		busy = false;
		if (e[0] && !m->text[0]) { free(m->text); m->text = tw_strdup_printf("⚠ %s", e); }
		save_chats();
	}
	tw_redraw();
}

/* ------------------------------------------------------------------ models list (Choose model) */
static char *mlist[200]; static int nml; static bool mlist_open, mlist_busy; static int mlist_prov;
static void models_work(void *d) {
	int p = mlist_prov; char url[400], hd[2][300] = { "", "" };
	if (p == P_OPENAI) { snprintf(url, sizeof url, "https://api.openai.com/v1/models"); snprintf(hd[0], sizeof hd[0], "Authorization: Bearer %s", key[p]); }
	else if (p == P_CLAUDE) { snprintf(url, sizeof url, "https://api.anthropic.com/v1/models?limit=100"); snprintf(hd[0], sizeof hd[0], "x-api-key: %s", key[p]); snprintf(hd[1], sizeof hd[1], "anthropic-version: 2023-06-01"); }
	else { snprintf(url, sizeof url, "https://generativelanguage.googleapis.com/v1beta/models?pageSize=200"); snprintf(hd[0], sizeof hd[0], "x-goog-api-key: %s", key[p]); }
	CURL *c = curl_easy_init(); struct curl_slist *h = NULL; for (int i = 0; i < 2; i++) if (hd[i][0]) h = curl_slist_append(h, hd[i]);
	char *buf = NULL; size_t len = 0; FILE *mf = open_memstream(&buf, &len);
	curl_easy_setopt(c, CURLOPT_URL, url); curl_easy_setopt(c, CURLOPT_HTTPHEADER, h); curl_easy_setopt(c, CURLOPT_WRITEDATA, mf); curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
	curl_easy_perform(c); fclose(mf); curl_slist_free_all(h); curl_easy_cleanup(c);
	json_object *o = buf ? json_tokener_parse(buf) : NULL, *a;
	nml = 0;
	if (o && (json_object_object_get_ex(o, "data", &a) || json_object_object_get_ex(o, "models", &a)))
		for (size_t i = 0; i < json_object_array_length(a) && nml < 200; i++) {
			json_object *m = json_object_array_get_idx(a, i), *id;
			if (!(json_object_object_get_ex(m, "id", &id) || json_object_object_get_ex(m, "name", &id))) continue;
			const char *s = json_object_get_string(id); if (!strncmp(s, "models/", 7)) s += 7;
			if (p == P_GEMINI && !strstr(s, "gemini")) continue;
			if (p == P_OPENAI && !(strstr(s, "gpt") || s[0] == 'o')) continue;
			mlist[nml++] = strdup(s);
		}
	if (o) json_object_put(o);
	free(buf);
}
static void models_done(void *d) { mlist_busy = false; if (nml) mlist_open = true; else tw_toast("No models: check the API key"); tw_redraw(); }

/* ------------------------------------------------------------------ drawing */
static bool settings_open, prov_open, chats_open, del_open;
static int ed_prov;
static void open_site(int p) { char *c = tw_strdup_printf("goya-browser '%s'", PSITE[p]); tw_spawn(c); free(c); }

static double bubble(cairo_t *cr, msg *m, double y, double w, bool draw) {
	double maxw = fmin(w * 0.78, 760), pad = 14, fs = 17;
	double th = tw_text_h(m->text[0] ? m->text : "…", maxw - 2 * pad, fs, TW_WRAP);
	double bw = maxw, bh = th + 2 * pad, x = m->user ? w - bw - 16 : 16;
	if (draw) {
		cairo_save(cr);
		tw_round_rect(cr, tw_r(x, y, bw, bh), 4);
		if (m->user) cairo_set_source_rgb(cr, 0x0d / 255.0, 0x5d / 255.0, 0x84 / 255.0); else cairo_set_source_rgb(cr, 0.17, 0.17, 0.18);
		cairo_fill(cr);
		if (!m->user) { cairo_set_source_rgb(cr, 0x33 / 255.0, 0xb5 / 255.0, 0xe5 / 255.0); cairo_rectangle(cr, x, y, 3, bh); cairo_fill(cr); }
		tw_text(cr, m->text[0] ? m->text : "…", tw_r(x + pad, y + pad, bw - 2 * pad, th), fs, 0xf2f2f2, TW_WRAP);
		cairo_restore(cr);
	}
	return bh + 12;
}
static void chat_list(cairo_t *cr, tw_rect r) {
	cairo_set_source_rgb(cr, 0.09, 0.09, 0.1); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr);
	tw_section(cr, tw_r(r.x, r.y, r.w, 36), "CHATS");
	double y0 = r.y + 36, sy = tw_scroll_begin(cr, tw_id("chats", 0), tw_r(r.x, y0, r.w, r.h - 36), NC * TW_ROW_H);
	for (int i = 0; i < NC; i++) {
		tw_rect rr = tw_r(r.x, y0 + i * TW_ROW_H - sy, r.w, TW_ROW_H);
		if (i == cur) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.25); cairo_rectangle(cr, rr.x, rr.y, rr.w, rr.h); cairo_fill(cr); }
		if (tw_row(tw_id("chat-row", i), cr, rr) && !busy) { cur = i; chats_open = false; tw_scroll_to(tw_id("chat", 0), 1e9); }
		tw_text(cr, C[i].title, tw_r(rr.x + 16, rr.y + 10, rr.w - 32, 24), 16, 0xffffff, 0);
		tw_text(cr, PNAME[C[i].prov], tw_r(rr.x + 16, rr.y + 36, rr.w - 32, 20), 13, 0x9a9a9a, 0);
	}
	tw_scroll_end(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.08); cairo_rectangle(cr, r.x + r.w - 1, r.y, 1, r.h); cairo_fill(cr);
}
static void frame(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0.06, 0.06, 0.07); cairo_paint(cr);
	if (cur < 0 && NC) cur = 0;
	if (cur < 0) new_chat(atoi(tw_cfg("ai_prov", "1")) % NP);
	chat *ch = &C[cur];
	char title[120]; snprintf(title, sizeof title, "%s", PNAME[ch->prov]);
	bool land = w >= h && w >= 800;
	if (tw_actionbar(cr, "ics-framework/ic_menu_start_conversation", title, !land && chats_open)) chats_open = false;
	if (tw_ab_action(tw_id("new", 0), cr, 0, "ics-framework/ic_menu_add") && !busy) { new_chat(ch->prov); save_chats(); }
	if (tw_ab_action(tw_id("prov", 0), cr, 1, "ics-framework/ic_menu_sort_by_size")) prov_open = true;
	if (!land && tw_ab_action(tw_id("list", 0), cr, 2, "ics-framework/ic_menu_agenda")) chats_open = !chats_open;
	static bool menu_open; if (tw_ab_overflow(tw_id("ovf", 0), cr)) menu_open = true;
	double top = TW_AB_H, lw = land ? 280 : 0;
	if (land) chat_list(cr, tw_r(0, top, lw, h - top));
	if (!land && chats_open) { chat_list(cr, tw_r(0, top, w, h - top)); goto dialogs; }
	{
		double cx = lw, cw = w - lw, iy = h - 70, ch_h = iy - top;
		double tot = 16; for (int k = 0; k < ch->n; k++) tot += bubble(cr, &ch->m[k], 0, cw, false);
		cairo_save(cr); cairo_translate(cr, cx, 0);
		double sy = tw_scroll_begin(cr, tw_id("chat", 0), tw_r(0, top, cw, ch_h), tot);
		double y = top + 16 - sy;
		if (!ch->n) {
			tw_text(cr, key[ch->prov][0] ? "Ask anything." : "To chat here, add your API key in Settings (menu ⋮).\nOr use your account on the website:",
				tw_r(40, top + 40, cw - 80, 80), 18, 0xbbbbbb, TW_CENTER | TW_WRAP);
			char b[80]; snprintf(b, sizeof b, "Open %s website", PNAME[ch->prov]);
			if (tw_button(tw_id("site", 0), cr, tw_r(cw / 2 - 150, top + 140, 300, 48), b)) open_site(ch->prov);
		}
		for (int k = 0; k < ch->n; k++) y += bubble(cr, &ch->m[k], y, cw, true);
		if (busy) tw_spinner(cr, 40, y + 10, 28);
		tw_scroll_end(cr);
		/* input */
		cairo_set_source_rgb(cr, 0.12, 0.12, 0.13); cairo_rectangle(cr, 0, iy, cw, 70); cairo_fill(cr);
		bool enter = tw_entry(tw_id("in", 0), tw_r(12, iy + 10, cw - 140, 50), input, sizeof input, "Message", 18);
		if (busy) { if (tw_button(tw_id("stop", 0), cr, tw_r(cw - 120, iy + 10, 108, 50), "Stop")) stop_req = true; }
		else if (tw_button(tw_id("send", 0), cr, tw_r(cw - 120, iy + 10, 108, 50), "Send") || enter) send_msg();
		cairo_restore(cr);
	}
dialogs:
	if (menu_open) {
		const char *it[] = { "Settings (API keys, models)", "Open the website", "Delete this chat" };
		int k = tw_menu(cr, &menu_open, w - 300, TW_AB_H, it, 3);
		if (k == 0) { settings_open = true; ed_prov = ch->prov; }
		else if (k == 1) open_site(ch->prov);
		else if (k == 2) del_open = true;
	}
	if (prov_open) {
		int k = tw_dialog_list(cr, &prov_open, "AI", PNAME, NP, ch->prov);
		if (k >= 0) { char v[4]; snprintf(v, sizeof v, "%d", k); tw_cfg_set("ai_prov", v);
			if (ch->n) new_chat(k); else C[cur].prov = k; save_chats(); }
	}
	if (del_open) {
		const char *b[] = { "Cancel", "Delete" };
		int k = tw_dialog(cr, &del_open, "Delete chat", "This chat is removed from the tablet.", b, 2);
		if (k == 1 && !busy) { for (int i = 0; i < ch->n; i++) free(ch->m[i].text); memmove(&C[cur], &C[cur + 1], (NC - cur - 1) * sizeof *C); NC--; cur = NC ? 0 : -1; save_chats(); }
	}
	if (settings_open) {
		tw_rect pr = tw_r(fmax(10, w / 2.0 - 320), fmax(10, h / 2.0 - 230), fmin(640, w - 20), 460);
		tw_layer_push(tw_r(0, 0, w, h));
		cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
		tw_tap(tw_id("set-box", 0), pr);
		cairo_set_source_rgb(cr, 0.16, 0.16, 0.17); cairo_rectangle(cr, pr.x, pr.y, pr.w, pr.h); cairo_fill(cr);
		cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, pr.x, pr.y + 56, pr.w, 2); cairo_fill(cr);
		tw_text(cr, "Settings", tw_r(pr.x + 20, pr.y + 16, pr.w - 40, 28), 20, 0x33b5e5, 0);
		double tbw = (pr.w - 40) / NP;
		for (int i = 0; i < NP; i++) {
			tw_rect tb = tw_r(pr.x + 20 + i * tbw, pr.y + 70, tbw - 8, 44);
			if (tw_button(tw_id("ptab", i), cr, tb, PNAME[i])) ed_prov = i;
			if (i == ed_prov) { cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, tb.x, tb.y + tb.h, tb.w, 3); cairo_fill(cr); }
		}
		int p = ed_prov; char lab[200];
		snprintf(lab, sizeof lab, "API key (from %s)", PKEYURL[p]);
		tw_text(cr, lab, tw_r(pr.x + 20, pr.y + 130, pr.w - 40, 22), 15, 0xcccccc, 0);
		tw_entry_password();
		tw_entry(tw_id("key", p), tw_r(pr.x + 20, pr.y + 156, pr.w - 40, 48), key[p], sizeof key[p], "Paste the key here", 16);
		tw_text(cr, "Model", tw_r(pr.x + 20, pr.y + 218, pr.w - 40, 22), 15, 0xcccccc, 0);
		tw_entry(tw_id("model", p), tw_r(pr.x + 20, pr.y + 244, pr.w - 230, 48), model[p], sizeof model[p], PDEFM[p], 16);
		if (tw_button(tw_id("mlist", 0), cr, tw_r(pr.x + pr.w - 200, pr.y + 244, 180, 48), mlist_busy ? "Loading…" : "Choose…") && key[p][0] && !mlist_busy) {
			mlist_busy = true; mlist_prov = p; for (int i = 0; i < nml; i++) free(mlist[i]); nml = 0; tw_thread(models_work, models_done, NULL); }
		tw_text(cr, "The key stays on this tablet (~/.config/goya/ai, readable only by you) and goes only to the provider.",
			tw_r(pr.x + 20, pr.y + 306, pr.w - 40, 60), 13, 0x8a8a8a, TW_WRAP);
		if (tw_button(tw_id("site2", 0), cr, tw_r(pr.x + 20, pr.y + pr.h - 66, (pr.w - 60) / 2, 48), "Use the website instead")) { open_site(p); settings_open = false; }
		if (tw_button(tw_id("sdone", 0), cr, tw_r(pr.x + pr.w / 2 + 10, pr.y + pr.h - 66, (pr.w - 60) / 2, 48), "Done")) { save_keys(); settings_open = false; }
		tw_layer_pop();
		if (mlist_open) {
			int k = tw_dialog_list(cr, &mlist_open, "Models", (const char **)mlist, nml, -1);
			if (k >= 0) { snprintf(model[mlist_prov], sizeof model[mlist_prov], "%s", mlist[k]); save_keys(); }
		}
	}
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (mlist_open) { mlist_open = false; return true; }
	if (settings_open) { save_keys(); settings_open = false; return true; }
	if (prov_open || del_open) { prov_open = del_open = false; return true; }
	if (chats_open) { chats_open = false; return true; }
	return false;
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-ai", "AI")) return 1;
	curl_global_init(CURL_GLOBAL_DEFAULT);
	snprintf(dir_, sizeof dir_, "%s/ai", tw_config_dir()); mkdir(dir_, 0700);
	load_keys(); load_chats();
	stimer = tw_timer(120, true, poll_stream, NULL);
	tw_on_back(on_back);
	tw_run(frame);
	return 0;
}
