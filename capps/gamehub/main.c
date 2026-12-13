/* TabWizDE Game Hub: the P3110's Game Hub look, playing the user's own games with RetroArch (libretro emulators),
 * J2ME (.jar) phone games with the freej2me-plus core, touch controls on the screen (libretro common-overlays,
 * CC BY 4.0), uploads from the tablet or from the PC over Wi-Fi, games as apps in the app list. */
#define _GNU_SOURCE
#include "tw.h"
#include "controls.h"
#include <json-c/json.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define GH "ics-gamehub_2.0_ics_note/"
#define OV "/usr/local/share/tabwiz/overlays"

typedef struct { const char *dir, *name, *exts, *cores; } sysdef;
static const sysdef SYS[] = {
	{ "J2ME", "Java phone games (J2ME)", "jar", "freej2me_plus freej2me" },
	{ "NES", "Nintendo (NES)", "nes zip", "nestopia fceumm quicknes" },
	{ "SNES", "Super Nintendo", "sfc smc zip", "snes9x snes9x2010" },
	{ "GB", "Game Boy", "gb zip", "gambatte mgba" },
	{ "GBC", "Game Boy Color", "gbc zip", "gambatte mgba" },
	{ "GBA", "Game Boy Advance", "gba zip", "mgba vba_next gpsp" },
	{ "MegaDrive", "Sega Mega Drive", "md gen smd bin zip", "genesis_plus_gx picodrive" },
	{ "MasterSystem", "Sega Master System", "sms zip", "genesis_plus_gx picodrive" },
	{ "GameGear", "Sega Game Gear", "gg zip", "genesis_plus_gx" },
	{ "PCEngine", "PC Engine", "pce zip", "mednafen_pce_fast" },
	{ "Atari2600", "Atari 2600", "a26 bin zip", "stella stella2014" },
	/* 0.14: the bigger consoles this tablet can run (light games for N64, DS and PSP; PS2 is beyond it) */
	{ "PS1", "PlayStation", "cue bin chd pbp iso img m3u", "pcsx_rearmed swanstation mednafen_psx" },
	{ "N64", "Nintendo 64", "n64 z64 v64 zip", "mupen64plus_next parallel_n64 !mupen64plus" },
	{ "NDS", "Nintendo DS", "nds zip", "desmume melonds desmume2015" },
	{ "PSP", "PlayStation Portable", "iso cso pbp", "ppsspp" },
};
#define NSYS (int)(sizeof SYS / sizeof SYS[0])

typedef struct { char path[PATH_MAX], title[200]; int sys; cairo_surface_t *icon; bool icon_tried; } game;
static game *G; static int NG;
static char games_dir[PATH_MAX], conf_dir[PATH_MAX];
static int tab;              /* 0 my games, 1 consoles */

/* dialogs */
static bool upload_menu, sys_pick, game_menu, del_ask, wifi_open, err_open, info_open;
static char picked[PATH_MAX], err_msg[400];
static int cur_game = -1;

/* ------------------------------------------------------------------ helpers */
static bool has_ext(const char *name, const char *exts) {
	const char *e = strrchr(name, '.'); if (!e) return false; e++;
	char l[120], w[24]; snprintf(l, sizeof l, " %s ", exts); snprintf(w, sizeof w, " %s ", e);
	for (char *p = w; *p; p++) *p = (char)tolower((unsigned char)*p);
	return strstr(l, w) != NULL;
}
static const char *core_path(int s) {
	static char out[PATH_MAX];
	const char *dirs[] = { "/usr/lib/arm-linux-gnueabihf/libretro", "/usr/lib/x86_64-linux-gnu/libretro", "/usr/lib/libretro", "/usr/local/lib/libretro" };
	char cores[120]; snprintf(cores, sizeof cores, "%s", SYS[s].cores);
	for (char *c = strtok(cores, " "); c; c = strtok(NULL, " ")) {
		if (*c == '!') {   /* a standalone emulator (mupen64plus): "!name" */
			const char *bins[] = { "/usr/games/", "/usr/bin/", "/usr/local/bin/" };
			for (int d = 0; d < 3; d++) { snprintf(out, sizeof out, "!%s%s", bins[d], c + 1); if (!access(out + 1, X_OK)) return out; }
			continue;
		}
		for (int d = 0; d < 4; d++) { snprintf(out, sizeof out, "%s/%s_libretro.so", dirs[d], c); if (!access(out, R_OK)) return out; }
	}
	return NULL;
}
static int cmp_game(const void *a, const void *b) { const game *x = a, *y = b; return x->sys != y->sys ? x->sys - y->sys : strcasecmp(x->title, y->title); }
static void scan(void) {
	for (int i = 0; i < NG; i++) if (G[i].icon) cairo_surface_destroy(G[i].icon);
	free(G); G = NULL; NG = 0; int cap = 0;
	for (int s = 0; s < NSYS; s++) {
		char d[PATH_MAX]; snprintf(d, sizeof d, "%s/%s", games_dir, SYS[s].dir); mkdir(d, 0755);
		DIR *dir = opendir(d); if (!dir) continue; struct dirent *e;
		while ((e = readdir(dir))) {
			if (e->d_name[0] == '.' || !has_ext(e->d_name, SYS[s].exts)) continue;
			if (NG == cap) { cap = cap ? cap * 2 : 32; G = realloc(G, cap * sizeof *G); }
			game *g = &G[NG++]; memset(g, 0, sizeof *g); g->sys = s;
			snprintf(g->path, sizeof g->path, "%s/%s", d, e->d_name);
			snprintf(g->title, sizeof g->title, "%s", e->d_name); char *dot = strrchr(g->title, '.'); if (dot) *dot = 0;
		}
		closedir(dir);
	}
	if ((NG) > 0) qsort(G, NG, sizeof *G, cmp_game);
	tw_redraw();
}

/* a J2ME game's own icon: MIDlet-Icon (or the first MIDlet-1 icon) from the jar */
static cairo_surface_t *jar_icon(const char *jar) {
	char cmd[PATH_MAX * 2], q[PATH_MAX * 2]; size_t o = 0;
	for (const char *s = jar; *s && o < sizeof q - 5; s++) { if (*s == '\'') { memcpy(q + o, "'\\''", 4); o += 4; } else q[o++] = *s; }
	q[o] = 0;
	snprintf(cmd, sizeof cmd, "unzip -p '%s' META-INF/MANIFEST.MF 2>/dev/null", q);
	FILE *f = popen(cmd, "r"); if (!f) return NULL;
	char line[512], icon[256] = "";
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncasecmp(line, "MIDlet-Icon:", 12)) { char *p = line + 12; while (*p == ' ') p++; snprintf(icon, sizeof icon, "%s", p); }
		else if (!icon[0] && !strncasecmp(line, "MIDlet-1:", 9)) { char *c = strchr(line, ','); if (c) { c++; while (*c == ' ') c++; char *e = strchr(c, ','); if (e) *e = 0; snprintf(icon, sizeof icon, "%s", c); } }
	}
	pclose(f);
	char *p = icon; while (*p == '/' || *p == ' ') p++;
	size_t n = strlen(p); while (n && p[n - 1] == ' ') p[--n] = 0;
	if (!*p) return NULL;
	char out[PATH_MAX]; snprintf(out, sizeof out, "%s/icon-%u.png", tw_cache_dir(), (unsigned)(strlen(jar) * 2654435761u ^ (unsigned)jar[strlen(jar) / 2]));
	snprintf(cmd, sizeof cmd, "unzip -p '%s' '%s' > '%s' 2>/dev/null", q, p, out);
	if (system(cmd)) {}
	cairo_surface_t *s = tw_load(out, 96, 96);
	return s;
}

/* ------------------------------------------------------------------ playing */
/* while RetroArch starts (a few seconds on this tablet): a loading screen with the game's picture */
static int loading = -1; static double loading_t0;
static void run_work(void *d) { if (system((char *)d)) {} }
static void run_done(void *d) { free(d); loading = -1; tw_redraw(); }
/* alpha6f: the emulators and Java are not in the image (smaller download): installed the first time a game is opened */
static int getting = -1; static int get_rc;
static void get_work(void *d) { get_rc = system((char *)d); }
static void play(int i);
static void get_done(void *d) {
	free(d); int i = getting; getting = -1; loading = -1;
	if (get_rc == 0 && i >= 0) play(i);
	else { snprintf(err_msg, sizeof err_msg, "The emulator could not be downloaded. Connect to Wi-Fi and try again (log: /var/log/tabwiz-ondemand.log)."); err_open = true; }
	tw_redraw();
}
static bool need_get(int sys, const char **what) {
	if (access("/usr/bin/retroarch", X_OK)) { *what = "emulators"; return true; }
	if (!strcmp(SYS[sys].dir, "J2ME") && access("/usr/bin/java", X_OK)) { *what = "j2me"; return true; }
	return false;
}
static void tick_loading(void *d) { if (loading >= 0) { if (getting < 0 && tw_now() - loading_t0 > 30000) loading = -1; tw_redraw(); tw_timer(120, false, tick_loading, NULL); } }
static void loading_draw(cairo_t *cr, int w, int h) {
	if (loading < 0 || loading >= NG) return;
	game *g = &G[loading];
	cairo_set_source_rgb(cr, 0.04, 0.04, 0.05); cairo_paint(cr);
	double d = fmin(w, h) * 0.32, x = (w - d) / 2, y = h * 0.5 - d * 0.75;
	if (g->icon) { cairo_save(cr); double iw = cairo_image_surface_get_width(g->icon), k = d / iw; cairo_translate(cr, x, y); cairo_scale(cr, k, k); cairo_set_source_surface(cr, g->icon, 0, 0); cairo_paint(cr); cairo_restore(cr); }
	else tw_pic_fit(cr, "app-icons/goya-gamehub", tw_r(x, y, d, d));
	tw_text(cr, g->title, tw_r(20, y + d + 18, w - 40, 30), 22, 0xffffff, TW_CENTER | TW_BOLD);
	tw_text(cr, SYS[g->sys].name, tw_r(20, y + d + 50, w - 40, 22), 15, 0x9a9a9a, TW_CENTER);
	tw_spinner(cr, w / 2.0, y + d + 104, 34);
	tw_text(cr, getting >= 0 ? "Downloading the emulator (first time only)..." : "Loading...", tw_r(20, y + d + 130, w - 40, 22), 14, 0x9a9a9a, TW_CENTER);
}
static void play(int i) {
	game *g = &G[i];
	const char *core = core_path(g->sys);
	if (core && core[0] == '!') {   /* standalone: full screen, its own keys (touch: the RetroArch cores are better) */
		char cmd[PATH_MAX * 3]; char *q = tw_shq(g->path);
		snprintf(cmd, sizeof cmd, "exec %s --fullscreen --resolution 640x480 %s >>'%s/emulator.log' 2>&1", core + 1, q, conf_dir); free(q);
		loading = i; loading_t0 = tw_now(); tw_timer(120, false, tick_loading, NULL);
		tw_thread(run_work, run_done, strdup(cmd)); return;
	}
	const char *what;
	if (getting < 0 && need_get(g->sys, &what) && !access("/usr/local/sbin/tabwiz-ondemand", X_OK)) {
		char *cmd = malloc(160); snprintf(cmd, 160, "sudo -n /usr/local/sbin/tabwiz-ondemand %s >/dev/null 2>&1", what);
		getting = i; loading = i; loading_t0 = tw_now(); tw_timer(120, false, tick_loading, NULL);
		tw_thread(get_work, get_done, cmd); return;
	}
	core = core_path(g->sys);
	if (!core || access("/usr/bin/retroarch", X_OK)) {
		snprintf(err_msg, sizeof err_msg, "The %s emulator is not installed. Run the TouchWiz Next installer again, or on the tablet: sudo tabwiz-emulators (PSP: sudo tabwiz-emulators --psp).", SYS[g->sys].name);
		err_open = true; return;
	}
	char cfg[PATH_MAX]; snprintf(cfg, sizeof cfg, "%s/retroarch.cfg", conf_dir);
	char ov[PATH_MAX]; double opac = 0.6;
	char gk[PATH_MAX + 8]; snprintf(gk, sizeof gk, "game:%s", g->path);
	bool have_ov = ctl_write_overlay(SYS[g->sys].dir, ctl_game_has_own(gk) ? gk : NULL, ov, sizeof ov, &opac);
	FILE *f = fopen(cfg, "w");
	if (f) {
		fprintf(f, "video_fullscreen = \"%s\"\nmenu_driver = \"rgui\"\nvideo_threaded = \"true\"\naudio_latency = \"96\"\n"
			"input_driver = \"wayland\"\ninput_joypad_driver = \"udev\"\n"
			"input_overlay_enable = \"%s\"\ninput_overlay = \"%s\"\ninput_overlay_opacity = \"%.2f\"\ninput_overlay_hide_in_menu = \"false\"\n"
			"input_overlay_show_mouse_cursor = \"false\"\ninput_overlay_auto_rotate = \"true\"\ninput_overlay_auto_scale = \"false\"\n"
			"input_overlay_show_inputs = \"1\"\ninput_overlay_hide_when_gamepad_connected = \"true\"\n"
			"video_viewport_bias_portrait_x = \"0.5\"\nvideo_viewport_bias_portrait_y = \"0.0\"\n"
			"input_touch_scale = \"1\"\nmenu_show_core_updater = \"false\"\nsavestate_auto_save = \"true\"\nsavestate_auto_load = \"true\"\n"
			"pause_nonactive = \"true\"\nconfig_save_on_exit = \"false\"\nvideo_font_enable = \"false\"\n"
			"input_menu_toggle_gamepad_combo = \"2\"\n",   /* L3 + R3 or the overlay menu button opens RetroArch's menu */
			tw_cfg("gh_fullscreen", "1")[0] == '1' ? "true" : "false", have_ov ? "true" : "false", ov, opac);
		/* J2ME: the freej2me-plus Java part (freej2me_plus-lr.jar) lives in the system folder */
		if (!strcmp(SYS[g->sys].dir, "J2ME")) fprintf(f, "system_directory = \"/usr/local/share/tabwiz/j2me\"\ninput_auto_game_focus = \"1\"\ngame_focus_enable = \"false\"\n");
		fclose(f);
	}
	char cmd[PATH_MAX * 3], q[PATH_MAX * 2]; size_t o = 0;
	for (const char *s = g->path; *s && o < sizeof q - 5; s++) { if (*s == '\'') { memcpy(q + o, "'\\''", 4); o += 4; } else q[o++] = *s; }
	q[o] = 0;
	snprintf(cmd, sizeof cmd, "exec retroarch --config '%s' -L '%s' '%s' >>'%s/retroarch.log' 2>&1", cfg, core, q, conf_dir);
	loading = i; loading_t0 = tw_now(); tw_timer(120, false, tick_loading, NULL);
	tw_thread(run_work, run_done, strdup(cmd));   /* the loading screen goes when RetroArch ends (its window covers it) */
}

/* the game as an app of its own in the app list */
static void add_to_apps(int i) {
	game *g = &G[i];
	char apps[PATH_MAX]; snprintf(apps, sizeof apps, "%s/.local/share/applications", getenv("HOME"));
	char mk[PATH_MAX + 16]; snprintf(mk, sizeof mk, "mkdir -p '%s'", apps); if (system(mk)) {}
	unsigned h = 5381; for (const char *s = g->path; *s; s++) h = h * 33 + (unsigned char)*s;
	char icon[PATH_MAX] = "goya-gamehub";
	if (g->icon) { snprintf(icon, sizeof icon, "%s/.local/share/goya-gamehub-%08x.png", getenv("HOME"), h); cairo_surface_write_to_png(g->icon, icon); }
	char df[PATH_MAX]; snprintf(df, sizeof df, "%s/tabwiz-game-%08x.desktop", apps, h);
	FILE *f = fopen(df, "w"); if (!f) return;
	fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nComment=%s (Game Hub)\nExec=goya-gamehub --play \"%s\"\nIcon=%s\nCategories=Game;\n", g->title, SYS[g->sys].name, g->path, icon);
	fclose(f);
	tw_toast("Added to the app list");
}

/* ------------------------------------------------------------------ upload from the tablet (picker) */
static char pick_dir[PATH_MAX]; static char **pick_names; static bool *pick_isdir; static int npick; static bool picker_open;
static void pick_load(void) {
	for (int i = 0; i < npick; i++) free(pick_names[i]);
	free(pick_names); free(pick_isdir); pick_names = NULL; pick_isdir = NULL; npick = 0;
	DIR *d = opendir(pick_dir); if (!d) return; struct dirent *e; int cap = 0;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", pick_dir, e->d_name); struct stat st; if (stat(p, &st)) continue;
		bool dir = S_ISDIR(st.st_mode), ok = dir;
		for (int s = 0; s < NSYS && !ok; s++) ok = has_ext(e->d_name, SYS[s].exts);
		if (!ok) continue;
		if (npick == cap) { cap = cap ? cap * 2 : 32; pick_names = realloc(pick_names, cap * sizeof *pick_names); pick_isdir = realloc(pick_isdir, cap * sizeof *pick_isdir); }
		pick_names[npick] = strdup(e->d_name); pick_isdir[npick++] = dir;
	}
	closedir(d);
	for (int i = 1; i < npick; i++) for (int k = i; k > 0 && (pick_isdir[k] > pick_isdir[k - 1] || (pick_isdir[k] == pick_isdir[k - 1] && strcasecmp(pick_names[k], pick_names[k - 1]) < 0)); k--) {
		char *t = pick_names[k]; pick_names[k] = pick_names[k - 1]; pick_names[k - 1] = t; bool b = pick_isdir[k]; pick_isdir[k] = pick_isdir[k - 1]; pick_isdir[k - 1] = b;
	}
}
static bool copy_in(const char *src, int s) {
	const char *b = strrchr(src, '/'); b = b ? b + 1 : src;
	char dst[PATH_MAX]; snprintf(dst, sizeof dst, "%s/%s/%s", games_dir, SYS[s].dir, b);
	FILE *in = fopen(src, "rb"), *out = in ? fopen(dst, "wb") : NULL;
	if (!in || !out) { if (in) fclose(in); snprintf(err_msg, sizeof err_msg, "%s: %s", b, strerror(errno)); err_open = true; return false; }
	char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
	fclose(in); fclose(out); return true;
}

/* ------------------------------------------------------------------ upload from the PC: a small web page on the tablet */
#define PORT 8086
static int srv_fd = -1; static pthread_t srv_t; static char my_ip[64]; static int uploads_done;
static void local_ip(void) {
	struct ifaddrs *ia, *a; snprintf(my_ip, sizeof my_ip, "127.0.0.1");
	if (getifaddrs(&ia)) return;
	for (a = ia; a; a = a->ifa_next) if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, "lo")) {
		inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, my_ip, sizeof my_ip); break;
	}
	freeifaddrs(ia);
}
static void sendall(int c, const char *s, size_t n) { while (n) { ssize_t w = send(c, s, n, MSG_NOSIGNAL); if (w <= 0) return; s += w; n -= w; } }
#include "upload_html.h"
/* what the PC is sending now (the dialog on the tablet shows it too) */
static struct { bool on; int i, n; long long got, len; char name[200]; } up; static pthread_mutex_t up_mx = PTHREAD_MUTEX_INITIALIZER;
static void up_tick(void *d) { (void)d; tw_redraw(); }
static void reply(int c, int code, const char *ctype, const void *body, size_t n) {
	char hd[300]; int hn = snprintf(hd, sizeof hd, "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
		code, code == 200 ? "OK" : code == 404 ? "Not Found" : "Error", ctype, n);
	sendall(c, hd, hn); sendall(c, body, n);
}
static void reply_text(int c, int code, const char *t) { reply(c, code, "text/plain; charset=utf-8", t, strlen(t)); }
static int hexv(int ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; }
static bool qparam(const char *q, const char *k, char *out, size_t n) {
	size_t kl = strlen(k); const char *p = q;
	while (p && *p) {
		if (!strncmp(p, k, kl) && p[kl] == '=') {
			p += kl + 1; size_t o = 0;
			while (*p && *p != '&' && *p != ' ' && o < n - 1) {
				if (*p == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) { out[o++] = (char)(hexv(p[1]) * 16 + hexv(p[2])); p += 3; }
				else { out[o++] = *p == '+' ? ' ' : *p; p++; }
			}
			out[o] = 0; return true;
		}
		p = strchr(p, '&'); if (p) p++;
	}
	return false;
}
static void serve_file(int c, const char *path, const char *ctype) {
	size_t n; char *d = tw_read_file(path, &n);
	if (!d) { reply_text(c, 404, "not found"); return; }
	reply(c, 200, ctype, d, n); free(d);
}
static void serve_consoles(int c) {
	json_object *a = json_object_new_array();
	for (int s = 0; s < NSYS; s++) {
		json_object *o = json_object_new_object();
		json_object_object_add(o, "dir", json_object_new_string(SYS[s].dir)); json_object_object_add(o, "name", json_object_new_string(SYS[s].name));
		json_object_object_add(o, "exts", json_object_new_string(SYS[s].exts)); json_object_array_add(a, o);
	}
	const char *t = json_object_to_json_string(a); reply(c, 200, "application/json", t, strlen(t)); json_object_put(a);
}
static void serve_games(int c) {   /* read from the folders: the list in G belongs to the main thread */
	json_object *a = json_object_new_array();
	for (int s = 0; s < NSYS; s++) {
		char d[PATH_MAX]; snprintf(d, sizeof d, "%s/%s", games_dir, SYS[s].dir);
		DIR *dir = opendir(d); if (!dir) continue; struct dirent *e;
		while ((e = readdir(dir))) {
			if (e->d_name[0] == '.' || !has_ext(e->d_name, SYS[s].exts)) continue;
			char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", d, e->d_name); struct stat st; if (stat(p, &st)) continue;
			json_object *o = json_object_new_object();
			json_object_object_add(o, "sys", json_object_new_int(s)); json_object_object_add(o, "name", json_object_new_string(e->d_name));
			json_object_object_add(o, "size", json_object_new_int64(st.st_size)); json_object_array_add(a, o);
		}
		closedir(dir);
	}
	const char *t = json_object_to_json_string(a); reply(c, 200, "application/json", t, strlen(t)); json_object_put(a);
}
static void after_upload(void *d) {
	char *name = d; uploads_done++; scan();
	char t[260]; snprintf(t, sizeof t, "Received: %s", name); tw_toast(t); free(name);
}
/* POST /up?sys=N&i=K&n=M&name=FILE, the body is the file */
static void receive(int c, const char *head, size_t n, const char *q) {
	char v[300]; int sys = qparam(q, "sys", v, sizeof v) ? atoi(v) : -1;
	char name[256] = ""; qparam(q, "name", name, sizeof name);
	const char *base = strrchr(name, '/'); base = base ? base + 1 : name; const char *b2 = strrchr(base, '\\'); base = b2 ? b2 + 1 : base;
	char *cl = strcasestr(head, "Content-Length:"); long long clen = cl ? strtoll(cl + 15, NULL, 10) : -1;
	if (sys < 0 || sys >= NSYS || !*base || base[0] == '.' || strstr(base, "..") || clen < 0) { reply_text(c, 400, "bad request"); return; }
	if (!has_ext(base, SYS[sys].exts)) { reply_text(c, 400, "not a game for this console"); return; }
	if (clen > 2048LL * 1024 * 1024) { reply_text(c, 400, "too big"); return; }
	if (strcasestr(head, "Expect: 100-continue")) sendall(c, "HTTP/1.1 100 Continue\r\n\r\n", 25);
	char dst[PATH_MAX], part[PATH_MAX + 8]; snprintf(dst, sizeof dst, "%s/%s/%s", games_dir, SYS[sys].dir, base); snprintf(part, sizeof part, "%s.part", dst);
	FILE *f = fopen(part, "wb"); if (!f) { reply_text(c, 500, strerror(errno)); return; }
	pthread_mutex_lock(&up_mx);
	up.on = true; up.i = qparam(q, "i", v, sizeof v) ? atoi(v) : 1; up.n = qparam(q, "n", v, sizeof v) ? atoi(v) : 1;
	up.got = 0; up.len = clen; snprintf(up.name, sizeof up.name, "%s", base);
	pthread_mutex_unlock(&up_mx);
	const char *hend = strstr(head, "\r\n\r\n"); size_t have = hend ? n - (size_t)(hend + 4 - head) : 0;
	if (have > (size_t)clen) have = (size_t)clen;
	bool ok = !have || fwrite(hend + 4, 1, have, f) == have;
	long long got = have; char buf[65536]; double last = tw_now();
	while (ok && got < clen) {
		ssize_t r = recv(c, buf, (size_t)fmin(sizeof buf, (double)(clen - got)), 0); if (r <= 0) { ok = false; break; }
		if (fwrite(buf, 1, r, f) != (size_t)r) ok = false;
		got += r; up.got = got;
		if (tw_now() - last > 300) { last = tw_now(); tw_post(up_tick, NULL); }
	}
	if (fclose(f)) ok = false;
	pthread_mutex_lock(&up_mx); up.on = false; pthread_mutex_unlock(&up_mx);
	if (!ok || rename(part, dst)) { unlink(part); reply_text(c, 500, ok ? strerror(errno) : "the connection was cut"); tw_post(up_tick, NULL); return; }
	reply(c, 200, "application/json", "{\"ok\":true}", 11);
	tw_post(after_upload, strdup(base));
}
static void *server(void *a) {
	(void)a;
	for (;;) {
		int c = accept(srv_fd, NULL, NULL); if (c < 0) { if (errno == EINTR) continue; break; }
		struct timeval tv = { 30, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		char head[16384]; size_t n = 0;
		while (n < sizeof head - 1) { ssize_t r = recv(c, head + n, sizeof head - 1 - n, 0); if (r <= 0) break; n += r; head[n] = 0; if (strstr(head, "\r\n\r\n")) break; }
		head[n] = 0;
		char meth[8] = "", path[1024] = ""; sscanf(head, "%7s %1023s", meth, path);
		char *q = strchr(path, '?'); if (q) *q++ = 0; else q = path + strlen(path);
		char pic[PATH_MAX];
		if (!strcmp(meth, "POST") && !strcmp(path, "/up")) receive(c, head, n, q);
		else if (!strcmp(path, "/consoles")) serve_consoles(c);
		else if (!strcmp(path, "/games")) serve_games(c);
		else if (!strcmp(path, "/font/r.ttf")) serve_file(c, "/usr/local/share/goya/touchwiz/fonts/system_Roboto-Regular.ttf", "font/ttf");
		else if (!strcmp(path, "/font/b.ttf")) serve_file(c, "/usr/local/share/goya/touchwiz/fonts/system_Roboto-Bold.ttf", "font/ttf");
		else if (!strcmp(path, "/pic/icon_gamehub_logo.png") || !strcmp(path, "/pic/bg_installed.png")) {
			snprintf(pic, sizeof pic, "/usr/local/share/goya/touchwiz/" GH "%s", path + 5); serve_file(c, pic, "image/png");
		}
		else if (!strcmp(path, "/") || !strcmp(path, "/index.html")) reply(c, 200, "text/html; charset=utf-8", UPLOAD_HTML, sizeof UPLOAD_HTML - 1);
		else reply_text(c, 404, "not found");
		close(c);
	}
	return NULL;
}
static bool server_start(void) {
	if (srv_fd >= 0) return true;
	srv_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int one = 1; setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
	if (bind(srv_fd, (struct sockaddr *)&sa, sizeof sa) || listen(srv_fd, 4)) { close(srv_fd); srv_fd = -1; return false; }
	pthread_create(&srv_t, NULL, server, NULL); pthread_detach(srv_t);
	return true;
}
static void server_stop(void) { if (srv_fd >= 0) { shutdown(srv_fd, SHUT_RDWR); close(srv_fd); srv_fd = -1; } }

/* ------------------------------------------------------------------ drawing */
static void top_bar(cairo_t *cr, int w) {
	tw_rect r = tw_r(0, 0, w, TW_AB_H);
	if (!tw_9(cr, "ics-framework/ab_solid_dark_holo", r)) tw_fill_rect(cr, r, 0x1b1b1b);
	tw_pic_fit(cr, GH "icon_gamehub_logo", tw_r(10, 8, 40, 40));
	tw_text(cr, "Game Hub", tw_r(58, 0, 200, TW_AB_H), 20, 0xffffff, TW_MIDDLE);
	const char *tabs[] = { "My games", "Consoles" };
	double x = w - 64 - 2 * 150;
	for (int i = 0; i < 2; i++) {
		tw_rect tr = tw_r(x + i * 150, 0, 150, TW_AB_H);
		if (tw_tap(tw_id("tab", i), tr)) tab = i;
		if (tab == i) tw_9(cr, GH "navi_sel", tr); else if (tw_held(tw_id("tab", i), tr)) tw_9(cr, GH "navi_nor", tr);
		tw_text(cr, tabs[i], tr, 16, tab == i ? 0xffffff : 0xcfd8e0, TW_CENTER | TW_MIDDLE);
	}
	if (tw_ab_action(tw_id("upload", 0), cr, 0, "ics-framework/ic_menu_add")) upload_menu = true;
	if (!tw_img("ics-framework/ic_menu_add")) tw_text(cr, "+", tw_r(w - 64, 0, 64, TW_AB_H), 30, 0xffffff, TW_CENTER | TW_MIDDLE);
}
static void games_grid(cairo_t *cr, tw_rect r) {
	if (!tw_pic_fill(cr, GH "bg_installed", r)) tw_fill_rect(cr, r, 0x0d1117);
	if (!NG) {
		tw_text(cr, "No games yet.", tw_r(r.x, r.y + r.h / 2 - 60, r.w, 30), 20, 0xffffff, TW_CENTER);
		tw_text(cr, "Tap + to add games from this tablet or from your PC over Wi-Fi.", tw_r(r.x + 30, r.y + r.h / 2 - 20, r.w - 60, 50), 16, 0xc0c8d0, TW_CENTER | TW_WRAP);
		if (tw_button(tw_id("addfirst", 0), cr, tw_r(r.x + r.w / 2 - 100, r.y + r.h / 2 + 40, 200, 50), "Add games")) upload_menu = true;
		return;
	}
	double cw = 150, ch = 172; int cols = (int)fmax(1, floor((r.w - 20) / cw)); cw = (r.w - 20) / cols;
	int rows = (NG + cols - 1) / cols;
	double off = tw_scroll_begin(cr, tw_id("grid", 0), r, rows * ch + 20);
	for (int i = 0; i < NG; i++) {
		tw_rect c = tw_r(r.x + 10 + (i % cols) * cw, r.y + 12 + (i / cols) * ch - off, cw, ch);
		if (c.y + ch < r.y || c.y > r.y + r.h) continue;
		game *g = &G[i]; int id = tw_id("game", i);
		tw_rect ib = tw_r(c.x + (cw - 108) / 2, c.y + 4, 108, 108);
		if (!g->icon_tried) { g->icon_tried = true; if (!strcmp(SYS[g->sys].dir, "J2ME")) g->icon = jar_icon(g->path);
			char pic[PATH_MAX]; snprintf(pic, sizeof pic, "%.*s.png", (int)(strrchr(g->path, '.') - g->path), g->path); if (!g->icon) g->icon = tw_load(pic, 104, 104); }
		if (g->icon) {
			double iw = cairo_image_surface_get_width(g->icon), ih = cairo_image_surface_get_height(g->icon), k = fmin(100 / iw, 100 / ih);
			if (k > 2) k = floor(k);   /* small J2ME icons: whole-pixel steps, crisp like 2010 */
			cairo_save(cr); cairo_translate(cr, ib.x + (108 - iw * k) / 2, ib.y + (108 - ih * k) / 2); cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, g->icon, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), k >= 2 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
		} else tw_pic_fit(cr, GH "gamehub_image_default", ib);
		if (tw_held(id, c)) tw_pic_fill(cr, GH "gamehub_image_sel", ib);
		if (tw_longpress(id, c)) { cur_game = i; game_menu = true; }
		if (tw_tap(id, c)) play(i);
		tw_text(cr, g->title, tw_r(c.x + 4, c.y + 116, cw - 8, 20), 13, 0xf0f0f0, TW_CENTER);
		tw_text(cr, SYS[g->sys].dir, tw_r(c.x + 4, c.y + 136, cw - 8, 18), 12, 0xf2b13a, TW_CENTER);
	}
	tw_scroll_end(cr);
}
static void consoles(cairo_t *cr, tw_rect r) {
	if (!tw_pic_fill(cr, GH "bg_installed", r)) tw_fill_rect(cr, r, 0x0d1117);
	double off = tw_scroll_begin(cr, tw_id("cons", 0), r, NSYS * 64 + 10);
	for (int s = 0; s < NSYS; s++) {
		tw_rect row = tw_r(r.x, r.y + 5 + s * 64 - off, r.w, 64);
		int n = 0; for (int i = 0; i < NG; i++) n += G[i].sys == s;
		if (tw_row(tw_id("con", s), cr, row)) ctl_edit_open(SYS[s].dir, NULL, SYS[s].name);
		tw_text(cr, SYS[s].name, tw_r(row.x + 20, row.y + 8, row.w / 2, 28), 18, 0xffffff, 0);
		tw_text(cr, "Tap to set the controls on the screen", tw_r(row.x + 20, row.y + 36, row.w / 2, 20), 13, 0x8fa0b0, 0);
		char t[160]; bool ok = core_path(s) != NULL;
		snprintf(t, sizeof t, "%d game%s%s", n, n == 1 ? "" : "s", ok ? "" : "  ·  emulator not installed");
		tw_text(cr, t, tw_r(row.x + row.w / 2, row.y, row.w / 2 - 20, row.h), 14, ok ? 0xc0c8d0 : 0xf27a3a, TW_MIDDLE | TW_RIGHT);
	}
	tw_scroll_end(cr);
}
static void picker(cairo_t *cr, int w, int h) {
	cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
	tw_rect r = tw_r(30, 30, w - 60, h - 60);
	tw_layer_push(tw_r(0, 0, w, h));
	if (!tw_9(cr, "ics-framework/dialog_full_holo_dark", tw_r(r.x - 12, r.y - 12, r.w + 24, r.h + 24))) tw_fill_rect(cr, r, 0x282b2e);
	tw_text(cr, "Choose a game file", tw_r(r.x + 20, r.y, r.w - 40, 56), 20, 0x33b5e5, TW_MIDDLE);
	tw_text(cr, pick_dir, tw_r(r.x + 20, r.y + 50, r.w - 40, 24), 13, 0xa0a0a0, 0);
	tw_rect lr = tw_r(r.x, r.y + 80, r.w, r.h - 80 - 64);
	double off = tw_scroll_begin(cr, tw_id("pick", 0), lr, (npick + 1) * 56);
	int act = -2;
	for (int i = -1; i < npick; i++) {
		tw_rect ir = tw_r(lr.x, lr.y + (i + 1) * 56 - off, lr.w, 56);
		if (ir.y + 56 < lr.y || ir.y > lr.y + lr.h) continue;
		if (tw_row(tw_id("pk", i + 1), cr, ir)) act = i;
		tw_pic_fit(cr, i < 0 || pick_isdir[i] ? "ics-sectabletmyfiles/myfiles_icon_folder" : "ics-sectabletmyfiles/myfiles_file_etc", tw_r(ir.x + 14, ir.y + 8, 40, 40));
		tw_text(cr, i < 0 ? ".. (up)" : pick_names[i], tw_r(ir.x + 64, ir.y, ir.w - 80, ir.h), 16, 0xffffff, TW_MIDDLE);
	}
	tw_scroll_end(cr);
	if (tw_button(tw_id("pkcancel", 0), cr, tw_r(r.x + r.w - 170, r.y + r.h - 58, 150, 46), "Cancel")) picker_open = false;
	tw_layer_pop();
	if (act == -1) { char *s = strrchr(pick_dir, '/'); if (s && s != pick_dir) *s = 0; else snprintf(pick_dir, sizeof pick_dir, "/"); pick_load(); tw_scroll_to(tw_id("pick", 0), 0); }
	else if (act >= 0) {
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", strcmp(pick_dir, "/") ? pick_dir : "", pick_names[act]);
		if (pick_isdir[act]) { snprintf(pick_dir, sizeof pick_dir, "%s", p); pick_load(); tw_scroll_to(tw_id("pick", 0), 0); }
		else { snprintf(picked, sizeof picked, "%s", p); picker_open = false; sys_pick = true; }
	}
}

static void frame(cairo_t *cr, int w, int h) {
	ctl_note_size(w, h);
	if (ctl_edit_active()) { ctl_edit_draw(cr, w, h); tw_toast_draw(cr); return; }
	if (loading >= 0) { loading_draw(cr, w, h); return; }
	tw_background(cr);
	tw_rect body = tw_r(0, TW_AB_H, w, h - TW_AB_H);
	if (tab == 0) games_grid(cr, body); else consoles(cr, body);
	top_bar(cr, w);

	const char *um[] = { "From this tablet", "From my PC (Wi-Fi)" };
	int u = tw_menu(cr, &upload_menu, w - 280, TW_AB_H, um, 2);
	if (u == 0) { snprintf(pick_dir, sizeof pick_dir, "%s/Downloads", getenv("HOME")); if (access(pick_dir, R_OK)) snprintf(pick_dir, sizeof pick_dir, "%s", getenv("HOME")); pick_load(); picker_open = true; }
	else if (u == 1) { local_ip(); if (server_start()) wifi_open = true; else { snprintf(err_msg, sizeof err_msg, "Could not open port %d.", PORT); err_open = true; } }
	if (picker_open) picker(cr, w, h);
	/* which console: the one whose file types match comes first */
	if (sys_pick) {
		const char *names[NSYS]; int map[NSYS], n = 0;
		for (int s = 0; s < NSYS; s++) if (has_ext(picked, SYS[s].exts) && strcmp(SYS[s].exts, "zip")) { map[n] = s; names[n++] = SYS[s].name; }
		for (int s = 0; s < NSYS; s++) { bool in = false; for (int k = 0; k < n; k++) in |= map[k] == s; if (!in) { map[n] = s; names[n++] = SYS[s].name; } }
		int c = tw_dialog_list(cr, &sys_pick, "Which console is it for?", names, n, -3);
		if (c >= 0 && copy_in(picked, map[c])) { scan(); tab = 0; tw_toast("Game added"); }
	}
	if (wifi_open) {
		char m[600], st[300];
		pthread_mutex_lock(&up_mx);
		if (up.on) snprintf(st, sizeof st, "Receiving %d/%d: %s\n%.1f / %.1f MB", up.i, up.n, up.name, up.got / 1048576.0, up.len / 1048576.0);
		else snprintf(st, sizeof st, "Games received: %d", uploads_done);
		pthread_mutex_unlock(&up_mx);
		snprintf(m, sizeof m, "On your PC (same Wi-Fi), open this address in the browser:\n\nhttp://%s:%d\n\nThen drag the game files onto the page. Keep this window open.\n\n%s", my_ip, PORT, st);
		const char *b[] = { "Stop" };
		if (tw_dialog(cr, &wifi_open, "Send games from your PC", m, b, 1) != -1) server_stop();
	}
	if (game_menu && cur_game >= 0 && cur_game < NG) {
		char gk[PATH_MAX + 8]; snprintf(gk, sizeof gk, "game:%s", G[cur_game].path);
		bool own = ctl_game_has_own(gk);
		bool fs = tw_cfg("gh_fullscreen", "1")[0] == '1';
		const char *gm[] = { "Play", "Controls for this game", "Add to the app list", "Delete", fs ? "Full screen: on (all games)" : "Full screen: off (all games)", "Use the console's controls" };
		int c = tw_dialog_list(cr, &game_menu, G[cur_game].title, gm, own ? 6 : 5, -3);
		if (c == 4) { tw_cfg_set("gh_fullscreen", fs ? "0" : "1"); tw_toast(fs ? "Games keep the system bar" : "Games fill the screen (swipe up from the bottom edge for the bar)"); c = -9; }
		else if (c == 5) c = 4;
		if (c == 0) play(cur_game);
		else if (c == 1) { char t[260]; snprintf(t, sizeof t, "%s  (%s)", G[cur_game].title, SYS[G[cur_game].sys].name); ctl_edit_open(SYS[G[cur_game].sys].dir, gk, t); }
		else if (c == 2) add_to_apps(cur_game); else if (c == 3) del_ask = true;
		else if (c == 4) { ctl_game_forget(gk); tw_toast("This game uses the console's controls"); }
	}
	if (del_ask && cur_game >= 0) {
		char m[300]; snprintf(m, sizeof m, "Delete \"%s\" from the tablet?", G[cur_game].title);
		const char *b[] = { "Cancel", "Delete" };
		if (tw_dialog(cr, &del_ask, "Delete game", m, b, 2) == 1) { unlink(G[cur_game].path); scan(); }
	}
	const char *ok[] = { "OK" };
	tw_dialog(cr, &err_open, "Game Hub", err_msg, ok, 1);
	(void)info_open;
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (loading >= 0) { loading = -1; return true; }
	if (ctl_edit_back()) return true;
	if (picker_open) { picker_open = false; return true; }
	if (upload_menu || sys_pick || game_menu || del_ask || err_open) { upload_menu = sys_pick = game_menu = del_ask = err_open = false; return true; }
	if (wifi_open) { wifi_open = false; server_stop(); return true; }
	if (tab) { tab = 0; return true; }
	return false;
}

int main(int argc, char **argv) {
	snprintf(games_dir, sizeof games_dir, "%s/Games", getenv("HOME") ? getenv("HOME") : "/tmp"); mkdir(games_dir, 0755);
	snprintf(conf_dir, sizeof conf_dir, "%s/.config/goya-gamehub", getenv("HOME") ? getenv("HOME") : "/tmp"); mkdir(conf_dir, 0755);
	ctl_init(conf_dir);
	scan();
	if (argc > 2 && !strcmp(argv[1], "--overlay")) {   /* write a console's RetroArch overlay and print its path (checks) */
		char ov[PATH_MAX]; double op; if (!ctl_write_overlay(argv[2], NULL, ov, sizeof ov, &op)) return 1;
		printf("%s\nopacity %.2f\n", ov, op); return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--play")) {   /* a game from the app list */
		for (int i = 0; i < NG; i++) if (!strcmp(G[i].path, argv[2])) { play(i); return 0; }
		fprintf(stderr, "game not found: %s\n", argv[2]); return 1;
	}
	if (!tw_init(argc, argv, "goya-gamehub", "Game Hub")) return 1;
	if (argc > 2 && !strcmp(argv[1], "--controls")) { for (int s = 0; s < NSYS; s++) if (!strcmp(SYS[s].dir, argv[2])) ctl_edit_open(SYS[s].dir, NULL, SYS[s].name); }
	tw_on_back(on_back);
	tw_run(frame);
	server_stop();
	return 0;
}
