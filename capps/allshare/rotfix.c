/* goya-rotfix: upright portrait on Phosh.
 * Phosh's rotate button turns a phone's portrait screen to landscape with 270 degrees. This tablet's screen is
 * landscape, so Phosh's "portrait" (270) shows the picture upside down; upright portrait here is 90 (as in
 * TabWizDE). This watches the screen settings (wlr-output-management, no polling) and turns 270 into 90.
 * Phosh also turns the screen to its "portrait" (transform normal, which is landscape here) while it is locked: the
 * last orientation chosen while unlocked is put back during the lock (org.gnome.ScreenSaver ActiveChanged, read
 * from dbus-monitor).
 * Started in Phosh sessions only (/etc/xdg/autostart/goya-rotfix.desktop). */
#include <poll.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include "wlr-output-management-unstable-v1-client-protocol.h"

#define MAXH 8
static struct zwlr_output_manager_v1 *mgr;
static struct { struct zwlr_output_head_v1 *h; int tf; bool on; } H[MAXH]; static int nh;

static int find(struct zwlr_output_head_v1 *h) { for (int i = 0; i < nh; i++) if (H[i].h == h) return i; return -1; }
static void h_name(void *d, struct zwlr_output_head_v1 *h, const char *n) {}
static void h_desc(void *d, struct zwlr_output_head_v1 *h, const char *n) {}
static void h_phys(void *d, struct zwlr_output_head_v1 *h, int32_t w, int32_t hh) {}
static void h_mode(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) {}
static void h_enabled(void *d, struct zwlr_output_head_v1 *h, int32_t e) { int i = find(h); if (i >= 0) H[i].on = e; }
static void h_cur(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) {}
static void h_pos(void *d, struct zwlr_output_head_v1 *h, int32_t x, int32_t y) {}
static void h_tf(void *d, struct zwlr_output_head_v1 *h, int32_t t) { int i = find(h); if (i >= 0) H[i].tf = t; }
static void h_scale(void *d, struct zwlr_output_head_v1 *h, wl_fixed_t s) {}
static void h_fin(void *d, struct zwlr_output_head_v1 *h) {
	int i = find(h); if (i < 0) return;
	zwlr_output_head_v1_destroy(h); H[i] = H[--nh];
}
static void h_str(void *d, struct zwlr_output_head_v1 *h, const char *s) {}
static const struct zwlr_output_head_v1_listener head_l = { h_name, h_desc, h_phys, h_mode, h_enabled, h_cur, h_pos, h_tf, h_scale, h_fin, h_str, h_str, h_str, NULL };

static void c_ok(void *d, struct zwlr_output_configuration_v1 *c) { zwlr_output_configuration_v1_destroy(c); }
static const struct zwlr_output_configuration_v1_listener conf_l = { c_ok, c_ok, c_ok };

static void m_head(void *d, struct zwlr_output_manager_v1 *m, struct zwlr_output_head_v1 *h) {
	if (nh >= MAXH) return;
	H[nh].h = h; H[nh].tf = 0; H[nh].on = false; nh++;
	zwlr_output_head_v1_add_listener(h, &head_l, NULL);
}
static bool locked; static int want = -1, fights; static uint32_t last_serial;
static int target(int tf) {   /* the transform this head should have */
	if (tf == WL_OUTPUT_TRANSFORM_270) return WL_OUTPUT_TRANSFORM_90;
	if (locked && want == WL_OUTPUT_TRANSFORM_90 && tf == WL_OUTPUT_TRANSFORM_NORMAL && fights < 4) return WL_OUTPUT_TRANSFORM_90;
	return tf;
}
static void apply(struct zwlr_output_manager_v1 *m, uint32_t serial) {
	bool any = false;
	for (int i = 0; i < nh; i++) if (H[i].on && target(H[i].tf) != H[i].tf) any = true;
	if (!any) { if (!locked) for (int i = 0; i < nh; i++) if (H[i].on) { want = H[i].tf; fights = 0; } return; }
	if (locked) fights++;
	struct zwlr_output_configuration_v1 *c = zwlr_output_manager_v1_create_configuration(m, serial);
	zwlr_output_configuration_v1_add_listener(c, &conf_l, NULL);
	for (int i = 0; i < nh; i++) {
		if (!H[i].on) { zwlr_output_configuration_v1_disable_head(c, H[i].h); continue; }
		struct zwlr_output_configuration_head_v1 *ch = zwlr_output_configuration_v1_enable_head(c, H[i].h);
		if (target(H[i].tf) != H[i].tf) zwlr_output_configuration_head_v1_set_transform(ch, target(H[i].tf));
	}
	zwlr_output_configuration_v1_apply(c);
}
static void m_done(void *d, struct zwlr_output_manager_v1 *m, uint32_t serial) { last_serial = serial; apply(m, serial); }
static void m_fin(void *d, struct zwlr_output_manager_v1 *m) { exit(0); }
static const struct zwlr_output_manager_v1_listener mgr_l = { m_head, m_done, m_fin };

static void reg_add(void *d, struct wl_registry *r, uint32_t name, const char *ifc, uint32_t ver) {
	if (!strcmp(ifc, "zwlr_output_manager_v1")) { mgr = wl_registry_bind(r, name, &zwlr_output_manager_v1_interface, ver < 2 ? ver : 2); zwlr_output_manager_v1_add_listener(mgr, &mgr_l, NULL); }
}
static void reg_rm(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { reg_add, reg_rm };

int main(void) {
	struct wl_display *dpy = wl_display_connect(NULL); if (!dpy) return 1;
	wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!mgr) { fprintf(stderr, "goya-rotfix: no wlr-output-management\n"); return 1; }
	/* the lock: dbus-monitor prints "boolean true/false" for every ActiveChanged */
	int pf[2] = { -1, -1 }; FILE *mon = NULL;
	if (pipe(pf) == 0 && fork() == 0) {
		dup2(pf[1], 1); close(pf[0]); close(pf[1]);
		execlp("dbus-monitor", "dbus-monitor", "--session", "type='signal',interface='org.gnome.ScreenSaver',member='ActiveChanged'", (char *)NULL);
		_exit(1);
	}
	if (pf[1] >= 0) { close(pf[1]); mon = fdopen(pf[0], "r"); }
	for (;;) {
		while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
		wl_display_flush(dpy);
		struct pollfd p[2] = { { wl_display_get_fd(dpy), POLLIN, 0 }, { mon ? fileno(mon) : -1, POLLIN, 0 } };
		if (poll(p, mon ? 2 : 1, -1) < 0) { wl_display_cancel_read(dpy); continue; }
		if (p[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) return 0; } else wl_display_cancel_read(dpy);
		if (wl_display_dispatch_pending(dpy) < 0) return 0;
		if (mon && (p[1].revents & (POLLIN | POLLHUP))) {
			char l[256];
			if (!fgets(l, sizeof l, mon)) { fclose(mon); mon = NULL; continue; }
			if (strstr(l, "boolean true")) { locked = true; fights = 0; if (mgr && last_serial) apply(mgr, last_serial); }
			else if (strstr(l, "boolean false")) locked = false;
			wl_display_flush(dpy);
		}
	}
	return 0;
}
