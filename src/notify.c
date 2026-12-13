/* org.freedesktop.Notifications server. GDBus runs in its own thread with its own main loop;
 * notifications are handed to the Wayland event loop through a pipe. */
#include "goya.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <gio/gio.h>

struct notif notifs[MAX_NOTIF];
int n_notifs;

enum { EV_NEW, EV_CLOSE };
struct ev { int kind; struct notif n; };

static int pipefd[2];
static GDBusConnection *conn;
static uint32_t next_id = 1;
static pthread_mutex_t id_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *xml =
	"<node><interface name='org.freedesktop.Notifications'>"
	"<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>"
	"<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>"
	"<method name='CloseNotification'><arg type='u' direction='in'/></method>"
	"<method name='GetCapabilities'><arg type='as' direction='out'/></method>"
	"<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>"
	"<arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
	"<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>"
	"<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>"
	"</interface></node>";

static void push(struct ev *e) {
	if (write(pipefd[1], e, sizeof *e) != sizeof *e) { /* pipe full: drop */ }
}

static void method_call(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
		const gchar *method, GVariant *p, GDBusMethodInvocation *inv, gpointer data) {
	if (!strcmp(method, "Notify")) {
		const gchar *app, *icon, *summary, *body; guint32 replaces; gint32 timeout;
		GVariantIter *actions; GVariant *hints;
		g_variant_get(p, "(&su&s&s&sas@a{sv}i)", &app, &replaces, &icon, &summary, &body, &actions, &hints, &timeout);
		struct ev e = { .kind = EV_NEW };
		pthread_mutex_lock(&id_lock);
		e.n.id = replaces ? replaces : next_id++;
		pthread_mutex_unlock(&id_lock);
		snprintf(e.n.app, sizeof e.n.app, "%s", app);
		snprintf(e.n.icon, sizeof e.n.icon, "%s", icon);
		snprintf(e.n.summary, sizeof e.n.summary, "%s", summary);
		snprintf(e.n.body, sizeof e.n.body, "%s", body);
		const gchar *a;
		int k = 0;
		while (g_variant_iter_next(actions, "&s", &a)) { if (k % 2 == 0 && !strcmp(a, "default")) e.n.has_default = true; k++; }
		g_variant_iter_free(actions);
		const gchar *de = NULL, *ip = NULL;
		g_variant_lookup(hints, "desktop-entry", "&s", &de);
		if (g_variant_lookup(hints, "image-path", "&s", &ip) || g_variant_lookup(hints, "image_path", "&s", &ip))
			if (!e.n.icon[0]) snprintf(e.n.icon, sizeof e.n.icon, "%s", ip);
		if (de) snprintf(e.n.desktop, sizeof e.n.desktop, "%s", de);
		gboolean quiet = FALSE;
		g_variant_lookup(hints, "suppress-sound", "b", &quiet);
		e.n.quiet = quiet;
		g_variant_unref(hints);
		push(&e);
		g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", e.n.id));
	} else if (!strcmp(method, "CloseNotification")) {
		struct ev e = { .kind = EV_CLOSE };
		g_variant_get(p, "(u)", &e.n.id);
		push(&e);
		g_dbus_method_invocation_return_value(inv, NULL);
	} else if (!strcmp(method, "GetCapabilities")) {
		const gchar *caps[] = { "body", "actions", "icon-static", "sound", NULL };
		g_dbus_method_invocation_return_value(inv, g_variant_new("(^as)", caps));
	} else if (!strcmp(method, "GetServerInformation")) {
		g_dbus_method_invocation_return_value(inv, g_variant_new("(ssss)", "TouchWiz Next", "TouchWiz Next", "0.11", "1.2"));
	}
}

static const GDBusInterfaceVTable vtable = { method_call, NULL, NULL, { 0 } };


/* ------------------------------------------------------------------ "an app plays sound" (MPRIS players on the bus)
 * Every org.mpris.MediaPlayer2.* player is read in the bus thread; the main thread keeps the one to show: the newest
 * that plays, else the newest that was paused. Lock screen and notification panel show it with Previous / Play / Next. */
struct media_now MEDIA;
struct mp { char name[160], owner[64], ident[96], desktop[96], title[256], artist[200], art[400]; int state; bool prev, next; double t; };
static int mpipe[2];
static struct mp PL[6]; static int npl;   /* main thread */
static const char *vstr(GVariant *d, const char *k) { GVariant *v = g_variant_lookup_value(d, k, NULL); static __thread char b[400]; b[0] = 0;
	if (v) { if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH)) snprintf(b, sizeof b, "%s", g_variant_get_string(v, NULL));
		else if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING_ARRAY)) { const gchar **a = g_variant_get_strv(v, NULL); if (a && a[0]) snprintf(b, sizeof b, "%s", a[0]); g_free(a); }
		g_variant_unref(v); } return b; }
static bool vbool(GVariant *d, const char *k) { GVariant *v = g_variant_lookup_value(d, k, G_VARIANT_TYPE_BOOLEAN); bool r = v && g_variant_get_boolean(v); if (v) g_variant_unref(v); return r; }
static void mp_read(const char *name) {   /* bus thread */
	struct mp m = { 0 }; snprintf(m.name, sizeof m.name, "%s", name);
	GVariant *r = g_dbus_connection_call_sync(conn, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "GetAll",
		g_variant_new("(s)", "org.mpris.MediaPlayer2.Player"), G_VARIANT_TYPE("(a{sv})"), 0, 1500, NULL, NULL);
	if (!r) { m.state = -1; if (write(mpipe[1], &m, sizeof m) < 0) {} return; }
	GVariant *d = g_variant_get_child_value(r, 0);
	const char *ps = vstr(d, "PlaybackStatus"); m.state = !strcmp(ps, "Playing") ? 1 : !strcmp(ps, "Paused") ? 2 : 0;
	m.prev = vbool(d, "CanGoPrevious"); m.next = vbool(d, "CanGoNext");
	GVariant *md = g_variant_lookup_value(d, "Metadata", G_VARIANT_TYPE("a{sv}"));
	if (md) {
		snprintf(m.title, sizeof m.title, "%s", vstr(md, "xesam:title")); snprintf(m.artist, sizeof m.artist, "%s", vstr(md, "xesam:artist"));
		const char *a = vstr(md, "mpris:artUrl"); if (!strncmp(a, "file://", 7)) { char *u = g_uri_unescape_string(a + 7, NULL); if (u) { snprintf(m.art, sizeof m.art, "%s", u); g_free(u); } }
		g_variant_unref(md);
	}
	g_variant_unref(d); g_variant_unref(r);
	r = g_dbus_connection_call_sync(conn, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "GetAll",
		g_variant_new("(s)", "org.mpris.MediaPlayer2"), G_VARIANT_TYPE("(a{sv})"), 0, 1500, NULL, NULL);
	if (r) { d = g_variant_get_child_value(r, 0); snprintf(m.ident, sizeof m.ident, "%s", vstr(d, "Identity")); snprintf(m.desktop, sizeof m.desktop, "%s", vstr(d, "DesktopEntry")); g_variant_unref(d); g_variant_unref(r); }
	r = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner",
		g_variant_new("(s)", name), G_VARIANT_TYPE("(s)"), 0, 1000, NULL, NULL);
	if (r) { const char *o; g_variant_get(r, "(&s)", &o); snprintf(m.owner, sizeof m.owner, "%s", o); g_variant_unref(r); }
	if (write(mpipe[1], &m, sizeof m) < 0) {}
}
static char owners[16][64], onames[16][160]; static int nown;   /* bus thread: unique name -> player name */
static void on_props(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface, const gchar *sig, GVariant *p, gpointer d) {
	for (int i = 0; i < nown; i++) if (!strcmp(owners[i], sender)) { mp_read(onames[i]); return; }
}
static void remember_owner(const char *name) {
	GVariant *r = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner",
		g_variant_new("(s)", name), G_VARIANT_TYPE("(s)"), 0, 1000, NULL, NULL);
	if (!r) return;
	const char *o; g_variant_get(r, "(&s)", &o);
	int k = -1; for (int i = 0; i < nown; i++) if (!strcmp(onames[i], name)) k = i;
	if (k < 0 && nown < 16) k = nown++;
	if (k >= 0) { snprintf(owners[k], 64, "%s", o); snprintf(onames[k], 160, "%s", name); }
	g_variant_unref(r);
}
static void on_owner(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface, const gchar *sig, GVariant *p, gpointer d) {
	const char *name, *old, *new_; g_variant_get(p, "(&s&s&s)", &name, &old, &new_);
	if (strncmp(name, "org.mpris.MediaPlayer2.", 23)) return;
	if (new_[0]) { remember_owner(name); mp_read(name); }
	else { struct mp m = { 0 }; snprintf(m.name, sizeof m.name, "%s", name); m.state = -1; if (write(mpipe[1], &m, sizeof m) < 0) {} }
}
static void mpris_watch(void) {   /* bus thread */
	g_dbus_connection_signal_subscribe(conn, "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged", "/org/freedesktop/DBus",
		"org.mpris.MediaPlayer2", G_DBUS_SIGNAL_FLAGS_MATCH_ARG0_NAMESPACE, on_owner, NULL, NULL);
	g_dbus_connection_signal_subscribe(conn, NULL, "org.freedesktop.DBus.Properties", "PropertiesChanged", "/org/mpris/MediaPlayer2",
		NULL, 0, on_props, NULL, NULL);
	GVariant *r = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames",
		NULL, G_VARIANT_TYPE("(as)"), 0, 2000, NULL, NULL);
	if (!r) return;
	GVariantIter *it; const char *n; g_variant_get(r, "(as)", &it);
	while (g_variant_iter_loop(it, "&s", &n)) if (!strncmp(n, "org.mpris.MediaPlayer2.", 23)) { remember_owner(n); mp_read(n); }
	g_variant_iter_free(it); g_variant_unref(r);
}
static void media_pick(void) {   /* main thread */
	int best = -1;
	for (int i = 0; i < npl; i++) if (PL[i].state == 1 && (best < 0 || PL[i].t > PL[best].t)) best = i;
	if (best < 0) for (int i = 0; i < npl; i++) if (PL[i].state == 2 && (best < 0 || PL[i].t > PL[best].t)) best = i;
	struct media_now n = { 0 };
	if (best >= 0) {
		struct mp *m = &PL[best]; n.on = true; n.state = m->state; n.prev = m->prev; n.next = m->next;
		snprintf(n.player, sizeof n.player, "%s", m->name); snprintf(n.title, sizeof n.title, "%s", m->title[0] ? m->title : m->ident);
		snprintf(n.artist, sizeof n.artist, "%s", m->artist); snprintf(n.art, sizeof n.art, "%s", m->art);
		snprintf(n.app, sizeof n.app, "%s", m->ident[0] ? m->ident : m->desktop); snprintf(n.desktop, sizeof n.desktop, "%s", m->desktop);
	}
	bool same = !memcmp(&n, &MEDIA, sizeof n);
	MEDIA = n;
	if (!same) { ui_notify_event(); lock_media_changed(); }
}
static int on_mpipe(int fd, uint32_t mask, void *data) {
	struct mp m;
	while (read(fd, &m, sizeof m) == sizeof m) {
		int k = -1; for (int i = 0; i < npl; i++) if (!strcmp(PL[i].name, m.name)) k = i;
		if (m.state < 0) { if (k >= 0) { PL[k] = PL[--npl]; } continue; }
		bool isnew = k < 0;
		if (k < 0) { if (npl == 6) { int o = 0; for (int i = 1; i < npl; i++) if (PL[i].t < PL[o].t) o = i; k = o; } else k = npl++; }
		bool changed = isnew || PL[k].state != m.state || strcmp(PL[k].title, m.title);
		m.t = changed || m.state == 1 ? now_ms() : PL[k].t;
		PL[k] = m;
	}
	media_pick();
	return 0;
}
/* the players' state files (tw_media.c), for a player the bus did not bring (another bus, no bus): every second */
static struct wl_event_source *mfile_timer;
static int mfile_scan(void *d) {
	const char *rd = getenv("XDG_RUNTIME_DIR");
	DIR *dir = rd ? opendir(rd) : NULL;
	bool seen[6] = { 0 }; bool changed = false;
	if (dir) {
		struct dirent *e;
		while ((e = readdir(dir))) {
			int pid; char extra;
			if (sscanf(e->d_name, "tabwiz-media-%d%c", &pid, &extra) != 1) continue;
			char path[512]; snprintf(path, sizeof path, "%s/%s", rd, e->d_name);
			if (kill(pid, 0) < 0) { unlink(path); continue; }
			char inst[32]; snprintf(inst, sizeof inst, ".instance%d", pid);
			bool onbus = false;
			for (int i = 0; i < npl; i++) { size_t l = strlen(PL[i].name), k = strlen(inst); if (l > k && !strcmp(PL[i].name + l - k, inst)) onbus = true; }
			if (onbus) continue;
			FILE *f = fopen(path, "r"); if (!f) continue;
			struct mp m = { 0 }; char line[420]; int pv = 0, nx = 0;
			snprintf(m.name, sizeof m.name, "file:%d", pid);
			char *dst[5] = { m.title, m.artist, m.art, m.ident, m.desktop }; size_t sz[5] = { sizeof m.title, sizeof m.artist, sizeof m.art, sizeof m.ident, sizeof m.desktop };
			if (fgets(line, sizeof line, f)) m.state = atoi(line);
			for (int i = 0; i < 5; i++) if (fgets(line, sizeof line, f)) { line[strcspn(line, "\n")] = 0; snprintf(dst[i], sz[i], "%s", line); }
			if (fgets(line, sizeof line, f)) sscanf(line, "%d %d", &pv, &nx);
			fclose(f);
			m.prev = pv; m.next = nx;
			int k = -1; for (int i = 0; i < npl; i++) if (!strcmp(PL[i].name, m.name)) k = i;
			bool isnew = k < 0;
			if (k < 0) { if (npl == 6) continue; k = npl++; }
			if (isnew || PL[k].state != m.state || strcmp(PL[k].title, m.title) || strcmp(PL[k].art, m.art)) changed = true;
			m.t = isnew || PL[k].state != m.state || strcmp(PL[k].title, m.title) || m.state == 1 ? now_ms() : PL[k].t;
			PL[k] = m; seen[k] = true;
		}
		closedir(dir);
	}
	for (int i = npl - 1; i >= 0; i--) if (!strncmp(PL[i].name, "file:", 5) && !seen[i]) { PL[i] = PL[--npl]; seen[i] = seen[npl]; changed = true; }
	if (changed) media_pick();
	wl_event_source_timer_update(mfile_timer, 1000);
	return 0;
}
void media_cmd(const char *method) {   /* any thread: GDBus is thread safe */
	if (MEDIA.on && !strncmp(MEDIA.player, "file:", 5)) {   /* a player without the bus: its command file */
		const char *rd = getenv("XDG_RUNTIME_DIR"); char path[300];
		snprintf(path, sizeof path, "%s/tabwiz-media-%s.cmd", rd ? rd : "/tmp", MEDIA.player + 5);
		FILE *f = fopen(path, "w"); if (f) { fprintf(f, "%s\n", method); fclose(f); }
		return;
	}
	if (!conn || !MEDIA.on) return;
	g_dbus_connection_call(conn, MEDIA.player, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", method, NULL, NULL, 0, 2000, NULL, NULL, NULL);
}

static void *bus_thread(void *d) {
	GMainContext *ctx = g_main_context_new();
	g_main_context_push_thread_default(ctx);
	GError *err = NULL;
	conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
	if (!conn) { wlr_log(WLR_ERROR, "notifications: no session bus (%s)", err ? err->message : "?"); return NULL; }
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(xml, NULL);
	g_dbus_connection_register_object(conn, "/org/freedesktop/Notifications", info->interfaces[0], &vtable, NULL, NULL, NULL);
	g_bus_own_name_on_connection(conn, "org.freedesktop.Notifications",
		G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_REPLACE, NULL, NULL, NULL, NULL);
	wlr_log(WLR_INFO, "notifications: serving org.freedesktop.Notifications");
	mpris_watch();
	GMainLoop *loop = g_main_loop_new(ctx, FALSE);
	g_main_loop_run(loop);
	return NULL;
}

static int find(uint32_t id) {
	for (int i = 0; i < n_notifs; i++) if (notifs[i].id == id) return i;
	return -1;
}
static void remove_at(int i) {
	if (notifs[i].img) cairo_surface_destroy(notifs[i].img);
	memmove(&notifs[i], &notifs[i + 1], (n_notifs - i - 1) * sizeof notifs[0]);
	n_notifs--;
}

static void emit_closed(uint32_t id, uint32_t reason) {
	if (conn) g_dbus_connection_emit_signal(conn, NULL, "/org/freedesktop/Notifications",
		"org.freedesktop.Notifications", "NotificationClosed", g_variant_new("(uu)", id, reason), NULL);
}

static int on_pipe(int fd, uint32_t mask, void *data) {
	struct ev e;
	while (read(fd, &e, sizeof e) == sizeof e) {
		int i = find(e.n.id);
		if (e.kind == EV_CLOSE) { if (i >= 0) { remove_at(i); emit_closed(e.n.id, 3); } continue; }
		if (i >= 0) remove_at(i);
		if (n_notifs == MAX_NOTIF) remove_at(MAX_NOTIF - 1);
		memmove(&notifs[1], &notifs[0], n_notifs * sizeof notifs[0]);
		notifs[0] = e.n;
		notifs[0].t = now_ms();
		notifs[0].img = icon_load(e.n.icon[0] ? e.n.icon : e.n.desktop, 40);
		if (!notifs[0].img && e.n.desktop[0]) { struct app *a = app_find(e.n.desktop); if (a) notifs[0].img = icon_load(a->icon, 40); }
		n_notifs++;
		wlr_log(WLR_INFO, "notification from %s: %s", e.n.app, e.n.summary);
	}
	ui_notify_event();
	return 0;
}

void notify_dismiss(int i, bool invoke_default) {
	if (i < 0 || i >= n_notifs) return;
	uint32_t id = notifs[i].id;
	if (invoke_default && notifs[i].has_default && conn)
		g_dbus_connection_emit_signal(conn, NULL, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
			"ActionInvoked", g_variant_new("(us)", id, "default"), NULL);
	remove_at(i);
	emit_closed(id, 2);
	ui_notify_event();
}
void notify_clear_all(void) {
	while (n_notifs) { uint32_t id = notifs[0].id; remove_at(0); emit_closed(id, 2); }
	ui_notify_event();
}

void notify_init(void) {
	if (pipe2(pipefd, O_CLOEXEC | O_NONBLOCK) < 0) return;
	if (pipe2(mpipe, O_CLOEXEC | O_NONBLOCK) == 0) wl_event_loop_add_fd(G.loop, mpipe[0], WL_EVENT_READABLE, on_mpipe, NULL);
	wl_event_loop_add_fd(G.loop, pipefd[0], WL_EVENT_READABLE, on_pipe, NULL);
	mfile_timer = wl_event_loop_add_timer(G.loop, mfile_scan, NULL);
	wl_event_source_timer_update(mfile_timer, 1500);
	pthread_t t;
	pthread_create(&t, NULL, bus_thread, NULL);
	pthread_detach(t);
}
