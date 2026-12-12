/* Imported TouchWiz artwork and system sounds.
 * Goya ships no Samsung files: tools/goya-import-touchwiz copies them from the user's own APKs into
 * ~/.local/share/goya/touchwiz or /usr/local/share/goya/touchwiz. Every lookup returns NULL when the
 * file is not there, and the callers then draw their own built-in artwork. */
#include "goya.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define NCACHE 1024
static struct ent { char *key; cairo_surface_t *s; struct np *np; bool tried; } cache[NCACHE];

static unsigned h33(const char *s) { unsigned h = 5381; while (*s) h = h * 33 + (unsigned char)*s++; return h; }

static const char *base_dir(int i) {
	static char home[400];
	if (i == 0) { snprintf(home, sizeof home, "%s/.local/share/goya/touchwiz", getenv("HOME") ? getenv("HOME") : "/nonexistent"); return home; }
	return "/usr/local/share/goya/touchwiz";
}

bool tw_on(void) {
	static int state = -1; static double checked;
	if (strcmp(cfg_get("theme", "touchwiz"), "touchwiz")) return false;
	if (state < 0 || now_ms() - checked > 10000) {
		checked = now_ms(); state = 0;
		for (int i = 0; i < 2; i++) { char p[500]; snprintf(p, sizeof p, "%s/IMPORTED", base_dir(i)); if (access(p, R_OK) == 0) state = 1; }
	}
	return state == 1;
}

const char *tw_path(const char *rel) {
	static char out[600];
	if (!tw_on()) return NULL;
	for (int i = 0; i < 2; i++) { snprintf(out, sizeof out, "%s/%s", base_dir(i), rel); if (access(out, R_OK) == 0) return out; }
	return NULL;
}

static struct ent *lookup(const char *key) {
	unsigned h = h33(key) % NCACHE;
	for (int k = 0; k < NCACHE; k++) {
		struct ent *e = &cache[(h + k) % NCACHE];
		if (!e->key) { e->key = strdup(key); return e; }
		if (!strcmp(e->key, key)) return e;
	}
	return &cache[h];   /* full: reuse (never happens with the sizes used here) */
}

static cairo_surface_t *load_file(const char *p) {
	size_t n = strlen(p);
	if (n > 4 && !strcmp(p + n - 4, ".png")) {
		cairo_surface_t *s = cairo_image_surface_create_from_png(p);
		if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
		cairo_surface_destroy(s);
		return NULL;
	}
	return image_load_full(p);
}

/* "pkg/name": the landscape variant (pkg/land/name) wins in landscape */
static struct ent *get(const char *name) {
	if (!tw_on()) return NULL;
	bool land = G.W >= G.H;
	char key[300]; snprintf(key, sizeof key, "%s%s", land ? "L:" : "P:", name);
	struct ent *e = lookup(key);
	if (e->tried) return e;
	e->tried = true;
	const char *sl = strchr(name, '/');
	char cand[5][300]; int nc = 0;
	/* only the P3110 (Galaxy Tab 2, Android 4.0.4) firmware set: "ics-<apk>/name"; a plain "pkg/name" means the
	 * same APK ("launcher" = SecLauncher2) */
	char pkg[64] = ""; if (sl) snprintf(pkg, sizeof pkg, "%.*s", (int)(sl - name), name);
	if (sl && strncmp(name, "ics-", 4) && strcmp(pkg, "app-icons") && strcmp(pkg, "wallpapers") && strcmp(pkg, "sounds") && strcmp(pkg, "fonts")) {
		const char *alias = !strcmp(pkg, "launcher") ? "launcher2" : pkg;
		if (land) snprintf(cand[nc++], 300, "ics-%s/land/%s", alias, sl + 1);
		snprintf(cand[nc++], 300, "ics-%s/%s", alias, sl + 1);
	} else {
		if (land && sl) snprintf(cand[nc++], 300, "%.*s/land/%s", (int)(sl - name), name, sl + 1);
		snprintf(cand[nc++], 300, "%s", name);
	}
	for (int c = 0; c < nc && !e->s; c++) {
		const char *ext[] = { ".png", ".jpg" };
		for (int x = 0; x < 2 && !e->s; x++) {
			char rel[320]; snprintf(rel, sizeof rel, "%s%s", cand[c], ext[x]);
			const char *p = tw_path(rel);
			if (!p) continue;
			char path[600]; snprintf(path, sizeof path, "%s", p);
			e->s = load_file(path);
			if (e->s) {
				char np[620]; snprintf(np, sizeof np, "%.*s.9", (int)(strlen(path) - 4), path);
				FILE *f = fopen(np, "r");
				if (f) {
					struct np n = { .s = e->s };
					if (fscanf(f, "%d %d %d %d %d %d %d %d", &n.x0, &n.x1, &n.y0, &n.y1, &n.pl, &n.pt, &n.pr, &n.pb) == 8) {
						e->np = malloc(sizeof n); *e->np = n;
					}
					fclose(f);
				}
			}
		}
	}
	return e;
}

cairo_surface_t *tw_img(const char *name) { struct ent *e = get(name); return e ? e->s : NULL; }
struct np *tw_np(const char *name) { struct ent *e = get(name); return e ? e->np : NULL; }

void np_paint(cairo_t *cr, struct np *n, double x, double y, double w, double h) {
	if (!n || !n->s || w < 1 || h < 1) return;
	double sw = cairo_image_surface_get_width(n->s), sh = cairo_image_surface_get_height(n->s);
	double sx[4] = { 0, n->x0, n->x1, sw }, sy[4] = { 0, n->y0, n->y1, sh };
	double fl = n->x0, fr = sw - n->x1, ft = n->y0, fb = sh - n->y1;
	double kx = fl + fr > w ? w / (fl + fr) : 1, ky = ft + fb > h ? h / (ft + fb) : 1;
	double dx[4] = { x, x + fl * kx, x + w - fr * kx, x + w }, dy[4] = { y, y + ft * ky, y + h - fb * ky, y + h };
	for (int i = 0; i < 4; i++) { dx[i] = round(dx[i]); dy[i] = round(dy[i]); }   /* whole pixels: no seams between the pieces */
	for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
		double sww = sx[i + 1] - sx[i], shh = sy[j + 1] - sy[j], dww = dx[i + 1] - dx[i], dhh = dy[j + 1] - dy[j];
		if (sww <= 0 || shh <= 0 || dww <= 0 || dhh <= 0) continue;
		cairo_save(cr);
		cairo_rectangle(cr, dx[i], dy[j], dww, dhh); cairo_clip(cr);
		cairo_translate(cr, dx[i], dy[j]); cairo_scale(cr, dww / sww, dhh / shh);
		cairo_set_source_surface(cr, n->s, -sx[i], -sy[j]);
		cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
		cairo_paint(cr);
		cairo_restore(cr);
	}
}

bool tw_fill(cairo_t *cr, const char *name, double x, double y, double w, double h) {
	cairo_surface_t *s = tw_img(name); if (!s || w < 1 || h < 1) return false;
	double sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s);
	cairo_save(cr); cairo_translate(cr, x, y); cairo_scale(cr, w / sw, h / sh);
	cairo_set_source_surface(cr, s, 0, 0); cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_rectangle(cr, 0, 0, sw, sh); cairo_fill(cr); cairo_restore(cr);
	return true;
}
bool tw_put(cairo_t *cr, const char *name, double x, double y) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	cairo_set_source_surface(cr, s, x, y); cairo_paint(cr);
	return true;
}
bool tw_fit(cairo_t *cr, const char *name, double x, double y, double w, double h) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	double sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s);
	double k = w / sw < h / sh ? w / sw : h / sh;
	cairo_save(cr); cairo_translate(cr, x + (w - sw * k) / 2, y + (h - sh * k) / 2); cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0); cairo_paint(cr); cairo_restore(cr);
	return true;
}
/* nine-patch drawn so that its content area (inside the padding) is the given box: shadows fall outside */
bool tw_9pad(cairo_t *cr, const char *name, double x, double y, double w, double h) {
	struct np *n = tw_np(name);
	if (!n) return tw_fill(cr, name, x, y, w, h);
	np_paint(cr, n, x - n->pl, y - n->pt, w + n->pl + n->pr, h + n->pt + n->pb);
	return true;
}
/* an imported picture used as a stencil, painted in one colour */
bool tw_tint(cairo_t *cr, const char *name, double x, double y, double r, double g, double b, double a) {
	cairo_surface_t *s = tw_img(name); if (!s) return false;
	cairo_set_source_rgba(cr, r, g, b, a); cairo_mask_surface(cr, s, x, y);
	return true;
}
bool tw_9(cairo_t *cr, const char *name, double x, double y, double w, double h) {
	struct np *n = tw_np(name);
	if (n) { np_paint(cr, n, x, y, w, h); return true; }
	return tw_fill(cr, name, x, y, w, h);
}

/* ------------------------------------------------------------------ system sounds */
void sound_play(const char *ev) {
	if (cfg_get("sounds", "1")[0] == '0') return;
	if (!strcmp(ev, "touch") && cfg_get("touch_sounds", "1")[0] == '0') return;
	if ((!strcmp(ev, "lock") || !strcmp(ev, "unlock") || !strcmp(ev, "flare_tap") || !strcmp(ev, "unlock_circle")) && cfg_get("lock_sounds", "1")[0] == '0') return;
	static char last_ev[32]; static double last_t;
	if (!strcmp(last_ev, ev) && now_ms() - last_t < 70) return;
	snprintf(last_ev, sizeof last_ev, "%s", ev); last_t = now_ms();
	char rel[80], file[600] = "";
	snprintf(rel, sizeof rel, "sounds/%s.ogg", ev);
	const char *p = tw_path(rel);
	if (p) snprintf(file, sizeof file, "%s", p);
	else {   /* freedesktop sound theme (package sound-theme-freedesktop) */
		static const char *fd[][2] = { { "screenshot", "camera-shutter" }, { "volume", "audio-volume-change" },
			{ "charger", "power-plug" }, { "lowbattery", "dialog-warning" }, { "notify", "message-new-instant" },
			{ "lock", "" }, { NULL, NULL } };
		for (int i = 0; fd[i][0]; i++) if (!strcmp(fd[i][0], ev) && fd[i][1][0]) {
			snprintf(file, sizeof file, "/usr/share/sounds/freedesktop/stereo/%s.oga", fd[i][1]);
			if (access(file, R_OK) != 0) file[0] = 0;
		}
	}
	if (!file[0]) return;
	/* goya-sounds keeps the sounds decoded and plays them without starting a process per click */
	static int sfd = -1; static double failed_t;
	if (sfd < 0 && now_ms() - failed_t > 30000) {
		int sv[2];
		if (!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
			pid_t c = fork();
			if (c == 0) {
				if (fork() == 0) { dup2(sv[1], 0); int nul = open("/dev/null", O_RDWR); if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); } execlp("goya-sounds", "goya-sounds", (char *)NULL); _exit(127); }
				_exit(0);
			}
			close(sv[1]);
			if (c > 0) { waitpid(c, NULL, 0); sfd = sv[0]; fcntl(sfd, F_SETFL, O_NONBLOCK); } else close(sv[0]);
		}
	}
	if (sfd >= 0) {
		char line[620]; int n = snprintf(line, sizeof line, "%s\n", file);
		if (send(sfd, line, n, MSG_NOSIGNAL) == n) return;
		if (errno != EAGAIN) { close(sfd); sfd = -1; failed_t = now_ms(); }   /* it died: the old way for a while */
	}
	char cmd[1400];
	snprintf(cmd, sizeof cmd, "if command -v pw-play >/dev/null; then exec pw-play --volume=0.8 '%s'; else exec paplay '%s'; fi 2>/dev/null", file, file);
	spawn(cmd);
}
