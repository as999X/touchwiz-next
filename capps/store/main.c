/* TabWizDE Samsung Apps (and S Suggest with --suggest) — the P3110 Samsung Apps look (white pages, the grey title bar,
 * orange section bands with "More", framed icons with stars, its splash) as a store for Debian packages.
 * Installing goes through /usr/local/sbin/goya-apt (sudo without a password, only that command); apt's status lines
 * fill the progress bar. Icons: the AppStream 64x64 icons apt downloads, else the icon theme, else Samsung Apps' own.
 *   goya-store [--suggest] [--search] [--pkg NAME] [--updates] */
#define _GNU_SOURCE
#include "tw.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SA "ics-samsungapps_tablet/"
typedef struct { const char *pkg, *name, *desc, *cat; bool heavy; } entry;
static const entry CAT[] = {
	{ "firefox-esr", "Firefox ESR", "Full web browser. Works best with the mobile mode set up for this tablet.", "Internet", true },
	{ "netsurf-gtk", "NetSurf", "Very small and fast web browser for simple sites.", "Internet", false },
	{ "dillo", "Dillo", "Tiny browser that opens pages almost instantly (no JavaScript).", "Internet", false },
	{ "transmission-gtk", "Transmission", "Simple BitTorrent client.", "Internet", false },
	{ "telegram-desktop", "Telegram", "Telegram messenger (newest version comes from backports).", "Communication", true },
	{ "pidgin", "Pidgin", "Chat with many networks (XMPP, IRC and more) in one app.", "Communication", false },
	{ "hexchat", "HexChat", "IRC chat client.", "Communication", false },
	{ "thunderbird", "Thunderbird", "E-mail, calendar and contacts.", "Communication", true },
	{ "vlc", "VLC", "Plays almost any video or audio file.", "Multimedia", true },
	{ "audacious", "Audacious", "Small music player with playlists.", "Multimedia", false },
	{ "ristretto", "Ristretto", "Fast picture viewer.", "Multimedia", false },
	{ "yt-dlp", "yt-dlp", "Downloads videos from YouTube and other sites.", "Multimedia", false },
	{ "abiword", "AbiWord", "Light word processor that opens .doc and .docx files.", "Office", false },
	{ "gnumeric", "Gnumeric", "Spreadsheets, light and fast.", "Office", false },
	{ "atril", "Atril", "Reader for PDF and other documents.", "Office", false },
	{ "mousepad", "Mousepad", "Simple text editor.", "Office", false },
	{ "xournalpp", "Xournal++", "Handwritten notes and PDF annotation with your finger.", "Office", false },
	{ "libreoffice-writer", "LibreOffice Writer", "Full office word processor (slow on this tablet).", "Office", true },
	{ "mtpaint", "mtPaint", "Simple painting program.", "Graphics", false },
	{ "tuxpaint", "Tux Paint", "Drawing program for children.", "Graphics", false },
	{ "gimp", "GIMP", "Advanced photo editor (heavy).", "Graphics", true },
	{ "krita", "Krita", "Digital painting with brushes and layers (heavy: small pictures on this tablet; Debian builds it for armhf).", "Graphics", true },
	{ "aisleriot", "AisleRiot", "Solitaire and other card games.", "Games", false },
	{ "gnome-mines", "Mines", "Classic minesweeper.", "Games", false },
	{ "gnome-sudoku", "Sudoku", "Sudoku puzzles.", "Games", false },
	{ "sgt-puzzles", "Puzzles", "Collection of 40 small logic puzzles.", "Games", false },
	{ "quadrapassel", "Quadrapassel", "Falling blocks game.", "Games", false },
	{ "supertux", "SuperTux", "Classic side-scrolling platform game.", "Games", true },
	{ "gnome-chess", "Chess", "Play chess against the computer.", "Games", false },
	{ "tuxmath", "Tux Math", "Math practice game for children.", "Education", false },
	{ "gcompris-qt", "GCompris", "Educational activities for children aged 2 to 10.", "Education", true },
	{ "stellarium", "Stellarium", "Planetarium: the night sky in real time (heavy).", "Education", true },
	{ "thunar", "Thunar", "File manager.", "Tools", false },
	{ "xfce4-taskmanager", "Task Manager", "See and stop running programs.", "Tools", false },
	{ "galculator", "Galculator", "Calculator with scientific mode.", "Tools", false },
	{ "xarchiver", "Xarchiver", "Open and create zip and other archives.", "Tools", false },
	{ "htop", "htop", "Interactive process viewer for the terminal.", "Tools", false },
	{ "blueman", "Bluetooth Manager", "Pair and manage Bluetooth devices.", "Tools", false },
	{ "gparted", "GParted", "Partition editor.", "Tools", false },
};
#define NCAT (int)(sizeof CAT / sizeof CAT[0])
static const char *CATS[] = { "Internet", "Communication", "Multimedia", "Office", "Graphics", "Games", "Education", "Tools" };
#define NCATS 8
static const entry *cat_entry(const char *pkg) { for (int i = 0; i < NCAT; i++) if (!strcmp(CAT[i].pkg, pkg)) return &CAT[i]; return NULL; }

static char cache_dir[PATH_MAX], icons_dir[PATH_MAX + 8], data_dir[PATH_MAX];
static bool suggest;

/* ------------------------------------------------------------------ package status (worker threads fill, main reads) */
typedef struct { char pkg[80]; char st; } pst;   /* st: i installed, a available, m missing */
static pst ST[4096]; static int nst; static pthread_mutex_t st_mx = PTHREAD_MUTEX_INITIALIZER;
static char status_of(const char *p) { char r = 0; pthread_mutex_lock(&st_mx); for (int i = 0; i < nst; i++) if (!strcmp(ST[i].pkg, p)) { r = ST[i].st; break; } pthread_mutex_unlock(&st_mx); return r; }
static void set_status(const char *p, char s) {
	pthread_mutex_lock(&st_mx); int i; for (i = 0; i < nst; i++) if (!strcmp(ST[i].pkg, p)) break;
	if (i == nst && nst < 4096) snprintf(ST[nst++].pkg, sizeof ST[0].pkg, "%s", p);
	if (i < 4096) ST[i].st = s;
	pthread_mutex_unlock(&st_mx);
}
static bool valid_pkg(const char *p) { if (!*p) return false; for (; *p; p++) if (!islower((unsigned char)*p) && !isdigit((unsigned char)*p) && !strchr("+.-", *p)) return false; return true; }
static void refresh_status(const char **pk, int n) {   /* worker thread */
	if (n <= 0) return;
	size_t cap = 64 + n * 82; char *list = malloc(cap); size_t o = 0; list[0] = 0;
	for (int i = 0; i < n; i++) if (valid_pkg(pk[i])) o += snprintf(list + o, cap - o, " %s", pk[i]);
	char *inst = tw_sh_out("dpkg-query -W -f='${Package}\\t${db:Status-Abbrev}\\n'%s 2>/dev/null", list);
	char *pol = tw_sh_out("LC_ALL=C apt-cache policy%s 2>/dev/null", list);
	for (int i = 0; i < n; i++) {
		char want[100]; snprintf(want, sizeof want, "%s\tii", pk[i]);
		bool in = false; if (inst) for (char *l = inst; l; l = strchr(l, '\n')) { if (*l == '\n') l++; if (!strncmp(l, want, strlen(want))) { in = true; break; } if (!*l) break; }
		char st = 'm';
		if (in) st = 'i';
		else if (pol) {
			char head[100]; snprintf(head, sizeof head, "\n%s:", pk[i]);
			char *h = !strncmp(pol, head + 1, strlen(head + 1)) ? pol : strstr(pol, head);
			if (h) { char *c = strstr(h, "Candidate:"); char *nx = strchr(h + 1, '\n'); while (nx && nx[1] == ' ') nx = strchr(nx + 1, '\n');
				if (c && (!nx || c < nx) && strncmp(c + 10, " (none)", 7)) st = 'a'; }
		}
		set_status(pk[i], st);
	}
	free(inst); free(pol); free(list);
}

/* ------------------------------------------------------------------ icons */
static void ensure_icons(void) {   /* worker: unpack apt's AppStream icons once per apt update */
	/* apt keeps them as *_dep11_icons-64x64.tar (unpacked) or .tar.gz / .tar.xz, as configured: the old pattern
	 * looked only for .tar.gz, so on the tablet most apps had no picture (netsurf, dillo...) */
	glob_t g; int r = glob("/var/lib/apt/lists/*dep11_icons-64x64.tar*", 0, NULL, &g);
	r = glob("/var/lib/apt/lists/*dep11_icons-128x128.tar*", r ? 0 : GLOB_APPEND, NULL, &g) && r;
	if (r) { globfree(&g); r = glob("/var/lib/apt/lists/*Icons-64x64.tar*", 0, NULL, &g); }
	if (r) { globfree(&g); return; }
	time_t newest = 0; for (size_t i = 0; i < g.gl_pathc; i++) { struct stat s; if (!stat(g.gl_pathv[i], &s) && s.st_mtime > newest) newest = s.st_mtime; }
	char stamp[PATH_MAX + 16]; snprintf(stamp, sizeof stamp, "%s/icons2.stamp", cache_dir); struct stat s;
	if (!stat(stamp, &s) && s.st_mtime >= newest) { globfree(&g); return; }
	char *q = tw_shq(icons_dir); free(tw_sh_out("mkdir -p %s", q));
	/* 128x128 first, then 64x64 over it: the 64 pictures win where both exist (the size the list draws) */
	for (int pass = 0; pass < 2; pass++)
		for (size_t i = 0; i < g.gl_pathc; i++) {
			bool big = strstr(g.gl_pathv[i], "128x128") != NULL; if (big != (pass == 0)) continue;
			char *t = tw_shq(g.gl_pathv[i]);
			free(tw_sh_out("tar -xf %s -C %s --wildcards '*.png' --transform 's#.*/##' 2>/dev/null", t, q)); free(t);
		}
	free(q); globfree(&g);
	FILE *f = fopen(stamp, "w"); if (f) fclose(f);
	struct timespec ts[2] = { { newest, 0 }, { newest, 0 } }; utimensat(AT_FDCWD, stamp, ts, 0);
}
/* package -> its AppStream icon: the cached picture's file name and the theme ("stock") name (build_apps writes
 * <cache>/icons.tsv); read once by the icon workers */
static pthread_mutex_t imap_mx = PTHREAD_MUTEX_INITIALIZER;
static char (*imap)[3][96]; static int nimap; static bool imap_read;
static void imap_load(void) {
	pthread_mutex_lock(&imap_mx);
	if (!imap_read) {
		imap_read = true;
		char path[PATH_MAX + 16]; snprintf(path, sizeof path, "%s/icons.tsv", cache_dir);
		FILE *f = fopen(path, "r"); char l[400];
		while (f && fgets(l, sizeof l, f)) {
			l[strcspn(l, "\n")] = 0; char *a = l, *b = strchr(a, '\t'); if (!b) continue; *b++ = 0; char *c = strchr(b, '\t'); if (c) *c++ = 0;
			imap = realloc(imap, (nimap + 1) * sizeof *imap);
			snprintf(imap[nimap][0], 96, "%s", a); snprintf(imap[nimap][1], 96, "%s", b); snprintf(imap[nimap][2], 96, "%s", c ? c : ""); nimap++;
		}
		if (f) fclose(f);
	}
	pthread_mutex_unlock(&imap_mx);
}
static char *theme_icon(const char *name) {   /* worker: an installed theme picture by name */
	if (!name || !name[0]) return NULL;
	char p[PATH_MAX + 200];
	if (name[0] == '/') return access(name, R_OK) ? NULL : strdup(name);
	const char *dirs[] = { "/usr/share/icons/hicolor/64x64/apps", "/usr/share/icons/hicolor/48x48/apps", "/usr/share/icons/hicolor/128x128/apps",
		"/usr/share/icons/hicolor/256x256/apps", "/usr/share/icons/hicolor/scalable/apps", "/usr/share/icons/Adwaita/scalable/apps",
		"/usr/share/icons/hicolor/32x32/apps", "/usr/share/pixmaps" };
	const char *ext[] = { ".png", ".svg", ".xpm" };
	for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) for (int e = 0; e < 3; e++) {
		snprintf(p, sizeof p, "%s/%s%s", dirs[i], name, ext[e]); if (!access(p, R_OK)) return strdup(p);
	}
	return NULL;
}
typedef struct { char pkg[80]; int size; cairo_surface_t *s; int state; } icon;
static icon IC[256]; static int nic, ic_busy;
static char *icon_path(const char *pkg) {   /* worker */
	char p[PATH_MAX + 200];
	snprintf(p, sizeof p, "/usr/local/share/goya/touchwiz/app-icons/%s.png", pkg); if (!access(p, R_OK)) return strdup(p);
	imap_load();
	for (int i = 0; i < nimap; i++) if (!strcmp(imap[i][0], pkg)) {
		if (imap[i][1][0]) { snprintf(p, sizeof p, "%s/%s", icons_dir, imap[i][1]); if (!access(p, R_OK)) return strdup(p); }
		char *t = theme_icon(imap[i][2]); if (t) return t;
	}
	snprintf(p, sizeof p, "%s/%s_*.png", icons_dir, pkg);
	glob_t g; if (!glob(p, 0, NULL, &g) && g.gl_pathc) { char *r = strdup(g.gl_pathv[0]); globfree(&g); return r; }
	globfree(&g);
	char base[80]; snprintf(base, sizeof base, "%s", pkg); char *d = strchr(base, '-');
	for (int k = 0; k < 2; k++) {
		char *t = theme_icon(base); if (t) return t;
		if (!d) break;
		*d = 0;
	}
	return NULL;
}
typedef struct { int i; char pkg[80]; int size; cairo_surface_t *s; } ijob;
static void icon_work(void *d) { ijob *j = d; char *p = icon_path(j->pkg); if (p) { j->s = tw_load(p, j->size, j->size); free(p); } }
static void icon_done(void *d) { ijob *j = d; ic_busy--; IC[j->i].s = j->s; IC[j->i].state = j->s ? 2 : 3; free(j); tw_redraw(); }
static void draw_icon(cairo_t *cr, const char *pkg, tw_rect r) {
	int sz = r.w > 72 ? 96 : 64, i;
	for (i = 0; i < nic; i++) if (IC[i].size == sz && !strcmp(IC[i].pkg, pkg)) break;
	if (i == nic) {
		if (nic == 256) { for (int k = 0; k < 64; k++) if (IC[k].s) cairo_surface_destroy(IC[k].s); memmove(IC, IC + 64, 192 * sizeof *IC); nic = 192; i = nic; }
		snprintf(IC[i].pkg, sizeof IC[i].pkg, "%s", pkg); IC[i].size = sz; IC[i].s = NULL; IC[i].state = 0; nic++;
	}
	if (!IC[i].state && ic_busy < 3) { IC[i].state = 1; ic_busy++; ijob *j = calloc(1, sizeof *j); j->i = i; j->size = sz; snprintf(j->pkg, sizeof j->pkg, "%s", pkg); tw_thread(icon_work, icon_done, j); }
	if (IC[i].s) {
		double w = cairo_image_surface_get_width(IC[i].s), h = cairo_image_surface_get_height(IC[i].s), k = fmin(r.w / w, r.h / h);
		cairo_save(cr); cairo_translate(cr, r.x + (r.w - w * k) / 2, r.y + (r.h - h * k) / 2); cairo_scale(cr, k, k);
		tw_unflip_surface(cr, IC[i].s); cairo_set_source_surface(cr, IC[i].s, 0, 0); cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
	} else tw_pic_fit(cr, SA "samsung_apps_default_00", r);
}

/* ------------------------------------------------------------------ lists of packages */
typedef struct { char *pkg, *name, *desc; bool heavy; } row;
typedef struct { row *r; int n, cap; } rows;
static void rows_add(rows *l, const char *p, const char *n, const char *d, bool h) {
	if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 64; l->r = realloc(l->r, l->cap * sizeof *l->r); }
	l->r[l->n++] = (row){ strdup(p), strdup(n ? n : p), strdup(d ? d : ""), h };
}
static void rows_free(rows *l) { for (int i = 0; i < l->n; i++) { free(l->r[i].pkg); free(l->r[i].name); free(l->r[i].desc); } free(l->r); memset(l, 0, sizeof *l); }
static bool dev_pkg(const char *p) {
	static const char *pre[] = { "lib", "python3-", "golang-", "ruby-", "node-", "r-cran", "haskell", "librust-" }, *suf[] = { "-dev", "-dbg", "-doc", "-data", "-common" };
	for (int i = 0; i < 8; i++) if (!strncmp(p, pre[i], strlen(pre[i]))) return true;
	size_t n = strlen(p); for (int i = 0; i < 5; i++) { size_t k = strlen(suf[i]); if (n > k && !strcmp(p + n - k, suf[i])) return true; }
	return false;
}

/* ------------------------------------------------------------------ the index of every package (cached until apt update) */
static const char *SECNAME[][2] = { { "games", "Games" }, { "graphics", "Graphics" }, { "sound", "Sound" }, { "video", "Video" }, { "net", "Network" }, { "web", "Web" },
	{ "mail", "E-mail" }, { "news", "News" }, { "comm", "Communication" }, { "editors", "Editors" }, { "text", "Text processing" }, { "tex", "TeX" },
	{ "utils", "Utilities" }, { "admin", "System administration" }, { "x11", "X Window System" }, { "gnome", "GNOME" }, { "kde", "KDE" }, { "xfce", "Xfce" },
	{ "science", "Science" }, { "math", "Mathematics" }, { "education", "Education" }, { "electronics", "Electronics" }, { "hamradio", "Ham radio" },
	{ "fonts", "Fonts" }, { "localization", "Localization" }, { "misc", "Miscellaneous" }, { "database", "Databases" }, { "shells", "Shells" },
	{ "devel", "Development" }, { "libs", "Libraries" }, { "libdevel", "Library development" }, { "oldlibs", "Old libraries" }, { "doc", "Documentation" },
	{ "debug", "Debug symbols" }, { "kernel", "Kernel" }, { "vcs", "Version control" }, { "perl", "Perl" }, { "python", "Python" }, { "ruby", "Ruby" },
	{ "java", "Java" }, { "javascript", "JavaScript" }, { "golang", "Go" }, { "rust", "Rust" }, { "haskell", "Haskell" }, { "ocaml", "OCaml" }, { "php", "PHP" },
	{ "lisp", "Lisp" }, { "introspection", "GObject introspection" }, { "metapackages", "Metapackages" }, { "interpreters", "Interpreters" },
	{ "httpd", "Web servers" }, { "embedded", "Embedded" }, { "otherosfs", "Other systems" }, { "firmware", "Firmware" }, { "tasks", "Tasks" } };
static const char *sec_name(const char *s) { for (size_t i = 0; i < sizeof SECNAME / sizeof SECNAME[0]; i++) if (!strcmp(SECNAME[i][0], s)) return SECNAME[i][1]; return s; }
static bool dev_sec(const char *s) {
	static const char *d[] = { "devel", "libs", "libdevel", "oldlibs", "doc", "debug", "perl", "python", "ruby", "java", "javascript", "golang", "rust", "haskell",
		"ocaml", "php", "lisp", "introspection", "interpreters", "vcs", "kernel", "metapackages", "tasks", "gnu-r", "zope", "cli-mono" };
	for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) if (!strcmp(d[i], s)) return true;
	return false;
}
/* <cache>/index.tsv: section \t package \t summary, sorted; the first line is a stamp of the apt lists */
static bool build_index(char *path, size_t n) {   /* worker */
	snprintf(path, n, "%s/index.tsv", cache_dir);
	glob_t g; if (glob("/var/lib/apt/lists/*_Packages", 0, NULL, &g)) { globfree(&g); return false; }
	double stamp = 0; for (size_t i = 0; i < g.gl_pathc; i++) { struct stat s; if (!stat(g.gl_pathv[i], &s)) stamp += s.st_mtime; }
	char want[64]; snprintf(want, sizeof want, "#%.0f\n", stamp);
	FILE *f = fopen(path, "r"); char first[64] = "";
	if (f) { if (!fgets(first, sizeof first, f)) first[0] = 0; fclose(f); }
	char itsv[PATH_MAX + 16]; snprintf(itsv, sizeof itsv, "%s/icons.tsv", cache_dir);
	if (!strcmp(first, want) && !access(itsv, R_OK)) { globfree(&g); return true; }
	char tmp[PATH_MAX + 16]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
	FILE *o = fopen(tmp, "w"); if (!o) { globfree(&g); return false; }
	char ipath[PATH_MAX + 16]; snprintf(ipath, sizeof ipath, "%s/icons.tsv", cache_dir);
	FILE *io = fopen(ipath, "w");
	for (size_t i = 0; i < g.gl_pathc; i++) {
		FILE *in = fopen(g.gl_pathv[i], "r"); if (!in) continue;
		char l[4096], pkg[128] = "", sec[64] = "", desc[512] = "";
		while (fgets(l, sizeof l, in)) {
			if (!strncmp(l, "Package: ", 9)) { sscanf(l + 9, "%127s", pkg); sec[0] = desc[0] = 0; }
			else if (!strncmp(l, "Section: ", 9)) { char *s = l + 9, *sl = strrchr(s, '/'); if (sl) s = sl + 1; s[strcspn(s, "\n")] = 0; snprintf(sec, sizeof sec, "%s", s); }
			else if (!strncmp(l, "Description: ", 13)) { char *s = l + 13; s[strcspn(s, "\n")] = 0; for (char *c = s; *c; c++) if (*c == '\t') *c = ' '; snprintf(desc, sizeof desc, "%s", s); }
			else if (l[0] == '\n' && pkg[0]) { fprintf(o, "%s\t%s\t%s\n", sec[0] ? sec : "misc", pkg, desc); pkg[0] = 0; }
		}
		if (pkg[0]) fprintf(o, "%s\t%s\t%s\n", sec[0] ? sec : "misc", pkg, desc);
		fclose(in);
	}
	fclose(o); globfree(&g);
	if (io) fclose(io);
	pthread_mutex_lock(&imap_mx); imap_read = false; free(imap); imap = NULL; nimap = 0; pthread_mutex_unlock(&imap_mx);
	char *a = tw_shq(tmp), *b = tw_shq(path);
	free(tw_sh_out("{ printf '%%s\\n' '#%.0f'; LC_ALL=C sort -u -t \"$(printf '\\t')\" -k1,1 -k2,2 %s; } > %s.s && mv %s.s %s; rm -f %s", stamp, a, b, b, b, a));
	free(a); free(b);
	return true;
}

/* ------------------------------------------------------------------ every app with a window, by category (AppStream)
 * The categories used to list only the ~40 apps written above. Debian's AppStream data (apt downloads it with the
 * package lists: *_dep11_Components-armhf.yml.gz) names every desktop application with its categories: the
 * category pages now show the chosen apps first, then every other app of that category.
 * <cache>/apps.tsv: category \t name \t package \t summary, sorted; the first line is a stamp of the files */
static int as_cat(const char *c) {   /* an AppStream category -> CATS[]; -1 = not one of ours */
	static const char *m[][2] = { { "Game", "Games" }, { "Chat", "Communication" }, { "InstantMessaging", "Communication" }, { "Email", "Communication" },
		{ "IRCClient", "Communication" }, { "Telephony", "Communication" }, { "VideoConference", "Communication" }, { "ContactManagement", "Communication" },
		{ "WebBrowser", "Internet" }, { "FileTransfer", "Internet" }, { "P2P", "Internet" }, { "News", "Internet" }, { "Network", "Internet" },
		{ "AudioVideo", "Multimedia" }, { "Audio", "Multimedia" }, { "Video", "Multimedia" }, { "Player", "Multimedia" }, { "Music", "Multimedia" },
		{ "Office", "Office" }, { "WordProcessor", "Office" }, { "Spreadsheet", "Office" }, { "Presentation", "Office" }, { "TextEditor", "Office" },
		{ "Graphics", "Graphics" }, { "Photography", "Graphics" }, { "Education", "Education" }, { "Science", "Education" }, { "Math", "Education" },
		{ "Utility", "Tools" }, { "System", "Tools" }, { "Settings", "Tools" }, { "FileManager", "Tools" }, { "Development", "Tools" } };
	for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcmp(m[i][0], c)) for (int k = 0; k < NCATS; k++) if (!strcmp(CATS[k], m[i][1])) return k;
	return -1;
}
static void yval(char *dst, size_t n, const char *v) {   /* a YAML scalar: 'quoted', "quoted" or plain */
	while (*v == ' ') v++;
	size_t l = strcspn(v, "\n"); char q = *v;
	if ((q == '\'' || q == '"') && l >= 2 && v[l - 1] == q) { v++; l -= 2; }
	if (l >= n) l = n - 1;
	size_t o = 0; for (size_t i = 0; i < l; i++) { char c = v[i]; if (c == '\t') c = ' '; if (q == '\'' && c == '\'' && v[i + 1] == '\'') i++; dst[o++] = c; }
	dst[o] = 0;
}
static bool build_apps(char *path, size_t n) {   /* worker */
	snprintf(path, n, "%s/apps.tsv", cache_dir);
	glob_t g; if (glob("/var/lib/apt/lists/*_dep11_Components-*.yml*", 0, NULL, &g)) { globfree(&g); return false; }
	double stamp = 0; for (size_t i = 0; i < g.gl_pathc; i++) { struct stat st; if (!stat(g.gl_pathv[i], &st)) stamp += st.st_mtime + st.st_size; }
	char want[64]; snprintf(want, sizeof want, "#%.0f\n", stamp);
	FILE *f = fopen(path, "r"); char first[64] = "";
	if (f) { if (!fgets(first, sizeof first, f)) first[0] = 0; fclose(f); }
	char itsv[PATH_MAX + 16]; snprintf(itsv, sizeof itsv, "%s/icons.tsv", cache_dir);
	if (!strcmp(first, want) && !access(itsv, R_OK)) { globfree(&g); return true; }
	char tmp[PATH_MAX + 16]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
	FILE *o = fopen(tmp, "w"); if (!o) { globfree(&g); return false; }
	char ipath[PATH_MAX + 16]; snprintf(ipath, sizeof ipath, "%s/icons.tsv", cache_dir);
	FILE *io = fopen(ipath, "w");
	for (size_t i = 0; i < g.gl_pathc; i++) {
		char *q = tw_shq(g.gl_pathv[i]), *c = tw_strdup_printf("zcat -f %s 2>/dev/null", q); free(q);
		FILE *in = popen(c, "r"); free(c); if (!in) continue;
		char l[2048], type[64] = "", pkg[128] = "", name[200] = "", sum[400] = ""; int cat = -1; char key[32] = "", sub[32] = "";
		char icached[96] = "", istock[96] = "";
		#define FLUSH() do { if (!strcmp(type, "desktop-application") && pkg[0] && cat >= 0 && !dev_pkg(pkg)) fprintf(o, "%s\t%s\t%s\t%s\n", CATS[cat], name[0] ? name : pkg, pkg, sum); \
			if (io && pkg[0] && (icached[0] || istock[0])) fprintf(io, "%s\t%s\t%s\n", pkg, icached, istock); \
			type[0] = pkg[0] = name[0] = sum[0] = icached[0] = istock[0] = 0; cat = -1; key[0] = sub[0] = 0; } while (0)
		while (fgets(l, sizeof l, in)) {
			if (!strncmp(l, "---", 3)) { FLUSH(); continue; }
			if (l[0] != ' ' && l[0] != '-' && l[0] != '\n') {   /* a top-level key */
				char *colon = strchr(l, ':'); if (!colon) continue;
				size_t kl = colon - l; if (kl >= sizeof key) kl = sizeof key - 1; memcpy(key, l, kl); key[kl] = 0;
				if (!strcmp(key, "Type")) yval(type, sizeof type, colon + 1);
				else if (!strcmp(key, "Package")) yval(pkg, sizeof pkg, colon + 1);
				continue;
			}
			char *t = l; while (*t == ' ') t++;
			if (!strcmp(key, "Icon")) {   /* Icon:\n  cached:\n  - name: x_y.png\n    width: 64 / stock: y / cached: x_y.png */
				if (!strncmp(t, "cached:", 7)) { snprintf(sub, sizeof sub, "cached"); char v[96]; yval(v, sizeof v, t + 7); if (v[0] && !icached[0]) snprintf(icached, sizeof icached, "%s", v); }
				else if (!strncmp(t, "stock:", 6)) { snprintf(sub, sizeof sub, "stock"); if (!istock[0]) yval(istock, sizeof istock, t + 6); }
				else if (!strncmp(t, "remote:", 7) || !strncmp(t, "local:", 6)) snprintf(sub, sizeof sub, "other");
				else if (!strcmp(sub, "cached") && !strncmp(t, "- name:", 7) && !icached[0]) yval(icached, sizeof icached, t + 7);
				continue;
			}
			if (!strcmp(key, "Name") && !name[0] && !strncmp(t, "C:", 2)) yval(name, sizeof name, t + 2);
			else if (!strcmp(key, "Summary") && !sum[0] && !strncmp(t, "C:", 2)) yval(sum, sizeof sum, t + 2);
			else if (!strcmp(key, "Categories") && t[0] == '-') {
				char cn[64]; yval(cn, sizeof cn, t + 1); int k = as_cat(cn);
				/* the first one of ours, but a game stays a game and a chat app stays Communication */
				if (k >= 0 && (cat < 0 || !strcmp(CATS[k], "Games") || (!strcmp(CATS[k], "Communication") && strcmp(CATS[cat], "Games")))) cat = k;
			}
		}
		FLUSH();
		#undef FLUSH
		pclose(in);
	}
	fclose(o); globfree(&g);
	if (io) fclose(io);
	pthread_mutex_lock(&imap_mx); imap_read = false; free(imap); imap = NULL; nimap = 0; pthread_mutex_unlock(&imap_mx);
	char *a = tw_shq(tmp), *b = tw_shq(path);
	free(tw_sh_out("{ printf '%%s\\n' '#%.0f'; LC_ALL=C sort -f -u -t \"$(printf '\\t')\" -k1,1 -k3,3 %s | sort -f -t \"$(printf '\\t')\" -k1,1 -k2,2; } > %s.s && mv %s.s %s; rm -f %s", stamp, a, b, b, b, a));
	free(a); free(b);
	return true;
}

/* ------------------------------------------------------------------ pages */
enum { PG_SPLASH, PG_FEAT, PG_CATS, PG_CAT, PG_ALL, PG_SEC, PG_MINE, PG_UPD, PG_SEARCH, PG_DETAIL };
typedef struct {
	int kind; char title[200], arg[128]; rows r; int page, pages; bool loading; char msg[300];
	/* sections (ALL) */
	char (*secs)[64]; int *counts, nsec;
	/* detail */
	char version[80], meta[200]; char *longdesc; bool has_desktop;
	/* updates */
	char *ups; int nups;
} page;
static page S[10]; static int ns;
static page *top(void) { return ns ? &S[ns - 1] : NULL; }
static void page_free(page *p) { rows_free(&p->r); free(p->secs); free(p->counts); free(p->longdesc); free(p->ups); memset(p, 0, sizeof *p); }
static page *push(int kind, const char *title, bool reset) {
	if (reset) while (ns) page_free(&S[--ns]);
	if (ns == 10) { page_free(&S[1]); memmove(&S[1], &S[2], 8 * sizeof *S); ns--; }
	page *p = &S[ns++]; memset(p, 0, sizeof *p); p->kind = kind; snprintf(p->title, sizeof p->title, "%s", title ? title : "");
	tw_scroll_to(tw_id("body", ns), 0); tw_redraw(); return p;
}
static void pop(void) { if (ns > 1) { page_free(&S[--ns]); tw_redraw(); } }

/* jobs: the result goes to its page if that page is still the same */
typedef struct { int depth, kind; unsigned g; char arg[300]; int page; page res; char **list; int nlist; } job;
static unsigned jgen;
static void job_work(void *d) {
	job *j = d; page *p = &j->res;
	switch (j->kind) {
	case PG_SPLASH: {
		ensure_icons();
		const char *pk[NCAT]; for (int i = 0; i < NCAT; i++) pk[i] = CAT[i].pkg;
		refresh_status(pk, NCAT); break; }
	case PG_ALL: {
		char path[PATH_MAX + 16]; if (!build_index(path, sizeof path)) { snprintf(p->msg, sizeof p->msg, "No package lists. Open Updates once to download them."); break; }
		FILE *f = fopen(path, "r"); char l[1024], last[64] = ""; if (!f) break;
		while (fgets(l, sizeof l, f)) {
			if (l[0] == '#') continue;
			char *t = strchr(l, '\t'); if (!t) continue; *t = 0;
			if (strcmp(l, last)) { p->secs = realloc(p->secs, (p->nsec + 1) * 64); p->counts = realloc(p->counts, (p->nsec + 1) * sizeof(int)); snprintf(p->secs[p->nsec], 64, "%s", l); p->counts[p->nsec++] = 0; snprintf(last, sizeof last, "%s", l); }
			p->counts[p->nsec - 1]++;
		}
		fclose(f);
		/* everyday sections first, the developer ones after */
		for (int a = 1; a < p->nsec; a++) for (int b = a; b > 0; b--) {
			bool da = dev_sec(p->secs[b - 1]), db = dev_sec(p->secs[b]);
			if (da > db || (da == db && strcasecmp(sec_name(p->secs[b - 1]), sec_name(p->secs[b])) > 0)) {
				char t[64]; memcpy(t, p->secs[b], 64); memcpy(p->secs[b], p->secs[b - 1], 64); memcpy(p->secs[b - 1], t, 64);
				int c = p->counts[b]; p->counts[b] = p->counts[b - 1]; p->counts[b - 1] = c;
			} else break;
		}
		break; }
	case PG_CAT: {
		/* the chosen apps of the category first, then every other app AppStream puts in it; 50 per page */
		int per = 50, k = 0;
		#define ADD(PK, NM, DS, HV) do { if (k >= j->page * per && k < (j->page + 1) * per) rows_add(&p->r, PK, NM, DS, HV); k++; } while (0)
		for (int i = 0; i < NCAT; i++) if (!strcmp(CAT[i].cat, j->arg)) ADD(CAT[i].pkg, CAT[i].name, CAT[i].desc, CAT[i].heavy);
		char path[PATH_MAX + 16];
		if (build_apps(path, sizeof path)) {
			FILE *f = fopen(path, "r"); char l[1024]; size_t sl = strlen(j->arg);
			while (f && fgets(l, sizeof l, f)) {
				if (l[0] == '#' || strncmp(l, j->arg, sl) || l[sl] != '\t') continue;
				char *nm = l + sl + 1, *t1 = strchr(nm, '\t'); if (!t1) continue; *t1 = 0;
				char *pk = t1 + 1, *t2 = strchr(pk, '\t'); if (!t2) continue; *t2 = 0;
				char *ds = t2 + 1; ds[strcspn(ds, "\n")] = 0;
				if (cat_entry(pk)) continue;
				ADD(pk, nm, ds, false);
			}
			if (f) fclose(f);
		} else snprintf(p->msg, sizeof p->msg, "Only the chosen apps: the full list needs the AppStream data (apt update with the appstream package).");
		#undef ADD
		p->pages = (k + per - 1) / per; p->page = j->page;
		const char *pk[50]; for (int i = 0; i < p->r.n && i < 50; i++) pk[i] = p->r.r[i].pkg; refresh_status(pk, p->r.n < 50 ? p->r.n : 50);
		break; }
	case PG_SEC: {
		char path[PATH_MAX + 16]; snprintf(path, sizeof path, "%s/index.tsv", cache_dir);
		FILE *f = fopen(path, "r"); char l[1024]; int k = 0, per = 50; if (!f) break;
		size_t sl = strlen(j->arg);
		while (fgets(l, sizeof l, f)) {
			if (strncmp(l, j->arg, sl) || l[sl] != '\t') continue;
			if (k >= j->page * per && k < (j->page + 1) * per) {
				char *pk = l + sl + 1, *t = strchr(pk, '\t'); if (!t) continue; *t = 0; char *d = t + 1; d[strcspn(d, "\n")] = 0;
				rows_add(&p->r, pk, pk, d, false);
			}
			k++;
		}
		fclose(f); p->pages = (k + per - 1) / per; p->page = j->page;
		const char *pk[50]; for (int i = 0; i < p->r.n; i++) pk[i] = p->r.r[i].pkg; refresh_status(pk, p->r.n);
		break; }
	case PG_MINE: {
		char path[PATH_MAX + 32]; snprintf(path, sizeof path, "%s/store-packages", data_dir);
		size_t n; char *t = tw_read_file(path, &n); const char *pk[512]; int np = 0;
		for (char *s = t ? strtok(t, " \n") : NULL; s && np < 512; s = strtok(NULL, " \n")) pk[np++] = s;
		refresh_status(pk, np);
		for (int i = 0; i < np; i++) {
			if (status_of(pk[i]) != 'i') continue;
			const entry *e = cat_entry(pk[i]);
			if (e) rows_add(&p->r, e->pkg, e->name, e->desc, e->heavy);
			else { char *s = tw_sh_out("apt-cache show --no-all-versions %s 2>/dev/null | sed -n 's/^Description\\(-en\\)\\?: //p' | head -1", pk[i]); if (s) s[strcspn(s, "\n")] = 0; rows_add(&p->r, pk[i], pk[i], s ? s : "", false); free(s); }
		}
		free(t); break; }
	case PG_UPD: {
		free(tw_sh_out("sudo -n /usr/local/sbin/goya-apt update >/dev/null 2>&1"));
		p->ups = tw_sh_out("LC_ALL=C apt list --upgradable 2>/dev/null | grep / | cut -d/ -f1");
		if (p->ups) for (char *c = p->ups; *c; c++) if (*c == '\n') p->nups++;
		break; }
	case PG_SEARCH: {
		char *q = tw_shq(j->arg);
		char *out = tw_sh_out("LC_ALL=C apt-cache search -- %s 2>/dev/null | head -2000", q); free(q);
		typedef struct { int score; char *p, *d; } hit; hit *H = NULL; int nh = 0;
		for (char *l = out ? strtok(out, "\n") : NULL; l; l = strtok(NULL, "\n")) {
			char *sep = strstr(l, " - "); if (!sep) continue; *sep = 0;
			if (dev_pkg(l)) continue;
			char g[PATH_MAX + 100]; snprintf(g, sizeof g, "%s/%s_*.png", icons_dir, l); glob_t gl; bool gui = !glob(g, 0, NULL, &gl) && gl.gl_pathc; globfree(&gl);
			H = realloc(H, (nh + 1) * sizeof *H); H[nh++] = (hit){ (strcasestr(l, j->arg) ? 0 : 2000) + (gui ? 0 : 1000) + (int)strlen(l), l, sep + 3 };
		}
		for (int a = 1; a < nh; a++) for (int b = a; b > 0 && H[b].score < H[b - 1].score; b--) { hit t = H[b]; H[b] = H[b - 1]; H[b - 1] = t; }
		for (int i = 0; i < nh && i < 80; i++) { const entry *e = cat_entry(H[i].p); rows_add(&p->r, H[i].p, e ? e->name : H[i].p, H[i].d, e && e->heavy); }
		free(H); free(out);
		const char *pk[80]; for (int i = 0; i < p->r.n; i++) pk[i] = p->r.r[i].pkg; refresh_status(pk, p->r.n);
		break; }
	case PG_DETAIL: {
		const char *pk[1] = { j->arg }; refresh_status(pk, 1);
		char *q = tw_shq(j->arg);
		char *out = tw_sh_out("LC_ALL=C apt-cache show --no-all-versions %s 2>/dev/null", q);
		char *dl = tw_sh_out("dpkg -L %s 2>/dev/null | grep -c '^/usr/share/applications/[^/]*\\.desktop$'", q); free(q);
		p->has_desktop = dl && atoi(dl) > 0; free(dl);
		char ver[80] = "", sum[300] = ""; long size = 0; char *lg = NULL; size_t ll = 0; FILE *m = open_memstream(&lg, &ll); bool indesc = false;
		for (char *l = out ? strtok(out, "\n") : NULL; l; l = strtok(NULL, "\n")) {
			if (indesc && l[0] == ' ') { if (!strcmp(l, " .")) fputs("\n\n", m); else fprintf(m, "%s ", l + 1); continue; }   /* Debian folds the text: join it again */
			indesc = false;
			if (!strncmp(l, "Version: ", 9)) snprintf(ver, sizeof ver, "%s", l + 9);
			else if (!strncmp(l, "Installed-Size: ", 16)) size = atol(l + 16);
			else if (!strncmp(l, "Description: ", 13) || !strncmp(l, "Description-en: ", 16)) { snprintf(sum, sizeof sum, "%s", strchr(l, ':') + 2); indesc = true; }
		}
		fclose(m); free(out);
		snprintf(p->meta, sizeof p->meta, "%s  -  version %s  -  %.1f MB installed", j->arg, ver[0] ? ver : "?", size / 1024.0);
		const entry *e = cat_entry(j->arg);
		p->longdesc = tw_strdup_printf("%s%s%s\n\n%s", e ? e->desc : "", e ? "\n\n" : "", sum, lg ? lg : ""); free(lg);
		break; }
	}
}
static void featured_open(void);
static void job_done(void *d) {
	job *j = d;
	if (j->kind == PG_SPLASH) { featured_open(); free(j); tw_redraw(); return; }
	if (j->depth < ns && S[j->depth].loading && j->g == jgen) {
		page *p = &S[j->depth]; char title[200]; int kind = p->kind; char arg[128]; snprintf(title, sizeof title, "%s", p->title); snprintf(arg, sizeof arg, "%s", p->arg);
		page_free(p); *p = j->res; p->kind = kind; snprintf(p->title, sizeof p->title, "%s", title); snprintf(p->arg, sizeof p->arg, "%s", arg); p->loading = false;
	} else page_free(&j->res);
	free(j); tw_redraw();
}
static void run_job(page *p, int kind, const char *arg, int pg) {
	/* arg may be p->arg itself (reloading the same page): copied first, snprintf onto itself is undefined */
	char a[sizeof p->arg]; snprintf(a, sizeof a, "%s", arg ? arg : "");
	p->loading = true; memcpy(p->arg, a, sizeof a);
	job *j = calloc(1, sizeof *j); j->depth = (int)(p - S); j->kind = kind; j->g = ++jgen; snprintf(j->arg, sizeof j->arg, "%s", a); j->page = pg;
	tw_thread(job_work, job_done, j);
}
static void open_detail(const char *pkg) { const entry *e = cat_entry(pkg); page *p = push(PG_DETAIL, e ? e->name : pkg, false); run_job(p, PG_DETAIL, pkg, 0); }
static void open_category(const char *c) { page *p = push(PG_CAT, c, false); run_job(p, PG_CAT, c, 0); }
static void featured_open(void) { push(suggest ? PG_FEAT : PG_FEAT, suggest ? "S Suggest" : "Samsung Apps", true); }

/* ------------------------------------------------------------------ installing (goya-apt) */
static void redraw_cb(void *u) { (void)u; tw_redraw(); }
static struct { bool on; char pkg[80], what[16], text[160], err[700]; double frac; int rc; } A;
static void apt_work(void *d) {
	char *q = tw_shq(A.pkg), *cmd = tw_strdup_printf("sudo -n /usr/local/sbin/goya-apt %s %s 2>/tmp/goya-store-err.$$; echo \"rc=$?\"; cat /tmp/goya-store-err.$$ | tail -c 600 | sed 's/^/err:/'; rm -f /tmp/goya-store-err.$$", A.what, q);
	free(q);
	FILE *p = popen(cmd, "r"); free(cmd); A.rc = 1; A.err[0] = 0;
	char l[600];
	while (p && fgets(l, sizeof l, p)) {
		char kind[16]; double pc; char rest[400];
		if (sscanf(l, "%15[a-z]:%*[^:]:%lf:%399[^\n]", kind, &pc, rest) == 3 && (!strcmp(kind, "dlstatus") || !strcmp(kind, "pmstatus"))) {
			A.frac = fmin(1, pc / 100); snprintf(A.text, sizeof A.text, "%s: %s", kind[0] == 'd' ? "Downloading" : "Installing", rest); tw_post(redraw_cb, NULL);
		} else if (!strncmp(l, "rc=", 3)) A.rc = atoi(l + 3);
		else if (!strncmp(l, "err:", 4)) strncat(A.err, l + 4, sizeof A.err - strlen(A.err) - 1);
	}
	if (p) pclose(p);
	if (A.rc && strstr(A.err, "password is required")) snprintf(A.err, sizeof A.err, "The store helper is not set up (sudoers). Run the installer again.");
	if (!A.rc) {
		const char *pk[1] = { A.pkg }; refresh_status(pk, 1);
		/* remember what the store installed (My apps; the app list marks them) */
		bool add = !strcmp(A.what, "install");
		char *qq = tw_shq(A.pkg), *dd = tw_shq(data_dir);
		if (add) free(tw_sh_out("mkdir -p %s; f=%s/store-packages; touch $f; { cat $f; echo %s; } | sort -u | grep -vx '' > $f.n; mv $f.n $f", dd, dd, qq));
		else free(tw_sh_out("f=%s/store-packages; touch $f; grep -vx %s $f > $f.n; mv $f.n $f", dd, qq));
		free(tw_sh_out("f=%s/store-installed; touch $f; for d in $(dpkg -L %s 2>/dev/null | grep '^/usr/share/applications/[^/]*\\.desktop$'); do basename $d .desktop; done > /tmp/gs.$$; "
			"if [ %d = 1 ]; then cat $f /tmp/gs.$$ | sort -u > $f.n; else grep -vxF -f /tmp/gs.$$ $f > $f.n; fi; mv $f.n $f; rm -f /tmp/gs.$$", dd, qq, add));
		free(qq); free(dd);
	}
}
static bool err_open; static char err_msg[800];
static void apt_done(void *d) {
	A.on = false;
	if (A.rc) { snprintf(err_msg, sizeof err_msg, "Could not %s %s.\n\n%s", A.what, A.pkg, A.err[0] ? A.err : "Unknown error"); err_open = true; }
	else { char t[200]; snprintf(t, sizeof t, "%s %s", !strcmp(A.what, "install") ? "Installed" : !strcmp(A.what, "remove") ? "Removed" : "Updated", A.pkg); tw_toast(t);
		page *p = top(); if (p && p->kind == PG_DETAIL) run_job(p, PG_DETAIL, p->arg, 0); else if (p && p->kind == PG_UPD) run_job(p, PG_UPD, NULL, 0); }
	tw_redraw();
}
static void apt(const char *what, const char *pkg) {
	if (A.on) return;
	A.on = true; A.frac = 0; snprintf(A.text, sizeof A.text, "Starting..."); snprintf(A.what, sizeof A.what, "%s", what); snprintf(A.pkg, sizeof A.pkg, "%s", pkg ? pkg : "");
	tw_thread(apt_work, apt_done, NULL); tw_redraw();
}
static void open_pkg(const char *pkg) {
	char *q = tw_shq(pkg), *o = tw_sh_out("dpkg -L %s 2>/dev/null | grep -m1 '^/usr/share/applications/[^/]*\\.desktop$'", q); free(q);
	if (o && *o) { o[strcspn(o, "\n")] = 0; char *b = strrchr(o, '/'); b = b ? b + 1 : o; char *dot = strstr(b, ".desktop"); if (dot) *dot = 0; char *c = tw_strdup_printf("gtk-launch %s", b); tw_spawn(c); free(c); }
	free(o);
}

/* ------------------------------------------------------------------ drawing */
static void band(cairo_t *cr, tw_rect r, const char *title, int id, bool more, bool *tap) {
	if (!tw_9(cr, SA "samsungapps_sub_title_bg", r)) tw_fill_rect(cr, r, 0xfd8b2d);
	tw_text(cr, title, tw_r(r.x + 14, r.y, r.w - 120, r.h), 18, 0xffffff, TW_MIDDLE);
	if (more) {
		tw_rect m = tw_r(r.x + r.w - 100, r.y, 96, r.h);
		if (tw_held(id, m)) tw_9(cr, SA "samsungapps_sub_title_bg_press", m);
		tw_text(cr, "More  >", m, 17, 0xffffff, TW_MIDDLE | TW_CENTER | TW_BOLD);
		*tap = tw_tap(id, m);
	}
}
static bool sa_btn(cairo_t *cr, int id, tw_rect r, const char *label, bool green) {
	bool held = tw_held(id, r);
	if (!tw_9(cr, held ? SA "samsungapps_btn_bg_press" : green ? SA "samsungapps_btn_bg_select" : SA "samsungapps_btn_bg", r)) tw_fill_rect(cr, r, green ? 0x7cc142 : 0x4b5560);
	tw_text(cr, label, r, 16, green ? 0x10263a : 0xd8e6f2, TW_CENTER | TW_MIDDLE | (green ? TW_BOLD : 0));
	return tw_tap(id, r);
}
static double pkg_list(cairo_t *cr, rows *l, double x, double y, double w, tw_rect clip) {
	double y0 = y;
	for (int i = 0; i < l->n; i++, y += 66) {
		if (y + 66 < clip.y || y > clip.y + clip.h) continue;
		row *r = &l->r[i]; tw_rect rr = tw_r(x, y, w, 66);
		if (tw_row(tw_id("prow", i), cr, rr)) open_detail(r->pkg);
		draw_icon(cr, r->pkg, tw_r(x + 12, y + 9, 48, 48));
		tw_text(cr, r->name, tw_r(x + 72, y + 10, w - 200, 24), 17, 0x222222, 0);
		tw_text(cr, r->desc, tw_r(x + 72, y + 36, w - 200, 20), 13, 0x707070, 0);
		char st = status_of(r->pkg);
		tw_text(cr, st == 'i' ? "INSTALLED" : "FREE", tw_r(x + w - 120, y + 12, 108, 20), 13, 0x1d8fd1, TW_RIGHT);
		if (r->heavy) tw_text(cr, "heavy", tw_r(x + w - 120, y + 34, 108, 18), 12, 0xd0661a, TW_RIGHT);
		tw_fill_rect(cr, tw_r(x, y + 65, w, 1), 0xe3e3e3);
	}
	return y - y0;
}
static bool cat_open, menu_open, search_open; static char sq[120];
static void body(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, 0xffffff);
	page *p = top();
	if (!p || p->kind == PG_SPLASH) {
		double cy = r.y + r.h / 2 - 170;
		tw_pic_fit(cr, SA "samsungapps_splash_cube", tw_r(r.x + r.w / 2 - 130, cy, 260, 260));
		if (!tw_pic_fit(cr, SA "splash_wxga_title", tw_r(r.x + r.w / 2 - 200, cy + 260, 400, 50))) tw_text(cr, "Samsung Apps", tw_r(0, cy + 262, r.w, 50), 38, 0x1d63b8, TW_CENTER | TW_BOLD);
		tw_spinner(cr, r.x + r.w / 2 - 50, cy + 330, 14); tw_text(cr, "Loading...", tw_r(r.x + r.w / 2 - 30, cy + 318, 200, 24), 15, 0x666666, 0);
		return;
	}
	if (p->loading) { tw_spinner(cr, r.x + r.w / 2, r.y + 120, 36); tw_text(cr, p->kind == PG_UPD ? "Checking for updates..." : p->kind == PG_ALL ? "Reading the package lists..." : "Loading...", tw_r(0, r.y + 150, r.w, 26), 16, 0x666666, TW_CENTER); return; }
	double est = 60;
	int per = (int)fmax(3, floor((r.w - 20) / 150));
	switch (p->kind) {
	case PG_FEAT: est = (NCATS + 1) * (46 + 160); break;
	case PG_ALL: est = 50 + p->nsec * 52; break;
	case PG_SEC: case PG_CAT: est = 50 + p->r.n * 66 + 90; break;
	case PG_UPD: est = 140 + p->nups * 22; break;
	case PG_DETAIL: est = 230 + tw_text_h(p->longdesc ? p->longdesc : "", r.w - 32, 15, TW_WRAP); break;
	default: est = 50 + p->r.n * 66 + 40;
	}
	double off = tw_scroll_begin(cr, tw_id("body", ns), r, est), y = r.y - off, x = r.x, w = r.w;
	switch (p->kind) {
	case PG_FEAT: {
		for (int s = -1; s < NCATS; s++) {
			const entry *it[12]; int n = 0;
			if (s < 0) {
				/* Hot / Recommended for you: light apps (S Suggest: a fresh choice not installed yet) */
				for (int i = 0; i < NCAT && n < per; i++) { int k = suggest ? (i * 7 + (int)(time(NULL) / 3600)) % NCAT : i; const entry *e = &CAT[k];
					char st = status_of(e->pkg); if (st == 'm' || e->heavy || (suggest && st == 'i')) continue; bool dup = false; for (int q = 0; q < n; q++) dup |= it[q] == e; if (!dup) it[n++] = e; }
			} else for (int i = 0; i < NCAT && n < per; i++) if (!strcmp(CAT[i].cat, CATS[s]) && status_of(CAT[i].pkg) != 'm') it[n++] = &CAT[i];
			if (!n) continue;
			bool more = false; band(cr, tw_r(x, y, w, 42), s < 0 ? (suggest ? "Recommended for you" : "Hot") : CATS[s], tw_id("more", s + 1), true, &more);
			if (more) { if (s < 0) { page *np = push(PG_ALL, "All packages", false); run_job(np, PG_ALL, NULL, 0); } else open_category(CATS[s]); }
			y += 46;
			for (int i = 0; i < n; i++) {
				double tx = x + 10 + i * 150; tw_rect t = tw_r(tx, y, 140, 156); int id = tw_id("tile", (s + 1) * 100 + i);
				draw_icon(cr, it[i]->pkg, tw_r(tx + 22, y + 6, 96, 96));
				bool hl = tw_held(id, t);
				tw_pic_fill(cr, hl ? (s < 0 ? SA "icon_border_mask_press_hot" : SA "icon_border_mask_press") : (s < 0 ? SA "icon_border_mask_hot" : SA "icon_border_mask"), tw_r(tx + 20, y + 4, 100, 100));
				tw_text(cr, it[i]->name, tw_r(tx, y + 108, 140, 20), 13, 0xe07a1c, TW_CENTER);
				for (int k = 0; k < 5; k++) tw_pic_fit(cr, k < (it[i]->heavy ? 3 : 4) ? SA "rating_on" : SA "rating_off", tw_r(tx + 35 + k * 14, y + 132, 14, 14));
				if (tw_tap(id, t)) open_detail(it[i]->pkg);
			}
			y += 162;
		}
		break; }
	case PG_CAT: {
		char t[260]; if (p->pages > 1) snprintf(t, sizeof t, "%s - page %d of %d", p->arg, p->page + 1, p->pages); else snprintf(t, sizeof t, "%s", p->arg);
		bool m; band(cr, tw_r(x, y, w, 42), t, 0, false, &m); y += 42;
		if (!p->r.n) tw_text(cr, "Nothing found.", tw_r(20, y + 30, w - 40, 30), 16, 0x707070, TW_CENTER);
		y += pkg_list(cr, &p->r, x, y, w, r);
		if (p->msg[0]) { tw_text(cr, p->msg, tw_r(20, y + 8, w - 40, 40), 13, 0x707070, TW_CENTER | TW_WRAP); y += 44; }
		int pg = p->page; char cat[64]; snprintf(cat, sizeof cat, "%s", p->arg);
		if (pg > 0 && sa_btn(cr, tw_id("prev", 0), tw_r(w / 2 - 170, y + 12, 150, 44), "< Previous", false)) run_job(p, PG_CAT, cat, pg - 1);
		if (pg + 1 < p->pages && sa_btn(cr, tw_id("next", 0), tw_r(w / 2 + 20, y + 12, 150, 44), "Next >", false)) run_job(p, PG_CAT, cat, pg + 1);
		break; }
	case PG_MINE: case PG_SEARCH: {
		char t[260]; snprintf(t, sizeof t, "%s", p->kind == PG_MINE ? "Installed from the Store" : p->title);
		bool m; band(cr, tw_r(x, y, w, 42), t, 0, false, &m); y += 42;
		if (!p->r.n) tw_text(cr, p->kind == PG_MINE ? "Apps you install from the Store appear here." : "Nothing found.", tw_r(20, y + 30, w - 40, 30), 16, 0x707070, TW_CENTER);
		pkg_list(cr, &p->r, x, y, w, r);
		break; }
	case PG_ALL: {
		if (p->msg[0]) { tw_text(cr, p->msg, tw_r(20, y + 40, w - 40, 60), 16, 0x707070, TW_CENTER | TW_WRAP); break; }
		int tot = 0; for (int i = 0; i < p->nsec; i++) tot += p->counts[i];
		char t[120]; snprintf(t, sizeof t, "All packages - %d in %d sections", tot, p->nsec); bool m; band(cr, tw_r(x, y, w, 42), t, 0, false, &m); y += 42;
		for (int i = 0; i < p->nsec; i++, y += 52) {
			if (y + 52 < r.y || y > r.y + r.h) continue;
			tw_rect rr = tw_r(x, y, w, 52);
			if (tw_row(tw_id("sec", i), cr, rr)) { char tt[200]; snprintf(tt, sizeof tt, "%s - page 1", sec_name(p->secs[i])); page *np = push(PG_SEC, tt, false); snprintf(np->arg, sizeof np->arg, "%s", p->secs[i]); run_job(np, PG_SEC, p->secs[i], 0); break; }
			tw_text(cr, sec_name(p->secs[i]), tw_r(x + 20, y, w - 140, 52), 17, 0x222222, TW_MIDDLE);
			char c[20]; snprintf(c, sizeof c, "%d", p->counts[i]); tw_text(cr, c, tw_r(x + w - 120, y, 100, 52), 13, 0x707070, TW_MIDDLE | TW_RIGHT);
			tw_fill_rect(cr, tw_r(x, y + 51, w, 1), 0xe3e3e3);
		}
		break; }
	case PG_SEC: {
		char t[200]; snprintf(t, sizeof t, "%s - page %d of %d", sec_name(p->arg), p->page + 1, p->pages); bool m; band(cr, tw_r(x, y, w, 42), t, 0, false, &m); y += 42;
		y += pkg_list(cr, &p->r, x, y, w, r);
		int pg = p->page; char sec[64]; snprintf(sec, sizeof sec, "%s", p->arg);
		if (pg > 0 && sa_btn(cr, tw_id("prev", 0), tw_r(w / 2 - 170, y + 12, 150, 44), "< Previous", false)) run_job(p, PG_SEC, sec, pg - 1);
		if (pg + 1 < p->pages && sa_btn(cr, tw_id("next", 0), tw_r(w / 2 + 20, y + 12, 150, 44), "Next >", false)) run_job(p, PG_SEC, sec, pg + 1);
		break; }
	case PG_UPD: {
		char t[120]; snprintf(t, sizeof t, p->nups ? "%d update(s) available" : "Everything is up to date.", p->nups);
		tw_text(cr, t, tw_r(20, y + 14, w - 40, 26), 18, 0x222222, 0);
		if (p->nups && !A.on && sa_btn(cr, tw_id("upall", 0), tw_r(20, y + 48, 180, 44), "Update all", true)) apt("upgrade", "");
		if (A.on) { tw_progress(cr, tw_r(20, y + 100, w - 40, 12), A.frac); tw_text(cr, A.text, tw_r(20, y + 114, w - 40, 20), 13, 0x707070, 0); }
		if (p->ups) tw_text(cr, p->ups, tw_r(20, y + 140, w - 40, p->nups * 22 + 20), 13, 0x707070, TW_WRAP);
		break; }
	case PG_DETAIL: {
		const char *pkg = p->arg; const entry *e = cat_entry(pkg);
		draw_icon(cr, pkg, tw_r(x + 16, y + 16, 96, 96));
		tw_text(cr, e ? e->name : pkg, tw_r(x + 128, y + 16, w - 150, 32), 24, 0x222222, 0);
		tw_text(cr, p->meta, tw_r(x + 128, y + 50, w - 150, 20), 13, 0x707070, 0);
		double by = y + 76;
		if (e && e->heavy) { tw_text(cr, "Heavy for this tablet: expect a slow start and high memory use.", tw_r(x + 128, y + 70, w - 150, 18), 12, 0xd0661a, 0); by += 18; }
		char st = status_of(pkg);
		if (A.on && !strcmp(A.pkg, pkg)) { tw_progress(cr, tw_r(x + 128, by + 10, w - 160, 12), A.frac); tw_text(cr, A.text, tw_r(x + 128, by + 24, w - 160, 18), 13, 0x707070, 0); }
		else if (st == 'i') {
			double bx = x + 128;
			if (p->has_desktop && sa_btn(cr, tw_id("open", 0), tw_r(bx, by, 150, 42), "Open", true)) open_pkg(pkg);
			if (p->has_desktop) bx += 160;
			if (sa_btn(cr, tw_id("rm", 0), tw_r(bx, by, 130, 42), "Uninstall", false)) apt("remove", pkg);
		} else if (st == 'a') { if (sa_btn(cr, tw_id("inst", 0), tw_r(x + 128, by, 150, 42), "Install", true)) apt("install", pkg); }
		else tw_text(cr, "Not available for this tablet", tw_r(x + 128, by, 300, 42), 15, 0x707070, TW_MIDDLE);
		tw_text(cr, p->longdesc ? p->longdesc : "", tw_r(x + 16, y + 140, w - 32, 4000), 15, 0x333333, TW_WRAP);
		break; }
	}
	tw_scroll_end(cr);
}
static void title_bar(cairo_t *cr, int w) {
	tw_rect r = tw_r(0, 0, w, 56);
	if (!tw_9(cr, SA "tw_title_bar_bg", r)) tw_fill_rect(cr, r, 0xd4d4d4);
	double x = 4;
	if (ns > 1) { if (tw_icon_button(tw_id("back", 0), cr, tw_r(0, 0, 48, 56), "ics-framework/ic_ab_back_holo_light")) pop(); x = 48; }
	if (!tw_pic_fit(cr, suggest ? "ics-ssuggest/icon" : SA "samsung_apps_logo", tw_r(x + 4, 8, 40, 40))) tw_pic_fit(cr, "app-icons/goya-store", tw_r(x + 4, 8, 40, 40));
	tw_text(cr, suggest ? "S Suggest" : "Samsung Apps", tw_r(x + 52, 0, 260, 56), 21, 0x3a3a3a, TW_MIDDLE);
	/* the icons of the photos: search, my apps, categories, menu */
	const char *ic[4] = { "ics-framework/ic_menu_moreoverflow_normal_holo_light", SA "samsungapps_actionbar_icon_list", SA "my_page_copy", SA "samsungapps_actionbar_icon_search" };
	for (int i = 0; i < 4; i++) {
		tw_rect b = tw_r(w - 52 * (i + 1), 0, 52, 56);
		if (tw_icon_button(tw_id("hb", i), cr, b, ic[i])) {
			if (i == 0) menu_open = true;
			else if (i == 1) cat_open = true;
			else if (i == 2) { page *p = push(PG_MINE, "My apps", false); run_job(p, PG_MINE, NULL, 0); }
			else { search_open = !search_open; if (search_open) { tw_focus(tw_id("sq", 0)); tw_keyboard_show(true); } }
		}
	}
	if (search_open) {
		double ew = fmin(320, w - x - 52 - 260 - 4 * 52), ex = w - 4 * 52 - ew - 8; if (ew < 140) { ex = x + 52; ew = w - ex - 4 * 52 - 8; tw_fill_rect(cr, tw_r(ex - 4, 4, ew + 8, 48), 0xd4d4d4); }
		tw_fill_rect(cr, tw_r(ex, 12, ew, 32), 0xffffff); tw_fill_rect(cr, tw_r(ex, 42, ew, 2), 0x33b5e5);
		tw_set_dark(false);
		if (tw_entry(tw_id("sq", 0), tw_r(ex + 6, 12, ew - 12, 32), sq, sizeof sq, "Search", 15) && sq[0]) {
			char t[200]; snprintf(t, sizeof t, "Results for \"%s\"", sq); page *p = push(PG_SEARCH, t, false); run_job(p, PG_SEARCH, sq, 0);
			search_open = false; tw_focus(0); tw_keyboard_show(false);
		}
		tw_set_dark(false);
	}
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	body(cr, tw_r(0, 56, w, h - 56));
	title_bar(cr, w);
	if (cat_open) {
		int c = tw_dialog_list(cr, &cat_open, "Categories", CATS, NCATS, -3);
		if (c >= 0) open_category(CATS[c]);
	}
	if (menu_open) {
		const char *m[] = { "Updates", "All packages", "My apps", "Home" };
		int c = tw_dialog_list(cr, &menu_open, "Samsung Apps", m, 4, -3);
		if (c == 0) { page *p = push(PG_UPD, "Updates", false); run_job(p, PG_UPD, NULL, 0); }
		else if (c == 1) { page *p = push(PG_ALL, "All packages", false); run_job(p, PG_ALL, NULL, 0); }
		else if (c == 2) { page *p = push(PG_MINE, "My apps", false); run_job(p, PG_MINE, NULL, 0); }
		else if (c == 3) featured_open();
	}
	const char *ok[] = { "OK" }; tw_dialog(cr, &err_open, "Samsung Apps", err_msg, ok, 1);
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (cat_open || menu_open || err_open) { cat_open = menu_open = err_open = false; return true; }
	if (search_open) { search_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (ns > 1) { pop(); return true; }
	return false;
}
static char start_pkg[80]; static bool start_upd, start_search;
static void after_splash(void *u) {
	if (start_pkg[0]) open_detail(start_pkg);
	else if (start_upd) { page *p = push(PG_UPD, "Updates", false); run_job(p, PG_UPD, NULL, 0); }
	else if (start_search) { search_open = true; tw_focus(tw_id("sq", 0)); tw_keyboard_show(true); }
}
int main(int argc, char **argv) {
	const char *home = getenv("HOME") ? getenv("HOME") : "/tmp";
	snprintf(cache_dir, sizeof cache_dir, "%s/.cache/goya-store", home); snprintf(icons_dir, sizeof icons_dir, "%s/icons", cache_dir);
	snprintf(data_dir, sizeof data_dir, "%s/.local/share/goya", home);
	char mk[PATH_MAX + 20]; snprintf(mk, sizeof mk, "mkdir -p '%s'", cache_dir); if (system(mk)) {}
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--suggest")) suggest = true;
		else if (!strcmp(argv[i], "--search")) start_search = true;
		else if (!strcmp(argv[i], "--updates")) start_upd = true;
		else if (!strcmp(argv[i], "--pkg") && i + 1 < argc && valid_pkg(argv[i + 1])) snprintf(start_pkg, sizeof start_pkg, "%s", argv[++i]);
	}
	if (!tw_init(argc, argv, suggest ? "goya-ssuggest" : "goya-store", suggest ? "S Suggest" : "Samsung Apps")) return 1;
	tw_on_back(on_back);
	page *p = push(PG_SPLASH, "", true);
	job *j = calloc(1, sizeof *j); j->kind = PG_SPLASH; j->depth = (int)(p - S); tw_thread(job_work, job_done, j);
	if (start_pkg[0] || start_upd || start_search) tw_timer(1500, false, after_splash, NULL);
	tw_run(frame);
	return 0;
}
