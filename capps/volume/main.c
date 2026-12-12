/* TabWizDE Volume — the expanded volume panel (opened from the volume pop-up's settings button, floating).
 * Media volume, the volume of every app that plays sound, the sound output and Bluetooth audio devices.
 * Data from pactl (JSON) and bluetoothctl in a worker thread every 3 s. Light holo look. */
#include "tw.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char name[200], desc[200], sub[200]; int index; double vol; } chan;
typedef struct { char mac[40], name[120]; bool con; } btdev;
typedef struct {
	chan sinks[8]; int ns; char def[200];
	chan apps[16]; int na;
	btdev bt[8]; int nb;
} snapshot;

static snapshot S; static bool have, busy;
static double sliding_until;          /* do not overwrite a slider the finger just moved */

static double vol_of(json_object *o) {
	json_object *v; if (!json_object_object_get_ex(o, "volume", &v)) return 0.5;
	double sum = 0; int n = 0;
	json_object_object_foreach(v, k, ch) { (void)k; json_object *p; if (json_object_object_get_ex(ch, "value_percent", &p)) { sum += atof(json_object_get_string(p)); n++; } }
	return n ? sum / n / 100.0 : 0.5;
}
static const char *str(json_object *o, const char *k) { json_object *v; return json_object_object_get_ex(o, k, &v) ? json_object_get_string(v) : ""; }
static const char *prop(json_object *o, const char *k) { json_object *p; return json_object_object_get_ex(o, "properties", &p) ? str(p, k) : ""; }

static void work(void *ud) {
	snapshot *s = ud; memset(s, 0, sizeof *s);
	char *out = tw_sh_out("pactl --format=json list sinks 2>/dev/null");
	json_object *j = json_tokener_parse(out); free(out);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j) && s->ns < 8; i++) {
			json_object *o = json_object_array_get_idx(j, i); chan *c = &s->sinks[s->ns++];
			snprintf(c->name, sizeof c->name, "%s", str(o, "name")); snprintf(c->desc, sizeof c->desc, "%s", str(o, "description"));
			c->vol = vol_of(o);
		}
	json_object_put(j);
	out = tw_sh_out("pactl --format=json list sink-inputs 2>/dev/null");
	j = json_tokener_parse(out); free(out);
	if (j && json_object_is_type(j, json_type_array))
		for (size_t i = 0; i < json_object_array_length(j) && s->na < 16; i++) {
			json_object *o = json_object_array_get_idx(j, i); chan *c = &s->apps[s->na++];
			json_object *ix; c->index = json_object_object_get_ex(o, "index", &ix) ? json_object_get_int(ix) : -1;
			const char *n = prop(o, "application.name"); if (!*n) n = prop(o, "media.name"); if (!*n) n = "App";
			snprintf(c->desc, sizeof c->desc, "%s", n); snprintf(c->sub, sizeof c->sub, "%s", prop(o, "media.name"));
			c->vol = vol_of(o);
		}
	json_object_put(j);
	out = tw_sh_out("pactl get-default-sink 2>/dev/null"); out[strcspn(out, "\n")] = 0; snprintf(s->def, sizeof s->def, "%s", out); free(out);
	/* paired Bluetooth devices that are audio devices */
	out = tw_sh_out("command -v bluetoothctl >/dev/null && (bluetoothctl devices Paired 2>/dev/null || bluetoothctl paired-devices 2>/dev/null)");
	for (char *l = strtok(out, "\n"); l && s->nb < 8; l = strtok(NULL, "\n")) {
		char mac[40], name[120];
		if (sscanf(l, "Device %39s %119[^\n]", mac, name) != 2) continue;
		char *info = tw_sh_out("bluetoothctl info %s 2>/dev/null", mac);
		if (strcasestr(info, "audio")) { btdev *b = &s->bt[s->nb++]; snprintf(b->mac, sizeof b->mac, "%s", mac); snprintf(b->name, sizeof b->name, "%s", name); b->con = strstr(info, "Connected: yes"); }
		free(info);
	}
	free(out);
}
static snapshot fresh;
static void done(void *ud) { (void)ud; if (tw_now() > sliding_until) S = fresh; have = true; busy = false; tw_redraw(); }
static void refresh(void *ud) { (void)ud; if (busy) return; busy = true; tw_thread(work, done, &fresh); }

/* set volumes without a process per frame: at most every 90 ms while the finger moves, and once at the end */
static char pending_cmd[400]; static double last_set;
static void set_later(const char *cmd) { snprintf(pending_cmd, sizeof pending_cmd, "%s", cmd); sliding_until = tw_now() + 3500; }
static void flush(bool force) {
	if (!pending_cmd[0] || (!force && tw_now() - last_set < 90)) return;
	tw_spawn(pending_cmd); pending_cmd[0] = 0; last_set = tw_now();
}

static void cmd_bg(void *ud) { char *c = ud; char *o = tw_sh_out("%s", c); free(o); free(c); }
static void cmd_done(void *ud) { (void)ud; refresh(NULL); }
static void run_then_refresh(char *cmd) { tw_thread(cmd_bg, cmd_done, cmd); }

#define FG 0x222222
#define SUB 0x777777

static double slider_row(cairo_t *cr, double y, int w, int id, const char *pic, const char *name, const char *sub, double *v, bool *moved) {
	double h = sub && *sub ? 92 : 76;
	tw_pic_fit(cr, pic, tw_r(12, y + 8, 40, 40));
	tw_text(cr, name, tw_r(64, y + 8, w - 80, 24), 17, FG, 0);
	if (sub && *sub) tw_text(cr, sub, tw_r(64, y + 32, w - 80, 18), 13, SUB, 0);
	*moved = tw_slider(id, cr, tw_r(56, y + h - 46, w - 72, 44), v);
	tw_fill_rect(cr, tw_r(0, y + h - 1, w, 1), 0xdcdcdc);
	return h;
}

static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	cairo_set_source_rgb(cr, 0xf4 / 255.0, 0xf4 / 255.0, 0xf4 / 255.0); cairo_paint(cr);
	if (!have) { tw_spinner(cr, w / 2.0, h / 2.0, 48); return; }
	double total = 40 + 92 + 40 + (S.na ? S.na * 92 : 44) + 40 + S.ns * 60 + 40 + (S.nb ? S.nb * 72 : 44) + 70;
	tw_rect area = tw_r(0, 0, w, h);
	double y = -tw_scroll_begin(cr, tw_id("vol", 0), area, total);
	bool moved;
	chan *def = NULL; for (int i = 0; i < S.ns; i++) if (!strcmp(S.sinks[i].name, S.def)) def = &S.sinks[i];
	if (!def && S.ns) def = &S.sinks[0];

	tw_section(cr, tw_r(0, y, w, 36), "Volume"); y += 40;
	if (def) {
		y += slider_row(cr, y, w, tw_id("master", 0), "ics-framework/ic_audio_vol", "Media", def->desc, &def->vol, &moved);
		if (moved) { char *q = tw_shq(def->name); char c[400]; snprintf(c, sizeof c, "pactl set-sink-volume %s %d%%", q, (int)(def->vol * 100 + 0.5)); free(q); set_later(c); }
	} else { tw_text(cr, "No sound device", tw_r(16, y, w - 32, 44), 15, SUB, TW_MIDDLE); y += 44; }

	tw_section(cr, tw_r(0, y, w, 36), "Applications"); y += 40;
	if (!S.na) { tw_text(cr, "No app is playing sound", tw_r(16, y, w - 32, 44), 15, SUB, TW_MIDDLE); y += 44; }
	for (int i = 0; i < S.na; i++) {
		chan *a = &S.apps[i];
		y += slider_row(cr, y, w, tw_id("app", a->index), "ics-framework/ic_audio_system", a->desc, strcmp(a->sub, a->desc) ? a->sub : "", &a->vol, &moved);
		if (moved) { char c[200]; snprintf(c, sizeof c, "pactl set-sink-input-volume %d %d%%", a->index, (int)(a->vol * 100 + 0.5)); set_later(c); }
	}

	tw_section(cr, tw_r(0, y, w, 36), "Sound output"); y += 40;
	for (int i = 0; i < S.ns; i++) {
		tw_rect r = tw_r(0, y, w, 60);
		if (tw_row(tw_id("out", i), cr, r) && strcmp(S.def, S.sinks[i].name)) {
			char *q = tw_shq(S.sinks[i].name);
			/* the default output, and what is playing moves there too */
			char *c = tw_strdup_printf("pactl set-default-sink %s; for i in $(pactl list short sink-inputs | cut -f1); do pactl move-sink-input $i %s; done", q, q);
			free(q); snprintf(S.def, sizeof S.def, "%s", S.sinks[i].name); run_then_refresh(c);
		}
		tw_text(cr, S.sinks[i].desc, tw_r(16, y, w - 90, 60), 17, FG, TW_MIDDLE);
		char n[120]; snprintf(n, sizeof n, "ics-framework/tw_btn_radio_%s_holo_light", strcmp(S.def, S.sinks[i].name) ? "off" : "on");
		tw_pic_fit(cr, n, tw_r(w - 60, y, 44, 60));
		tw_fill_rect(cr, tw_r(0, y + 59, w, 1), 0xdcdcdc);
		y += 60;
	}

	tw_section(cr, tw_r(0, y, w, 36), "Bluetooth audio"); y += 40;
	if (!S.nb) { tw_text(cr, "No paired Bluetooth audio device", tw_r(16, y, w - 32, 44), 15, SUB, TW_MIDDLE); y += 44; }
	for (int i = 0; i < S.nb; i++) {
		btdev *b = &S.bt[i];
		tw_pic_fit(cr, "ics-framework/ic_audio_bt", tw_r(12, y + 14, 40, 40));
		tw_text(cr, b->name, tw_r(64, y + 12, w - 220, 24), 17, FG, 0);
		tw_text(cr, b->con ? "Connected" : "Paired", tw_r(64, y + 38, w - 220, 18), 13, SUB, 0);
		if (tw_button(tw_id("bt", i), cr, tw_r(w - 150, y + 12, 138, 46), b->con ? "Disconnect" : "Connect"))
			run_then_refresh(tw_strdup_printf("bluetoothctl %s %s", b->con ? "disconnect" : "connect", b->mac));
		tw_fill_rect(cr, tw_r(0, y + 71, w, 1), 0xdcdcdc);
		y += 72;
	}
	if (tw_button(tw_id("btset", 0), cr, tw_r(16, y + 12, w - 32, 46), "Bluetooth settings")) tw_spawn("goya-settings bluetooth");
	tw_scroll_end(cr);
	flush(!tw_pointer(NULL, NULL));
	if (pending_cmd[0]) tw_animate();
}

int main(int argc, char **argv) {
	if (!tw_init(argc, argv, "goya-volume", "Volume")) return 1;
	tw_set_dark(false);
	refresh(NULL); tw_timer(3000, true, refresh, NULL);
	tw_run(frame);
	return 0;
}
