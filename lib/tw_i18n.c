/* Languages for TouchWiz Next's own apps: a translation file per language, the whole layout mirrored for the
 * right-to-left ones (as Android 4.2+ does: the layout turns, text and pictures keep their own direction).
 *   /usr/local/share/goya/locale/<lang>.tsv : English text <TAB> translation, one per line, # = comment
 * The language: $TABWIZ_LANG (the session sets it from Settings > Language and input), else $LANGUAGE / $LANG.
 * An app whose content is pictures or a screen (camera, gallery, video, terminal, remote screen) is not mirrored. */
#define _GNU_SOURCE
#include "tw_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool tw__rtl;
static char lang[16];
static struct tr { char *en, *tr; } *TR; static int ntr;
static int cmp(const void *a, const void *b) { return strcmp(((const struct tr *)a)->en, ((const struct tr *)b)->en); }

const char *tw_lang(void) { return lang[0] ? lang : "en"; }
bool tw_rtl(void) { return tw__rtl; }

static void unescape(char *s) {   /* \n and \t in the file */
	char *o = s;
	for (char *p = s; *p; p++) { if (*p == '\\' && (p[1] == 'n' || p[1] == 't' || p[1] == '\\')) { p++; *o++ = *p == 'n' ? '\n' : *p == 't' ? '\t' : '\\'; } else *o++ = *p; }
	*o = 0;
}
void tw__i18n_init(const char *app_id) {
	const char *l = getenv("TABWIZ_LANG");
	if (!l || !*l) l = getenv("LANGUAGE");
	if (!l || !*l) l = getenv("LANG");
	if (!l) l = "en";
	snprintf(lang, sizeof lang, "%s", l);
	lang[strcspn(lang, "_.:@")] = 0;
	if (!lang[0] || !strcmp(lang, "C") || !strcmp(lang, "POSIX")) snprintf(lang, sizeof lang, "en");
	static const char *rtl_langs[] = { "ar", "he", "fa", "ur", "ckb", "ps", "yi", NULL };
	static const char *no_mirror[] = { "goya-camera", "goya-gallery", "goya-photoeditor", "goya-video", "goya-youtube", "goya-videohub",
		"goya-wallpaper", "goya-photopick", "goya-easter", "goya-gamehub", "goya-powercloud", "goya-terminal", "goya-livewall", NULL };
	bool r = false; for (int i = 0; rtl_langs[i]; i++) if (!strcmp(lang, rtl_langs[i])) r = true;
	for (int i = 0; r && no_mirror[i]; i++) if (app_id && !strcmp(app_id, no_mirror[i])) r = false;
	if (getenv("TABWIZ_NO_MIRROR")) r = false;
	tw__rtl = r;
	if (!strcmp(lang, "en")) return;
	char p[300]; snprintf(p, sizeof p, "/usr/local/share/goya/locale/%s.tsv", lang);
	FILE *f = fopen(p, "r"); if (!f) return;
	char line[2048];
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0] || line[0] == '#') continue;
		char *t = strchr(line, '\t'); if (!t || !t[1]) continue;
		*t = 0; unescape(line); unescape(t + 1);
		TR = realloc(TR, (ntr + 1) * sizeof *TR); TR[ntr].en = strdup(line); TR[ntr].tr = strdup(t + 1); ntr++;
	}
	fclose(f);
	qsort(TR, ntr, sizeof *TR, cmp);
}
const char *tw_tr(const char *s) {
	if (!ntr || !s || !*s) return s;
	struct tr k = { (char *)s, NULL }, *h = bsearch(&k, TR, ntr, sizeof *TR, cmp);
	return h ? h->tr : s;
}
/* the picture drawn at [x, x + w] keeps its own direction in a mirrored layout */
void tw_unflip(cairo_t *cr, double x, double w) { if (tw__rtl) { cairo_translate(cr, 2 * x + w, 0); cairo_scale(cr, -1, 1); } }
void tw_unflip_surface(cairo_t *cr, cairo_surface_t *s) {   /* before cairo_set_source_surface(cr, s, 0, 0) */
	if (tw__rtl && s) tw_unflip(cr, 0, cairo_image_surface_get_width(s));
}
