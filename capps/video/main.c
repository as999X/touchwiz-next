/* TabWizDE Video player — the Galaxy Tab video player (SecTabletVideoPlayer pictures) on libtw.
 *   goya-video                          the list of videos (Videos, Downloads, DCIM, Movies)
 *   goya-video FILE|URL [--title T] [--audio URL]   play it (YouTube, Video Hub, the browser send videos here)
 * Touch the picture: controls on / off. Rewind / forward: tap = previous / next video (rewind restarts after 3 s),
 * hold = scan. Screen mode button: fit to screen → original size → full screen (cropped). */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define V "ics-sectabletvideoplayer/"
typedef struct { char *path, *name; off_t size; time_t mtime; cairo_surface_t *thumb; int tstate; } item;
static item *L; static int NL, CL;
static bool listed, scanning;

static tw_video *vid; static char cur_title[300], cur_uri[PATH_MAX + 16]; static int cur_index = -1;
static bool from_list, ctl_on = true, muted, vol_open, seeking; static double hide_at, seek_f, volume = 1.0;
static int mode;                        /* 0 fit, 1 original, 2 full */
static double scan_dir, scan_last;     /* holding rewind / forward */

static bool is_video(const char *n) {
	static const char *ext[] = { "mp4", "mkv", "webm", "avi", "3gp", "mov", "ogv", "m4v", "flv", "mpg", "mpeg", "ts", "wmv" };
	const char *e = strrchr(n, '.'); if (!e) return false;
	for (size_t i = 0; i < sizeof ext / sizeof *ext; i++) if (!strcasecmp(e + 1, ext[i])) return true;
	return false;
}
static void walk(const char *dir, int depth) {
	if (depth > 4) return;
	DIR *d = opendir(dir); if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
		struct stat st; if (stat(p, &st)) continue;
		if (S_ISDIR(st.st_mode)) walk(p, depth + 1);
		else if (is_video(e->d_name) && NL < 2000) {
			if (NL == CL) L = realloc(L, (CL = CL ? CL * 2 : 64) * sizeof *L);
			item *it = &L[NL++]; memset(it, 0, sizeof *it);
			it->path = strdup(p); it->name = strdup(e->d_name); it->size = st.st_size; it->mtime = st.st_mtime;
		}
	}
	closedir(d);
}
static int by_time(const void *a, const void *b) { const item *x = a, *y = b; return (y->mtime > x->mtime) - (y->mtime < x->mtime); }
static void scan_work(void *ud) {
	(void)ud; const char *home = getenv("HOME");
	const char *dirs[] = { "Videos", "Downloads", "DCIM", "Movies" };
	for (int i = 0; i < 4; i++) { char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", home, dirs[i]); walk(p, 0); }
	if ((NL) > 0) qsort(L, NL, sizeof *L, by_time);
}
static void scan_done(void *ud) { (void)ud; scanning = false; listed = true; tw_redraw(); }

/* thumbnails: ffmpegthumbnailer into ~/.cache/goya/vthumbs (one at a time, in a thread) */
static bool thumb_busy;
static void thumb_path(const char *p, char *out, size_t n) {
	unsigned h = 2166136261u; for (const char *s = p; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
	snprintf(out, n, "%s/vthumbs/%08x.jpg", tw_cache_dir(), h);
}
typedef struct { int i; char src[PATH_MAX], dst[PATH_MAX]; cairo_surface_t *s; } tjob;
static void thumb_work(void *ud) {
	tjob *j = ud;
	if (access(j->dst, R_OK)) {
		char d[PATH_MAX]; snprintf(d, sizeof d, "%s/vthumbs", tw_cache_dir()); mkdir(tw_cache_dir(), 0755); mkdir(d, 0755);
		char *a = tw_shq(j->src), *b = tw_shq(j->dst);
		char *o = tw_sh_out("ffmpegthumbnailer -s 256 -q 6 -i %s -o %s 2>/dev/null", a, b); free(o); free(a); free(b);
	}
	j->s = tw_load(j->dst, 256, 256);
}
static void thumb_done(void *ud) {
	tjob *j = ud; thumb_busy = false;
	if (j->i < NL && !strcmp(L[j->i].path, j->src)) { L[j->i].thumb = j->s; L[j->i].tstate = 2; } else if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want_thumb(int i) {
	if (L[i].tstate || thumb_busy) return;
	L[i].tstate = 1; thumb_busy = true;
	tjob *j = calloc(1, sizeof *j); j->i = i; snprintf(j->src, sizeof j->src, "%s", L[i].path); thumb_path(L[i].path, j->dst, sizeof j->dst);
	tw_thread(thumb_work, thumb_done, j);
}

static void open_video(const char *uri, const char *audio, const char *title) {
	if (vid) tw_video_free(vid);
	char u[PATH_MAX + 16];
	if (strstr(uri, "://")) snprintf(u, sizeof u, "%s", uri);
	else { char abs[PATH_MAX]; if (!realpath(uri, abs)) snprintf(abs, sizeof abs, "%s", uri); snprintf(u, sizeof u, "file://%s", abs); }
	snprintf(cur_uri, sizeof cur_uri, "%s", u);
	vid = tw_video_new(u, audio);
	tw_video_volume(vid, muted ? 0 : volume);
	tw_video_play(vid, true);
	snprintf(cur_title, sizeof cur_title, "%s", title);
	ctl_on = true; hide_at = tw_now() + 4000; vol_open = false;
	tw_set_title(title);
	tw_redraw();
}
static void play_index(int i) {
	if (i < 0 || i >= NL) return;
	cur_index = i; from_list = true; open_video(L[i].path, NULL, L[i].name);
}
static void close_player(void) { if (vid) { tw_video_free(vid); vid = NULL; } tw_set_title("Video player"); tw_redraw(); }

static bool on_back(void) {
	if (vol_open) { vol_open = false; tw_redraw(); return true; }
	if (vid && from_list) { close_player(); return true; }
	return false;
}

/* ------------------------------------------------------------------ the player screen */
static bool pic_button(int id, cairo_t *cr, tw_rect r, const char *normal, const char *press) {
	bool held = tw_held(id, r);
	tw_pic_fit(cr, held ? press : normal, r);
	return tw_tap(id, r);
}
static void player(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	/* the picture, in the chosen screen mode */
	tw_rect pr = tw_r(0, 0, w, h); int nw, nh;
	bool known = tw_video_size(vid, &nw, &nh);
	if (mode && known) {
		double k = mode == 1 ? 1.0 : fmax((double)w / nw, (double)h / nh);
		pr = tw_r(round((w - nw * k) / 2), round((h - nh * k) / 2), nw * k, nh * k);
	}
	cairo_save(cr); cairo_rectangle(cr, 0, 0, w, h); cairo_clip(cr);
	tw_video_draw(vid, cr, pr);
	cairo_restore(cr);
	int st = tw_video_state(vid);
	if (st == -1) tw_text(cr, *tw_video_error(vid) ? tw_video_error(vid) : "Cannot play this video", tw_r(40, h / 2.0 - 40, w - 80, 80), 18, 0xdddddd, TW_CENTER | TW_WRAP | TW_MIDDLE);
	else if (!tw_video_started(vid)) { tw_spinner(cr, w / 2.0, h / 2.0, 56); }

	/* the whole picture toggles the controls (below the controls, which claim their own touches) */
	if (tw_tap(tw_id("pic", 0), tw_r(0, 0, w, h))) { ctl_on = !ctl_on; vol_open = false; hide_at = tw_now() + 4000; }
	double now = tw_now();
	bool playing = tw_video_playing(vid);
	if (ctl_on && playing && !seeking && !vol_open && !scan_dir && now > hide_at && tw_video_started(vid)) ctl_on = false;
	if (ctl_on && playing) tw_animate();      /* the time moves */
	if (!ctl_on) return;

	/* title bar */
	tw_pic_fill(cr, V "video_title_bar_bg", tw_r(0, 0, w, 68));
	if (from_list || true) {
		tw_rect br = tw_r(0, 0, 64, 68);
		if (tw_held(tw_id("back", 0), br)) tw_9(cr, V "tw_list_pressed_holo_dark", br);
		tw_pic_fit(cr, V "tw_ic_ab_back_holo_dark", tw_r(8, 10, 40, 48));
		if (tw_tap(tw_id("back", 0), br)) { if (!on_back()) tw_quit(); return; }
	}
	tw_text(cr, cur_title, tw_r(64, 0, w - 84, 68), 20, 0xffffff, TW_MIDDLE);

	/* bottom controller */
	double cy = h - 148;
	tw_pic_fill(cr, V "video_control_bar_bg_bottom", tw_r(0, cy, w, 148));
	double pos = tw_video_pos(vid), len = tw_video_len(vid);
	char a[32], b[32];
	/* progress bar */
	tw_rect bar = tw_r(110, cy + 14, w - 220, 30);
	if (tw_track(tw_id("seek", 0), tw_r(bar.x - 20, bar.y - 10, bar.w + 40, bar.h + 20), &seek_f)) { seeking = true; hide_at = now + 4000; }
	else if (seeking) { seeking = false; if (len > 0) tw_video_seek(vid, seek_f * len); }
	double f = seeking ? seek_f : len > 0 ? pos / len : 0;
	tw_fmt_time(a, sizeof a, seeking ? seek_f * len : pos); tw_fmt_time(b, sizeof b, len);
	tw_text(cr, a, tw_r(10, bar.y, 92, bar.h), 16, 0xffffff, TW_RIGHT | TW_MIDDLE);
	tw_text(cr, b, tw_r(bar.x + bar.w + 8, bar.y, 92, bar.h), 16, 0xffffff, TW_MIDDLE);
	tw_rect tr = tw_r(bar.x, bar.y + bar.h / 2 - 6, bar.w, 12);
	tw_9(cr, V "music_play_bar_bg", tr);
	double bf = tw_video_buffered(vid);
	if (bf > f && bf < 1) tw_9(cr, V "music_control_progressbar_buffering", tw_r(tr.x, tr.y, tr.w * bf, tr.h));
	if (f > 0) { cairo_save(cr); cairo_rectangle(cr, tr.x, tr.y, tr.w * f, tr.h); cairo_clip(cr); tw_pic_fill(cr, V "music_play_bar", tr); cairo_restore(cr); }
	tw_pic(cr, seeking ? V "video_progress_point_press" : V "video_progress_point", tr.x + tr.w * f - 29, tr.y + 6 - 29);

	/* buttons: volume | rewind play forward | screen mode */
	double by = cy + 50, mid = w / 2.0;
	tw_rect vr = tw_r(20, by + 10, 90, 68);
	if (pic_button(tw_id("vol", 0), cr, vr, muted ? V "video_btn_volum_mute" : V "video_btn_volum_normal", muted ? V "video_btn_volum_mute_press" : V "video_btn_volum_press")) { vol_open = !vol_open; hide_at = now + 4000; }
	tw_rect rw = tw_r(mid - 51 - 130, by, 102, 102), pp = tw_r(mid - 51, by, 102, 102), fw = tw_r(mid + 51 + 28, by, 102, 102);
	bool pl = tw_video_playing(vid);
	if (pic_button(tw_id("pp", 0), cr, pp, pl ? V "video_btn_pause_normal" : V "video_btn_play_normal", pl ? V "video_btn_pause_press" : V "video_btn_play_press")) { tw_video_play(vid, !pl); hide_at = now + 4000; }
	/* hold = scan */
	int scanning_now = 0;
	if (tw_longpress(tw_id("rw", 0), rw) || (scan_dir < 0 && tw_held(tw_id("rw", 0), rw))) scanning_now = -1;
	if (tw_longpress(tw_id("fw", 0), fw) || (scan_dir > 0 && tw_held(tw_id("fw", 0), fw))) scanning_now = 1;
	if (scanning_now) {
		if (!scan_dir) scan_last = now;
		scan_dir = scanning_now;
		if (now - scan_last > 250) { scan_last = now; double p = tw_video_pos(vid) + scan_dir * 6; if (p < 0) p = 0; if (len > 0 && p > len - 1) p = len - 1; tw_video_seek(vid, p); }
		hide_at = now + 4000; tw_animate();
	} else scan_dir = 0;
	if (pic_button(tw_id("rw", 0), cr, rw, V "video_btn_rw_normal", V "video_btn_rw_press")) {
		if (pos > 3 || !from_list || cur_index <= 0) tw_video_seek(vid, 0); else play_index(cur_index - 1);
		hide_at = now + 4000;
	}
	if (pic_button(tw_id("fw", 0), cr, fw, V "video_btn_fw_normal", V "video_btn_fw_press")) {
		if (from_list && cur_index + 1 < NL) play_index(cur_index + 1); else if (len > 0) tw_video_seek(vid, fmin(len - 1, pos + 30));
		hide_at = now + 4000;
	}
	static const char *mp[3][2] = { { V "video_btn_fit_to_screen_normal", V "video_btn_fit_to_screen_press" },
		{ V "video_btn_original_normal", V "video_btn_original_press" }, { V "video_btn_full_normal", V "video_btn_full_press" } };
	static const char *mname[3] = { "Fit to screen", "Original size", "Full screen" };
	tw_rect mr = tw_r(w - 110, by + 10, 90, 68);
	if (pic_button(tw_id("mode", 0), cr, mr, mp[mode][0], mp[mode][1])) { mode = (mode + 1) % 3; tw_toast(mname[mode]); hide_at = now + 4000; }

	/* volume pop-up above its button */
	if (vol_open) {
		tw_rect pv = tw_r(20, cy - 64, 360, 60);
		tw_layer_push(tw_r(0, 0, w, h));
		tw_round_rect(cr, pv, 6); tw_rgb(cr, 0xe0101010); cairo_fill(cr);
		if (tw_icon_button(tw_id("mute", 0), cr, tw_r(pv.x + 6, pv.y + 6, 48, 48), muted ? V "allshare_control_ic_mute" : V "allshare_control_ic_volume")) { muted = !muted; tw_video_volume(vid, muted ? 0 : volume); }
		if (tw_slider(tw_id("vsl", 0), cr, tw_r(pv.x + 58, pv.y + 8, pv.w - 66, 44), &volume)) { muted = false; tw_video_volume(vid, volume); hide_at = now + 4000; }
		if (tw_tap(tw_id("volout", 0), tw_r(0, 0, w, h))) vol_open = false;
		tw_layer_pop();
	}
}

/* ------------------------------------------------------------------ the list */
static void listing(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	cairo_set_source_rgb(cr, 0.07, 0.07, 0.08); cairo_paint(cr);
	if (tw_actionbar(cr, "app-icons/goya-video", "Video player", false)) {}
	double y0 = TW_AB_H;
	if (!listed) { tw_spinner(cr, w / 2.0, h / 2.0, 48); return; }
	if (!NL) {
		tw_pic_fit(cr, V "tw_noitems_video_based_holo_dark", tw_r(0, h / 2.0 - 110, w, 148));
		tw_text(cr, "No videos", tw_r(0, h / 2.0 + 50, w, 30), 18, 0x9aa3ab, TW_CENTER);
		tw_text(cr, "Put videos in Videos, Downloads, DCIM or Movies.", tw_r(20, h / 2.0 + 80, w - 40, 30), 14, 0x707880, TW_CENTER);
		return;
	}
	/* grid of thumbnails like the tablet player (277x159 frames) */
	int cols = w > h ? 3 : 2; double cw = (w - 16.0) / cols, ch = cw * 159 / 277 + 56;
	int rows = (NL + cols - 1) / cols;
	tw_rect area = tw_r(0, y0, w, h - y0);
	double off = tw_scroll_begin(cr, tw_id("grid", 0), area, rows * ch + 16);
	for (int i = 0; i < NL; i++) {
		double x = 8 + (i % cols) * cw, y = y0 + 8 + (i / cols) * ch - off;
		if (y + ch < y0 || y > h) continue;
		tw_rect cell = tw_r(x + 6, y + 6, cw - 12, ch - 12), pic = tw_r(cell.x, cell.y, cell.w, cell.w * 159 / 277);
		int id = tw_id("v", i);
		want_thumb(i);
		cairo_save(cr); cairo_rectangle(cr, pic.x, pic.y, pic.w, pic.h); cairo_clip(cr);
		if (L[i].thumb) {
			double iw = cairo_image_surface_get_width(L[i].thumb), ih = cairo_image_surface_get_height(L[i].thumb);
			double k = fmax(pic.w / iw, pic.h / ih);
			cairo_translate(cr, pic.x + (pic.w - iw * k) / 2, pic.y + (pic.h - ih * k) / 2); cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, L[i].thumb, 0, 0); cairo_paint(cr);
		} else tw_pic_fill(cr, V "video_default_thumbnail_image_vertical", pic);
		cairo_restore(cr);
		tw_pic_fit(cr, V "video_play_btn_72x72", tw_r(pic.x + pic.w / 2 - 36, pic.y + pic.h / 2 - 36, 72, 72));
		if (tw_held(id, cell)) tw_9(cr, V "video_default_thumbnail_image_press", pic);
		char sz[32]; tw_fmt_size(sz, sizeof sz, L[i].size);
		tw_text(cr, L[i].name, tw_r(cell.x + 2, pic.y + pic.h + 6, cell.w - 4, 22), 15, 0xffffff, 0);
		tw_text(cr, sz, tw_r(cell.x + 2, pic.y + pic.h + 28, cell.w - 4, 18), 12, 0x9aa3ab, 0);
		if (tw_tap(id, cell)) play_index(i);
	}
	tw_scroll_end(cr);
}

static void frame(cairo_t *cr, int w, int h) {
	if (vid) player(cr, w, h); else listing(cr, w, h);
	/* keys: space play/pause, arrows seek, Esc back */
	tw_key k;
	while (tw_next_key(&k)) {
		if (!vid) continue;
		if (k.sym == ' ') tw_video_play(vid, !tw_video_playing(vid));
		else if (k.sym == 0xff51) tw_video_seek(vid, fmax(0, tw_video_pos(vid) - 10));
		else if (k.sym == 0xff53) tw_video_seek(vid, tw_video_pos(vid) + 10);
		ctl_on = true; hide_at = tw_now() + 4000;
	}
	tw_toast_draw(cr);
}

int main(int argc, char **argv) {
	const char *file = NULL, *title = NULL, *audio = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--title") && i + 1 < argc) title = argv[++i];
		else if (!strcmp(argv[i], "--audio") && i + 1 < argc) audio = argv[++i];
		else if (argv[i][0] != '-') file = argv[i];
	}
	if (!tw_init(argc, argv, "goya-video", "Video player")) return 1;
	tw_on_back(on_back);
	if (file) {
		char t[300];
		if (!title) { const char *s = strrchr(file, '/'); snprintf(t, sizeof t, "%s", s ? s + 1 : file); char *q = strchr(t, '?'); if (q) *q = 0; title = *t ? t : "Video"; }
		open_video(file, audio, title);
	} else { scanning = true; tw_thread(scan_work, scan_done, NULL); }
	tw_run(frame);
	if (vid) tw_video_free(vid);
	return 0;
}
