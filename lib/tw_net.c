/* libtw: HTTP with libcurl (blocking calls run in threads), online check, downloads. */
#define _GNU_SOURCE
#include "tw_priv.h"
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *tw_user_agent(void) { return "Mozilla/5.0 (X11; Linux armv7l; rv:128.0) Gecko/20100101 Firefox/128.0"; }

static pthread_once_t once = PTHREAD_ONCE_INIT;
static void curl_init(void) { curl_global_init(CURL_GLOBAL_DEFAULT); }

struct acc { tw_resp *r; size_t cap, limit; };
static size_t on_data(char *p, size_t sz, size_t n, void *ud) {
	struct acc *a = ud; size_t len = sz * n;
	if (a->limit && a->r->len >= a->limit) return 0;   /* enough: abort the transfer */
	if (a->r->len + len + 1 > a->cap) { a->cap = (a->r->len + len + 1) * 2; a->r->body = realloc(a->r->body, a->cap); }
	memcpy(a->r->body + a->r->len, p, len); a->r->len += len; a->r->body[a->r->len] = 0;
	return len;
}
static tw_resp *do_get(const char *url, int timeout_s, size_t limit) {
	pthread_once(&once, curl_init);
	tw_resp *r = calloc(1, sizeof *r);
	struct acc a = { r, 0, limit };
	r->body = calloc(1, 1);
	CURL *c = curl_easy_init();
	if (!c) { snprintf(r->err, sizeof r->err, "curl"); return r; }
	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 6L);
	curl_easy_setopt(c, CURLOPT_USERAGENT, tw_user_agent());
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, (long)(timeout_s < 8 ? timeout_s : 8));
	curl_easy_setopt(c, CURLOPT_TIMEOUT, (long)timeout_s);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &a);
	if (limit) curl_easy_setopt(c, CURLOPT_RANGE, "0-1023");
	CURLcode e = curl_easy_perform(c);
	long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
	char *ct = NULL; curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &ct);
	char *eff = NULL; curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &eff);
	double t = 0; curl_easy_getinfo(c, CURLINFO_TOTAL_TIME, &t);
	r->status = (int)code; r->secs = t;
	if (ct) snprintf(r->ctype, sizeof r->ctype, "%s", ct);
	if (eff) snprintf(r->final_url, sizeof r->final_url, "%s", eff);
	if (e != CURLE_OK && !(limit && e == CURLE_WRITE_ERROR)) { snprintf(r->err, sizeof r->err, "%s", curl_easy_strerror(e)); if (!code) r->status = 0; }
	curl_easy_cleanup(c);
	return r;
}
tw_resp *tw_http_get_sync(const char *url, int timeout_s) { return do_get(url, timeout_s, 0); }
tw_resp *tw_http_probe_sync(const char *url, int timeout_s) { return do_get(url, timeout_s, 1024); }
void tw_resp_free(tw_resp *r) { if (r) { free(r->body); free(r); } }

struct hjob { char *url; int timeout; tw_http_cb cb; void *ud; tw_resp *r; };
static void hj_work(void *d) { struct hjob *j = d; j->r = do_get(j->url, j->timeout, 0); }
static void hj_done(void *d) { struct hjob *j = d; j->cb(j->r, j->ud); tw_resp_free(j->r); free(j->url); free(j); }
void tw_http_get(const char *url, int timeout_s, tw_http_cb cb, void *ud) {
	struct hjob *j = calloc(1, sizeof *j); j->url = strdup(url); j->timeout = timeout_s; j->cb = cb; j->ud = ud;
	tw_thread(hj_work, hj_done, j);
}

/* the tablet itself has a network: a default route (so a dead server is not blamed for our own Wi-Fi) */
bool tw_online(void) {
	FILE *f = fopen("/proc/net/route", "r"); if (!f) return true;
	char line[256]; bool on = false;
	if (fgets(line, sizeof line, f))
		while (fgets(line, sizeof line, f)) { char ifc[32]; unsigned long dst; if (sscanf(line, "%31s %lx", ifc, &dst) == 2 && dst == 0 && strcmp(ifc, "lo")) on = true; }
	fclose(f);
	if (!on) { f = fopen("/proc/net/ipv6_route", "r"); if (f) { while (fgets(line, sizeof line, f)) if (!strncmp(line, "00000000000000000000000000000000 00", 35) && !strstr(line, " lo")) on = true; fclose(f); } }
	return on;
}

struct dl { void (*progress)(double, void *); void *ud; };
static int on_prog(void *d, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
	struct dl *p = d; if (p->progress && dt > 0) p->progress((double)dn / dt, p->ud); return 0;
}
bool tw_download(const char *url, const char *path, void (*progress)(double, void *), void *ud) {
	pthread_once(&once, curl_init);
	char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.part", path);
	FILE *f = fopen(tmp, "wb"); if (!f) return false;
	CURL *c = curl_easy_init(); struct dl p = { progress, ud };
	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_USERAGENT, tw_user_agent());
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L); curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
	curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_prog); curl_easy_setopt(c, CURLOPT_XFERINFODATA, &p); curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
	CURLcode e = curl_easy_perform(c);
	long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_cleanup(c); fclose(f);
	if (e != CURLE_OK || code >= 400) { remove(tmp); return false; }
	return rename(tmp, path) == 0;
}
