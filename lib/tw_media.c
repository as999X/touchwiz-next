/* MPRIS for TabWizDE's apps: "this app plays sound", with its title, picture and Previous / Play-Pause / Next.
 * The desktop shows it on the lock screen and in the notification panel (as Android does); other desktops (Phosh,
 * XFCE) and headset buttons see it too. GDBus runs in its own thread; actions come back on the main thread. */
#define _GNU_SOURCE
#include "tw.h"
#include <gio/gio.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static const char *XML =
	"<node><interface name='org.mpris.MediaPlayer2'>"
	"<method name='Raise'/><method name='Quit'/>"
	"<property name='CanQuit' type='b' access='read'/><property name='CanRaise' type='b' access='read'/>"
	"<property name='HasTrackList' type='b' access='read'/><property name='Identity' type='s' access='read'/>"
	"<property name='DesktopEntry' type='s' access='read'/>"
	"<property name='SupportedUriSchemes' type='as' access='read'/><property name='SupportedMimeTypes' type='as' access='read'/>"
	"</interface><interface name='org.mpris.MediaPlayer2.Player'>"
	"<method name='Next'/><method name='Previous'/><method name='Pause'/><method name='PlayPause'/><method name='Stop'/><method name='Play'/>"
	"<method name='Seek'><arg type='x' direction='in'/></method>"
	"<method name='SetPosition'><arg type='o' direction='in'/><arg type='x' direction='in'/></method>"
	"<method name='OpenUri'><arg type='s' direction='in'/></method>"
	"<signal name='Seeked'><arg type='x'/></signal>"
	"<property name='PlaybackStatus' type='s' access='read'/><property name='Rate' type='d' access='read'/>"
	"<property name='Metadata' type='a{sv}' access='read'/><property name='Volume' type='d' access='read'/>"
	"<property name='Position' type='x' access='read'/><property name='MinimumRate' type='d' access='read'/>"
	"<property name='MaximumRate' type='d' access='read'/><property name='CanGoNext' type='b' access='read'/>"
	"<property name='CanGoPrevious' type='b' access='read'/><property name='CanPlay' type='b' access='read'/>"
	"<property name='CanPause' type='b' access='read'/><property name='CanSeek' type='b' access='read'/>"
	"<property name='CanControl' type='b' access='read'/>"
	"</interface></node>";

static struct {
	pthread_mutex_t mx; GMainContext *ctx; GDBusConnection *conn; bool started, owned;
	char title[256], artist[256], art[300], ident[96], desktop[96]; int state; bool prev, next; unsigned track;
	void (*cb)(const char *);
} M = { .mx = PTHREAD_MUTEX_INITIALIZER };

static GVariant *metadata(void) {
	GVariantBuilder b; g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	char tid[96]; snprintf(tid, sizeof tid, "/org/tabwiz/track/%u", M.track);
	g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path(tid));
	g_variant_builder_add(&b, "{sv}", "xesam:title", g_variant_new_string(M.title));
	if (M.artist[0]) { const char *a[] = { M.artist, NULL }; g_variant_builder_add(&b, "{sv}", "xesam:artist", g_variant_new_strv(a, 1)); }
	if (M.art[0]) { char u[340]; snprintf(u, sizeof u, "file://%s", M.art); g_variant_builder_add(&b, "{sv}", "mpris:artUrl", g_variant_new_string(u)); }
	return g_variant_builder_end(&b);
}
static const char *status(void) { return M.state == 1 ? "Playing" : M.state == 2 ? "Paused" : "Stopped"; }
static GVariant *get_prop(GDBusConnection *c, const gchar *s, const gchar *p, const gchar *iface, const gchar *name, GError **e, gpointer d) {
	pthread_mutex_lock(&M.mx); GVariant *v = NULL;
	if (!strcmp(name, "CanQuit") || !strcmp(name, "CanRaise") || !strcmp(name, "HasTrackList") || !strcmp(name, "CanSeek")) v = g_variant_new_boolean(FALSE);
	else if (!strcmp(name, "Identity")) v = g_variant_new_string(M.ident);
	else if (!strcmp(name, "DesktopEntry")) v = g_variant_new_string(M.desktop);
	else if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes")) v = g_variant_new_strv(NULL, 0);
	else if (!strcmp(name, "PlaybackStatus")) v = g_variant_new_string(status());
	else if (!strcmp(name, "Rate") || !strcmp(name, "MinimumRate") || !strcmp(name, "MaximumRate") || !strcmp(name, "Volume")) v = g_variant_new_double(1.0);
	else if (!strcmp(name, "Metadata")) v = metadata();
	else if (!strcmp(name, "Position")) v = g_variant_new_int64(0);
	else if (!strcmp(name, "CanGoNext")) v = g_variant_new_boolean(M.next);
	else if (!strcmp(name, "CanGoPrevious")) v = g_variant_new_boolean(M.prev);
	else if (!strcmp(name, "CanPlay") || !strcmp(name, "CanPause") || !strcmp(name, "CanControl")) v = g_variant_new_boolean(M.state != 0);
	pthread_mutex_unlock(&M.mx);
	return v;
}
static void run_action(void *a) { if (M.cb) M.cb(a); tw_redraw(); }
static void call(GDBusConnection *c, const gchar *s, const gchar *p, const gchar *iface, const gchar *method, GVariant *params, GDBusMethodInvocation *inv, gpointer d) {
	static const char *acts[] = { "Next", "Previous", "Pause", "PlayPause", "Stop", "Play" };
	for (size_t i = 0; i < sizeof acts / sizeof *acts; i++) if (!strcmp(method, acts[i])) tw_post(run_action, (void *)acts[i]);
	g_dbus_method_invocation_return_value(inv, NULL);
}
static const GDBusInterfaceVTable vt = { call, get_prop, NULL };
static gboolean emit(gpointer d) {   /* PropertiesChanged on the Player (bus thread) */
	if (!M.conn) return G_SOURCE_REMOVE;
	GVariantBuilder ch; g_variant_builder_init(&ch, G_VARIANT_TYPE("a{sv}"));
	pthread_mutex_lock(&M.mx);
	g_variant_builder_add(&ch, "{sv}", "PlaybackStatus", g_variant_new_string(status()));
	g_variant_builder_add(&ch, "{sv}", "Metadata", metadata());
	g_variant_builder_add(&ch, "{sv}", "CanGoNext", g_variant_new_boolean(M.next));
	g_variant_builder_add(&ch, "{sv}", "CanGoPrevious", g_variant_new_boolean(M.prev));
	g_variant_builder_add(&ch, "{sv}", "CanPlay", g_variant_new_boolean(M.state != 0));
	g_variant_builder_add(&ch, "{sv}", "CanPause", g_variant_new_boolean(M.state != 0));
	pthread_mutex_unlock(&M.mx);
	g_dbus_connection_emit_signal(M.conn, NULL, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "PropertiesChanged",
		g_variant_new("(sa{sv}as)", "org.mpris.MediaPlayer2.Player", &ch, NULL), NULL);
	return G_SOURCE_REMOVE;
}
static void *bus_thread(void *d) {
	g_main_context_push_thread_default(M.ctx);
	M.conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (M.conn) {
		GDBusNodeInfo *ni = g_dbus_node_info_new_for_xml(XML, NULL);
		g_dbus_connection_register_object(M.conn, "/org/mpris/MediaPlayer2", ni->interfaces[0], &vt, NULL, NULL, NULL);
		g_dbus_connection_register_object(M.conn, "/org/mpris/MediaPlayer2", ni->interfaces[1], &vt, NULL, NULL, NULL);
		char name[200]; snprintf(name, sizeof name, "org.mpris.MediaPlayer2.tabwiz_%s.instance%d", M.desktop, (int)getpid());
		for (char *p = name + 23; *p; p++) if (*p == '-') *p = '_';
		g_bus_own_name_on_connection(M.conn, name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
	}
	GMainLoop *loop = g_main_loop_new(M.ctx, FALSE); g_main_loop_run(loop);
	return NULL;
}
/* the same state as a small file in the runtime folder, read by the desktop when the player is not on its bus (the
 * lock screen's music card did not show on the tablet); the desktop's buttons come back in "<file>.cmd" */
static char sfile[300];
static void sfile_name(void) {
	if (sfile[0]) return;
	const char *rd = getenv("XDG_RUNTIME_DIR");
	snprintf(sfile, sizeof sfile, "%s/tabwiz-media-%d", rd ? rd : "/tmp", (int)getpid());
}
static void sfile_gone(void) { if (sfile[0]) { unlink(sfile); char c[320]; snprintf(c, sizeof c, "%s.cmd", sfile); unlink(c); } }
static void sfile_write(void) {   /* M.mx held */
	sfile_name();
	char tmp[320]; snprintf(tmp, sizeof tmp, "%s.new", sfile);
	FILE *f = fopen(tmp, "w"); if (!f) return;
	fprintf(f, "%d\n%s\n%s\n%s\n%s\n%s\n%d %d\n", M.state, M.title, M.artist, M.art, M.ident, M.desktop, M.prev, M.next);
	fclose(f); rename(tmp, sfile);
}
void tw_media_poll(void) {   /* main thread: a button pressed on the lock screen or in the panel */
	if (!sfile[0] || !M.cb) return;
	char c[320]; snprintf(c, sizeof c, "%s.cmd", sfile);
	FILE *f = fopen(c, "r"); if (!f) return;
	char a[32] = ""; if (fgets(a, sizeof a, f)) a[strcspn(a, "\n")] = 0;
	fclose(f); unlink(c);
	static const char *acts[] = { "Next", "Previous", "Pause", "PlayPause", "Stop", "Play" };
	for (size_t i = 0; i < sizeof acts / sizeof *acts; i++) if (!strcmp(a, acts[i])) { M.cb(acts[i]); tw_redraw(); }
}
void tw_media_set(const char *title, const char *artist, cairo_surface_t *art, int state, bool prev, bool next, void (*cb)(const char *action)) {
	pthread_mutex_lock(&M.mx);
	if (!M.started) {
		M.started = true; M.ctx = g_main_context_new();
		snprintf(M.desktop, sizeof M.desktop, "%s", tw_app_id());
		snprintf(M.ident, sizeof M.ident, "%s", tw_app_title());
		pthread_t t; pthread_create(&t, NULL, bus_thread, NULL); pthread_detach(t);
		atexit(sfile_gone);
	}
	bool newtrack = strcmp(M.title, title ? title : "");
	snprintf(M.title, sizeof M.title, "%s", title ? title : ""); snprintf(M.artist, sizeof M.artist, "%s", artist ? artist : "");
	if (newtrack) M.track++;
	if (art) {   /* the picture as a file the desktop can read */
		const char *rd = getenv("XDG_RUNTIME_DIR");
		snprintf(M.art, sizeof M.art, "%s/tw-media-%d-%u.png", rd ? rd : "/tmp", (int)getpid(), M.track % 2);
		cairo_surface_write_to_png(art, M.art);
	} else if (newtrack) M.art[0] = 0;
	M.state = state; M.prev = prev; M.next = next; M.cb = cb;
	sfile_write();
	pthread_mutex_unlock(&M.mx);
	g_main_context_invoke(M.ctx, emit, NULL);
}
void tw_media_clear(void) {
	if (!M.started) return;
	pthread_mutex_lock(&M.mx); M.state = 0; M.title[0] = 0; M.artist[0] = 0; M.art[0] = 0; sfile_gone(); pthread_mutex_unlock(&M.mx);
	g_main_context_invoke(M.ctx, emit, NULL);
}
