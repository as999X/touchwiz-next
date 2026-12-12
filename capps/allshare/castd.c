/* goya-castd: AllShare Play outside TabWizDE (Phosh, Sway and other wlroots desktops).
 * Inside TabWizDE the desktop itself shares the screen (src/cast.c). Elsewhere the AllShare Play app starts this
 * helper: it answers on the same $XDG_RUNTIME_DIR/goya-cast.sock and serves the same page and streams, but
 *  - takes the pictures with the wlr-screencopy protocol (only when the screen changed, only while someone watches),
 *  - and puts the browser's touch and keys into the system as a touch screen and a keyboard of its own (/dev/uinput).
 * The whole screen only (other desktops do not tell which window is where). It quits a minute after sharing stops. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/uinput.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pixman.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <jpeglib.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "../../src/cast_page.h"

#define RING 128
typedef struct { unsigned seq; unsigned char *jpg; unsigned long len; int x, y, w, h, fw, fh; bool full; } tile;
typedef struct { void *px; int stride, bw, bh; bool bgr; double m[2][2], off[2]; int dx, dy, dw, dh, fw, fh, quality; bool full; unsigned seq; } job;
static struct {
	bool on, control, sharp, sound; int fps_cap, port, srv, workers;
	pthread_mutex_t mx; pthread_cond_t work_cv, pub_cv;
	job q[4]; int nq, busy; unsigned next_seq, pub_seq;
	tile ring[RING];
	unsigned char *full; unsigned long flen; unsigned full_seq; int fw, fh;
	double seen, mjpeg_seen, last_cap, fps_t, fps, off_since; int fps_n;
	char viewers[8][48]; double viewer_t[8];
	int in_pipe[2];
} C = { .mx = PTHREAD_MUTEX_INITIALIZER, .work_cv = PTHREAD_COND_INITIALIZER, .pub_cv = PTHREAD_COND_INITIALIZER,
	.control = true, .srv = -1, .fps_cap = 30, .sound = true };

static double c_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static bool watched(void) { return c_now() - C.seen < 4000; }
static void poke(char c) { if (write(C.in_pipe[1], &c, 1) < 0) {} }

/* ------------------------------------------------------------------ Wayland: the output and screencopy */
static struct wl_display *dpy; static struct wl_shm *shm; static struct wl_output *out;
static struct zwlr_screencopy_manager_v1 *scm; static int out_tf;
static struct zwlr_screencopy_frame_v1 *frame; static struct wl_buffer *wbuf; static void *shm_px; static size_t shm_size;
static int bw, bh, bstride; static uint32_t bfmt; static bool yinv, buf_sent;
static int dx0, dy0, dx1, dy1; static bool have_dmg;     /* the damage of the frame being copied (buffer pixels) */
static void *last; static int lw, lh; static bool last_bgr; static double A[2][2], T[2];   /* the newest picture, its mapping */
static bool need_full, frame_ready;
static void geo(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t tf) { out_tf = tf; }
static void mode_(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void done_(void *d, struct wl_output *o) {}
static void scale_(void *d, struct wl_output *o, int32_t f) {}
static const struct wl_output_listener out_l = { geo, mode_, done_, scale_ };
static void reg_add(void *d, struct wl_registry *r, uint32_t name, const char *ifc, uint32_t ver) {
	if (!strcmp(ifc, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(ifc, "wl_output") && !out) { out = wl_registry_bind(r, name, &wl_output_interface, ver < 2 ? ver : 2); wl_output_add_listener(out, &out_l, NULL); }
	else if (!strcmp(ifc, "zwlr_screencopy_manager_v1")) scm = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, ver < 3 ? ver : 3);
}
static void reg_rm(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { reg_add, reg_rm };

/* logical point -> buffer point for the output's turn (the same as wlroots' wlr_box_transform with the inverse turn) */
static void mapping(void) {
	bool odd = out_tf & 1; lw = odd ? bh : bw; lh = odd ? bw : bh;
	static const int M[8][6] = {   /* a00 a01 a10 a11: B = A*L + (t0 * LW_or_LH) */
		{ 1, 0, 0, 1 }, { 0, 1, -1, 0 }, { -1, 0, 0, -1 }, { 0, -1, 1, 0 },
		{ -1, 0, 0, 1 }, { 0, -1, -1, 0 }, { 1, 0, 0, -1 }, { 0, 1, 1, 0 } };
	const int *m = M[out_tf & 7];
	A[0][0] = m[0]; A[0][1] = m[1]; A[1][0] = m[2]; A[1][1] = m[3];
	/* the shift makes the logical box [0,lw]x[0,lh] land on [0,bw]x[0,bh] */
	T[0] = -fmin(0, A[0][0] * lw) - fmin(0, A[0][1] * lh); T[1] = -fmin(0, A[1][0] * lw) - fmin(0, A[1][1] * lh);
	if (yinv) { A[1][0] = -A[1][0]; A[1][1] = -A[1][1]; T[1] = bh - T[1]; }
}
static void log_of_buf(double bx, double by, double *lx, double *ly) {   /* A is a turn or a mirror: its inverse is its transpose */
	bx -= T[0]; by -= T[1]; *lx = A[0][0] * bx + A[1][0] * by; *ly = A[0][1] * bx + A[1][1] * by;
}
static double scale_for(void) { return fmin(1.0, (C.sharp ? 1024.0 : 800.0) / fmax(lw, lh)); }

static void make_job(bool full, double x0, double y0, double x1, double y1) {   /* the logical part [x0,x1]x[y0,y1] */
	if (!last) return;
	double k = scale_for(); int fw = (int)lround(lw * k), fh = (int)lround(lh * k);
	int dx = 0, dy = 0, dw = fw, dh = fh;
	if (!full) {
		int a = (int)floor(x0 * k) - 1, b = (int)floor(y0 * k) - 1, c = (int)ceil(x1 * k) + 1, d = (int)ceil(y1 * k) + 1;
		a = a < 0 ? 0 : a; b = b < 0 ? 0 : b; c = c > fw ? fw : c; d = d > fh ? fh : d;
		if (c <= a || d <= b) return;
		dx = a; dy = b; dw = c - a; dh = d - b;
	}
	size_t n = (size_t)bstride * bh; void *px = malloc(n); if (!px) return; memcpy(px, last, n);
	job j = { .px = px, .stride = bstride, .bw = bw, .bh = bh, .bgr = last_bgr, .dx = dx, .dy = dy, .dw = dw, .dh = dh, .fw = fw, .fh = fh,
		.full = full, .quality = C.sharp ? 80 : 62 };
	/* tile pixel centre c -> logical (D + c) / k -> buffer A*l + T */
	for (int r = 0; r < 2; r++) { j.m[r][0] = A[r][0] / k; j.m[r][1] = A[r][1] / k; j.off[r] = A[r][0] * dx / k + A[r][1] * dy / k + T[r]; }
	pthread_mutex_lock(&C.mx);
	j.seq = C.next_seq++; C.q[C.nq++] = j; C.busy++;
	pthread_cond_signal(&C.work_cv);
	pthread_mutex_unlock(&C.mx);
	C.last_cap = c_now();
}

static void f_buffer(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
	if (fmt != WL_SHM_FORMAT_XRGB8888 && fmt != WL_SHM_FORMAT_ARGB8888 && fmt != WL_SHM_FORMAT_XBGR8888 && fmt != WL_SHM_FORMAT_ABGR8888) return;
	if (!wbuf || (int)w != bw || (int)h != bh || (int)stride != bstride || fmt != bfmt) {
		if (wbuf) { wl_buffer_destroy(wbuf); munmap(shm_px, shm_size); wbuf = NULL; }
		size_t sz = (size_t)stride * h;
		int fd = memfd_create("goya-castd", MFD_CLOEXEC); if (fd < 0 || ftruncate(fd, sz)) { if (fd >= 0) close(fd); return; }
		shm_px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (shm_px == MAP_FAILED) { close(fd); shm_px = NULL; return; }
		struct wl_shm_pool *p = wl_shm_create_pool(shm, fd, sz); wbuf = wl_shm_pool_create_buffer(p, 0, w, h, stride, fmt);
		wl_shm_pool_destroy(p); close(fd); shm_size = sz;
		bw = w; bh = h; bstride = stride; bfmt = fmt; free(last); last = NULL; need_full = true;
	}
	if (zwlr_screencopy_frame_v1_get_version(f) < 3 && !buf_sent) { zwlr_screencopy_frame_v1_copy_with_damage(f, wbuf); buf_sent = true; }
}
static void f_flags(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fl) { yinv = fl & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT; }
static void f_damage(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
	if (!have_dmg) { dx0 = x; dy0 = y; dx1 = x + w; dy1 = y + h; have_dmg = true; return; }
	if ((int)x < dx0) dx0 = x;
	if ((int)y < dy0) dy0 = y;
	if ((int)(x + w) > dx1) dx1 = x + w;
	if ((int)(y + h) > dy1) dy1 = y + h;
}
static void f_ready(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t a, uint32_t b, uint32_t c) {
	zwlr_screencopy_frame_v1_destroy(f); frame = NULL; frame_ready = true;
	size_t n = (size_t)bstride * bh;
	if (!last) { last = malloc(n); need_full = true; }
	if (!last) return;
	memcpy(last, shm_px, n); last_bgr = bfmt == WL_SHM_FORMAT_XBGR8888 || bfmt == WL_SHM_FORMAT_ABGR8888;
	mapping();
	bool full = need_full || !have_dmg || c_now() - C.mjpeg_seen < 3000;
	if (!full && (double)(dx1 - dx0) * (dy1 - dy0) > 0.6 * bw * bh) full = true;
	double x0 = 0, y0 = 0, x1 = lw, y1 = lh;
	if (!full) {
		double ax, ay, bx_, by_; log_of_buf(dx0, dy0, &ax, &ay); log_of_buf(dx1, dy1, &bx_, &by_);
		x0 = fmin(ax, bx_); x1 = fmax(ax, bx_); y0 = fmin(ay, by_); y1 = fmax(ay, by_);
	}
	need_full = false; have_dmg = false;
	make_job(full, x0, y0, x1, y1);
}
static void f_failed(void *d, struct zwlr_screencopy_frame_v1 *f) { zwlr_screencopy_frame_v1_destroy(f); frame = NULL; have_dmg = false; }
static void f_bufdone(void *d, struct zwlr_screencopy_frame_v1 *f) { if (wbuf && !buf_sent) { zwlr_screencopy_frame_v1_copy_with_damage(f, wbuf); buf_sent = true; } }
static void f_linux_dmabuf(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {}
static const struct zwlr_screencopy_frame_v1_listener frame_l = { f_buffer, f_flags, f_ready, f_failed, f_damage, f_linux_dmabuf, f_bufdone };

/* ask for the next picture when a thread is free and the pace allows it (it comes when the screen changes) */
static int capture_wait(void) {
	if (!C.on || !scm || !out || frame) return -1;
	if (!watched() && c_now() - C.mjpeg_seen > 3000) return 500;
	pthread_mutex_lock(&C.mx); bool free_ = C.busy < C.workers; pthread_mutex_unlock(&C.mx);
	if (!free_) return -1;   /* a thread that finishes pokes 'c' */
	double wait = C.last_cap + 1000.0 / C.fps_cap - c_now();
	if (wait > 1) return (int)ceil(wait);
	buf_sent = false; have_dmg = false; frame_ready = false;
	frame = zwlr_screencopy_manager_v1_capture_output(scm, 0, out);
	zwlr_screencopy_frame_v1_add_listener(frame, &frame_l, NULL);
	return -1;
}

/* ------------------------------------------------------------------ the encoder threads (as in src/cast.c) */
static void *encoder(void *a) {
	for (;;) {
		pthread_mutex_lock(&C.mx);
		while (!C.nq) pthread_cond_wait(&C.work_cv, &C.mx);
		job j = C.q[0]; memmove(&C.q[0], &C.q[1], (--C.nq) * sizeof j);
		pthread_mutex_unlock(&C.mx);
		pixman_format_code_t pf = j.bgr ? PIXMAN_x8b8g8r8 : PIXMAN_x8r8g8b8;
		pixman_image_t *src = pixman_image_create_bits(pf, j.bw, j.bh, j.px, j.stride);
		uint32_t *o = malloc((size_t)j.dw * j.dh * 4);
		pixman_image_t *dst = pixman_image_create_bits(pf, j.dw, j.dh, o, j.dw * 4);
		struct pixman_f_transform ft = { { { j.m[0][0], j.m[0][1], j.off[0] }, { j.m[1][0], j.m[1][1], j.off[1] }, { 0, 0, 1 } } };
		struct pixman_transform pt; pixman_transform_from_pixman_f_transform(&pt, &ft);
		pixman_image_set_transform(src, &pt);
		bool scaled = fabs(fabs(j.m[0][0]) + fabs(j.m[0][1]) - 1) > 0.01;
		pixman_image_set_filter(src, scaled ? PIXMAN_FILTER_BILINEAR : PIXMAN_FILTER_NEAREST, NULL, 0);
		pixman_image_set_repeat(src, PIXMAN_REPEAT_PAD);
		pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, 0, 0, j.dw, j.dh);
		pixman_image_unref(src); pixman_image_unref(dst); free(j.px);
		struct jpeg_compress_struct cj; struct jpeg_error_mgr je; unsigned char *mem = NULL; unsigned long mlen = 0;
		cj.err = jpeg_std_error(&je); jpeg_create_compress(&cj); jpeg_mem_dest(&cj, &mem, &mlen);
		cj.image_width = j.dw; cj.image_height = j.dh; cj.input_components = 4; cj.in_color_space = j.bgr ? JCS_EXT_RGBX : JCS_EXT_BGRX;
		jpeg_set_defaults(&cj); jpeg_set_quality(&cj, j.quality, TRUE); cj.dct_method = JDCT_IFAST;
		jpeg_start_compress(&cj, TRUE);
		while (cj.next_scanline < cj.image_height) { JSAMPROW row = (JSAMPROW)(o + (size_t)cj.next_scanline * j.dw); jpeg_write_scanlines(&cj, &row, 1); }
		jpeg_finish_compress(&cj); jpeg_destroy_compress(&cj); free(o);
		pthread_mutex_lock(&C.mx);
		while (j.seq != C.pub_seq) pthread_cond_wait(&C.pub_cv, &C.mx);
		tile *t = &C.ring[j.seq % RING]; free(t->jpg);
		*t = (tile){ j.seq, mem, mlen, j.dx, j.dy, j.dw, j.dh, j.fw, j.fh, j.full };
		if (j.full) { free(C.full); C.full = malloc(mlen); memcpy(C.full, mem, mlen); C.flen = mlen; C.full_seq = j.seq + 1; C.fw = j.fw; C.fh = j.fh; }
		C.pub_seq++; C.busy--;
		C.fps_n++; double now = c_now(); if (now - C.fps_t > 2000) { C.fps = C.fps_n * 1000.0 / (now - C.fps_t); C.fps_t = now; C.fps_n = 0; }
		pthread_cond_broadcast(&C.pub_cv);
		pthread_mutex_unlock(&C.mx);
		poke('c');
	}
	return NULL;
}

/* ------------------------------------------------------------------ viewers (as in src/cast.c) */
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
	if (k < 0) { k = old; snprintf(C.viewers[k], sizeof C.viewers[k], "%s", ip); poke('F'); }
	C.viewer_t[k] = t;
	pthread_mutex_unlock(&C.mx);
}
static int watching_n(void) { int n = 0; double t = c_now(); for (int i = 0; i < 8; i++) n += C.viewers[i][0] && t - C.viewer_t[i] < 5000; return n; }
static void timed(struct timespec *ts, int ms) { clock_gettime(CLOCK_REALTIME, ts); ts->tv_sec += ms / 1000; ts->tv_nsec += (ms % 1000) * 1000000L; if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; } }
static bool next_full(unsigned *seq, unsigned char **o, unsigned long *n, int ms) {
	pthread_mutex_lock(&C.mx); C.mjpeg_seen = c_now(); bool ask = !C.full || C.full_seq == *seq; pthread_mutex_unlock(&C.mx);
	if (ask) poke('F');
	pthread_mutex_lock(&C.mx);
	struct timespec ts; timed(&ts, ms);
	while (C.on && (!C.full || C.full_seq == *seq)) if (pthread_cond_timedwait(&C.pub_cv, &C.mx, &ts) == ETIMEDOUT) break;
	bool ok = C.on && C.full && C.full_seq != *seq;
	if (ok) { *o = malloc(C.flen); memcpy(*o, C.full, C.flen); *n = C.flen; *seq = C.full_seq; }
	pthread_mutex_unlock(&C.mx);
	return ok;
}
static void put16(unsigned char *p, int v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }
static void tiles(int c, const char *ip) {
	const char *h = "HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-cache, no-store\r\nConnection: close\r\n\r\n";
	if (!sendok(c, h, strlen(h))) return;
	unsigned next = 0; bool synced = false; double last_saw = 0;
	poke('F');
	while (C.on) {
		if (c_now() - last_saw > 1000) { saw(ip); last_saw = c_now(); }
		pthread_mutex_lock(&C.mx);
		if (!synced || C.pub_seq - next > RING - 8) {
			synced = false;
			for (unsigned s = C.pub_seq > RING ? C.pub_seq - RING + 8 : 0; s < C.pub_seq; s++) { tile *t = &C.ring[s % RING]; if (t->seq == s && t->full && t->jpg) { next = s; synced = true; } }
			if (!synced) { pthread_mutex_unlock(&C.mx); poke('F'); pthread_mutex_lock(&C.mx); next = C.pub_seq; }
		}
		struct timespec ts; timed(&ts, 1500);
		while (C.on && next >= C.pub_seq) if (pthread_cond_timedwait(&C.pub_cv, &C.mx, &ts) == ETIMEDOUT) break;
		if (!C.on || next >= C.pub_seq) { pthread_mutex_unlock(&C.mx); continue; }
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
/* the sound for the viewers (as in src/cast.c): goya-allshare-sound moves it to a sink of its own */
extern char **environ;
static void sh_run(const char *c, int out_fd) {
	posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa); if (out_fd >= 0) posix_spawn_file_actions_adddup2(&fa, out_fd, 1);
	char *argv[] = { "sh", "-c", (char *)c, NULL }; pid_t pid;
	if (!posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ)) waitpid(pid, NULL, 0);
	posix_spawn_file_actions_destroy(&fa);
}
static void *route_thread(void *a) { sh_run(a ? "goya-allshare-sound on" : "goya-allshare-sound off", -1); return NULL; }
static void sound_route(bool on) { pthread_t t; if (!pthread_create(&t, NULL, route_thread, on ? (void *)1 : NULL)) pthread_detach(t); }
static void audio(int c, bool mp3) {
	if (!C.sound) { const char *nf = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n"; sendall(c, nf, strlen(nf)); return; }
	char h[200]; int hn = snprintf(h, sizeof h, "HTTP/1.0 200 OK\r\nContent-Type: %s\r\nCache-Control: no-cache, no-store\r\nConnection: close\r\n\r\n", mp3 ? "audio/mpeg" : "audio/ogg");
	if (!sendok(c, h, hn)) return;
	char pl[460]; snprintf(pl, sizeof pl, "exec gst-launch-1.0 -q pulsesrc device=tabwiz_allshare.monitor buffer-time=100000 latency-time=20000 ! audioconvert ! audioresample ! %s ! fdsink fd=1 sync=false",
		mp3 ? "lamemp3enc target=bitrate bitrate=128 cbr=true ! id3v2mux" : "audio/x-raw,rate=48000 ! opusenc bitrate=96000 frame-size=20 ! oggmux max-delay=50000000 max-page-delay=50000000");
	sh_run(pl, c);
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
	char *q = strchr(path, '?'); if (q) *q = 0;
	if (C.on) saw(ip);
	if (!strcmp(path, "/") || !strcmp(path, "/index.html")) reply(c, "text/html; charset=utf-8", CAST_PAGE, sizeof CAST_PAGE - 1);
	else if (!strcmp(path, "/tiles")) tiles(c, ip);
	else if (!strcmp(path, "/audio.ogg") || !strcmp(path, "/audio.mp3")) audio(c, path[7] == 'm');
	else if (!strcmp(path, "/frame.jpg")) {
		unsigned seq = 0; unsigned char *j; unsigned long jn;
		if (next_full(&seq, &j, &jn, 3000)) { reply(c, "image/jpeg", j, jn); free(j); } else reply(c, "text/plain", "off", 3);
	} else if (!strcmp(path, "/stream.mjpg")) {
		const char *h = "HTTP/1.0 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=goyaframe\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n";
		sendall(c, h, strlen(h));
		unsigned seq = 0; unsigned char *j; unsigned long jn;
		while (C.on) {
			saw(ip);
			if (!next_full(&seq, &j, &jn, 2000)) continue;
			char ph[128]; int pn = snprintf(ph, sizeof ph, "--goyaframe\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", jn);
			bool ok = sendok(c, ph, pn) && sendok(c, j, jn) && sendok(c, "\r\n", 2);
			free(j);
			if (!ok) break;
		}
	} else if (!strcmp(path, "/state")) {
		char b[200]; int bn = snprintf(b, sizeof b, "{\"on\":%s,\"control\":%s,\"w\":%d,\"h\":%d,\"sound\":%s,\"clip\":false}", C.on ? "true" : "false", C.control ? "true" : "false", C.fw, C.fh, C.sound ? "true" : "false");
		reply(c, "application/json", b, bn);
	} else if (!strcmp(meth, "POST") && !strcmp(path, "/in")) {
		char *cl = strcasestr(req, "Content-Length:"); size_t len = cl ? strtoul(cl + 15, NULL, 10) : 0;
		char *body = strstr(req, "\r\n\r\n"); size_t have = body ? n - (size_t)(body + 4 - req) : 0;
		char buf[4096]; size_t bl = 0;
		if (have) { bl = have < sizeof buf - 1 ? have : sizeof buf - 1; memcpy(buf, body + 4, bl); }
		while (bl < len && bl < sizeof buf - 1) { ssize_t r = recv(c, buf + bl, sizeof buf - 1 - bl, 0); if (r <= 0) break; bl += r; }
		buf[bl] = 0;
		if (C.on && C.control && bl) {
			if (bl < sizeof buf - 1 && buf[bl - 1] != '\n') buf[bl++] = '\n';
			for (char *p = buf, *e; *p && (e = strchr(p, '\n')); p = e + 1) if (write(C.in_pipe[1], p, e - p + 1) < 0) {}
		}
		reply(c, "text/plain", C.control ? "ok" : "no", 2);
	} else { const char *nf = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n"; sendall(c, nf, strlen(nf)); }
	close(c);
	return NULL;
}
static void *server(void *a) {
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

/* ------------------------------------------------------------------ the browser's touch and keys: devices of our own */
#define ABS_MAXV 32767
static int ut = -1, uk = -1; static bool t_down; static int keys_down[16], nkd; static bool uinput_failed;
static void emit(int fd, int type, int code, int val) { struct input_event e = { .type = type, .code = code, .value = val }; if (write(fd, &e, sizeof e) < 0) {} }
static int dev_new(const char *name, bool touch) {
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC); if (fd < 0) return -1;
	ioctl(fd, UI_SET_EVBIT, EV_KEY); ioctl(fd, UI_SET_EVBIT, EV_SYN);
	if (touch) {
		ioctl(fd, UI_SET_EVBIT, EV_ABS); ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH); ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
		ioctl(fd, UI_SET_ABSBIT, ABS_X); ioctl(fd, UI_SET_ABSBIT, ABS_Y);
		ioctl(fd, UI_SET_ABSBIT, ABS_MT_SLOT); ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_X); ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_Y); ioctl(fd, UI_SET_ABSBIT, ABS_MT_TRACKING_ID);
		struct uinput_abs_setup s = { .code = ABS_X, .absinfo = { .maximum = ABS_MAXV, .resolution = 100 } };
		ioctl(fd, UI_ABS_SETUP, &s); s.code = ABS_Y; ioctl(fd, UI_ABS_SETUP, &s);
		s.code = ABS_MT_POSITION_X; ioctl(fd, UI_ABS_SETUP, &s); s.code = ABS_MT_POSITION_Y; ioctl(fd, UI_ABS_SETUP, &s);
		s.code = ABS_MT_SLOT; s.absinfo.maximum = 0; s.absinfo.resolution = 0; ioctl(fd, UI_ABS_SETUP, &s);
		s.code = ABS_MT_TRACKING_ID; s.absinfo.maximum = 65535; ioctl(fd, UI_ABS_SETUP, &s);
	} else for (int k = 1; k < 256; k++) ioctl(fd, UI_SET_KEYBIT, k);
	struct uinput_setup us = { .id = { .bustype = BUS_VIRTUAL, .vendor = 0x7477, .product = touch ? 1 : 2, .version = 1 } };
	snprintf(us.name, sizeof us.name, "%s", name);
	if (ioctl(fd, UI_DEV_SETUP, &us) || ioctl(fd, UI_DEV_CREATE)) { close(fd); return -1; }
	return fd;
}
static bool devices(void) {
	if (ut >= 0 && uk >= 0) return true;
	if (uinput_failed) return false;
	if (ut < 0) ut = dev_new("AllShare Play touch", true);
	if (uk < 0) uk = dev_new("AllShare Play keyboard", false);
	if (ut < 0 || uk < 0) { uinput_failed = true; fprintf(stderr, "goya-castd: /dev/uinput: %s (the browser can only watch)\n", strerror(errno)); return false; }
	usleep(150000);   /* the desktop opens the new devices */
	return true;
}
static int tid;
static void t_pos(double x, double y) {
	int ax = (int)lround(fmin(1, fmax(0, x)) * ABS_MAXV), ay = (int)lround(fmin(1, fmax(0, y)) * ABS_MAXV);
	emit(ut, EV_ABS, ABS_MT_SLOT, 0); emit(ut, EV_ABS, ABS_MT_POSITION_X, ax); emit(ut, EV_ABS, ABS_MT_POSITION_Y, ay);
	emit(ut, EV_ABS, ABS_X, ax); emit(ut, EV_ABS, ABS_Y, ay);
}
static void t_downf(double x, double y) { emit(ut, EV_ABS, ABS_MT_SLOT, 0); emit(ut, EV_ABS, ABS_MT_TRACKING_ID, ++tid & 0xffff); t_pos(x, y); emit(ut, EV_KEY, BTN_TOUCH, 1); emit(ut, EV_SYN, SYN_REPORT, 0); t_down = true; }
static void t_up(void) { if (!t_down) return; emit(ut, EV_ABS, ABS_MT_SLOT, 0); emit(ut, EV_ABS, ABS_MT_TRACKING_ID, -1); emit(ut, EV_KEY, BTN_TOUCH, 0); emit(ut, EV_SYN, SYN_REPORT, 0); t_down = false; }
static void key_ev(unsigned code, bool down) {
	emit(uk, EV_KEY, code, down); emit(uk, EV_SYN, SYN_REPORT, 0);
	if (down) { for (int i = 0; i < nkd; i++) if (keys_down[i] == (int)code) return; if (nkd < 16) keys_down[nkd++] = code; }
	else for (int i = 0; i < nkd; i++) if (keys_down[i] == (int)code) { keys_down[i] = keys_down[--nkd]; break; }
}
static void release_all(void) { if (ut >= 0) t_up(); while (uk >= 0 && nkd) key_ev(keys_down[nkd - 1], false); }
static char in_buf[8192]; static size_t in_len;
static void in_readable(void) {
	ssize_t n = read(C.in_pipe[0], in_buf + in_len, sizeof in_buf - in_len - 1);
	if (n <= 0) return;
	in_len += n; in_buf[in_len] = 0;
	char *line = in_buf, *nl;
	for (;;) {
		while (*line == 'F' || *line == 'c') { if (*line == 'F') { if (last) make_job(true, 0, 0, lw, lh); else need_full = true; } line++; }
		if (!(nl = strchr(line, '\n'))) break;
		*nl = 0;
		double x, y; unsigned code; int dy;
		if (*line && C.on && C.control && devices()) {
			if (sscanf(line, "d %lf %lf", &x, &y) == 2) { t_up(); t_downf(x, y); }
			else if (t_down && sscanf(line, "m %lf %lf", &x, &y) == 2) { t_pos(x, y); emit(ut, EV_SYN, SYN_REPORT, 0); }
			else if (!strcmp(line, "u")) t_up();
			else if (sscanf(line, "w %lf %lf %d", &x, &y, &dy) == 3 && !t_down) {
				/* the mouse wheel: a short drag (lists scroll like with a finger) */
				double d = fmax(-120, fmin(120, -dy)) / fmax(1, lh);
				t_downf(x, y); for (int i = 1; i <= 4; i++) { usleep(8000); t_pos(x, y + d * i / 4); emit(ut, EV_SYN, SYN_REPORT, 0); } t_up();
			}
			else if (sscanf(line, "kd %u", &code) == 1 && code < 256) key_ev(code, true);
			else if (sscanf(line, "ku %u", &code) == 1 && code < 256) key_ev(code, false);
			else if (!strcmp(line, "r")) release_all();
		}
		line = nl + 1;
	}
	in_len -= line - in_buf; memmove(in_buf, line, in_len);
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
static void ctl_readable(int fd) {
	int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC); if (c < 0) return;
	struct timeval tv = { 1, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	char b[300] = ""; ssize_t n = recv(c, b, sizeof b - 1, 0); if (n < 0) n = 0; b[n] = 0; b[strcspn(b, "\r\n")] = 0;
	bool was = C.on;
	if (!strcmp(b, "screen") || !strncmp(b, "app ", 4)) { if (server_start()) C.on = true; }   /* one app: the whole screen here */
	else if (!strcmp(b, "stop")) {
		C.on = false; release_all(); C.off_since = c_now();
		pthread_mutex_lock(&C.mx); free(C.full); C.full = NULL; C.flen = 0; pthread_cond_broadcast(&C.pub_cv); pthread_mutex_unlock(&C.mx);
	}
	else if (!strncmp(b, "control ", 8)) { C.control = atoi(b + 8); if (!C.control) release_all(); }
	else if (!strncmp(b, "sharp ", 6)) C.sharp = atoi(b + 6);
	else if (!strncmp(b, "sound ", 6)) { C.sound = atoi(b + 6); if (C.on) sound_route(C.sound); }
	else if (!strncmp(b, "fps ", 4)) { int f = atoi(b + 4); C.fps_cap = f < 10 ? 10 : f > 60 ? 60 : f; }
	if (C.on && !was && C.sound) sound_route(true);
	if (!C.on && was && C.sound) sound_route(false);
	if (C.on && (!was || strcmp(b, "status"))) { if (last) make_job(true, 0, 0, lw, lh); else need_full = true; }
	char ip[64]; local_ip(ip, sizeof ip);
	char o[700]; int on = snprintf(o, sizeof o,
		"{\"mode\":\"%s\",\"app\":\"\",\"app_open\":false,\"app_visible\":false,\"url\":\"http://%s:%d\",\"port\":%d,\"viewers\":%d,\"fps\":%.1f,\"control\":%s,\"sharp\":%s,\"size\":\"%dx%d\",\"fps_cap\":%d,\"sound\":%s,\"clip\":false,\"standalone\":true,\"input\":%s,\"capture\":%s}\n",
		C.on ? "screen" : "off", ip, C.port, C.port, C.on ? watching_n() : 0, C.on && watched() ? C.fps : 0.0, C.control ? "true" : "false", C.sharp ? "true" : "false",
		C.fw, C.fh, C.fps_cap, C.sound ? "true" : "false", uinput_failed ? "false" : "true", scm ? "true" : "false");
	sendall(c, o, on); close(c);
}

int main(int argc, char **argv) {
	const char *rd = getenv("XDG_RUNTIME_DIR"); if (!rd) { fprintf(stderr, "goya-castd: no XDG_RUNTIME_DIR\n"); return 1; }
	dpy = wl_display_connect(NULL); if (!dpy) { fprintf(stderr, "goya-castd: no Wayland desktop\n"); return 1; }
	struct wl_registry *reg = wl_display_get_registry(dpy); wl_registry_add_listener(reg, &reg_l, NULL);
	wl_display_roundtrip(dpy); wl_display_roundtrip(dpy);
	if (!scm || !shm || !out) fprintf(stderr, "goya-castd: this desktop cannot share its screen (no wlr-screencopy)\n");
	char sp[300]; snprintf(sp, sizeof sp, "%s/goya-cast.sock", rd);
	/* one at a time: the desktop or another goya-castd may answer already */
	int t = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, "%s", sp);
	if (!connect(t, (struct sockaddr *)&a, sizeof a)) { close(t); return 0; }
	close(t); unlink(sp);
	int ctl = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (bind(ctl, (struct sockaddr *)&a, sizeof a) || listen(ctl, 4)) { perror("goya-castd: socket"); return 1; }
	if (pipe2(C.in_pipe, O_CLOEXEC | O_NONBLOCK)) return 1;
	long cpus = sysconf(_SC_NPROCESSORS_ONLN); C.workers = cpus >= 2 ? 2 : 1;
	for (int i = 0; i < C.workers; i++) { pthread_t th; pthread_create(&th, NULL, encoder, NULL); pthread_detach(th); }
	C.fps_t = c_now(); C.off_since = c_now();
	for (;;) {
		int wait = capture_wait();
		if (!C.on && c_now() - C.off_since > 60000) break;   /* not sharing for a minute: done */
		while (wl_display_prepare_read(dpy)) wl_display_dispatch_pending(dpy);
		wl_display_flush(dpy);
		struct pollfd p[3] = { { wl_display_get_fd(dpy), POLLIN }, { ctl, POLLIN }, { C.in_pipe[0], POLLIN } };
		int r = poll(p, 3, wait < 0 || wait > 1000 ? 1000 : wait);
		if (r > 0 && (p[0].revents & POLLIN)) wl_display_read_events(dpy); else wl_display_cancel_read(dpy);
		if (r > 0 && (p[0].revents & (POLLERR | POLLHUP))) break;   /* the desktop is gone */
		wl_display_dispatch_pending(dpy);
		if (r > 0 && (p[1].revents & POLLIN)) ctl_readable(ctl);
		if (r > 0 && (p[2].revents & POLLIN)) in_readable();
	}
	if (C.on && C.sound) sh_run("goya-allshare-sound off", -1);
	unlink(sp);
	return 0;
}
