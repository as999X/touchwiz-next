/* goya-themes - Themes: icon packs, desktop themes and wallpapers from gnome-look.org (the OCS API of pling), and
 * the ones installed.
 *   Icon packs replace every icon, TabWizDE's own too (desktop.conf icon_pack; "TouchWiz (default)" goes back) and
 *   are also set for the other desktops (GNOME/Phosh gsettings, XFCE xfconf).
 *   Themes (GTK) are for the other desktops and the programs that are not TabWizDE's own.
 *   Wallpapers go to ~/Pictures/Wallpapers and can be set for the home and the lock screen.
 * Installs go to ~/.local/share/icons, ~/.themes and ~/Pictures/Wallpapers (nothing system-wide). */
#define _GNU_SOURCE
#include "tw.h"
#include <dirent.h>
#include <json-c/json.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define API "https://api.gnome-look.org/ocs/v1"
enum { T_ICONS, T_THEMES, T_WALLS, T_INSTALLED, T_N };
static const char *TABS[T_N] = { "Icon packs", "Themes", "Wallpapers", "Installed" };
static const char *XDG[3] = { "icons", "themes", "wallpapers" };
static int tab;
static char HOME_[PATH_MAX], CACHE[PATH_MAX];

/* ------------------------------------------------------------------ online items */
typedef struct { char id[24], name[160], by[80], pic[600], small[600], file[200], link[1000], desc[600]; long downloads; double score;
	cairo_surface_t *thumb; int tstate; } item;   /* tstate 0 not asked, 1 loading, 2 done */
static item *IT; static int nit, page, busy, total; static char err[200], query[120];
static int list_gen, loaded_gen = -1;   /* a new list: answers for the old one are dropped */
static const char *js(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) && v ? json_object_get_string(v) : ""; }
typedef struct { int gen, tab, page; char q[120]; item *items; int n, total; char err[200]; } fetch;
static void f_work(void *d) {
	fetch *f = d;
	char *q = NULL; { size_t n = strlen(f->q); q = malloc(n * 3 + 1); char *o = q; for (const char *s = f->q; *s; s++) { unsigned char c = *s;
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_') *o++ = c; else o += sprintf(o, "%%%02X", c); } *o = 0; }
	char *url = tw_strdup_printf(API "/content/data?format=json&xdg_types=%s&sortmode=%s&pagesize=24&page=%d%s%s", XDG[f->tab], f->q[0] ? "high" : "down", f->page, f->q[0] ? "&search=" : "", q);
	free(q);
	tw_resp *r = tw_http_get_sync(url, 25); free(url);
	if (!r || r->status != 200) { snprintf(f->err, sizeof f->err, r && r->status ? "gnome-look.org answered %d" : "No connection to gnome-look.org", r ? r->status : 0); tw_resp_free(r); return; }
	json_object *o = json_tokener_parse(r->body), *data = NULL, *v; tw_resp_free(r);
	if (!o) { snprintf(f->err, sizeof f->err, "gnome-look.org sent something unexpected"); return; }
	json_object *root = o; if (json_object_object_get_ex(o, "ocs", &v)) root = v;
	if (json_object_object_get_ex(root, "totalitems", &v)) f->total = json_object_get_int(v);
	if (!json_object_object_get_ex(root, "data", &data) || !json_object_is_type(data, json_type_array)) { json_object_put(o); return; }
	int n = json_object_array_length(data); f->items = calloc(n ? n : 1, sizeof(item));
	for (int i = 0; i < n; i++) {
		json_object *e = json_object_array_get_idx(data, i); item *it = &f->items[f->n];
		snprintf(it->id, sizeof it->id, "%s", js(e, "id")); snprintf(it->name, sizeof it->name, "%s", js(e, "name"));
		snprintf(it->by, sizeof it->by, "%s", js(e, "personid")); snprintf(it->pic, sizeof it->pic, "%s", js(e, "previewpic1"));
		snprintf(it->small, sizeof it->small, "%s", js(e, "smallpreviewpic1")[0] ? js(e, "smallpreviewpic1") : js(e, "previewpic1"));
		snprintf(it->file, sizeof it->file, "%s", js(e, "downloadname1")); snprintf(it->link, sizeof it->link, "%s", js(e, "downloadlink1"));
		const char *d = js(e, "summary")[0] ? js(e, "summary") : js(e, "description");
		size_t k = 0; for (; *d && k < sizeof it->desc - 1; d++) { if (*d == '<') { while (*d && *d != '>') d++; if (!*d) break; continue; } if (*d == '\r') continue; it->desc[k++] = *d == '\n' ? ' ' : *d; } it->desc[k] = 0;
		it->downloads = atol(js(e, "downloads")); it->score = atof(js(e, "score"));
		if (it->id[0] && it->name[0]) f->n++;
	}
	json_object_put(o);
}
static void f_done(void *d) {
	fetch *f = d; busy = 0;
	if (f->gen == list_gen) { loaded_gen = f->gen;
		if (f->err[0]) snprintf(err, sizeof err, "%s", f->err);
		else { IT = realloc(IT, (nit + f->n + 1) * sizeof(item)); memcpy(IT + nit, f->items, f->n * sizeof(item)); nit += f->n; total = f->total; page = f->page; err[0] = 0; }
	}
	free(f->items); free(f); tw_redraw();
}
static void list_clear(void) { for (int i = 0; i < nit; i++) if (IT[i].thumb) cairo_surface_destroy(IT[i].thumb); free(IT); IT = NULL; nit = 0; total = 0; list_gen++; }
static void list_load(int pg) {
	if (busy || tab == T_INSTALLED) return;
	fetch *f = calloc(1, sizeof *f); f->gen = list_gen; f->tab = tab; f->page = pg; snprintf(f->q, sizeof f->q, "%s", query);
	busy = 1; err[0] = 0; tw_thread(f_work, f_done, f);
}
/* thumbnails: a few at a time, cached in ~/.cache/goya-themes */
typedef struct { int gen, i; char url[600], path[PATH_MAX]; cairo_surface_t *s; } thumbjob;
static int thumbs_busy;
static void t_work(void *d) { thumbjob *j = d; if (access(j->path, R_OK)) tw_download(j->url, j->path, NULL, NULL); j->s = tw_load(j->path, 320, 240); }
static void t_done(void *d) { thumbjob *j = d; thumbs_busy--; if (j->gen == list_gen && j->i < nit) { IT[j->i].thumb = j->s; IT[j->i].tstate = 2; } else if (j->s) cairo_surface_destroy(j->s); free(j); tw_redraw(); }
static void want_thumb(int i) {
	if (IT[i].tstate || thumbs_busy >= 3 || !IT[i].small[0]) return;
	thumbjob *j = calloc(1, sizeof *j); j->gen = list_gen; j->i = i; snprintf(j->url, sizeof j->url, "%s", IT[i].small);
	snprintf(j->path, sizeof j->path, "%s/t-%s.img", CACHE, IT[i].id);
	IT[i].tstate = 1; thumbs_busy++; tw_thread(t_work, t_done, j);
}

/* ------------------------------------------------------------------ installing */
static int sel = -1; static bool detail_open, apply_open, wall_open; static char inst_msg[300], applied_name[200], wall_path[PATH_MAX];
static double inst_prog = -1; static int inst_kind;
typedef struct { int kind; item it; char result[200], msg[300], wall[PATH_MAX]; bool ok; } instjob;
static void prog(double f, void *ud) { inst_prog = f; tw_redraw(); }
static int sh(const char *c) { int r = system(c); return WIFEXITED(r) ? WEXITSTATUS(r) : -1; }
static void i_work(void *d) {
	instjob *j = d; char link[1000]; snprintf(link, sizeof link, "%s", j->it.link);
	/* the real address of the file (pling hands out a signed one) */
	char *u = tw_strdup_printf(API "/content/download/%s/1?format=json", j->it.id);
	tw_resp *r = tw_http_get_sync(u, 20); free(u);
	if (r && r->status == 200) {
		json_object *o = json_tokener_parse(r->body), *v, *data;
		if (o) { json_object *root = o; if (json_object_object_get_ex(o, "ocs", &v)) root = v;
			if (json_object_object_get_ex(root, "data", &data) && json_object_is_type(data, json_type_array) && json_object_array_length(data)) {
				const char *dl = js(json_object_array_get_idx(data, 0), "downloadlink"); if (dl[0]) snprintf(link, sizeof link, "%s", dl); }
			json_object_put(o); }
	}
	tw_resp_free(r);
	if (!link[0]) { snprintf(j->msg, sizeof j->msg, "This item has no file to download."); return; }
	const char *fn = j->it.file[0] ? j->it.file : "download";
	char *file = tw_strdup_printf("%s/%s", CACHE, fn);
	if (!tw_download(link, file, prog, NULL)) { snprintf(j->msg, sizeof j->msg, "The download did not work."); free(file); return; }
	char *fq = tw_shq(file);
	if (j->kind == T_WALLS) {
		const char *ext = strrchr(fn, '.');
		if (ext && (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") || !strcasecmp(ext, ".png") || !strcasecmp(ext, ".webp"))) {
			char *dir = tw_strdup_printf("%s/Pictures/Wallpapers", HOME_); mkdir(dir, 0755);
			snprintf(j->wall, sizeof j->wall, "%s/%s", dir, fn);
			char *wq = tw_shq(j->wall), *c = tw_strdup_printf("mkdir -p %s/Pictures/Wallpapers && mv -f %s %s", HOME_, fq, wq);
			j->ok = sh(c) == 0; free(c); free(wq); free(dir);
			snprintf(j->msg, sizeof j->msg, j->ok ? "Saved in Pictures/Wallpapers." : "Could not save the picture.");
		} else snprintf(j->msg, sizeof j->msg, "This wallpaper is not a single picture (%s); it was not installed.", fn);
		free(fq); free(file); return;
	}
	/* an archive: unpack it, then move the folders that are icon packs (index.theme) or themes (gtk-3.0) into place */
	char *tmp = tw_strdup_printf("%s/unpack", CACHE), *tq = tw_shq(tmp);
	char *c = tw_strdup_printf("rm -rf %s && mkdir -p %s && cd %s && (case %s in *.zip|*.ZIP) unzip -q -o %s ;; *) tar -xf %s ;; esac) >/dev/null 2>&1", tq, tq, tq, fq, fq, fq);
	int rc = sh(c); free(c);
	if (rc) { snprintf(j->msg, sizeof j->msg, "Could not unpack %s.", fn); free(tmp); free(tq); free(fq); free(file); return; }
	const char *dest = j->kind == T_ICONS ? "/.local/share/icons" : "/.themes";
	char list[PATH_MAX + 40]; snprintf(list, sizeof list, "%s/found", CACHE);
	c = tw_strdup_printf("cd %s && find . -mindepth 1 -maxdepth 4 %s | sed 's|/[^/]*$||' | sort -u > %s",
		tq, j->kind == T_ICONS ? "-name index.theme" : "\\( -name gtk-3.0 -o -name gtk-4.0 \\) -type d", list);
	sh(c); free(c);
	FILE *f = fopen(list, "r"); char ln[PATH_MAX]; int moved = 0;
	while (f && fgets(ln, sizeof ln, f)) {
		ln[strcspn(ln, "\n")] = 0; if (!strcmp(ln, ".") || !ln[0]) continue;
		const char *b = strrchr(ln, '/'); b = b ? b + 1 : ln;
		char *src = tw_strdup_printf("%s/%s", tmp, ln + (ln[0] == '.' && ln[1] == '/' ? 2 : 0)), *sq = tw_shq(src);
		char *dst = tw_strdup_printf("%s%s/%s", HOME_, dest, b), *dq = tw_shq(dst);
		c = tw_strdup_printf("mkdir -p %s%s && rm -rf %s && mv %s %s", HOME_, dest, dq, sq, dq);
		if (!sh(c)) { if (!moved) snprintf(j->result, sizeof j->result, "%s", b); moved++; }
		free(c); free(src); free(sq); free(dst); free(dq);
	}
	if (f) fclose(f);
	if (j->kind == T_ICONS && moved) { c = tw_strdup_printf("gtk-update-icon-cache -q -f -t %s/.local/share/icons/%s 2>/dev/null", HOME_, j->result); sh(c); free(c); }
	c = tw_strdup_printf("rm -rf %s %s", tq, fq); sh(c); free(c);
	j->ok = moved > 0;
	if (!moved) snprintf(j->msg, sizeof j->msg, "%s has no %s in it.", fn, j->kind == T_ICONS ? "icon pack (index.theme)" : "GTK theme (gtk-3.0)");
	else snprintf(j->msg, sizeof j->msg, "Installed: %s%s", j->result, moved > 1 ? tw_strdup_printf(" and %d more", moved - 1) : "");
	free(tmp); free(tq); free(fq); free(file);
}
static void i_done(void *d) {
	instjob *j = d; inst_prog = -1; busy = 0;
	snprintf(inst_msg, sizeof inst_msg, "%s", j->msg);
	if (j->ok && j->kind != T_WALLS) { snprintf(applied_name, sizeof applied_name, "%s", j->result); inst_kind = j->kind; apply_open = true; }
	else if (j->ok) { snprintf(wall_path, sizeof wall_path, "%s", j->wall); wall_open = true; }
	else tw_toast(j->msg);
	free(j); tw_redraw();
}
static void install(int i) {
	if (busy) return;
	instjob *j = calloc(1, sizeof *j); j->kind = tab; j->it = IT[i]; j->it.thumb = NULL;
	busy = 2; inst_prog = 0; tw_thread(i_work, i_done, j);
}
/* using one. TabWizDE: the icon pack replaces its icons (desktop.conf icon_pack). The other desktops (Phosh, XFCE):
 * other_icon_theme / other_gtk_theme, put in place by tabwiz-apply-theme when such a desktop starts; inside TabWizDE
 * the programs keep their own look. TabWizDE's apps are named goya-* (hicolor): an overlay theme
 * ~/.local/share/icons/TabWizDE-<pack> (inherits the pack) gives them the pack's pictures there too. */
static const char *IMAP[][4] = {
#include "../../src/iconmap.h"
};
static bool find_icon(const char *base, const char *name, char *out, size_t n) {
	char *bq = tw_shq(base), *c = tw_strdup_printf("find -L %s \\( -name '%s.svg' -o -name '%s.png' \\) 2>/dev/null | awk '{ s = 128; if ($0 ~ /scalable/) s = 9999; else if (match($0, /[0-9]+x[0-9]+/)) s = substr($0, RSTART, index(substr($0, RSTART), \"x\") - 1) + 0; else if (match($0, /\\/[0-9]+\\//)) s = substr($0, RSTART + 1, RLENGTH - 2) + 0; print s \" \" $0 }' | sort -rn | head -1 | cut -d' ' -f2-", bq, name, name);
	FILE *f = popen(c, "r"); bool ok = false;
	if (f) { if (fgets(out, n, f)) { out[strcspn(out, "\n")] = 0; ok = out[0] != 0; } pclose(f); }
	free(bq); free(c); return ok;
}
static void make_overlay(const char *pack, char *ov, size_t ovn) {
	char base[PATH_MAX]; snprintf(base, sizeof base, "%s/.local/share/icons/%s", HOME_, pack);
	if (access(base, R_OK)) snprintf(base, sizeof base, "/usr/share/icons/%s", pack);
	snprintf(ov, ovn, "TabWizDE-%s", pack);
	char dir[PATH_MAX + 120]; snprintf(dir, sizeof dir, "%s/.local/share/icons/%s", HOME_, ov);
	char *dq = tw_shq(dir), *c = tw_strdup_printf("rm -rf %s && mkdir -p %s/scalable/apps", dq, dq); sh(c); free(c);
	char ix[PATH_MAX + 200]; snprintf(ix, sizeof ix, "%s/index.theme", dir);
	FILE *f = fopen(ix, "w");
	if (f) { fprintf(f, "[Icon Theme]\nName=%s for TouchWiz Next\nComment=%s with pictures for TouchWiz Next's apps\nInherits=%s,hicolor\nDirectories=scalable/apps\n\n"
		"[scalable/apps]\nSize=64\nMinSize=8\nMaxSize=512\nType=Scalable\nContext=Applications\n", pack, pack, pack); fclose(f); }
	for (size_t i = 0; i < sizeof IMAP / sizeof *IMAP; i++) {
		char icon[96]; snprintf(icon, sizeof icon, "%s", IMAP[i][0]);
		if (!strncmp(icon, "org.goya.", 9)) { char t[96]; snprintf(t, sizeof t, "goya-%s", icon + 9); snprintf(icon, sizeof icon, "%s", t); }
		char found[PATH_MAX];
		for (int k = 1; k < 4; k++) if (IMAP[i][k] && find_icon(base, IMAP[i][k], found, sizeof found)) {
			const char *ext = strrchr(found, '.'); char link[PATH_MAX * 2]; snprintf(link, sizeof link, "%s/scalable/apps/%s%s", dir, icon, ext ? ext : ".png");
			unlink(link); if (symlink(found, link)) {}
			break;
		}
	}
	c = tw_strdup_printf("gtk-update-icon-cache -q -f -t %s 2>/dev/null", dq); sh(c); free(c); free(dq);
}
static void use_icons(const char *name) {
	bool def = !name || !strcmp(name, "touchwiz");
	tw_cfg_set("icon_pack", def ? "touchwiz" : name);
	if (def) tw_cfg_set("other_icon_theme", "");
	else { char ov[200]; make_overlay(name, ov, sizeof ov); tw_cfg_set("other_icon_theme", ov); }
	tw_toast(def ? "TouchWiz icons again" : "Icon pack in use here; Phosh and XFCE from their next log in");
}
static void use_theme(const char *name) {
	tw_cfg_set("other_gtk_theme", name ? name : "");
	tw_toast("Theme for Phosh and XFCE, from their next log in (TouchWiz Next keeps its look)");
}

/* ------------------------------------------------------------------ installed */
typedef struct { char name[160], path[PATH_MAX]; bool mine; } inst;
static inst IP[80], TH[80], WL[80]; static int nip = -1, nth, nwl; static int rm_kind = -1, rm_i; static bool rm_open;
static int inst_cmp(const void *a, const void *b) { return strcasecmp(((const inst *)a)->name, ((const inst *)b)->name); }
static void scan_dir(const char *dir, const char *need, inst *out, int *n, bool mine) {
	DIR *d = opendir(dir); if (!d) return; struct dirent *e;
	while ((e = readdir(d)) && *n < 80) {
		if (e->d_name[0] == '.' || !strcmp(e->d_name, "hicolor") || !strcmp(e->d_name, "default") || !strcmp(e->d_name, "locolor")) continue;
		char p[PATH_MAX + 300]; snprintf(p, sizeof p, "%s/%s/%s", dir, e->d_name, need);
		if (access(p, R_OK)) continue;
		if (!strcmp(need, "index.theme")) {   /* an icon pack has app pictures, not only cursors */
			FILE *f = fopen(p, "r"); char l[4096]; bool apps = false;
			while (f && fgets(l, sizeof l, f)) if (!strncmp(l, "Directories=", 12) && strstr(l, "apps")) { apps = true; break; }
			if (f) fclose(f);
			if (!apps) continue;
		}
		bool dup = false; for (int i = 0; i < *n; i++) if (!strcmp(out[i].name, e->d_name)) dup = true; if (dup) continue;
		snprintf(out[*n].name, sizeof out[0].name, "%s", e->d_name); snprintf(out[*n].path, PATH_MAX, "%s/%s", dir, e->d_name); out[*n].mine = mine; (*n)++;
	}
	closedir(d);
}
static void installed_scan(void) {
	nip = nth = nwl = 0; char p[PATH_MAX];
	snprintf(p, sizeof p, "%s/.local/share/icons", HOME_); scan_dir(p, "index.theme", IP, &nip, true); scan_dir("/usr/share/icons", "index.theme", IP, &nip, false);
	snprintf(p, sizeof p, "%s/.themes", HOME_); scan_dir(p, "gtk-3.0", TH, &nth, true); scan_dir("/usr/share/themes", "gtk-3.0", TH, &nth, false);
	if (nip > 0) qsort(IP, nip, sizeof *IP, inst_cmp);
	if (nth > 0) qsort(TH, nth, sizeof *TH, inst_cmp);
	snprintf(p, sizeof p, "%s/Pictures/Wallpapers", HOME_); DIR *d = opendir(p); struct dirent *e;
	while (d && (e = readdir(d)) && nwl < 80) { if (e->d_name[0] == '.') continue; snprintf(WL[nwl].name, sizeof WL[0].name, "%s", e->d_name); snprintf(WL[nwl].path, PATH_MAX, "%s/%s", p, e->d_name); WL[nwl++].mine = true; }
	if (d) closedir(d);
}

/* ------------------------------------------------------------------ drawing */
static void card(cairo_t *cr, int i, tw_rect r) {
	item *it = &IT[i];
	if (tw_row(tw_id("card", i), cr, r)) { sel = i; detail_open = true; }
	tw_fill_rect(cr, tw_r(r.x + 6, r.y + 6, r.w - 12, r.h - 52), 0xe4e4e4);
	want_thumb(i);
	if (it->thumb) {
		double iw = cairo_image_surface_get_width(it->thumb), ih = cairo_image_surface_get_height(it->thumb), k = fmin((r.w - 12) / iw, (r.h - 52) / ih);
		cairo_save(cr); cairo_translate(cr, r.x + 6 + (r.w - 12 - iw * k) / 2, r.y + 6 + (r.h - 52 - ih * k) / 2); cairo_scale(cr, k, k);
		tw_unflip_surface(cr, it->thumb); cairo_set_source_surface(cr, it->thumb, 0, 0); cairo_paint(cr); cairo_restore(cr);
	} else if (it->tstate == 1) tw_spinner(cr, r.x + r.w / 2, r.y + (r.h - 46) / 2, 28);
	tw_text(cr, it->name, tw_r(r.x + 8, r.y + r.h - 44, r.w - 16, 22), 15, 0x1e1e1e, 0);
	char t[80]; snprintf(t, sizeof t, "%ld downloads  -  %.0f%%", it->downloads, it->score);
	tw_text(cr, t, tw_r(r.x + 8, r.y + r.h - 22, r.w - 16, 18), 12, 0x7a7a7a, 0);
}
static bool search_open; static char search_buf[120];
static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	if (tw_actionbar(cr, "app-icons/goya-themes", "Themes", false)) {}
	if (tab != T_INSTALLED && tw_ab_action(tw_id("search", 0), cr, 0, "ics-framework/ic_menu_search_holo_light")) { search_open = !search_open; snprintf(search_buf, sizeof search_buf, "%s", query); }
	/* tabs */
	double ty = TW_AB_H, th = 48, tw_ = w / (double)T_N;
	tw_fill_rect(cr, tw_r(0, ty, w, th), 0xf2f2f2);
	for (int i = 0; i < T_N; i++) {
		tw_rect r = tw_r(i * tw_, ty, tw_, th);
		if (tw_row(tw_id("tab", i), cr, r) && tab != i) { tab = i; list_clear(); search_open = false; query[0] = 0; if (tab == T_INSTALLED) installed_scan(); else list_load(0); }
		tw_text(cr, TABS[i], tw_r(r.x, r.y, r.w, th - 4), 15, tab == i ? 0x1e1e1e : 0x6d6d6d, TW_CENTER | TW_MIDDLE);
		if (tab == i) tw_fill_rect(cr, tw_r(r.x + 8, ty + th - 5, r.w - 16, 5), 0x33b5e5);
	}
	tw_fill_rect(cr, tw_r(0, ty + th - 1, w, 1), 0xd0d0d0);
	double y0 = ty + th;
	if (search_open) {
		tw_fill_rect(cr, tw_r(0, y0, w, 56), 0xffffff);
		char before[120]; snprintf(before, sizeof before, "%s", search_buf);
		tw_entry(tw_id("q", 0), tw_r(12, y0 + 8, w - 140, 40), search_buf, sizeof search_buf, "Search gnome-look.org", 16);
		if (tw_button(tw_id("go", 0), cr, tw_r(w - 120, y0 + 6, 108, 44), "Search")) { snprintf(query, sizeof query, "%s", search_buf); list_clear(); list_load(0); search_open = false; }
		(void)before;
		y0 += 56;
	}
	tw_rect area = tw_r(0, y0, w, h - y0);
	if (tab == T_INSTALLED) {
		if (nip < 0) installed_scan();
		static double ch = 1000;
		double off = tw_scroll_begin(cr, tw_id("inst", 0), area, ch), y = y0 - off;
		const char *pack = tw_cfg("icon_pack", "touchwiz");
		tw_section(cr, tw_r(0, y, w, 40), "ICON PACKS (ALL APPS)"); y += 40;
		if (tw_row(tw_id("ip", 999), cr, tw_r(0, y, w, TW_ROW_H))) use_icons(NULL);
		tw_text(cr, "TouchWiz (default)", tw_r(20, y, w - 200, TW_ROW_H), 17, 0x1e1e1e, TW_MIDDLE);
		if (!strcmp(pack, "touchwiz") || !pack[0]) tw_text(cr, "In use", tw_r(w - 160, y, 140, TW_ROW_H), 14, 0x33b5e5, TW_MIDDLE | TW_RIGHT);
		y += TW_ROW_H;
		for (int i = 0; i < nip; i++, y += TW_ROW_H) {
			if (tw_row(tw_id("ip", i), cr, tw_r(0, y, w, TW_ROW_H))) { use_icons(IP[i].name); }
			tw_text(cr, IP[i].name, tw_r(20, y, w - 260, TW_ROW_H), 17, 0x1e1e1e, TW_MIDDLE);
			if (!strcmp(pack, IP[i].name)) tw_text(cr, "In use", tw_r(w - 260, y, 140, TW_ROW_H), 14, 0x33b5e5, TW_MIDDLE | TW_RIGHT);
			if (IP[i].mine && tw_button(tw_id("iprm", i), cr, tw_r(w - 110, y + 10, 96, 44), "Remove")) { rm_kind = 0; rm_i = i; rm_open = true; }
		}
		tw_section(cr, tw_r(0, y, w, 40), "THEMES (OTHER DESKTOPS AND PROGRAMS)"); y += 40;
		for (int i = 0; i < nth; i++, y += TW_ROW_H) {
			if (tw_row(tw_id("th", i), cr, tw_r(0, y, w, TW_ROW_H))) use_theme(TH[i].name);
			tw_text(cr, TH[i].name, tw_r(20, y, w - 260, TW_ROW_H), 17, 0x1e1e1e, TW_MIDDLE);
			if (TH[i].mine && tw_button(tw_id("thrm", i), cr, tw_r(w - 110, y + 10, 96, 44), "Remove")) { rm_kind = 1; rm_i = i; rm_open = true; }
		}
		tw_section(cr, tw_r(0, y, w, 40), "DOWNLOADED WALLPAPERS"); y += 40;
		if (!nwl) { tw_text(cr, "None yet: the Wallpapers tab finds them.", tw_r(20, y, w - 40, TW_ROW_H), 15, 0x7a7a7a, TW_MIDDLE); y += TW_ROW_H; }
		for (int i = 0; i < nwl; i++, y += TW_ROW_H) {
			if (tw_row(tw_id("wl", i), cr, tw_r(0, y, w, TW_ROW_H))) { snprintf(wall_path, sizeof wall_path, "%s", WL[i].path); wall_open = true; }
			tw_text(cr, WL[i].name, tw_r(20, y, w - 260, TW_ROW_H), 16, 0x1e1e1e, TW_MIDDLE);
			if (tw_button(tw_id("wlrm", i), cr, tw_r(w - 110, y + 10, 96, 44), "Remove")) { rm_kind = 2; rm_i = i; rm_open = true; }
		}
		ch = y + off - y0 + 20;
		tw_scroll_end(cr);
	} else {
		if (!nit && !busy && !err[0] && loaded_gen != list_gen) list_load(0);
		int cols = w >= 900 ? 4 : w >= 560 ? 3 : 2; double cw = (w - 12) / (double)cols, chh = cw * 0.72 + 50;
		int rows = (nit + cols - 1) / cols;
		double content = rows * chh + 90;
		double off = tw_scroll_begin(cr, tw_id("grid", tab), area, content);
		for (int i = 0; i < nit; i++) {
			double x = 6 + (i % cols) * cw, y = y0 + 6 + (i / cols) * chh - off;
			if (y + chh < y0 || y > h) continue;
			card(cr, i, tw_r(x, y, cw, chh));
		}
		double by = y0 + 6 + rows * chh - off + 12;
		if (busy == 1) tw_spinner(cr, w / 2.0, by + 24, 32);
		else if (err[0]) { tw_text(cr, err, tw_r(20, by, w - 40, 30), 15, 0xc62828, TW_CENTER); if (tw_button(tw_id("retry", 0), cr, tw_r(w / 2.0 - 70, by + 34, 140, 44), "Try again")) list_load(nit ? page + 1 : 0); }
		else if (nit && nit < total && tw_button(tw_id("more", 0), cr, tw_r(w / 2.0 - 90, by, 180, 48), "More")) list_load(page + 1);
		else if (!nit && !busy) tw_text(cr, "Nothing found.", tw_r(20, by, w - 40, 30), 15, 0x7a7a7a, TW_CENTER);
		tw_scroll_end(cr);
	}
	/* the item: big picture, text, Install */
	if (detail_open && sel >= 0 && sel < nit) {
		item *it = &IT[sel];
		cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_paint(cr);
		double pw = fmin(w - 40, 760), ph = fmin(h - 60, 560), px = (w - pw) / 2, py = (h - ph) / 2;
		tw_fill_rect(cr, tw_r(px, py, pw, ph), 0xf7f7f7);
		tw_text(cr, it->name, tw_r(px + 18, py + 10, pw - 36, 34), 20, 0x33b5e5, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(px, py + 50, pw, 2), 0x33b5e5);
		double ih = ph - 210;
		tw_fill_rect(cr, tw_r(px + 16, py + 62, pw - 32, ih), 0xe4e4e4);
		if (it->thumb) { double iw = cairo_image_surface_get_width(it->thumb), ihh = cairo_image_surface_get_height(it->thumb), k = fmin((pw - 32) / iw, ih / ihh);
			cairo_save(cr); cairo_translate(cr, px + 16 + (pw - 32 - iw * k) / 2, py + 62 + (ih - ihh * k) / 2); cairo_scale(cr, k, k); tw_unflip_surface(cr, it->thumb); cairo_set_source_surface(cr, it->thumb, 0, 0); cairo_paint(cr); cairo_restore(cr); }
		char t[300]; snprintf(t, sizeof t, "by %s  -  %ld downloads  -  %s", it->by, it->downloads, it->file[0] ? it->file : "");
		tw_text(cr, t, tw_r(px + 18, py + 70 + ih, pw - 36, 20), 13, 0x6d6d6d, 0);
		tw_text(cr, it->desc, tw_r(px + 18, py + 94 + ih, pw - 36, 44), 13, 0x3a3a3a, TW_WRAP);
		if (busy == 2) { tw_progress(cr, tw_r(px + 18, py + ph - 52, pw - 36, 8), inst_prog); tw_text(cr, "Downloading and installing...", tw_r(px + 18, py + ph - 40, pw - 36, 24), 14, 0x3a3a3a, 0); }
		else {
			if (tw_button(tw_id("inst", 0), cr, tw_r(px + pw - 300, py + ph - 62, 140, 48), tab == T_WALLS ? "Download" : "Install")) install(sel);
			if (tw_button(tw_id("close", 0), cr, tw_r(px + pw - 150, py + ph - 62, 134, 48), "Close")) detail_open = false;
		}
		tw_text(cr, "From gnome-look.org (pling). Check the licence on the item's page.", tw_r(px + 18, py + ph - 60, pw - 330, 44), 12, 0x8a8a8a, TW_WRAP);
	}
	if (apply_open) {
		char m[400]; snprintf(m, sizeof m, inst_kind == T_ICONS ? "%s\n\nUse this icon pack for every app now (TouchWiz Next's own too)? Themes > Installed goes back to TouchWiz." :
			"%s\n\nUse this theme for the other desktops (Phosh, XFCE) and the programs that are not TouchWiz Next's own?", inst_msg);
		const char *b[] = { "Use it", "Later" };
		int c = tw_dialog(cr, &apply_open, "Themes", m, b, 2);
		if (c == 0) { if (inst_kind == T_ICONS) use_icons(applied_name); else use_theme(applied_name); detail_open = false; }
		if (c >= 0) nip = -1;
	}
	if (wall_open) {
		const char *b[] = { "Home screen", "Lock screen", "Both" };
		int c = tw_dialog(cr, &wall_open, "Set as wallpaper", wall_path, b, 3);
		if (c == 0 || c == 2) tw_cfg_set("wallpaper", wall_path);
		if (c == 1 || c == 2) { tw_cfg_set("lock_wallpaper", wall_path); tw_cfg_set("lock_live", ""); }
		if (c >= 0) { tw_toast("Wallpaper set"); detail_open = false; nip = -1; }
	}
	if (rm_open) {
		inst *L = rm_kind == 0 ? IP : rm_kind == 1 ? TH : WL;
		char m[400]; snprintf(m, sizeof m, "Remove %s?", L[rm_i].name);
		const char *b[] = { "Remove", "Cancel" };
		int c = tw_dialog(cr, &rm_open, "Themes", m, b, 2);
		if (c == 0) {
			if (rm_kind == 0 && !strcmp(tw_cfg("icon_pack", ""), L[rm_i].name)) use_icons(NULL);
			char *q = tw_shq(L[rm_i].path), *cmd = tw_strdup_printf("rm -rf %s", q); sh(cmd); free(q); free(cmd); installed_scan();
		}
	}
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (rm_open || apply_open || wall_open) { rm_open = apply_open = wall_open = false; return true; }
	if (detail_open && busy != 2) { detail_open = false; return true; }
	if (search_open) { search_open = false; return true; }
	return false;
}
int main(int argc, char **argv) {
	snprintf(HOME_, sizeof HOME_, "%s", getenv("HOME") ? getenv("HOME") : "/tmp");
	snprintf(CACHE, sizeof CACHE, "%s/.cache/goya-themes", HOME_);
	char *c = tw_strdup_printf("mkdir -p '%s'", CACHE); if (system(c)) {} free(c);
	if (argc > 1 && !strcmp(argv[1], "--installed")) tab = T_INSTALLED;
	if (!tw_init(argc, argv, "goya-themes", "Themes")) return 1;
	tw_set_dark(false);
	tw_on_back(on_back);
	tw_run(frame);
	return 0;
}
