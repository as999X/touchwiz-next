/* libtw: video with GStreamer, pictures handed to cairo (appsink, scaled by GStreamer to the drawn size). */
#define _GNU_SOURCE
#include <unistd.h>
#include "tw_priv.h"
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tw_video {
	GstElement *pipe, *caps, *vol, *scale;
	pthread_mutex_t mx;
	cairo_surface_t *front; int fw, fh; bool newpic, post_pending;
	int want_w, want_h;      /* size asked from videoscale */
	int state; bool want_play, eos, buffering, started, live_audio; int buf_pct;
	char err[256];
	bool freed;
	int rot; bool mirror;   /* quarter turns clockwise, then a left-right mirror (cameras) */
	volatile long abufs;    /* sound buffers that reached the speaker side (0 after seconds: no sound) */
};

static void post_redraw(void *d) { struct tw_video *v = d; v->post_pending = false; tw_redraw(); }

static GstFlowReturn on_sample(GstAppSink *s, gpointer d) {
	struct tw_video *v = d;
	GstSample *smp = gst_app_sink_pull_sample(s); if (!smp) return GST_FLOW_OK;
	GstCaps *c = gst_sample_get_caps(smp); GstVideoInfo info;
	GstBuffer *b = gst_sample_get_buffer(smp); GstMapInfo m;
	if (c && gst_video_info_from_caps(&info, c) && gst_buffer_map(b, &m, GST_MAP_READ)) {
		int w = GST_VIDEO_INFO_WIDTH(&info), h = GST_VIDEO_INFO_HEIGHT(&info), st = GST_VIDEO_INFO_PLANE_STRIDE(&info, 0);
		pthread_mutex_lock(&v->mx);
		if (!v->front || v->fw != w || v->fh != h) {
			if (v->front) cairo_surface_destroy(v->front);
			v->front = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h); v->fw = w; v->fh = h;
		}
		unsigned char *dst = cairo_image_surface_get_data(v->front); int ds = cairo_image_surface_get_stride(v->front);
		cairo_surface_flush(v->front);
		for (int y = 0; y < h; y++) memcpy(dst + y * ds, m.data + y * st, (size_t)w * 4);
		cairo_surface_mark_dirty(v->front);
		v->newpic = true; v->started = true;
		bool post = !v->post_pending; v->post_pending = true;
		pthread_mutex_unlock(&v->mx);
		gst_buffer_unmap(b, &m);
		if (post) tw_post(post_redraw, v);
	}
	gst_sample_unref(smp);
	return GST_FLOW_OK;
}

struct busmsg { struct tw_video *v; int type; int pct; char err[256]; };
static void bus_main(void *d) {
	struct busmsg *m = d; struct tw_video *v = m->v;
	if (!v->freed) {
		if (m->type == 1) { v->eos = true; v->state = 2; }
		else if (m->type == 2) { v->state = -1; snprintf(v->err, sizeof v->err, "%s", m->err); tw_log("video error: %s", m->err); }
		else if (m->type == 3) {
			v->buf_pct = m->pct;
			if (m->pct < 100 && !v->buffering) { v->buffering = true; gst_element_set_state(v->pipe, GST_STATE_PAUSED); }
			else if (m->pct >= 100 && v->buffering) { v->buffering = false; if (v->want_play) gst_element_set_state(v->pipe, GST_STATE_PLAYING); }
		} else if (m->type == 4) { if (v->state == 0) v->state = 1; }
	}
	free(m); tw_redraw();
}
static GstBusSyncReply bus_sync(GstBus *bus, GstMessage *msg, gpointer d) {
	struct tw_video *v = d; struct busmsg *m = NULL;
	switch (GST_MESSAGE_TYPE(msg)) {
	case GST_MESSAGE_EOS: m = calloc(1, sizeof *m); m->type = 1; break;
	case GST_MESSAGE_ERROR: {
		GError *e = NULL; char *dbg = NULL; gst_message_parse_error(msg, &e, &dbg);
		m = calloc(1, sizeof *m); m->type = 2; snprintf(m->err, sizeof m->err, "%s", e ? e->message : "error");
		if (e) g_error_free(e);
		g_free(dbg); break;
	}
	case GST_MESSAGE_BUFFERING: { int p; gst_message_parse_buffering(msg, &p); m = calloc(1, sizeof *m); m->type = 3; m->pct = p; break; }
	case GST_MESSAGE_ASYNC_DONE: m = calloc(1, sizeof *m); m->type = 4; break;
	default: break;
	}
	if (m) { m->v = v; tw_post(bus_main, m); }
	gst_message_unref(msg);
	return GST_BUS_DROP;
}

static GstElement *video_bin(struct tw_video *v) {
	GstElement *bin = gst_bin_new(NULL);
	GstElement *q = gst_element_factory_make("queue", NULL), *cv = gst_element_factory_make("videoconvert", NULL),
		*sc = gst_element_factory_make("videoscale", NULL), *cf = gst_element_factory_make("capsfilter", NULL),
		*as = gst_element_factory_make("appsink", NULL);
	if (!q || !cv || !sc || !cf || !as) return NULL;
	g_object_set(sc, "add-borders", TRUE, NULL);
	GstCaps *c = gst_caps_from_string("video/x-raw,format=BGRx"); g_object_set(cf, "caps", c, NULL); gst_caps_unref(c);
	v->caps = cf; v->scale = sc;
	g_object_set(as, "sync", TRUE, "max-buffers", 2, "drop", TRUE, NULL);
	GstAppSinkCallbacks cb = { 0 }; cb.new_sample = on_sample;
	gst_app_sink_set_callbacks(GST_APP_SINK(as), &cb, v, NULL);
	gst_bin_add_many(GST_BIN(bin), q, cv, sc, cf, as, NULL);
	gst_element_link_many(q, sc, cv, cf, as, NULL);   /* scale first (in YUV, fewer bytes), then convert the small picture */
	GstPad *p = gst_element_get_static_pad(q, "sink");
	gst_element_add_pad(bin, gst_ghost_pad_new("sink", p)); gst_object_unref(p);
	return bin;
}

/* network sources speak as a browser (some servers refuse GStreamer's own user agent) */
static void on_source(GstElement *bin, GstElement *src, gpointer d) {
	if (g_object_class_find_property(G_OBJECT_GET_CLASS(src), "user-agent")) g_object_set(src, "user-agent", tw_user_agent(), NULL);
	if (g_object_class_find_property(G_OBJECT_GET_CLASS(src), "timeout")) g_object_set(src, "timeout", 20, NULL);
}

struct padctx { GstElement *target; const char *kind; };
static void on_pad(GstElement *dec, GstPad *pad, gpointer d) {
	struct padctx *c = d;
	GstCaps *caps = gst_pad_get_current_caps(pad); if (!caps) caps = gst_pad_query_caps(pad, NULL);
	const char *n = caps ? gst_structure_get_name(gst_caps_get_structure(caps, 0)) : "";
	if (g_str_has_prefix(n, c->kind)) {
		GstPad *sink = gst_element_get_static_pad(c->target, "sink");
		if (!gst_pad_is_linked(sink)) gst_pad_link(pad, sink);
		gst_object_unref(sink);
	}
	if (caps) gst_caps_unref(caps);
}

/* louder sound for quiet sources (YouTube is mastered at about -14 LUFS, quieter than the tablet's own sounds):
 * volume x gain, then a compressor that holds the peaks under full scale instead of clipping */
static double boost_gain = 1.0;
void tw_video_set_boost(double gain) { boost_gain = gain < 1 ? 1 : gain > 4 ? 4 : gain; }
static GstElement *boost_bin(void) {
	if (boost_gain <= 1.001) return NULL;
	GstElement *bin = gst_bin_new(NULL), *cv = gst_element_factory_make("audioconvert", NULL), *vl = gst_element_factory_make("volume", NULL),
		*dy = gst_element_factory_make("audiodynamic", NULL), *cv2 = gst_element_factory_make("audioconvert", NULL);
	if (!cv || !vl || !dy || !cv2) { if (cv) gst_object_unref(cv); if (vl) gst_object_unref(vl); if (dy) gst_object_unref(dy); if (cv2) gst_object_unref(cv2); gst_object_unref(bin); return NULL; }
	g_object_set(vl, "volume", boost_gain, NULL);
	gst_util_set_object_arg(G_OBJECT(dy), "mode", "compressor"); gst_util_set_object_arg(G_OBJECT(dy), "characteristics", "soft-knee");
	g_object_set(dy, "threshold", 0.75f, "ratio", 0.25f, NULL);
	/* 0.14: an audioconvert after the compressor too: audiodynamic only gives S16/F32, some sinks wanted another
	 * format and the sound stayed silent ("sometimes no sound") */
	gst_bin_add_many(GST_BIN(bin), cv, vl, dy, cv2, NULL); gst_element_link_many(cv, vl, dy, cv2, NULL);
	GstPad *sp = gst_element_get_static_pad(cv, "sink"), *op = gst_element_get_static_pad(cv2, "src");
	gst_element_add_pad(bin, gst_ghost_pad_new("sink", sp)); gst_element_add_pad(bin, gst_ghost_pad_new("src", op));
	gst_object_unref(sp); gst_object_unref(op);
	return bin;
}
static GstPadProbeReturn abuf_probe(GstPad *pad, GstPadProbeInfo *info, gpointer d) { ((struct tw_video *)d)->abufs++; return GST_PAD_PROBE_OK; }
static void count_audio(struct tw_video *v, GstElement *e, const char *pad) {
	GstPad *p = e ? gst_element_get_static_pad(e, pad) : NULL;
	if (p) { gst_pad_add_probe(p, GST_PAD_PROBE_TYPE_BUFFER, abuf_probe, v, NULL); gst_object_unref(p); }
}
long tw_video_audio_buffers(tw_video *v) { return v ? v->abufs : 0; }
tw_video *tw_video_new(const char *uri, const char *audio_uri) {
	static bool inited; if (!inited) { gst_init(NULL, NULL); inited = true; }
	struct tw_video *v = calloc(1, sizeof *v);
	pthread_mutex_init(&v->mx, NULL);
	GstElement *vb = video_bin(v);
	if (!vb) { snprintf(v->err, sizeof v->err, "GStreamer video elements missing"); v->state = -1; return v; }
	if (!strncmp(uri, "v4l2://", 7)) {
		/* a camera: marvell_ccic (this tablet) has no VIDIOC_QUERYBUF, so GStreamer's default (mmap) fails with
		 * "Failed to allocate required memory"; read() works. 800x600 keeps the copying light. */
		v->pipe = gst_pipeline_new(NULL);
		GstElement *src = gst_element_factory_make("v4l2src", NULL), *cf = gst_element_factory_make("capsfilter", NULL),
			*q = gst_element_factory_make("queue", NULL);
		if (!src || !cf || !q) { snprintf(v->err, sizeof v->err, "GStreamer v4l2 elements missing"); v->state = -1; return v; }
		/* goya-camera-share copies video0 to the shared /dev/video9 for every program: read it there (mmap works) */
		bool shared = !strcmp(uri + 7, "/dev/video0") && access("/run/goya/camera-shared", F_OK) == 0 && access("/dev/video9", R_OK) == 0;
		g_object_set(src, "device", shared ? "/dev/video9" : uri + 7, NULL);
		if (!shared && g_object_class_find_property(G_OBJECT_GET_CLASS(src), "io-mode")) gst_util_set_object_arg(G_OBJECT(src), "io-mode", "rw");
		const char *sz = getenv("TW_CAMERA_SIZE"); int cw = 800, chh = 600; if (sz) sscanf(sz, "%dx%d", &cw, &chh);
		GstCaps *caps = gst_caps_new_simple("video/x-raw", "width", G_TYPE_INT, cw, "height", G_TYPE_INT, chh, NULL);
		g_object_set(cf, "caps", caps, NULL); gst_caps_unref(caps);
		g_object_set(q, "max-size-buffers", 2, "leaky", 2, NULL);
		gst_bin_add_many(GST_BIN(v->pipe), src, cf, q, vb, NULL);
		if (!gst_element_link_many(src, cf, q, vb, NULL)) { snprintf(v->err, sizeof v->err, "camera: cannot link the pipeline"); v->state = -1; return v; }
	} else if (audio_uri) {
		v->pipe = gst_pipeline_new(NULL);
		GstElement *aq = gst_element_factory_make("queue", NULL), *ac = gst_element_factory_make("audioconvert", NULL),
			*ar = gst_element_factory_make("audioresample", NULL), *vol = gst_element_factory_make("volume", NULL),
			*as = gst_element_factory_make("autoaudiosink", NULL);
		GstElement *dv = gst_element_factory_make("uridecodebin", NULL), *da = gst_element_factory_make("uridecodebin", NULL);
		GstElement *bo = boost_bin();
		gst_bin_add_many(GST_BIN(v->pipe), vb, aq, ac, ar, vol, as, dv, da, NULL);
		if (bo) { gst_bin_add(GST_BIN(v->pipe), bo); gst_element_link_many(aq, ac, ar, vol, bo, as, NULL); }
		else gst_element_link_many(aq, ac, ar, vol, as, NULL);
		v->vol = vol; count_audio(v, vol, "src");
		g_object_set(dv, "uri", uri, "use-buffering", TRUE, NULL); g_object_set(da, "uri", audio_uri, "use-buffering", TRUE, NULL);
		struct padctx *pv = malloc(sizeof *pv), *pa = malloc(sizeof *pa);
		*pv = (struct padctx){ vb, "video" }; *pa = (struct padctx){ aq, "audio" };
		g_signal_connect(dv, "pad-added", G_CALLBACK(on_pad), pv);
		g_signal_connect(dv, "source-setup", G_CALLBACK(on_source), NULL); g_signal_connect(da, "source-setup", G_CALLBACK(on_source), NULL);
		g_signal_connect(da, "pad-added", G_CALLBACK(on_pad), pa);
	} else {
		v->pipe = gst_element_factory_make("playbin", NULL);
		g_object_set(v->pipe, "uri", uri, "video-sink", vb, NULL);
		GstElement *bo = boost_bin(); if (!bo) bo = gst_element_factory_make("identity", NULL);
		if (bo) { g_object_set(v->pipe, "audio-filter", bo, NULL); count_audio(v, bo, "src"); }
		g_signal_connect(v->pipe, "source-setup", G_CALLBACK(on_source), NULL);
		/* no subtitles, no visualisation: less work for the tablet */
		int flags; g_object_get(v->pipe, "flags", &flags, NULL); flags &= ~(1 << 2) & ~(1 << 3); flags |= 1 << 6;   /* native-video: our bin scales once, playsink adds no second scaler */
		g_object_set(v->pipe, "flags", flags, NULL);
	}
	GstBus *bus = gst_element_get_bus(v->pipe); gst_bus_set_sync_handler(bus, bus_sync, v, NULL); gst_object_unref(bus);
	v->want_play = true;
	gst_element_set_state(v->pipe, GST_STATE_PLAYING);
	return v;
}

static void free_later(void *d) {
	struct tw_video *v = d;
	if (v->front) cairo_surface_destroy(v->front);
	pthread_mutex_destroy(&v->mx); free(v);
}
static void stop_work(void *d) {
	struct tw_video *v = d;
	gst_element_set_state(v->pipe, GST_STATE_NULL);
	gst_object_unref(v->pipe);
}
void tw_video_free(tw_video *v) {
	if (!v) return;
	v->freed = true;
	if (v->pipe) tw_thread(stop_work, free_later, v);   /* stopping a network pipeline can take a moment */
	else free_later(v);
}

void tw_video_draw(tw_video *v, cairo_t *cr, tw_rect r) {
	cairo_save(cr); tw_fill_rect(cr, r, 0x000000);
	if (!v) { cairo_restore(cr); return; }
	/* ask GStreamer for a picture of the drawn size (videoscale keeps the aspect with black borders) */
	int ww = (int)r.w & ~1, hh = (int)r.h & ~1;
	if (v->rot & 1) { int t = ww; ww = hh; hh = t; }   /* turned a quarter: the picture is drawn across */
	if (v->caps && ww > 16 && hh > 16 && (ww != v->want_w || hh != v->want_h)) {
		v->want_w = ww; v->want_h = hh;
		char s[120]; snprintf(s, sizeof s, "video/x-raw,format=BGRx,width=%d,height=%d,pixel-aspect-ratio=1/1", ww, hh);
		GstCaps *c = gst_caps_from_string(s); g_object_set(v->caps, "caps", c, NULL); gst_caps_unref(c);
	}
	pthread_mutex_lock(&v->mx);
	if (v->front && (v->rot || v->mirror)) {
		double tw_ = (v->rot & 1) ? v->fh : v->fw, th = (v->rot & 1) ? v->fw : v->fh;
		double k = fmin(r.w / tw_, r.h / th);
		cairo_translate(cr, r.x + r.w / 2, r.y + r.h / 2);
		cairo_scale(cr, k, k);
		cairo_rotate(cr, v->rot * M_PI / 2);
		if (v->mirror) cairo_scale(cr, -1, 1);
		cairo_set_source_surface(cr, v->front, -v->fw / 2.0, -v->fh / 2.0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
		cairo_paint(cr);
	} else if (v->front) {
		double k = fmin(r.w / v->fw, r.h / v->fh);
		double dw = v->fw * k, dh = v->fh * k;
		cairo_translate(cr, round(r.x + (r.w - dw) / 2), round(r.y + (r.h - dh) / 2));
		if (fabs(k - 1) > 0.01) cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, v->front, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
		cairo_paint(cr);
	}
	v->newpic = false;
	pthread_mutex_unlock(&v->mx);
	cairo_restore(cr);
}
void tw_video_play(tw_video *v, bool on) {
	if (!v || !v->pipe) return;
	v->want_play = on;
	if (v->eos && on) { tw_video_seek(v, 0); v->eos = false; v->state = 1; }
	if (!v->buffering) gst_element_set_state(v->pipe, on ? GST_STATE_PLAYING : GST_STATE_PAUSED);
}
bool tw_video_playing(tw_video *v) { return v && v->want_play && !v->eos; }
double tw_video_pos(tw_video *v) { gint64 p = 0; if (v && v->pipe && gst_element_query_position(v->pipe, GST_FORMAT_TIME, &p)) return p / 1e9; return 0; }
double tw_video_len(tw_video *v) { gint64 d = 0; if (v && v->pipe && gst_element_query_duration(v->pipe, GST_FORMAT_TIME, &d)) return d / 1e9; return 0; }
void tw_video_seek(tw_video *v, double s) {
	if (!v || !v->pipe) return;
	gst_element_seek_simple(v->pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, (gint64)(s * 1e9));
}
double tw_video_buffered(tw_video *v) {
	if (!v || !v->pipe) return 0;
	GstQuery *q = gst_query_new_buffering(GST_FORMAT_PERCENT); double f = 0;
	if (gst_element_query(v->pipe, q)) { gint64 start, stop; gst_query_parse_buffering_range(q, NULL, &start, &stop, NULL); if (stop > 0) f = stop / (double)GST_FORMAT_PERCENT_MAX; }
	gst_query_unref(q); return f;
}
int tw_video_state(tw_video *v) { return v ? v->state : -1; }
const char *tw_video_error(tw_video *v) { return v ? v->err : ""; }
bool tw_video_started(tw_video *v) { return v && v->started; }
void tw_video_volume(tw_video *v, double vol) {
	if (!v || !v->pipe) return;
	if (v->vol) g_object_set(v->vol, "volume", vol, NULL); else g_object_set(v->pipe, "volume", vol, NULL);
}

/* the video's own size (square pixels), 0 until known */
bool tw_video_size(tw_video *v, int *w, int *h) {
	*w = *h = 0;
	if (!v || !v->scale) return false;
	GstPad *p = gst_element_get_static_pad(v->scale, "sink"); if (!p) return false;
	GstCaps *c = gst_pad_get_current_caps(p); gst_object_unref(p);
	if (!c) return false;
	GstVideoInfo info; bool ok = gst_video_info_from_caps(&info, c); gst_caps_unref(c);
	if (!ok) return false;
	*w = GST_VIDEO_INFO_WIDTH(&info) * GST_VIDEO_INFO_PAR_N(&info) / (GST_VIDEO_INFO_PAR_D(&info) ? GST_VIDEO_INFO_PAR_D(&info) : 1);
	*h = GST_VIDEO_INFO_HEIGHT(&info);
	return *w > 0 && *h > 0;
}

cairo_surface_t *tw_video_snapshot(tw_video *v) {
	if (!v) return NULL;
	pthread_mutex_lock(&v->mx);
	cairo_surface_t *c = NULL;
	if (v->front) {
		int cw = (v->rot & 1) ? v->fh : v->fw, ch = (v->rot & 1) ? v->fw : v->fh;
		c = cairo_image_surface_create(CAIRO_FORMAT_RGB24, cw, ch);
		cairo_t *cr = cairo_create(c);
		cairo_translate(cr, cw / 2.0, ch / 2.0); cairo_rotate(cr, v->rot * M_PI / 2); if (v->mirror) cairo_scale(cr, -1, 1);
		cairo_set_source_surface(cr, v->front, -v->fw / 2.0, -v->fh / 2.0); cairo_paint(cr); cairo_destroy(cr);
	}
	pthread_mutex_unlock(&v->mx);
	return c;
}

void tw_video_orient(tw_video *v, int quarter_turns, bool mirror) {
	if (!v) return;
	pthread_mutex_lock(&v->mx); v->rot = ((quarter_turns % 4) + 4) % 4; v->mirror = mirror; v->want_w = v->want_h = 0; pthread_mutex_unlock(&v->mx);
}
