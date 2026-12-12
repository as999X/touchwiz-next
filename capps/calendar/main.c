/* TabWizDE S Planner — the tablet S Planner (SecCalendar pictures, ics-seccalendar_tablet): leather title bar, paper
 * month grid with the months of the year on the left, the chosen day's events on the right, an event editor with a
 * reminder (rung by goya-alarm --daemon). Events in ~/.local/share/goya-apps/calendar.json
 * [{id, date "YYYY-MM-DD", time "HH:MM" or "", title, place, note, remind (minutes) or null}] */
#define _GNU_SOURCE
#include "tw.h"
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define S "ics-seccalendar_tablet/"
typedef struct { long long id; char date[12], time[8], title[200], place[200], note[2000]; int remind; } event;   /* remind -1 = none */
static event EV[2000]; static int NE;
static char store_dir[512], store[600];

static void load(void) {
	NE = 0;
	json_object *j = json_object_from_file(store);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j) && NE < 2000; i++) {
			json_object *o = json_object_array_get_idx(j, i), *v; event *e = &EV[NE++]; memset(e, 0, sizeof *e); e->remind = -1;
			if (json_object_object_get_ex(o, "id", &v)) e->id = json_object_get_int64(v);
#define STR(k, f) if (json_object_object_get_ex(o, k, &v) && !json_object_is_type(v, json_type_null)) snprintf(e->f, sizeof e->f, "%s", json_object_get_string(v));
			STR("date", date) STR("time", time) STR("title", title) STR("place", place) STR("note", note)
			if (json_object_object_get_ex(o, "remind", &v) && !json_object_is_type(v, json_type_null)) e->remind = json_object_get_int(v);
		}
	json_object_put(j);
}
static int ev_cmp(const void *a, const void *b) { const event *x = a, *y = b; int c = strcmp(x->date, y->date); return c ? c : strcmp(x->time, y->time); }
static void save(void) {
	mkdir(store_dir, 0755);
	if ((NE) > 0) qsort(EV, NE, sizeof *EV, ev_cmp);
	json_object *arr = json_object_new_array();
	for (int i = 0; i < NE; i++) {
		event *e = &EV[i]; json_object *o = json_object_new_object();
		json_object_object_add(o, "id", json_object_new_int64(e->id));
		json_object_object_add(o, "date", json_object_new_string(e->date)); json_object_object_add(o, "time", json_object_new_string(e->time));
		json_object_object_add(o, "title", json_object_new_string(e->title)); json_object_object_add(o, "place", json_object_new_string(e->place));
		json_object_object_add(o, "note", json_object_new_string(e->note));
		json_object_object_add(o, "remind", e->remind < 0 ? NULL : json_object_new_int(e->remind));
		json_object_array_add(arr, o);
	}
	char tmp[620]; snprintf(tmp, sizeof tmp, "%s.tmp", store);
	if (!json_object_to_file_ext(tmp, arr, JSON_C_TO_STRING_PRETTY)) rename(tmp, store);
	json_object_put(arr);
}

/* ------------------------------------------------------------------ dates */
static int Y, M, SY, SM, SD;      /* shown month, selected day */
static int TY, TM, TD;            /* today */
static int days_in(int y, int m) { static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }; return m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 29 : d[m - 1]; }
static int wday(int y, int m, int d) { struct tm t = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = 12 }; mktime(&t); return (t.tm_wday + 6) % 7; }   /* Mon = 0 */
static void iso(int y, int m, int d, char *o) { snprintf(o, 12, "%04d-%02d-%02d", y, m, d); }
static const char *MON[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
static const char *WD[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
static const char *WDL[7] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
static void today(void) { time_t n = time(NULL); struct tm t; localtime_r(&n, &t); TY = t.tm_year + 1900; TM = t.tm_mon + 1; TD = t.tm_mday; }
static void go_today(void) { today(); Y = SY = TY; M = SM = TM; SD = TD; }
static void move(int d) { M += d; if (M < 1) { M = 12; Y--; } if (M > 12) { M = 1; Y++; } }

/* ------------------------------------------------------------------ editor */
static int editing = -2;   /* -2 calendar, -1 new, else index */
static event ed; static int ed_y, ed_m, ed_d, ed_h, ed_min; static bool ed_allday, rem_open, del_open;
static const int REM[] = { -1, 0, 5, 15, 60, 1440 };
static const char *REMS[] = { "No reminder", "On time", "5 minutes before", "15 minutes before", "1 hour before", "1 day before" };

static void open_editor(int i) {
	editing = i;
	if (i >= 0) ed = EV[i];
	else { memset(&ed, 0, sizeof ed); ed.id = (long long)time(NULL) * 1000; iso(SY, SM, SD, ed.date); snprintf(ed.time, sizeof ed.time, "09:00"); ed.remind = 15; }
	sscanf(ed.date, "%d-%d-%d", &ed_y, &ed_m, &ed_d);
	ed_allday = !*ed.time; ed_h = 9; ed_min = 0; if (*ed.time) sscanf(ed.time, "%d:%d", &ed_h, &ed_min);
	tw_focus(i < 0 ? tw_id("title", 0) : 0);
	tw_redraw();
}
static void close_editor(void) { editing = -2; tw_focus(0); tw_redraw(); }
static void save_editor(void) {
	if (ed_d > days_in(ed_y, ed_m)) ed_d = days_in(ed_y, ed_m);
	iso(ed_y, ed_m, ed_d, ed.date);
	if (ed_allday) ed.time[0] = 0; else snprintf(ed.time, sizeof ed.time, "%02d:%02d", ed_h, ed_min);
	if (!*ed.title) snprintf(ed.title, sizeof ed.title, "My event");
	if (editing >= 0) EV[editing] = ed; else if (NE < 2000) EV[NE++] = ed;
	save(); load();
	Y = SY = ed_y; M = SM = ed_m; SD = ed_d;
	close_editor();
}
static bool on_back(void) {
	if (rem_open || del_open) { rem_open = del_open = false; tw_redraw(); return true; }
	if (editing != -2) { close_editor(); return true; }
	return false;
}

static void label(cairo_t *cr, const char *t, double x, double y, double w) { tw_text(cr, t, tw_r(x, y, w, 26), 15, 0x6b5a45, TW_BOLD); }

static void editor(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	tw_pic_fill(cr, S "splanner_bg_paper", tw_r(0, 0, w, h));
	tw_pic_fill(cr, S "cal_bg_top", tw_r(0, 0, w, 56));
	tw_pic_fit(cr, S "ic_launcher_calendar", tw_r(8, 4, 48, 48));
	tw_text(cr, editing >= 0 ? "Edit event" : "Create event", tw_r(64, 0, w - 300, 56), 21, 0xffffff, TW_MIDDLE);
	/* Cancel | Save like the S Planner header buttons */
	tw_rect cb = tw_r(w - 260, 6, 120, 44), sb = tw_r(w - 132, 6, 120, 44);
	if (tw_button(tw_id("cancel", 0), cr, cb, "Cancel")) { close_editor(); return; }
	if (tw_button(tw_id("save", 0), cr, sb, "Save")) { save_editor(); return; }
	bool land = w > h;
	double colw = land ? (w - 60) / 2.0 : w - 40, x1 = 20, x2 = land ? 40 + colw : 20, y = 72;
	tw_rect area = tw_r(0, 56, w, h - 56);
	double off = tw_scroll_begin(cr, tw_id("edscroll", 0), area, land ? 520 : 1000);
	y -= off;
	label(cr, "Title", x1, y, colw); tw_entry(tw_id("title", 0), tw_r(x1, y + 26, colw, 50), ed.title, sizeof ed.title, "Title", 19);
	label(cr, "Date", x1, y + 90, colw);
	tw_numpick(11, cr, tw_r(x1, y + 116, 90, 150), &ed_d, 1, days_in(ed_y, ed_m), "%d");
	tw_numpick(12, cr, tw_r(x1 + 100, y + 116, 140, 150), &ed_m, 1, 12, "%d");
	tw_text(cr, MON[ed_m - 1], tw_r(x1 + 100, y + 116 + 150, 140, 20), 13, 0x6b5a45, TW_CENTER);
	tw_numpick(13, cr, tw_r(x1 + 250, y + 116, 120, 150), &ed_y, 1970, 2100, "%d");
	if (ed_d > days_in(ed_y, ed_m)) ed_d = days_in(ed_y, ed_m);
	double ty = land ? y + 300 : y + 300;
	label(cr, "Time", x1, ty, 100);
	bool timed = !ed_allday;
	tw_text(cr, "All day", tw_r(x1 + 160, ty - 4, 100, 34), 16, 0x333333, TW_MIDDLE);
	tw_switch(tw_id("allday", 0), cr, tw_r(x1 + 250, ty - 6, 110, 38), &ed_allday);
	if (timed) {
		tw_numpick(14, cr, tw_r(x1, ty + 34, 100, 150), &ed_h, 0, 23, "%02d");
		tw_text(cr, ":", tw_r(x1 + 100, ty + 34, 30, 150), 30, 0x333333, TW_CENTER | TW_MIDDLE);
		tw_numpick(15, cr, tw_r(x1 + 130, ty + 34, 100, 150), &ed_min, 0, 59, "%02d");
	}
	double yy = land ? y : ty + 200;
	label(cr, "Location", x2, yy, colw); tw_entry(tw_id("place", 0), tw_r(x2, yy + 26, colw, 50), ed.place, sizeof ed.place, "Location", 18);
	label(cr, "Reminder", x2, yy + 90, colw);
	int ri = 0; for (int i = 0; i < 6; i++) if (REM[i] == ed.remind) ri = i;
	if (tw_row(tw_id("rem", 0), cr, tw_r(x2, yy + 116, colw, 50))) rem_open = true;
	tw_pic_fit(cr, S "splanner_icon_alarm", tw_r(x2 + 6, yy + 116, 32, 50));
	tw_text(cr, REMS[ri], tw_r(x2 + 46, yy + 116, colw - 60, 50), 18, 0x333333, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(x2, yy + 165, colw, 1), 0x30000000);
	label(cr, "Description", x2, yy + 180, colw);
	tw_rect nr = tw_r(x2, yy + 206, colw, 170);
	tw_9(cr, S "splanner_box_bg", nr);
	tw_textarea(tw_id("note", 0), tw_r(nr.x + 10, nr.y + 6, nr.w - 20, nr.h - 12), ed.note, sizeof ed.note, "Description", 17, 30, 0x333333);
	if (editing >= 0 && tw_button(tw_id("delete", 0), cr, tw_r(x2, yy + 392, 160, 48), "Delete")) del_open = true;
	tw_scroll_end(cr);
	if (rem_open) { int c = tw_dialog_list(cr, &rem_open, "Reminder", REMS, 6, ri); if (c >= 0) ed.remind = REM[c]; }
	if (del_open) {
		const char *b[] = { "Cancel", "Delete" };
		if (tw_dialog(cr, &del_open, "Delete", "This event will be deleted.", b, 2) == 1) {
			memmove(&EV[editing], &EV[editing + 1], (NE - editing - 1) * sizeof *EV); NE--; save(); close_editor();
		}
	}
}

/* ------------------------------------------------------------------ month view */
static int count_on(const char *d) { int n = 0; for (int i = 0; i < NE; i++) n += !strcmp(EV[i].date, d); return n; }

static void month(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	tw_pic_fill(cr, S "splanner_bg_paper", tw_r(0, 0, w, h));
	/* leather title bar: icon, month, ‹ ›, Today, + */
	tw_pic_fill(cr, S "cal_bg_top", tw_r(0, 0, w, 56));
	tw_pic_fit(cr, S "ic_launcher_calendar", tw_r(8, 4, 48, 48));
	char t[40]; snprintf(t, sizeof t, "%s %d", MON[M - 1], Y);
	if (tw_icon_button(tw_id("prev", 0), cr, tw_r(62, 6, 44, 44), S "arrow_left")) move(-1);
	tw_text(cr, t, tw_r(110, 0, 230, 56), 22, 0xffffff, TW_MIDDLE | TW_CENTER);
	if (tw_icon_button(tw_id("next", 0), cr, tw_r(342, 6, 44, 44), S "arrow_right")) move(1);
	if (tw_button(tw_id("today", 0), cr, tw_r(w - 190, 8, 110, 40), "Today")) go_today();
	if (tw_icon_button(tw_id("add", 0), cr, tw_r(w - 70, 4, 60, 48), "ics-framework/ic_menu_add")) open_editor(-1);
	bool narrow = w < 800;
	double top = 56, side = narrow ? 0 : 76, dayw = narrow ? 0 : 260;
	/* months on the left */
	if (!narrow) {
		double mh = (h - top) / 12.0;
		for (int i = 0; i < 12; i++) {
			tw_rect r = tw_r(0, top + i * mh, side, mh); int id = tw_id("mon", i);
			if (i + 1 == M) tw_9(cr, S "cal_focus", r);
			else if (tw_held(id, r)) tw_9(cr, S "list_pressed_holo", r);
			char m3[4]; snprintf(m3, sizeof m3, "%.3s", MON[i]);
			tw_text(cr, m3, r, 16, i + 1 == M ? 0xffffff : 0x5a4a38, TW_CENTER | TW_MIDDLE | (i + 1 == M ? TW_BOLD : 0));
			if (tw_tap(id, r)) M = i + 1;
		}
		tw_fill_rect(cr, tw_r(side - 1, top, 1, h - top), 0x40000000);
	}
	/* the grid */
	double gbot = narrow ? round(h * 0.62) : h;   /* portrait: the day's events under the grid */
	double gx = side, gw = w - side - dayw, hy = top + 4;
	for (int c = 0; c < 7; c++) tw_text(cr, WD[c], tw_r(gx + c * gw / 7, hy, gw / 7, 26), 13, c == 6 ? 0xc0392b : c == 5 ? 0x2b6cc0 : 0x6b5a45, TW_CENTER | TW_MIDDLE | TW_BOLD);
	int first = wday(Y, M, 1), nd = days_in(Y, M), rows = (first + nd + 6) / 7;
	double gy = hy + 30, ch = (gbot - gy - 6) / rows, cw = gw / 7;
	int py = M == 1 ? Y - 1 : Y, pm = M == 1 ? 12 : M - 1, pnd = days_in(py, pm);
	for (int i = 0; i < rows * 7; i++) {
		int d = i - first + 1, yy = Y, mm = M; bool other = false;
		if (d < 1) { d += pnd; yy = py; mm = pm; other = true; }
		else if (d > nd) { d -= nd; mm = M == 12 ? 1 : M + 1; yy = M == 12 ? Y + 1 : Y; other = true; }
		double rx0 = round(gx + (i % 7) * cw), ry0 = round(gy + (i / 7) * ch);
		tw_rect r = tw_r(rx0, ry0, round(gx + (i % 7 + 1) * cw) - rx0, round(gy + (i / 7 + 1) * ch) - ry0);
		int id = tw_id("day", yy * 400 + mm * 32 + d);
		bool istoday = yy == TY && mm == TM && d == TD, sel = yy == SY && mm == SM && d == SD;
		tw_9(cr, other ? S "cal_bg_month_02" : S "cal_bg_month", r);
		tw_fill_rect(cr, tw_r(r.x + r.w - 1, r.y, 1, r.h), 0xc8b68a); tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 1, r.w, 1), 0xc8b68a);
		if (istoday) tw_9(cr, S "cal_today", tw_r(r.x + 2, r.y + 2, r.w - 4, r.h - 4));
		if (sel) tw_9(cr, S "cal_focus", tw_r(r.x + 1, r.y + 1, r.w - 2, r.h - 2));
		else if (tw_held(id, r)) tw_9(cr, S "list_pressed_holo", r);
		char n[4]; snprintf(n, sizeof n, "%d", d);
		uint32_t col = other ? 0xb0a490 : (i % 7) == 6 ? 0xc0392b : (i % 7) == 5 ? 0x2b6cc0 : 0x3a3024;
		if (sel) col = 0xffffff;
		tw_text(cr, n, tw_r(r.x + 6, r.y + 2, r.w - 12, 26), 18, col, 0);
		/* up to three event titles */
		char ds[12]; iso(yy, mm, d, ds); int k = 0;
		for (int e = 0; e < NE && k < 3; e++) if (!strcmp(EV[e].date, ds)) {
			double ey = r.y + 28 + k * 17; if (ey + 16 > r.y + r.h) break;
			tw_fill_rect(cr, tw_r(r.x + 4, ey + 3, 3, 11), 0x4b92b7);
			tw_text(cr, EV[e].title, tw_r(r.x + 10, ey, r.w - 14, 17), 12, sel ? 0xffffff : 0x1d6fa5, 0);
			k++;
		}
		if (tw_tap(id, r)) {
			SY = yy; SM = mm; SD = d; if (other) { Y = yy; M = mm; }
		}
	}
	/* the chosen day */
	{
		tw_rect dp = narrow ? tw_r(0, gbot, w, h - gbot) : tw_r(w - dayw, top, dayw, h - top);
		tw_fill_rect(cr, tw_r(dp.x, dp.y, 2, dp.h), 0x30000000);
		char dt[60]; snprintf(dt, sizeof dt, "%s, %d %s", WDL[wday(SY, SM, SD)], SD, MON[SM - 1]);
		tw_9(cr, S "group_title_bg", tw_r(dp.x + 2, dp.y, dp.w - 2, 46));
		tw_text(cr, dt, tw_r(dp.x + 12, dp.y, dp.w - 24, 46), 16, 0x3a3024, TW_MIDDLE | TW_BOLD);
		char ds[12]; iso(SY, SM, SD, ds);
		double ey = dp.y + 52; int n = 0;
		for (int e = 0; e < NE; e++) if (!strcmp(EV[e].date, ds)) {
			tw_rect r = tw_r(dp.x, ey, dp.w, 62);
			if (tw_row(tw_id("ev", (int)EV[e].id), cr, r)) open_editor(e);
			tw_text(cr, EV[e].title, tw_r(r.x + 14, r.y + 8, r.w - 28, 24), 16, 0x222222, 0);
			char s2[260]; snprintf(s2, sizeof s2, "%s%s%s", *EV[e].time ? EV[e].time : "All day", *EV[e].place ? "  ·  " : "", EV[e].place);
			tw_text(cr, s2, tw_r(r.x + 14, r.y + 34, r.w - 50, 20), 13, 0x777777, 0);
			if (EV[e].remind >= 0) tw_pic_fit(cr, S "list_icon_reminder", tw_r(r.x + r.w - 34, r.y + 32, 22, 22));
			tw_fill_rect(cr, tw_r(r.x + 8, r.y + 61, r.w - 16, 1), 0x20000000);
			ey += 62; n++;
		}
		if (!n) {
			double isz = fmin(140, dp.h - 120); tw_rect nr = tw_r(dp.x + dp.w / 2 - isz / 2, dp.y + 56, isz, isz);
			int id = tw_id("noev", 0);
			tw_pic_fit(cr, tw_held(id, nr) ? S "splaner_noitems_press" : S "splaner_noitems", nr);
			tw_text(cr, "No events", tw_r(dp.x, nr.y + nr.h + 4, dp.w, 24), 16, 0x8a7a65, TW_CENTER);
			tw_text(cr, "Tap to create an event", tw_r(dp.x, nr.y + nr.h + 28, dp.w, 20), 13, 0xa09080, TW_CENTER);
			if (tw_tap(id, nr)) open_editor(-1);
		} else if (tw_button(tw_id("addday", 0), cr, tw_r(dp.x + 12, ey + 10, dp.w - 24, 46), "Create event")) open_editor(-1);
	}
	(void)count_on;
}

static void frame(cairo_t *cr, int w, int h) {
	if (editing == -2) month(cr, w, h); else editor(cr, w, h);
	/* keys: arrows move the month, t today */
	if (editing == -2) {
		tw_key k;
		while (tw_next_key(&k)) {
			if (k.sym == 0xff55 || k.sym == 0xff51) move(-1);       /* Page Up, Left */
			else if (k.sym == 0xff56 || k.sym == 0xff53) move(1);   /* Page Down, Right */
			else if (k.text[0] == 't') go_today();
		}
	}
	tw_toast_draw(cr);
}

static void tick(void *ud) { (void)ud; int d = TD; today(); if (d != TD) tw_redraw(); }

int main(int argc, char **argv) {
	snprintf(store_dir, sizeof store_dir, "%s/.local/share/goya-apps", getenv("HOME"));
	snprintf(store, sizeof store, "%s/calendar.json", store_dir);
	load(); go_today();
	if (!tw_init(argc, argv, "goya-calendar", "S Planner")) return 1;
	tw_on_back(on_back);
	tw_timer(60000, true, tick, NULL);
	tw_run(frame);
	return 0;
}
