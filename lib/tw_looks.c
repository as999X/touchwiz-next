/* libtw: photo looks for the Camera and the Photo editor (0.14). Plain C on the ARGB pixels, one pass each
 * (a 5 MP photo takes about a second on the tablet).
 *  1 Frutiger Aero   bright, clean, aqua-blue sky, glossy glow, white soft edges (Windows Vista / 2007 adverts)
 *  2 2000s digicam   cool shadows, hot highlights, a little over-exposed, sharp, the orange date stamp
 *  3 1990s film      faded blacks, warm green-yellow cast, grain, dark corners, a light leak at the side
 *  4 Cinema          teal shadows, orange skin, strong curve, 2.39:1 black bars
 *  5 VHS             colour bleeding, scan lines, noise, washed colours, "PLAY" and the time
 *  6 Black and white film, 7 Warm sunset */
#define _GNU_SOURCE
#include "tw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

const char *tw_look_names[TW_LOOKS] = { "None", "Frutiger Aero", "2000s digicam", "1990s film", "Cinema", "VHS", "B&W film", "Sunset" };

static inline double cl(double v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static inline double curve(double x, double k) { x /= 255; double y = x < 0.5 ? 0.5 * pow(2 * x, k) : 1 - 0.5 * pow(2 * (1 - x), k); return y * 255; }   /* S curve */
static unsigned rnd_state = 12345;
static inline int rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 16) & 0x7fff; }

static void stamp(cairo_surface_t *s, const char *txt, double x, double y, double size, double r, double g, double b, bool glow) {
	cairo_t *cr = cairo_create(s);
	cairo_select_font_face(cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, size);
	if (glow) for (int i = 3; i > 0; i--) { cairo_set_source_rgba(cr, r, g, b, 0.12); cairo_move_to(cr, x - i, y); cairo_show_text(cr, txt); cairo_move_to(cr, x + i, y); cairo_show_text(cr, txt); }
	cairo_set_source_rgb(cr, r, g, b); cairo_move_to(cr, x, y); cairo_show_text(cr, txt);
	cairo_destroy(cr);
}

void tw_look_apply(cairo_surface_t *s, int look) {
	if (!s || look <= 0 || look >= TW_LOOKS) return;
	cairo_surface_flush(s);
	int W = cairo_image_surface_get_width(s), H = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	rnd_state = 777;
	double cx = W / 2.0, cy = H / 2.0, maxd = sqrt(cx * cx + cy * cy);
	int bar = look == 4 ? (int)((H - W / 2.39) / 2) : 0; if (bar < 0) bar = 0;
	unsigned char *prev = look == 5 ? malloc((size_t)W * 4) : NULL;
	for (int y = 0; y < H; y++) {
		uint32_t *row = (uint32_t *)(d + (size_t)y * st);
		if (prev) memcpy(prev, row, (size_t)W * 4);
		for (int x = 0; x < W; x++) {
			uint32_t p = row[x];
			double r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
			double l = 0.299 * r + 0.587 * g + 0.114 * b, dx = x - cx, dy = y - cy, v = sqrt(dx * dx + dy * dy) / maxd;   /* 0 middle .. 1 corner */
			switch (look) {
			case 1: {   /* Frutiger Aero */
				double sat = 1.35; r = l + (r - l) * sat; g = l + (g - l) * sat; b = l + (b - l) * sat;
				r = r * 1.04 + 8; g = g * 1.06 + 12; b = b * 1.12 + 22;          /* brighter, aqua-blue */
				if (b > r && b > g - 10) { g += 10; b += 14; }                    /* skies and water bluer */
				double gl = fmax(0, l - 170) / 85.0; r += gl * 30; g += gl * 34; b += gl * 38;   /* glossy glow on the highlights */
				double e = pow(v, 3) * 0.55; r += (255 - r) * e; g += (255 - g) * e; b += (255 - b) * e;   /* soft white edges */
				r = curve(cl(r), 1.15); g = curve(cl(g), 1.15); b = curve(cl(b), 1.15);
				break; }
			case 2: {   /* 2000s compact camera */
				r = r * 1.12 + 6; g = g * 1.1 + 6; b = b * 1.06 + 4;
				if (l < 90) { b += (90 - l) * 0.35; r -= (90 - l) * 0.1; }        /* cool shadows */
				if (l > 180) { r += (l - 180) * 0.25; g += (l - 180) * 0.15; }      /* hot highlights */
				double sat = 1.18; double L = 0.299 * r + 0.587 * g + 0.114 * b; r = L + (r - L) * sat; g = L + (g - L) * sat; b = L + (b - L) * sat;
				r = curve(cl(r), 1.3); g = curve(cl(g), 1.3); b = curve(cl(b), 1.3);
				break; }
			case 3: {   /* 1990s film */
				r = 26 + r * 0.86; g = 22 + g * 0.84; b = 18 + b * 0.76;          /* lifted, faded blacks */
				r += 10; g += 8; b -= 6;                                           /* warm */
				if (l < 100) g += (100 - l) * 0.08;                                /* green-ish shadows */
				double n = (rnd() % 31 - 15) * 0.9; r += n; g += n; b += n;          /* grain */
				double vg = 1 - pow(v, 2.2) * 0.45; r *= vg; g *= vg; b *= vg;      /* dark corners */
				double lk = fmax(0, 1 - x / (W * 0.22)) * fmax(0, 1 - fabs(y - H * 0.35) / (H * 0.5));
				r += lk * 90; g += lk * 35; b += lk * 5;                             /* a light leak on the left */
				break; }
			case 4: {   /* cinema */
				if (y < bar || y >= H - bar) { r = g = b = 0; break; }
				double t = l / 255;
				r += (t - 0.5) * 50; g += (t - 0.5) * 12; b -= (t - 0.5) * 46;     /* orange highs, teal lows */
				if (t < 0.45) { g += (0.45 - t) * 22; b += (0.45 - t) * 40; }
				r = curve(cl(r), 1.45); g = curve(cl(g), 1.45); b = curve(cl(b), 1.45);
				double vg = 1 - pow(v, 2.5) * 0.35; r *= vg; g *= vg; b *= vg;
				break; }
			case 5: {   /* VHS */
				if (prev) { int sx = x - 4 < 0 ? 0 : x - 4; uint32_t q = ((uint32_t *)prev)[sx]; r = r * 0.45 + ((q >> 16) & 255) * 0.55; }   /* red bleeds right */
				double sat = 0.78; r = l + (r - l) * sat; g = l + (g - l) * sat; b = l + (b - l) * sat;
				r = 18 + r * 0.9; g = 14 + g * 0.9; b = 22 + b * 0.88;
				if ((y & 3) == 0) { r *= 0.86; g *= 0.86; b *= 0.86; }               /* scan lines */
				double n = (rnd() % 41 - 20) * 0.7; r += n; g += n * 0.8; b += n;
				break; }
			case 6: {   /* black and white film */
				double L = curve(cl(0.25 * r + 0.65 * g + 0.10 * b), 1.4) + (rnd() % 25 - 12) * 0.8;
				L *= 1 - pow(v, 2.4) * 0.35; r = g = b = L;
				break; }
			case 7: {   /* warm sunset */
				r = r * 1.1 + 18; g = g * 1.0 + 4; b = b * 0.82;
				double t = (double)y / H; r += (1 - t) * 26; g += (1 - t) * 8;
				r = curve(cl(r), 1.15); g = curve(cl(g), 1.15); b = curve(cl(b), 1.15);
				break; }
			}
			row[x] = (p & 0xff000000) | ((uint32_t)cl(r) << 16) | ((uint32_t)cl(g) << 8) | (uint32_t)cl(b);
		}
	}
	free(prev);
	cairo_surface_mark_dirty(s);
	time_t n = time(NULL); struct tm tm; localtime_r(&n, &tm); char t[64];
	double fs = fmax(14, H / 26.0);
	if (look == 2) { strftime(t, sizeof t, "'%y %m %d", &tm); stamp(s, t, W - fs * 7.2, H - fs * 1.2, fs, 1, 0.55, 0.12, true); }
	if (look == 5) {
		stamp(s, "PLAY \xe2\x96\xb6", fs * 1.2, fs * 2, fs * 1.1, 0.95, 0.95, 0.95, false);
		strftime(t, sizeof t, "%p %I:%M  %b.%d %Y", &tm); for (char *c = t; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
		stamp(s, t, fs * 1.2, H - fs * 1.4, fs, 0.95, 0.95, 0.95, false);
	}
}

/* a cheap stand-in for the live picture (a tint and the edges), drawn over it: the full look is applied to the photo */
void tw_look_preview(cairo_t *cr, tw_rect r, int look) {
	if (look <= 0) return;
	static const double tint[TW_LOOKS][4] = { { 0 }, { 0.55, 0.85, 1, 0.16 }, { 0.6, 0.75, 1, 0.08 }, { 1, 0.85, 0.5, 0.16 }, { 0.1, 0.5, 0.55, 0.14 },
		{ 0.6, 0.45, 0.7, 0.12 }, { 0.5, 0.5, 0.5, 0.0 }, { 1, 0.55, 0.2, 0.16 } };
	cairo_save(cr);
	if (look == 6) { cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_set_source_rgb(cr, 0.5, 0.5, 0.5); cairo_set_operator(cr, CAIRO_OPERATOR_HSL_SATURATION); cairo_fill(cr); cairo_set_operator(cr, CAIRO_OPERATOR_OVER); }
	cairo_rectangle(cr, r.x, r.y, r.w, r.h);
	cairo_set_source_rgba(cr, tint[look][0], tint[look][1], tint[look][2], tint[look][3]); cairo_set_operator(cr, CAIRO_OPERATOR_SOFT_LIGHT); cairo_fill(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_pattern_t *p = cairo_pattern_create_radial(r.x + r.w / 2, r.y + r.h / 2, fmin(r.w, r.h) * 0.35, r.x + r.w / 2, r.y + r.h / 2, hypot(r.w, r.h) / 2);
	if (look == 1) { cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, 0); cairo_pattern_add_color_stop_rgba(p, 1, 1, 1, 1, 0.45); }
	else { cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0); cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, look == 2 ? 0 : 0.45); }
	cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_set_source(cr, p); cairo_fill(cr); cairo_pattern_destroy(p);
	if (look == 4) { double bar = fmax(0, (r.h - r.w / 2.39) / 2); cairo_set_source_rgb(cr, 0, 0, 0); cairo_rectangle(cr, r.x, r.y, r.w, bar); cairo_rectangle(cr, r.x, r.y + r.h - bar, r.w, bar); cairo_fill(cr); }
	if (look == 5) { cairo_set_source_rgba(cr, 0, 0, 0, 0.18); for (double y = r.y; y < r.y + r.h; y += 4) cairo_rectangle(cr, r.x, y, r.w, 1); cairo_fill(cr);
		tw_text(cr, "PLAY \xe2\x96\xb6", tw_r(r.x + 20, r.y + 16, 200, 30), 22, 0xf0f0f0, TW_BOLD); }
	cairo_restore(cr);
}
