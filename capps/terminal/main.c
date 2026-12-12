/* TabWizDE Terminal — a shell in a window: libvterm (the terminal) + a pseudo-terminal, drawn with cairo/pango.
 *   goya-terminal [-e COMMAND ARGS...]     (also x-terminal-emulator for programs that want a terminal)
 * A row of extra keys (Esc, Tab, Ctrl, Alt, arrows...) sits above the keyboard; drag the text to see what scrolled
 * away; long press pastes. */
#define _GNU_SOURCE
#include "tw.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vterm.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static VTerm *vt; static VTermScreen *vs; static VTermState *vst;
static int pty = -1, rows = 24, cols = 80; static pid_t child;
static double fsize = 15, cw = 9, ch = 18, base_ascent;
static PangoFontDescription *font;
static char title[200] = "Terminal";
static VTermPos cursor; static bool cursor_on = true;
static bool ctrl_lock, alt_lock, show_keys = true;

/* the lines that scrolled away */
typedef struct { int n; VTermScreenCell *c; } sbline;
#define SB_MAX 1000
static sbline SB[SB_MAX]; static int sb_n, sb_head; static double sb_off;   /* rows scrolled back */
static int sb_push(int n, const VTermScreenCell *cells, void *u) {
	(void)u; sbline *l = &SB[(sb_head + sb_n) % SB_MAX];
	if (sb_n == SB_MAX) { l = &SB[sb_head]; sb_head = (sb_head + 1) % SB_MAX; free(l->c); } else sb_n++;
	l->n = n; l->c = malloc(n * sizeof *cells); memcpy(l->c, cells, n * sizeof *cells);
	return 1;
}
static int sb_pop(int n, VTermScreenCell *cells, void *u) {
	(void)u; if (!sb_n) return 0;
	sbline *l = &SB[(sb_head + sb_n - 1) % SB_MAX]; sb_n--;
	for (int i = 0; i < n; i++) { if (i < l->n) cells[i] = l->c[i]; else { memset(&cells[i], 0, sizeof cells[i]); cells[i].width = 1; cells[i].fg = l->n ? l->c[0].fg : cells[i].fg; cells[i].bg = l->n ? l->c[0].bg : cells[i].bg; } }
	free(l->c); l->c = NULL; return 1;
}
static int damage(VTermRect r, void *u) { (void)r; (void)u; tw_redraw(); return 1; }
static int movecursor(VTermPos p, VTermPos o, int vis, void *u) { (void)o; (void)u; cursor = p; cursor_on = vis; tw_redraw(); return 1; }
static int settermprop(VTermProp p, VTermValue *v, void *u) {
	(void)u;
	if (p == VTERM_PROP_TITLE) snprintf(title, sizeof title, "%.*s", (int)v->string.len, v->string.str);
	else if (p == VTERM_PROP_CURSORVISIBLE) cursor_on = v->boolean;
	tw_redraw(); return 1;
}
static int bell(void *u) { (void)u; return 1; }
static VTermScreenCallbacks CB = { .damage = damage, .movecursor = movecursor, .settermprop = settermprop, .bell = bell, .sb_pushline = sb_push, .sb_popline = sb_pop };

static void to_pty(const char *s, size_t len, void *u) {
	(void)u; while (len && pty >= 0) { ssize_t k = write(pty, s, len); if (k < 0) { if (errno == EINTR || errno == EAGAIN) { usleep(1000); continue; } break; } s += k; len -= k; }
}
static void from_pty(int fd, void *u) {
	(void)u; char b[8192]; ssize_t k = read(fd, b, sizeof b);
	if (k <= 0) { if (k < 0 && (errno == EAGAIN || errno == EINTR)) return; tw_unwatch_fd(fd); close(fd); pty = -1; exit(0); }   /* the shell ended: close */
	vterm_input_write(vt, b, k); vterm_screen_flush_damage(vs); sb_off = 0; tw_redraw();
}
static void set_size(int r, int c) {
	if (r < 2) r = 2;
	if (c < 10) c = 10;
	if (r == rows && c == cols) return;
	rows = r; cols = c; vterm_set_size(vt, rows, cols);
	struct winsize ws = { .ws_row = rows, .ws_col = cols }; if (pty >= 0) ioctl(pty, TIOCSWINSZ, &ws);
}
static void measure(void) {
	if (font) pango_font_description_free(font);
	font = pango_font_description_from_string("Monospace"); pango_font_description_set_absolute_size(font, fsize * PANGO_SCALE);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4); cairo_t *cr = cairo_create(s);
	PangoLayout *l = pango_cairo_create_layout(cr); pango_layout_set_font_description(l, font); pango_layout_set_text(l, "MMMMMMMMMM", -1);
	PangoRectangle lr; pango_layout_get_extents(l, NULL, &lr); cw = lr.width / 10.0 / PANGO_SCALE; ch = ceil(lr.height / (double)PANGO_SCALE);
	base_ascent = pango_layout_get_baseline(l) / (double)PANGO_SCALE;
	g_object_unref(l); cairo_destroy(cr); cairo_surface_destroy(s);
}

/* ------------------------------------------------------------------ keys */
static void send_key(VTermKey k) { VTermModifier m = (ctrl_lock ? VTERM_MOD_CTRL : 0) | (alt_lock ? VTERM_MOD_ALT : 0); vterm_keyboard_key(vt, k, m); ctrl_lock = alt_lock = false; }
static void send_char(uint32_t c) {
	VTermModifier m = (ctrl_lock ? VTERM_MOD_CTRL : 0) | (alt_lock ? VTERM_MOD_ALT : 0);
	vterm_keyboard_unichar(vt, c, m); ctrl_lock = alt_lock = false;
}
static uint32_t utf8_next(const char **p) {
	const unsigned char *s = (const unsigned char *)*p; uint32_t c = *s; int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
	if (n > 1) { c &= 0x3f >> (n - 1); for (int i = 1; i < n && s[i]; i++) c = c << 6 | (s[i] & 0x3f); }
	*p += n; return c;
}
static void keys(void) {
	tw_key k;
	while (tw_next_key(&k)) {
		VTermModifier m = (k.mods & TW_MOD_CTRL ? VTERM_MOD_CTRL : 0) | (k.mods & TW_MOD_ALT ? VTERM_MOD_ALT : 0) | (k.mods & TW_MOD_SHIFT ? VTERM_MOD_SHIFT : 0);
		if (ctrl_lock) m |= VTERM_MOD_CTRL;
		if (alt_lock) m |= VTERM_MOD_ALT;
		if ((k.mods & TW_MOD_CTRL) && (k.mods & TW_MOD_SHIFT) && k.sym == XKB_KEY_V) { k.sym = 0; continue; }   /* paste: handled below */
		VTermKey vk = VTERM_KEY_NONE;
		switch (k.sym) {
		case XKB_KEY_Return: case XKB_KEY_KP_Enter: vk = VTERM_KEY_ENTER; break;
		case XKB_KEY_BackSpace: vk = VTERM_KEY_BACKSPACE; break;
		case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: vk = VTERM_KEY_TAB; break;
		case XKB_KEY_Escape: vk = VTERM_KEY_ESCAPE; break;
		case XKB_KEY_Up: vk = VTERM_KEY_UP; break; case XKB_KEY_Down: vk = VTERM_KEY_DOWN; break;
		case XKB_KEY_Left: vk = VTERM_KEY_LEFT; break; case XKB_KEY_Right: vk = VTERM_KEY_RIGHT; break;
		case XKB_KEY_Home: vk = VTERM_KEY_HOME; break; case XKB_KEY_End: vk = VTERM_KEY_END; break;
		case XKB_KEY_Page_Up: vk = VTERM_KEY_PAGEUP; break; case XKB_KEY_Page_Down: vk = VTERM_KEY_PAGEDOWN; break;
		case XKB_KEY_Insert: vk = VTERM_KEY_INS; break; case XKB_KEY_Delete: vk = VTERM_KEY_DEL; break;
		default: if (k.sym >= XKB_KEY_F1 && k.sym <= XKB_KEY_F12) vk = VTERM_KEY_FUNCTION(k.sym - XKB_KEY_F1 + 1);
		}
		if (vk != VTERM_KEY_NONE) { vterm_keyboard_key(vt, vk, m); ctrl_lock = alt_lock = false; continue; }
		if (m & VTERM_MOD_CTRL && k.sym >= 0x20 && k.sym < 0x7f) { vterm_keyboard_unichar(vt, k.sym, m & ~VTERM_MOD_SHIFT); ctrl_lock = alt_lock = false; continue; }
		if (k.text[0]) {
			for (const char *p = k.text; *p; ) { uint32_t c = utf8_next(&p); if (c >= 0x20 || c == 9 || c == 13) vterm_keyboard_unichar(vt, c == 13 ? '\r' : c, m & ~VTERM_MOD_SHIFT); }
			ctrl_lock = alt_lock = false;
		}
	}
}
static void paste_cb(const char *t, void *u) {
	(void)u; if (!t) return;
	vterm_keyboard_start_paste(vt);
	for (const char *p = t; *p; ) { uint32_t c = utf8_next(&p); vterm_keyboard_unichar(vt, c == '\n' ? '\r' : c, 0); }
	vterm_keyboard_end_paste(vt);
}

/* ------------------------------------------------------------------ drawing */
static uint32_t rgb(VTermColor c) { vterm_screen_convert_color_to_rgb(vs, &c); return (uint32_t)c.rgb.red << 16 | c.rgb.green << 8 | c.rgb.blue; }
static void put_u8(char *u, int *ul, uint32_t cp) {
	if (cp < 0x80) u[(*ul)++] = cp; else if (cp < 0x800) { u[(*ul)++] = 0xc0 | cp >> 6; u[(*ul)++] = 0x80 | (cp & 63); }
	else if (cp < 0x10000) { u[(*ul)++] = 0xe0 | cp >> 12; u[(*ul)++] = 0x80 | ((cp >> 6) & 63); u[(*ul)++] = 0x80 | (cp & 63); }
	else { u[(*ul)++] = 0xf0 | cp >> 18; u[(*ul)++] = 0x80 | ((cp >> 12) & 63); u[(*ul)++] = 0x80 | ((cp >> 6) & 63); u[(*ul)++] = 0x80 | (cp & 63); }
}
static bool same_look(const VTermScreenCell *a, const VTermScreenCell *b) {
	return a->attrs.bold == b->attrs.bold && a->attrs.italic == b->attrs.italic && a->attrs.underline == b->attrs.underline &&
		a->attrs.reverse == b->attrs.reverse && vterm_color_is_equal(&a->fg, &b->fg) && vterm_color_is_equal(&a->bg, &b->bg);
}
static void show(cairo_t *cr, PangoLayout *pl, const VTermScreenCell *look, const char *t, int len, double x, double y, int ncells) {
	VTermColor fg = look->attrs.reverse ? look->bg : look->fg; uint32_t col = rgb(fg);
	PangoFontDescription *f = pango_font_description_copy(font);
	if (look->attrs.bold) pango_font_description_set_weight(f, PANGO_WEIGHT_BOLD);
	if (look->attrs.italic) pango_font_description_set_style(f, PANGO_STYLE_ITALIC);
	pango_layout_set_font_description(pl, f); pango_layout_set_text(pl, t, len); pango_font_description_free(f);
	cairo_set_source_rgb(cr, (col >> 16) / 255.0, ((col >> 8) & 255) / 255.0, (col & 255) / 255.0);
	cairo_move_to(cr, x, y); pango_cairo_show_layout(cr, pl);
	if (look->attrs.underline) { cairo_rectangle(cr, x, y + ch - 2, ncells * cw, 1); cairo_fill(cr); }
}
static void draw_cells(cairo_t *cr, PangoLayout *pl, double x0, double y, const VTermScreenCell *cells, int n) {
	/* backgrounds, then the text: ASCII in runs of the same look, wide and other characters one cell at a time */
	for (int c = 0; c < n; c++) {
		const VTermScreenCell *e = &cells[c]; VTermColor bg = e->attrs.reverse ? e->fg : e->bg;
		if (!VTERM_COLOR_IS_DEFAULT_BG(&bg) || e->attrs.reverse) tw_fill_rect(cr, tw_r(x0 + c * cw, y, cw * (e->width > 1 ? 2 : 1) + 0.5, ch), rgb(bg));
	}
	char run[4096]; int rl = 0, start = 0; const VTermScreenCell *ra = NULL;
	for (int c = 0; c <= n; c++) {
		const VTermScreenCell *e = c < n ? &cells[c] : NULL;
		bool cont = e && c && cells[c - 1].width > 1, special = e && !cont && (e->width > 1 || e->chars[0] >= 0x80);
		if (rl && (!e || cont || special || !same_look(e, ra))) { show(cr, pl, ra, run, rl, x0 + start * cw, y, c - start); rl = 0; }
		if (!e) break;
		if (cont) continue;
		if (special) { char u[32]; int ul = 0; for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && e->chars[i] && ul < 24; i++) put_u8(u, &ul, e->chars[i]); show(cr, pl, e, u, ul, x0 + c * cw, y, e->width); continue; }
		if (!rl) { start = c; ra = e; }
		if (rl < (int)sizeof run - 2) run[rl++] = e->chars[0] ? e->chars[0] : ' ';
	}
}
static void extra_keys(cairo_t *cr, tw_rect r) {
	static const char *L[] = { "Esc", "Tab", "Ctrl", "Alt", "←", "↓", "↑", "→", "Home", "End", "PgUp", "PgDn", "|", "~", "/", "-" };
	int n = sizeof L / sizeof L[0], per = r.w < 700 ? 8 : 16; double kw = r.w / per, kh = r.h / (n / per);
	tw_fill_rect(cr, r, 0x202326);
	for (int i = 0; i < n; i++) {
		tw_rect k = tw_r(r.x + (i % per) * kw + 2, r.y + (i / per) * kh + 3, kw - 4, kh - 6); int id = tw_id("xk", i);
		bool on = (i == 2 && ctrl_lock) || (i == 3 && alt_lock), held = tw_held(id, k);
		tw_fill_rect(cr, k, on ? 0x33b5e5 : held ? 0x4a5056 : 0x33383d);
		tw_text(cr, L[i], k, 14, 0xffffff, TW_CENTER | TW_MIDDLE);
		if (tw_tap(id, k)) {
			switch (i) {
			case 0: send_key(VTERM_KEY_ESCAPE); break; case 1: send_key(VTERM_KEY_TAB); break;
			case 2: ctrl_lock = !ctrl_lock; break; case 3: alt_lock = !alt_lock; break;
			case 4: send_key(VTERM_KEY_LEFT); break; case 5: send_key(VTERM_KEY_DOWN); break; case 6: send_key(VTERM_KEY_UP); break; case 7: send_key(VTERM_KEY_RIGHT); break;
			case 8: send_key(VTERM_KEY_HOME); break; case 9: send_key(VTERM_KEY_END); break; case 10: send_key(VTERM_KEY_PAGEUP); break; case 11: send_key(VTERM_KEY_PAGEDOWN); break;
			default: send_char(L[i][0]);
			}
		}
	}
}
static bool menu_open;
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	keys();
	/* the action bar */
	tw_actionbar(cr, "ics-framework/sym_def_app_icon", title, false);
	if (tw_ab_overflow(tw_id("ovf", 0), cr)) menu_open = true;
	if (tw_ab_action(tw_id("kb", 0), cr, 1, "ics-framework/ic_menu_edit")) { show_keys = !show_keys; tw_keyboard_show(true); }
	double kh = show_keys ? (w < 700 ? 92 : 48) : 0;
	tw_rect tr = tw_r(0, TW_AB_H, w, h - TW_AB_H - kh);
	set_size((int)((tr.h - 8) / ch), (int)((tr.w - 8) / cw));
	tw_fill_rect(cr, tr, 0x000000);
	/* finger: drag shows the scrolled-away lines, a tap brings the keyboard, a long press pastes */
	double dy; int tid = tw_id("term", 0);
	if (tw_drag(tid, tr, NULL, &dy)) { sb_off = fmax(0, fmin(sb_n, sb_off + dy / ch)); tw_redraw(); }
	if (tw_tap(tid, tr)) tw_keyboard_show(true);
	if (tw_longpress(tid, tr)) tw_clip_get(paste_cb, NULL);
	cairo_save(cr); cairo_rectangle(cr, tr.x, tr.y, tr.w, tr.h); cairo_clip(cr);
	PangoLayout *pl = pango_cairo_create_layout(cr);
	int back = (int)sb_off; double x0 = tr.x + 4, y0 = tr.y + 4;
	VTermScreenCell *line = calloc(cols, sizeof *line);
	for (int r = 0; r < rows; r++) {
		int src = r - back; double y = y0 + r * ch;
		if (src < 0) {   /* a line from the scrollback */
			int k = sb_n + src; if (k < 0) continue; sbline *l = &SB[(sb_head + k) % SB_MAX];
			draw_cells(cr, pl, x0, y, l->c, l->n < cols ? l->n : cols); continue;
		}
		for (int c = 0; c < cols; c++) { VTermPos p = { src, c }; vterm_screen_get_cell(vs, p, &line[c]); }
		draw_cells(cr, pl, x0, y, line, cols);
	}
	free(line);
	if (cursor_on && !back) {   /* the cursor: a light block */
		cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.7); cairo_rectangle(cr, x0 + cursor.col * cw, y0 + cursor.row * ch, cw, ch); cairo_fill(cr);
	}
	if (back) { char t[40]; snprintf(t, sizeof t, "↑ %d", back); tw_text(cr, t, tw_r(tr.x + tr.w - 90, tr.y + 6, 80, 22), 13, 0x33b5e5, TW_RIGHT); }
	g_object_unref(pl); cairo_restore(cr);
	if (show_keys) extra_keys(cr, tw_r(0, h - kh, w, kh));
	static const char *mi[] = { "Paste", "Bigger text", "Smaller text", "New window" };
	int m = tw_menu(cr, &menu_open, w - 260, TW_AB_H, mi, 4);
	if (m == 0) tw_clip_get(paste_cb, NULL);
	else if (m == 1 || m == 2) { fsize = fmax(9, fmin(30, fsize + (m == 1 ? 1 : -1))); measure(); char t[16]; snprintf(t, sizeof t, "%.0f", fsize); tw_cfg_set("term_font", t); }
	else if (m == 3) tw_spawn("goya-terminal");
	tw_toast_draw(cr);
}
static bool on_close(void) { if (child > 0) kill(-child, SIGHUP); return true; }
int main(int argc, char **argv) {
	char **cmd = NULL;
	for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-e") && i + 1 < argc) { cmd = argv + i + 1; break; }
	if (!tw_init(argc, argv, "goya-terminal", "Terminal")) return 1;
	fsize = atof(tw_cfg("term_font", "15")); if (fsize < 9) fsize = 15;
	measure();
	vt = vterm_new(rows, cols); vterm_set_utf8(vt, 1);
	vs = vterm_obtain_screen(vt); vst = vterm_obtain_state(vt);
	vterm_screen_set_callbacks(vs, &CB, NULL); vterm_screen_enable_altscreen(vs, 1);
	vterm_output_set_callback(vt, to_pty, NULL);
	VTermColor fg, bg; vterm_color_rgb(&fg, 0xe8, 0xe8, 0xe8); vterm_color_rgb(&bg, 0, 0, 0); vterm_state_set_default_colors(vst, &fg, &bg);
	vterm_screen_reset(vs, 1);
	struct winsize ws = { .ws_row = rows, .ws_col = cols };
	child = forkpty(&pty, NULL, NULL, &ws);
	if (child == 0) {
		setenv("TERM", "xterm-256color", 1); setenv("COLORTERM", "truecolor", 1);
		if (cmd) { execvp(cmd[0], cmd); fprintf(stderr, "%s: %s\n", cmd[0], strerror(errno)); sleep(3); _exit(127); }
		const char *sh = getenv("SHELL"); if (!sh || !*sh) sh = "/bin/bash";
		const char *home = getenv("HOME"); if (home && chdir(home)) {}
		execl(sh, sh, "-l", (char *)NULL); execl("/bin/sh", "sh", "-l", (char *)NULL); _exit(127);
	}
	if (child < 0) { perror("forkpty"); return 1; }
	fcntl(pty, F_SETFL, O_NONBLOCK);
	tw_watch_fd(pty, from_pty, NULL);
	tw_on_close(on_close);
	tw_keyboard_show(true);
	tw_run(frame);
	on_close();
	return 0;
}
