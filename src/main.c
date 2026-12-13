#include "goya.h"
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>

struct goya G;
bool goya_dbg;

/* ------------------------------------------------------------------ time + tweens */
double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* 1.0-alpha4: the animation system.
 *  - no fixed table: every tween gets a slot (the old 64-slot table dropped tweens silently when full, and the
 *    value stayed half way: pictures stuck out of their boxes)
 *  - driven by the screen's frames AND by a 16 ms timer, so a tween always reaches its end and its "done" runs,
 *    even when no frames come (screen off, a slow frame, the output busy)
 *  - "done" callbacks run after the step, so a callback may start or stop tweens safely
 *  - a tween restarted on a value that is moving keeps going from where it is (no jump)
 *  - easing per tween (tween_ease); tween() keeps the TouchWiz deceleration (cubic out) */
struct tw { double *val, from, to, t0; int ms, ease; tween_done_fn done; void *data; bool used; };
static struct tw *tws; static int ntw, captw;
static struct wl_event_source *tw_timer;

void schedule_frame(void) {
	if (G.output) wlr_output_schedule_frame(G.output);
}

void tween_stop(double *val) {
	for (int i = 0; i < ntw; i++)
		if (tws[i].used && tws[i].val == val) tws[i].used = false;
}

static double ease_f(int e, double t) {
	if (t <= 0) return 0;
	if (t >= 1) return 1;
	switch (e) {
	case EASE_LINEAR: return t;
	case EASE_INOUT: return t < 0.5 ? 4 * t * t * t : 1 - pow(-2 * t + 2, 3) / 2;
	case EASE_DECEL: { double u = 1 - t; return 1 - u * u; }                 /* Android DecelerateInterpolator */
	case EASE_OVERSHOOT: { double c = 1.4, u = t - 1; return 1 + (c + 1) * u * u * u + c * u * u; }
	case EASE_SPRING: {   /* One UI: a damped spring (damping 0.75), a small settle past the end, exactly 1 at the end */
		const double z = 0.75, w = 7.0, wd = w * sqrt(1 - z * z);
		double f = 1 - exp(-z * w * t) * (cos(wd * t) + z * w / wd * sin(wd * t)), e = 1 - exp(-z * w) * (cos(wd) + z * w / wd * sin(wd));
		return f + (1 - e) * t;   /* the small rest at t = 1 is spread out, so it ends on 1 */
	}
	default: { double u = 1 - t; return 1 - u * u * u; }                     /* cubic out */
	}
}
static int tw_tick(void *d);
static void tw_arm(void) {
	if (!tw_timer && G.loop) tw_timer = wl_event_loop_add_timer(G.loop, tw_tick, NULL);
	if (tw_timer) wl_event_source_timer_update(tw_timer, 16);
}
void tween_ease(double *val, double to, int ms, int ease, tween_done_fn done, void *data) {
	tween_stop(val);
	/* Settings > Display > Animation speed: every animation of the desktop (like Android's animator scale) */
	double k = atof(cfg_get("anim_speed", "1")); if (k > 0.05 && k < 4) ms = (int)(ms * k);
	if (ms <= 0) { *val = to; if (done) done(data); schedule_frame(); return; }
	int i = 0; while (i < ntw && tws[i].used) i++;
	if (i == ntw) {
		if (ntw == captw) {
			int nc = captw ? captw * 2 : 64; struct tw *n = realloc(tws, nc * sizeof *n);
			if (!n) { *val = to; if (done) done(data); return; }   /* no memory: jump to the end, never stay half way */
			tws = n; captw = nc;
		}
		ntw++;
	}
	tws[i] = (struct tw){ val, *val, to, now_ms(), ms, ease, done, data, true };
	tw_arm(); schedule_frame();
}
void tween(double *val, double to, int ms, tween_done_fn done, void *data) { tween_ease(val, to, ms, EASE_OUT, done, data); }

bool tweens_active(void) {
	for (int i = 0; i < ntw; i++) if (tws[i].used) return true;
	return false;
}

static void tweens_step(void) {
	double t = now_ms();
	struct { tween_done_fn f; void *d; } fin[32]; int nf = 0;
	for (int i = 0; i < ntw; i++) {
		struct tw *w = &tws[i];
		if (!w->used) continue;
		double p = (t - w->t0) / w->ms;
		if (p >= 1) {
			*w->val = w->to; w->used = false;
			if (w->done) { if (nf < 32) { fin[nf].f = w->done; fin[nf].d = w->data; nf++; } else w->done(w->data); }
		} else *w->val = w->from + (w->to - w->from) * ease_f(w->ease, p);
	}
	while (ntw && !tws[ntw - 1].used) ntw--;
	for (int i = 0; i < nf; i++) fin[i].f(fin[i].d);
}
static double tw_last;
static void tweens_run(void) {
	double t = now_ms(); if (t - tw_last < 4) return;   /* the frame and the timer in the same moment: once */
	tw_last = t; tweens_step(); ui_apply();
}
static int tw_tick(void *d) {
	if (!tweens_active()) return 0;
	tweens_run(); schedule_frame();
	if (tweens_active()) tw_arm();
	return 0;
}

/* ------------------------------------------------------------------ config */
static char cfg_path[512];
/* grows as needed: with a fixed 160 entries, keys past the limit (e.g. the lock widgets) were
 * dropped on load and then removed from the file by the next save */
static char **cfg_k, **cfg_v;
static int cfg_n, cfg_cap;

const char *cfg_get(const char *key, const char *def) {
	for (int i = 0; i < cfg_n; i++) if (!strcmp(cfg_k[i], key)) return cfg_v[i];
	return def;
}
void cfg_set(const char *key, const char *val) {
	for (int i = 0; i < cfg_n; i++) if (!strcmp(cfg_k[i], key)) {
		free(cfg_v[i]); cfg_v[i] = strdup(val); return;
	}
	if (cfg_n == cfg_cap) {
		int nc = cfg_cap ? cfg_cap * 2 : 256;
		char **nk = realloc(cfg_k, nc * sizeof *nk), **nv = nk ? realloc(cfg_v, nc * sizeof *nv) : NULL;
		if (nk) cfg_k = nk;
		if (!nk || !nv) { wlr_log(WLR_ERROR, "settings: out of memory, %s not kept", key); return; }
		cfg_v = nv; cfg_cap = nc;
	}
	cfg_k[cfg_n] = strdup(key); cfg_v[cfg_n++] = strdup(val);
}
static void cfg_load(void) {
	const char *home = getenv("HOME");
	snprintf(cfg_path, sizeof cfg_path, "%s/.config/goya/desktop.conf", home ? home : "/tmp");
	FILE *f = fopen(cfg_path, "r");
	if (!f) f = fopen("/etc/goya/desktop.conf", "r");
	if (!f) return;
	char line[1024];
	while (fgets(line, sizeof line, f)) {
		char *e = strchr(line, '='); if (!e || line[0] == '#') continue;
		*e = 0; char *v = e + 1; v[strcspn(v, "\r\n")] = 0;
		cfg_set(line, v);
	}
	fclose(f);
}
void cfg_save(void) {
	char dir[512]; snprintf(dir, sizeof dir, "%s", cfg_path);
	char *s = strrchr(dir, '/'); if (s) { *s = 0; mkdir(dir, 0755); }
	char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", cfg_path);
	FILE *f = fopen(tmp, "w"); if (!f) return;
	for (int i = 0; i < cfg_n; i++) fprintf(f, "%s=%s\n", cfg_k[i], cfg_v[i]);
	fclose(f); rename(tmp, cfg_path);
}

/* ------------------------------------------------------------------ processes */
static void child_reset(void) {
	setsid();
	sigset_t set; sigemptyset(&set); sigprocmask(SIG_SETMASK, &set, NULL);
	signal(SIGPIPE, SIG_DFL); signal(SIGCHLD, SIG_DFL);
}

pid_t spawn(const char *cmd) {
	int p[2]; if (pipe(p) < 0) return -1;
	pid_t c = fork();
	if (c == 0) {
		child_reset(); close(p[0]);
		pid_t g = fork();
		if (g == 0) {
			close(p[1]);
			int nul = open("/dev/null", O_RDONLY); if (nul >= 0) { dup2(nul, 0); close(nul); }
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		if (write(p[1], &g, sizeof g) < 0) _exit(1);
		_exit(0);
	}
	close(p[1]);
	pid_t g = -1;
	if (c > 0) { waitpid(c, NULL, 0); if (read(p[0], &g, sizeof g) != sizeof g) g = -1; }
	close(p[0]);
	wlr_log(WLR_INFO, "spawn [%d] %s", g, cmd);
	return g;
}

/* argv[] with its stdout on a pipe (non-blocking, returned in *out); the process is not our child (no zombie) */
pid_t spawn_out(char *const argv[], int *out) {
	int p[2], d[2]; *out = -1;
	if (pipe(p) < 0) return -1;
	if (pipe2(d, O_CLOEXEC) < 0) { close(p[0]); close(p[1]); return -1; }
	pid_t c = fork();
	if (c == 0) {
		child_reset(); close(p[0]);
		pid_t g = fork();
		if (g == 0) {
			int nul = open("/dev/null", O_RDONLY); if (nul >= 0) { dup2(nul, 0); close(nul); }
			dup2(d[1], 1); close(d[1]); close(d[0]);
			execvp(argv[0], argv);
			_exit(127);
		}
		if (write(p[1], &g, sizeof g) < 0) _exit(1);
		_exit(0);
	}
	close(p[1]); close(d[1]);
	pid_t g = -1;
	if (c > 0) { waitpid(c, NULL, 0); if (read(p[0], &g, sizeof g) != sizeof g) g = -1; }
	close(p[0]);
	if (g <= 0) { close(d[0]); return -1; }
	fcntl(d[0], F_SETFL, fcntl(d[0], F_GETFL) | O_NONBLOCK);
	*out = d[0];
	return g;
}

struct cmdrun { int fd; char *buf; size_t len; cmd_done_fn cb; void *data; struct wl_event_source *src; };
static int cmd_readable(int fd, uint32_t mask, void *d) {
	struct cmdrun *r = d;
	char tmp[1024];
	ssize_t n = read(fd, tmp, sizeof tmp);
	if (n > 0) {
		r->buf = realloc(r->buf, r->len + n + 1);
		memcpy(r->buf + r->len, tmp, n); r->len += n; r->buf[r->len] = 0;
		return 0;
	}
	if (n < 0 && errno == EAGAIN) return 0;
	wl_event_source_remove(r->src); close(fd);
	if (r->cb) r->cb(r->buf ? r->buf : "", r->data);
	free(r->buf); free(r);
	return 0;
}
void run_cmd(const char *cmd, cmd_done_fn cb, void *data) {
	int p[2]; if (pipe2(p, O_CLOEXEC) < 0) return;
	pid_t c = fork();
	if (c == 0) {
		child_reset();
		if (fork() == 0) {
			dup2(p[1], 1);
			int nul = open("/dev/null", O_RDWR); if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	close(p[1]);
	if (c > 0) waitpid(c, NULL, 0);
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	struct cmdrun *r = calloc(1, sizeof *r);
	r->fd = p[0]; r->cb = cb; r->data = data;
	r->src = wl_event_loop_add_fd(G.loop, p[0], WL_EVENT_READABLE, cmd_readable, r);
}

int write_sysfs(const char *path, const char *val) {
	int fd = open(path, O_WRONLY); if (fd < 0) return -1;
	int r = write(fd, val, strlen(val)); close(fd);
	return r < 0 ? -1 : 0;
}

/* ------------------------------------------------------------------ outputs */
static struct wl_listener new_output, output_frame_l, output_req_state, output_destroy;

static void output_frame(struct wl_listener *l, void *d) {
	if (tweens_active()) tweens_run();
	wlr_scene_output_commit(G.scene_output, NULL);
	struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(G.scene_output, &now);
	if (tweens_active()) wlr_output_schedule_frame(G.output);
}
static void output_request_state(struct wl_listener *l, void *d) {
	const struct wlr_output_event_request_state *e = d;
	wlr_output_commit_state(G.output, e->state);
}
static void output_gone(struct wl_listener *l, void *d) {
	cast_output_gone();
	wl_list_remove(&output_frame_l.link); wl_list_remove(&output_req_state.link);
	wl_list_remove(&output_destroy.link);
	G.output = NULL; G.scene_output = NULL;
}

static enum wl_output_transform deg_to_tf(int deg) {
	switch (deg) {
	case 90: return WL_OUTPUT_TRANSFORM_90;
	case 180: return WL_OUTPUT_TRANSFORM_180;
	case 270: return WL_OUTPUT_TRANSFORM_270;
	default: return WL_OUTPUT_TRANSFORM_NORMAL;
	}
}

static void output_size_changed(void) {
	wlr_output_effective_resolution(G.output, &G.W, &G.H);
	wlr_log(WLR_INFO, "output %s %dx%d rotation %d", G.output->name, G.W, G.H, G.rotation);
	ui_relayout();
	layers_arrange();
	views_arrange();
}

void set_rotation(int deg) {
	G.rotation = deg;
	char b[8]; snprintf(b, sizeof b, "%d", deg);
	cfg_set("rotation", b); cfg_save();
	if (!G.output) return;
	struct wlr_output_state st; wlr_output_state_init(&st);
	wlr_output_state_set_transform(&st, deg_to_tf(deg));
	wlr_output_commit_state(G.output, &st);
	wlr_output_state_finish(&st);
	output_size_changed();
}

static void server_new_output(struct wl_listener *l, void *d) {
	struct wlr_output *o = d;
	if (G.output) return;                         /* one screen */
	wlr_output_init_render(o, G.allocator, G.renderer);
	struct wlr_output_state st; wlr_output_state_init(&st);
	wlr_output_state_set_enabled(&st, true);
	struct wlr_output_mode *m = wlr_output_preferred_mode(o);
	if (m) wlr_output_state_set_mode(&st, m);
	if (!m && wl_list_empty(&o->modes)) {        /* headless/nested test runs */
		const char *s = getenv("GOYA_SIZE");
		int w = 1024, h = 600; if (s) sscanf(s, "%dx%d", &w, &h);
		wlr_output_state_set_custom_mode(&st, w, h, 60000);
	}
	wlr_output_state_set_transform(&st, deg_to_tf(G.rotation));
	wlr_output_commit_state(o, &st);
	wlr_output_state_finish(&st);
	G.output = o;
	output_frame_l.notify = output_frame; wl_signal_add(&o->events.frame, &output_frame_l);
	output_req_state.notify = output_request_state; wl_signal_add(&o->events.request_state, &output_req_state);
	output_destroy.notify = output_gone; wl_signal_add(&o->events.destroy, &output_destroy);
	cast_output(o);
	struct wlr_output_layout_output *lo = wlr_output_layout_add_auto(G.layout, o);
	G.scene_output = wlr_scene_output_create(G.scene, o);
	wlr_scene_output_layout_add_output(G.scene_layout, lo, G.scene_output);
	output_size_changed();
}

/* ------------------------------------------------------------------ backlight, idle, memory */
static char bl_dir[256];
static int bl_saved = -1;
static void find_backlight(void) {
	const char *p = "/sys/class/backlight";
	char cmd[300];
	(void)cmd;
	FILE *f = popen("ls /sys/class/backlight 2>/dev/null | head -n1", "r");
	char name[128] = "";
	if (f) { if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0; pclose(f); }
	if (name[0]) snprintf(bl_dir, sizeof bl_dir, "%s/%s", p, name);
}
int backlight_get(int *max) {
	if (!bl_dir[0]) return -1;
	char path[300], b[32]; int v = -1, m = 255;
	snprintf(path, sizeof path, "%s/brightness", bl_dir);
	FILE *f = fopen(path, "r"); if (f) { if (fgets(b, sizeof b, f)) v = atoi(b); fclose(f); }
	snprintf(path, sizeof path, "%s/max_brightness", bl_dir);
	f = fopen(path, "r"); if (f) { if (fgets(b, sizeof b, f)) m = atoi(b); fclose(f); }
	if (max) *max = m;
	return v;
}
void backlight_set(int v) {
	if (!bl_dir[0]) return;
	char path[300], b[32];
	snprintf(path, sizeof path, "%s/brightness", bl_dir);
	snprintf(b, sizeof b, "%d", v);
	if (write_sysfs(path, b) < 0) {               /* no write access: ask logind */
		char cmd[400];
		snprintf(cmd, sizeof cmd, "busctl call org.freedesktop.login1 /org/freedesktop/login1/session/auto "
			"org.freedesktop.login1.Session SetBrightness ssu backlight %s %d", strrchr(bl_dir, '/') + 1, v);
		run_cmd(cmd, NULL, NULL);
	}
}

/* 0.14: the P3110 turns the screen off with a short fade to black (~130 ms, filmed), not at once */
static bool blank_fading;
static void blank_now(void *d) {
	if (!blank_fading) return;
	blank_fading = false;
	bl_saved = backlight_get(NULL); backlight_set(0); lock_show();
	ui_screen_fade(-1);
}
void screen_blank(bool off) {
	if (off == G.blanked || getenv("GOYA_SECOND")) return;
	G.blanked = off;
	if (off) {
		if (cfg_get("off_fade", "1")[0] == '1') { blank_fading = true; ui_screen_fade_out(blank_now); }
		else { bl_saved = backlight_get(NULL); backlight_set(0); lock_show(); }
	} else if (blank_fading) {          /* woken during the fade: nothing was turned off yet */
		blank_fading = false; ui_screen_fade(0); idle_reset();
	} else { ui_screen_fade(0); backlight_set(bl_saved > 0 ? bl_saved : 100); idle_reset(); lock_wake(); }
	wlr_log(WLR_INFO, "screen %s", off ? "off" : "on");
}

static int idle_fire(void *d) {
	if (!wl_list_empty(&G.idle_inhibit->inhibitors)) { idle_reset(); return 0; }
	screen_blank(true);
	return 0;
}
void idle_reset(void) {
	int s = atoi(cfg_get("idle", "120"));
	if (G.idle_timer && s > 0) wl_event_source_timer_update(G.idle_timer, s * 1000);
}

static long meminfo(const char *key) {
	FILE *f = fopen("/proc/meminfo", "r"); if (!f) return -1;
	char line[128]; long v = -1; size_t k = strlen(key);
	while (fgets(line, sizeof line, f)) if (!strncmp(line, key, k) && line[k] == ':') { v = atol(line + k + 1); break; }
	fclose(f);
	return v;  /* kB */
}

/* "smart" background handling: apps stay open after the home gesture; when the memory gets
 * tight, the least recently used background app is closed (never the one in front). */
/* the memory an app uses: its process and all the processes it started (the browser's web processes...) */
static long tree_rss_kb(pid_t root) {
	static pid_t pp[4096], pd[4096]; static long rss[4096]; int n = 0; long page = sysconf(_SC_PAGESIZE) / 1024;
	DIR *d = opendir("/proc"); if (!d) return 0; struct dirent *e;
	while ((e = readdir(d)) && n < 4096) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
		char p[64], b[512]; snprintf(p, sizeof p, "/proc/%s/stat", e->d_name);
		FILE *f = fopen(p, "r"); if (!f) continue; size_t k = fread(b, 1, sizeof b - 1, f); fclose(f); b[k] = 0;
		char *rp = strrchr(b, ')'); if (!rp) continue; int ppid = 0; char st;
		if (sscanf(rp + 2, "%c %d", &st, &ppid) != 2) continue;
		long res = 0; snprintf(p, sizeof p, "/proc/%s/statm", e->d_name); f = fopen(p, "r"); if (f) { long sz; if (fscanf(f, "%ld %ld", &sz, &res) != 2) res = 0; fclose(f); }
		pd[n] = atoi(e->d_name); pp[n] = ppid; rss[n] = res * page; n++;
	}
	closedir(d);
	/* the root and its descendants (a few passes: parents come before or after their children in /proc) */
	static char in[4096]; memset(in, 0, n); long sum = 0; bool more = true;
	for (int i = 0; i < n; i++) if (pd[i] == root) in[i] = 1;
	for (int pass = 0; pass < 8 && more; pass++) { more = false; for (int i = 0; i < n; i++) if (!in[i]) for (int j = 0; j < n; j++) if (in[j] && pp[i] == pd[j]) { in[i] = 1; more = true; break; } }
	for (int i = 0; i < n; i++) if (in[i]) sum += rss[i];
	return sum;
}
/* an app over the limit (Settings > Memory, 300 MB): the warning pop-up, once per app process */
static void ram_watch(void) {
	if (cfg_get("ram_warn", "1")[0] != '1') return;
	long limit = atol(cfg_get("ram_warn_mb", "300")) * 1024; if (limit <= 0) return;
	static pid_t warned[32]; static int nw;
	struct view *roots[64]; int n = views_roots(roots, 64);
	for (int i = 0; i < n; i++) {
		struct view *v = roots[i]; if (v->pid <= 1 || !v->app || !strcmp(v->app->id, "goya-ramwarn")) continue;
		bool done = false; for (int k = 0; k < nw; k++) done |= warned[k] == v->pid; if (done) continue;
		char skip[4200], me[300]; snprintf(skip, sizeof skip, ";%s;", cfg_get("ram_warn_skip", "")); snprintf(me, sizeof me, ";%s;", v->app->id);
		if (strstr(skip, me)) continue;
		long kb = tree_rss_kb(v->pid);
		if (kb > limit) { warned[nw++ % 32] = v->pid; if (nw > 32) nw = 32; ui_ram_warn(v, kb / 1024); break; }
	}
}
static int mem_check(void *d) {
	static int tick; if (++tick % 2 == 0) ram_watch();   /* every 8 s */
	static double last_close;
	long avail = meminfo("MemAvailable"), sw_t = meminfo("SwapTotal"), sw_f = meminfo("SwapFree");
	long min_avail = atol(cfg_get("mem_min_mb", "60")) * 1024;
	bool tight = avail >= 0 && avail < min_avail;
	if (sw_t > 0 && sw_f >= 0 && sw_f * 100 / sw_t < 25) tight = true;
	if (tight && now_ms() - last_close > 15000) {
		struct view *roots[64]; int n = views_roots(roots, 64);
		struct view *active = G.mode == MODE_APP ? view_active() : NULL;
		for (int i = n - 1; i >= 0; i--) {          /* oldest first */
			if (roots[i] == active) continue;
			wlr_log(WLR_INFO, "memory low (avail %ld kB): closing %s", avail, view_title(roots[i]));
			view_close(roots[i]); last_close = now_ms();
			break;
		}
	}
	wl_event_source_timer_update(G.mem_timer, 4000);
	return 0;
}

static int status_tick(void *d) {
	ui_status_update();
	/* every 15 s, and right after each new minute so the clocks change on time */
	struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
	int to_min = 60000 - (int)((ts.tv_sec % 60) * 1000 + ts.tv_nsec / 1000000) + 30;
	wl_event_source_timer_update(G.status_timer, to_min < 15000 ? to_min : 15000);
	return 0;
}

/* ------------------------------------------------------------------ xdg-decoration: no title bars */
static struct wl_listener new_deco;
struct deco { struct wlr_xdg_toplevel_decoration_v1 *d; struct wl_listener req, destroy, commit; };
static void deco_req(struct wl_listener *l, void *data) {
	struct deco *dc = wl_container_of(l, dc, req);
	if (dc->d->toplevel->base->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(dc->d, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static void deco_commit(struct wl_listener *l, void *data) {
	struct deco *dc = wl_container_of(l, dc, commit);
	if (dc->d->toplevel->base->initial_commit)
		wlr_xdg_toplevel_decoration_v1_set_mode(dc->d, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static void deco_destroy(struct wl_listener *l, void *data) {
	struct deco *dc = wl_container_of(l, dc, destroy);
	wl_list_remove(&dc->req.link); wl_list_remove(&dc->destroy.link); wl_list_remove(&dc->commit.link);
	free(dc);
}
static void server_new_deco(struct wl_listener *l, void *data) {
	struct deco *dc = calloc(1, sizeof *dc); dc->d = data;
	dc->req.notify = deco_req; wl_signal_add(&dc->d->events.request_mode, &dc->req);
	dc->destroy.notify = deco_destroy; wl_signal_add(&dc->d->events.destroy, &dc->destroy);
	dc->commit.notify = deco_commit; wl_signal_add(&dc->d->toplevel->base->surface->events.commit, &dc->commit);
}

static struct wl_listener xdg_activate;
static void server_xdg_activate(struct wl_listener *l, void *data) {
	struct wlr_xdg_activation_v1_request_activate_event *e = data;
	struct wlr_xdg_toplevel *t = wlr_xdg_toplevel_try_from_wlr_surface(e->surface);
	if (!t || !t->base->data) return;
	struct view *v;
	wl_list_for_each(v, &G.views, link) if (v->xdg == t && v->mapped) {
		view_focus(v); ui_set_mode(MODE_APP); return;
	}
}

static void on_sig(int s) { wl_display_terminate(G.display); }

/* reload config + app list: on SIGHUP (goya-settings) and when .desktop files change */
static void reload_all(void) {
	for (int i = 0; i < cfg_n; i++) { free(cfg_k[i]); free(cfg_v[i]); }
	cfg_n = 0;
	cfg_load();
	apps_reload();
	int rot = atoi(cfg_get("rotation", "0"));
	if (rot != G.rotation) set_rotation(rot);
	else ui_relayout();
	views_arrange();   /* alpha5: lower resolution changed in Settings / the memory question */
	idle_reset();
}
static int on_hup(int sig, void *d) { wlr_log(WLR_INFO, "reloading settings"); reload_all(); return 0; }
static struct wl_event_source *apps_timer;
static int apps_changed(void *d) { wlr_log(WLR_INFO, "applications changed"); apps_reload(); ui_relayout(); return 0; }
static int on_inotify(int fd, uint32_t mask, void *d) {
	char buf[4096]; while (read(fd, buf, sizeof buf) > 0) {}
	wl_event_source_timer_update(apps_timer, 2500);
	return 0;
}
static void watch_apps(void) {
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0) return;
	char p[512]; const char *home = getenv("HOME");
	snprintf(p, sizeof p, "%s/.local/share/applications", home ? home : "");
	const char *dirs[] = { "/usr/share/applications", "/usr/local/share/applications", p };
	for (int i = 0; i < 3; i++) inotify_add_watch(fd, dirs[i], IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM | IN_CLOSE_WRITE);
	apps_timer = wl_event_loop_add_timer(G.loop, apps_changed, NULL);
	wl_event_loop_add_fd(G.loop, fd, WL_EVENT_READABLE, on_inotify, NULL);
}

/* --greeter: show the login screen as soon as the screen has a size */
static int greeter_go(void *d) {
	struct wl_event_source **t = d;
	if (G.W <= 0) { wl_event_source_timer_update(*t, 50); return 0; }
	lock_greeter_start();
	return 0;
}
int main(int argc, char **argv) {
	wlr_log_init(WLR_INFO, NULL);
	goya_dbg = getenv("GOYA_DEBUG") != NULL;
	tw__i18n_init("goya-desktop");          /* the language of the shell's own words (status bar, panel, lock screen) */
	signal(SIGPIPE, SIG_IGN);
	{ sigset_t ss; sigemptyset(&ss); sigaddset(&ss, SIGHUP); sigprocmask(SIG_BLOCK, &ss, NULL); }  /* before any thread */
	for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--greeter")) G.greeter = true;
	cfg_load();
	G.rotation = atoi(cfg_get("rotation", "0"));
	setenv("XDG_CURRENT_DESKTOP", "Goya", 0);

	G.display = wl_display_create();
	G.loop = wl_display_get_event_loop(G.display);
	G.backend = wlr_backend_autocreate(G.loop, NULL);
	if (!G.backend) { fprintf(stderr, "goya: no backend\n"); return 1; }
	/* the processor or the graphics chip: the GRUB menu entry (tabwiz.render=cpu|gpu on the kernel command line) wins,
	 * otherwise Settings > Display > Drawing (render=cpu|gpu) */
	char mode[8]; snprintf(mode, sizeof mode, "%s", cfg_get("render", "gpu"));
	{ FILE *f = fopen("/proc/cmdline", "r"); char cl[2048] = ""; if (f) { if (!fgets(cl, sizeof cl, f)) cl[0] = 0; fclose(f); }
	  char *r = strstr(cl, "tabwiz.render="); if (r) snprintf(mode, sizeof mode, "%.3s", r + 14); }
	if (!strcmp(mode, "cpu")) {
		/* no GPU at all: the desktop with pixman, and the apps it starts with Mesa's software drawing */
		setenv("WLR_RENDERER", "pixman", 1); setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1); setenv("GSK_RENDERER", "cairo", 1);
		setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 1); unsetenv("MESA_LOADER_DRIVER_OVERRIDE");
		wlr_log(WLR_INFO, "drawing with the CPU (render=cpu)");
	}
	setenv("TABWIZ_RENDER", !strcmp(mode, "cpu") ? "cpu" : "gpu", 1);
	G.renderer = wlr_renderer_autocreate(G.backend);
	if (!G.renderer && getenv("WLR_RENDERER") && strcmp(getenv("WLR_RENDERER"), "pixman")) {   /* GPU failed: the CPU still works */
		setenv("WLR_RENDERER", "pixman", 1); G.renderer = wlr_renderer_autocreate(G.backend);
	}
	if (!G.renderer) { fprintf(stderr, "goya: no renderer\n"); return 1; }
	wlr_renderer_init_wl_display(G.renderer, G.display);
	G.allocator = wlr_allocator_autocreate(G.backend, G.renderer);

	struct wlr_compositor *comp = wlr_compositor_create(G.display, 6, G.renderer);
	wlr_subcompositor_create(G.display);
	wlr_data_device_manager_create(G.display);
	wlr_primary_selection_v1_device_manager_create(G.display);
	G.layout = wlr_output_layout_create(G.display);
	wlr_xdg_output_manager_v1_create(G.display, G.layout);
	wlr_screencopy_manager_v1_create(G.display);
	cast_init();
	wlr_viewporter_create(G.display);
	wlr_presentation_create(G.display, G.backend);
	wlr_single_pixel_buffer_manager_v1_create(G.display);
	wlr_fractional_scale_manager_v1_create(G.display, 1);
	G.idle_inhibit = wlr_idle_inhibit_v1_create(G.display);

	struct wlr_xdg_decoration_manager_v1 *dm = wlr_xdg_decoration_manager_v1_create(G.display);
	new_deco.notify = server_new_deco; wl_signal_add(&dm->events.new_toplevel_decoration, &new_deco);
	wlr_server_decoration_manager_set_default_mode(wlr_server_decoration_manager_create(G.display),
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	struct wlr_xdg_activation_v1 *act = wlr_xdg_activation_v1_create(G.display);
	xdg_activate.notify = server_xdg_activate; wl_signal_add(&act->events.request_activate, &xdg_activate);

	G.scene = wlr_scene_create();
	G.scene_layout = wlr_scene_attach_output_layout(G.scene, G.layout);
	G.t_bg = wlr_scene_tree_create(&G.scene->tree);
	G.t_lbg = wlr_scene_tree_create(&G.scene->tree);
	G.t_home = wlr_scene_tree_create(&G.scene->tree);
	G.t_apps = wlr_scene_tree_create(&G.scene->tree);
	G.t_float = wlr_scene_tree_create(&G.scene->tree);   /* pop-up windows: over the full-screen app */
	G.t_unmanaged = wlr_scene_tree_create(&G.scene->tree);
	G.t_ltop = wlr_scene_tree_create(&G.scene->tree);
	G.t_ui = wlr_scene_tree_create(&G.scene->tree);
	G.t_lover = wlr_scene_tree_create(&G.scene->tree);

	wl_list_init(&G.views);
	wl_list_init(&G.layers);
	G.seat = wlr_seat_create(G.display, "seat0");
	views_init();
	input_init();
	text_input_init();

	G.xwayland = G.greeter ? NULL : wlr_xwayland_create(G.display, comp, true);   /* the login screen needs no X */
	if (G.xwayland) { setenv("DISPLAY", G.xwayland->display_name, 1); wlr_xwayland_set_seat(G.xwayland, G.seat); views_xwayland_hook(); }

	apps_load();
	ui_init();
	osk_init();
	notify_init();

	new_output.notify = server_new_output;
	wl_signal_add(&G.backend->events.new_output, &new_output);
	find_backlight();

	const char *sock = wl_display_add_socket_auto(G.display);
	if (!sock || !wlr_backend_start(G.backend)) { fprintf(stderr, "goya: start failed\n"); return 1; }
	setenv("WAYLAND_DISPLAY", sock, 1);
	wlr_log(WLR_INFO, "Goya Desktop on WAYLAND_DISPLAY=%s DISPLAY=%s", sock, getenv("DISPLAY"));

	G.idle_timer = wl_event_loop_add_timer(G.loop, idle_fire, NULL);
	G.status_timer = wl_event_loop_add_timer(G.loop, status_tick, NULL);
	G.mem_timer = wl_event_loop_add_timer(G.loop, mem_check, NULL);
	if (!G.greeter) cache_keep_init();
	idle_reset(); status_tick(NULL); wl_event_source_timer_update(G.mem_timer, 4000);
	signal(SIGTERM, on_sig); signal(SIGINT, on_sig);
	wl_event_loop_add_signal(G.loop, SIGHUP, on_hup, NULL);
	watch_apps();
	{ char pf[256]; snprintf(pf, sizeof pf, "%s/goya-desktop.pid", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp");
	  FILE *f = fopen(pf, "w"); if (f) { fprintf(f, "%d\n", getpid()); fclose(f); } }

	if (G.greeter) {      /* login manager: only the login screen; nothing of the user's desktop is started */
		static struct wl_event_source *gt; gt = wl_event_loop_add_timer(G.loop, greeter_go, &gt);
		wl_event_source_timer_update(gt, 50);
		wl_display_run(G.display);
		wl_display_destroy_clients(G.display);
		wlr_backend_destroy(G.backend);
		wl_display_destroy(G.display);
		return 0;
	}
	spawn("dbus-update-activation-environment --systemd WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP TABWIZ_RENDER 2>/dev/null");
	char autostart[1024]; snprintf(autostart, sizeof autostart, "%s", cfg_get("autostart", ""));
	if (getenv("GOYA_SECOND") || getenv("GOYA_SETUP")) {   /* GOYA_SETUP: the first-boot setup screen only */
		/* AllShare's second desktop (goya-allshare-desktop): no alarms or autostart of the tablet's own desktop; the
		 * chosen environment opens as an app */
		const char *run = getenv("GOYA_SECOND_RUN"); snprintf(autostart, sizeof autostart, "%s", run ? run : "");
		G.kiosk = autostart[0] != 0; G.setup = getenv("GOYA_SETUP") != NULL;
		if (autostart[0]) { char c[1100]; snprintf(c, sizeof c, "exec %s", autostart); spawn(c); }
		autostart[0] = 0;
	} else {
	if (!osk_native()) spawn("exec squeekboard");   /* osk=squeekboard: the old on-screen keyboard */
	spawn("command -v goya-alarm >/dev/null && exec goya-alarm --daemon");   /* alarms and S Planner reminders (C, tiny) */
	spawn("command -v tabwiz-apply-theme >/dev/null && exec tabwiz-apply-theme tabwiz");   /* the Themes app's look is for the other desktops */
	}
	for (char *t = strtok(autostart, ";"); t; t = strtok(NULL, ";")) if (*t && !(osk_native() && !strcmp(t, "squeekboard"))) { char c[300]; snprintf(c, sizeof c, "exec %s", t); spawn(c); }
	const char *vw = cfg_get("video_wallpaper", "");      /* video wallpaper (Settings > Wallpaper), off by default */
	if (vw[0] && access(vw, R_OK) == 0 && !strchr(vw, '\'')) {
		char c[900]; snprintf(c, sizeof c, "command -v mpvpaper >/dev/null && exec mpvpaper -o 'no-audio loop-file=inf panscan=1.0 hwdec=auto-safe vf=fps=24' '*' '%s'", vw); spawn(c);
	}
	for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-s") && i + 1 < argc) spawn(argv[++i]);

	wl_display_run(G.display);
	wl_display_destroy_clients(G.display);
	if (G.xwayland) wlr_xwayland_destroy(G.xwayland);
	wlr_backend_destroy(G.backend);
	wl_display_destroy(G.display);
	return 0;
}
