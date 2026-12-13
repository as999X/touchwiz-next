/* libtw — the shared TabWizDE app library (C).
 * One small library for every TabWizDE app: a Wayland window drawn with cairo, touch / mouse / keyboard input
 * in "immediate mode" (the app draws its whole window in one function and asks "was this box tapped?"),
 * the imported TouchWiz pictures, text, HTTP, JSON and video. No GTK, no Python: an open app costs a few MB.
 *
 * Usage:
 *   static void frame(cairo_t *cr, int w, int h) { ... tw_button(...) ... }
 *   int main(int c, char **v) { if (!tw_init(c, v, "goya-x", "Title")) return 1; tw_run(frame); }
 */
#pragma once
#include <cairo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ window and loop */
bool tw_init(int argc, char **argv, const char *app_id, const char *title);
void tw_run(void (*frame)(cairo_t *cr, int w, int h));
void tw_redraw(void);                     /* draw again (cheap: frames only when something changed) */
void tw_animate(void);                    /* call from frame() while something moves: one more frame next vsync */
void tw_quit(void);
void tw_set_title(const char *t);
int tw_w(void);
int tw_h(void);
static inline bool tw_land(void) { return tw_w() > tw_h(); }
double tw_now(void);                      /* ms, monotonic */
void tw_on_close(bool (*cb)(void));       /* return false to keep the window */
void tw_on_back(bool (*cb)(void));        /* Back (Esc / system back): return true when handled */

/* timers, file descriptors, work from other threads */
unsigned tw_timer(int ms, bool repeat, void (*cb)(void *), void *ud);
void tw_timer_stop(unsigned id);
void tw_watch_fd(int fd, void (*cb)(int fd, void *ud), void *ud);
void tw_unwatch_fd(int fd);
void tw_post(void (*cb)(void *), void *ud);
const char *tw_app_id(void); const char *tw_app_title(void);
/* "this app plays sound" (MPRIS): state 1 playing, 2 paused, 0 stopped; art may be NULL; cb gets "PlayPause", "Play",
 * "Pause", "Next", "Previous" or "Stop" on the main thread (from the lock screen, the panel, headsets, other desktops) */
void tw_media_set(const char *title, const char *artist, cairo_surface_t *art, int state, bool prev, bool next, void (*cb)(const char *action));
void tw_media_poll(void);               /* call from a timer: the lock screen's buttons when not on the bus */
void tw_media_clear(void);              /* thread safe: cb runs on the main thread */
void tw_thread(void (*work)(void *), void (*done)(void *), void *ud);   /* work in a thread, done on the main thread */

/* ------------------------------------------------------------------ input (immediate mode) */
typedef struct { double x, y, w, h; } tw_rect;
static inline tw_rect tw_r(double x, double y, double w, double h) { tw_rect r = { x, y, w, h }; return r; }
static inline bool tw_in(tw_rect r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
int tw_id(const char *s, int n);          /* id from a string + number (list rows) */

bool tw_tap(int id, tw_rect r);           /* finger lifted inside r after a press inside r, no drag */
bool tw_held(int id, tw_rect r);          /* finger is down on r now (pressed look) */
bool tw_longpress(int id, tw_rect r);     /* once, 550 ms */
bool tw_drag(int id, tw_rect r, double *dx, double *dy);  /* r captured the finger and it moves: deltas since last frame */
bool tw_pointer(double *x, double *y);    /* where the finger / mouse is (false when up) */
bool tw_dragging(void);                   /* a scroll took the finger */

/* scroll area: returns the y offset to draw the content with; content drawn between begin and end is clipped */
double tw_scroll_begin(cairo_t *cr, int id, tw_rect r, double content_h);
void tw_scroll_end(cairo_t *cr);
void tw_scroll_to(int id, double y);
double tw_hscroll_begin(cairo_t *cr, int id, tw_rect r, double content_w);   /* horizontal */

/* layers: an overlay (menu, dialog) drawn last takes the touches inside its box; widgets under it ignore them */
void tw_layer_push(tw_rect r);            /* full window for a modal dialog */
void tw_layer_pop(void);

/* keyboard: keys typed since the last frame */
enum { TW_MOD_SHIFT = 1, TW_MOD_CTRL = 2, TW_MOD_ALT = 4 };
typedef struct { uint32_t sym; char text[8]; int mods; } tw_key;
bool tw_next_key(tw_key *k);              /* iterate; consumed keys are not seen by the next caller */
bool tw_shortcut(uint32_t sym, int mods); /* Ctrl+C ... (xkb keysym, lower case) */
void tw_keyboard_show(bool on);           /* the system keyboard (text-input) */

/* text field: single line, edits buf; returns true on Enter */
bool tw_entry(int id, tw_rect r, char *buf, size_t n, const char *hint, double size);
void tw_entry_password(void);             /* the next tw_entry shows dots */
bool tw_textarea(int id, tw_rect r, char *buf, size_t n, const char *hint, double size, double line_h, uint32_t color);   /* multi-line; true when changed */
void tw_focus(int id);                    /* give the keyboard to the field id (0 = none) */
int tw_focused(void);

/* clipboard */
void tw_clip_set(const char *text);
void tw_clip_get(void (*cb)(const char *text, void *ud), void *ud);

/* ------------------------------------------------------------------ drawing */
/* TouchWiz pictures (imported from the user's firmware): "ics-<apk>/<name>" without extension */
const char *tw_path(const char *rel);   /* a file of the TouchWiz set (e.g. "sounds/setup_music.ogg"), NULL if missing */
cairo_surface_t *tw_img(const char *name);
bool tw_pic(cairo_t *cr, const char *name, double x, double y);                     /* natural size */
bool tw_pic_fit(cairo_t *cr, const char *name, tw_rect r);                         /* keep aspect, centred */
bool tw_pic_fill(cairo_t *cr, const char *name, tw_rect r);                        /* stretch */
bool tw_9(cairo_t *cr, const char *name, tw_rect r);                               /* nine-patch (or stretch) */
bool tw_9pad(const char *name, double *l, double *t, double *r, double *b);       /* nine-patch padding */
int tw_img_w(const char *name);
int tw_img_h(const char *name);
cairo_surface_t *tw_load(const char *path, int max_w, int max_h);                  /* any picture file, scaled down */
void tw_cache_drop(void);                 /* free decoded pictures (low memory) */
bool tw_save_jpeg(cairo_surface_t *s, const char *path, int quality);

/* colours 0xRRGGBB / 0xAARRGGBB */
void tw_rgb(cairo_t *cr, uint32_t c);
void tw_fill_rect(cairo_t *cr, tw_rect r, uint32_t c);
void tw_round_rect(cairo_t *cr, tw_rect r, double rad);

/* text (Roboto, as the tablet) */
enum { TW_LEFT = 0, TW_CENTER = 1, TW_RIGHT = 2, TW_BOLD = 4, TW_WRAP = 8, TW_MIDDLE = 16, TW_LIGHT = 32, TW_NOELLIPSIS = 64 };
double tw_text(cairo_t *cr, const char *s, tw_rect r, double size, uint32_t color, int flags);   /* returns the height used */
double tw_text_w(const char *s, double size, int flags);
/* languages (tw_i18n.c): the text of the chosen language for an English text; a right-to-left language mirrors the
 * layout of the app; a picture painted by the app itself keeps its direction with tw_unflip* */
const char *tw_tr(const char *english);
const char *tw_lang(void);
bool tw_rtl(void);
void tw_unflip(cairo_t *cr, double x, double w);
void tw_unflip_surface(cairo_t *cr, cairo_surface_t *s);
double tw_text_caret_x(const char *s, size_t idx, double size, int flags);   /* caret x before byte idx (bidi) */
bool tw_text_rtl(const char *s);         /* the text starts right to left (Arabic, Hebrew) */
double tw_text_h(const char *s, double w, double size, int flags);

/* ------------------------------------------------------------------ TouchWiz widgets (ICS holo light, P3110) */
#define TW_AB_H 56                        /* action bar height (mdpi) */
#define TW_ROW_H 64                       /* list row */
bool tw_button(int id, cairo_t *cr, tw_rect r, const char *label);
/* alpha5: the looks. TouchWiz uses the firmware's pictures; GNOME (Adwaita) and Plasma (Breeze) use no Samsung
 * file but the app's own icon, and draw everything themselves with these. */
enum { TW_LOOK_TOUCHWIZ, TW_LOOK_GNOME, TW_LOOK_PLASMA };
int tw_look(void);
bool tw_look_dark(void);
enum { TW_C_BG, TW_C_VIEW, TW_C_HB, TW_C_FG, TW_C_FG2, TW_C_ACCENT, TW_C_ACCENT_FG, TW_C_BTN, TW_C_BTNP, TW_C_LINE, TW_C_DESTRUCT };
uint32_t tw_c(int role);
static inline uint32_t tw_lc(uint32_t touchwiz, int role) { return tw_look() == TW_LOOK_TOUCHWIZ ? touchwiz : tw_c(role); }   /* the app's TouchWiz colour, or the look's */
void tw_card(cairo_t *cr, tw_rect r, uint32_t fill);                       /* GNOME card / Breeze frame (fill 0: the view colour) */
double tw_radius(void);                                                    /* corners: 6 GNOME, 3 Plasma */
bool tw_sym(cairo_t *cr, const char *icon, tw_rect r, uint32_t color);     /* a system symbolic icon ("system-search"), centred */
bool tw_theme_icon(cairo_t *cr, const char *icon, tw_rect r);              /* a full-colour theme icon ("folder", "audio-x-generic") */
enum { TW_BTN_NORMAL, TW_BTN_SUGGESTED, TW_BTN_DESTRUCTIVE, TW_BTN_FLAT };
bool tw_look_button(int id, cairo_t *cr, tw_rect r, const char *label, int kind);   /* a GNOME / Breeze button */
bool tw_sym_button(int id, cairo_t *cr, tw_rect r, const char *icon, bool round);  /* an icon button (flat, or round like a GNOME media button) */
bool tw_icon_button(int id, cairo_t *cr, tw_rect r, const char *pic);              /* flat, pressed highlight */
bool tw_check(int id, cairo_t *cr, tw_rect r, bool *on);                           /* check box picture only */
bool tw_switch(int id, cairo_t *cr, tw_rect r, bool *on);
bool tw_slider(int id, cairo_t *cr, tw_rect r, double *v);                         /* 0..1, returns true while it moves */
bool tw_track(int id, tw_rect r, double *f);   /* own-drawn slider: true while held, *f = 0..1 across r */
bool tw_numpick(int id, cairo_t *cr, tw_rect r, int *v, int min, int max, const char *fmt);   /* ▲ value ▼, wraps; drag rolls */
void tw_progress(cairo_t *cr, tw_rect r, double v);                                /* v < 0: busy */
void tw_spinner(cairo_t *cr, double cx, double cy, double size);                   /* busy circle (animates) */
/* action bar: back arrow + icon + title; returns true when the "up" part was tapped */
bool tw_actionbar(cairo_t *cr, const char *icon, const char *title, bool up);
bool tw_ab_action(int id, cairo_t *cr, int slot, const char *pic);                 /* slot 0 = rightmost */
bool tw_ab_overflow(int id, cairo_t *cr);                                          /* the ⋮ menu button */
/* list row: pressed selector + divider; returns true on tap */
bool tw_row(int id, cairo_t *cr, tw_rect r);
void tw_divider(cairo_t *cr, double x, double y, double w);
void tw_section(cairo_t *cr, tw_rect r, const char *title);                        /* blue list header */
/* pop-up menu: call every frame while open; returns the chosen index, -1 none, -2 closed */
int tw_menu(cairo_t *cr, bool *open, double x, double y, const char **items, int n);
/* dialog: title, message, up to 3 buttons; returns the button index, -1 nothing, -2 closed by a tap outside / Back */
int tw_dialog(cairo_t *cr, bool *open, const char *title, const char *msg, const char **buttons, int nb);
int tw_dialog_list(cairo_t *cr, bool *open, const char *title, const char **items, int n, int selected);
void tw_toast(const char *msg);           /* Android toast at the bottom */
void tw_toast_draw(cairo_t *cr);          /* call at the end of frame() */
void tw_background(cairo_t *cr);          /* the light holo window background */
void tw_set_dark(bool dark);              /* holo dark (default) or holo light widgets */

/* ------------------------------------------------------------------ HTTP (libcurl, in threads) */
typedef struct {
	int status;                           /* HTTP status, 0 = connection error */
	char *body; size_t len;               /* NUL terminated */
	char ctype[96];
	char final_url[1024];
	char err[160];
	double secs;
} tw_resp;
typedef void (*tw_http_cb)(tw_resp *r, void *ud);    /* r is freed after the callback */
void tw_http_get(const char *url, int timeout_s, tw_http_cb cb, void *ud);
tw_resp *tw_http_get_sync(const char *url, int timeout_s);            /* in worker threads */
tw_resp *tw_http_probe_sync(const char *url, int timeout_s);          /* first 1 KiB only (Range) */
void tw_resp_free(tw_resp *r);
bool tw_online(void);                     /* a default route exists (the tablet itself is online) */
bool tw_download(const char *url, const char *path, void (*progress)(double f, void *ud), void *ud);   /* sync */
const char *tw_user_agent(void);

/* ------------------------------------------------------------------ video (GStreamer, drawn by cairo) */
typedef struct tw_video tw_video;
tw_video *tw_video_new(const char *uri, const char *audio_uri);   /* audio_uri: separate sound stream or NULL */
void tw_video_free(tw_video *v);
void tw_video_draw(tw_video *v, cairo_t *cr, tw_rect r);         /* letterboxed into r */
void tw_video_play(tw_video *v, bool on);
bool tw_video_playing(tw_video *v);
double tw_video_pos(tw_video *v);         /* seconds */
double tw_video_len(tw_video *v);
void tw_video_seek(tw_video *v, double s);
double tw_video_buffered(tw_video *v);    /* 0..1 */
int tw_video_state(tw_video *v);          /* 0 loading, 1 playing/paused, 2 ended, -1 error */
const char *tw_video_error(tw_video *v);
long tw_video_audio_buffers(tw_video *v);   /* sound buffers played so far (YouTube: none = try another stream) */
bool tw_video_started(tw_video *v);       /* first picture or sound arrived */
void tw_video_volume(tw_video *v, double vol);
bool tw_video_size(tw_video *v, int *w, int *h);  /* the video's own size, once known */
void tw_video_orient(tw_video *v, int quarter_turns, bool mirror);
void tw_video_set_boost(double gain);     /* for the next tw_video_new: louder sound with a compressor (1 = off, up to 4) */   /* turn (clockwise) and mirror the picture: cameras */
cairo_surface_t *tw_video_snapshot(tw_video *v);   /* the picture shown now (a copy) */

/* ------------------------------------------------------------------ small helpers */
char *tw_strdup_printf(const char *fmt, ...);
const char *tw_config_dir(void);          /* ~/.config/goya */
const char *tw_cache_dir(void);           /* ~/.cache/goya */
void tw_log(const char *fmt, ...);        /* ~/.cache/goya-apps.log with the app name */
char *tw_read_file(const char *path, size_t *len);
bool tw_write_file(const char *path, const char *data, size_t len);
const char *tw_cfg(const char *key, const char *def);     /* ~/.config/goya/desktop.conf (shared with the desktop) */
void tw_cfg_set(const char *key, const char *val);
char *tw_sh_out(const char *fmt, ...);   /* run (sh -c), return its output (free it); blocks: use in workers */
char *tw_shq(const char *s);              /* 'quoted' for sh (free it) */
void tw_spawn(const char *cmd);
int tw_play(const char *path, bool loop);   /* a sound (pw-play / paplay); handle for tw_play_stop */
void tw_play_stop(int handle);           /* sh -c, detached */
void tw_fmt_time(char *out, size_t n, double secs);       /* 3:07, 1:02:03 */
void tw_fmt_size(char *out, size_t n, double bytes);      /* 1.2 MB */

/* photo looks (tw_looks.c): Frutiger Aero, 2000s digicam, 1990s film, Cinema, VHS ... */
#define TW_LOOKS 8
extern const char *tw_look_names[TW_LOOKS];
void tw_look_apply(cairo_surface_t *s, int look);          /* on the photo's pixels (ARGB32/RGB24 image surface) */
void tw_look_preview(cairo_t *cr, tw_rect r, int look);   /* a quick stand-in drawn over a live picture */
