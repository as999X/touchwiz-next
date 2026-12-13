/* Goya Desktop - a small touch-first Wayland desktop for the Galaxy Tab 3 Lite (goyawifi).
 * One process: wlroots compositor + home screen + gestures + recents + control center. */
#ifndef GOYA_H
#define GOYA_H
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <cairo.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/xwayland.h>
#include <wlr/util/log.h>

#define BAR_H 48             /* system bar at the bottom (back/home/recents ... clock) */
#define MAX_APPS 256

enum mode { MODE_HOME, MODE_APP, MODE_DRAWER };

/* ---------- apps (.desktop entries) ---------- */
struct app {
	char *id;        /* desktop file name without .desktop */
	char *name;
	char *exec;
	char *icon;
	char *wmclass;
	char *cats;       /* Categories of the .desktop file */
	bool terminal;
	bool not_samsung;       /* not one of the tablet's own apps (hidden in Apps unless the user installed it) */
	cairo_surface_t *tile;  /* rendered rounded icon tile (ICON px) */
	double tr, tg, tb;      /* tile colour */
};
extern struct app *apps[MAX_APPS];
extern int n_apps;
void apps_load(void);
void apps_reload(void);
struct app *app_find(const char *id);
struct app *app_match(const char *app_id, const char *wmclass);
cairo_surface_t *icon_load(const char *name, int size);
cairo_surface_t *icon_load_theme(const char *theme, const char *name, int size);
cairo_surface_t *image_load(const char *path, int w, int h, bool cover);
cairo_surface_t *image_load_full(const char *path);

/* ---------- imported TouchWiz artwork + system sounds (tw.c) ---------- */
struct np { cairo_surface_t *s; int x0, x1, y0, y1, pl, pt, pr, pb; };
bool tw_on(void);
cairo_surface_t *icon_pack_app(const char *pack, const char *id, const char *icon, int size);   /* Themes app icon pack */
cairo_surface_t *tw_img(const char *name);          /* "launcher/ic_allapps"; NULL when not imported */
struct np *tw_np(const char *name);                  /* nine-patch */
const char *tw_path(const char *rel);                /* file inside the imported set, or NULL */
void np_paint(cairo_t *cr, struct np *n, double x, double y, double w, double h);
bool tw_fill(cairo_t *cr, const char *name, double x, double y, double w, double h);       /* stretch */
bool tw_put(cairo_t *cr, const char *name, double x, double y);                            /* natural size */
bool tw_fit(cairo_t *cr, const char *name, double x, double y, double w, double h);       /* keep aspect, centred */
bool tw_9(cairo_t *cr, const char *name, double x, double y, double w, double h);         /* nine-patch or stretch */
bool tw_9pad(cairo_t *cr, const char *name, double x, double y, double w, double h);      /* content box = given box */
bool tw_tint(cairo_t *cr, const char *name, double x, double y, double r, double g, double b, double a);
void sound_play(const char *event);

/* ---------- views (application windows) ---------- */
enum view_type { VIEW_XDG, VIEW_XWL };
struct view {
	struct wl_list link;            /* G.views, most recently used first */
	enum view_type type;
	struct wlr_xdg_toplevel *xdg;
	struct wlr_xwayland_surface *xs;
	struct wlr_scene_tree *tree;
	struct view *parent;            /* dialogs */
	struct app *app;
	pid_t pid;
	bool mapped;
	struct wlr_buffer *thumb;       /* half-size snapshot for recents */
	struct wl_event_source *kill_timer;
	/* pop-up (floating) window: frame + window live in ftree inside G.t_float */
	bool floating, minimized;
	bool fs;                         /* the app asked for the whole screen (games): no system bar */
	double lowk;                     /* alpha5: lower resolution (Settings > Display): the app draws at lowk of the screen, shown full size */
	struct wlr_box fb;               /* frame box, logical */
	struct wlr_scene_tree *ftree;
	struct wlr_scene_buffer *frame;
	struct wl_listener map, unmap, commit, destroy, req_fullscreen, req_maximize,
		associate, dissociate, req_configure, req_activate, set_title;
};
void views_init(void);
bool fs_hides_bar(void);        /* the app on top is full screen and the bar is not peeking */
void fs_peek(void);             /* swipe from the bottom edge: the bar for 4 s */
struct view *view_active(void);          /* top root view (the app in front) */
struct view *view_root(struct view *v);
double surface_lowk(struct wlr_surface *s);   /* the resolution factor of the app a surface belongs to (1 = full) */
struct wlr_surface *view_surface(struct view *v);
const char *view_title(struct view *v);
void view_focus(struct view *v);
void view_close(struct view *v);
void views_arrange(void);                 /* sizes + visibility for the current mode */
struct wlr_buffer *tree_snapshot(struct wlr_scene_tree *t, const void *skip);
struct wlr_buffer *trees_snapshot(struct wlr_scene_tree **ts, int nts, const void *skip, double k);
struct wlr_buffer *view_snapshot(struct view *v, double scale);
int views_roots(struct view **out, int max);
void view_take_thumb(struct view *v);
void focus_clear(void);
void view_set_floating(struct view *v, bool on);
void view_float_detach(struct view *v);
void view_float_moved(struct view *v);       /* after changing v->fb */
#define FLOAT_TH 46                       /* pop-up title bar height (Samsung mini app: 54 at 1280 px) */
#define FLOAT_B 5                         /* pop-up border */
void ui_float_frame(struct view *v);
bool ui_pending_float(void);              /* the app being started is a mini app (pop-up) */       /* (re)paint a pop-up window frame */
void layers_arrange(void);

/* ---------- small cairo-backed wlr_buffer ---------- */
struct cbuf {
	struct wlr_buffer base;
	cairo_surface_t *cs;
};
struct cbuf *cbuf_create(int w, int h);
cairo_t *cbuf_cairo(struct cbuf *b);
struct wlr_buffer *cbuf_from_surface(cairo_surface_t *cs);

/* ---------- tweens ---------- */
typedef void (*tween_done_fn)(void *data);
void tween(double *val, double to, int ms, tween_done_fn done, void *data);
enum { EASE_OUT, EASE_LINEAR, EASE_INOUT, EASE_DECEL, EASE_OVERSHOOT, EASE_SPRING };
void tween_ease(double *val, double to, int ms, int ease, tween_done_fn done, void *data);
void tween_stop(double *val);
bool tweens_active(void);
double now_ms(void);
void schedule_frame(void);

/* ---------- ui ---------- */
void ui_init(void);
void ui_relayout(void);                   /* output size changed */
void ui_apply(void);
void ui_screen_fade_out(tween_done_fn done);
void ui_screen_fade(int v);                      /* push animated values to the scene */
void ui_set_mode(enum mode m);
void ui_status_update(void);
void ui_wallpaper_reload(void);
/* touch handling by the shell; return true if consumed */
bool ui_touch_down(int id, double x, double y, uint32_t t);
void ui_touch_motion(int id, double x, double y, uint32_t t);
void ui_touch_up(int id, uint32_t t);
void ui_view_mapped(struct view *v);
void ui_view_gone(struct view *v);
void ui_ram_warn(struct view *v, long mb);
void cache_keep_init(void);   /* cachekeep.c: ~/.cache kept up to Settings > Storage (2 GB) */
void ui_go_home(void);
void ui_go_recents(void);
void ui_notify_event(void);
void ui_toast(const char *msg);
void ui_power_menu(void);
void ui_volume_key(int dir);
void ui_back_key(void);
void ui_bar_redraw(void);
/* lock screen (lock.c) */
void lock_init(void);
void lock_relayout(void);
void lock_show(void);
bool lock_active(void);
void lock_apply(void);
void lock_touch_down(double x, double y);
void lock_touch_motion(double x, double y);
void lock_touch_up(void);
void lock_wake(void);
bool lock_back(void);
void lock_key(uint32_t sym, const char *utf8);   /* a hardware key while locked */
void lock_greeter_start(void);                     /* goya-desktop --greeter: the login screen */
void lock_bar_update(void);
void ui_lock_bar(cairo_t *cr, int w, bool ime);   /* the system bar as the lock screen shows it */
bool ui_power_open(void); void ui_power_close(void);
bool ui_overlay_open(void);                  /* a shell panel / menu is open over the apps */
void ui_launch_cmd(const char *cmd);         /* test hook */
void ui_launch_id(const char *id);          /* open an app by desktop id (lock screen shortcuts) */

/* ---------- input ---------- */
void input_init(void);
void send_key(uint32_t keycode);
void touch_down_at(int id, double x, double y, uint32_t t);
void touch_motion_at(int id, double x, double y, uint32_t t);
void touch_up_id(int id, uint32_t t);
struct wlr_keyboard *input_cast_keyboard(void);
/* AllShare Play (cast.c) */
void cast_init(void);
void cast_output(struct wlr_output *o);
void cast_output_gone(void);
bool cast_active(void);
bool view_box_by_id(const char *id, struct wlr_box *b, bool *visible);
void text_input_init(void);
void text_input_focus(struct wlr_surface *s);


/* ---------- Samsung keyboard (kbd.c) + on-screen keyboard for apps (osk.c) ---------- */
enum { KB_SHIFT = 1, KB_SYM, KB_DEL, KB_ENTER, KB_SET, KB_CLIP, KB_PAGE, KB_CTRL, KB_ALT, KB_MSHIFT, KB_FN };
#define KB_KEY 1000   /* code KB_KEY + linux keycode: Esc, Tab, Del, arrows, F1..F12 of the extra row */
struct kb_key { double x, y, w, h; int code; const char *t, *hint; };
struct kb {
	int mode;                /* 0 text, 1 URL (/ : www.), 2 e-mail (@ .com) */
	int enter;               /* label of the enter key: 0 Done, 1 Go, 2 Next, 3 new line icon, 4 search icon */
	bool shift, caps, sym; int page, lang, down;
	bool extra, fnrow, ctrl, alt, mshift;   /* PC keys row (Settings > Samsung keyboard > PC keys): Fn shows F1..F12 */
	struct kb_key k[80]; int n;
	int style; bool dark;    /* alpha5: 0 Samsung, 1 GNOME (squeekboard / Phosh), 2 Plasma (Maliit / Plasma Mobile) */
};
double kb_height(void);
double kb_extra_h(const struct kb *k);   /* height of the PC keys row, 0 when off */
void kb_draw(cairo_t *cr, struct kb *k, double y0, double w);
int kb_hit(struct kb *k, double x, double y);
const char *kb_text(struct kb *k, int i, char *buf, size_t n);
int kb_langs(int *out, int max);
const char *kb_lang_name(int lang);
const char *kb_upper(const char *t, char *buf, size_t n);
void boot_start(void);                    /* Samsung boot animation as the loading screen (boot.c) */
bool boot_active(void);
void osk_init(void);
bool osk_visible(void);
double osk_height(void);                  /* 0 when hidden */
void osk_show(bool on);
bool osk_touch_down(double x, double y);  /* true if the touch is on the keyboard */
void osk_touch_motion(double x, double y);
void osk_touch_up(void);
void osk_relayout(void);
void osk_frame(void);                     /* follow the slide animation */
void osk_text_input(bool enabled, int purpose, int hint);   /* from im.c */
bool osk_native(void);                    /* the compositor keyboard is used (not squeekboard) */
bool text_input_commit(const char *s);    /* type text into the focused text field; false if none */
void text_input_delete(int before);

/* ---------- notifications (org.freedesktop.Notifications) ---------- */
struct notif { uint32_t id; char app[64], icon[256], summary[256], body[512], desktop[128]; bool has_default, quiet; double t; cairo_surface_t *img; };
#define MAX_NOTIF 24
extern struct notif notifs[MAX_NOTIF];
extern int n_notifs;
void notify_init(void);
/* the app that plays sound now (MPRIS): lock screen and notification panel */
struct media_now { bool on, prev, next; int state; char player[160], app[96], desktop[96], title[256], artist[200], art[400]; };
extern struct media_now MEDIA;
void media_cmd(const char *method);   /* "PlayPause", "Next", "Previous" */
void lock_media_changed(void);
void notify_dismiss(int idx, bool invoke_default);
void notify_clear_all(void);
void lock_notify_changed(void);          /* the lock screen's notifications widget follows the list */

/* ---------- misc ---------- */
pid_t spawn(const char *cmd);
pid_t spawn_out(char *const argv[], int *out);   /* stdout on a non-blocking pipe */
/* the weather of the home screen widget, for the lock screen */
bool ui_weather_now(double *temp, char *unit, char *city, size_t cn, int *code);
void ui_weather_icon(cairo_t *cr, double x, double y, double s);
typedef void (*cmd_done_fn)(const char *out, void *data);
void run_cmd(const char *cmd, cmd_done_fn cb, void *data);
void cfg_save(void);
const char *cfg_get(const char *key, const char *def);
void cfg_set(const char *key, const char *val);
void set_rotation(int deg);
void screen_blank(bool off);
void idle_reset(void);
int write_sysfs(const char *path, const char *val);
int backlight_get(int *max);
void backlight_set(int v);
void views_xwayland_hook(void);
void input_replay_tap(double x, double y);

struct goya {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	struct wlr_output_layout *layout;
	struct wlr_output *output;
	struct wlr_scene_output *scene_output;
	int W, H;                         /* logical (transformed) size */
	int rotation;                     /* 0/90/180/270 */

	/* scene layers, bottom to top */
	struct wlr_scene_tree *t_bg, *t_lbg, *t_home, *t_apps, *t_unmanaged, *t_float, *t_ltop, *t_ui, *t_lover;

	struct wlr_xdg_shell *xdg_shell;
	struct wlr_layer_shell_v1 *layer_shell;
	struct wlr_xwayland *xwayland;
	struct wlr_idle_inhibit_manager_v1 *idle_inhibit;
	struct wl_list views;
	struct wl_list layers;

	struct wlr_seat *seat;
	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *xcursor;
	bool has_pointer;
	struct wlr_keyboard vkbd;          /* our own keyboard: back key, keymap for clients */

	enum mode mode;
	struct wlr_box area;               /* app area (logical) */
	bool blanked;
	bool setup;       /* 1.0-alpha5: the first-boot setup: only goya-setup, no home screen, bar, gestures or other apps */
	bool kiosk;       /* AllShare's second desktop with another environment: its windows fill the screen, no TabWizDE around them */
	bool greeter;     /* --greeter: the login manager for greetd (lock screen look, users, sessions) */
	struct wl_event_source *idle_timer, *status_timer, *mem_timer;
	struct wlr_surface *layer_focus;
};
extern struct goya G;
extern bool goya_dbg;
#define DBG(...) do { if (goya_dbg) wlr_log(WLR_INFO, __VA_ARGS__); } while (0)

#endif

/* languages: lib/tw_i18n.c, built into the desktop too */
const char *tw_tr(const char *english);
const char *tw_lang(void);
void tw__i18n_init(const char *app_id);
