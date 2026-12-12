/* The Samsung keyboard of the GT-P3110 (SamsungIME, Android 4.0.4), drawn by the compositor: the same code paints the
 * lock-screen password keyboard and the on-screen keyboard for apps. Rows, sizes and colours are measured from the
 * user's photos (ref/p3110-photos: browser-keyboard-abc, keyboard-sym1/2, wifi-dialog-keyboard); the pictures are the
 * firmware's own (ics-samsungime/sip_key_bg_*, qwerty_keypad_bg, qwerty_key_icon_*). */
#include <linux/input-event-codes.h>
#include "goya.h"
#include <math.h>
#include <glib.h>
#include <string.h>
#include <stdio.h>
#include <pango/pangocairo.h>

#define FONT "Roboto, Noto Sans, Noto Sans Arabic, DejaVu Sans"
#define IME "ics-samsungime/"

static double S(void) { return fmin(G.W, G.H) / 600.0; }
static bool land(void) { return G.W >= G.H; }

/* row geometry (landscape from the photos: panel 278 px, number row 31 px, letter rows 45 px every 57 px) */
static double M_TOP(void) { return (land() ? 5 : 7) * S(); }
static double NUM_H(void) { return (land() ? 31 : 40) * S(); }
static double NUM_G(void) { return (land() ? 13 : 12) * S(); }
static double ROW_H(void) { return (land() ? 45 : 60) * S(); }
static double ROW_G(void) { return (land() ? 12 : 10) * S(); }
static double M_BOT(void) { return (land() ? 13 : 12) * S(); }
double kb_extra_h(const struct kb *k) { return k->extra ? ROW_H() * 0.72 + ROW_G() : 0; }
double kb_height(void) { return M_TOP() + NUM_H() + NUM_G() + 4 * ROW_H() + 3 * ROW_G() + M_BOT(); }

/* languages offered by Settings > Language and input > Samsung keyboard (config "kb_langs", e.g. "en,ar") */
static const struct { const char *code, *name, *rows[3]; } LANGS[] = {
	{ "en", "English(UK)", { "q w e r t y u i o p", "a s d f g h j k l", "z x c v b n m" } },
	{ "ar", "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9",   /* العربية */
	  { "\xd8\xb6 \xd8\xb5 \xd8\xab \xd9\x82 \xd9\x81 \xd8\xba \xd8\xb9 \xd9\x87 \xd8\xae \xd8\xad \xd8\xac",
	    "\xd8\xb4 \xd8\xb3 \xd9\x8a \xd8\xa8 \xd9\x84 \xd8\xa7 \xd8\xaa \xd9\x86 \xd9\x85 \xd9\x83 \xd8\xb7",
	    "\xd8\xb0 \xd8\xa6 \xd8\xa1 \xd8\xa4 \xd8\xb1 \xd9\x89 \xd8\xa9 \xd9\x88 \xd8\xb2 \xd8\xb8 \xd8\xaf" } },
	{ "de", "Deutsch", { "q w e r t z u i o p \xc3\xbc", "a s d f g h j k l \xc3\xb6 \xc3\xa4", "y x c v b n m" } },
	{ "fr", "Fran\xc3\xa7" "ais", { "a z e r t y u i o p", "q s d f g h j k l m", "w x c v b n" } },
	{ "hu", "Magyar", { "q w e r t z u i o p ő", "a s d f g h j k l é á", "y x c v b n m" } },
	{ "es", "Español", { "q w e r t y u i o p", "a s d f g h j k l ñ", "z x c v b n m" } },
	{ "it", "Italiano", { "q w e r t y u i o p è", "a s d f g h j k l ò à", "z x c v b n m ù" } },
	{ "pt", "Português", { "q w e r t y u i o p", "a s d f g h j k l ç", "z x c v b n m" } },
	{ "nl", "Nederlands", { "q w e r t y u i o p", "a s d f g h j k l", "z x c v b n m" } },
	{ "sv", "Svenska", { "q w e r t y u i o p å", "a s d f g h j k l ö ä", "z x c v b n m" } },
	{ "pl", "Polski", { "q w e r t y u i o p ą", "a s d f g h j k l ę ł", "z x c v b n m ó ś" } },
	{ "tr", "Türkçe", { "q w e r t y u ı o p ğ ü", "a s d f g h j k l ş i", "z x c v b n m ö ç" } },
	{ "ru", "Русский", { "й ц у к е н г ш щ з х", "ф ы в а п р о л д ж э", "я ч с м и т ь б ю" } },
	{ "uk", "Українська", { "й ц у к е н г ш щ з х ї", "ф і в а п р о л д ж є", "я ч с м и т ь б ю" } },
	{ "el", "Ελληνικά", { "ς ε ρ τ υ θ ι ο π", "α σ δ φ γ η ξ κ λ", "ζ χ ψ ω β ν μ" } },
	{ "he", "עברית", { "ק ר א ט ו ן ם פ", "ש ד ג כ ע י ח ל ך ף", "ז ס ב ה נ מ צ ת ץ" } },
	{ "fa", "فارسی", { "ض ص ث ق ف غ ع ه خ ح ج چ", "ش س ی ب ل ا ت ن م ک گ", "ظ ط ز ر ذ د پ و" } },
	{ "ckb", "کوردی", { "ق و ە ر ت ی ئ ح ۆ پ", "ا س د ف گ ه ژ ک ل ڵ", "ز خ ج ڤ ب ن م ڕ" } },
	{ "ur", "اردو", { "ط ص ھ د ٹ پ ت ب ج ح", "م و ر ن ل ہ ا ک ی", "ق ف ے س ش غ ع" } },
};
#define NLANG (int)(sizeof LANGS / sizeof LANGS[0])
int kb_langs(int *out, int max) {
	char b[128]; snprintf(b, sizeof b, "%s", cfg_get("kb_langs", "en"));
	int n = 0;
	for (char *t = strtok(b, ",; "); t && n < max; t = strtok(NULL, ",; "))
		for (int i = 0; i < NLANG; i++) if (!strcmp(LANGS[i].code, t)) out[n++] = i;
	if (!n) out[n++] = 0;
	return n;
}
const char *kb_lang_name(int lang) { return LANGS[lang >= 0 && lang < NLANG ? lang : 0].name; }

/* every key string lives in this pool for the life of the layout */
static char pool[2048]; static size_t pool_n;
static const char *keep(const char *s, size_t n) {
	if (pool_n + n + 1 > sizeof pool) return "";
	char *p = pool + pool_n; memcpy(p, s, n); p[n] = 0; pool_n += n + 1; return p;
}

struct row { int code[16]; const char *t[16]; const char *hint[16]; double wt[16]; int n; };
static void add(struct row *r, int code, const char *t, double wt) {
	if (r->n >= 16) return;
	r->code[r->n] = code; r->t[r->n] = t; r->hint[r->n] = NULL; r->wt[r->n] = wt; r->n++;
}
static void add_words(struct row *r, const char *words) {     /* space separated keys */
	const char *p = words;
	while (*p) {
		while (*p == ' ') p++;
		const char *e = p; while (*e && *e != ' ') e++;
		if (e > p) add(r, 0, keep(p, e - p), 1);
		p = e;
	}
}

static void layout(struct kb *k, struct row *r0) {
	memset(r0, 0, 6 * sizeof r0[0]); pool_n = 0;
	if (k->extra) {
		if (k->fnrow) for (int f = 0; f < 12; f++) { char b[4]; int n = snprintf(b, sizeof b, "F%d", f + 1); add(&r0[0], KB_KEY + (f < 10 ? KEY_F1 + f : f == 10 ? KEY_F11 : KEY_F12), keep(b, n), 1); }
		else {
			add(&r0[0], KB_KEY + KEY_ESC, "Esc", 1); add(&r0[0], KB_KEY + KEY_TAB, "Tab", 1);
			add(&r0[0], KB_CTRL, "Ctrl", 1.1); add(&r0[0], KB_MSHIFT, "Shift", 1.1); add(&r0[0], KB_ALT, "Alt", 1);
			add(&r0[0], KB_KEY + KEY_DELETE, "Del", 1);
			add(&r0[0], KB_KEY + KEY_LEFT, "\xe2\x86\x90", 0.9); add(&r0[0], KB_KEY + KEY_UP, "\xe2\x86\x91", 0.9);
			add(&r0[0], KB_KEY + KEY_DOWN, "\xe2\x86\x93", 0.9); add(&r0[0], KB_KEY + KEY_RIGHT, "\xe2\x86\x92", 0.9);
		}
		add(&r0[0], KB_FN, "Fn", 1);
	}
	struct row *r = r0 + 1;
	add_words(&r[0], "1 2 3 4 5 6 7 8 9 0");
	if (!k->sym) {
		int langs[8]; int nl = kb_langs(langs, 8);
		int L = langs[k->lang % nl];
		add_words(&r[1], LANGS[L].rows[0]); add(&r[1], KB_DEL, NULL, 1.25);
		add(&r[2], -1, NULL, r[2].n ? 0 : 0.4); add_words(&r[2], LANGS[L].rows[1]); add(&r[2], KB_ENTER, NULL, 1.65);
		bool shift = strcmp(LANGS[L].code, "ar");
		if (shift) add(&r[3], KB_SHIFT, NULL, 1);
		add_words(&r[3], LANGS[L].rows[2]);
		add(&r[3], 0, ",", 1); r[3].hint[r[3].n - 1] = "-";
		add(&r[3], 0, ".", 1); r[3].hint[r[3].n - 1] = "'";
		if (shift) add(&r[3], KB_SHIFT, NULL, 1.15);
		add(&r[4], KB_SYM, NULL, 1.0); add(&r[4], KB_SET, NULL, 1.0);
		if (k->mode == 1) { add(&r[4], 0, "/", 0.7); add(&r[4], ' ', NULL, 2.5); add(&r[4], 0, ":", 0.73); add(&r[4], 0, "www.", 0.76); }
		else if (k->mode == 2) { add(&r[4], 0, "@", 0.7); add(&r[4], ' ', NULL, 2.5); add(&r[4], 0, ".", 0.73); add(&r[4], 0, ".com", 0.76); }
		else add(&r[4], ' ', NULL, 5.1);
		add(&r[4], KB_CLIP, NULL, 2.2);
	} else if (k->page == 0) {
		add_words(&r[1], "+ _ \xc3\x97 \xc3\xb7 = % \xc2\xa3 \xe2\x82\xac \xc2\xa5 \xe2\x82\xa9"); add(&r[1], KB_DEL, NULL, 1.25);
		add(&r[2], -1, NULL, 0.4); add_words(&r[2], "@ # $ / ^ & * ( )"); add(&r[2], KB_ENTER, NULL, 1.65);
		add(&r[3], KB_PAGE, "1/2", 1); add_words(&r[3], "- ' \" : ; ! ? , ."); add(&r[3], KB_PAGE, "1/2", 1.15);
		add(&r[4], KB_SYM, NULL, 1.0); add(&r[4], KB_SET, NULL, 1.0); add(&r[4], ' ', NULL, 5.1); add(&r[4], KB_CLIP, NULL, 2.2);
	} else {
		add_words(&r[1], "` ~ \\ | < > { } [ ]"); add(&r[1], KB_DEL, NULL, 1.25);
		add(&r[2], -1, NULL, 0.4);
		add_words(&r[2], "\xc2\xa4 \xc2\xb7 \xe2\x8a\x99 \xe2\x97\x8b \xe2\x97\x8f \xe2\x96\xa1 \xe2\x96\xa0 \xe2\x99\xa1 \xe2\x99\xa5");
		add(&r[2], KB_ENTER, NULL, 1.65);
		add(&r[3], KB_PAGE, "2/2", 1); add_words(&r[3], ":) ;) =) :D :P x) :( :-[ lol"); add(&r[3], KB_PAGE, "2/2", 1.15);
		add(&r[4], KB_SYM, NULL, 1.0); add(&r[4], KB_SET, NULL, 1.0); add(&r[4], ' ', NULL, 5.1); add(&r[4], KB_CLIP, NULL, 2.2);
	}
}

/* alpha5: the GNOME (squeekboard on Phosh) and Plasma (Maliit on Plasma Mobile) keyboards: no Samsung picture */
static int ST; static bool DK;
static void rgb(cairo_t *cr, uint32_t c) { cairo_set_source_rgb(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0); }
static uint32_t st_bg(void) { return ST == 1 ? (DK ? 0x1e1e21 : 0xe2e2e6) : (DK ? 0x1b1e20 : 0xdee0e2); }
static uint32_t st_key(int kind) {   /* 1 letter, 2 function, 3 number row */
	if (ST == 1) return kind == 2 ? (DK ? 0x2f2f33 : 0xc9c9ce) : (DK ? 0x48484c : 0xffffff);
	return kind == 2 ? (DK ? 0x292d31 : 0xe3e5e7) : (DK ? 0x31363b : 0xfcfcfc);
}
static uint32_t st_accent(void) { return ST == 1 ? 0x3584e4 : 0x3daee9; }
static uint32_t st_fg(void) { return DK ? 0xffffff : (ST == 1 ? 0x2e2e33 : 0x232629); }
static uint32_t st_fg2(void) { return DK ? 0xa0a0a6 : (ST == 1 ? 0x6f6f75 : 0x707d8a); }
static void ktxt(cairo_t *cr, const char *s, double size, double cx, double cy, double r, double g, double b) {
	PangoLayout *ly = pango_cairo_create_layout(cr);
	char f[200]; snprintf(f, sizeof f, "%s %.1fpx", ST == 1 ? "Adwaita Sans, Cantarell, Noto Sans, Noto Sans Arabic, DejaVu Sans" : ST == 2 ? "Noto Sans, Noto Sans Arabic, DejaVu Sans" : FONT, ST ? size * 0.92 : size);
	if (ST) {   /* the Samsung greys become the look's text colours: white (pressed) stays on the accent */
		uint32_t c = r >= 0.99 ? 0xffffff : r > 0.34 ? st_fg2() : st_fg();
		r = ((c >> 16) & 255) / 255.0; g = ((c >> 8) & 255) / 255.0; b = (c & 255) / 255.0;
	}
	PangoFontDescription *fd = pango_font_description_from_string(f); pango_layout_set_font_description(ly, fd); pango_font_description_free(fd);
	pango_layout_set_text(ly, s, -1);
	PangoRectangle ink, lg; pango_layout_get_pixel_extents(ly, &ink, &lg);
	cairo_set_source_rgb(cr, r, g, b); cairo_move_to(cr, cx - lg.width / 2.0, cy - lg.height / 2.0); pango_cairo_show_layout(cr, ly); g_object_unref(ly);
}
static void icon_at(cairo_t *cr, const char *name, double cx, double cy, double k) {
	cairo_surface_t *im = tw_img(name); if (!im) return;
	double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im);
	cairo_save(cr); cairo_translate(cr, round(cx - iw * k / 2), round(cy - ih * k / 2)); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, im, 0, 0); cairo_paint(cr); cairo_restore(cr);
}
static void rr(cairo_t *cr, double x, double y, double w, double h, double r) {
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI); cairo_close_path(cr);
}
static void key_bg(cairo_t *cr, double x, double y, double w, double h, bool pr, int kind) {
	/* kind 1 letter (white), 2 function (grey), 3 number row, 4 caps lock on (blue) */
	if (ST) {
		double r = ST == 1 ? 6 : 4;
		uint32_t c = pr || kind == 4 ? st_accent() : st_key(kind == 3 ? 1 : kind);
		if (!DK || ST == 2) { rr(cr, x, y + 1, w, h, r); cairo_set_source_rgba(cr, 0, 0, 0, DK ? 0.35 : ST == 1 ? 0.16 : 0.12); cairo_fill(cr); }   /* the soft bottom shade */
		rr(cr, x, y, w, h, r); rgb(cr, c); cairo_fill(cr);
		if (ST == 2 && !pr && kind != 4) { rr(cr, x + 0.5, y + 0.5, w - 1, h - 1, r); cairo_set_source_rgba(cr, DK ? 1 : 0, DK ? 1 : 0, DK ? 1 : 0, DK ? 0.10 : 0.16); cairo_set_line_width(cr, 1); cairo_stroke(cr); }
		return;
	}
	const char *n = pr ? IME "sip_key_bg_pressed" : kind == 4 ? IME "qwerty_key_bg_shift_capslock" : kind == 3 ? IME "sip_key_bg_number"
		: kind == 2 ? IME "sip_key_bg_option" : IME "sip_key_bg_normal";
	if (tw_9(cr, n, x, y, w, h)) return;
	double v = pr ? 0.5 : kind == 2 ? 0.72 : kind == 3 ? 0.78 : 0.92;
	cairo_new_sub_path(cr); double r = 5;
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI); cairo_close_path(cr);
	cairo_set_source_rgb(cr, v, v, v * 1.02); cairo_fill(cr);
}

void kb_draw(cairo_t *cr, struct kb *k, double y0, double w) {
	double s = S(), H = kb_height() + kb_extra_h(k);
	ST = k->style; DK = k->dark;
	if (ST) { cairo_rectangle(cr, 0, y0, w, H); rgb(cr, st_bg()); cairo_fill(cr);
		cairo_rectangle(cr, 0, y0, w, 1); cairo_set_source_rgba(cr, 0, 0, 0, DK ? 0.5 : 0.12); cairo_fill(cr); }
	else if (!tw_9(cr, IME "qwerty_keypad_bg", 0, y0, w, H)) {
		cairo_pattern_t *bg = cairo_pattern_create_linear(0, y0, 0, y0 + H);
		cairo_pattern_add_color_stop_rgb(bg, 0, 0.75, 0.76, 0.78); cairo_pattern_add_color_stop_rgb(bg, 1, 0.42, 0.42, 0.44);
		cairo_rectangle(cr, 0, y0, w, H); cairo_set_source(cr, bg); cairo_fill(cr); cairo_pattern_destroy(bg);
	}
	struct row R[6]; layout(k, R);
	double m = 12 * s, g = (land() ? 18 : 9) * s;
	double y = y0 + M_TOP();
	k->n = 0;
	struct row *r = R + 1;
	int langs[8]; int nl = kb_langs(langs, 8);
	for (int rj = k->extra ? 0 : 1; rj < 6; rj++) {
		int ri = rj - 1;            /* -1 PC keys row, 0 numbers, 1..4 letters */
		struct row *row = &R[rj];
		double sum = 0; for (int i = 0; i < row->n; i++) sum += row->wt[i];
		double u = (w - 2 * m + g) / sum, x = m, hh = ri > 0 ? ROW_H() : ri == 0 ? NUM_H() : ROW_H() * 0.72, vg = ri > 0 ? ROW_G() : ri == 0 ? NUM_G() : ROW_G();
		if (ri < 0) {   /* PC keys row: function key pictures, Ctrl/Shift/Alt blue while latched */
			for (int i = 0; i < row->n && k->n < 80; i++) {
				double kw = row->wt[i] * u - g; int c = row->code[i]; int idx = k->n;
				k->k[k->n++] = (struct kb_key){ x - g / 2, y - vg / 2, kw + g, hh + vg, c, row->t[i], NULL };
				bool pr = k->down == idx, on = (c == KB_CTRL && k->ctrl) || (c == KB_ALT && k->alt) || (c == KB_MSHIFT && k->mshift) || (c == KB_FN && k->fnrow);
				double kx = round(x), ky = round(y), kww = round(x + kw) - kx, khh = round(hh);
				key_bg(cr, kx, ky, kww, khh, pr, on ? 4 : 2);
				ktxt(cr, row->t[i], (strlen(row->t[i]) > 3 ? 13 : 15) * s, kx + kww / 2, ky + khh / 2, pr || on ? 1 : 0.25, pr || on ? 1 : 0.26, pr || on ? 1 : 0.28);
				x += kw + g;
			}
			y += hh + vg; continue;
		}
		for (int i = 0; i < r[ri].n; i++) {
			double kw = r[ri].wt[i] * u - g; int c = r[ri].code[i]; const char *t = r[ri].t[i];
			if (c >= 0 && k->n < 80) {
				int idx = k->n;
				k->k[k->n++] = (struct kb_key){ x - g / 2, y - vg / 2, kw + g, hh + vg, c, t, r[ri].hint[i] };
				bool pr = k->down == idx;
				bool fn = c == KB_SYM || c == KB_SET || c == KB_ENTER || c == KB_CLIP || c == KB_PAGE;
				int kind = ri == 0 ? 3 : (c == KB_SHIFT && k->caps) ? 4 : fn ? 2 : 1;
				double kx = round(x), ky = round(y), kww = round(x + kw) - kx, khh = round(hh);
				key_bg(cr, kx, ky, kww, khh, pr, kind);
				double cx = kx + kww / 2, cy = ky + khh / 2;
				double ir = pr ? 1 : 0.20, ig = pr ? 1 : 0.21, ib = pr ? 1 : 0.23;
				switch (c) {
				case KB_SHIFT:
					if (ST) { ktxt(cr, k->caps ? "\xe2\x87\xaa" : "\xe2\x87\xa7", hh * 0.62, cx, cy, pr || k->caps ? 1 : 0.2, 0, 0); break; }
					icon_at(cr, pr ? IME "qwerty_key_icon_shift_pressed" : (k->shift || k->caps) ? IME "qwerty_key_icon_shift_shifted" : IME "qwerty_key_icon_shift_non", cx, cy, s);
					if (!tw_img(IME "qwerty_key_icon_shift_non")) ktxt(cr, "\xe2\x87\xa7", hh * 0.45, cx, cy, ir, ig, ib);
					break;
				case KB_SYM: ktxt(cr, k->sym ? "ABC" : "SYM", 14 * s, cx, cy, pr ? 1 : 0.3, pr ? 1 : 0.31, pr ? 1 : 0.33); break;
				case KB_DEL:
					if (ST) { ktxt(cr, "\xe2\x8c\xab", hh * 0.62, cx, cy, pr ? 1 : 0.2, 0, 0); break; }
					if (tw_img(IME "qwerty_key_icon_backspace")) icon_at(cr, pr ? IME "qwerty_key_icon_backspace_pressed" : IME "qwerty_key_icon_backspace", cx, cy, s);
					else ktxt(cr, "\xe2\x8c\xab", hh * 0.45, cx, cy, ir, ig, ib);
					break;
				case KB_ENTER:
					if (ST) {
						if (k->enter == 3) ktxt(cr, "\xe2\x8f\x8e", hh * 0.62, cx, cy, pr ? 1 : 0.2, 0, 0);
						else ktxt(cr, k->enter == 1 ? "Go" : k->enter == 2 ? "Next" : k->enter == 4 ? "Search" : "Done", 15 * s, cx, cy, pr ? 1 : 0.2, 0, 0);
						break;
					}
					if (k->enter == 3 && tw_img(IME "qwerty_key_icon_enter")) icon_at(cr, pr ? IME "qwerty_key_icon_enter_pressed" : IME "qwerty_key_icon_enter", cx, cy, s);
					else if (k->enter == 4 && tw_img(IME "qwerty_key_icon_search")) icon_at(cr, pr ? IME "qwerty_key_icon_search_pressed" : IME "qwerty_key_icon_search", cx, cy, s);
					else ktxt(cr, k->enter == 1 ? "Go" : k->enter == 2 ? "Next" : "Done", 14 * s, cx, cy, pr ? 1 : 0.38, pr ? 1 : 0.39, pr ? 1 : 0.41);
					break;
				case KB_SET:
					if (ST) { ktxt(cr, "\xe2\x9a\x99\xef\xb8\x8e", hh * 0.55, cx, cy, pr ? 1 : 0.2, 0, 0); break; }   /* ⚙ as text, not emoji */
					icon_at(cr, pr ? IME "qwerty_key_icon_settings_pressed" : IME "qwerty_key_icon_settings", cx, cy, s);
					icon_at(cr, pr ? IME "qwerty_key_icon_longpressable_pressed" : IME "qwerty_key_icon_longpressable", kx + kww - 12 * s, ky + 8 * s, s);
					break;
				case KB_CLIP: {      /* the firmware's qwerty clipboard icon is a 3 px blank: its preview icon, dark like the photo */
					if (ST) { ktxt(cr, "Paste", 13 * s, cx, cy, pr ? 1 : 0.2, 0, 0); break; }
					cairo_surface_t *im = tw_img(IME "preview_qwerty_key_clipboard");
					if (im) {
						double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), kk = 30 * s / ih;
						cairo_save(cr); cairo_translate(cr, round(cx - iw * kk / 2), round(cy - ih * kk / 2)); cairo_scale(cr, kk, kk);
						cairo_set_source_rgb(cr, pr ? 1 : 0.22, pr ? 1 : 0.23, pr ? 1 : 0.25); cairo_mask_surface(cr, im, 0, 0); cairo_restore(cr);
					}
					break;
				}
				case KB_PAGE: ktxt(cr, t, 17 * s, cx, cy, ir, ig, ib); break;
				case ' ':
					if (!ST) icon_at(cr, pr ? IME "qwerty_key_icon_space_pressed" : IME "qwerty_key_icon_space", cx, cy + (nl > 1 ? 8 * s : 0), s);
					if (nl > 1) {      /* Samsung: the language on the space bar, swipe it to change */
						ktxt(cr, kb_lang_name(langs[k->lang % nl]), 13 * s, cx, ST ? cy : cy - 8 * s, 0.35, 0.36, 0.38);
						/* the swipe marks: two small triangles (the ◀ ▶ characters came out as boxes or emoji) */
						if (ST) rgb(cr, st_fg2()); else cairo_set_source_rgb(cr, 0.55, 0.55, 0.57);
						double ty = (ST ? cy : cy - 8 * s), tw = 4 * s, th = 5 * s, lx = kx + 14 * s, rx = kx + kww - 14 * s;
						cairo_move_to(cr, lx - tw, ty); cairo_line_to(cr, lx + tw, ty - th); cairo_line_to(cr, lx + tw, ty + th); cairo_close_path(cr);
						cairo_move_to(cr, rx + tw, ty); cairo_line_to(cr, rx - tw, ty - th); cairo_line_to(cr, rx - tw, ty + th); cairo_close_path(cr);
						cairo_fill(cr);
					}
					break;
				default: {
					char up[16]; const char *lb = t ? t : "";
					bool caps = (k->shift || k->caps) && !k->sym;
					if (caps) lb = kb_upper(lb, up, sizeof up);
					double fs = ri == 0 ? 20 * s : strlen(lb) > 2 && (unsigned char)lb[0] < 0x80 ? 18 * s : 26 * s;
					if (strlen(lb) > 2 && (unsigned char)lb[0] < 0x80) fs = fmin(fs, (kww - 6) / (strlen(lb) * 0.72));   /* "www.", ".com" */
					if (r[ri].hint[i]) {
						ktxt(cr, lb, fs, cx - kww * 0.1, cy + 2 * s, ir, ig, ib);
						ktxt(cr, r[ri].hint[i], 19 * s, cx + kww * 0.2, cy - hh * 0.18, pr ? 1 : 0.42, pr ? 1 : 0.42, pr ? 1 : 0.45);
					} else ktxt(cr, lb, fs, cx, cy, ri == 0 && !pr ? 0.25 : ir, ri == 0 && !pr ? 0.26 : ig, ri == 0 && !pr ? 0.28 : ib);
				}
				}
			}
			x += kw + g;
		}
		y += hh + vg;
	}
}

int kb_hit(struct kb *k, double x, double y) {
	for (int i = 0; i < k->n; i++)
		if (x >= k->k[i].x && x < k->k[i].x + k->k[i].w && y >= k->k[i].y && y < k->k[i].y + k->k[i].h) return i;
	return -1;
}

/* one letter in capitals ("i" -> "I", "ı" -> "I", Turkish "i" stays dotted only with a Turkish layout: kept simple) */
const char *kb_upper(const char *t, char *buf, size_t n) {
	if (!t || !t[0] || g_utf8_strlen(t, -1) != 1) return t;
	gunichar c = g_utf8_get_char(t), u = g_unichar_toupper(c);
	if (u == c) return t;
	int l = g_unichar_to_utf8(u, buf); buf[l] = 0; (void)n;
	return buf;
}
/* the text a key types (NULL for function keys); shift applied */
const char *kb_text(struct kb *k, int i, char *buf, size_t n) {
	struct kb_key *e = &k->k[i];
	if (e->code == ' ') return " ";
	if (e->code != 0 || !e->t) return NULL;
	bool caps = (k->shift || k->caps) && !k->sym;
	const char *t = e->t;
	if (caps) return kb_upper(t, buf, n);
	return t;
}
