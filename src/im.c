/* text-input-v3: drives the compositor's Samsung keyboard (osk.c); relays to an input-method-v2 keyboard
 * (squeekboard) instead when one is connected */
#include "goya.h"
#include <stdlib.h>

struct ti { struct wl_list link; struct wlr_text_input_v3 *t; struct wl_listener enable, commit, disable, destroy; };
static struct wl_list tis;
static struct wlr_input_method_v2 *im;
static struct wl_listener new_ti, new_im, im_commit, im_destroy, im_grab, grab_destroy;
static struct wlr_surface *focus;

static struct ti *ti_active(void) {
	struct ti *t;
	wl_list_for_each(t, &tis, link) if (t->t->current_enabled && t->t->focused_surface) return t;
	return NULL;
}

static void send_state(struct wlr_text_input_v3 *t) {
	if (!im) return;
	if (t->active_features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT)
		wlr_input_method_v2_send_surrounding_text(im, t->current.surrounding.text ? t->current.surrounding.text : "",
			t->current.surrounding.cursor, t->current.surrounding.anchor);
	wlr_input_method_v2_send_text_change_cause(im, t->current.text_change_cause);
	if (t->active_features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE)
		wlr_input_method_v2_send_content_type(im, t->current.content_type.hint, t->current.content_type.purpose);
	wlr_input_method_v2_send_done(im);
}

static void native(struct wlr_text_input_v3 *w, bool on) {
	if (im) return;
	osk_text_input(on, (w->active_features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) ? (int)w->current.content_type.purpose : 0,
		(w->active_features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) ? (int)w->current.content_type.hint : 0);
}
static void ti_enable(struct wl_listener *l, void *d) {
	struct ti *t = wl_container_of(l, t, enable);
	native(t->t, true);
	if (!im) return;
	wlr_input_method_v2_send_activate(im);
	send_state(t->t);
}
static void ti_commit(struct wl_listener *l, void *d) {
	struct ti *t = wl_container_of(l, t, commit);
	if (t->t->current_enabled && t->t->focused_surface) native(t->t, true);
	if (im && t->t->current_enabled && t->t->focused_surface) send_state(t->t);
}
static void ti_disable(struct wl_listener *l, void *d) {
	struct ti *t = wl_container_of(l, t, disable);
	native(t->t, false);
	if (!im) return;
	wlr_input_method_v2_send_deactivate(im);
	wlr_input_method_v2_send_done(im);
}
static void ti_destroy(struct wl_listener *l, void *d) {
	struct ti *t = wl_container_of(l, t, destroy);
	if (t->t->current_enabled) native(t->t, false);
	if (t->t->current_enabled && im) { wlr_input_method_v2_send_deactivate(im); wlr_input_method_v2_send_done(im); }
	wl_list_remove(&t->enable.link); wl_list_remove(&t->commit.link);
	wl_list_remove(&t->disable.link); wl_list_remove(&t->destroy.link); wl_list_remove(&t->link);
	free(t);
}
static void on_new_ti(struct wl_listener *l, void *d) {
	struct wlr_text_input_v3 *w = d;
	if (w->seat != G.seat) return;
	struct ti *t = calloc(1, sizeof *t); t->t = w;
	t->enable.notify = ti_enable; wl_signal_add(&w->events.enable, &t->enable);
	t->commit.notify = ti_commit; wl_signal_add(&w->events.commit, &t->commit);
	t->disable.notify = ti_disable; wl_signal_add(&w->events.disable, &t->disable);
	t->destroy.notify = ti_destroy; wl_signal_add(&w->events.destroy, &t->destroy);
	wl_list_insert(&tis, &t->link);
	if (focus && wl_resource_get_client(w->resource) == wl_resource_get_client(focus->resource))
		wlr_text_input_v3_send_enter(w, focus);
}

/* the focused surface can go away (the app closed or was killed): forget it, or the next app's text input reads freed
 * memory (the desktop crashed when an app started after another one had closed) */
static struct wl_listener focus_gone_l; static bool focus_l_on;
static void focus_gone(struct wl_listener *l, void *d) { wl_list_remove(&focus_gone_l.link); focus_l_on = false; focus = NULL; }
void text_input_focus(struct wlr_surface *s) {
	if (focus_l_on) { wl_list_remove(&focus_gone_l.link); focus_l_on = false; }
	focus = s;
	if (s) { focus_gone_l.notify = focus_gone; wl_signal_add(&s->events.destroy, &focus_gone_l); focus_l_on = true; }
	struct ti *t;
	wl_list_for_each(t, &tis, link) {
		if (t->t->focused_surface && t->t->focused_surface != s) {
			if (t->t->current_enabled) native(t->t, false);
			if (t->t->current_enabled && im) { wlr_input_method_v2_send_deactivate(im); wlr_input_method_v2_send_done(im); }
			wlr_text_input_v3_send_leave(t->t);
		}
		if (s && !t->t->focused_surface &&
				wl_resource_get_client(t->t->resource) == wl_resource_get_client(s->resource))
			wlr_text_input_v3_send_enter(t->t, s);
	}
}

static void on_im_commit(struct wl_listener *l, void *d) {
	struct ti *t = ti_active();
	if (!t || !im) return;
	struct wlr_input_method_v2_state *st = &im->current;
	if (st->preedit.text) wlr_text_input_v3_send_preedit_string(t->t, st->preedit.text, st->preedit.cursor_begin, st->preedit.cursor_end);
	if (st->commit_text) wlr_text_input_v3_send_commit_string(t->t, st->commit_text);
	if (st->delete.before_length || st->delete.after_length)
		wlr_text_input_v3_send_delete_surrounding_text(t->t, st->delete.before_length, st->delete.after_length);
	wlr_text_input_v3_send_done(t->t);
}
static void on_grab_destroy(struct wl_listener *l, void *d) {
	wl_list_remove(&grab_destroy.link);
}
static void on_im_grab(struct wl_listener *l, void *d) {
	struct wlr_input_method_keyboard_grab_v2 *g = d;
	wlr_input_method_keyboard_grab_v2_set_keyboard(g, wlr_seat_get_keyboard(G.seat));
	grab_destroy.notify = on_grab_destroy; wl_signal_add(&g->events.destroy, &grab_destroy);
}
static void on_im_destroy(struct wl_listener *l, void *d) {
	wl_list_remove(&im_commit.link); wl_list_remove(&im_destroy.link); wl_list_remove(&im_grab.link);
	im = NULL;
}
static void on_new_im(struct wl_listener *l, void *d) {
	struct wlr_input_method_v2 *m = d;
	if (im) { wlr_input_method_v2_send_unavailable(m); return; }
	im = m;
	im_commit.notify = on_im_commit; wl_signal_add(&m->events.commit, &im_commit);
	im_destroy.notify = on_im_destroy; wl_signal_add(&m->events.destroy, &im_destroy);
	im_grab.notify = on_im_grab; wl_signal_add(&m->events.grab_keyboard, &im_grab);
	struct ti *t = ti_active();
	osk_show(false);
	if (t) { wlr_input_method_v2_send_activate(im); send_state(t->t); }
	wlr_log(WLR_INFO, "input method (on-screen keyboard) connected");
}

/* the compositor keyboard types into the focused text field */
bool text_input_commit(const char *str) {
	struct ti *t = ti_active();
	if (!t) return false;
	wlr_text_input_v3_send_commit_string(t->t, str);
	wlr_text_input_v3_send_done(t->t);
	return true;
}
void text_input_delete(int before) {
	struct ti *t = ti_active();
	if (!t) return;
	wlr_text_input_v3_send_delete_surrounding_text(t->t, before, 0);
	wlr_text_input_v3_send_done(t->t);
}

void text_input_init(void) {
	wl_list_init(&tis);
	struct wlr_text_input_manager_v3 *tm = wlr_text_input_manager_v3_create(G.display);
	new_ti.notify = on_new_ti; wl_signal_add(&tm->events.text_input, &new_ti);
	struct wlr_input_method_manager_v2 *mm = wlr_input_method_manager_v2_create(G.display);
	new_im.notify = on_new_im; wl_signal_add(&mm->events.input_method, &new_im);
}
