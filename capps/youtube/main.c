#include <stdint.h>
/* TabWizDE YouTube: the P3110's YouTube app (4.x tablet, holo) in C, on public Invidious / Piped / yt2009 servers.
 * Pictures: ics-youtube (the user's firmware). Player: the same controls (round play button, prev|play|next pill
 * in full screen, red scrubber, HQ / CC / full-screen icons) over our own GStreamer playback. */
#define _GNU_SOURCE
#include "yt.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define YT "ics-youtube/"
#define RED 0xcc181e
#define GREY 0x9a9a9a

/* ------------------------------------------------------------------ state */
enum { PG_FEED, PG_WATCH };
static int page = PG_FEED;
static char kind[24] = "trending", query[256], search_buf[256];
static bool search_open, drawer_open, menu_open, about_open, quality_open, boost_open;
static yt_list feed; static int feed_gen; static bool feed_loading, feed_more; static char feed_err[300]; static int feed_page;
static yt_list history;

/* watch */
static char cur_id[16], cur_title[300], cur_author[120];
static int cur_len;
static yt_info info; static bool info_loading; static int watch_gen;
static tw_video *vid; static yt_streams *streams; static bool stream_busy; static char stream_label[300], play_err[300], play_msg[300];
static double play_t; static unsigned watchdog;
static bool fullscreen, hq; static double ctl_until; static bool seeking; static double seek_v;
static char back_ids[32][16]; static int back_n;
static bool play_only;    /* opened with --play URL (from the browser) */

static const struct { const char *kind, *name, *icon; } CATS[] = {
	{ "trending", "Trending", YT "ic_drawer_yt_trending" }, { "popular", "Most popular", YT "ic_drawer_yt_popular" },
	{ "music", "Music", YT "ic_drawer_yt_music" }, { "gaming", "Gaming", YT "ic_drawer_yt_games" },
	{ "news", "News", YT "ic_drawer_yt_news" }, { "movies", "Film", YT "ic_drawer_yt_film" },
	{ "history", "History", YT "ic_stack_history" },
};
#define NCATS (int)(sizeof CATS / sizeof CATS[0])

static void fmt_views(char *o, size_t n, long v) {
	if (v >= 1000000) snprintf(o, n, "%.1fM views", v / 1e6); else if (v >= 1000) snprintf(o, n, "%ldK views", v / 1000); else if (v > 0) snprintf(o, n, "%ld views", v); else o[0] = 0;
}

/* ------------------------------------------------------------------ history (local) */
static char hist_path[600];
static void history_load(void) {
	snprintf(hist_path, sizeof hist_path, "%s/yt-history.json", tw_config_dir());
	char *t = tw_read_file(hist_path, NULL); if (!t) return;
	json_object *a = json_tokener_parse(t); free(t);
	if (a && json_object_is_type(a, json_type_array))
		for (size_t i = 0; i < json_object_array_length(a); i++) {
			json_object *o = json_object_array_get_idx(a, i), *v; yt_vid x = { 0 };
			if (json_object_object_get_ex(o, "id", &v)) snprintf(x.id, sizeof x.id, "%s", json_object_get_string(v));
			x.title = strdup(json_object_object_get_ex(o, "t", &v) ? json_object_get_string(v) : "");
			x.author = strdup(json_object_object_get_ex(o, "a", &v) ? json_object_get_string(v) : "");
			x.when = strdup("");
			if (json_object_object_get_ex(o, "l", &v)) x.len = json_object_get_int(v);
			if (strlen(x.id) == 11) yt_list_add(&history, &x); else { free(x.title); free(x.author); free(x.when); }
		}
	if (a) json_object_put(a);
}
static void history_add(const char *id, const char *title, const char *author, int len) {
	for (int i = 0; i < history.n; i++) if (!strcmp(history.v[i].id, id)) {
		yt_vid x = history.v[i]; memmove(&history.v[1], &history.v[0], i * sizeof x); history.v[0] = x; goto save;
	}
	{
		yt_vid x = { 0 }; snprintf(x.id, sizeof x.id, "%s", id); x.title = strdup(title); x.author = strdup(author); x.when = strdup(""); x.len = len;
		yt_list_add(&history, &x); x = history.v[history.n - 1]; memmove(&history.v[1], &history.v[0], (history.n - 1) * sizeof x); history.v[0] = x;
		while (history.n > 100) { history.n--; free(history.v[history.n].title); free(history.v[history.n].author); free(history.v[history.n].when); if (history.v[history.n].img) cairo_surface_destroy(history.v[history.n].img); }
	}
save:;
	json_object *a = json_object_new_array();
	for (int i = 0; i < history.n; i++) {
		json_object *o = json_object_new_object();
		json_object_object_add(o, "id", json_object_new_string(history.v[i].id));
		json_object_object_add(o, "t", json_object_new_string(history.v[i].title));
		json_object_object_add(o, "a", json_object_new_string(history.v[i].author));
		json_object_object_add(o, "l", json_object_new_int(history.v[i].len));
		json_object_array_add(a, o);
	}
	const char *s = json_object_to_json_string(a); tw_write_file(hist_path, s, strlen(s)); json_object_put(a);
}

/* ------------------------------------------------------------------ thumbnails (threads, at most 4 at a time) */
struct tjob { char id[16], url[600]; int w, h; cairo_surface_t *s; };
static int thumbs_running;
static void assign_thumb(yt_list *l, struct tjob *j) {
	for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, j->id) && l->v[i].img_state == 1) {
		if (j->s && !l->v[i].img) { l->v[i].img = cairo_surface_reference(j->s); l->v[i].img_state = 2; }
		else if (!j->s) l->v[i].img_state = 3;
	}
}
static void thumb_work(void *d) { struct tjob *j = d; j->s = yt_thumb_load(j->id, j->url, j->w, j->h); }
static void thumb_done(void *d) {
	struct tjob *j = d; thumbs_running--;
	assign_thumb(&feed, j); assign_thumb(&info.related, j); assign_thumb(&history, j);
	if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want_thumb(yt_vid *v, int w, int h) {
	if (v->img_state || thumbs_running >= 4) return;
	v->img_state = 1; thumbs_running++;
	struct tjob *j = calloc(1, sizeof *j);
	snprintf(j->id, sizeof j->id, "%s", v->id); snprintf(j->url, sizeof j->url, "%s", v->thumb); j->w = w; j->h = h;
	tw_thread(thumb_work, thumb_done, j);
}
static void draw_thumb(cairo_t *cr, yt_vid *v, tw_rect r) {
	tw_fill_rect(cr, r, 0x000000);
	if (v->img) {
		double iw = cairo_image_surface_get_width(v->img), ih = cairo_image_surface_get_height(v->img);
		double k = fmax(r.w / iw, r.h / ih);
		cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
		cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, v->img, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr);
		cairo_restore(cr);
	} else {
		if (!tw_pic_fit(cr, YT "ic_no_thumb", r)) {}
		want_thumb(v, (int)r.w, (int)r.h);
	}
	if (v->len > 0) {
		char t[16]; tw_fmt_time(t, sizeof t, v->len);
		double tw = tw_text_w(t, 12, TW_BOLD) + 8;
		tw_fill_rect(cr, tw_r(r.x + r.w - tw - 4, r.y + r.h - 22, tw, 18), 0xbf000000);
		tw_text(cr, t, tw_r(r.x + r.w - tw - 4, r.y + r.h - 22, tw, 18), 12, 0xffffff, TW_CENTER | TW_MIDDLE | TW_BOLD);
	}
}

/* ------------------------------------------------------------------ feeds */
struct fjob { yt_query q; yt_list out; bool ok; char err[300]; int gen; };
static void feed_work(void *d) { struct fjob *j = d; j->ok = yt_feed(&j->q, &j->out, j->err, sizeof j->err); }
static void feed_done(void *d) {
	struct fjob *j = d;
	if (j->gen == feed_gen) {
		feed_loading = false;
		for (int i = 0; i < j->out.n; i++) {
			bool dup = false; for (int k = 0; k < feed.n; k++) if (!strcmp(feed.v[k].id, j->out.v[i].id)) dup = true;
			if (dup) { free(j->out.v[i].title); free(j->out.v[i].author); free(j->out.v[i].when); continue; }
			yt_list_add(&feed, &j->out.v[i]);
		}
		free(j->out.v);
		feed_more = !strcmp(j->q.kind, "search") && j->out.n > 0 && feed_page < 10;
		if (!j->ok && !feed.n) snprintf(feed_err, sizeof feed_err, "%s", j->err);
	} else yt_list_free(&j->out);
	free(j); tw_redraw();
}
static void load_feed(const char *k_in, const char *q_in, bool more) {
	char k[24], q[256]; snprintf(k, sizeof k, "%s", k_in); snprintf(q, sizeof q, "%s", q_in ? q_in : "");   /* callers pass kind / query themselves */
	if (!more) { feed_gen++; yt_list_free(&feed); feed_page = 0; feed_err[0] = 0; tw_scroll_to(tw_id("feed", 0), 0); snprintf(kind, sizeof kind, "%s", k); snprintf(query, sizeof query, "%s", q); }
	else feed_page++;
	if (!strcmp(k, "history")) { feed_loading = false; return; }
	if (!srv_ready()) { feed_loading = true; return; }   /* waits for the first server check */
	feed_loading = true;
	struct fjob *j = calloc(1, sizeof *j);
	snprintf(j->q.kind, sizeof j->q.kind, "%s", kind); snprintf(j->q.q, sizeof j->q.q, "%s", query); j->q.page = feed_page; j->gen = feed_gen;
	tw_thread(feed_work, feed_done, j);
}

/* ------------------------------------------------------------------ playback */
static void stop_video(void) {
	tw_timer_stop(watchdog); watchdog = 0;
	if (vid) { tw_video_free(vid); vid = NULL; tw_media_clear(); }
}
struct sjob { yt_streams *s; char video[2048], audio[2048], label[300]; bool ok; int gen; };
static void stream_work(void *d) { struct sjob *j = d; j->ok = yt_streams_next(j->s, j->video, sizeof j->video, j->audio, sizeof j->audio, j->label, sizeof j->label); }
static void next_stream(void);
static int audio_tries, vgen;
/* 0.14: a picture but no sound 6 s after the start (a server's audio stream that does not decode): the next stream */
static void audio_check_cb(void *d) {
	if (!vid || (intptr_t)d != vgen) return;      /* an older video's check */
	if (!tw_video_started(vid)) { tw_timer(3000, false, audio_check_cb, d); return; }
	if (tw_video_audio_buffers(vid) > 0 || audio_tries >= 3) return;
	audio_tries++;
	tw_log("picture but no sound from %s: next stream (%d)", stream_label, audio_tries);
	snprintf(play_msg, sizeof play_msg, "No sound from this server, trying another…");
	next_stream();
}
static void watchdog_cb(void *d) {
	watchdog = 0;
	if (!vid || tw_video_started(vid)) return;
	tw_log("no picture from %s after %.0f s: next server", stream_label, (tw_now() - play_t) / 1000);
	next_stream();
}
static void stream_done(void *d) {
	struct sjob *j = d; stream_busy = false;
	if (j->gen != watch_gen) { yt_streams_free(j->s); free(j); return; }
	if (j->ok) {
		snprintf(stream_label, sizeof stream_label, "%s", j->label);
		snprintf(play_msg, sizeof play_msg, "Connecting to %s…", j->label);
		tw_log("playing %s from %s", cur_id, j->label);
		tw_video_set_boost(atof(tw_cfg("yt_boost", "2")));
		vid = tw_video_new(j->video, j->audio[0] ? j->audio : NULL);
		play_t = tw_now();
		/* the watchdog grows with the quality and the length (big files take a server longer) */
		int ms = (hq ? 35000 : 25000) + (cur_len > 1800 ? 10000 : 0);
		watchdog = tw_timer(ms, false, watchdog_cb, NULL);
		tw_timer(6000, false, audio_check_cb, (void *)(intptr_t)++vgen);
		ctl_until = tw_now() + 3000;
	} else {
		snprintf(play_err, sizeof play_err, "No server gave a working stream. Looking for other servers; tap Refresh in a moment.");
		tw_log("no stream for %s: fetching the server list again", cur_id);
		srv_refresh_now();   /* the known ones failed: find others */
	}
	free(j); tw_redraw();
}
static void next_stream(void) {
	stop_video();
	if (!streams || stream_busy) return;
	stream_busy = true; play_err[0] = 0;
	snprintf(play_msg, sizeof play_msg, "Finding a server…");
	struct sjob *j = calloc(1, sizeof *j); j->s = streams; j->gen = watch_gen;
	tw_thread(stream_work, stream_done, j);
}
static void start_streams(void) {
	stop_video();
	if (streams && !stream_busy) yt_streams_free(streams);   /* a busy one is freed by its job */
	streams = yt_streams_new(cur_id, info.srv[0] ? info.srv : NULL, hq, cur_len); audio_tries = 0;
	stream_busy = false; next_stream();
}

struct ijob { char id[16]; yt_info info; bool ok; char err[200]; int gen; };
static void info_work(void *d) { struct ijob *j = d; j->ok = yt_video_info(j->id, &j->info, j->err, sizeof j->err); }
static void info_done(void *d) {
	struct ijob *j = d;
	if (j->gen == watch_gen) {
		info_loading = false; yt_info_free(&info); info = j->info;
		if (j->ok) {
			if (!cur_title[0] && info.title) snprintf(cur_title, sizeof cur_title, "%s", info.title);
			if (!cur_author[0] && info.author) snprintf(cur_author, sizeof cur_author, "%s", info.author);
			if (!cur_len) cur_len = info.len;
			history_add(cur_id, cur_title, cur_author, cur_len);
			tw_set_title(cur_title);
		}
	} else yt_info_free(&j->info);
	free(j); tw_redraw();
}
static void open_video(const char *id, const char *title, const char *author, int len, bool push) {
	if (push && page == PG_WATCH && cur_id[0] && back_n < 32) snprintf(back_ids[back_n++], 16, "%s", cur_id);
	watch_gen++;
	snprintf(cur_id, sizeof cur_id, "%s", id);
	snprintf(cur_title, sizeof cur_title, "%s", title ? title : ""); snprintf(cur_author, sizeof cur_author, "%s", author ? author : ""); cur_len = len;
	yt_info_free(&info); info_loading = true; play_err[0] = 0;
	page = PG_WATCH; tw_scroll_to(tw_id("watch", 0), 0); tw_scroll_to(tw_id("related", 0), 0);
	struct ijob *j = calloc(1, sizeof *j); snprintf(j->id, sizeof j->id, "%s", id); j->gen = watch_gen;
	tw_thread(info_work, info_done, j);
	if (srv_ready()) start_streams();
	if (title && title[0]) history_add(id, title, author ? author : "", len);
}
static void leave_watch(void) {
	watch_gen++; stop_video();
	if (streams && !stream_busy) yt_streams_free(streams);
	streams = NULL; fullscreen = false; page = PG_FEED; tw_set_title("YouTube");
	if (play_only) tw_quit();
}
static bool on_back(void) {
	if (menu_open || about_open || quality_open || boost_open) { menu_open = about_open = quality_open = boost_open = false; return true; }
	if (fullscreen) { fullscreen = false; return true; }
	if (search_open) { search_open = false; tw_focus(0); return true; }
	if (drawer_open) { drawer_open = false; return true; }
	if (page == PG_WATCH) {
		if (back_n > 0) { back_n--; char id[16]; snprintf(id, sizeof id, "%s", back_ids[back_n]); open_video(id, "", "", 0, false); return true; }
		leave_watch(); return true;
	}
	return false;
}

/* ------------------------------------------------------------------ drawing: home */
static void draw_bg(cairo_t *cr, const char *pic) {
	cairo_surface_t *s = tw_img(pic);
	if (s) { cairo_pattern_t *p = cairo_pattern_create_for_surface(s); cairo_pattern_set_extend(p, CAIRO_EXTEND_REPEAT); cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p); }
	else { cairo_set_source_rgb(cr, 0.1, 0.1, 0.1); cairo_paint(cr); }
}
static void action_bar(cairo_t *cr, int w) {
	tw_rect r = tw_r(0, 0, w, TW_AB_H);
	if (!tw_9(cr, "ics-framework/ab_solid_dark_holo", r)) tw_fill_rect(cr, r, 0x1b1b1b);
	double x = 8;
	bool showup = page == PG_WATCH || (!tw_land() && page == PG_FEED);
	if (showup) { tw_pic(cr, "ics-framework/ic_ab_back_holo_dark", x, (TW_AB_H - 32) / 2.0); x += 14; }
	tw_rect logo = tw_r(0, 0, x + 100, TW_AB_H);
	if (tw_held(tw_id("logo", 0), logo)) tw_9(cr, "ics-framework/list_pressed_holo_dark", logo);
	if (tw_tap(tw_id("logo", 0), logo)) {
		if (page == PG_WATCH) leave_watch();
		else if (!tw_land()) drawer_open = !drawer_open;
	}
	tw_pic(cr, YT "ic_youtube_actionbar", x + 4, (TW_AB_H - 40) / 2.0);
	if (search_open) {
		tw_rect fr = tw_r(x + 110, 6, w - x - 110 - 70, TW_AB_H - 12);
		tw_9(cr, YT "textfield_search_selected_holo_dark", fr);
		if (tw_entry(tw_id("search", 0), tw_r(fr.x + 4, fr.y, fr.w - 8, fr.h), search_buf, sizeof search_buf, "Search YouTube", 18) && search_buf[0]) {
			tw_focus(0); search_open = false; page = PG_FEED; load_feed("search", search_buf, false);
		}
		if (tw_ab_action(tw_id("abs", 1), cr, 0, "ics-framework/ic_menu_close_clear_cancel")) { search_open = false; tw_focus(0); }
		if (!tw_img("ics-framework/ic_menu_close_clear_cancel")) tw_text(cr, "✕", tw_r(w - 64, 0, 64, TW_AB_H), 22, 0xffffff, TW_CENTER | TW_MIDDLE);
		return;
	}
	if (tw_ab_overflow(tw_id("abo", 0), cr)) menu_open = true;
	if (tw_ab_action(tw_id("abs", 0), cr, 1, YT "ic_menu_search_holo_dark")) { search_open = true; tw_focus(tw_id("search", 0)); }
}
static void drawer(cairo_t *cr, tw_rect r) {
	cairo_surface_t *bg = tw_img(YT "bg_drawer");
	if (bg) { cairo_save(cr); cairo_translate(cr, r.x, r.y); cairo_scale(cr, 1, r.h / 400.0); cairo_pattern_t *p = cairo_pattern_create_for_surface(bg); cairo_pattern_set_extend(p, CAIRO_EXTEND_REPEAT); cairo_set_source(cr, p); cairo_rectangle(cr, 0, 0, r.w, 400); cairo_fill(cr); cairo_pattern_destroy(p); cairo_restore(cr); }
	else tw_fill_rect(cr, r, 0x1e1e1e);
	double y = r.y + 8;
	tw_text(cr, "YOUTUBE", tw_r(r.x + 16, y, r.w - 32, 28), 13, GREY, TW_MIDDLE | TW_BOLD); y += 32;
	for (int i = 0; i < NCATS; i++) {
		tw_rect ir = tw_r(r.x, y, r.w, 56);
		bool sel = page == PG_FEED && !strcmp(kind, CATS[i].kind);
		if (sel) tw_9(cr, YT "bg_drawer_selected", ir);
		if (tw_held(tw_id("cat", i), ir)) tw_9(cr, "ics-framework/list_pressed_holo_dark", ir);
		if (tw_tap(tw_id("cat", i), ir)) { if (page == PG_WATCH) leave_watch(); load_feed(CATS[i].kind, NULL, false); drawer_open = false; }
		tw_pic_fit(cr, CATS[i].icon, tw_r(ir.x + 14, ir.y + 12, 32, 32));
		tw_text(cr, CATS[i].name, tw_r(ir.x + 58, ir.y, ir.w - 66, ir.h), 17, 0xe8e8e8, TW_MIDDLE);
		y += 56;
	}
}
static void video_cards(cairo_t *cr, tw_rect area, yt_list *l, int sid) {
	int cols = area.w >= 700 ? 3 : 2; double gap = 14, cw = (area.w - gap * (cols + 1)) / cols, th = cw * 9 / 16, ch = th + 70;
	int rows = (l->n + cols - 1) / cols;
	double content = rows * (ch + gap) + gap + (feed_more ? 60 : 0);
	double off = tw_scroll_begin(cr, sid, area, content);
	for (int i = 0; i < l->n; i++) {
		int c = i % cols, rw = i / cols;
		tw_rect cr_ = tw_r(area.x + gap + c * (cw + gap), area.y + gap + rw * (ch + gap) - off, cw, ch);
		if (cr_.y + cr_.h < area.y || cr_.y > area.y + area.h) continue;
		yt_vid *v = &l->v[i];
		int id = tw_id("card", i + sid * 7);
		bool pr = tw_held(id, cr_);
		tw_9(cr, pr ? YT "item_frame_pressed_holo" : YT "item_frame_default_holo", tw_r(cr_.x - 5, cr_.y - 5, cr_.w + 10, cr_.h + 10));
		if (tw_tap(id, cr_)) open_video(v->id, v->title, v->author, v->len, false);
		draw_thumb(cr, v, tw_r(cr_.x, cr_.y, cr_.w, th));
		tw_text(cr, v->title, tw_r(cr_.x + 6, cr_.y + th + 4, cr_.w - 12, 40), 15, 0xffffff, TW_WRAP);
		char meta[200], vw[40]; fmt_views(vw, sizeof vw, v->views);
		snprintf(meta, sizeof meta, "%s%s%s", v->author, vw[0] ? " · " : "", vw);
		tw_text(cr, meta, tw_r(cr_.x + 6, cr_.y + th + 46, cr_.w - 12, 18), 12, GREY, 0);
	}
	/* more search results near the end */
	if (feed_more && !feed_loading && off + area.h > content - 400 && l == &feed) load_feed(kind, query, true);
	if (feed_loading && l->n) tw_spinner(cr, area.x + area.w / 2, area.y + content - off - 30, 40);
	tw_scroll_end(cr);
}
static void feed_page_draw(cairo_t *cr, int w, int h) {
	double top = TW_AB_H, left = tw_land() ? 260 : 0;
	tw_rect area = tw_r(left, top, w - left, h - top);
	yt_list *l = !strcmp(kind, "history") ? &history : &feed;
	/* title of the list */
	const char *title = !strcmp(kind, "search") ? query : NULL;
	for (int i = 0; i < NCATS && !title; i++) if (!strcmp(kind, CATS[i].kind)) title = CATS[i].name;
	tw_rect hr = tw_r(area.x, area.y, area.w, 44);
	tw_text(cr, title ? title : "", tw_r(hr.x + 16, hr.y, hr.w - 32, hr.h), 20, 0xffffff, TW_MIDDLE | TW_LIGHT);
	tw_fill_rect(cr, tw_r(hr.x + 12, hr.y + hr.h - 2, hr.w - 24, 1), 0x40ffffff);
	area.y += 44; area.h -= 44;
	if (l->n) video_cards(cr, area, l, tw_id("feed", 0));
	else if (feed_loading || (!srv_ready() && strcmp(kind, "history"))) {
		tw_spinner(cr, area.x + area.w / 2, area.y + area.h / 2 - 20, 56);
		tw_text(cr, srv_ready() ? "Loading…" : srv_status(), tw_r(area.x, area.y + area.h / 2 + 24, area.w, 30), 16, GREY, TW_CENTER);
		if (!srv_ready() || !feed_loading) {}
	} else {
		const char *msg = !strcmp(kind, "history") ? "Videos you watch appear here." : feed_err[0] ? "Nothing to show. The servers did not answer." : "No videos";
		tw_text(cr, msg, tw_r(area.x + 20, area.y + area.h / 2 - 40, area.w - 40, 30), 17, GREY, TW_CENTER);
		if (strcmp(kind, "history") && tw_button(tw_id("retry", 0), cr, tw_r(area.x + area.w / 2 - 90, area.y + area.h / 2, 180, 48), "Retry")) {
			if (!srv_alive(SRV_INV) && !srv_alive(SRV_PIPED)) srv_refresh_now();
			load_feed(kind, query, false);
		}
	}
	if (tw_land()) drawer(cr, tw_r(0, top, 260, h - top));
}

/* ------------------------------------------------------------------ "YouTube plays": lock screen, panel, headset (MPRIS) */
static bool on_back(void);
static void media_action(const char *a) {
	if (!vid) return;
	if (!strcmp(a, "PlayPause")) tw_video_play(vid, !tw_video_playing(vid));
	else if (!strcmp(a, "Play")) tw_video_play(vid, true);
	else if (!strcmp(a, "Pause") || !strcmp(a, "Stop")) tw_video_play(vid, false);
	else if (!strcmp(a, "Next") && info.related.n > 0) { yt_vid *n = &info.related.v[0]; char id[16], t[300], au[120]; snprintf(id, sizeof id, "%s", n->id); snprintf(t, sizeof t, "%s", n->title); snprintf(au, sizeof au, "%s", n->author); open_video(id, t, au, n->len, true); }
	else if (!strcmp(a, "Previous") && back_n > 0) on_back();
}
static void media_update(void) {
	tw_media_poll();
	static int last_st = -1; static char last_t[300]; static bool last_n, last_p, have_pic;
	int st = vid && tw_video_started(vid) ? (tw_video_playing(vid) ? 1 : 2) : 0;
	bool n = info.related.n > 0, p = back_n > 0, newt = strcmp(last_t, cur_title);
	if (newt) have_pic = false;
	cairo_surface_t *pic = NULL;
	if (st && !have_pic) { pic = tw_video_snapshot(vid); have_pic = pic != NULL; }   /* the video's own picture */
	if (st == last_st && !newt && n == last_n && p == last_p && !pic) return;
	last_st = st; last_n = n; last_p = p; snprintf(last_t, sizeof last_t, "%s", cur_title);
	if (!st && !vid) tw_media_clear(); else tw_media_set(cur_title, cur_author, pic, st ? st : 2, p, n, media_action);
	if (pic) cairo_surface_destroy(pic);
}

static void media_tick(void *ud) { (void)ud; media_update(); }

/* ------------------------------------------------------------------ drawing: player */
static void player(cairo_t *cr, tw_rect r) {
	tw_video_draw(vid, cr, r);
	media_update();
	double now = tw_now();
	int st = vid ? tw_video_state(vid) : 0;
	bool started = vid && tw_video_started(vid);
	if (vid && st == -1 && !stream_busy) { tw_log("player error from %s: %s", stream_label, tw_video_error(vid)); next_stream(); }
	/* tap: show / hide the controls */
	int pid = tw_id("player", 0);
	if (tw_tap(pid, r)) ctl_until = now < ctl_until ? 0 : now + 3500;
	bool paused = vid && !tw_video_playing(vid);
	bool show = !started || paused || now < ctl_until || seeking || st == 2;
	if (!show) { if (vid) tw_animate(); return; }
	if (now < ctl_until) tw_animate();
	double k = fmin(1.0, r.w / 900.0); if (!fullscreen) k = fmin(k, r.h / 420.0); if (k < 0.7) k = 0.7;
	double cx = r.x + r.w / 2, cy = r.y + r.h / 2;
	/* loading / errors */
	if (play_err[0]) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr);
		tw_pic(cr, YT "ic_unavailable", cx - 24, cy - 90);
		tw_text(cr, play_err, tw_r(r.x + 30, cy - 36, r.w - 60, 60), 16, 0xffffff, TW_CENTER | TW_WRAP);
		if (tw_button(tw_id("pretry", 0), cr, tw_r(cx - 80, cy + 30, 160, 46), "Retry")) { srv_refresh_now(); start_streams(); }
		return;
	}
	if (!started) {
		tw_spinner(cr, cx, cy - 10, 64 * k + 16);
		tw_text(cr, stream_busy ? play_msg : vid ? play_msg : "Loading…", tw_r(r.x + 20, cy + 40 * k + 10, r.w - 40, 24), 14, 0xdddddd, TW_CENTER);
		return;
	}
	/* bottom: gradient, time, scrubber, HQ / CC / full screen */
	double bh = 64;
	tw_pic_fill(cr, YT "video_gradient_overlay", tw_r(r.x, r.y + r.h - bh * 2, r.w, bh * 2));
	double pos = seeking ? seek_v * tw_video_len(vid) : tw_video_pos(vid), len = tw_video_len(vid);
	char a[16], b[16]; tw_fmt_time(a, sizeof a, pos); tw_fmt_time(b, sizeof b, len);
	double by = r.y + r.h - bh / 2 - 4;
	tw_text(cr, a, tw_r(r.x + 10, by - 12, 64, 24), 14, 0xffffff, TW_MIDDLE | TW_RIGHT);
	double icons = 3 * 44 + 10;
	double sx0 = r.x + 84, sx1 = r.x + r.w - icons - 76;
	tw_text(cr, b, tw_r(sx1 + 10, by - 12, 60, 24), 14, 0xffffff, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(sx0, by - 2, sx1 - sx0, 4), 0x80ffffff);
	double bf = tw_video_buffered(vid); if (bf > 0) tw_fill_rect(cr, tw_r(sx0, by - 2, (sx1 - sx0) * bf, 4), 0xb0ffffff);
	double f = len > 0 ? pos / len : 0;
	tw_fill_rect(cr, tw_r(sx0, by - 2, (sx1 - sx0) * f, 4), RED);
	tw_rect seek = tw_r(sx0 - 16, by - 24, sx1 - sx0 + 32, 48);
	double px, py;
	int sid = tw_id("seek", 0);
	if (tw_drag(sid, seek, NULL, NULL) && tw_pointer(&px, &py)) { seeking = true; seek_v = fmax(0, fmin(1, (px - sx0) / (sx1 - sx0))); ctl_until = now + 3500; }
	else if (seeking) { seeking = false; tw_video_seek(vid, seek_v * len); }
	double kx = sx0 + (sx1 - sx0) * (seeking ? seek_v : f);
	if (!tw_pic(cr, seeking ? YT "scrubber_control_pressed" : YT "scrubber_control_normal", kx - 16, by - 16)) { tw_rgb(cr, RED); cairo_arc(cr, kx, by, 8, 0, 2 * M_PI); cairo_fill(cr); }
	double ix = r.x + r.w - icons;
	if (tw_icon_button(tw_id("hq", 0), cr, tw_r(ix, by - 22, 44, 44), hq ? YT "ic_vidcontrol_hq_on" : YT "ic_vidcontrol_hq_off")) {
		hq = !hq; tw_cfg_set("yt_hq", hq ? "1" : "0"); double at = tw_video_pos(vid); start_streams(); (void)at; ctl_until = now + 3500;
		tw_toast(hq ? "High quality (480p) where a server gives it" : "Normal quality (360p)");
	}
	tw_icon_button(tw_id("cc", 0), cr, tw_r(ix + 44, by - 22, 44, 44), YT "ic_vidcontrol_cc_off");
	if (tw_icon_button(tw_id("fs", 0), cr, tw_r(ix + 88, by - 22, 44, 44), fullscreen ? YT "ic_vidcontrol_fullscreen_on" : YT "ic_vidcontrol_fullscreen_off")) { fullscreen = !fullscreen; ctl_until = now + 3500; }
	/* centre: round play button; in full screen the prev | play | next pill */
	const char *icon = st == 2 ? YT "ic_vidcontrol_reload" : paused ? YT "ic_vidcontrol_play" : YT "ic_vidcontrol_pause";
	bool have_next = info.related.n > 0, have_prev = back_n > 0;
	if (fullscreen) {
		double lw = 98 * k, mw = 133 * k, hh = 134 * k, x0 = cx - (lw * 2 + mw) / 2, y0 = cy - hh / 2;
		tw_pic_fill(cr, YT "bg_vidcontrol_full_left", tw_r(x0, y0, lw, hh));
		tw_pic_fill(cr, YT "bg_vidcontrol_full_middle", tw_r(x0 + lw, y0, mw, hh));
		tw_pic_fill(cr, YT "bg_vidcontrol_full_right", tw_r(x0 + lw + mw, y0, lw, hh));
		tw_rect pr = tw_r(x0, y0, lw, hh), nr = tw_r(x0 + lw + mw, y0, lw, hh), mr = tw_r(x0 + lw, y0, mw, hh);
		tw_pic_fit(cr, have_prev ? YT "ic_vidcontrol_prev" : YT "ic_vidcontrol_prev_disabled", tw_r(pr.x + 20 * k, pr.y, pr.w - 20 * k, pr.h));
		tw_pic_fit(cr, have_next ? YT "ic_vidcontrol_next" : YT "ic_vidcontrol_next_disabled", tw_r(nr.x, nr.y, nr.w - 20 * k, nr.h));
		tw_pic_fit(cr, icon, mr);
		if (have_prev && tw_tap(tw_id("prev", 0), pr)) { on_back(); fullscreen = true; }
		if (have_next && tw_tap(tw_id("next", 0), nr)) { yt_vid *n = &info.related.v[0]; char id[16]; snprintf(id, sizeof id, "%s", n->id); char t[300]; snprintf(t, sizeof t, "%s", n->title); open_video(id, t, n->author, n->len, true); fullscreen = true; }
		if (tw_tap(tw_id("play", 0), mr)) { if (st == 2) tw_video_play(vid, true); else tw_video_play(vid, paused); ctl_until = now + 3500; }
	} else {
		double d = 133 * k; tw_rect mr = tw_r(cx - d / 2, cy - d / 2, d, d);
		tw_pic_fill(cr, YT "bg_vidcontrol_middle", mr); tw_pic_fit(cr, icon, mr);
		if (tw_tap(tw_id("play", 0), mr)) { if (st == 2) tw_video_play(vid, true); else tw_video_play(vid, paused); ctl_until = now + 3500; }
	}
}

/* ------------------------------------------------------------------ drawing: watch page */
static double info_block(cairo_t *cr, double x, double y, double w, bool measure) {
	double y0 = y;
	const char *t = cur_title[0] ? cur_title : info.title ? info.title : "";
	double th = tw_text_h(t, w, 20, 0);
	if (!measure) tw_text(cr, t, tw_r(x, y, w, th), 20, 0xffffff, TW_WRAP);
	y += th + 6;
	char vw[40], meta[300]; fmt_views(vw, sizeof vw, info.views);
	snprintf(meta, sizeof meta, "%s%s%s%s%s", cur_author[0] ? cur_author : info.author ? info.author : "", vw[0] ? "  ·  " : "", vw, info.when && info.when[0] ? "  ·  " : "", info.when ? info.when : "");
	if (!measure) tw_text(cr, meta, tw_r(x, y, w, 20), 14, GREY, 0);
	y += 26;
	if (info.likes > 0) {
		char lk[40]; snprintf(lk, sizeof lk, "%ld", info.likes);
		if (!measure) { tw_pic(cr, YT "ic_like", x, y); tw_text(cr, lk, tw_r(x + 36, y, 120, 32), 14, 0xdddddd, TW_MIDDLE); }
		y += 40;
	}
	if (info_loading && !measure) tw_spinner(cr, x + 20, y + 20, 32);
	if (info.desc && info.desc[0]) {
		if (!measure) tw_fill_rect(cr, tw_r(x, y, w, 1), 0x30ffffff);
		y += 10;
		double dh = fmin(tw_text_h(info.desc, w, 14, 0), 600);
		if (!measure) tw_text(cr, info.desc, tw_r(x, y, w, dh), 14, 0xcccccc, TW_WRAP);
		y += dh + 10;
	}
	return y - y0;
}
static void related_rows(cairo_t *cr, tw_rect area, double y, double off, bool measure, double *hout) {
	double rh = 84, yy = y;
	if (!measure) tw_text(cr, info.related.n ? "Related videos" : "", tw_r(area.x + 12, yy - off, area.w - 24, 30), 15, GREY, TW_MIDDLE | TW_BOLD);
	yy += 34;
	for (int i = 0; i < info.related.n; i++) {
		tw_rect rr = tw_r(area.x, yy - off, area.w, rh);
		yy += rh;
		if (measure || rr.y + rr.h < area.y || rr.y > area.y + area.h) continue;
		yt_vid *v = &info.related.v[i];
		int id = tw_id("rel", i);
		if (tw_row(id, cr, rr)) { char vid_[16], t[300], a[120]; int l = v->len; snprintf(vid_, sizeof vid_, "%s", v->id); snprintf(t, sizeof t, "%s", v->title); snprintf(a, sizeof a, "%s", v->author); open_video(vid_, t, a, l, true); return; }
		draw_thumb(cr, v, tw_r(rr.x + 10, rr.y + 8, 120, 68));
		tw_text(cr, v->title, tw_r(rr.x + 140, rr.y + 8, rr.w - 150, 40), 14, 0xffffff, TW_WRAP);
		tw_text(cr, v->author, tw_r(rr.x + 140, rr.y + 52, rr.w - 150, 18), 12, GREY, 0);
	}
	if (hout) *hout = yy - y;
}
static void watch_page_draw(cairo_t *cr, int w, int h) {
	if (fullscreen) { player(cr, tw_r(0, 0, w, h)); return; }
	double top = TW_AB_H;
	if (tw_land()) {
		double pw = fmin(w * 0.62, (h - top - 20) * 16 / 9.0), ph = pw * 9 / 16;
		tw_rect pr = tw_r(12, top + 12, pw, ph);
		tw_9(cr, YT "video_frame", tw_r(pr.x - 6, pr.y - 6, pr.w + 12, pr.h + 12));
		player(cr, pr);
		/* under the player: title and description (scroll) */
		tw_rect ia = tw_r(12, pr.y + ph + 8, pw, h - (pr.y + ph + 8));
		double ih = info_block(cr, 0, 0, pw - 8, true);
		double off = tw_scroll_begin(cr, tw_id("watch", 0), ia, ih + 20);
		info_block(cr, ia.x + 4, ia.y + 6 - off, pw - 8, false);
		tw_scroll_end(cr);
		/* right: related */
		tw_rect ra = tw_r(pw + 30, top, w - pw - 30, h - top);
		double rh; related_rows(cr, ra, 0, 0, true, &rh);
		double roff = tw_scroll_begin(cr, tw_id("related", 0), ra, rh + 10);
		related_rows(cr, ra, ra.y + 6, roff, false, NULL);
		tw_scroll_end(cr);
	} else {
		double pw = w, ph = pw * 9 / 16;
		tw_rect pr = tw_r(0, top, pw, ph);
		player(cr, pr);
		tw_rect sa = tw_r(0, top + ph, w, h - top - ph);
		double ih = info_block(cr, 0, 0, w - 24, true), rh; related_rows(cr, sa, 0, 0, true, &rh);
		double off = tw_scroll_begin(cr, tw_id("watch", 0), sa, ih + rh + 30);
		info_block(cr, 12, sa.y + 10 - off, w - 24, false);
		related_rows(cr, sa, sa.y + 20 + ih, off, false, NULL);
		tw_scroll_end(cr);
	}
}

/* ------------------------------------------------------------------ frame */
static bool was_ready;
static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	if (!was_ready && srv_ready()) {
		was_ready = true;
		if (page == PG_FEED && !feed.n) load_feed(kind, query, false);
		if (page == PG_WATCH && !streams) start_streams();
	}
	if (!srv_ready()) tw_animate();
	draw_bg(cr, page == PG_WATCH ? YT "bg_yt_watch_holo" : YT "bg_yt_home_holo");
	if (page == PG_WATCH) watch_page_draw(cr, w, h); else feed_page_draw(cr, w, h);
	if (!fullscreen) action_bar(cr, w);
	/* portrait: the guide slides over the list */
	if (drawer_open && !tw_land() && page == PG_FEED) {
		tw_rect dr = tw_r(0, TW_AB_H, fmin(300, w * 0.8), h - TW_AB_H);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_rectangle(cr, 0, TW_AB_H, w, h - TW_AB_H); cairo_fill(cr);
		tw_layer_push(tw_r(0, TW_AB_H, w, h - TW_AB_H));
		drawer(cr, dr);
		if (tw_tap(tw_id("drawer-out", 0), tw_r(dr.w, TW_AB_H, w - dr.w, h - TW_AB_H))) drawer_open = false;
		tw_layer_pop();
	}
	/* keys: space = play / pause, f = full screen, arrows = seek */
	if (page == PG_WATCH && vid && !tw_focused()) {
		tw_key k;
		while (tw_next_key(&k)) {
			if (k.sym == XKB_KEY_space) tw_video_play(vid, !tw_video_playing(vid));
			else if (k.sym == XKB_KEY_f) fullscreen = !fullscreen;
			else if (k.sym == XKB_KEY_Right) tw_video_seek(vid, tw_video_pos(vid) + 10);
			else if (k.sym == XKB_KEY_Left) tw_video_seek(vid, fmax(0, tw_video_pos(vid) - 10));
		}
	}
	const char *items[] = { "Refresh", "Quality", "Servers", "About", "Volume boost" };
	int m = tw_menu(cr, &menu_open, w - 260, TW_AB_H, items, 5);
	if (m == 0) { if (page == PG_WATCH) start_streams(); else load_feed(kind, query, false); }
	else if (m == 1) quality_open = true;
	else if (m == 2) { srv_refresh_now(); tw_toast("Checking the servers again…"); }
	else if (m == 3) about_open = true;
	else if (m == 4) boost_open = true;
	{ static const char *bk[] = { "1", "1.5", "2", "3" }, *bn[] = { "Off", "1.5 x", "2 x (default)", "3 x" };
	  int cur = 2; for (int i = 0; i < 4; i++) if (!strcmp(tw_cfg("yt_boost", "2"), bk[i])) cur = i;
	  int b = tw_dialog_list(cr, &boost_open, "Volume boost", bn, 4, cur);
	  if (b >= 0 && b != cur) { tw_cfg_set("yt_boost", bk[b]); if (page == PG_WATCH) start_streams(); } }
	const char *q[] = { "Normal (360p)", "High (480p where possible)" };
	int qs = tw_dialog_list(cr, &quality_open, "Quality", q, 2, hq ? 1 : 0);
	if (qs >= 0 && (qs == 1) != hq) { hq = qs == 1; tw_cfg_set("yt_hq", hq ? "1" : "0"); if (page == PG_WATCH) start_streams(); }
	static const char *ok[] = { "OK" };
	char about[600]; snprintf(about, sizeof about, "Videos come from public Invidious, Piped and yt2009 servers (list: notPipe.json). Every stream is checked before playing; a server that does not answer is skipped.\n\n%s", srv_status());
	tw_dialog(cr, &about_open, "YouTube", about, ok, 1);
	tw_toast_draw(cr);
}

static bool on_close(void) { stop_video(); return true; }

static bool id_from_url(const char *u, char *out) {
	const char *keys[] = { "v=", "youtu.be/", "shorts/", "live/", "embed/" };
	for (int i = 0; i < 5; i++) {
		const char *p = strstr(u, keys[i]); if (!p) continue;
		p += strlen(keys[i]); int n = 0;
		while (n < 11 && p[n] && (isalnum((unsigned char)p[n]) || p[n] == '-' || p[n] == '_')) n++;
		if (n == 11) { memcpy(out, p, 11); out[11] = 0; return true; }
	}
	if (strlen(u) == 11) { snprintf(out, 12, "%s", u); return true; }
	return false;
}

int main(int argc, char **argv) {
	if (argc > 1 && !strcmp(argv[1], "--probe")) return srv_probe_cli(argc > 2 && !strcmp(argv[2], "--refresh"));
	if (!tw_init(argc, argv, "goya-youtube", "YouTube")) return 1;
	tw_on_back(on_back); tw_on_close(on_close);
	hq = tw_cfg("yt_hq", "0")[0] == '1';
	history_load();
	srv_init();
	char id[16];
	if (argc > 2 && !strcmp(argv[1], "--play") && id_from_url(argv[2], id)) { play_only = true; open_video(id, "", "", 0, false); }
	else load_feed("trending", NULL, false);
	tw_timer(500, true, media_tick, NULL);   /* behind the lock screen no frame is drawn: keep its music card live */
	tw_run(frame);
	stop_video();
	return 0;
}
