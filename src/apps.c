#include "goya.h"
#include <ctype.h>
#include <dirent.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

struct app *apps[MAX_APPS];
int n_apps;

/* ------------------------------------------------------------------ images */
static cairo_surface_t *pixbuf_to_cairo(GdkPixbuf *pb) {
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	int nc = gdk_pixbuf_get_n_channels(pb), rs = gdk_pixbuf_get_rowstride(pb);
	bool alpha = gdk_pixbuf_get_has_alpha(pb);
	const guchar *src = gdk_pixbuf_read_pixels(pb);
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	unsigned char *dst = cairo_image_surface_get_data(cs);
	int ds = cairo_image_surface_get_stride(cs);
	for (int y = 0; y < h; y++) {
		const guchar *s = src + y * rs;
		uint32_t *d = (uint32_t *)(dst + y * ds);
		for (int x = 0; x < w; x++, s += nc) {
			unsigned a = alpha ? s[3] : 255;
			unsigned r = s[0] * a / 255, g = s[1] * a / 255, b = s[2] * a / 255;
			d[x] = (a << 24) | (r << 16) | (g << 8) | b;
		}
	}
	cairo_surface_mark_dirty(cs);
	return cs;
}

/* load an image at its own size */
cairo_surface_t *image_load_full(const char *path) {
	GError *err = NULL;
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &err);
	if (!pb) { if (err) g_error_free(err); return NULL; }
	cairo_surface_t *cs = pixbuf_to_cairo(pb);
	g_object_unref(pb);
	return cs;
}

/* load an image; cover=true crops to fill w x h, otherwise fits inside a w x h box */
cairo_surface_t *image_load(const char *path, int w, int h, bool cover) {
	GError *err = NULL;
	GdkPixbuf *pb;
	if (cover) {
		GdkPixbuf *full = gdk_pixbuf_new_from_file(path, &err);
		if (!full) { if (err) g_error_free(err); return NULL; }
		GdkPixbuf *rot = gdk_pixbuf_apply_embedded_orientation(full);
		g_object_unref(full);
		int iw = gdk_pixbuf_get_width(rot), ih = gdk_pixbuf_get_height(rot);
		double s = (double)w / iw > (double)h / ih ? (double)w / iw : (double)h / ih;
		pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, w, h);
		gdk_pixbuf_fill(pb, 0x00000000);   /* transparent: a front layer (PNG) keeps its holes */
		gdk_pixbuf_composite(rot, pb, 0, 0, w, h, (w - iw * s) / 2, (h - ih * s) / 2, s, s, GDK_INTERP_BILINEAR, 255);
		g_object_unref(rot);
	} else {
		pb = gdk_pixbuf_new_from_file_at_scale(path, w, h, TRUE, &err);
		if (!pb) { if (err) g_error_free(err); return NULL; }
	}
	cairo_surface_t *cs = pixbuf_to_cairo(pb);
	g_object_unref(pb);
	return cs;
}

static const char *icon_dirs[] = {
	"%s/.local/share/icons/hicolor", "/usr/share/icons/hicolor", "/usr/share/icons/Adwaita",
	"/usr/share/icons/AdwaitaLegacy", "/usr/share/icons/Papirus", "/usr/share/icons/elementary-xfce",
	"/usr/share/icons/gnome", "/usr/share/icons/breeze", NULL };
static const char *icon_sizes[] = { "scalable", "256x256", "128x128", "96x96", "64x64", "48x48", "512x512", NULL };
static const char *icon_cats[] = { "apps", "categories", "devices", "places", "mimetypes", "legacy", "status", "actions", NULL };

static bool exists(const char *p) { return access(p, R_OK) == 0; }

cairo_surface_t *icon_load(const char *name, int size) {
	if (!name || !*name) return NULL;
	if (name[0] == '/') return exists(name) ? image_load(name, size, size, false) : NULL;
	char p[1024]; const char *home = getenv("HOME");
	for (int d = 0; icon_dirs[d]; d++) {
		char base[512]; snprintf(base, sizeof base, icon_dirs[d], home ? home : "");
		for (int s = 0; icon_sizes[s]; s++) for (int c = 0; icon_cats[c]; c++) {
			snprintf(p, sizeof p, "%s/%s/%s/%s.%s", base, icon_sizes[s], icon_cats[c], name, s ? "png" : "svg");
			if (exists(p)) { cairo_surface_t *cs = image_load(p, size, size, false); if (cs) return cs; }
			if (!s) {
				snprintf(p, sizeof p, "%s/%s/%s/%s.png", base, icon_sizes[s], icon_cats[c], name);
				if (exists(p)) { cairo_surface_t *cs = image_load(p, size, size, false); if (cs) return cs; }
			}
		}
	}
	const char *ext[] = { "svg", "png", "xpm", NULL };
	for (int e = 0; ext[e]; e++) {
		snprintf(p, sizeof p, "/usr/share/pixmaps/%s.%s", name, ext[e]);
		if (exists(p)) { cairo_surface_t *cs = image_load(p, size, size, false); if (cs) return cs; }
	}
	return NULL;
}

/* an icon from one named theme (its index.theme folders, the big ones first): the Windows 7 icons of the programs
 * that are not TabWizDE's own */
/* (an icon pack from the Themes app lives in ~/.local/share/icons; two themes are kept read: the pack and Windows 7) */
struct itheme { char name[64], base[400]; char dirs[96][64]; int ndirs, dsize[96]; bool ok; };
static struct itheme *itheme_get(const char *theme) {
	static struct itheme T[3]; static int next;
	for (int i = 0; i < 3; i++) if (T[i].name[0] && !strcmp(T[i].name, theme)) return T[i].ok ? &T[i] : NULL;
	struct itheme *t = &T[next]; next = (next + 1) % 3;
	memset(t, 0, sizeof *t); snprintf(t->name, sizeof t->name, "%s", theme);
	const char *home = getenv("HOME"); char ip[600]; FILE *f = NULL;
	snprintf(t->base, sizeof t->base, "%s/.local/share/icons/%s", home ? home : "", theme); snprintf(ip, sizeof ip, "%s/index.theme", t->base);
	if (!(f = fopen(ip, "r"))) { snprintf(t->base, sizeof t->base, "/usr/share/icons/%s", theme); snprintf(ip, sizeof ip, "%s/index.theme", t->base); f = fopen(ip, "r"); }
	if (!f) return NULL;
	char l[8192], cur[64] = "";
	while (fgets(l, sizeof l, f)) {
		l[strcspn(l, "\r\n")] = 0;
		if (!strncmp(l, "Directories=", 12) && !t->ndirs) {
			for (char *d = strtok(l + 12, ","); d && t->ndirs < 96; d = strtok(NULL, ","))
				if (strstr(d, "apps") || strstr(d, "categories") || strstr(d, "devices")) { snprintf(t->dirs[t->ndirs], 64, "%s", d); t->dsize[t->ndirs++] = 48; }
		} else if (l[0] == '[') { snprintf(cur, sizeof cur, "%.*s", (int)strcspn(l + 1, "]"), l + 1); }
		else if (!strncmp(l, "Size=", 5)) for (int i = 0; i < t->ndirs; i++) if (!strcmp(t->dirs[i], cur)) t->dsize[i] = atoi(l + 5) * (strstr(cur, "scalable") ? 8 : 1);
	}
	fclose(f);
	for (int a = 1; a < t->ndirs; a++) for (int b = a; b > 0 && t->dsize[b] > t->dsize[b - 1]; b--) {   /* the biggest pictures first */
		char x[64]; memcpy(x, t->dirs[b], 64); memcpy(t->dirs[b], t->dirs[b - 1], 64); memcpy(t->dirs[b - 1], x, 64); int z = t->dsize[b]; t->dsize[b] = t->dsize[b - 1]; t->dsize[b - 1] = z; }
	t->ok = t->ndirs > 0;
	return t->ok ? t : NULL;
}
cairo_surface_t *icon_load_theme(const char *theme, const char *name, int size) {
	if (!name || !*name || name[0] == '/') return NULL;
	struct itheme *t = itheme_get(theme); if (!t) return NULL;
	char p[800];
	for (int i = 0; i < t->ndirs; i++) for (int e = 0; e < 2; e++) {
		snprintf(p, sizeof p, "%s/%s/%s.%s", t->base, t->dirs[i], name, e ? "png" : "svg");
		if (exists(p)) { cairo_surface_t *cs = image_load(p, size, size, false); if (cs) return cs; }
	}
	return NULL;
}
/* an icon pack (Themes app) for every app, TabWizDE's own too: their names in the freedesktop icon names */
cairo_surface_t *icon_pack_app(const char *pack, const char *id, const char *icon, int size) {
	static const char *MAP[][4] = {
#include "iconmap.h"
	};
	cairo_surface_t *ic = NULL;
	for (size_t i = 0; i < sizeof MAP / sizeof *MAP && !ic; i++) if (!strcmp(id, MAP[i][0]))
		for (int k = 1; k < 4 && !ic; k++) if (MAP[i][k]) ic = icon_load_theme(pack, MAP[i][k], size);
	if (!ic && icon && *icon) ic = icon_load_theme(pack, icon, size);
	if (!ic) ic = icon_load_theme(pack, id, size);
	if (!ic && icon) { const char *d = strrchr(icon, '.'); if (d && d[1]) { char l[128]; snprintf(l, sizeof l, "%s", d + 1); for (char *c = l; *c; c++) *c = tolower((unsigned char)*c); ic = icon_load_theme(pack, l, size); } }
	return ic;
}

/* ------------------------------------------------------------------ .desktop parsing */
static char lang[16], lang_full[32];

static char *strip_codes(const char *exec) {
	char *o = malloc(strlen(exec) + 1), *d = o;
	for (const char *s = exec; *s; s++) {
		if (*s == '%' && s[1]) { s++; if (*s == '%') *d++ = '%'; continue; }
		*d++ = *s;
	}
	*d = 0;
	while (d > o && isspace((unsigned char)d[-1])) *--d = 0;
	return o;
}

static bool list_has(const char *list, const char *item) {
	char buf[512]; snprintf(buf, sizeof buf, "%s", list);
	for (char *t = strtok(buf, ";"); t; t = strtok(NULL, ";")) if (!strcasecmp(t, item)) return true;
	return false;
}

static bool tryexec_ok(const char *te) {
	if (!te || !*te) return true;
	if (te[0] == '/') return access(te, X_OK) == 0;
	const char *path = getenv("PATH"); if (!path) path = "/usr/local/bin:/usr/bin:/bin";
	char buf[2048]; snprintf(buf, sizeof buf, "%s", path);
	for (char *t = strtok(buf, ":"); t; t = strtok(NULL, ":")) {
		char p[1024]; snprintf(p, sizeof p, "%s/%s", t, te);
		if (access(p, X_OK) == 0) return true;
	}
	return false;
}

static void load_desktop(const char *dir, const char *file) {
	if (n_apps >= MAX_APPS) return;
	size_t l = strlen(file);
	if (l < 9 || strcmp(file + l - 8, ".desktop")) return;
	char id[256]; snprintf(id, sizeof id, "%.*s", (int)(l - 8), file);
	if (app_find(id)) return;                       /* user dir overrides system dir */
	char path[1024]; snprintf(path, sizeof path, "%s/%s", dir, file);
	FILE *f = fopen(path, "r"); if (!f) return;
	char line[2048], *name = NULL, *lname = NULL, *exec = NULL, *icon = NULL, *wmc = NULL, *only = NULL,
		*notshow = NULL, *tryexec = NULL, *cats = NULL;
	bool in_entry = false, hidden = false, app_type = false, term = false;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { in_entry = !strcmp(line, "[Desktop Entry]"); continue; }
		if (!in_entry) continue;
		char *e = strchr(line, '='); if (!e) continue;
		*e = 0; char *k = line, *v = e + 1;
		char lk1[64], lk2[64]; snprintf(lk1, sizeof lk1, "Name[%s]", lang_full); snprintf(lk2, sizeof lk2, "Name[%s]", lang);
		if (!strcmp(k, "Name") && !name) name = strdup(v);
		else if ((!strcmp(k, lk1) || (!strcmp(k, lk2) && !lname)) && lang[0]) { free(lname); lname = strdup(v); }
		else if (!strcmp(k, "Exec") && !exec) exec = strip_codes(v);
		else if (!strcmp(k, "Icon") && !icon) icon = strdup(v);
		else if (!strcmp(k, "StartupWMClass")) { free(wmc); wmc = strdup(v); }
		else if (!strcmp(k, "OnlyShowIn")) { free(only); only = strdup(v); }
		else if (!strcmp(k, "NotShowIn")) { free(notshow); notshow = strdup(v); }
		else if (!strcmp(k, "TryExec")) { free(tryexec); tryexec = strdup(v); }
		else if (!strcmp(k, "Categories")) { free(cats); cats = strdup(v); }
		else if (!strcmp(k, "Type")) app_type = !strcmp(v, "Application");
		else if (!strcmp(k, "Terminal")) term = !strcmp(v, "true");
		else if ((!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) && !strcmp(v, "true")) hidden = true;
	}
	fclose(f);
	bool ok = app_type && !hidden && name && exec && tryexec_ok(tryexec);
	if (ok && only && !list_has(only, "Goya")) ok = false;
	if (ok && notshow && list_has(notshow, "Goya")) ok = false;
	const char *hide = cfg_get("hide_apps", "");
	if (ok && list_has(hide, id)) ok = false;
	if (ok) {
		struct app *a = calloc(1, sizeof *a);
		a->id = strdup(id);
		a->name = lname ? lname : strdup(name); lname = NULL;
		a->exec = exec; exec = NULL;
		a->icon = icon; icon = NULL;
		a->wmclass = wmc; wmc = NULL;
		a->cats = cats; cats = NULL;
		a->terminal = term;
		apps[n_apps++] = a;
	}
	free(name); free(lname); free(exec); free(icon); free(wmc); free(only); free(notshow); free(tryexec); free(cats);
}

static void scan_dir(const char *dir) {
	DIR *d = opendir(dir); if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) load_desktop(dir, e->d_name);
	closedir(d);
}

static int app_cmp(const void *a, const void *b) {
	return strcasecmp((*(struct app **)a)->name, (*(struct app **)b)->name);
}

void apps_load(void) {
	const char *lc = setlocale(LC_MESSAGES, "");
	if (!lc) lc = getenv("LANG");
	const char *tl = getenv("TABWIZ_LANG");   /* Settings > Language and input, also without that locale on the card */
	if (tl && *tl && strcmp(tl, "en")) lc = tl;
	if (lc && strcmp(lc, "C") && strcmp(lc, "POSIX")) {
		snprintf(lang_full, sizeof lang_full, "%s", lc);
		lang_full[strcspn(lang_full, ".@")] = 0;
		snprintf(lang, sizeof lang, "%s", lang_full);
		lang[strcspn(lang, "_")] = 0;
	}
	setlocale(LC_NUMERIC, "C");
	char p[512]; const char *home = getenv("HOME");
	snprintf(p, sizeof p, "%s/.local/share/applications", home ? home : "");
	scan_dir(p);
	scan_dir("/usr/local/share/applications");
	scan_dir("/usr/share/applications");
	/* the tablet's own apps (app-icons/slots.txt from goya-import-touchwiz: "Label|id;id;..."): the first installed id of
	 * each slot gets the Samsung name; every other app is kept for window matching but left out of Apps */
	const char *sp = tw_path("app-icons/slots.txt");
	FILE *sf = sp && cfg_get("drawer_all", "0")[0] != '1' ? fopen(sp, "r") : NULL;
	if (sf) {
		for (int i = 0; i < n_apps; i++) apps[i]->not_samsung = true;
		char line[1024];
		while (fgets(line, sizeof line, sf)) {
			line[strcspn(line, "\n")] = 0;
			char *bar = strchr(line, '|'); if (!bar) continue; *bar = 0;
			char *sv = NULL;
			for (char *id = strtok_r(bar + 1, ";", &sv); id; id = strtok_r(NULL, ";", &sv)) {
				struct app *a = app_find(id);
				if (a && a->not_samsung) { a->not_samsung = false; if (line[0]) { free(a->name); a->name = strdup(line); } break; }
			}
		}
		fclose(sf);
	}
	if ((n_apps) > 0) qsort(apps, n_apps, sizeof apps[0], app_cmp);
	wlr_log(WLR_INFO, "%d apps", n_apps);
}

void apps_reload(void) {
	/* tiles are cached per app. The old entries are never freed (views may point at them); only the
	 * last generation is looked at for its tiles: an older one still holds the icons of an earlier
	 * pack (the Themes app saves two settings, so two reloads come one after the other). */
	static struct app *prev[MAX_APPS]; static int nprev;
	nprev = 0;
	for (int i = 0; i < n_apps && nprev < MAX_APPS; i++) prev[nprev++] = apps[i];
	n_apps = 0;
	apps_load();
	/* a new icon pack (Themes app): every tile is drawn again */
	static char last_pack[96] = "\x01"; const char *pack = cfg_get("icon_pack", "");
	bool keep = !strcmp(last_pack, pack) || last_pack[0] == 1; snprintf(last_pack, sizeof last_pack, "%s", pack);
	if (!keep) return;
	for (int i = 0; i < n_apps; i++) for (int k = 0; k < nprev; k++)
		if (prev[k] && !strcmp(prev[k]->id, apps[i]->id) && prev[k]->tile && !apps[i]->tile) {
			apps[i]->tile = cairo_surface_reference(prev[k]->tile);
			apps[i]->tr = prev[k]->tr; apps[i]->tg = prev[k]->tg; apps[i]->tb = prev[k]->tb;
			break;
		}
}

struct app *app_find(const char *id) {
	for (int i = 0; i < n_apps; i++) if (!strcmp(apps[i]->id, id)) return apps[i];
	return NULL;
}

static const char *base_name(const char *s) { const char *b = strrchr(s, '/'); return b ? b + 1 : s; }

struct app *app_match(const char *app_id, const char *wmclass) {
	const char *keys[2] = { app_id, wmclass };
	for (int k = 0; k < 2; k++) {
		const char *key = keys[k];
		if (!key || !*key) continue;
		for (int i = 0; i < n_apps; i++) if (!strcasecmp(apps[i]->id, key)) return apps[i];
		for (int i = 0; i < n_apps; i++) if (apps[i]->wmclass && !strcasecmp(apps[i]->wmclass, key)) return apps[i];
		for (int i = 0; i < n_apps; i++) {          /* "org.foo.Bar" vs "bar" */
			const char *dot = strrchr(apps[i]->id, '.');
			if (dot && !strcasecmp(dot + 1, key)) return apps[i];
			char cmd[128]; snprintf(cmd, sizeof cmd, "%s", base_name(apps[i]->exec));
			cmd[strcspn(cmd, " ")] = 0;
			if (!strcasecmp(cmd, key)) return apps[i];
		}
	}
	return NULL;
}
