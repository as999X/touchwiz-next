/* libtw: immediate-mode widgets with the P3110's own pictures (ICS holo + TouchWiz). */
#define _GNU_SOURCE
#include "tw_priv.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/time.h>

static bool dark = true, want_dark = true, night_on;
bool tw__night, tw__adw;
static bool adw_dark;
/* the look: in TabWizDE the TouchWiz look, dark mode from Settings > Display (dark_mode = off | on | schedule,
 * dark_from / dark_to = hours); on other desktops Settings > TouchWiz look > "TabWizDE apps on other desktops"
 * (apps_look_other = touchwiz | gnome | gnome-light | gnome-dark; gnome follows the desktop's light/dark) */
static bool in_tabwiz(void) { const char *d = getenv("XDG_CURRENT_DESKTOP"); return d && strstr(d, "Goya"); }
static bool scheduled_dark(void) {
	const char *m = tw_cfg("dark_mode", "off");
	if (!strcmp(m, "on")) return true;
	if (strcmp(m, "schedule")) return false;
	int from = atoi(tw_cfg("dark_from", "20")), to = atoi(tw_cfg("dark_to", "7"));
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); int h = tm.tm_hour;
	return from == to ? true : from < to ? (h >= from && h < to) : (h >= from || h < to);
}
static bool cmd_line(const char *cmd, char *b, size_t n) {
	FILE *f = popen(cmd, "r"); b[0] = 0;
	if (f) { if (!fgets(b, (int)n, f)) b[0] = 0; pclose(f); }
	b[strcspn(b, "\n")] = 0; return b[0] != 0;
}
static bool is_kde(void) { const char *d = getenv("XDG_CURRENT_DESKTOP"); return d && strstr(d, "KDE"); }
static bool is_xfce(void) { const char *d = getenv("XDG_CURRENT_DESKTOP"); return d && strstr(d, "XFCE"); }
/* KDE's colours: ~/.config/kdeglobals, [group] key=r,g,b */
static bool kde_rgb(const char *group, const char *key, uint32_t *out) {
	char path[512]; snprintf(path, sizeof path, "%s/.config/kdeglobals", getenv("HOME") ? getenv("HOME") : "");
	FILE *f = fopen(path, "r"); if (!f) return false;
	char line[300]; bool in = false, got = false; size_t kl = strlen(key);
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '[') { in = !strncmp(line + 1, group, strlen(group)) && line[1 + strlen(group)] == ']'; continue; }
		int r, g, b;
		if (in && !strncmp(line, key, kl) && line[kl] == '=' && sscanf(line + kl + 1, "%d,%d,%d", &r, &g, &b) == 3) { *out = (uint32_t)(r << 16 | g << 8 | b); got = true; break; }
	}
	fclose(f); return got;
}
static bool desktop_prefers_dark(void) {
	char b[128];
	if (is_kde()) { uint32_t c; if (kde_rgb("Colors:Window", "BackgroundNormal", &c)) return ((c >> 16 & 255) + (c >> 8 & 255) + (c & 255)) < 3 * 110; }
	if (is_xfce() && cmd_line("xfconf-query -c xsettings -p /Net/ThemeName 2>/dev/null", b, sizeof b)) return strcasestr(b, "dark") != NULL;
	if (cmd_line("gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null", b, sizeof b) && strstr(b, "dark")) return true;
	cmd_line("gsettings get org.gnome.desktop.interface gtk-theme 2>/dev/null", b, sizeof b);
	return strcasestr(b, "dark") != NULL;
}
/* the look outside the TouchWiz pictures (Settings > TouchWiz look): GNOME (libadwaita), Plasma (Breeze), or the
 * desktop's own colours and font ("native": KDE's kdeglobals, GNOME's accent colour, Xfce's theme) */
int tw__flavor;                         /* 0 GNOME, 1 Plasma / Breeze */
static struct { uint32_t bg, hb, btn, btnp, accent, card; double r, r2; char font[96]; } PAL;
static uint32_t gnome_accent(void) {
	char b[64]; if (!cmd_line("gsettings get org.gnome.desktop.interface accent-color 2>/dev/null", b, sizeof b)) return 0x3584e4;
	static const struct { const char *n; uint32_t c; } A[] = { { "blue", 0x3584e4 }, { "teal", 0x2190a4 }, { "green", 0x3a944a }, { "yellow", 0xc88800 },
		{ "orange", 0xed5b00 }, { "red", 0xe62d42 }, { "pink", 0xd56199 }, { "purple", 0x9141ac }, { "slate", 0x6f8396 } };
	for (size_t i = 0; i < sizeof A / sizeof *A; i++) if (strstr(b, A[i].n)) return A[i].c;
	return 0x3584e4;
}
static void palette(const char *look, bool dk) {
	bool native = !strcmp(look, "native");
	tw__flavor = !strncmp(look, "plasma", 6) || (native && (is_kde() || is_xfce())) ? 1 : 0;
	if (tw__flavor == 1) {   /* Breeze */
		PAL.bg = dk ? 0x202326 : 0xeff0f1; PAL.hb = dk ? 0x2a2e32 : 0xdee0e2; PAL.btn = dk ? 0x31363b : 0xfcfcfc; PAL.btnp = dk ? 0x3daee9 : 0x93cee9;
		PAL.accent = 0x3daee9; PAL.card = dk ? 0x292c30 : 0xffffff; PAL.r = 4; PAL.r2 = 6; snprintf(PAL.font, sizeof PAL.font, "Noto Sans, Noto Sans Arabic, DejaVu Sans");
	} else {                 /* Adwaita */
		/* libadwaita 1.7 (GNOME 48, Debian 13): window, view, header bar, card, button (the rgba over the window, flattened) */
		PAL.bg = dk ? 0x222226 : 0xfafafb; PAL.hb = dk ? 0x2e2e32 : 0xffffff; PAL.btn = dk ? 0x38383c : 0xe1e1e2; PAL.btnp = dk ? 0x4a4a4e : 0xcbcbcd;
		PAL.accent = 0x3584e4; PAL.card = dk ? 0x343438 : 0xffffff; PAL.r = 6; PAL.r2 = 12;
		snprintf(PAL.font, sizeof PAL.font, "Adwaita Sans, Cantarell, Inter, Noto Sans, Noto Sans Arabic, DejaVu Sans");
	}
	if (!native) return;
	char b[160];
	if (is_kde()) {
		uint32_t c;
		if (kde_rgb("Colors:Window", "BackgroundNormal", &c)) PAL.bg = c;
		if (kde_rgb("Colors:Header", "BackgroundNormal", &c) || kde_rgb("Colors:Window", "BackgroundAlternate", &c)) PAL.hb = c;
		if (kde_rgb("Colors:Button", "BackgroundNormal", &c)) PAL.btn = c;
		if (kde_rgb("Colors:Selection", "BackgroundNormal", &c)) { PAL.accent = c; PAL.btnp = c; }
		if (kde_rgb("Colors:View", "BackgroundNormal", &c)) PAL.card = c;
		if (cmd_line("sed -n 's/^font=\\([^,]*\\),.*/\\1/p' \"$HOME/.config/kdeglobals\" 2>/dev/null | head -1", b, sizeof b)) snprintf(PAL.font, sizeof PAL.font, "%s, Noto Sans Arabic, DejaVu Sans", b);
	} else if (is_xfce()) {
		if (cmd_line("xfconf-query -c xsettings -p /Gtk/FontName 2>/dev/null | sed 's/ [0-9.]*$//'", b, sizeof b)) snprintf(PAL.font, sizeof PAL.font, "%s, Noto Sans Arabic, DejaVu Sans", b);
	} else {
		PAL.accent = gnome_accent();
		if (cmd_line("gsettings get org.gnome.desktop.interface font-name 2>/dev/null | tr -d \"'\" | sed 's/ [0-9.]*$//'", b, sizeof b)) snprintf(PAL.font, sizeof PAL.font, "%s, Noto Sans Arabic, DejaVu Sans", b);
	}
}
const char *tw__palfont(void) { return PAL.font[0] ? PAL.font : "Cantarell, Noto Sans, Noto Sans Arabic, DejaVu Sans"; }
/* TouchWiz: a light app stays "light" and its greys are turned at night (tw__map). GNOME / Plasma (alpha5): the
 * look decides light or dark for every app; the apps draw with its colours (tw_c), nothing is turned */
static void apply_dark(void) {
	if (tw__adw) { dark = adw_dark; tw__night = false; return; }
	dark = want_dark; tw__night = night_on && !want_dark;
}
/* which look: asked from tabwiz-lookd (a tiny process, ~200 KB): it answers "touchwiz" inside TabWizDE (unless the
 * TouchWiz look is turned off there too) and outside when "TabWizDE look on other desktops" is on (it is then
 * started with the session); with no answer the app takes the other-desktops look */
static void lookd_ask(char *out, size_t n) {
	out[0] = 0;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return;
	struct sockaddr_un a = { .sun_family = AF_UNIX }; char nm[64]; int l = snprintf(nm, sizeof nm, "tabwiz-look-%u", (unsigned)getuid());
	memcpy(a.sun_path + 1, nm, l);
	struct timeval tv = { 0, 200000 }; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(fd, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + l) == 0) {
		ssize_t k = read(fd, out, n - 1); out[k > 0 ? k : 0] = 0; out[strcspn(out, "\n")] = 0;
	}
	close(fd);
}
extern char *program_invocation_short_name;
static const char *which_look(void) {
	static char ans[32]; static bool started;
	/* Settings and the setup screen keep the TouchWiz look (the setup also runs outside a TabWizDE session) */
	if (!strcmp(program_invocation_short_name, "goya-settings") || !strcmp(program_invocation_short_name, "goya-setup")) return "touchwiz";
	lookd_ask(ans, sizeof ans);
	if (!ans[0] && in_tabwiz() && !started) {   /* inside TabWizDE it is always wanted: start it */
		started = true;
		if (fork() == 0) { setsid(); if (fork() == 0) { execlp("tabwiz-lookd", "tabwiz-lookd", NULL); _exit(0); } _exit(0); }
		wait(NULL);
		for (int i = 0; i < 10 && !ans[0]; i++) { usleep(20000); lookd_ask(ans, sizeof ans); }
	}
	if (ans[0]) return ans;
	if (in_tabwiz()) { const char *in = tw_cfg("apps_look_inside", "touchwiz"); return in; }
	const char *o = tw_cfg("apps_look_other", "gnome");
	return !strcmp(o, "touchwiz") ? "native" : o;    /* "touchwiz" outside needs tabwiz-lookd; without it: native */
}
void tw__theme_tick(void) {
	static double last; double now = tw_now();
	if (last && now - last < 15000) return;
	last = now;
	bool was_n = night_on, was_a = tw__adw; int was_f = tw__flavor; uint32_t was_acc = PAL.accent;
	const char *look = which_look();
	tw__adw = strcmp(look, "touchwiz") != 0;
	if (tw__adw) {
		bool forced = strstr(look, "-dark") || strstr(look, "-light");
		adw_dark = strstr(look, "-dark") ? true : forced ? false : (in_tabwiz() ? scheduled_dark() : desktop_prefers_dark());
	}
	night_on = tw__adw ? adw_dark : scheduled_dark();
	apply_dark();
	if (tw__adw) palette(look, dark);      /* the app's own light/dark; a light app on a dark desktop is turned by tw__map */
	if (was_n != night_on || was_a != tw__adw || was_f != tw__flavor || was_acc != PAL.accent) tw_redraw();
}
void tw_set_dark(bool d);
void tw_set_dark(bool d) { want_dark = d; apply_dark(); if (tw__adw) palette(which_look(), dark); }
/* colours of a light app in dark mode: greys turn around (white -> near black, dark text -> light), colours stay;
 * the GNOME look takes GNOME's blue for TouchWiz's holo blue */
uint32_t tw__map(uint32_t c) {
	uint32_t a = c & 0xff000000, rgb = c & 0xffffff;
	if (tw__adw && rgb == 0x33b5e5) rgb = PAL.accent;
	if (!tw__night) return a | rgb;
	int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255, mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
	if (mx - mn > 48) return a | rgb;   /* a real colour */
	double l = (mx + mn) / 510.0, nl = 0.08 + (1 - l) * 0.84;
	int v = (int)(nl * 255 + 0.5), dr = r - (mx + mn) / 2, dg = g - (mx + mn) / 2, db = b - (mx + mn) / 2;
	int R = v + dr, Gg = v + dg, B = v + db;
	R = R < 0 ? 0 : R > 255 ? 255 : R; Gg = Gg < 0 ? 0 : Gg > 255 ? 255 : Gg; B = B < 0 ? 0 : B > 255 ? 255 : B;
	return a | (uint32_t)(R << 16 | Gg << 8 | B);
}
#define TH (dark ? "dark" : "light")
static const char *fw(const char *fmt) { static char b[4][160]; static int i; i = (i + 1) & 3; snprintf(b[i], sizeof b[i], fmt, TH); return b[i]; }
#define FG (dark ? 0xffffff : 0x222222)
#define FG2 (dark ? 0xa0a0a0 : 0x6d6d6d)
uint32_t tw__fgcolor(void) { return tw__adw ? (dark ? 0xffffff : 0x2e3436) : FG; }
#define BR (tw__adw && tw__flavor == 1)     /* Plasma (Breeze) */
#define BR_LINE (dark ? 0x30ffffff : 0x40000000)   /* Breeze frames */
#define HOLO (tw__adw ? PAL.accent : 0x33b5e5)
/* GNOME / Plasma / native look colours (palette()) */
#define AW_BG (PAL.bg)
#define AW_HB (PAL.hb)
#define AW_BTN (PAL.btn)
#define AW_BTNP (PAL.btnp)
#define AW_LINE (dark ? 0x26ffffff : 0x1f000006)
int tw_look(void) { return !tw__adw ? TW_LOOK_TOUCHWIZ : tw__flavor == 1 ? TW_LOOK_PLASMA : TW_LOOK_GNOME; }
bool tw_look_dark(void) { return dark; }
double tw_radius(void) { return tw__adw ? PAL.r : 4; }
/* a GNOME card (12 px, a hair line and a soft shadow) or a Breeze frame (6 px, a 1 px line) */
void tw_card(cairo_t *cr, tw_rect r, uint32_t fill) {
	if (!fill) fill = tw__adw ? PAL.card : (dark ? 0x1a1a1a : 0xffffff);
	double rad = tw__adw ? PAL.r2 : 4;
	if (!BR) for (int i = 3; i >= 1; i--) { tw_round_rect(cr, tw_r(r.x - i * 0.5, r.y - i * 0.5 + 1, r.w + i, r.h + i), rad + i * 0.5); tw_rgb(cr, dark ? 0x30000000 : 0x0c000006); cairo_fill(cr); }
	tw_round_rect(cr, r, rad); tw_rgb(cr, fill); cairo_fill(cr);
	tw_round_rect(cr, tw_r(r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1), rad); tw_rgb(cr, BR ? BR_LINE : (dark ? 0x14ffffff : 0x08000006)); cairo_set_line_width(cr, 1); cairo_stroke(cr);
}
uint32_t tw_c(int role) {
	if (!tw__adw) {   /* TouchWiz (holo) */
		switch (role) {
		case TW_C_BG: return dark ? 0x000000 : 0xf2f2f2; case TW_C_VIEW: return dark ? 0x1a1a1a : 0xffffff; case TW_C_HB: return dark ? 0x222222 : 0xe8e8e8;
		case TW_C_FG: return FG; case TW_C_FG2: return FG2; case TW_C_ACCENT: return 0x33b5e5; case TW_C_ACCENT_FG: return 0xffffff;
		case TW_C_BTN: return dark ? 0x3a3d40 : 0xdedede; case TW_C_BTNP: return 0x33b5e5; case TW_C_LINE: return dark ? 0x30ffffff : 0x30000000;
		default: return 0xe0453c;
		}
	}
	switch (role) {
	case TW_C_BG: return PAL.bg; case TW_C_VIEW: return PAL.card; case TW_C_HB: return PAL.hb;
	case TW_C_FG: return dark ? (BR ? 0xfcfcfc : 0xffffff) : (BR ? 0x232629 : 0x2e2e33); case TW_C_FG2: return dark ? (BR ? 0xa1a9b1 : 0x9a9a9e) : (BR ? 0x707d8a : 0x6f6f75);
	case TW_C_ACCENT: return PAL.accent; case TW_C_ACCENT_FG: return 0xffffff;
	case TW_C_BTN: return PAL.btn; case TW_C_BTNP: return PAL.btnp; case TW_C_LINE: return BR ? BR_LINE : AW_LINE;
	default: return BR ? 0xda4453 : 0xe01b24;
	}
}
bool tw_look_button(int id, cairo_t *cr, tw_rect r, const char *label, int kind) {
	bool hit = tw_tap(id, r), pr = tw_held(id, r);
	if (!tw__adw) {   /* TouchWiz: the holo button (a suggested one in blue) */
		if (kind == TW_BTN_SUGGESTED && !pr) { tw_round_rect(cr, r, 3); tw_rgb(cr, 0x33b5e5); cairo_fill(cr); tw_text(cr, label, r, 17, 0xffffff, TW_CENTER | TW_MIDDLE); return hit; }
		tw_button(id, cr, r, label); return hit;
	}
	uint32_t bg, fg = tw_c(TW_C_FG);
	if (kind == TW_BTN_SUGGESTED) { bg = PAL.accent; fg = 0xffffff; }
	else if (kind == TW_BTN_DESTRUCTIVE) { bg = tw_c(TW_C_DESTRUCT); fg = 0xffffff; }
	else if (kind == TW_BTN_FLAT) bg = pr ? AW_BTNP : 0;
	else bg = pr ? AW_BTNP : AW_BTN;
	tw_rect b = tw_r(r.x + 2, r.y + 3, r.w - 4, r.h - 6);
	if (bg) { tw_round_rect(cr, b, PAL.r); tw_rgb(cr, bg); cairo_fill(cr); if (pr && kind != TW_BTN_NORMAL && kind != TW_BTN_FLAT) { tw_round_rect(cr, b, PAL.r); tw_rgb(cr, 0x30000000); cairo_fill(cr); } }
	if (BR && kind != TW_BTN_FLAT) {   /* Breeze: a thin frame, blue when pressed */
		tw_round_rect(cr, tw_r(b.x + 0.5, b.y + 0.5, b.w - 1, b.h - 1), PAL.r); tw_rgb(cr, pr ? PAL.accent : (kind == TW_BTN_NORMAL ? BR_LINE : 0x30000000)); cairo_set_line_width(cr, 1); cairo_stroke(cr);
	}
	double fs = r.h > 44 ? fmin(r.h * 0.4, 30) : BR ? 15 : 15.5;   /* big keys (a calculator) get big labels */
	tw_text(cr, label, tw_r(r.x + 6, r.y, r.w - 12, r.h), fs, fg, TW_CENTER | TW_MIDDLE | (BR || r.h > 44 ? 0 : TW_BOLD));
	return hit;
}
bool tw_sym_button(int id, cairo_t *cr, tw_rect r, const char *icon, bool round) {
	bool hit = tw_tap(id, r), pr = tw_held(id, r);
	uint32_t fg = tw_c(TW_C_FG);
	if (round) { double rr = fmin(r.w, r.h) / 2; cairo_new_sub_path(cr); cairo_arc(cr, r.x + r.w / 2, r.y + r.h / 2, rr, 0, 2 * M_PI); tw_rgb(cr, pr ? AW_BTNP : AW_BTN); cairo_fill(cr); }
	else if (pr) { double s = fmin(fmin(r.w, r.h) - 4, 40); tw_round_rect(cr, tw_r(r.x + (r.w - s) / 2, r.y + (r.h - s) / 2, s, s), tw__adw ? PAL.r : 3); tw_rgb(cr, !tw__adw ? 0x5933b5e5 : BR ? (0x40000000 | PAL.accent) : (dark ? 0x26ffffff : 0x1a000006)); cairo_fill(cr); }
	if (!tw_sym(cr, icon, tw_r(r.x, r.y, r.w, r.h), fg)) tw_text(cr, "?", r, 16, fg, TW_CENTER | TW_MIDDLE);
	return hit;
}

int tw_id(const char *s, int n) { unsigned h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; h = (h ^ (unsigned)n) * 16777619u; return (int)(h & 0x7fffffff) | 1; }

/* ------------------------------------------------------------------ hit testing */
bool tw_can_hit(double x, double y) {
	if (T.nclip && !tw_in(T.clip[T.nclip - 1], x, y)) return false;
	for (int i = 0; i < T.npblock; i++) if (T.pblock[i].depth > T.layer && tw_in(T.pblock[i].r, x, y)) return false;
	return true;
}
void tw_layer_push(tw_rect r) {
	T.layer++;
	if (T.nblock < 16) T.block[T.nblock++] = (struct tw_blk){ r, T.layer };
}
void tw_layer_pop(void) { if (T.layer > 0) T.layer--; }

/* the widget drawn last (on top) under the finger gets the press; it is decided at the end of the frame */
static void claim(int id, tw_rect r) {
	if (T.pressed && tw_in(r, T.px, T.py) && tw_can_hit(T.px, T.py)) T.pend = id;
}
bool tw_held(int id, tw_rect r) {
	claim(id, r);
	return T.active == id && T.down && !T.captured && !T.slop_out && tw_in(r, T.x, T.y);
}
bool tw_tap(int id, tw_rect r) {
	claim(id, r);
	if (T.active != id || !T.released || T.cancelled || T.captured || T.lp_fired) return false;
	if (T.slop_out) return false;
	bool hit = tw_in(r, T.x, T.y) || (fabs(T.x - T.px) < TW_SLOP && fabs(T.y - T.py) < TW_SLOP);
	if (hit) tw_redraw();   /* the app changes state on a tap: draw it, so the next touch sees the new screen */
	return hit;
}
bool tw_longpress(int id, tw_rect r) {
	claim(id, r);
	if (T.active != id || !T.down || T.captured || T.slop_out || T.lp_fired) return false;
	if (tw_now() - T.press_t >= 550) { T.lp_fired = true; return true; }
	tw_animate(); return false;
}
bool tw_drag(int id, tw_rect r, double *dx, double *dy) {
	claim(id, r);
	if (T.active != id || !T.down) return false;
	if (dx) *dx = T.x - T.prev_x;
	if (dy) *dy = T.y - T.prev_y;
	return true;
}
bool tw_pointer(double *x, double *y) { if (x) *x = T.x; if (y) *y = T.y; return T.down; }
bool tw_dragging(void) { return T.captured != 0; }

/* ------------------------------------------------------------------ scrolling (drag + fling, like ICS lists) */
#define NS 32
/* Android 4 exactly: the finger moves the list 1:1 after the touch slop (AbsListView), at the lift the
 * VelocityTracker (lsq2) gives the speed and OverScroller's spline flings it (tw_aosp_scroll.h); it stops at the ends */
static struct scr { int id; double off, max; bool fling; struct aosp_fling f; bool horiz; } sc[NS];
static struct scr *scr_get(int id) {
	for (int i = 0; i < NS; i++) if (sc[i].id == id) return &sc[i];
	for (int i = 0; i < NS; i++) if (!sc[i].id) { sc[i].id = id; return &sc[i]; }
	return &sc[0];
}
void tw_scroll_to(int id, double y) { struct scr *s = scr_get(id); s->off = y; s->fling = s->f.on = false; tw_redraw(); }
static double scroll_common(cairo_t *cr, int id, tw_rect r, double content, bool horiz) {
	struct scr *s = scr_get(id); s->horiz = horiz;
	double view = horiz ? r.w : r.h;
	s->max = fmax(0, content - view);
	double now = tw_now();
	/* the finger: a press inside the area, then movement past the slop in our direction, captures it */
	bool first = false;
	if (T.down && !T.captured && T.slop_out && tw_in(r, T.px, T.py) && tw_can_hit(T.px, T.py)) {
		double ddx = fabs(T.x - T.px), ddy = fabs(T.y - T.py);
		if ((horiz ? ddx > ddy : ddy >= ddx) && s->max > 0) { T.captured = id; s->fling = s->f.on = false; first = true; }
	}
	if (T.captured == id) {
		double d;
		if (first) {   /* startScrollIfNeeded: mMotionCorrection = touch slop, the list does not jump by the slop */
			double raw = horiz ? T.x - T.px : T.y - T.py;
			d = raw > 0 ? fmax(0, raw - TW_SLOP) : fmin(0, raw + TW_SLOP);
		} else d = horiz ? T.x - T.prev_x : T.y - T.prev_y;
		s->off -= d;
		if (T.released) {
			float vx, vy; aosp_vt_velocity(&T.vt, &vx, &vy);
			float v = -(horiz ? vx : vy);                    /* the content moves against the finger */
			if (s->off < 0) s->off = 0;
			if (s->off > s->max) s->off = s->max;
			aosp_fling_start(&s->f, now, s->off, v);
			s->fling = s->f.on;
		}
	} else if (s->fling) {
		double pos = s->off;
		if (aosp_fling_pos(&s->f, now, &pos)) {
			s->off = pos;
			if (s->off <= 0 || s->off >= s->max) s->fling = s->f.on = false;   /* reached an end: stop (edge) */
			else tw_animate();
		} else { s->off = pos; s->fling = false; }
	}
	/* a press stops a fling */
	if (T.pressed && tw_in(r, T.px, T.py)) s->fling = s->f.on = false;
	/* mouse wheel */
	if (T.wheel != 0 && tw_in(r, T.wheel_x, T.wheel_y)) { s->off += T.wheel * 4; T.wheel = 0; }
	if (s->off < 0) s->off = 0;
	if (s->off > s->max) s->off = s->max;
	cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr);
	if (T.nclip < 8) T.clip[T.nclip++] = r;
	/* scroll bar while moving (thin holo bar on the right) */
	if ((T.captured == id || s->fling) && s->max > 0 && !horiz) {
		double bh = fmax(30, r.h * r.h / content), by = r.y + (r.h - bh) * (s->off / s->max);
		tw_fill_rect(cr, tw_r(r.x + r.w - 5, by, 3, bh), dark ? 0x80ffffff : 0x80000000);
	}
	return round(s->off);
}
double tw_scroll_begin(cairo_t *cr, int id, tw_rect r, double content_h) { return scroll_common(cr, id, r, content_h, false); }
double tw_hscroll_begin(cairo_t *cr, int id, tw_rect r, double content_w) { return scroll_common(cr, id, r, content_w, true); }
void tw_scroll_end(cairo_t *cr) { cairo_restore(cr); if (T.nclip) T.nclip--; }

/* ------------------------------------------------------------------ text field */
static struct ent { int id; size_t caret; bool all; } E;
int tw_focused(void) { return T.focus; }
void tw_focus(int id) { T.focus = id; E.id = id; E.caret = (size_t)-1; E.all = false; tw_keyboard_show(id != 0); tw_redraw(); }
static size_t u8prev(const char *s, size_t i) { if (!i) return 0; i--; while (i && ((unsigned char)s[i] & 0xc0) == 0x80) i--; return i; }
static size_t u8next(const char *s, size_t i) { if (!s[i]) return i; i++; while (s[i] && ((unsigned char)s[i] & 0xc0) == 0x80) i++; return i; }
struct paste { int id; char *buf; size_t n; bool multi; };
static void paste_done(const char *text, void *ud) {
	struct paste *p = ud;
	if (T.focus == p->id && text) {
		size_t len = strlen(p->buf), c = E.caret > len ? len : E.caret, tl = strlen(text);
		if (E.all) { p->buf[0] = 0; len = 0; c = 0; E.all = false; }
		if (len + tl < p->n) { memmove(p->buf + c + tl, p->buf + c, len - c + 1); memcpy(p->buf + c, text, tl); E.caret = c + tl; }
		if (!p->multi) for (char *q = p->buf; *q; q++) if (*q == '\n' || *q == '\r') *q = ' ';
	}
	free(p); tw_redraw();
}
static bool entry_pw;
void tw_entry_password(void) { entry_pw = true; }
/* the text shown: the same, or one dot per character (passwords); caret byte offset -> shown offset */
static const char *shown(const char *buf, size_t caret, size_t *scaret, char *tmp, size_t tn, bool pw) {
	if (!pw) { *scaret = caret; return buf; }
	size_t o = 0; *scaret = 0;
	for (size_t i = 0; buf[i] && o + 4 < tn; i++) { if (((unsigned char)buf[i] & 0xC0) == 0x80) continue; if (i < caret) *scaret = o + 3; memcpy(tmp + o, "\u2022", 3); o += 3; }
	tmp[o] = 0; if (!caret) *scaret = 0; return tmp;
}
bool tw_entry(int id, tw_rect r, char *buf, size_t n, const char *hint, double size) {
	bool pw = entry_pw; entry_pw = false;
	extern cairo_t *tw__cr; cairo_t *cr = tw__cr;
	bool focused = T.focus == id, enter = false;
	if (tw_tap(id, r)) { if (!focused) tw_focus(id); else { tw_keyboard_show(true); E.all = false; } focused = true; }
	if (focused) {
		size_t len = strlen(buf); if (E.caret > len) E.caret = len;
		tw_key k;
		while (tw_next_key(&k)) {
			len = strlen(buf);
			if (k.mods == -1) continue;
			if (k.mods & TW_MOD_CTRL) {
				if (k.sym == XKB_KEY_a) E.all = true;
				else if (k.sym == XKB_KEY_c) tw_clip_set(buf);
				else if (k.sym == XKB_KEY_x) { tw_clip_set(buf); buf[0] = 0; E.caret = 0; E.all = false; }
				else if (k.sym == XKB_KEY_v) { struct paste *p = malloc(sizeof *p); *p = (struct paste){ id, buf, n, false }; tw_clip_get(paste_done, p); }
				continue;
			}
			if (k.sym == XKB_KEY_Return || k.sym == XKB_KEY_KP_Enter) { enter = true; continue; }
			if (k.sym == XKB_KEY_BackSpace) {
				if (E.all) { buf[0] = 0; E.caret = 0; E.all = false; }
				else if (E.caret > 0) { size_t p = u8prev(buf, E.caret); memmove(buf + p, buf + E.caret, len - E.caret + 1); E.caret = p; }
				continue;
			}
			if (k.sym == XKB_KEY_Delete) { if (E.all) { buf[0] = 0; E.caret = 0; E.all = false; } else if (E.caret < len) { size_t q = u8next(buf, E.caret); memmove(buf + E.caret, buf + q, len - q + 1); } continue; }
			if (k.sym == XKB_KEY_Left) { E.all = false; E.caret = u8prev(buf, E.caret); continue; }
			if (k.sym == XKB_KEY_Right) { E.all = false; E.caret = u8next(buf, E.caret); continue; }
			if (k.sym == XKB_KEY_Home) { E.all = false; E.caret = 0; continue; }
			if (k.sym == XKB_KEY_End) { E.all = false; E.caret = len; continue; }
			if (k.text[0]) {
				if (E.all) { buf[0] = 0; len = 0; E.caret = 0; E.all = false; }
				size_t tl = strlen(k.text);
				if (len + tl < n) { memmove(buf + E.caret + tl, buf + E.caret, len - E.caret + 1); memcpy(buf + E.caret, k.text, tl); E.caret += tl; }
			}
		}
	}
	if (cr) {
		if (tw__adw) { tw_round_rect(cr, tw_r(r.x + 1, r.y + 4, r.w - 2, r.h - 8), PAL.r); tw_rgb(cr, dark ? 0x18ffffff : 0x14000000); cairo_fill(cr);
			if (focused) { tw_round_rect(cr, tw_r(r.x + 1, r.y + 4, r.w - 2, r.h - 8), PAL.r); tw_rgb(cr, (0x80000000 | PAL.accent)); cairo_set_line_width(cr, 2); cairo_stroke(cr); } }
		else if (!tw_9(cr, fw(focused ? "ics-framework/textfield_activated_holo_%s" : "ics-framework/textfield_default_holo_%s"), r)) {
			tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 3, r.w, focused ? 2 : 1), focused ? HOLO : 0x808080);
		}
		tw_rect tr = tw_r(r.x + 8, r.y, r.w - 16, r.h);
		cairo_save(cr); cairo_rectangle(cr, tr.x - 2, tr.y, tr.w + 4, tr.h); cairo_clip(cr);
		tw_unflip(cr, tr.x, tr.w); tw__unflipped++;   /* a mirrored app: the field's text, caret and selection in their own direction */
		if (!buf[0] && hint) tw_text(cr, hint, tr, size, FG2, TW_MIDDLE);
		else {
			char mt[1024]; size_t sc; const char *sb = shown(buf, E.caret > strlen(buf) ? strlen(buf) : E.caret, &sc, mt, sizeof mt, pw);
			double tw = tw_text_w(sb, size, 0), shift = 0;
			size_t c = sc > strlen(sb) ? strlen(sb) : sc;
			double cx = focused ? tw_text_caret_x(sb, c, size, 0) : 0;
			bool rtl = tw_text_rtl(sb);
			if (rtl && tw < tr.w - 4) shift = -(tr.w - 4 - tw);          /* right to left: the text stands at the right */
			else if (rtl) { shift = tw - tr.w + 4; if (cx - shift < 0) shift = cx; }   /* long: keep the caret in view */
			else if (cx > tr.w - 4) shift = cx - tr.w + 4;
			if (E.all && focused) tw_fill_rect(cr, tw_r(tr.x - shift, r.y + r.h / 2 - size * 0.7, tw, size * 1.4), 0x8033b5e5);
			tw_text(cr, sb, tw_r(tr.x - shift, tr.y, tw + 10, tr.h), size, FG, TW_MIDDLE | TW_NOELLIPSIS);
			if (focused && fmod(tw_now(), 1000) < 600) tw_fill_rect(cr, tw_r(tr.x - shift + cx, r.y + r.h / 2 - size * 0.65, 2, size * 1.3), HOLO);
		}
		if (focused && !buf[0] && fmod(tw_now(), 1000) < 600) tw_fill_rect(cr, tw_r(tr.x, r.y + r.h / 2 - size * 0.65, 2, size * 1.3), HOLO);
		/* (an empty field: the caret at the start side of the keyboard's language is not known here; left as Android 4) */
		tw__unflipped--;
		cairo_restore(cr);
		static unsigned blink; if (focused && !blink) blink = tw_timer(500, true, (void (*)(void *))tw_redraw, NULL);
		if (!T.focus && blink) { tw_timer_stop(blink); blink = 0; }
	}
	return enter;
}

/* ------------------------------------------------------------------ widgets */
cairo_t *tw__cr;   /* the frame's cairo, for tw_entry */
void tw_background(cairo_t *cr) {
	tw__cr = cr;
	if (tw__adw) { tw_rgb(cr, AW_BG); cairo_paint(cr); return; }
	tw_rgb(cr, dark ? 0x000000 : 0xf2f2f2); cairo_paint(cr);
	/* the ICS window background is a soft gradient */
	if (dark) {
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, tw_h());
		cairo_pattern_add_color_stop_rgb(p, 0, 0.12, 0.12, 0.13); cairo_pattern_add_color_stop_rgb(p, 1, 0.02, 0.02, 0.02);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p);
	}
}
bool tw_button(int id, cairo_t *cr, tw_rect r, const char *label) {
	bool hit = tw_tap(id, r), pr = tw_held(id, r);
	if (tw__adw) {
		tw_rect b = tw_r(r.x + 2, r.y + 3, r.w - 4, r.h - 6);
		tw_round_rect(cr, b, PAL.r); tw_rgb(cr, pr ? AW_BTNP : AW_BTN); cairo_fill(cr);
		if (BR) { tw_round_rect(cr, tw_r(b.x + 0.5, b.y + 0.5, b.w - 1, b.h - 1), PAL.r); tw_rgb(cr, pr ? PAL.accent : BR_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr); }
		tw_text(cr, label, tw_r(r.x + 6, r.y, r.w - 12, r.h), BR ? 15 : 16, tw_c(TW_C_FG), TW_CENTER | TW_MIDDLE | (BR ? 0 : TW_BOLD));
		return hit;
	}
	if (!tw_9(cr, fw(pr ? "ics-framework/tw_btn_default_pressed_holo_%s" : "ics-framework/tw_btn_default_normal_holo_%s"), r)) {
		tw_round_rect(cr, r, 4); tw_rgb(cr, pr ? HOLO : (dark ? 0x3a3d40 : 0xdedede)); cairo_fill(cr);
	}
	tw_text(cr, label, tw_r(r.x + 6, r.y, r.w - 12, r.h), 17, FG, TW_CENTER | TW_MIDDLE);
	return hit;
}
bool tw_icon_button(int id, cairo_t *cr, tw_rect r, const char *pic) {
	bool hit = tw_tap(id, r);
	if (tw_held(id, r)) {
		if (tw__adw) { tw_round_rect(cr, tw_r(r.x + 2, r.y + 2, r.w - 4, r.h - 4), PAL.r); tw_rgb(cr, BR ? (0x40000000 | PAL.accent) : AW_BTNP); cairo_fill(cr); }
		else if (!tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), r)) tw_fill_rect(cr, r, 0x5933b5e5);
	}
	if (pic) tw_pic_fit(cr, pic, r);
	return hit;
}
bool tw_check(int id, cairo_t *cr, tw_rect r, bool *on) {
	bool hit = tw_tap(id, r); if (hit) *on = !*on;
	if (tw__adw) {
		double sz = BR ? 18 : 22, x = r.x + (r.w - sz) / 2, y = r.y + (r.h - sz) / 2;
		if (BR) {   /* Breeze: a framed square, the blue tick inside */
			tw_round_rect(cr, tw_r(x + 0.5, y + 0.5, sz - 1, sz - 1), 2); tw_rgb(cr, PAL.btn); cairo_fill_preserve(cr); tw_rgb(cr, *on ? PAL.accent : BR_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
			if (*on) { tw_rgb(cr, PAL.accent); cairo_set_line_width(cr, 2.2); cairo_move_to(cr, x + 4, y + 9.5); cairo_line_to(cr, x + 7.5, y + 13); cairo_line_to(cr, x + 14, y + 5.5); cairo_stroke(cr); }
			return hit;
		}
		tw_round_rect(cr, tw_r(x, y, sz, sz), 5);
		if (*on) { tw_rgb(cr, HOLO); cairo_fill(cr); tw_rgb(cr, 0xffffff); cairo_set_line_width(cr, 2.5); cairo_move_to(cr, x + 5, y + 11.5); cairo_line_to(cr, x + 9.5, y + 16); cairo_line_to(cr, x + 17, y + 7); cairo_stroke(cr); }
		else { tw_rgb(cr, dark ? 0x80ffffff : 0x50000000); cairo_set_line_width(cr, 2); cairo_stroke(cr); }
		return hit;
	}
	char n[120]; snprintf(n, sizeof n, "ics-framework/tw_btn_check_%s_holo_%s", *on ? "on" : "off", TH);
	if (!tw_pic_fit(cr, n, r)) { tw_rgb(cr, *on ? HOLO : 0x808080); cairo_rectangle(cr, r.x + r.w / 2 - 10, r.y + r.h / 2 - 10, 20, 20); if (*on) cairo_fill(cr); else { cairo_set_line_width(cr, 2); cairo_stroke(cr); } }
	return hit;
}
bool tw_switch(int id, cairo_t *cr, tw_rect r, bool *on) {
	bool hit = tw_tap(id, r); if (hit) *on = !*on;
	if (BR) {   /* Breeze switch: a slim track, a white knob with a frame */
		double w = 36, h = 18; tw_rect b = tw_r(r.x + r.w - w - 8, r.y + (r.h - h) / 2, w, h);
		tw_round_rect(cr, b, h / 2); tw_rgb(cr, *on ? PAL.accent : (dark ? 0x4d5257 : 0xc8cbce)); cairo_fill(cr);
		double kx = *on ? b.x + w - h / 2 : b.x + h / 2;
		cairo_new_sub_path(cr); cairo_arc(cr, kx, b.y + h / 2, h / 2 + 1, 0, 2 * M_PI); tw_rgb(cr, dark ? 0x31363b : 0xfcfcfc); cairo_fill_preserve(cr);
		tw_rgb(cr, *on ? PAL.accent : BR_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
		return hit;
	}
	if (tw__adw) {   /* GNOME switch: a pill, the knob slides */
		double w = 50, h = 28; tw_rect b = tw_r(r.x + r.w - w - 4, r.y + (r.h - h) / 2, w, h);
		tw_round_rect(cr, b, h / 2); tw_rgb(cr, *on ? HOLO : (dark ? 0x545454 : 0xc0bfbc)); cairo_fill(cr);
		double kx = *on ? b.x + w - h / 2 : b.x + h / 2;
		cairo_new_sub_path(cr); cairo_arc(cr, kx, b.y + h / 2, h / 2 - 3, 0, 2 * M_PI); tw_rgb(cr, 0xffffff); cairo_fill(cr);
		return hit;
	}
	double w = 96, h = 32; tw_rect b = tw_r(r.x + r.w - w, r.y + (r.h - h) / 2, w, h);
	tw_9(cr, fw("ics-framework/switch_bg_holo_%s"), b);
	tw_rect th = tw_r(*on ? b.x + w / 2 : b.x, b.y, w / 2, h);
	if (!tw_9(cr, *on ? fw("ics-framework/switch_thumb_activated_holo_%s") : fw("ics-framework/switch_thumb_holo_%s"), th)) tw_fill_rect(cr, th, *on ? HOLO : 0x808080);
	tw_text(cr, *on ? "ON" : "OFF", th, 14, *on ? 0xffffff : FG2, TW_CENTER | TW_MIDDLE | TW_BOLD);
	return hit;
}
/* a custom slider: true while the finger that pressed r is down (anywhere), *f = its x across r, 0..1 */
bool tw_track(int id, tw_rect r, double *f) {
	claim(id, r);
	if (T.active == id && T.down) { double nv = (T.x - r.x) / r.w; *f = nv < 0 ? 0 : nv > 1 ? 1 : nv; T.captured = 0; return true; }
	return false;
}
bool tw_slider(int id, cairo_t *cr, tw_rect r, double *v) {
	bool moving = false;
	claim(id, r);
	if (T.active == id && T.down) {
		double nv = (T.x - r.x - 16) / (r.w - 32); nv = nv < 0 ? 0 : nv > 1 ? 1 : nv;
		if (nv != *v) { *v = nv; moving = true; }
		T.captured = 0;
	}
	double cy = r.y + r.h / 2, x0 = r.x + 16, x1 = r.x + r.w - 16, xv = x0 + (x1 - x0) * *v;
	if (tw__adw) {
		tw_round_rect(cr, tw_r(x0, cy - 3, x1 - x0, 6), 3); tw_rgb(cr, dark ? 0x30ffffff : 0x26000000); cairo_fill(cr);
		if (xv > x0 + 3) { tw_round_rect(cr, tw_r(x0, cy - 3, xv - x0, 6), 3); tw_rgb(cr, HOLO); cairo_fill(cr); }
		if (BR) { cairo_new_sub_path(cr); cairo_arc(cr, xv, cy, 9, 0, 2 * M_PI); tw_rgb(cr, dark ? 0x31363b : 0xfcfcfc); cairo_fill_preserve(cr); tw_rgb(cr, PAL.accent); cairo_set_line_width(cr, 1.2); cairo_stroke(cr); return moving; }
		cairo_new_sub_path(cr); cairo_arc(cr, xv, cy + 1, 11, 0, 2 * M_PI); cairo_set_source_rgba(cr, 0, 0, 0, 0.2); cairo_fill(cr);
		cairo_new_sub_path(cr); cairo_arc(cr, xv, cy, 10, 0, 2 * M_PI); tw_rgb(cr, 0xffffff); cairo_fill(cr);
		return moving;
	}
	if (!tw_9(cr, fw("ics-framework/scrubber_track_holo_%s"), tw_r(x0, cy - 6, x1 - x0, 12))) tw_fill_rect(cr, tw_r(x0, cy - 1, x1 - x0, 2), 0x606060);
	if (!tw_9(cr, "ics-framework/scrubber_primary_holo", tw_r(x0, cy - 6, xv - x0, 12))) tw_fill_rect(cr, tw_r(x0, cy - 1, xv - x0, 2), HOLO);
	const char *k = T.active == id && T.down ? "ics-framework/scrubber_control_pressed_holo" : "ics-framework/scrubber_control_normal_holo";
	int kw = tw_img_w(k), kh = tw_img_h(k);
	if (!tw_pic(cr, k, xv - kw / 2.0, cy - kh / 2.0)) { tw_rgb(cr, HOLO); cairo_new_sub_path(cr); cairo_arc(cr, xv, cy, 9, 0, 2 * M_PI); cairo_fill(cr); }
	return moving;
}
void tw_progress(cairo_t *cr, tw_rect r, double v) {
	if (tw__adw) { r = tw_r(r.x, r.y + r.h / 2 - 3, r.w, 6); tw_round_rect(cr, r, 3); tw_rgb(cr, dark ? 0x30ffffff : 0x26000000); cairo_fill(cr); }
	else if (!tw_9(cr, fw("ics-framework/progress_bg_holo_%s"), r)) tw_fill_rect(cr, r, 0x40808080);
	if (v < 0) {   /* busy: a moving holo segment */
		double t = fmod(tw_now() / 1500.0, 1.0), x = r.x + (r.w + r.w / 3) * t - r.w / 3;
		cairo_save(cr); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_clip(cr); tw_fill_rect(cr, tw_r(x, r.y, r.w / 3, r.h), HOLO); cairo_restore(cr);
		tw_animate(); return;
	}
	tw_rect p = tw_r(r.x, r.y, r.w * fmin(1, fmax(0, v)), r.h);
	if (tw__adw) { if (p.w > 1) { tw_round_rect(cr, p, fmin(3, p.w / 2)); tw_rgb(cr, HOLO); cairo_fill(cr); } return; }
	if (!tw_9(cr, fw("ics-framework/progress_primary_holo_%s"), p)) tw_fill_rect(cr, p, HOLO);
}
void tw_spinner(cairo_t *cr, double cx, double cy, double size) {
	double a = fmod(tw_now() / 1000.0, 1.0) * 2 * M_PI;
	cairo_surface_t *o = tw_img("ics-framework/spinner_76_outer_holo"), *in = tw_img("ics-framework/spinner_76_inner_holo");
	if (o && in) {
		double k = size / cairo_image_surface_get_width(o);
		for (int i = 0; i < 2; i++) {
			cairo_save(cr); cairo_translate(cr, cx, cy); cairo_rotate(cr, i ? -a : a); cairo_scale(cr, k, k);
			cairo_surface_t *s = i ? in : o; cairo_set_source_surface(cr, s, -cairo_image_surface_get_width(s) / 2.0, -cairo_image_surface_get_height(s) / 2.0);
			cairo_paint(cr); cairo_restore(cr);
		}
	} else { tw_rgb(cr, HOLO); cairo_set_line_width(cr, size / 10); cairo_arc(cr, cx, cy, size / 2.5, a, a + 4.5); cairo_stroke(cr); }
	tw_animate();
}

/* action bar */
static double ab_right;   /* x where the next action icon goes */
bool tw_actionbar(cairo_t *cr, const char *icon, const char *title, bool up) {
	tw_rect r = tw_r(0, 0, tw_w(), TW_AB_H);
	if (tw__adw) {   /* GNOME: a header bar, the title in the middle; Plasma: a toolbar, the title at the start */
		tw_fill_rect(cr, r, AW_HB); tw_fill_rect(cr, tw_r(0, TW_AB_H - 1, tw_w(), 1), BR ? BR_LINE : (dark ? 0x5c000000 : 0x1f000006));
		ab_right = tw_w(); bool tapped = false; uint32_t fg = tw_c(TW_C_FG);
		double x = 8;
		if (up) {
			tw_rect b = tw_r(6, 8, 40, TW_AB_H - 16); tapped = tw_tap(tw_id("tw-ab-up", 0), b);
			if (tw_held(tw_id("tw-ab-up", 0), b)) { tw_round_rect(cr, b, PAL.r); tw_rgb(cr, BR ? (0x40000000 | PAL.accent) : AW_BTNP); cairo_fill(cr); }
			if (!tw_sym(cr, "go-previous", b, fg)) { tw_rgb(cr, fg); cairo_set_line_width(cr, 2.2); cairo_move_to(cr, b.x + 23, b.y + b.h / 2 - 7); cairo_line_to(cr, b.x + 16, b.y + b.h / 2); cairo_line_to(cr, b.x + 23, b.y + b.h / 2 + 7); cairo_stroke(cr); }
			x = 52;
		}
		if (BR) {   /* the app's icon (its own, allowed) then the title, like a KDE window */
			if (icon && tw_img(icon)) { tw_pic_fit(cr, icon, tw_r(x, 12, 32, 32)); x += 40; }
			if (title) tw_text(cr, title, tw_r(x, 0, tw_w() / 2.0, TW_AB_H), 15, fg, TW_MIDDLE);
		} else if (title) tw_text(cr, title, tw_r(tw_w() * 0.2, 0, tw_w() * 0.6, TW_AB_H), 15, fg, TW_MIDDLE | TW_CENTER | TW_BOLD);
		return tapped;
	}
	if (!tw_9(cr, fw("ics-framework/ab_solid_%s_holo"), r)) tw_fill_rect(cr, r, dark ? 0x222222 : 0xe8e8e8);
	ab_right = tw_w();
	double x = 4; tw_rect hit = tw_r(0, 0, 0, TW_AB_H);
	if (up) { tw_pic(cr, fw("ics-framework/ic_ab_back_holo_%s"), x, (TW_AB_H - tw_img_h(fw("ics-framework/ic_ab_back_holo_%s"))) / 2.0); x += 16; }
	if (icon) { tw_pic_fit(cr, icon, tw_r(x, 8, 40, 40)); x += 46; }
	hit.w = x + (title ? fmin(tw_text_w(title, 19, 0), tw_w() / 2.0) : 0) + 8;
	bool tapped = up && tw_tap(tw_id("tw-ab-up", 0), hit);
	if (up && tw_held(tw_id("tw-ab-up", 0), hit)) tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), hit);
	if (title) tw_text(cr, title, tw_r(x + 4, 0, tw_w() / 2.0, TW_AB_H), 19, FG, TW_MIDDLE);
	return tapped;
}
bool tw_ab_action(int id, cairo_t *cr, int slot, const char *pic) {
	tw_rect r = tw_r(tw_w() - 64 * (slot + 1), 0, 64, TW_AB_H);
	(void)ab_right;
	bool hit = tw_tap(id, r);
	if (tw_held(id, r)) { if (tw__adw) { tw_round_rect(cr, tw_r(r.x + 8, r.y + 8, r.w - 16, r.h - 16), 6); tw_rgb(cr, AW_BTNP); cairo_fill(cr); } else tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), r); }
	tw_pic_fit(cr, pic, tw_r(r.x + 14, r.y + 10, 36, 36));
	return hit;
}
bool tw_ab_overflow(int id, cairo_t *cr) { return tw_ab_action(id, cr, 0, fw("ics-framework/ic_menu_moreoverflow_normal_holo_%s")); }

bool tw_row(int id, cairo_t *cr, tw_rect r) {
	bool hit = tw_tap(id, r);
	if (tw_held(id, r)) { if (tw__adw) tw_fill_rect(cr, r, BR ? (0x40000000 | PAL.accent) : (dark ? 0x18ffffff : 0x14000000)); else if (!tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), r)) tw_fill_rect(cr, r, 0x5933b5e5); }
	tw_divider(cr, r.x, r.y + r.h - 1, r.w);
	return hit;
}
void tw_divider(cairo_t *cr, double x, double y, double w) {
	if (tw__adw) { tw_fill_rect(cr, tw_r(x, y, w, 1), BR ? (dark ? 0x18ffffff : 0x20000000) : AW_LINE); return; }
	if (!tw_9(cr, fw("ics-framework/list_divider_holo_%s"), tw_r(x, y, w, 1))) tw_fill_rect(cr, tw_r(x, y, w, 1), dark ? 0x30ffffff : 0x30000000);
}
void tw_section(cairo_t *cr, tw_rect r, const char *title) {
	if (BR) {   /* Kirigami heading: the text, a thin line after it */
		double tw_ = tw_text_w(title, 15, TW_BOLD);
		tw_text(cr, title, tw_r(r.x + 12, r.y, r.w - 24, r.h), 15, tw_c(TW_C_FG), TW_MIDDLE | TW_BOLD);
		if (r.x + 24 + tw_ < r.x + r.w - 12) tw_fill_rect(cr, tw_r(r.x + 24 + tw_, r.y + r.h / 2, r.w - 36 - tw_, 1), BR_LINE);
		return;
	}
	if (tw__adw) { tw_text(cr, title, tw_r(r.x + 12, r.y, r.w - 24, r.h), 15, dark ? 0xdedede : 0x3d3d3d, TW_MIDDLE | TW_BOLD); return; }
	tw_text(cr, title, tw_r(r.x + 8, r.y, r.w - 16, r.h - 4), 14, HOLO, TW_MIDDLE | TW_BOLD);
	if (!tw_9(cr, fw("ics-framework/list_section_divider_holo_%s"), tw_r(r.x, r.y + r.h - 4, r.w, 4))) tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 2, r.w, 2), HOLO);
}

/* when did this menu / dialog open: a touch that began before it (the one that opened it) must not close it */
static struct { bool *key; double t; } opened[16];
static double opened_at(bool *open) {
	for (int i = 0; i < 16; i++) if (opened[i].key == open) return opened[i].t;
	for (int i = 0; i < 16; i++) if (!opened[i].key) { opened[i].key = open; opened[i].t = tw_now(); return opened[i].t; }
	opened[0].key = open; opened[0].t = tw_now(); return opened[0].t;
}
/* a result consumes the release, so a dialog opened by it in the same frame does not see it too */
static void closed(bool *open) { tw_redraw(); T.released = false; T.active = 0; for (int i = 0; i < 16; i++) if (opened[i].key == open) opened[i].key = NULL; }
static bool fresh_press(bool *open) { return T.press_t > opened_at(open); }

/* pop-up menu (holo dropdown panel) */
int tw_menu(cairo_t *cr, bool *open, double x, double y, const char **items, int n) {
	if (!*open) return -1;
	double w = 0; for (int i = 0; i < n; i++) w = fmax(w, tw_text_w(items[i], 18, 0));
	w = fmax(220, w + 48); double ih = 56, h = ih * n + 8;
	if (x + w > tw_w() - 4) x = tw_w() - 4 - w;
	if (y + h > tw_h() - 4) y = fmax(4, tw_h() - 4 - h);
	tw_rect r = tw_r(x, y, w, h);
	tw_layer_push(tw_r(0, 0, tw_w(), tw_h()));
	int res = -1; opened_at(open);
	if (tw__adw) { cairo_set_source_rgba(cr, 0, 0, 0, 0.25); tw_round_rect(cr, tw_r(r.x - 1, r.y, r.w + 2, r.h + 3), PAL.r2); cairo_fill(cr); tw_round_rect(cr, r, PAL.r2); tw_rgb(cr, PAL.card); cairo_fill(cr); }
	else if (!tw_9(cr, fw("ics-framework/menu_dropdown_panel_holo_%s"), tw_r(r.x - 8, r.y - 8, r.w + 16, r.h + 16))) { tw_fill_rect(cr, r, dark ? 0x282828 : 0xfafafa); }
	for (int i = 0; i < n; i++) {
		tw_rect ir = tw_r(r.x, r.y + 4 + i * ih, r.w, ih);
		int id = tw_id("tw-menu", (int)((intptr_t)open * 64) + i);
		if (tw_held(id, ir)) { if (tw__adw) { tw_round_rect(cr, tw_r(ir.x + 4, ir.y + 2, ir.w - 8, ir.h - 4), PAL.r); tw_rgb(cr, BR ? (0x40000000 | PAL.accent) : AW_BTNP); cairo_fill(cr); } else tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), ir); }
		if (tw_tap(id, ir)) res = i;
		tw_text(cr, items[i], tw_r(ir.x + 16, ir.y, ir.w - 32, ir.h), tw__adw ? 16 : 18, tw_c(TW_C_FG), TW_MIDDLE);
		if (i < n - 1) tw_divider(cr, ir.x + 8, ir.y + ih - 1, ir.w - 16);
	}
	/* a tap outside closes */
	if (res < 0 && T.released && !tw_in(r, T.px, T.py) && fresh_press(open)) res = -2;
	tw_layer_pop();
	if (res != -1) { *open = false; closed(open); }
	return res;
}

static int dialog_common(cairo_t *cr, bool *open, const char *title, const char *msg, const char **buttons, int nb, const char **items, int ni, int sel) {
	if (!*open) return -1;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_paint(cr);
	double w = fmin(tw_w() - 40, 480), mh = msg ? tw_text_h(msg, w - 48, 17, 0) + 32 : 0, ih = 60;
	double lh = ni ? fmin(ni * ih, tw_h() * 0.55) : 0;
	double h = 64 + mh + lh + (nb ? 64 : 8);
	tw_rect r = tw_r((tw_w() - w) / 2, (tw_h() - h) / 2, w, h);
	opened_at(open);
	tw_layer_push(tw_r(0, 0, tw_w(), tw_h()));
	if (BR) {   /* a Plasma dialog: a framed window, the title at the start */
		tw_round_rect(cr, r, PAL.r2); tw_rgb(cr, PAL.card); cairo_fill_preserve(cr); tw_rgb(cr, BR_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
		tw_text(cr, title, tw_r(r.x + 20, r.y + 4, r.w - 40, 56), 17, tw_c(TW_C_FG), TW_MIDDLE | TW_BOLD);
	} else if (tw__adw) {   /* a GNOME dialog: rounded card, the title in the middle, no blue line */
		tw_round_rect(cr, r, PAL.r2 + 2); tw_rgb(cr, PAL.card); cairo_fill(cr);
		tw_text(cr, title, tw_r(r.x + 20, r.y + 4, r.w - 40, 56), 18, FG, TW_MIDDLE | TW_CENTER | TW_BOLD);
	} else {
	if (!tw_9(cr, fw("ics-framework/dialog_full_holo_%s"), tw_r(r.x - 12, r.y - 12, r.w + 24, r.h + 24))) tw_fill_rect(cr, r, dark ? 0x282b2e : 0xf7f7f7);
	tw_text(cr, title, tw_r(r.x + 20, r.y, r.w - 40, 60), 21, HOLO, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(r.x, r.y + 60, r.w, 2), HOLO);
	}
	double y = r.y + 64; int res = -1;
	if (msg) { tw_text(cr, msg, tw_r(r.x + 24, y + 14, r.w - 48, mh), 17, FG, TW_WRAP); y += mh; }
	if (ni) {
		tw_rect lr = tw_r(r.x, y, r.w, lh);
		double off = tw_scroll_begin(cr, tw_id("tw-dlist", (int)((intptr_t)open * 64)), lr, ni * ih);
		for (int i = 0; i < ni; i++) {
			tw_rect ir = tw_r(r.x, y + i * ih - off, r.w, ih);
			if (ir.y + ir.h < lr.y || ir.y > lr.y + lr.h) continue;
			if (tw_row(tw_id("tw-dlist", (int)((intptr_t)open * 64) + i + 1), cr, ir)) res = i;
			tw_text(cr, items[i], tw_r(ir.x + 24, ir.y, ir.w - 90, ir.h), 18, FG, TW_MIDDLE);
			if (sel >= -1 && sel != -3) {
				if (tw__adw) { double cx = ir.x + ir.w - 40, cy = ir.y + ir.h / 2;
					cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, 10, 0, 2 * M_PI); if (i == sel) { tw_rgb(cr, HOLO); cairo_fill(cr); cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, 4, 0, 2 * M_PI); tw_rgb(cr, 0xffffff); cairo_fill(cr); }
					else { tw_rgb(cr, dark ? 0x80ffffff : 0x50000000); cairo_set_line_width(cr, 2); cairo_stroke(cr); } }
				else { char n[120]; snprintf(n, sizeof n, "ics-framework/tw_btn_radio_%s_holo_%s", i == sel ? "on" : "off", TH);
				tw_pic_fit(cr, n, tw_r(ir.x + ir.w - 64, ir.y, 48, ir.h)); }
			}
		}
		tw_scroll_end(cr); y += lh;
	}
	if (nb && BR) {   /* Plasma: push buttons at the end, the last one the default */
		double bw = 110, bx = r.x + r.w - 16 - nb * (bw + 8) + 8;
		for (int i = 0; i < nb; i++) {
			int id = tw_id("tw-dbtn", (int)((intptr_t)open * 64) + i);
			if (tw_look_button(id, cr, tw_r(bx + i * (bw + 8), y + 12, bw, 40), buttons[i], i == nb - 1 && !ni ? TW_BTN_SUGGESTED : TW_BTN_NORMAL)) res = ni ? -2 : i;
		}
		nb = 0;
	}
	if (nb) {
		tw_fill_rect(cr, tw_r(r.x, y, r.w, 1), dark ? 0x30ffffff : 0x30000000);
		double bw = r.w / nb;
		for (int i = 0; i < nb; i++) {
			tw_rect br = tw_r(r.x + i * bw, y + 1, bw, 62);
			int id = tw_id("tw-dbtn", (int)((intptr_t)open * 64) + i);
			if (tw_held(id, br)) { if (tw__adw) tw_fill_rect(cr, br, AW_BTNP); else tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), br); }
			if (tw_tap(id, br)) res = ni ? -2 : i;   /* list dialogs: the button is Cancel */
			tw_text(cr, buttons[i], br, 17, FG, TW_CENTER | TW_MIDDLE);
			if (i) tw_fill_rect(cr, tw_r(br.x, br.y + 8, 1, br.h - 16), dark ? 0x30ffffff : 0x30000000);
		}
	}
	if (res < 0 && T.released && T.active == 0 && !tw_in(r, T.px, T.py) && !T.slop_out && fresh_press(open)) res = -2;
	tw_layer_pop();
	if (res != -1) { *open = false; closed(open); }
	return res;
}
int tw_dialog(cairo_t *cr, bool *open, const char *title, const char *msg, const char **b, int nb) { return dialog_common(cr, open, title, msg, b, nb, NULL, 0, -3); }
int tw_dialog_list(cairo_t *cr, bool *open, const char *title, const char **items, int n, int sel) {
	static const char *cancel[] = { "Cancel" };
	return dialog_common(cr, open, title, NULL, cancel, 1, items, n, sel);
}

/* toast */
static char toast_msg[256]; static double toast_t;
void tw_toast(const char *msg) { snprintf(toast_msg, sizeof toast_msg, "%s", msg); toast_t = tw_now(); tw_redraw(); }
void tw_toast_draw(cairo_t *cr) {
	if (!toast_msg[0]) return;
	double age = tw_now() - toast_t;
	if (age > 2500) { toast_msg[0] = 0; return; }
	double a = age < 150 ? age / 150 : age > 2200 ? (2500 - age) / 300 : 1;
	double w = fmin(tw_w() - 60, tw_text_w(toast_msg, 17, 0) + 48), h = tw_text_h(toast_msg, w - 48, 17, 0) + 28;
	tw_rect r = tw_r((tw_w() - w) / 2, tw_h() - h - 70, w, h);
	cairo_push_group(cr);
	if (!tw_9(cr, "ics-framework/toast_frame", r)) { tw_round_rect(cr, r, 6); tw_rgb(cr, 0xe0202020); cairo_fill(cr); }
	tw_text(cr, toast_msg, tw_r(r.x + 24, r.y + 14, r.w - 48, h), 17, 0xffffff, TW_CENTER | TW_WRAP);
	cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, a);
	tw_animate();
}

/* ------------------------------------------------------------------ multi-line text (memo paper, notes) */
#include <pango/pangocairo.h>
PangoLayout *tw__layout(const char *s, double size, int flags, double w);
static struct { int id; double off; } ta_scroll[16];
static double *ta_off(int id) {
	for (int i = 0; i < 16; i++) if (ta_scroll[i].id == id) return &ta_scroll[i].off;
	for (int i = 0; i < 16; i++) if (!ta_scroll[i].id) { ta_scroll[i].id = id; ta_scroll[i].off = 0; return &ta_scroll[i].off; }
	return &ta_scroll[0].off;
}
bool tw_textarea(int id, tw_rect r, char *buf, size_t n, const char *hint, double size, double lh, uint32_t color) {
	extern cairo_t *tw__cr; cairo_t *cr = tw__cr;
	bool focused = T.focus == id, changed = false;
	double *off = ta_off(id);
	PangoLayout *ly = tw__layout(buf, size, TW_WRAP, r.w);
	int nl = pango_layout_get_line_count(ly);
	double content = nl * lh, maxoff = content + lh > r.h ? content + lh - r.h : 0;
	/* drag scrolls the text; a tap puts the caret there */
	double dy;
	if (tw_drag(id, r, NULL, &dy) && T.slop_out) { *off -= dy; tw_redraw(); }
	if (*off > maxoff) *off = maxoff;
	if (*off < 0) *off = 0;
	if (tw_tap(id, r)) {
		if (!focused) { T.focus = id; E.id = id; E.all = false; tw_keyboard_show(true); tw_redraw(); }
		else tw_keyboard_show(true);
		focused = true; E.all = false;
		int line = (int)((T.y - r.y + *off) / lh);
		if (line >= nl) E.caret = strlen(buf);
		else {
			if (line < 0) line = 0;
			PangoLayoutLine *pl = pango_layout_get_line_readonly(ly, line);
			int idx, trail; pango_layout_line_x_to_index(pl, (int)((T.x - r.x) * PANGO_SCALE), &idx, &trail);
			while (trail-- > 0) idx = u8next(buf, idx);
			E.caret = idx;
		}
	}
	if (focused) {
		size_t len = strlen(buf); if (E.caret > len) E.caret = len;
		tw_key k;
		while (tw_next_key(&k)) {
			len = strlen(buf);
			if (k.mods == -1) continue;
			if (k.mods & TW_MOD_CTRL) {
				if (k.sym == XKB_KEY_a) E.all = true;
				else if (k.sym == XKB_KEY_c) tw_clip_set(buf);
				else if (k.sym == XKB_KEY_x) { tw_clip_set(buf); buf[0] = 0; E.caret = 0; E.all = false; changed = true; }
				else if (k.sym == XKB_KEY_v) { struct paste *p = malloc(sizeof *p); *p = (struct paste){ id, buf, n, true }; tw_clip_get(paste_done, p); changed = true; }
				continue;
			}
			const char *ins = k.text;
			if (k.sym == XKB_KEY_Return || k.sym == XKB_KEY_KP_Enter) ins = "\n";
			if (k.sym == XKB_KEY_BackSpace) {
				if (E.all) { buf[0] = 0; E.caret = 0; E.all = false; }
				else if (E.caret > 0) { size_t p = u8prev(buf, E.caret); memmove(buf + p, buf + E.caret, len - E.caret + 1); E.caret = p; }
				changed = true; continue;
			}
			if (k.sym == XKB_KEY_Delete) { if (E.all) { buf[0] = 0; E.caret = 0; E.all = false; } else if (E.caret < len) { size_t q = u8next(buf, E.caret); memmove(buf + E.caret, buf + q, len - q + 1); } changed = true; continue; }
			if (k.sym == XKB_KEY_Left) { E.all = false; E.caret = u8prev(buf, E.caret); continue; }
			if (k.sym == XKB_KEY_Right) { E.all = false; E.caret = u8next(buf, E.caret); continue; }
			if (k.sym == XKB_KEY_Up || k.sym == XKB_KEY_Down || k.sym == XKB_KEY_Home || k.sym == XKB_KEY_End) {
				E.all = false;
				PangoLayout *l2 = tw__layout(buf, size, TW_WRAP, r.w);
				int line, x; pango_layout_index_to_line_x(l2, (int)E.caret, 0, &line, &x);
				int target = k.sym == XKB_KEY_Up ? line - 1 : k.sym == XKB_KEY_Down ? line + 1 : line;
				int cnt = pango_layout_get_line_count(l2);
				if (target < 0) E.caret = 0;
				else if (target >= cnt) E.caret = strlen(buf);
				else {
					PangoLayoutLine *pl = pango_layout_get_line_readonly(l2, target);
					if (k.sym == XKB_KEY_Home) E.caret = pl->start_index;
					else if (k.sym == XKB_KEY_End) { size_t e = pl->start_index + pl->length; if (e > pl->start_index && buf[e - 1] == '\n') e--; E.caret = e; }
					else { int idx, trail; pango_layout_line_x_to_index(pl, x, &idx, &trail); while (trail-- > 0) idx = u8next(buf, idx); E.caret = idx; }
				}
				g_object_unref(l2); continue;
			}
			if (ins[0]) {
				if (E.all) { buf[0] = 0; len = 0; E.caret = 0; E.all = false; }
				size_t tl = strlen(ins);
				if (len + tl < n) { memmove(buf + E.caret + tl, buf + E.caret, len - E.caret + 1); memcpy(buf + E.caret, ins, tl); E.caret += tl; changed = true; }
			}
		}
		if (changed) { g_object_unref(ly); ly = tw__layout(buf, size, TW_WRAP, r.w); nl = pango_layout_get_line_count(ly); }
	}
	/* keep the caret line in view after typing */
	int cline = 0, cx = 0;
	if (focused) {
		pango_layout_index_to_line_x(ly, (int)(E.caret > strlen(buf) ? strlen(buf) : E.caret), 0, &cline, &cx);
		if (changed) {
			if (cline * lh - *off < 0) *off = cline * lh;
			if ((cline + 1) * lh - *off > r.h) *off = (cline + 1) * lh - r.h;
		}
	}
	if (cr) {
		cairo_save(cr); cairo_rectangle(cr, r.x - 2, r.y, r.w + 4, r.h); cairo_clip(cr);
		if (!buf[0] && hint && !focused) tw_text(cr, hint, tw_r(r.x, r.y, r.w, lh), size, 0x99888888, TW_MIDDLE);
		pango_cairo_update_context(cr, pango_layout_get_context(ly));
		tw_rgb(cr, color);
		for (int i = 0; i < nl; i++) {
			double ly0 = r.y + i * lh - *off;
			if (ly0 + lh < r.y || ly0 > r.y + r.h) continue;
			PangoLayoutLine *pl = pango_layout_get_line_readonly(ly, i);
			PangoRectangle lr; pango_layout_line_get_pixel_extents(pl, NULL, &lr);
			double base = ly0 + (lh - lr.height) / 2 - lr.y;   /* centred on its ruled line */
			if (E.all && focused) tw_fill_rect(cr, tw_r(r.x + lr.x, ly0 + 2, lr.width, lh - 4), 0x8033b5e5), tw_rgb(cr, color);
			cairo_move_to(cr, r.x, round(base)); pango_cairo_show_layout_line(cr, pl);
		}
		if (focused && fmod(tw_now(), 1000) < 600)
			tw_fill_rect(cr, tw_r(r.x + cx / (double)PANGO_SCALE, r.y + cline * lh - *off + lh * 0.15, 2, lh * 0.7), HOLO);
		cairo_restore(cr);
		static unsigned blink; if (focused && !blink) blink = tw_timer(500, true, (void (*)(void *))tw_redraw, NULL);
		if (!T.focus && blink) { tw_timer_stop(blink); blink = 0; }
	}
	g_object_unref(ly);
	return changed;
}

/* ------------------------------------------------------------------ number picker (holo: ▲ value ▼, drag to roll) */
static struct { int id; double acc; } np[8];
bool tw_numpick(int id, cairo_t *cr, tw_rect r, int *v, int min, int max, const char *fmt) {
	int old = *v, span = max - min + 1;
	double bh = r.h / 3;
	tw_rect up = tw_r(r.x, r.y, r.w, bh), mid = tw_r(r.x, r.y + bh, r.w, bh), dn = tw_r(r.x, r.y + 2 * bh, r.w, bh);
	int iu = tw_id("np-up", id), idn = tw_id("np-dn", id), im = tw_id("np-mid", id);
	bool hu = tw_held(iu, up), hd = tw_held(idn, dn);
	if (hu) tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), up);
	if (hd) tw_9(cr, fw("ics-framework/list_pressed_holo_%s"), dn);
	tw_pic_fit(cr, fw(hu ? "ics-framework/numberpicker_up_pressed_holo_%s" : "ics-framework/numberpicker_up_normal_holo_%s"), up);
	tw_pic_fit(cr, fw(hd ? "ics-framework/numberpicker_down_pressed_holo_%s" : "ics-framework/numberpicker_down_normal_holo_%s"), dn);
	if (tw_tap(iu, up)) *v = *v + 1 > max ? min : *v + 1;
	if (tw_tap(idn, dn)) *v = *v - 1 < min ? max : *v - 1;
	/* drag on the value: one step per 40 px */
	int slot = 0; for (int i = 0; i < 8; i++) if (np[i].id == id || !np[i].id) { slot = i; break; }
	np[slot].id = id;
	double dy;
	if (tw_drag(im, mid, NULL, &dy)) {
		T.captured = 0;
		np[slot].acc += dy;
		while (np[slot].acc > 40) { np[slot].acc -= 40; *v = *v - 1 < min ? max : *v - 1; }
		while (np[slot].acc < -40) { np[slot].acc += 40; *v = *v + 1 > max ? min : *v + 1; }
	} else np[slot].acc = 0;
	char b[32], p[32], n[32];
	snprintf(b, sizeof b, fmt, *v);
	snprintf(p, sizeof p, fmt, (*v - 1 - min + span) % span + min); snprintf(n, sizeof n, fmt, (*v + 1 - min) % span + min);
	tw_fill_rect(cr, tw_r(mid.x + 6, mid.y, mid.w - 12, 2), HOLO); tw_fill_rect(cr, tw_r(mid.x + 6, mid.y + mid.h - 2, mid.w - 12, 2), HOLO);
	tw_text(cr, b, mid, bh * 0.55, FG, TW_CENTER | TW_MIDDLE);
	(void)p; (void)n;
	return *v != old;
}
