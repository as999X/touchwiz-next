/* TabWizDE Weather — forecast from Open-Meteo (free, no key), drawn with the AccuWeather pictures of the P3110
 * firmware (ics-accuweather).
 *   goya-weather              the app
 *   goya-weather --fetch      update ~/.cache/goya-weather/now.txt + forecast.json (the home screen widget runs this)
 *   goya-weather --search X   print matching places: name|region|country|lat|lon|timezone */
#define _GNU_SOURCE
#include "tw.h"
#include <json-c/json.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char cache_dir[PATH_MAX];
static void urlenc(const char *s, char *o, size_t n) {
	size_t k = 0;
	for (; *s && k + 4 < n; s++) { unsigned char c = *s; if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || strchr("-_.~", c)) o[k++] = c; else k += snprintf(o + k, n - k, "%%%02X", c); }
	o[k] = 0;
}
static json_object *get_json(const char *url) {
	tw_resp *r = tw_http_get_sync(url, 20);
	json_object *o = r->status == 200 ? json_tokener_parse(r->body) : NULL;
	tw_resp_free(r); return o;
}
static const char *js(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_string(v) : ""; }
static double jd(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_double(v) : 0; }
static json_object *jarr(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && json_object_is_type(v, json_type_array) ? v : NULL; }
static double jai(json_object *a, int i) { return a && i < (int)json_object_array_length(a) ? json_object_get_double(json_object_array_get_idx(a, i)) : 0; }
static const char *jas(json_object *a, int i) { return a && i < (int)json_object_array_length(a) ? json_object_get_string(json_object_array_get_idx(a, i)) : ""; }

/* ------------------------------------------------------------------ places, forecast */
typedef struct { char name[120], region[120], country[120], tz[64]; double lat, lon; } place;
static int search(const char *name, place *out, int max) {
	char q[400], u[600]; urlenc(name, q, sizeof q);
	snprintf(u, sizeof u, "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=10&language=en&format=json", q);
	json_object *o = get_json(u); if (!o) return -1;
	json_object *a = jarr(o, "results"); int n = 0;
	for (int i = 0; a && i < (int)json_object_array_length(a) && n < max; i++) {
		json_object *r = json_object_array_get_idx(a, i); place *p = &out[n++];
		snprintf(p->name, sizeof p->name, "%s", js(r, "name")); snprintf(p->region, sizeof p->region, "%s", js(r, "admin1"));
		snprintf(p->country, sizeof p->country, "%s", js(r, "country")); snprintf(p->tz, sizeof p->tz, "%s", js(r, "timezone")[0] ? js(r, "timezone") : "UTC");
		p->lat = jd(r, "latitude"); p->lon = jd(r, "longitude");
	}
	json_object_put(o); return n;
}
static json_object *fetch(char *err, size_t en) {
	const char *city = tw_cfg("weather_city", ""); if (!city[0]) { snprintf(err, en, "no city"); return NULL; }
	char lat[32], lon[32]; snprintf(lat, sizeof lat, "%s", tw_cfg("weather_lat", "")); snprintf(lon, sizeof lon, "%s", tw_cfg("weather_lon", ""));
	if (!lat[0] || !lon[0]) {
		place p[1]; if (search(city, p, 1) < 1) { snprintf(err, en, "city not found: %s", city); return NULL; }
		snprintf(lat, sizeof lat, "%.4f", p[0].lat); snprintf(lon, sizeof lon, "%.4f", p[0].lon);
		tw_cfg_set("weather_lat", lat); tw_cfg_set("weather_lon", lon);
	}
	bool f = !strcmp(tw_cfg("weather_unit", "C"), "F");
	char u[900]; snprintf(u, sizeof u, "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s&timezone=auto&forecast_days=7"
		"&current=temperature_2m,weather_code,is_day,relative_humidity_2m,wind_speed_10m,apparent_temperature"
		"&daily=weather_code,temperature_2m_max,temperature_2m_min,sunrise,sunset,precipitation_probability_max&hourly=temperature_2m,weather_code,is_day%s",
		lat, lon, f ? "&temperature_unit=fahrenheit" : "");
	json_object *d = get_json(u); if (!d) { snprintf(err, en, "no connection"); return NULL; }
	json_object *cur, *day; if (!json_object_object_get_ex(d, "current", &cur) || !json_object_object_get_ex(d, "daily", &day)) { json_object_put(d); snprintf(err, en, "bad answer"); return NULL; }
	mkdir(cache_dir, 0755);
	char p[PATH_MAX + 32], t[PATH_MAX + 40];
	snprintf(p, sizeof p, "%s/forecast.json", cache_dir); snprintf(t, sizeof t, "%s.tmp", p);
	if (!json_object_to_file_ext(t, d, JSON_C_TO_STRING_PLAIN)) rename(t, p);
	char *txt = NULL; size_t tl = 0; FILE *m = open_memstream(&txt, &tl);
	fprintf(m, "city=%s\ntemp=%g\ncode=%d\nis_day=%d\nhi=%g\nlo=%g\nupdated=%ld\nunit=%s\n", city, jd(cur, "temperature_2m"), (int)jd(cur, "weather_code"), (int)jd(cur, "is_day"),
		jai(jarr(day, "temperature_2m_max"), 0), jai(jarr(day, "temperature_2m_min"), 0), (long)time(NULL), f ? "F" : "C");
	json_object *tm = jarr(day, "time");
	for (int i = 0; tm && i < (int)json_object_array_length(tm); i++)
		fprintf(m, "d%d=%s,%d,%g,%g\n", i, jas(tm, i), (int)jai(jarr(day, "weather_code"), i), jai(jarr(day, "temperature_2m_max"), i), jai(jarr(day, "temperature_2m_min"), i));
	fclose(m);
	snprintf(p, sizeof p, "%s/now.txt", cache_dir); snprintf(t, sizeof t, "%s.tmp", p);
	if (tw_write_file(t, txt, tl)) rename(t, p);
	free(txt);
	return d;
}

/* ------------------------------------------------------------------ WMO code -> words, AccuWeather pictures */
static const char *words(int c) {
	static const struct { int lim; const char *w; } W[] = { { 0, "Clear" }, { 2, "Partly cloudy" }, { 3, "Cloudy" }, { 48, "Fog" }, { 57, "Drizzle" }, { 67, "Rain" }, { 77, "Snow" }, { 82, "Showers" }, { 86, "Snow showers" } };
	for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) if (c <= W[i].lim) return W[i].w;
	return "Thunderstorm";
}
static int accu_no(int c, bool day) {
	if (c == 0) return day ? 1 : 33;
	if (c == 1) return day ? 2 : 34;
	if (c == 2) return day ? 3 : 35;
	if (c == 3) return day ? 7 : 38;
	if (c == 45 || c == 48) return 11;
	if (c >= 51 && c <= 57) return day ? 12 : 40;
	if (c == 66 || c == 67) return 26;
	if (c >= 61 && c <= 65) return 18;
	if (c >= 71 && c <= 77) return day ? 22 : 44;
	if (c >= 80 && c <= 82) return day ? 14 : 39;
	if (c == 85 || c == 86) return day ? 21 : 43;
	if (c == 95) return day ? 17 : 41;
	return 15;
}
static const char *SETS[] = { "01_02", "03_04_05", "06_07_08", "11", "12_13_39_40", "14", "15_41_42", "16_17", "18", "19_43", "20_21",
	"22_23_44", "24_25_26", "29", "30", "31", "32", "33", "34_35_36_37", "38" };
static const char *accu_set(int n) {
	char k[4]; snprintf(k, sizeof k, "%02d", n);
	for (size_t i = 0; i < sizeof SETS / sizeof SETS[0]; i++) { char b[24]; snprintf(b, sizeof b, "_%s_", SETS[i]); char kk[6]; snprintf(kk, sizeof kk, "_%s_", k); if (strstr(b, kk)) return SETS[i]; }
	return "06_07_08";
}
static void pics(int c, bool day, char *bg, char *big, char *small, size_t n) {
	const char *kind = !day ? "night" : c >= 3 ? "cloudy" : "day"; const char *s = accu_set(accu_no(c, day));
	snprintf(bg, n, "ics-accuweather/widget_main_4x3_bg_%s", kind);
	snprintf(big, n, "ics-accuweather/widget_weather_%s", s);
	snprintf(small, n, "ics-accuweather/weather_2_%s", s);
}

/* ------------------------------------------------------------------ the app */
static json_object *D; static bool busy; static char status[80];
static bool city_open; static char city_q[120]; static place found[10]; static int nfound = -2; static bool searching;
static void fetch_work(void *u) { char e[100]; json_object *d = fetch(e, sizeof e); *(json_object **)u = d; if (!d) snprintf(status, sizeof status, "No connection"); }
static void fetch_done(void *u) {
	json_object *d = *(json_object **)u; free(u); busy = false;
	if (d) { if (D) json_object_put(D); D = d; time_t t = time(NULL); strftime(status, sizeof status, "Updated %H:%M", localtime(&t)); }
	tw_redraw();
}
static void refresh(void) { if (busy) return; busy = true; snprintf(status, sizeof status, "Updating..."); tw_thread(fetch_work, fetch_done, calloc(1, sizeof(json_object *))); tw_redraw(); }
static void search_work(void *u) { nfound = search(city_q, found, 10); }
static void search_done(void *u) { searching = false; tw_redraw(); }

/* a holo-light icon drawn white on the dark bar */
static void white_icon(cairo_t *cr, const char *name, tw_rect r) {
	cairo_surface_t *s = tw_img(name); if (!s) return;
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), k = fmin(r.w / w, r.h / h);
	cairo_save(cr); cairo_translate(cr, r.x + (r.w - w * k) / 2, r.y + (r.h - h * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.95); tw_unflip_surface(cr, s); cairo_mask_surface(cr, s, 0, 0); cairo_restore(cr);
}
static bool bar_btn(cairo_t *cr, int id, tw_rect r, const char *icon, const char *text) {
	if (tw_held(id, r)) { cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.4); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr); }
	if (icon) white_icon(cr, icon, tw_r(r.x + (r.w - 32) / 2, r.y + (r.h - 32) / 2, 32, 32));
	else tw_text(cr, text, r, 17, 0xffffff, TW_CENTER | TW_MIDDLE);
	return tw_tap(id, r);
}
static void cover(cairo_t *cr, const char *name, int w, int h) {
	cairo_surface_t *s = tw_img(name);
	if (!s) {
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
		cairo_pattern_add_color_stop_rgb(p, 0, .15, .42, .78); cairo_pattern_add_color_stop_rgb(p, 1, .55, .78, .95);
		cairo_set_source(cr, p); cairo_paint(cr); cairo_pattern_destroy(p); return;
	}
	double sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s), k = fmax(w / sw, h / sh);
	cairo_save(cr); cairo_translate(cr, (w - sw * k) / 2, (h - sh * k) / 2); cairo_scale(cr, k, k);
	tw_unflip_surface(cr, s); cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
}
static void frame(cairo_t *cr, int w, int h) {
	json_object *cur = NULL, *day = NULL;
	if (D) { json_object_object_get_ex(D, "current", &cur); json_object_object_get_ex(D, "daily", &day); }
	int code = cur ? (int)jd(cur, "weather_code") : 2; bool isday = cur ? jd(cur, "is_day") != 0 : true;
	char bg[100], big[100], small[100]; pics(code, isday, bg, big, small, sizeof bg);
	cover(cr, bg, w, h);
	bool land = w > h;
	/* the bar */
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, 46);
	cairo_pattern_add_color_stop_rgba(p, 0, 16 / 255.0, 40 / 255.0, 60 / 255.0, 0.92); cairo_pattern_add_color_stop_rgba(p, 1, 6 / 255.0, 22 / 255.0, 36 / 255.0, 0.92);
	cairo_set_source(cr, p); cairo_rectangle(cr, 0, 0, w, 46); cairo_fill(cr); cairo_pattern_destroy(p);
	tw_fill_rect(cr, tw_r(0, 46, w, 1), 0x2effffff);
	tw_pic_fit(cr, "app-icons/goya-weather", tw_r(8, 6, 34, 34));
	tw_text(cr, "Weather", tw_r(50, 0, 200, 46), 18, 0xffffff, TW_MIDDLE);
	if (bar_btn(cr, tw_id("unit", 0), tw_r(w - 62, 0, 60, 46), NULL, !strcmp(tw_cfg("weather_unit", "C"), "F") ? "°F" : "°C")) {
		tw_cfg_set("weather_unit", !strcmp(tw_cfg("weather_unit", "C"), "F") ? "C" : "F"); refresh();
	}
	if (bar_btn(cr, tw_id("city", 0), tw_r(w - 122, 0, 60, 46), "ics-twframework/ic_menu_search", "City")) { city_open = true; nfound = -2; tw_focus(tw_id("cq", 0)); tw_keyboard_show(true); }
	if (bar_btn(cr, tw_id("ref", 0), tw_r(w - 182, 0, 60, 46), "ics-twframework/ic_menu_refresh", "Refresh")) refresh();
	/* the place and today */
	double x = land ? 40 : 24, y = 70;
	const char *city = tw_cfg("weather_city", "");
	tw_text(cr, city[0] ? city : "No city chosen", tw_r(x, y, w - 2 * x, 34), 26, 0xffffff, TW_BOLD); y += 36;
	char dt[80]; time_t now = time(NULL); strftime(dt, sizeof dt, "%A, %e %B", localtime(&now));
	tw_text(cr, dt, tw_r(x, y, w, 20), 15, 0xeef4ff, 0); y += 20;
	tw_text(cr, status, tw_r(x, y, w, 20), 15, 0xeef4ff, 0); y += 28;
	if (!city[0] && !city_open) { tw_text(cr, "Tap the search button to choose your city.", tw_r(x, y + 20, w - 2 * x, 30), 18, 0xffffff, 0); }
	if (cur && day) {
		const char *u = "°"; char t[200];
		double iw = land ? 260 : 220, ih = iw * 150 / 260;
		if (!tw_pic_fit(cr, big, tw_r(x - 10, y, iw, ih))) tw_pic_fit(cr, small, tw_r(x, y, ih, ih));
		snprintf(t, sizeof t, "%ld%s", lround(jd(cur, "temperature_2m")), u);
		tw_text(cr, t, tw_r(x + iw + 6, y + ih / 2 - 60, 300, 120), 96, 0xffffff, TW_MIDDLE | TW_LIGHT);
		double tx = x, ty = y + ih + 4;
		if (land) { tx = x + iw + 230; ty = y + 26; }   /* landscape: the words beside the temperature */
		else y += ih + 4;
		tw_text(cr, words(code), tw_r(tx, ty, w - tx, 28), 20, 0xffffff, 0); ty += 30;
		json_object *sr = jarr(day, "sunrise"), *ss = jarr(day, "sunset");
		const char *a = jas(sr, 0), *b = jas(ss, 0);
		snprintf(t, sizeof t, "High %ld%s  -  Low %ld%s", lround(jai(jarr(day, "temperature_2m_max"), 0)), u, lround(jai(jarr(day, "temperature_2m_min"), 0)), u);
		tw_text(cr, t, tw_r(tx, ty, w - tx, 20), 15, 0xeef4ff, 0); ty += 21;
		snprintf(t, sizeof t, "Feels like %ld%s  -  Humidity %.0f%%", lround(jd(cur, "apparent_temperature")), u, jd(cur, "relative_humidity_2m"));
		tw_text(cr, t, tw_r(tx, ty, w - tx, 20), 15, 0xeef4ff, 0); ty += 21;
		snprintf(t, sizeof t, "Wind %.0f km/h", jd(cur, "wind_speed_10m"));
		tw_text(cr, t, tw_r(tx, ty, w - tx, 20), 15, 0xeef4ff, 0); ty += 21;
		snprintf(t, sizeof t, "Sunrise %s  -  Sunset %s", strlen(a) > 5 ? a + strlen(a) - 5 : a, strlen(b) > 5 ? b + strlen(b) - 5 : b);
		tw_text(cr, t, tw_r(tx, ty, w - tx, 20), 15, 0xeef4ff, 0);
		/* the next days */
		json_object *tm = jarr(day, "time"); int nd = tm ? (int)json_object_array_length(tm) : 0; if (nd > 6) nd = 6;
		int cards = nd - 1; if (cards < 1) goto src;
		double cw = (w - 60 - (cards - 1) * 8.0) / cards, ch = 140, cy = h - ch - 34;
		for (int i = 1; i < nd; i++) {
			tw_rect c = tw_r(30 + (i - 1) * (cw + 8), cy, cw, ch);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.28); tw_round_rect(cr, c, 4); cairo_fill(cr);
			struct tm dtm = { 0 }; const char *ds = jas(tm, i); sscanf(ds, "%d-%d-%d", &dtm.tm_year, &dtm.tm_mon, &dtm.tm_mday); dtm.tm_year -= 1900; dtm.tm_mon -= 1; dtm.tm_hour = 12; mktime(&dtm);
			char lb[40]; strftime(lb, sizeof lb, "%a %d", &dtm);
			tw_text(cr, lb, tw_r(c.x, c.y + 6, c.w, 20), 14, 0xffffff, TW_CENTER);
			int dc = (int)jai(jarr(day, "weather_code"), i); char b2[100], b3[100], b4[100]; pics(dc, true, b2, b3, b4, sizeof b2);
			if (!tw_pic_fit(cr, b4, tw_r(c.x + 4, c.y + 30, c.w - 8, 56))) tw_text(cr, words(dc), tw_r(c.x, c.y + 40, c.w, 30), 13, 0xffffff, TW_CENTER);
			snprintf(t, sizeof t, "%ld° / %ld°", lround(jai(jarr(day, "temperature_2m_max"), i)), lround(jai(jarr(day, "temperature_2m_min"), i)));
			tw_text(cr, t, tw_r(c.x, c.y + 90, c.w, 20), 14, 0xffffff, TW_CENTER);
			json_object *pp = jarr(day, "precipitation_probability_max");
			if (pp && i < (int)json_object_array_length(pp) && json_object_array_get_idx(pp, i)) { snprintf(t, sizeof t, "%.0f%% rain", jai(pp, i)); tw_text(cr, t, tw_r(c.x, c.y + 112, c.w, 20), 13, 0xffffff, TW_CENTER); }
		}
	}
src:
	tw_text(cr, "Data: Open-Meteo.com", tw_r(0, h - 28, w - 34, 22), 13, 0xeef4ff, TW_RIGHT);
	/* change city */
	if (city_open) {
		tw_layer_push(tw_r(0, 0, w, h));
		cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
		double dw = fmin(480, w - 40), dh = fmin(h - 40, 420), dx = (w - dw) / 2, dy = 20;
		tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0xffffff);
		tw_text(cr, "Change city", tw_r(dx + 20, dy, dw - 40, 54), 20, 0x33b5e5, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(dx, dy + 54, dw, 2), 0x33b5e5);
		tw_set_dark(false);
		if (tw_entry(tw_id("cq", 0), tw_r(dx + 20, dy + 66, dw - 40, 40), city_q, sizeof city_q, "City name", 17) && city_q[0] && !searching) { searching = true; nfound = -2; tw_thread(search_work, search_done, NULL); }
		tw_fill_rect(cr, tw_r(dx + 20, dy + 106, dw - 40, 2), 0x33b5e5);
		const char *st = searching ? "Searching..." : nfound == -2 ? "Type a city and press Enter" : nfound < 0 ? "No connection" : nfound == 0 ? "Nothing found" : "Tap a place";
		tw_text(cr, st, tw_r(dx + 20, dy + 112, dw - 40, 24), 14, 0x6d6d6d, 0);
		tw_rect lr = tw_r(dx, dy + 140, dw, dh - 140 - 56);
		double off = tw_scroll_begin(cr, tw_id("res", 0), lr, (nfound > 0 ? nfound : 0) * 52);
		for (int i = 0; i < nfound; i++) {
			tw_rect r = tw_r(lr.x, lr.y + i * 52 - off, lr.w, 52);
			if (tw_row(tw_id("pl", i), cr, r)) {
				place *pl = &found[i]; char v[40];
				tw_cfg_set("weather_city", pl->name); snprintf(v, sizeof v, "%.4f", pl->lat); tw_cfg_set("weather_lat", v);
				snprintf(v, sizeof v, "%.4f", pl->lon); tw_cfg_set("weather_lon", v); tw_cfg_set("weather_tz", pl->tz);
				city_open = false; tw_focus(0); tw_keyboard_show(false); refresh();
			}
			char t[400]; if (found[i].region[0]) snprintf(t, sizeof t, "%s, %s, %s", found[i].name, found[i].region, found[i].country); else snprintf(t, sizeof t, "%s, %s", found[i].name, found[i].country);
			tw_text(cr, t, tw_r(r.x + 20, r.y, r.w - 40, r.h), 16, 0x222222, TW_MIDDLE);
		}
		tw_scroll_end(cr);
		if (tw_button(tw_id("ccancel", 0), cr, tw_r(dx + dw - 150, dy + dh - 52, 140, 44), "Cancel")) { city_open = false; tw_focus(0); tw_keyboard_show(false); }
		tw_set_dark(true);
		tw_layer_pop();
	}
	if (busy) tw_spinner(cr, w - 210, 23, 22);
	tw_toast_draw(cr);
}
static bool on_back(void) { if (city_open) { city_open = false; tw_focus(0); tw_keyboard_show(false); return true; } return false; }

int main(int argc, char **argv) {
	snprintf(cache_dir, sizeof cache_dir, "%s/.cache/goya-weather", getenv("HOME") ? getenv("HOME") : "/tmp");
	if (argc > 1 && !strcmp(argv[1], "--fetch")) { char e[120]; json_object *d = fetch(e, sizeof e); if (!d) { printf("error: %s\n", e); return 1; } puts("ok"); json_object_put(d); return 0; }
	if (argc > 2 && !strcmp(argv[1], "--search")) {
		char q[400] = ""; for (int i = 2; i < argc; i++) { if (i > 2) strcat(q, " "); strncat(q, argv[i], sizeof q - strlen(q) - 2); }
		place p[10]; int n = search(q, p, 10);
		for (int i = 0; i < n; i++) printf("%s|%s|%s|%g|%g|%s\n", p[i].name, p[i].region, p[i].country, p[i].lat, p[i].lon, p[i].tz);
		return n < 0;
	}
	if (!tw_init(argc, argv, "goya-weather", "Weather")) return 1;
	char p[PATH_MAX + 32]; snprintf(p, sizeof p, "%s/forecast.json", cache_dir);
	D = json_object_from_file(p);
	struct stat st; snprintf(p, sizeof p, "%s/now.txt", cache_dir);
	if (!stat(p, &st)) strftime(status, sizeof status, "Updated %H:%M", localtime(&st.st_mtime));
	tw_on_back(on_back);
	if (tw_cfg("weather_city", "")[0]) refresh(); else { city_open = true; tw_focus(tw_id("cq", 0)); }
	tw_run(frame);
	return 0;
}
