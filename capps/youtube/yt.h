/* TabWizDE YouTube: shared declarations */
#pragma once
#include "tw.h"
#include <json-c/json.h>
#include <pthread.h>

typedef struct {
	char id[16];
	char *title, *author, *when;
	long views; int len;
	char thumb[600];
	char srv[256];                 /* server that listed it */
	cairo_surface_t *img; int img_state;   /* 0 none, 1 loading, 2 done, 3 failed */
} yt_vid;

typedef struct { yt_vid *v; int n, cap; } yt_list;
void yt_list_free(yt_list *l);
void yt_list_add(yt_list *l, yt_vid *v);

/* servers (lists from notPipe.json; the checking and choosing logic is Goya's own) */
enum { SRV_INV, SRV_PIPED, SRV_YT2009 };
void srv_init(void);                         /* cached list now, refresh in the background */
int srv_alive(int kind);                     /* how many usable */
const char *srv_status(void);
bool srv_ready(void);
void srv_refresh_now(void);
int srv_probe_cli(bool refresh);

/* blocking calls, from worker threads */
typedef struct { char kind[24]; char q[256]; int page; char extra[96]; } yt_query;   /* extra: more Invidious search parameters (&date=week...) */
bool yt_feed(const yt_query *q, yt_list *out, char *err, size_t errn);
typedef struct {
	char id[16]; char *title, *author, *desc, *when; long views, likes; int len;
	char srv[256]; int srv_kind;
	yt_list related;
} yt_info;
bool yt_video_info(const char *id, yt_info *out, char *err, size_t errn);
void yt_info_free(yt_info *i);

/* stream candidates: generated lazily, each one checked (first bytes) before it is handed to the player */
typedef struct yt_streams yt_streams;
yt_streams *yt_streams_new(const char *id, const char *meta_srv, bool hq, int len_s);
bool yt_streams_next(yt_streams *s, char *video, size_t vn, char *audio, size_t an, char *label, size_t ln);   /* false: none left */
void yt_streams_free(yt_streams *s);
void yt_mark_good(const char *srv);
void yt_mark_bad(const char *srv, bool connection_error);

/* the sound only (AAC, itag 140: cheaper to decode than Opus), checked; false: no server gave it */
bool yt_audio_url(const char *id, char *out, size_t n);

/* thumbnails */
cairo_surface_t *yt_thumb_load(const char *id, const char *url, int w, int h);   /* worker thread */
