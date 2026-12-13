/* libtw: Wayland window, main loop, input (touch / mouse / keys / system keyboard), clipboard. */
#define _GNU_SOURCE
#include "tw.h"
#include "tw_priv.h"
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "xdg-shell-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"

struct tw_state T;

static struct {
	struct wl_display *dpy; struct wl_registry *reg;
	struct wl_compositor *comp; struct wl_shm *shm; struct xdg_wm_base *wm; struct wl_seat *seat;
	struct wl_pointer *ptr; struct wl_touch *touch; struct wl_keyboard *kbd;
	struct zwp_text_input_manager_v3 *tim; struct zwp_text_input_v3 *ti;
	struct wl_data_device_manager *ddm; struct wl_data_device *dd; struct wl_data_offer *sel_offer; bool sel_text;
	struct wl_surface *surf; struct xdg_surface *xs; struct xdg_toplevel *top;
	struct wl_callback *fcb;
	int w, h, pend_w, pend_h; bool configured, dirty, anim, running;
	struct buf { struct wl_buffer *b; void *data; int w, h; size_t size; bool busy; cairo_surface_t *cs; } bufs[2];
	void (*frame)(cairo_t *, int, int);
	bool (*on_close)(void); bool (*on_back)(void);
	uint32_t serial;
	/* keyboard */
	struct xkb_context *xctx; struct xkb_keymap *km; struct xkb_state *xst;
	int rep_rate, rep_delay; unsigned rep_timer; uint32_t rep_key;
	bool ti_enabled, ti_want;
	char *title, *app_id;
} W;

double tw_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
int tw_w(void) { return W.w; }
int tw_h(void) { return W.h; }
void tw_redraw(void) { W.dirty = true; }
void tw_animate(void) { W.anim = true; }
void tw_quit(void) { W.running = false; }
void tw_on_close(bool (*cb)(void)) { W.on_close = cb; }
void tw_on_back(bool (*cb)(void)) { W.on_back = cb; }
void tw_set_title(const char *t) { if (W.top) xdg_toplevel_set_title(W.top, t); }

/* ------------------------------------------------------------------ timers, fds, posts */
#define MAXT 64
static struct tmr { unsigned id; double due; int ms; bool rep; void (*cb)(void *); void *ud; } tm[MAXT];
static unsigned tm_next = 1;
unsigned tw_timer(int ms, bool repeat, void (*cb)(void *), void *ud) {
	for (int i = 0; i < MAXT; i++) if (!tm[i].id) { tm[i] = (struct tmr){ tm_next++, tw_now() + ms, ms, repeat, cb, ud }; return tm[i].id; }
	return 0;
}
void tw_timer_stop(unsigned id) { if (!id) return; for (int i = 0; i < MAXT; i++) if (tm[i].id == id) tm[i].id = 0; }

#define MAXF 32
static struct fdw { int fd; void (*cb)(int, void *); void *ud; } fw[MAXF];
void tw_watch_fd(int fd, void (*cb)(int, void *), void *ud) {
	for (int i = 0; i < MAXF; i++) if (!fw[i].cb) { fw[i] = (struct fdw){ fd, cb, ud }; return; }
}
void tw_unwatch_fd(int fd) { for (int i = 0; i < MAXF; i++) if (fw[i].cb && fw[i].fd == fd) fw[i].cb = NULL; }

static int post_fd = -1;
static pthread_mutex_t post_mx = PTHREAD_MUTEX_INITIALIZER;
static struct post { void (*cb)(void *); void *ud; struct post *next; } *post_head, *post_tail;
void tw_post(void (*cb)(void *), void *ud) {
	struct post *p = calloc(1, sizeof *p); p->cb = cb; p->ud = ud;
	pthread_mutex_lock(&post_mx);
	if (post_tail) post_tail->next = p; else post_head = p;
	post_tail = p;
	pthread_mutex_unlock(&post_mx);
	uint64_t one = 1; if (write(post_fd, &one, 8) < 0) {}
}
static void run_posts(int fd, void *ud) {
	uint64_t n; if (read(fd, &n, 8) < 0) {}
	for (;;) {
		pthread_mutex_lock(&post_mx);
		struct post *p = post_head; if (p) { post_head = p->next; if (!post_head) post_tail = NULL; }
		pthread_mutex_unlock(&post_mx);
		if (!p) break;
		p->cb(p->ud); free(p);
	}
	tw_redraw();
}
struct job { void (*work)(void *); void (*done)(void *); void *ud; };
static void *job_main(void *a) {
	struct job *j = a; j->work(j->ud);
	if (j->done) tw_post(j->done, j->ud);
	free(j); return NULL;
}
void tw_thread(void (*work)(void *), void (*done)(void *), void *ud) {
	struct job *j = malloc(sizeof *j); *j = (struct job){ work, done, ud };
	pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&at, 256 * 1024);
	if (pthread_create(&t, &at, job_main, j)) { job_main(j); }
	pthread_attr_destroy(&at);
}

/* ------------------------------------------------------------------ input queue */
enum { EV_DOWN, EV_MOVE, EV_UP, EV_CANCEL };
#define QN 256
/* t: when we read it (long-press timing); et: the compositor's time of the touch itself (ms). The fling speed uses et:
 * on the slow tablet the events wait in the socket while a frame is drawn and arrive together, so the reading time
 * says nothing about how fast the finger moved (the flick came out as zero or as the cap) */
static struct iev { int type; double x, y, t, et; } iq[QN];
static int iq_n;
static double et_base = -1;
static void iq_push_t(int type, double x, double y, uint32_t et) {
	if (tw__rtl) x = W.w - x;
	if (iq_n == QN) memmove(iq, iq + 1, sizeof iq[0] * --iq_n);
	double now = tw_now();
	if (et_base < 0 || fabs(now - (et + et_base)) > 2000) et_base = now - et;   /* map the compositor's clock to ours */
	iq[iq_n++] = (struct iev){ type, x, y, now, et + et_base };
	tw_redraw();
}
static uint32_t now_u32(void) { return (uint32_t)(tw_now() - (et_base < 0 ? 0 : et_base)); }
static void iq_push(int type, double x, double y) { iq_push_t(type, x, y, et_base < 0 ? (uint32_t)0 : now_u32()); }
static int touch_id = -1;

/* pointer (mouse) */
static double px, py; static bool pdown;
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x); py = wl_fixed_to_double(y); W.serial = s; }
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { if (pdown) { pdown = false; iq_push(EV_CANCEL, px, py); } }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	px = wl_fixed_to_double(x); py = wl_fixed_to_double(y); T.hover_x = tw__rtl ? W.w - px : px; T.hover_y = py;
	if (pdown) iq_push_t(EV_MOVE, px, py, t);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	W.serial = s;
	if (b != 0x110) return;   /* BTN_LEFT */
	if (st == WL_POINTER_BUTTON_STATE_PRESSED) { pdown = true; iq_push_t(EV_DOWN, px, py, t); }
	else if (pdown) { pdown = false; iq_push_t(EV_UP, px, py, t); }
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
	if (axis == 0) { T.wheel += wl_fixed_to_double(v); T.wheel_x = tw__rtl ? W.w - px : px; T.wheel_y = py; tw_redraw(); }
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_src(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = { p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_src, p_stop, p_disc };

/* touch: the first finger only */
static double tx, ty;
static void t_down(void *d, struct wl_touch *t, uint32_t s, uint32_t time, struct wl_surface *sf, int32_t id, wl_fixed_t x, wl_fixed_t y) {
	W.serial = s;
	if (touch_id >= 0) return;
	touch_id = id; tx = wl_fixed_to_double(x); ty = wl_fixed_to_double(y); iq_push_t(EV_DOWN, tx, ty, time);
}
static void t_up(void *d, struct wl_touch *t, uint32_t s, uint32_t time, int32_t id) {
	W.serial = s;
	if (id != touch_id) return;
	touch_id = -1; iq_push_t(EV_UP, tx, ty, time);
}
static void t_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
	if (id != touch_id) return;
	tx = wl_fixed_to_double(x); ty = wl_fixed_to_double(y); iq_push_t(EV_MOVE, tx, ty, time);
}
static void t_frame(void *d, struct wl_touch *t) {}
static void t_cancel(void *d, struct wl_touch *t) { if (touch_id >= 0) { touch_id = -1; iq_push(EV_CANCEL, tx, ty); } }
static void t_shape(void *d, struct wl_touch *t, int32_t id, wl_fixed_t a, wl_fixed_t b) {}
static void t_orient(void *d, struct wl_touch *t, int32_t id, wl_fixed_t o) {}
static const struct wl_touch_listener touch_l = { t_down, t_up, t_motion, t_frame, t_cancel, t_shape, t_orient };

/* keyboard */
#define KQN 64
static tw_key kq[KQN]; static int kq_n;
static void kq_push(uint32_t sym, const char *text, int mods) {
	if (kq_n == KQN) return;
	tw_key k = { sym, "", mods }; if (text) snprintf(k.text, sizeof k.text, "%s", text);
	kq[kq_n++] = k; tw_redraw();
}
static int cur_mods(void) {
	if (!W.xst) return 0;
	int m = 0;
	if (xkb_state_mod_name_is_active(W.xst, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= TW_MOD_SHIFT;
	if (xkb_state_mod_name_is_active(W.xst, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) m |= TW_MOD_CTRL;
	if (xkb_state_mod_name_is_active(W.xst, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= TW_MOD_ALT;
	return m;
}
static void key_emit(uint32_t key) {
	if (!W.xst) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(W.xst, key + 8);
	int mods = cur_mods();
	char text[8] = "";
	if (!(mods & (TW_MOD_CTRL | TW_MOD_ALT))) xkb_state_key_get_utf8(W.xst, key + 8, text, sizeof text);
	if ((unsigned char)text[0] < 32 || text[0] == 127) text[0] = 0;
	if (sym == XKB_KEY_Escape || sym == XKB_KEY_XF86Back) {
		if (!(W.on_back && W.on_back())) { if (!W.on_close || W.on_close()) tw_quit(); }
		tw_redraw(); return;
	}
	/* shortcuts are compared on the lower-case Latin symbol (Arabic layout: the key's first-layout symbol) */
	if (mods & (TW_MOD_CTRL | TW_MOD_ALT)) {
		xkb_keysym_t base = xkb_state_key_get_one_sym(W.xst, key + 8);
		const xkb_keysym_t *syms; int n = xkb_keymap_key_get_syms_by_level(W.km, key + 8, 0, 0, &syms);
		if (n > 0) base = syms[0];
		sym = xkb_keysym_to_lower(base);
	}
	kq_push(sym, text, mods);
}
static void rep_cb(void *d) {
	if (!W.rep_key) return;
	key_emit(W.rep_key);
	W.rep_timer = tw_timer(W.rep_rate > 0 ? 1000 / W.rep_rate : 40, false, rep_cb, NULL);
}
static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map != MAP_FAILED) {
		struct xkb_keymap *km = xkb_keymap_new_from_string(W.xctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
		munmap(map, size);
		if (km) { if (W.xst) xkb_state_unref(W.xst); if (W.km) xkb_keymap_unref(W.km); W.km = km; W.xst = xkb_state_new(km); }
	}
	close(fd);
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) { W.serial = s; }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { W.rep_key = 0; tw_timer_stop(W.rep_timer); }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) {
	W.serial = s;
	if (st == WL_KEYBOARD_KEY_STATE_PRESSED) {
		key_emit(key);
		tw_timer_stop(W.rep_timer); W.rep_key = 0;
		if (W.km && xkb_keymap_key_repeats(W.km, key + 8) && W.rep_rate > 0) { W.rep_key = key; W.rep_timer = tw_timer(W.rep_delay, false, rep_cb, NULL); }
	} else if (key == W.rep_key) { W.rep_key = 0; tw_timer_stop(W.rep_timer); }
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	if (W.xst) xkb_state_update_mask(W.xst, dep, lat, lock, 0, 0, grp);
}
static void k_rep(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) { W.rep_rate = rate; W.rep_delay = delay; }
static const struct wl_keyboard_listener kbd_l = { k_keymap, k_enter, k_leave, k_key, k_mods, k_rep };

/* text-input-v3: the system keyboard sends committed text */
static void ti_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { if (W.ti_want) { W.ti_enabled = false; tw_keyboard_show(true); } }
static void ti_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { W.ti_enabled = false; }
static void ti_pre(void *d, struct zwp_text_input_v3 *t, const char *s, int32_t b, int32_t e) {}
static char *ti_commit_text; static uint32_t ti_del;
static void ti_commit(void *d, struct zwp_text_input_v3 *t, const char *s) { free(ti_commit_text); ti_commit_text = s ? strdup(s) : NULL; }
static void ti_delete(void *d, struct zwp_text_input_v3 *t, uint32_t before, uint32_t after) { ti_del = before; }
static void ti_done(void *d, struct zwp_text_input_v3 *t, uint32_t serial) {
	for (uint32_t i = 0; i < ti_del; i++) kq_push(XKB_KEY_BackSpace, NULL, 0);
	ti_del = 0;
	if (ti_commit_text) {
		/* one queued key per character so fields see them in order */
		const char *p = ti_commit_text;
		while (*p) {
			int n = 1; unsigned char c = (unsigned char)*p;
			if (c >= 0xf0) n = 4; else if (c >= 0xe0) n = 3; else if (c >= 0xc0) n = 2;
			char ch[8] = ""; memcpy(ch, p, n); ch[n] = 0;
			if (ch[0] == '\n') kq_push(XKB_KEY_Return, NULL, 0); else kq_push(0, ch, 0);
			p += n; if (!*p) break;
		}
		free(ti_commit_text); ti_commit_text = NULL;
	}
}
static const struct zwp_text_input_v3_listener ti_l = { ti_enter, ti_leave, ti_pre, ti_commit, ti_delete, ti_done };

void tw_keyboard_show(bool on) {
	W.ti_want = on;
	if (!W.ti) return;
	if (on && !W.ti_enabled) {
		zwp_text_input_v3_enable(W.ti);
		zwp_text_input_v3_set_content_type(W.ti, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
		zwp_text_input_v3_commit(W.ti); W.ti_enabled = true;
	} else if (!on && W.ti_enabled) { zwp_text_input_v3_disable(W.ti); zwp_text_input_v3_commit(W.ti); W.ti_enabled = false; }
}

bool tw_next_key(tw_key *k) {
	if (!T.kq_pos_valid) { T.kq_pos = 0; T.kq_pos_valid = true; }
	if (T.kq_pos >= kq_n) return false;
	*k = kq[T.kq_pos++]; return true;
}
bool tw_shortcut(uint32_t sym, int mods) {
	for (int i = 0; i < kq_n; i++) if (kq[i].sym == sym && kq[i].mods == mods) { kq[i].sym = 0; kq[i].mods = -1; return true; }
	return false;
}

/* ------------------------------------------------------------------ clipboard */
static char *clip_own;
static void src_target(void *d, struct wl_data_source *s, const char *m) {}
static void src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
	if (clip_own) { size_t n = strlen(clip_own), o = 0; while (o < n) { ssize_t w = write(fd, clip_own + o, n - o); if (w <= 0) break; o += w; } }
	close(fd);
}
static void src_cancel(void *d, struct wl_data_source *s) { wl_data_source_destroy(s); }
static void src_dnd(void *d, struct wl_data_source *s) {}
static void src_fin(void *d, struct wl_data_source *s) {}
static void src_act(void *d, struct wl_data_source *s, uint32_t a) {}
static const struct wl_data_source_listener src_l = { src_target, src_send, src_cancel, src_dnd, src_fin, src_act };
void tw_clip_set(const char *text) {
	free(clip_own); clip_own = strdup(text ? text : "");
	if (!W.ddm || !W.dd) return;
	struct wl_data_source *s = wl_data_device_manager_create_data_source(W.ddm);
	wl_data_source_add_listener(s, &src_l, NULL);
	wl_data_source_offer(s, "text/plain;charset=utf-8"); wl_data_source_offer(s, "text/plain"); wl_data_source_offer(s, "UTF8_STRING");
	wl_data_device_set_selection(W.dd, s, W.serial);
}
struct clipget { int fd; char *buf; size_t n; void (*cb)(const char *, void *); void *ud; };
static void clip_read(int fd, void *ud) {
	struct clipget *g = ud; char tmp[4096]; ssize_t r = read(fd, tmp, sizeof tmp);
	if (r > 0) { g->buf = realloc(g->buf, g->n + r + 1); memcpy(g->buf + g->n, tmp, r); g->n += r; g->buf[g->n] = 0; return; }
	tw_unwatch_fd(fd); close(fd);
	g->cb(g->buf ? g->buf : "", g->ud); free(g->buf); free(g);
}
void tw_clip_get(void (*cb)(const char *, void *), void *ud) {
	if (!W.sel_offer || !W.sel_text) { cb(clip_own ? clip_own : "", ud); return; }
	int p[2]; if (pipe2(p, O_CLOEXEC)) { cb("", ud); return; }
	wl_data_offer_receive(W.sel_offer, "text/plain;charset=utf-8", p[1]); close(p[1]);
	wl_display_flush(W.dpy);
	struct clipget *g = calloc(1, sizeof *g); g->fd = p[0]; g->cb = cb; g->ud = ud;
	tw_watch_fd(p[0], clip_read, g);
}
static void off_offer(void *d, struct wl_data_offer *o, const char *mime) {
	if (o == W.sel_offer || true) { if (!strncmp(mime, "text/plain", 10) || !strcmp(mime, "UTF8_STRING")) *(bool *)d = true; }
}
static void off_src(void *d, struct wl_data_offer *o, uint32_t a) {}
static void off_act(void *d, struct wl_data_offer *o, uint32_t a) {}
static const struct wl_data_offer_listener off_l = { off_offer, off_src, off_act };
static bool new_offer_text;
static void dd_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o) { new_offer_text = false; wl_data_offer_add_listener(o, &off_l, &new_offer_text); }
static void dd_enter(void *d, struct wl_data_device *dd, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) {}
static void dd_leave(void *d, struct wl_data_device *dd) {}
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) {}
static void dd_drop(void *d, struct wl_data_device *dd) {}
static void dd_sel(void *d, struct wl_data_device *dd, struct wl_data_offer *o) {
	if (W.sel_offer && W.sel_offer != o) wl_data_offer_destroy(W.sel_offer);
	W.sel_offer = o; W.sel_text = o && new_offer_text;
}
static const struct wl_data_device_listener dd_l = { dd_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_sel };

/* ------------------------------------------------------------------ seat, registry */
static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !W.ptr) { W.ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(W.ptr, &ptr_l, NULL); }
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !W.touch) { W.touch = wl_seat_get_touch(s); wl_touch_add_listener(W.touch, &touch_l, NULL); }
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !W.kbd) { W.kbd = wl_seat_get_keyboard(s); wl_keyboard_add_listener(W.kbd, &kbd_l, NULL); }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { seat_caps, seat_name };
static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener wm_l = { wm_ping };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	if (!strcmp(iface, wl_compositor_interface.name)) W.comp = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
	else if (!strcmp(iface, wl_shm_interface.name)) W.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name)) { W.wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1); xdg_wm_base_add_listener(W.wm, &wm_l, NULL); }
	else if (!strcmp(iface, wl_seat_interface.name) && !W.seat) { W.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5); wl_seat_add_listener(W.seat, &seat_l, NULL); }
	else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name)) W.tim = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
	else if (!strcmp(iface, wl_data_device_manager_interface.name)) W.ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };

/* ------------------------------------------------------------------ window */
static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
	xdg_surface_ack_configure(xs, serial);
	int w = W.pend_w > 0 ? W.pend_w : (W.w > 0 ? W.w : 600), h = W.pend_h > 0 ? W.pend_h : (W.h > 0 ? W.h : 976);
	if (w != W.w || h != W.h) { W.w = w; W.h = h; tw_pics_orientation(w > h); }
	W.configured = true; tw_redraw();
}
static const struct xdg_surface_listener xs_l = { xs_configure };
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) { W.pend_w = w; W.pend_h = h; }
static void top_close(void *d, struct xdg_toplevel *t) { if (!W.on_close || W.on_close()) tw_quit(); }
static const struct xdg_toplevel_listener top_l = { top_configure, top_close };

static void buf_release(void *d, struct wl_buffer *b) { ((struct buf *)d)->busy = false; }
static const struct wl_buffer_listener buf_l = { buf_release };
static struct buf *get_buf(void) {
	for (int i = 0; i < 2; i++) {
		struct buf *b = &W.bufs[i];
		if (b->busy) continue;
		if (b->b && (b->w != W.w || b->h != W.h)) { cairo_surface_destroy(b->cs); wl_buffer_destroy(b->b); munmap(b->data, b->size); b->b = NULL; }
		if (!b->b) {
			int stride = W.w * 4; b->size = (size_t)stride * W.h; b->w = W.w; b->h = W.h;
			int fd = memfd_create("tw-buf", MFD_CLOEXEC);
			if (fd < 0 || ftruncate(fd, b->size) < 0) { if (fd >= 0) close(fd); return NULL; }
			b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			struct wl_shm_pool *pool = wl_shm_create_pool(W.shm, fd, b->size);
			b->b = wl_shm_pool_create_buffer(pool, 0, W.w, W.h, stride, WL_SHM_FORMAT_XRGB8888);
			wl_shm_pool_destroy(pool); close(fd);
			wl_buffer_add_listener(b->b, &buf_l, b);
			b->cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, W.w, W.h, stride);
		}
		return b;
	}
	return NULL;
}

static void frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_l = { frame_done };
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) { wl_callback_destroy(cb); W.fcb = NULL; }

/* hand the queued input to the widgets: up to and including one release per frame, so fast taps are not lost */
static void input_begin(void) {
	T.pressed = T.released = T.cancelled = false; T.moved_frame = false;
	T.prev_x = T.x; T.prev_y = T.y;
	int used = 0;
	for (; used < iq_n; used++) {
		struct iev *e = &iq[used];
		if (e->type == EV_DOWN) {
			if (T.pressed || T.down) break;
			if (used > 0) break;       /* a new press starts its own frame */
			T.down = true; T.pressed = true; T.px = T.x = T.prev_x = e->x; T.py = T.y = T.prev_y = e->y; T.press_t = e->t;
			T.slop_out = false; T.active = 0; T.pend = 0; T.captured = 0; T.lp_fired = false; aosp_vt_clear(&T.vt); aosp_vt_add(&T.vt, e->et, (float)e->x, (float)e->y);
			used++; break;             /* the release comes in the next frame, after the widgets saw the press */
		} else if (e->type == EV_MOVE) {
			T.x = e->x; T.y = e->y; T.moved_frame = true;
			if (fabs(T.x - T.px) > TW_SLOP || fabs(T.y - T.py) > TW_SLOP) T.slop_out = true;
			aosp_vt_add(&T.vt, e->et, (float)e->x, (float)e->y);
		} else {
			T.x = e->x; T.y = e->y; T.down = false; T.released = true; T.cancelled = e->type == EV_CANCEL; T.release_t = e->et;
			used++; break;
		}
	}
	memmove(iq, iq + used, sizeof iq[0] * (iq_n - used)); iq_n -= used;
	if (iq_n) tw_redraw();
	if (T.down && !T.lp_fired && !T.slop_out && tw_now() - T.press_t < 700) tw_animate();   /* long press timing */
	T.kq_pos_valid = false;
	T.layer = 0; T.nblock = 0; T.nclip = 0;
}
static void input_end(void) {
	kq_n = 0; T.wheel = 0;
	if (T.pressed) { T.active = T.pend; T.pend = 0; }
	if (T.released) { T.active = 0; T.captured = 0; }
	memcpy(T.pblock, T.block, sizeof T.block); T.npblock = T.nblock;
}

static void draw(void) {
	if (!W.configured || W.fcb || !W.frame) return;
	struct buf *b = get_buf(); if (!b) return;
	W.dirty = false; W.anim = false;
	input_begin();
	tw__theme_tick();
	cairo_t *cr = cairo_create(b->cs);
	extern cairo_t *tw__cr; tw__cr = cr;
	if (tw__rtl) { cairo_translate(cr, W.w, 0); cairo_scale(cr, -1, 1); }   /* right to left: the layout turns */
	W.frame(cr, W.w, W.h);
	tw__cr = NULL;
	cairo_destroy(cr);
	cairo_surface_flush(b->cs);
	input_end();
	W.fcb = wl_surface_frame(W.surf); wl_callback_add_listener(W.fcb, &frame_l, NULL);
	wl_surface_attach(W.surf, b->b, 0, 0);
	wl_surface_damage_buffer(W.surf, 0, 0, W.w, W.h);
	wl_surface_commit(W.surf); b->busy = true;
	if (W.anim) W.dirty = true;
	if (W.ti_want && !W.ti_enabled && W.ti) tw_keyboard_show(true);
}

static void on_sig(int s) { W.running = false; }

const char *tw_app_id(void) { return W.app_id ? W.app_id : "tabwiz"; }
const char *tw_app_title(void) { return W.title ? W.title : "TouchWiz Next"; }
bool tw_init(int argc, char **argv, const char *app_id, const char *title) {
	setlocale_utf8();
	W.app_id = strdup(app_id); W.title = strdup(title);
	T.app = W.app_id;
	tw__i18n_init(app_id);
	W.dpy = wl_display_connect(NULL);
	if (!W.dpy) { fprintf(stderr, "%s: no Wayland display\n", app_id); return false; }
	W.xctx = xkb_context_new(0);
	W.reg = wl_display_get_registry(W.dpy); wl_registry_add_listener(W.reg, &reg_l, NULL);
	wl_display_roundtrip(W.dpy); wl_display_roundtrip(W.dpy);
	if (!W.comp || !W.shm || !W.wm) { fprintf(stderr, "%s: compositor misses globals\n", app_id); return false; }
	if (W.tim && W.seat) { W.ti = zwp_text_input_manager_v3_get_text_input(W.tim, W.seat); zwp_text_input_v3_add_listener(W.ti, &ti_l, NULL); }
	if (W.ddm && W.seat) { W.dd = wl_data_device_manager_get_data_device(W.ddm, W.seat); wl_data_device_add_listener(W.dd, &dd_l, NULL); }
	W.surf = wl_compositor_create_surface(W.comp);
	W.xs = xdg_wm_base_get_xdg_surface(W.wm, W.surf); xdg_surface_add_listener(W.xs, &xs_l, NULL);
	W.top = xdg_surface_get_toplevel(W.xs); xdg_toplevel_add_listener(W.top, &top_l, NULL);
	xdg_toplevel_set_app_id(W.top, app_id); xdg_toplevel_set_title(W.top, title);
	wl_surface_commit(W.surf);
	post_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	tw_watch_fd(post_fd, run_posts, NULL);
	signal(SIGPIPE, SIG_IGN); signal(SIGTERM, on_sig); signal(SIGINT, on_sig);
	return true;
}

void tw_run(void (*frame)(cairo_t *, int, int)) {
	W.frame = frame; W.running = true;
	while (W.running) {
		if (W.dirty) draw();
		wl_display_flush(W.dpy);
		/* next timer */
		double now = tw_now(), due = now + 60000;
		for (int i = 0; i < MAXT; i++) if (tm[i].id && tm[i].due < due) due = tm[i].due;
		int timeout = (int)ceil(due - now); if (timeout < 0) timeout = 0;
		if (W.dirty && !W.fcb) timeout = 0;
		struct pollfd pf[MAXF + 1]; int idx[MAXF + 1], n = 0;
		pf[n].fd = wl_display_get_fd(W.dpy); pf[n].events = POLLIN; idx[n++] = -1;
		for (int i = 0; i < MAXF; i++) if (fw[i].cb) { pf[n].fd = fw[i].fd; pf[n].events = POLLIN; idx[n++] = i; }
		while (wl_display_prepare_read(W.dpy) != 0) wl_display_dispatch_pending(W.dpy);
		wl_display_flush(W.dpy);
		int r = poll(pf, n, timeout);
		if (r > 0 && (pf[0].revents & POLLIN)) wl_display_read_events(W.dpy); else wl_display_cancel_read(W.dpy);
		if (r > 0 && (pf[0].revents & (POLLERR | POLLHUP))) break;
		wl_display_dispatch_pending(W.dpy);
		for (int k = 1; k < n && r > 0; k++)
			if (pf[k].revents & (POLLIN | POLLHUP | POLLERR)) { int i = idx[k]; if (fw[i].cb && fw[i].fd == pf[k].fd) fw[i].cb(fw[i].fd, fw[i].ud); }
		now = tw_now();
		for (int i = 0; i < MAXT; i++) if (tm[i].id && tm[i].due <= now) {
			struct tmr t = tm[i];
			if (t.rep) tm[i].due = now + t.ms; else tm[i].id = 0;
			t.cb(t.ud); tw_redraw();
		}
	}
	wl_display_disconnect(W.dpy);
	/* the window is gone: whatever the app still does on the way out (a stuck network read, a pipeline
	 * stopping) may take 3 s at most, so a closed app never lingers without a window */
	alarm(3);
}
