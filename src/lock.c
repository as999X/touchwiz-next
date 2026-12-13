/* Lock screen in the TouchWiz 4.2 style: wallpaper, big clock, "Swipe screen to unlock", and the unlock effect.
 * Effects: "light" (lens flare: keyguard_flare_*) or "circle" (keyguard_unlock_circle_*), from the imported
 * TouchWiz framework artwork; without it a plain ring is drawn. Everything is a scene buffer that is only
 * moved, scaled and faded while the finger moves, so the effect costs no redraws. */
#include "goya.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pango/pangocairo.h>
#include <crypt.h>
#include <xkbcommon/xkbcommon.h>
#include <sys/stat.h>
#include <errno.h>
#include <signal.h>

#define FONT "Roboto, Noto Sans, Noto Sans Arabic, DejaVu Sans"
#define CLOCKFONT "HelveticaNeueNum, Samsung Sans Num35, Roboto"
enum { FX_VIGNET, FX_RING, FX_RAINBOW, FX_LIGHT, FX_HOVER, FX_HEX_B, FX_HEX_G, FX_HEX_O, FX_PARTICLE, FX_LONG, FX_C1, FX_C2, FX_C3, FX_CIN, FX_ARROW, FX_N };
/* "fx:" = TabWizDE's own pictures (/usr/local/share/goya/lockfx, drawn by tools/tabwiz-make-lockfx): the P3110
 * firmware has no lens flare, so the Light effect is ours; the circle is the firmware's */
#define LOCKFX "/usr/local/share/goya/lockfx"
static const char *fx_name[FX_N] = { "fx:light_vignet", "fx:light_ring", "fx:light_rainbow",
	"fx:light_light", "fx:light_hover", "fx:light_hex_b",
	"fx:light_hex_g", "fx:light_hex_o", "fx:light_particle",
	"fx:light_long", "ics-framework/keyguard_unlock_circle_circleview_out", "ics-framework/keyguard_unlockscreen_lock_01",
	"", "ics-framework/keyguard_unlock_circle_circleview_in", "" };
enum { EF_CIRCLE, EF_LIGHT, EF_BUBBLES, EF_SLIDE, EF_RING, EF_PADLOCK };
#define OWN_HANDLE(e) ((e) == EF_SLIDE || (e) == EF_RING)   /* unlocked by its own handle, not by a swipe anywhere */

static struct {
	bool on, touching, leaving;
	struct wlr_scene_tree *t;
	struct wlr_scene_buffer *bg, *info, *hint, *fx[FX_N];
	int fw[FX_N], fh[FX_N];
	double sx, sy, x, y, p, fxa;
	int effect;
	struct wl_event_source *timer;
	/* lock screen shortcuts (bottom left, P3110 style): swipe from one to unlock straight into it */
	char sc_id[4][96]; struct wlr_box sc_box[4]; int nsc, sc_from; struct wlr_scene_buffer *sc;
	/* screen lock type: 0 swipe, 1 PIN, 2 password, 3 pattern */
	int sec; bool page; struct wlr_scene_buffer *secbuf;
	char entry[64]; int pat[9], npat; double px, py; bool drawing, shift, sym, wrong_flash;
	int fails; double wait_until; int key_down; char secret[200];
	bool kb_hidden; double reveal_until; int lock_frame; struct wlr_scene_buffer *lbar; struct wl_event_source *rev_timer;
	struct wl_event_source *sec_timer;
	/* depth lock screen (Settings > Lock screen > Lock screen style): the clock between the back and the front picture */
	struct wlr_scene_buffer *dclk, *fg; struct wl_event_source *lp_timer;
	/* 0.13: live wallpaper (goya-livewall), the 16 ms animation clock (bubbles, the slide bar's shine), the editor */
	struct wlr_scene_buffer *live; int live_fd, live_w, live_h; pid_t live_pid; unsigned char *live_buf; size_t live_have; struct wl_event_source *live_src;
	struct wl_event_source *anim; double anim_t;
	bool edit, edit_after; struct wlr_scene_buffer *edsb;
} L = { .live_fd = -1 };

static void rrect_l(cairo_t *cr, double x, double y, double w, double h, double r) {
	cairo_new_sub_path(cr); cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2); cairo_close_path(cr);
}
static double dist(void) { return hypot(L.x - L.sx, L.y - L.sy); }
static double threshold(void) { return 0.28 * fmin(G.W, G.H); }
bool lock_active(void) { return L.on; }

static struct wlr_scene_buffer *put(struct wlr_scene_buffer *sb, cairo_surface_t *cs) {
	struct wlr_buffer *b = cbuf_from_surface(cs);
	if (!sb) sb = wlr_scene_buffer_create(L.t, b); else wlr_scene_buffer_set_buffer(sb, b);
	wlr_buffer_drop(b);
	return sb;
}
static int txt(cairo_t *cr, const char *font, const char *s, double size, double x, double y, int align, double a) {
	PangoLayout *ly = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", font, size);
	PangoFontDescription *fd = pango_font_description_from_string(f);
	pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(s), -1);
	int tw, th; pango_layout_get_pixel_size(ly, &tw, &th);
	double dx = align == 1 ? x - tw / 2.0 : align == 2 ? x - tw : x;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.5 * a); cairo_move_to(cr, dx + 1, y + 2); pango_cairo_show_layout(cr, ly);
	cairo_set_source_rgba(cr, 1, 1, 1, a); cairo_move_to(cr, dx, y); pango_cairo_show_layout(cr, ly);
	g_object_unref(ly);
	return tw;
}

/* the lock screen style: "touchwiz" (the 4.0.4 keyguard) or "depth" (a two-layer picture with the clock between) */
static bool depth(void) {
	if (G.greeter || strcmp(cfg_get("lock_style", "touchwiz"), "depth")) return false;
	char p[700]; snprintf(p, sizeof p, "%s/back.jpg", cfg_get("lock_depth", "")); if (access(p, R_OK) == 0) return true;
	snprintf(p, sizeof p, "%s/back.png", cfg_get("lock_depth", "")); return access(p, R_OK) == 0;
}
static uint32_t clock_rgb(void) { return (uint32_t)strtoul(cfg_get("lock_clock_color", "ffffff"), NULL, 16); }
static void set_rgb(cairo_t *cr, uint32_t c, double a) { cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a); }
static void draw_bg(void) {
	char path[600] = "";
	const char *c = cfg_get("lock_wallpaper", "");
	if (depth()) {
		char fp[700]; snprintf(path, sizeof path, "%s/back.jpg", cfg_get("lock_depth", ""));
		if (access(path, R_OK)) snprintf(path, sizeof path, "%s/back.png", cfg_get("lock_depth", ""));
		snprintf(fp, sizeof fp, "%s/front.png", cfg_get("lock_depth", ""));
		cairo_surface_t *f = access(fp, R_OK) == 0 ? image_load(fp, G.W, G.H, true) : NULL;
		if (f) { L.fg = put(L.fg, f); cairo_surface_destroy(f); }
	} else if (L.fg) { wlr_scene_node_destroy(&L.fg->node); L.fg = NULL; }
	if (path[0]) {}
	else if (c[0] && access(c, R_OK) == 0) snprintf(path, sizeof path, "%s", c);
	else if (tw_path("ics-framework/keyguard_default_wallpaper.jpg")) snprintf(path, sizeof path, "%s", tw_path("ics-framework/keyguard_default_wallpaper.jpg"));
	else if (tw_path("lock-wallpaper.jpg")) snprintf(path, sizeof path, "%s", tw_path("lock-wallpaper.jpg"));
	else if (access(cfg_get("wallpaper", ""), R_OK) == 0) snprintf(path, sizeof path, "%s", cfg_get("wallpaper", ""));
	else if (tw_path("wallpaper.png")) snprintf(path, sizeof path, "%s", tw_path("wallpaper.png"));
	cairo_surface_t *img = path[0] ? image_load(path, G.W, G.H, true) : NULL;
	if (!img) {
		img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, G.H);
		cairo_t *cr = cairo_create(img);
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, G.H);
		cairo_pattern_add_color_stop_rgb(p, 0, 0.10, 0.30, 0.60); cairo_pattern_add_color_stop_rgb(p, 1, 0.55, 0.75, 0.92);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p); cairo_destroy(cr);
	}
	L.bg = put(L.bg, img);
	cairo_surface_destroy(img);
}

/* ------------------------------------------------------------------ the Android 4 keyguard look
 * Measured from the user's photos of the tablet (1024 x 600): digits 53 px high and about as wide, a thin face with
 * a small "PM" on the baseline, "Sun, 29 November" under it; shortcuts bottom left, "Charging (91%)" and
 * "Swipe screen to unlock" in the middle at the bottom. Sizes scale with the short side of the screen. */
static double S(void) { return fmin(G.W, G.H) / 600.0; }
static double DIG(void) { return 53 * S(); }
static bool landscape(void) { return G.W >= G.H; }
static bool bar_on(void) { return landscape() || L.page; }
static double AH(void) { return G.H - (bar_on() ? BAR_H : 0); }
static double text_w(const char *font, const char *s, double size) {
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1); cairo_t *cr = cairo_create(cs);
	PangoLayout *ly = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", font, size);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(s), -1); int tw, th; pango_layout_get_pixel_size(ly, &tw, &th);
	g_object_unref(ly); cairo_destroy(cr); cairo_surface_destroy(cs);
	return tw;
}
/* the big clock; returns its width. top = top of the digits */
/* the big clock in the 4.0.4 keyguard face (AndroidClock-Large from the firmware's /system/fonts); returns its
 * width. top = top of the digits, D = digit height */
static double clk(cairo_t *cr, double x, double top, double D, bool draw) {
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	bool h24 = cfg_get("clock24", "1")[0] == '1';
	char tb[16]; strftime(tb, sizeof tb, h24 ? "%H:%M" : "%l:%M", &tm);
	char *tp = tb; while (*tp == ' ') tp++;
	static double ratio = 0;   /* digit height / font size */
	cairo_surface_t *ms = NULL; cairo_t *mc = cr;
	if (!cr) { ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1); mc = cairo_create(ms); }
	PangoLayout *ly = pango_cairo_create_layout(mc);
	if (!ratio) {
		PangoFontDescription *fd = pango_font_description_from_string("AndroidClock-Large, Roboto Light 100px");
		pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
		pango_layout_set_text(ly, tw_tr("0"), -1); PangoRectangle ink; pango_layout_get_pixel_extents(ly, &ink, NULL);
		ratio = ink.height > 10 ? ink.height / 100.0 : 0.7;
	}
	const char *cf = cfg_get("lock_clock_font", "");
	char f[300]; if (cf[0]) snprintf(f, sizeof f, "%s %.1fpx", cf, D / ratio); else snprintf(f, sizeof f, "AndroidClock-Large, Roboto Light %.1fpx", D / ratio);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(tp), -1);
	PangoRectangle ink, lg; pango_layout_get_pixel_extents(ly, &ink, &lg);
	double cw = ink.x + ink.width;
	if (draw) {
		double oy = top - ink.y;
		cairo_set_source_rgba(mc, 0, 0, 0, 0.3); cairo_move_to(mc, x + 1, oy + 1); pango_cairo_show_layout(mc, ly);
		set_rgb(mc, clock_rgb(), 1); cairo_move_to(mc, x, oy); pango_cairo_show_layout(mc, ly);
	}
	g_object_unref(ly);
	if (ms) { cairo_destroy(mc); cairo_surface_destroy(ms); }
	double cx = x + cw;
	if (!h24) {
		const char *ap = tm.tm_hour < 12 ? "AM" : "PM";
		double ps = 0.36 * D, pw = text_w(FONT, ap, ps);
		cx += 0.08 * D;
		if (draw) txt(cr, FONT, ap, ps, cx, top + D - ps * 0.93, 0, 1);
		cx += pw;
	}
	return cx - x;
}
/* clock + date + message, aligned on ax (0 left, 1 centre, 2 right); returns the bottom */
static cairo_t *digits_cr;   /* depth style: the digits go on their own layer, between the two pictures */
static double status_block_d(cairo_t *cr, double ax, double top, int align, double D, const char *dfmt, double dsz, const char *msg, const char *msg2, bool chg_icon) {
	D *= fmax(0.5, fmin(2.2, atof(cfg_get("lock_clock_size", "1"))));
	double cw = clk(NULL, 0, 0, D, false);
	double cx = align == 2 ? ax - cw : align == 1 ? ax - cw / 2 : ax;
	clk(digits_cr ? digits_cr : cr, cx, top, D, true);
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	char db[64]; strftime(db, sizeof db, dfmt, &tm);
	char *dd = strstr(db, "  "); if (dd) memmove(dd, dd + 1, strlen(dd));
	double dx = align == 0 ? ax + 0.12 * D : ax, y = top + D + 0.2 * D;
	txt(cr, FONT, db, dsz, dx, y, align, 1); y += dsz * 1.3;
	if (msg && msg[0]) {
		double ms = fmax(0.36 * D * (53.0 / fmax(D, 1)) * (D / 53.0), 15 * S());
		if (chg_icon) { y += 0.25 * D; tw_fit(cr, "ics-framework/keyguard_lockscreen_ic_charging", dx, y + ms * 0.1, ms * 1.1, ms * 1.1); txt(cr, FONT, msg, ms, dx + ms * 1.5, y, 0, 1); }
		else txt(cr, FONT, msg, ms, dx, y + 0.05 * D, align, 1);
		y += ms * 1.45;
	}
	if (msg2 && msg2[0]) { txt(cr, FONT, msg2, 0.34 * 53 * S(), dx, y + 0.05 * D, align, 0.9); y += 0.34 * 53 * S() * 1.45; }
	return y;
}
/* clock + date + message, aligned on ax (0 left, 1 centre, 2 right); returns the bottom */
static double status_block(cairo_t *cr, double ax, double top, int align, const char *msg, const char *msg2) {
	return status_block_d(cr, ax, top, align, DIG(), "%a, %e %B", 0.47 * DIG(), msg, msg2, false);
}
/* depth style: the same clock as the normal lock screen, on a layer of its own between the back and the front picture */
static cairo_surface_t *dclk_begin(void) {
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, G.H); digits_cr = cairo_create(cs); return cs;
}
static void dclk_end(cairo_surface_t *cs) {
	cairo_destroy(digits_cr); digits_cr = NULL;
	L.dclk = put(L.dclk, cs); cairo_surface_destroy(cs);
	wlr_scene_node_place_above(&L.dclk->node, &L.bg->node);   /* back picture, clock, front picture, then the rest */
	if (L.fg) wlr_scene_node_place_above(&L.fg->node, &L.dclk->node);
}

/* ================================================================== 0.13: bubbles, slide bar, widgets, editor, live wallpaper */
static void unlock_go(void);
static void draw_info(void);
static void sec_open(void);
static char launch_after[96];
static double frand(double a, double b) { return a + (b - a) * (rand() / (double)RAND_MAX); }
static void anim_need(void);

/* ------------------------------------------------------------------ Bubbles: soap bubbles rise from the finger; unlocking
 * sends a crowd of big ones up through the screen. The pictures are TabWizDE's (lockfx/bubble_N.png); each bubble is
 * one scene buffer that is only moved, scaled and faded. */
#define NB 56
static struct bub { bool on; double x, y, vx, vy, s, age, life, ph, wob; int k; struct wlr_scene_buffer *sb; } B[NB];
static struct wlr_buffer *bub_buf[4]; static double bub_travel, bub_last_spawn;
static bool bub_load(void) {
	if (bub_buf[0]) return true;
	for (int i = 0; i < 4; i++) {
		char p[300]; snprintf(p, sizeof p, LOCKFX "/bubble_%d.png", i);
		cairo_surface_t *s = cairo_image_surface_create_from_png(p);
		if (cairo_surface_status(s)) { cairo_surface_destroy(s); return false; }
		bub_buf[i] = cbuf_from_surface(s); cairo_surface_destroy(s);
	}
	return true;
}
static void bub_spawn(double x, double y, double s, double vx, double vy, double life) {
	if (!bub_load()) return;
	for (int i = 0; i < NB; i++) if (!B[i].on) {
		struct bub *b = &B[i]; int k = rand() % 4;
		if (!b->sb) b->sb = wlr_scene_buffer_create(L.t, bub_buf[k]); else if (b->k != k) wlr_scene_buffer_set_buffer(b->sb, bub_buf[k]);
		*b = (struct bub){ true, x, y, vx, vy, s, 0, life, frand(0, 6.28), frand(8, 26) * S(), k, b->sb };
		wlr_scene_node_raise_to_top(&b->sb->node);
		return;
	}
}
static bool bubbles_any(void) { for (int i = 0; i < NB; i++) if (B[i].on) return true; return false; }
static void bubbles_step(double dt) {
	double s = S();
	if (L.touching && L.effect == EF_BUBBLES && !L.page && !L.edit) {
		/* while the finger moves: one bubble every 16 px of its way, and a few while it rests */
		double t = now_ms();
		if (bub_travel > 16 * s || t - bub_last_spawn > 110) {
			double r = frand(16, 58) * s * (1 + 0.6 * fmin(dist() / threshold(), 1));
			bub_spawn(L.x + frand(-20, 20) * s, L.y + frand(-12, 12) * s, r, frand(-60, 60) * s, frand(-280, -90) * s, frand(0.9, 1.5));
			bub_travel = 0; bub_last_spawn = t;
		}
	}
	for (int i = 0; i < NB; i++) {
		struct bub *b = &B[i]; if (!b->on) continue;
		b->age += dt;
		b->vy -= 900 * s * dt;                 /* they float up faster and faster */
		b->vx *= 1 - 1.5 * dt;
		b->x += b->vx * dt; b->y += b->vy * dt;
		if (b->age > b->life || b->y + b->s < -20) { b->on = false; if (b->sb) wlr_scene_node_set_enabled(&b->sb->node, false); }
	}
}
static void bubbles_apply(void) {
	for (int i = 0; i < NB; i++) {
		struct bub *b = &B[i]; if (!b->sb) continue;
		bool on = b->on && !L.page && !L.edit;
		wlr_scene_node_set_enabled(&b->sb->node, on);
		if (!on) continue;
		double grow = fmin(1, b->age / 0.12), sz = b->s * (0.55 + 0.45 * grow) * (1 + 0.04 * sin(b->age * 9 + b->ph));
		double fade = fmin(1, (b->life - b->age) / (0.35 * b->life));
		double x = b->x + b->wob * sin(b->age * 5.5 + b->ph);
		wlr_scene_buffer_set_dest_size(b->sb, sz < 1 ? 1 : sz, sz < 1 ? 1 : sz);
		wlr_scene_node_set_position(&b->sb->node, x - sz / 2, b->y - sz / 2);
		wlr_scene_buffer_set_opacity(b->sb, fmax(0, fmin(grow, fade)) * 0.95);
	}
}
static void bubbles_burst(void) {
	double s = S();
	for (int i = 0; i < 16; i++)   /* around the finger */
		bub_spawn(L.x + frand(-60, 60) * s, L.y + frand(-40, 40) * s, frand(40, 120) * s, frand(-260, 260) * s, frand(-900, -400) * s, frand(0.7, 1.1));
	for (int i = 0; i < 34; i++)   /* and a crowd from the bottom of the screen */
		bub_spawn(frand(0, G.W), G.H + frand(0, 160) * s, frand(60, 230) * s, frand(-80, 80) * s, frand(-1700, -900) * s, frand(0.8, 1.3));
	anim_need();
}

/* ------------------------------------------------------------------ Slide to unlock: a bar with a handle and shining text */
#define SH_N 26
static struct { struct wlr_scene_buffer *track, *knob, *text; struct wlr_buffer *fr[SH_N]; int nfr, cur, tick;
	double x0, w, h, cy, kx, grab; bool drag, built; } SL;
static double slide_max(void) { return SL.w - SL.h; }
static void slide_free(void) {
	for (int i = 0; i < SL.nfr; i++) if (SL.fr[i]) wlr_buffer_drop(SL.fr[i]);
	SL.nfr = 0;
	if (SL.track) wlr_scene_node_destroy(&SL.track->node);
	if (SL.knob) wlr_scene_node_destroy(&SL.knob->node);
	if (SL.text) wlr_scene_node_destroy(&SL.text->node);
	SL.track = SL.knob = SL.text = NULL; SL.built = false;
}
static void slide_build(double cy) {
	slide_free();
	if (L.effect != EF_SLIDE || G.greeter) return;
	double s = S();
	SL.w = fmin(G.W * (landscape() ? 0.5 : 0.8), 560 * s); SL.h = 64 * s; SL.x0 = (G.W - SL.w) / 2; SL.cy = cy; SL.kx = 0; SL.drag = false;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)SL.w + 2, (int)SL.h + 2);
	cairo_t *cr = cairo_create(cs);
	rrect_l(cr, 1, 1, SL.w - 1, SL.h - 1, SL.h / 2 - 1);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, SL.h);
	cairo_pattern_add_color_stop_rgba(g, 0, 0, 0, 0, 0.55); cairo_pattern_add_color_stop_rgba(g, 1, 0.1, 0.1, 0.1, 0.35);
	cairo_set_source(cr, g); cairo_fill_preserve(cr); cairo_pattern_destroy(g);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.28); cairo_set_line_width(cr, 1.2); cairo_stroke(cr);
	cairo_destroy(cr); SL.track = put(NULL, cs); cairo_surface_destroy(cs);
	/* the handle: a white disc with an arrow */
	double d = SL.h - 8 * s;
	cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)d + 4, (int)d + 4); cr = cairo_create(cs);
	cairo_arc(cr, d / 2 + 2, d / 2 + 2, d / 2, 0, 2 * M_PI);
	g = cairo_pattern_create_linear(0, 0, 0, d);
	cairo_pattern_add_color_stop_rgb(g, 0, 1, 1, 1); cairo_pattern_add_color_stop_rgb(g, 1, 0.82, 0.84, 0.87);
	cairo_set_source(cr, g); cairo_fill(cr); cairo_pattern_destroy(g);
	double c = d / 2 + 2, a = d * 0.2;
	cairo_set_source_rgb(cr, 0.2, 0.55, 0.85); cairo_set_line_width(cr, d * 0.09); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_move_to(cr, c - a, c); cairo_line_to(cr, c + a, c); cairo_stroke(cr);
	cairo_move_to(cr, c + a * 0.1, c - a * 0.85); cairo_line_to(cr, c + a, c); cairo_line_to(cr, c + a * 0.1, c + a * 0.85); cairo_stroke(cr);
	cairo_destroy(cr); SL.knob = put(NULL, cs); cairo_surface_destroy(cs);
	/* the text, with a shine that sweeps across it: SH_N pictures drawn now, shown in turn */
	const char *t = "Slide to unlock"; double fs = 22 * s, tw = text_w(FONT, t, fs), th = fs * 1.6;
	for (int k = 0; k < SH_N; k++) {
		cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)tw + 4, (int)th); cr = cairo_create(cs);
		PangoLayout *ly = pango_cairo_create_layout(cr);
		char f[200]; snprintf(f, sizeof f, "%s %.1fpx", FONT, fs);
		PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
		pango_layout_set_text(ly, tw_tr(t), -1);
		double c0 = -0.25 * tw + (1.5 * tw) * k / (SH_N - 1), bw = tw * 0.22;
		g = cairo_pattern_create_linear(c0 - bw, 0, c0 + bw, 0);
		cairo_pattern_add_color_stop_rgba(g, 0, 1, 1, 1, 0.55); cairo_pattern_add_color_stop_rgba(g, 0.5, 1, 1, 1, 1); cairo_pattern_add_color_stop_rgba(g, 1, 1, 1, 1, 0.55);
		cairo_pattern_set_extend(g, CAIRO_EXTEND_PAD);
		cairo_move_to(cr, 2, (th - fs * 1.2) / 2); cairo_set_source(cr, g); pango_cairo_show_layout(cr, ly);
		cairo_pattern_destroy(g); g_object_unref(ly); cairo_destroy(cr);
		SL.fr[k] = cbuf_from_surface(cs); cairo_surface_destroy(cs);
	}
	SL.nfr = SH_N; SL.cur = SH_N - 1;
	SL.text = wlr_scene_buffer_create(L.t, SL.fr[SL.cur]);
	SL.built = true;
}
static void slide_apply(void) {
	if (!SL.built) return;
	bool on = L.effect == EF_SLIDE && !L.page && !L.edit;
	wlr_scene_node_set_enabled(&SL.track->node, on); wlr_scene_node_set_enabled(&SL.knob->node, on); wlr_scene_node_set_enabled(&SL.text->node, on);
	if (!on) return;
	double s = S(), y = SL.cy - SL.h / 2, d = SL.h - 8 * s, p = L.p, k = slide_max() > 0 ? SL.kx / slide_max() : 0;
	wlr_scene_node_set_position(&SL.track->node, SL.x0 - 1, y - 1); wlr_scene_buffer_set_opacity(SL.track, p);
	wlr_scene_node_set_position(&SL.knob->node, SL.x0 + 4 * s + SL.kx - 2, y + 4 * s - 2); wlr_scene_buffer_set_opacity(SL.knob, p);
	int tw = SL.fr[0]->width, th = SL.fr[0]->height; double area = SL.x0 + SL.h, aw = SL.w - SL.h;
	wlr_scene_node_set_position(&SL.text->node, area + (aw - tw) / 2 + SL.kx * 0.3, SL.cy - th / 2.0);
	wlr_scene_buffer_set_opacity(SL.text, p * fmax(0, 1 - 1.6 * k));
	(void)d;
}
static void slide_shine_step(void) {   /* one sweep a little more than a second, then a pause */
	if (!SL.built || SL.drag || L.page || L.edit || G.blanked) return;
	if (++SL.tick < 3) return;
	SL.tick = 0; SL.cur = (SL.cur + 1) % (SH_N + 14);
	wlr_scene_buffer_set_buffer(SL.text, SL.fr[SL.cur < SH_N ? SL.cur : SH_N - 1]);
}
static bool slide_down(double x, double y) {
	if (!SL.built || L.effect != EF_SLIDE) return false;
	double s = S(), kx = SL.x0 + 4 * s + SL.kx, ky = SL.cy - SL.h / 2;
	if (x < kx - 16 * s || x > kx + SL.h + 16 * s || y < ky - 20 * s || y > ky + SL.h + 20 * s) return false;
	SL.drag = true; SL.grab = x - SL.kx; tween_stop(&SL.kx);
	sound_play("touch");
	return true;
}
static void slide_motion(double x) { SL.kx = fmax(0, fmin(slide_max(), x - SL.grab)); lock_apply(); schedule_frame(); }
static void slide_up(void) {
	SL.drag = false;
	if (SL.kx >= slide_max() * 0.9) { SL.kx = slide_max(); if (L.sec) { sec_open(); SL.kx = 0; } else unlock_go(); return; }
	tween(&SL.kx, 0, 220, NULL, NULL);
}


/* ------------------------------------------------------------------ Android 4 ring (the firmware's unlock_ring / halo /
 * wave / default pictures): drag the lock out of the ring; a wave pulses while it waits */
static struct { struct wlr_scene_buffer *ring, *wave, *knob; double cx, cy, R, kx, ky, grab_x, grab_y, t0; bool drag, built; } RG;
static void ring_free(void) {
	if (RG.ring) wlr_scene_node_destroy(&RG.ring->node);
	if (RG.wave) wlr_scene_node_destroy(&RG.wave->node);
	if (RG.knob) wlr_scene_node_destroy(&RG.knob->node);
	RG.ring = RG.wave = RG.knob = NULL; RG.built = false;
}
static struct wlr_scene_buffer *img_sb(const char *name, double d) {
	cairo_surface_t *im = tw_img(name); if (!im) return NULL;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)ceil(d), (int)ceil(d)); cairo_t *cr = cairo_create(cs);
	double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), k = d / fmax(iw, ih);
	cairo_translate(cr, (d - iw * k) / 2, (d - ih * k) / 2); cairo_scale(cr, k, k); cairo_set_source_surface(cr, im, 0, 0); cairo_paint(cr);
	cairo_destroy(cr); struct wlr_scene_buffer *sb = put(NULL, cs); cairo_surface_destroy(cs); return sb;
}
static void ring_build(double cy) {
	ring_free();
	if (L.effect != EF_RING || G.greeter || !tw_img("ics-framework/unlock_ring")) return;
	double s = S();
	RG.R = 150 * s; RG.cx = G.W / 2.0; RG.cy = fmin(cy + 10 * s, G.H - (bar_on() ? BAR_H : 0) - RG.R - 6 * s); RG.kx = RG.ky = 0; RG.drag = false;
	RG.wave = img_sb("ics-framework/unlock_wave", RG.R * 2.4);
	RG.ring = img_sb("ics-framework/unlock_ring", RG.R * 2);
	double d = 96 * s;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)d, (int)d); cairo_t *cr = cairo_create(cs);
	tw_fit(cr, "ics-framework/unlock_halo", 0, 0, d, d); tw_fit(cr, "ics-framework/unlock_default", d * 0.2, d * 0.2, d * 0.6, d * 0.6);
	cairo_destroy(cr); RG.knob = put(NULL, cs); cairo_surface_destroy(cs);
	RG.t0 = now_ms(); RG.built = true;
}
static void ring_apply(void) {
	if (!RG.built) return;
	bool on = L.effect == EF_RING && !L.page && !L.edit;
	struct wlr_scene_buffer *n[3] = { RG.ring, RG.wave, RG.knob };
	for (int i = 0; i < 3; i++) if (n[i]) wlr_scene_node_set_enabled(&n[i]->node, on);
	if (!on) return;
	double p = L.p, d = 96 * S();
	if (RG.ring) { wlr_scene_node_set_position(&RG.ring->node, RG.cx - RG.R, RG.cy - RG.R); wlr_scene_buffer_set_opacity(RG.ring, p * (RG.drag ? 1 : 0.0)); }
	if (RG.wave) {   /* a wave from the lock outwards every 1.6 s, while nobody drags */
		double ph = fmod((now_ms() - RG.t0) / 1600.0, 1.0), k = 0.25 + 0.95 * ph, sz = RG.R * 2.4 * k;
		wlr_scene_buffer_set_dest_size(RG.wave, sz, sz);
		wlr_scene_node_set_position(&RG.wave->node, RG.cx - sz / 2, RG.cy - sz / 2);
		wlr_scene_buffer_set_opacity(RG.wave, RG.drag ? 0 : p * 0.8 * sin(M_PI * ph));
	}
	if (RG.knob) { wlr_scene_node_set_position(&RG.knob->node, RG.cx + RG.kx - d / 2, RG.cy + RG.ky - d / 2); wlr_scene_buffer_set_opacity(RG.knob, p); }
}
static bool ring_down(double x, double y) {
	if (!RG.built || L.effect != EF_RING || hypot(x - RG.cx, y - RG.cy) > 70 * S()) return false;
	RG.drag = true; RG.grab_x = x - RG.kx; RG.grab_y = y - RG.ky; tween_stop(&RG.kx); tween_stop(&RG.ky); sound_play("touch");
	lock_apply(); schedule_frame(); return true;
}
static void ring_motion(double x, double y) {
	RG.kx = x - RG.grab_x; RG.ky = y - RG.grab_y;
	if (hypot(RG.kx, RG.ky) > RG.R) { RG.drag = false; if (L.sec) { sec_open(); RG.kx = RG.ky = 0; } else unlock_go(); return; }   /* out of the ring */
	lock_apply(); schedule_frame();
}
static void ring_up(void) { RG.drag = false; tween(&RG.kx, 0, 200, NULL, NULL); tween(&RG.ky, 0, 200, NULL, NULL); }

/* ------------------------------------------------------------------ Padlock: the firmware's 45 pictures of the TouchWiz
 * padlock (keyguard_unlockscreen_lock_01..45) open as the finger moves away */
static struct wlr_buffer *PLF[45]; static int npl; static struct wlr_scene_buffer *plsb;
static void padlock_load(void) {
	if (npl || G.greeter) return;
	for (int i = 0; i < 45; i++) {
		char n[80]; snprintf(n, sizeof n, "ics-framework/keyguard_unlockscreen_lock_%02d", i + 1);
		cairo_surface_t *im = tw_img(n); if (!im) break;
		PLF[npl++] = cbuf_from_surface(im);
	}
}
static void padlock_apply(void) {
	bool on = L.effect == EF_PADLOCK && !L.page && !L.edit && (L.touching || L.leaving) && L.fxa > 0.01;
	if (on && !plsb) { padlock_load(); if (npl) plsb = wlr_scene_buffer_create(L.t, PLF[0]); }
	if (!plsb) return;
	wlr_scene_node_set_enabled(&plsb->node, on);
	if (!on) return;
	double k = L.leaving ? 1 : fmin(1, dist() / threshold()), d = 130 * S();
	int f = (int)lround(k * (npl - 1));
	wlr_scene_buffer_set_buffer(plsb, PLF[f]);
	wlr_scene_buffer_set_dest_size(plsb, d, d);
	wlr_scene_node_set_position(&plsb->node, L.sx - d / 2, L.sy - d / 2 - 40 * S());
	wlr_scene_buffer_set_opacity(plsb, L.fxa * L.p);
	wlr_scene_node_raise_to_top(&plsb->node);
}

static void restack(void);
static void txt_clip(cairo_t *cr, const char *t, double size, double x, double y, double w, double a) {
	t = tw_tr(t);   /* one line, "..." at the end */
	PangoLayout *ly = pango_cairo_create_layout(cr); char f[200]; snprintf(f, sizeof f, "%s %.1fpx", FONT, size);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(t), -1); pango_layout_set_width(ly, (int)(w * PANGO_SCALE)); pango_layout_set_ellipsize(ly, PANGO_ELLIPSIZE_END);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.35 * a); cairo_move_to(cr, x + 1, y + 1); pango_cairo_show_layout(cr, ly);
	cairo_set_source_rgba(cr, 1, 1, 1, a); cairo_move_to(cr, x, y); pango_cairo_show_layout(cr, ly);
	g_object_unref(ly);
}
/* ------------------------------------------------------------------ the music controller of the TouchWiz lock screen:
 * the app that plays sound (MPRIS), its picture, title, and Previous / Play-Pause / Next (keyguard_controller_*) */
static struct { struct wlr_scene_buffer *sb; struct wlr_box b, btn[3]; int press; } MC = { .press = -1 };
static void mc_draw(void) {
	if (!MEDIA.on || G.greeter) { if (MC.sb) { wlr_scene_node_destroy(&MC.sb->node); MC.sb = NULL; } return; }
	double s = S(), W_ = fmin(G.W - 40 * s, 470 * s), H_ = 104 * s, pic = 86 * s;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)W_, (int)H_); cairo_t *cr = cairo_create(cs);
	rrect_l(cr, 0, 0, W_, H_, 8 * s); cairo_set_source_rgba(cr, 0, 0, 0, 0.45); cairo_fill(cr);
	cairo_surface_t *art = MEDIA.art[0] ? image_load(MEDIA.art, (int)pic, (int)pic, true) : NULL;
	double px = 11 * s, py = (H_ - pic) / 2;
	if (art) { cairo_save(cr); rrect_l(cr, px, py, pic, pic, 4 * s); cairo_clip(cr); cairo_set_source_surface(cr, art, px, py); cairo_paint(cr); cairo_restore(cr); cairo_surface_destroy(art); }
	else if (!tw_fit(cr, "ics-framework/keyguard_controller_thumb_01", px, py, pic, pic)) { cairo_set_source_rgba(cr, 1, 1, 1, 0.2); cairo_rectangle(cr, px, py, pic, pic); cairo_fill(cr); }
	double tx = px + pic + 14 * s, tw_ = W_ - tx - 12 * s;
	tw_fit(cr, "ics-framework/keyguard_controller_mini_music_ic_music", tx, 10 * s, 18 * s, 18 * s);
	txt_clip(cr, MEDIA.app, 12.5 * s, tx + 22 * s, 9 * s, tw_ - 22 * s, 0.75);
	txt_clip(cr, MEDIA.title, 17 * s, tx, 26 * s, tw_, 1);
	if (MEDIA.artist[0]) txt_clip(cr, MEDIA.artist, 12.5 * s, tx, 46 * s, tw_, 0.7);
	const char *ic[3] = { "ics-framework/keyguard_controller_music_ic_rew_normal", MEDIA.state == 1 ? "ics-framework/keyguard_controller_music_ic_pause_normal" : "ics-framework/keyguard_controller_music_ic_play_normal", "ics-framework/keyguard_controller_music_ic_ff_normal" };
	double bd = 40 * s, by = H_ - bd - 6 * s, gap = (tw_ - 3 * bd) / 2;
	for (int i = 0; i < 3; i++) {
		double bx = tx + i * (bd + gap);
		bool en = i == 1 || (i == 0 ? MEDIA.prev : MEDIA.next);
		cairo_push_group(cr);
		if (!tw_fit(cr, ic[i], bx, by, bd, bd)) { cairo_arc(cr, bx + bd / 2, by + bd / 2, bd / 2 - 2, 0, 2 * M_PI); cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2); cairo_stroke(cr); }
		cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, !en ? 0.3 : MC.press == i ? 0.55 : 1);
		MC.btn[i] = (struct wlr_box){ (int)(bx - 6 * s), (int)(by - 6 * s), (int)(bd + 12 * s), (int)(bd + 12 * s) };
	}
	cairo_destroy(cr);
	MC.sb = put(MC.sb, cs); cairo_surface_destroy(cs);
	/* under the clock (landscape: the left column; portrait: across) */
	double x = landscape() ? 59 * s : (G.W - W_) / 2, y = landscape() ? 182 * s : 250 * s;
	MC.b = (struct wlr_box){ (int)x, (int)y, (int)W_, (int)H_ };
	wlr_scene_node_set_position(&MC.sb->node, MC.b.x, MC.b.y);
}
static bool mc_down(double x, double y) {
	if (!MC.sb || !MEDIA.on || L.page || L.edit) return false;
	if (x < MC.b.x || x >= MC.b.x + MC.b.width || y < MC.b.y || y >= MC.b.y + MC.b.height) return false;
	for (int i = 0; i < 3; i++) {
		struct wlr_box b = MC.btn[i]; double lx = x - MC.b.x, ly = y - MC.b.y;
		if (lx >= b.x && lx < b.x + b.width && ly >= b.y && ly < b.y + b.height) {
			if (i != 1 && !(i == 0 ? MEDIA.prev : MEDIA.next)) return true;
			MC.press = i; mc_draw(); sound_play("touch");
			media_cmd(i == 0 ? "Previous" : i == 1 ? "PlayPause" : "Next");
			return true;
		}
	}
	return true;   /* on the card: not an unlock swipe */
}
void lock_media_changed(void) { if (L.on) { MC.press = -1; mc_draw(); restack(); lock_apply(); schedule_frame(); } }
/* ------------------------------------------------------------------ widgets on the lock screen: move, size, turn
 * desktop.conf lock_widgets_land / lock_widgets_port: "type,x,y,size,angle,behind,id,orient,style;..." (x, y = the
 * centre as a part of the screen, angle in degrees, behind = between the two pictures of a depth wallpaper).
 * orient = what the widget does in the other orientation: 0 its own place there (a copy with the same id in the
 * other list), 1 placed there automatically (no copy: worked out from this one), 2 not shown there.
 * style: the notifications widget: 0 cards, 1 cards without the text, 2 icons only.
 * Without the key the clock stays where the 4.0.4 keyguard has it (the photos). */
enum { WG_CLOCK, WG_ANALOG, WG_WEATHER, WG_DATE, WG_BATTERY, WG_NOTIF, WG_N };
static const char *wg_label[WG_N] = { "Clock and date", "Analog clock", "Weather", "Date", "Battery", "Notifications" };
#define MAXWG 8
static struct wg { int type; double x, y, s, a; bool behind; struct wlr_scene_buffer *sb; double ow, oh;
	int id, orient, style, corner; bool virt;          /* corner: 0 sharp (Android 4), 1 slightly round, 2 round */                      /* virt: shown here from the other orientation's list */
	double ex, ey, ew, eh;                                  /* the drawing's box before size and turn (touches) */
	int nhit, hidx[6]; double hit[6][4]; } WG[MAXWG];   /* the notification cards (drawing coordinates) */
static int notif_sel = -1; static double notif_sel_t; static uint32_t notif_after;
static int nwg; static bool wg_mode;
static char g_msg1[96], g_msg2[96]; static bool g_chg_icon;
static const char *wg_key_of(bool land) { return land ? "lock_widgets_land" : "lock_widgets_port"; }
static const char *wg_key(void) { return wg_key_of(landscape()); }
static void wg_clear(void) { for (int i = 0; i < nwg; i++) if (WG[i].sb) wlr_scene_node_destroy(&WG[i].sb->node); nwg = 0; }
static int wg_read(const char *key, struct wg *out, int max) {
	const char *v = G.greeter ? "" : cfg_get(key, "");
	char buf[900]; snprintf(buf, sizeof buf, "%s", v); char *sv = NULL; int n = 0;
	for (char *t = strtok_r(buf, ";", &sv); t && n < max; t = strtok_r(NULL, ";", &sv)) {
		struct wg w = { 0 }; int b = 0, id = 0, o = 0, st = 0, co = 0;
		int got = sscanf(t, "%d,%lf,%lf,%lf,%lf,%d,%d,%d,%d,%d", &w.type, &w.x, &w.y, &w.s, &w.a, &b, &id, &o, &st, &co);
		w.corner = got >= 10 ? co % 3 : 0;
		if (got < 5 || w.type < 0 || w.type >= WG_N) continue;
		w.behind = b; w.s = fmax(0.3, fmin(3.5, w.s)); w.x = fmax(0, fmin(1, w.x)); w.y = fmax(0, fmin(1, w.y));
		w.id = got >= 7 && id > 0 ? id : 1000 + n; w.orient = got >= 8 ? o : 0; w.style = got >= 9 ? st : 0;
		out[n++] = w;
	}
	return n;
}
static void wg_write(const char *key, struct wg *w, int n, bool keep_empty) {
	char out[900] = ""; size_t o = 0;
	for (int i = 0; i < n && o < sizeof out; i++) if (!w[i].virt)
		o += snprintf(out + o, sizeof out - o, "%s%d,%.4f,%.4f,%.3f,%.1f,%d,%d,%d,%d,%d", o ? ";" : "", w[i].type, w[i].x, w[i].y, w[i].s, w[i].a, w[i].behind, w[i].id, w[i].orient, w[i].style, w[i].corner);
	cfg_set(key, out[0] ? out : keep_empty ? "none" : "");
}
static void wg_place_auto(struct wg *w);
static void wg_render(struct wg *w);
static void wg_parse(void) {
	wg_clear();
	const char *v = G.greeter ? "" : cfg_get(wg_key(), "");
	wg_mode = v[0] != 0;
	nwg = wg_read(wg_key(), WG, MAXWG);
	/* the other orientation's widgets that place themselves here */
	struct wg o[MAXWG]; int no = wg_read(wg_key_of(!landscape()), o, MAXWG);
	for (int i = 0; i < no && nwg < MAXWG; i++) {
		if (o[i].orient == 2) continue;   /* automatic, or "own place" not placed here yet: placed automatically until moved */
		bool have = false; for (int k = 0; k < nwg; k++) if (WG[k].id == o[i].id) have = true;
		if (have) continue;
		WG[nwg] = o[i]; WG[nwg].virt = true; WG[nwg].sb = NULL; nwg++;
	}
	for (int i = 0; i < nwg; i++) if (WG[i].virt) wg_place_auto(&WG[i]);
}
static int wg_new_id(void) { int id = 1 + (int)(now_ms() / 1000) % 900000; for (int i = 0; i < nwg; i++) if (WG[i].id >= id) id = WG[i].id + 1; return id; }
static void wg_save(void) {
	/* the other orientation: copies for "own place", none for "automatic" and "hidden"; an automatic widget that
	 * was moved here became this orientation's own: the original keeps its place there and turns "own place" */
	bool land = landscape();
	struct wg o[MAXWG]; int no = wg_read(wg_key_of(!land), o, MAXWG);
	bool other_set = cfg_get(wg_key_of(!land), "")[0] != 0;
	for (int i = 0; i < nwg; i++) {
		struct wg *w = &WG[i]; if (w->virt) continue;
		int k = -1; for (int j = 0; j < no; j++) if (o[j].id == w->id) k = j;
		if (w->orient == 0) {
			if (k >= 0) { o[k].orient = 0; o[k].style = w->style; o[k].corner = w->corner; }   /* (no copy yet: it places itself there until moved) */
		} else if (k >= 0) { memmove(&o[k], &o[k + 1], (no - k - 1) * sizeof *o); no--; }
	}
	/* widgets of the other list shown here automatically and removed here: not shown here any more */
	for (int j = 0; j < no; j++) if (o[j].orient != 2) {
		bool here = false; for (int i = 0; i < nwg; i++) if (WG[i].id == o[j].id) here = true;
		if (!here) o[j].orient = 2;
	}
	wg_write(wg_key(), WG, nwg, true);
	if (other_set || no) wg_write(wg_key_of(!land), o, no, true);
	cfg_save();
	wg_mode = true;
}
static void shadow_txt(cairo_t *cr, const char *s, double size, double x, double y, int align, bool bold) {
	PangoLayout *ly = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %s %.1fpx", FONT, bold ? "Bold" : "", size);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(s), -1); int tw, th; pango_layout_get_pixel_size(ly, &tw, &th);
	double ox = align == 1 ? x - tw / 2.0 : align == 2 ? x - tw : x;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.35); cairo_move_to(cr, ox + 1, y + 1); pango_cairo_show_layout(cr, ly);
	set_rgb(cr, clock_rgb(), 1); cairo_move_to(cr, ox, y); pango_cairo_show_layout(cr, ly);
	g_object_unref(ly);
}
static void hand(cairo_t *cr, const char *img, double cx, double cy, double D, double ang, double len, double width) {
	cairo_save(cr); cairo_translate(cr, cx, cy); cairo_rotate(cr, ang);
	cairo_surface_t *im = img ? tw_img(img) : NULL;
	cairo_surface_t *bgi = tw_img("ics-analogclocksimple/modern_bg");   /* the hands have the dial's scale */
	if (im) { double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), k = D / (bgi ? cairo_image_surface_get_width(bgi) : fmax(iw, ih));
		cairo_scale(cr, k, k); cairo_set_source_surface(cr, im, -iw / 2, -ih / 2); cairo_paint(cr); }
	else { cairo_set_source_rgba(cr, 1, 1, 1, 0.95); cairo_set_line_width(cr, width); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_move_to(cr, 0, len * 0.15); cairo_line_to(cr, 0, -len); cairo_stroke(cr); }
	cairo_restore(cr);
}
/* the notifications widget: Android 5's lock screen cards (dark, as TouchWiz), or a row of app icons */
static void notif_paint(cairo_t *cr, struct wg *w) {
	double s = S(); w->nhit = 0;
	int n = n_notifs;
	if (!n && !L.edit) return;   /* nothing to show: the widget is empty */
	if (w->style == 2) {   /* icons: one per app, the count on it */
		double isz = 40 * s, gap = 12 * s, x = 0; int shown = 0;
		if (!n) { shadow_txt(cr, "Notifications", 18 * s, 0, 8 * s, 0, false); return; }
		for (int i = 0; i < n && shown < 6; i++) {
			bool dup = false; for (int k = 0; k < i; k++) if (!strcmp(notifs[k].app, notifs[i].app) && notifs[i].app[0]) dup = true;
			if (dup) continue;
			int cnt = 0; for (int k = 0; k < n; k++) if (!strcmp(notifs[k].app, notifs[i].app)) cnt++;
			cairo_arc(cr, x + isz / 2, isz / 2, isz / 2 + 4 * s, 0, 2 * M_PI); cairo_set_source_rgba(cr, 0, 0, 0, i == notif_sel ? 0.7 : 0.4); cairo_fill(cr);
			if (notifs[i].img) { double iw = cairo_image_surface_get_width(notifs[i].img), ih = cairo_image_surface_get_height(notifs[i].img), k = isz * 0.8 / fmax(iw, ih);
				cairo_save(cr); cairo_translate(cr, x + isz * 0.1, isz * 0.1); cairo_scale(cr, k, k); cairo_set_source_surface(cr, notifs[i].img, 0, 0); cairo_paint(cr); cairo_restore(cr); }
			else { cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_arc(cr, x + isz / 2, isz / 2, isz * 0.18, 0, 2 * M_PI); cairo_fill(cr); }
			if (cnt > 1) { char b[8]; snprintf(b, sizeof b, "%d", cnt);
				cairo_arc(cr, x + isz - 2 * s, 4 * s, 10 * s, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_fill(cr);
				txt(cr, FONT, b, 12 * s, x + isz - 2 * s, -4 * s, 1, 1); }
			if (w->nhit < 6) { w->hidx[w->nhit] = i; w->hit[w->nhit][0] = x - 4 * s; w->hit[w->nhit][1] = -4 * s; w->hit[w->nhit][2] = isz + 8 * s; w->hit[w->nhit][3] = isz + 8 * s; w->nhit++; }
			x += isz + gap; shown++;
		}
		return;
	}
	/* Android 4 (TouchWiz 4.0.4): near-black rows with a divider, the large icon in a
	 * square on the left, white title, grey text, the time at the top right; sharp corners unless the widget's
	 * "Corners" option rounds them */
	double cw = 400 * s, ch = 64 * s, g = 2 * s, y = 0, rad = w->corner == 0 ? 0 : w->corner == 1 ? 6 * s : 14 * s;
	if (!n) {
		if (rad > 0) rrect_l(cr, 0, 0, cw, ch, rad); else cairo_rectangle(cr, 0, 0, cw, ch);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_fill(cr);
		txt(cr, FONT, "Notifications appear here", 15 * s, cw / 2, ch / 2 - 10 * s, 1, 0.8);
		return;
	}
	int show = n > 3 ? 3 : n;
	for (int i = 0; i < show; i++) {
		struct notif *nf = &notifs[i];
		cairo_save(cr);
		if (rad > 0) { rrect_l(cr, 0, y, cw, ch, rad); cairo_clip(cr); }
		cairo_rectangle(cr, 0, y, cw, ch); cairo_set_source_rgba(cr, 0.04, 0.04, 0.04, 0.9); cairo_fill(cr);   /* Android 4: near black rows */
		double isz = ch;                                   /* the large icon square, as Android 4 */
		cairo_rectangle(cr, 0, y, isz, isz); cairo_set_source_rgba(cr, 0.2, 0.2, 0.2, 0.9); cairo_fill(cr);
		if (nf->img) { double iw = cairo_image_surface_get_width(nf->img), ih = cairo_image_surface_get_height(nf->img), k = isz * 0.7 / fmax(iw, ih);
			cairo_save(cr); cairo_translate(cr, (isz - iw * k) / 2, y + (isz - ih * k) / 2); cairo_scale(cr, k, k); cairo_set_source_surface(cr, nf->img, 0, 0); cairo_paint(cr); cairo_restore(cr); }
		if (i == notif_sel) { cairo_rectangle(cr, 0, y, cw, ch); cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_fill(cr); }
		cairo_rectangle(cr, 0, y + ch - 1, cw, 1); cairo_set_source_rgba(cr, 1, 1, 1, 0.13); cairo_fill(cr);   /* the divider */
		cairo_restore(cr);
		int mins = (now_ms() - nf->t) / 60000; char ago[24];
		if (mins < 1) snprintf(ago, sizeof ago, "now"); else if (mins < 60) snprintf(ago, sizeof ago, "%d min", mins); else snprintf(ago, sizeof ago, "%d h", mins / 60);
		double agw = text_w(FONT, ago, 12 * s), tx = isz + 12 * s;
		const char *title = w->style == 1 ? (nf->app[0] ? nf->app : "New notification") : nf->summary;
		txt_clip(cr, title, 17 * s, tx, y + 9 * s, cw - tx - agw - 18 * s, 1);
		if (w->style == 1) txt_clip(cr, "Contents hidden", 14 * s, tx, y + 35 * s, cw - tx - 10 * s, 0.6);
		else txt_clip(cr, nf->body[0] ? nf->body : nf->app, 14 * s, tx, y + 35 * s, cw - tx - 10 * s, 0.62);
		txt(cr, FONT, ago, 12 * s, cw - 10 * s, y + 11 * s, 2, 0.6);
		if (w->nhit < 6) { w->hidx[w->nhit] = i; w->hit[w->nhit][0] = 0; w->hit[w->nhit][1] = y; w->hit[w->nhit][2] = cw; w->hit[w->nhit][3] = ch; w->nhit++; }
		y += ch + g;
	}
	if (n > show) { char m[40]; snprintf(m, sizeof m, "+%d more", n - show); txt(cr, FONT, m, 13 * s, cw / 2, y, 1, 0.85); y += 20 * s; }
	if (notif_sel >= 0 && notif_sel < show && now_ms() - notif_sel_t < 3000) txt(cr, FONT, "Tap again to open", 13 * s, cw / 2, y, 1, 0.9);
}
/* one widget at its natural size, drawn around (0, 0) */
static void wg_paint(cairo_t *cr, struct wg *wd) {
	double s = S(); int type = wd->type;
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	switch (type) {
	case WG_NOTIF: notif_paint(cr, wd); break;
	case WG_CLOCK:
		status_block_d(cr, 0, 0, 0, 75 * s, "%a, %e %b", 26 * s, g_msg1, g_msg2, g_chg_icon);
		break;
	case WG_ANALOG: {
		double D = 210 * s, c = D / 2;
		const char *base = tw_img("ics-analogclocksimple/modern_bg") ? "ics-analogclocksimple/modern_" : NULL;
		char n[96];
		if (base) { snprintf(n, sizeof n, "%sbg", base); tw_fit(cr, n, 0, 0, D, D); }
		else { cairo_arc(cr, c, c, c - 2, 0, 2 * M_PI); cairo_set_source_rgba(cr, 0, 0, 0, 0.3); cairo_fill_preserve(cr); cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_set_line_width(cr, 3 * s); cairo_stroke(cr);
			for (int i = 0; i < 12; i++) { double a = i * M_PI / 6; cairo_move_to(cr, c + sin(a) * c * 0.8, c - cos(a) * c * 0.8); cairo_line_to(cr, c + sin(a) * c * 0.9, c - cos(a) * c * 0.9); cairo_stroke(cr); } }
		double hm = (tm.tm_hour % 12 + tm.tm_min / 60.0) / 12 * 2 * M_PI, mm = tm.tm_min / 60.0 * 2 * M_PI;
		if (base) { snprintf(n, sizeof n, "%shour", base); hand(cr, n, c, c, D, hm, 0, 0); snprintf(n, sizeof n, "%smin", base); hand(cr, n, c, c, D, mm, 0, 0);
			snprintf(n, sizeof n, "%spin", base); hand(cr, n, c, c, D, 0, 0, 0); }
		else { hand(cr, NULL, c, c, D, hm, c * 0.5, 6 * s); hand(cr, NULL, c, c, D, mm, c * 0.75, 4 * s); }
		break; }
	case WG_WEATHER: {
		double temp; char unit[4], city[80]; int code;
		if (ui_weather_now(&temp, unit, city, sizeof city, &code)) {
			ui_weather_icon(cr, 0, 0, 80 * s);
			char tb[32]; snprintf(tb, sizeof tb, "%.0f°%s", temp, unit);
			shadow_txt(cr, tb, 54 * s, 90 * s, 2 * s, 0, false);
			shadow_txt(cr, city, 20 * s, 92 * s, 66 * s, 0, false);
		} else { shadow_txt(cr, "Weather", 30 * s, 0, 0, 0, false); shadow_txt(cr, "Open Weather once to choose the city", 16 * s, 0, 40 * s, 0, false); }
		break; }
	case WG_DATE: {
		char d[8], w[32], m[40]; strftime(d, sizeof d, "%e", &tm); strftime(w, sizeof w, "%A", &tm); strftime(m, sizeof m, "%B %Y", &tm);
		char *dp = d; while (*dp == ' ') dp++;
		double dw = text_w(FONT, dp, 96 * s);
		shadow_txt(cr, dp, 96 * s, 0, 0, 0, true);
		shadow_txt(cr, w, 30 * s, dw + 14 * s, 22 * s, 0, true);
		shadow_txt(cr, m, 22 * s, dw + 14 * s, 62 * s, 0, false);
		break; }
	case WG_BATTERY: {
		int cap = -1; FILE *f = fopen("/sys/class/power_supply/battery/capacity", "r"); if (f) { if (fscanf(f, "%d", &cap) != 1) cap = -1; fclose(f); }
		double w = 64 * s, h = 30 * s;
		cairo_set_source_rgba(cr, 0, 0, 0, 0.3); rrect_l(cr, 1, 1, w, h, 5 * s); cairo_fill(cr);
		set_rgb(cr, clock_rgb(), 0.95); cairo_set_line_width(cr, 2.5 * s); rrect_l(cr, 0, 0, w, h, 5 * s); cairo_stroke(cr);
		cairo_rectangle(cr, w + 1, h * 0.3, 4 * s, h * 0.4); cairo_fill(cr);
		double k = cap < 0 ? 1 : cap / 100.0;
		if (cap >= 0 && cap <= 15) cairo_set_source_rgb(cr, 0.95, 0.3, 0.25);
		rrect_l(cr, 4 * s, 4 * s, (w - 8 * s) * k, h - 8 * s, 3 * s); cairo_fill(cr);
		char tb[16]; snprintf(tb, sizeof tb, cap < 0 ? "--" : "%d%%", cap);
		shadow_txt(cr, tb, 26 * s, w + 16 * s, -1 * s, 0, false);
		break; }
	}
}
/* draw a widget into its scene buffer: turned and sized; the picture's size follows the turn */
static void wg_render(struct wg *w) {
	cairo_surface_t *rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
	cairo_t *cr = cairo_create(rec); wg_paint(cr, w); cairo_destroy(cr);
	double ex, ey, ew, eh; cairo_recording_surface_ink_extents(rec, &ex, &ey, &ew, &eh);
	if (ew < 1 || eh < 1) { ew = eh = 10; ex = ey = 0; }
	w->ex = ex; w->ey = ey; w->ew = ew; w->eh = eh;
	double a = w->a * M_PI / 180, c = fabs(cos(a)), sn = fabs(sin(a));
	w->ow = ew * w->s; w->oh = eh * w->s;
	double bw = w->ow * c + w->oh * sn + 4, bh = w->ow * sn + w->oh * c + 4;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)ceil(bw), (int)ceil(bh));
	cr = cairo_create(cs);
	cairo_translate(cr, bw / 2, bh / 2); cairo_rotate(cr, a); cairo_scale(cr, w->s, w->s); cairo_translate(cr, -(ex + ew / 2), -(ey + eh / 2));
	cairo_set_source_surface(cr, rec, 0, 0); cairo_paint(cr);
	cairo_destroy(cr); cairo_surface_destroy(rec);
	w->sb = put(w->sb, cs); cairo_surface_destroy(cs);
	wlr_scene_buffer_set_dest_size(w->sb, 0, 0);
	wlr_scene_node_set_position(&w->sb->node, (int)lround(w->x * G.W - bw / 2), (int)lround(w->y * G.H - bh / 2));
}
/* the turned box of a widget stays on the screen (it may not be bigger than the screen) */
static void wg_ext(struct wg *w, double *hx, double *hy) { double a = w->a * M_PI / 180, m = L.edit ? 12 * S() : 0; *hx = (fabs(w->ow * cos(a)) + fabs(w->oh * sin(a))) / 2 + m; *hy = (fabs(w->ow * sin(a)) + fabs(w->oh * cos(a))) / 2 + m; }
static bool wg_fits(struct wg *w) { double hx, hy; wg_ext(w, &hx, &hy); return w->x * G.W - hx >= -1 && w->x * G.W + hx <= G.W + 1 && w->y * G.H - hy >= -1 && w->y * G.H + hy <= G.H + 1; }
static void wg_clamp(struct wg *w) {
	double hx, hy; wg_ext(w, &hx, &hy);
	double cx = w->x * G.W, cy = w->y * G.H;
	cx = hx * 2 >= G.W ? G.W / 2.0 : fmax(hx, fmin(G.W - hx, cx)); cy = hy * 2 >= G.H ? G.H / 2.0 : fmax(hy, fmin(G.H - hy, cy));
	w->x = cx / G.W; w->y = cy / G.H;
}
static void wg_render_all(void) {
	for (int i = 0; i < nwg; i++) { wg_render(&WG[i]); if (!L.edit && !wg_fits(&WG[i])) { wg_clamp(&WG[i]); wg_render(&WG[i]); } }
}
/* the clock widget where the 4.0.4 keyguard draws it (the start of the editor without saved widgets) */
static void wg_default(void) {
	double s = S();   /* (widgets placed here from the other orientation stay, after the clock) */
	if (nwg >= MAXWG) nwg = MAXWG - 1;
	memmove(&WG[1], &WG[0], nwg * sizeof *WG); nwg++; int keep = nwg; nwg = 0;
	cairo_surface_t *rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
	struct wg tmp = { .type = WG_CLOCK };
	cairo_t *cr = cairo_create(rec); wg_paint(cr, &tmp); cairo_destroy(cr);
	double ex, ey, ew, eh; cairo_recording_surface_ink_extents(rec, &ex, &ey, &ew, &eh); cairo_surface_destroy(rec);
	double ox = landscape() ? 59 * s : 40 * s, oy = landscape() ? 48 * s : 40 * s;
	WG[0] = (struct wg){ .type = WG_CLOCK, .x = (ox + ex + ew / 2) / G.W, .y = (oy + ey + eh / 2) / G.H, .s = 1, .behind = true, .id = 1, .orient = 0 };
	nwg = keep;
}
/* "placed automatically": the same part of the screen if it is free, otherwise the nearest free place; smaller if it
 * does not fit (the shortcuts and "Swipe screen to unlock" at the bottom stay clear) */
static bool box_hits(double ax, double ay, double aw, double ah, double bx, double by, double bw, double bh) { return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah; }
static void wg_place_auto(struct wg *w) {
	wg_render(w);
	double s = S(), maxw = G.W * 0.92, maxh = AH() * 0.6;
	if (w->ow > maxw || w->oh > maxh) { w->s *= fmin(maxw / w->ow, maxh / w->oh); wg_render(w); }
	double bot = AH() - (landscape() ? 230 : 160) * s;   /* above the shortcuts and the hint */
	double ox = w->x, oy = w->y, best = 1e9, bx = ox, by = oy;
	for (int gy = 0; gy <= 12; gy++) for (int gx = 0; gx <= 12; gx++) {
		double cx = gx / 12.0, cy = gy / 12.0;
		if (gx == 0 && gy == 0) { cx = ox; cy = oy; }
		struct wg t = *w; t.x = cx; t.y = cy; wg_clamp(&t);
		double hx, hy; wg_ext(&t, &hx, &hy); double x0 = t.x * G.W - hx, y0 = t.y * G.H - hy;
		if (y0 + 2 * hy > bot && 2 * hy < bot) continue;
		bool free_ = true;
		for (int i = 0; i < nwg; i++) { struct wg *o = &WG[i]; if (o == w || o->virt || !o->ow) continue;
			double ohx, ohy; wg_ext(o, &ohx, &ohy);
			if (box_hits(x0, y0, 2 * hx, 2 * hy, o->x * G.W - ohx, o->y * G.H - ohy, 2 * ohx, 2 * ohy)) free_ = false; }
		if (!wg_mode && box_hits(x0, y0, 2 * hx, 2 * hy, 0, 0, 420 * s, 200 * s)) free_ = false;   /* the 4.0.4 clock */
		if (!free_) continue;
		double d = hypot(t.x - ox, t.y - oy);
		if (d < best) { best = d; bx = t.x; by = t.y; }
	}
	w->x = bx; w->y = by; wg_clamp(w);
}

/* the order of the pictures, bottom to top */
static void restack(void) {
	struct wlr_scene_buffer *order[16]; int n = 0;
	if (L.bg) order[n++] = L.bg;
	if (L.live) order[n++] = L.live;
	for (int i = 0; i < n; i++) wlr_scene_node_raise_to_top(&order[i]->node);
	bool dep = depth() && cfg_get("lock_widgets_depth", "1")[0] == '1';   /* Lock screen style: widgets behind the picture */
	for (int i = 0; i < nwg; i++) if (WG[i].sb && dep && WG[i].behind) wlr_scene_node_raise_to_top(&WG[i].sb->node);
	if (L.dclk) wlr_scene_node_raise_to_top(&L.dclk->node);
	if (L.fg) wlr_scene_node_raise_to_top(&L.fg->node);
	for (int i = 0; i < nwg; i++) if (WG[i].sb && !(dep && WG[i].behind)) wlr_scene_node_raise_to_top(&WG[i].sb->node);
	struct wlr_scene_buffer *top[] = { L.info, MC.sb, L.hint, L.sc, SL.track, SL.text, SL.knob, RG.wave, RG.ring, RG.knob };
	for (size_t i = 0; i < sizeof top / sizeof *top; i++) if (top[i]) wlr_scene_node_raise_to_top(&top[i]->node);
	for (int i = 0; i < FX_N; i++) if (L.fx[i]) wlr_scene_node_raise_to_top(&L.fx[i]->node);
	for (int i = 0; i < NB; i++) if (B[i].sb) wlr_scene_node_raise_to_top(&B[i].sb->node);
	if (L.edsb) wlr_scene_node_raise_to_top(&L.edsb->node);
	if (L.secbuf) wlr_scene_node_raise_to_top(&L.secbuf->node);
	if (L.lbar) wlr_scene_node_raise_to_top(&L.lbar->node);
}

/* ------------------------------------------------------------------ live wallpaper: goya-livewall sends raw pictures */
static const char *live_src(void) {
	const char *v = G.greeter ? "" : cfg_get("lock_live", "");
	return v[0] && access(v, R_OK) == 0 ? v : NULL;
}
static void live_stop(void) {
	if (L.live_src) { wl_event_source_remove(L.live_src); L.live_src = NULL; }
	if (L.live_fd >= 0) { close(L.live_fd); L.live_fd = -1; }
	if (L.live_pid > 0) { kill(L.live_pid, SIGTERM); L.live_pid = 0; }
	free(L.live_buf); L.live_buf = NULL; L.live_have = 0;
}
static int live_readable(int fd, uint32_t mask, void *d) {
	size_t fsz = (size_t)L.live_w * L.live_h * 4; bool got = false;
	for (;;) {
		ssize_t r = read(fd, L.live_buf + L.live_have, fsz - L.live_have);
		if (r > 0) { L.live_have += r; if (L.live_have == fsz) { got = true; L.live_have = 0;
				/* the newest whole picture wins; older ones in the pipe are read over */
				cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_RGB24, L.live_w, L.live_h);
				cairo_surface_flush(cs);
				if (cairo_image_surface_get_stride(cs) == L.live_w * 4) memcpy(cairo_image_surface_get_data(cs), L.live_buf, fsz);
				cairo_surface_mark_dirty(cs);
				L.live = put(L.live, cs); cairo_surface_destroy(cs);
			} continue; }
		if (r < 0 && errno == EAGAIN) break;
		live_stop(); break;   /* the helper ended */
	}
	if (got) { if (L.live) { wlr_scene_node_place_above(&L.live->node, &L.bg->node); wlr_scene_buffer_set_opacity(L.live, L.p); } schedule_frame(); }
	return 0;
}
static void live_start(void) {
	const char *src = live_src();
	if (!src || G.blanked || !L.on) { live_stop(); if (L.live && !src) { wlr_scene_node_destroy(&L.live->node); L.live = NULL; } return; }
	if (L.live_pid > 0 && L.live_w == G.W && L.live_h == G.H) return;
	live_stop();
	char w[16], h[16]; snprintf(w, sizeof w, "%d", G.W); snprintf(h, sizeof h, "%d", G.H);
	char *argv[] = { "goya-livewall", (char *)src, w, h, NULL };
	L.live_pid = spawn_out(argv, &L.live_fd);
	if (L.live_pid <= 0) return;
	L.live_w = G.W; L.live_h = G.H; L.live_buf = malloc((size_t)G.W * G.H * 4); L.live_have = 0;
	L.live_src = wl_event_loop_add_fd(G.loop, L.live_fd, WL_EVENT_READABLE | WL_EVENT_HANGUP, live_readable, NULL);
}

/* ------------------------------------------------------------------ the editor on the lock screen (long press) */
enum { ED_NONE, ED_MOVE, ED_SIZE, ED_TURN, ED_BAR, ED_POP };
enum { POP_NONE, POP_ADD, POP_EFFECT, POP_WALL };
static struct { int sel, drag, pop, press; double gx, gy, s0, a0, d0, ang0, ax, ay; struct wg saved[MAXWG]; int nsaved; bool saved_mode;
	struct wlr_box btn[6], row[12]; int nrow; struct wlr_box chip[4]; int chip_kind[4], nchip; } E = { .sel = -1 };
static const char *EF_KEYS[] = { "circle", "light", "bubbles", "slide", "ring", "padlock" },
	*EF_LABELS[] = { "Circle (Galaxy Tab 2)", "Light", "Bubbles", "Slide to unlock", "Android 4 ring", "Padlock (TouchWiz)" };
#define NEF 6
/* live wallpapers: TabWizDE's own, and the Android 4 ones made from YOUR firmware's pictures by the importer */
static const char *LIVE_PATHS[] = { "/usr/local/share/goya/live/bubbles", "/usr/local/share/goya/live/aurora", "/usr/local/share/goya/live/stardust",
	"/usr/local/share/goya/touchwiz/live/phasebeam", "/usr/local/share/goya/touchwiz/live/noisefield" },
	*LIVE_LABELS[] = { "Live: Bubbles", "Live: Aurora", "Live: Stardust", "Live: Phase Beam (Android 4)", "Live: Noise Field (Android 4)" };
static int live_map[8], nlive_map;
static void wg_corners(struct wg *w, double pts[4][2], double grow) {
	double a = w->a * M_PI / 180, c = cos(a), sn = sin(a), hx = w->ow / 2 + grow, hy = w->oh / 2 + grow, cx = w->x * G.W, cy = w->y * G.H;
	double L4[4][2] = { { -hx, -hy }, { hx, -hy }, { hx, hy }, { -hx, hy } };
	for (int i = 0; i < 4; i++) { pts[i][0] = cx + L4[i][0] * c - L4[i][1] * sn; pts[i][1] = cy + L4[i][0] * sn + L4[i][1] * c; }
}
static bool wg_hit(struct wg *w, double x, double y, double pad) {
	double a = -w->a * M_PI / 180, dx = x - w->x * G.W, dy = y - w->y * G.H;
	double lx = dx * cos(a) - dy * sin(a), ly = dx * sin(a) + dy * cos(a);
	return fabs(lx) <= w->ow / 2 + pad && fabs(ly) <= w->oh / 2 + pad;
}
static void handle_icon(cairo_t *cr, double x, double y, double r, int kind) {   /* 0 remove, 1 turn, 2 size (TouchWiz discs) */
	if (kind == 2 && tw_fit(cr, "ics-framework/resize_right_diagonal", x - r * 1.25, y - r * 1.25, r * 2.5, r * 2.5)) return;
	cairo_arc(cr, x + r * 0.06, y + r * 0.1, r, 0, 2 * M_PI); cairo_set_source_rgba(cr, 0, 0, 0, 0.35); cairo_fill(cr);
	cairo_arc(cr, x, y, r, 0, 2 * M_PI);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, y - r, 0, y + r);
	cairo_pattern_add_color_stop_rgb(g, 0, 1, 1, 1); cairo_pattern_add_color_stop_rgb(g, 1, 0.82, 0.83, 0.85);
	cairo_set_source(cr, g); cairo_fill(cr); cairo_pattern_destroy(g);
	if (kind == 0 && tw_fit(cr, "ics-launcher2/ic_delete_normal", x - r * 0.75, y - r * 0.75, r * 1.5, r * 1.5)) return;
	cairo_set_source_rgb(cr, 0.22, 0.22, 0.22); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_width(cr, r * 0.16); double k = r * 0.45;
	if (kind == 0) { cairo_move_to(cr, x - k, y - k); cairo_line_to(cr, x + k, y + k); cairo_move_to(cr, x + k, y - k); cairo_line_to(cr, x - k, y + k); cairo_stroke(cr); }
	else { cairo_arc(cr, x, y, k, -M_PI * 0.9, M_PI * 0.55); cairo_stroke(cr);
		double ex = x + k * cos(M_PI * 0.55), ey = y + k * sin(M_PI * 0.55);
		cairo_move_to(cr, ex - k * 0.55, ey - k * 0.05); cairo_line_to(cr, ex, ey); cairo_line_to(cr, ex + k * 0.15, ey - k * 0.6); cairo_stroke(cr); }
}
static double HR(void) { return 20 * S(); }
static void ed_draw(void) {
	double s = S();
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, G.H);
	cairo_t *cr = cairo_create(cs);
	/* TouchWiz edit mode: one holo dark bar at the bottom (choices | Cancel, Done); the clock keeps its place */
	double bar_bottom = G.H - (bar_on() ? BAR_H : 0);
	cairo_pattern_t *g;
	{ const char *h = E.sel >= 0 ? "Drag to move it. Corners: turn, size, remove." : "Tap the clock or a widget to change it.";
	  double fs = 14 * s, w_ = text_w(FONT, h, fs) + 32 * s, y0 = bar_bottom - 58 * s - 44 * s;
	  rrect_l(cr, (G.W - w_) / 2, y0, w_, 30 * s, 15 * s); cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_fill(cr);
	  txt(cr, FONT, h, fs, G.W / 2.0, y0 + (30 * s - fs * 1.3) / 2, 1, 1); }
	for (int i = 0; i < nwg; i++) {
		double p[4][2]; wg_corners(&WG[i], p, 10 * s);
		cairo_move_to(cr, p[0][0], p[0][1]); for (int k = 1; k < 4; k++) cairo_line_to(cr, p[k][0], p[k][1]); cairo_close_path(cr);
		if (i == E.sel) {   /* the holo frame of a widget being resized */
			cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.18); cairo_fill_preserve(cr);
			cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_set_line_width(cr, 2.5 * s); cairo_stroke(cr);
		} else { double dash[] = { 6 * s, 5 * s }; cairo_set_dash(cr, dash, 2, 0); cairo_set_source_rgba(cr, 1, 1, 1, 0.55); cairo_set_line_width(cr, 1.2 * s); cairo_stroke(cr); cairo_set_dash(cr, NULL, 0, 0); }
		if (i == E.sel) {
			double q[4][2]; wg_corners(&WG[i], q, 10 * s);
			handle_icon(cr, q[0][0], q[0][1], HR(), 0); handle_icon(cr, q[1][0], q[1][1], HR(), 1); handle_icon(cr, q[2][0], q[2][1], HR(), 2);
			/* the widget's choices under it: depth layer, the other orientation, the notifications' look */
			const char *ct[4]; int ck[4], nc = 0;
			static const char *CO_T[3] = { "Corners: sharp", "Corners: slightly round", "Corners: round" };
			static const char *OR_T[3] = { "Other orientation: own place", "Other orientation: automatic", "Other orientation: hidden" };
			static const char *ST_T[3] = { "Cards", "Cards, text hidden", "Icons only" };
			if (depth() && cfg_get("lock_widgets_depth", "1")[0] == '1') { ct[nc] = WG[i].behind ? "Behind the picture" : "In front of the picture"; ck[nc++] = 0; }
			ct[nc] = WG[i].virt ? "Placed automatically (move it to keep it here)" : OR_T[WG[i].orient % 3]; ck[nc++] = 1;
			if (WG[i].type == WG_NOTIF) { ct[nc] = ST_T[WG[i].style % 3]; ck[nc++] = 2; ct[nc] = CO_T[WG[i].corner % 3]; ck[nc++] = 3; }
			double fs = 14 * s, ch = 32 * s, gap = 8 * s, totw = 0, tws[4];
			for (int c = 0; c < nc; c++) { tws[c] = text_w(FONT, ct[c], fs) + 28 * s; totw += tws[c] + (c ? gap : 0); }
			bool stack = totw > G.W - 16 * s;
			double blockh = stack ? nc * ch + (nc - 1) * gap : ch;
			double my = fmax(fmax(q[0][1], q[1][1]), fmax(q[2][1], q[3][1])) + 14 * s;
			if (my + blockh > G.H - 100 * s) my = fmin(fmin(q[0][1], q[1][1]), fmin(q[2][1], q[3][1])) - blockh - 14 * s;
			my = fmax(4, my);
			double mx = stack ? 0 : fmax(4, fmin(G.W - totw - 4, WG[i].x * G.W - totw / 2));
			E.nchip = nc;
			for (int c = 0; c < nc; c++) {
				double x0 = stack ? fmax(4, fmin(G.W - tws[c] - 4, WG[i].x * G.W - tws[c] / 2)) : mx, y0 = stack ? my + c * (ch + gap) : my;
				rrect_l(cr, x0, y0, tws[c], ch, ch / 2); cairo_set_source_rgba(cr, 0.12, 0.45, 0.75, 0.92); cairo_fill(cr);
				txt(cr, FONT, ct[c], fs, x0 + tws[c] / 2, y0 + (ch - fs * 1.25) / 2, 1, 1);
				E.chip[c] = (struct wlr_box){ (int)x0, (int)y0, (int)tws[c], (int)ch }; E.chip_kind[c] = ck[c];
				if (!stack) mx += tws[c] + gap;
			}
		}
	}
	/* the bar at the bottom: the choices, TouchWiz holo dark */
	const char *bt[6] = { "Add widget", "Unlock effect", "Wallpaper", "Clock style", "Done", "Cancel" };
	int order[6] = { 0, 1, 2, 3, 5, 4 };
	double bh = 58 * s, by = bar_bottom - bh;
	g = cairo_pattern_create_linear(0, by, 0, bar_bottom);
	cairo_pattern_add_color_stop_rgba(g, 0, 0.13, 0.14, 0.15, 0.95); cairo_pattern_add_color_stop_rgba(g, 1, 0.04, 0.04, 0.05, 0.95);
	cairo_set_source(cr, g); cairo_rectangle(cr, 0, by, G.W, bh); cairo_fill(cr); cairo_pattern_destroy(g);
	cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, 0, by, G.W, 2 * s); cairo_fill(cr);
	double x = 0, wide = (G.W * 0.72) / 4, small = (G.W * 0.28) / 2;
	for (int k = 0; k < 6; k++) {
		int i = order[k]; double bw = k < 4 ? wide : small;
		if (E.press == i) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.45); cairo_rectangle(cr, x, by + 2 * s, bw, bh - 2 * s); cairo_fill(cr); }
		if (k) { cairo_set_source_rgba(cr, 1, 1, 1, k == 4 ? 0.3 : 0.12); cairo_rectangle(cr, x, by + 12 * s, 1, bh - 24 * s); cairo_fill(cr); }
		double fs = (G.W < 700 ? 13 : 15) * s;
		if (k >= 4) {   /* Cancel / Done with the launcher's own marks */
			const char *ic = i == 4 ? "ics-launcher2/menu_top_ic_done_normal" : "ics-launcher2/menu_top_ic_cancel";
			double tw = text_w(FONT, bt[i], fs), x0 = x + (bw - tw - 28 * s) / 2;
			tw_fit(cr, ic, x0, by + (bh - 22 * s) / 2, 22 * s, 22 * s);
			txt(cr, FONT, bt[i], fs, x0 + 28 * s, by + (bh - fs * 1.3) / 2, 0, 1);
		} else txt(cr, FONT, bt[i], fs, x + bw / 2, by + (bh - fs * 1.3) / 2, 1, 1);
		E.btn[i] = (struct wlr_box){ (int)x, (int)by, (int)bw, (int)bh };
		x += bw;
	}
	/* a list in the middle */
	E.nrow = 0;
	if (E.pop) {
		const char *title = E.pop == POP_ADD ? "Add a widget" : E.pop == POP_EFFECT ? "Unlock effect" : "Lock screen wallpaper";
		const char *rows[12]; int nr = 0, cur = -1;
		if (E.pop == POP_ADD) for (int i = 0; i < WG_N; i++) rows[nr++] = wg_label[i];
		else if (E.pop == POP_EFFECT) { for (int i = 0; i < NEF; i++) rows[nr++] = EF_LABELS[i]; cur = L.effect; }
		else { rows[nr++] = "Picture"; const char *lv = cfg_get("lock_live", ""); if (!lv[0]) cur = 0; nlive_map = 0;
			for (int i = 0; i < 5; i++) { if (access(LIVE_PATHS[i], R_OK)) continue; live_map[nlive_map++] = i; rows[nr] = LIVE_LABELS[i]; if (!strcmp(lv, LIVE_PATHS[i])) cur = nr; nr++; }
			if (lv[0] && cur < 0) cur = nr;
			rows[nr++] = "My video or picture... (Settings)"; }
		double rh = 54 * s, pw = fmin(G.W - 40 * s, 440 * s), ph = 60 * s + nr * rh, px = (G.W - pw) / 2, py = fmax(70 * s, (G.H - ph) / 2 - 20 * s);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45); cairo_rectangle(cr, 0, 0, G.W, G.H); cairo_fill(cr);
		rrect_l(cr, px, py, pw, ph, 6 * s); cairo_set_source_rgb(cr, 0.97, 0.97, 0.97); cairo_fill(cr);
		cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_rectangle(cr, px, py + 56 * s, pw, 2 * s); cairo_fill(cr);
		cairo_save(cr); cairo_set_source_rgb(cr, 0.2, 0.71, 0.9);
		PangoLayout *ly = pango_cairo_create_layout(cr); char f[160]; snprintf(f, sizeof f, "%s %.1fpx", FONT, 19 * s);
		PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
		pango_layout_set_text(ly, tw_tr(title), -1); cairo_move_to(cr, px + 18 * s, py + 16 * s); pango_cairo_show_layout(cr, ly);
		for (int i = 0; i < nr; i++) {
			double ry = py + 60 * s + i * rh;
			if (i) { cairo_set_source_rgb(cr, 0.86, 0.86, 0.86); cairo_rectangle(cr, px + 12 * s, ry, pw - 24 * s, 1); cairo_fill(cr); }
			cairo_set_source_rgb(cr, 0.12, 0.12, 0.12); pango_layout_set_text(ly, tw_tr(rows[i]), -1); cairo_move_to(cr, px + 18 * s, ry + (rh - 17 * s * 1.3) / 2); pango_cairo_show_layout(cr, ly);
			if (i == cur) { cairo_arc(cr, px + pw - 30 * s, ry + rh / 2, 9 * s, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_fill(cr); }
			else if (E.pop != POP_ADD) { cairo_arc(cr, px + pw - 30 * s, ry + rh / 2, 9 * s, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.6, 0.6, 0.6); cairo_set_line_width(cr, 1.5 * s); cairo_stroke(cr); }
			E.row[E.nrow++] = (struct wlr_box){ (int)px, (int)ry, (int)pw, (int)rh };
		}
		g_object_unref(ly); cairo_restore(cr);
	}
	cairo_destroy(cr);
	L.edsb = put(L.edsb, cs); cairo_surface_destroy(cs);
	wlr_scene_node_raise_to_top(&L.edsb->node);
	schedule_frame();
}
static void edit_begin(void) {
	L.edit = true; L.page = false; L.touching = false; L.fxa = 0;
	E.nsaved = nwg; memcpy(E.saved, WG, sizeof WG); for (int i = 0; i < nwg; i++) E.saved[i].sb = NULL;
	E.saved_mode = wg_mode;
	if (!wg_mode) { wg_default(); wg_mode = true; if (L.dclk) { wlr_scene_node_destroy(&L.dclk->node); L.dclk = NULL; } draw_info(); wg_render_all(); }
	E.sel = -1; E.drag = ED_NONE; E.pop = POP_NONE; E.press = -1;
	for (int i = 0; i < nwg; i++) if (!wg_fits(&WG[i])) { wg_clamp(&WG[i]); wg_render(&WG[i]); }   /* the handles need room */
	ed_draw(); restack(); lock_apply(); schedule_frame();
}
static void edit_end(bool save) {
	if (!L.edit) return;
	L.edit = false; E.pop = POP_NONE; E.drag = ED_NONE; E.sel = -1; E.press = -1;
	if (save) wg_save();
	else { wg_clear(); memcpy(WG, E.saved, sizeof WG); nwg = E.nsaved; wg_mode = E.saved_mode; for (int i = 0; i < nwg; i++) WG[i].sb = NULL; }
	if (L.edsb) { wlr_scene_node_destroy(&L.edsb->node); L.edsb = NULL; }
	draw_bg(); draw_info(); wg_render_all(); live_start(); restack(); lock_apply(); schedule_frame();
}
static void ed_pick(int i) {   /* a row of the list */
	int pop = E.pop; E.pop = POP_NONE;
	if (pop == POP_ADD && nwg < MAXWG) {
		WG[nwg] = (struct wg){ .type = i, .x = 0.5, .y = 0.42, .s = 1, .behind = i != WG_NOTIF, .id = wg_new_id(), .orient = 1 };
		wg_render(&WG[nwg]); E.sel = nwg++; restack();
	} else if (pop == POP_EFFECT) {
		cfg_set("lock_effect", EF_KEYS[i]); cfg_save(); L.effect = i;
		draw_info(); restack();
	} else if (pop == POP_WALL) {
		if (i == 0) { cfg_set("lock_live", ""); cfg_save(); }
		else if (i <= nlive_map) { cfg_set("lock_live", LIVE_PATHS[live_map[i - 1]]); cfg_save(); }
		else { edit_end(true); snprintf(launch_after, sizeof launch_after, "!goya-settings lockscreen"); unlock_go(); return; }
		draw_bg(); live_start(); restack();
	}
	ed_draw(); lock_apply();
}
static bool in_box(struct wlr_box b, double x, double y) { return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height; }
static void ed_down(double x, double y) {
	double s = S(); E.drag = ED_NONE; E.press = -1;
	if (E.pop) {
		for (int i = 0; i < E.nrow; i++) if (in_box(E.row[i], x, y)) { sound_play("touch"); ed_pick(i); return; }
		E.pop = POP_NONE; ed_draw(); return;   /* outside the list: close it */
	}
	for (int i = 0; i < 6; i++) if (in_box(E.btn[i], x, y)) { E.press = i; E.drag = ED_BAR; ed_draw(); return; }
	if (E.sel >= 0) {
		struct wg *w = &WG[E.sel]; double q[4][2]; wg_corners(w, q, 10 * s);
		double r = HR() + 10 * s, cx = w->x * G.W, cy = w->y * G.H;
		if (hypot(x - q[0][0], y - q[0][1]) < r) {   /* remove */
			sound_play("touch");
			if (w->sb) wlr_scene_node_destroy(&w->sb->node);
			memmove(&WG[E.sel], &WG[E.sel + 1], (nwg - E.sel - 1) * sizeof *WG); nwg--; E.sel = -1; ed_draw(); return;
		}
		if (hypot(x - q[1][0], y - q[1][1]) < r) { E.drag = ED_TURN; E.a0 = w->a; E.ang0 = atan2(y - cy, x - cx); return; }
		if (hypot(x - q[2][0], y - q[2][1]) < r) {   /* size from the opposite corner, as Android resizes widgets */
			double c0[4][2]; wg_corners(w, c0, 0); E.ax = c0[0][0]; E.ay = c0[0][1];
			E.drag = ED_SIZE; E.s0 = w->s; E.d0 = fmax(10, hypot(x - E.ax, y - E.ay)); return; }
		for (int c = 0; c < E.nchip; c++) if (in_box(E.chip[c], x, y)) {
			sound_play("touch");
			if (E.chip_kind[c] == 0) { w->behind = !w->behind; restack(); }
			else if (E.chip_kind[c] == 1) { if (w->virt) { w->virt = false; w->orient = 0; } else w->orient = (w->orient + 1) % 3; }
			else if (E.chip_kind[c] == 3) { w->corner = (w->corner + 1) % 3; wg_render(w); }
			else { w->style = (w->style + 1) % 3; wg_render(w); }
			ed_draw(); return;
		}
	}
	for (int i = nwg - 1; i >= 0; i--) if (wg_hit(&WG[i], x, y, 10 * s)) {
		E.sel = i; E.drag = ED_MOVE; E.gx = x - WG[i].x * G.W; E.gy = y - WG[i].y * G.H; ed_draw(); return;
	}
	if (E.sel >= 0) { E.sel = -1; ed_draw(); }
}
static void ed_motion(double x, double y) {
	if (E.sel < 0 || E.drag == ED_NONE || E.drag == ED_BAR) return;
	struct wg *w = &WG[E.sel]; double cx = w->x * G.W, cy = w->y * G.H;
	if (w->virt) { w->virt = false; w->orient = 0; }   /* placed by hand here: its own place in this orientation */
	if (E.drag == ED_MOVE) {
		w->x = (x - E.gx) / G.W; w->y = (y - E.gy) / G.H; wg_clamp(w);
		if (w->sb) { int bw = w->sb->buffer ? w->sb->buffer->width : 0, bh = w->sb->buffer ? w->sb->buffer->height : 0;
			wlr_scene_node_set_position(&w->sb->node, (int)lround(w->x * G.W - bw / 2.0), (int)lround(w->y * G.H - bh / 2.0)); }
	} else if (E.drag == ED_SIZE) {
		double ns = fmax(0.35, fmin(3.2, E.s0 * hypot(x - E.ax, y - E.ay) / E.d0)), a = w->a * M_PI / 180;
		w->s = ns; wg_render(w);   /* new size; the first corner stays where it was */
		double hx = w->ow / 2, hy = w->oh / 2;
		w->x = (E.ax + hx * cos(a) - hy * sin(a)) / G.W; w->y = (E.ay + hx * sin(a) + hy * cos(a)) / G.H;
		if (wg_fits(w)) wg_render(w); else { w->s = E.s0 > ns ? ns : w->s; wg_clamp(w); wg_render(w); }
	} else if (E.drag == ED_TURN) {
		double a = E.a0 + (atan2(y - cy, x - cx) - E.ang0) * 180 / M_PI;
		while (a > 180) a -= 360;
		while (a < -180) a += 360;
		for (int k = -2; k <= 2; k++) if (fabs(a - k * 90) < 5) a = k * 90;   /* it stops at straight */
		w->a = a; wg_render(w); if (!wg_fits(w)) { wg_clamp(w); wg_render(w); }
	}
	ed_draw();
}
static void ed_up(double x, double y) {
	if (E.drag == ED_BAR) {
		int b = E.press; E.press = -1;
		if (b >= 0 && in_box(E.btn[b], x, y)) {
			sound_play("touch");
			if (b == 0) E.pop = POP_ADD; else if (b == 1) E.pop = POP_EFFECT; else if (b == 2) E.pop = POP_WALL;
			else if (b == 3) { edit_end(true); snprintf(launch_after, sizeof launch_after, "!goya-lockstyle"); unlock_go(); return; }
			else if (b == 4) { edit_end(true); return; }
			else { edit_end(false); return; }   /* Cancel */
		}
		ed_draw();
	}
	if (E.drag == ED_SIZE || E.drag == ED_TURN) { if (E.sel >= 0) wg_render(&WG[E.sel]); restack(); }
	E.drag = ED_NONE;
}

/* ------------------------------------------------------------------ the animation clock (bubbles, shine): 16 ms, only when needed */
static bool anim_wanted(void) {
	if (!L.on || G.blanked) return bubbles_any();
	return bubbles_any() || (L.touching && L.effect == EF_BUBBLES) || (SL.built && L.effect == EF_SLIDE && !L.page && !L.edit)
		|| (RG.built && L.effect == EF_RING && !L.page && !L.edit);
}
static int anim_tick(void *d) {
	double t = now_ms(), dt = fmin(0.05, (t - L.anim_t) / 1000.0); L.anim_t = t;
	bubbles_step(dt);
	slide_shine_step();
	bubbles_apply(); ring_apply();
	schedule_frame();
	if (anim_wanted()) wl_event_source_timer_update(L.anim, 16);
	return 0;
}
static void anim_need(void) {
	if (!L.anim) L.anim = wl_event_loop_add_timer(G.loop, anim_tick, NULL);
	if (!anim_wanted()) return;
	L.anim_t = now_ms(); wl_event_source_timer_update(L.anim, 16);
}

static void draw_lbar(void);
static void draw_info(void) {
	int w = G.W, h = G.H;
	double s = S();
	bool land = landscape();
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	cairo_t *cr = cairo_create(cs);
	char nb[64] = ""; if (n_notifs) snprintf(nb, sizeof nb, "%d new notification%s", n_notifs, n_notifs > 1 ? "s" : "");
	FILE *f = fopen("/sys/class/power_supply/battery/capacity", "r"); int cap = -1;
	if (f) { if (fscanf(f, "%d", &cap) != 1) cap = -1; fclose(f); }
	char st[32] = ""; f = fopen("/sys/class/power_supply/battery/status", "r");
	if (f) { if (fgets(st, sizeof st, f)) st[strcspn(st, "\n")] = 0; fclose(f); }
	char chg[64] = "";
	if (cap >= 0 && (!strcmp(st, "Charging") || !strcmp(st, "Full"))) snprintf(chg, sizeof chg, !strcmp(st, "Full") ? "Charged" : "Charging, %d%%", cap);
	const char *owner = cfg_get("lock_owner", "");
	/* landscape, measured from the user's photo of the 4.0.4 lock screen (1024 x 600): clock 75 px digits at
	 * (59, 48), "Mon, 30 Nov", the charging icon + "Charging, 54%"; "Swipe screen to unlock" centred at y 320 and
	 * the four shortcuts (64 px, 120 px apart) centred at y 395 */
	double base = land ? h - BAR_H : h;
	if (land) { snprintf(g_msg1, sizeof g_msg1, "%s", chg[0] ? chg : owner); snprintf(g_msg2, sizeof g_msg2, "%s", chg[0] ? (owner[0] ? owner : nb) : nb); g_chg_icon = chg[0] != 0; }
	else { snprintf(g_msg1, sizeof g_msg1, "%s", owner); snprintf(g_msg2, sizeof g_msg2, "%s", nb); g_chg_icon = false; }
	cairo_surface_t *dcs = depth() && !wg_mode && cfg_get("lock_widgets_depth", "1")[0] == '1' ? dclk_begin() : NULL;
	if (!dcs && L.dclk) { wlr_scene_node_destroy(&L.dclk->node); L.dclk = NULL; }
	if (!wg_mode) status_block_d(cr, land ? 59 * s : 40 * s, land ? 48 * s : 40 * s, 0, 75 * s, "%a, %e %b", 26 * s, g_msg1, g_msg2, g_chg_icon);
	if (dcs) dclk_end(dcs);
	char buf[400]; snprintf(buf, sizeof buf, "%s", G.greeter ? "" : cfg_get("lock_shortcuts", "goya-calendar|orage;org.goya.browser;goya-video|mpv;goya-gallery|ristretto|org.xfce.ristretto"));
	L.nsc = 0; char *sv = NULL;
	for (char *t = strtok_r(buf, ";", &sv); t && L.nsc < 4; t = strtok_r(NULL, ";", &sv)) {
		char *s2 = NULL;
		for (char *alt = strtok_r(t, "|", &s2); alt; alt = strtok_r(NULL, "|", &s2)) {
			char rel[160]; snprintf(rel, sizeof rel, "app-icons/%s.png", alt);
			if (tw_path(rel)) { snprintf(L.sc_id[L.nsc++], sizeof L.sc_id[0], "%s", alt); break; }
		}
	}
	int isz; double pitch, x0, iy, hint_cy;
	if (land) { isz = (int)(64 * s); pitch = 120 * s; x0 = w / 2.0 - (L.nsc - 1) * pitch / 2 - isz / 2.0; iy = 395 * s - isz / 2.0; hint_cy = 320 * s; }
	else { isz = (int)(50 * s); pitch = 80 * s; x0 = 80 * s - isz / 2.0; iy = base - 133 * s - isz / 2.0; hint_cy = base - 65 * s; }
	double sc_right = L.nsc ? x0 + (L.nsc - 1) * pitch + isz : 0;
	if (!land && chg[0]) {   /* portrait photo: the charging text centred above "Swipe screen to unlock", clear of the shortcuts */
		/* alpha4: never squeezed between the shortcuts and the hint (it touched "Swipe screen to unlock" and the
		 * slide bar): centred at its photo place when that is clear of the shortcuts, otherwise just above them */
		double fs = 17 * s, tw = text_w(FONT, chg, fs), cy = base - 116 * s;
		if (tw > w - 24 * s) { fs *= (w - 24 * s) / tw; tw = w - 24 * s; }
		bool hits = L.nsc && w / 2.0 - tw / 2 < sc_right + 6 * s && w / 2.0 + tw / 2 > x0 - 6 * s && cy + fs * 0.6 > iy - 4 * s && cy - fs * 0.7 < iy + isz + 4 * s;
		if (hits) cy = iy - 10 * s - fs * 0.6;
		txt(cr, FONT, chg, fs, w / 2.0, cy - fs * 0.65, 1, 0.95);
	}
	cairo_destroy(cr);
	L.info = put(L.info, cs);
	cairo_surface_destroy(cs);
	double hs = (land ? 20 : 19) * s;
	cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, (int)(hs * 2.5));
	cr = cairo_create(cs);
	txt(cr, FONT, "Swipe screen to unlock", hs, w / 2.0, hs * 0.6, 1, 0.95);
	cairo_destroy(cr);
	L.hint = put(L.hint, cs);
	wlr_scene_node_set_position(&L.hint->node, 0, (int)(hint_cy - hs * 1.25));
	cairo_surface_destroy(cs);
	cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, L.nsc ? (int)(sc_right - x0) : 1, isz);
	cr = cairo_create(cs);
	for (int i = 0; i < L.nsc; i++) {
		char rel[160]; snprintf(rel, sizeof rel, "app-icons/%s.png", L.sc_id[i]);
		cairo_surface_t *im = image_load(tw_path(rel), isz, isz, false);
		if (im) { cairo_set_source_surface(cr, im, i * pitch, 0); cairo_paint(cr); cairo_surface_destroy(im); }
		L.sc_box[i] = (struct wlr_box){ (int)(x0 + i * pitch), (int)iy, isz, isz };
	}
	cairo_destroy(cr);
	L.sc = put(L.sc, cs);
	wlr_scene_node_set_position(&L.sc->node, (int)x0, (int)iy);
	cairo_surface_destroy(cs);
	/* the slide bar sits in the middle of the screen (as on the tablet), not down at the hint */
	double slide_cy = h / 2.0;
	if (!SL.built || fabs(SL.cy - slide_cy) > 1 || L.effect != EF_SLIDE) slide_build(slide_cy);
	if (L.effect == EF_RING ? !RG.built || fabs(RG.cy - fmin(hint_cy + 10 * s, G.H - (bar_on() ? BAR_H : 0) - RG.R - 6 * s)) > 1 : RG.built) ring_build(hint_cy);
	/* (a drag left over from an edit that ended another way once kept the widgets from being drawn: they vanished) */
	if (nwg && (!L.edit || E.drag == ED_NONE)) wg_render_all();
	mc_draw();
	restack();
	draw_lbar();
}

/* ------------------------------------------------------------------ screen lock security
 * ~/.config/goya/lock.conf (mode 600): "type=pin|password|pattern" and "secret=<crypt(3) SHA-512 hash>".
 * A pattern is stored as its dot numbers, e.g. "14753". Written by Settings > Lock screen > Screen lock type. */

/* ================================================================== greeter (goya-desktop --greeter, run by greetd)
 * The login screen is the lock screen: swipe, then the password page with the users above the field and the
 * desktop session under it. The password goes to greetd (its JSON IPC on $GREETD_SOCK, in a thread); when the
 * session is accepted the greeter exits and greetd starts the session. */
#include <pthread.h>
#include <pwd.h>
#include <dirent.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#define GR_STATE "/var/lib/tabwiz-greeter"
static struct { char name[64], shown[96]; } GU[16]; static int ngu, cur_u;
static struct { char name[96], exec[400], file[160]; bool x11; } GS[24]; static int ngs, cur_s;
static bool gr_busy, gr_sess_open; static char gr_msg[200];
static int gr_pipe[2] = { -1, -1 };

static void gr_users(void) {
	ngu = 0; struct passwd *pw; setpwent();
	while ((pw = getpwent()) && ngu < 16) {
		if (pw->pw_uid < 1000 || pw->pw_uid >= 60000) continue;
		if (!pw->pw_shell || strstr(pw->pw_shell, "nologin") || strstr(pw->pw_shell, "false")) continue;
		snprintf(GU[ngu].name, sizeof GU[0].name, "%s", pw->pw_name);
		char g[96]; snprintf(g, sizeof g, "%s", pw->pw_gecos ? pw->pw_gecos : ""); g[strcspn(g, ",")] = 0;
		snprintf(GU[ngu].shown, sizeof GU[0].shown, "%s", g[0] ? g : pw->pw_name);
		ngu++;
	}
	endpwent();
}
static void gr_add_sessions(const char *dir, bool x11) {
	DIR *d = opendir(dir); if (!d) return; struct dirent *e;
	while ((e = readdir(d)) && ngs < 24) {
		size_t n = strlen(e->d_name);
		if (n < 9 || strcmp(e->d_name + n - 8, ".desktop")) continue;
		char p[600]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
		FILE *f = fopen(p, "r"); if (!f) continue;
		char l[600], name[96] = "", ex[400] = ""; bool hidden = false, entry = false;
		while (fgets(l, sizeof l, f)) {
			l[strcspn(l, "\r\n")] = 0;
			if (l[0] == '[') { entry = !strcmp(l, "[Desktop Entry]"); continue; }
			if (!entry) continue;
			if (!strncmp(l, "Name=", 5) && !name[0]) snprintf(name, sizeof name, "%s", l + 5);
			else if (!strncmp(l, "Exec=", 5)) snprintf(ex, sizeof ex, "%s", l + 5);
			else if ((!strncmp(l, "Hidden=", 7) || !strncmp(l, "NoDisplay=", 10)) && strstr(l, "true")) hidden = true;
		}
		fclose(f);
		if (hidden || !name[0] || !ex[0]) continue;
		/* TabWizDE first */
		int at = ngs;
		if (strstr(e->d_name, "goya-desktop")) { memmove(&GS[1], &GS[0], sizeof GS[0] * ngs); at = 0; }
		snprintf(GS[at].name, sizeof GS[0].name, "%s", name); snprintf(GS[at].exec, sizeof GS[0].exec, "%s", ex);
		snprintf(GS[at].file, sizeof GS[0].file, "%s", e->d_name); GS[at].x11 = x11; ngs++;
	}
	closedir(d);
}
static void gr_load(void) {
	gr_users(); ngs = 0;
	gr_add_sessions("/usr/share/wayland-sessions", false);
	gr_add_sessions("/usr/share/xsessions", true);
	cur_u = 0; cur_s = 0;
	FILE *f = fopen(GR_STATE "/last", "r");   /* "user session-file" lines; the first line is the last user */
	if (f) {
		char l[300], u[64], sf[160]; bool first = true;
		while (fgets(l, sizeof l, f)) if (sscanf(l, "%63s %159s", u, sf) == 2) {
			for (int i = 0; i < ngu; i++) if (!strcmp(GU[i].name, u)) { if (first) cur_u = i; }
			if (cur_u < ngu && !strcmp(GU[cur_u].name, u)) for (int k = 0; k < ngs; k++) if (!strcmp(GS[k].file, sf)) cur_s = k;
			first = false;
		}
		fclose(f);
	}
}
static void gr_pick_user(int i) {   /* the session this user used last time */
	cur_u = i; cur_s = 0;
	FILE *f = fopen(GR_STATE "/last", "r"); if (!f) return;
	char l[300], u[64], sf[160];
	while (fgets(l, sizeof l, f)) if (sscanf(l, "%63s %159s", u, sf) == 2 && !strcmp(u, GU[i].name))
		for (int k = 0; k < ngs; k++) if (!strcmp(GS[k].file, sf)) { cur_s = k; break; }
	fclose(f);
}
static void gr_save(void) {
	char old[4096] = ""; FILE *f = fopen(GR_STATE "/last", "r");
	if (f) { size_t n = fread(old, 1, sizeof old - 1, f); old[n] = 0; fclose(f); }
	f = fopen(GR_STATE "/last.tmp", "w"); if (!f) return;
	fprintf(f, "%s %s\n", GU[cur_u].name, GS[cur_s].file);
	for (char *l = strtok(old, "\n"); l; l = strtok(NULL, "\n")) { char u[64]; if (sscanf(l, "%63s", u) == 1 && strcmp(u, GU[cur_u].name)) fprintf(f, "%s\n", l); }
	fclose(f); rename(GR_STATE "/last.tmp", GR_STATE "/last");
}

/* greetd IPC: 32-bit native length + JSON */
static void js_esc(char *o, size_t n, const char *s) {
	size_t k = 0;
	for (; *s && k + 7 < n; s++) {
		unsigned char c = *s;
		if (c == '"' || c == '\\') { o[k++] = '\\'; o[k++] = c; }
		else if (c < 0x20) k += snprintf(o + k, n - k, "\\u%04x", c);
		else o[k++] = c;
	}
	o[k] = 0;
}
static bool gd_send(int fd, const char *js) { uint32_t n = strlen(js); return write(fd, &n, 4) == 4 && write(fd, js, n) == (ssize_t)n; }
static bool gd_recv(int fd, char *out, size_t cap) {
	uint32_t n; if (read(fd, &n, 4) != 4 || n >= cap) return false;
	size_t got = 0; while (got < n) { ssize_t r = read(fd, out + got, n - got); if (r <= 0) return false; got += r; }
	out[n] = 0; return true;
}
static const char *js_str(const char *js, const char *key, char *out, size_t n) {   /* a string value (good enough for greetd's replies) */
	char k[64]; snprintf(k, sizeof k, "\"%s\"", key); const char *p = strstr(js, k); out[0] = 0;
	if (!p) return out;
	p = strchr(p + strlen(k), ':'); if (!p) return out; p++; while (*p == ' ') p++;
	if (*p != '"') return out;
	p++;
	size_t o = 0; while (*p && *p != '"' && o + 1 < n) { if (*p == '\\' && p[1]) p++; out[o++] = *p++; } out[o] = 0;
	return out;
}
struct gr_job { char user[64], pass[200], cmd[400], file[160]; bool x11; };
static void *gr_thread(void *arg) {
	struct gr_job *j = arg; char res[256] = "error Cannot reach greetd";
	const char *sp = getenv("GREETD_SOCK");
	int fd = sp ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (fd >= 0) { snprintf(a.sun_path, sizeof a.sun_path, "%s", sp); if (connect(fd, (void *)&a, sizeof a)) { close(fd); fd = -1; } }
	if (fd >= 0) {
		char m[1200], e1[200], e2[400], r[2048], t[64], d[200];
		js_esc(e1, sizeof e1, j->user); snprintf(m, sizeof m, "{\"type\":\"create_session\",\"username\":\"%s\"}", e1);
		bool ok = gd_send(fd, m);
		for (int step = 0; ok && step < 8; step++) {
			if (!gd_recv(fd, r, sizeof r)) { ok = false; break; }
			js_str(r, "type", t, sizeof t);
			if (!strcmp(t, "auth_message")) {
				char mt[32]; js_str(r, "auth_message_type", mt, sizeof mt);
				if (!strcmp(mt, "secret") || !strcmp(mt, "visible")) { js_esc(e2, sizeof e2, j->pass); snprintf(m, sizeof m, "{\"type\":\"post_auth_message_response\",\"response\":\"%s\"}", e2); }
				else snprintf(m, sizeof m, "{\"type\":\"post_auth_message_response\"}");
				ok = gd_send(fd, m); continue;
			}
			if (!strcmp(t, "success")) {
				/* the session: tabwiz-session sets the desktop's environment (x11: through startx) */
				char ec[700]; js_esc(ec, sizeof ec, j->cmd);
				snprintf(m, sizeof m, "{\"type\":\"start_session\",\"cmd\":[\"/usr/local/bin/tabwiz-session\",\"%s\",\"%s\"],\"env\":[]}", j->x11 ? "x11" : "wayland", ec);
				ok = gd_send(fd, m) && gd_recv(fd, r, sizeof r);
				js_str(r, "type", t, sizeof t);
				if (ok && !strcmp(t, "success")) snprintf(res, sizeof res, "ok");
				else snprintf(res, sizeof res, "error %s", js_str(r, "description", d, sizeof d)[0] ? d : "The session did not start");
				break;
			}
			if (!strcmp(t, "error")) {
				char et[32]; js_str(r, "error_type", et, sizeof et);
				if (!strcmp(et, "auth_error")) snprintf(res, sizeof res, "auth");
				else snprintf(res, sizeof res, "error %s", js_str(r, "description", d, sizeof d));
				gd_send(fd, "{\"type\":\"cancel_session\"}"); gd_recv(fd, r, sizeof r);
				break;
			}
		}
		close(fd);
	}
	memset(j->pass, 0, sizeof j->pass);
	if (write(gr_pipe[1], res, strlen(res) + 1) < 0) {}
	free(j);
	return NULL;
}
static void sec_draw(void);
static int sec_tick(void *d);
static int gr_result(int fd, uint32_t mask, void *d) {
	char r[256] = ""; ssize_t n = read(fd, r, sizeof r - 1); if (n <= 0) return 0; r[n] = 0;
	gr_busy = false;
	if (!strcmp(r, "ok")) { gr_save(); wlr_log(WLR_INFO, "greeter: %s logged in, session %s", GU[cur_u].name, GS[cur_s].name); wl_display_terminate(G.display); return 0; }
	L.fails++; L.wrong_flash = true; L.entry[0] = 0;
	snprintf(gr_msg, sizeof gr_msg, "%s", !strcmp(r, "auth") ? "Sorry, try again" : r + 6);
	if (!L.sec_timer) L.sec_timer = wl_event_loop_add_timer(G.loop, sec_tick, NULL);
	wl_event_source_timer_update(L.sec_timer, 2500);
	sec_draw(); schedule_frame();
	return 0;
}
static void gr_submit(const char *pass) {
	if (gr_busy || !ngu || !ngs) return;
	if (gr_pipe[0] < 0) {
		if (pipe2(gr_pipe, O_CLOEXEC)) return;
		wl_event_loop_add_fd(G.loop, gr_pipe[0], WL_EVENT_READABLE, gr_result, NULL);
	}
	struct gr_job *j = calloc(1, sizeof *j);
	snprintf(j->user, sizeof j->user, "%s", GU[cur_u].name); snprintf(j->pass, sizeof j->pass, "%s", pass);
	snprintf(j->cmd, sizeof j->cmd, "%s", GS[cur_s].exec); j->x11 = GS[cur_s].x11;
	gr_busy = true; gr_msg[0] = 0; L.wrong_flash = false;
	pthread_t th; if (pthread_create(&th, NULL, gr_thread, j)) { free(j); gr_busy = false; return; }
	pthread_detach(th);
	L.entry[0] = 0; sec_draw(); schedule_frame();
}

static void sec_load(void) {
	L.sec = 0; L.secret[0] = 0;
	if (G.greeter) { L.sec = 2; return; }
	char p[400]; snprintf(p, sizeof p, "%s/.config/goya/lock.conf", getenv("HOME") ? getenv("HOME") : "/tmp");
	FILE *f = fopen(p, "r"); if (!f) return;
	char line[300], type[32] = "";
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		if (!strncmp(line, "type=", 5)) snprintf(type, sizeof type, "%s", line + 5);
		else if (!strncmp(line, "secret=", 7)) snprintf(L.secret, sizeof L.secret, "%s", line + 7);
	}
	fclose(f);
	if (!L.secret[0]) return;
	L.sec = !strcmp(type, "pin") ? 1 : !strcmp(type, "password") ? 2 : !strcmp(type, "pattern") ? 3 : 0;
}
static bool sec_check(const char *s) {
	if (!L.secret[0]) return true;
	struct crypt_data cd; memset(&cd, 0, sizeof cd);
	const char *h = crypt_r(s, L.secret, &cd);
	return h && !strcmp(h, L.secret);
}
static struct { double x, y, w, h; int code; } keys[80]; static int nkeys;
static struct kb LK = { .down = -1 };     /* the password keyboard */
/* codes: a character, or 1 shift, 2 sym, 3 delete, 4 OK / Done, 5 keyboard settings, 6 clipboard, 7 the password field,
 * 8 the keyboard-hide arrow in the system bar */
/* the pattern grid / PIN pad sit on the right in landscape (the pad is 340 x 386 at 1024 x 600, 64 px from the
 * edge, centred in the height above the bar) and in the lower middle in portrait */
static double pat_size(void) { double s = S(); return landscape() ? 340 * s : fmin(G.W - 120 * s, 440 * s); }
static void pat_origin(double *ox, double *oy) {
	double s = S(), gs = pat_size();
	if (landscape()) { *ox = G.W - 64 * s - gs; *oy = (AH() - gs) / 2; }
	else { *ox = (G.W - gs) / 2; *oy = (AH() - gs) / 2 + 110 * s; }
}
static void dot_pos(int i, double *x, double *y) {
	double ox, oy, st = pat_size() / 3; pat_origin(&ox, &oy);
	*x = ox + st * (i % 3) + st / 2; *y = oy + st * (i / 3) + st / 2;
}
static double now_s(void) { return now_ms() / 1000.0; }
static void key_bg(cairo_t *cr, double x, double y, double w, double h, bool pr, int kind) {
	/* kind 0: the translucent PIN key (framework fulltrans); 1: Samsung keyboard letter key; 2: Samsung function key */
	if (kind == 0) {
		if (tw_9(cr, pr ? "ics-framework/btn_keyboard_key_fulltrans_pressed" : "ics-framework/btn_keyboard_key_fulltrans_normal", x, y, w, h)) return;
		cairo_rectangle(cr, x, y, w, h); cairo_set_source_rgba(cr, pr ? 0.47 : 0.29, pr ? 0.47 : 0.29, pr ? 0.47 : 0.29, pr ? 0.63 : 0.46); cairo_fill(cr); return;
	}
	/* the P3110 Samsung keyboard: letter keys, function keys, the number row */
	if (tw_9(cr, pr ? "ics-samsungime/sip_key_bg_pressed" : kind == 3 ? "ics-samsungime/sip_key_bg_number" : kind == 2 ? "ics-samsungime/sip_key_bg_option" : "ics-samsungime/sip_key_bg_normal", x, y, w, h)) return;
	rrect_l(cr, x, y, w, h, 4); cairo_set_source_rgba(cr, pr ? 0.0 : kind == 2 ? 0.72 : 0.95, pr ? 0.6 : kind == 2 ? 0.73 : 0.95, pr ? 0.92 : kind == 2 ? 0.75 : 0.95, 1); cairo_fill(cr);
}
static void ktxt(cairo_t *cr, const char *s, double size, double cx, double cy, double r, double g, double b) {
	PangoLayout *ly = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", FONT, size);
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, tw_tr(s), -1); int tw, th; pango_layout_get_pixel_size(ly, &tw, &th);
	cairo_set_source_rgb(cr, r, g, b); cairo_move_to(cr, cx - tw / 2.0, cy - th / 2.0); pango_cairo_show_layout(cr, ly); g_object_unref(ly);
}
/* a white firmware icon drawn in a colour (the photos show dark icons on the light keys) */
static __attribute__((unused)) bool icon_col(cairo_t *cr, const char *name, double cx, double cy, double sz, double r, double g, double b) {
	cairo_surface_t *im = tw_img(name); if (!im) return false;
	double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), k = sz / fmax(iw, ih);
	cairo_save(cr); cairo_translate(cr, cx - iw * k / 2, cy - ih * k / 2); cairo_scale(cr, k, k);
	cairo_set_source_rgb(cr, r, g, b); cairo_mask_surface(cr, im, 0, 0); cairo_restore(cr);
	return true;
}
static void icon_put(cairo_t *cr, const char *name, double cx, double cy, double k) {
	cairo_surface_t *im = tw_img(name); if (!im) return;
	double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im);
	cairo_save(cr); cairo_translate(cr, cx - iw * k / 2, cy - ih * k / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, im, 0, 0); cairo_paint(cr); cairo_restore(cr);
}
/* the typed text: dots, the last character shown for a moment like Android */
static void entry_text(char *out, size_t n) {
	size_t len = strlen(L.entry), o = 0; out[0] = 0;
	size_t last = len; while (last && ((unsigned char)L.entry[last - 1] & 0xc0) == 0x80) last--; if (last) last--;
	for (size_t i = 0; i < len && o + 8 < n; i++) {
		if (((unsigned char)L.entry[i] & 0xc0) == 0x80) continue;
		if (i == last && now_s() < L.reveal_until) { size_t cl = len - i; memcpy(out + o, L.entry + i, cl); o += cl; out[o] = 0; break; }
		else { memcpy(out + o, "\xe2\x80\xa2", 3); o += 3; out[o] = 0; }
	}
}
static void field(cairo_t *cr, double x, double y, double w, double h, double tx_w) {
	cairo_rectangle(cr, x, y, w, h); cairo_set_source_rgba(cr, 0.12, 0.12, 0.12, 0.32); cairo_fill(cr);
	cairo_rectangle(cr, x + 0.5, y + 0.5, w - 1, h - 1); cairo_set_source_rgba(cr, 1, 1, 1, 0.35); cairo_set_line_width(cr, 1); cairo_stroke(cr);
	char tb[300]; entry_text(tb, sizeof tb);
	double fs = h * 0.5, cx = x + tx_w / 2, tw = tb[0] ? text_w(FONT, tb, fs) : 0;
	if (tb[0]) ktxt(cr, tb, fs, cx, y + h / 2, 1, 1, 1);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_rectangle(cr, cx + tw / 2 + 2, y + h * 0.25, 1.5, h * 0.5); cairo_fill(cr);
}
static double kb_top(void);

/* the greeter's parts of the password page: users above the field, the session under it, restart / power off */
static void gr_draw(cairo_t *cr, double fx, double fy, double fw, double fh, double ktop) {
	double s = S();
	/* users */
	double cw = 132 * s, ch = 92 * s, gap = 10 * s, tw_ = ngu * cw + (ngu - 1) * gap;
	double ux = fx + (fw - tw_) / 2, uy = fy - ch - 14 * s;
	for (int i = 0; i < ngu && nkeys < 76; i++) {
		double x = ux + i * (cw + gap);
		bool sel = i == cur_u;
		if (sel && ngu > 1) { cairo_rectangle(cr, x, uy + ch - 4 * s, cw, 4 * s); cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 1); cairo_fill(cr); }
		if (L.key_down >= 0 && L.key_down < nkeys && keys[L.key_down].code == 200 + i) { cairo_rectangle(cr, x, uy, cw, ch); cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.35); cairo_fill(cr); }
		double av = 50 * s;
		if (!tw_fit(cr, "ics-framework/ic_contact_picture", x + cw / 2 - av / 2, uy + 4 * s, av, av)) {
			cairo_arc(cr, x + cw / 2, uy + 4 * s + av / 2, av / 2, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.25); cairo_fill(cr);
		}
		double a = sel || ngu == 1 ? 1 : 0.6;
		txt(cr, FONT, GU[i].shown, 15 * s, x + cw / 2, uy + 4 * s + av + 6 * s, 1, a);
		keys[nkeys++] = (typeof(keys[0])){ x, uy, cw, ch, 200 + i };
	}
	/* session button */
	if (ngs) {
		double by = fy + fh + 10 * s, bh = 40 * s;
		cairo_rectangle(cr, fx, by, fw, bh); cairo_set_source_rgba(cr, 0.12, 0.12, 0.12, L.key_down >= 0 && L.key_down < nkeys + 1 && gr_sess_open ? 0.5 : 0.32); cairo_fill(cr);
		char t[160]; snprintf(t, sizeof t, "%s  \xe2\x96\xbe", GS[cur_s].name);
		txt(cr, FONT, t, 16 * s, fx + fw / 2, by + bh / 2 - 10 * s, 1, 1);
		keys[nkeys++] = (typeof(keys[0])){ fx, by, fw, bh, 9 };
		if (gr_sess_open) {
			double rh = 44 * s, lh = ngs * rh, ly = by + bh;
			if (ly + lh > ktop) ly = fmax(0, by - lh);
			cairo_rectangle(cr, fx, ly, fw, lh); cairo_set_source_rgba(cr, 0.08, 0.08, 0.08, 0.92); cairo_fill(cr);
			for (int i = 0; i < ngs && nkeys < 78; i++) {
				double y = ly + i * rh;
				if (i == cur_s) { cairo_rectangle(cr, fx, y, 4 * s, rh); cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 1); cairo_fill(cr); }
				char n[140]; snprintf(n, sizeof n, "%s%s", GS[i].name, GS[i].x11 ? "  (X11)" : "");
				txt(cr, FONT, n, 16 * s, fx + 16 * s, y + rh / 2 - 10 * s, 0, 1);
				cairo_rectangle(cr, fx, y + rh - 1, fw, 1); cairo_set_source_rgba(cr, 1, 1, 1, 0.12); cairo_fill(cr);
				keys[nkeys++] = (typeof(keys[0])){ fx, y, fw, rh, 300 + i };
			}
		}
	}
	/* restart / power off, top right: tap twice */
	double ic = 44 * s, ix = 16 * s, iy = 12 * s;
	tw_fit(cr, "ics-framework/tw_ic_lock_restart", ix, iy, ic, ic);
	tw_fit(cr, "ics-framework/ic_lock_power_off", ix + ic + 12 * s, iy, ic, ic);
	if (nkeys < 79) keys[nkeys++] = (typeof(keys[0])){ ix, iy, ic, ic, 10 };
	if (nkeys < 80) keys[nkeys++] = (typeof(keys[0])){ ix + ic + 12 * s, iy, ic, ic, 11 };
}
static void sec_draw(void) {
	int w = G.W, h = G.H;
	double s = S(), ah = AH();
	bool land = landscape();
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	cairo_t *cr = cairo_create(cs);
	bool waiting = now_s() < L.wait_until;
	char wb[120] = "";
	if (G.greeter && gr_busy) snprintf(wb, sizeof wb, "Signing in\xe2\x80\xa6");
	else if (G.greeter && gr_msg[0]) snprintf(wb, sizeof wb, "%s", gr_msg);
	else if (waiting) snprintf(wb, sizeof wb, "Try again in %d seconds", (int)(L.wait_until - now_s() + 0.99));
	else if (L.wrong_flash) snprintf(wb, sizeof wb, "Sorry, try again");
	else if (L.sec == 3) snprintf(wb, sizeof wb, "Draw pattern to unlock");
	bool kb = L.sec == 2 && !L.kb_hidden;
	double ktop = kb ? kb_top() : ah;
	/* clock block: right-aligned at 44 % of the width in landscape, centred at the top in portrait */
	double top = land ? fmin(ah / 2 - 70 * s, ktop - 190 * s) : 80 * s;
	double mbot = status_block(cr, land ? w * 0.44 : w / 2.0, top, land ? 2 : 1, wb, NULL);
	nkeys = 0;
	if (L.sec == 3) {
		for (int i = 0; i < 9; i++) {
			double x, y; dot_pos(i, &x, &y);
			bool on = false; for (int k = 0; k < L.npat; k++) if (L.pat[k] == i) on = true;
			const char *nm = on ? (L.wrong_flash ? "ics-framework/indicator_code_lock_point_area_red_holo" : "ics-framework/indicator_code_lock_point_area_green_holo")
				: "ics-framework/indicator_code_lock_point_area_default_holo";
			cairo_surface_t *im = tw_img(nm);
			if (im) { int iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im); cairo_set_source_surface(cr, im, x - iw / 2.0, y - ih / 2.0); cairo_paint(cr); }
			else { cairo_arc(cr, x, y, on ? 14 : 6, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_fill(cr); }
		}
		if (L.npat) {
			if (L.wrong_flash) cairo_set_source_rgba(cr, 0.9, 0.2, 0.15, 0.7); else cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.7);
			cairo_set_line_width(cr, 10 * s); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
			for (int k = 0; k < L.npat; k++) { double x, y; dot_pos(L.pat[k], &x, &y); if (k) cairo_line_to(cr, x, y); else cairo_move_to(cr, x, y); }
			if (L.drawing) cairo_line_to(cr, L.px, L.py);
			cairo_stroke(cr);
		}
	} else if (L.sec == 1) {
		/* PIN pad: field + 3 x 4 translucent keys, "0" over two columns, OK bottom right */
		double pw = land ? 340 * s : fmin(w - 100 * s, 420 * s), fh = (land ? 52 : 58) * s, kh = (land ? 77 : 84) * s, gp = 4 * s, fg = 10 * s;
		double total = fh + fg + 4 * kh + 3 * gp;
		double px = land ? w - 64 * s - pw : (w - pw) / 2, fy = land ? (ah - total) / 2 : fmax(mbot + 40 * s, (ah - total) / 2 + 80 * s);
		double kw = (pw - 2 * gp) / 3, dw = 64 * s;
		field(cr, px, fy, pw, fh, pw - dw);
		keys[nkeys] = (typeof(keys[0])){ px + pw - dw, fy, dw, fh, 3 };
		if (L.key_down == nkeys) { cairo_rectangle(cr, px + pw - dw, fy, dw, fh); cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.45); cairo_fill(cr); }
		if (!tw_fit(cr, "ics-framework/ic_input_delete", px + pw - dw / 2 - 16 * s, fy + fh / 2 - 16 * s, 32 * s, 32 * s)) ktxt(cr, "\xe2\x8c\xab", fh * 0.4, px + pw - dw / 2, fy + fh / 2, 1, 1, 1);
		nkeys++;
		static const char dig[] = "1234567890\x04";
		double ky = fy + fh + fg;
		for (int i = 0; i < 11; i++) {
			int c = (unsigned char)dig[i], col = i < 9 ? i % 3 : i == 9 ? 0 : 2, row = i < 9 ? i / 3 : 3;
			double x = px + col * (kw + gp), y = ky + row * (kh + gp), ww = i == 9 ? 2 * kw + gp : kw;
			keys[nkeys] = (typeof(keys[0])){ x, y, ww, kh, c };
			bool pr = L.key_down == nkeys; nkeys++;
			key_bg(cr, x, y, ww, kh, pr, 0);
			char nm[96];
			if (c == 4) snprintf(nm, sizeof nm, "ics-framework/sym_keyboard_ok");
			else if (c == '0') snprintf(nm, sizeof nm, "ics-framework/sym_keyboard_num0_no_plus");
			else snprintf(nm, sizeof nm, "ics-framework/sym_keyboard_num%c", c);
			cairo_surface_t *im = tw_img(nm);
			if (im) icon_put(cr, nm, x + ww / 2, y + kh / 2, s * (land ? 1 : 1.15));
			else ktxt(cr, c == 4 ? "OK" : (char[2]){ (char)c, 0 }, kh * 0.36, x + ww / 2, y + kh / 2, 1, 1, 1);
		}
	} else {
		/* password: the field (right of the clock in landscape) and the Samsung keyboard over the whole width */
		double fw = land ? w * 0.307 : w - 120 * s, fh = (land ? 40 : 46) * s;
		double fx = land ? w * 0.6016 : (w - fw) / 2;
		double fy = land ? top + 72 * s - fh / 2 : (kb ? (mbot + ktop) / 2 - fh / 2 : mbot + 60 * s);
		if (G.greeter && !land) fy = fmax(fy, mbot + 125 * s);   /* room for the users above the field */
		field(cr, fx, fy, fw, fh, fw);
		keys[nkeys++] = (typeof(keys[0])){ fx, fy, fw, fh, 7 };
		if (G.greeter) gr_draw(cr, fx, fy, fw, fh, ktop);
		if (kb) keys[nkeys++] = (typeof(keys[0])){ 0, h - BAR_H, 80, BAR_H, 8 };
		if (kb) {             /* the Samsung keyboard (kbd.c), shared with the on-screen keyboard for apps */
			int kb0 = nkeys;
			LK.down = L.key_down >= kb0 ? L.key_down - kb0 : -1; LK.mode = 0; LK.enter = 0;
			kb_draw(cr, &LK, ktop, w);
			for (int i = 0; i < LK.n && nkeys < 80; i++)
				keys[nkeys++] = (typeof(keys[0])){ LK.k[i].x, LK.k[i].y, LK.k[i].w, LK.k[i].h, 100 + i };   /* kb_draw keeps absolute positions */
		}
	}
	cairo_destroy(cr);
	L.secbuf = put(L.secbuf, cs);
	cairo_surface_destroy(cs);
	draw_lbar();
}
/* top of the password keyboard */
static double kb_top(void) { return AH() - kb_height(); }
static void draw_lbar(void) {
	bool ime = L.page && L.sec == 2 && !L.kb_hidden;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, BAR_H);
	cairo_t *cr = cairo_create(cs);
	ui_lock_bar(cr, G.W, ime);
	cairo_destroy(cr);
	L.lbar = put(L.lbar, cs);
	cairo_surface_destroy(cs);
	wlr_scene_node_set_position(&L.lbar->node, 0, G.H - BAR_H);
}
void lock_bar_update(void) { if (L.on && L.lbar) { draw_lbar(); schedule_frame(); } }
static void unlock_go(void);
static int sec_tick(void *d) {
	L.wrong_flash = false; gr_msg[0] = 0; if (L.sec == 3) L.npat = 0;
	if (L.page) { sec_draw(); schedule_frame(); if (now_s() < L.wait_until) wl_event_source_timer_update(L.sec_timer, 1000); }
	return 0;
}
static void sec_submit(const char *s) {
	if (G.greeter) { gr_submit(s); return; }
	if (!s[0]) return;
	if (sec_check(s)) { L.fails = 0; L.entry[0] = 0; L.npat = 0; unlock_go(); return; }
	L.fails++; L.wrong_flash = true; L.entry[0] = 0;
	if (L.fails % 5 == 0) L.wait_until = now_s() + 30;
	sound_play("touch");
	if (!L.sec_timer) L.sec_timer = wl_event_loop_add_timer(G.loop, sec_tick, NULL);
	wl_event_source_timer_update(L.sec_timer, 1200);
	sec_draw(); schedule_frame();
}
static int key_at(double x, double y) {
	for (int i = nkeys - 1; i >= 0; i--) if (x >= keys[i].x && x < keys[i].x + keys[i].w && y >= keys[i].y && y < keys[i].y + keys[i].h) return i;   /* the last drawn (a list over the users) wins */
	return -1;
}
static int dot_at(double x, double y) {
	double r = pat_size() / 3 * 0.38;
	for (int i = 0; i < 9; i++) { double dx, dy; dot_pos(i, &dx, &dy); if (hypot(x - dx, y - dy) < r) return i; }
	return -1;
}
static void pat_add(int d) {
	for (int k = 0; k < L.npat; k++) if (L.pat[k] == d) return;
	if (L.npat > 0) {      /* passing over the dot in the middle of two dots takes it too, like Android */
		int p = L.pat[L.npat - 1], m = -1;
		if ((p % 3 + d % 3) % 2 == 0 && (p / 3 + d / 3) % 2 == 0) m = ((p / 3 + d / 3) / 2) * 3 + (p % 3 + d % 3) / 2;
		bool have = false; for (int k = 0; k < L.npat; k++) if (L.pat[k] == m) have = true;
		if (m >= 0 && m != d && !have && L.npat < 9) L.pat[L.npat++] = m;
	}
	if (L.npat < 9) { L.pat[L.npat++] = d; sound_play("touch"); }
}
static void sec_down(double x, double y) {
	if (now_s() < L.wait_until) return;
	if (L.wrong_flash) { L.wrong_flash = false; L.npat = 0; }
	if (L.sec == 3) { L.npat = 0; L.drawing = true; L.px = x; L.py = y; int d = dot_at(x, y); if (d >= 0) pat_add(d); }
	else L.key_down = key_at(x, y);
	sec_draw(); schedule_frame();
}
static void sec_motion(double x, double y) {
	if (L.sec == 3 && L.drawing) { L.px = x; L.py = y; int d = dot_at(x, y); if (d >= 0) pat_add(d); sec_draw(); schedule_frame(); }
	else if (L.sec != 3 && L.key_down >= 0 && key_at(x, y) != L.key_down) { L.key_down = -1; sec_draw(); schedule_frame(); }
}
static int rev_tick(void *d) { if (L.on && L.page) { sec_draw(); schedule_frame(); } return 0; }
static void sec_up(void) {
	if (L.sec == 3) {
		L.drawing = false;
		if (L.npat >= 4) { char b[12]; for (int k = 0; k < L.npat; k++) b[k] = '1' + L.pat[k]; b[L.npat] = 0; sec_submit(b); }
		else if (L.npat) { L.wrong_flash = true; if (!L.sec_timer) L.sec_timer = wl_event_loop_add_timer(G.loop, sec_tick, NULL); wl_event_source_timer_update(L.sec_timer, 900); }
		if (L.on) { sec_draw(); schedule_frame(); }
		return;
	}
	int i = L.key_down; L.key_down = -1;
	if (i >= 0) {
		int c = keys[i].code; size_t n = strlen(L.entry);
		sound_play("touch");
		if (c >= 100 && c < 200) {
			int k = c - 100; char b[16]; const char *t = kb_text(&LK, k, b, sizeof b);
			switch (LK.k[k].code) {
			case KB_SHIFT: LK.shift = !LK.shift; break;
			case KB_SYM: LK.sym = !LK.sym; LK.page = 0; break;
			case KB_PAGE: LK.page ^= 1; break;
			case KB_DEL: while (n && ((unsigned char)L.entry[n - 1] & 0xc0) == 0x80) L.entry[--n] = 0; if (n) L.entry[n - 1] = 0; L.reveal_until = 0; break;
			case KB_ENTER: sec_submit(L.entry); if (!L.on) return; break;
			case KB_SET: case KB_CLIP: break;
			default:
				if (t && n + strlen(t) < sizeof L.entry - 1) {
					strcat(L.entry, t); LK.shift = false;
					L.reveal_until = now_s() + 1.2;
					if (!L.rev_timer) L.rev_timer = wl_event_loop_add_timer(G.loop, rev_tick, NULL);
					wl_event_source_timer_update(L.rev_timer, 1250);
				}
			}
		}
		else if (c >= 200 && c < 216) { gr_pick_user(c - 200); gr_sess_open = false; L.entry[0] = 0; }
		else if (c >= 300 && c < 324) { cur_s = c - 300; gr_sess_open = false; }
		else if (c == 9) gr_sess_open = !gr_sess_open;
		else if (c == 10 || c == 11) {
			static int armed; static double armed_t;
			if (armed == c && now_s() - armed_t < 3) { spawn(c == 10 ? "exec systemctl reboot" : "exec systemctl poweroff"); snprintf(gr_msg, sizeof gr_msg, "%s", c == 10 ? "Restarting\xe2\x80\xa6" : "Powering off\xe2\x80\xa6"); }
			else { armed = c; armed_t = now_s(); snprintf(gr_msg, sizeof gr_msg, "%s", c == 10 ? "Tap again to restart" : "Tap again to power off");
				if (!L.sec_timer) L.sec_timer = wl_event_loop_add_timer(G.loop, sec_tick, NULL);
				wl_event_source_timer_update(L.sec_timer, 3000); }
		}
		else if (c == 3) { if (n) L.entry[n - 1] = 0; L.reveal_until = 0; }
		else if (c == 7) L.kb_hidden = false;
		else if (c == 8) L.kb_hidden = true;
		else if (c >= '0' && c <= '9' && n < sizeof L.entry - 1) { L.entry[n] = c; L.entry[n + 1] = 0; }
		else if (c == 4) { sec_submit(L.entry); if (!L.on) return; }
	}
	sec_draw(); schedule_frame();
}

static void load_fx(void) {
	for (int i = 0; i < FX_N; i++) {
		cairo_surface_t *s = NULL; bool mine = false;
		if (!strncmp(fx_name[i], "fx:", 3)) {
			char p[300]; snprintf(p, sizeof p, LOCKFX "/%s.png", fx_name[i] + 3);
			s = cairo_image_surface_create_from_png(p);
			if (cairo_surface_status(s)) { cairo_surface_destroy(s); s = NULL; } else mine = true;
		} else if (fx_name[i][0]) s = tw_img(fx_name[i]);
		if (!s && (i == FX_RING || i == FX_C1)) {   /* built-in ring */
			s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 200); mine = true;
			cairo_t *cr = cairo_create(s);
			cairo_arc(cr, 100, 100, 92, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.85); cairo_set_line_width(cr, 5); cairo_stroke(cr);
			cairo_destroy(cr);
		}
		if (!s) { if (L.fx[i]) wlr_scene_node_set_enabled(&L.fx[i]->node, false); L.fw[i] = 0; continue; }
		L.fx[i] = put(L.fx[i], s);
		L.fw[i] = cairo_image_surface_get_width(s); L.fh[i] = cairo_image_surface_get_height(s);
		if (mine) cairo_surface_destroy(s);
	}
}

static int tick(void *d) {
	if (L.on) { draw_info(); if (L.page) sec_draw(); lock_apply(); schedule_frame(); wl_event_source_timer_update(L.timer, 20000); }
	return 0;
}

void lock_init(void) {
	L.t = wlr_scene_tree_create(&G.scene->tree);
	wlr_scene_node_set_enabled(&L.t->node, false);
	L.timer = wl_event_loop_add_timer(G.loop, tick, NULL);
}
void lock_relayout(void) {
	if (!L.on) return;
	if (L.edit) edit_end(true);
	wg_parse(); draw_bg(); draw_info(); load_fx(); if (L.page) sec_draw();
	restack(); live_start();
	lock_apply();
}
void lock_show(void) {
	if ((cfg_get("lock_screen", "1")[0] == '0' && !G.greeter) || getenv("GOYA_SECOND") || getenv("GOYA_SETUP")) return;
	if (L.edit) edit_end(true);
	L.edit_after = false; SL.drag = false; SL.kx = 0; E.drag = ED_NONE;
	if (!L.on) sound_play("lock");
	{ const char *e = cfg_get("lock_effect", "circle");   /* the Tab 2 has the circle lock */
	  L.effect = !strcmp(e, "light") ? EF_LIGHT : !strcmp(e, "bubbles") ? EF_BUBBLES : !strcmp(e, "slide") ? EF_SLIDE : !strcmp(e, "ring") ? EF_RING : !strcmp(e, "padlock") ? EF_PADLOCK : EF_CIRCLE; }
	L.lock_frame = 1;
	L.on = true; L.leaving = false; L.touching = false; L.p = 1; L.fxa = 0;
	sec_load(); L.page = false; L.entry[0] = 0; L.npat = 0; L.key_down = -1; L.sc_from = -1;
	if (L.secbuf) wlr_scene_node_set_enabled(&L.secbuf->node, false);
	tween_stop(&L.p);
	wlr_scene_node_raise_to_top(&L.t->node);
	wlr_scene_node_set_enabled(&L.t->node, true);
	wg_parse(); draw_bg(); draw_info(); load_fx(); restack();
	live_start(); anim_need();
	focus_clear();
	wl_event_source_timer_update(L.timer, 20000);
	lock_apply(); schedule_frame();
}
void lock_wake(void) { if (L.on) { draw_info(); live_start(); anim_need(); lock_apply(); schedule_frame(); } }

static void place(int i, double cx, double cy, double scale, double alpha) {
	if (!L.fx[i] || !L.fw[i]) return;
	bool on = alpha > 0.01 && scale > 0.01;
	wlr_scene_node_set_enabled(&L.fx[i]->node, on);
	if (!on) return;
	double w = L.fw[i] * scale, h = L.fh[i] * scale;
	wlr_scene_buffer_set_dest_size(L.fx[i], w < 1 ? 1 : w, h < 1 ? 1 : h);
	wlr_scene_node_set_position(&L.fx[i]->node, cx - w / 2, cy - h / 2);
	wlr_scene_buffer_set_opacity(L.fx[i], fmin(alpha, 1));
}


void lock_apply(void) {
	if (!L.t) return;
	wlr_scene_node_set_enabled(&L.t->node, L.on);
	if (!L.on) return;
	double p = L.p;
	if (L.bg) wlr_scene_buffer_set_opacity(L.bg, p);
	if (L.live) wlr_scene_buffer_set_opacity(L.live, p);
	for (int i = 0; i < nwg; i++) if (WG[i].sb) { wlr_scene_node_set_enabled(&WG[i].sb->node, !L.page);
		wlr_scene_buffer_set_opacity(WG[i].sb, p * (L.edit ? 1 : 1 - 0.6 * fmin(dist() / threshold(), 1) * L.fxa)); }
	if (L.edsb) wlr_scene_node_set_enabled(&L.edsb->node, L.edit && !L.page);
	slide_apply(); bubbles_apply(); ring_apply(); padlock_apply();
	if (MC.sb) { wlr_scene_node_set_enabled(&MC.sb->node, !L.page && !L.edit); wlr_scene_buffer_set_opacity(MC.sb, p * (1 - 0.6 * fmin(dist() / threshold(), 1) * L.fxa)); }
	if (L.dclk) { wlr_scene_node_set_enabled(&L.dclk->node, !L.page); wlr_scene_buffer_set_opacity(L.dclk, p); }
	if (L.fg) wlr_scene_buffer_set_opacity(L.fg, p);
	if (L.secbuf) { wlr_scene_node_set_enabled(&L.secbuf->node, L.page); wlr_scene_buffer_set_opacity(L.secbuf, p); wlr_scene_node_raise_to_top(&L.secbuf->node); if (L.info) wlr_scene_node_raise_to_top(&L.info->node); }
	if (L.sc) { wlr_scene_node_set_enabled(&L.sc->node, !L.page && !L.edit && L.effect != EF_RING);   /* the Android 4 ring has no shortcuts */ wlr_scene_buffer_set_opacity(L.sc, p * (L.sc_from >= 0 ? 1 : 1 - 0.6 * fmin(dist() / threshold(), 1) * L.fxa)); }
	if (L.lbar) { wlr_scene_node_set_enabled(&L.lbar->node, bar_on()); wlr_scene_node_raise_to_top(&L.lbar->node); }
	if (L.info) wlr_scene_node_set_enabled(&L.info->node, !L.page);
	if (L.page) { if (L.hint) wlr_scene_node_set_enabled(&L.hint->node, false);
		for (int i = 0; i < FX_N; i++) if (L.fx[i]) wlr_scene_node_set_enabled(&L.fx[i]->node, false);
		return; }
	if (L.hint) wlr_scene_node_set_enabled(&L.hint->node, !L.edit && !OWN_HANDLE(L.effect));
	double k = fmin(dist() / threshold(), 1.6), a = L.fxa * p;
	if (L.info) wlr_scene_buffer_set_opacity(L.info, p * (1 - 0.6 * fmin(k, 1) * L.fxa));
	if (L.hint) wlr_scene_buffer_set_opacity(L.hint, p * (1 - fmin(k, 1) * L.fxa));
	for (int i = 0; i < FX_N; i++) if (L.fx[i]) wlr_scene_node_set_enabled(&L.fx[i]->node, false);
	if (a < 0.01) return;
	if (L.effect != EF_CIRCLE && L.effect != EF_LIGHT) return;   /* drawn by their own *_apply */
	if (L.effect == EF_LIGHT) {
		/* lens flare: the light sits under the finger, ghosts lie on the line through the screen centre */
		double cx = G.W / 2.0, cy = G.H / 2.0, vx = cx - L.x, vy = cy - L.y;
		if (L.fx[FX_VIGNET] && L.fw[FX_VIGNET]) {
			wlr_scene_node_set_enabled(&L.fx[FX_VIGNET]->node, true);
			wlr_scene_buffer_set_dest_size(L.fx[FX_VIGNET], G.W, G.H);
			wlr_scene_node_set_position(&L.fx[FX_VIGNET]->node, 0, 0);
			wlr_scene_buffer_set_opacity(L.fx[FX_VIGNET], a * (0.3 + 0.5 * fmin(k, 1)));
		}
		double grow = L.leaving ? 1 + 4 * (1 - p) : 1;
		place(FX_LIGHT, L.x, L.y, (0.8 + 0.9 * k) * grow, a);
		place(FX_HOVER, L.x, L.y, 1.4 + k, a);
		place(FX_LONG, L.x, L.y, (1.5 + 2.5 * k) * grow, a * fmin(k * 1.5, 1));
		place(FX_RING, L.sx, L.sy, 0.6 + 1.6 * k, a * 0.8);
		place(FX_PARTICLE, L.x, L.y, 0.7 + 0.8 * k, a * fmin(k, 1));
		place(FX_RAINBOW, cx + vx * 0.5, cy + vy * 0.5, 0.6 + 0.6 * k, a * 0.7 * fmin(k * 1.4, 1));
		place(FX_HEX_B, cx + vx * 0.25, cy + vy * 0.25, 0.7 + 0.3 * k, a * fmin(k * 1.4, 1));
		place(FX_HEX_G, cx + vx * 0.85, cy + vy * 0.85, 0.5 + 0.4 * k, a * fmin(k * 1.4, 1));
		place(FX_HEX_O, cx + vx * 1.3, cy + vy * 1.3, 0.6 + 0.4 * k, a * fmin(k * 1.2, 1));
	} else {
		/* circle (Galaxy Tab 2, 4.0.4): a ring around the touch with the padlock in it; dragging widens a second
		 * ring and opens the padlock (keyguard_unlockscreen_lock_01..45) */
		double s = S();
		int fr = 1 + (int)(fmin(k, 1) * 44);
		if (fr != L.lock_frame && L.fx[FX_C2]) {
			char nm[96]; snprintf(nm, sizeof nm, "ics-framework/keyguard_unlockscreen_lock_%02d", fr);
			cairo_surface_t *im = tw_img(nm); if (im) L.fx[FX_C2] = put(L.fx[FX_C2], im);
			L.lock_frame = fr;
		}
		place(FX_CIN, L.sx, L.sy, 0.72 * s, a);
		place(FX_C2, L.sx, L.sy, 0.7 * s, a);
		double r = 165 * s + dist() * 2;
		place(FX_C1, L.sx, L.sy, r / (L.fw[FX_C1] ? L.fw[FX_C1] : 1), a * fmin(k * 2, 1));
	}
}

static void fx_out_done(void *d) { schedule_frame(); }
static char launch_after[96];
static void unlock_done(void *d) {
	L.on = false; L.leaving = false; L.page = false;
	live_stop(); if (L.live) { wlr_scene_node_destroy(&L.live->node); L.live = NULL; }
	wlr_scene_node_set_enabled(&L.t->node, false);
	ui_set_mode(G.mode);           /* gives the keyboard focus back to the app in front */
	if (launch_after[0] == '!') { ui_launch_cmd(launch_after + 1); launch_after[0] = 0; }
	else if (launch_after[0]) { ui_launch_id(launch_after); launch_after[0] = 0; }
	if (notif_after) {   /* a notification tapped twice on the lock screen: its app opens it */
		for (int i = 0; i < n_notifs; i++) if (notifs[i].id == notif_after) {
			if (!notifs[i].has_default && notifs[i].desktop[0]) ui_launch_id(notifs[i].desktop);
			notify_dismiss(i, true); break;
		}
		notif_after = 0;
	}
	schedule_frame();
}
static void unlock_go(void) {
	if (L.edit_after) {   /* the PIN was for the editor (long press): edit on the lock screen, still locked */
		L.edit_after = false; L.page = false; draw_lbar(); edit_begin(); return;
	}
	L.leaving = true;
	sound_play(L.effect == EF_CIRCLE ? "unlock_circle" : "unlock");
	if (L.effect == EF_BUBBLES) bubbles_burst();
	tween(&L.p, 0, L.effect == EF_BUBBLES ? 650 : L.effect == EF_LIGHT ? 380 : 190, unlock_done, NULL);   /* P3110 (filmed): ~190 ms cross-fade */
}
static void sec_open(void) {
	L.page = true; L.fxa = 0; L.entry[0] = 0; L.npat = 0; LK.shift = LK.sym = false; LK.page = 0; L.kb_hidden = false; L.reveal_until = 0;
	gr_sess_open = false;
	sound_play("touch"); sec_draw(); lock_apply(); schedule_frame();
	if (now_s() < L.wait_until) { if (!L.sec_timer) L.sec_timer = wl_event_loop_add_timer(G.loop, sec_tick, NULL); wl_event_source_timer_update(L.sec_timer, 1000); }
}
/* a real keyboard: any key opens the PIN / password page (Enter unlocks a swipe-only lock); then it types */
void lock_key(uint32_t sym, const char *u) {
	if (!L.on || L.leaving) return;
	if (L.edit) { if (sym == XKB_KEY_Escape) lock_back(); return; }
	if (!L.page) { if (L.sec) sec_open(); else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) unlock_go(); return; }
	if (L.sec == 3 || now_s() < L.wait_until || (G.greeter && gr_busy)) return;
	size_t n = strlen(L.entry);
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { sec_submit(L.entry); if (!L.on) return; }
	else if (sym == XKB_KEY_BackSpace) { while (n && ((unsigned char)L.entry[n - 1] & 0xc0) == 0x80) L.entry[--n] = 0; if (n) L.entry[n - 1] = 0; L.reveal_until = 0; }
	else if (sym == XKB_KEY_Tab && G.greeter && ngu > 1) { gr_pick_user((cur_u + 1) % ngu); L.entry[0] = 0; }
	else if (u && (unsigned char)u[0] >= 0x20 && u[0] != 0x7f) {
		if (L.sec == 1 && !(u[0] >= '0' && u[0] <= '9')) return;
		if (n + strlen(u) < sizeof L.entry - 1) { strcat(L.entry, u); L.wrong_flash = false; gr_msg[0] = 0; }
	}
	else return;
	sec_draw(); schedule_frame();
}
void lock_greeter_start(void) {
	gr_load();
	lock_show();
	if (!L.on) { L.on = true; lock_apply(); }
}
/* a long press on the lock screen: after unlocking (the PIN / password / pattern first, if there is one) the lock
 * screen style editor opens (goya-lockstyle) */
static int lock_long(void *d) {
	if (!L.on || L.leaving || L.page || L.edit || !L.touching || G.greeter || dist() > 14) return 0;
	L.touching = false; tween(&L.fxa, 0, 160, fx_out_done, NULL);
	sound_play("touch");
	if (L.sec) { L.edit_after = true; sec_open(); } else edit_begin();
	return 0;
}
/* a tap on a notification of the widget: the first marks it, the second (within 3 s) opens it after the unlock */
static bool notif_down(double x, double y) {
	for (int k = 0; k < nwg; k++) {
		struct wg *w = &WG[k]; if (w->type != WG_NOTIF || !w->sb || !w->nhit) continue;
		double a = -w->a * M_PI / 180, dx = x - w->x * G.W, dy = y - w->y * G.H;
		double lx = (dx * cos(a) - dy * sin(a)) / w->s + w->ex + w->ew / 2, ly = (dx * sin(a) + dy * cos(a)) / w->s + w->ey + w->eh / 2;
		for (int h = 0; h < w->nhit; h++) {
			double *r = w->hit[h];
			if (lx < r[0] || lx > r[0] + r[2] || ly < r[1] || ly > r[1] + r[3]) continue;
			int i = w->hidx[h]; if (i >= n_notifs) return true;
			sound_play("touch");
			if (notif_sel == i && now_ms() - notif_sel_t < 3000) {
				notif_after = notifs[i].id; notif_sel = -1;
				if (L.sec) sec_open(); else unlock_go();
			} else { notif_sel = i; notif_sel_t = now_ms(); }
			for (int j = 0; j < nwg; j++) if (WG[j].type == WG_NOTIF) wg_render(&WG[j]);
			restack(); lock_apply(); schedule_frame();
			return true;
		}
	}
	return false;
}
void lock_notify_changed(void) {
	if (!L.on || L.leaving) return;
	if (notif_sel >= n_notifs) notif_sel = -1;
	bool any = false;
	for (int j = 0; j < nwg; j++) if (WG[j].type == WG_NOTIF) {   /* it grows with the cards: keep it on the screen */
		if (WG[j].virt) wg_place_auto(&WG[j]); else { wg_render(&WG[j]); if (!wg_fits(&WG[j])) { wg_clamp(&WG[j]); wg_render(&WG[j]); } }
		any = true;
	}
	if (any) { restack(); lock_apply(); schedule_frame(); }
}
void lock_touch_down(double x, double y) {
	if (L.leaving) return;
	if (L.page) { sec_down(x, y); idle_reset(); return; }
	idle_reset();
	if (L.edit) { L.x = x; L.y = y; ed_down(x, y); return; }
	if (mc_down(x, y)) return;   /* the music controller */
	if (notif_down(x, y)) return;   /* a notification on the lock screen */
	if (notif_sel >= 0) { notif_sel = -1; lock_notify_changed(); }
	if (L.effect == EF_SLIDE && slide_down(x, y)) return;
	if (L.effect == EF_RING && ring_down(x, y)) return;
	bub_travel = 0; bub_last_spawn = 0;
	if (!L.lp_timer) L.lp_timer = wl_event_loop_add_timer(G.loop, lock_long, NULL);
	wl_event_source_timer_update(L.lp_timer, 750);
	L.sc_from = -1;
	for (int i = 0; i < L.nsc && L.effect != EF_RING; i++) { struct wlr_box b = L.sc_box[i]; if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height) L.sc_from = i; }
	L.sx = L.x = x; L.sy = L.y = y; L.touching = true;
	tween_stop(&L.fxa); L.fxa = 0;
	tween(&L.fxa, 1, 180, NULL, NULL);
	if (!OWN_HANDLE(L.effect) || L.sc_from >= 0) sound_play(L.effect == EF_LIGHT ? "flare_tap" : "touch");
	anim_need();
}
void lock_touch_motion(double x, double y) {
	if (L.page) { sec_motion(x, y); return; }
	if (L.edit) { L.x = x; L.y = y; ed_motion(x, y); return; }
	if (SL.drag) { slide_motion(x); return; }
	if (RG.drag) { ring_motion(x, y); return; }
	if (!L.touching || L.leaving) return;
	bub_travel += hypot(x - L.x, y - L.y);
	L.x = x; L.y = y;
	lock_apply(); schedule_frame();
}
void lock_touch_up(void) {
	if (L.page) { sec_up(); return; }
	if (L.edit) { ed_up(L.x, L.y); return; }
	if (MC.press >= 0) { MC.press = -1; mc_draw(); schedule_frame(); }
	if (SL.drag) { slide_up(); return; }
	if (RG.drag) { ring_up(); return; }
	if (L.lp_timer) wl_event_source_timer_update(L.lp_timer, 0);
	if (!L.touching) return;
	L.touching = false;
	if (dist() > threshold() && (!OWN_HANDLE(L.effect) || L.sc_from >= 0)) {
		if (L.sc_from >= 0) snprintf(launch_after, sizeof launch_after, "%s", L.sc_id[L.sc_from]);
		if (L.sec) { sec_open(); return; }   /* PIN / password / pattern next */
		unlock_go();
	} else tween(&L.fxa, 0, 220, fx_out_done, NULL);
}
/* Back on the secure page returns to the swipe page */
bool lock_back(void) {
	if (L.on && L.edit) { if (E.pop) { E.pop = POP_NONE; ed_draw(); } else edit_end(false); return true; }
	if (!L.on || !L.page) return false;
	L.edit_after = false;
	if (L.sec == 2 && !L.kb_hidden) { L.kb_hidden = true; sec_draw(); schedule_frame(); return true; }   /* Back hides the keyboard first */
	L.page = false; launch_after[0] = 0; notif_after = 0; draw_lbar(); lock_apply(); schedule_frame(); return true;
}
