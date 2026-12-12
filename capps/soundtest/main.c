/* TabWizDE Sound test: is missing sound the system (kernel / ALSA driver / mixer) or the desktop (PipeWire)?
 * Test 1 plays straight to the sound card, test 2 through PipeWire like every app. The report is saved to
 * ~/goya-soundtest.txt.   goya-soundtest --report  prints the report only. */
#define _GNU_SOURCE
#include "tw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *out; static bool busy; static char title[80];

static void add(char **s, const char *fmt, const char *a, const char *b) {
	char *n = NULL; if (asprintf(&n, fmt, *s ? *s : "", a, b) < 0) return; free(*s); *s = n;
}
static char *report(void) {
	static const char *sec[][2] = {
		{ "sound cards (kernel)", "cat /proc/asound/cards" }, { "playback devices", "aplay -l 2>&1" },
		{ "kernel messages", "dmesg 2>/dev/null | grep -iE 'asoc|snd|audio|codec|88pm|pxa.*ssp|i2s' | tail -30" },
		{ "mixer (card 0)", "amixer -c 0 scontents 2>&1 | head -120" },
		{ "PipeWire / WirePlumber", "systemctl --user is-active pipewire pipewire-pulse wireplumber 2>&1" },
		{ "PipeWire sinks", "wpctl status 2>&1 | sed -n '/Audio/,/Video/p'" }, { "default sink volume", "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>&1" },
		{ "user groups", "id" } };
	char *body = NULL;
	for (size_t i = 0; i < sizeof sec / sizeof *sec; i++) {
		char *q = tw_shq(sec[i][1]), *o = tw_sh_out("timeout 10 sh -c %s 2>&1", q); free(q);
		char h[300]; snprintf(h, sizeof h, "### %s\n$ %s\n", sec[i][0], sec[i][1]);
		add(&body, "%s%s%s\n", h, o); free(o);
	}
	char *v = NULL;
	char *cards = tw_sh_out("cat /proc/asound/cards 2>&1");
	if (strstr(cards, "no soundcards") || !*cards) add(&v, "%s%s%s", "SYSTEM: the kernel has no sound card. The driver (ASoC machine/codec) is not loaded: a kernel / device-tree problem, not the desktop.\n", "");
	else {
		char *st = tw_sh_out("wpctl status 2>&1");
		if (strstr(st, "Dummy Output") || strstr(st, "auto_null")) add(&v, "%s%s%s", "DESKTOP/PIPEWIRE: a card exists but PipeWire only has \"Dummy Output\": WirePlumber did not open the card.\n", "");
		char *a = tw_sh_out("systemctl --user is-active pipewire 2>&1");
		if (strncmp(a, "active", 6)) add(&v, "%s%s%s", "DESKTOP: PipeWire is not running for this user.\n", "");
		char *m = tw_sh_out("amixer -c 0 scontents 2>&1");
		if (strstr(m, "[off]")) add(&v, "%s%s%s", "MIXER: some playback switches are [off]; \"Unmute the card\" may help.\n", "");
		free(st); free(a); free(m);
	}
	free(cards);
	char *all = NULL;
	if (asprintf(&all, "VERDICT\n%s\n%s", v ? v : "No obvious fault found; use the two playback tests.\n", body ? body : "") < 0) all = strdup("");
	free(v); free(body);
	char p[512]; snprintf(p, sizeof p, "%s/goya-soundtest.txt", getenv("HOME")); tw_write_file(p, all, strlen(all));
	return all;
}
#define TONE "/usr/share/sounds/alsa/Front_Center.wav"
static int which;
static void work(void *ud) {
	(void)ud; char *r = NULL;
	if (which == 0) r = report();
	else if (which == 1) r = tw_sh_out("(pactl suspend-sink @DEFAULT_SINK@ 1 2>/dev/null; if [ -f " TONE " ]; then timeout 15 aplay -D plughw:0,0 " TONE "; else timeout 15 speaker-test -D plughw:0,0 -c 2 -t sine -f 660 -l 1; fi; pactl suspend-sink @DEFAULT_SINK@ 0 2>/dev/null) 2>&1; echo; echo '(finished)'");
	else if (which == 2) r = tw_sh_out("f=" TONE "; [ -f $f ] || f=/usr/share/sounds/freedesktop/stereo/bell.oga; timeout 15 pw-play \"$f\" 2>&1 || timeout 15 paplay \"$f\" 2>&1; echo '(finished)'");
	else r = tw_sh_out("for c in $(amixer -c 0 scontrols | sed -E \"s/Simple mixer control '([^']*)',.*/\\1/\"); do amixer -c 0 -q sset \"$c\" unmute 2>/dev/null; amixer -c 0 -q sset \"$c\" 80%% 2>/dev/null; done; alsactl store 2>&1; echo done");
	free(out); out = r;
}
static void done(void *ud) { (void)ud; busy = false; tw_redraw(); }
static void run(int w, const char *t) { if (busy) return; which = w; busy = true; snprintf(title, sizeof title, "%s", t); tw_scroll_to(tw_id("out", 0), 0); tw_thread(work, done, NULL); tw_redraw(); }

static void frame(cairo_t *cr, int w, int h) {
	tw_background(cr);
	tw_actionbar(cr, "ics-settings/ic_settings_sound", "Sound test", false);
	double y = TW_AB_H + 10;
	const char *intro = "Test 1 plays directly to the sound card. If you hear test 1 but not test 2, the desktop (PipeWire) is the problem. If you hear neither, it is the system (driver or mixer).";
	double ih = tw_text_h(intro, w - 32, 15, 0);
	tw_text(cr, intro, tw_r(16, y, w - 32, ih), 15, 0x333333, TW_WRAP); y += ih + 10;
	static const char *labels[4] = { "1. Card directly", "2. Through PipeWire", "Unmute the card", "Report" };
	static const int map[4] = { 1, 2, 3, 0 };
	double bw = (w - 32 - 3 * 8) / 4.0;
	for (int i = 0; i < 4; i++) if (tw_button(tw_id("b", i), cr, tw_r(16 + i * (bw + 8), y, bw, 48), labels[i])) run(map[i], labels[i]);
	y += 60;
	tw_text(cr, busy ? "Working…" : title, tw_r(16, y, w - 32, 24), 16, 0x33b5e5, TW_BOLD); y += 28;
	tw_rect r = tw_r(8, y, w - 16, h - y - 8);
	tw_fill_rect(cr, r, 0xffffff);
	const char *t = out ? out : "";
	double th = tw_text_h(t, r.w - 20, 13, 0) + 20;
	double off = tw_scroll_begin(cr, tw_id("out", 0), r, th);
	tw_text(cr, t, tw_r(r.x + 10, r.y + 10 - off, r.w - 20, th), 13, 0x222222, TW_WRAP);
	tw_scroll_end(cr);
	if (busy) tw_spinner(cr, w - 40, y - 16, 24);
}

int main(int argc, char **argv) {
	if (argc > 1 && !strcmp(argv[1], "--report")) { char *r = report(); fputs(r, stdout); free(r); return 0; }
	if (!tw_init(argc, argv, "goya-soundtest", "Sound test")) return 1;
	tw_set_dark(false);
	run(0, "Report (saved to ~/goya-soundtest.txt)");
	tw_run(frame);
	return 0;
}
