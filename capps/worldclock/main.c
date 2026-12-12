/* TabWizDE World clock — the P3110 World clock: title bar (add, delete), the time-zone ruler, the whole map with the
 * night side and the cities' flags, the city boxes along the bottom; tap a box or a flag for the city box on the map.
 * Pictures: ics-worldclock of the firmware. Cities live in desktop.conf (worldclocks=Name|Zone|lat|lon;...), the home
 * screen widget reads the same line. Places are found with goya-weather --search (Open-Meteo). */
#define _GNU_SOURCE
#include "tw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WC "ics-worldclock/"
#define DEFAULT "London|Europe/London|51.5|-0.1;New York|America/New_York|40.7|-74.0;Dubai|Asia/Dubai|25.2|55.3;Tokyo|Asia/Tokyo|35.7|139.7"
typedef struct { char name[100], tz[64]; double lat, lon; } city;
static city C[24]; static int NC;
static int sel = -1; static bool delmode;

static void load(void) {
	NC = 0; char b[4096]; snprintf(b, sizeof b, "%s", tw_cfg("worldclocks", DEFAULT));
	char *save = NULL;
	for (char *t = strtok_r(b, ";", &save); t && NC < 24; t = strtok_r(NULL, ";", &save)) {
		char *p[4]; int n = 0; char *s2 = NULL;
		for (char *f = strtok_r(t, "|", &s2); f && n < 4; f = strtok_r(NULL, "|", &s2)) p[n++] = f;
		if (n != 4) continue;
		snprintf(C[NC].name, sizeof C[NC].name, "%s", p[0]); snprintf(C[NC].tz, sizeof C[NC].tz, "%s", p[1]);
		C[NC].lat = atof(p[2]); C[NC].lon = atof(p[3]); NC++;
	}
}
static void store(void) {
	char b[4096] = ""; size_t o = 0;
	for (int i = 0; i < NC; i++) o += snprintf(b + o, sizeof b - o, "%s%s|%s|%g|%g", i ? ";" : "", C[i].name, C[i].tz, C[i].lat, C[i].lon);
	tw_cfg_set("worldclocks", b);
}
/* the time in a zone */
static struct tm in_zone(const char *tz) {
	char old[128] = ""; const char *o = getenv("TZ"); if (o) snprintf(old, sizeof old, "%s", o);
	setenv("TZ", tz, 1); tzset();
	time_t t = time(NULL); struct tm r; localtime_r(&t, &r);
	if (o) setenv("TZ", old, 1); else unsetenv("TZ");
	tzset(); return r;
}
static bool h24(void) { return tw_cfg("clock24", "1")[0] == '1'; }
static void fmt(char *o, size_t n, const struct tm *t, const char *f) { strftime(o, n, f, t); }

/* flags: zone -> country code (zone.tab) -> country name (iso3166.tab) -> flag_<name> */
static const char *flag_for(const char *tz) {
	static char cache[24][64], key[24][64]; static int nc;
	for (int i = 0; i < nc; i++) if (!strcmp(key[i], tz)) return cache[i][0] ? cache[i] : NULL;
	char cc[4] = "", name[100] = "", out[64] = "";
	FILE *f = fopen("/usr/share/zoneinfo/zone.tab", "r"); char l[300];
	if (f) { while (fgets(l, sizeof l, f)) { if (l[0] == '#') continue; char a[8], b[40], z[80]; if (sscanf(l, "%7s %39s %79s", a, b, z) == 3 && !strcmp(z, tz)) { snprintf(cc, sizeof cc, "%s", a); break; } } fclose(f); }
	static const char *FIX[][2] = { { "GB", "united_kingdom" }, { "US", "united_states_of_america" }, { "AE", "united_arab_emirates" }, { "KR", "republic_of_korea" },
		{ "KP", "north_korea" }, { "SG", "republic_of_singapore" }, { "ZA", "republic_of_south_africa" }, { "CZ", "czech_republic" }, { "RU", "russia" },
		{ "IR", "iran" }, { "SY", "syria" }, { "VN", "vietnam" }, { "TW", "taiwan" }, { "BO", "bolivia" }, { "VE", "venezuela" }, { "TZ", "tanzania" },
		{ "MD", "moldova" }, { "MK", "macedonia" }, { "CD", "democratic_republic_of_the_congo" }, { "CI", "ivory_coast" }, { "LA", "laos" } };
	for (size_t i = 0; cc[0] && i < sizeof FIX / sizeof FIX[0]; i++) if (!strcmp(FIX[i][0], cc)) snprintf(name, sizeof name, "%s", FIX[i][1]);
	if (cc[0] && !name[0] && (f = fopen("/usr/share/zoneinfo/iso3166.tab", "r"))) {
		while (fgets(l, sizeof l, f)) if (!strncmp(l, cc, 2) && l[2] == '\t') {
			size_t k = 0; for (char *p = l + 3; *p && *p != '\n' && k < sizeof name - 1; p++) {
				if (*p == ' ') name[k++] = '_'; else if (*p == '&') { memcpy(name + k, "and", 3); k += 3; } else if (*p != '.' && *p != '\'') name[k++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
			}
			name[k] = 0; break;
		}
		fclose(f);
	}
	if (name[0]) { snprintf(out, sizeof out, WC "flag_%s", name); if (!tw_img(out)) out[0] = 0; }
	if (nc < 24) { snprintf(key[nc], 64, "%s", tz); snprintf(cache[nc], 64, "%s", out); nc++; }
	return out[0] ? cache[nc - 1] : NULL;
}

/* text with the small shadow of the clock app */
static double txt(cairo_t *cr, const char *s, double size, double x, double y, uint32_t col, int flags) {
	double w = tw_text_w(s, size, flags & (TW_BOLD | TW_LIGHT)), xx = flags & TW_CENTER ? x - w / 2 : flags & TW_RIGHT ? x - w : x;
	tw_text(cr, s, tw_r(xx + 1, y + 1, w + 4, size * 1.5), size, 0x73000000, flags & (TW_BOLD | TW_LIGHT));
	tw_text(cr, s, tw_r(xx, y, w + 4, size * 1.5), size, col, flags & (TW_BOLD | TW_LIGHT));
	return w;
}

/* ------------------------------------------------------------------ adding a city */
static bool add_open, searching; static char q[120]; typedef struct { char name[100], region[100], country[100], tz[64]; double lat, lon; } hit;
static hit H[10]; static int nh = -2;
static void search_work(void *u) {
	char *qq = tw_shq(q); char *out = tw_sh_out("goya-weather --search %s 2>/dev/null", qq); free(qq);
	nh = 0;
	for (char *l = out ? strtok(out, "\n") : NULL; l && nh < 10; l = strtok(NULL, "\n")) {
		char *f[6]; int n = 0; for (char *p = l; n < 6; ) { f[n++] = p; char *b = strchr(p, '|'); if (!b) break; *b = 0; p = b + 1; }
		if (n != 6) continue;
		hit *h = &H[nh++]; snprintf(h->name, sizeof h->name, "%s", f[0]); snprintf(h->region, sizeof h->region, "%s", f[1]); snprintf(h->country, sizeof h->country, "%s", f[2]);
		h->lat = atof(f[3]); h->lon = atof(f[4]); snprintf(h->tz, sizeof h->tz, "%s", f[5]);
	}
	free(out);
}
static void search_done(void *u) { searching = false; tw_redraw(); }

/* ------------------------------------------------------------------ drawing */
static void frame(cairo_t *cr, int W, int Hh) {
	load();
	const double TB = 46, TL = 24, BB = 64;
	double my0 = TB + TL, mh0 = Hh - TB - TL, mw = W, mh = W * (630 / 1280.0);
	if (mh < mh0) { mh = mh0; mw = mh * 1280 / 630.0; }
	double mx = (W - mw) / 2, my = my0 + (mh0 - mh) / 2;
	cairo_set_source_rgb(cr, 0.05, 0.16, 0.32); cairo_paint(cr);
	cairo_save(cr); cairo_rectangle(cr, 0, my0, W, mh0); cairo_clip(cr);
	tw_pic_fill(cr, WC "map", tw_r(mx, my, mw, mh));
	/* the night side */
	time_t now = time(NULL); struct tm u; gmtime_r(&now, &u);
	double decl = -23.44 * cos(2 * M_PI / 365 * (u.tm_yday + 1 + 10)) * M_PI / 180; if (fabs(decl) < 1e-4) decl = 1e-4;
	double sub = -15 * (u.tm_hour + u.tm_min / 60.0 - 12);
	for (int i = 0; i <= 144; i++) {
		double lon = -180 + 360.0 * i / 144, ha = (lon - sub) * M_PI / 180, lat = atan(-cos(ha) / tan(decl)) * 180 / M_PI;
		double x = mx + mw * i / 144, y = my + mh * (90 - lat) / 180;
		if (i == 0) cairo_move_to(cr, x, y); else cairo_line_to(cr, x, y);
	}
	double e = decl > 0 ? my + mh : my;
	cairo_line_to(cr, mx + mw, e); cairo_line_to(cr, mx, e); cairo_close_path(cr); cairo_set_source_rgba(cr, 0, 0.02, 0.10, 0.45); cairo_fill(cr);
	bool modal = add_open;
	for (int i = 0; i < NC; i++) {
		double px = mx + mw * (C[i].lon + 180) / 360, py = my + mh * (90 - C[i].lat) / 180;
		const char *fl = flag_for(C[i].tz);
		if (fl && tw_pic_fill(cr, fl, tw_r(px - 18, py - 12, 36, 24))) { cairo_set_source_rgba(cr, 1, 1, 1, 0.9); cairo_set_line_width(cr, 1.5); cairo_rectangle(cr, px - 18, py - 12, 36, 24); cairo_stroke(cr); }
		else if (!tw_pic(cr, WC "worldclock_nation_point", px - 10, py - 10)) { cairo_arc(cr, px, py, 5, 0, 2 * M_PI); cairo_set_source_rgb(cr, 1, 0.6, 0.1); cairo_fill(cr); }
		if (!modal && tw_tap(tw_id("pin", i), tw_r(px - 22, py - 16, 44, 32))) sel = sel == i ? -1 : i;
	}
	if (sel >= 0 && sel < NC) {
		city *c = &C[sel]; struct tm t = in_zone(c->tz); char b[40];
		double px = mx + mw * (c->lon + 180) / 360, py = my + mh * (90 - c->lat) / 180, bw = 300, bh = 106;
		double bx = fmin(fmax(8, px - bw / 2), W - bw - 8), by = py - bh - 20 > my0 + 4 ? py - bh - 20 : py + 20;
		if (!tw_9(cr, WC "worldclock_city_info_box", tw_r(bx, by, bw, bh))) { cairo_set_source_rgba(cr, 0.25, 0.35, 0.45, 0.85); cairo_rectangle(cr, bx, by, bw, bh); cairo_fill(cr); }
		txt(cr, c->name, 17, bx + 14, by + 6, 0xd9ebff, 0);
		const char *fl = flag_for(c->tz); if (fl) tw_pic_fill(cr, fl, tw_r(bx + bw - 50, by + 8, 36, 24));
		fmt(b, sizeof b, &t, h24() ? "%H:%M" : "%I:%M");
		double tw = txt(cr, b, 46, bx + 14, by + 22, 0xffffff, TW_LIGHT);
		if (!h24()) { fmt(b, sizeof b, &t, "%p"); txt(cr, b, 16, bx + 22 + tw, by + 52, 0xffffff, 0); }
		fmt(b, sizeof b, &t, "%a %d/%m/%Y"); txt(cr, b, 13, bx + 14, by + 82, 0xd9e6f2, 0);
		cairo_arc(cr, px, py, 5, 0, 2 * M_PI); cairo_set_source_rgb(cr, 1, 1, 1); cairo_fill(cr);
	}
	cairo_restore(cr);
	if (!modal && tw_tap(tw_id("map", 0), tw_r(0, my0, W, mh0 - BB))) sel = -1;
	/* the ruler */
	if (!tw_9(cr, WC "worldclock_timeline_bg", tw_r(0, TB, W, TL))) tw_fill_rect(cr, tw_r(0, TB, W, TL), 0x99000000);
	for (int o = -11; o < 14; o += 2) {
		double x = mx + mw * (o * 15 + 180) / 360; char b[8]; snprintf(b, sizeof b, "%d", o);
		if (x > 6 && x < W - 6) tw_text(cr, b, tw_r(x - 20, TB, 40, TL), 11, 0xd9d9d9, TW_CENTER | TW_MIDDLE);
	}
	/* the title bar */
	if (!tw_9(cr, WC "tw_title_bar_bg", tw_r(0, 0, W, TB))) tw_fill_rect(cr, tw_r(0, 0, W, TB), 0x1f2124);
	tw_pic_fit(cr, WC "icon", tw_r(8, 5, 36, 36));
	tw_text(cr, delmode ? "Delete cities" : "World clock", tw_r(52, 0, 300, TB), 18, 0xffffff, TW_MIDDLE);
	const char *bn[2] = { WC "worldclock_btn_ic_add", WC "worldclock_btn_ic_delete" };
	for (int k = 0; k < 2; k++) {
		tw_rect r = tw_r(W - 108 + k * 52, 0, 48, TB); int id = tw_id("tb", k);
		if (!modal && tw_held(id, r)) tw_9(cr, WC "tw_topmenu_pressed_bg", tw_r(r.x, 2, r.w, TB - 4));
		if (!tw_pic(cr, bn[k], r.x + 8, 7)) tw_text(cr, k ? "Del" : "+", r, 22, 0xffffff, TW_CENTER | TW_MIDDLE);
		if (!modal && tw_tap(id, r)) { if (k) delmode = !delmode; else { add_open = true; nh = -2; q[0] = 0; tw_focus(tw_id("q", 0)); tw_keyboard_show(true); } }
	}
	/* the city boxes */
	double bx = 0, by = Hh - BB, bw = 300;
	double off = NC * bw > W ? tw_hscroll_begin(cr, tw_id("boxes", 0), tw_r(0, by, W, BB), NC * bw) : 0;
	for (int i = 0; i < NC; i++, bx += bw) {
		double x = bx - off; if (x > W || x + bw < 0) continue;
		city *c = &C[i]; struct tm t = in_zone(c->tz); char b[40]; tw_rect r = tw_r(x, by, bw, BB); int id = tw_id("box", i);
		bool pr = !modal && tw_held(id, r);
		if (!tw_9(cr, pr || sel == i ? WC "worldclock_bottom_pressed" : WC "worldclock_bottom_box_bg", r)) tw_fill_rect(cr, r, 0xd90d1f33);
		const char *fl = flag_for(c->tz); if (fl) tw_pic_fill(cr, fl, tw_r(x + 12, by + 17, 36, 24));
		txt(cr, c->name, 15, x + 56, by + 10, 0xffffff, TW_BOLD);
		fmt(b, sizeof b, &t, "%a %d/%m"); txt(cr, b, 12, x + 56, by + 34, 0xb3d9f2, 0);
		fmt(b, sizeof b, &t, h24() ? "%H:%M" : "%I:%M"); double tw = txt(cr, b, 32, x + 160, by + 8, 0xffffff, TW_LIGHT);
		if (!h24()) { fmt(b, sizeof b, &t, "%p"); txt(cr, b, 12, x + 164 + tw, by + 34, 0xffffff, 0); }
		if (delmode) {
			cairo_set_source_rgba(cr, 0.85, 0.2, 0.15, 0.95); cairo_arc(cr, x + bw - 18, by + 18, 12, 0, 2 * M_PI); cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2.5); cairo_move_to(cr, x + bw - 24, by + 18); cairo_line_to(cr, x + bw - 12, by + 18); cairo_stroke(cr);
		}
		tw_pic_fill(cr, WC "worldclock_bottom_box_2_bg_line", tw_r(x + bw - 1, by + 8, 2, BB - 16));
		if (!modal && tw_tap(id, r)) {
			if (delmode) { memmove(&C[i], &C[i + 1], (NC - i - 1) * sizeof *C); NC--; store(); sel = -1; break; }
			sel = sel == i ? -1 : i;
		}
	}
	if (NC * bw > W) tw_scroll_end(cr);
	if (!NC) tw_text(cr, "No cities. Tap + to add one.", tw_r(0, Hh - 54, W, 30), 18, 0xffffff, TW_CENTER);
	/* add a city */
	if (add_open) {
		tw_layer_push(tw_r(0, 0, W, Hh));
		cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
		double dw = fmin(480, W - 40), dh = fmin(Hh - 40, 420), dx = (W - dw) / 2, dy = 20;
		tw_set_dark(false);
		tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0xffffff);
		tw_text(cr, "Add city", tw_r(dx + 20, dy, dw - 40, 54), 20, 0x33b5e5, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(dx, dy + 54, dw, 2), 0x33b5e5);
		if (tw_entry(tw_id("q", 0), tw_r(dx + 20, dy + 66, dw - 40, 40), q, sizeof q, "City name", 17) && q[0] && !searching) { searching = true; nh = -2; tw_thread(search_work, search_done, NULL); }
		tw_fill_rect(cr, tw_r(dx + 20, dy + 106, dw - 40, 2), 0x33b5e5);
		const char *st = searching ? "Searching..." : nh == -2 ? "Type a city and press Enter" : nh == 0 ? "Nothing found (or no connection)" : "Tap a place";
		tw_text(cr, st, tw_r(dx + 20, dy + 112, dw - 40, 24), 14, 0x6d6d6d, 0);
		tw_rect lr = tw_r(dx, dy + 140, dw, dh - 140 - 56);
		double o2 = tw_scroll_begin(cr, tw_id("res", 0), lr, (nh > 0 ? nh : 0) * 52);
		for (int i = 0; i < nh; i++) {
			tw_rect r = tw_r(lr.x, lr.y + i * 52 - o2, lr.w, 52);
			if (tw_row(tw_id("hit", i), cr, r) && NC < 24) {
				snprintf(C[NC].name, sizeof C[NC].name, "%s", H[i].name); snprintf(C[NC].tz, sizeof C[NC].tz, "%s", H[i].tz);
				C[NC].lat = H[i].lat; C[NC].lon = H[i].lon; NC++; store();
				add_open = false; tw_focus(0); tw_keyboard_show(false);
			}
			char t[400]; snprintf(t, sizeof t, "%s%s%s, %s", H[i].name, H[i].region[0] ? ", " : "", H[i].region, H[i].country);
			tw_text(cr, t, tw_r(r.x + 20, r.y, r.w - 40, r.h), 16, 0x222222, TW_MIDDLE);
		}
		tw_scroll_end(cr);
		if (tw_button(tw_id("cancel", 0), cr, tw_r(dx + dw - 150, dy + dh - 52, 140, 44), "Cancel")) { add_open = false; tw_focus(0); tw_keyboard_show(false); }
		tw_set_dark(true);
		tw_layer_pop();
	}
}
static void tick(void *u) { tw_redraw(); }
static bool on_back(void) {
	if (add_open) { add_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (delmode || sel >= 0) { delmode = false; sel = -1; return true; }
	return false;
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-worldclock", "World clock")) return 1;
	tw_on_back(on_back);
	tw_timer(15000, true, tick, NULL);
	tw_run(frame);
	return 0;
}
