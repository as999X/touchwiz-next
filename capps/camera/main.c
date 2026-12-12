/* TabWizDE Camera — the tablet Camera screen (SamsungCamera pictures): live picture, the right bar with the shutter,
 * the last photo as a thumbnail, the Look button (Frutiger Aero, 2000s, 1990s, Cinema, VHS...). Photos go to ~/Pictures/Camera as JPEG. GStreamer v4l2; when the kernel gives no
 * camera (/dev/video*), it says so. */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>
#include <math.h>

#define C "ics-samsungcamera/"
static tw_video *cam; static char dev[64], why[300], last_photo[512];
static cairo_surface_t *thumb; static double flash;

static bool find_camera(void) {
	glob_t g; if (glob("/dev/video*", 0, NULL, &g)) return false;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		char p[300], name[120] = ""; snprintf(p, sizeof p, "/sys/class/video4linux/%s/name", strrchr(g.gl_pathv[i], '/') + 1);
		FILE *f = fopen(p, "r"); if (f) { if (!fgets(name, sizeof name, f)) name[0] = 0; fclose(f); }
		for (char *c = name; *c; c++) *c = tolower(*c);
		if (strstr(name, "codec") || strstr(name, "enc") || strstr(name, "dec") || strstr(name, "m2m") || strstr(name, "isp")) continue;
		snprintf(dev, sizeof dev, "%s", g.gl_pathv[i]); globfree(&g); return true;
	}
	globfree(&g); return false;
}
static void shoot(void) {
	cairo_surface_t *s = tw_video_snapshot(cam); if (!s) return;
	char d[512]; snprintf(d, sizeof d, "%s/Pictures", getenv("HOME")); mkdir(d, 0755); strcat(d, "/Camera"); mkdir(d, 0755);
	time_t n = time(NULL); struct tm t; localtime_r(&n, &t); char f[64]; strftime(f, sizeof f, "/%Y%m%d_%H%M%S.jpg", &t);
	snprintf(last_photo, sizeof last_photo, "%s%s", d, f);
	int look = atoi(tw_cfg("camera_look", "0"));
	if (look > 0) tw_look_apply(s, look);          /* 0.14: the chosen look goes into the photo */
	if (tw_save_jpeg(s, last_photo, 92)) {
		if (thumb) cairo_surface_destroy(thumb);
		thumb = tw_load(last_photo, 160, 160); flash = tw_now();
		const char *snd[] = { "/usr/local/share/goya/touchwiz/sounds/media_Shutter.ogg", "/usr/local/share/goya/touchwiz/sounds/media_camera_click.ogg" };
		for (int i = 0; i < 2; i++) if (!access(snd[i], R_OK)) { tw_play(snd[i], false); break; }
	} else tw_toast("Could not save the photo");
	cairo_surface_destroy(s);
}

static void frame(cairo_t *cr, int w, int h) {
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	double side = 144;
	if (!cam) {
		tw_pic_fit(cr, C "tw30_icon_camera", tw_r(0, h / 2.0 - 120, w, 96));
		tw_text(cr, why, tw_r(40, h / 2.0 - 10, w - 80, 120), 18, 0xdddddd, TW_CENTER | TW_WRAP);
		return;
	}
	/* the picture follows the screen: its own turn for portrait and landscape (the sensor is mounted for
	 * landscape); "Turn" and "Mirror" correct it once and are remembered per orientation */
	bool port = h > w;
	const char *kt = port ? "camera_turn_port" : "camera_turn_land", *km = port ? "camera_mirror_port" : "camera_mirror_land";
	int turn = atoi(tw_cfg(kt, port ? "1" : "0")); bool mir = tw_cfg(km, "0")[0] == '1';
	static int last_turn = -1, last_mir = -1;
	if (turn != last_turn || mir != last_mir) { tw_video_orient(cam, turn, mir); last_turn = turn; last_mir = mir; }
	tw_video_draw(cam, cr, tw_r(0, 0, w - side, h));
	int look = atoi(tw_cfg("camera_look", "0")) % TW_LOOKS;
	tw_look_preview(cr, tw_r(0, 0, w - side, h), look);
	if (tw_video_state(cam) == -1) tw_text(cr, tw_video_error(cam), tw_r(40, h / 2.0 - 40, w - side - 80, 80), 17, 0xdddddd, TW_CENTER | TW_WRAP);
	else if (!tw_video_started(cam)) tw_spinner(cr, (w - side) / 2, h / 2.0, 56);
	/* the right bar: mode (camera), shutter, last photo */
	tw_pic_fill(cr, C "camera_normal_opacity_r_bg", tw_r(w - side, 0, side, h));
	tw_rect sr = tw_r(w - side + (side - 108) / 2, h / 2.0 - 54, 108, 108);
	int id = tw_id("shutter", 0); bool held = tw_held(id, sr);
	tw_pic_fit(cr, held ? C "camera_mode_shutter_press" : C "camera_mode_shutter_normal", sr);
	tw_pic_fit(cr, C "camera_mode_shutter_icon", sr);
	if (tw_tap(id, sr)) shoot();
	{ tw_rect b1 = tw_r(w - side + 12, 14, side - 24, 40), b2 = tw_r(w - side + 12, 62, side - 24, 40);
	  if (tw_button(tw_id("turn", 0), cr, b1, "Turn")) { char v[4]; snprintf(v, sizeof v, "%d", (turn + 1) % 4); tw_cfg_set(kt, v); }
	  if (tw_button(tw_id("mirror", 0), cr, b2, "Mirror")) tw_cfg_set(km, mir ? "0" : "1");
	  /* 0.14 looks: Frutiger Aero, 2000s, 1990s, Cinema, VHS ... (the name shows on the picture) */
	  tw_rect b3 = tw_r(w - side + 12, h - 170, side - 24, 44);
	  if (tw_button(tw_id("look", 0), cr, b3, "Look")) { char v[4]; snprintf(v, sizeof v, "%d", (look + 1) % TW_LOOKS); tw_cfg_set("camera_look", v); }
	  if (look) { double tw_ = 260; cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_rectangle(cr, (w - side - tw_) / 2, h - 52, tw_, 36); cairo_fill(cr);
		tw_text(cr, tw_look_names[look], tw_r((w - side - tw_) / 2, h - 52, tw_, 36), 17, 0xffffff, TW_CENTER | TW_MIDDLE); } }
	tw_rect tr = tw_r(w - side + (side - 80) / 2, h - 110, 80, 80);
	if (thumb) {
		cairo_save(cr); cairo_rectangle(cr, tr.x, tr.y, tr.w, tr.h); cairo_clip(cr);
		double iw = cairo_image_surface_get_width(thumb), ih = cairo_image_surface_get_height(thumb), k = fmax(tr.w / iw, tr.h / ih);
		cairo_translate(cr, tr.x + (tr.w - iw * k) / 2, tr.y + (tr.h - ih * k) / 2); cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, thumb, 0, 0); cairo_paint(cr); cairo_restore(cr);
		if (tw_tap(tw_id("thumb", 0), tr)) { char *q = tw_shq(last_photo); char *c = tw_strdup_printf("xdg-open %s", q); tw_spawn(c); free(c); free(q); }
	} else tw_pic_fit(cr, C "camera_user_thumb", tr);
	tw_pic_fit(cr, C "tw30_icon_camera", tw_r(w - side + (side - 64) / 2, 30, 64, 64));
	if (flash && tw_now() - flash < 250) { cairo_set_source_rgba(cr, 1, 1, 1, 1 - (tw_now() - flash) / 250); cairo_rectangle(cr, 0, 0, w - side, h); cairo_fill(cr); tw_animate(); }
	tw_key k; while (tw_next_key(&k)) if (k.sym == ' ' || k.sym == 0xff0d) shoot();
	tw_toast_draw(cr);
}

int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-camera", "Camera")) return 1;
	if (!find_camera()) snprintf(why, sizeof why, "No camera found: the tablet's camera has no driver in this kernel.");
	else { char u[100]; snprintf(u, sizeof u, "v4l2://%s", dev); cam = tw_video_new(u, NULL); }
	tw_run(frame);
	if (cam) tw_video_free(cam);
	return 0;
}
