/* goya-setup — the first-boot setup screen of TouchWiz Next, drawn with the Samsung Setup Wizard pictures of the
 * user's P3110 firmware (background, buttons, fields, the Samsung GALAXY logo), sizes from its sw600dp layouts.
 * A Windows XP-style welcome (the picture comes up, the logo grows in, "Welcome" slides in) with Samsung's
 * "Over the horizon" (a speaker button stops it on every page), then pages that fade and slide like XP's setup:
 * language (Start), Wi-Fi (Skip / Next), time zone, desktops, then "Device is set up and ready to use" (Finish).
 * Runs once, before the login screen: greetd's initial_session starts TabWizDE in setup mode (tabwiz-firstboot) as
 * the user goya; the root steps go through tabwiz-setup-helper (sudo, allowed only while the first-boot flag exists).
 * TabWizDE is always installed; Phosh and Lomiri are suggested; the other desktops are offered with a warning. */
#define _GNU_SOURCE
#include "tw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SW "ics-secsetupwizard/"
#define HELPER "sudo -n /usr/local/sbin/tabwiz-setup-helper"
enum { P_LANG, P_WIFI, P_TZ, P_DESK, P_INST, P_DONE };
static int page = P_LANG, pending = -1, tdir = 1;

/* ------------------------------------------------------------------ languages */
static const char *LANG_NAME[] = { "English (United Kingdom)", "English (United States)", "العربية", "Magyar", "Deutsch",
	"Français", "Español", "Italiano", "Türkçe", "Русский", "Português", "中文 (简体)" };
static const char *LANG_CODE[] = { "en_GB.UTF-8", "en_US.UTF-8", "ar_IQ.UTF-8", "hu_HU.UTF-8", "de_DE.UTF-8",
	"fr_FR.UTF-8", "es_ES.UTF-8", "it_IT.UTF-8", "tr_TR.UTF-8", "ru_RU.UTF-8", "pt_PT.UTF-8", "zh_CN.UTF-8" };
#define NLANG (int)(sizeof LANG_NAME / sizeof *LANG_NAME)
static int lang; static bool lang_open;

/* ------------------------------------------------------------------ shell jobs in a thread */
typedef struct { char *cmd, *out; void (*done)(char *); } job;
static void job_work(void *d) { job *j = d; j->out = tw_sh_out("%s", j->cmd); }
static void job_done(void *d) { job *j = d; if (j->done) j->done(j->out ? j->out : strdup("")); else free(j->out); free(j->cmd); free(j); tw_redraw(); }
static void run(const char *cmd, void (*done)(char *)) { job *j = calloc(1, sizeof *j); j->cmd = strdup(cmd); j->done = done; tw_thread(job_work, job_done, j); }

/* ------------------------------------------------------------------ Wi-Fi (NetworkManager) */
typedef struct { char ssid[100]; int sig; bool sec, used; } net;
static net NETS[40]; static int nnets; static bool scanning, connecting, online_now; static char wifi_msg[200];
static bool pw_open, pw_show; static char pw[128]; static int pw_net = -1;
static void scan_done(char *o) {
	nnets = 0; online_now = false;
	for (char *l = strtok(o, "\n"); l && nnets < 40; l = strtok(NULL, "\n")) {
		char f[4][120] = { "" }; int fi = 0, k = 0;   /* IN-USE:SSID:SIGNAL:SECURITY, '\:' inside the name */
		for (char *c = l; *c && fi < 4; c++) { if (*c == '\\' && c[1]) { if (k < 119) f[fi][k++] = *++c; continue; } if (*c == ':') { f[fi][k] = 0; fi++; k = 0; continue; } if (k < 119) f[fi][k++] = *c; }
		if (fi < 4) f[fi][k] = 0;
		if (!f[1][0]) continue;
		int i; for (i = 0; i < nnets; i++) if (!strcmp(NETS[i].ssid, f[1])) break;
		if (i < nnets && NETS[i].sig >= atoi(f[2])) continue;
		if (i == nnets) nnets++;
		snprintf(NETS[i].ssid, sizeof NETS[i].ssid, "%s", f[1]); NETS[i].sig = atoi(f[2]);
		NETS[i].sec = f[3][0] && strcmp(f[3], "--"); NETS[i].used = f[0][0] == '*'; if (NETS[i].used) online_now = true;
	}
	scanning = false; free(o);
}
static void scan(void) { if (scanning) return; scanning = true; run("nmcli radio wifi on 2>/dev/null; nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list --rescan yes 2>/dev/null", scan_done); }
static void conn_done(char *o) {
	connecting = false;
	if (strstr(o, "rror")) { o[strcspn(o, "\n")] = 0; snprintf(wifi_msg, sizeof wifi_msg, "%s", o); } else wifi_msg[0] = 0;
	free(o); scan();
}
static void connect_net(int i, const char *pass) {
	char *s = tw_shq(NETS[i].ssid), *p = tw_shq(pass ? pass : "");
	char *c = pass && *pass ? tw_strdup_printf("nmcli dev wifi connect %s password %s 2>&1", s, p) : tw_strdup_printf("nmcli dev wifi connect %s 2>&1", s);
	connecting = true; snprintf(wifi_msg, sizeof wifi_msg, "Connecting to %s...", NETS[i].ssid);
	run(c, conn_done); free(c); free(s); free(p);
}

/* ------------------------------------------------------------------ time zones */
static char *TZ[700]; static int ntz, tz_sel = -1; static char tz_filter[64];
static void tz_done(char *o) {
	char cur[80] = ""; FILE *f = popen("timedatectl show -p Timezone --value 2>/dev/null", "r"); if (f) { if (fgets(cur, sizeof cur, f)) cur[strcspn(cur, "\n")] = 0; pclose(f); }
	for (char *l = strtok(o, "\n"); l && ntz < 700; l = strtok(NULL, "\n")) { if (!strcmp(l, cur)) tz_sel = ntz; TZ[ntz++] = strdup(l); }
	free(o);
}

/* ------------------------------------------------------------------ desktops */
typedef struct { char name[24], note[200]; bool rec, mob, on, have; } desk;
static desk D[16]; static int nd;
static bool session_exists(const char *n) {
	const char *pat[][2] = { { "phosh", "/usr/share/wayland-sessions/phosh.desktop" }, { "lomiri", "/usr/share/wayland-sessions/lomiri.desktop" },
		{ "xfce", "/usr/share/xsessions/xfce.desktop" }, { "cinnamon", "/usr/share/xsessions/cinnamon.desktop" },
		{ "kde", "/usr/share/wayland-sessions/plasma.desktop" }, { "lxqt", "/usr/share/xsessions/lxqt.desktop" },
		{ "lxde", "/usr/share/xsessions/LXDE.desktop" }, { "mate", "/usr/share/xsessions/mate.desktop" }, { "gnome", "/usr/share/wayland-sessions/gnome.desktop" },
		{ "plasma-mobile", "/usr/share/doc/plasma-mobile-core" }, { "sxmo", "/usr/share/doc/sxmo-utils" } };
	for (size_t i = 0; i < sizeof pat / sizeof *pat; i++) if (!strcmp(n, pat[i][0])) return access(pat[i][1], F_OK) == 0;
	return false;
}
static void desk_load(void) {
	FILE *f = popen("/usr/local/sbin/tabwiz-desktops list 2>/dev/null", "r"); char l[400];
	while (f && nd < 16 && fgets(l, sizeof l, f)) {
		l[strcspn(l, "\n")] = 0; char *a = strtok(l, "|"), *b = strtok(NULL, "|"), *c = strtok(NULL, "|");
		if (!a || !b) continue;
		desk *d = &D[nd++]; snprintf(d->name, sizeof d->name, "%s", a); snprintf(d->note, sizeof d->note, "%s", c ? c : "");
		d->rec = !strcmp(b, "yes"); d->mob = !strncmp(d->note, "MOBILE", 6); d->have = session_exists(a); d->on = d->have;
	}
	if (f) pclose(f);
}
static const char *desk_title(const char *n) {
	static const char *T[][2] = { { "phosh", "Phosh" }, { "lomiri", "Lomiri" }, { "xfce", "XFCE" }, { "cinnamon", "Cinnamon" }, { "kde", "KDE Plasma" },
		{ "lxqt", "LXQt" }, { "lxde", "LXDE" }, { "mate", "MATE" }, { "gnome", "GNOME" },
		{ "plasma-mobile", "Plasma Mobile" }, { "sxmo", "Sxmo" } };
	for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(n, T[i][0])) return T[i][1];
	return n;
}

/* ------------------------------------------------------------------ installing (streamed output) */
static FILE *inst_p; static char inst_line[200], inst_now[40]; static int inst_n, inst_i; static bool inst_fail;
static void inst_read(int fd, void *ud) {
	(void)ud; char l[512];
	if (!fgets(l, sizeof l, inst_p)) { tw_unwatch_fd(fd); int rc = pclose(inst_p); inst_p = NULL; if (rc) inst_fail = true; page = P_DONE; tw_redraw(); return; }
	l[strcspn(l, "\n")] = 0;
	if (!strncmp(l, "@@ FAILED ", 10)) inst_fail = true;
	else if (!strncmp(l, "@@ ", 3) && strcmp(l + 3, "done")) { snprintf(inst_now, sizeof inst_now, "%s", desk_title(l + 3)); inst_i++; }
	else if (l[0]) snprintf(inst_line, sizeof inst_line, "%s", l);
	tw_redraw();
}
static void install_start(void) {
	char cmd[400]; int n = snprintf(cmd, sizeof cmd, HELPER " desktops"); inst_n = 0;
	for (int i = 0; i < nd; i++) if (D[i].on && !D[i].have) { n += snprintf(cmd + n, sizeof cmd - n, " %s", D[i].name); inst_n++; }
	if (!inst_n) { page = P_DONE; return; }
	snprintf(cmd + n, sizeof cmd - n, " 2>&1");
	inst_p = popen(cmd, "r"); if (!inst_p) { inst_fail = true; page = P_DONE; return; }
	page = P_INST; tw_watch_fd(fileno(inst_p), inst_read, NULL);
}

/* ------------------------------------------------------------------ drawing */
#define BTN_FG 0x000000                     /* button_text_color (sw600dp) */
#define MSG 0xbad1db                         /* welcome_start_msg_text_color */
static double t0, tr0 = -1e9; static cairo_pattern_t *old_page;   /* the page going away, for the transition */
static int music = -1; static bool music_on = true, intro_skip;
#define TR_MS 420.0
static void go(int p, int dir) { if (pending < 0 && p != page) { pending = p; tdir = dir; } }
static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double ease(double v) { v = clamp01(v); return 1 - (1 - v) * (1 - v) * (1 - v); }
/* Samsung's texts have a soft dark shadow (shadowColor #99000000, radius 4) */
static void stext(cairo_t *cr, const char *t, tw_rect r, double size, uint32_t col, int fl) {
	tw_text(cr, t, tw_r(r.x + 1, r.y + 1.5, r.w, r.h), size, 0x99000000, fl);
	tw_text(cr, t, r, size, col, fl);
}
static void bg(cairo_t *cr, int w, int h) {
	if (!tw_pic_fill(cr, SW "setupwizard_bg", tw_r(0, 0, w, h))) {
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
		cairo_pattern_add_color_stop_rgb(p, 0, 0.11, 0.17, 0.22); cairo_pattern_add_color_stop_rgb(p, 1, 0.45, 0.62, 0.68);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
	}
}
/* the tablet's setup buttons: button_selector_next / _pre / _default (sw600dp) */
static bool wbtn(int id, cairo_t *cr, tw_rect r, const char *label, int kind, bool enabled) {   /* kind 1 next, -1 previous, 0 plain */
	const char *k = kind > 0 ? "next" : kind < 0 ? "previous" : "default";
	char pic[120]; bool held = enabled && tw_held(id, r);
	snprintf(pic, sizeof pic, SW "tw_btn_%s_%s_holo_light", k, !enabled ? "disabled" : held ? "pressed" : "normal");
	if (!tw_9(cr, pic, r)) tw_fill_rect(cr, r, enabled ? 0xdde6f2 : 0x9aa4b0);
	tw_text(cr, label, tw_r(r.x + (kind < 0 ? 14 : 0), r.y, r.w - (kind ? 14 : 0), r.h), 20, enabled ? BTN_FG : 0x6b7280, TW_CENTER | TW_MIDDLE);
	return enabled && tw_tap(id, r);
}
static void panel(cairo_t *cr, tw_rect r) { if (!tw_9(cr, SW "setup_wizard_text_field", r)) { tw_rgb(cr, 0x66000000); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); } }
static void page_title(cairo_t *cr, int w, const char *t) { stext(cr, t, tw_r(tw_land() ? 128 : 40, tw_land() ? 36 : 60, w - 200, 44), 32, 0xffffff, TW_MIDDLE); }
/* bottom buttons, right aligned like the Wi-Fi setup of the tablet */
static tw_rect bbtn(int w, int h, int slot) { double m = tw_land() ? 128 : 40, bw = fmin(192, (w - 2 * m - 32) / 3), bh = 40; return tw_r(w - m - (slot + 1) * bw - slot * 16, h - (tw_land() ? 56 : 90), bw, bh); }
static void music_start(void) {
	const char *p = tw_path("sounds/setup_music.ogg");
	if (music_on && p && music < 0) music = tw_play(p, false);
}
static void music_stop(void) { if (music >= 0) { tw_play_stop(music); music = -1; } }

static void page_lang(cairo_t *cr, int w, int h) {
	double t = intro_skip ? 1e9 : tw_now() - t0;
	bool land = tw_land();
	/* the XP welcome: the logo grows in, "Welcome" slides in, then the language and Start */
	double la = ease((t - 500) / 1400.0), ls = 0.86 + 0.14 * ease((t - 500) / 1600.0);
	double lw0 = land ? w * 0.5 : w * 0.78, lh0 = lw0 * 186 / 352.0, lw = lw0 * ls, lh = lh0 * ls;
	double ly = land ? h * 0.06 : h * 0.12;
	cairo_save(cr); cairo_push_group(cr);
	if (!tw_pic_fit(cr, SW "setup_wizard_logo", tw_r((w - lw) / 2, ly + (lh0 - lh) / 2, lw, lh)))
		stext(cr, "Samsung GALAXY", tw_r(0, ly, w, lh0), 48, 0xffffff, TW_CENTER | TW_MIDDLE);
	cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, la); cairo_restore(cr);
	double wa = ease((t - 1800) / 700.0), wx = 70 * (1 - wa), y = ly + lh0 + (land ? 4 : 30);
	cairo_save(cr); cairo_push_group(cr);
	stext(cr, "Welcome", tw_r(wx, y, w, 50), 40, 0xe8f1f5, TW_CENTER | TW_MIDDLE | TW_LIGHT);
	cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, wa); cairo_restore(cr);
	double ca = ease((t - 2500) / 600.0);
	if (ca <= 0) { tw_animate(); if (tw_tap(tw_id("skipintro", 0), tw_r(0, 0, w, h))) intro_skip = true; return; }
	cairo_save(cr); cairo_push_group(cr);
	double sw = 408, sx = (w - sw) / 2, sy = y + (land ? 62 : 120);
	stext(cr, "Select language", tw_r(sx, sy, sw, 26), 20, 0xffffff, TW_MIDDLE); sy += 32;
	tw_rect sr = tw_r(sx, sy, sw, 40);
	if (!tw_9(cr, SW "spinner_default", sr)) panel(cr, sr);
	if (tw_held(tw_id("lang", 0), sr)) tw_9(cr, SW "spinner_pressed", sr);
	tw_text(cr, LANG_NAME[lang], tw_r(sx + 12, sy, sw - 44, 40), 19, 0xffffff, TW_MIDDLE);
	if (ca >= 1 && tw_tap(tw_id("lang", 0), sr)) lang_open = true;
	tw_rect st = land ? tw_r(w - 174 - 192, h - 78 - 40, 192, 40) : tw_r((w - 192) / 2, h - 150, 192, 40);
	bool start = wbtn(tw_id("start", 0), cr, st, "Start", 1, true);
	cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, ca * 0.999); cairo_restore(cr);
	if (ca < 1) { tw_animate(); return; }
	if (start) {
		char c[160]; snprintf(c, sizeof c, HELPER " locale %s >/dev/null 2>&1", LANG_CODE[lang]); run(c, NULL);   /* locale-gen takes a while: in the background */
		go(P_WIFI, 1); scan();
	}
	if (lang_open) { int k = tw_dialog_list(cr, &lang_open, "Select language", LANG_NAME, NLANG, lang); if (k >= 0) lang = k; }
}

static void page_wifi(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	page_title(cr, w, "Wi-Fi setup");
	bool land = tw_land(); double m = land ? 128 : 40;
	tw_rect pr = tw_r(m, land ? 92 : 120, w - 2 * m, h - (land ? 92 : 120) - (land ? 76 : 120) - (wifi_msg[0] ? 28 : 0));
	panel(cr, pr);
	double top = pr.y + 8, bot = pr.y + pr.h - 8;
	double sy = tw_scroll_begin(cr, tw_id("nets", 0), tw_r(pr.x, top, pr.w, bot - top), nnets * TW_ROW_H);
	for (int i = 0; i < nnets; i++) {
		tw_rect r = tw_r(pr.x + 12, top + i * TW_ROW_H - sy, pr.w - 24, TW_ROW_H);
		if (tw_row(tw_id("net", i), cr, r) && !connecting && !NETS[i].used) {
			if (NETS[i].sec) { pw_open = true; pw_show = false; pw_net = i; pw[0] = 0; tw_focus(tw_id("pw", 0)); } else connect_net(i, NULL);
		}
		tw_text(cr, NETS[i].ssid, tw_r(r.x + 8, r.y + 6, r.w - 90, 30), 19, 0xffffff, TW_MIDDLE);
		tw_text(cr, NETS[i].used ? "Connected" : NETS[i].sec ? "Secured" : "Open", tw_r(r.x + 8, r.y + 34, r.w - 90, 24), 14, NETS[i].used ? 0x33b5e5 : MSG, TW_MIDDLE);
		char s[8]; snprintf(s, sizeof s, "%d%%", NETS[i].sig); tw_text(cr, s, tw_r(r.x + r.w - 80, r.y, 70, r.h), 15, MSG, TW_MIDDLE | TW_RIGHT);
		if (i < nnets - 1) tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 1, r.w, 1), 0x20ffffff);   /* divider_color */
	}
	tw_scroll_end(cr);
	if (!nnets) tw_text(cr, scanning ? "Scanning..." : "No Wi-Fi networks found", tw_r(pr.x, top + 20, pr.w, 40), 18, MSG, TW_CENTER);
	if (wifi_msg[0]) tw_text(cr, wifi_msg, tw_r(m, pr.y + pr.h + 4, w - 2 * m, 24), 15, connecting ? 0x33b5e5 : 0xff8a80, TW_MIDDLE);
	if (connecting || scanning) tw_spinner(cr, m + 16, bbtn(w, h, 0).y + 20, 28);
	if (wbtn(tw_id("next", 0), cr, bbtn(w, h, 0), "Next", 1, online_now)) go(P_TZ, 1);
	if (wbtn(tw_id("skip", 0), cr, bbtn(w, h, 1), "Skip", 0, true)) go(P_TZ, 1);
	if (wbtn(tw_id("scan", 0), cr, bbtn(w, h, 2), "Refresh list", 0, !scanning)) scan();
	if (pw_open) {
		tw_layer_push(tw_r(0, 0, w, h)); cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_paint(cr);
		double dw = fmin(460, w - 30), dh = 260, dx = (w - dw) / 2, dy = fmax(10, h * 0.18);
		panel(cr, tw_r(dx, dy, dw, dh)); tw_fill_rect(cr, tw_r(dx + 4, dy + 4, dw - 8, dh - 8), 0xe0101820);
		stext(cr, pw_net >= 0 ? NETS[pw_net].ssid : "", tw_r(dx + 20, dy, dw - 40, 56), 20, 0xffffff, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(dx + 4, dy + 56, dw - 8, 2), 0x33b5e5);
		if (!pw_show) tw_entry_password();
		bool enter = tw_entry(tw_id("pw", 0), tw_r(dx + 20, dy + 74, dw - 40, 44), pw, sizeof pw, "Password", 17);
		tw_check(tw_id("pwshow", 0), cr, tw_r(dx + 14, dy + 124, 40, 40), &pw_show);   /* as in Settings: Show password */
		tw_text(cr, "Show password", tw_r(dx + 56, dy + 124, dw - 76, 40), 16, 0xffffff, TW_MIDDLE);
		bool cancel = wbtn(tw_id("pwc", 0), cr, tw_r(dx + 16, dy + dh - 56, dw / 2 - 24, 40), "Cancel", 0, true);
		bool ok = wbtn(tw_id("pwo", 0), cr, tw_r(dx + dw / 2 + 8, dy + dh - 56, dw / 2 - 24, 40), "Connect", 0, pw[0]);
		tw_layer_pop();
		if (cancel) { pw_open = false; tw_focus(0); }
		if ((ok || enter) && pw[0]) { pw_open = false; tw_focus(0); connect_net(pw_net, pw); memset(pw, 0, sizeof pw); }
	}
}

static void page_tz(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	page_title(cr, w, "Date and time");
	bool land = tw_land(); double m = land ? 128 : 40, y0 = land ? 92 : 120;
	stext(cr, "Select time zone", tw_r(m, y0, w - 2 * m, 26), 20, 0xffffff, TW_MIDDLE);
	tw_entry(tw_id("tzf", 0), tw_r(m, y0 + 32, w - 2 * m, 44), tz_filter, sizeof tz_filter, "Search a city, e.g. Budapest", 17);
	tw_rect pr = tw_r(m, y0 + 84, w - 2 * m, h - (y0 + 84) - (land ? 76 : 120)); panel(cr, pr);
	double top = pr.y + 6, bot = pr.y + pr.h - 6;
	int vis[700], nv = 0;
	for (int i = 0; i < ntz; i++) if (!tz_filter[0] || strcasestr(TZ[i], tz_filter)) vis[nv++] = i;
	double sy = tw_scroll_begin(cr, tw_id("tzl", 0), tw_r(pr.x, top, pr.w, bot - top), nv * 52);
	for (int k = 0; k < nv; k++) {
		double y = top + k * 52 - sy; if (y < top - 52 || y > bot) continue;
		tw_rect r = tw_r(pr.x + 10, y, pr.w - 20, 52); int i = vis[k];
		if (i == tz_sel) tw_fill_rect(cr, r, 0x5533b5e5);
		if (tw_row(tw_id("tz", i), cr, r)) tz_sel = i;
		tw_text(cr, TZ[i], tw_r(r.x + 10, r.y, r.w - 20, r.h), 18, 0xffffff, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 1, r.w, 1), 0x20ffffff);
	}
	tw_scroll_end(cr);
	if (wbtn(tw_id("tzn", 0), cr, bbtn(w, h, 0), "Next", 1, tz_sel >= 0 || !ntz)) {
		if (tz_sel < 0) { tw_focus(0); go(P_DESK, 1); return; }
		char *q = tw_shq(TZ[tz_sel]), *c = tw_strdup_printf(HELPER " timezone %s >/dev/null 2>&1", q); run(c, NULL); free(c); free(q);
		tw_focus(0); go(P_DESK, 1);
	}
	if (wbtn(tw_id("tzb", 0), cr, bbtn(w, h, 1), "Back", -1, true)) go(P_WIFI, -1);
}

static void page_desk(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	page_title(cr, w, "Desktops");
	bool land = tw_land(); double m = land ? 128 : 40;
	tw_rect pr = tw_r(m, land ? 92 : 120, w - 2 * m, h - (land ? 92 : 120) - (land ? 76 : 120)); panel(cr, pr);
	double top = pr.y + 6, bot = pr.y + pr.h - 6, rh = 78, X = pr.x + 12, W = pr.w - 24;
	int nrec = 0, nmob = 0; for (int i = 0; i < nd; i++) { nrec += D[i].rec; nmob += D[i].mob; }
	double content = 36 + rh + 36 + nrec * rh + 60 + (nd - nrec - nmob) * rh + (nmob ? 36 + 24 + 8 + nmob * rh : 0) + 20;
	double sy = tw_scroll_begin(cr, tw_id("dl", 0), tw_r(pr.x, top, pr.w, bot - top), content), y = top - sy;
	stext(cr, "Always installed", tw_r(X, y, W, 34), 17, 0x33b5e5, TW_MIDDLE | TW_BOLD); y += 36;
	{ bool on = true; tw_check(tw_id("dtw", 0), cr, tw_r(X + 4, y + 16, 44, 44), &on);
	  tw_text(cr, "TouchWiz Next", tw_r(X + 56, y + 6, W - 70, 32), 19, 0xffffff, TW_MIDDLE | TW_BOLD);
	  tw_text(cr, "The tablet's own TouchWiz desktop. Required.", tw_r(X + 56, y + 38, W - 70, 30), 14, MSG, TW_MIDDLE); y += rh; }
	for (int pass = 0; pass < 3; pass++) {
		if (pass == 2 && !nmob) break;
		stext(cr, pass == 0 ? "Suggested (tested on this tablet)" : pass == 1 ? "Other desktops" : "Mobile desktops (experimental, not tested)", tw_r(X, y, W, 34), 17, 0x33b5e5, TW_MIDDLE | TW_BOLD); y += 36;
		if (pass == 1) { tw_text(cr, "Heavy, with known problems, or not tested on this tablet. Install them only if you need them.", tw_r(X + 8, y, W - 16, 22), 13.5, 0xffc266, TW_MIDDLE); y += 24; }
		if (pass == 2) { tw_text(cr, "Made for phones. Never tried on this tablet: they may not install or not start.", tw_r(X + 8, y, W - 16, 22), 13.5, 0xffc266, TW_MIDDLE); y += 24; }
		for (int i = 0; i < nd; i++) {
			if (pass == 0 ? !D[i].rec : pass == 1 ? (D[i].rec || D[i].mob) : !D[i].mob) continue;
			if (!D[i].have) { tw_check(tw_id("dc", i), cr, tw_r(X + 4, y + 16, 44, 44), &D[i].on); if (tw_tap(tw_id("dt", i), tw_r(X + 52, y, W - 60, rh))) D[i].on = !D[i].on; }
			else { bool on = true; tw_check(tw_id("dc", i), cr, tw_r(X + 4, y + 16, 44, 44), &on); }
			char t[80]; snprintf(t, sizeof t, "%s%s", desk_title(D[i].name), D[i].have ? "  (installed)" : "");
			tw_text(cr, t, tw_r(X + 56, y + 6, W - 70, 32), 19, 0xffffff, TW_MIDDLE);
			tw_text(cr, D[i].note, tw_r(X + 56, y + 38, W - 70, 34), 13.5, MSG, TW_MIDDLE | TW_WRAP);
			tw_fill_rect(cr, tw_r(X, y + rh - 1, W, 1), 0x20ffffff); y += rh;
		}
		y += 8;
	}
	tw_scroll_end(cr);
	int want = 0; for (int i = 0; i < nd; i++) want += D[i].on && !D[i].have;
	if (want && !tw_online()) tw_text(cr, "Installing needs Wi-Fi: go back and connect.", tw_r(m, bbtn(w, h, 1).y, bbtn(w, h, 1).x - m - 12, 40), 14, 0xff8a80, TW_MIDDLE | TW_WRAP);
	if (wbtn(tw_id("dn", 0), cr, bbtn(w, h, 0), want ? "Install" : "Next", 1, !want || tw_online())) install_start();
	if (wbtn(tw_id("db", 0), cr, bbtn(w, h, 1), "Back", -1, true)) go(P_TZ, -1);
}

/* Windows XP's moving green blocks, in the Samsung light blue */
static void xp_bar(cairo_t *cr, tw_rect r) {
	panel(cr, r);
	double t = fmod(tw_now() / 1600.0, 1.0), bw = 12, gap = 4, span = 3 * (bw + gap);
	cairo_save(cr); cairo_rectangle(cr, r.x + 4, r.y + 4, r.w - 8, r.h - 8); cairo_clip(cr);
	double x0 = r.x - span + t * (r.w + span);
	for (int k = 0; k < 3; k++) { tw_fill_rect(cr, tw_r(x0 + k * (bw + gap), r.y + 5, bw, r.h - 10), 0x33b5e5); }
	cairo_restore(cr); tw_animate();
}
static void page_inst(cairo_t *cr, int w, int h) {
	stext(cr, "Installing desktops", tw_r(0, h * 0.25, w, 50), 30, 0xffffff, TW_CENTER | TW_MIDDLE);
	char t[120]; snprintf(t, sizeof t, "%s  (%d of %d)", inst_now[0] ? inst_now : "Preparing", inst_i ? inst_i : 1, inst_n);
	stext(cr, t, tw_r(0, h * 0.25 + 56, w, 36), 20, MSG, TW_CENTER | TW_MIDDLE);
	xp_bar(cr, tw_r((w - 300) / 2.0, h * 0.5, 300, 26));
	tw_text(cr, inst_line, tw_r(30, h * 0.6, w - 60, 60), 13, MSG, TW_CENTER | TW_WRAP);
	stext(cr, "This can take a long time on the tablet. Keep it plugged in.", tw_r(30, h - 80, w - 60, 40), 15, 0xffffff, TW_CENTER);
}

static void page_done(cairo_t *cr, int w, int h) {
	bool land = tw_land();
	/* sec_setup_compleate_activity: the message, then the Finish button */
	stext(cr, "Device is set up and ready to use", tw_r(0, land ? h * 0.38 : h * 0.42, w, 40), 30, MSG, TW_CENTER | TW_MIDDLE | TW_LIGHT);
	if (inst_fail) tw_text(cr, "Some desktops could not be installed. You can install them later: sudo tabwiz-desktops install NAME", tw_r(60, h * 0.5, w - 120, 50), 15, 0xffc266, TW_CENTER | TW_WRAP);
	tw_rect fr = land ? tw_r(w - 174 - 192, h - 78 - 40, 192, 40) : tw_r((w - 192) / 2, h - 150, 192, 40);
	if (wbtn(tw_id("fin", 0), cr, fr, "Finish", 1, true)) {
		music_stop();
		/* the flag goes, sudo stops allowing the helper, greetd shows the login screen */
		if (system(HELPER " finish >/dev/null 2>&1") != 0) {}
		tw_quit();
	}
}

static void draw_page(cairo_t *cr, int w, int h, int p) {
	switch (p) {
	case P_LANG: page_lang(cr, w, h); break;
	case P_WIFI: page_wifi(cr, w, h); break;
	case P_TZ: page_tz(cr, w, h); break;
	case P_DESK: page_desk(cr, w, h); break;
	case P_INST: page_inst(cr, w, h); break;
	default: page_done(cr, w, h);
	}
}
static void frame(cairo_t *cr, int w, int h) {
	double t = tw_now() - t0;
	bg(cr, w, h);
	if (!intro_skip && t < 900) { cairo_set_source_rgba(cr, 0, 0, 0, 1 - ease(t / 900.0)); cairo_paint(cr); }   /* out of black */
	/* the page is drawn on its own layer, so the next one can fade and slide over it (Windows XP's setup) */
	cairo_push_group(cr); draw_page(cr, w, h, page); cairo_pattern_t *cur = cairo_pop_group(cr);
	double p = (tw_now() - tr0) / TR_MS;
	if (p < 1 && old_page) {
		double e = ease(p);
		cairo_save(cr); cairo_translate(cr, -tdir * 60 * e, 0); cairo_set_source(cr, old_page); cairo_paint_with_alpha(cr, 1 - e); cairo_restore(cr);
		cairo_save(cr); cairo_translate(cr, tdir * 60 * (1 - e), 0); cairo_set_source(cr, cur); cairo_paint_with_alpha(cr, e); cairo_restore(cr);
		tw_animate();
	} else {
		if (old_page) { cairo_pattern_destroy(old_page); old_page = NULL; }
		cairo_set_source(cr, cur); cairo_paint(cr);
	}
	if (pending >= 0) {   /* a button asked for another page: this one becomes the picture that leaves */
		if (old_page) cairo_pattern_destroy(old_page);
		old_page = cur; cur = NULL; page = pending; pending = -1; tr0 = tw_now(); tw_animate();
	}
	if (cur) cairo_pattern_destroy(cur);
	/* the music: a speaker on every page turns it off (and on) */
	if (tw_path("sounds/setup_music.ogg")) {
		tw_rect mr = tw_r(w - 60, 10, 48, 48);
		tw_pic_fit(cr, music_on ? "ics-framework/ic_audio_vol" : "ics-framework/ic_audio_vol_mute", tw_r(mr.x + 8, mr.y + 8, 32, 32));
		if (tw_tap(tw_id("music", 0), mr)) {
			music_on = !music_on; tw_cfg_set("setup_music", music_on ? "1" : "0");
			if (music_on) music_start(); else music_stop();
		}
	}
	if (page == P_INST || connecting || scanning) tw_animate();
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (lang_open || pw_open) { lang_open = pw_open = false; return true; }
	if (page == P_WIFI) go(P_LANG, -1); else if (page == P_TZ) go(P_WIFI, -1); else if (page == P_DESK) go(P_TZ, -1);
	return true;
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-setup", "Setup")) return 1;
	tw_on_back(on_back);
	desk_load();
	/* timedatectl needs D-Bus; the zone files are the fallback, so the list is never empty */
	run("timedatectl list-timezones 2>/dev/null | grep . || (cd /usr/share/zoneinfo && find . -type f | sed 's|^\\./||' | grep -E '^(Africa|America|Antarctica|Asia|Atlantic|Australia|Europe|Indian|Pacific)/' | sort)", tz_done);
	music_on = tw_cfg("setup_music", "1")[0] == '1';
	t0 = tw_now(); music_start();
	tw_run(frame);
	music_stop();
	return 0;
}
