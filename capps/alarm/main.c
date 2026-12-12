/* TabWizDE Alarm — the tablet Alarm (SecTabletAlarmClock pictures, firmware alarm tones).
 *   goya-alarm            the alarm list and editor
 *   goya-alarm --daemon   started with the session: rings alarms and S Planner reminders (a few hundred KB)
 *   goya-alarm --ring ID  the ringing screen (Dismiss / Snooze)
 * Alarms in ~/.local/share/goya-apps/alarms.json: [{id, h, m, days:[0=Mon..6], on, label, tone, snooze_until}] */
#define _GNU_SOURCE
#include "tw.h"
#include <json-c/json.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>

#define A "ics-sectabletalarmclock/"
static const char *DAYS[7] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };

typedef struct { long long id; int h, m, days; bool on; char label[100], tone[200]; double snooze; } al_t;
static al_t AL[64]; static int NA;
static char store_dir[512], store[600];

static void paths(void) {
	snprintf(store_dir, sizeof store_dir, "%s/.local/share/goya-apps", getenv("HOME"));
	snprintf(store, sizeof store, "%s/alarms.json", store_dir);
}
static void load(void) {
	NA = 0;
	json_object *j = json_object_from_file(store);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j) && NA < 64; i++) {
			json_object *o = json_object_array_get_idx(j, i), *v; al_t *a = &AL[NA++]; memset(a, 0, sizeof *a); a->on = true;
			if (json_object_object_get_ex(o, "id", &v)) a->id = json_object_get_int64(v);
			if (json_object_object_get_ex(o, "h", &v)) a->h = json_object_get_int(v);
			if (json_object_object_get_ex(o, "m", &v)) a->m = json_object_get_int(v);
			if (json_object_object_get_ex(o, "on", &v)) a->on = json_object_get_boolean(v);
			if (json_object_object_get_ex(o, "label", &v)) snprintf(a->label, sizeof a->label, "%s", json_object_get_string(v));
			if (json_object_object_get_ex(o, "tone", &v)) snprintf(a->tone, sizeof a->tone, "%s", json_object_get_string(v));
			if (json_object_object_get_ex(o, "snooze_until", &v)) a->snooze = json_object_get_double(v);
			if (json_object_object_get_ex(o, "days", &v) && json_object_is_type(v, json_type_array))
				for (size_t k = 0; k < json_object_array_length(v); k++) { int d = json_object_get_int(json_object_array_get_idx(v, k)); if (d >= 0 && d < 7) a->days |= 1 << d; }
		}
	json_object_put(j);
}
static void save(void) {
	mkdir(store_dir, 0755);
	json_object *arr = json_object_new_array();
	for (int i = 0; i < NA; i++) {
		al_t *a = &AL[i]; json_object *o = json_object_new_object(), *d = json_object_new_array();
		json_object_object_add(o, "id", json_object_new_int64(a->id));
		json_object_object_add(o, "h", json_object_new_int(a->h)); json_object_object_add(o, "m", json_object_new_int(a->m));
		for (int k = 0; k < 7; k++) if (a->days & 1 << k) json_object_array_add(d, json_object_new_int(k));
		json_object_object_add(o, "days", d);
		json_object_object_add(o, "on", json_object_new_boolean(a->on));
		json_object_object_add(o, "label", json_object_new_string(a->label)); json_object_object_add(o, "tone", json_object_new_string(a->tone));
		if (a->snooze > 0) json_object_object_add(o, "snooze_until", json_object_new_double(a->snooze));
		json_object_array_add(arr, o);
	}
	char tmp[620]; snprintf(tmp, sizeof tmp, "%s.tmp", store);
	if (!json_object_to_file_ext(tmp, arr, JSON_C_TO_STRING_PRETTY)) rename(tmp, store);
	json_object_put(arr);
}
static int weekday(const struct tm *t) { return (t->tm_wday + 6) % 7; }   /* 0 = Monday */
static time_t next_time(const al_t *a) {
	time_t now = time(NULL);
	for (int d = 0; d < 8; d++) {
		struct tm t; localtime_r(&now, &t); t.tm_mday += d; t.tm_hour = a->h; t.tm_min = a->m; t.tm_sec = 0; t.tm_isdst = -1;
		time_t x = mktime(&t); if (x <= now) continue;
		if (a->days && !(a->days & 1 << weekday(&t))) continue;
		return x;
	}
	return 0;
}

/* tones: the firmware's alarm tones (touchwiz/sounds/alarms), else the alarm clock's own */
static char tones[64][200]; static int NT; static char tone_dir[512];
static void find_tones(void) {
	const char *bases[2] = { NULL, "/usr/local/share/goya/touchwiz" }; char b0[512]; snprintf(b0, sizeof b0, "%s/.local/share/goya/touchwiz", getenv("HOME")); bases[0] = b0;
	for (int b = 0; b < 2 && !NT; b++) {
		snprintf(tone_dir, sizeof tone_dir, "%s/sounds/alarms", bases[b]);
		struct dirent **nl; int n = scandir(tone_dir, &nl, NULL, alphasort);
		for (int i = 0; i < n; i++) { if (strstr(nl[i]->d_name, ".ogg") && NT < 64) snprintf(tones[NT++], 200, "%s", nl[i]->d_name); free(nl[i]); }
		if (n > 0) free(nl);
		if (!NT) {   /* the imported tones of the alarm clock itself */
			snprintf(tone_dir, sizeof tone_dir, "%s/sounds", bases[b]);
			n = scandir(tone_dir, &nl, NULL, alphasort);
			for (int i = 0; i < n; i++) { if (strstr(nl[i]->d_name, "alarmclock") && NT < 64) snprintf(tones[NT++], 200, "%s", nl[i]->d_name); free(nl[i]); }
			if (n > 0) free(nl);
		}
	}
}
static void tone_path(const char *t, char *out, size_t n) {
	for (int i = 0; i < NT; i++) if (!strcmp(tones[i], t)) { snprintf(out, n, "%s/%s", tone_dir, t); return; }
	if (NT) snprintf(out, n, "%s/%s", tone_dir, tones[0]); else out[0] = 0;
}
static void tone_name(const char *t, char *out, size_t n) {
	const char *s = t; if (!strncmp(s, "ics-sectabletalarmclock_", 24)) s += 24;
	snprintf(out, n, "%s", *s ? s : "Default"); char *d = strrchr(out, '.'); if (d) *d = 0;
	for (char *p = out; *p; p++) if (*p == '_') *p = ' ';
}

/* ------------------------------------------------------------------ daemon */
static void reminders(const char *key, struct tm *now, char fired[][40], int *nf) {
	char p[600]; snprintf(p, sizeof p, "%s/calendar.json", store_dir);
	json_object *j = json_object_from_file(p);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j); i++) {
			json_object *e = json_object_array_get_idx(j, i), *v;
			if (!json_object_object_get_ex(e, "remind", &v) || json_object_is_type(v, json_type_null)) continue;
			int rem = json_object_get_int(v);
			json_object *dv, *tv, *iv, *ti;
			if (!json_object_object_get_ex(e, "date", &dv)) continue;
			const char *tm_s = json_object_object_get_ex(e, "time", &tv) ? json_object_get_string(tv) : "09:00";
			struct tm t = { 0 }; char buf[40]; snprintf(buf, sizeof buf, "%s %s", json_object_get_string(dv), tm_s);
			if (!strptime(buf, "%Y-%m-%d %H:%M", &t)) continue;
			t.tm_isdst = -1; time_t at = mktime(&t) - rem * 60; struct tm a; localtime_r(&at, &a);
			char k[40]; strftime(k, sizeof k, "%Y%m%d%H%M", &a);
			if (strcmp(k, key)) continue;
			char id[40]; snprintf(id, sizeof id, "e%s%s", json_object_object_get_ex(e, "id", &iv) ? json_object_get_string(iv) : "", key);
			bool seen = false; for (int f = 0; f < *nf; f++) if (!strcmp(fired[f], id)) seen = true;
			if (seen) continue;
			if (*nf < 256) snprintf(fired[(*nf)++], 40, "%s", id);
			const char *title = json_object_object_get_ex(e, "title", &ti) ? json_object_get_string(ti) : "Event";
			char *q1 = tw_shq(title), *q2 = tw_shq(buf);
			char *c = tw_strdup_printf("notify-send -a 'S Planner' -i goya-calendar %s %s", q1, q2); tw_spawn(c); free(c); free(q1); free(q2);
		}
	json_object_put(j); (void)now;
}
static int daemon_main(const char *self) {
	/* one service only: a second start (desktop restart, autostart twice) exits at once */
	char lk[600]; snprintf(lk, sizeof lk, "%s/goya-alarm.lock", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp");
	int lfd = open(lk, O_RDWR | O_CREAT, 0600);
	if (lfd < 0 || flock(lfd, LOCK_EX | LOCK_NB)) return 0;
	static char fired[256][40]; int nf = 0;
	for (;;) {
		time_t now = time(NULL); struct tm t; localtime_r(&now, &t);
		char key[20]; strftime(key, sizeof key, "%Y%m%d%H%M", &t);
		load();
		bool changed = false;
		for (int i = 0; i < NA; i++) {
			al_t *a = &AL[i];
			char id[40]; snprintf(id, sizeof id, "a%lld%s", a->id, key);
			bool due = a->on && a->h == t.tm_hour && a->m == t.tm_min && (!a->days || a->days & 1 << weekday(&t));
			bool seen = false; for (int f = 0; f < nf; f++) if (!strcmp(fired[f], id)) seen = true;
			if (due && !seen) {
				if (nf == 256) nf = 0;
				snprintf(fired[nf++], 40, "%s", id);
				char *c = tw_strdup_printf("%s --ring %lld", self, a->id); tw_spawn(c); free(c);
				if (!a->days) { a->on = false; changed = true; }
			}
			if (a->snooze > 0 && a->snooze <= now) {
				a->snooze = 0; changed = true;
				char *c = tw_strdup_printf("%s --ring %lld", self, a->id); tw_spawn(c); free(c);
			}
		}
		if (changed) save();
		reminders(key, &t, fired, &nf);
		if (nf > 250) nf = 0;
		now = time(NULL); localtime_r(&now, &t);
		sleep(20 - t.tm_sec % 20);
	}
	return 0;
}

/* ------------------------------------------------------------------ ringing screen */
static al_t *ringing; static int ring_h; static unsigned auto_snooze;
static void ring_stop(bool snooze) {
	tw_play_stop(ring_h); ring_h = 0;
	if (snooze && ringing) { load(); for (int i = 0; i < NA; i++) if (AL[i].id == ringing->id) AL[i].snooze = (double)time(NULL) + 300; save(); }
	tw_quit();
}
static void snooze_cb(void *ud) { (void)ud; ring_stop(true); }
static void ring_frame(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, w > h ? A "alarm_clock_bg_smart_h" : A "smart_alarm_bg", tw_r(0, 0, w, h));
	time_t now = time(NULL); struct tm t; localtime_r(&now, &t);
	char s[16]; strftime(s, sizeof s, tw_cfg("clock24", "0")[0] == '1' ? "%H:%M" : "%l:%M", &t);
	tw_pic_fit(cr, A "alarm_clock_02", tw_r(w / 2.0 - 60, h * 0.12, 120, 120));
	tw_text(cr, s, tw_r(0, h * 0.12 + 130, w, 110), 96, 0xffffff, TW_CENTER | TW_LIGHT);
	tw_text(cr, ringing && *ringing->label ? ringing->label : "Alarm", tw_r(0, h * 0.12 + 240, w, 40), 24, 0xe8f0f8, TW_CENTER);
	/* dismiss (left) and snooze (right), the jog pictures */
	double y = h - 170;
	tw_rect d = tw_r(w / 2.0 - 260, y, 220, 120), z = tw_r(w / 2.0 + 40, y, 220, 120);
	bool hd = tw_held(tw_id("dis", 0), d), hz = tw_held(tw_id("snz", 0), z);
	tw_round_rect(cr, d, 14); tw_rgb(cr, hd ? 0x80ffffff : 0x40000000); cairo_fill(cr);
	tw_round_rect(cr, z, 14); tw_rgb(cr, hz ? 0x80ffffff : 0x40000000); cairo_fill(cr);
	tw_pic_fit(cr, A "ic_jog_dismiss", tw_r(d.x, d.y + 8, d.w, 72)); tw_text(cr, "Dismiss", tw_r(d.x, d.y + 82, d.w, 30), 18, 0xffffff, TW_CENTER);
	tw_pic_fit(cr, A "ic_jog_snooze", tw_r(z.x, z.y + 8, z.w, 72)); tw_text(cr, "Snooze", tw_r(z.x, z.y + 82, z.w, 30), 18, 0xffffff, TW_CENTER);
	if (tw_tap(tw_id("dis", 0), d)) ring_stop(false);
	if (tw_tap(tw_id("snz", 0), z)) ring_stop(true);
}
static int ring_main(int argc, char **argv, const char *id) {
	load(); find_tones();
	static al_t fallback; snprintf(fallback.label, sizeof fallback.label, "Alarm");
	ringing = &fallback;
	for (int i = 0; i < NA; i++) if (AL[i].id == atoll(id)) ringing = &AL[i];
	if (!tw_init(argc, argv, "goya-alarm-ring", "Alarm")) return 1;
	char tp[800]; tone_path(ringing->tone, tp, sizeof tp);
	if (*tp) ring_h = tw_play(tp, true);
	auto_snooze = tw_timer(300000, false, snooze_cb, NULL);
	tw_timer(1000, true, (void (*)(void *))tw_redraw, NULL);   /* the clock */   /* nobody there: snooze, like the tablet */
	tw_run(ring_frame);
	tw_play_stop(ring_h);
	return 0;
}

/* ------------------------------------------------------------------ the alarm list and editor */
static int editing = -2;   /* -2 list, -1 new, else index */
static al_t ed; static bool tone_open, del_open; static int preview_h;

static void open_editor(int i) {
	editing = i;
	if (i >= 0) ed = AL[i];
	else { memset(&ed, 0, sizeof ed); ed.id = (long long)time(NULL); ed.h = 7; ed.on = true; if (NT) snprintf(ed.tone, sizeof ed.tone, "%s", tones[0]); }
	tw_set_title(i >= 0 ? "Edit alarm" : "Create alarm"); tw_redraw();
}
static void close_editor(void) { tw_play_stop(preview_h); preview_h = 0; editing = -2; tw_focus(0); tw_set_title("Alarm"); tw_redraw(); }
static void save_editor(void) {
	ed.on = true; ed.snooze = 0;
	if (editing >= 0) AL[editing] = ed; else if (NA < 64) AL[NA++] = ed;
	save();
	time_t n = next_time(&ed);
	if (n) { long d = (long)(n - time(NULL)); char m[120]; snprintf(m, sizeof m, "Alarm set for %ld hours and %ld minutes from now", d / 3600, d % 3600 / 60 + (d % 60 ? 1 : 0)); tw_toast(m); }
	close_editor();
}
static bool on_back(void) {
	if (tone_open || del_open) { tone_open = del_open = false; tw_redraw(); return true; }
	if (editing != -2) { close_editor(); return true; }
	return false;
}

static void clock_icon(cairo_t *cr, double cx, double cy, double sz, int h, int m) {
	tw_pic_fit(cr, A "alarm_icon_list_clock", tw_r(cx - sz / 2, cy - sz / 2, sz, sz));
	const char *hand[2] = { A "alarm_icon_list_clock_hour", A "alarm_icon_list_clock_minute" };
	double ang[2] = { ((h % 12) + m / 60.0) / 12 * 2 * M_PI, m / 60.0 * 2 * M_PI };
	for (int i = 0; i < 2; i++) {
		cairo_save(cr); cairo_translate(cr, cx, cy); cairo_rotate(cr, ang[i]);
		tw_pic_fit(cr, hand[i], tw_r(-sz / 2, -sz / 2, sz, sz)); cairo_restore(cr);
	}
	tw_pic_fit(cr, A "alarm_icon_list_clock_center", tw_r(cx - sz / 2, cy - sz / 2, sz, sz));
}

static int order_[64];
static void list(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, w > h ? A "alarm_bg_h" : A "alarm_bg", tw_r(0, 0, w, h));
	tw_actionbar(cr, A "title_ic_alarm", "Alarm", false);
	if (tw_ab_action(tw_id("add", 0), cr, 0, "ics-framework/ic_menu_add")) open_editor(-1);
	double y0 = TW_AB_H;
	if (!NA) {
		tw_rect r = tw_r(w / 2.0 - 126, y0 + (h - y0) / 2 - 150, 252, 252);
		bool hl = tw_held(tw_id("noal", 0), r);
		tw_pic_fit(cr, hl ? A "noalarm_press" : A "noalarm", r);
		tw_text(cr, "No alarms", tw_r(0, r.y + r.h + 4, w, 30), 20, 0xe0e6ea, TW_CENTER);
		tw_text(cr, "Tap to create an alarm", tw_r(0, r.y + r.h + 34, w, 24), 15, 0x9fb2c2, TW_CENTER);
		if (tw_tap(tw_id("noal", 0), r)) open_editor(-1);
		return;
	}
	for (int i = 0; i < NA; i++) order_[i] = i;
	for (int i = 1; i < NA; i++) for (int j = i; j > 0 && AL[order_[j]].h * 60 + AL[order_[j]].m < AL[order_[j - 1]].h * 60 + AL[order_[j - 1]].m; j--) { int t = order_[j]; order_[j] = order_[j - 1]; order_[j - 1] = t; }
	double rh = 112;
	tw_rect area = tw_r(0, y0, w, h - y0);
	double off = tw_scroll_begin(cr, tw_id("alist", 0), area, NA * rh);
	for (int k = 0; k < NA; k++) {
		int i = order_[k]; al_t *a = &AL[i];
		double y = y0 + k * rh - off;
		if (y + rh < y0 || y > h) continue;
		tw_rect r = tw_r(0, y, w - 110, rh);
		if (tw_row(tw_id("arow", (int)a->id), cr, r)) open_editor(i);
		clock_icon(cr, 70, y + rh / 2, 88, a->h, a->m);
		uint32_t fg = a->on ? 0xffffff : 0x66727a, sub = a->on ? 0x9fb2c2 : 0x56626a;
		char t[16]; snprintf(t, sizeof t, "%d:%02d", a->h % 12 ? a->h % 12 : 12, a->m);
		double tw = tw_text_w(t, 46, TW_LIGHT);
		tw_text(cr, t, tw_r(132, y + 12, tw + 4, 60), 46, fg, TW_LIGHT);
		tw_text(cr, a->h < 12 ? "AM" : "PM", tw_r(140 + tw, y + 36, 60, 30), 18, sub, 0);
		char days[64] = "";
		for (int d = 0; d < 7; d++) if (a->days & 1 << d) { if (*days) strcat(days, ", "); strcat(days, DAYS[d]); }
		if (!a->days) strcpy(days, "Once");
		char s2[200]; time_t n = next_time(a);
		if (a->on && n) { char nt[40]; struct tm tt; localtime_r(&n, &tt); strftime(nt, sizeof nt, "%a %H:%M", &tt); snprintf(s2, sizeof s2, "%s  ·  rings %s", days, nt); }
		else snprintf(s2, sizeof s2, "%s", days);
		tw_text(cr, *a->label ? a->label : "Alarm", tw_r(132 + tw + 80, y + 22, w - tw - 340, 26), 18, fg, 0);
		tw_text(cr, s2, tw_r(132 + tw + 80, y + 52, w - tw - 340, 22), 14, sub, 0);
		tw_rect sw = tw_r(w - 100, y + rh / 2 - 40, 80, 80);
		bool hs = tw_held(tw_id("aon", (int)a->id), sw);
		if (hs) { tw_round_rect(cr, sw, 40); tw_rgb(cr, 0x40ffffff); cairo_fill(cr); }
		tw_pic_fit(cr, a->snooze > 0 ? A "alarm_icon_snooze_on" : a->on ? A "alarm_icon_on" : A "alarm_icon_off", sw);
		if (tw_tap(tw_id("aon", (int)a->id), sw)) { a->on = !a->on; a->snooze = 0; save(); }
		tw_pic_fill(cr, A "alarm_list_2pxline", tw_r(16, y + rh - 2, w - 32, 2));
	}
	tw_scroll_end(cr);
}

static void editor(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, w > h ? A "alarm_bg_h" : A "alarm_bg", tw_r(0, 0, w, h));
	if (tw_actionbar(cr, A "title_ic_alarm", editing >= 0 ? "Edit alarm" : "Create alarm", true)) { close_editor(); return; }
	if (tw_ab_action(tw_id("save", 0), cr, 0, "ics-framework/ic_menu_save")) { save_editor(); return; }
	if (editing >= 0 && tw_ab_action(tw_id("del", 0), cr, 1, "ics-framework/ic_menu_delete")) del_open = true;
	bool land = w > h;
	double x0 = 30, y = TW_AB_H + 20;
	/* time: hour : minute pickers and AM/PM */
	double pw = 110, ph = 210;
	tw_rect tp = land ? tw_r(x0, y, 370, ph + 20) : tw_r((w - 370) / 2.0, y, 370, ph + 20);
	tw_round_rect(cr, tp, 6); tw_rgb(cr, 0x60000000); cairo_fill(cr);
	int h12 = ed.h % 12 ? ed.h % 12 : 12;
	if (tw_numpick(1, cr, tw_r(tp.x + 20, tp.y + 10, pw, ph), &h12, 1, 12, "%d")) ed.h = (h12 % 12) + (ed.h >= 12 ? 12 : 0);
	tw_text(cr, ":", tw_r(tp.x + 20 + pw, tp.y + 10, 30, ph), 40, 0xffffff, TW_CENTER | TW_MIDDLE);
	tw_numpick(2, cr, tw_r(tp.x + 50 + pw, tp.y + 10, pw, ph), &ed.m, 0, 59, "%02d");
	tw_rect apr = tw_r(tp.x + 60 + 2 * pw, tp.y + 10 + ph / 3, 80, ph / 3);
	if (tw_button(tw_id("ampm", 0), cr, apr, ed.h < 12 ? "AM" : "PM")) ed.h = (ed.h + 12) % 24;
	/* the rest of the form */
	double fx = land ? x0 + 400 : x0, fy = land ? y : y + ph + 50, fw = land ? w - fx - 30 : w - 60;
	tw_text(cr, "Repeat", tw_r(fx, fy, fw, 28), 16, 0x9fb2c2, 0); fy += 32;
	double dw = fmin(80, (fw - 6 * 6) / 7);
	for (int d = 0; d < 7; d++) {
		tw_rect r = tw_r(fx + d * (dw + 6), fy, dw, 52); int id = tw_id("day", d);
		bool on = ed.days & 1 << d, hl = tw_held(id, r);
		tw_round_rect(cr, r, 4); tw_rgb(cr, hl ? 0x8033b5e5 : on ? 0xff1d6f93 : 0x50ffffff); cairo_fill(cr);
		if (on) tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 4, r.w, 4), 0x33b5e5);
		tw_text(cr, DAYS[d], r, 16, on ? 0xffffff : 0xc8d2d8, TW_CENTER | TW_MIDDLE);
		if (tw_tap(id, r)) ed.days ^= 1 << d;
	}
	fy += 72;
	tw_text(cr, "Alarm tone", tw_r(fx, fy, fw, 28), 16, 0x9fb2c2, 0); fy += 30;
	char tn[200]; tone_name(ed.tone, tn, sizeof tn);
	if (tw_row(tw_id("tone", 0), cr, tw_r(fx, fy, fw, 56))) tone_open = true;
	tw_text(cr, NT ? tn : "No alarm tones imported", tw_r(fx + 12, fy, fw - 24, 56), 19, 0xffffff, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(fx, fy + 55, fw, 1), 0x40ffffff);
	fy += 76;
	tw_text(cr, "Alarm name", tw_r(fx, fy, fw, 28), 16, 0x9fb2c2, 0); fy += 30;
	tw_entry(tw_id("name", 0), tw_r(fx, fy, fw, 52), ed.label, sizeof ed.label, "Alarm", 19);
	if (tone_open) {
		const char *names[64]; static char nb[64][200]; int sel = 0;
		for (int i = 0; i < NT; i++) { tone_name(tones[i], nb[i], 200); names[i] = nb[i]; if (!strcmp(tones[i], ed.tone)) sel = i; }
		int c = tw_dialog_list(cr, &tone_open, "Alarm tone", names, NT, sel);
		if (c >= 0) {
			snprintf(ed.tone, sizeof ed.tone, "%s", tones[c]);
			char p[800]; tone_path(ed.tone, p, sizeof p); tw_play_stop(preview_h); preview_h = tw_play(p, false);
		}
		if (c == -2) { tw_play_stop(preview_h); preview_h = 0; }
	}
	if (del_open) {
		const char *b[] = { "Cancel", "Delete" };
		if (tw_dialog(cr, &del_open, "Delete alarm", "This alarm will be deleted.", b, 2) == 1) {
			memmove(&AL[editing], &AL[editing + 1], (NA - editing - 1) * sizeof *AL); NA--; save(); close_editor();
		}
	}
}

static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	if (editing == -2) list(cr, w, h); else editor(cr, w, h);
	tw_toast_draw(cr);
}
static void reload(void *ud) { (void)ud; if (editing == -2) { load(); tw_redraw(); } }

int main(int argc, char **argv) {
	paths();
	char self[600]; ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1); self[n > 0 ? n : 0] = 0; if (n <= 0) snprintf(self, sizeof self, "goya-alarm");
	if (argc > 1 && !strcmp(argv[1], "--daemon")) return daemon_main(self);
	if (argc > 2 && !strcmp(argv[1], "--ring")) return ring_main(argc, argv, argv[2]);
	load(); find_tones();
	if (!tw_init(argc, argv, "goya-alarm", "Alarm")) return 1;
	tw_on_back(on_back);
	tw_timer(20000, true, reload, NULL);   /* the daemon may switch a one-time alarm off */
	tw_run(frame);
	tw_play_stop(preview_h);
	return 0;
}
