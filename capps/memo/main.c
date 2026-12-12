/* TabWizDE Memo — the tablet Memo board (SecTabletMemo pictures, ics-sectabletmemo): post-its pinned on the cork
 * board, a ruled paper editor in five colours. Notes in ~/.local/share/goya/memo.json ([{text, c, t}]). */
#define _GNU_SOURCE
#include "tw.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h>

#define M "ics-sectabletmemo/"
static const char *COL[5] = { "yellow", "pink", "green", "blue", "purple" };
static const uint32_t INK[5] = { 0x3b3020, 0x4a2a30, 0x2e3b22, 0x22304a, 0x36284a };

typedef struct { char *text; int c; double t; bool sel; } note;
static note N[500]; static int NN;
static char store[512];

static int col_index(const char *c) { for (int i = 0; i < 5; i++) if (!strcmp(c, COL[i])) return i; return 0; }
static void load(void) {
	snprintf(store, sizeof store, "%s/.local/share/goya/memo.json", getenv("HOME"));
	json_object *j = json_object_from_file(store);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j) && NN < 500; i++) {
			json_object *o = json_object_array_get_idx(j, i), *v;
			note *n = &N[NN++]; memset(n, 0, sizeof *n);
			n->text = strdup(json_object_object_get_ex(o, "text", &v) ? json_object_get_string(v) : "");
			n->c = json_object_object_get_ex(o, "c", &v) ? col_index(json_object_get_string(v)) : 0;
			n->t = json_object_object_get_ex(o, "t", &v) ? json_object_get_double(v) : 0;
		}
	json_object_put(j);
}
static void save(void) {
	char d[512]; snprintf(d, sizeof d, "%s/.local/share/goya", getenv("HOME")); mkdir(d, 0755);
	json_object *a = json_object_new_array();
	for (int i = 0; i < NN; i++) {
		json_object *o = json_object_new_object();
		json_object_object_add(o, "text", json_object_new_string(N[i].text));
		json_object_object_add(o, "c", json_object_new_string(COL[N[i].c]));
		json_object_object_add(o, "t", json_object_new_double(N[i].t));
		json_object_array_add(a, o);
	}
	char tmp[520]; snprintf(tmp, sizeof tmp, "%s.tmp", store);
	if (!json_object_to_file_ext(tmp, a, JSON_C_TO_STRING_PLAIN)) rename(tmp, store);
	json_object_put(a);
}

/* newest first */
static int order[500]; static int NO;
static char query[200];
static void sort_view(void) {
	NO = 0;
	for (int i = 0; i < NN; i++) if (!*query || strcasestr(N[i].text, query)) order[NO++] = i;
	for (int i = 1; i < NO; i++) for (int j = i; j > 0 && N[order[j]].t > N[order[j - 1]].t; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
}

/* ------------------------------------------------------------------ state */
static int editing = -2;          /* -2 board, -1 new note, else index */
static char ed_text[8192]; static int ed_col;
/* goya-memo FILE: Memo is the text viewer / editor of My Files (editing == -3) */
static char *ed_buf = ed_text; static size_t ed_cap = sizeof ed_text; static char file_path[4096], *file_orig; static bool picker, del_mode, del_ask, searching;
static int ask_one = -1;

static void open_editor(int i) {
	editing = i;
	snprintf(ed_text, sizeof ed_text, "%s", i >= 0 ? N[i].text : "");
	ed_col = i >= 0 ? N[i].c : 0; picker = false;
	tw_focus(tw_id("paper", 0));
	tw_redraw();
}
static void save_file(void) {
	if (!file_orig || !strcmp(file_orig, ed_buf)) return;
	if (tw_write_file(file_path, ed_buf, strlen(ed_buf))) { free(file_orig); file_orig = strdup(ed_buf); tw_toast("Saved"); }
	else tw_toast("Could not save the file");
}
static void close_editor(bool keep) {
	if (editing == -3) { if (keep) save_file(); tw_quit(); return; }
	if (keep) {
		char *t = ed_text; while (*t == ' ' || *t == '\n') t++;
		if (*t) {
			if (editing < 0 && NN < 500) { editing = NN++; N[editing].text = NULL; }
			if (editing >= 0) { free(N[editing].text); N[editing].text = strdup(ed_text); N[editing].c = ed_col; N[editing].t = (double)time(NULL); }
			save();
		}
	}
	editing = -2; tw_focus(0); sort_view(); tw_redraw();
}
static void delete_index(int i) {
	if (i < 0 || i >= NN) return;
	free(N[i].text); memmove(&N[i], &N[i + 1], (NN - i - 1) * sizeof *N); NN--;
}

static bool on_back(void) {
	if (picker) { picker = false; tw_redraw(); return true; }
	if (editing != -2) { close_editor(true); return true; }
	if (del_mode) { del_mode = false; for (int i = 0; i < NN; i++) N[i].sel = false; tw_redraw(); return true; }
	if (searching) { searching = false; query[0] = 0; tw_focus(0); sort_view(); tw_redraw(); return true; }
	return false;
}

static bool top_icon(int id, cairo_t *cr, tw_rect r, const char *pic) {
	bool h = tw_held(id, r);
	if (h) tw_9(cr, M "memo_topmenu_pressed_bg", r);
	tw_pic_fit(cr, pic, r);
	return tw_tap(id, r);
}

static void topbar(cairo_t *cr, int w) {
	tw_pic_fill(cr, M "memo_cork_top_bg", tw_r(0, 0, w, 56));
	if (del_mode) {
		int n = 0; for (int i = 0; i < NN; i++) n += N[i].sel;
		char t[64]; snprintf(t, sizeof t, "%d selected", n);
		if (top_icon(tw_id("dcancel", 0), cr, tw_r(8, 4, 56, 48), M "memo_action_bar_delete_cancel")) on_back();
		tw_text(cr, t, tw_r(72, 0, w - 200, 56), 19, 0xffffff, TW_MIDDLE);
		if (top_icon(tw_id("ddone", 0), cr, tw_r(w - 64, 4, 56, 48), n ? M "memo_action_bar_delete_done" : M "memo_action_bar_delete_done_dim") && n) del_ask = true;
		return;
	}
	tw_pic_fit(cr, M "home_icon_memo", tw_r(10, 6, 44, 44));
	if (searching) {
		if (tw_entry(tw_id("q", 0), tw_r(64, 8, w - 200, 40), query, sizeof query, "Search", 18)) {}
		sort_view();
	} else {
		char t[64]; snprintf(t, sizeof t, "Memo (%d)", NN);
		tw_text(cr, t, tw_r(64, 0, w / 2.0, 56), 20, 0xffffff, TW_MIDDLE);
	}
	if (top_icon(tw_id("add", 0), cr, tw_r(w - 192, 4, 56, 48), M "memo_title_icon_add")) open_editor(-1);
	if (top_icon(tw_id("search", 0), cr, tw_r(w - 128, 4, 56, 48), M "memo_title_icon_search")) {
		searching = !searching; if (searching) tw_focus(tw_id("q", 0)); else { query[0] = 0; tw_focus(0); } sort_view();
	}
	if (top_icon(tw_id("del", 0), cr, tw_r(w - 64, 4, 56, 48), NN ? M "memo_title_icon_delete" : M "memo_title_icon_delete_dim") && NN) del_mode = true;
}

static void board(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, M "memo_cork_bg", tw_r(0, 56, w, h - 56));
	topbar(cr, w);
	if (!NO) {
		tw_pic_fit(cr, M "nomemos", tw_r(0, h / 2.0 - 80, w, 126));
		tw_text(cr, *query ? "No results found" : "No memos", tw_r(0, h / 2.0 + 56, w, 30), 19, 0xffffff, TW_CENTER);
		if (!*query) tw_text(cr, "Tap + to create a memo", tw_r(0, h / 2.0 + 86, w, 24), 15, 0xf0e6d6, TW_CENTER);
		return;
	}
	int cols = (int)fmax(1, floor((w - 20) / 214.0));
	double cw = (w - 20.0) / cols, ns = fmin(234, cw - 16), chh = ns + 18;
	int rows = (NO + cols - 1) / cols;
	tw_rect area = tw_r(0, 56, w, h - 56);
	double off = tw_scroll_begin(cr, tw_id("board", 0), area, rows * chh + 30);
	for (int k = 0; k < NO; k++) {
		int i = order[k]; note *n = &N[i];
		double x = 10 + (k % cols) * cw + (cw - ns) / 2, y = 56 + 18 + (k / cols) * chh - off;
		if (y + chh < 56 || y > h) continue;
		tw_rect r = tw_r(x, y, ns, ns);
		int id = tw_id("note", i);
		bool held = tw_held(id, r);
		char pic[80]; snprintf(pic, sizeof pic, M "memo_post_shape%d_%s%s", 1 + i % 4, COL[n->c], held ? "_press" : "");
		if (!tw_pic_fill(cr, pic, r)) { snprintf(pic, sizeof pic, M "memo_post_shape%d_%s", 1 + i % 4, COL[n->c]); tw_pic_fill(cr, pic, r); }
		tw_text(cr, n->text, tw_r(r.x + 22, r.y + 34, r.w - 44, r.h - 76), 16, INK[n->c], TW_WRAP);
		char d[40]; time_t tt = (time_t)n->t; strftime(d, sizeof d, "%d/%m/%Y", localtime(&tt));
		tw_text(cr, d, tw_r(r.x + 20, r.y + r.h - 40, r.w - 40, 20), 12, 0x7a6a50, TW_RIGHT);
		tw_pic(cr, M "memo_board_icon_pin", r.x + r.w / 2 - 35, r.y - 26);
		if (del_mode && n->sel) tw_pic_fill(cr, M "memo_post_selected", tw_r(r.x + 10, r.y + 10, r.w - 20, r.h - 20));
		if (tw_longpress(id, r) && !del_mode) { ask_one = i; del_ask = true; }
		if (tw_tap(id, r)) { if (del_mode) n->sel = !n->sel; else open_editor(i); }
	}
	tw_scroll_end(cr);
}

static void editor(cairo_t *cr, int w, int h) {
	tw_pic_fill(cr, M "memo_cork_bg", tw_r(0, 0, w, h));
	/* the paper */
	double pw = fmin(w - 40, 900), ph = h - 40;
	tw_rect pr = tw_r((w - pw) / 2, 20, pw, ph);
	static const char *paper[5] = { M "memo_yellowboard_bg", M "memo_pinkboard_bg", M "memo_greenboard_bg", M "memo_blueboard_bg", M "memo_purpleboard_bg" };
	if (!tw_9(cr, paper[ed_col], pr)) tw_fill_rect(cr, pr, 0xfff6a8);
	/* the icon box at the top right of the paper */
	static const char *icons[3] = { M "memo_yellowboard_icon_back", M "memo_yellowboard_icon_color", M "memo_yellowboard_icon_delete" };
	int nic = editing == -3 ? 2 : 3;   /* a file: no delete */
	double ib = 52, ix = pr.x + pr.w - nic * ib - 20, iy = pr.y + 14;
	tw_9(cr, M "memo_yellowboard_iconbox", tw_r(ix, iy, nic * ib, 44));
	for (int i = 0; i < nic; i++) {
		tw_rect r = tw_r(ix + i * ib, iy, ib, 44); int id = tw_id("ib", i);
		bool held = tw_held(id, r);
		if (held) tw_9(cr, M "memo_yellowboard_iconbox_pressed", r);
		char pn[90]; snprintf(pn, sizeof pn, "%s%s", icons[i], held ? "_press" : "");
		tw_pic_fit(cr, pn, r);
		if (i < nic - 1) tw_fill_rect(cr, tw_r(r.x + r.w - 1, r.y + 8, 1, r.h - 16), 0x30000000);
		if (tw_tap(id, r)) {
			if (i == 0) { close_editor(true); return; }
			if (i == 1) picker = !picker;
			if (i == 2) { if (editing >= 0) { ask_one = editing; del_ask = true; } else close_editor(false); }
		}
	}
	char d[300]; time_t now = editing >= 0 ? (time_t)N[editing].t : time(NULL); strftime(d, sizeof d, "%d %B %Y  %H:%M", localtime(&now));
	if (editing == -3) { const char *b = strrchr(file_path, '/'); snprintf(d, sizeof d, "%s%s", b ? b + 1 : file_path, file_orig && strcmp(file_orig, ed_buf) ? "  *" : ""); }
	tw_text(cr, d, tw_r(pr.x + 30, iy, pr.w - nic * ib - 70, 44), editing == -3 ? 17 : 14, 0x80000000 | INK[ed_col], TW_MIDDLE);
	if (editing == -3 && tw_shortcut(XKB_KEY_s, TW_MOD_CTRL)) save_file();
	/* ruled lines and the text */
	double lh = 38, tx = pr.x + 30, ty = pr.y + 70, tw = pr.w - 60, th = pr.h - 90;
	static const char *line[5] = { M "memo_yellowboard_2pxline", M "memo_preview_2pxline_pink", M "memo_preview_2pxline_green", M "memo_preview_2pxline_blue", M "memo_preview_2pxline_purple" };
	for (double y = ty + lh - 2; y < ty + th; y += lh) tw_pic_fill(cr, line[ed_col], tw_r(tx - 8, y, tw + 16, 2));
	tw_textarea(tw_id("paper", 0), tw_r(tx, ty, tw, floor(th / lh) * lh), ed_buf, ed_cap, "Tap to write", editing == -3 ? 18 : 21, editing == -3 ? 32 : lh, INK[ed_col]);
	/* colour picker under the colour icon */
	if (picker) {
		tw_rect cp = tw_r(ix + ib * 1.5 - 223, iy + 44, 446, 110);
		tw_layer_push(tw_r(0, 0, w, h));
		tw_pic_fill(cr, M "memo_colorpicker_bg", cp);
		for (int i = 0; i < 5; i++) {
			tw_rect b = tw_r(cp.x + 28 + i * 80, cp.y + 36, 54, 54); int id = tw_id("cbox", i);
			char pn[80]; snprintf(pn, sizeof pn, M "memo_colorpicker_box_%s", COL[i]);
			tw_pic_fill(cr, pn, b);
			if (i == ed_col) tw_pic_fill(cr, M "memo_colorpicker_box_select", b);
			if (tw_held(id, b)) tw_pic_fill(cr, M "memo_colorpicker_box_pressed", b);
			if (tw_tap(id, b)) { ed_col = i; picker = false; }
		}
		if (tw_tap(tw_id("cpout", 0), tw_r(0, 0, w, h))) picker = false;
		tw_layer_pop();
	}
}


/* ------------------------------------------------------------------ alpha5: GNOME / Plasma look (no Samsung picture)
 * a header bar, notes as cards on the window colour with the note's colour as a band, a plain editor page */
static const uint32_t TINT[5] = { 0xf6d32d, 0xe66ba0, 0x57e389, 0x62a0ea, 0xc061cb };   /* the five note colours */
static const char *TNAME[5] = { "Yellow", "Pink", "Green", "Blue", "Purple" };
static uint32_t mix(uint32_t a, uint32_t b, double t) {
	int r = ((a >> 16) & 255) * (1 - t) + ((b >> 16) & 255) * t, g = ((a >> 8) & 255) * (1 - t) + ((b >> 8) & 255) * t, bl = (a & 255) * (1 - t) + (b & 255) * t;
	return (uint32_t)(r << 16 | g << 8 | bl);
}
static bool hb_btn(int id, cairo_t *cr, double x, const char *icon) { return tw_sym_button(id, cr, tw_r(x, 8, 40, TW_AB_H - 16), icon, false); }
static void lboard(cairo_t *cr, int w, int h) {
	tw_fill_rect(cr, tw_r(0, 0, w, h), tw_c(TW_C_BG));
	uint32_t fg = tw_c(TW_C_FG), fg2 = tw_c(TW_C_FG2);
	if (del_mode) {
		int n = 0; for (int i = 0; i < NN; i++) n += N[i].sel;
		char t[64]; snprintf(t, sizeof t, "%d selected", n);
		tw_actionbar(cr, NULL, t, false);
		if (hb_btn(tw_id("dcancel", 0), cr, 8, "window-close")) on_back();
		if (n && tw_look_button(tw_id("ddone", 0), cr, tw_r(w - 104, 8, 96, TW_AB_H - 16), "Delete", TW_BTN_DESTRUCTIVE)) del_ask = true;
	} else {
		char t[64]; snprintf(t, sizeof t, "Memo (%d)", NN);
		tw_actionbar(cr, M "home_icon_memo", searching ? NULL : t, false);
		if (searching) { tw_rect er = tw_r(w * 0.2, 9, w * 0.6 - 60, TW_AB_H - 18); tw_round_rect(cr, er, tw_radius()); tw_rgb(cr, tw_c(TW_C_VIEW)); cairo_fill(cr);
			tw_entry(tw_id("q", 0), tw_r(er.x + 8, er.y, er.w - 16, er.h), query, sizeof query, "Search", 16); sort_view(); }
		if (hb_btn(tw_id("add", 0), cr, w - 144, "list-add")) open_editor(-1);
		if (hb_btn(tw_id("search", 0), cr, w - 96, "system-search")) { searching = !searching; if (searching) tw_focus(tw_id("q", 0)); else { query[0] = 0; tw_focus(0); } sort_view(); }
		if (NN && hb_btn(tw_id("del", 0), cr, w - 48, "user-trash")) del_mode = true;
	}
	double top = TW_AB_H;
	if (!NO) {
		if (!tw_sym(cr, "document-edit", tw_r(0, h / 2.0 - 70, w, 64), fg2)) {}
		tw_text(cr, *query ? "No results found" : "No memos", tw_r(0, h / 2.0 + 6, w, 30), 20, fg, TW_CENTER | TW_BOLD);
		if (!*query) tw_text(cr, "Tap + to create a memo", tw_r(0, h / 2.0 + 38, w, 24), 15, fg2, TW_CENTER);
		return;
	}
	double pad = w < 600 ? 12 : 18;   /* narrow (portrait, Phosh): one or two columns */
	int cols = (int)fmax(1, floor((w - 2 * pad) / 230.0));
	double gap = 12, cw = (w - 2 * pad - gap * (cols - 1)) / cols, chh = 168;
	int rows = (NO + cols - 1) / cols;
	tw_rect area = tw_r(0, top, w, h - top);
	double off = tw_scroll_begin(cr, tw_id("board", 0), area, rows * (chh + gap) + 24);
	for (int k = 0; k < NO; k++) {
		int i = order[k]; note *n = &N[i];
		double x = pad + (k % cols) * (cw + gap), y = top + pad + (k / cols) * (chh + gap) - off;
		if (y + chh < top || y > h) continue;
		tw_rect r = tw_r(x, y, cw, chh); int id = tw_id("note", i);
		bool held = tw_held(id, r), sel = del_mode && n->sel;
		/* a card faintly tinted with the note's colour, its colour as a dot beside the date (GNOME Notes / Kirigami cards) */
		tw_card(cr, r, mix(tw_c(TW_C_VIEW), TINT[n->c], tw_look() == TW_LOOK_PLASMA ? (tw_look_dark() ? 0.06 : 0.09) : (tw_look_dark() ? 0.10 : 0.12)));
		double rad = tw_look() == TW_LOOK_GNOME ? 12 : 6;
		if (held) { tw_round_rect(cr, r, rad); tw_rgb(cr, tw_look_dark() ? 0x14ffffff : 0x0f000006); cairo_fill(cr); }
		if (sel) { tw_round_rect(cr, tw_r(r.x + 1, r.y + 1, r.w - 2, r.h - 2), rad); tw_rgb(cr, tw_c(TW_C_ACCENT)); cairo_set_line_width(cr, 2); cairo_stroke(cr); }
		tw_text(cr, n->text, tw_r(r.x + 18, r.y + 16, r.w - 36, r.h - 52), 15, fg, TW_WRAP);
		char d[40]; time_t tt = (time_t)n->t; strftime(d, sizeof d, "%d %b", localtime(&tt));
		cairo_new_sub_path(cr); cairo_arc(cr, r.x + 23, r.y + r.h - 22, 5, 0, 2 * M_PI); tw_rgb(cr, TINT[n->c]); cairo_fill(cr);
		tw_text(cr, d, tw_r(r.x + 36, r.y + r.h - 32, r.w - 54, 20), 13, fg2, TW_MIDDLE);
		if (del_mode) { bool on = n->sel; tw_check(tw_id("nchk", i), cr, tw_r(r.x + r.w - 40, r.y + r.h - 40, 32, 32), &on); }
		if (tw_longpress(id, r) && !del_mode) { ask_one = i; del_ask = true; }
		if (tw_tap(id, r)) { if (del_mode) n->sel = !n->sel; else open_editor(i); }
	}
	tw_scroll_end(cr);
}
static void leditor(cairo_t *cr, int w, int h) {
	uint32_t fg = tw_c(TW_C_FG), fg2 = tw_c(TW_C_FG2);
	tw_fill_rect(cr, tw_r(0, 0, w, h), tw_c(TW_C_VIEW));
	char d[300]; time_t now = editing >= 0 ? (time_t)N[editing].t : time(NULL); strftime(d, sizeof d, "%d %B %Y  %H:%M", localtime(&now));
	if (editing == -3) { const char *b = strrchr(file_path, '/'); snprintf(d, sizeof d, "%s%s", b ? b + 1 : file_path, file_orig && strcmp(file_orig, ed_buf) ? "  *" : ""); }
	if (tw_actionbar(cr, M "home_icon_memo", editing == -3 ? d : (editing == -1 ? "New memo" : "Memo"), true)) { close_editor(true); return; }
	double bx = w - 48;
	if (editing != -3) {
		if (hb_btn(tw_id("ib", 2), cr, bx, "user-trash")) { if (editing >= 0) { ask_one = editing; del_ask = true; } else { close_editor(false); return; } }
		bx -= 48;
		/* the colour button: a dot of the note's colour */
		tw_rect cb = tw_r(bx, 8, 40, TW_AB_H - 16);
		if (tw_held(tw_id("ib", 1), cb)) { tw_round_rect(cr, cb, tw_radius()); tw_rgb(cr, tw_c(TW_C_BTNP)); cairo_fill(cr); }
		cairo_new_sub_path(cr); cairo_arc(cr, cb.x + 20, cb.y + cb.h / 2, 8, 0, 2 * M_PI); tw_rgb(cr, TINT[ed_col]); cairo_fill_preserve(cr); tw_rgb(cr, tw_c(TW_C_LINE)); cairo_set_line_width(cr, 1); cairo_stroke(cr);
		if (tw_tap(tw_id("ib", 1), cb)) picker = !picker;
	} else if (tw_look_button(tw_id("fsave", 0), cr, tw_r(w - 96, 8, 88, TW_AB_H - 16), "Save", TW_BTN_SUGGESTED)) save_file();
	if (editing == -3 && tw_shortcut(XKB_KEY_s, TW_MOD_CTRL)) save_file();
	double pw = fmin(w - 32, 860), tx = (w - pw) / 2, ty = TW_AB_H + 16;
	if (editing != -3) { tw_fill_rect(cr, tw_r(0, TW_AB_H, w, 3), TINT[ed_col]); tw_text(cr, d, tw_r(tx, ty, pw, 22), 13, fg2, 0); ty += 30; }
	tw_textarea(tw_id("paper", 0), tw_r(tx, ty, pw, h - ty - 16), ed_buf, ed_cap, "Tap to write", editing == -3 ? 17 : 19, editing == -3 ? 28 : 30, fg);
	if (picker) {   /* a popover of the five colours under the colour button */
		tw_layer_push(tw_r(0, 0, w, h));
		if (tw_tap(tw_id("cpout", 0), tw_r(0, 0, w, h))) picker = false;
		tw_rect cp = tw_r(fmin(bx - 120, w - 300), TW_AB_H - 4, 292, 120);
		tw_card(cr, cp, 0);
		for (int i = 0; i < 5; i++) {
			tw_rect b = tw_r(cp.x + 14 + i * 54, cp.y + 16, 48, 48); int id = tw_id("cbox", i);
			cairo_new_sub_path(cr); cairo_arc(cr, b.x + 24, b.y + 24, 18, 0, 2 * M_PI); tw_rgb(cr, TINT[i]); cairo_fill(cr);
			if (i == ed_col) { cairo_new_sub_path(cr); cairo_arc(cr, b.x + 24, b.y + 24, 22, 0, 2 * M_PI); tw_rgb(cr, tw_c(TW_C_ACCENT)); cairo_set_line_width(cr, 2.5); cairo_stroke(cr); }
			tw_text(cr, TNAME[i], tw_r(b.x - 4, b.y + 52, 56, 20), 11, fg2, TW_CENTER);
			if (tw_tap(id, b)) { ed_col = i; picker = false; }
		}
		tw_layer_pop();
	}
}

static bool on_close(void) { if (editing != -2) close_editor(true); return true; }

static void frame(cairo_t *cr, int w, int h) {
	if (tw_look() != TW_LOOK_TOUCHWIZ) { if (editing != -2) leditor(cr, w, h); else lboard(cr, w, h); }
	else { tw_set_dark(true); if (editing != -2) editor(cr, w, h); else board(cr, w, h); }
	if (del_ask) {
		int n = 0; if (ask_one < 0) for (int i = 0; i < NN; i++) n += N[i].sel;
		char m[120]; snprintf(m, sizeof m, ask_one >= 0 ? "This memo will be deleted." : "%d memos will be deleted.", n);
		const char *b[] = { "Cancel", "OK" };
		int r = tw_dialog(cr, &del_ask, "Delete", m, b, 2);
		if (r == 1) {
			if (ask_one >= 0) { delete_index(ask_one); if (editing != -2) { editing = -2; tw_focus(0); } }
			else for (int i = NN - 1; i >= 0; i--) if (N[i].sel) delete_index(i);
			save(); del_mode = false; sort_view();
		}
		if (r != -1) ask_one = -1;
	}
	tw_toast_draw(cr);
}

static bool open_file(const char *p) {
	size_t n = 0; char *t = tw_read_file(p, &n);
	if (!t) return false;
	if (n > 512 * 1024) { free(t); return false; }
	snprintf(file_path, sizeof file_path, "%s", p);
	ed_cap = n + 256 * 1024; ed_buf = malloc(ed_cap); memcpy(ed_buf, t, n); ed_buf[n] = 0; free(t);
	file_orig = strdup(ed_buf); editing = -3; ed_col = 0;
	return true;
}
int main(int argc, char **argv) {
	load(); sort_view();
	bool file = argc > 1 && argv[1][0] != '-' && open_file(argv[1]);
	if (!tw_init(argc, argv, "goya-memo", file ? strrchr(file_path, '/') + 1 : "Memo")) return 1;
	if (argc > 1 && argv[1][0] != '-' && !file) { tw_toast("The file cannot be opened (missing or larger than 512 KB)"); }
	tw_on_back(on_back);
	tw_on_close(on_close);
	tw_run(frame);
	if (editing != -2) close_editor(true);
	return 0;
}
