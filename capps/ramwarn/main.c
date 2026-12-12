/* goya-ramwarn ID PID MB NAME — "this app uses a lot of memory": close it or keep it, with "Don't ask again for this
 * app". Opened by the desktop as a pop-up when an app goes over the limit (Settings > Memory). */
#define _GNU_SOURCE
#include "tw.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char id[200], name[200]; static int pid, mb; static bool never;
static void skip_app(void) {
	char l[4096]; snprintf(l, sizeof l, "%s", tw_cfg("ram_warn_skip", ""));
	char look[4200]; snprintf(look, sizeof look, ";%s;", l); char me[220]; snprintf(me, sizeof me, ";%s;", id);
	if (strstr(look, me)) return;
	char out[4400]; snprintf(out, sizeof out, "%s%s%s", l, l[0] ? ";" : "", id); tw_cfg_set("ram_warn_skip", out);
}
static void done(bool close_it) {
	if (never) skip_app();
	if (close_it && pid > 1) { kill(pid, SIGTERM); usleep(300000); }
	exit(0);
}
/* alpha5: the app goes on at a lower resolution (75 %, then 50 %); the desktop changes it at once, no restart */
static int cur_res(void) {   /* this app's resolution now, in % */
	const char *l = tw_cfg("lowres_apps", ""); size_t n = strlen(id);
	for (const char *p = l; (p = strstr(p, id)); p += n) if ((p == l || p[-1] == ';') && p[n] == '=') return atoi(p + n + 1);
	return 100;
}
static void lower_res(void) {
	int to = cur_res() > 75 ? 75 : 50;
	char buf[4400], out[4400] = ""; snprintf(buf, sizeof buf, "%s", tw_cfg("lowres_apps", "")); size_t n = strlen(id);
	for (char *t = strtok(buf, ";"); t; t = strtok(NULL, ";")) {
		if (!strncmp(t, id, n) && t[n] == '=') continue;
		size_t o = strlen(out); snprintf(out + o, sizeof out - o, "%s%s", o ? ";" : "", t);
	}
	size_t o = strlen(out); snprintf(out + o, sizeof out - o, "%s%s=%d", o ? ";" : "", id, to);
	tw_cfg_set("lowres_apps", out);
	if (never) skip_app();
	exit(0);
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0x282828);
	double x = 22, y = 18, tw_ = w - 44;
	tw_pic_fit(cr, "ics-framework/ic_dialog_alert_holo_dark", tw_r(x, y, 32, 32));
	char t[300]; snprintf(t, sizeof t, "%s uses a lot of memory", name);
	tw_text(cr, t, tw_r(x + 44, y, tw_ - 44, 32), 19, 0x33b5e5, TW_MIDDLE); y += 44;
	tw_fill_rect(cr, tw_r(0, y, w, 2), 0x33b5e5); y += 16;
	char m[400]; snprintf(m, sizeof m, "%s is using %d MB of memory. The tablet has little memory, so other apps and the desktop may become slow. Close it?", name, mb);
	double mh = tw_text_h(m, tw_, 15.5, TW_WRAP); tw_text(cr, m, tw_r(x, y, tw_, mh + 4), 15.5, 0xe0e0e0, TW_WRAP); y += mh + 14;
	tw_check(tw_id("never", 0), cr, tw_r(x - 6, y - 4, 44, 44), &never);
	if (tw_tap(tw_id("nevert", 0), tw_r(x + 40, y, tw_ - 40, 36))) never = !never;
	tw_text(cr, "Don't ask again for this app", tw_r(x + 40, y, tw_ - 40, 36), 15.5, 0xffffff, TW_MIDDLE); y += 46;
	const char *lr = "Lower resolution: the app draws fewer pixels, so it needs less memory and work. Everything in it looks bigger and a little softer.";
	double lh = tw_text_h(lr, tw_, 13.5, TW_WRAP); tw_text(cr, lr, tw_r(x, y, tw_, lh + 4), 13.5, 0xc8c8c8, TW_WRAP); y += lh + 12;
	const char *note = "You can turn these messages off in Settings > Memory, and change the resolution in Settings > Display > Lower resolution.";
	double nh = tw_text_h(note, tw_, 12.5, TW_WRAP); tw_text(cr, note, tw_r(x, y, tw_, nh + 4), 12.5, 0x9a9a9a, TW_WRAP);
	double by = h - 56;
	tw_fill_rect(cr, tw_r(0, by - 1, w, 1), 0x444444);
	int res = cur_res(); bool can_lower = res > 50;   /* at 50 % there is nothing lower to offer */
	double bw = can_lower ? (w - 32) / 3.0 : (w - 24) / 2.0;
	if (tw_button(tw_id("keep", 0), cr, tw_r(8, by + 4, bw, 46), "Keep it")) done(false);
	if (can_lower && tw_button(tw_id("lowr", 0), cr, tw_r(16 + bw, by + 4, bw, 46), res > 75 ? "Lower resolution" : "Lower to 50 %")) lower_res();
	if (tw_button(tw_id("close", 0), cr, tw_r(can_lower ? 24 + 2 * bw : 16 + bw, by + 4, bw, 46), "Close it")) done(true);
}
static bool on_back(void) { done(false); return true; }
/* alpha5: the app was closed another way (recent apps, its own X): this question has no more reason to stay */
static void watch_app(void *ud) { (void)ud; if (pid > 1 && kill(pid, 0) != 0 && errno == ESRCH) exit(0); }
int main(int argc, char **argv) {
	if (argc < 5) { fprintf(stderr, "usage: goya-ramwarn ID PID MB NAME\n"); return 2; }
	snprintf(id, sizeof id, "%s", argv[1]); pid = atoi(argv[2]); mb = atoi(argv[3]); snprintf(name, sizeof name, "%s", argv[4]);
	if (!tw_init(argc, argv, "goya-ramwarn", "Memory")) return 1;
	tw_on_back(on_back);
	tw_timer(700, true, watch_app, NULL);
	tw_run(frame);
	return 0;
}
