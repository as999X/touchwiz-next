/* AllShare Play inside the desktop: the screen (or one app) for any browser on the same Wi-Fi, and the browser can
 * control the tablet (touch with the mouse or finger, the PC keyboard types on the tablet).
 * Made to be smooth (up to 60 pictures a second) on a slow tablet:
 *  - the picture is read from the frame the desktop has just drawn (no grim, no second process), only while someone
 *    watches and only when something changed;
 *  - only the part that changed is read and sent (a "tile"); the browser paints it into its copy of the screen;
 *  - turning upright, making smaller and the JPEG are done by two threads in turns, while the desktop draws on.
 * Viewers: http://IP:8080/ (the page: tiles on a canvas, with the controls), /stream.mjpg (whole pictures, VLC and
 * older browsers), /frame.jpg (one picture: old TV browsers reload it).
 * The AllShare Play app talks to this over $XDG_RUNTIME_DIR/goya-cast.sock: one line, one JSON answer. */
#include "goya.h"
#include <arpa/inet.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <jpeglib.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pixman.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/util/box.h>
#include <wlr/util/transform.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_seat.h>
#include <spawn.h>
#include <sys/wait.h>

#include "cast_page.h"

enum { OFF, SCREEN, APP };
#define RING 128
typedef struct { unsigned seq; unsigned char *jpg; unsigned long len; int x, y, w, h, fw, fh; bool full; } tile;
typedef struct {
	void *px; int stride; uint32_t fmt; struct wlr_box pb;   /* what was read (physical, buffer pixels) */
	double m[2][2], off[2];                                   /* tile pixel centre -> raw pixel */
	int dx, dy, dw, dh, fw, fh, quality; bool full; unsigned seq;
} job;
static struct {
	int mode; char app[128]; bool control; int sharp, fps_cap, port, srv, ctl, workers;
	pthread_mutex_t mx; pthread_cond_t work_cv, pub_cv;
	job q[4]; int nq, busy; unsigned next_seq, pub_seq;
	tile ring[RING];
	unsigned char *full; unsigned long flen; unsigned full_seq; int fw, fh;
	pixman_region32_t dmg; bool dmg_all, need_full;           /* main thread */
	struct wlr_buffer *last; struct wl_event_source *timer;   /* main thread */
	double seen, mjpeg_seen, last_cap, fps_t; int fps_n; double fps;
	char viewers[8][48]; double viewer_t[8];
	struct wl_listener commit;
	int in_pipe[2];
	/* 0.13: the sound goes to the viewers only (a sink of its own), the clipboard both ways */
	bool sound, clip; char *clip_text; unsigned clip_seq; char *clip_in; struct wl_listener sel;
} C = { .sound = true, .mx = PTHREAD_MUTEX_INITIALIZER, .work_cv = PTHREAD_COND_INITIALIZER, .pub_cv = PTHREAD_COND_INITIALIZER,
	.control = true, .srv = -1, .ctl = -1, .fps_cap = 60 };

static double c_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static uint32_t msec(void) { return (uint32_t)now_ms(); }
static bool watched(void) { return c_now() - C.seen < 4000; }
static void poke(char c) { if (write(C.in_pipe[1], &c, 1) < 0) {} }   /* wake the desktop's main loop (non-blocking) */

/* ------------------------------------------------------------------ what is shared: the box on the screen (logical) */
static bool share_box(struct wlr_box *b) {
	if (C.mode == SCREEN) { *b = (struct wlr_box){ 0, 0, G.W, G.H }; return true; }
	if (C.mode == APP) { bool vis; return view_box_by_id(C.app, b, &vis) && vis; }
	return false;
}
static double scale_for(const struct wlr_box *s) { return fmin(1.0, (C.sharp ? 1024.0 : 800.0) / fmax(s->width, s->height)); }

/* ------------------------------------------------------------------ capture (main thread) */
static void need_frame(void) {   /* a whole picture now, even if nothing moves (a new viewer, another app) */
	C.need_full = true;
	if (!G.scene_output || !G.output) return;
	wlr_damage_ring_add_whole(&G.scene_output->damage_ring);
	wlr_output_schedule_frame(G.output);
}
static void capture(void) {
	struct wlr_output *o = G.output; if (!o || !C.last) return;
	struct wlr_box S; if (!share_box(&S)) return;
	int ow, oh; wlr_output_transformed_resolution(o, &ow, &oh);
	struct wlr_box clip = { 0, 0, ow, oh }; if (!wlr_box_intersection(&S, &S, &clip)) return;
	enum wl_output_transform tf = o->transform, inv = wlr_output_transform_invert(tf);
	double k = scale_for(&S); int fw = (int)lround(S.width * k), fh = (int)lround(S.height * k);
	struct wlr_box SP; wlr_box_transform(&SP, &S, inv, ow, oh);   /* the shared box in buffer pixels */
	/* which part: the changed part, or all of it */
	bool full = C.need_full || C.dmg_all || c_now() - C.mjpeg_seen < 3000;
	struct wlr_box rd = SP;
	int dx = 0, dy = 0, dw = fw, dh = fh;
	if (!full) {
		pixman_box32_t *e = pixman_region32_extents(&C.dmg);
		struct wlr_box db = { e->x1, e->y1, e->x2 - e->x1, e->y2 - e->y1 };
		if (!wlr_box_intersection(&db, &db, &SP)) { pixman_region32_clear(&C.dmg); return; }
		if ((double)db.width * db.height > 0.6 * SP.width * SP.height) full = true;
		else {
			struct wlr_box lb; wlr_box_transform(&lb, &db, tf, o->width, o->height);   /* back to logical */
			int x0 = (int)floor((lb.x - S.x) * k) - 1, y0 = (int)floor((lb.y - S.y) * k) - 1;
			int x1 = (int)ceil((lb.x + lb.width - S.x) * k) + 1, y1 = (int)ceil((lb.y + lb.height - S.y) * k) + 1;
			x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > fw ? fw : x1; y1 = y1 > fh ? fh : y1;
			if (x1 <= x0 || y1 <= y0) { pixman_region32_clear(&C.dmg); return; }
			dx = x0; dy = y0; dw = x1 - x0; dh = y1 - y0;
			struct wlr_box need = { S.x + (int)floor(dx / k) - 2, S.y + (int)floor(dy / k) - 2, (int)ceil(dw / k) + 4, (int)ceil(dh / k) + 4 };
			if (!wlr_box_intersection(&need, &need, &S)) return;
			wlr_box_transform(&rd, &need, inv, ow, oh);
			if (!wlr_box_intersection(&rd, &rd, &SP)) return;
		}
	}
	struct wlr_texture *t = wlr_texture_from_buffer(G.renderer, C.last); if (!t) return;
	uint32_t fmt = wlr_texture_preferred_read_format(t);
	if (fmt != DRM_FORMAT_XRGB8888 && fmt != DRM_FORMAT_ARGB8888 && fmt != DRM_FORMAT_XBGR8888 && fmt != DRM_FORMAT_ABGR8888) fmt = DRM_FORMAT_XRGB8888;
	int stride = rd.width * 4; void *px = malloc((size_t)stride * rd.height);
	bool ok = px && wlr_texture_read_pixels(t, &(struct wlr_texture_read_pixels_options){ .data = px, .format = fmt, .stride = stride, .src_box = rd });
	wlr_texture_destroy(t);
	if (!ok) { free(px); return; }
	/* logical -> buffer pixel: three unit boxes give the turn (A) and the shift (t0) */
	struct wlr_box b0, b1, b2, u0 = { 0, 0, 1, 1 }, u1 = { 1, 0, 1, 1 }, u2 = { 0, 1, 1, 1 };
	wlr_box_transform(&b0, &u0, inv, ow, oh); wlr_box_transform(&b1, &u1, inv, ow, oh); wlr_box_transform(&b2, &u2, inv, ow, oh);
	double ax = b1.x - b0.x, ay = b1.y - b0.y, bx = b2.x - b0.x, by = b2.y - b0.y;
	double t0x = b0.x + 0.5 - 0.5 * (ax + bx), t0y = b0.y + 0.5 - 0.5 * (ay + by);
	/* tile pixel centre c -> logical S + (D + c) / k -> buffer A*l + t0 -> raw (minus rd) */
	double lx = S.x + dx / k, ly = S.y + dy / k;
	job j = { .px = px, .stride = stride, .fmt = fmt, .pb = rd, .dx = dx, .dy = dy, .dw = dw, .dh = dh, .fw = fw, .fh = fh, .full = full,
		.quality = C.sharp ? 80 : 62 };
	j.m[0][0] = ax / k; j.m[0][1] = bx / k; j.m[1][0] = ay / k; j.m[1][1] = by / k;
	j.off[0] = ax * lx + bx * ly + t0x - rd.x; j.off[1] = ay * lx + by * ly + t0y - rd.y;
	pthread_mutex_lock(&C.mx);
	j.seq = C.next_seq++; C.q[C.nq++] = j; C.busy++;
	pthread_cond_signal(&C.work_cv);
	pthread_mutex_unlock(&C.mx);
	C.last_cap = c_now(); C.need_full = false; C.dmg_all = false; pixman_region32_clear(&C.dmg);
}
static bool pending(void) { return C.need_full || C.dmg_all || pixman_region32_not_empty(&C.dmg); }
/* capture when a thread is free and the pace allows it; otherwise later */
static void try_capture(void) {
	if (!C.mode || !C.last || !pending()) return;
	if (!watched()) { pixman_region32_clear(&C.dmg); return; }
	pthread_mutex_lock(&C.mx); bool free_ = C.busy < C.workers; pthread_mutex_unlock(&C.mx);
	if (!free_) return;   /* a thread that finishes pokes 'c' */
	double gap = 1000.0 / C.fps_cap, wait = C.last_cap + gap - c_now();
	if (wait > 1) { wl_event_source_timer_update(C.timer, (int)ceil(wait)); return; }
	capture();
}
static int timer_cb(void *d) { try_capture(); return 0; }
static void on_commit(struct wl_listener *l, void *d) {
	const struct wlr_output_event_commit *e = d;
	if (!(e->state->committed & WLR_OUTPUT_STATE_BUFFER) || !e->state->buffer) return;
	if (!C.mode || !watched()) { pixman_region32_clear(&C.dmg); if (C.last) { wlr_buffer_unlock(C.last); C.last = NULL; } return; }
	if (e->state->committed & WLR_OUTPUT_STATE_DAMAGE) pixman_region32_union(&C.dmg, &C.dmg, &e->state->damage);
	else C.dmg_all = true;
	if (C.last) wlr_buffer_unlock(C.last);
	C.last = wlr_buffer_lock(e->state->buffer);   /* the newest picture: read from it when a thread is free */
	try_capture();
}

/* ------------------------------------------------------------------ the encoder threads */
static void *encoder(void *a) {
	(void)a;
	for (;;) {
		pthread_mutex_lock(&C.mx);
		while (!C.nq) pthread_cond_wait(&C.work_cv, &C.mx);
		job j = C.q[0]; memmove(&C.q[0], &C.q[1], (--C.nq) * sizeof j);
		pthread_mutex_unlock(&C.mx);
		bool bgr = j.fmt == DRM_FORMAT_XBGR8888 || j.fmt == DRM_FORMAT_ABGR8888;
		pixman_format_code_t pf = bgr ? PIXMAN_x8b8g8r8 : PIXMAN_x8r8g8b8;
		pixman_image_t *src = pixman_image_create_bits(pf, j.pb.width, j.pb.height, j.px, j.stride);
		uint32_t *out = malloc((size_t)j.dw * j.dh * 4);
		pixman_image_t *dst = pixman_image_create_bits(pf, j.dw, j.dh, out, j.dw * 4);
		struct pixman_f_transform ft = { { { j.m[0][0], j.m[0][1], j.off[0] }, { j.m[1][0], j.m[1][1], j.off[1] }, { 0, 0, 1 } } };
		/* pixman maps the tile's pixel centres (u + 0.5) to the source: the job's matrix is made for exactly that */
		struct pixman_transform pt; pixman_transform_from_pixman_f_transform(&pt, &ft);
		pixman_image_set_transform(src, &pt);
		bool scaled = fabs(fabs(j.m[0][0]) + fabs(j.m[0][1]) - 1) > 0.01;
		pixman_image_set_filter(src, scaled ? PIXMAN_FILTER_BILINEAR : PIXMAN_FILTER_NEAREST, NULL, 0);
		pixman_image_set_repeat(src, PIXMAN_REPEAT_PAD);
		pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, 0, 0, j.dw, j.dh);
		pixman_image_unref(src); pixman_image_unref(dst); free(j.px);
		struct jpeg_compress_struct cj; struct jpeg_error_mgr je; unsigned char *mem = NULL; unsigned long mlen = 0;
		cj.err = jpeg_std_error(&je); jpeg_create_compress(&cj); jpeg_mem_dest(&cj, &mem, &mlen);
		cj.image_width = j.dw; cj.image_height = j.dh; cj.input_components = 4; cj.in_color_space = bgr ? JCS_EXT_RGBX : JCS_EXT_BGRX;
		jpeg_set_defaults(&cj); jpeg_set_quality(&cj, j.quality, TRUE); cj.dct_method = JDCT_IFAST;
		jpeg_start_compress(&cj, TRUE);
		while (cj.next_scanline < cj.image_height) { JSAMPROW row = (JSAMPROW)(out + (size_t)cj.next_scanline * j.dw); jpeg_write_scanlines(&cj, &row, 1); }
		jpeg_finish_compress(&cj); jpeg_destroy_compress(&cj); free(out);
		/* publish in the order the pictures were taken */
		pthread_mutex_lock(&C.mx);
		while (j.seq != C.pub_seq) pthread_cond_wait(&C.pub_cv, &C.mx);
		tile *t = &C.ring[j.seq % RING]; free(t->jpg);
		*t = (tile){ j.seq, mem, mlen, j.dx, j.dy, j.dw, j.dh, j.fw, j.fh, j.full };
		if (j.full) { free(C.full); C.full = malloc(mlen); memcpy(C.full, mem, mlen); C.flen = mlen; C.full_seq = j.seq + 1; C.fw = j.fw; C.fh = j.fh; }
		C.pub_seq++; C.busy--;
		C.fps_n++; double now = c_now(); if (now - C.fps_t > 2000) { C.fps = C.fps_n * 1000.0 / (now - C.fps_t); C.fps_t = now; C.fps_n = 0; }
		pthread_cond_broadcast(&C.pub_cv);
		pthread_mutex_unlock(&C.mx);
		poke('c');   /* a thread is free: the next picture */
	}
	return NULL;
}

/* ------------------------------------------------------------------ viewers */
static void sendall(int c, const void *p, size_t n) { const char *s = p; while (n) { ssize_t w = send(c, s, n, MSG_NOSIGNAL); if (w <= 0) return; s += w; n -= w; } }
static bool sendok(int c, const void *p, size_t n) { const char *s = p; while (n) { ssize_t w = send(c, s, n, MSG_NOSIGNAL); if (w <= 0) return false; s += w; n -= w; } return true; }
static void reply(int c, const char *type, const void *body, size_t n) {
	char h[256]; int hn = snprintf(h, sizeof h, "HTTP/1.0 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-cache, no-store\r\nConnection: close\r\n\r\n", type, n);
	sendall(c, h, hn); sendall(c, body, n);
}
static void saw(const char *ip) {
	pthread_mutex_lock(&C.mx);
	double t = c_now(); C.seen = t; int k = -1, old = 0;
	for (int i = 0; i < 8; i++) { if (!strcmp(C.viewers[i], ip)) { k = i; break; } if (C.viewer_t[i] < C.viewer_t[old]) old = i; }
	if (k < 0) { k = old; snprintf(C.viewers[k], sizeof C.viewers[k], "%s", ip); }
	C.viewer_t[k] = t;
	pthread_mutex_unlock(&C.mx);
}
static int watching_n(void) { int n = 0; double t = c_now(); for (int i = 0; i < 8; i++) n += C.viewers[i][0] && t - C.viewer_t[i] < 5000; return n; }
static void timed(struct timespec *ts, int ms) { clock_gettime(CLOCK_REALTIME, ts); ts->tv_sec += ms / 1000; ts->tv_nsec += (ms % 1000) * 1000000L; if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; } }
/* a whole picture newer than *seq (MJPEG, /frame.jpg) */
static bool next_full(unsigned *seq, unsigned char **out, unsigned long *n, int ms) {
	pthread_mutex_lock(&C.mx);
	C.mjpeg_seen = c_now();
	bool ask = !C.full || C.full_seq == *seq;
	pthread_mutex_unlock(&C.mx);
	if (ask) poke('F');
	pthread_mutex_lock(&C.mx);
	struct timespec ts; timed(&ts, ms);
	while (C.mode && (!C.full || C.full_seq == *seq)) if (pthread_cond_timedwait(&C.pub_cv, &C.mx, &ts) == ETIMEDOUT) break;
	bool ok = C.mode && C.full && C.full_seq != *seq;
	if (ok) { *out = malloc(C.flen); memcpy(*out, C.full, C.flen); *n = C.flen; *seq = C.full_seq; }
	pthread_mutex_unlock(&C.mx);
	return ok;
}
/* /tiles: the page's stream. 20 bytes per tile, then its JPEG:
 * "TW", flags (1 = whole picture), 0, x, y, w, h, full w, full h (16 bits each), JPEG length (32 bits), little endian */
static void put16(unsigned char *p, int v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }
static void tiles(int c, const char *ip) {
	const char *h = "HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-cache, no-store\r\nConnection: close\r\n\r\n";
	if (!sendok(c, h, strlen(h))) return;
	unsigned next = 0; bool synced = false; double last_saw = 0;
	poke('F');
	while (C.mode) {
		if (c_now() - last_saw > 1000) { saw(ip); last_saw = c_now(); }
		pthread_mutex_lock(&C.mx);
		/* fallen behind (or new): start again from the next whole picture */
		if (!synced || C.pub_seq - next > RING - 8) {
			synced = false;
			for (unsigned s = C.pub_seq > RING ? C.pub_seq - RING + 8 : 0; s < C.pub_seq; s++) { tile *t = &C.ring[s % RING]; if (t->seq == s && t->full && t->jpg) { next = s; synced = true; } }
			if (!synced) { pthread_mutex_unlock(&C.mx); poke('F'); pthread_mutex_lock(&C.mx); next = C.pub_seq; }
		}
		struct timespec ts; timed(&ts, 1500);
		while (C.mode && next >= C.pub_seq) if (pthread_cond_timedwait(&C.pub_cv, &C.mx, &ts) == ETIMEDOUT) break;
		if (!C.mode || next >= C.pub_seq) { pthread_mutex_unlock(&C.mx); continue; }
		tile *t = &C.ring[next % RING];
		if (t->seq != next || !t->jpg || (!synced && !t->full)) { next++; pthread_mutex_unlock(&C.mx); continue; }
		if (t->full) synced = true;
		unsigned char hd[20] = { 'T', 'W', t->full ? 1 : 0, 0 };
		put16(hd + 4, t->x); put16(hd + 6, t->y); put16(hd + 8, t->w); put16(hd + 10, t->h); put16(hd + 12, t->fw); put16(hd + 14, t->fh);
		hd[16] = t->len & 255; hd[17] = (t->len >> 8) & 255; hd[18] = (t->len >> 16) & 255; hd[19] = (t->len >> 24) & 255;
		unsigned char *j = malloc(t->len); unsigned long jn = t->len; memcpy(j, t->jpg, jn); next++;
		pthread_mutex_unlock(&C.mx);
		bool ok = sendok(c, hd, 20) && sendok(c, j, jn); free(j);
		if (!ok) break;
	}
}
/* /audio.ogg and /audio.mp3: what the tablet would play, encoded for this viewer (one encoder each) */
extern char **environ;
static void audio(int c, bool mp3) {
	if (!C.sound) { const char *nf = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n"; sendall(c, nf, strlen(nf)); return; }
	char h[200]; int hn = snprintf(h, sizeof h, "HTTP/1.0 200 OK\r\nContent-Type: %s\r\nCache-Control: no-cache, no-store\r\nConnection: close\r\n\r\n", mp3 ? "audio/mpeg" : "audio/ogg");
	if (!sendok(c, h, hn)) return;
	const char *sink = getenv("GOYA_CAST_SINK"); if (!sink || !sink[0]) sink = "tabwiz_allshare";
	char pl[460]; snprintf(pl, sizeof pl, "gst-launch-1.0 -q pulsesrc device=%s.monitor buffer-time=100000 latency-time=20000 ! audioconvert ! audioresample ! %s ! fdsink fd=1 sync=false",
		sink, mp3 ? "lamemp3enc target=bitrate bitrate=128 cbr=true ! id3v2mux" : "audio/x-raw,rate=48000 ! opusenc bitrate=96000 frame-size=20 ! oggmux max-delay=50000000 max-page-delay=50000000");
	posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa); posix_spawn_file_actions_adddup2(&fa, c, 1);
	char *argv[] = { "sh", "-c", pl, NULL }; pid_t pid;
	if (!posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ)) waitpid(pid, NULL, 0);   /* ends when the viewer goes */
	posix_spawn_file_actions_destroy(&fa);
}
/* the clipboard: GET /clip?since=N waits (up to 8 s) for a newer text; POST /clipset puts the viewer's text on the tablet */
static void json_esc(char *out, size_t n, const char *s) {
	size_t o = 0;
	for (; *s && o + 7 < n; s++) {
		unsigned char ch = *s;
		if (ch == '"' || ch == '\\') { out[o++] = '\\'; out[o++] = ch; }
		else if (ch == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
		else if (ch < 32) o += snprintf(out + o, n - o, "\\u%04x", ch);
		else out[o++] = ch;
	}
	out[o] = 0;
}
static void clip_get(int c, const char *query) {
	unsigned since = 0; const char *q = query ? strstr(query, "since=") : NULL; if (q) since = strtoul(q + 6, NULL, 10);
	pthread_mutex_lock(&C.mx);
	struct timespec ts; timed(&ts, 8000);
	while (C.clip && C.clip_seq == since) if (pthread_cond_timedwait(&C.pub_cv, &C.mx, &ts) == ETIMEDOUT) break;
	size_t n = C.clip_text ? strlen(C.clip_text) * 6 + 64 : 64; char *b = malloc(n), *e = malloc(n);
	json_esc(e, n, C.clip && C.clip_text ? C.clip_text : "");
	int bn = snprintf(b, n, "{\"on\":%s,\"seq\":%u,\"text\":\"%s\"}", C.clip ? "true" : "false", C.clip_seq, e);
	pthread_mutex_unlock(&C.mx);
	reply(c, "application/json", b, bn); free(b); free(e);
}
static void *client(void *a) {
	int c = (int)(intptr_t)a; char ip[48] = "?";
	struct sockaddr_in sa; socklen_t sl = sizeof sa; if (!getpeername(c, (struct sockaddr *)&sa, &sl)) inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof ip);
	struct timeval tv = { 10, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	int one = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	char req[8192]; size_t n = 0;
	while (n < sizeof req - 1) { ssize_t r = recv(c, req + n, sizeof req - 1 - n, 0); if (r <= 0) break; n += r; req[n] = 0; if (strstr(req, "\r\n\r\n")) break; }
	req[n] = 0;
	char meth[8] = "", path[512] = ""; sscanf(req, "%7s %511s", meth, path);
	char query[128] = ""; char *q = strchr(path, '?'); if (q) { snprintf(query, sizeof query, "%s", q + 1); *q = 0; }
	if (C.mode) saw(ip);
	if (!strcmp(path, "/") || !strcmp(path, "/index.html")) reply(c, "text/html; charset=utf-8", CAST_PAGE, sizeof CAST_PAGE - 1);
	else if (!strcmp(path, "/tiles")) tiles(c, ip);
	else if (!strcmp(path, "/frame.jpg")) {
		unsigned seq = 0; unsigned char *j; unsigned long jn;
		if (next_full(&seq, &j, &jn, 3000)) { reply(c, "image/jpeg", j, jn); free(j); } else reply(c, "text/plain", "off", 3);
	} else if (!strcmp(path, "/stream.mjpg")) {
		const char *h = "HTTP/1.0 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=goyaframe\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n";
		sendall(c, h, strlen(h));
		unsigned seq = 0; unsigned char *j; unsigned long jn;
		while (C.mode) {
			saw(ip);
			if (!next_full(&seq, &j, &jn, 2000)) continue;
			char ph[128]; int pn = snprintf(ph, sizeof ph, "--goyaframe\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", jn);
			bool ok = sendok(c, ph, pn) && sendok(c, j, jn) && sendok(c, "\r\n", 2);
			free(j);
			if (!ok) break;
		}
	} else if (!strcmp(path, "/audio.ogg") || !strcmp(path, "/audio.mp3")) audio(c, path[7] == 'm');
	else if (!strcmp(path, "/clip")) clip_get(c, query);
	else if (!strcmp(meth, "POST") && !strcmp(path, "/clipset")) {
		char *cl = strcasestr(req, "Content-Length:"); size_t len = cl ? strtoul(cl + 15, NULL, 10) : 0;
		char *body = strstr(req, "\r\n\r\n"); size_t have = body ? n - (size_t)(body + 4 - req) : 0;
		if (len > 1 << 20) len = 1 << 20;
		char *t = malloc(len + 1); size_t tl = 0;
		if (have) { tl = have < len ? have : len; memcpy(t, body + 4, tl); }
		while (tl < len) { ssize_t r = recv(c, t + tl, len - tl, 0); if (r <= 0) break; tl += r; }
		t[tl] = 0;
		if (C.mode && C.clip && C.control) { pthread_mutex_lock(&C.mx); free(C.clip_in); C.clip_in = t; t = NULL; pthread_mutex_unlock(&C.mx); poke('V'); }
		free(t);
		reply(c, "text/plain", C.clip ? "ok" : "no", 2);
	} else if (!strcmp(path, "/state")) {
		char b[200]; int bn = snprintf(b, sizeof b, "{\"on\":%s,\"control\":%s,\"w\":%d,\"h\":%d,\"sound\":%s,\"clip\":%s}", C.mode ? "true" : "false", C.control ? "true" : "false", C.fw, C.fh,
			C.sound ? "true" : "false", C.clip ? "true" : "false");
		reply(c, "application/json", b, bn);
	} else if (!strcmp(meth, "POST") && !strcmp(path, "/in")) {
		/* touch and keys from the browser: the lines go to the desktop's main loop */
		char *cl = strcasestr(req, "Content-Length:"); size_t len = cl ? strtoul(cl + 15, NULL, 10) : 0;
		char *body = strstr(req, "\r\n\r\n"); size_t have = body ? n - (size_t)(body + 4 - req) : 0;
		char buf[4096]; size_t bl = 0;
		if (have) { bl = have < sizeof buf - 1 ? have : sizeof buf - 1; memcpy(buf, body + 4, bl); }
		while (bl < len && bl < sizeof buf - 1) { ssize_t r = recv(c, buf + bl, sizeof buf - 1 - bl, 0); if (r <= 0) break; bl += r; }
		buf[bl] = 0;
		if (C.mode && C.control && bl) {
			if (bl < sizeof buf - 1 && buf[bl - 1] != '\n') buf[bl++] = '\n';
			/* the input pipe is non-blocking: a line is written whole or not at all (PIPE_BUF) */
			for (char *p = buf, *e; *p && (e = strchr(p, '\n')); p = e + 1) if (write(C.in_pipe[1], p, e - p + 1) < 0) {}
		}
		reply(c, "text/plain", C.control ? "ok" : "no", 2);
	} else { const char *nf = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n"; sendall(c, nf, strlen(nf)); }
	close(c);
	return NULL;
}
static void *server(void *a) {
	(void)a;
	for (;;) {
		int c = accept(C.srv, NULL, NULL); if (c < 0) { if (errno == EINTR) continue; break; }
		pthread_t t; if (pthread_create(&t, NULL, client, (void *)(intptr_t)c)) close(c); else pthread_detach(t);
	}
	return NULL;
}
static bool server_start(void) {
	if (C.srv >= 0) return true;
	for (int p = 8080; p < 8090; p++) {
		int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(p), .sin_addr.s_addr = htonl(INADDR_ANY) };
		if (!bind(s, (struct sockaddr *)&sa, sizeof sa) && !listen(s, 16)) {
			C.srv = s; C.port = p;
			pthread_t t; pthread_create(&t, NULL, server, NULL); pthread_detach(t);
			return true;
		}
		close(s);
	}
	return false;
}

/* ------------------------------------------------------------------ input from the browser (main thread) */
#define CAST_TOUCH 77
static bool t_down; static int keys_down[16], nkd;
static void key_ev(uint32_t code, bool down) {
	/* a keyboard of its own: the desktop treats it like a USB keyboard (shortcuts, the lock screen, the layout switch) */
	struct wlr_keyboard *kb = input_cast_keyboard(); if (!kb) return;
	wlr_keyboard_notify_key(kb, &(struct wlr_keyboard_key_event){ .time_msec = msec(), .keycode = code, .update_state = true,
		.state = down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED });
	if (down) { for (int i = 0; i < nkd; i++) if (keys_down[i] == (int)code) return; if (nkd < 16) keys_down[nkd++] = code; }
	else for (int i = 0; i < nkd; i++) if (keys_down[i] == (int)code) { keys_down[i] = keys_down[--nkd]; break; }
}
static void release_all(void) {
	if (t_down) { touch_up_id(CAST_TOUCH, msec()); wlr_seat_touch_notify_frame(G.seat); t_down = false; }
	while (nkd) key_ev(keys_down[nkd - 1], false);
}
/* ------------------------------------------------------------------ the clipboard (main thread) */
struct clip_rd { int fd; char *b; size_t n; struct wl_event_source *src; };
static int clip_readable(int fd, uint32_t mask, void *d) {
	struct clip_rd *r = d; char tmp[4096]; ssize_t k;
	while ((k = read(fd, tmp, sizeof tmp)) > 0) { if (r->n + k > (1 << 20)) break; r->b = realloc(r->b, r->n + k + 1); memcpy(r->b + r->n, tmp, k); r->n += k; r->b[r->n] = 0; }
	if (k < 0 && errno == EAGAIN) return 0;
	pthread_mutex_lock(&C.mx);
	if (r->b && (!C.clip_text || strcmp(C.clip_text, r->b))) { free(C.clip_text); C.clip_text = r->b; r->b = NULL; C.clip_seq++; pthread_cond_broadcast(&C.pub_cv); }
	pthread_mutex_unlock(&C.mx);
	wl_event_source_remove(r->src); close(fd); free(r->b); free(r);
	return 0;
}
static void clip_read(void) {   /* the tablet's selection changed: read its text */
	struct wlr_data_source *src = G.seat ? G.seat->selection_source : NULL;
	if (!src || !C.clip) return;
	const char *want[] = { "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "STRING", "TEXT" }, *mime = NULL; char **m;
	for (size_t i = 0; i < 5 && !mime; i++) wl_array_for_each(m, &src->mime_types) if (!strcmp(*m, want[i])) { mime = want[i]; break; }
	if (!mime) return;
	int p[2]; if (pipe2(p, O_CLOEXEC | O_NONBLOCK)) return;
	wlr_data_source_send(src, mime, p[1]);   /* takes the write end */
	struct clip_rd *r = calloc(1, sizeof *r); r->fd = p[0];
	r->src = wl_event_loop_add_fd(G.loop, p[0], WL_EVENT_READABLE | WL_EVENT_HANGUP, clip_readable, r);
}
static void on_selection(struct wl_listener *l, void *d) { clip_read(); }
struct cast_src { struct wlr_data_source base; char *text; };
static void csrc_send(struct wlr_data_source *s, const char *mime, int fd) {
	struct cast_src *c = wl_container_of(s, c, base); const char *t = c->text; size_t n = strlen(t);
	int fl = fcntl(fd, F_GETFL); fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
	while (n) { ssize_t w = write(fd, t, n); if (w <= 0) break; t += w; n -= w; }
	close(fd);
}
static void csrc_destroy(struct wlr_data_source *s) { struct cast_src *c = wl_container_of(s, c, base); free(c->text); free(c); }
static const struct wlr_data_source_impl csrc_impl = { .send = csrc_send, .destroy = csrc_destroy };
static void key_ev(uint32_t code, bool down);
static void clip_put(void) {   /* the viewer pasted (Ctrl+V): its text becomes the tablet's clipboard and is pasted */
	pthread_mutex_lock(&C.mx); char *t = C.clip_in; C.clip_in = NULL; pthread_mutex_unlock(&C.mx);
	if (!t || !G.seat) { free(t); return; }
	struct cast_src *c = calloc(1, sizeof *c); c->text = t;
	wlr_data_source_init(&c->base, &csrc_impl);
	const char *mt[] = { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT" };
	for (int i = 0; i < 5; i++) { char **p = wl_array_add(&c->base.mime_types, sizeof *p); if (p) *p = strdup(mt[i]); }
	pthread_mutex_lock(&C.mx); free(C.clip_text); C.clip_text = strdup(t); C.clip_seq++; pthread_cond_broadcast(&C.pub_cv); pthread_mutex_unlock(&C.mx);
	wlr_seat_set_selection(G.seat, &c->base, wl_display_next_serial(G.display));
	key_ev(KEY_LEFTCTRL, true); key_ev(KEY_V, true); key_ev(KEY_V, false); key_ev(KEY_LEFTCTRL, false);
}
static void sound_route(bool on) {
	const char *sink = getenv("GOYA_CAST_SINK"); char c[200];
	snprintf(c, sizeof c, "exec goya-allshare-sound %s %s", on ? "on" : "off", sink && sink[0] ? sink : "tabwiz_allshare"); spawn(c);
}
static char in_buf[8192]; static size_t in_len;
static int in_readable(int fd, uint32_t mask, void *data) {
	ssize_t n = read(fd, in_buf + in_len, sizeof in_buf - in_len - 1);
	if (n <= 0) return 0;
	in_len += n; in_buf[in_len] = 0;
	char *line = in_buf, *nl;
	while ((nl = strchr(line, '\n'))) {
		*nl = 0;
		/* single bytes from the threads: F = a whole picture is wanted, c = a thread is free */
		while (*line == 'F' || *line == 'c' || *line == 'V') { if (*line == 'F') need_frame(); else if (*line == 'V') clip_put(); else try_capture(); line++; }
		struct wlr_box b; double x, y; unsigned code; int dy;
		bool box = share_box(&b);
		if (!*line) {}
		else if (box && sscanf(line, "d %lf %lf", &x, &y) == 2) { if (t_down) touch_up_id(CAST_TOUCH, msec()); touch_down_at(CAST_TOUCH, b.x + x * b.width, b.y + y * b.height, msec()); t_down = true; }
		else if (box && t_down && sscanf(line, "m %lf %lf", &x, &y) == 2) touch_motion_at(CAST_TOUCH, b.x + x * b.width, b.y + y * b.height, msec());
		else if (!strcmp(line, "u")) { if (t_down) touch_up_id(CAST_TOUCH, msec()); t_down = false; }
		else if (box && sscanf(line, "w %lf %lf %d", &x, &y, &dy) == 3 && !t_down) {
			/* the mouse wheel: a short drag (lists scroll like with a finger) */
			double px = b.x + x * b.width, py = b.y + y * b.height, d = fmax(-120, fmin(120, -dy));
			uint32_t t = msec(); touch_down_at(CAST_TOUCH, px, py, t); wlr_seat_touch_notify_frame(G.seat);
			for (int i = 1; i <= 4; i++) { touch_motion_at(CAST_TOUCH, px, py + d * i / 4, t + i * 8); wlr_seat_touch_notify_frame(G.seat); }
			touch_up_id(CAST_TOUCH, t + 40);
		}
		else if (sscanf(line, "kd %u", &code) == 1 && code < 256) key_ev(code, true);
		else if (sscanf(line, "ku %u", &code) == 1 && code < 256) key_ev(code, false);
		else if (!strcmp(line, "r")) release_all();   /* the browser lost focus */
		wlr_seat_touch_notify_frame(G.seat);
		line = nl + 1;
	}
	while (*line == 'F' || *line == 'c' || *line == 'V') { if (*line == 'F') need_frame(); else if (*line == 'V') clip_put(); else try_capture(); line++; }
	in_len -= line - in_buf; memmove(in_buf, line, in_len);
	return 0;
}

/* ------------------------------------------------------------------ the AllShare Play app's commands */
static void local_ip(char *ip, size_t n) {
	struct ifaddrs *ia, *a; snprintf(ip, n, "127.0.0.1");
	if (getifaddrs(&ia)) return;
	for (a = ia; a; a = a->ifa_next) if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, "lo")) {
		inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, ip, n); if (strncmp(a->ifa_name, "wl", 2) == 0) break;
	}
	freeifaddrs(ia);
}
static void json_str(char *out, size_t n, const char *s) {
	size_t o = 0; for (; *s && o < n - 2; s++) { if (*s == '"' || *s == '\\') { if (o + 3 >= n) break; out[o++] = '\\'; } if ((unsigned char)*s >= 32) out[o++] = *s; }
	out[o] = 0;
}
static int ctl_readable(int fd, uint32_t mask, void *data) {
	int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC); if (c < 0) return 0;
	struct timeval tv = { 1, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	char b[300] = ""; ssize_t n = recv(c, b, sizeof b - 1, 0); if (n < 0) n = 0; b[n] = 0; b[strcspn(b, "\r\n")] = 0;
	bool was = C.mode != OFF;
	if (G.seat && !C.sel.notify) { C.sel.notify = on_selection; wl_signal_add(&G.seat->events.set_selection, &C.sel); }
	if (!strcmp(b, "screen")) { if (server_start()) C.mode = SCREEN; }
	else if (!strncmp(b, "app ", 4)) { if (server_start()) { C.mode = APP; snprintf(C.app, sizeof C.app, "%s", b + 4); } }
	else if (!strcmp(b, "stop")) { C.mode = OFF; release_all(); pthread_mutex_lock(&C.mx); free(C.full); C.full = NULL; C.flen = 0; pthread_cond_broadcast(&C.pub_cv); pthread_mutex_unlock(&C.mx); if (C.last) { wlr_buffer_unlock(C.last); C.last = NULL; } }
	else if (!strncmp(b, "control ", 8)) { C.control = atoi(b + 8); if (!C.control) release_all(); }
	else if (!strncmp(b, "sharp ", 6)) C.sharp = atoi(b + 6);
	else if (!strncmp(b, "sound ", 6)) { C.sound = atoi(b + 6); if (C.mode) sound_route(C.sound); }
	else if (!strncmp(b, "clip ", 5)) { C.clip = atoi(b + 5); if (C.clip) clip_read(); }
	else if (!strncmp(b, "fps ", 4)) { int f = atoi(b + 4); C.fps_cap = f < 10 ? 10 : f > 60 ? 60 : f; }
	if (C.mode && !was && C.sound) sound_route(true);
	if (!C.mode && was && C.sound) sound_route(false);
	if (C.mode && (!was || strcmp(b, "status"))) need_frame();   /* a new size or another app: everybody gets a whole picture */
	char ip[64]; local_ip(ip, sizeof ip);
	struct wlr_box bx; bool vis = C.mode == APP && view_box_by_id(C.app, &bx, &vis) && vis;
	bool app_open = C.mode == APP && view_box_by_id(C.app, &bx, &(bool){ false });
	char app[260]; json_str(app, sizeof app, C.app);
	char out[700]; int on = snprintf(out, sizeof out,
		"{\"mode\":\"%s\",\"app\":\"%s\",\"app_open\":%s,\"app_visible\":%s,\"url\":\"http://%s:%d\",\"port\":%d,\"viewers\":%d,\"fps\":%.1f,\"control\":%s,\"sharp\":%s,\"size\":\"%dx%d\",\"fps_cap\":%d,\"sound\":%s,\"clip\":%s}\n",
		C.mode == SCREEN ? "screen" : C.mode == APP ? "app" : "off", app, app_open ? "true" : "false", vis ? "true" : "false", ip, C.port, C.port,
		C.mode ? watching_n() : 0, C.mode && watched() ? C.fps : 0.0, C.control ? "true" : "false", C.sharp ? "true" : "false", C.fw, C.fh, C.fps_cap, C.sound ? "true" : "false", C.clip ? "true" : "false");
	sendall(c, out, on); close(c);
	return 0;
}

void cast_init(void) {
	if (pipe2(C.in_pipe, O_CLOEXEC | O_NONBLOCK)) return;   /* nobody waits on it: a full pipe drops a poke */
	pixman_region32_init(&C.dmg);
	C.timer = wl_event_loop_add_timer(G.loop, timer_cb, NULL);
	wl_event_loop_add_fd(G.loop, C.in_pipe[0], WL_EVENT_READABLE, in_readable, NULL);
	const char *rd = getenv("XDG_RUNTIME_DIR");
	if (rd) {
		int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
		struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, "%s/goya-cast.sock", rd); unlink(a.sun_path);
		if (s >= 0 && !bind(s, (struct sockaddr *)&a, sizeof a) && !listen(s, 4)) { C.ctl = s; wl_event_loop_add_fd(G.loop, s, WL_EVENT_READABLE, ctl_readable, NULL); }
		else if (s >= 0) close(s);
	}
	/* two threads take turns on a dual-core tablet (one when it was started with one core) */
	long cpus = sysconf(_SC_NPROCESSORS_ONLN); C.workers = cpus >= 2 ? 2 : 1;
	for (int i = 0; i < C.workers; i++) { pthread_t t; pthread_create(&t, NULL, encoder, NULL); pthread_detach(t); }
	C.fps_t = c_now();
	if (getenv("GOYA_SECOND") && G.seat) { C.sel.notify = on_selection; wl_signal_add(&G.seat->events.set_selection, &C.sel); }
	if (getenv("GOYA_SECOND") && server_start()) { C.mode = SCREEN; C.clip = true; if (C.sound) sound_route(true); }   /* the second desktop is always shared */
}
void cast_output(struct wlr_output *o) { C.commit.notify = on_commit; wl_signal_add(&o->events.commit, &C.commit); }
void cast_output_gone(void) { if (C.commit.link.next) { wl_list_remove(&C.commit.link); C.commit.link.next = NULL; } }
bool cast_active(void) { return C.mode != OFF; }
