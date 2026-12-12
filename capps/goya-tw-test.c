/* libtw self test: every widget on one screen (not installed as an app icon) */
#include "tw.h"
#include <stdio.h>

static char text[256];
static bool chk, sw, menu, dlg, lst;
static double sl = 0.3;
static int choice = 1;

static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	if (tw_actionbar(cr, "ics-settings/ic_launcher_settings", "libtw test", true)) tw_quit();
	if (tw_ab_overflow(tw_id("ovf", 0), cr)) menu = true;
	double y = TW_AB_H;
	tw_rect list = tw_r(0, y, w, h - y);
	double off = tw_scroll_begin(cr, tw_id("list", 0), list, 40 * TW_ROW_H + 300);
	double cy = y - off;
	tw_section(cr, tw_r(0, cy, w, 36), "Widgets"); cy += 40;
	tw_entry(tw_id("entry", 0), tw_r(16, cy, w - 32, 48), text, sizeof text, "Type here", 18); cy += 60;
	if (tw_button(tw_id("btn", 0), cr, tw_r(16, cy, 200, 48), "Dialog")) dlg = true;
	if (tw_button(tw_id("btn", 1), cr, tw_r(232, cy, 200, 48), "Choose")) lst = true;
	cy += 60;
	tw_check(tw_id("chk", 0), cr, tw_r(16, cy, 48, 48), &chk);
	tw_switch(tw_id("sw", 0), cr, tw_r(w - 140, cy, 120, 48), &sw);
	cy += 60;
	tw_slider(tw_id("sl", 0), cr, tw_r(16, cy, w - 32, 48), &sl); cy += 60;
	tw_progress(cr, tw_r(16, cy, w - 32, 6), sl); cy += 20;
	tw_progress(cr, tw_r(16, cy, w - 32, 6), -1); cy += 30;
	tw_spinner(cr, 50, cy + 30, 48); cy += 70;
	for (int i = 0; i < 40; i++) {
		tw_rect r = tw_r(0, cy, w, TW_ROW_H);
		if (r.y + r.h > y && r.y < h) {
			char t[64]; snprintf(t, sizeof t, "Row %d", i + 1);
			if (tw_row(tw_id("row", i), cr, r)) { snprintf(t, sizeof t, "Tapped row %d", i + 1); tw_toast(t); }
			if (tw_longpress(tw_id("row", i), r)) tw_toast("Long press");
			tw_text(cr, t, tw_r(r.x + 16, r.y, r.w - 32, r.h), 19, 0xffffff, TW_MIDDLE);
		}
		cy += TW_ROW_H;
	}
	tw_scroll_end(cr);
	const char *items[] = { "Settings", "Help", "Quit" };
	int m = tw_menu(cr, &menu, w - 240, TW_AB_H, items, 3);
	if (m == 2) tw_quit(); else if (m >= 0) tw_toast(items[m]);
	const char *b[] = { "Cancel", "OK" };
	int d = tw_dialog(cr, &dlg, "Dialog", "A dialog with the firmware's own frame and two buttons.", b, 2);
	if (d >= 0) tw_toast(b[d]);
	const char *opts[] = { "Low", "Medium", "High" };
	int c = tw_dialog_list(cr, &lst, "Quality", opts, 3, choice);
	if (c >= 0) choice = c;
	tw_toast_draw(cr);
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-tw-test", "libtw test")) return 1;
	tw_run(frame);
	return 0;
}
