#include "goya.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/box.h>

/* view struct extras kept here */
struct vx { int cw, ch; bool suspended; uint32_t serial; };
static struct vx *vx_of(struct view *v);

static struct wl_listener new_xdg_toplevel, new_xdg_popup, new_layer, xwl_new_surface, xwl_ready;

/* ------------------------------------------------------------------ alpha5: lower resolution per app
 * desktop.conf lowres_apps = "org.goya.browser=50;libreoffice-writer=75": the app is told a smaller window (50 % or
 * 75 % of the screen) and its pictures are shown full size: a quarter (or half) of the pixels to draw and to keep in
 * memory. Touches and the mouse are scaled back. Pop-up menus follow; X11 apps and pop-up windows stay as they are. */
static double cfg_lowk(struct view *v) {
	if (G.setup || v->type != VIEW_XDG || v->floating || v->xdg->parent) return 1;
	const char *ids[2] = { v->xdg->app_id, v->app ? v->app->id : NULL };
	const char *l = cfg_get("lowres_apps", "");
	for (int k = 0; k < 2; k++) {
		if (!ids[k] || !ids[k][0]) continue;
		size_t n = strlen(ids[k]);
		for (const char *p = l; (p = strstr(p, ids[k])); p += n)
			if ((p == l || p[-1] == ';') && p[n] == '=') { int pct = atoi(p + n + 1); if (pct >= 25 && pct < 100) return pct / 100.0; }
	}
	return 1;
}
static void lowres_buffers(struct wlr_scene_node *n, double k) {
	if (n->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *t = wlr_scene_tree_from_node(n); struct wlr_scene_node *c;
		wl_list_for_each(c, &t->children, link) lowres_buffers(c, k);
	} else if (n->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *b = wlr_scene_buffer_from_node(n);
		struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(b);
		if (ss && ss->surface->current.width > 0) wlr_scene_buffer_set_dest_size(b, (int)(ss->surface->current.width / k + 0.5), (int)(ss->surface->current.height / k + 0.5));
	}
}
/* the window's own surface tree sits at -geometry: scaled too */
static void lowres_xdg_tree(struct wlr_scene_tree *t, struct wlr_xdg_surface *xs, double k) {
	if (!t) return;
	struct wlr_box geo; wlr_xdg_surface_get_geometry(xs, &geo);
	struct wlr_scene_node *c;
	wl_list_for_each(c, &t->children, link) {
		if (c->type != WLR_SCENE_NODE_TREE) continue;
		/* the first child tree is the surface tree; popup trees (also children) are handled by their own commits */
		wlr_scene_node_set_position(c, (int)(-geo.x / k), (int)(-geo.y / k));
		lowres_buffers(c, k);
		break;
	}
}
static void lowres_apply(struct view *v) {
	if (v->type != VIEW_XDG || v->lowk <= 0 || v->lowk >= 1) return;
	lowres_xdg_tree(v->tree, v->xdg->base, v->lowk);
}
double surface_lowk(struct wlr_surface *s) {
	if (!s) return 1;
	struct wlr_surface *r = wlr_surface_get_root_surface(s);
	for (int i = 0; i < 8; i++) {   /* a pop-up menu belongs to the window it opened from */
		struct wlr_xdg_surface *xs = wlr_xdg_surface_try_from_wlr_surface(r);
		if (!xs || xs->role != WLR_XDG_SURFACE_ROLE_POPUP || !xs->popup || !xs->popup->parent) break;
		r = wlr_surface_get_root_surface(xs->popup->parent);
	}
	struct view *v;
	wl_list_for_each(v, &G.views, link)
		if (v->type == VIEW_XDG && v->xdg && v->xdg->base->surface == r) return v->lowk > 0 && v->lowk < 1 ? v->lowk : 1;
	return 1;
}

/* ------------------------------------------------------------------ helpers */
struct wlr_surface *view_surface(struct view *v) {
	if (v->type == VIEW_XDG) return v->xdg->base->surface;
	return v->xs ? v->xs->surface : NULL;
}
const char *view_title(struct view *v) {
	const char *t = v->type == VIEW_XDG ? v->xdg->title : (v->xs ? v->xs->title : NULL);
	if (v->app) return v->app->name;
	return t ? t : "App";
}
struct view *view_root(struct view *v) {
	while (v && v->parent) v = v->parent;
	return v;
}
/* the full-screen app in front (pop-up windows are not "the app") */
struct view *view_active(void) {
	struct view *v;
	wl_list_for_each(v, &G.views, link) if (v->mapped && !view_root(v)->floating) return view_root(v);
	return NULL;
}
int views_roots(struct view **out, int max) {
	int n = 0; struct view *v;
	wl_list_for_each(v, &G.views, link) if (v->mapped && !v->parent && n < max) out[n++] = v;
	return n;
}

static void view_get_pid(struct view *v) {
	if (v->type == VIEW_XWL) { v->pid = v->xs->pid; return; }
	struct wl_client *c = wl_resource_get_client(v->xdg->base->resource);
	uid_t u; gid_t g; wl_client_get_credentials(c, &v->pid, &u, &g);
}

void focus_clear(void) {
	wlr_seat_keyboard_notify_clear_focus(G.seat);
	text_input_focus(NULL);
}

void view_focus(struct view *v) {
	if (!v || !v->mapped) return;
	struct wlr_surface *s = view_surface(v);
	struct wlr_surface *prev = G.seat->keyboard_state.focused_surface;
	/* MRU: the view, then its root */
	wl_list_remove(&v->link); wl_list_insert(&G.views, &v->link);
	struct view *r = view_root(v);
	if (r != v) { wl_list_remove(&r->link); wl_list_insert(v->link.next, &r->link); }
	wlr_scene_node_raise_to_top(&r->tree->node);
	if (r != v) wlr_scene_node_raise_to_top(&v->tree->node);
	if (r->floating && r->ftree) wlr_scene_node_raise_to_top(&r->ftree->node);
	{ struct view *o; wl_list_for_each(o, &G.views, link) if (o->floating && o->ftree && o->mapped && !o->parent) ui_float_frame(o); }
	if (prev && prev != s) {
		struct wlr_xdg_toplevel *pt = wlr_xdg_toplevel_try_from_wlr_surface(prev);
		if (pt) wlr_xdg_toplevel_set_activated(pt, false);
		struct wlr_xwayland_surface *px = wlr_xwayland_surface_try_from_wlr_surface(prev);
		if (px) wlr_xwayland_surface_activate(px, false);
	}
	if (v->type == VIEW_XDG) wlr_xdg_toplevel_set_activated(v->xdg, true);
	else { wlr_xwayland_surface_activate(v->xs, true); wlr_xwayland_surface_restack(v->xs, NULL, XCB_STACK_MODE_ABOVE); }
	if (G.layer_focus) return;                    /* a layer surface owns the keyboard */
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(G.seat);
	if (kb) wlr_seat_keyboard_notify_enter(G.seat, s, kb->keycodes, kb->num_keycodes, &kb->modifiers);
	text_input_focus(s);
}

static int kill_cb(void *d) {
	struct view *v = d;
	if (v->pid > 1) { wlr_log(WLR_INFO, "app %d did not close, SIGTERM", v->pid); kill(v->pid, SIGTERM); }
	return 0;
}
pid_t closing_pid; double closing_t;
void view_close(struct view *v) {
	closing_pid = v->pid; closing_t = now_ms();
	if (v->type == VIEW_XDG) wlr_xdg_toplevel_send_close(v->xdg);
	else wlr_xwayland_surface_close(v->xs);
	if (!v->kill_timer) v->kill_timer = wl_event_loop_add_timer(G.loop, kill_cb, v);
	wl_event_source_timer_update(v->kill_timer, 5000);
}

/* ------------------------------------------------------------------ snapshot */
struct snap_ctx { struct wlr_render_pass *pass; double scale; int ox, oy; };
static void snap_surface(struct wlr_surface *s, int sx, int sy, void *data) {
	struct snap_ctx *c = data;
	struct wlr_texture *tex = wlr_surface_get_texture(s);
	if (!tex) return;
	struct wlr_fbox src; wlr_surface_get_buffer_source_box(s, &src);
	struct wlr_render_texture_options o = {
		.texture = tex, .src_box = src,
		.dst_box = { (sx - c->ox) * c->scale, (sy - c->oy) * c->scale,
			s->current.width * c->scale + 0.5, s->current.height * c->scale + 0.5 },
		.transform = s->current.transform, .filter_mode = WLR_SCALE_FILTER_BILINEAR,
	};
	wlr_render_pass_add_texture(c->pass, &o);
}

struct wlr_buffer *view_snapshot(struct view *v, double scale) {
	struct wlr_surface *s = view_surface(v);
	if (!s || !G.output) return NULL;
	int w = G.area.width * scale, h = G.area.height * scale;
	if (w < 1 || h < 1) return NULL;
	const struct wlr_drm_format_set *fs = wlr_output_get_primary_formats(G.output, G.allocator->buffer_caps);
	static struct wlr_drm_format_set fallback;
	if (!fs || !fs->len) {
		if (!fallback.len) {
			wlr_drm_format_set_add(&fallback, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_INVALID);
			wlr_drm_format_set_add(&fallback, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR);
		}
		fs = &fallback;
	}
	const struct wlr_drm_format *fmt = fs ? wlr_drm_format_set_get(fs, DRM_FORMAT_XRGB8888) : NULL;
	if (!fmt && fs) fmt = wlr_drm_format_set_get(fs, DRM_FORMAT_ARGB8888);
	if (!fmt) { wlr_log(WLR_ERROR, "snapshot: no buffer format"); return NULL; }
	struct wlr_buffer *buf = wlr_allocator_create_buffer(G.allocator, w, h, fmt);
	if (!buf) { wlr_log(WLR_ERROR, "snapshot: cannot allocate %dx%d", w, h); return NULL; }
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(G.renderer, buf, NULL);
	if (!pass) { wlr_buffer_drop(buf); return NULL; }
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = { 0, 0, w, h }, .color = { 0.1, 0.1, 0.1, 1 } });
	struct snap_ctx c = { pass, scale, 0, 0 };
	if (v->type == VIEW_XDG) {
		struct wlr_box geo; wlr_xdg_surface_get_geometry(v->xdg->base, &geo);
		c.ox = geo.x; c.oy = geo.y;
	}
	wlr_surface_for_each_surface(s, snap_surface, &c);
	if (!wlr_render_pass_submit(pass)) { wlr_buffer_drop(buf); return NULL; }
	return buf;
}

/* 0.14: a picture of a scene tree (the home screen's items), with its transparency, for the TouchWiz app-open zoom */
struct tsnap { struct wlr_render_pass *pass; struct wlr_texture *tex[160]; int nt; const void *skip; double k; };
static void tsnap_walk(struct tsnap *c, struct wlr_scene_node *n, int x, int y) {
	if (!n->enabled || n == c->skip) return;
	x += n->x; y += n->y;
	if (n->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *t = wlr_scene_tree_from_node(n); struct wlr_scene_node *ch;
		wl_list_for_each(ch, &t->children, link) tsnap_walk(c, ch, x, y);
	} else if (n->type == WLR_SCENE_NODE_RECT) {
		struct wlr_scene_rect *r = wlr_scene_rect_from_node(n);
		if (r->color[3] <= 0.001f) return;
		wlr_render_pass_add_rect(c->pass, &(struct wlr_render_rect_options){ .box = { x * c->k, y * c->k, r->width * c->k + 1, r->height * c->k + 1 },
			.color = { r->color[0], r->color[1], r->color[2], r->color[3] } });
	} else if (n->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *b = wlr_scene_buffer_from_node(n);
		if (!b->buffer || b->opacity <= 0.001f || c->nt >= 160) return;
		int bw = b->dst_width > 0 ? b->dst_width : b->buffer->width, bh = b->dst_height > 0 ? b->dst_height : b->buffer->height;
		if (x + bw <= 0 || y + bh <= 0 || x >= G.W || y >= G.H) return;   /* other home pages: off the screen */
		struct wlr_texture *t = wlr_texture_from_buffer(G.renderer, b->buffer);
		if (!t) return;
		c->tex[c->nt++] = t;
		int w = b->dst_width > 0 ? b->dst_width : b->buffer->width, h = b->dst_height > 0 ? b->dst_height : b->buffer->height;
		float a = b->opacity;
		wlr_render_pass_add_texture(c->pass, &(struct wlr_render_texture_options){ .texture = t, .src_box = b->src_box,
			.dst_box = { x * c->k, y * c->k, w * c->k + 0.5, h * c->k + 0.5 }, .alpha = &a, .transform = b->transform, .filter_mode = WLR_SCALE_FILTER_BILINEAR });
	}
}
struct wlr_buffer *tree_snapshot(struct wlr_scene_tree *t, const void *skip) { return trees_snapshot(&t, 1, skip, 1.0); }
/* several trees (the wallpaper and the home screen...), at a scale: a small picture shown big is a cheap blur */
struct wlr_buffer *trees_snapshot(struct wlr_scene_tree **ts, int nts, const void *skip, double k) {
	if (!G.output || G.W < 1 || G.H < 1) return NULL;
	const struct wlr_drm_format_set *fs = wlr_output_get_primary_formats(G.output, G.allocator->buffer_caps);
	static struct wlr_drm_format_set fallback;
	if (!fs || !fs->len) {
		if (!fallback.len) {
			wlr_drm_format_set_add(&fallback, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_INVALID);
			wlr_drm_format_set_add(&fallback, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
		}
		fs = &fallback;
	}
	const struct wlr_drm_format *fmt = wlr_drm_format_set_get(fs, DRM_FORMAT_ARGB8888);
	if (!fmt) return NULL;                       /* no transparent buffers: the caller animates without a picture */
	int bw = G.W * k < 1 ? 1 : G.W * k, bh = G.H * k < 1 ? 1 : G.H * k;
	struct wlr_buffer *buf = wlr_allocator_create_buffer(G.allocator, bw, bh, fmt);
	if (!buf) return NULL;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(G.renderer, buf, NULL);
	if (!pass) { wlr_buffer_drop(buf); return NULL; }
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){ .box = { 0, 0, bw, bh }, .color = { 0, 0, 0, 0 }, .blend_mode = WLR_RENDER_BLEND_MODE_NONE });
	struct tsnap c = { .pass = pass, .skip = skip, .k = k };
	for (int i = 0; i < nts; i++) {
		struct wlr_scene_tree *t = ts[i]; if (!t) continue;
		int ox = 0, oy = 0; wlr_scene_node_coords(&t->node, &ox, &oy);
		struct wlr_scene_node *ch;
		wl_list_for_each(ch, &t->children, link) tsnap_walk(&c, ch, ox, oy);
	}
	bool ok = wlr_render_pass_submit(pass);
	for (int i = 0; i < c.nt; i++) wlr_texture_destroy(c.tex[i]);
	if (!ok) { wlr_buffer_drop(buf); return NULL; }
	return buf;
}

void view_take_thumb(struct view *v) {
	struct wlr_buffer *b = view_snapshot(v, 0.5);
	if (!b) return;
	if (v->thumb) wlr_buffer_drop(v->thumb);
	v->thumb = b;
}

/* ------------------------------------------------------------------ arrange */
static void view_place(struct view *v) {
	struct vx *x = vx_of(v);
	struct wlr_box a = G.area;
	struct view *fr = view_root(v);
	if (fr->fs && !fr->floating) a = (struct wlr_box){ 0, 0, G.W, G.H };
	if (fr->floating && fr->fb.width == 0) {        /* pop-up that has not chosen its size yet */
		if (v != fr || v->type != VIEW_XDG) return;
		struct wlr_box g0; wlr_xdg_surface_get_geometry(v->xdg->base, &g0);
		if (g0.width <= 0) return;
	}
	if (fr->floating) {                  /* pop-up: the window fills the frame's content box */
		a = (struct wlr_box){ fr->fb.x + FLOAT_B, fr->fb.y + FLOAT_TH, fr->fb.width - 2 * FLOAT_B, fr->fb.height - FLOAT_TH - FLOAT_B };
	}
	if (v->type == VIEW_XDG) {
		struct wlr_box geo; wlr_xdg_surface_get_geometry(v->xdg->base, &geo);
		if (fr->floating && v == fr && geo.width > 0 && x->cw == 0 && x->ch == 0) {
			/* first frame of a pop-up that chose its own size: centre the frame around it */
			int w = geo.width + 2 * FLOAT_B, h = geo.height + FLOAT_TH + FLOAT_B;
			fr->fb = (struct wlr_box){ G.area.x + (G.area.width - w) / 2, G.area.y + (G.area.height - h) / 2, w, h };
			if (fr->fb.y < G.area.y) fr->fb.y = G.area.y;
			x->cw = geo.width; x->ch = geo.height;
			a = (struct wlr_box){ fr->fb.x + FLOAT_B, fr->fb.y + FLOAT_TH, geo.width, geo.height };
			if (h > G.area.height || w > G.area.width) {    /* too big for the screen: ask the app to shrink */
				if (h > G.area.height) { fr->fb.height = G.area.height; fr->fb.y = G.area.y; }
				if (w > G.area.width) { fr->fb.width = G.area.width; fr->fb.x = G.area.x; }
				a = (struct wlr_box){ fr->fb.x + FLOAT_B, fr->fb.y + FLOAT_TH, fr->fb.width - 2 * FLOAT_B, fr->fb.height - FLOAT_TH - FLOAT_B };
				x->cw = -1;
			}
			ui_float_frame(fr);
		}
		if (fr->floating && v == fr && geo.width > 0 && x->cw > 0 && v->xdg->base->current.configure_serial >= x->serial && (geo.width > x->cw + 2 || geo.height > x->ch + 2)) {
			/* the app has a minimum size bigger than the pop-up: grow the frame around it */
			if (geo.width > x->cw) fr->fb.width = geo.width + 2 * FLOAT_B;
			if (geo.height > x->ch) fr->fb.height = geo.height + FLOAT_TH + FLOAT_B;
			x->cw = geo.width; x->ch = geo.height;
			a = (struct wlr_box){ fr->fb.x + FLOAT_B, fr->fb.y + FLOAT_TH, geo.width, geo.height };
			ui_float_frame(fr);
		}
		int px = a.x, py = a.y;
		if (v->parent) {                        /* dialog: keep its size, centre it */
			int w = geo.width, h = geo.height;
			if (w > a.width || h > a.height) {
				int nw = w > a.width ? a.width : w, nh = h > a.height ? a.height : h;
				if (x->cw != nw || x->ch != nh) { wlr_xdg_toplevel_set_size(v->xdg, nw, nh); x->cw = nw; x->ch = nh; }
				w = nw; h = nh;
			}
			px = a.x + (a.width - w) / 2; py = a.y + (a.height - h) / 2;
		} else {
			double k = v->lowk = fr->floating ? 1 : cfg_lowk(v);
			int aw = (int)(a.width * k + 0.5), ah = (int)(a.height * k + 0.5);
			if (x->cw != aw || x->ch != ah) {
				x->serial = wlr_xdg_toplevel_set_size(v->xdg, aw, ah);
				x->cw = aw; x->ch = ah;
			}
			/* fixed-size windows that refuse to fill the screen: centre them */
			if (geo.width > 0 && geo.width / k < a.width - 8) px = a.x + (a.width - geo.width / k) / 2;
			if (geo.height > 0 && geo.height / k < a.height - 8) py = a.y + (a.height - geo.height / k) / 2;
		}
		wlr_scene_node_set_position(&v->tree->node, px, py);   /* the scene tree already shifts by -geometry */
	} else if (v->xs) {
		int px = a.x, py = a.y, w = a.width, h = a.height;
		if (v->parent) {
			w = v->xs->width < a.width ? v->xs->width : a.width;
			h = v->xs->height < a.height ? v->xs->height : a.height;
			px = a.x + (a.width - w) / 2; py = a.y + (a.height - h) / 2;
		}
		if (x->cw != w || x->ch != h || v->xs->x != px || v->xs->y != py) {
			wlr_xwayland_surface_configure(v->xs, px, py, w, h);
			x->cw = w; x->ch = h;
		}
		if (v->tree) wlr_scene_node_set_position(&v->tree->node, px, py);
	}
}

void view_float_detach(struct view *v) {
	if (!v->ftree) return;
	if (v->tree && v->tree->node.parent == v->ftree) wlr_scene_node_reparent(&v->tree->node, G.t_apps);
	struct view *o; wl_list_for_each(o, &G.views, link)
		if (o != v && o->tree && o->tree->node.parent == v->ftree) wlr_scene_node_reparent(&o->tree->node, G.t_apps);
	wlr_scene_node_destroy(&v->ftree->node);
	v->ftree = NULL; v->frame = NULL;
}
static void float_clamp(struct view *v) {
	struct wlr_box *b = &v->fb, a = G.area;
	if (b->width > a.width) b->width = a.width;
	if (b->height > a.height) b->height = a.height;
	if (b->width < 260) b->width = 260;
	if (b->height < 180) b->height = 180;
	if (b->x < a.x - b->width + 120) b->x = a.x - b->width + 120;
	if (b->x > a.x + a.width - 120) b->x = a.x + a.width - 120;
	if (b->y < a.y) b->y = a.y;
	if (b->y > a.y + a.height - FLOAT_TH) b->y = a.y + a.height - FLOAT_TH;
}
void view_set_floating(struct view *v, bool on) {
	v = view_root(v);
	if (!v || v->floating == on) { if (v && on) { v->minimized = false; views_arrange(); view_focus(v); } return; }
	v->floating = on; v->minimized = false;
	if (on) {
		if (!v->fb.width) {
			int w = G.area.width * 0.58, h = G.area.height * 0.72;
			struct view *o; int n = 0; wl_list_for_each(o, &G.views, link) if (o != v && o->floating && o->mapped) n++;
			v->fb = (struct wlr_box){ G.area.x + (G.area.width - w) / 2 + n * 28, G.area.y + (G.area.height - h) / 2 + n * 28, w, h };
		}
		float_clamp(v);
		if (v->type == VIEW_XDG) { wlr_xdg_toplevel_set_maximized(v->xdg, false); wlr_xdg_toplevel_set_tiled(v->xdg, 0); }
		else if (v->xs) wlr_xwayland_surface_set_maximized(v->xs, false);
	} else {
		view_float_detach(v);
		if (v->type == VIEW_XDG) { wlr_xdg_toplevel_set_maximized(v->xdg, true);
			wlr_xdg_toplevel_set_tiled(v->xdg, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT); }
		else if (v->xs) wlr_xwayland_surface_set_maximized(v->xs, true);
	}
	vx_of(v)->cw = -1;
	views_arrange();
	view_focus(v);
}
void view_float_moved(struct view *v) { float_clamp(v); views_arrange(); }

static void views_arrange_inner(void);
/* the open apps for other programs (AllShare Play): $XDG_RUNTIME_DIR/goya-views, one line per app:
 * app id <TAB> name <TAB> x y w h of its picture on the screen <TAB> 1 when it can be seen */
static void views_publish(void) {
	const char *rd = getenv("XDG_RUNTIME_DIR"); if (!rd) return;
	char p[300], tmp[310]; snprintf(p, sizeof p, "%s/goya-views", rd); snprintf(tmp, sizeof tmp, "%s.tmp", p);
	FILE *f = fopen(tmp, "w"); if (!f) return;
	struct view *act = view_active(), *v;
	wl_list_for_each(v, &G.views, link) {
		if (!v->mapped || v->parent) continue;
		struct wlr_box b = G.area; bool vis = G.mode == MODE_APP && v == act;
		if (v->floating) { b = (struct wlr_box){ v->fb.x + FLOAT_B, v->fb.y + FLOAT_TH, v->fb.width - 2 * FLOAT_B, v->fb.height - FLOAT_TH - FLOAT_B }; vis = !v->minimized; }
		const char *id = v->app ? v->app->id : (v->type == VIEW_XDG && v->xdg->app_id ? v->xdg->app_id : "app");
		fprintf(f, "%s\t%s\t%d %d %d %d\t%d\n", id, view_title(v), b.x, b.y, b.width, b.height, vis ? 1 : 0);
	}
	fclose(f); rename(tmp, p);
}
/* AllShare Play: where an app's picture is, and whether it can be seen */
bool view_box_by_id(const char *id, struct wlr_box *out, bool *visible) {
	struct view *act = view_active(), *v;
	wl_list_for_each(v, &G.views, link) {
		if (!v->mapped || v->parent) continue;
		const char *vid = v->app ? v->app->id : (v->type == VIEW_XDG && v->xdg->app_id ? v->xdg->app_id : "app");
		if (strcmp(vid, id)) continue;
		struct wlr_box b = G.area; bool vis = G.mode == MODE_APP && v == act;
		if (v->floating) { b = (struct wlr_box){ v->fb.x + FLOAT_B, v->fb.y + FLOAT_TH, v->fb.width - 2 * FLOAT_B, v->fb.height - FLOAT_TH - FLOAT_B }; vis = !v->minimized; }
		*out = b; *visible = vis && !G.blanked && !lock_active();
		return true;
	}
	return false;
}
void views_arrange(void) {
	views_arrange_inner();
	views_publish();
}
static void views_arrange_inner(void) {
	struct view *act = view_active();
	struct view *v;
	bool float_vis = false;
	wl_list_for_each(v, &G.views, link) {
		if (!v->mapped || !v->tree) continue;
		struct view *r = view_root(v);
		if (r->floating) {
			if (!r->ftree) { r->ftree = wlr_scene_tree_create(G.t_float); r->frame = NULL; }
			if (v->tree->node.parent != r->ftree) wlr_scene_node_reparent(&v->tree->node, r->ftree);
			if (v == r) ui_float_frame(r);
			bool vis = !r->minimized;
			wlr_scene_node_set_enabled(&r->ftree->node, vis);
			wlr_scene_node_set_enabled(&v->tree->node, true);
			view_place(v);
			if (vis) float_vis = true;
			struct vx *x = vx_of(v);
			if (v->type == VIEW_XDG && x->suspended == vis) { wlr_xdg_toplevel_set_suspended(v->xdg, !vis); x->suspended = !vis; }
			continue;
		}
		if (v->tree->node.parent != G.t_apps) wlr_scene_node_reparent(&v->tree->node, G.t_apps);
		view_place(v);
		bool show = G.mode == MODE_APP && r == act;
		wlr_scene_node_set_enabled(&v->tree->node, show);
		struct vx *x = vx_of(v);
		if (v->type == VIEW_XDG && x->suspended == show) {
			wlr_xdg_toplevel_set_suspended(v->xdg, !show);
			x->suspended = !show;
		}
	}
	wlr_scene_node_set_enabled(&G.t_unmanaged->node, G.mode == MODE_APP || float_vis);
}

/* ------------------------------------------------------------------ xdg toplevels */
struct xview { struct view v; struct vx x; };
static struct vx *vx_of(struct view *v) { return &((struct xview *)v)->x; }

static struct view *view_from_xdg(struct wlr_xdg_toplevel *t) {
	struct view *v;
	if (!t) return NULL;
	wl_list_for_each(v, &G.views, link) if (v->xdg == t) return v;
	return NULL;
}

static void xdg_map(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, map);
	v->mapped = true;
	view_get_pid(v);
	v->parent = view_from_xdg(v->xdg->parent);
	if (!v->parent && !v->floating) {
		wlr_xdg_toplevel_set_maximized(v->xdg, true);
		wlr_xdg_toplevel_set_tiled(v->xdg, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
	}
	if (G.kiosk && !v->parent && !v->floating) {   /* the other environment covers the whole second desktop */
		v->fs = true; wlr_xdg_toplevel_set_fullscreen(v->xdg, true);
		wlr_xdg_toplevel_set_size(v->xdg, G.W, G.H); wlr_xdg_surface_schedule_configure(v->xdg->base);
	}
	v->app = app_match(v->xdg->app_id, NULL);
	wlr_log(WLR_INFO, "map xdg app_id=%s title=%s pid=%d app=%s", v->xdg->app_id, v->xdg->title, v->pid,
		v->app ? v->app->id : "-");
	ui_view_mapped(v);
}
/* alpha5: the first-boot setup: if its window is gone while the setup is not finished, it opens again (once, after
 * a second, only when no setup window is left) */
static struct wl_event_source *setup_timer;
static int setup_check(void *d) {
	(void)d;
	if (access("/var/lib/tabwiz/firstboot", F_OK) != 0) return 0;
	struct view *v; wl_list_for_each(v, &G.views, link) if (v->mapped && !v->parent) return 0;
	spawn("exec goya-setup");
	return 0;
}
static void setup_watch(void) {
	if (!setup_timer) setup_timer = wl_event_loop_add_timer(G.loop, setup_check, NULL);
	wl_event_source_timer_update(setup_timer, 1200);
}
static void xdg_unmap(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, unmap);
	v->mapped = false;
	view_float_detach(v);
	ui_view_gone(v);
	if (G.setup && !v->parent) setup_watch();
}
static void xdg_commit(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, commit);
	if (v->xdg->base->initial_commit) {
		struct vx *x = vx_of(v);
		if (v->xdg->parent) wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
		else if (ui_pending_float()) {          /* a mini app from the tray: a pop-up at the app's own size */
			x->serial = wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
			x->cw = x->ch = 0;
			v->floating = true; v->fb = (struct wlr_box){ 0 };
		} else {
			wlr_xdg_toplevel_set_maximized(v->xdg, true);
			double k = v->lowk = cfg_lowk(v);
			x->cw = (int)(G.area.width * k + 0.5); x->ch = (int)(G.area.height * k + 0.5);
			wlr_xdg_toplevel_set_size(v->xdg, x->cw, x->ch);
		}
		wlr_xdg_toplevel_set_wm_capabilities(v->xdg, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
		return;
	}
	if (v->mapped) { view_place(v); lowres_apply(v); }
}
static void xdg_req_fs(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, req_fullscreen);
	if (!v->xdg->base->initialized) return;
	v->fs = (G.kiosk && !v->parent) || (v->xdg->requested.fullscreen && !v->floating);
	wlr_xdg_toplevel_set_fullscreen(v->xdg, v->fs);
	if (v->mapped) view_place(v);
	wlr_xdg_surface_schedule_configure(v->xdg->base);
	ui_apply(); schedule_frame();
}
/* full screen apps (games): the whole screen; a swipe up from the bottom edge shows the system bar for 4 s */
static double peek_until; static struct wl_event_source *peek_timer;
static int peek_end(void *d) { ui_apply(); schedule_frame(); return 0; }
bool fs_hides_bar(void) {
	if (G.mode != MODE_APP || now_ms() < peek_until) return false;
	struct view *v; wl_list_for_each(v, &G.views, link) if (v->mapped && !v->floating && !v->minimized) return v->fs;
	return false;
}
void fs_peek(void) {
	peek_until = now_ms() + 4000;
	if (!peek_timer) peek_timer = wl_event_loop_add_timer(G.loop, peek_end, NULL);
	wl_event_source_timer_update(peek_timer, 4050);
	ui_apply(); schedule_frame();
}
static void xdg_req_max(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, req_maximize);
	if (v->xdg->base->initialized) wlr_xdg_surface_schedule_configure(v->xdg->base);
}
static void xdg_destroy(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, destroy);
	wl_list_remove(&v->map.link); wl_list_remove(&v->unmap.link); wl_list_remove(&v->commit.link);
	wl_list_remove(&v->destroy.link); wl_list_remove(&v->req_fullscreen.link); wl_list_remove(&v->req_maximize.link);
	wl_list_remove(&v->link);
	struct view *o; wl_list_for_each(o, &G.views, link) if (o->parent == v) o->parent = NULL;
	if (v->kill_timer) wl_event_source_remove(v->kill_timer);
	if (v->thumb) wlr_buffer_drop(v->thumb);
	ui_view_gone(v);
	free(v);
}

static void server_new_xdg_toplevel(struct wl_listener *l, void *d) {
	struct wlr_xdg_toplevel *t = d;
	struct xview *xv = calloc(1, sizeof *xv);
	struct view *v = &xv->v;
	v->type = VIEW_XDG; v->xdg = t;
	v->tree = wlr_scene_xdg_surface_create(G.t_apps, t->base);
	v->tree->node.data = v;
	t->base->data = v->tree;
	wlr_scene_node_set_enabled(&v->tree->node, false);
	wl_list_insert(G.views.prev, &v->link);
	v->map.notify = xdg_map; wl_signal_add(&t->base->surface->events.map, &v->map);
	v->unmap.notify = xdg_unmap; wl_signal_add(&t->base->surface->events.unmap, &v->unmap);
	v->commit.notify = xdg_commit; wl_signal_add(&t->base->surface->events.commit, &v->commit);
	v->destroy.notify = xdg_destroy; wl_signal_add(&t->events.destroy, &v->destroy);
	v->req_fullscreen.notify = xdg_req_fs; wl_signal_add(&t->events.request_fullscreen, &v->req_fullscreen);
	v->req_maximize.notify = xdg_req_max; wl_signal_add(&t->events.request_maximize, &v->req_maximize);
}

/* popups */
struct popup { struct wlr_xdg_popup *p; struct wl_listener commit, destroy; };
static void popup_commit(struct wl_listener *l, void *d) {
	struct popup *pp = wl_container_of(l, pp, commit);
	struct wlr_scene_tree *pt = pp->p->base->data;
	double k = surface_lowk(pp->p->base->surface);
	if (!pp->p->base->initial_commit) {
		if (k < 1 && pt) {   /* lower resolution: the menu at its place and size on the full-size window */
			double px, py; wlr_xdg_popup_get_position(pp->p, &px, &py);
			wlr_scene_node_set_position(&pt->node, (int)(px / k), (int)(py / k));
			lowres_xdg_tree(pt, pp->p->base, k);
		}
		return;
	}
	int lx = 0, ly = 0;
	if (pt && pt->node.parent) wlr_scene_node_coords(&pt->node.parent->node, &lx, &ly);
	struct wlr_box box = { (int)(-lx * k), (int)(-ly * k), (int)(G.W * k), (int)(G.H * k) };
	wlr_xdg_popup_unconstrain_from_box(pp->p, &box);
	wlr_xdg_surface_schedule_configure(pp->p->base);
}
static void popup_destroy(struct wl_listener *l, void *d) {
	struct popup *pp = wl_container_of(l, pp, destroy);
	wl_list_remove(&pp->commit.link); wl_list_remove(&pp->destroy.link);
	free(pp);
}
static void server_new_xdg_popup(struct wl_listener *l, void *d) {
	struct wlr_xdg_popup *p = d;
	struct wlr_scene_tree *parent_tree = NULL;
	struct wlr_xdg_surface *px = wlr_xdg_surface_try_from_wlr_surface(p->parent);
	if (px) parent_tree = px->data;
	else {
		struct wlr_layer_surface_v1 *ls = wlr_layer_surface_v1_try_from_wlr_surface(p->parent);
		if (ls && ls->data) parent_tree = ((struct wlr_scene_layer_surface_v1 *)ls->data)->tree;
	}
	if (!parent_tree) return;
	p->base->data = wlr_scene_xdg_surface_create(parent_tree, p->base);
	struct popup *pp = calloc(1, sizeof *pp); pp->p = p;
	pp->commit.notify = popup_commit; wl_signal_add(&p->base->surface->events.commit, &pp->commit);
	pp->destroy.notify = popup_destroy; wl_signal_add(&p->events.destroy, &pp->destroy);
}

/* ------------------------------------------------------------------ layer shell */
struct layer {
	struct wl_list link;
	struct wlr_layer_surface_v1 *ls;
	struct wlr_scene_layer_surface_v1 *sl;
	struct wl_listener map, unmap, commit, destroy;
};

void layers_arrange(void) {
	if (!G.output) return;
	struct wlr_box full = { 0, 0, G.W, G.H - BAR_H }, usable = full;   /* layer surfaces sit above the system bar */
	for (int lvl = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY; lvl >= 0; lvl--) {
		struct layer *ly;
		wl_list_for_each(ly, &G.layers, link)
			if (ly->ls->initialized && (int)ly->ls->current.layer == lvl)
				wlr_scene_layer_surface_v1_configure(ly->sl, &full, &usable);
	}
	if (osk_visible()) {           /* the Samsung keyboard is up: the app gets the space above it (adjustResize) */
		int kb_y = G.H - BAR_H - (int)osk_height();
		if (usable.y + usable.height > kb_y) usable.height = kb_y - usable.y;
	}
	if (memcmp(&usable, &G.area, sizeof usable)) { G.area = usable; views_arrange(); }
}

static void layer_focus_update(void) {
	struct layer *ly, *want = NULL;
	wl_list_for_each(ly, &G.layers, link)
		if (ly->ls->surface->mapped && ly->ls->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
			&& ly->ls->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) want = ly;
	struct wlr_surface *s = want ? want->ls->surface : NULL;
	if (s == G.layer_focus) return;
	G.layer_focus = s;
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(G.seat);
	if (s && kb) { wlr_seat_keyboard_notify_enter(G.seat, s, kb->keycodes, kb->num_keycodes, &kb->modifiers); text_input_focus(s); }
	else if (!s) { struct view *v = view_active(); if (v && G.mode == MODE_APP) view_focus(v); else focus_clear(); }
}

static void layer_map(struct wl_listener *l, void *d) { layers_arrange(); layer_focus_update(); }
static void layer_unmap(struct wl_listener *l, void *d) { layers_arrange(); layer_focus_update(); }
static void layer_commit(struct wl_listener *l, void *d) {
	struct layer *ly = wl_container_of(l, ly, commit);
	if (ly->ls->initial_commit || ly->ls->current.committed) layers_arrange();
	if (ly->ls->current.committed & WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY) layer_focus_update();
}
static void layer_destroy(struct wl_listener *l, void *d) {
	struct layer *ly = wl_container_of(l, ly, destroy);
	wl_list_remove(&ly->map.link); wl_list_remove(&ly->unmap.link);
	wl_list_remove(&ly->commit.link); wl_list_remove(&ly->destroy.link);
	wl_list_remove(&ly->link);
	free(ly);
	layers_arrange(); layer_focus_update();
}
static void server_new_layer(struct wl_listener *l, void *d) {
	struct wlr_layer_surface_v1 *ls = d;
	if (!G.output) { wlr_layer_surface_v1_destroy(ls); return; }
	if (!ls->output) ls->output = G.output;
	struct wlr_scene_tree *parent;
	switch (ls->pending.layer) {
	case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
	case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM: parent = G.t_lbg; break;
	case ZWLR_LAYER_SHELL_V1_LAYER_TOP: parent = G.t_ltop; break;
	default: parent = G.t_lover; break;
	}
	struct layer *ly = calloc(1, sizeof *ly);
	ly->ls = ls;
	ly->sl = wlr_scene_layer_surface_v1_create(parent, ls);
	ls->data = ly->sl;
	ly->map.notify = layer_map; wl_signal_add(&ls->surface->events.map, &ly->map);
	ly->unmap.notify = layer_unmap; wl_signal_add(&ls->surface->events.unmap, &ly->unmap);
	ly->commit.notify = layer_commit; wl_signal_add(&ls->surface->events.commit, &ly->commit);
	ly->destroy.notify = layer_destroy; wl_signal_add(&ls->events.destroy, &ly->destroy);
	wl_list_insert(&G.layers, &ly->link);
	wlr_log(WLR_INFO, "layer surface '%s' layer %d", ls->namespace, ls->pending.layer);
}

/* ------------------------------------------------------------------ xwayland */
struct unmanaged { struct wlr_xwayland_surface *xs; struct wlr_scene_tree *tree;
	struct wl_listener associate, dissociate, map, unmap, destroy, set_geometry, req_configure; };

static void um_map(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, map);
	u->tree = wlr_scene_subsurface_tree_create(G.t_unmanaged, u->xs->surface);
	wlr_scene_node_set_position(&u->tree->node, u->xs->x, u->xs->y);
	if (wlr_xwayland_or_surface_wants_focus(u->xs)) {
		struct wlr_keyboard *kb = wlr_seat_get_keyboard(G.seat);
		if (kb) wlr_seat_keyboard_notify_enter(G.seat, u->xs->surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
	}
}
static void um_unmap(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, unmap);
	if (u->tree) wlr_scene_node_destroy(&u->tree->node);
	u->tree = NULL;
	struct view *v = view_active();
	if (v && G.mode == MODE_APP && G.seat->keyboard_state.focused_surface == u->xs->surface) view_focus(v);
}
static void um_geom(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, set_geometry);
	if (u->tree) wlr_scene_node_set_position(&u->tree->node, u->xs->x, u->xs->y);
}
static void um_reqconf(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, req_configure);
	struct wlr_xwayland_surface_configure_event *e = d;
	wlr_xwayland_surface_configure(u->xs, e->x, e->y, e->width, e->height);
}
static void um_assoc(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, associate);
	u->map.notify = um_map; wl_signal_add(&u->xs->surface->events.map, &u->map);
	u->unmap.notify = um_unmap; wl_signal_add(&u->xs->surface->events.unmap, &u->unmap);
}
static void um_dissoc(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, dissociate);
	wl_list_remove(&u->map.link); wl_list_remove(&u->unmap.link);
}
static void um_destroy(struct wl_listener *l, void *d) {
	struct unmanaged *u = wl_container_of(l, u, destroy);
	wl_list_remove(&u->associate.link); wl_list_remove(&u->dissociate.link);
	wl_list_remove(&u->destroy.link); wl_list_remove(&u->set_geometry.link); wl_list_remove(&u->req_configure.link);
	free(u);
}

static struct view *view_from_xs(struct wlr_xwayland_surface *xs) {
	struct view *v;
	if (!xs) return NULL;
	wl_list_for_each(v, &G.views, link) if (v->xs == xs) return v;
	return NULL;
}

static void xv_map(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, map);
	v->tree = wlr_scene_subsurface_tree_create(G.t_apps, v->xs->surface);
	v->tree->node.data = v;
	v->mapped = true;
	v->pid = v->xs->pid;
	v->parent = view_from_xs(v->xs->parent);
	if (!v->parent) wlr_xwayland_surface_set_maximized(v->xs, true);
	v->app = app_match(v->xs->class, v->xs->instance);
	wlr_log(WLR_INFO, "map x11 class=%s title=%s pid=%d app=%s", v->xs->class, v->xs->title, v->pid,
		v->app ? v->app->id : "-");
	view_place(v);
	ui_view_mapped(v);
}
static void xv_unmap(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, unmap);
	v->mapped = false;
	view_float_detach(v);
	if (v->tree) wlr_scene_node_destroy(&v->tree->node);
	v->tree = NULL;
	ui_view_gone(v);
}
static void xv_assoc(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, associate);
	v->map.notify = xv_map; wl_signal_add(&v->xs->surface->events.map, &v->map);
	v->unmap.notify = xv_unmap; wl_signal_add(&v->xs->surface->events.unmap, &v->unmap);
}
static void xv_dissoc(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, dissociate);
	wl_list_remove(&v->map.link); wl_list_remove(&v->unmap.link);
}
static void xv_reqconf(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, req_configure);
	struct wlr_xwayland_surface_configure_event *e = d;
	if (!v->mapped) { wlr_xwayland_surface_configure(v->xs, e->x, e->y, e->width, e->height); return; }
	vx_of(v)->cw = -1;                          /* force our geometry again */
	view_place(v);
}
static void xv_activate(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, req_activate);
	if (v->mapped && G.mode == MODE_APP) view_focus(v);
}
static void xv_destroy(struct wl_listener *l, void *d) {
	struct view *v = wl_container_of(l, v, destroy);
	wl_list_remove(&v->associate.link); wl_list_remove(&v->dissociate.link);
	wl_list_remove(&v->destroy.link); wl_list_remove(&v->req_configure.link); wl_list_remove(&v->req_activate.link);
	wl_list_remove(&v->link);
	struct view *o; wl_list_for_each(o, &G.views, link) if (o->parent == v) o->parent = NULL;
	if (v->kill_timer) wl_event_source_remove(v->kill_timer);
	if (v->thumb) wlr_buffer_drop(v->thumb);
	ui_view_gone(v);
	free(v);
}

static void xwl_surface(struct wl_listener *l, void *d) {
	struct wlr_xwayland_surface *xs = d;
	if (xs->override_redirect) {
		struct unmanaged *u = calloc(1, sizeof *u); u->xs = xs;
		u->associate.notify = um_assoc; wl_signal_add(&xs->events.associate, &u->associate);
		u->dissociate.notify = um_dissoc; wl_signal_add(&xs->events.dissociate, &u->dissociate);
		u->destroy.notify = um_destroy; wl_signal_add(&xs->events.destroy, &u->destroy);
		u->set_geometry.notify = um_geom; wl_signal_add(&xs->events.set_geometry, &u->set_geometry);
		u->req_configure.notify = um_reqconf; wl_signal_add(&xs->events.request_configure, &u->req_configure);
		return;
	}
	struct xview *xv = calloc(1, sizeof *xv);
	struct view *v = &xv->v;
	v->type = VIEW_XWL; v->xs = xs;
	wl_list_insert(G.views.prev, &v->link);
	v->associate.notify = xv_assoc; wl_signal_add(&xs->events.associate, &v->associate);
	v->dissociate.notify = xv_dissoc; wl_signal_add(&xs->events.dissociate, &v->dissociate);
	v->destroy.notify = xv_destroy; wl_signal_add(&xs->events.destroy, &v->destroy);
	v->req_configure.notify = xv_reqconf; wl_signal_add(&xs->events.request_configure, &v->req_configure);
	v->req_activate.notify = xv_activate; wl_signal_add(&xs->events.request_activate, &v->req_activate);
}

static void xwl_is_ready(struct wl_listener *l, void *d) {
	wlr_log(WLR_INFO, "Xwayland ready on %s", G.xwayland->display_name);
	wlr_xwayland_set_seat(G.xwayland, G.seat);
}

void views_init(void) {
	G.xdg_shell = wlr_xdg_shell_create(G.display, 6);
	new_xdg_toplevel.notify = server_new_xdg_toplevel;
	wl_signal_add(&G.xdg_shell->events.new_toplevel, &new_xdg_toplevel);
	new_xdg_popup.notify = server_new_xdg_popup;
	wl_signal_add(&G.xdg_shell->events.new_popup, &new_xdg_popup);
	G.layer_shell = wlr_layer_shell_v1_create(G.display, 4);
	new_layer.notify = server_new_layer;
	wl_signal_add(&G.layer_shell->events.new_surface, &new_layer);
}

void views_xwayland_hook(void) {
	if (!G.xwayland) return;
	xwl_new_surface.notify = xwl_surface;
	wl_signal_add(&G.xwayland->events.new_surface, &xwl_new_surface);
	xwl_ready.notify = xwl_is_ready;
	wl_signal_add(&G.xwayland->events.ready, &xwl_ready);
}
