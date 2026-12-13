/* TabWizDE My Files: the P3110's file manager (SecTabletMyFiles, holo light) in C.
 * Folder tree on the left (landscape), files on the right; long press selects; copy / cut / paste run in a thread
 * with a progress dialog; keyboard: Ctrl+C / X / V / A, Delete, F2, Backspace (up), Enter, Ctrl+F, Ctrl+Shift+N. */
#define _GNU_SOURCE
#include "tw.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MF "ics-sectabletmyfiles/"
#define FG tw_lc(0x222222, TW_C_FG)
#define FG2 tw_lc(0x707070, TW_C_FG2)
#define HOLO tw_lc(0x33b5e5, TW_C_ACCENT)
/* alpha5: GNOME / Plasma: no Samsung picture; the theme's colour icons for files and places, the look's colours */
static const char *THEME_ICON[][2] = { { "myfiles_icon_openfolder", "folder" }, { "myfiles_icon_folder", "folder" }, { "myfiles_folder_personal", "user-home" },
	{ "myfiles_folder_sdcard", "drive-removable-media" }, { "myfiles_icon_image", "image-x-generic" }, { "myfiles_icon_video", "video-x-generic" },
	{ "myfiles_file_mp3", "audio-x-generic" }, { "myfiles_file_amr", "audio-x-generic" }, { "myfiles_file_pdf", "x-office-document" },
	{ "myfiles_file_doc", "x-office-document" }, { "myfiles_file_xls", "x-office-spreadsheet" }, { "myfiles_file_ppt", "x-office-presentation" },
	{ "myfiles_file_txt", "text-x-generic" }, { "myfiles_file_html", "text-html" }, { "myfiles_icon_apk", "package-x-generic" },
	{ "myfiles_icon_vcard", "x-office-address-book" }, { "myfiles_icon_vcalender", "x-office-calendar" }, { "myfiles_file_etc", "text-x-generic" } };
static bool ficon(cairo_t *cr, const char *pic, tw_rect r) {
	if (tw_look() == TW_LOOK_TOUCHWIZ) return tw_pic_fit(cr, pic, r);
	const char *b = strrchr(pic, '/'); b = b ? b + 1 : pic;
	for (size_t i = 0; i < sizeof THEME_ICON / sizeof *THEME_ICON; i++)
		if (!strncmp(b, THEME_ICON[i][0], strlen(THEME_ICON[i][0]))) {
			if (tw_theme_icon(cr, THEME_ICON[i][1], tw_r(r.x + r.w * 0.1, r.y + r.h * 0.1, r.w * 0.8, r.h * 0.8))) return true;
			if (tw_theme_icon(cr, "text-x-generic", tw_r(r.x + r.w * 0.1, r.y + r.h * 0.1, r.w * 0.8, r.h * 0.8))) return true;
			return tw_sym(cr, strstr(THEME_ICON[i][1], "folder") ? "folder" : "text-x-generic", r, FG2);
		}
	return tw_pic_fit(cr, pic, r);
}
/* pressed / selected rows and buttons */
static void hl(cairo_t *cr, const char *pic, tw_rect r, bool selected) {
	if (tw_look() == TW_LOOK_TOUCHWIZ) { tw_9(cr, pic, r); return; }
	tw_round_rect(cr, tw_r(r.x + 2, r.y + 1, r.w - 4, r.h - 2), tw_radius());
	tw_rgb(cr, selected ? (0x50000000 | tw_c(TW_C_ACCENT)) : tw_c(TW_C_BTNP)); cairo_fill(cr);
}

typedef struct { char *name; bool dir; off_t size; time_t mtime; bool sel; cairo_surface_t *thumb; int tstate; } ent;
static ent *E; static int NE;
static char cwd[PATH_MAX], root[PATH_MAX];
static bool show_hidden, thumbs_view, select_mode;
static int sort_by;            /* 0 name, 1 date, 2 size, 3 type */
static char filter[128]; static bool search_open;

/* clipboard of files */
static char **clip; static int nclip; static bool clip_cut;

/* dialogs */
static bool menu_open, sort_open, del_open, newdir_open, rename_open, details_open, err_open;
static char name_buf[256], err_msg[512];
static int rename_idx = -1;

/* copy job */
static struct { bool on, done, cancel; double total, doneb; char now[PATH_MAX]; char err[300]; int files; } job;
static pthread_mutex_t jmx = PTHREAD_MUTEX_INITIALIZER;

/* ------------------------------------------------------------------ listing */
static int cmp_ent(const void *a, const void *b) {
	const ent *x = a, *y = b;
	if (x->dir != y->dir) return x->dir ? -1 : 1;
	if (sort_by == 1 && x->mtime != y->mtime) return x->mtime > y->mtime ? -1 : 1;
	if (sort_by == 2 && x->size != y->size) return x->size > y->size ? -1 : 1;
	if (sort_by == 3) { const char *ex = strrchr(x->name, '.'), *ey = strrchr(y->name, '.'); int c = strcasecmp(ex ? ex : "", ey ? ey : ""); if (c) return c; }
	return strcasecmp(x->name, y->name);
}
static void free_list(void) {
	for (int i = 0; i < NE; i++) { free(E[i].name); if (E[i].thumb) cairo_surface_destroy(E[i].thumb); }
	free(E); E = NULL; NE = 0;
}
static struct timespec cwd_mt;   /* the folder's change time when it was read: a change reloads the list */
static void load_dir(void) {
	free_list();
	{ struct stat ds; if (!stat(cwd, &ds)) cwd_mt = ds.st_mtim; }
	DIR *d = opendir(cwd);
	if (!d) { snprintf(err_msg, sizeof err_msg, "Cannot open %s: %s", cwd, strerror(errno)); err_open = true; return; }
	struct dirent *de; int cap = 0;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		if (!show_hidden && de->d_name[0] == '.') continue;
		if (filter[0] && !strcasestr(de->d_name, filter)) continue;
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, de->d_name);
		struct stat st; if (stat(p, &st)) memset(&st, 0, sizeof st);
		if (NE == cap) { cap = cap ? cap * 2 : 64; E = realloc(E, cap * sizeof *E); }
		E[NE++] = (ent){ strdup(de->d_name), S_ISDIR(st.st_mode), st.st_size, st.st_mtime, false, NULL, 0 };
	}
	closedir(d);
	if ((NE) > 0) qsort(E, NE, sizeof *E, cmp_ent);
	tw_redraw();
}
/* files that other programs add or remove show up by themselves (checked every 2 s, a stat only) */
static void dir_watch(void *u) {
	(void)u; struct stat ds;
	if (select_mode || !cwd[0] || stat(cwd, &ds)) return;
	if (ds.st_mtim.tv_sec != cwd_mt.tv_sec || ds.st_mtim.tv_nsec != cwd_mt.tv_nsec) load_dir();
}
#define MAXTAB_ 8
static char tabs[MAXTAB_][PATH_MAX]; static int ntab = 1, ctab;
static void go(const char *path) {
	char r[PATH_MAX];
	if (!realpath(path, r)) { snprintf(err_msg, sizeof err_msg, "%s: %s", path, strerror(errno)); err_open = true; return; }
	snprintf(cwd, sizeof cwd, "%s", r); select_mode = false; filter[0] = 0; search_open = false;
	snprintf(tabs[ctab], PATH_MAX, "%s", cwd);
	tw_scroll_to(tw_id("files", 0), 0);
	load_dir();
	tw_set_title(cwd);
}
static void go_up(void) {
	if (!strcmp(cwd, "/")) return;
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s", cwd); char *s = strrchr(p, '/');
	if (s == p) p[1] = 0; else if (s) *s = 0;
	go(p);
}
static int nsel(void) { int n = 0; for (int i = 0; i < NE; i++) n += E[i].sel; return n; }

/* ------------------------------------------------------------------ icons */
static const char *ext_of(const char *n) { const char *e = strrchr(n, '.'); return e ? e + 1 : ""; }
static bool is_ext(const char *n, const char *list) {
	const char *e = ext_of(n); if (!*e) return false;
	char l[200]; snprintf(l, sizeof l, " %s ", list); char w[24]; snprintf(w, sizeof w, " %s ", e);
	for (char *p = w; *p; p++) *p = (char)tolower((unsigned char)*p);
	return strstr(l, w) != NULL;
}
static bool is_image(const char *n) { return is_ext(n, "jpg jpeg png"); }
static const char *icon_for(ent *e, bool big) {
	static char b[120];
	const char *n = e->name, *k;
	if (e->dir) return MF "myfiles_icon_folder";
	if (is_ext(n, "jpg jpeg png gif bmp webp")) k = "myfiles_icon_image";
	else if (is_ext(n, "mp4 mkv webm avi 3gp mov m4v")) k = "myfiles_icon_video";
	else if (is_ext(n, "mp3 ogg m4a flac wav opus aac")) k = "myfiles_file_mp3";
	else if (is_ext(n, "amr")) k = "myfiles_file_amr";
	else if (is_ext(n, "pdf")) k = "myfiles_file_pdf";
	else if (is_ext(n, "doc docx odt rtf")) k = "myfiles_file_doc";
	else if (is_ext(n, "xls xlsx ods csv")) k = "myfiles_file_xls";
	else if (is_ext(n, "ppt pptx odp")) k = "myfiles_file_ppt";
	else if (is_ext(n, "txt md log conf ini sh py c h json xml")) k = "myfiles_file_txt";
	else if (is_ext(n, "html htm")) k = "myfiles_file_html";
	else if (is_ext(n, "apk deb")) k = "myfiles_icon_apk";
	else if (is_ext(n, "vcf")) k = "myfiles_icon_vcard";
	else if (is_ext(n, "ics vcs")) k = "myfiles_icon_vcalender";
	else k = "myfiles_file_etc";
	snprintf(b, sizeof b, MF "%s%s", k, big ? "_thumb" : "");
	if (big && !tw_img(b)) snprintf(b, sizeof b, MF "%s", k);
	return b;
}

/* image thumbnails in threads */
struct tj { char path[PATH_MAX], name[NAME_MAX + 1]; cairo_surface_t *s; char dir[PATH_MAX]; };
static int tj_running;
static void tj_work(void *d) { struct tj *j = d; j->s = tw_load(j->path, 96, 96); }
static void tj_done(void *d) {
	struct tj *j = d; tj_running--;
	if (!strcmp(j->dir, cwd)) for (int i = 0; i < NE; i++) if (!strcmp(E[i].name, j->name) && E[i].tstate == 1) { E[i].thumb = j->s; E[i].tstate = j->s ? 2 : 3; j->s = NULL; }
	if (j->s) cairo_surface_destroy(j->s);
	free(j); tw_redraw();
}
static void want_thumb(ent *e) {
	if (e->tstate || tj_running >= 2 || !is_image(e->name) || e->size > 30 * 1024 * 1024) return;
	e->tstate = 1; tj_running++;
	struct tj *j = calloc(1, sizeof *j);
	snprintf(j->path, sizeof j->path, "%s/%s", cwd, e->name); snprintf(j->name, sizeof j->name, "%s", e->name); snprintf(j->dir, sizeof j->dir, "%s", cwd);
	tw_thread(tj_work, tj_done, j);
}

/* ------------------------------------------------------------------ file operations (thread) */
static int copy_file(const char *src, const char *dst) {
	int in = open(src, O_RDONLY); if (in < 0) return -1;
	struct stat st; fstat(in, &st);
	int out = open(dst, O_WRONLY | O_CREAT | O_EXCL, st.st_mode & 0777);
	if (out < 0) { close(in); return -1; }
	char *buf = malloc(256 * 1024); ssize_t n; int rc = 0;
	while ((n = read(in, buf, 256 * 1024)) > 0) {
		if (job.cancel) { rc = -1; errno = ECANCELED; break; }
		if (write(out, buf, n) != n) { rc = -1; break; }
		pthread_mutex_lock(&jmx); job.doneb += n; pthread_mutex_unlock(&jmx);
		tw_post((void (*)(void *))tw_redraw, NULL);
	}
	if (n < 0) rc = -1;
	free(buf); close(in); if (close(out)) rc = -1;
	if (rc) unlink(dst);
	return rc;
}
static double tree_size(const char *p) {
	struct stat st; if (lstat(p, &st)) return 0;
	if (!S_ISDIR(st.st_mode)) return st.st_size;
	double t = 0; DIR *d = opendir(p); if (!d) return 0; struct dirent *de;
	while ((de = readdir(d))) { if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue; char q[PATH_MAX]; snprintf(q, sizeof q, "%s/%s", p, de->d_name); t += tree_size(q); }
	closedir(d); return t;
}
static int copy_tree(const char *src, const char *dst) {
	struct stat st; if (lstat(src, &st)) return -1;
	pthread_mutex_lock(&jmx); snprintf(job.now, sizeof job.now, "%s", src); pthread_mutex_unlock(&jmx);
	if (S_ISLNK(st.st_mode)) { char t[PATH_MAX]; ssize_t n = readlink(src, t, sizeof t - 1); if (n < 0) return -1; t[n] = 0; return symlink(t, dst); }
	if (!S_ISDIR(st.st_mode)) { job.files++; return copy_file(src, dst); }
	if (mkdir(dst, st.st_mode & 0777) && errno != EEXIST) return -1;
	DIR *d = opendir(src); if (!d) return -1; struct dirent *de; int rc = 0;
	while (!rc && (de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		char a[PATH_MAX], b[PATH_MAX]; snprintf(a, sizeof a, "%s/%s", src, de->d_name); snprintf(b, sizeof b, "%s/%s", dst, de->d_name);
		rc = copy_tree(a, b);
	}
	closedir(d); return rc;
}
static int remove_tree(const char *p) {
	struct stat st; if (lstat(p, &st)) return -1;
	if (!S_ISDIR(st.st_mode)) return unlink(p);
	DIR *d = opendir(p); if (!d) return -1; struct dirent *de; int rc = 0;
	while (!rc && (de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		char q[PATH_MAX]; snprintf(q, sizeof q, "%s/%s", p, de->d_name); rc = remove_tree(q);
	}
	closedir(d); return rc ? rc : rmdir(p);
}
/* a free name in the target folder: "photo (2).jpg" */
static void free_name(const char *dir, const char *name, char *out, size_t n) {
	snprintf(out, n, "%s/%s", dir, name);
	if (access(out, F_OK)) return;
	const char *dot = strrchr(name, '.'); int base = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
	for (int k = 2; k < 1000; k++) { snprintf(out, n, "%s/%.*s (%d)%s", dir, base, name, k, dot && dot != name ? dot : ""); if (access(out, F_OK)) return; }
}
struct pjob { char **src; int n; bool cut; char dst[PATH_MAX]; };
static void paste_work(void *d) {
	struct pjob *j = d;
	for (int i = 0; i < j->n; i++) job.total += tree_size(j->src[i]);
	for (int i = 0; i < j->n && !job.cancel; i++) {
		const char *base = strrchr(j->src[i], '/'); base = base ? base + 1 : j->src[i];
		char to[PATH_MAX]; free_name(j->dst, base, to, sizeof to);
		size_t sl = strlen(j->src[i]);
		if (!strncmp(j->dst, j->src[i], sl) && (j->dst[sl] == '/' || !j->dst[sl])) { snprintf(job.err, sizeof job.err, "A folder cannot go inside itself."); break; }
		if (j->cut && rename(j->src[i], to) == 0) { job.doneb += tree_size(to); continue; }   /* same disk: instant */
		if (copy_tree(j->src[i], to)) { snprintf(job.err, sizeof job.err, "%s: %s", base, strerror(errno)); break; }
		if (j->cut) remove_tree(j->src[i]);
	}
}
static void paste_done(void *d) {
	struct pjob *j = d;
	for (int i = 0; i < j->n; i++) free(j->src[i]);
	free(j->src);
	bool was_cut = j->cut; free(j);
	job.on = false;
	if (job.err[0]) { snprintf(err_msg, sizeof err_msg, "%s", job.err); err_open = true; }
	else tw_toast(job.cancel ? "Cancelled" : was_cut ? "Moved" : "Copied");
	if (was_cut && !job.err[0]) { for (int i = 0; i < nclip; i++) free(clip[i]); free(clip); clip = NULL; nclip = 0; }
	load_dir();
}
static void do_paste(void) {
	if (!nclip || job.on) return;
	memset(&job, 0, sizeof job); job.on = true;
	struct pjob *j = calloc(1, sizeof *j);
	j->src = malloc(nclip * sizeof *j->src); j->n = nclip; j->cut = clip_cut; snprintf(j->dst, sizeof j->dst, "%s", cwd);
	for (int i = 0; i < nclip; i++) j->src[i] = strdup(clip[i]);
	tw_thread(paste_work, paste_done, j);
}
static void set_clip(bool cut) {
	for (int i = 0; i < nclip; i++) free(clip[i]);
	free(clip); clip = NULL; nclip = 0;
	for (int i = 0; i < NE; i++) if (E[i].sel) { clip = realloc(clip, (nclip + 1) * sizeof *clip); char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, E[i].name); clip[nclip++] = strdup(p); }
	clip_cut = cut;
	char m[80]; snprintf(m, sizeof m, "%d item%s %s. Open a folder and paste.", nclip, nclip == 1 ? "" : "s", cut ? "cut" : "copied"); tw_toast(m);
	select_mode = false; for (int i = 0; i < NE; i++) E[i].sel = false;
	/* the path list also goes to the system clipboard (paste into a terminal or another app) */
	size_t tl = 0; for (int i = 0; i < nclip; i++) tl += strlen(clip[i]) + 1;
	char *t = calloc(1, tl + 1); for (int i = 0; i < nclip; i++) { strcat(t, clip[i]); if (i < nclip - 1) strcat(t, "\n"); }
	tw_clip_set(t); free(t);
}
static void do_delete(void) {
	int n = 0;
	for (int i = 0; i < NE; i++) if (E[i].sel) { char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, E[i].name); if (remove_tree(p)) { snprintf(err_msg, sizeof err_msg, "%s: %s", E[i].name, strerror(errno)); err_open = true; } else n++; }
	char m[60]; snprintf(m, sizeof m, "%d deleted", n); tw_toast(m);
	select_mode = false; load_dir();
}

/* ------------------------------------------------------------------ open with (Android's "Complete action using")
 * The apps come from the .desktop files that list the file's type (GIO). A choice made with "Use by default for this
 * action" is kept in ~/.config/goya/open-with.conf (type=desktop id) and opens such files at once next time;
 * long press > Open with always asks. TabWizDE's own apps are listed first. */
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
static bool ow_open; static char ow_path[PATH_MAX], ow_type[128]; static GList *ow_apps; static int ow_n; static bool ow_always;
static char ow_conf[PATH_MAX];
static const char *ow_saved(const char *type, char *out, size_t n) {
	out[0] = 0; FILE *f = fopen(ow_conf, "r"); if (!f) return out;
	char l[400]; size_t tl = strlen(type);
	while (fgets(l, sizeof l, f)) if (!strncmp(l, type, tl) && l[tl] == '=') { l[strcspn(l, "\n")] = 0; snprintf(out, n, "%s", l + tl + 1); }
	fclose(f); return out;
}
static void ow_save(const char *type, const char *id) {
	char old[8192] = ""; FILE *f = fopen(ow_conf, "r"); if (f) { size_t n = fread(old, 1, sizeof old - 1, f); old[n] = 0; fclose(f); }
	f = fopen(ow_conf, "w"); if (!f) return;
	size_t tl = strlen(type);
	for (char *l = strtok(old, "\n"); l; l = strtok(NULL, "\n")) if (strncmp(l, type, tl) || l[tl] != '=') fprintf(f, "%s\n", l);
	fprintf(f, "%s=%s\n", type, id); fclose(f);
}
static void ow_launch(GAppInfo *a, const char *path) {
	GFile *gf = g_file_new_for_path(path); GList *l = g_list_append(NULL, gf); GError *e = NULL;
	if (!g_app_info_launch(a, l, NULL, &e)) { snprintf(err_msg, sizeof err_msg, "%s", e ? e->message : "Cannot open"); err_open = true; if (e) g_error_free(e); }
	g_list_free(l); g_object_unref(gf);
}
static int ow_rank(GAppInfo *a) { const char *id = g_app_info_get_id(a); return id && (!strncmp(id, "goya-", 5) || !strncmp(id, "org.goya.", 9)) ? 0 : 1; }
static gint ow_cmp(gconstpointer x, gconstpointer y) { return ow_rank((GAppInfo *)x) - ow_rank((GAppInfo *)y); }
static void open_with(const char *path, bool ask) {
	gboolean unc = FALSE; char *ct = g_content_type_guess(path, NULL, 0, &unc);
	char *mime = g_content_type_get_mime_type(ct);
	snprintf(ow_type, sizeof ow_type, "%s", mime ? mime : ct);
	if (ow_apps) { g_list_free_full(ow_apps, g_object_unref); ow_apps = NULL; }
	ow_apps = g_app_info_get_all_for_type(ct);
	/* plain text that GIO calls "application/x-..." still opens in Memo */
	if (!ow_apps && g_content_type_is_a(ct, "text/plain")) ow_apps = g_app_info_get_all_for_type("text/plain");
	g_free(ct); g_free(mime);
	/* hide apps that are not shown anywhere */
	for (GList *l = ow_apps; l;) { GList *nx = l->next; if (!g_app_info_should_show(l->data)) { g_object_unref(l->data); ow_apps = g_list_delete_link(ow_apps, l); } l = nx; }
	ow_apps = g_list_sort(ow_apps, ow_cmp);
	ow_n = g_list_length(ow_apps);
	snprintf(ow_path, sizeof ow_path, "%s", path);
	if (!ow_n) { snprintf(err_msg, sizeof err_msg, "No application can open this file (%s).", ow_type); err_open = true; return; }
	char saved[256]; ow_saved(ow_type, saved, sizeof saved);
	if (!ask) {
		for (GList *l = ow_apps; l; l = l->next) if (saved[0] && !strcmp(g_app_info_get_id(l->data), saved)) { ow_launch(l->data, path); return; }
		if (ow_n == 1) { ow_launch(ow_apps->data, path); return; }
	}
	ow_always = false; ow_open = true; tw_redraw();
}
static cairo_surface_t *app_icon(GAppInfo *a) {
	/* TabWizDE's own icons (from the firmware) first, then the icon theme / pixmaps */
	const char *id = g_app_info_get_id(a); char n[300];
	if (id) { snprintf(n, sizeof n, "app-icons/%.*s", (int)(strlen(id) > 8 ? strlen(id) - 8 : strlen(id)), id); cairo_surface_t *s = tw_img(n); if (s) return s; }
	GIcon *ic = g_app_info_get_icon(a);
	if (ic && G_IS_THEMED_ICON(ic)) {
		const char *const *names = g_themed_icon_get_names(G_THEMED_ICON(ic));
		for (int i = 0; names && names[i]; i++) {
			const char *dirs[] = { "/usr/share/icons/hicolor/48x48/apps", "/usr/share/icons/hicolor/64x64/apps", "/usr/share/icons/hicolor/128x128/apps", "/usr/share/pixmaps" };
			for (int k = 0; k < 4; k++) { snprintf(n, sizeof n, "%s/%s.png", dirs[k], names[i]); if (!access(n, R_OK)) { static cairo_surface_t *cache[64]; static char cn[64][300]; static int nc;
				for (int c = 0; c < nc; c++) if (!strcmp(cn[c], n)) return cache[c];
				cairo_surface_t *s = tw_load(n, 48, 48); if (s && nc < 64) { snprintf(cn[nc], 300, "%s", n); cache[nc++] = s; } return s; } }
		}
	} else if (ic && G_IS_FILE_ICON(ic)) { char *p = g_file_get_path(g_file_icon_get_file(G_FILE_ICON(ic))); cairo_surface_t *s = p ? tw_load(p, 48, 48) : NULL; g_free(p); return s; }
	return NULL;
}
static void ow_dialog(cairo_t *cr, int w, int h) {
	if (!ow_open) return;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_paint(cr);
	double rh = 64, dw = fmin(w - 40, 480), lh = fmin(ow_n * rh, h - 220), dh = 64 + lh + 56 + 62;
	tw_rect r = tw_r((w - dw) / 2, (h - dh) / 2, dw, dh);
	tw_layer_push(tw_r(0, 0, w, h));
	if (!tw_9(cr, "ics-framework/dialog_full_holo_light", tw_r(r.x - 12, r.y - 12, r.w + 24, r.h + 24))) tw_fill_rect(cr, r, tw_lc(0xf7f7f7, TW_C_VIEW));
	tw_text(cr, "Complete action using", tw_r(r.x + 20, r.y, r.w - 40, 62), 21, HOLO, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(r.x, r.y + 62, r.w, 2), HOLO);
	tw_rect lr = tw_r(r.x, r.y + 64, r.w, lh);
	double off = tw_scroll_begin(cr, tw_id("ow-list", 0), lr, ow_n * rh);
	int i = 0;
	for (GList *l = ow_apps; l; l = l->next, i++) {
		tw_rect ir = tw_r(lr.x, lr.y + i * rh - off, lr.w, rh);
		if (ir.y + rh < lr.y || ir.y > lr.y + lr.h) continue;
		if (tw_row(tw_id("ow", i), cr, ir)) {
			if (ow_always) ow_save(ow_type, g_app_info_get_id(l->data));
			ow_launch(l->data, ow_path); ow_open = false;
		}
		cairo_surface_t *ic = app_icon(l->data);
		if (ic) { double iw = cairo_image_surface_get_width(ic), ih = cairo_image_surface_get_height(ic), k = fmin(44 / iw, 44 / ih);
			cairo_save(cr); cairo_translate(cr, ir.x + 18, ir.y + (rh - ih * k) / 2); cairo_scale(cr, k, k); tw_unflip_surface(cr, ic); cairo_set_source_surface(cr, ic, 0, 0); cairo_paint(cr); cairo_restore(cr); }
		tw_text(cr, g_app_info_get_name(l->data), tw_r(ir.x + 76, ir.y, ir.w - 90, rh), 18, FG, TW_MIDDLE);
	}
	tw_scroll_end(cr);
	tw_fill_rect(cr, tw_r(r.x, lr.y + lr.h, r.w, 1), tw_lc(0x30000000, TW_C_LINE));
	tw_check(tw_id("ow-always", 0), cr, tw_r(r.x + 12, lr.y + lr.h + 6, 44, 44), &ow_always);
	if (tw_tap(tw_id("ow-always-t", 0), tw_r(r.x + 60, lr.y + lr.h + 6, r.w - 72, 44))) ow_always = !ow_always;
	tw_text(cr, "Use by default for this action", tw_r(r.x + 60, lr.y + lr.h + 6, r.w - 72, 44), 16, FG, TW_MIDDLE);
	tw_rect br = tw_r(r.x, r.y + dh - 61, r.w, 61);
	tw_fill_rect(cr, tw_r(r.x, br.y - 1, r.w, 1), tw_lc(0x30000000, TW_C_LINE));
	if (tw_held(tw_id("ow-cancel", 0), br)) tw_9(cr, "ics-framework/list_pressed_holo_light", br);
	if (tw_tap(tw_id("ow-cancel", 0), br)) ow_open = false;
	tw_text(cr, "Cancel", br, 17, FG, TW_CENTER | TW_MIDDLE);
	if (!ow_open) tw_redraw();
	tw_layer_pop();
}

/* ------------------------------------------------------------------ tabs: several folders open at once */
#define MAXTAB MAXTAB_
static void tab_select(int i) { if (i < 0 || i >= ntab) return; ctab = i; char p[PATH_MAX]; snprintf(p, sizeof p, "%s", tabs[i]); go(p); }
static void tab_new(const char *p) { if (ntab == MAXTAB) { tw_toast("8 tabs at most"); return; } snprintf(tabs[ntab], PATH_MAX, "%s", p); ctab = ntab++; go(p); }
static void tab_close(int i) {
	if (ntab == 1) return;
	memmove(tabs[i], tabs[i + 1], (size_t)(ntab - i - 1) * PATH_MAX); ntab--;
	if (ctab >= ntab) ctab = ntab - 1; else if (ctab > i) ctab--;
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s", tabs[ctab]); go(p);
}
static void tab_strip(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, tw_lc(0xd9d9d9, TW_C_HB)); tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 1, r.w, 1), tw_lc(0xbdbdbd, TW_C_LINE));
	double tw_ = fmin(220, (r.w - 52) / ntab), x = r.x + 4;
	for (int i = 0; i < ntab; i++) {
		tw_rect t = tw_r(x, r.y + 4, tw_ - 4, r.h - 4);
		bool cur = i == ctab;
		tw_round_rect(cr, t, 4); tw_rgb(cr, cur ? (0xff000000 | tw_lc(0xffffff, TW_C_VIEW)) : (0xff000000 | tw_lc(0xeaeaea, TW_C_BTN))); cairo_fill(cr);
		if (cur) tw_fill_rect(cr, tw_r(t.x, t.y + t.h - 3, t.w, 3), HOLO);
		const char *b = strrchr(tabs[i], '/'); const char *nm = b && b[1] ? b + 1 : "Root";
		if (!strcmp(tabs[i], root)) nm = "Home";
		tw_text(cr, nm, tw_r(t.x + 10, t.y, t.w - (ntab > 1 ? 44 : 16), t.h), 14, cur ? FG : FG2, TW_MIDDLE);
		if (tw_tap(tw_id("tab", i), tw_r(t.x, t.y, t.w - (ntab > 1 ? 36 : 0), t.h))) tab_select(i);
		if (ntab > 1) {
			tw_rect xr = tw_r(t.x + t.w - 36, t.y, 36, t.h);
			tw_text(cr, "\xc3\x97", xr, 18, FG2, TW_CENTER | TW_MIDDLE);
			if (tw_tap(tw_id("tabx", i), xr)) { tab_close(i); return; }
		}
		x += tw_;
	}
	tw_rect pr = tw_r(x + 4, r.y + 4, 40, r.h - 4);
	if (tw_held(tw_id("tab+", 0), pr)) hl(cr, MF "tw_action_item_background_pressed_holo_light", pr, false);
	tw_text(cr, "+", pr, 22, FG, TW_CENTER | TW_MIDDLE);
	if (tw_tap(tw_id("tab+", 0), pr)) tab_new(cwd);
}

static void open_entry(int i) {
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, E[i].name);
	if (E[i].dir) { go(p); return; }
	open_with(p, false);
}

/* ------------------------------------------------------------------ drawing */
static void ab_light(cairo_t *cr, int w) {
	tw_rect r = tw_r(0, 0, w, TW_AB_H);
	if (!tw_9(cr, "ics-framework/ab_solid_light_holo", r)) { tw_fill_rect(cr, r, tw_lc(0xf2f2f2, TW_C_HB)); if (tw_look() != TW_LOOK_TOUCHWIZ) tw_fill_rect(cr, tw_r(0, TW_AB_H - 1, w, 1), tw_c(TW_C_LINE)); }
}
static bool ab_icon(int id, cairo_t *cr, double x, const char *pic) {
	tw_rect r = tw_r(x, 0, 56, TW_AB_H);
	bool t = tw_tap(id, r);
	if (tw_held(id, r)) hl(cr, MF "tw_action_item_background_pressed_holo_light", r, false);
	tw_pic_fit(cr, pic, tw_r(x + 12, 12, 32, 32));
	return t;
}
static void action_bar(cairo_t *cr, int w) {
	ab_light(cr, w);
	double x = 6;
	bool up = strcmp(cwd, root) != 0 && strcmp(cwd, "/");
	if (select_mode) {
		char t[40]; snprintf(t, sizeof t, "%d selected", nsel());
		if (ab_icon(tw_id("ab-done", 0), cr, x, MF "ic_menu_done")) { select_mode = false; for (int i = 0; i < NE; i++) E[i].sel = false; }
		tw_text(cr, t, tw_r(x + 64, 0, 220, TW_AB_H), 19, FG, TW_MIDDLE);
		double rx = w - 56;
		if (nsel() && ab_icon(tw_id("ab-del", 0), cr, rx, MF "ic_menu_delete")) del_open = true;
		rx -= 56;
		if (nsel() && ab_icon(tw_id("ab-cut", 0), cr, rx, MF "ic_menu_cut")) set_clip(true);
		rx -= 56;
		if (nsel() && ab_icon(tw_id("ab-copy", 0), cr, rx, MF "ic_menu_copy")) set_clip(false);
		rx -= 56;
		if (nsel() == 1 && ab_icon(tw_id("ab-ren", 0), cr, rx, MF "ic_menu_edit")) {
			for (int i = 0; i < NE; i++) if (E[i].sel) { rename_idx = i; snprintf(name_buf, sizeof name_buf, "%s", E[i].name); }
			rename_open = true; tw_focus(tw_id("dlg-entry", 0));
		}
		if (nsel() == 1) rx -= 56;
		if (nsel() && ab_icon(tw_id("ab-info", 0), cr, rx, MF "ic_menu_detail")) details_open = true;
		rx -= 56;
		int one = -1; for (int i = 0; i < NE; i++) if (E[i].sel) one = i;
		if (nsel() == 1 && one >= 0 && !E[one].dir && ab_icon(tw_id("ab-open", 0), cr, rx, "ics-framework/ic_menu_view")) {
			char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, E[one].name); select_mode = false; E[one].sel = false; open_with(p, true);
		}
		return;
	}
	tw_rect hr = tw_r(0, 0, 250, TW_AB_H);
	if (up && tw_held(tw_id("ab-up", 0), hr)) hl(cr, MF "tw_action_item_background_pressed_holo_light", hr, false);
	if (up && tw_tap(tw_id("ab-up", 0), hr)) go_up();
	if (up) { if (!tw_pic(cr, MF "tw_ic_ab_back_holo_light", x, (TW_AB_H - 32) / 2.0)) tw_sym(cr, "go-previous", tw_r(x - 4, 0, 28, TW_AB_H), FG); x += tw_look() == TW_LOOK_TOUCHWIZ ? 14 : 26; }
	tw_pic_fit(cr, MF "ic_launcher_myfiles", tw_r(x, 8, 40, 40));
	if (search_open) {
		tw_rect fr = tw_r(x + 50, 8, w - x - 50 - 130, TW_AB_H - 16);
		if (!tw_9(cr, MF "tw_textfield_search_ab_selected_holo_light", fr)) { tw_round_rect(cr, fr, tw_radius()); tw_rgb(cr, tw_c(TW_C_VIEW)); cairo_fill(cr); }
		char old[128]; snprintf(old, sizeof old, "%s", filter);
		tw_entry(tw_id("search", 0), tw_r(fr.x + 6, fr.y, fr.w - 12, fr.h), filter, sizeof filter, "Search", 17);
		if (strcmp(old, filter)) { char keep[128]; snprintf(keep, sizeof keep, "%s", filter); load_dir(); }
		if (ab_icon(tw_id("ab-sclose", 0), cr, w - 56, MF "ic_menu_cancel")) { search_open = false; filter[0] = 0; tw_focus(0); load_dir(); }
		return;
	}
	tw_text(cr, "My Files", tw_r(x + 48, 0, 200, TW_AB_H), 19, FG, TW_MIDDLE);
	double rx = w - 56;
	if (tw_ab_overflow(tw_id("ab-more", 0), cr)) menu_open = true;
	rx -= 56;
	if (ab_icon(tw_id("ab-view", 0), cr, rx, thumbs_view ? MF "ic_menu_listview" : MF "ic_menu_thumnail_view")) { thumbs_view = !thumbs_view; tw_cfg_set("myfiles_thumbs", thumbs_view ? "1" : "0"); } rx -= 56;
	if (ab_icon(tw_id("ab-new", 0), cr, rx, MF "ic_menu_new_folder")) { name_buf[0] = 0; newdir_open = true; tw_focus(tw_id("dlg-entry", 0)); } rx -= 56;
	if (ab_icon(tw_id("ab-search", 0), cr, rx, MF "ic_menu_search")) { search_open = true; tw_focus(tw_id("search", 0)); } rx -= 56;
	if (ab_icon(tw_id("ab-home", 0), cr, rx, MF "ic_menu_home")) go(root);
}

/* path bar: Root > home > goya > Pictures */
static void path_bar(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, tw_lc(0xe9e9e9, TW_C_BG));
	tw_fill_rect(cr, tw_r(r.x, r.y + r.h - 1, r.w, 1), tw_lc(0xc8c8c8, TW_C_LINE));
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s", cwd);
	/* parts from the end until they fill the bar */
	char *parts[64]; int np = 0; parts[np++] = "/";
	for (char *t = strtok(p, "/"); t && np < 64; t = strtok(NULL, "/")) parts[np++] = t;
	double widths[64], total = 0; int first = 0;
	for (int i = 0; i < np; i++) { widths[i] = tw_text_w(i ? parts[i] : "Root", 15, 0) + 44; total += widths[i]; }
	while (total > r.w - 10 && first < np - 1) total -= widths[first++];
	double x = r.x + 8;
	for (int i = first; i < np; i++) {
		tw_rect pr = tw_r(x, r.y, widths[i], r.h);
		int id = tw_id("crumb", i);
		if (tw_held(id, pr)) hl(cr, MF "tw_list_pressed_holo_light", pr, false);
		if (tw_tap(id, pr) && i < np - 1) {
			char t[PATH_MAX] = ""; for (int k = 1; k <= i; k++) { strcat(t, "/"); strcat(t, parts[k]); }
			go(t[0] ? t : "/"); return;
		}
		tw_text(cr, i ? parts[i] : "Root", tw_r(x + 6, r.y, widths[i] - 40, r.h), 15, i == np - 1 ? FG : FG2, TW_MIDDLE | (i == np - 1 ? TW_BOLD : 0));
		if (i < np - 1) tw_text(cr, "›", tw_r(x + widths[i] - 30, r.y, 20, r.h), 22, FG2, TW_MIDDLE | TW_CENTER);
		x += widths[i];
	}
}

/* left: places */
static const char *places[][3] = {
	{ "Home", "~", MF "myfiles_folder_personal" }, { "Downloads", "~/Downloads", MF "myfiles_icon_folder" },
	{ "Pictures", "~/Pictures", MF "myfiles_icon_folder" }, { "Videos", "~/Videos", MF "myfiles_icon_folder" },
	{ "Music", "~/Music", MF "myfiles_icon_folder" }, { "Documents", "~/Documents", MF "myfiles_icon_folder" },
	{ "SD card / USB", "/media", MF "myfiles_folder_sdcard" }, { "Device", "/", MF "myfiles_folder_sdcard" },
};
static void expand(const char *p, char *out, size_t n) { if (p[0] == '~') snprintf(out, n, "%s%s", getenv("HOME") ? getenv("HOME") : "", p + 1); else snprintf(out, n, "%s", p); }
static void places_panel(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, tw_lc(0xf4f4f4, TW_C_BG));
	tw_fill_rect(cr, tw_r(r.x + r.w - 1, r.y, 1, r.h), tw_lc(0xcfcfcf, TW_C_LINE));
	double y = r.y;
	for (int i = 0; i < (int)(sizeof places / sizeof places[0]); i++) {
		char p[PATH_MAX]; expand(places[i][1], p, sizeof p);
		if (i >= 1 && i <= 5 && access(p, F_OK)) continue;
		tw_rect ir = tw_r(r.x, y, r.w - 1, 56);
		bool cur = !strcmp(cwd, p) || (i > 0 && !strncmp(cwd, p, strlen(p)) && cwd[strlen(p)] == '/' && strcmp(p, "/"));
		if (cur) hl(cr, MF "tw_list_focused_holo_light", ir, true);
		if (tw_row(tw_id("place", i), cr, ir)) go(p);
		if (tw_look() == TW_LOOK_TOUCHWIZ) ficon(cr, cur ? MF "myfiles_icon_openfolder" : places[i][2], tw_r(ir.x + 10, ir.y + 8, 40, 40));
		else {   /* each place its own theme icon */
			static const char *PI[] = { "user-home", "folder-download", "folder-pictures", "folder-videos", "folder-music", "folder-documents", "drive-removable-media", "drive-harddisk" };
			if (!tw_theme_icon(cr, PI[i < 8 ? i : 0], tw_r(ir.x + 14, ir.y + 12, 32, 32))) ficon(cr, places[i][2], tw_r(ir.x + 10, ir.y + 8, 40, 40));
		}
		tw_text(cr, places[i][0], tw_r(ir.x + 58, ir.y, ir.w - 64, ir.h), 16, FG, TW_MIDDLE);
		y += 56;
	}
	/* free space of this disk */
	struct statvfs sv;
	if (!statvfs(cwd, &sv)) {
		char a[32], b[32]; tw_fmt_size(a, sizeof a, (double)sv.f_bavail * sv.f_frsize); tw_fmt_size(b, sizeof b, (double)sv.f_blocks * sv.f_frsize);
		char t[96]; snprintf(t, sizeof t, "%s free of %s", a, b);
		double fy = r.y + r.h - 50;
		tw_text(cr, t, tw_r(r.x + 12, fy, r.w - 24, 20), 13, FG2, 0);
		tw_progress(cr, tw_r(r.x + 12, fy + 24, r.w - 24, 6), sv.f_blocks ? 1.0 - (double)sv.f_bavail / sv.f_blocks : 0);
	}
}

static void entry_tap(int i) {
	if (select_mode) { E[i].sel = !E[i].sel; if (!nsel()) select_mode = false; }
	else open_entry(i);
}
static void files_panel(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, tw_lc(0xffffff, TW_C_VIEW));
	if (!NE) {
		if (!tw_pic_fit(cr, MF "tw_noitems_myfiles_based_holo_light", tw_r(r.x, r.y + r.h / 2 - 110, r.w, 148))) tw_sym(cr, "folder", tw_r(r.x, r.y + r.h / 2 - 70, r.w, 48), FG2);
		tw_text(cr, filter[0] ? "No results" : "No files", tw_r(r.x, r.y + r.h / 2 + 50, r.w, 30), 18, FG2, TW_CENTER);
		return;
	}
	if (thumbs_view) {
		double cw = 132, ch = 150; int cols = (int)fmax(1, floor((r.w - 8) / cw)); cw = (r.w - 8) / cols;
		int rows = (NE + cols - 1) / cols;
		double off = tw_scroll_begin(cr, tw_id("files", 0), r, rows * ch + 16);
		for (int i = 0; i < NE; i++) {
			tw_rect cr_ = tw_r(r.x + 4 + (i % cols) * cw, r.y + 8 + (i / cols) * ch - off, cw, ch);
			if (cr_.y + ch < r.y || cr_.y > r.y + r.h) continue;
			int id = tw_id("file", i);
			if (E[i].sel || tw_held(id, cr_)) hl(cr, E[i].sel ? MF "tw_list_focused_holo_light" : MF "tw_list_pressed_holo_light", cr_, E[i].sel);
			if (tw_longpress(id, cr_)) { select_mode = true; E[i].sel = true; }
			if (tw_tap(id, cr_)) entry_tap(i);
			tw_rect ir = tw_r(cr_.x + (cw - 96) / 2, cr_.y + 8, 96, 96);
			if (E[i].thumb) {
				double iw = cairo_image_surface_get_width(E[i].thumb), ih = cairo_image_surface_get_height(E[i].thumb);
				cairo_save(cr); tw_unflip(cr, round(ir.x + (96 - iw) / 2), iw); cairo_set_source_surface(cr, E[i].thumb, round(ir.x + (96 - iw) / 2), round(ir.y + (96 - ih) / 2)); cairo_paint(cr); cairo_restore(cr);
			} else { want_thumb(&E[i]); ficon(cr, icon_for(&E[i], true), ir); }
			tw_text(cr, E[i].name, tw_r(cr_.x + 4, cr_.y + 108, cw - 8, 36), 13, FG, TW_CENTER | TW_WRAP);
		}
		tw_scroll_end(cr);
		return;
	}
	double rh = 64;
	double off = tw_scroll_begin(cr, tw_id("files", 0), r, NE * rh);
	for (int i = 0; i < NE; i++) {
		tw_rect ir = tw_r(r.x, r.y + i * rh - off, r.w, rh);
		if (ir.y + rh < r.y || ir.y > r.y + r.h) continue;
		int id = tw_id("file", i);
		if (E[i].sel) hl(cr, MF "tw_list_focused_holo_light", ir, true);
		if (tw_longpress(id, ir)) { select_mode = true; E[i].sel = true; }
		if (tw_row(id, cr, ir)) entry_tap(i);
		double x = ir.x + 10;
		if (select_mode) {
			if (tw_look() == TW_LOOK_TOUCHWIZ) { char n[100]; snprintf(n, sizeof n, "ics-framework/tw_btn_check_%s_holo_light", E[i].sel ? "on" : "off");
				tw_pic_fit(cr, n, tw_r(x, ir.y, 40, rh)); }
			else { bool on = E[i].sel; tw_check(tw_id("fchk", i), cr, tw_r(x, ir.y, 40, rh), &on); }
			x += 46;
		}
		if (E[i].thumb) {
			cairo_save(cr); double k = 48.0 / fmax(cairo_image_surface_get_width(E[i].thumb), cairo_image_surface_get_height(E[i].thumb));
			cairo_translate(cr, x, ir.y + 8); cairo_scale(cr, k, k); tw_unflip_surface(cr, E[i].thumb); cairo_set_source_surface(cr, E[i].thumb, 0, 0); cairo_paint(cr); cairo_restore(cr);
		} else { want_thumb(&E[i]); ficon(cr, icon_for(&E[i], false), tw_r(x, ir.y + 8, 48, 48)); }
		x += 60;
		tw_text(cr, E[i].name, tw_r(x, ir.y + 9, ir.w - x - 150, 24), 17, FG, 0);
		char when[40]; struct tm tm; localtime_r(&E[i].mtime, &tm); strftime(when, sizeof when, "%d/%m/%Y %H:%M", &tm);
		tw_text(cr, when, tw_r(x, ir.y + 35, 200, 20), 13, FG2, 0);
		if (!E[i].dir) { char sz[32]; tw_fmt_size(sz, sizeof sz, E[i].size); tw_text(cr, sz, tw_r(ir.x + ir.w - 140, ir.y, 124, rh), 14, FG2, TW_RIGHT | TW_MIDDLE); }
	}
	tw_scroll_end(cr);
}

/* ------------------------------------------------------------------ keys */
static void keys(void) {
	if (tw_focused()) return;     /* typing in a field */
	if (tw_shortcut(XKB_KEY_a, TW_MOD_CTRL)) { select_mode = NE > 0; for (int i = 0; i < NE; i++) E[i].sel = true; }
	if (tw_shortcut(XKB_KEY_c, TW_MOD_CTRL) && nsel()) set_clip(false);
	if (tw_shortcut(XKB_KEY_x, TW_MOD_CTRL) && nsel()) set_clip(true);
	if (tw_shortcut(XKB_KEY_v, TW_MOD_CTRL)) do_paste();
	if (tw_shortcut(XKB_KEY_f, TW_MOD_CTRL)) { search_open = true; tw_focus(tw_id("search", 0)); }
	if (tw_shortcut(XKB_KEY_n, TW_MOD_CTRL | TW_MOD_SHIFT)) { name_buf[0] = 0; newdir_open = true; tw_focus(tw_id("dlg-entry", 0)); }
	if (tw_shortcut(XKB_KEY_h, TW_MOD_CTRL)) { show_hidden = !show_hidden; load_dir(); }
	if (tw_shortcut(XKB_KEY_t, TW_MOD_CTRL)) tab_new(cwd);
	if (tw_shortcut(XKB_KEY_w, TW_MOD_CTRL)) tab_close(ctab);
	if (tw_shortcut(XKB_KEY_Tab, TW_MOD_CTRL)) tab_select((ctab + 1) % ntab);
	if (tw_shortcut(XKB_KEY_ISO_Left_Tab, TW_MOD_CTRL | TW_MOD_SHIFT)) tab_select((ctab + ntab - 1) % ntab);
	if (tw_shortcut(XKB_KEY_Left, TW_MOD_ALT)) go_up();
	tw_key k;
	while (tw_next_key(&k)) {
		if (k.mods > 0 && k.mods != TW_MOD_SHIFT) continue;
		if (k.sym == XKB_KEY_Delete && nsel()) del_open = true;
		else if (k.sym == XKB_KEY_BackSpace) go_up();
		else if (k.sym == XKB_KEY_F2 && nsel() == 1) { for (int i = 0; i < NE; i++) if (E[i].sel) { rename_idx = i; snprintf(name_buf, sizeof name_buf, "%s", E[i].name); } rename_open = true; tw_focus(tw_id("dlg-entry", 0)); }
		else if (k.sym == XKB_KEY_F5) load_dir();
		else if (k.sym == XKB_KEY_Return && nsel() == 1) for (int i = 0; i < NE; i++) if (E[i].sel) { open_entry(i); break; }
	}
}

/* an entry dialog (new folder, rename): drawn by hand with tw_dialog's look */
static int name_dialog(cairo_t *cr, bool *open, const char *title) {
	if (!*open) return -1;
	int w = tw_w(), h = tw_h();
	cairo_set_source_rgba(cr, 0, 0, 0, 0.5); cairo_paint(cr);
	double dw = fmin(w - 40, 460), dh = 200; tw_rect r = tw_r((w - dw) / 2, fmin((h - dh) / 2, h * 0.18), dw, dh);
	tw_layer_push(tw_r(0, 0, w, h));
	if (!tw_9(cr, "ics-framework/dialog_full_holo_light", tw_r(r.x - 12, r.y - 12, r.w + 24, r.h + 24))) tw_fill_rect(cr, r, tw_lc(0xf7f7f7, TW_C_VIEW));
	tw_text(cr, title, tw_r(r.x + 20, r.y, r.w - 40, 60), 21, HOLO, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(r.x, r.y + 60, r.w, 2), HOLO);
	bool enter = tw_entry(tw_id("dlg-entry", 0), tw_r(r.x + 20, r.y + 76, r.w - 40, 48), name_buf, sizeof name_buf, "Name", 18);
	int res = -1;
	tw_fill_rect(cr, tw_r(r.x, r.y + dh - 62, r.w, 1), tw_lc(0x30000000, TW_C_LINE));
	const char *b[] = { "Cancel", "OK" };
	for (int i = 0; i < 2; i++) {
		tw_rect br = tw_r(r.x + i * r.w / 2, r.y + dh - 61, r.w / 2, 61);
		if (tw_held(tw_id("dlgb", i), br)) tw_9(cr, "ics-framework/list_pressed_holo_light", br);
		if (tw_tap(tw_id("dlgb", i), br)) res = i;
		tw_text(cr, b[i], br, 17, FG, TW_CENTER | TW_MIDDLE);
	}
	if (enter) res = 1;
	tw_layer_pop();
	if (res >= 0) { *open = false; tw_focus(0); }
	return res;
}

/* ------------------------------------------------------------------ frame */
static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	tw_fill_rect(cr, tw_r(0, 0, w, h), tw_lc(0xffffff, TW_C_VIEW));
	keys();
	double top = TW_AB_H, left = tw_land() ? 250 : 0;
	if (left) places_panel(cr, tw_r(0, top, left, h - top));
	tab_strip(cr, tw_r(left, top, w - left, 40));
	path_bar(cr, tw_r(left, top + 40, w - left, 44));
	double fy = top + 84, fh = h - fy - (nclip ? 60 : 0);
	files_panel(cr, tw_r(left, fy, w - left, fh));
	/* paste bar while something is on the clipboard */
	if (nclip) {
		tw_rect pb = tw_r(left, h - 60, w - left, 60);
		tw_fill_rect(cr, pb, tw_lc(0xf0f0f0, TW_C_BG)); tw_fill_rect(cr, tw_r(pb.x, pb.y, pb.w, 1), tw_lc(0xc8c8c8, TW_C_LINE));
		char t[80]; snprintf(t, sizeof t, "%d item%s to %s", nclip, nclip == 1 ? "" : "s", clip_cut ? "move" : "copy");
		tw_text(cr, t, tw_r(pb.x + 16, pb.y, pb.w / 2, pb.h), 16, FG, TW_MIDDLE);
		if (tw_button(tw_id("paste", 0), cr, tw_r(pb.x + pb.w - 300, pb.y + 8, 160, 44), "Paste here")) do_paste();
		if (tw_button(tw_id("pcancel", 0), cr, tw_r(pb.x + pb.w - 130, pb.y + 8, 120, 44), "Cancel")) { for (int i = 0; i < nclip; i++) free(clip[i]); free(clip); clip = NULL; nclip = 0; }
	}
	action_bar(cr, w);

	/* menus and dialogs */
	const char *mi[] = { "Select", "Sort by", show_hidden ? "Hide hidden files" : "Show hidden files", "Refresh" };
	int m = tw_menu(cr, &menu_open, w - 260, TW_AB_H, mi, 4);
	if (m == 0) select_mode = NE > 0; else if (m == 1) sort_open = true; else if (m == 2) { show_hidden = !show_hidden; load_dir(); } else if (m == 3) load_dir();
	const char *si[] = { "Name", "Date", "Size", "Type" };
	int s = tw_dialog_list(cr, &sort_open, "Sort by", si, 4, sort_by);
	if (s >= 0) { sort_by = s; char v[4]; snprintf(v, sizeof v, "%d", s); tw_cfg_set("myfiles_sort", v); load_dir(); }
	char dm[80]; snprintf(dm, sizeof dm, "Delete %d item%s?", nsel(), nsel() == 1 ? "" : "s");
	const char *yn[] = { "Cancel", "Delete" };
	if (tw_dialog(cr, &del_open, "Delete", dm, yn, 2) == 1) do_delete();
	if (name_dialog(cr, &newdir_open, "Create folder") == 1 && name_buf[0]) {
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, name_buf);
		if (mkdir(p, 0755)) { snprintf(err_msg, sizeof err_msg, "%s", strerror(errno)); err_open = true; } else load_dir();
	}
	if (name_dialog(cr, &rename_open, "Rename") == 1 && name_buf[0] && rename_idx >= 0 && rename_idx < NE) {
		char a[PATH_MAX], b[PATH_MAX]; snprintf(a, sizeof a, "%s/%s", cwd, E[rename_idx].name); snprintf(b, sizeof b, "%s/%s", cwd, name_buf);
		if (strcmp(a, b) && !access(b, F_OK)) { snprintf(err_msg, sizeof err_msg, "\"%s\" already exists", name_buf); err_open = true; }
		else if (rename(a, b)) { snprintf(err_msg, sizeof err_msg, "%s", strerror(errno)); err_open = true; }
		select_mode = false; load_dir();
	}
	if (details_open) {
		static char det[700]; double tot = 0; int nf = 0, nd = 0; const char *one = NULL; time_t mt = 0;
		for (int i = 0; i < NE; i++) if (E[i].sel) { if (E[i].dir) nd++; else { nf++; tot += E[i].size; } one = E[i].name; mt = E[i].mtime; }
		char sz[32], when[40]; tw_fmt_size(sz, sizeof sz, tot); struct tm tm; localtime_r(&mt, &tm); strftime(when, sizeof when, "%d/%m/%Y %H:%M", &tm);
		if (nf + nd == 1) snprintf(det, sizeof det, "Name: %s\nLocation: %s\nSize: %s\nModified: %s", one, cwd, nd ? "folder" : sz, when);
		else snprintf(det, sizeof det, "%d files, %d folders\nSize of the files: %s\nLocation: %s", nf, nd, sz, cwd);
		const char *ok[] = { "OK" };
		tw_dialog(cr, &details_open, "Details", det, ok, 1);
	}
	const char *ok[] = { "OK" };
	tw_dialog(cr, &err_open, "My Files", err_msg, ok, 1);
	ow_dialog(cr, w, h);
	/* copy progress */
	if (job.on) {
		bool o = true; char t[PATH_MAX + 64];
		pthread_mutex_lock(&jmx);
		const char *b = strrchr(job.now, '/'); snprintf(t, sizeof t, "%s", b ? b + 1 : job.now);
		double f = job.total > 0 ? job.doneb / job.total : -1;
		pthread_mutex_unlock(&jmx);
		const char *cb[] = { "Cancel" };
		cairo_save(cr);
		if (tw_dialog(cr, &o, clip_cut ? "Moving" : "Copying", t, cb, 1) == 0) job.cancel = true;
		tw_progress(cr, tw_r(w / 2.0 - 200, h / 2.0 + 10, 400, 6), f);
		cairo_restore(cr);
		tw_animate();
	}
	tw_toast_draw(cr);
}

static bool on_back(void) {
	if (ow_open) { ow_open = false; return true; }
	if (menu_open || sort_open || del_open || newdir_open || rename_open || details_open || err_open) { menu_open = sort_open = del_open = newdir_open = rename_open = details_open = err_open = false; tw_focus(0); return true; }
	if (search_open) { search_open = false; filter[0] = 0; tw_focus(0); load_dir(); return true; }
	if (select_mode) { select_mode = false; for (int i = 0; i < NE; i++) E[i].sel = false; return true; }
	if (strcmp(cwd, root) && strcmp(cwd, "/")) { go_up(); return true; }
	return false;
}

int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-myfiles", "My Files")) return 1;
	tw_set_dark(false);   /* (TouchWiz; GNOME / Plasma follow their look) */
	tw_on_back(on_back);
	snprintf(ow_conf, sizeof ow_conf, "%s/open-with.conf", tw_config_dir());
	snprintf(root, sizeof root, "%s", getenv("HOME") ? getenv("HOME") : "/");
	thumbs_view = tw_cfg("myfiles_thumbs", "0")[0] == '1';
	sort_by = atoi(tw_cfg("myfiles_sort", "0"));
	go(argc > 1 ? argv[1] : root);
	tw_timer(2000, true, dir_watch, NULL);
	if (!cwd[0]) go("/");
	tw_run(frame);
	return 0;
}
