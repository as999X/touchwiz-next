/* TabWizDE Music player — the tablet music player (SecTabletMiniMusicPlayer / SecTabletMusicPlayer pictures) on
 * GStreamer (mpv is gone). Small window (pop-up from the ^ tray): the mini player (volume bar, title strip over the
 * album art, controller). Full screen: the song list on the left, the player on the right. The firmware's
 * "Over the Horizon" is always first. Songs from ~/Music and ~/Downloads; tags and covers read with GStreamer. */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

typedef struct { char *path, *title, *artist; double len; bool tagged; } song;
static song *S; static int NS, CS; static bool loaded;
static int cur = -1; static tw_video *pl; static double volume = 0.7;
static bool shuffle, show_list; static int repeat;   /* 0 off, 1 all, 2 one */
static cairo_surface_t *art; static int art_for = -2;

/* ------------------------------------------------------------------ pictures (mini player first, then full player) */
static const char *pk(const char *n) {
	static char b[4][160]; static int i; i = (i + 1) & 3;
	snprintf(b[i], 160, "ics-sectabletminimusicplayer/%s", n); if (tw_img(b[i])) return b[i];
	snprintf(b[i], 160, "ics-sectabletmusicplayer/%s", n); return b[i];
}
static bool put(cairo_t *cr, const char *n, tw_rect r) { return tw_9(cr, pk(n), r); }

/* ------------------------------------------------------------------ library */
static bool is_audio(const char *n) {
	static const char *e[] = { ".mp3", ".ogg", ".oga", ".opus", ".flac", ".m4a", ".aac", ".wav", ".wma" };
	const char *d = strrchr(n, '.'); if (!d) return false;
	for (size_t i = 0; i < sizeof e / sizeof *e; i++) if (!strcasecmp(d, e[i])) return true;
	return false;
}
static void add_song(const char *p, const char *title, const char *artist) {
	if (NS == CS) S = realloc(S, (CS = CS ? CS * 2 : 64) * sizeof *S);
	song *s = &S[NS++]; memset(s, 0, sizeof *s); s->path = strdup(p);
	char t[300]; const char *b = strrchr(p, '/'); snprintf(t, sizeof t, "%s", b ? b + 1 : p); char *d = strrchr(t, '.'); if (d) *d = 0;
	s->title = strdup(title ? title : t); s->artist = strdup(artist ? artist : "<Unknown>"); s->tagged = title != NULL;
}
static void walk(const char *d, int depth) {
	if (depth > 5 || NS > 3000) return;
	struct dirent **nl; int n = scandir(d, &nl, NULL, alphasort); if (n < 0) return;
	for (int i = 0; i < n; i++) {
		if (nl[i]->d_name[0] != '.') {
			char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", d, nl[i]->d_name); struct stat st;
			if (!stat(p, &st)) { if (S_ISDIR(st.st_mode)) walk(p, depth + 1); else if (is_audio(p)) add_song(p, NULL, NULL); }
		}
		free(nl[i]);
	}
	free(nl);
}
static void scan(void *ud) {
	(void)ud; const char *home = getenv("HOME"); char p[PATH_MAX];
	const char *oth[2] = { "%s/.local/share/goya/touchwiz/sounds/ics-framework_over_the_horizon.ogg", "/usr/local/share/goya/touchwiz/sounds/ics-framework_over_the_horizon.ogg" };
	for (int i = 0; i < 2; i++) { snprintf(p, sizeof p, oth[i], home); if (!access(p, R_OK)) { add_song(p, "Over the Horizon", "Samsung"); break; } }
	snprintf(p, sizeof p, "%s/Music", home); walk(p, 0);
	snprintf(p, sizeof p, "%s/Downloads", home); walk(p, 0);
}
static void scanned(void *ud);
/* tags: one song at a time with the GStreamer discoverer, in a thread */
typedef struct { int i; char *title, *artist; double len; } tagjob;
static bool tag_busy; static int tag_next;
static GstDiscoverer *disc;
static void tag_work(void *ud) {
	tagjob *j = ud; char *uri = g_filename_to_uri(S[j->i].path, NULL, NULL);
	if (!disc) disc = gst_discoverer_new(5 * GST_SECOND, NULL);
	GstDiscovererInfo *in = uri && disc ? gst_discoverer_discover_uri(disc, uri, NULL) : NULL;
	if (in) {
		const GstTagList *tl = gst_discoverer_info_get_tags(in);
		if (tl) { gst_tag_list_get_string(tl, GST_TAG_TITLE, &j->title); gst_tag_list_get_string(tl, GST_TAG_ARTIST, &j->artist); }
		j->len = gst_discoverer_info_get_duration(in) / 1e9;
		g_object_unref(in);
	}
	g_free(uri);
}
static void tag_more(void);
static void tag_done(void *ud) {
	tagjob *j = ud; song *s = &S[j->i];
	if (!s->tagged) {
		if (j->title && *j->title) { free(s->title); s->title = strdup(j->title); }
		if (j->artist && *j->artist) { free(s->artist); s->artist = strdup(j->artist); }
	}
	s->len = j->len; s->tagged = true;
	g_free(j->title); g_free(j->artist); free(j); tag_busy = false; tw_redraw(); tag_more();
}
static void tag_more(void) {
	while (tag_next < NS && S[tag_next].len > 0) tag_next++;
	if (tag_busy || tag_next >= NS) return;
	tagjob *j = calloc(1, sizeof *j); j->i = tag_next++; tag_busy = true; tw_thread(tag_work, tag_done, j);
}
static char open_arg[PATH_MAX];   /* goya-music FILE (My Files): play it */
static void play(int i);
static void scanned(void *ud) {
	(void)ud; loaded = true; tw_redraw(); tag_more();
	if (open_arg[0]) {
		int at = -1; for (int i = 0; i < NS; i++) if (!strcmp(S[i].path, open_arg)) at = i;
		if (at < 0) { add_song(open_arg, NULL, NULL); at = NS - 1; }
		play(at); open_arg[0] = 0;
	}
}

/* album art: cover.jpg / folder.jpg next to the song (embedded pictures: GStreamer image tag) */
typedef struct { int i; cairo_surface_t *s; } artjob;
static void art_work(void *ud) {
	artjob *j = ud; char d[PATH_MAX]; snprintf(d, sizeof d, "%s", S[j->i].path); char *sl = strrchr(d, '/'); if (sl) *sl = 0;
	const char *names[] = { "cover.jpg", "folder.jpg", "Cover.jpg", "Folder.jpg", "cover.png", "AlbumArt.jpg" };
	for (int k = 0; k < 6 && !j->s; k++) { char p[PATH_MAX + 20]; snprintf(p, sizeof p, "%s/%s", d, names[k]); if (!access(p, R_OK)) j->s = tw_load(p, 600, 600); }
	if (!j->s) {
		char *uri = g_filename_to_uri(S[j->i].path, NULL, NULL);
		GstDiscoverer *dd = gst_discoverer_new(5 * GST_SECOND, NULL);
		GstDiscovererInfo *in = uri && dd ? gst_discoverer_discover_uri(dd, uri, NULL) : NULL;
		if (in) {
			const GstTagList *tl = gst_discoverer_info_get_tags(in); GstSample *smp = NULL;
			if (tl && (gst_tag_list_get_sample(tl, GST_TAG_IMAGE, &smp) || gst_tag_list_get_sample(tl, GST_TAG_PREVIEW_IMAGE, &smp))) {
				GstBuffer *b = gst_sample_get_buffer(smp); GstMapInfo m;
				if (b && gst_buffer_map(b, &m, GST_MAP_READ)) {
					char tmp[PATH_MAX]; snprintf(tmp, sizeof tmp, "%s/music-art.img", tw_cache_dir()); mkdir(tw_cache_dir(), 0755);
					if (tw_write_file(tmp, (const char *)m.data, m.size)) j->s = tw_load(tmp, 600, 600);
					gst_buffer_unmap(b, &m);
				}
				gst_sample_unref(smp);
			}
			g_object_unref(in);
		}
		if (dd) g_object_unref(dd);
		g_free(uri);
	}
}
static void art_done(void *ud) { artjob *j = ud; if (j->i == cur) { if (art) cairo_surface_destroy(art); art = j->s; art_for = cur; } else if (j->s) cairo_surface_destroy(j->s); free(j); tw_redraw(); }

/* ------------------------------------------------------------------ playback */
static void play(int i) {
	if (i < 0 || i >= NS) return;
	if (pl) tw_video_free(pl);
	char *uri = g_filename_to_uri(S[i].path, NULL, NULL);
	pl = tw_video_new(uri, NULL); g_free(uri);
	tw_video_volume(pl, volume); tw_video_play(pl, true);
	cur = i; if (art) { cairo_surface_destroy(art); art = NULL; } art_for = -2;
	artjob *j = calloc(1, sizeof *j); j->i = i; tw_thread(art_work, art_done, j);
	tw_set_title(S[i].title); tw_redraw();
}
static void next(bool auto_) {
	if (!NS) return;
	if (auto_ && repeat == 2) { play(cur); return; }
	int n = shuffle ? rand() % NS : cur + 1;
	if (n >= NS) { if (auto_ && repeat == 0) { if (pl) { tw_video_free(pl); pl = NULL; } cur = -1; tw_redraw(); return; } n = 0; }
	play(n);
}
static void prev(void) { if (pl && tw_video_pos(pl) > 3) tw_video_seek(pl, 0); else play(cur > 0 ? cur - 1 : 0); }
static void toggle(void) { if (!pl) play(cur >= 0 ? cur : 0); else tw_video_play(pl, !tw_video_playing(pl)); }
static void media_update(void);
/* media_update here too: behind the lock screen or another app no frame is drawn, so the lock screen's and the
 * notification panel's player card never heard of the next song or of a pause from the headset */
static void tick(void *ud) { (void)ud; if (pl && tw_video_state(pl) == 2) next(true); media_update(); if (pl && tw_video_playing(pl)) tw_redraw(); }

/* ------------------------------------------------------------------ drawing */
static bool pbtn(cairo_t *cr, int id, tw_rect r, const char *pic) {
	bool h = tw_held(id, r); char n[120]; snprintf(n, sizeof n, "%s%s", pic, h ? "_p" : "");
	if (!put(cr, n, r)) put(cr, pic, r);
	return tw_tap(id, r);
}
static void list(cairo_t *cr, tw_rect R, bool full) {
	tw_fill_rect(cr, R, full ? 0xf5f5f5 : 0x1a1a1a);
	double hy = R.y, rh = R.h > 400 ? 69 : 56;
	if (full) {
		tw_fill_rect(cr, tw_r(R.x, R.y, R.w, 48), 0x2b2e33);
		char t[40]; snprintf(t, sizeof t, "Songs (%d)", NS);
		tw_text(cr, t, tw_r(R.x + 16, R.y, R.w - 260, 48), 19, 0xffffff, TW_MIDDLE | TW_BOLD);
		static const char *rp[3] = { "Repeat off", "Repeat all", "Repeat 1" };
		if (tw_button(tw_id("rep", 0), cr, tw_r(R.x + R.w - 250, R.y + 6, 120, 36), rp[repeat])) repeat = (repeat + 1) % 3;
		if (tw_button(tw_id("shuf", 0), cr, tw_r(R.x + R.w - 124, R.y + 6, 116, 36), shuffle ? "Shuffle on" : "Shuffle off")) shuffle = !shuffle;
		hy += 48;
	}
	tw_rect area = tw_r(R.x, hy, R.w, R.y + R.h - hy);
	if (!NS) {
		put(cr, "music_noitem", tw_r(R.x + R.w / 2 - 70, hy + 40, 140, 140));
		tw_text(cr, loaded ? "No music. Put songs in the Music folder." : "Looking for music…", tw_r(R.x + 10, hy + 200, R.w - 20, 24), 16, 0x808080, TW_CENTER);
		return;
	}
	double off = tw_scroll_begin(cr, tw_id("songs", 0), area, NS * rh);
	for (int i = 0; i < NS; i++) {
		double y = hy + i * rh - off; if (y + rh < hy || y > R.y + R.h) continue;
		tw_rect r = tw_r(R.x, y, R.w, rh);
		if (i == cur && !put(cr, "music_list_focus", r)) tw_fill_rect(cr, r, 0x4033b5e5);
		if (tw_row(tw_id("song", i), cr, r)) { play(i); if (!full) show_list = false; }
		uint32_t tc = full ? 0x222222 : 0xc8c8c8;
		tw_text(cr, S[i].title, tw_r(R.x + 17, y + 6, R.w - 120, rh * 0.5), 22 * rh / 69, tc, TW_MIDDLE);
		tw_text(cr, S[i].artist, tw_r(R.x + 17, y + rh * 0.5, R.w - 120, rh * 0.45), 16 * rh / 69, 0x8c8c8c, 0);
		if (i == cur && pl && tw_video_playing(pl)) { char e[40]; snprintf(e, sizeof e, "music_icon_eq0%d", 1 + (int)(tw_now() / 333) % 3); tw_pic(cr, pk(e), R.x + R.w - 62, y + rh / 2 - 10); tw_animate(); }
		else if (S[i].len > 0) { char t[16]; tw_fmt_time(t, sizeof t, S[i].len); tw_text(cr, t, tw_r(R.x + R.w - 100, y, 82, rh), 16 * rh / 69, 0x8c8c8c, TW_RIGHT | TW_MIDDLE); }
		tw_fill_rect(cr, tw_r(R.x + 10, y + rh - 1, R.w - 20, 1), 0x40808080);
	}
	tw_scroll_end(cr);
}
static void player(cairo_t *cr, tw_rect R, bool full) {
	double s = R.w / 430.0, vh = 56 * s, th = 31 * s, ch = 105 * s;
	if (vh + th + ch + 120 > R.h) { double s2 = R.h / 668.0; vh = 56 * s2; th = 31 * s2; ch = 105 * s2; s = s2; }
	/* volume bar */
	tw_rect vb = tw_r(R.x, R.y, R.w, vh);
	if (!put(cr, "music_controller_volume_bg", vb)) tw_fill_rect(cr, vb, 0x262626);
	double bw = vh * 77 / 56;
	if (pbtn(cr, tw_id("vdn", 0), tw_r(R.x + 6, R.y, bw, vh), "music_controller_vol_dn")) { volume = fmax(0, volume - 0.07); if (pl) tw_video_volume(pl, volume); }
	if (pbtn(cr, tw_id("vup", 0), tw_r(R.x + R.w - 6 - bw, R.y, bw, vh), "music_controller_vol_up")) { volume = fmin(1, volume + 0.07); if (pl) tw_video_volume(pl, volume); }
	double sx = R.x + 6 + bw + 8, sw = R.w - 2 * (6 + bw + 8);
	double f;
	if (tw_track(tw_id("vol", 0), tw_r(sx, R.y, sw, vh), &f)) { volume = f; if (pl) tw_video_volume(pl, volume); }
	if (!put(cr, "music_volume_bg", tw_r(sx, R.y + vh / 2 - 5, sw, 11))) tw_fill_rect(cr, tw_r(sx, R.y + vh / 2 - 2, sw, 4), 0x4d4d4d);
	put(cr, "music_volume_bar", tw_r(sx, R.y + vh / 2 - 5, fmax(1, sw * volume), 11));
	put(cr, "music_play_volume_point", tw_r(sx + sw * volume - 22 * s, R.y + vh / 2 - 22 * s, 44 * s, 44 * s));
	/* title strip, album art */
	double ay = R.y + vh, ah = R.h - vh - ch, asz = fmin(R.w, ah - th), ax = R.x + (R.w - asz) / 2;
	tw_fill_rect(cr, tw_r(R.x, ay, R.w, ah), 0x000000);
	song *sg = cur >= 0 && cur < NS ? &S[cur] : NULL;
	tw_rect ar = tw_r(ax, ay + th, asz, asz);
	if (art && art_for == cur) {
		double pw = cairo_image_surface_get_width(art), ph = cairo_image_surface_get_height(art), k = asz / fmax(pw, ph);
		cairo_save(cr); cairo_translate(cr, ax + (asz - pw * k) / 2, ay + th + (asz - ph * k) / 2); cairo_scale(cr, k, k);
		tw_unflip_surface(cr, art); cairo_set_source_surface(cr, art, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	} else if (!put(cr, "music_player_thumb_00", ar)) put(cr, "music_album_default", ar);
	tw_rect tr = tw_r(R.x, ay, R.w, th);
	if (!put(cr, "music_controller_title_bg", tr)) tw_fill_rect(cr, tr, 0x1a1a1a);
	char t[400];
	if (sg) snprintf(t, sizeof t, "%s  —  %s", sg->title, sg->artist); else snprintf(t, sizeof t, "%s", !NS ? (loaded ? "No music" : "Looking for music…") : "Tap ▶ to play");
	tw_text(cr, t, tw_r(R.x + 14, ay, R.w - 28, th), 15 * fmin(s, 1.1), 0xffffff, TW_CENTER | TW_MIDDLE);
	if (!full) {
		if (tw_tap(tw_id("strip", 0), tr)) show_list = !show_list;
		if (show_list) list(cr, tw_r(R.x, ay + th, R.w, ah - th), false);
		else if (tw_tap(tw_id("art", 0), ar)) show_list = true;
	}
	/* controller */
	double cy = R.y + R.h - ch;
	tw_rect cb = tw_r(R.x, cy, R.w, ch);
	if (!put(cr, "music_controller_bg", cb)) tw_fill_rect(cr, cb, 0x1f1f1f);
	double pos = pl ? tw_video_pos(pl) : 0, dur = pl ? tw_video_len(pl) : sg ? sg->len : 0;
	double px = R.x + 13 * s, pw = R.w - 26 * s;
	static bool seeking; static double sf;
	if (tw_track(tw_id("seek", 0), tw_r(px, cy, pw, 26 * s), &sf)) seeking = true;
	else if (seeking) { seeking = false; if (pl && dur > 0) tw_video_seek(pl, sf * dur); }
	double fr = seeking ? sf : dur > 0 ? fmin(pos / dur, 1) : 0;
	if (!put(cr, "music_controller_progressbar_bg", tw_r(px, cy + 7 * s, pw, 5 * s))) tw_fill_rect(cr, tw_r(px, cy + 7 * s, pw, 4), 0x4d4d4d);
	if (fr > 0) put(cr, "music_controller_progressbar", tw_r(px, cy + 7 * s, fmax(2, pw * fr), 5 * s));
	char a[16], b[16]; tw_fmt_time(a, sizeof a, seeking ? sf * dur : pos); tw_fmt_time(b, sizeof b, dur);
	tw_text(cr, a, tw_r(px, cy + 14 * s, 80, 20 * s), 15 * s, 0x0d82e3, 0);
	tw_text(cr, b, tw_r(px + pw - 80, cy + 14 * s, 80, 20 * s), 15 * s, 0xa0a0a0, TW_RIGHT);
	double bh = 70 * s, by = cy + ch - bh - 2 * s;
	bool playing = pl && tw_video_playing(pl);
	double tot = 77 * s + 70 * s + 77 * s + 2 * 29 * s, bx = R.x + (R.w - tot) / 2;
	if (pbtn(cr, tw_id("prev", 0), tw_r(bx, by, 77 * s, bh * 71 / 70), "music_controller_rew")) prev();
	bx += 77 * s + 29 * s;
	if (pbtn(cr, tw_id("play", 0), tw_r(bx, by, 70 * s, bh * 71 / 70), playing ? "music_controller_pause" : "music_controller_play")) toggle();
	bx += 70 * s + 29 * s;
	if (pbtn(cr, tw_id("next", 0), tw_r(bx, by, 77 * s, bh * 71 / 70), "music_controller_ff")) next(false);
}

/* "Music plays": lock screen, notification panel, headset (MPRIS) */
static void media_action(const char *a) {
	if (!strcmp(a, "PlayPause")) toggle();
	else if (!strcmp(a, "Play")) { if (!pl || !tw_video_playing(pl)) toggle(); }
	else if (!strcmp(a, "Pause") || !strcmp(a, "Stop")) { if (pl && tw_video_playing(pl)) tw_video_play(pl, false); }
	else if (!strcmp(a, "Next")) next(false);
	else if (!strcmp(a, "Previous")) prev();
}
static void media_update(void) {
	tw_media_poll();
	static int lc = -3, ls = -1; static cairo_surface_t *la;
	int st = pl && cur >= 0 ? (tw_video_playing(pl) ? 1 : 2) : 0;
	if (cur == lc && st == ls && art == la) return;
	lc = cur; ls = st; la = art;
	if (!st) { tw_media_clear(); return; }
	tw_media_set(S[cur].title ? S[cur].title : S[cur].path, S[cur].artist && S[cur].artist[0] != '<' ? S[cur].artist : NULL, art, st, true, true, media_action);
}

/* ------------------------------------------------------------------ alpha5: GNOME / Plasma look (no Samsung picture)
 * GNOME Music / Amberol and Elisa: a header bar, the songs as a list, the album art on a rounded card, a round play button */
static bool hbtn(int id, cairo_t *cr, double x, const char *icon, bool on) {
	tw_rect b = tw_r(x, 8, 40, TW_AB_H - 16);
	if (on) { tw_round_rect(cr, b, tw_radius()); tw_rgb(cr, tw_look() == TW_LOOK_PLASMA ? (0x40000000 | tw_c(TW_C_ACCENT)) : tw_c(TW_C_BTN)); cairo_fill(cr); }
	return tw_sym_button(id, cr, b, icon, false);
}
static void llist(cairo_t *cr, tw_rect R) {
	uint32_t fg = tw_c(TW_C_FG), fg2 = tw_c(TW_C_FG2);
	bool gn = tw_look() == TW_LOOK_GNOME;
	tw_fill_rect(cr, R, gn ? tw_c(TW_C_BG) : tw_c(TW_C_VIEW));
	if (!NS) {
		tw_sym(cr, "audio-x-generic", tw_r(R.x, R.y + R.h / 2 - 80, R.w, 64), fg2);
		tw_text(cr, loaded ? "No music" : "Looking for music…", tw_r(R.x, R.y + R.h / 2, R.w, 28), 20, fg, TW_CENTER | TW_BOLD);
		if (loaded) tw_text(cr, "Put songs in the Music folder", tw_r(R.x, R.y + R.h / 2 + 32, R.w, 22), 15, fg2, TW_CENTER);
		return;
	}
	double rh = 60, pad = gn ? 14 : 0;
	tw_rect in = tw_r(R.x + pad, R.y + pad, R.w - 2 * pad, R.h - 2 * pad);
	double off = tw_scroll_begin(cr, tw_id("songs", 0), R, NS * rh + 2 * pad);
	if (gn) tw_card(cr, tw_r(in.x, in.y - off, in.w, NS * rh), 0);   /* a boxed list */
	if (gn) { cairo_save(cr); tw_round_rect(cr, tw_r(in.x, in.y - off, in.w, NS * rh - 1), 12); cairo_clip(cr); }
	for (int i = 0; i < NS; i++) {
		double y = in.y + i * rh - off; if (y + rh < R.y || y > R.y + R.h) continue;
		tw_rect r = tw_r(in.x, y, in.w, rh);
		if (i == cur) {
			if (gn) { cairo_save(cr); tw_round_rect(cr, tw_r(in.x, in.y - off, in.w, NS * rh), 12); cairo_clip(cr); tw_fill_rect(cr, r, tw_look_dark() ? 0x14ffffff : 0x0a000006); cairo_restore(cr); }
			else tw_fill_rect(cr, r, 0x40000000 | tw_c(TW_C_ACCENT));
		}
		if (tw_row(tw_id("song", i), cr, r)) play(i);
		bool now = i == cur && pl && tw_video_playing(pl);
		double tx = r.x + 16;
		if (i == cur) { tw_sym(cr, now ? "media-playback-start" : "media-playback-pause", tw_r(r.x + 8, y, 32, rh), tw_c(TW_C_ACCENT)); tx = r.x + 44; }
		tw_text(cr, S[i].title, tw_r(tx, y + 9, r.w - (tx - r.x) - 80, 24), 15, i == cur ? tw_c(TW_C_ACCENT) : fg, TW_MIDDLE | (gn && i == cur ? TW_BOLD : 0));
		tw_text(cr, S[i].artist, tw_r(tx, y + 32, r.w - (tx - r.x) - 80, 20), 13, fg2, TW_MIDDLE);
		if (S[i].len > 0) { char t[16]; tw_fmt_time(t, sizeof t, S[i].len); tw_text(cr, t, tw_r(r.x + r.w - 76, y, 62, rh), 13, fg2, TW_RIGHT | TW_MIDDLE); }
	}
	if (gn) cairo_restore(cr);
	tw_scroll_end(cr);
}
static void lplayer(cairo_t *cr, tw_rect R) {
	uint32_t fg = tw_c(TW_C_FG), fg2 = tw_c(TW_C_FG2), ac = tw_c(TW_C_ACCENT);
	bool gn = tw_look() == TW_LOOK_GNOME;
	tw_fill_rect(cr, R, tw_c(TW_C_BG));
	song *sg = cur >= 0 && cur < NS ? &S[cur] : NULL;
	double ctl = 190, asz = fmin(R.w - 64, R.h - ctl - 40); if (asz < 80) asz = 80;
	double ax = R.x + (R.w - asz) / 2, ay = R.y + fmax(20, (R.h - ctl - asz) / 2);
	tw_rect ar = tw_r(ax, ay, asz, asz);
	double rad = gn ? 12 : 6;
	tw_card(cr, ar, tw_c(TW_C_BTN));
	if (art && art_for == cur) {
		double pw = cairo_image_surface_get_width(art), ph = cairo_image_surface_get_height(art), k = asz / fmin(pw, ph);
		cairo_save(cr); tw_round_rect(cr, ar, rad); cairo_clip(cr);
		cairo_translate(cr, ax + (asz - pw * k) / 2, ay + (asz - ph * k) / 2); cairo_scale(cr, k, k);
		tw_unflip_surface(cr, art); cairo_set_source_surface(cr, art, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	} else tw_sym(cr, "audio-x-generic", tw_r(ax, ay, asz, asz), fg2);
	double y = ay + asz + 18;
	tw_text(cr, sg ? sg->title : (!NS ? (loaded ? "No music" : "Looking for music…") : "Nothing playing"), tw_r(R.x + 24, y, R.w - 48, 28), 20, fg, TW_CENTER | TW_MIDDLE | (gn ? TW_BOLD : 0));
	tw_text(cr, sg ? sg->artist : "", tw_r(R.x + 24, y + 28, R.w - 48, 22), 15, fg2, TW_CENTER | TW_MIDDLE);
	y += 60;
	/* seek bar and the times */
	double pos = pl ? tw_video_pos(pl) : 0, dur = pl ? tw_video_len(pl) : sg ? sg->len : 0;
	static bool seeking; static double sf;
	double sw = fmin(R.w - 64, 520), sx = R.x + (R.w - sw) / 2;
	double v = seeking ? sf : dur > 0 ? fmin(pos / dur, 1) : 0;
	if (tw_slider(tw_id("lseek", 0), cr, tw_r(sx, y, sw, 28), &v)) { seeking = true; sf = v; }
	else if (seeking) { seeking = false; if (pl && dur > 0) tw_video_seek(pl, sf * dur); }
	char a[16], b[16]; tw_fmt_time(a, sizeof a, seeking ? sf * dur : pos); tw_fmt_time(b, sizeof b, dur);
	tw_text(cr, a, tw_r(sx, y + 28, 80, 18), 12, fg2, 0);
	tw_text(cr, b, tw_r(sx + sw - 80, y + 28, 80, 18), 12, fg2, TW_RIGHT);
	y += 50;
	/* prev, play (round, accent), next */
	bool playing = pl && tw_video_playing(pl);
	double cx = R.x + R.w / 2, pb = 56;
	if (tw_sym_button(tw_id("lprev", 0), cr, tw_r(cx - pb / 2 - 72, y + 6, 44, 44), "media-skip-backward", gn)) prev();
	if (tw_sym_button(tw_id("lnext", 0), cr, tw_r(cx + pb / 2 + 28, y + 6, 44, 44), "media-skip-forward", gn)) next(false);
	tw_rect p = tw_r(cx - pb / 2, y, pb, pb); int pid = tw_id("lplay", 0);
	cairo_new_sub_path(cr); cairo_arc(cr, cx, y + pb / 2, pb / 2, 0, 2 * M_PI); tw_rgb(cr, ac); cairo_fill(cr);
	if (tw_held(pid, p)) { cairo_new_sub_path(cr); cairo_arc(cr, cx, y + pb / 2, pb / 2, 0, 2 * M_PI); tw_rgb(cr, 0x30000000); cairo_fill(cr); }
	tw_sym(cr, playing ? "media-playback-pause" : "media-playback-start", tw_r(p.x, p.y, p.w, p.h), 0xffffff);
	if (tw_tap(pid, p)) toggle();
}
static void frame_look(cairo_t *cr, int w, int h) {
	static bool narrow_list;
	bool wide = w > 640 && w > h * 0.9;
	char t[40]; snprintf(t, sizeof t, NS ? "Music (%d)" : "Music", NS);
	tw_actionbar(cr, NULL, t, false);
	static const char *rp[3] = { "media-playlist-repeat", "media-playlist-repeat", "media-playlist-repeat-song" };
	if (hbtn(tw_id("lrep", 0), cr, w - 48, rp[repeat], repeat != 0)) repeat = (repeat + 1) % 3;
	if (hbtn(tw_id("lshuf", 0), cr, w - 96, "media-playlist-shuffle", shuffle)) shuffle = !shuffle;
	if (!wide && hbtn(tw_id("llist", 0), cr, w - 144, "view-list", narrow_list)) narrow_list = !narrow_list;
	tw_rect body = tw_r(0, TW_AB_H, w, h - TW_AB_H);
	if (wide) {
		double lw = (int)(w * 0.5);
		llist(cr, tw_r(0, body.y, lw, body.h));
		if (tw_look() == TW_LOOK_PLASMA) tw_fill_rect(cr, tw_r(lw - 1, body.y, 1, body.h), tw_c(TW_C_LINE));
		lplayer(cr, tw_r(lw, body.y, w - lw, body.h));
	} else if (narrow_list) llist(cr, body);
	else lplayer(cr, body);
}

static void frame(cairo_t *cr, int w, int h) {
	media_update();
	if (tw_look() != TW_LOOK_TOUCHWIZ) { frame_look(cr, w, h); goto keys; }
	cairo_set_source_rgb(cr, 0.08, 0.08, 0.08); cairo_paint(cr);
	bool full = w > 640 && w > h * 0.9;
	if (full) { double lw = (int)(w * 0.46); list(cr, tw_r(0, 0, lw, h), true); player(cr, tw_r(lw, 0, w - lw, h), true); }
	else player(cr, tw_r(0, 0, w, h), false);
keys:;
	tw_key k;
	while (tw_next_key(&k)) {
		if (k.sym == ' ' || k.sym == 0x1008ff14) toggle();                     /* XF86AudioPlay */
		else if (k.sym == 0x1008ff17 || (k.sym == 0xff53 && k.mods & TW_MOD_CTRL)) next(false);
		else if (k.sym == 0x1008ff16 || (k.sym == 0xff51 && k.mods & TW_MOD_CTRL)) prev();
		else if (k.sym == 0xff53 && pl) tw_video_seek(pl, tw_video_pos(pl) + 10);
		else if (k.sym == 0xff51 && pl) tw_video_seek(pl, fmax(0, tw_video_pos(pl) - 10));
	}
}

int main(int argc, char **argv) {
	gst_init(&argc, &argv);
	srand((unsigned)time(NULL));
	if (!tw_init(argc, argv, "goya-music", "Music Player")) return 1;
	if (argc > 1 && argv[1][0] != '-' && !realpath(argv[1], open_arg)) open_arg[0] = 0;
	tw_thread(scan, scanned, NULL);
	tw_timer(500, true, tick, NULL);
	tw_run(frame);
	if (pl) tw_video_free(pl);
	return 0;
}
