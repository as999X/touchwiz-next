/* TabWizDE easter egg (Settings > About device > tap the system version three times): the Debian logo with soap
 * bubbles rising; tap a bubble to pop it (the tablet's water drop sound). */
#include "tw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

typedef struct { double x, y, r, v, ph, pop; int hue; } bubble;
static bubble B[7]; static int NB; static int popped; static double last;
static cairo_surface_t *logo, *sprite[6]; static char pop_snd[512], osname[200] = "Debian";

static void spawn_bubble(bubble *b, int W, int H, bool anywhere) {
	b->r = 22 + rand() % 48; b->x = b->r + rand() % (int)fmax(1, W - 2 * b->r);
	b->y = anywhere ? rand() % (H ? H : 1) : H + b->r; b->v = 30 + rand() % 45; b->ph = (rand() % 628) / 100.0; b->hue = rand() % 6; b->pop = 0;
}
static cairo_surface_t *make_sprite(int k) {
	int R = 64; cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 2 * R, 2 * R); cairo_t *cr = cairo_create(s);
	double c1 = 0.5 + 0.5 * sin(k), c2 = 0.5 + 0.5 * sin(k + 2.1), c3 = 0.5 + 0.5 * sin(k + 4.2);
	cairo_pattern_t *g = cairo_pattern_create_radial(R, R, R * 0.2, R, R, R);
	cairo_pattern_add_color_stop_rgba(g, 0, 1, 1, 1, 0.02); cairo_pattern_add_color_stop_rgba(g, 0.75, c1, c2, c3, 0.10);
	cairo_pattern_add_color_stop_rgba(g, 0.97, c1 * 0.6, c2 * 0.7, c3, 0.45); cairo_pattern_add_color_stop_rgba(g, 1, 1, 1, 1, 0);
	cairo_arc(cr, R, R, R, 0, 2 * M_PI); cairo_set_source(cr, g); cairo_fill(cr); cairo_pattern_destroy(g);
	cairo_save(cr); cairo_translate(cr, R * 0.62, R * 0.58); cairo_rotate(cr, -0.5); cairo_scale(cr, R * 0.32, R * 0.18);
	cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI); cairo_restore(cr); cairo_set_source_rgba(cr, 1, 1, 1, 0.75); cairo_fill(cr);
	cairo_arc(cr, R * 1.45, R * 1.5, R * 0.09, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.45); cairo_fill(cr);
	cairo_arc(cr, R, R, R - 0.5, 0, 2 * M_PI); cairo_set_source_rgba(cr, 1, 1, 1, 0.35); cairo_set_line_width(cr, 1); cairo_stroke(cr);
	cairo_destroy(cr); return s;
}

static void frame(cairo_t *cr, int W, int H) {
	double now = tw_now(), dt = last ? fmin((now - last) / 1000, 0.1) : 0; last = now;
	if (!NB) { for (int i = 0; i < 7; i++) spawn_bubble(&B[i], W, H, true); NB = 7; }
	cairo_pattern_t *g = cairo_pattern_create_radial(W / 2.0, H / 2.0, 10, W / 2.0, H / 2.0, fmax(W, H) * 0.7);
	cairo_pattern_add_color_stop_rgb(g, 0, 0.98, 0.98, 0.98); cairo_pattern_add_color_stop_rgb(g, 1, 0.82, 0.84, 0.88);
	cairo_set_source(cr, g); cairo_paint(cr); cairo_pattern_destroy(g);
	if (logo) {
		double lw = cairo_image_surface_get_width(logo), lh = cairo_image_surface_get_height(logo);
		cairo_set_source_surface(cr, logo, round((W - lw) / 2), round((H - lh) / 2 - 20)); cairo_paint(cr);
	} else tw_text(cr, "debian", tw_r(0, H / 2.0 - fmin(W, H) * 0.16, W, fmin(W, H) * 0.3), fmin(W, H) * 0.2, 0xd70a53, TW_CENTER | TW_BOLD);
	char t[300]; snprintf(t, sizeof t, "%s  ·  TouchWiz Next", osname);
	tw_text(cr, t, tw_r(0, H - 60, W, 30), 18, 0x59596a, TW_CENTER);
	/* bubbles: tap pops the top one under the finger */
	double px, py; bool tapped = false;
	if (tw_tap(tw_id("bg", 0), tw_r(0, 0, W, H))) { tw_pointer(&px, &py); tapped = true; }
	for (int i = NB - 1; i >= 0 && tapped; i--) {
		bubble *b = &B[i]; double bx = b->x + sin(b->ph) * 12;
		if (!b->pop && (px - bx) * (px - bx) + (py - b->y) * (py - b->y) < b->r * b->r) { b->pop = 0.01; popped++; if (*pop_snd) tw_play(pop_snd, false); break; }
	}
	for (int i = 0; i < NB; i++) {
		bubble *b = &B[i];
		b->y -= b->v * dt; b->ph += dt * 1.6; if (b->pop) b->pop += dt * 4;
		if (b->y < -b->r * 2 || b->pop >= 1) spawn_bubble(b, W, H, false);
		double x = b->x + sin(b->ph) * 12, r = b->r * (1 + b->pop * 0.6), a = 1 - b->pop;
		if (!sprite[b->hue]) sprite[b->hue] = make_sprite(b->hue);
		cairo_save(cr); cairo_translate(cr, x - r, b->y - r); cairo_scale(cr, r / 64, r / 64);
		cairo_set_source_surface(cr, sprite[b->hue], 0, 0); cairo_paint_with_alpha(cr, a); cairo_restore(cr);
	}
	if (popped) { char p[40]; snprintf(p, sizeof p, "%d popped", popped); tw_text(cr, p, tw_r(W - 220, 20, 200, 24), 16, 0x66667a, TW_RIGHT); }
	tw_animate();
}

int main(int argc, char **argv) {
	srand((unsigned)time(NULL));
	if (!tw_init(argc, argv, "goya-easter", "Debian")) return 1;
	const char *logos[] = { "/usr/share/desktop-base/debian-logos/logo-256.png", "/usr/share/desktop-base/debian-logos/logo-text-256.png",
		"/usr/share/pixmaps/debian-logo.png", "/usr/share/plymouth/debian-logo.png", "/usr/share/icons/hicolor/256x256/apps/debian-logo.png" };
	for (size_t i = 0; i < sizeof logos / sizeof *logos && !logo; i++) if (!access(logos[i], R_OK)) logo = tw_load(logos[i], 360, 360);
	char p[512]; const char *home = getenv("HOME");
	const char *snd[] = { "%s/.local/share/goya/touchwiz/sounds/media_TW_Waterdrop.ogg", "/usr/local/share/goya/touchwiz/sounds/media_TW_Waterdrop.ogg",
		"%s/.local/share/goya/touchwiz/sounds/media_TW_Touch.ogg", "/usr/local/share/goya/touchwiz/sounds/media_TW_Touch.ogg" };
	for (int i = 0; i < 4 && !*pop_snd; i++) { snprintf(p, sizeof p, snd[i], home); if (!access(p, R_OK)) snprintf(pop_snd, sizeof pop_snd, "%s", p); }
	FILE *f = fopen("/etc/os-release", "r");
	if (f) { char l[300]; while (fgets(l, sizeof l, f)) if (!strncmp(l, "PRETTY_NAME=", 12)) { char *s = l + 12; if (*s == '"') s++; s[strcspn(s, "\"\n")] = 0; snprintf(osname, sizeof osname, "%s", s); } fclose(f); }
	tw_run(frame);
	return 0;
}
