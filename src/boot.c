/* Desktop loading screen: the Samsung boot animation of the user's own tablet (the frames the installer made for the
 * Plymouth theme from his bootanimation zip) plays when the session starts, while the apps and services come up, then
 * fades into the home screen (or the lock screen). Frames are read one at a time (little memory). */
#include "goya.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

#define FRAMES_DIR "/usr/share/plymouth/themes/goya-samsung"
static struct { bool on; int n0, n1, frame, fps; double t0, fade; struct wlr_scene_buffer *sb; struct wl_event_source *timer; } B;

bool boot_active(void) { return B.on; }

static int count(int part) {
	int n = 0; char p[256];
	for (;; n++) { snprintf(p, sizeof p, FRAMES_DIR "/p%d-%d.png", part, n); if (access(p, R_OK)) break; }
	return n;
}
static void show_frame(cairo_surface_t *im) {
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, G.H);
	cairo_t *cr = cairo_create(cs);
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	if (im && cairo_surface_status(im) == CAIRO_STATUS_SUCCESS) {
		double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), k = fmin(G.W / iw, G.H / ih);
		cairo_translate(cr, (G.W - iw * k) / 2, (G.H - ih * k) / 2); cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, im, 0, 0); cairo_paint(cr);
	}
	cairo_destroy(cr);
	struct wlr_buffer *b = cbuf_from_surface(cs); cairo_surface_destroy(cs);
	if (!B.sb) B.sb = wlr_scene_buffer_create(G.t_lover, b); else wlr_scene_buffer_set_buffer(B.sb, b);
	wlr_buffer_drop(b);
	wlr_scene_node_raise_to_top(&B.sb->node);
	schedule_frame();
}
static void done(void) {
	B.on = false;
	if (B.timer) { wl_event_source_remove(B.timer); B.timer = NULL; }
	if (B.sb) { wlr_scene_node_destroy(&B.sb->node); B.sb = NULL; }
	schedule_frame();
}
static int tick(void *d) {
	double el = now_ms() - B.t0;
	int min_ms = atoi(cfg_get("boot_min_ms", "3000"));
	/* part 0 once, then part 1 in a loop until the minimum time (the desktop is usable by then) */
	B.frame = (int)(el * B.fps / 1000);         /* by the clock: frames are skipped when the CPU is slow */
	if (B.fade > 0 || (B.frame >= B.n0 && el >= min_ms) || el > 9000) {
		B.fade += 0.25;
		if (B.fade >= 1) { done(); return 0; }
		wlr_scene_buffer_set_opacity(B.sb, 1 - B.fade); schedule_frame();
		wl_event_source_timer_update(B.timer, 40); return 0;
	}
	char p[256];
	if (B.frame < B.n0) snprintf(p, sizeof p, FRAMES_DIR "/p0-%d.png", B.frame);
	else snprintf(p, sizeof p, FRAMES_DIR "/p1-%d.png", B.n1 ? (B.frame - B.n0) % B.n1 : 0);
	cairo_surface_t *im = cairo_image_surface_create_from_png(p);
	show_frame(im); cairo_surface_destroy(im);
	wl_event_source_timer_update(B.timer, 83);       /* 12 frames a second: light for the tablet's CPU */
	return 0;
}
void boot_start(void) {
	static bool started; if (started || !G.W || G.greeter) return; started = true;   /* the login screen has no loading animation */
	if (cfg_get("boot_anim", "1")[0] == '0') return;
	B.n0 = count(0); B.n1 = count(1);
	if (!B.n0) return;
	B.on = true; B.t0 = now_ms(); B.frame = 0; B.fade = 0; B.fps = 30;
	FILE *f = fopen(FRAMES_DIR "/fps", "r"); if (f) { if (fscanf(f, "%d", &B.fps) != 1 || B.fps < 1 || B.fps > 60) B.fps = 30; fclose(f); }
	show_frame(NULL);
	if (cfg_get("boot_sound", "1")[0] != '0') sound_play("poweron");
	B.timer = wl_event_loop_add_timer(G.loop, tick, NULL);
	wl_event_source_timer_update(B.timer, 1);
}
