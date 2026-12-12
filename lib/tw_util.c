/* libtw: small helpers — files, the shared desktop.conf, log, formatting, spawning. */
#define _GNU_SOURCE
#include "tw_priv.h"
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

char *tw_strdup_printf(const char *fmt, ...) {
	va_list a; va_start(a, fmt); char *s = NULL;
	if (vasprintf(&s, fmt, a) < 0) s = NULL;
	va_end(a); return s;
}
static void mkdirs(const char *p) {
	char b[600]; snprintf(b, sizeof b, "%s", p);
	for (char *q = b + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(b, 0755); *q = '/'; }
	mkdir(b, 0755);
}
const char *tw_config_dir(void) {
	static char d[500]; if (!d[0]) { snprintf(d, sizeof d, "%s/.config/goya", getenv("HOME") ? getenv("HOME") : "/tmp"); mkdirs(d); }
	return d;
}
const char *tw_cache_dir(void) {
	static char d[500]; if (!d[0]) { snprintf(d, sizeof d, "%s/.cache/goya", getenv("HOME") ? getenv("HOME") : "/tmp"); mkdirs(d); }
	return d;
}
void tw_log(const char *fmt, ...) {
	char p[600]; snprintf(p, sizeof p, "%s/.cache/goya-apps.log", getenv("HOME") ? getenv("HOME") : "/tmp");
	FILE *f = fopen(p, "a"); if (!f) return;
	time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	fprintf(f, "%02d:%02d:%02d %s: ", tm.tm_hour, tm.tm_min, tm.tm_sec, T.app ? T.app : "tw");
	va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a);
	fputc('\n', f); fclose(f);
}
char *tw_read_file(const char *path, size_t *len) {
	FILE *f = fopen(path, "rb"); if (!f) return NULL;
	size_t cap = 4096, n = 0; char *b = malloc(cap + 1);
	for (;;) { size_t r = fread(b + n, 1, cap - n, f); n += r; if (n < cap) break; cap *= 2; b = realloc(b, cap + 1); }
	fclose(f); b[n] = 0; if (len) *len = n; return b;
}
bool tw_write_file(const char *path, const char *data, size_t len) {
	char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.tmp%d", path, (int)getpid());
	FILE *f = fopen(tmp, "wb"); if (!f) return false;
	bool ok = fwrite(data, 1, len, f) == len; ok = fclose(f) == 0 && ok;
	if (ok) ok = rename(tmp, path) == 0; else remove(tmp);
	return ok;
}

/* desktop.conf (key=value), shared with the desktop: a change is announced with SIGHUP */
static char conf_path[600];
static const char *conf_file(void) { if (!conf_path[0]) snprintf(conf_path, sizeof conf_path, "%s/desktop.conf", tw_config_dir()); return conf_path; }
const char *tw_cfg(const char *key, const char *def) {
	static char val[8][512]; static int vi;
	const char *files[] = { "/etc/goya/desktop.conf", conf_file() };
	const char *found = NULL; char *slot = val[vi = (vi + 1) & 7];
	for (int i = 0; i < 2; i++) {
		FILE *f = fopen(files[i], "r"); if (!f) continue;
		char line[1024]; size_t kl = strlen(key);
		while (fgets(line, sizeof line, f)) {
			if (!strncmp(line, key, kl) && line[kl] == '=') {
				char *v = line + kl + 1; v[strcspn(v, "\r\n")] = 0;
				snprintf(slot, 512, "%s", v); found = slot;
			}
		}
		fclose(f);
	}
	return found ? found : def;
}
void tw_cfg_set(const char *key, const char *val) {
	size_t len = 0; char *old = tw_read_file(conf_file(), &len);
	size_t kl = strlen(key), cap = len + strlen(key) + strlen(val) + 8; char *out = malloc(cap); size_t o = 0; bool done = false;
	for (char *p = old; p && *p; ) {
		char *e = strchr(p, '\n'); size_t ll = e ? (size_t)(e - p) : strlen(p);
		if (!strncmp(p, key, kl) && p[kl] == '=') { if (!done) { o += sprintf(out + o, "%s=%s\n", key, val); done = true; } }
		else if (ll) { memcpy(out + o, p, ll); o += ll; out[o++] = '\n'; }
		p = e ? e + 1 : p + ll;
	}
	if (!done) o += sprintf(out + o, "%s=%s\n", key, val);
	tw_write_file(conf_file(), out, o);
	free(out); free(old);
	char pf[400]; snprintf(pf, sizeof pf, "%s/goya-desktop.pid", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp");
	char *pid = tw_read_file(pf, NULL); if (pid) { int p = atoi(pid); if (p > 1) kill(p, SIGHUP); free(pid); }
}
void tw_spawn(const char *cmd) {
	pid_t p = fork();
	if (p == 0) {
		setsid();
		if (fork() == 0) { int n = open("/dev/null", O_RDWR); dup2(n, 0); execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127); }
		_exit(0);
	}
	if (p > 0) { int st; while (waitpid(p, &st, 0) < 0 && errno == EINTR) {} }
}
/* run a command (sh -c) and return what it printed; blocks, so use it in tw_thread workers */
char *tw_sh_out(const char *fmt, ...) {
	va_list ap; va_start(ap, fmt); char *cmd = NULL; if (vasprintf(&cmd, fmt, ap) < 0) cmd = NULL; va_end(ap);
	if (!cmd) return strdup("");
	FILE *f = popen(cmd, "r"); free(cmd);
	if (!f) return strdup("");
	size_t cap = 4096, len = 0; char *b = malloc(cap);
	size_t k; while ((k = fread(b + len, 1, cap - len - 1, f)) > 0) { len += k; if (cap - len < 1024) b = realloc(b, cap *= 2); }
	b[len] = 0; pclose(f); return b;
}
/* quote one argument for sh */
char *tw_shq(const char *s) {
	size_t n = 3; for (const char *p = s; *p; p++) n += *p == '\'' ? 4 : 1;
	char *o = malloc(n), *q = o; *q++ = '\'';
	for (const char *p = s; *p; p++) { if (*p == '\'') { memcpy(q, "'\\''", 4); q += 4; } else *q++ = *p; }
	*q++ = '\''; *q = 0; return o;
}
/* play a sound file (pw-play, else paplay), optionally looping; returns a handle for tw_play_stop */
int tw_play(const char *path, bool loop) {
	static int last; if (last > 0 && waitpid(last, NULL, WNOHANG) == 0) {} last = 0;   /* reap the previous one when done */
	pid_t p = fork();
	if (p == 0) {
		setpgid(0, 0);
		int n = open("/dev/null", O_RDWR); dup2(n, 0); dup2(n, 1); dup2(n, 2);
		const char *sc = loop ? "while :; do pw-play \"$0\" 2>/dev/null || paplay \"$0\" || sleep 2; done" : "pw-play \"$0\" 2>/dev/null || paplay \"$0\"";
		execl("/bin/sh", "sh", "-c", sc, path, (char *)NULL); _exit(127);
	}
	if (p > 0) { setpgid(p, p); last = p; }
	return p > 0 ? p : 0;
}
void tw_play_stop(int h) { if (h > 0) { kill(-h, SIGTERM); waitpid(h, NULL, WNOHANG); } }
void tw_fmt_time(char *out, size_t n, double secs) {
	if (secs < 0 || secs != secs) secs = 0;
	long s = (long)secs;
	if (s >= 3600) snprintf(out, n, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	else snprintf(out, n, "%ld:%02ld", s / 60, s % 60);
}
void tw_fmt_size(char *out, size_t n, double b) {
	const char *u[] = { "B", "KB", "MB", "GB", "TB" }; int i = 0;
	while (b >= 1024 && i < 4) { b /= 1024; i++; }
	if (i == 0) snprintf(out, n, "%.0f %s", b, u[i]); else snprintf(out, n, b < 10 ? "%.1f %s" : "%.0f %s", b, u[i]);
}
