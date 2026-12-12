/* The cache of pictures and data (~/.cache: thumbnails, covers, store pages, books, web data...) is kept up to a size
 * (Settings > Storage, 2 GB by default) so apps open their pages from the card instead of the internet. When it is
 * bigger, the files used longest ago go first, down to 90 %. It also never takes the last 1 GB of free space.
 * Runs in a thread at start and every 6 hours. */
#define _GNU_SOURCE
#include "goya.h"
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

struct cf { char *p; long long sz; time_t t; };
static struct cf *F; static size_t nf, capf; static long long total; static bool collect;
static const char *SKIP[] = { "/dconf", "/fontconfig", "/goya-desktop", "/x11-session", "/wayland-session", NULL };
static int walk(const char *p, const struct stat *st, int type, struct FTW *fw) {
	(void)fw;
	if (type != FTW_F) return 0;
	for (int i = 0; SKIP[i]; i++) if (strstr(p, SKIP[i])) return 0;
	long long sz = (long long)st->st_blocks * 512; total += sz;
	if (collect) {
		if (nf == capf) { capf = capf ? capf * 2 : 4096; struct cf *n = realloc(F, capf * sizeof *F); if (!n) return 1; F = n; }
		F[nf++] = (struct cf){ strdup(p), sz, st->st_atime > st->st_mtime ? st->st_atime : st->st_mtime };
	}
	return 0;
}
static int by_time(const void *a, const void *b) { time_t x = ((const struct cf *)a)->t, y = ((const struct cf *)b)->t; return x < y ? -1 : x > y; }
static void *keep(void *arg) {
	char *dir = arg;
	long long limit = atoll(cfg_get("cache_mb", "2048")) * 1024 * 1024;
	struct statvfs vs;
	if (!statvfs(dir, &vs)) {
		long long freeb = (long long)vs.f_bavail * vs.f_frsize, reserve = 1024LL * 1024 * 1024;
		total = 0; collect = false; nftw(dir, walk, 16, FTW_PHYS);
		if (total + freeb - reserve < limit) limit = total + freeb - reserve;   /* the card is nearly full: less cache */
	}
	if (limit < 64LL * 1024 * 1024) limit = 64LL * 1024 * 1024;
	if (total > limit) {
		total = 0; collect = true; nf = 0; nftw(dir, walk, 16, FTW_PHYS);
		if ((nf) > 0) qsort(F, nf, sizeof *F, by_time);
		long long goal = limit / 10 * 9, removed = 0; size_t k = 0;
		for (; k < nf && total > goal; k++) if (!unlink(F[k].p)) { total -= F[k].sz; removed += F[k].sz; }
		wlr_log(WLR_INFO, "cache: %zu old files removed (%lld MB), %lld MB kept", k, removed >> 20, total >> 20);
		for (size_t i = 0; i < nf; i++) free(F[i].p);
		free(F); F = NULL; nf = capf = 0;
	}
	free(dir);
	return NULL;
}
static struct wl_event_source *keep_src;
static int cache_tick(void *d) {
	(void)d;
	const char *home = getenv("HOME");
	if (home) {
		char *dir = malloc(strlen(home) + 10); sprintf(dir, "%s/.cache", home);
		pthread_t th; if (!pthread_create(&th, NULL, keep, dir)) pthread_detach(th); else free(dir);
	}
	wl_event_source_timer_update(keep_src, 6 * 3600 * 1000);
	return 0;
}
void cache_keep_init(void) {
	keep_src = wl_event_loop_add_timer(G.loop, cache_tick, NULL);
	wl_event_source_timer_update(keep_src, 90 * 1000);   /* not while the desktop starts */
}
