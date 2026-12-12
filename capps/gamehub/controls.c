/* Game Hub touch controls: every console its own buttons, placed like a mobile game (d-pad bottom left, the action
 * buttons bottom right, SELECT / START small at the bottom, L / R in the top corners), separately for landscape and
 * portrait. The user moves and resizes them in the editor; the layout is written as a RetroArch overlay when a
 * game starts. Pictures: libretro common-overlays "flat" set (CC BY 4.0); the SELECT / START labels are drawn here.
 * A game can have its own layout (it starts as a copy of its console's). */
#include "controls.h"
#include <json-c/json.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FLAT "/usr/local/share/tabwiz/overlays/flat/img"

/* kind: d = d-pad (act: up,down,left,right), b = round button, n = a ring drawn around a bare sign (phone keys), p = pill with a label, s = shoulder (L / R), i = small icon */
typedef struct { const char *id, *name, *act, *img, *text; char kind; float l[3], p[3]; bool hidden; } cdef;
typedef struct { const char *sys; const cdef *c; int n; double aspect; } cset;

#define DPAD(a) { "dpad", "D-pad", a, NULL, NULL, 'd', { .14f, .70f, .42f }, { .24f, .74f, .40f }, false }
#define MENU { "menu", "Menu", "menu_toggle", "rgui", NULL, 'i', { .50f, .07f, .09f }, { .50f, .60f, .10f }, false }
#define FFWD { "ffwd", "Fast forward", "toggle_fast_forward", "fast_forward", NULL, 'i', { .62f, .07f, .09f }, { .64f, .60f, .10f }, true }
#define SAVE { "save", "Save state", "save_state", "save_state", NULL, 'i', { .38f, .07f, .09f }, { .36f, .60f, .10f }, true }
#define LOAD { "load", "Load state", "load_state", "load_state", NULL, 'i', { .30f, .07f, .09f }, { .26f, .60f, .10f }, true }
#define SELST(s1, s2) { "select", s1, "select", NULL, s1, 'p', { .42f, .93f, .17f }, { .38f, .94f, .20f }, false }, \
                      { "start", s2, "start", NULL, s2, 'p', { .58f, .93f, .17f }, { .62f, .94f, .20f }, false }
/* two buttons, mobile style: the second one lower left of the first */
#define TWO(i1, a1, p1, i2, a2, p2) { i1, i1, a1, p1, NULL, 'b', { .92f, .66f, .17f }, { .87f, .70f, .19f }, false }, \
                                    { i2, i2, a2, p2, NULL, 'b', { .81f, .80f, .17f }, { .67f, .78f, .19f }, false }
#define SHOULDERS { "L", "L", "l", "L_smaller", NULL, 's', { .07f, .12f, .17f }, { .12f, .56f, .20f }, false }, \
                  { "R", "R", "r", "R_smaller", NULL, 's', { .93f, .12f, .17f }, { .88f, .56f, .20f }, false }
#define STD_DPAD DPAD("up,down,left,right")

static const cdef NES[] = { STD_DPAD, TWO("A", "a", "A", "B", "b", "B"), SELST("SELECT", "START"), MENU, FFWD, SAVE, LOAD };
static const cdef GB[] = { STD_DPAD, TWO("A", "a", "A", "B", "b", "B"), SELST("SELECT", "START"), MENU, FFWD, SAVE, LOAD };
static const cdef GBA[] = { STD_DPAD, TWO("A", "a", "A", "B", "b", "B"), SHOULDERS, SELST("SELECT", "START"), MENU, FFWD, SAVE, LOAD };
static const cdef SNES[] = { STD_DPAD,
	{ "A", "A", "a", "A", NULL, 'b', { .925f, .70f, .15f }, { .89f, .74f, .15f }, false },
	{ "B", "B", "b", "B", NULL, 'b', { .85f, .83f, .15f }, { .76f, .82f, .15f }, false },
	{ "X", "X", "x", "X", NULL, 'b', { .85f, .57f, .15f }, { .76f, .66f, .15f }, false },
	{ "Y", "Y", "y", "Y", NULL, 'b', { .775f, .70f, .15f }, { .63f, .74f, .15f }, false },
	SHOULDERS, SELST("SELECT", "START"), MENU, FFWD, SAVE, LOAD };
/* Genesis Plus GX: A = Y, B = B, C = A, X = L, Y = X, Z = R, MODE = SELECT */
static const cdef MD[] = { STD_DPAD,
	{ "A", "A", "y", "A", NULL, 'b', { .72f, .80f, .15f }, { .62f, .82f, .16f }, false },
	{ "B", "B", "b", "B", NULL, 'b', { .82f, .74f, .15f }, { .76f, .78f, .16f }, false },
	{ "C", "C", "a", "C", NULL, 'b', { .92f, .68f, .15f }, { .90f, .74f, .16f }, false },
	{ "X", "X", "l", "X", NULL, 'b', { .72f, .58f, .13f }, { .62f, .70f, .14f }, true },
	{ "Y", "Y", "x", "Y", NULL, 'b', { .82f, .52f, .13f }, { .76f, .66f, .14f }, true },
	{ "Z", "Z", "r", "Z", NULL, 'b', { .92f, .46f, .13f }, { .90f, .62f, .14f }, true },
	{ "mode", "MODE", "select", NULL, "MODE", 'p', { .42f, .93f, .17f }, { .38f, .94f, .20f }, true },
	{ "start", "START", "start", NULL, "START", 'p', { .58f, .93f, .17f }, { .62f, .94f, .20f }, false },
	MENU, FFWD, SAVE, LOAD };
/* Master System: 1 = B, 2 = A, PAUSE = START */
static const cdef SMS[] = { STD_DPAD, TWO("2", "a", "2", "1", "b", "1"),
	{ "start", "PAUSE", "start", NULL, "PAUSE", 'p', { .50f, .93f, .17f }, { .50f, .94f, .20f }, false }, MENU, FFWD, SAVE, LOAD };
static const cdef GG[] = { STD_DPAD, TWO("2", "a", "2", "1", "b", "1"),
	{ "start", "START", "start", NULL, "START", 'p', { .50f, .93f, .17f }, { .50f, .94f, .20f }, false }, MENU, FFWD, SAVE, LOAD };
/* PC Engine: I = A, II = B, RUN = START */
static const cdef PCE[] = { STD_DPAD, TWO("I", "a", "I", "II", "b", "II"), SELST("SELECT", "RUN"), MENU, FFWD, SAVE, LOAD };
/* Atari 2600 (Stella): fire = B, game select = SELECT, game reset = START */
static const cdef A26[] = { STD_DPAD,
	{ "fire", "Fire", "b", "atari-fire", NULL, 'b', { .88f, .72f, .22f }, { .80f, .76f, .24f }, false },
	SELST("SELECT", "RESET"), MENU, FFWD, SAVE, LOAD };
/* J2ME (freej2me-plus): the phone keys; the d-pad sends 2 4 6 8 */
#define K(n, x, y, xp, yp, h) { "k" #n, "Key " #n, "retrok_num" #n, "num" #n, NULL, 'n', { x, y, .12f }, { xp, yp, .13f }, h }
static const cdef J2ME[] = { DPAD("retrok_num2,retrok_num8,retrok_num4,retrok_num6"),
	{ "k5", "Key 5 (fire)", "retrok_num5", "num5", NULL, 'n', { .79f, .45f, .12f }, { .62f, .74f, .13f }, false },   /* the middle of the keypad */
	{ "soft1", "Left soft key", "select", NULL, "SOFT 1", 'p', { .09f, .20f, .17f }, { .14f, .58f, .22f }, false },
	{ "soft2", "Right soft key", "start", NULL, "SOFT 2", 'p', { .91f, .20f, .17f }, { .86f, .58f, .22f }, false },
	K(1, .70f, .30f, .50f, .66f, true), K(2, .79f, .30f, .62f, .66f, true), K(3, .88f, .30f, .74f, .66f, true),
	K(4, .70f, .45f, .50f, .74f, true), K(6, .88f, .45f, .74f, .74f, true),
	K(7, .70f, .60f, .50f, .82f, true), K(8, .79f, .60f, .62f, .82f, true), K(9, .88f, .60f, .74f, .82f, true),
	K(0, .79f, .75f, .62f, .90f, true),
	{ "star", "Key *", "retrok_asterisk", "asterisk", NULL, 'n', { .70f, .75f, .12f }, { .50f, .90f, .13f }, true },
	{ "hash", "Key #", "retrok_hash", "pound", NULL, 'n', { .88f, .75f, .12f }, { .74f, .90f, .13f }, true },
	MENU };

#define CS(s, a, asp) { s, a, (int)(sizeof a / sizeof a[0]), asp }
static const cset SETS[] = {
	CS("J2ME", J2ME, 0.75), CS("NES", NES, 4 / 3.0), CS("SNES", SNES, 4 / 3.0), CS("GB", GB, 10 / 9.0), CS("GBC", GB, 10 / 9.0),
	CS("GBA", GBA, 1.5), CS("MegaDrive", MD, 4 / 3.0), CS("MasterSystem", SMS, 4 / 3.0), CS("GameGear", GG, 10 / 9.0),
	CS("PCEngine", PCE, 4 / 3.0), CS("Atari2600", A26, 4 / 3.0),
};
#define NSETS (int)(sizeof SETS / sizeof SETS[0])
#define MAXC 24

typedef struct { float x, y, s; bool vis; } cpos;
static char conf[PATH_MAX];
static json_object *store;   /* { key: { "opacity": 0.7, "land": { id: [x, y, s, vis] }, "port": {...} }, "dims": {...} } */

static const cset *set_of(const char *sys) { for (int i = 0; i < NSETS; i++) if (!strcmp(SETS[i].sys, sys)) return &SETS[i]; return NULL; }
static void store_save(void) {
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s/controls.json", conf);
	const char *s = json_object_to_json_string_ext(store, JSON_C_TO_STRING_PLAIN);
	FILE *f = fopen(p, "w"); if (f) { fputs(s, f); fclose(f); }
}
void ctl_init(const char *conf_dir) {
	snprintf(conf, sizeof conf, "%s", conf_dir);
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s/controls.json", conf);
	store = json_object_from_file(p);
	if (!store || !json_object_is_type(store, json_type_object)) store = json_object_new_object();
}
/* the window sizes in both orientations (the game window is the same size as Game Hub's) */
void ctl_note_size(int w, int h) {
	json_object *d; if (!json_object_object_get_ex(store, "dims", &d)) { d = json_object_new_object(); json_object_object_add(store, "dims", d); }
	const char *k = w > h ? "land" : "port";
	json_object *a, *o; int ow = 0, oh = 0;
	if (json_object_object_get_ex(d, k, &o) && json_object_array_length(o) == 2) { ow = json_object_get_int(json_object_array_get_idx(o, 0)); oh = json_object_get_int(json_object_array_get_idx(o, 1)); }
	if (ow == w && oh == h) return;
	a = json_object_new_array(); json_object_array_add(a, json_object_new_int(w)); json_object_array_add(a, json_object_new_int(h));
	json_object_object_add(d, k, a); store_save();
}
static void dims(bool land, double *w, double *h) {
	*w = land ? 1024 : 600; *h = land ? 552 : 976;
	json_object *d, *o;
	if (json_object_object_get_ex(store, "dims", &d) && json_object_object_get_ex(d, land ? "land" : "port", &o) && json_object_array_length(o) == 2) {
		*w = json_object_get_int(json_object_array_get_idx(o, 0)); *h = json_object_get_int(json_object_array_get_idx(o, 1));
	}
	if (*w < 100 || *h < 100) { *w = land ? 1024 : 600; *h = land ? 552 : 976; }
}
static json_object *entry(const char *key) { json_object *e; return key && json_object_object_get_ex(store, key, &e) ? e : NULL; }
/* defaults, then the console's saved layout, then the game's */
static void load(const cset *cs, const char *game_key, cpos *land, cpos *port, double *opacity) {
	for (int i = 0; i < cs->n; i++) {
		land[i] = (cpos){ cs->c[i].l[0], cs->c[i].l[1], cs->c[i].l[2], !cs->c[i].hidden };
		port[i] = (cpos){ cs->c[i].p[0], cs->c[i].p[1], cs->c[i].p[2], !cs->c[i].hidden };
	}
	*opacity = 0.6;
	const char *keys[2] = { cs->sys, game_key };
	for (int k = 0; k < 2; k++) {
		json_object *e = entry(keys[k]); if (!e) continue;
		json_object *v;
		if (json_object_object_get_ex(e, "opacity", &v)) *opacity = json_object_get_double(v);
		for (int o = 0; o < 2; o++) {
			json_object *m; if (!json_object_object_get_ex(e, o ? "port" : "land", &m)) continue;
			cpos *P = o ? port : land;
			for (int i = 0; i < cs->n; i++) {
				json_object *a; if (!json_object_object_get_ex(m, cs->c[i].id, &a) || json_object_array_length(a) != 4) continue;
				P[i] = (cpos){ (float)json_object_get_double(json_object_array_get_idx(a, 0)), (float)json_object_get_double(json_object_array_get_idx(a, 1)),
					(float)json_object_get_double(json_object_array_get_idx(a, 2)), json_object_get_boolean(json_object_array_get_idx(a, 3)) };
			}
		}
	}
}
static void save(const cset *cs, const char *key, const cpos *land, const cpos *port, double opacity) {
	json_object *e = json_object_new_object();
	json_object_object_add(e, "opacity", json_object_new_double(opacity));
	for (int o = 0; o < 2; o++) {
		json_object *m = json_object_new_object(); const cpos *P = o ? port : land;
		for (int i = 0; i < cs->n; i++) {
			json_object *a = json_object_new_array();
			json_object_array_add(a, json_object_new_double(round(P[i].x * 10000) / 10000)); json_object_array_add(a, json_object_new_double(round(P[i].y * 10000) / 10000));
			json_object_array_add(a, json_object_new_double(round(P[i].s * 10000) / 10000)); json_object_array_add(a, json_object_new_boolean(P[i].vis));
			json_object_object_add(m, cs->c[i].id, a);
		}
		json_object_object_add(e, o ? "port" : "land", m);
	}
	json_object_object_add(store, key, e); store_save();
}
bool ctl_game_has_own(const char *game_key) { return entry(game_key) != NULL; }
void ctl_game_forget(const char *game_key) { if (entry(game_key)) { json_object_object_del(store, game_key); store_save(); } }

/* ------------------------------------------------------------------ geometry: the boxes of a control (px) */
typedef struct { double x, y, hw, hh; const char *act, *img; bool rect; } box;
static int boxes(const cdef *c, cpos p, double W, double H, box *out) {
	double m = fmin(W, H), s = p.s * m, X = p.x * W, Y = p.y * H;
	if (c->kind == 'd') {
		char a[200]; snprintf(a, sizeof a, "%s", c->act);
		static char acts[4][40]; int n = 0;
		for (char *t = strtok(a, ","); t && n < 4; t = strtok(NULL, ",")) snprintf(acts[n++], 40, "%s", t);
		const char *im[4] = { "dpad-up", "dpad-down", "dpad-left", "dpad-right" };
		double off = 0.271 * s, lo = 0.229 * s, sh = 0.1955 * s;
		out[0] = (box){ X, Y - off, sh, lo, acts[0], im[0], false };
		out[1] = (box){ X, Y + off, sh, lo, acts[1], im[1], false };
		out[2] = (box){ X - off, Y, lo, sh, acts[2], im[2], false };
		out[3] = (box){ X + off, Y, lo, sh, acts[3], im[3], false };
		if (strstr(c->act, "retrok_")) return 4;   /* phone keys: one key per box, no diagonals */
		static char dg[4][90]; double d = 0.351 * s, q = 0.156 * s;
		snprintf(dg[0], 90, "%s|%s", acts[2], acts[0]); snprintf(dg[1], 90, "%s|%s", acts[3], acts[0]);
		snprintf(dg[2], 90, "%s|%s", acts[2], acts[1]); snprintf(dg[3], 90, "%s|%s", acts[3], acts[1]);
		out[4] = (box){ X - d, Y - d, q, q, dg[0], NULL, true }; out[5] = (box){ X + d, Y - d, q, q, dg[1], NULL, true };
		out[6] = (box){ X - d, Y + d, q, q, dg[2], NULL, true }; out[7] = (box){ X + d, Y + d, q, q, dg[3], NULL, true };
		return 8;
	}
	double hw = s / 2, hh = s / 2;
	if (c->kind == 'p') hh = s * 0.24;
	else if (c->kind == 's') hh = s * 0.31;
	out[0] = (box){ X, Y, hw, hh, c->act, c->img, c->kind == 'p' || c->kind == 's' };
	return 1;
}
/* the whole control's bounds, for the editor */
static void bounds(const cdef *c, cpos p, double W, double H, double *x0, double *y0, double *x1, double *y1) {
	box b[8]; int n = boxes(c, p, W, H, b);
	*x0 = *y0 = 1e9; *x1 = *y1 = -1e9;
	for (int i = 0; i < n; i++) {
		if (!b[i].img && c->kind == 'd') continue;
		*x0 = fmin(*x0, b[i].x - b[i].hw); *y0 = fmin(*y0, b[i].y - b[i].hh); *x1 = fmax(*x1, b[i].x + b[i].hw); *y1 = fmax(*y1, b[i].y + b[i].hh);
	}
}

/* ------------------------------------------------------------------ pictures */
static cairo_surface_t *flat(const char *name) {
	static struct { char n[40]; cairo_surface_t *s; } C[64]; static int nc;
	for (int i = 0; i < nc; i++) if (!strcmp(C[i].n, name)) return C[i].s;
	char p[PATH_MAX]; snprintf(p, sizeof p, FLAT "/%s.png", name);
	cairo_surface_t *s = cairo_image_surface_create_from_png(p);
	if (cairo_surface_status(s)) { cairo_surface_destroy(s); s = NULL; }
	if (nc < 64) { snprintf(C[nc].n, 40, "%s", name); C[nc++].s = s; }
	return s;
}
/* a rounded label button in the same white line style (SELECT, START...) */
static void draw_pill(cairo_t *cr, double x, double y, double w, double h, const char *text) {
	double r = h / 2, lw = fmax(1.5, h * 0.06);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r - lw / 2, -M_PI / 2, M_PI / 2); cairo_arc(cr, x + r, y + r, r - lw / 2, M_PI / 2, 3 * M_PI / 2); cairo_close_path(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.25); cairo_fill_preserve(cr);
	cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, lw); cairo_stroke(cr);
	double fs = h * 0.42; while (fs > 6 && tw_text_w(text, fs, TW_BOLD) > w - h * 0.6) fs -= 1;
	tw_text(cr, text, tw_r(x, y, w, h), fs, 0xffffff, TW_CENTER | TW_MIDDLE | TW_BOLD);
}
static void draw_img(cairo_t *cr, const char *name, double x, double y, double w, double h) {
	cairo_surface_t *s = flat(name); if (!s) { cairo_set_source_rgba(cr, 1, 1, 1, 0.8); cairo_set_line_width(cr, 2); cairo_rectangle(cr, x, y, w, h); cairo_stroke(cr); return; }
	double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s);
	cairo_save(cr); cairo_translate(cr, x, y); cairo_scale(cr, w / iw, h / ih);
	cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
}
static void draw_ringed(cairo_t *cr, const char *img, double x, double y, double d) {
	double lw = fmax(1.5, d * 0.035);
	cairo_new_sub_path(cr); cairo_arc(cr, x + d / 2, y + d / 2, d / 2 - lw / 2, 0, 2 * M_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.25); cairo_fill_preserve(cr);
	cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, lw); cairo_stroke(cr);
	draw_img(cr, img, x + d * 0.15, y + d * 0.15, d * 0.7, d * 0.7);
}
static void draw_control(cairo_t *cr, const cdef *c, cpos p, double W, double H, double alpha) {
	box b[8]; int n = boxes(c, p, W, H, b);
	cairo_push_group(cr);
	for (int i = 0; i < n; i++) {
		if (c->kind == 'p') draw_pill(cr, b[i].x - b[i].hw, b[i].y - b[i].hh, 2 * b[i].hw, 2 * b[i].hh, c->text);
		else if (c->kind == 'n') draw_ringed(cr, c->img, b[i].x - b[i].hw, b[i].y - b[i].hh, 2 * b[i].hw);
		else if (b[i].img) draw_img(cr, b[i].img, b[i].x - b[i].hw, b[i].y - b[i].hh, 2 * b[i].hw, 2 * b[i].hh);
	}
	cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, alpha);
}

/* ------------------------------------------------------------------ the RetroArch overlay */
static void pill_png(const char *text, const char *path) {
	bool ring = text[0] == '@';   /* "@name": a phone key, the sign in a ring */
	int w = ring ? 160 : 240, h = ring ? 160 : 116;   /* drawn big, RetroArch scales it down */
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h); cairo_t *cr = cairo_create(s);
	cairo_font_options_t *fo = cairo_font_options_create(); cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
	cairo_set_font_options(cr, fo); cairo_font_options_destroy(fo);   /* no coloured sub-pixel edges in a picture */
	if (ring) draw_ringed(cr, text + 1, 2, 2, w - 4); else draw_pill(cr, 2, 2, w - 4, h - 4, text);
	cairo_destroy(cr); cairo_surface_write_to_png(s, path); cairo_surface_destroy(s);
}
bool ctl_write_overlay(const char *sys, const char *game_key, char *out, size_t outn, double *opacity) {
	const cset *cs = set_of(sys); if (!cs) return false;
	cpos land[MAXC], port[MAXC]; load(cs, game_key, land, port, opacity);
	char dir[PATH_MAX], gen[PATH_MAX + 8], lnk[PATH_MAX + 8];
	snprintf(dir, sizeof dir, "%s/overlay", conf); mkdir(dir, 0755);
	snprintf(gen, sizeof gen, "%s/gen", dir); mkdir(gen, 0755);
	snprintf(lnk, sizeof lnk, "%s/flat", dir); unlink(lnk); if (symlink(FLAT, lnk)) {}
	snprintf(out, outn, "%s/%s.cfg", dir, sys);
	FILE *f = fopen(out, "w"); if (!f) return false;
	fprintf(f, "# TouchWiz Next Game Hub controls for %s (written by Game Hub; edit them in Game Hub)\n"
		"# pictures: libretro common-overlays \"flat\", CC BY 4.0\noverlays = 2\n", sys);
	for (int o = 0; o < 2; o++) {
		bool L = o == 0; const cpos *P = L ? land : port; double W, H; dims(L, &W, &H);
		/* count the boxes */
		box all[MAXC * 8]; const cdef *own[MAXC * 8]; int nb = 0;
		for (int i = 0; i < cs->n; i++) {
			if (!P[i].vis) continue;
			box b[8]; int n = boxes(&cs->c[i], P[i], W, H, b);
			for (int k = 0; k < n; k++) { all[nb] = b[k]; own[nb++] = &cs->c[i]; }
		}
		fprintf(f, "\noverlay%d_name = \"%s\"\noverlay%d_full_screen = true\noverlay%d_normalized = true\n"
			"overlay%d_range_mod = 1.4\noverlay%d_alpha_mod = 2.0\noverlay%d_aspect_ratio = %.5f\noverlay%d_descs = %d\n",
			o, L ? "landscape" : "portrait", o, o, o, o, o, W / H, o, nb + 1);
		for (int k = 0; k < nb; k++) {
			fprintf(f, "overlay%d_desc%d = \"%s,%.5f,%.5f,%s,%.5f,%.5f\"\n", o, k, all[k].act, all[k].x / W, all[k].y / H,
				all[k].rect ? "rect" : "radial", all[k].hw / W, all[k].hh / H);
			if (own[k]->kind == 'p') {
				char pn[64]; snprintf(pn, sizeof pn, "%s", own[k]->text); for (char *c = pn; *c; c++) if (*c == ' ') *c = '_';
				char pp[PATH_MAX + 80]; snprintf(pp, sizeof pp, "%s/pill_%s.png", gen, pn);
				if (access(pp, R_OK)) pill_png(own[k]->text, pp);
				fprintf(f, "overlay%d_desc%d_overlay = gen/pill_%s.png\n", o, k, pn);
			} else if (own[k]->kind == 'n') {
				char pp[PATH_MAX + 80], t[64]; snprintf(pp, sizeof pp, "%s/key_%s.png", gen, own[k]->img); snprintf(t, sizeof t, "@%s", own[k]->img);
				if (access(pp, R_OK)) pill_png(t, pp);
				fprintf(f, "overlay%d_desc%d_overlay = gen/key_%s.png\n", o, k, own[k]->img);
			} else if (all[k].img) fprintf(f, "overlay%d_desc%d_overlay = flat/%s.png\n", o, k, all[k].img);
		}
		/* turning the tablet switches the layout (RetroArch looks for this target) */
		fprintf(f, "overlay%d_desc%d = \"overlay_next,0.0,0.0,rect,0.00001,0.00001\"\noverlay%d_desc%d_next_target = \"%s\"\n",
			o, nb, o, nb, L ? "portrait" : "landscape");
	}
	fclose(f);
	return true;
}

/* ------------------------------------------------------------------ the editor */
static struct {
	bool open; const cset *cs; char key[PATH_MAX + 16], title[240], sys[32];
	cpos land[MAXC], port[MAXC]; double opacity; int sel; bool dirty, add_open, quit_ask, reset_ask, opac_open;
	double gx, gy;   /* the resize handle's grab offset */
} E;
bool ctl_edit_open(const char *sys, const char *game_key, const char *title) {
	const cset *cs = set_of(sys); if (!cs) return false;
	memset(&E, 0, sizeof E); E.cs = cs; E.open = true; E.sel = -1;
	snprintf(E.sys, sizeof E.sys, "%s", sys);
	snprintf(E.key, sizeof E.key, "%s", game_key ? game_key : sys);
	snprintf(E.title, sizeof E.title, "%s", title);
	load(cs, game_key, E.land, E.port, &E.opacity);
	tw_redraw();
	return true;
}
bool ctl_edit_active(void) { return E.open; }
static void edit_close(bool keep) {
	if (keep) { save(E.cs, E.key, E.land, E.port, E.opacity); tw_toast("Controls saved"); }
	E.open = false; tw_redraw();
}
bool ctl_edit_back(void) {
	if (!E.open) return false;
	if (E.add_open || E.reset_ask || E.opac_open) { E.add_open = E.reset_ask = E.opac_open = false; return true; }
	if (E.quit_ask) { E.quit_ask = false; return true; }
	if (E.dirty) E.quit_ask = true; else edit_close(false);
	return true;
}
void ctl_edit_draw(cairo_t *cr, int w, int h) {
	bool L = w > h; cpos *P = L ? E.land : E.port; const cset *cs = E.cs;
	ctl_note_size(w, h);
	/* the game picture, where RetroArch will show it */
	cairo_set_source_rgb(cr, 0, 0, 0); cairo_paint(cr);
	double gw = w, gh = w / cs->aspect; if (gh > h) { gh = h; gw = h * cs->aspect; }
	double gx = (w - gw) / 2, gy = L ? (h - gh) / 2 : 0;
	cairo_pattern_t *pt = cairo_pattern_create_linear(0, gy, 0, gy + gh);
	cairo_pattern_add_color_stop_rgb(pt, 0, 0.16, 0.22, 0.30); cairo_pattern_add_color_stop_rgb(pt, 1, 0.07, 0.09, 0.12);
	cairo_set_source(cr, pt); cairo_rectangle(cr, gx, gy, gw, gh); cairo_fill(cr); cairo_pattern_destroy(pt);
	tw_pic_fit(cr, "ics-gamehub_2.0_ics_note/icon_gamehub_logo", tw_r(gx + gw / 2 - 40, gy + gh / 2 - 70, 80, 80));
	tw_text(cr, E.title, tw_r(gx + 20, gy + gh / 2 + 16, gw - 40, 30), 20, 0xdfe6ee, TW_CENTER);
	tw_text(cr, L ? "Landscape. Turn the tablet to set the portrait controls." : "Portrait. Turn the tablet to set the landscape controls.",
		tw_r(gx + 20, gy + gh / 2 + 48, gw - 40, 40), 14, 0x8fa0b0, TW_CENTER | TW_WRAP);

	/* the controls: drag to move, tap to choose; the chosen one has a handle to resize it */
	bool modal = E.add_open || E.quit_ask || E.reset_ask || E.opac_open;
	for (int i = 0; i < cs->n; i++) {
		if (!P[i].vis) continue;
		draw_control(cr, &cs->c[i], P[i], w, h, fmax(0.25, E.opacity));
		if (modal) continue;
		double x0, y0, x1, y1; bounds(&cs->c[i], P[i], w, h, &x0, &y0, &x1, &y1);
		tw_rect r = tw_r(x0, y0, x1 - x0, y1 - y0);
		int id = tw_id("ctl", i); double dx, dy;
		if (tw_drag(id, r, &dx, &dy)) {
			E.sel = i;
			P[i].x = (float)fmin(1, fmax(0, P[i].x + dx / w)); P[i].y = (float)fmin(1, fmax(0, P[i].y + dy / h));
			E.dirty = true; tw_redraw();
		} else if (tw_held(id, r) || tw_tap(id, r)) { E.sel = i; tw_redraw(); }
	}
	if (E.sel >= 0 && P[E.sel].vis && !modal) {
		const cdef *c = &cs->c[E.sel]; double x0, y0, x1, y1; bounds(c, P[E.sel], w, h, &x0, &y0, &x1, &y1);
		cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_set_line_width(cr, 2);
		cairo_rectangle(cr, x0 - 4, y0 - 4, x1 - x0 + 8, y1 - y0 + 8); cairo_stroke(cr);
		/* resize: the round handle at the corner; the size follows the distance from the centre */
		double hx = x1 + 4, hy = y1 + 4;
		cairo_arc(cr, hx, hy, 14, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2);
		cairo_move_to(cr, hx - 6, hy - 6); cairo_line_to(cr, hx + 6, hy + 6); cairo_move_to(cr, hx + 1, hy + 6); cairo_line_to(cr, hx + 6, hy + 6); cairo_line_to(cr, hx + 6, hy + 1);
		cairo_move_to(cr, hx - 6, hy - 1); cairo_line_to(cr, hx - 6, hy - 6); cairo_line_to(cr, hx - 1, hy - 6); cairo_stroke(cr);
		double dx, dy;
		if (tw_drag(tw_id("resize", E.sel), tw_r(hx - 26, hy - 26, 52, 52), &dx, &dy)) {
			double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, half = fmax(x1 - cx, y1 - cy);
			double nh = fmax(half + (dx + dy) / 2, 12), k = nh / half;
			P[E.sel].s = (float)fmin(0.8, fmax(0.05, P[E.sel].s * k));
			E.dirty = true; tw_redraw();
		}
		char t[80]; snprintf(t, sizeof t, "%s", c->name);
		double tw_ = tw_text_w(t, 14, TW_BOLD) + 20, ty = y0 - 34 < TW_AB_H + 4 ? y1 + 10 : y0 - 34;
		tw_rect lr = tw_r(fmin(w - tw_ - 4, fmax(4, (x0 + x1) / 2 - tw_ / 2)), ty, tw_, 26);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.7); tw_round_rect(cr, lr, 4); cairo_fill(cr);
		tw_text(cr, t, lr, 14, 0xffffff, TW_CENTER | TW_MIDDLE | TW_BOLD);
	}

	/* action bar: back, title; hide, add, reset, done */
	/* see-through, so the buttons under it stay visible (and can still be dragged) */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_rectangle(cr, 0, 0, w, TW_AB_H); cairo_fill(cr);
	tw_fill_rect(cr, tw_r(0, TW_AB_H - 2, w, 2), 0x33b5e5);
	if (!modal && tw_icon_button(tw_id("cback", 0), cr, tw_r(0, 0, 48, TW_AB_H), "ics-framework/ic_ab_back_holo_dark")) { ctl_edit_back(); return; }
	if (modal) tw_pic_fit(cr, "ics-framework/ic_ab_back_holo_dark", tw_r(0, 0, 48, TW_AB_H));
	int nact = 5; double aw = 64;
	tw_text(cr, "Controls", tw_r(52, 6, w - 52 - nact * aw, 24), 18, 0xffffff, 0);
	tw_text(cr, E.title, tw_r(52, 30, w - 52 - nact * aw, 20), 13, 0xa8b4c0, 0);
	if (!modal) {
		if (tw_ab_action(tw_id("cdone", 0), cr, 0, "ics-framework/ic_menu_save")) { edit_close(true); return; }
		if (tw_ab_action(tw_id("creset", 0), cr, 1, "ics-framework/ic_menu_revert")) E.reset_ask = true;
		if (tw_ab_action(tw_id("cadd", 0), cr, 2, "ics-framework/ic_menu_add")) E.add_open = true;
		if (tw_ab_action(tw_id("copac", 0), cr, 3, "ics-framework/ic_menu_preferences")) E.opac_open = true;
		if (E.sel >= 0 && tw_ab_action(tw_id("chide", 0), cr, 4, "ics-framework/ic_menu_close_clear_cancel")) { P[E.sel].vis = false; E.sel = -1; E.dirty = true; }
	}
	/* transparency: a small panel in the middle */
	if (E.opac_open) {
		double bw = fmin(420, w - 40), bh = 150, bx = (w - bw) / 2, by = (h - bh) / 2;
		tw_layer_push(tw_r(0, 0, w, h));
		tw_rect br = tw_r(bx, by, bw, bh);
		if (!tw_9(cr, "ics-framework/dialog_full_holo_dark", tw_r(bx - 12, by - 12, bw + 24, bh + 24))) { cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 0.95); tw_round_rect(cr, br, 4); cairo_fill(cr); }
		tw_text(cr, "Transparency", tw_r(bx + 20, by, bw - 40, 50), 18, 0x33b5e5, TW_MIDDLE);
		char t[20]; snprintf(t, sizeof t, "%d%%", (int)lround((1 - E.opacity) * 100));
		tw_text(cr, t, tw_r(bx + bw - 80, by, 60, 50), 16, 0xffffff, TW_MIDDLE | TW_RIGHT);
		double v = (1 - E.opacity) / 0.85;
		if (tw_slider(tw_id("opac", 0), cr, tw_r(bx + 20, by + 56, bw - 40, 40), &v)) { E.opacity = 1 - v * 0.85; E.dirty = true; }
		if (tw_button(tw_id("opok", 0), cr, tw_r(bx + bw - 140, by + bh - 50, 120, 42), "OK")) E.opac_open = false;
		tw_layer_pop();
	}
	/* hidden buttons: the list to bring one back */
	if (E.add_open) {
		const char *names[MAXC + 1]; int map[MAXC + 1], n = 0;
		for (int i = 0; i < cs->n; i++) if (!P[i].vis) { map[n] = i; names[n++] = cs->c[i].name; }
		if (n > 1) { map[n] = -1; names[n++] = "All of them"; }
		if (!n) { E.add_open = false; tw_toast("All the buttons are on the screen"); }
		else {
			int c = tw_dialog_list(cr, &E.add_open, "Add a button", names, n, -3);
			if (c >= 0 && map[c] < 0) { for (int i = 0; i < cs->n; i++) P[i].vis = true; E.sel = -1; E.dirty = true; }
			else if (c >= 0) { P[map[c]].vis = true; E.sel = map[c]; E.dirty = true; }
		}
	}
	if (E.reset_ask) {
		const char *b[] = { "Cancel", "Reset" };
		char m[200]; snprintf(m, sizeof m, "Put the %s buttons back where they were at the start?", L ? "landscape" : "portrait");
		if (tw_dialog(cr, &E.reset_ask, "Reset controls", m, b, 2) == 1) {
			for (int i = 0; i < cs->n; i++) { const float *d = L ? cs->c[i].l : cs->c[i].p; P[i] = (cpos){ d[0], d[1], d[2], !cs->c[i].hidden }; }
			E.sel = -1; E.dirty = true;
		}
	}
	if (E.quit_ask) {
		const char *b[] = { "Discard", "Save" };
		int c = tw_dialog(cr, &E.quit_ask, "Controls", "Save the changes?", b, 2);
		if (c == 0) { edit_close(false); return; } else if (c == 1) { edit_close(true); return; }
	}
}
