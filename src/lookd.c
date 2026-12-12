/* tabwiz-lookd: tells TabWizDE's apps which look to draw (about 200 KB of memory, no libraries but libc).
 * An app asks it before it draws its first frame (lib/tw_ui.c, lookd_ask): one connection, one word back:
 *   touchwiz | gnome | gnome-light | gnome-dark | plasma | plasma-light | plasma-dark | native
 * Inside TabWizDE it answers Settings > TouchWiz look > "TabWizDE's apps in TabWizDE" (apps_look_inside,
 * TouchWiz by default; outside TabWizDE the apps are Adwaita by default (apps_look_other = gnome)). The apps start it when it is not running. Outside TabWizDE it is started with the session
 * (/etc/xdg/autostart/tabwiz-lookd.desktop, --login) only when "TabWizDE's apps on other desktops" is "TouchWiz";
 * otherwise it exits at once and the apps take their other-desktops look. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>

static void cfg(const char *key, const char *def, char *out, size_t n) {
	char p[512]; snprintf(p, sizeof p, "%s/.config/goya/desktop.conf", getenv("HOME") ? getenv("HOME") : "/tmp");
	snprintf(out, n, "%s", def);
	FILE *f = fopen(p, "r"); if (!f) return;
	char line[1024]; size_t kl = strlen(key);
	while (fgets(line, sizeof line, f)) if (!strncmp(line, key, kl) && line[kl] == '=') { snprintf(out, n, "%s", line + kl + 1); out[strcspn(out, "\n")] = 0; }
	fclose(f);
}
int main(int argc, char **argv) {
	const char *d = getenv("XDG_CURRENT_DESKTOP");
	int inside = d && strstr(d, "Goya");
	char v[64];
	if (!inside) { cfg("apps_look_other", "gnome", v, sizeof v); if (strcmp(v, "touchwiz")) return 0; }
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return 1;
	struct sockaddr_un a = { .sun_family = AF_UNIX }; char nm[64]; int l = snprintf(nm, sizeof nm, "tabwiz-look-%u", (unsigned)getuid());
	memcpy(a.sun_path + 1, nm, l);
	if (bind(fd, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + l) < 0) return 0;   /* already running */
	if (listen(fd, 8) < 0) return 1;
	signal(SIGPIPE, SIG_IGN);
	if (argc > 1 && !strcmp(argv[1], "--foreground")) ; else if (daemon(0, 0) < 0) return 1;
	for (;;) {
		int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC); if (c < 0) continue;
		if (inside) cfg("apps_look_inside", "touchwiz", v, sizeof v);
		else { cfg("apps_look_other", "gnome", v, sizeof v); if (strcmp(v, "touchwiz")) { close(c); return 0; } }   /* turned off: the apps take the other look */
		size_t k = strlen(v); v[k++] = '\n'; ssize_t w = write(c, v, k); (void)w;
		close(c);
	}
}
