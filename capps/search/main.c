/* goya-search: the Google search box of the home screen (P3110: Search). Finds apps by name in any language
 * (the localised Name[xx], GenericName, Keywords), and searches the web in the browser.
 * goya-search [words] */
#define _GNU_SOURCE
#include "tw.h"
#include <ctype.h>
#include <dirent.h>
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXA 400
static struct ap { char id[128], name[160], exec[400], icon[200], words[600]; cairo_surface_t *pic; bool tried; } A[MAXA];
static int na;
static char q[256];
static int hits[MAXA], nhits;

static void lang_keys(char *k1, char *k2, size_t n) {   /* Name[ar_IQ] and Name[ar] */
	const char *l = getenv("LC_MESSAGES"); if (!l || !*l) l = getenv("LANG"); if (!l) l = "";
	char b[64]; snprintf(b, sizeof b, "%s", l); b[strcspn(b, ".@")] = 0;
	snprintf(k1, n, "%s", b); b[strcspn(b, "_")] = 0; snprintf(k2, n, "%s", b);
}
static bool seen(const char *id) { for (int i = 0; i < na; i++) if (!strcmp(A[i].id, id)) return true; return false; }
static void load_dir(const char *d) {
	DIR *dp = opendir(d); if (!dp) return;
	char k1[64], k2[64]; lang_keys(k1, k2, sizeof k1);
	struct dirent *e;
	while ((e = readdir(dp)) && na < MAXA) {
		size_t l = strlen(e->d_name); if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
		char id[128]; snprintf(id, sizeof id, "%.*s", (int)(l - 8), e->d_name);
		if (seen(id)) continue;   /* the user's own copy (first folder) wins */
		char p[700]; snprintf(p, sizeof p, "%s/%s", d, e->d_name);
		FILE *f = fopen(p, "r"); if (!f) continue;
		struct ap a = { 0 }; snprintf(a.id, sizeof a.id, "%s", id);
		char line[1024], lname[160] = ""; bool entry = false, hide = false, app = false; size_t wl = 0;
		while (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\r\n")] = 0;
			if (line[0] == '[') { entry = !strcmp(line, "[Desktop Entry]"); continue; }
			if (!entry) continue;
			char *eq = strchr(line, '='); if (!eq) continue; *eq = 0; const char *k = line, *v = eq + 1;
			if (!strcmp(k, "Type")) app = !strcmp(v, "Application");
			else if (!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) { if (!strcmp(v, "true")) hide = true; }
			else if (!strcmp(k, "Name")) snprintf(a.name, sizeof a.name, "%s", v);
			else if (!strcmp(k, "Exec")) snprintf(a.exec, sizeof a.exec, "%s", v);
			else if (!strcmp(k, "Icon")) snprintf(a.icon, sizeof a.icon, "%s", v);
			else if (!strncmp(k, "Name[", 5)) {
				char lk[64]; snprintf(lk, sizeof lk, "%.*s", (int)strcspn(k + 5, "]"), k + 5);
				if ((k1[0] && !strcmp(lk, k1)) || (!lname[0] && k2[0] && !strcmp(lk, k2))) snprintf(lname, sizeof lname, "%s", v);
				wl += snprintf(a.words + wl, wl < sizeof a.words ? sizeof a.words - wl : 0, " %s", v);   /* every language finds it */
			} else if (!strcmp(k, "GenericName") || !strncmp(k, "Keywords", 8) || !strcmp(k, "Comment"))
				wl += snprintf(a.words + wl, wl < sizeof a.words ? sizeof a.words - wl : 0, " %s", v);
			if (wl >= sizeof a.words) wl = sizeof a.words - 1;
		}
		fclose(f);
		if (!app || hide || !a.exec[0] || !a.name[0]) continue;
		{ char hl[2000]; snprintf(hl, sizeof hl, ";%s;", tw_cfg("hide_apps", "")); char me[140]; snprintf(me, sizeof me, ";%s;", id);
		  if (strstr(hl, me)) continue; }   /* Hide applications (the apps screen menu) */
		if (lname[0]) snprintf(a.name, sizeof a.name, "%s", lname);
		A[na++] = a;
	}
	closedir(dp);
}
static int cmp_name(const void *x, const void *y) { return g_utf8_collate(((const struct ap *)x)->name, ((const struct ap *)y)->name); }
static void load_apps(void) {
	char d[600]; snprintf(d, sizeof d, "%s/.local/share/applications", getenv("HOME") ? getenv("HOME") : "/tmp");
	load_dir(d); load_dir("/usr/local/share/applications"); load_dir("/usr/share/applications");
	if ((na) > 0) qsort(A, na, sizeof *A, cmp_name);
}
/* folded text: lower case, no accents (é -> e), so "cafe" finds "Café"; Arabic and others as they are */
static char *fold(const char *s) {
	char *lo = g_utf8_casefold(s, -1), *nf = g_utf8_normalize(lo, -1, G_NORMALIZE_NFD); g_free(lo);
	GString *o = g_string_new(NULL);
	for (const char *p = nf; p && *p; p = g_utf8_next_char(p)) { gunichar c = g_utf8_get_char(p); if (g_unichar_type(c) != G_UNICODE_NON_SPACING_MARK) g_string_append_unichar(o, c); }
	g_free(nf); return g_string_free(o, FALSE);
}
static void search(void) {
	nhits = 0; if (!q[0]) return;
	char *fq = fold(q);
	for (int pass = 0; pass < 3; pass++)   /* name starts with the words, then the name has them, then the other words */
		for (int i = 0; i < na; i++) {
			bool dup = false; for (int k = 0; k < nhits; k++) if (hits[k] == i) dup = true;
			if (dup) continue;
			char *fn = fold(A[i].name), *fw = fold(A[i].words);
			bool ok = pass == 0 ? !strncmp(fn, fq, strlen(fq)) : pass == 1 ? strstr(fn, fq) != NULL : strstr(fw, fq) != NULL;
			g_free(fn); g_free(fw);
			if (ok && nhits < MAXA) hits[nhits++] = i;
		}
	g_free(fq);
}
static cairo_surface_t *icon_of(struct ap *a) {
	if (a->tried) return a->pic;
	a->tried = true;
	char n[300]; snprintf(n, sizeof n, "app-icons/%s", a->id);
	if (tw_img(n)) return a->pic = cairo_surface_reference(tw_img(n));   /* the TouchWiz icon the desktop shows */
	if (a->icon[0] == '/') return a->pic = tw_load(a->icon, 48, 48);
	const char *dirs[] = { "/usr/share/icons/hicolor/48x48/apps", "/usr/share/icons/hicolor/64x64/apps", "/usr/share/icons/hicolor/128x128/apps",
		"/usr/share/icons/hicolor/256x256/apps", "/usr/share/pixmaps", "/usr/share/icons/Adwaita/48x48/apps" };
	for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
		char p[600]; snprintf(p, sizeof p, "%s/%s.png", dirs[i], a->icon);
		if (access(p, R_OK) == 0) return a->pic = tw_load(p, 48, 48);
	}
	return NULL;
}
static void launch(struct ap *a) {
	/* the Exec line without its %f %u ... fields */
	char c[500] = ""; size_t o = 0;
	for (const char *p = a->exec; *p && o < sizeof c - 1; p++) {
		if (*p == '%' && p[1]) { p++; if (*p == '%') c[o++] = '%'; continue; }
		c[o++] = *p;
	}
	c[o] = 0;
	tw_spawn(c); exit(0);
}
static void web(void) {
	char *e = g_uri_escape_string(q, NULL, FALSE), *c = tw_strdup_printf("goya-browser 'https://duckduckgo.com/html/?q=%s'", e);
	tw_spawn(c); g_free(e); free(c); exit(0);
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(true);
	tw_fill_rect(cr, tw_r(0, 0, w, h), 0x101214);
	/* the search bar: Google's white box of the 4.0 home screen */
	double bx = 12, by = 10, bw = w - 24, bh = 52;
	tw_fill_rect(cr, tw_r(bx, by, bw, bh), 0xf4f4f4);
	if (!tw_pic_fit(cr, "ics-googlequicksearchbox/ic_home_search_normal_holo", tw_r(bx + 8, by + 10, 32, 32))) tw_pic_fit(cr, "ics-framework/ic_menu_search_holo_light", tw_r(bx + 8, by + 10, 32, 32));
	char before[256]; snprintf(before, sizeof before, "%s", q);
	tw_set_dark(false);
	if (tw_entry(tw_id("q", 0), tw_r(bx + 48, by + 2, bw - 104, bh - 4), q, sizeof q, "Search apps and the web", 20)) { if (nhits) launch(&A[hits[0]]); else if (q[0]) web(); }
	tw_set_dark(true);
	if (q[0] && tw_icon_button(tw_id("clr", 0), cr, tw_r(bx + bw - 52, by + 2, 48, 48), "ics-framework/ic_clear_disabled")) { q[0] = 0; tw_focus(tw_id("q", 0)); }
	if (strcmp(before, q)) search();
	double y = by + bh + 8;
	tw_rect lr = tw_r(0, y, w, h - y);
	int rows = (q[0] ? 1 : 0) + (q[0] ? nhits : na);
	double off = tw_scroll_begin(cr, tw_id("list", 0), lr, rows * TW_ROW_H + (q[0] ? 34 : 0) + 8);
	double ry = y - off;
	if (q[0]) {
		tw_section(cr, tw_r(0, ry, w, 32), nhits ? "Apps" : "No apps"); ry += 34;
	}
	int n = q[0] ? nhits : na;
	for (int k = 0; k < n; k++) {
		struct ap *a = &A[q[0] ? hits[k] : k];
		tw_rect r = tw_r(0, ry, w, TW_ROW_H);
		if (ry + TW_ROW_H > y && ry < h) {
			if (tw_row(tw_id("app", k), cr, r)) launch(a);
			cairo_surface_t *ic = icon_of(a);
			if (ic) { double iw = cairo_image_surface_get_width(ic), ih = cairo_image_surface_get_height(ic), kk = 44 / fmax(iw, ih);
				cairo_save(cr); cairo_translate(cr, 18, ry + (TW_ROW_H - ih * kk) / 2); cairo_scale(cr, kk, kk); tw_unflip_surface(cr, ic); cairo_set_source_surface(cr, ic, 0, 0); cairo_paint(cr); cairo_restore(cr); }
			tw_text(cr, a->name, tw_r(76, ry, w - 96, TW_ROW_H), 18, 0xffffff, TW_MIDDLE);
		}
		ry += TW_ROW_H;
	}
	if (q[0]) {
		tw_rect r = tw_r(0, ry, w, TW_ROW_H);
		if (tw_row(tw_id("web", 0), cr, r)) web();
		tw_pic_fit(cr, "ics-framework/ic_menu_search_holo_dark", tw_r(22, ry + 14, 36, 36));
		char t[320]; snprintf(t, sizeof t, "Search the web for \"%s\"", q);
		tw_text(cr, t, tw_r(76, ry, w - 96, TW_ROW_H), 18, 0x33b5e5, TW_MIDDLE);
	}
	tw_scroll_end(cr);
}
int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-search", "Search")) return 1;
	load_apps();
	if (argc > 1) { snprintf(q, sizeof q, "%s", argv[1]); search(); }
	tw_focus(tw_id("q", 0));
	tw_run(frame);
	return 0;
}
