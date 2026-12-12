/* TabWizDE Calculator — the TouchWiz tablet calculator (SecTabletCalculator, ics-seccalculator2 pictures) on libtw.
 * Key positions from its layouts: layout-land/main.xml (1280x800), layout/main.xml (800 wide) and, for a small
 * window (pop-up), the mini calculator of layout/popup_main.xml (434x542).  goya-calculator --test checks the maths. */
#define _GNU_SOURCE
#include "tw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define P "ics-seccalculator2/"

/* ------------------------------------------------------------------ maths (UTF-8 expression) */
typedef struct { char k; double v; char s[8]; } tok;   /* k: n number, f function, o operator */
static tok tk[512]; static int nt, ti; static int err;   /* err: 1 invalid, 2 divide by zero */

static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static bool tokenize(const char *s) {
	nt = 0;
	while (*s && nt < 500) {
		if ((*s >= '0' && *s <= '9') || *s == '.') {
			char b[64]; int n = 0; while (((*s >= '0' && *s <= '9') || *s == '.') && n < 63) b[n++] = *s++;
			b[n] = 0; tk[nt].k = 'n'; tk[nt++].v = strcmp(b, ".") ? atof(b) : 0; continue;
		}
		if (*s == 'E') {   /* ×10^ */
			tk[nt].k = 'o'; strcpy(tk[nt++].s, "×"); tk[nt].k = 'n'; tk[nt++].v = 10; tk[nt].k = 'o'; strcpy(tk[nt++].s, "^"); s++; continue;
		}
		static const char *fn[] = { "sin", "cos", "tan", "ln", "log", "abs", "√" };
		bool f = false;
		for (int i = 0; i < 7; i++) if (starts(s, fn[i])) { tk[nt].k = 'f'; strcpy(tk[nt++].s, fn[i]); s += strlen(fn[i]); f = true; break; }
		if (f) continue;
		if (starts(s, "π")) { tk[nt].k = 'n'; tk[nt++].v = M_PI; s += strlen("π"); continue; }
		if (*s == 'e') { tk[nt].k = 'n'; tk[nt++].v = M_E; s++; continue; }
		static const char *ops[] = { "+", "−", "-", "×", "÷", "^", "(", ")", "!", "%" };
		for (int i = 0; i < 10; i++) if (starts(s, ops[i])) { tk[nt].k = 'o'; strcpy(tk[nt++].s, i == 2 ? "−" : ops[i]); s += strlen(ops[i]); f = true; break; }
		if (f) continue;
		if (*s == ' ') { s++; continue; }
		return false;
	}
	return true;
}
static bool is_op(const char *o) { return ti < nt && tk[ti].k == 'o' && !strcmp(tk[ti].s, o); }
static double expr(void), unary(void);
static double fact(double x) { if (x < 0 || x != floor(x) || x > 170) { err = 1; return 0; } double r = 1; for (int i = 2; i <= (int)x; i++) r *= i; return r; }
static double atom(void) {
	if (ti >= nt) { err = 1; return 0; }
	tok *t = &tk[ti++];
	if (t->k == 'n') return t->v;
	if (t->k == 'f') {
		double v = is_op("(") ? atom() : unary(); const char *f = t->s;
		if (!strcmp(f, "sin")) return sin(v * M_PI / 180);
		if (!strcmp(f, "cos")) return cos(v * M_PI / 180);
		if (!strcmp(f, "tan")) return tan(v * M_PI / 180);
		if (!strcmp(f, "ln")) return log(v);
		if (!strcmp(f, "log")) return log10(v);
		if (!strcmp(f, "abs")) return fabs(v);
		return sqrt(v);
	}
	if (!strcmp(t->s, "(")) { double r = expr(); if (is_op(")")) ti++; return r; }   /* an unclosed bracket closes at the end */
	err = 1; return 0;
}
static double postfix(void) {
	double v = atom();
	while (is_op("!") || is_op("%")) { if (tk[ti++].s[0] == '!') v = fact(v); else v /= 100; }
	return v;
}
static double power(void) { double v = postfix(); if (is_op("^")) { ti++; return pow(v, unary()); } return v; }
static double unary(void) {
	if (is_op("−")) { ti++; return -unary(); }
	if (is_op("+")) { ti++; return unary(); }
	return power();
}
static double term(void) {
	double v = unary();
	for (;;) {
		if (is_op("×")) { ti++; v *= unary(); }
		else if (is_op("÷")) { ti++; double r = unary(); if (r == 0) { err = 2; return 0; } v /= r; }
		else if (ti < nt && (tk[ti].k == 'n' || tk[ti].k == 'f' || is_op("("))) v *= unary();   /* 2π, 3(4), 2sin30 */
		else return v;
		if (err) return 0;
	}
}
static double expr(void) {
	double v = term();
	while (!err && (is_op("+") || is_op("−"))) { bool plus = tk[ti++].s[0] == '+'; double r = term(); v = plus ? v + r : v - r; }
	return v;
}
static bool evaluate(const char *s, double *out) {
	err = 0; ti = 0;
	if (!tokenize(s)) { err = 1; return false; }
	double v = expr();
	if (err) return false;
	if (ti != nt) { err = 1; return false; }
	if (isnan(v) || isinf(v)) { err = 1; return false; }
	*out = v; return true;
}
static void fmt(double v, char *o, size_t n) {
	if (v == floor(v) && fabs(v) < 1e15) { snprintf(o, n, "%.0f", v); if (!strcmp(o, "-0")) strcpy(o, "0"); }
	else {
		char b[64]; snprintf(b, sizeof b, "%.10g", v);
		char *e = strchr(b, 'e');
		if (e) { *e = 0; snprintf(o, n, "%sE%s%d", b, atoi(e + 1) < 0 ? "-" : "", abs(atoi(e + 1))); }
		else snprintf(o, n, "%s", b);
	}
	/* the minus of a result is the calculator's − */
	if (o[0] == '-') { memmove(o + 3, o + 1, strlen(o)); memcpy(o, "−", 3); }
}

/* ------------------------------------------------------------------ state */
static char text[1024], result[64]; static bool has_result, pad_open = true;
static char hist[50][300]; static int nh;
static char hist_path[512];

static void load_hist(void) {
	snprintf(hist_path, sizeof hist_path, "%s/.local/share/goya/calculator-history", getenv("HOME"));
	FILE *f = fopen(hist_path, "r"); if (!f) return;
	char l[300]; while (fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; if (nh == 50) { memmove(hist, hist + 1, sizeof hist[0] * 49); nh--; } snprintf(hist[nh++], 300, "%s", l); }
	fclose(f);
}
static void save_hist(void) {
	char d[512]; snprintf(d, sizeof d, "%s/.local/share/goya", getenv("HOME")); mkdir(d, 0755);
	FILE *f = fopen(hist_path, "w"); if (!f) return;
	for (int i = 0; i < nh; i++) fprintf(f, "%s\n", hist[i]);
	fclose(f);
}

static const char *last_char(const char *t) {   /* the last UTF-8 character */
	size_t n = strlen(t); if (!n) return "";
	const char *p = t + n - 1; while (p > t && (*p & 0xc0) == 0x80) p--;
	return p;
}
static bool ends_with(const char *t, const char *s) { size_t a = strlen(t), b = strlen(s); return a >= b && !strcmp(t + a - b, s); }
static void drop_last(char *t) { *(char *)last_char(t) = 0; }
static bool ends_value(const char *t) {   /* a number, ), π, e, ! or % ends the text */
	if (!*t) return false;
	const char *l = last_char(t);
	return (*l >= '0' && *l <= '9') || !strcmp(l, ")") || !strcmp(l, "π") || !strcmp(l, "e") || !strcmp(l, "!") || !strcmp(l, "%");
}
static int last_number_span(const char *t) { int i = strlen(t); while (i > 0 && ((t[i - 1] >= '0' && t[i - 1] <= '9') || t[i - 1] == '.')) i--; return i; }
static void after_result(bool keep) { if (has_result) { if (keep) snprintf(text, sizeof text, "%s", result); else text[0] = 0; has_result = false; } }
static void add(const char *s) { size_t n = strlen(text); snprintf(text + n, sizeof text - n, "%s", s); }

static void press(const char *k) {
	if (!strcmp(k, "handle")) { pad_open = !pad_open; return; }
	if (!strcmp(k, "C")) { text[0] = 0; has_result = false; return; }
	if (!strcmp(k, "⌫")) {
		if (has_result) { has_result = false; return; }
		static const char *fs[] = { "sin(", "cos(", "tan(", "log(", "abs(", "ln(", "√(" };
		for (int i = 0; i < 7; i++) if (ends_with(text, fs[i])) { text[strlen(text) - strlen(fs[i])] = 0; return; }
		drop_last(text); return;
	}
	if (!strcmp(k, "=")) {
		if (!*text) return;
		double v;
		if (evaluate(text, &v)) {
			fmt(v, result, sizeof result); has_result = true;
			if (nh == 50) { memmove(hist, hist + 1, sizeof hist[0] * 49); nh--; }
			snprintf(hist[nh++], 300, "%s=%s", text, result); save_hist();
		} else tw_toast(err == 2 ? "Divide by zero error" : "Invalid expression");
		return;
	}
	static const char *ops[][2] = { { "+", "+" }, { "−", "−" }, { "×", "×" }, { "÷", "÷" }, { "xʸ", "^" }, { "!", "!" }, { "%", "%" } };
	for (int i = 0; i < 7; i++) if (!strcmp(k, ops[i][0])) {
		after_result(true);
		const char *o = ops[i][1];
		if (!*text && strcmp(o, "−")) return;
		const char *l = last_char(text);
		bool lop = *text && (!strcmp(l, "+") || !strcmp(l, "−") || !strcmp(l, "×") || !strcmp(l, "÷") || !strcmp(l, "^"));
		bool oop = strchr("+^", o[0]) || !strcmp(o, "−") || !strcmp(o, "×") || !strcmp(o, "÷");
		if (lop && oop) drop_last(text);   /* a doubled operator replaces the first */
		add(o); return;
	}
	after_result(false);
	if ((k[0] >= '0' && k[0] <= '9' && !k[1]) || !strcmp(k, ".")) {
		int i = last_number_span(text);
		if (k[0] == '.' && strchr(text + i, '.')) return;
		const char *l = last_char(text);
		if (*text && (!strcmp(l, ")") || !strcmp(l, "π") || !strcmp(l, "!") || !strcmp(l, "%"))) add("×");
		add(k[0] == '.' && i == (int)strlen(text) ? "0." : k); return;
	}
	if (!strcmp(k, "()")) {
		int open = 0; for (const char *p = text; *p; p++) open += *p == '(' ? 1 : *p == ')' ? -1 : 0;
		if (open > 0 && ends_value(text)) add(")");
		else add(ends_value(text) && !ends_with(text, "!") && !ends_with(text, "%") ? "×(" : "(");
		return;
	}
	if (!strcmp(k, "±")) {
		int i = last_number_span(text);
		/* a − right before the number, at the start or after ( or an operator: remove it */
		if (i >= 3 && !strncmp(text + i - 3, "−", 3)) {
			char before[8] = ""; if (i > 3) { const char *p = text + i - 4; while (p > text && (*p & 0xc0) == 0x80) p--; snprintf(before, sizeof before, "%.*s", (int)(text + i - 3 - p), p); }
			if (i == 3 || !strcmp(before, "(") || !strcmp(before, "+") || !strcmp(before, "−") || !strcmp(before, "×") || !strcmp(before, "÷") || !strcmp(before, "^")) {
				memmove(text + i - 3, text + i, strlen(text + i) + 1); return;
			}
		}
		char rest[1024]; snprintf(rest, sizeof rest, "%s", text + i); text[i] = 0; add("−"); add(rest); return;
	}
	static const char *fn[][2] = { { "sin", "sin(" }, { "cos", "cos(" }, { "tan", "tan(" }, { "ln", "ln(" }, { "log", "log(" }, { "√", "√(" }, { "|x|", "abs(" } };
	for (int i = 0; i < 7; i++) if (!strcmp(k, fn[i][0])) { add(fn[i][1]); return; }
	bool val = ends_value(text) && !ends_with(text, "!") && !ends_with(text, "%");
	if (!strcmp(k, "e")) { if (val) add("E"); return; }        /* Exp: × 10 to the power */
	if (!strcmp(k, "π")) { if (val || ends_with(text, "!") || ends_with(text, "%")) add("×"); add("π"); return; }
	if (!strcmp(k, "x²")) { if (*text) add("^2"); return; }
	if (!strcmp(k, "eˣ")) { if (val) add("×"); add("e^("); return; }
	if (!strcmp(k, "1/x")) { if (val) add("×"); add("1÷"); return; }
}

/* ------------------------------------------------------------------ keys and layout */
typedef struct { const char *k, *icon, *mini; char kind; } keydef;   /* kind: n number, x extra, f =, c clear */
static const keydef KD[] = {
	{ "C", "calculator_function_icon_c", "cc_mini_icon_c", 'c' }, { "÷", "calculator_icon_division", "cc_mini_icon_division", 'x' },
	{ "×", "calculator_icon_multiplication", "cc_mini_icon_multiplication", 'x' }, { "⌫", "calculator_icon_back", "cc_mini_icon_back", 'x' },
	{ "−", "calculator_icon_subtraction", "cc_mini_icon_subtraction", 'x' }, { "+", "calculator_icon_plus", "cc_mini_icon_plus", 'x' },
	{ "()", "calculator_icon_bracket", "cc_mini_icon_bracket", 'x' }, { ".", "calculator_icon_dot", "cc_mini_number_icon_dot", 'n' },
	{ "±", "calculator_icon_plusminus", "cc_mini_number_icon_plusminus", 'n' }, { "=", "calculator_function_icon_sum", "cc_mini_function_icon_sum", 'f' },
	{ "!", "calculator_icon_factorial", NULL, 'x' }, { "√", "calculator_icon_root", NULL, 'x' }, { "%", "calculator_icon_percent", NULL, 'x' },
	{ "sin", "calculator_icon_sin", NULL, 'x' }, { "cos", "calculator_icon_cos", NULL, 'x' }, { "tan", "calculator_icon_tan", NULL, 'x' },
	{ "ln", "calculator_icon_in", NULL, 'x' }, { "log", "calculator_icon_log", NULL, 'x' }, { "1/x", "calculator_icon_throughput", NULL, 'x' },
	{ "eˣ", "calculator_icon_ex", NULL, 'x' }, { "x²", "calculator_icon_x2", NULL, 'x' }, { "xʸ", "calculator_icon_xy", NULL, 'x' },
	{ "|x|", "calculator_icon_abs", NULL, 'x' }, { "π", "calculator_icon_pie", NULL, 'x' }, { "e", "calculator_icon_e", NULL, 'x' },
	{ "0", "calculator_number_icon_00", "cc_mini_number_icon_00", 'n' }, { "1", "calculator_number_icon_01", "cc_mini_number_icon_01", 'n' },
	{ "2", "calculator_number_icon_02", "cc_mini_number_icon_02", 'n' }, { "3", "calculator_number_icon_03", "cc_mini_number_icon_03", 'n' },
	{ "4", "calculator_number_icon_04", "cc_mini_number_icon_04", 'n' }, { "5", "calculator_number_icon_05", "cc_mini_number_icon_05", 'n' },
	{ "6", "calculator_number_icon_06", "cc_mini_number_icon_06", 'n' }, { "7", "calculator_number_icon_07", "cc_mini_number_icon_07", 'n' },
	{ "8", "calculator_number_icon_08", "cc_mini_number_icon_08", 'n' }, { "9", "calculator_number_icon_09", "cc_mini_number_icon_09", 'n' },
};
static const keydef *kd(const char *k) { for (size_t i = 0; i < sizeof KD / sizeof *KD; i++) if (!strcmp(KD[i].k, k)) return &KD[i]; return NULL; }
static const char *BASIC[5][4] = { { "C", "÷", "×", "⌫" }, { "7", "8", "9", "−" }, { "4", "5", "6", "+" }, { "1", "2", "3", "()" }, { "0", ".", "±", "=" } };
static const char *SCI[5][3] = { { "!", "√", "%" }, { "sin", "cos", "tan" }, { "ln", "log", "1/x" }, { "eˣ", "x²", "xʸ" }, { "|x|", "π", "e" } };

static bool pic(cairo_t *cr, const char *name, tw_rect r) { char n[160]; snprintf(n, sizeof n, P "%s", name); return tw_9(cr, n, r); }
static bool has(const char *name) { char n[160]; snprintf(n, sizeof n, P "%s", name); return tw_img(n) != NULL; }

static void key(cairo_t *cr, const char *k, tw_rect r, bool mini, bool port) {
	const keydef *d = kd(k); if (!d) return;
	int id = tw_id("key", (int)(d - KD));
	bool pr = tw_held(id, r);
	if (mini) {
		static const char *mb[][2] = { { "cc_mini_btn_number_normal", "cc_mini_btn_press" }, { "cc_mini_btn_icon_normal", "cc_mini_btn_press" },
			{ "cc_mini_btn_function_normal", "cc_mini_btn_function_press" }, { "cc_mini_btn_back_normal", "cc_mini_btn_back_press" } };
		int b = d->kind == 'n' ? 0 : d->kind == 'x' ? 1 : d->kind == 'f' ? 2 : 3;
		pic(cr, mb[b][pr], r); pic(cr, d->mini, r);
	} else {
		static const char *bg[][2] = { { "calculator_btn_num", "calculator_btn_press" }, { "calculator_btn_icon", "calculator_btn_press" },
			{ "calculator_btn_function", "calculator_btn_function_press" }, { "calculator_btn_clear", "calculator_btn_clear_press" } };
		int b = d->kind == 'n' ? 0 : d->kind == 'x' ? 1 : d->kind == 'f' ? 2 : 3;
		pic(cr, bg[b][pr], tw_r(r.x + 3, r.y + 3, r.w - 6, r.h - 6));
		char stem[120], n[140]; snprintf(stem, sizeof stem, "%s%s", d->icon, port ? "_p" : "");
		if (port && !has(stem)) snprintf(stem, sizeof stem, "%s", d->icon);
		snprintf(n, sizeof n, "%s_press", stem);
		if (!(pr && has(n) && pic(cr, n, r)) && !pic(cr, stem, r)) tw_text(cr, k, r, r.h * 0.35, 0xffffff, TW_CENTER | TW_MIDDLE);
	}
	if (tw_tap(id, r)) { press(k); tw_redraw(); }
}

static void lcd(cairo_t *cr, tw_rect r, double font) {
	cairo_save(cr); cairo_rectangle(cr, r.x - 10, r.y - 4, r.w + 20, r.h + 8); cairo_clip(cr);
	double y = r.y + r.h;
	if (has_result) {
		char t[80]; snprintf(t, sizeof t, "=%s", result); double f = font;
		while (tw_text_w(t, f, 0) > r.w && f > 12) f *= 0.9;
		tw_text(cr, t, tw_r(r.x, y - f * 1.3, r.w, f * 1.3), f, 0xee7810, TW_RIGHT | TW_NOELLIPSIS);   /* Samsung orange */
		y -= f * 1.35;
	}
	const char *cur = *text ? text : has_result ? "" : "0";
	if (*cur) {
		double th = tw_text_h(cur, r.w, font, TW_WRAP);
		tw_text(cr, cur, tw_r(r.x, y - th, r.w, th), font, 0x0d0d0d, TW_RIGHT | TW_WRAP);
		y -= th + 4;
	}
	if (!pad_open)   /* history above */
		for (int i = nh - 1; i >= 0 && y > r.y + font * 0.6; i--) {
			double f = font * 0.6; tw_text(cr, hist[i], tw_r(r.x, y - f * 1.3, r.w, f * 1.3), f, 0x666666, TW_RIGHT); y -= f * 1.3;
		}
	cairo_restore(cr);
}

/* alpha5: the GNOME / Plasma look (no Samsung picture): a header bar, the display on a card, flat keys */
static void frame_look(cairo_t *cr, int W, int H) {
	tw_background(cr);
	bool land = W >= H && W > 640, ab = H > 380;
	double top = 0;
	if (ab) { tw_actionbar(cr, NULL, "Calculator", false); top = TW_AB_H; }
	double pad = 12, gap = land ? 8 : 10;
	int rows = 5, cols = land ? 7 : 4;
	double kh = fmin(land ? 62 : 74, (H - top) * (land ? 0.11 : 0.1));
	double padh = rows * kh + (rows - 1) * gap;
	tw_rect disp = tw_r(pad, top + pad, W - 2 * pad, H - top - padh - 3 * pad);
	tw_round_rect(cr, disp, tw_radius() * 2); tw_rgb(cr, tw_c(TW_C_VIEW)); cairo_fill(cr);
	if (tw_look() == TW_LOOK_PLASMA) { tw_round_rect(cr, disp, tw_radius() * 2); tw_rgb(cr, tw_c(TW_C_LINE)); cairo_set_line_width(cr, 1); cairo_stroke(cr); }
	/* the display: history, the expression, the result */
	tw_rect dr = tw_r(disp.x + 18, disp.y + 10, disp.w - 36, disp.h - 20); double font = fmin(46, dr.h * 0.32), y = dr.y + dr.h;
	cairo_save(cr); cairo_rectangle(cr, disp.x, disp.y, disp.w, disp.h); cairo_clip(cr);
	if (has_result) {
		char t[80]; snprintf(t, sizeof t, "= %s", result); double f = font;
		while (tw_text_w(t, f, 0) > dr.w && f > 12) f *= 0.9;
		tw_text(cr, t, tw_r(dr.x, y - f * 1.3, dr.w, f * 1.3), f, tw_c(TW_C_ACCENT), TW_RIGHT | TW_NOELLIPSIS); y -= f * 1.35;
	}
	const char *cur = *text ? text : has_result ? "" : "0";
	if (*cur) { double f = has_result ? font * 0.6 : font, th = tw_text_h(cur, dr.w, f, TW_WRAP);
		tw_text(cr, cur, tw_r(dr.x, y - th, dr.w, th), f, has_result ? tw_c(TW_C_FG2) : tw_c(TW_C_FG), TW_RIGHT | TW_WRAP); y -= th + 4; }
	for (int i = nh - 1; i >= 0 && y > dr.y + 16; i--) { double f = 15; tw_text(cr, hist[i], tw_r(dr.x, y - f * 1.4, dr.w, f * 1.4), f, tw_c(TW_C_FG2), TW_RIGHT); y -= f * 1.4; }
	cairo_restore(cr);
	/* the keys: the scientific ones at the start in landscape */
	double kw = (W - 2 * pad - (cols - 1) * gap - (land ? gap * 2 : 0)) / cols, ky = H - pad - padh;
	for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
		const char *k; bool sci = land && c < 3;
		k = sci ? SCI[r][c] : BASIC[r][land ? c - 3 : c];
		const keydef *d = kd(k); if (!d) continue;
		tw_rect kr = tw_r(pad + c * (kw + gap) + (land && c >= 3 ? gap * 2 : 0), ky + r * (kh + gap), kw, kh);
		int kind = d->kind == 'f' ? TW_BTN_SUGGESTED : d->kind == 'c' ? TW_BTN_DESTRUCTIVE : TW_BTN_NORMAL;
		int id = tw_id("key", (int)(d - KD));
		if (!strcmp(k, "⌫")) {   /* the delete key: a symbol */
			if (tw_look_button(id, cr, kr, "", TW_BTN_NORMAL)) { press(k); tw_redraw(); }
			tw_sym(cr, "edit-clear", kr, tw_c(TW_C_FG));
			continue;
		}
		if (tw_look_button(id, cr, kr, k, kind)) { press(k); tw_redraw(); }
	}
}

static void frame(cairo_t *cr, int W, int H) {
	if (tw_look() != TW_LOOK_TOUCHWIZ) { frame_look(cr, W, H); goto keys; }
	bool mini = W < 560 && H < 700, land = W >= H;
	double s, ph, hh, ox = 0, font;
	if (!pic(cr, "calculator_bg", tw_r(0, 0, W, H))) { cairo_set_source_rgb(cr, .15, .15, .15); cairo_paint(cr); }
	if (mini) { s = W / 434.0; ph = 389 * s; hh = 35 * s; font = 34 * s; }
	else if (land) { s = W / 1280.0; ph = 446 * s; hh = 45 * s; if (ph + hh > H * 0.82) { s = H * 0.82 / (446 + 45.0); ph = 446 * s; hh = 45 * s; } ox = (W - 1280 * s) / 2; font = 50 * s; }
	else { s = W / 800.0; ph = 633 * s; hh = 67 * s; font = 62 * s; }
	double py = pad_open ? H - ph : H;
	tw_rect handle = tw_r(0, py - hh, W, hh);
	tw_rect lr = mini ? tw_r(6, 4, W - 12, handle.y - 8) : tw_r(24 * s, 10 * s, W - 48 * s, handle.y - 16 * s);
	if (mini) tw_fill_rect(cr, tw_r(0, 0, W, handle.y), 0xdcdcd9);
	else if (!pic(cr, "calculator_lcd_bg_01", lr)) tw_fill_rect(cr, lr, 0xededeb);
	lcd(cr, tw_r(lr.x + 20 * s, lr.y + 8 * s, lr.w - 40 * s, lr.h - 16 * s), font);
	/* handle: opens / closes the keypad */
	int hid = tw_id("handle", 0); bool hp = tw_held(hid, handle);
	char hn[80]; snprintf(hn, sizeof hn, "calculator_%s_handle%s%s", pad_open ? "down" : "up", land || mini ? "_h" : "", hp ? "_press" : "");
	if (!pic(cr, hn, handle)) tw_fill_rect(cr, handle, 0x1f1f1f);
	if (tw_tap(hid, handle)) { press("handle"); tw_redraw(); }
	if (pad_open) {
		tw_rect pr = tw_r(0, py, W, ph);
		if (!pic(cr, mini ? "keypad_bg" : land ? "calculator_keypad_bg_h" : "calculator_keypad_bg", pr)) tw_fill_rect(cr, pr, 0x292929);
		for (int r = 0; r < 5; r++) for (int c = 0; c < 4; c++) {
			tw_rect kr = mini ? tw_r(7 * s + c * 105 * s, py + r * 78 * s, 99 * s, 73 * s)
				: land ? tw_r(ox + (618 + c * 159) * s, py + 8 * s + r * 86 * s, 159 * s, 86 * s)
				: tw_r((46 + c * 179) * s, py + 10 * s + r * 123 * s, 171 * s, 113 * s);
			key(cr, BASIC[r][c], kr, mini, !land);
		}
		if (land && !mini) for (int r = 0; r < 5; r++) for (int c = 0; c < 3; c++)
			key(cr, SCI[r][c], tw_r(ox + (26 + c * 159) * s, py + 8 * s + r * 86 * s, 159 * s, 86 * s), false, false);
	}
keys:;
	/* keyboard */
	tw_key k;
	while (tw_next_key(&k)) {
		const char *m = NULL; char d[2] = { 0 };
		switch (k.sym) {
		case 0xff0d: case 0xff8d: m = "="; break;          /* Return, KP_Enter */
		case 0xff08: m = "⌫"; break;
		case 0xffff: m = "C"; break;                        /* Delete */
		default:
			if (k.text[0] && !k.text[1]) {
				char c = k.text[0];
				if (c >= '0' && c <= '9') { d[0] = c; m = d; }
				else if (c == '*') m = "×"; else if (c == '/') m = "÷"; else if (c == '-') m = "−"; else if (c == '+') m = "+";
				else if (c == '.' || c == ',') m = "."; else if (c == '=') m = "="; else if (c == '^') m = "xʸ";
				else if (c == '!') m = "!"; else if (c == '%') m = "%";
				else if (c == '(' || c == ')') { after_result(true); add(c == '(' ? "(" : ")"); tw_redraw(); }
			}
		}
		if (m) { press(m); tw_redraw(); }
	}
	tw_toast_draw(cr);
}

static bool on_back(void) { if (has_result || *text) { text[0] = 0; has_result = false; tw_redraw(); return true; } return false; }

int main(int argc, char **argv) {
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		static const char *t[][2] = { { "2+3×4", "14" }, { "(1+2)×3", "9" }, { "2^10", "1024" }, { "5!", "120" }, { "sin(30)", "0.5" }, { "50%", "0.5" },
			{ "2π", "6.283185307" }, { "√(16)", "4" }, { "−3+5", "2" }, { "1÷3", "0.3333333333" }, { "log(1000)", "3" }, { "(2+3", "5" }, { "2E3", "2000" },
			{ "e^(1)", "2.718281828" }, { "5−8", "−3" }, { "2×−3", "−6" } };
		int bad = 0;
		for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
			double v; char o[64] = "error"; if (evaluate(t[i][0], &v)) fmt(v, o, sizeof o);
			bool ok = !strcmp(o, t[i][1]); bad += !ok; printf("%s %s = %s\n", ok ? "ok  " : "FAIL", t[i][0], o);
		}
		return bad != 0;
	}
	load_hist();
	if (!tw_init(argc, argv, "goya-calculator", "Calculator")) return 1;
	tw_on_back(on_back);
	tw_run(frame);
	return 0;
}
