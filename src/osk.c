/* On-screen keyboard for apps: the P3110 Samsung keyboard drawn by the compositor (kbd.c), the same one the lock
 * screen shows. It comes up when an app focuses a text field (text-input-v3) and types through text-input-v3 when the
 * app supports it, otherwise as key presses on the compositor's own keyboard (keymap us + ara). No extra process and
 * no extra RAM, unlike squeekboard (still usable with osk=squeekboard in desktop.conf). */
#include "goya.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <stddef.h>
#include <unistd.h>
#include <time.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>

static struct {
	struct kb k;
	bool vis, want;
	double slide;                        /* 0 hidden .. 1 fully up */
	struct wlr_scene_buffer *buf, *pv;   /* keyboard, key preview bubble */
	struct wl_event_source *hide_t, *hold_t, *rep_t;
	double dx, dy, mx; bool moved, held; double shift_t, space_t;
	int purpose, hint;
} O;

bool osk_native(void) { return strcmp(cfg_get("osk", "samsung"), "squeekboard") != 0; }
bool osk_visible(void) { return O.vis; }
static double KH(void) { O.k.extra = cfg_get("kb_pckeys", "0")[0] == '1'; return kb_height() + kb_extra_h(&O.k); }
double osk_height(void) { return O.vis ? KH() : 0; }

static struct wlr_scene_buffer *put(struct wlr_scene_buffer *sb, cairo_surface_t *cs) {
	struct wlr_buffer *b = cbuf_from_surface(cs);
	if (!sb) sb = wlr_scene_buffer_create(G.t_ltop, b); else wlr_scene_buffer_set_buffer(sb, b);
	wlr_buffer_drop(b);
	return sb;
}

static double top_y(void) { return G.H - BAR_H - KH() * O.slide; }

static void draw(void) {
	if (!O.vis && O.slide <= 0) { if (O.buf) wlr_scene_node_set_enabled(&O.buf->node, false); return; }
	double h = KH();
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, G.W, (int)ceil(h));
	cairo_t *cr = cairo_create(cs);
	kb_draw(cr, &O.k, 0, G.W);
	cairo_destroy(cr);
	O.buf = put(O.buf, cs); cairo_surface_destroy(cs);
	wlr_scene_node_set_enabled(&O.buf->node, true);
	wlr_scene_node_raise_to_top(&O.buf->node);
	wlr_scene_node_set_position(&O.buf->node, 0, (int)round(top_y()));
	schedule_frame();
}

/* Samsung "Character preview": the pressed letter in a bubble above the key */
static void preview(int i) {
	if (i < 0 || cfg_get("kb_preview", "1")[0] == '0' || (O.k.k[i].code != 0 && O.k.k[i].code != KB_PAGE) || !O.k.k[i].t) {
		if (O.pv) wlr_scene_node_set_enabled(&O.pv->node, false);
		return;
	}
	struct kb_key *e = &O.k.k[i];
	double s = fmin(G.W, G.H) / 600.0, w = fmax(e->w * 1.05, 70 * s), h = 96 * s;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)w, (int)h);
	cairo_t *cr = cairo_create(cs);
	bool dk = O.k.style && O.k.dark;
	if (O.k.style) {   /* GNOME / Plasma: a plain rounded bubble in the key colour */
		double r = O.k.style == 1 ? 10 : 5, bw = w - 4, bh = h * 0.8;
		cairo_new_sub_path(cr);
		cairo_arc(cr, 2 + bw - r, 2 + r, r, -M_PI / 2, 0); cairo_arc(cr, 2 + bw - r, bh - r, r, 0, M_PI / 2);
		cairo_arc(cr, 2 + r, bh - r, r, M_PI / 2, M_PI); cairo_arc(cr, 2 + r, 2 + r, r, M_PI, 1.5 * M_PI); cairo_close_path(cr);
		if (dk) cairo_set_source_rgb(cr, O.k.style == 1 ? 0.33 : 0.23, O.k.style == 1 ? 0.33 : 0.25, O.k.style == 1 ? 0.35 : 0.27); else cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill_preserve(cr); cairo_set_source_rgba(cr, 0, 0, 0, 0.18); cairo_set_line_width(cr, 1); cairo_stroke(cr);
	} else if (!tw_9(cr, "ics-samsungime/preview_qwerty_key_bg_normal", 0, 0, w, h)) {
		cairo_set_source_rgb(cr, 0.95, 0.95, 0.96); cairo_rectangle(cr, 0, 0, w, h * 0.8); cairo_fill(cr);
	}
	char b[16]; const char *t = kb_text(&O.k, i, b, sizeof b); if (!t) t = e->t;
	if (dk) cairo_set_source_rgb(cr, 1, 1, 1); else cairo_set_source_rgb(cr, 0.15, 0.15, 0.17);
	cairo_select_font_face(cr, O.k.style == 1 ? "Cantarell" : O.k.style == 2 ? "Noto Sans" : "Roboto", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, (strlen(t) > 2 && (unsigned char)t[0] < 0x80 ? 30 : 46) * s);
	cairo_text_extents_t te; cairo_text_extents(cr, t, &te);
	cairo_move_to(cr, w / 2 - te.width / 2 - te.x_bearing, h * 0.42 - te.height / 2 - te.y_bearing); cairo_show_text(cr, t);
	cairo_destroy(cr);
	O.pv = put(O.pv, cs); cairo_surface_destroy(cs);
	wlr_scene_node_set_enabled(&O.pv->node, true); wlr_scene_node_raise_to_top(&O.pv->node);
	double px = e->x + e->w / 2 - w / 2; if (px < 0) px = 0; if (px + w > G.W) px = G.W - w;
	wlr_scene_node_set_position(&O.pv->node, (int)px, (int)(top_y() + e->y + 6 * s - h));
}

static void arrange(void) { layers_arrange(); }

static void slide_step(void *d) { draw(); }
void osk_show(bool on) {
	if (on && (!osk_native() || lock_active())) on = false;
	if (on == O.vis) return;
	O.vis = on;
	if (on) { O.k.down = -1; O.k.sym = false; O.k.page = 0; O.slide = 0; draw(); tween(&O.slide, 1, 150, slide_step, NULL); }
	else { preview(-1); tween(&O.slide, 0, 120, slide_step, NULL); }
	arrange();
	ui_bar_redraw();        /* back arrow turns into the hide arrow, keyboard icon in the bar */
}
void osk_relayout(void) { if (O.vis || O.slide > 0) draw(); }
void osk_frame(void) { if (O.vis || O.slide > 0) { if (O.buf) wlr_scene_node_set_position(&O.buf->node, 0, (int)round(top_y())); if (!O.vis && O.slide <= 0.001 && O.buf) wlr_scene_node_set_enabled(&O.buf->node, false); } }

static int hide_later(void *d) { if (!O.want) osk_show(false); return 0; }
/* alpha5: the keyboard takes the look of the apps (Settings, the setup and the lock screen keep the Samsung one) */
static void look_ask(char *out, size_t n) {   /* the same answer the apps get from tabwiz-lookd */
	out[0] = 0;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return;
	struct sockaddr_un a = { .sun_family = AF_UNIX }; char nm[64]; int l = snprintf(nm, sizeof nm, "tabwiz-look-%u", (unsigned)getuid());
	memcpy(a.sun_path + 1, nm, l);
	struct timeval tv = { 0, 60000 }; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(fd, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + l) == 0) { ssize_t k = read(fd, out, n - 1); out[k > 0 ? k : 0] = 0; out[strcspn(out, "\n")] = 0; }
	close(fd);
}
static bool sched_dark(void) {
	const char *m = cfg_get("dark_mode", "off");
	if (!strcmp(m, "on")) return true;
	if (strcmp(m, "schedule")) return false;
	int from = atoi(cfg_get("dark_from", "20")), to = atoi(cfg_get("dark_to", "7"));
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); int h = tm.tm_hour;
	return from == to ? true : from < to ? (h >= from && h < to) : (h >= from || h < to);
}
static void osk_look(void) {
	const char *id = NULL;
	struct wlr_surface *fs = G.seat->keyboard_state.focused_surface;
	struct wlr_xdg_surface *xs = fs ? wlr_xdg_surface_try_from_wlr_surface(fs) : NULL;
	if (xs && xs->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL && xs->toplevel) id = xs->toplevel->app_id;
	char look[32]; look_ask(look, sizeof look);
	if (!look[0]) snprintf(look, sizeof look, "%s", cfg_get("apps_look_inside", "touchwiz"));
	bool keep = G.setup || (id && (!strcmp(id, "goya-settings") || !strcmp(id, "goya-setup")));
	int st = keep || !strcmp(look, "touchwiz") ? 0 : !strncmp(look, "plasma", 6) ? 2 : 1;
	bool dk = strstr(look, "-dark") ? true : strstr(look, "-light") ? false : sched_dark();
	O.k.style = st; O.k.dark = dk;
}
void osk_text_input(bool enabled, int purpose, int hint) {
	if (!osk_native()) return;
	if (!O.hide_t) O.hide_t = wl_event_loop_add_timer(G.loop, hide_later, NULL);
	O.want = enabled;
	if (enabled) {
		O.purpose = purpose; O.hint = hint;
		int mode = purpose == 5 ? 1 : purpose == 6 ? 2 : 0;           /* text-input-v3 purposes: 5 url, 6 email */
		int enter = purpose == 5 ? 1 : (hint & 0x200) ? 3 : 0;        /* hint 0x200 = multiline */
		bool redraw = mode != O.k.mode || enter != O.k.enter;
		O.k.mode = mode; O.k.enter = enter;
		/* auto capitalisation at the start of a sentence-type field */
		if (!O.vis) O.k.shift = (hint & 0x4) && cfg_get("kb_autocap", "1")[0] != '0';   /* 0x4 auto_capitalization */
		int st = O.k.style; bool dk = O.k.dark; osk_look(); redraw |= st != O.k.style || dk != O.k.dark;
		if (!O.vis) osk_show(true); else if (redraw) draw();
	} else wl_event_source_timer_update(O.hide_t, 180);    /* focus moving between two fields: no flicker */
}

/* ------------------------------------------------------------------ typing */
static void key_mods(uint32_t mods, uint32_t group) {
	wlr_keyboard_notify_modifiers(&G.vkbd, mods, 0, 0, group);
	/* the seat only tells the app about modifiers of its current keyboard: say it now (Ctrl+C, Ctrl+Shift+V ...) */
	if (wlr_seat_get_keyboard(G.seat) == &G.vkbd) wlr_seat_keyboard_notify_modifiers(G.seat, &G.vkbd.modifiers);
}
/* find the key that gives this character in our keymap (us + ara), with shift level and layout */
static bool find_key(uint32_t cp, xkb_keycode_t *kc, int *lvl, int *lay) {
	struct xkb_keymap *km = G.vkbd.keymap; if (!km) return false;
	xkb_keysym_t want = xkb_utf32_to_keysym(cp);
	if (cp == '\n') want = XKB_KEY_Return;
	xkb_keycode_t mn = xkb_keymap_min_keycode(km), mx = xkb_keymap_max_keycode(km);
	int nl = xkb_keymap_num_layouts(km);
	for (int L = 0; L < nl; L++)
		for (xkb_keycode_t c = mn; c <= mx && c < 140; c++)
			for (int v = 0; v < 2; v++) {
				const xkb_keysym_t *syms; int n = xkb_keymap_key_get_syms_by_level(km, c, L, v, &syms);
				if (n == 1 && syms[0] == want) { *kc = c; *lvl = v; *lay = L; return true; }
			}
	return false;
}
static uint32_t utf8_next(const char **p) {
	const unsigned char *s = (const unsigned char *)*p; uint32_t c = *s;
	int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
	if (n > 1) { c &= 0x3f >> (n - 1); for (int i = 1; i < n && s[i]; i++) c = (c << 6) | (s[i] & 0x3f); }
	*p += n; return c;
}
static void type_keys(const char *t) {
	struct wlr_keyboard *prev = wlr_seat_get_keyboard(G.seat);
	wlr_seat_set_keyboard(G.seat, &G.vkbd);
	xkb_mod_index_t sh = xkb_keymap_mod_get_index(G.vkbd.keymap, XKB_MOD_NAME_SHIFT);
	uint32_t tm = (uint32_t)now_ms();
	for (const char *p = t; *p;) {
		uint32_t cp = utf8_next(&p); xkb_keycode_t kc; int lvl, lay;
		if (!find_key(cp, &kc, &lvl, &lay)) continue;
		key_mods(lvl ? (1u << sh) : 0, lay);
		wlr_seat_keyboard_notify_key(G.seat, tm++, kc - 8, WL_KEYBOARD_KEY_STATE_PRESSED);
		wlr_seat_keyboard_notify_key(G.seat, tm++, kc - 8, WL_KEYBOARD_KEY_STATE_RELEASED);
	}
	key_mods(0, 0);
	if (prev && prev != &G.vkbd) wlr_seat_set_keyboard(G.seat, prev);
}
static void type_text(const char *t) {
	if (text_input_commit(t)) return;
	type_keys(t);
}
static void paste(void) {
	struct wlr_keyboard *prev = wlr_seat_get_keyboard(G.seat);
	wlr_seat_set_keyboard(G.seat, &G.vkbd);
	xkb_mod_index_t ct = xkb_keymap_mod_get_index(G.vkbd.keymap, XKB_MOD_NAME_CTRL);
	uint32_t tm = (uint32_t)now_ms();
	key_mods(1u << ct, 0);
	wlr_seat_keyboard_notify_key(G.seat, tm, KEY_V, WL_KEYBOARD_KEY_STATE_PRESSED);
	wlr_seat_keyboard_notify_key(G.seat, tm + 1, KEY_V, WL_KEYBOARD_KEY_STATE_RELEASED);
	key_mods(0, 0);
	if (prev && prev != &G.vkbd) wlr_seat_set_keyboard(G.seat, prev);
}

/* a key with the latched PC modifiers (Ctrl / Alt / Shift of the PC keys row), then the latches go off */
static void send_combo(xkb_keycode_t kc, int lay, bool shift) {
	struct wlr_keyboard *prev = wlr_seat_get_keyboard(G.seat);
	wlr_seat_set_keyboard(G.seat, &G.vkbd);
	struct xkb_keymap *km = G.vkbd.keymap; uint32_t m = 0;
	if (O.k.ctrl) m |= 1u << xkb_keymap_mod_get_index(km, XKB_MOD_NAME_CTRL);
	if (O.k.alt) m |= 1u << xkb_keymap_mod_get_index(km, XKB_MOD_NAME_ALT);
	if (O.k.mshift || shift) m |= 1u << xkb_keymap_mod_get_index(km, XKB_MOD_NAME_SHIFT);
	uint32_t tm = (uint32_t)now_ms();
	key_mods(m, lay);
	wlr_seat_keyboard_notify_key(G.seat, tm, kc - 8, WL_KEYBOARD_KEY_STATE_PRESSED);
	wlr_seat_keyboard_notify_key(G.seat, tm + 1, kc - 8, WL_KEYBOARD_KEY_STATE_RELEASED);
	key_mods(0, 0);
	if (prev && prev != &G.vkbd) wlr_seat_set_keyboard(G.seat, prev);
	O.k.ctrl = O.k.alt = O.k.mshift = false;
}
static bool mods_latched(void) { return O.k.ctrl || O.k.alt || O.k.mshift; }

static int repeat(void *d) {
	if (O.k.down < 0 || O.k.k[O.k.down].code != KB_DEL) return 0;
	send_key(KEY_BACKSPACE); O.held = true;
	wl_event_source_timer_update(O.rep_t, 60);
	return 0;
}
static int hold(void *d) {      /* long press: the small character of the key (", -" / ". '") */
	int i = O.k.down;
	if (i < 0 || O.moved) return 0;
	struct kb_key *e = &O.k.k[i];
	if (e->hint) { type_text(e->hint); sound_play("key"); O.held = true; O.k.down = -1; preview(-1); draw(); }
	else if (e->code == KB_SET) { O.held = true; O.k.down = -1; draw(); spawn("goya-settings samsung-keyboard"); }
	return 0;
}

bool osk_touch_down(double x, double y) {
	if (!O.vis) return false;
	double ty = top_y();
	if (y < ty || y >= G.H - BAR_H) return false;
	int i = kb_hit(&O.k, x, y - ty);
	O.k.down = i; O.dx = x; O.dy = y; O.mx = x; O.moved = false; O.held = false;
	if (i >= 0) {
		int c = O.k.k[i].code;
		if (cfg_get("kb_sound", "1")[0] != '0') sound_play(c == KB_DEL ? "key_delete" : c == KB_ENTER ? "key_return" : c == ' ' ? "key_space" : "key");
		if (!O.hold_t) O.hold_t = wl_event_loop_add_timer(G.loop, hold, NULL);
		if (!O.rep_t) O.rep_t = wl_event_loop_add_timer(G.loop, repeat, NULL);
		wl_event_source_timer_update(O.hold_t, 500);
		if (c == KB_DEL) wl_event_source_timer_update(O.rep_t, 450);
		preview(i);
	}
	draw();
	return true;
}
void osk_touch_motion(double x, double y) {
	if (O.k.down < 0) return;
	O.mx = x;
	struct kb_key *e = &O.k.k[O.k.down];
	if (fabs(x - O.dx) > 20 || fabs(y - O.dy) > 20) O.moved = true;
	if (e->code == ' ') return;            /* space: swipe to change language */
	double ty = top_y();
	int i = kb_hit(&O.k, x, y - ty);
	if (i != O.k.down && i >= 0 && O.k.k[i].code == 0) { O.k.down = i; O.moved = false; O.dx = x; O.dy = y; preview(i); draw(); wl_event_source_timer_update(O.hold_t, 500); }
}
void osk_touch_up(void) {
	int i = O.k.down; O.k.down = -1;
	if (O.hold_t) wl_event_source_timer_update(O.hold_t, 0);
	if (O.rep_t) wl_event_source_timer_update(O.rep_t, 0);
	preview(-1);
	if (i >= 0 && !O.held) {
		struct kb_key *e = &O.k.k[i]; char b[16];
		int langs[8]; int nl = kb_langs(langs, 8);
		if (e->code != ' ') O.space_t = 0;
		switch (e->code) {
		case KB_SHIFT:
			if (O.k.caps) { O.k.caps = false; O.k.shift = false; }
			else if (O.k.shift && now_ms() - O.shift_t < 450) { O.k.caps = true; O.k.shift = false; }
			else O.k.shift = !O.k.shift;
			O.shift_t = now_ms(); break;
		case KB_SYM: O.k.sym = !O.k.sym; O.k.page = 0; break;
		case KB_PAGE: O.k.page ^= 1; break;
		case KB_DEL: if (mods_latched()) send_combo(KEY_BACKSPACE + 8, 0, false); else send_key(KEY_BACKSPACE); break;
		case KB_ENTER: if (mods_latched()) { send_combo(KEY_ENTER + 8, 0, false); break; } send_key(KEY_ENTER); if (!(O.hint & 0x200) && O.purpose != 13) O.k.shift = false; break;
		case KB_SET: spawn("goya-settings samsung-keyboard"); break;
		case KB_CLIP: paste(); break;
		case KB_CTRL: O.k.ctrl = !O.k.ctrl; break;
		case KB_ALT: O.k.alt = !O.k.alt; break;
		case KB_MSHIFT: O.k.mshift = !O.k.mshift; break;
		case KB_FN: O.k.fnrow = !O.k.fnrow; break;
		case ' ':
			if (nl > 1 && fabs(O.mx - O.dx) > 60) { O.k.lang = (O.k.lang + (O.mx > O.dx ? 1 : nl - 1)) % nl; char v[16]; snprintf(v, sizeof v, "%d", O.k.lang); cfg_set("kb_lang", v); break; }
			if (cfg_get("kb_autopunct", "0")[0] == '1' && now_ms() - O.space_t < 900) {   /* Auto-punctuate: space twice = ". " */
				send_key(KEY_BACKSPACE); type_text(". "); O.space_t = 0;
				if (cfg_get("kb_autocap", "1")[0] != '0' && !O.k.sym) O.k.shift = true;
				break;
			}
			type_text(" "); O.space_t = now_ms(); break;
		default: {
			if (e->code >= KB_KEY) { send_combo(e->code - KB_KEY + 8, 0, false); break; }
			const char *t = kb_text(&O.k, i, b, sizeof b);
			if (t && mods_latched()) {     /* Ctrl+C, Alt+F4 ...: the key of the letter (first layout: shortcuts are Latin) */
				const char *q = t; uint32_t cp = utf8_next(&q); xkb_keycode_t kc; int lvl, lay;
				if (cp >= 'A' && cp <= 'Z') cp += 32;
				if (find_key(cp, &kc, &lvl, &lay)) send_combo(kc, lay, lvl || (O.k.shift && !O.k.sym));
				else O.k.ctrl = O.k.alt = O.k.mshift = false;
				if (O.k.shift && !O.k.caps) O.k.shift = false;
				break;
			}
			if (t) { type_text(t); if (O.k.shift && !O.k.caps) O.k.shift = false; }
		}
		}
	}
	draw();
}

void osk_init(void) {
	O.k.down = -1; O.k.lang = atoi(cfg_get("kb_lang", "0"));
}
