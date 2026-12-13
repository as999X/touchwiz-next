#include "goya.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/input-event-codes.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_compositor.h>
#include <xkbcommon/xkbcommon.h>
#include <wlr/interfaces/wlr_keyboard.h>

struct kbd {
	struct wl_list link;
	struct wlr_keyboard *kb;
	bool gpio;                 /* the tablet's own buttons */
	bool virt;                 /* squeekboard etc. */
	struct wl_listener key, modifiers, destroy;
};
static struct wl_list kbds;
static struct wl_listener new_input, new_vkbd, req_cursor, req_sel, req_psel,
	c_motion, c_motion_abs, c_button, c_axis, c_frame, t_down, t_up, t_motion, t_frame, t_cancel;

static uint32_t msec(void) { return (uint32_t)now_ms(); }

/* ------------------------------------------------------------------ keyboards */
static const struct wlr_keyboard_impl vkbd_impl = { .name = "goya-keys" };

void send_key(uint32_t keycode) {
	struct wlr_keyboard *prev = wlr_seat_get_keyboard(G.seat);
	wlr_seat_set_keyboard(G.seat, &G.vkbd);
	uint32_t t = msec();
	wlr_seat_keyboard_notify_key(G.seat, t, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
	wlr_seat_keyboard_notify_key(G.seat, t + 1, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
	if (prev && prev != &G.vkbd) wlr_seat_set_keyboard(G.seat, prev);
}

static void set_keymap(struct wlr_keyboard *kb) {
	struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = {
		.layout = cfg_get("xkb_layout", "us,ara"), .options = cfg_get("xkb_options", "grp:alt_shift_toggle") };
	struct xkb_keymap *km = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (!km) km = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
	wlr_keyboard_set_keymap(kb, km);
	xkb_keymap_unref(km); xkb_context_unref(ctx);
	wlr_keyboard_set_repeat_info(kb, 30, 500);
}

static void volume(const char *delta) {
	char cmd[128]; snprintf(cmd, sizeof cmd, "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %s", delta);
	run_cmd(cmd, NULL, NULL);
	sound_play("volume");
}

static struct wl_event_source *power_timer; static bool power_woke, power_long;
static int power_hold(void *d) { power_long = true; if (!G.blanked) ui_power_menu(); return 0; }   /* the lock screen and the setup too */
/* returns true when the key was a shell key */
static bool shell_key(struct kbd *k, uint32_t code, bool pressed) {
	uint32_t mods = wlr_keyboard_get_modifiers(k->kb);
	if ((code == KEY_BACK || code == KEY_ESC) && ui_power_open()) { if (pressed) ui_power_close(); return true; }   /* back closes Device options */
	if (lock_active() && code != KEY_POWER && code != KEY_VOLUMEUP && code != KEY_VOLUMEDOWN) {
		if (pressed && G.blanked && (code == KEY_HOMEPAGE || (code == KEY_HOME && k->gpio))) screen_blank(false);
		if (pressed && (code == KEY_BACK || code == KEY_ESC)) lock_back();
		else if (pressed && !G.blanked && k->kb->xkb_state) {     /* typing the password / PIN on a real keyboard */
			xkb_keysym_t sym = xkb_state_key_get_one_sym(k->kb->xkb_state, code + 8);
			char u[16] = ""; xkb_state_key_get_utf8(k->kb->xkb_state, code + 8, u, sizeof u);
			lock_key(sym, u);
		}
		return true;                              /* locked: keys do not reach the apps */
	}
	switch (code) {
	case KEY_POWER:
		/* short press: screen off / on; held 0.7 s: Device options */
		if (pressed) {
			if (G.blanked) { screen_blank(false); power_woke = true; return true; }
			power_woke = false; power_long = false;
			if (!power_timer) power_timer = wl_event_loop_add_timer(G.loop, power_hold, NULL);
			wl_event_source_timer_update(power_timer, 700);
		} else {
			if (power_timer) wl_event_source_timer_update(power_timer, 0);
			if (!power_woke && !power_long) screen_blank(true);
		}
		return true;
	case KEY_HOMEPAGE:
		if (pressed) { if (G.blanked) screen_blank(false); else if (!G.setup) ui_go_home(); }
		return true;
	case KEY_HOME:
		if (!k->gpio) return false;
		if (pressed) { if (G.blanked) screen_blank(false); else if (!G.setup) ui_go_home(); }
		return true;
	case KEY_MENU:
		if (!k->gpio) return false;
		if (pressed && !G.blanked) ui_go_recents();
		return true;
	case KEY_VOLUMEUP: if (pressed) { if (G.blanked || lock_active()) volume("5%+"); else ui_volume_key(1); } return true;
	case KEY_VOLUMEDOWN: if (pressed) { if (G.blanked || lock_active()) volume("5%-"); else ui_volume_key(-1); } return true;
	case KEY_LEFTMETA:
		if (pressed && !(mods & ~WLR_MODIFIER_LOGO) && !G.setup) ui_go_home();
		return true;
	case KEY_TAB:
		if ((mods & WLR_MODIFIER_LOGO) && pressed) { ui_go_recents(); return true; }
		return false;
	}
	if (G.blanked) return true;                   /* screen off: swallow everything else */
	return false;
}

static void kbd_key(struct wl_listener *l, void *d) {
	struct kbd *k = wl_container_of(l, k, key);
	struct wlr_keyboard_key_event *e = d;
	bool pressed = e->state == WL_KEYBOARD_KEY_STATE_PRESSED;
	idle_reset();
	if (!k->virt && shell_key(k, e->keycode, pressed)) return;
	wlr_seat_set_keyboard(G.seat, k->kb);
	wlr_seat_keyboard_notify_key(G.seat, e->time_msec, e->keycode, e->state);
}
static void kbd_mods(struct wl_listener *l, void *d) {
	struct kbd *k = wl_container_of(l, k, modifiers);
	wlr_seat_set_keyboard(G.seat, k->kb);
	wlr_seat_keyboard_notify_modifiers(G.seat, &k->kb->modifiers);
}
static void kbd_destroy(struct wl_listener *l, void *d) {
	struct kbd *k = wl_container_of(l, k, destroy);
	if (wlr_seat_get_keyboard(G.seat) == k->kb) wlr_seat_set_keyboard(G.seat, &G.vkbd);
	wl_list_remove(&k->key.link); wl_list_remove(&k->modifiers.link);
	wl_list_remove(&k->destroy.link); wl_list_remove(&k->link);
	free(k);
}
static void add_keyboard(struct wlr_keyboard *kb, bool virt) {
	struct kbd *k = calloc(1, sizeof *k);
	k->kb = kb; k->virt = virt;
	const char *n = kb->base.name ? kb->base.name : "";
	k->gpio = strstr(n, "gpio") || strstr(n, "Gpio") || strstr(n, "touchkey") || strstr(n, "sec_") ||
		strstr(n, "pm8") || strstr(n, "88pm") || strstr(n, "onkey");
	if (!virt) set_keymap(kb);
	k->key.notify = kbd_key; wl_signal_add(&kb->events.key, &k->key);
	k->modifiers.notify = kbd_mods; wl_signal_add(&kb->events.modifiers, &k->modifiers);
	k->destroy.notify = kbd_destroy; wl_signal_add(&kb->base.events.destroy, &k->destroy);
	wl_list_insert(&kbds, &k->link);
	wlr_log(WLR_INFO, "keyboard '%s'%s%s", n, k->gpio ? " (device buttons)" : "", virt ? " (virtual)" : "");
}

static void server_new_vkbd(struct wl_listener *l, void *d) {
	struct wlr_virtual_keyboard_v1 *vk = d;
	add_keyboard(&vk->keyboard, true);
}

/* ------------------------------------------------------------------ touch (and mouse emulating touch) */
enum owner { OWN_NONE, OWN_SHELL, OWN_OSK, OWN_CLIENT, OWN_EMU, OWN_EAT };
#define MAXT 16
static struct { int id; enum owner own; struct wlr_surface *s; double ox, oy, dx, dy, k; bool slop; } tp[MAXT];
static double last_k = 1;
/* touch slop (Android ViewConfiguration): a finger always shakes a little; until it has moved this far the app gets
 * no motion, so a tap stays a tap for buttons inside scrolling lists */
#define TOUCH_SLOP 14
static int emu_count;

static int tp_slot(int id, bool create) {
	for (int i = 0; i < MAXT; i++) if (tp[i].own != OWN_NONE && tp[i].id == id) return i;
	if (!create) return -1;
	for (int i = 0; i < MAXT; i++) if (tp[i].own == OWN_NONE) { tp[i].id = id; return i; }
	return -1;
}

/* the client surface at a layout point, and whether it belongs to a layer surface (keyboard) */
static struct wlr_surface *surface_at(double lx, double ly, double *sx, double *sy, bool *is_layer) {
	struct wlr_scene_node *n = wlr_scene_node_at(&G.scene->tree.node, lx, ly, sx, sy);
	if (!n || n->type != WLR_SCENE_NODE_BUFFER) return NULL;
	struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(n));
	if (!ss) return NULL;
	last_k = surface_lowk(ss->surface);   /* alpha5: an app at a lower resolution gets its own coordinates */
	if (last_k < 1) { *sx *= last_k; *sy *= last_k; }
	if (is_layer) {
		*is_layer = false;
		for (struct wlr_scene_tree *t = n->parent; t; t = t->node.parent)
			if (t == G.t_ltop || t == G.t_lover) { *is_layer = true; break; }
	}
	return ss->surface;
}

static void emu_pointer(struct wlr_surface *s, double sx, double sy, int phase, uint32_t t) {
	if (phase == 0) {
		wlr_seat_pointer_notify_enter(G.seat, s, sx, sy);
		wlr_seat_pointer_notify_motion(G.seat, t, sx, sy);
		wlr_seat_pointer_notify_button(G.seat, t, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
	} else if (phase == 1) {
		wlr_seat_pointer_notify_motion(G.seat, t, sx, sy);
	} else {
		wlr_seat_pointer_notify_button(G.seat, t, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
	}
	wlr_seat_pointer_notify_frame(G.seat);
}

static void focus_for_touch(struct wlr_surface *s) {
	struct wlr_surface *root = wlr_surface_get_root_surface(s);
	struct view *v;
	wl_list_for_each(v, &G.views, link)
		if (v->mapped && view_surface(v) == root) { if (G.seat->keyboard_state.focused_surface != root) view_focus(v); return; }
}

/* deliver a touch straight to whatever client surface is under (x, y) */
static void client_down(int slot, double x, double y, uint32_t t) {
	double sx, sy; bool layer;
	struct wlr_surface *s = surface_at(x, y, &sx, &sy, &layer);
	if (!s) { tp[slot].own = OWN_EAT; return; }
	tp[slot].k = last_k; tp[slot].s = s; tp[slot].ox = x - sx / last_k; tp[slot].oy = y - sy / last_k; tp[slot].dx = x; tp[slot].dy = y; tp[slot].slop = true;
	if (!layer) focus_for_touch(s);
	if (wlr_surface_accepts_touch(G.seat, s)) {
		tp[slot].own = OWN_CLIENT;
		wlr_seat_touch_notify_down(G.seat, s, t, tp[slot].id, sx, sy);
	} else if (emu_count == 0) {
		tp[slot].own = OWN_EMU; emu_count++;
		emu_pointer(s, sx, sy, 0, t);
	} else tp[slot].own = OWN_EAT;
}

void input_replay_tap(double x, double y) {
	int slot = tp_slot(1000, true);
	if (slot < 0) return;
	uint32_t t = msec();
	client_down(slot, x, y, t);
	if (tp[slot].own == OWN_CLIENT) { wlr_seat_touch_notify_frame(G.seat);
		wlr_seat_touch_notify_up(G.seat, t + 30, tp[slot].id); wlr_seat_touch_notify_frame(G.seat); }
	else if (tp[slot].own == OWN_EMU) { emu_pointer(NULL, 0, 0, 2, t + 30); emu_count--; }
	tp[slot].own = OWN_NONE;
}

void touch_down_at(int id, double x, double y, uint32_t t) {
	int slot = tp_slot(id, true);
	if (slot < 0) return;
	idle_reset();
	if (G.blanked) { tp[slot].own = OWN_EAT; return; }   /* the touch only wakes the screen */
	if (boot_active()) { tp[slot].own = OWN_EAT; return; }   /* the loading screen */
	/* touches on the on-screen keyboard (layer surfaces) go to it, except in the gesture strip */
	double sx, sy; bool layer = false;
	struct wlr_surface *s = surface_at(x, y, &sx, &sy, &layer);
	if (!lock_active() && !ui_overlay_open() && osk_touch_down(x, y)) { tp[slot].own = OWN_OSK; return; }   /* a shell panel over the keyboard gets its own taps */
	if (s && layer && y < G.H - BAR_H && !lock_active()) { client_down(slot, x, y, t); return; }
	if (ui_touch_down(id, x, y, t)) { tp[slot].own = OWN_SHELL; return; }
	client_down(slot, x, y, t);
}
void touch_motion_at(int id, double x, double y, uint32_t t) {
	int slot = tp_slot(id, false);
	if (slot < 0) return;
	switch (tp[slot].own) {
	case OWN_SHELL: ui_touch_motion(id, x, y, t); break;
	case OWN_OSK: osk_touch_motion(x, y); break;
	case OWN_CLIENT: case OWN_EMU:
		if (tp[slot].slop) { if (hypot(x - tp[slot].dx, y - tp[slot].dy) < TOUCH_SLOP) break; tp[slot].slop = false; }
		if (tp[slot].own == OWN_CLIENT) wlr_seat_touch_notify_motion(G.seat, t, id, (x - tp[slot].ox) * tp[slot].k, (y - tp[slot].oy) * tp[slot].k);
		else emu_pointer(tp[slot].s, (x - tp[slot].ox) * tp[slot].k, (y - tp[slot].oy) * tp[slot].k, 1, t);
		break;
	default: break;
	}
}
void touch_up_id(int id, uint32_t t) {
	int slot = tp_slot(id, false);
	if (slot < 0) return;
	switch (tp[slot].own) {
	case OWN_SHELL: ui_touch_up(id, t); break;
	case OWN_OSK: osk_touch_up(); break;
	case OWN_CLIENT: wlr_seat_touch_notify_up(G.seat, t, id); break;
	case OWN_EMU: emu_pointer(NULL, 0, 0, 2, t); emu_count--; break;
	default: break;
	}
	if (G.blanked && tp[slot].own == OWN_EAT) screen_blank(false);
	tp[slot].own = OWN_NONE;
}

/* panel-native touch coordinates -> logical coordinates (same maths as the output transform) */
static void touch_to_layout(struct wlr_touch *touch, double nx, double ny, double *lx, double *ly) {
	if (!G.output) { *lx = *ly = 0; return; }
	int bw = G.output->width, bh = G.output->height;
	struct wlr_box b = { nx * bw, ny * bh, 1, 1 };
	wlr_box_transform(&b, &b, G.output->transform, bw, bh);
	*lx = b.x; *ly = b.y;
}

static void on_t_down(struct wl_listener *l, void *d) {
	struct wlr_touch_down_event *e = d; double x, y;
	touch_to_layout(e->touch, e->x, e->y, &x, &y);
	touch_down_at(e->touch_id, x, y, e->time_msec);
}
static void on_t_motion(struct wl_listener *l, void *d) {
	struct wlr_touch_motion_event *e = d; double x, y;
	touch_to_layout(e->touch, e->x, e->y, &x, &y);
	touch_motion_at(e->touch_id, x, y, e->time_msec);
}
static void on_t_up(struct wl_listener *l, void *d) {
	struct wlr_touch_up_event *e = d;
	touch_up_id(e->touch_id, e->time_msec);
}
static void on_t_cancel(struct wl_listener *l, void *d) {
	struct wlr_touch_cancel_event *e = d;
	touch_up_id(e->touch_id, e->time_msec);
}
static void on_t_frame(struct wl_listener *l, void *d) { wlr_seat_touch_notify_frame(G.seat); }

/* ------------------------------------------------------------------ mouse */
static bool mouse_shell;   /* left button currently acts as a shell touch */
static bool mouse_osk;
static void pointer_moved(uint32_t t) {
	double x = G.cursor->x, y = G.cursor->y;
	idle_reset();
	if (mouse_shell) { ui_touch_motion(-1, x, y, t); return; }
	if (mouse_osk) { osk_touch_motion(x, y); return; }
	double sx, sy;
	struct wlr_surface *s = (G.mode == MODE_APP || true) ? surface_at(x, y, &sx, &sy, NULL) : NULL;
	if (s) { wlr_seat_pointer_notify_enter(G.seat, s, sx, sy); wlr_seat_pointer_notify_motion(G.seat, t, sx, sy); }
	else { wlr_seat_pointer_clear_focus(G.seat); wlr_cursor_set_xcursor(G.cursor, G.xcursor, "default"); }
}
static void on_c_motion(struct wl_listener *l, void *d) {
	struct wlr_pointer_motion_event *e = d;
	wlr_cursor_move(G.cursor, &e->pointer->base, e->delta_x, e->delta_y);
	pointer_moved(e->time_msec);
}
static void on_c_motion_abs(struct wl_listener *l, void *d) {
	struct wlr_pointer_motion_absolute_event *e = d;
	wlr_cursor_warp_absolute(G.cursor, &e->pointer->base, e->x, e->y);
	pointer_moved(e->time_msec);
}
static void on_c_button(struct wl_listener *l, void *d) {
	struct wlr_pointer_button_event *e = d;
	bool down = e->state == WL_POINTER_BUTTON_STATE_PRESSED;
	idle_reset();
	if (G.blanked) { if (!down) screen_blank(false); return; }
	if (e->button == BTN_LEFT) {
		if (down) {
			if (!lock_active() && !ui_overlay_open() && osk_touch_down(G.cursor->x, G.cursor->y)) { mouse_osk = true; return; }
			double sx, sy; bool layer = false;
			struct wlr_surface *s = surface_at(G.cursor->x, G.cursor->y, &sx, &sy, &layer);
			if ((lock_active() || !(s && layer)) && ui_touch_down(-1, G.cursor->x, G.cursor->y, e->time_msec)) { mouse_shell = true; return; }
			if (s && !layer) focus_for_touch(s);
		} else if (mouse_shell) { mouse_shell = false; ui_touch_up(-1, e->time_msec); return; }
		else if (mouse_osk) { mouse_osk = false; osk_touch_up(); return; }
	}
	if (e->button == BTN_RIGHT && down && G.mode != MODE_APP) return;
	wlr_seat_pointer_notify_button(G.seat, e->time_msec, e->button, e->state);
}
static void on_c_axis(struct wl_listener *l, void *d) {
	struct wlr_pointer_axis_event *e = d;
	wlr_seat_pointer_notify_axis(G.seat, e->time_msec, e->orientation, e->delta, e->delta_discrete,
		e->source, e->relative_direction);
}
static void on_c_frame(struct wl_listener *l, void *d) { wlr_seat_pointer_notify_frame(G.seat); }

/* ------------------------------------------------------------------ devices */
static bool has_touch;
static void update_caps(void) {
	uint32_t caps = WL_SEAT_CAPABILITY_KEYBOARD;
	if (G.has_pointer) caps |= WL_SEAT_CAPABILITY_POINTER;
	if (has_touch) caps |= WL_SEAT_CAPABILITY_TOUCH;
	wlr_seat_set_capabilities(G.seat, caps);
}
static void server_new_input(struct wl_listener *l, void *d) {
	struct wlr_input_device *dev = d;
	switch (dev->type) {
	case WLR_INPUT_DEVICE_KEYBOARD: add_keyboard(wlr_keyboard_from_input_device(dev), false); break;
	case WLR_INPUT_DEVICE_POINTER:
		wlr_cursor_attach_input_device(G.cursor, dev);
		if (!G.has_pointer) { G.has_pointer = true; wlr_cursor_set_xcursor(G.cursor, G.xcursor, "default"); }
		wlr_log(WLR_INFO, "pointer '%s'", dev->name);
		break;
	case WLR_INPUT_DEVICE_TOUCH:
		wlr_cursor_attach_input_device(G.cursor, dev);
		has_touch = true;
		wlr_log(WLR_INFO, "touch '%s'", dev->name);
		break;
	default: break;
	}
	update_caps();
}

static void on_req_cursor(struct wl_listener *l, void *d) {
	struct wlr_seat_pointer_request_set_cursor_event *e = d;
	if (G.has_pointer && G.seat->pointer_state.focused_client == e->seat_client)
		wlr_cursor_set_surface(G.cursor, e->surface, e->hotspot_x, e->hotspot_y);
}
static void on_req_sel(struct wl_listener *l, void *d) {
	struct wlr_seat_request_set_selection_event *e = d;
	wlr_seat_set_selection(G.seat, e->source, e->serial);
}
static void on_req_psel(struct wl_listener *l, void *d) {
	struct wlr_seat_request_set_primary_selection_event *e = d;
	wlr_seat_set_primary_selection(G.seat, e->source, e->serial);
}

/* test hook: GOYA_TEST_FIFO=/path; lines "d ID X Y", "m ID X Y", "u ID", "k KEYCODE" (logical coords) */
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
static char fifo_buf[4096]; static size_t fifo_len;
static int fifo_readable(int fd, uint32_t mask, void *data) {
	ssize_t n = read(fd, fifo_buf + fifo_len, sizeof fifo_buf - fifo_len - 1);
	if (n <= 0) return 0;
	fifo_len += n; fifo_buf[fifo_len] = 0;
	char *line = fifo_buf, *nl;
	while ((nl = strchr(line, '\n'))) {
		*nl = 0; int id; double x, y; unsigned code; uint32_t t = msec();
		if (sscanf(line, "d %d %lf %lf", &id, &x, &y) == 3) touch_down_at(id, x, y, t);
		else if (sscanf(line, "m %d %lf %lf", &id, &x, &y) == 3) touch_motion_at(id, x, y, t);
		else if (sscanf(line, "u %d", &id) == 1) touch_up_id(id, t);
		else if (!strncmp(line, "x ", 2)) ui_launch_cmd(line + 2);
		else if (sscanf(line, "k %u", &code) == 1) {
			struct kbd k = { .kb = &G.vkbd, .gpio = true };
			if (!shell_key(&k, code, true)) send_key(code);
			else if (code != KEY_POWER) shell_key(&k, code, false);
		} else if (sscanf(line, "K %u", &code) == 1) {    /* key held until "K" (release) */
			struct kbd k = { .kb = &G.vkbd, .gpio = true };
			shell_key(&k, code, false);
		}
		wlr_seat_touch_notify_frame(G.seat);
		line = nl + 1;
	}
	fifo_len -= line - fifo_buf; memmove(fifo_buf, line, fifo_len);
	return 0;
}

/* AllShare Play: the PC keyboard in the browser is a keyboard of its own */
static struct wlr_keyboard cast_kb; static bool cast_kb_ok;
struct wlr_keyboard *input_cast_keyboard(void) {
	if (!cast_kb_ok) { wlr_keyboard_init(&cast_kb, &vkbd_impl, "goya-cast-keys"); add_keyboard(&cast_kb, false); cast_kb_ok = true; }
	return &cast_kb;
}

#define LISTEN(sig, lst, fn) do { (lst).notify = fn; wl_signal_add(&(sig), &(lst)); } while (0)

void input_init(void) {
	wl_list_init(&kbds);
	wlr_keyboard_init(&G.vkbd, &vkbd_impl, "goya-keys");
	set_keymap(&G.vkbd);
	wlr_seat_set_keyboard(G.seat, &G.vkbd);
	G.cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(G.cursor, G.layout);
	G.xcursor = wlr_xcursor_manager_create(getenv("XCURSOR_THEME"), 24);
	LISTEN(G.backend->events.new_input, new_input, server_new_input);
	struct wlr_virtual_keyboard_manager_v1 *vm = wlr_virtual_keyboard_manager_v1_create(G.display);
	LISTEN(vm->events.new_virtual_keyboard, new_vkbd, server_new_vkbd);
	LISTEN(G.seat->events.request_set_cursor, req_cursor, on_req_cursor);
	LISTEN(G.seat->events.request_set_selection, req_sel, on_req_sel);
	LISTEN(G.seat->events.request_set_primary_selection, req_psel, on_req_psel);
	LISTEN(G.cursor->events.motion, c_motion, on_c_motion);
	LISTEN(G.cursor->events.motion_absolute, c_motion_abs, on_c_motion_abs);
	LISTEN(G.cursor->events.button, c_button, on_c_button);
	LISTEN(G.cursor->events.axis, c_axis, on_c_axis);
	LISTEN(G.cursor->events.frame, c_frame, on_c_frame);
	LISTEN(G.cursor->events.touch_down, t_down, on_t_down);
	LISTEN(G.cursor->events.touch_up, t_up, on_t_up);
	LISTEN(G.cursor->events.touch_motion, t_motion, on_t_motion);
	LISTEN(G.cursor->events.touch_frame, t_frame, on_t_frame);
	LISTEN(G.cursor->events.touch_cancel, t_cancel, on_t_cancel);
	const char *ff = getenv("GOYA_TEST_FIFO");
	if (ff) { int fd = open(ff, O_RDWR | O_NONBLOCK); if (fd >= 0) { wl_event_loop_add_fd(G.loop, fd, WL_EVENT_READABLE, fifo_readable, NULL); has_touch = true; } }
	update_caps();
}
