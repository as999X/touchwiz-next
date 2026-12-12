/* TabWizDE AllShare Play: show the tablet's screen, or one app, in any browser on the same Wi-Fi (TV, PC, phone), and
 * let that browser use the tablet (mouse / finger, the PC keyboard). The work is done inside the desktop (src/cast.c:
 * it reads the frames it draws, only while someone watches); this window only switches it on and off. */
#define _GNU_SOURCE
#include "tw.h"
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static struct { char mode[16], app[128], url[96], size[24]; bool app_open, app_visible, control, sharp, ok, standalone, input, capture, sound, clip; int viewers, fps_cap; double fps; } S;
static char app_name[200];
static bool pick_open, closed_open, quit_open, err_open, fps_open; static char err_msg[200];
static char ids[32][128], names[32][200]; static int napps;

static bool may_spawn; static double spawned, first_spawn;
/* one line to the desktop, the JSON state back */
static bool cmd(const char *c) {
	const char *rd = getenv("XDG_RUNTIME_DIR"); if (!rd) return false;
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (s < 0) return false;
	struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, "%s/goya-cast.sock", rd);
	struct timeval tv = { 2, 0 }; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(s, (struct sockaddr *)&a, sizeof a)) {
		/* not TabWizDE (Phosh, Sway...): the helper goya-castd does the sharing there */
		close(s); S.ok = false;
		if (may_spawn && (!spawned || tw_now() - spawned > 8000)) { if (!spawned) first_spawn = tw_now(); spawned = tw_now(); tw_spawn("goya-castd"); }
		return false;
	}
	char line[300]; int n = snprintf(line, sizeof line, "%s\n", c);
	if (write(s, line, n) != n) { close(s); return false; }
	char buf[1024]; size_t got = 0; ssize_t r;
	while (got < sizeof buf - 1 && (r = read(s, buf + got, sizeof buf - 1 - got)) > 0) got += r;
	close(s); buf[got] = 0;
	json_object *o = json_tokener_parse(buf); if (!o) { S.ok = false; return false; }
	json_object *v;
#define STR(k, d) if (json_object_object_get_ex(o, k, &v)) snprintf(d, sizeof d, "%s", json_object_get_string(v))
#define BOOL(k, d) if (json_object_object_get_ex(o, k, &v)) d = json_object_get_boolean(v)
	STR("mode", S.mode); STR("app", S.app); STR("url", S.url); STR("size", S.size);
	BOOL("app_open", S.app_open); BOOL("app_visible", S.app_visible); BOOL("control", S.control); BOOL("sharp", S.sharp);
	S.standalone = false; S.input = S.capture = true; BOOL("standalone", S.standalone); S.sound = S.clip = false; BOOL("sound", S.sound); BOOL("clip", S.clip); BOOL("input", S.input); BOOL("capture", S.capture);
	if (json_object_object_get_ex(o, "viewers", &v)) S.viewers = json_object_get_int(v);
	if (json_object_object_get_ex(o, "fps", &v)) S.fps = json_object_get_double(v);
	if (json_object_object_get_ex(o, "fps_cap", &v)) S.fps_cap = json_object_get_int(v);
	json_object_put(o); S.ok = true; return true;
}
/* the second desktop (goya-allshare-desktop): its own control socket in $XDG_RUNTIME_DIR/allshare2 */
static struct { bool on; char url[96]; int viewers; double t; } SD;
static bool pick_env_open, low_mem_open; static char env_ids[16][64], env_names[16][96]; static int nenv, env_pick = -1;
static void sd_poll(void) {
	const char *rd = getenv("XDG_RUNTIME_DIR"); SD.on = false; if (!rd) return;
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (s < 0) return;
	struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, "%s/allshare2/goya-cast.sock", rd);
	struct timeval tv = { 1, 0 }; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(s, (struct sockaddr *)&a, sizeof a) || write(s, "status\n", 7) != 7) { close(s); return; }
	char buf[1024]; size_t got = 0; ssize_t r; while (got < sizeof buf - 1 && (r = read(s, buf + got, sizeof buf - 1 - got)) > 0) got += r;
	close(s); buf[got] = 0;
	json_object *o = json_tokener_parse(buf), *v; if (!o) return;
	if (json_object_object_get_ex(o, "url", &v)) snprintf(SD.url, sizeof SD.url, "%s", json_object_get_string(v));
	if (json_object_object_get_ex(o, "viewers", &v)) SD.viewers = json_object_get_int(v);
	json_object_put(o); SD.on = true;
}
static void env_load(void) {
	nenv = 0; FILE *f = popen("goya-allshare-desktop list 2>/dev/null", "r"); if (!f) return;
	char l[200];
	while (nenv < 16 && fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; char *b = strchr(l, '|'); if (!b) continue; *b++ = 0;
		snprintf(env_ids[nenv], sizeof env_ids[0], "%s", l); snprintf(env_names[nenv], sizeof env_names[0], "%s", b); nenv++; }
	pclose(f);
}
static long mem_avail_mb(void) {
	FILE *f = fopen("/proc/meminfo", "r"); char l[128]; long kb = -1;
	if (f) { while (fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld kB", &kb) == 1) break; fclose(f); }
	return kb < 0 ? -1 : kb / 1024;
}
static void sd_start(int i) {
	char *q = tw_shq(env_ids[i]), *c = tw_strdup_printf("goya-allshare-desktop start %s", q);
	tw_spawn(c); free(c); free(q); tw_toast("Starting the second desktop...");
}
static bool sharing(void) { return S.ok && strcmp(S.mode, "off"); }
/* the open apps: the desktop's list ($XDG_RUNTIME_DIR/goya-views) */
static void load_apps(void) {
	napps = 0; const char *rd = getenv("XDG_RUNTIME_DIR"); if (!rd) return;
	char p[300]; snprintf(p, sizeof p, "%s/goya-views", rd);
	FILE *f = fopen(p, "r"); if (!f) return;
	char line[600];
	while (napps < 32 && fgets(line, sizeof line, f)) {
		char *id = strtok(line, "\t"), *nm = strtok(NULL, "\t");
		if (!id || !nm || !strcmp(id, "goya-allshare")) continue;
		snprintf(ids[napps], sizeof ids[napps], "%s", id); snprintf(names[napps], sizeof names[napps], "%s", nm); napps++;
	}
	fclose(f);
}
static const char *name_of(const char *id) { load_apps(); for (int i = 0; i < napps; i++) if (!strcmp(ids[i], id)) return names[i]; return app_name[0] ? app_name : id; }
static void share(const char *what, const char *nm) {
	if (!cmd(what)) { snprintf(err_msg, sizeof err_msg, "The desktop does not answer. Restart the tablet (it needs TouchWiz Next 0.12)."); err_open = true; return; }
	if (!sharing()) { snprintf(err_msg, sizeof err_msg, "Could not open a port (8080 to 8089 are busy)."); err_open = true; return; }
	snprintf(app_name, sizeof app_name, "%s", nm ? nm : "");
	char *c = tw_strdup_printf("notify-send -a 'AllShare Play' -i /usr/local/share/goya/touchwiz/ics-allsharemediaserver/stat_sys_allshare.png 'AllShare Play' 'Sharing on %s'", S.url);
	tw_spawn(c); free(c);
}
static void poll_state(void *u) {
	(void)u; bool was_app = !strcmp(S.mode, "app");
	cmd("status"); sd_poll();
	if (was_app && !strcmp(S.mode, "app") && !S.app_open && !closed_open) { cmd("stop"); closed_open = true; }
	tw_redraw();
}

static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	tw_actionbar(cr, "app-icons/goya-allshare", "AllShare Play", false);
	static double content_h = 900;
	double off = tw_scroll_begin(cr, tw_id("page", 0), tw_r(0, TW_AB_H, w, h - TW_AB_H), content_h);
	double x = 24, y = TW_AB_H + 20 - off, cw = w - 48;
	tw_rect card = tw_r(x, y, cw, 180);
	if (!tw_9(cr, "ics-framework/panel_bg_holo_light", card)) { tw_fill_rect(cr, card, 0xffffff); }
	double cx = x + 24, ty = y + 18;
	if (!S.ok && spawned && tw_now() - first_spawn > 6000)
		tw_text(cr, "AllShare Play cannot start on this desktop: it needs a desktop that lets apps take pictures of the screen (TouchWiz Next, Phosh, Sway).", tw_r(cx, ty, cw - 48, 60), 18, 0x222222, TW_WRAP);
	else if (!S.ok) tw_text(cr, "Starting...", tw_r(cx, ty, cw - 48, 30), 18, 0x222222, 0);
	else if (S.standalone && !S.capture)
		tw_text(cr, "This desktop does not let apps take pictures of the screen, so it cannot be shared here. Use TouchWiz Next or Phosh.", tw_r(cx, ty, cw - 48, 60), 18, 0x222222, TW_WRAP);
	else if (!sharing()) {
		tw_text(cr, "Not sharing. Choose what to show on the TV or the PC.", tw_r(cx, ty, cw - 48, 30), 18, 0x222222, TW_WRAP);
		tw_text(cr, "The TV or PC and this tablet must be on the same Wi-Fi network. Any browser works.", tw_r(cx, ty + 44, cw - 48, 60), 14, 0x6d6d6d, TW_WRAP);
	} else {
		char t[400];
		if (!strcmp(S.mode, "screen")) snprintf(t, sizeof t, "Sharing the whole screen");
		else snprintf(t, sizeof t, "Sharing \"%s\"%s", name_of(S.app), S.app_visible ? "" : " (behind other apps: the last picture stays)");
		tw_text(cr, t, tw_r(cx, ty, cw - 48, 26), 18, 0x222222, 0);
		tw_text(cr, S.url, tw_r(cx, ty + 30, cw - 48, 48), 32, 0x33b5e5, TW_MIDDLE);
		if (S.viewers) snprintf(t, sizeof t, "%d watching  -  %.0f pictures a second  -  %s", S.viewers, S.fps, S.size);
		else snprintf(t, sizeof t, "Waiting for a TV or a PC: open the address above in its browser.");
		tw_text(cr, t, tw_r(cx, ty + 84, cw - 48, 22), 14, S.viewers ? 0x2e7d32 : 0x6d6d6d, 0);
		tw_text(cr, S.standalone && !S.input ? "The TV or PC can only watch: this account may not add a touch screen (/dev/uinput). Log out and in once after installing TabWizDE."
			: "The picture is sent only while someone watches, and only when it changes.", tw_r(cx, ty + 110, cw - 48, 40), 13, S.standalone && !S.input ? 0xc62828 : 0x8a8a8a, TW_WRAP);
	}
	y += 196;
	/* the buttons */
	double bw = fmin(280, (cw - 20) / 3), bx = x;
	if (tw_button(tw_id("screen", 0), cr, tw_r(bx, y, bw, 52), "Share whole screen")) share("screen", NULL);
	if (!S.standalone && tw_button(tw_id("app", 0), cr, tw_r(bx + bw + 10, y, bw, 52), "Share an app")) { load_apps(); if (napps) pick_open = true; else { snprintf(err_msg, sizeof err_msg, "No app is open. Open the app you want to show first, then come back here."); err_open = true; } }
	if (sharing() && tw_button(tw_id("stop", 0), cr, tw_r(bx + (S.standalone ? 1 : 2) * (bw + 10), y, bw, 52), "Stop sharing")) cmd("stop");
	y += 72;
	/* settings */
	struct { const char *t, *s; bool *v; const char *c; } rows[4] = {
		{ "Let the TV or PC use the tablet", "Mouse or finger on the picture, and the PC keyboard types on the tablet", &S.control, "control" },
		{ "Sound on the TV or PC only", "While sharing, the tablet is silent and the TV or PC plays the sound (click the picture once)", &S.sound, "sound" },
		{ "Share the clipboard", S.standalone ? "Not on this desktop (it does not let apps read the clipboard)" : "Ctrl+C on the PC copies from the tablet, Ctrl+V pastes the PC's text on the tablet", &S.clip, "clip" },
		{ "Sharper picture", "Bigger and clearer; the tablet works harder", &S.sharp, "sharp" } };
	for (int i = 0; i < 4; i++) {
		if (i == 2 && S.standalone) { tw_text(cr, rows[i].t, tw_r(x + 16, y + 10, cw - 140, 26), 17, 0x9a9a9a, 0); tw_text(cr, rows[i].s, tw_r(x + 16, y + 36, cw - 40, 22), 13, 0x9a9a9a, 0); y += 68; continue; }
		tw_rect r = tw_r(x, y, cw, 68);
		bool v = *rows[i].v;
		if (tw_row(tw_id("set", i), cr, r)) v = !v;
		tw_text(cr, rows[i].t, tw_r(x + 16, y + 10, cw - 140, 26), 17, 0x222222, 0);
		tw_text(cr, rows[i].s, tw_r(x + 16, y + 36, cw - 140, 22), 13, 0x6d6d6d, 0);
		bool sw = v; tw_switch(tw_id("sw", i), cr, tw_r(x + cw - 110, y + 16, 100, 36), &sw); if (sw != *rows[i].v) v = sw;
		if (v != *rows[i].v) { char c[40]; snprintf(c, sizeof c, "%s %d", rows[i].c, v ? 1 : 0); cmd(c); }
		y += 68;
	}
	/* smoothness: the most pictures a second */
	{
		tw_rect r = tw_r(x, y, cw, 68);
		if (tw_row(tw_id("fpsrow", 0), cr, r)) fps_open = true;
		tw_text(cr, "Smoothness", tw_r(x + 16, y + 10, cw - 140, 26), 17, 0x222222, 0);
		char t[120]; snprintf(t, sizeof t, "Up to %d pictures a second. Only the parts that change are sent.", S.fps_cap ? S.fps_cap : 60);
		tw_text(cr, t, tw_r(x + 16, y + 36, cw - 40, 22), 13, 0x6d6d6d, 0);
		y += 68;
	}
	/* the second desktop */
	y += 16;
	tw_text(cr, "SECOND DESKTOP FOR THE TV OR PC", tw_r(x + 4, y, cw, 22), 13, 0x33b5e5, 0); y += 24;
	tw_fill_rect(cr, tw_r(x, y, cw, 2), 0x33b5e5); y += 10;
	if (SD.on) {
		tw_text(cr, SD.url, tw_r(x + 16, y, cw - 32, 40), 26, 0x33b5e5, TW_MIDDLE); y += 42;
		char t[200]; snprintf(t, sizeof t, "A desktop of its own, 1280 x 720, with its own apps and sound. %s", SD.viewers ? "Someone is using it." : "Open the address on the TV or PC.");
		tw_text(cr, t, tw_r(x + 16, y, cw - 32, 40), 14, 0x6d6d6d, TW_WRAP); y += 46;
		if (tw_button(tw_id("sdstop", 0), cr, tw_r(x, y, fmin(280, cw), 52), "Stop the second desktop")) { tw_spawn("goya-allshare-desktop stop"); SD.on = false; }
		y += 64;
	} else {
		tw_text(cr, "The TV or PC gets a desktop of its own (1280 x 720) while the tablet goes on as before. Choose TouchWiz Next or another installed desktop.", tw_r(x + 16, y, cw - 32, 44), 14, 0x6d6d6d, TW_WRAP); y += 50;
		if (tw_button(tw_id("sdstart", 0), cr, tw_r(x, y, fmin(280, cw), 52), "Start a second desktop")) { env_load(); if (nenv) pick_env_open = true; }
		y += 64;
	}
	content_h = y + off - TW_AB_H + 10;
	tw_scroll_end(cr);
	if (pick_env_open) {
		const char *n[16]; for (int i = 0; i < nenv; i++) n[i] = env_names[i];
		int c = tw_dialog_list(cr, &pick_env_open, "Second desktop", n, nenv, -3);
		if (c >= 0) { long mb = mem_avail_mb(); env_pick = c; if (mb >= 0 && mb < atoi(tw_cfg("ram_warn_mb", "300"))) low_mem_open = true; else sd_start(c); }
	}
	if (low_mem_open) {
		char m[300]; snprintf(m, sizeof m, "Only %ld MB of memory is free. A second desktop needs about 80 MB (more with another desktop and apps); the tablet may get slow.", mem_avail_mb());
		const char *b[] = { "Start anyway", "Cancel" };
		int c = tw_dialog(cr, &low_mem_open, "Low memory", m, b, 2);
		if (c == 0 && env_pick >= 0) sd_start(env_pick);
	}
	if (fps_open) {
		const char *it[] = { "60 a second (smoothest)", "30 a second", "20 a second (lightest)" }; int vals[] = { 60, 30, 20 }, sel = S.fps_cap <= 20 ? 2 : S.fps_cap <= 30 ? 1 : 0;
		int c = tw_dialog_list(cr, &fps_open, "Smoothness", it, 3, sel);
		if (c >= 0) { char cm[20]; snprintf(cm, sizeof cm, "fps %d", vals[c]); cmd(cm); }
	}
	/* dialogs */
	if (pick_open) {
		const char *n[32]; for (int i = 0; i < napps; i++) n[i] = names[i];
		int c = tw_dialog_list(cr, &pick_open, "Share an app", n, napps, -3);
		if (c >= 0) { char cm[200]; snprintf(cm, sizeof cm, "app %s", ids[c]); share(cm, names[c]); }
	}
	if (closed_open) {
		char m[300]; snprintf(m, sizeof m, "\"%s\" was closed. What should the TV show now?", app_name[0] ? app_name : "The app");
		const char *b[] = { "Stop sharing", "Another app", "Whole screen" };
		int c = tw_dialog(cr, &closed_open, "AllShare Play", m, b, 3);
		if (c == 1) { load_apps(); if (napps) pick_open = true; } else if (c == 2) share("screen", NULL);
	}
	if (quit_open) {
		char m[300]; snprintf(m, sizeof m, "The TV is showing %s. Sharing goes on after this window closes.", !strcmp(S.mode, "screen") ? "your screen" : "an app");
		const char *b[] = { "Stop sharing", "Keep sharing" };
		int c = tw_dialog(cr, &quit_open, "Close AllShare Play", m, b, 2);
		if (c == 0) { cmd("stop"); tw_quit(); } else if (c == 1) tw_quit();
	}
	const char *ok[] = { "OK" };
	tw_dialog(cr, &err_open, "AllShare Play", err_msg, ok, 1);
	tw_toast_draw(cr);
}
static bool ask_close(void) { if (sharing()) { quit_open = true; tw_redraw(); return false; } return true; }
static bool on_back(void) {
	if (pick_open || closed_open || quit_open || err_open || fps_open || pick_env_open || low_mem_open) { pick_open = closed_open = quit_open = err_open = fps_open = pick_env_open = low_mem_open = false; return true; }
	if (sharing()) { quit_open = true; return true; }
	return false;
}
int main(int argc, char **argv) {
	if (argc > 1 && !strcmp(argv[1], "--status")) { if (!cmd("status")) { puts("the desktop does not answer"); return 1; } printf("%s %s %s viewers %d fps %.1f\n", S.mode, S.app, S.url, S.viewers, S.fps); return 0; }
	if (!tw_init(argc, argv, "goya-allshare", "AllShare Play")) return 1;
	tw_set_dark(false);
	tw_on_back(on_back); tw_on_close(ask_close);
	may_spawn = true; cmd("status");
	tw_timer(1000, true, poll_state, NULL);
	tw_run(frame);
	return 0;
}
