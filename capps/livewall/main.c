/* goya-livewall SRC WIDTH HEIGHT - a live wallpaper for the lock screen: raw pictures (BGRx, WIDTH x HEIGHT,
 * 4 bytes a pixel) on stdout, in time, forever, until the desktop closes the pipe.
 * SRC is either a folder of TabWizDE's own looping pictures (0000.jpg ... + "fps"), or one of the user's videos
 * (any format GStreamer plays; the sound is not decoded, at most 20 pictures a second, looped). The picture fills
 * the screen (cut to its shape, then scaled). */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* a value for gst_parse_launch: in double quotes, \ and " escaped */
static gchar *pq(const char *v) {
	GString *g = g_string_new("\"");
	for (; *v; v++) { if (*v == '"' || *v == '\\') g_string_append_c(g, '\\'); g_string_append_c(g, *v); }
	g_string_append_c(g, '"'); return g_string_free(g, FALSE);
}
static gboolean write_all(const guint8 *p, gsize n) {
	while (n) { ssize_t w = write(1, p, n); if (w <= 0) return FALSE; p += w; n -= w; }
	return TRUE;
}

int main(int argc, char **argv) {
	if (argc < 4) { fprintf(stderr, "usage: goya-livewall SRC WIDTH HEIGHT\n"); return 2; }
	signal(SIGPIPE, SIG_IGN);
	gst_init(&argc, &argv);
	const char *src = argv[1]; int W = atoi(argv[2]), H = atoi(argv[3]);
	if (W < 16 || H < 16) return 2;
	struct stat st; if (stat(src, &st)) { perror(src); return 1; }
	gchar *tail = g_strdup_printf(
		"videoconvert ! aspectratiocrop aspect-ratio=%d/%d ! videoscale ! video/x-raw,format=BGRx,width=%d,height=%d,pixel-aspect-ratio=1/1 ! "
		"appsink name=s sync=true max-buffers=2 drop=true", W, H, W, H);
	gchar *desc;
	if (S_ISDIR(st.st_mode)) {
		int fps = 16; char fp[4200]; snprintf(fp, sizeof fp, "%s/fps", src);
		FILE *f = fopen(fp, "r"); if (f) { if (fscanf(f, "%d", &fps) != 1) fps = 16; fclose(f); }
		if (fps < 1 || fps > 60) fps = 16;
		gchar *loc = g_strdup_printf("%s/%%04d.jpg", src), *lq = pq(loc);
		desc = g_strdup_printf("multifilesrc location=%s loop=true caps=image/jpeg,framerate=%d/1 ! jpegdec ! %s", lq, fps, tail);
		g_free(loc); g_free(lq);
	} else {
		gchar *uri = gst_filename_to_uri(src, NULL), *uq = pq(uri);
		desc = g_strdup_printf("uridecodebin uri=%s caps=video/x-raw expose-all-streams=false ! videorate max-rate=20 ! %s", uq, tail);
		g_free(uri); g_free(uq);
	}
	GError *err = NULL;
	GstElement *pipe = gst_parse_launch(desc, &err);
	g_free(desc); g_free(tail);
	if (!pipe) { fprintf(stderr, "goya-livewall: %s\n", err ? err->message : "no pipeline"); return 1; }
	GstAppSink *sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipe), "s"));
	gst_element_set_state(pipe, GST_STATE_PLAYING);
	gsize frame = (gsize)W * H * 4;
	GstBus *bus = gst_element_get_bus(pipe);
	for (;;) {
		GstSample *s = gst_app_sink_pull_sample(sink);
		if (!s) {
			GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
			if (m) { GError *e = NULL; gst_message_parse_error(m, &e, NULL); fprintf(stderr, "goya-livewall: %s\n", e ? e->message : "error"); return 1; }
			if (!gst_app_sink_is_eos(sink)) return 1;
			/* the end of the video: from the start again */
			if (!gst_element_seek_simple(pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0)) return 1;
			continue;
		}
		GstBuffer *b = gst_sample_get_buffer(s); GstMapInfo mi;
		gboolean ok = TRUE;
		if (b && gst_buffer_map(b, &mi, GST_MAP_READ)) {
			if (mi.size >= frame) ok = write_all(mi.data, frame);
			gst_buffer_unmap(b, &mi);
		}
		gst_sample_unref(s);
		if (!ok) break;   /* the desktop does not want more */
	}
	gst_element_set_state(pipe, GST_STATE_NULL);
	return 0;
}
