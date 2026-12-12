/* goya-sounds: plays the desktop's short sounds (key clicks, touches, lock...) for goya-desktop.
 * The desktop starts it once and writes one file path per line on its standard input. Each sound is decoded once
 * (GStreamer) and kept in memory; it is played straight to ALSA ("default", which is PipeWire on the tablet), and the
 * sound device is closed again after 3 quiet seconds. Before this, every key click started a pw-play process.
 * ALSA is opened with dlopen, so no ALSA headers are needed to build it. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct _snd_pcm snd_pcm_t;
static int (*p_open)(snd_pcm_t **, const char *, int, int);
static int (*p_set_params)(snd_pcm_t *, int, int, unsigned, unsigned, int, unsigned);
static long (*p_writei)(snd_pcm_t *, const void *, unsigned long);
static int (*p_recover)(snd_pcm_t *, int, int);
static int (*p_drop)(snd_pcm_t *);
static int (*p_drain)(snd_pcm_t *);
static int (*p_close)(snd_pcm_t *);
static int (*p_nonblock)(snd_pcm_t *, int);
#define RATE 48000
#define FMT_S16_LE 2
#define ACCESS_RW_INTERLEAVED 3

typedef struct { char *path; short *pcm; size_t frames; } sound;
static sound S[64]; static int ns;

static bool alsa_load(void) {
	void *h = dlopen("libasound.so.2", RTLD_NOW); if (!h) return false;
	p_open = dlsym(h, "snd_pcm_open"); p_set_params = dlsym(h, "snd_pcm_set_params"); p_writei = dlsym(h, "snd_pcm_writei");
	p_recover = dlsym(h, "snd_pcm_recover"); p_drop = dlsym(h, "snd_pcm_drop"); p_drain = dlsym(h, "snd_pcm_drain");
	p_close = dlsym(h, "snd_pcm_close"); p_nonblock = dlsym(h, "snd_pcm_nonblock");
	return p_open && p_set_params && p_writei && p_recover && p_drop && p_close;
}
static sound *decode(const char *path) {
	for (int i = 0; i < ns; i++) if (!strcmp(S[i].path, path)) return &S[i];
	char *esc = g_strescape(path, NULL);
	char *desc = g_strdup_printf("filesrc location=\"%s\" ! decodebin ! audioconvert ! audioresample ! "
		"audio/x-raw,format=S16LE,rate=%d,channels=2,layout=interleaved ! appsink name=s sync=false", esc, RATE);
	g_free(esc);
	GstElement *p = gst_parse_launch(desc, NULL); g_free(desc);
	if (!p) return NULL;
	GstElement *sink = gst_bin_get_by_name(GST_BIN(p), "s");
	gst_element_set_state(p, GST_STATE_PLAYING);
	short *pcm = NULL; size_t n = 0;
	for (;;) {
		GstSample *smp = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
		if (!smp) break;
		GstBuffer *b = gst_sample_get_buffer(smp); GstMapInfo m;
		if (b && gst_buffer_map(b, &m, GST_MAP_READ)) {
			pcm = realloc(pcm, n * 4 + m.size); memcpy((char *)pcm + n * 4, m.data, m.size); n += m.size / 4;
			gst_buffer_unmap(b, &m);
		}
		gst_sample_unref(smp);
		if (n > RATE * 10) break;   /* short sounds only */
	}
	gst_element_set_state(p, GST_STATE_NULL); gst_object_unref(sink); gst_object_unref(p);
	if (getenv("GOYA_SOUNDS_DEBUG")) fprintf(stderr, "decoded %s: %zu frames\n", path, n);
	if (!n) { free(pcm); return NULL; }
	for (size_t i = 0; i < n * 2; i++) pcm[i] = (short)(pcm[i] * 0.8);   /* the old pw-play --volume=0.8 */
	if (ns == 64) { free(S[0].path); free(S[0].pcm); memmove(&S[0], &S[1], 63 * sizeof *S); ns--; }
	S[ns] = (sound){ strdup(path), pcm, n };
	return &S[ns++];
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv) {
	gst_init(&argc, &argv);
	bool alsa = alsa_load();
	snd_pcm_t *pcm = NULL; double last = 0;
	char line[1200]; size_t ll = 0;
	for (;;) {
		struct pollfd pf = { 0, POLLIN, 0 };
		int r = poll(&pf, 1, pcm ? 500 : -1);
		if (pcm && now() - last > 3) { if (p_drain) p_drain(pcm); p_close(pcm); pcm = NULL; }   /* quiet: let the device sleep */
		if (r <= 0) continue;
		ssize_t n = read(0, line + ll, sizeof line - 1 - ll);
		if (n <= 0) break;   /* the desktop went away */
		ll += n; line[ll] = 0;
		char *s = line, *nl;
		while ((nl = strchr(s, '\n'))) {
			*nl = 0;
			if (*s) {
				sound *sd = decode(s);
				if (sd && alsa && !pcm && (p_open(&pcm, "default", 0, 0) < 0 || p_set_params(pcm, FMT_S16_LE, ACCESS_RW_INTERLEAVED, 2, RATE, 1, 60000) < 0)) { if (pcm) p_close(pcm); pcm = NULL; }
				if (sd && pcm) {
					{
						p_drop(pcm);   /* a new click cuts the old one, like a real keyboard */
						if (p_set_params(pcm, FMT_S16_LE, ACCESS_RW_INTERLEAVED, 2, RATE, 1, 60000) < 0) {}
						size_t off = 0;
						while (off < sd->frames) {
							long w = p_writei(pcm, sd->pcm + off * 2, sd->frames - off);
							if (w < 0) { if (p_recover(pcm, (int)w, 1) < 0) break; continue; }
							off += w;
						}
						last = now();
					}
				} else {   /* no ALSA device here: the old way */
					char *q = g_shell_quote(s), *c = g_strdup_printf("pw-play --volume=0.8 %s 2>/dev/null || paplay %s 2>/dev/null &", q, q);
					if (system(c)) {}
					g_free(q); g_free(c);
				}
			}
			s = nl + 1;
		}
		ll -= s - line; memmove(line, s, ll);
	}
	if (pcm) p_close(pcm);
	return 0;
}
