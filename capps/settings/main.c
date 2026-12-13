/* TabWizDE Settings — the P3110 (TouchWiz UX, Android 4.0.4) Settings: two panes, the grey category list with the
 * notch on the chosen one, the light pages with blue section bars, TouchWiz check boxes and switches.
 *   goya-settings [page]          wifi bt sound display wallpaper lockscreen home clocks theme battery storage apps
 *                                 language memory date about | samsung-keyboard
 *   goya-settings uninstall ID    (the home screen's "drag to Uninstall") */
#define _GNU_SOURCE
#include "tw.h"
#include <crypt.h>
#include <ctype.h>
#include <dirent.h>
#include <glob.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define BT_ON "systemctl start bluetooth; rfkill unblock bluetooth; sleep 1; bluetoothctl power on"
#define BT_OFF "bluetoothctl power off; rfkill block bluetooth; systemctl stop bluetooth"
static char HOME_[PATH_MAX];

/* ------------------------------------------------------------------ small helpers */
static bool readf(const char *p, char *out, size_t n) {
	FILE *f = fopen(p, "r"); if (!f) { out[0] = 0; return false; }
	size_t k = fread(out, 1, n - 1, f); fclose(f); out[k] = 0;
	while (k && (out[k - 1] == '\n' || out[k - 1] == ' ' || out[k - 1] == 0)) out[--k] = 0;
	return true;
}
static bool cfg_on(const char *k, const char *def) { return tw_cfg(k, def)[0] == '1'; }
static void cfg_bool(const char *k, bool v) { tw_cfg_set(k, v ? "1" : "0"); }
static int rfkill_on(const char *kind) {
	int on = -1;
	for (int i = 0; i < 16; i++) {
		char p[96], t[32]; snprintf(p, sizeof p, "/sys/class/rfkill/rfkill%d/type", i); if (!readf(p, t, sizeof t)) continue;
		if (strcmp(t, kind)) continue;
		snprintf(p, sizeof p, "/sys/class/rfkill/rfkill%d/soft", i);
		readf(p, t, sizeof t);
		on = atoi(t) == 0;
	}
	return on;
}
static void bg_cmd(const char *cmd) { char *c = tw_strdup_printf("%s >/dev/null 2>&1", cmd); tw_spawn(c); free(c); }

/* ------------------------------------------------------------------ page layout (immediate rows) */
static cairo_t *CR; static double RX, RW, RY, CLIP_Y, CLIP_H; static int RID;   /* the right pane while drawing */
static bool visible(double h) { return RY + h >= CLIP_Y && RY <= CLIP_Y + CLIP_H; }
/* search: every page is run once without drawing ("collect"), each row title is kept with its page and place */
static bool COLLECT; static int COL_CAT; static void (*COL_SUB)(void); static const char *COL_SUBT; static double COL_Y0; static char COL_SEC[100];
typedef struct { char title[160], where[200]; int cat; void (*sub)(void); const char *subt; double y; } hit;
static hit *HITS; static int nhits, caphits;
static void idx(const char *t, const char *sub) {
	if (!COLLECT || !t || !*t) return;
	for (int i = 0; i < nhits; i++) if (HITS[i].cat == COL_CAT && HITS[i].sub == COL_SUB && !strcmp(HITS[i].title, t)) return;
	if (nhits == caphits) { caphits = caphits ? caphits * 2 : 256; HITS = realloc(HITS, caphits * sizeof *HITS); }
	hit *h = &HITS[nhits++]; snprintf(h->title, sizeof h->title, "%s", t);
	snprintf(h->where, sizeof h->where, "%s%s%s", COL_SEC, sub && *sub ? "  -  " : "", sub && *sub ? sub : "");
	h->cat = COL_CAT; h->sub = COL_SUB; h->subt = COL_SUBT; h->y = RY - COL_Y0;
}
static void section(const char *t) {
	if (COLLECT) snprintf(COL_SEC, sizeof COL_SEC, "%s", t);
	if (visible(30)) { tw_rect r = tw_r(RX, RY + 8, RW, 26); if (!tw_9(CR, "ics-framework/tw_list_section_divider_holo_light", r)) tw_fill_rect(CR, r, 0x5a6670); tw_text(CR, t, tw_r(r.x + 10, r.y, r.w - 20, r.h), 13, 0xffffff, TW_MIDDLE | TW_BOLD); }
	RY += 38;
}
/* a row: title, optional second line, optional value on the right; returns true on tap */
static bool row_ex(const char *title, const char *sub, const char *value, bool tappable, uint32_t tcol, double right) {
	double h = sub && *sub ? 64 : 56;
	if (sub && *sub) { double sh = tw_text_h(sub, RW - 24 - right, 12.5, TW_WRAP); if (sh > 18) h = 46 + sh; }
	idx(title, sub);
	int id = tw_id("row", ++RID); bool t = false;
	if (visible(h)) {
		tw_rect r = tw_r(RX, RY, RW, h);
		if (tappable) t = tw_row(id, CR, r);
		tw_text(CR, title, tw_r(RX + 12, RY + (sub && *sub ? 10 : 0), RW - 24 - right, sub && *sub ? 24 : h), 16.5, tcol, sub && *sub ? 0 : TW_MIDDLE);
		if (sub && *sub) tw_text(CR, sub, tw_r(RX + 12, RY + 36, RW - 24 - right, h - 40), 12.5, 0x7c7c7c, TW_WRAP);
		if (value) tw_text(CR, value, tw_r(RX + RW - 12 - (right > 0 ? right : 200), RY, (right > 0 ? right : 200), h), 13, 0x7c7c7c, TW_MIDDLE | TW_RIGHT);
		tw_fill_rect(CR, tw_r(RX, RY + h - 1, RW, 1), 0xe1e1e1);
	}
	RY += h; return t;
}
static bool row(const char *title, const char *sub) { return row_ex(title, sub, NULL, true, 0x1e1e1e, 0); }
static void info(const char *title, const char *sub) { row_ex(title, sub, NULL, false, 0x1e1e1e, 0); }
static void value_row(const char *title, const char *value) { row_ex(title, NULL, value, false, 0x1e1e1e, 0); }
static bool dim_row(const char *title, const char *sub) { return row_ex(title, sub, NULL, false, 0xa0a0a0, 0); }
static bool check_row(const char *title, const char *sub, bool *v) {
	double y = RY; bool t = row_ex(title, sub, NULL, true, 0x1e1e1e, 56);
	double h = RY - y; bool old = *v;
	if (y + h >= CLIP_Y && y <= CLIP_Y + CLIP_H) tw_check(tw_id("chk", RID), CR, tw_r(RX + RW - 56, y + (h - 48) / 2, 48, 48), v);
	if (t) *v = !*v;
	return *v != old;
}
static bool cfg_check(const char *title, const char *sub, const char *key, const char *def) {
	bool v = cfg_on(key, def); if (check_row(title, sub, &v)) { cfg_bool(key, v); return true; } return false;
}
static void para(const char *t) { double h = tw_text_h(t, RW - 24, 12.5, TW_WRAP) + 16; if (visible(h)) tw_text(CR, t, tw_r(RX + 12, RY + 8, RW - 24, h), 12.5, 0x7c7c7c, TW_WRAP); RY += h; }
static bool slider(double *v) { bool c = false; if (visible(56)) c = tw_slider(tw_id("sl", ++RID), CR, tw_r(RX + 12, RY + 8, RW - 24, 40), v); else ++RID; RY += 56; return c; }

/* ------------------------------------------------------------------ choose-one dialog */
static bool ch_open; static char ch_title[100]; static const char *ch_items[16]; static char ch_store[16][160]; static int ch_n, ch_sel;
static void (*ch_cb)(int);
static void choose(const char *title, const char **items, int n, int sel, void (*cb)(int)) {
	snprintf(ch_title, sizeof ch_title, "%s", title); ch_n = n < 16 ? n : 16; ch_sel = sel; ch_cb = cb;
	for (int i = 0; i < ch_n; i++) { snprintf(ch_store[i], sizeof ch_store[i], "%s", items[i]); ch_items[i] = ch_store[i]; }
	ch_open = true; tw_redraw();
}
static int index_of(const char **keys, int n, const char *v) { for (int i = 0; i < n; i++) if (!strcmp(keys[i], v)) return i; return 0; }
/* a message dialog */
static bool msg_open; static char msg_title[200], msg_text[800];
static void message(const char *t, const char *m) { snprintf(msg_title, sizeof msg_title, "%s", t); snprintf(msg_text, sizeof msg_text, "%s", m ? m : ""); msg_open = true; tw_redraw(); }
/* a yes / no dialog */
static bool ask_open; static char ask_title[200], ask_text[600], ask_yes[40]; static void (*ask_cb)(void);
static void ask(const char *t, const char *m, const char *yes, void (*cb)(void)) { snprintf(ask_title, sizeof ask_title, "%s", t); snprintf(ask_text, sizeof ask_text, "%s", m); snprintf(ask_yes, sizeof ask_yes, "%s", yes); ask_cb = cb; ask_open = true; tw_redraw(); }
/* a text dialog (Wi-Fi password, PIN, password) */
static bool tx_open, tx_pw, tx_show; static char tx_title[200], tx_hint[100], tx_buf[200], tx_err[120]; static bool (*tx_cb)(const char *);
static void ask_text_(const char *title, const char *hint, bool pw, bool (*cb)(const char *)) {
	snprintf(tx_title, sizeof tx_title, "%s", title); snprintf(tx_hint, sizeof tx_hint, "%s", hint); tx_buf[0] = tx_err[0] = 0; tx_pw = pw; tx_show = false; tx_cb = cb; tx_open = true;
	tw_focus(tw_id("tx", 0)); tw_keyboard_show(true); tw_redraw();
}
/* the pattern pad */
static bool pat_open; static char pat_title[120], pat_err[120], pat_path[12]; static int pat_n; static bool (*pat_cb)(const char *); static double pat_x, pat_y; static bool pat_down;

/* ------------------------------------------------------------------ the screen lock secret (read by the desktop's lock screen) */
static char lockconf[PATH_MAX + 32];
static void lock_read(char *type, size_t tn, char *secret, size_t sn) {
	snprintf(type, tn, "swipe"); secret[0] = 0;
	FILE *f = fopen(lockconf, "r"); if (!f) return; char l[400];
	while (fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; if (!strncmp(l, "type=", 5)) snprintf(type, tn, "%s", l + 5); else if (!strncmp(l, "secret=", 7)) snprintf(secret, sn, "%s", l + 7); }
	fclose(f);
}
static void lock_save(const char *kind, const char *secret) {
	char tmp[PATH_MAX + 40]; snprintf(tmp, sizeof tmp, "%s.tmp", lockconf);
	FILE *f = fopen(tmp, "w"); if (!f) return; fchmod(fileno(f), 0600);
	if (strcmp(kind, "swipe")) { char *salt = crypt_gensalt("$6$", 0, NULL, 0); char *h = crypt(secret, salt); fprintf(f, "type=%s\nsecret=%s\n", kind, h ? h : ""); }
	else fprintf(f, "type=swipe\n");
	fclose(f); rename(tmp, lockconf);
}
static bool lock_verify(const char *s, const char *h) { char *r = crypt(s, h); return r && !strcmp(r, h); }

/* ------------------------------------------------------------------ categories */
typedef struct { const char *key, *title, *icon; } cat;
static const cat CATS[] = {
	{ NULL, "Wireless and network", NULL }, { "wifi", "Wi-Fi", "ics-settings/ic_settings_wifi" }, { "bt", "Bluetooth", "ics-settings/ic_settings_bluetooth" },
	{ NULL, "Device", NULL }, { "sound", "Sound", "ics-settings/ic_settings_sound" }, { "display", "Display", "ics-settings/ic_settings_display" },
	{ "navigation", "Navigation", "ics-settings/ic_settings_motion" },
	{ "wallpaper", "Wallpaper", "ics-secwallpaperchooser/ic_launcher_wallpaper" }, { "lockscreen", "Lock screen", "ics-settings/ic_settings_security" },
	{ "home", "Home screen", "ics-launcher2/ic_launcher_home" }, { "clocks", "Weather and clocks", "ics-worldclock/icon" },
	{ "theme", "TouchWiz look", "ics-settings/ic_settings_wallpaper" }, { "battery", "Power saving", "ics-settings/ic_settings_powersaving" },
	{ "storage", "Storage", "ics-settings/ic_settings_storage" }, { "apps", "Application manager", "ics-settings/ic_settings_applications" },
	{ NULL, "Personal", NULL }, { "language", "Language and input", "ics-settings/ic_settings_language" }, { "memory", "Memory", "ics-settings/ic_settings_development" },
	{ NULL, "System", NULL }, { "date", "Date and time", "ics-settings/ic_settings_date_time" }, { "about", "About device", "ics-settings/ic_settings_about" },
	{ "logout", "Log out", "ics-settings/ic_settings_phone_idle" },
};
#define NCATS (int)(sizeof CATS / sizeof CATS[0])
static int cat_of(const char *key) { for (int i = 0; i < NCATS; i++) if (CATS[i].key && !strcmp(CATS[i].key, key)) return i; return 1; }
static int cur = 1; static void (*sub_page)(void); static char sub_title[100];   /* a page opened from a row of another page */
static bool narrow, list_shown = true;

/* ------------------------------------------------------------------ background work with a text result */
typedef struct { char *cmd; char *out; void (*done)(char *); } shjob;
static void sh_work(void *d) { shjob *j = d; j->out = tw_sh_out("%s", j->cmd); }
static void sh_done(void *d) { shjob *j = d; if (j->done) j->done(j->out ? j->out : strdup("")); else free(j->out); free(j->cmd); free(j); tw_redraw(); }
static void run_bg(const char *cmd, void (*done)(char *)) { if (COLLECT) return; shjob *j = calloc(1, sizeof *j); j->cmd = strdup(cmd); j->done = done; tw_thread(sh_work, sh_done, j); }

/* ------------------------------------------------------------------ Wi-Fi */
typedef struct { char ssid[100], sec[40]; int sig; bool used, known; } net;
static net NETS[40]; static int nnets = -1; static bool wifi_busy, wifi_on; static char wifi_status[160];
static void wifi_got(char *out) {
	char *known = NULL; char *k = strstr(out, "\n@@KNOWN@@\n"); if (k) { *k = 0; known = k + 11; }
	nnets = 0;
	for (char *l = strtok(out, "\n"); l && nnets < 40; l = strtok(NULL, "\n")) {
		/* IN-USE:SSID:SIGNAL:SECURITY, ':' inside the SSID is written as '\:' */
		char f[4][120]; int fi = 0, o = 0;
		for (char *c = l; *c && fi < 4; c++) { if (*c == '\\' && c[1]) { if (o < 119) f[fi][o++] = c[1]; c++; continue; } if (*c == ':') { f[fi][o] = 0; fi++; o = 0; continue; } if (o < 119) f[fi][o++] = *c; }
		if (fi < 4) f[fi][o] = 0;
		if (fi < 3 || !f[1][0]) continue;
		int i; for (i = 0; i < nnets; i++) if (!strcmp(NETS[i].ssid, f[1])) break;
		int sig = atoi(f[2]); if (i < nnets && NETS[i].sig >= sig) continue;
		if (i == nnets) nnets++;
		net *n = &NETS[i]; snprintf(n->ssid, sizeof n->ssid, "%s", f[1]); snprintf(n->sec, sizeof n->sec, "%s", fi >= 3 ? f[3] : ""); n->sig = sig; n->used = f[0][0] == '*';
		n->known = false;
		if (known) for (char *kl = known; *kl; ) { char *e = strchr(kl, '\n'); size_t ln = e ? (size_t)(e - kl) : strlen(kl); char nm[140]; snprintf(nm, sizeof nm, "%s:802-11-wireless", n->ssid); if (ln == strlen(nm) && !strncmp(kl, nm, ln)) n->known = true; if (!e) break; kl = e + 1; }
	}
	for (int a = 1; a < nnets; a++) for (int b = a; b > 0 && (NETS[b].used > NETS[b - 1].used || (NETS[b].used == NETS[b - 1].used && NETS[b].sig > NETS[b - 1].sig)); b--) { net t = NETS[b]; NETS[b] = NETS[b - 1]; NETS[b - 1] = t; }
	snprintf(wifi_status, sizeof wifi_status, nnets ? "%d networks" : "No networks found", nnets);
	wifi_busy = false; free(out);
}
static void wifi_scan(bool rescan) {
	wifi_busy = true; snprintf(wifi_status, sizeof wifi_status, "Scanning...");
	char c[300]; snprintf(c, sizeof c, "nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list --rescan %s 2>/dev/null; echo; echo @@KNOWN@@; nmcli -t -f NAME,TYPE connection show 2>/dev/null", rescan ? "yes" : "auto");
	run_bg(c, wifi_got);
}
static void radio_got(char *o) { wifi_on = strstr(o, "enabled") != NULL; free(o); }
static net cur_net; static bool net_menu;
static void after_connect(char *o) { if (strstr(o, "rror")) { o[strcspn(o, "\n")] = 0; message("Could not connect", o); } free(o); wifi_scan(false); }
static bool wifi_pw(const char *pw) {
	char *s = tw_shq(cur_net.ssid), *p = tw_shq(pw), *c = tw_strdup_printf("nmcli dev wifi connect %s password %s 2>&1", s, p);
	snprintf(wifi_status, sizeof wifi_status, "Connecting to %s...", cur_net.ssid); wifi_busy = true;
	run_bg(c, after_connect); free(s); free(p); free(c); return true;
}
static void wifi_tap(net *n) {
	cur_net = *n;
	if (n->used || n->known) { net_menu = true; return; }
	if (n->sec[0] && strcmp(n->sec, "--")) { char t[200]; snprintf(t, sizeof t, "%s", n->ssid); ask_text_(t, "Password", true, wifi_pw); return; }
	char *s = tw_shq(n->ssid), *c = tw_strdup_printf("nmcli dev wifi connect %s 2>&1", s); wifi_busy = true; run_bg(c, after_connect); free(s); free(c);
}
static void page_wifi(void) {
	if (nnets < 0 && !wifi_busy) { run_bg("nmcli -t -f WIFI radio", radio_got); wifi_scan(false); }
	if (!wifi_on && nnets <= 0) para("To see available networks, turn Wi-Fi on.");
	section("Wi-Fi networks");
	if (visible(50)) {
		if (wifi_busy) tw_spinner(CR, RX + 26, RY + 25, 20);
		tw_text(CR, wifi_status, tw_r(RX + 48, RY, RW - 200, 50), 13, 0x7c7c7c, TW_MIDDLE);
		if (tw_button(tw_id("scan", 0), CR, tw_r(RX + RW - 130, RY + 6, 118, 38), "Scan")) wifi_scan(true);
	}
	RY += 50;
	for (int i = 0; i < nnets; i++) {
		net *n = &NETS[i]; bool secure = n->sec[0] && strcmp(n->sec, "--");
		char sub[200]; if (n->used) snprintf(sub, sizeof sub, "Connected"); else snprintf(sub, sizeof sub, "%s%s%s", n->known ? "Saved, " : "", secure ? "Secured with " : "Open", secure ? n->sec : "");
		const char *bars[] = { "Weak", "Fair", "Good", "Excellent" }; int b = n->sig / 25; if (b > 3) b = 3;
		if (row_ex(n->ssid, sub, bars[b], true, 0x1e1e1e, 90)) wifi_tap(n);
	}
}

/* ------------------------------------------------------------------ Bluetooth */
typedef struct { char mac[24], name[100]; bool paired, conn; } dev;
static dev DEVS[30]; static int ndev = -1; static bool bt_busy, bt_vis; static char bt_status[120] = "Tap a device to pair and connect it";
static void bt_got(char *o) {
	ndev = 0; bt_busy = false; bt_vis = strstr(o, "Discoverable: yes") != NULL;
	for (char *l = strtok(o, "\n"); l && ndev < 30; l = strtok(NULL, "\n")) {
		dev d = { 0 }; char st[20];
		if (sscanf(l, "D|%23[^|]|%19[^|]|%99[^\n]", d.mac, st, d.name) == 3) { d.paired = st[0] == '1'; d.conn = st[1] == '1'; DEVS[ndev++] = d; }
	}
	if (!ndev) snprintf(bt_status, sizeof bt_status, "No devices. Tap Scan."); else snprintf(bt_status, sizeof bt_status, "Tap a device to pair and connect it");
	free(o);
}
static void bt_scan(bool scan) {
	bt_busy = true;
	char c[700]; snprintf(c, sizeof c, "%sbluetoothctl show 2>/dev/null | grep Discoverable; bluetoothctl devices 2>/dev/null | while read -r _ m n; do i=$(bluetoothctl info $m 2>/dev/null); "
		"p=0; c=0; echo \"$i\" | grep -q 'Paired: yes' && p=1; echo \"$i\" | grep -q 'Connected: yes' && c=1; echo \"D|$m|$p$c|$n\"; done", scan ? "bluetoothctl --timeout 10 scan on >/dev/null 2>&1; " : "");
	run_bg(c, bt_got);
}
static void bt_done(char *o) { free(o); bt_scan(false); }
static void page_bt(void) {
	if (ndev < 0 && !bt_busy) bt_scan(false);
	bool on = rfkill_on("bluetooth") == 1;
	if (check_row("Bluetooth", "Turn on Bluetooth", &on)) bg_cmd(on ? BT_ON : BT_OFF);
	bool v = bt_vis; if (check_row("Visible", "Make the tablet visible to nearby devices", &v)) { bt_vis = v; bg_cmd(v ? "bluetoothctl discoverable on" : "bluetoothctl discoverable off"); }
	section("Bluetooth devices");
	if (visible(50)) {
		if (bt_busy) tw_spinner(CR, RX + 26, RY + 25, 20);
		tw_text(CR, bt_status, tw_r(RX + 48, RY, RW - 200, 50), 13, 0x7c7c7c, TW_MIDDLE);
		if (tw_button(tw_id("btscan", 0), CR, tw_r(RX + RW - 130, RY + 6, 118, 38), "Scan")) { snprintf(bt_status, sizeof bt_status, "Scanning..."); bt_scan(true); }
	}
	RY += 50;
	for (int i = 0; i < ndev; i++) {
		dev *d = &DEVS[i];
		if (row(d->name, d->conn ? "Connected" : d->paired ? "Paired" : "Not paired")) {
			char c[300];
			if (d->conn) snprintf(c, sizeof c, "bluetoothctl disconnect %s", d->mac);
			else if (d->paired) snprintf(c, sizeof c, "bluetoothctl connect %s", d->mac);
			else snprintf(c, sizeof c, "bluetoothctl pair %s && bluetoothctl trust %s && bluetoothctl connect %s", d->mac, d->mac, d->mac);
			bt_busy = true; snprintf(bt_status, sizeof bt_status, "Working..."); run_bg(c, bt_done);
		}
	}
}

/* ------------------------------------------------------------------ Sound */
static double vol = -1; static bool muted; static unsigned vol_timer;
static void vol_got(char *o) { char *v = strstr(o, "Volume:"); vol = v ? atof(v + 7) : 0.5; muted = strstr(o, "MUTED") != NULL; free(o); }
static void vol_apply(void *u) { char c[120]; snprintf(c, sizeof c, "wpctl set-volume @DEFAULT_AUDIO_SINK@ %.2f", vol); bg_cmd(c); vol_timer = 0; }
static void page_sound(void) {
	if (vol < 0) { vol = 0.5; run_bg("wpctl get-volume @DEFAULT_AUDIO_SINK@", vol_got); }
	bool m = muted; if (check_row("Silent mode", "Mute all sounds", &m)) { muted = m; bg_cmd(m ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1" : "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0"); }
	section("Volume");
	double v = vol; if (slider(&v)) { vol = v; if (!vol_timer) vol_timer = tw_timer(120, false, vol_apply, NULL); }
	if (row("Test sound", "Play the notification sound")) {
		const char *p = "/usr/local/share/goya/touchwiz/sounds/notify.ogg"; if (access(p, R_OK)) p = "/usr/share/sounds/freedesktop/stereo/bell.oga";
		tw_play(p, false);
	}
	section("System");
	cfg_check("System sounds", "Notification panel, screenshot, charger and volume sounds", "sounds", "1");
	cfg_check("Touch sounds", "Sound when you touch the Back, Home and Recent buttons", "touch_sounds", "1");
	cfg_check("Screen lock sound", "Sound when the screen locks and unlocks", "lock_sounds", "1");
}

/* ------------------------------------------------------------------ Display */
static char bl_dir[300]; static int bl_max = 255; static double bright = -1;
static void bl_find(void) {
	glob_t g; if (!glob("/sys/class/backlight/*", 0, NULL, &g) && g.gl_pathc) snprintf(bl_dir, sizeof bl_dir, "%s", g.gl_pathv[0]); globfree(&g);
	char t[32], p[400]; snprintf(p, sizeof p, "%s/max_brightness", bl_dir); if (readf(p, t, sizeof t)) bl_max = atoi(t) > 0 ? atoi(t) : 255;
	snprintf(p, sizeof p, "%s/brightness", bl_dir); bright = readf(p, t, sizeof t) ? atof(t) / bl_max : 0.5;
}
static const char *ROT_K[] = { "0", "90", "180", "270" }, *ROT_N[] = { "Landscape", "Portrait", "Landscape (upside down)", "Portrait (upside down)" };
static const char *TO_K[] = { "30", "60", "120", "300", "600", "0" }, *TO_N[] = { "30 seconds", "1 minute", "2 minutes", "5 minutes", "10 minutes", "Never" };
static const char *RN_K[] = { "gpu", "cpu" }, *RN_N[] = { "Graphics chip (GPU)", "Processor (CPU), no graphics chip" };
static void set_rot(int i) { tw_cfg_set("rotation", ROT_K[i]); }
static void set_to(int i) { tw_cfg_set("idle", TO_K[i]); }
static void set_rn(int i) { tw_cfg_set("render", RN_K[i]); }
static const char *AS_K[] = { "touchwiz", "oneui", "zoom", "fade", "slide", "side", "pop", "none" },
	*AS_N[] = { "TouchWiz (the P3110's own)", "One UI 8 / 9 (grows from the icon, spring)", "Zoom from the icon", "Fade", "Slide up from the bottom", "Slide in from the side", "Pop (grow from the middle)", "No animation" };
static const char *SP_K[] = { "0.5", "0.75", "1", "1.5", "2" }, *SP_N[] = { "Very fast (0.5x)", "Fast (0.75x)", "Normal (1x)", "Slow (1.5x)", "Very slow (2x)" };
static void set_as(int i) { tw_cfg_set("anim_style", AS_K[i]); }
static void set_sp(int i) { tw_cfg_set("anim_speed", SP_K[i]); }
static void set_dm(int i) { static const char *K[] = { "off", "on", "schedule" }; tw_cfg_set("dark_mode", K[i]); }
static void set_dfrom(int i) { char b[8]; snprintf(b, sizeof b, "%d", i); tw_cfg_set("dark_from", b); }
static void set_dto(int i) { char b[8]; snprintf(b, sizeof b, "%d", i); tw_cfg_set("dark_to", b); }
static void lowres_section(void);
static void page_display(void) {
	if (bright < 0) bl_find();
	section("Brightness");
	double v = bright;
	if (slider(&v) && bl_dir[0]) {
		bright = fmax(1.0 / 30, v); char p[400], t[32]; snprintf(p, sizeof p, "%s/brightness", bl_dir); snprintf(t, sizeof t, "%d", (int)lround(bright * bl_max));
		FILE *f = fopen(p, "w"); if (f) { fputs(t, f); fclose(f); }
		else { char c[600]; char *b = strrchr(bl_dir, '/'); snprintf(c, sizeof c, "busctl call org.freedesktop.login1 /org/freedesktop/login1/session/auto org.freedesktop.login1.Session SetBrightness ssu backlight %s %s", b ? b + 1 : "", t); bg_cmd(c); }
	}
	section("Dark mode");
	{ static const char *DM_K[] = { "off", "on", "schedule" }, *DM_N[] = { "Off", "On", "Scheduled" };
	  int dm = index_of(DM_K, 3, tw_cfg("dark_mode", "off"));
	  char sub[120];
	  if (dm == 2) snprintf(sub, sizeof sub, "Scheduled: dark from %s:00 to %s:00", tw_cfg("dark_from", "20"), tw_cfg("dark_to", "7"));
	  else snprintf(sub, sizeof sub, "%s. TouchWiz Next's light apps are drawn dark", DM_N[dm]);
	  if (row("Dark mode", sub)) choose("Dark mode", DM_N, 3, dm, set_dm);
	  if (dm == 2) {
		static const char *HR[24] = { "0:00", "1:00", "2:00", "3:00", "4:00", "5:00", "6:00", "7:00", "8:00", "9:00", "10:00", "11:00", "12:00",
			"13:00", "14:00", "15:00", "16:00", "17:00", "18:00", "19:00", "20:00", "21:00", "22:00", "23:00" };
		if (row("Dark from", HR[atoi(tw_cfg("dark_from", "20")) % 24])) choose("Dark from", HR, 24, atoi(tw_cfg("dark_from", "20")) % 24, set_dfrom);
		if (row("Light again at", HR[atoi(tw_cfg("dark_to", "7")) % 24])) choose("Light again at", HR, 24, atoi(tw_cfg("dark_to", "7")) % 24, set_dto);
	  } }
	section("Screen");
	int r = index_of(ROT_K, 4, tw_cfg("rotation", "0"));
	if (row("Screen orientation", ROT_N[r])) choose("Screen orientation", ROT_N, 4, r, set_rot);
	int t = index_of(TO_K, 6, tw_cfg("idle", "120")); char sub[100]; snprintf(sub, sizeof sub, "Turn off the screen after %s", TO_N[t]);
	if (row("Screen timeout", sub)) choose("Screen timeout", TO_N, 6, t, set_to);
	cfg_check("Use 24-hour format", "13:00", "clock24", "1");
	cfg_check("Screen-off fade", "The screen fades to black before it turns off, as on the P3110", "off_fade", "1");
	section("Animations");
	int as = index_of(AS_K, 8, tw_cfg("anim_style", "touchwiz"));
	if (row("Transition", AS_N[as])) choose("Transition", AS_N, 8, as, set_as);
	int sp = index_of(SP_K, 5, tw_cfg("anim_speed", "1"));
	snprintf(sub, sizeof sub, "%s - opening and closing apps, the apps screen, panels", SP_N[sp]);
	if (row("Animation speed", sub)) choose("Animation speed", SP_N, 5, sp, set_sp);
	section("Drawing");
	int rn = index_of(RN_K, 2, tw_cfg("render", "gpu")); const char *now = getenv("TABWIZ_RENDER"); char cl[2048] = ""; FILE *cf = fopen("/proc/cmdline", "r"); if (cf) { if (!fgets(cl, sizeof cl, cf)) cl[0] = 0; fclose(cf); }
	if (strstr(cl, "tabwiz.render=")) snprintf(sub, sizeof sub, "Chosen in the start menu for this start: %s. %s from the normal TouchWiz Next entry", now && !strcmp(now, "cpu") ? "processor" : "graphics chip", RN_N[rn]);
	else snprintf(sub, sizeof sub, "%s - applies after a restart; the start menu (GRUB) can also choose", RN_N[rn]);
	if (row("Drawing", sub)) choose("Drawing", RN_N, 2, rn, set_rn);
	lowres_section();
}

/* ------------------------------------------------------------------ Navigation */
static void page_navigation(void) {
	section("Gestures");
	cfg_check("Navigation gestures", "As on Samsung One UI: swipe up from the bottom bar: Home (the app follows the finger into its icon). Swipe up and hold: Recent apps. Swipe sideways along the bottom bar: the previous / next app. Swipe in from the left or right edge: Back.", "gestures", "1");
	para("The Back, Home and Recent apps buttons keep working with the gestures on.");
	section("Apps");
	cfg_check("Closing animation", "An app that closes shrinks away at once", "close_anim", "1");
}

/* ------------------------------------------------------------------ Wallpapers (home and lock) */
typedef struct { char path[PATH_MAX]; cairo_surface_t *s; int st; } wp;
static wp WP[120]; static int nwp = -1, wp_busy;
static void wp_list(void) {
	nwp = 0;
	const char *pats[] = { "/usr/local/share/goya/touchwiz/wallpapers/*.jpg", "/usr/local/share/goya/touchwiz/wallpapers/*.png", "%s/.local/share/goya/touchwiz/wallpapers/*.jpg", "%s/.local/share/goya/touchwiz/wallpapers/*.png", "/usr/share/backgrounds/*/*.jpg", "/usr/share/backgrounds/*.jpg", "/usr/share/backgrounds/*.png",
		"/usr/share/images/desktop-base/*.png", "%s/Pictures/*.jpg", "%s/Pictures/*.png", "%s/Pictures/*/*.jpg", "%s/Downloads/*.jpg", "%s/Downloads/*.png", "%s/DCIM/Camera/*.jpg" };
	for (size_t k = 0; k < sizeof pats / sizeof pats[0] && nwp < 120; k++) {
		char p[PATH_MAX]; snprintf(p, sizeof p, pats[k], HOME_);
		glob_t g; if (glob(p, 0, NULL, &g)) { globfree(&g); continue; }
		for (size_t i = 0; i < g.gl_pathc && nwp < 120; i++) {
			char rp[PATH_MAX], rq[PATH_MAX]; bool dup = false;   /* the same picture through two folders (links) once */
			if (realpath(g.gl_pathv[i], rp)) for (int k = 0; k < nwp && !dup; k++) dup = realpath(WP[k].path, rq) && !strcmp(rp, rq);
			if (dup) continue;
			snprintf(WP[nwp].path, PATH_MAX, "%s", g.gl_pathv[i]); WP[nwp].s = NULL; WP[nwp].st = 0; nwp++; }
		globfree(&g);
	}
}
typedef struct { int i; cairo_surface_t *s; char p[PATH_MAX]; } wpjob;
static void wp_work(void *d) { wpjob *j = d; j->s = tw_load(j->p, 220, 150); }
static void wp_done(void *d) { wpjob *j = d; wp_busy--; if (j->i < nwp && !strcmp(WP[j->i].path, j->p)) { WP[j->i].s = j->s; WP[j->i].st = 2; } else if (j->s) cairo_surface_destroy(j->s); free(j); tw_redraw(); }
static void wallpapers(const char *key) {
	if (nwp < 0) wp_list();
	char t[80]; snprintf(t, sizeof t, "Pictures (Pictures, Downloads, Camera and the system's)"); section(t);
	int cols = (int)fmax(2, floor((RW - 12) / 170)); double cw = (RW - 12) / cols, ch = cw * 0.68;
	const char *curp = tw_cfg(key, "");
	for (int i = 0; i < nwp; i++) {
		double x = RX + 6 + (i % cols) * cw, y = RY + (i / cols) * ch;
		if (y + ch < CLIP_Y || y > CLIP_Y + CLIP_H) continue;
		if (!WP[i].st && wp_busy < 2) { WP[i].st = 1; wp_busy++; wpjob *j = calloc(1, sizeof *j); j->i = i; snprintf(j->p, PATH_MAX, "%s", WP[i].path); tw_thread(wp_work, wp_done, j); }
		tw_rect r = tw_r(x + 4, y + 4, cw - 8, ch - 8); int id = tw_id("wp", i);
		if (WP[i].s) {
			double iw = cairo_image_surface_get_width(WP[i].s), ih = cairo_image_surface_get_height(WP[i].s), k = fmax(r.w / iw, r.h / ih);
			cairo_save(CR); cairo_rectangle(CR, r.x, r.y, r.w, r.h); cairo_clip(CR); cairo_translate(CR, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2); cairo_scale(CR, k, k);
			tw_unflip_surface(CR, WP[i].s); cairo_set_source_surface(CR, WP[i].s, 0, 0); cairo_paint(CR); cairo_restore(CR);
		} else tw_fill_rect(CR, r, 0xdddddd);
		if (!strcmp(curp, WP[i].path)) { cairo_set_source_rgb(CR, 0.2, 0.71, 0.9); cairo_set_line_width(CR, 4); cairo_rectangle(CR, r.x, r.y, r.w, r.h); cairo_stroke(CR); }
		if (tw_held(id, r)) { cairo_set_source_rgba(CR, 0.2, 0.71, 0.9, 0.35); cairo_rectangle(CR, r.x, r.y, r.w, r.h); cairo_fill(CR); }
		if (tw_tap(id, r)) { tw_cfg_set(key, WP[i].path); tw_toast("Wallpaper set"); }
	}
	RY += ((nwp + cols - 1) / cols) * ch + 10;
}
static void page_wallpaper(void) {
	if (row("Set wallpaper...", "Home screen, lock screen or both: pictures, your photos, depth (layered) and live wallpapers")) tw_spawn("goya-wallpaper");
	{ static const char *M[] = { "widgets", "all", "none" }, *MN[] = { "Widgets behind the subject, icons in front", "Widgets and icons behind the subject", "Nothing behind the subject" };
	  if (tw_cfg("home_depth", "")[0]) { int m = index_of(M, 3, tw_cfg("home_depth_items", "widgets"));
		if (row("Depth wallpaper: what stands behind it", MN[m])) tw_cfg_set("home_depth_items", M[(m + 1) % 3]);
		if (row("Turn the depth wallpaper off", "Back to the normal home screen wallpaper")) tw_cfg_set("home_depth", ""); } }
	if (row("Default wallpaper", "The TouchWiz wallpaper of your firmware, otherwise the built-in one")) { tw_cfg_set("wallpaper", "/nonexistent"); tw_toast("Wallpaper set"); }
	wallpapers("wallpaper");
}

/* ------------------------------------------------------------------ Lock screen */
static const char *LT_K[] = { "swipe", "pattern", "pin", "password" }, *LT_N[] = { "Swipe", "Pattern", "PIN", "Password" };
static const char *LT_S[] = { "Swipe  -  No security", "Pattern  -  Medium security", "PIN  -  Medium to high security", "Password  -  High security" };
static const char *EF_K[] = { "circle", "light", "bubbles", "slide", "ring", "padlock" }, *EF_N[] = { "Circle (Galaxy Tab 2)", "Light effect", "Bubbles", "Slide to unlock (a bar with a handle)", "Android 4 ring", "Padlock (TouchWiz)" };
static int lt_new; static char lt_first[200], lt_hash[200];
static bool lt_confirm(const char *s);
static void start_secret(int kind, const char *title, bool (*cb)(const char *)) {
	if (kind == 1) { snprintf(pat_title, sizeof pat_title, "%s", title); pat_err[0] = 0; pat_n = 0; pat_cb = cb; pat_open = true; tw_redraw(); }
	else ask_text_(title, kind == 2 ? "PIN" : "Password", true, cb);
}
static bool valid_secret(const char *s, char *err, size_t n) {
	if (strlen(s) < 4) { snprintf(err, n, "At least 4 %s", lt_new == 1 ? "dots" : "characters"); return false; }
	if (lt_new == 2) for (const char *c = s; *c; c++) if (!isdigit((unsigned char)*c)) { snprintf(err, n, "Digits only"); return false; }
	return true;
}
static bool lt_second(const char *s) {
	if (strcmp(s, lt_first)) { message("They do not match", "Nothing was changed."); return true; }
	lock_save(LT_K[lt_new], s);
	const char *lw[] = { "", "pattern", "PIN", "password" }; char m[200]; snprintf(m, sizeof m, "The lock screen now asks for your %s after the swipe.", lw[lt_new]); message("Screen lock changed", m);
	return true;
}
static bool lt_firstcb(const char *s) {
	char *err = lt_new == 1 ? pat_err : tx_err; if (!valid_secret(s, err, 120)) return false;
	snprintf(lt_first, sizeof lt_first, "%s", s);
	start_secret(lt_new, "Confirm", lt_second);
	return true;
}
static void lt_chosen(int k) {
	lt_new = k;
	if (k == 0) { lock_save("swipe", ""); return; }
	start_secret(k, k == 1 ? "Draw an unlock pattern" : k == 2 ? "Choose your PIN" : "Choose your password", lt_firstcb);
}
static bool lt_confirm(const char *s) {
	if (!lock_verify(s, lt_hash)) { snprintf(pat_open ? pat_err : tx_err, 120, "Wrong - try again"); return false; }
	char t[40], sec[200]; lock_read(t, sizeof t, sec, sizeof sec);
	choose("Screen lock type", LT_S, 4, index_of(LT_K, 4, t), lt_chosen);
	return true;
}
static void set_eff(int i) { tw_cfg_set("lock_effect", EF_K[i]); }
static char owner[200]; static bool owner_loaded;
/* live wallpapers: TabWizDE's own (/usr/local/share/goya/live/NAME) and the user's videos (~/Videos) */
static char LVP[40][PATH_MAX]; static int nlv = -1;
static void live_scan(void) {
	nlv = 0; glob_t g;
	char pat[PATH_MAX + 40];
	const char *pats[] = { "/usr/local/share/goya/live/*", "/usr/local/share/goya/touchwiz/live/*", "%s/Videos/*.mp4", "%s/Videos/*.webm", "%s/Videos/*.mkv", "%s/Videos/*.mov", "%s/Videos/*.avi", "%s/Videos/*.ogv" };
	for (size_t k = 0; k < sizeof pats / sizeof *pats; k++) {
		snprintf(pat, sizeof pat, pats[k], HOME_);
		if (glob(pat, 0, NULL, &g)) continue;
		for (size_t i = 0; i < g.gl_pathc && nlv < 40; i++) snprintf(LVP[nlv++], PATH_MAX, "%s", g.gl_pathv[i]);
		globfree(&g);
	}
}
static void live_section(void) {
	section("Live wallpaper");
	if (nlv < 0) live_scan();
	const char *cur = tw_cfg("lock_live", "");
	if (row("None", !cur[0] ? "The picture above (selected)" : "Use the picture")) tw_cfg_set("lock_live", "");
	for (int i = 0; i < nlv; i++) {
		const char *b = strrchr(LVP[i], '/'); b = b ? b + 1 : LVP[i];
		bool mine = !strncmp(LVP[i], "/usr/local/share/goya/", 22);
		char t[300]; snprintf(t, sizeof t, "%s%c%s", mine ? "TouchWiz Next: " : "", mine ? toupper((unsigned char)b[0]) : b[0], b + 1);
		if (row(t, !strcmp(cur, LVP[i]) ? "Selected" : mine ? "Drawn by TouchWiz Next, loops" : "Your video, without sound, loops")) { tw_cfg_set("lock_live", LVP[i]); tw_toast("Live wallpaper set"); }
	}
	para("Put your videos in the Videos folder to see them here. A live wallpaper plays only while the lock screen is on.");
}
static void page_lockscreen(void) {
	cfg_check("Screen lock", "Lock after the screen turns off", "lock_screen", "1");
	char t[40], sec[200]; lock_read(t, sizeof t, sec, sizeof sec); int ti = index_of(LT_K, 4, t);
	if (row("Screen lock type", LT_N[ti])) {
		if (ti && sec[0]) { lt_new = ti; snprintf(lt_hash, sizeof lt_hash, "%s", sec); char q[120]; snprintf(q, sizeof q, "Confirm your current %s", ti == 1 ? "pattern" : ti == 2 ? "PIN" : "password"); start_secret(ti, q, lt_confirm); }
		else choose("Screen lock type", LT_S, 4, ti, lt_chosen);
	}
	cfg_check("Lock when TouchWiz Next starts", NULL, "lock_on_boot", "1");
	if (row("Lock screen style", !strcmp(tw_cfg("lock_style", "touchwiz"), "depth") ? "Depth: the clock between two layers of the picture (also: long press the lock screen)" : "TouchWiz (also: long press the lock screen)")) tw_spawn("goya-lockstyle");
	int e = index_of(EF_K, 6, tw_cfg("lock_effect", "circle")); if (row("Unlock effect", EF_N[e])) choose("Unlock effect", EF_N, 6, e, set_eff);
	para("Edit the lock screen on the lock screen itself: touch and hold it. Move, size and turn the clock and widgets, add widgets, choose the effect and the wallpaper.");
	if (row("Reset widgets", "The clock back where TouchWiz has it, no other widgets")) { tw_cfg_set("lock_widgets_land", ""); tw_cfg_set("lock_widgets_port", ""); tw_toast("Lock screen widgets reset"); }
	live_section();
	idx("Owner information", "Text on the lock screen");
	if (!owner_loaded) { snprintf(owner, sizeof owner, "%s", tw_cfg("lock_owner", "")); owner_loaded = true; }
	if (visible(60)) {
		tw_text(CR, "Owner information", tw_r(RX + 12, RY, 200, 60), 16.5, 0x1e1e1e, TW_MIDDLE);
		char before[200]; snprintf(before, sizeof before, "%s", owner);
		tw_entry(tw_id("owner", 0), tw_r(RX + 220, RY + 10, RW - 232, 40), owner, sizeof owner, "Text on the lock screen", 15);
		if (strcmp(before, owner)) tw_cfg_set("lock_owner", owner);
		tw_fill_rect(CR, tw_r(RX, RY + 59, RW, 1), 0xe1e1e1);
	}
	RY += 60;
	if (row("Default lock screen wallpaper", NULL)) { tw_cfg_set("lock_wallpaper", ""); tw_toast("Wallpaper set"); }
	wallpapers("lock_wallpaper");
}

/* ------------------------------------------------------------------ Home screen */
typedef struct { char id[160], name[160]; } app;
static app APPS[300]; static int napps = -1;
static int app_cmp(const void *a, const void *b) { return strcasecmp(((const app *)a)->name, ((const app *)b)->name); }
static void apps_load(void) {
	napps = 0;
	char d1[PATH_MAX]; snprintf(d1, sizeof d1, "%s/.local/share/applications", HOME_);
	const char *dirs[] = { d1, "/usr/local/share/applications", "/usr/share/applications" };
	for (int k = 0; k < 3; k++) {
		DIR *d = opendir(dirs[k]); if (!d) continue; struct dirent *e;
		while ((e = readdir(d)) && napps < 300) {
			size_t l = strlen(e->d_name); if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
			char id[160]; snprintf(id, sizeof id, "%.*s", (int)(l - 8), e->d_name);
			bool dup = false; for (int i = 0; i < napps; i++) if (!strcmp(APPS[i].id, id)) { dup = true; break; } if (dup) continue;
			char p[PATH_MAX + 300]; snprintf(p, sizeof p, "%s/%s", dirs[k], e->d_name);
			FILE *f = fopen(p, "r"); if (!f) continue; char ln[600], name[160] = ""; bool nod = false, appt = false, sec = false;
			while (fgets(ln, sizeof ln, f)) {
				if (ln[0] == '[') { if (sec) break; sec = !strncmp(ln, "[Desktop Entry]", 15); continue; }
				if (!sec) continue;
				ln[strcspn(ln, "\n")] = 0;
				if (!strncmp(ln, "Name=", 5) && !name[0]) snprintf(name, sizeof name, "%s", ln + 5);
				else if (!strcmp(ln, "NoDisplay=true")) nod = true;
				else if (!strcmp(ln, "Type=Application")) appt = true;
			}
			fclose(f);
			if (!name[0] || nod || !appt) continue;
			snprintf(APPS[napps].id, 160, "%s", id); snprintf(APPS[napps].name, 160, "%s", name); napps++;
		}
		closedir(d);
	}
	if ((napps) > 0) qsort(APPS, napps, sizeof *APPS, app_cmp);
}

/* alpha5: Display > Lower resolution: desktop.conf lowres_apps = "id=75;id2=50" (the desktop applies it at once) */
static const char *LR_N[] = { "Full resolution", "75 %: a little bigger, about half the work", "50 %: much bigger, a quarter of the work" };
static const char *LR_V[] = { "100", "75", "50" };
static char lr_app[160];
static int lowres_of(const char *id) {
	const char *l = tw_cfg("lowres_apps", ""); size_t n = strlen(id);
	for (const char *p = l; (p = strstr(p, id)); p += n) if ((p == l || p[-1] == ';') && p[n] == '=') return atoi(p + n + 1);
	return 100;
}
static void lowres_set(int i) {
	char out[4400] = ""; const char *l = tw_cfg("lowres_apps", ""); char buf[4400]; snprintf(buf, sizeof buf, "%s", l);
	for (char *t = strtok(buf, ";"); t; t = strtok(NULL, ";")) {
		size_t n = strlen(lr_app);
		if (!strncmp(t, lr_app, n) && t[n] == '=') continue;   /* the old value of this app goes */
		size_t o = strlen(out); snprintf(out + o, sizeof out - o, "%s%s", o ? ";" : "", t);
	}
	if (i > 0) { size_t o = strlen(out); snprintf(out + o, sizeof out - o, "%s%s=%s", o ? ";" : "", lr_app, LR_V[i]); }
	tw_cfg_set("lowres_apps", out);
}
static void lowres_section(void) {
	section("Lower resolution");
	para("A heavy app can draw fewer pixels: it needs less memory and work, and everything in it looks bigger and a little softer. It changes at once, the app goes on.");
	if (napps < 0) apps_load();
	for (int i = 0; i < napps; i++) {
		int v = lowres_of(APPS[i].id), k = v <= 50 ? 2 : v < 100 ? 1 : 0;
		if (row(APPS[i].name, k ? LR_N[k] : NULL)) { snprintf(lr_app, sizeof lr_app, "%s", APPS[i].id); choose(APPS[i].name, LR_N, 3, k, lowres_set); }
	}
}
static bool in_list(const char *list, const char *id) { size_t n = strlen(id); for (const char *p = list; (p = strstr(p, id)); p += n) if ((p == list || p[-1] == ';') && (p[n] == ';' || !p[n])) return true; return false; }
static void list_toggle(const char *key, const char *id, bool on, int max) {
	char l[4096]; snprintf(l, sizeof l, "%s", tw_cfg(key, "")); char out[4096] = ""; int n = 0;
	for (char *t = strtok(l, ";"); t; t = strtok(NULL, ";")) { if (!strcmp(t, id)) continue; if (n) strcat(out, ";"); strncat(out, t, sizeof out - strlen(out) - 2); n++; }
	if (on) { if (max && n >= max) { tw_toast("Up to 6 apps"); return; } if (n) strcat(out, ";"); strncat(out, id, sizeof out - strlen(out) - 1); }
	tw_cfg_set(key, out);
}
static void reset_home(void) { char c[PATH_MAX + 100]; snprintf(c, sizeof c, "rm -f %s/.config/goya/home-*.conf %s/.config/goya/hotseat.conf", HOME_, HOME_); if (system(c)) {} tw_cfg_set("home_pages", tw_cfg("home_pages", "5"));   /* tells the desktop to reload */ tw_toast("Home screen reset"); }
static void page_home(void) {
	if (napps < 0) apps_load();
	int pages = atoi(tw_cfg("home_pages", "5")); if (pages < 1) pages = 5;
	idx("Home screens", "Number of home screen pages");
	if (visible(60)) {
		tw_text(CR, "Home screens", tw_r(RX + 12, RY + 8, 300, 24), 16.5, 0x1e1e1e, 0); tw_text(CR, "Number of home screen pages", tw_r(RX + 12, RY + 34, 300, 20), 12.5, 0x7c7c7c, 0);
		int v = pages; if (tw_numpick(tw_id("pages", 0), CR, tw_r(RX + RW - 150, RY + 4, 130, 52), &v, 1, 9, "%d") && v != pages) { char t[8]; snprintf(t, sizeof t, "%d", v); tw_cfg_set("home_pages", t); }
		tw_fill_rect(CR, tw_r(RX, RY + 63, RW, 1), 0xe1e1e1);
	}
	RY += 64;
	if (row_ex("Reset home screen", "Restore the default widgets and shortcuts", NULL, true, 0xd23b2b, 0)) ask("Reset the home screen layout?", "The widgets and shortcuts go back to the start.", "Reset", reset_home);
	section("Mini apps tray (the ^ button, up to 6)");
	for (int i = 0; i < napps; i++) { bool v = in_list(tw_cfg("tray", ""), APPS[i].id); if (check_row(APPS[i].name, NULL, &v)) list_toggle("tray", APPS[i].id, v, 6); }
	section("Hide from the apps list");
	for (int i = 0; i < napps; i++) { bool v = in_list(tw_cfg("hide_apps", ""), APPS[i].id); if (check_row(APPS[i].name, NULL, &v)) list_toggle("hide_apps", APPS[i].id, v, 0); }
}

/* ------------------------------------------------------------------ Weather and clocks */
static const char *UN_K[] = { "C", "F" }, *UN_N[] = { "Celsius (°C)", "Fahrenheit (°F)" };
static const char *RF_K[] = { "30", "60", "180", "720" }, *RF_N[] = { "Every 30 minutes", "Every hour", "Every 3 hours", "Twice a day" };
static const char *WD_K[] = { "1", "0", "6" }, *WD_N[] = { "Monday", "Sunday", "Saturday" };
static void set_un(int i) { tw_cfg_set("weather_unit", UN_K[i]); bg_cmd("goya-weather --fetch"); }
static void set_rf(int i) { tw_cfg_set("weather_refresh_min", RF_K[i]); }
static void set_wd(int i) { tw_cfg_set("week_start", WD_K[i]); }
static void page_clocks(void) {
	const char *c = tw_cfg("weather_city", "");
	if (row("Weather city", c[0] ? c : "Not set")) tw_spawn("goya-weather");
	int u = index_of(UN_K, 2, tw_cfg("weather_unit", "C")); if (row("Temperature unit", UN_N[u])) choose("Temperature unit", UN_N, 2, u, set_un);
	int r = index_of(RF_K, 4, tw_cfg("weather_refresh_min", "30")); if (row("Auto refresh", RF_N[r])) choose("Auto refresh", RF_N, 4, r, set_rf);
	info("Data source", "Open-Meteo.com (free, no account)");
	section("World clock");
	char names[600] = ""; char wc[2048]; snprintf(wc, sizeof wc, "%s", tw_cfg("worldclocks", "London|;New York|;Dubai|;Tokyo|"));
	for (char *t = strtok(wc, ";"); t; t = strtok(NULL, ";")) { char *b = strchr(t, '|'); if (b) *b = 0; if (names[0]) strncat(names, ", ", sizeof names - strlen(names) - 1); strncat(names, t, sizeof names - strlen(names) - 1); }
	if (row("World clock cities", names)) tw_spawn("goya-worldclock");
	int w = index_of(WD_K, 3, tw_cfg("week_start", "1")); if (row("First day of the week", WD_N[w])) choose("First day of the week", WD_N, 3, w, set_wd);
}

/* ------------------------------------------------------------------ TouchWiz artwork */
static char imp_status[200];
static void imp_done(char *o) { char *l = o, *last = o; for (char *c = o; *c; c++) if (*c == '\n' && c[1]) last = c + 1; snprintf(imp_status, sizeof imp_status, "%.*s", (int)strcspn(last, "\n"), last); (void)l; free(o); tw_cfg_set("theme", tw_cfg("theme", "touchwiz")); }
static bool imp_folder(const char *f) {
	char *q = tw_shq(f), *d = tw_strdup_printf("%s/.local/share/goya/touchwiz", HOME_), *dq = tw_shq(d), *c = tw_strdup_printf("goya-import-touchwiz --dest %s %s 2>&1 | tail -3", dq, q);
	snprintf(imp_status, sizeof imp_status, "Importing..."); run_bg(c, imp_done); free(q); free(d); free(dq); free(c); return true;
}
/* the programs that are not TabWizDE's: their icons inside TabWizDE (dconf profile "tabwiz") and their look on the
 * other desktops (the normal dconf profile) */
static const char *OI_N[] = { "Windows 7", "Their own icons" };
static const char *OL_K[] = { "gnome", "gnome-dark", "windows7" }, *OL_N[] = { "GNOME (light)", "GNOME (dark)", "GNOME with Windows 7 icons" };
static const char *OL_S[] = { "GNOME look: Adwaita, Cantarell", "GNOME look, dark", "GNOME look with the Windows 7 icons" };
/* 0.14: the look of TabWizDE's own apps. Outside TabWizDE: the desktop's own (native), GNOME, Plasma (Breeze), or the
 * TouchWiz look (then the tiny tabwiz-lookd starts with that desktop's session and tells the apps). Inside
 * TabWizDE the TouchWiz look can be turned off too. */
static const char *AL_K[] = { "native", "gnome", "gnome-light", "gnome-dark", "plasma", "plasma-light", "plasma-dark", "touchwiz" },
	*AL_N[] = { "Like the desktop (its colours, font, light or dark)", "GNOME, light or dark as the desktop", "GNOME, light", "GNOME, dark",
		"Plasma (Breeze), light or dark as the desktop", "Plasma (Breeze), light", "Plasma (Breeze), dark", "TouchWiz (as in TouchWiz Next)" },
	*AL_S[] = { "Follows the desktop's theme: KDE colours, GNOME accent, Xfce theme", "GNOME look, follows the desktop's light or dark", "GNOME look, light", "GNOME look, dark",
		"Plasma look, follows the desktop's light or dark", "Plasma look, light", "Plasma look, dark", "TouchWiz (tabwiz-lookd starts with that desktop)" };
static const char *AI_K[] = { "touchwiz", "gnome", "plasma", "native" },
	*AI_N[] = { "TouchWiz (the P3110's own)", "GNOME (Adwaita)", "Plasma (Breeze)", "Like the GNOME settings of this user" };
static void set_al(int i) { tw_cfg_set("apps_look_other", AL_K[i]); }
static void set_ai(int i) { tw_cfg_set("apps_look_inside", AI_K[i]); bg_cmd("pkill -x tabwiz-lookd"); }
static void set_oi(int i) {
	tw_cfg_set("other_icons", i ? "own" : "windows7");
	bg_cmd(i ? "DCONF_PROFILE=tabwiz gsettings set org.gnome.desktop.interface icon-theme Adwaita" : "DCONF_PROFILE=tabwiz gsettings set org.gnome.desktop.interface icon-theme Windows-7");
}
static void set_ol(int i) {
	tw_cfg_set("other_look", OL_K[i]);
	const char *G = "env -u DCONF_PROFILE gsettings";
	char c[600];
	snprintf(c, sizeof c, "%s set org.gnome.desktop.interface gtk-theme %s; %s set org.gnome.desktop.interface color-scheme %s; %s set org.gnome.desktop.interface icon-theme %s",
		G, i == 1 ? "Adwaita-dark" : "Adwaita", G, i == 1 ? "prefer-dark" : "default", G, i == 2 ? "Windows-7" : "Adwaita");
	bg_cmd(c);
}
static void page_theme(void) {
	char info_[300] = "Not imported"; char p[PATH_MAX];
	snprintf(p, sizeof p, "%s/.local/share/goya/touchwiz/IMPORTED", HOME_);
	if (!readf(p, info_, sizeof info_)) readf("/usr/local/share/goya/touchwiz/IMPORTED", info_, sizeof info_);
	if (!info_[0]) snprintf(info_, sizeof info_, "Not imported");
	info_[strcspn(info_, "\n")] = 0;
	char *from = strstr(info_, " from:"); if (from) *from = 0;   /* the date only, the APK list is long */
	info("Imported from", info_);   /* the TouchWiz pictures are always used (the on/off switch was removed in 0.13) */
	para("TouchWiz Next does not include any Samsung files. Pictures and sounds are copied from APK files that you pulled from your own Android 4 device. They are for your personal use only.");
	if (row("Import from APK files...", imp_status[0] ? imp_status : "Copies the pictures and sounds into your home folder")) ask_text_("Folder with your APK files", "/home/goya/apks", false, imp_folder);
	section("Other programs (not TouchWiz Next's own)");
	bool w7 = !access("/usr/share/icons/Windows-7/index.theme", R_OK);
	int oi = !strcmp(tw_cfg("other_icons", "windows7"), "own") ? 1 : 0;
	if (row("Icons in TouchWiz Next", !w7 ? "Windows 7 icons are not installed (put Windows-7*.zip in goya-android and run the installer)" : oi ? "Their own icons" : "Windows 7")) {
		if (w7) choose("Icons of other programs", OI_N, 2, oi, set_oi);
	}
	int ol = index_of(OL_K, 3, tw_cfg("other_look", "gnome"));
	if (row("Look on other desktops", OL_S[ol])) choose("Phosh, XFCE and other desktops", OL_N, 3, ol, set_ol);
	section("Look of TouchWiz Next's own apps");
	int al = index_of(AL_K, 8, tw_cfg("apps_look_other", "gnome"));
	if (row("On other desktops (Phosh, GNOME, Plasma, XFCE...)", AL_S[al])) choose("TouchWiz Next's apps on other desktops", AL_N, 8, al, set_al);
	int ai = index_of(AI_K, 4, tw_cfg("apps_look_inside", "touchwiz"));
	if (row("In TouchWiz Next", ai ? "The TouchWiz look is turned off for TouchWiz Next's apps" : "TouchWiz (the P3110's own)")) choose("TouchWiz Next's apps in TouchWiz Next", AI_N, 4, ai, set_ai);
	para("Settings itself keeps the TouchWiz look. A change shows within 15 seconds or when the app opens again.");
}

/* ------------------------------------------------------------------ Power saving */
static void page_battery(void) {
	const char *ps = "/sys/class/power_supply/battery"; char p[200], v[64], t[80];
	section("Battery");
	struct { const char *f, *n, *u; double sc; } B[] = { { "capacity", "Battery level", "%", 1 }, { "status", "Status", "", 0 }, { "health", "Health", "", 0 }, { "voltage_now", "Voltage", " V", 1e6 }, { "temp", "Temperature", " °C", 10 } };
	for (int i = 0; i < 5; i++) {
		snprintf(p, sizeof p, "%s/%s", ps, B[i].f); if (!readf(p, v, sizeof v) || !v[0]) continue;
		if (B[i].sc > 1) snprintf(t, sizeof t, "%g%s", atof(v) / B[i].sc, B[i].u); else snprintf(t, sizeof t, "%s%s", v, B[i].u);
		value_row(B[i].n, t);
	}
	section("Power saving mode settings");
	bool wf = !wifi_on; if (check_row("Turn off Wi-Fi", "Turn off Wi-Fi now to save power", &wf)) { wifi_on = !wf; bg_cmd(wf ? "nmcli radio wifi off" : "nmcli radio wifi on"); }
	bool bo = rfkill_on("bluetooth") != 1; if (check_row("Turn off Bluetooth", "Turn off Bluetooth when not in use", &bo)) bg_cmd(bo ? BT_OFF : BT_ON);
	if (row("Screen timeout", "Change it in Display")) cur = cat_of("display");
}

/* ------------------------------------------------------------------ Storage */
static char du_out[600]; static bool du_busy;
static void du_done(char *o) { snprintf(du_out, sizeof du_out, "%s", o); du_busy = false; free(o); }
static void clear_cache(void) { char c[PATH_MAX + 60]; snprintf(c, sizeof c, "rm -rf \"%s/.cache/\"* 2>/dev/null", HOME_); bg_cmd(c); du_out[0] = 0; tw_toast("Cache cleared"); }
static const char *CM_K[] = { "512", "1024", "2048", "4096" }, *CM_N[] = { "512 MB", "1 GB", "2 GB", "4 GB" };
static void set_cm(int i) { tw_cfg_set("cache_mb", CM_K[i]); }
static void page_storage(void) {
	section("Storage");
	const char *m[2] = { "/", HOME_ }, *n[2] = { "System storage (SD card)", "Your files" };
	for (int i = 0; i < 2; i++) {
		struct statvfs s; if (statvfs(m[i], &s)) continue;
		double tot = (double)s.f_blocks * s.f_frsize, fr = (double)s.f_bavail * s.f_frsize; char sub[100], val[40];
		snprintf(sub, sizeof sub, "%.1f GB free of %.1f GB", fr / 1e9, tot / 1e9); snprintf(val, sizeof val, "%d%% used", tot > 0 ? (int)(100 * (tot - fr) / tot) : 0);
		row_ex(n[i], sub, val, false, 0x1e1e1e, 90);
	}
	section("Your folders");
	if (!du_out[0] && !du_busy) { du_busy = true; char c[PATH_MAX + 200]; snprintf(c, sizeof c, "cd \"%s\" && for d in Pictures Downloads Videos Music Documents .cache; do [ -d $d ] && echo \"$d|$(du -sh $d 2>/dev/null | cut -f1)\"; done", HOME_); run_bg(c, du_done); }
	if (du_busy) info("Counting...", NULL);
	char tmp[600]; snprintf(tmp, sizeof tmp, "%s", du_out);
	for (char *l = strtok(tmp, "\n"); l; l = strtok(NULL, "\n")) { char *b = strchr(l, '|'); if (!b) continue; *b = 0; row_ex(strcmp(l, ".cache") ? l : "Cache (safe to clear)", NULL, b + 1, false, 0x1e1e1e, 0); }
	int cm = index_of(CM_K, 4, tw_cfg("cache_mb", "2048")); char csub[200];
	snprintf(csub, sizeof csub, "Up to %s on the card for pictures and data (thumbnails, covers, store and web pages), so apps open faster. The oldest goes first; the last 1 GB of free space is never used.", CM_N[cm]);
	if (row("Cache size", csub)) choose("Cache size", CM_N, 4, cm, set_cm);
	if (row_ex("Clear cache", "Delete cached data of apps (thumbnails, browser cache)", NULL, true, 0xd23b2b, 0)) ask("Clear cache?", "Cached thumbnails and web data are deleted. Your files stay.", "Clear", clear_cache);
}

/* ------------------------------------------------------------------ Application manager (+ uninstall) */
static char un_id[160], un_name[160], un_pkg[100]; static bool un_busy;
static void un_done(char *o) {
	un_busy = false; char m[400];
	if (strstr(o, "rc=0")) { snprintf(m, sizeof m, "%s was uninstalled", un_name); message(m, NULL); napps = -1; }
	else { char *e = strstr(o, "err:"); snprintf(m, sizeof m, "%s was not uninstalled", un_name); message(m, e ? e + 4 : "apt failed"); }
	free(o);
}
static void un_go(void) {
	char *q = tw_shq(un_pkg), *c = tw_strdup_printf("sudo -n /usr/local/sbin/goya-apt remove %s >/dev/null 2>/tmp/gs-un.$$; echo rc=$?; echo err:$(tail -1 /tmp/gs-un.$$); rm -f /tmp/gs-un.$$", q);
	un_busy = true; run_bg(c, un_done); free(q); free(c);
}
static void un_pkg_got(char *o) {
	o[strcspn(o, "\n")] = 0; char *colon = strchr(o, ':'); if (colon) *colon = 0;
	if (!o[0] || strchr(o, ' ')) { message(un_name, "This app is part of TouchWiz Next or was not installed from a package; it cannot be uninstalled."); free(o); return; }
	snprintf(un_pkg, sizeof un_pkg, "%s", o); free(o);
	char m[300]; snprintf(m, sizeof m, "Package: %s\nThe app and its system files are removed. Your own files stay.", un_pkg);
	char t[200]; snprintf(t, sizeof t, "Uninstall %s?", un_name); ask(t, m, "Uninstall", un_go);
}
static void uninstall(const char *id, const char *name) {
	snprintf(un_id, sizeof un_id, "%s", id); snprintf(un_name, sizeof un_name, "%s", name);
	char c[PATH_MAX * 2]; snprintf(c, sizeof c, "for f in '%s/.local/share/applications/%s.desktop' '/usr/local/share/applications/%s.desktop' '/usr/share/applications/%s.desktop'; do [ -f \"$f\" ] && { dpkg -S \"$f\" 2>/dev/null | head -1; break; }; done", HOME_, id, id, id);
	run_bg(c, un_pkg_got);
}
/* App info (the home screen's edit bar: drop an app on "i"): its name, package, version, size; Open, Uninstall */
static char ai_id[160], ai_name[160], ai_info[600];
static void ai_got(char *o) { snprintf(ai_info, sizeof ai_info, "%s", o); free(o); }
static void page_appinfo(void) {
	info(ai_name, ai_id);
	section("Package");
	char *nl = ai_info; int k = 0;
	const char *lbl[4] = { "Package", "Version", "Installed size", "Summary" };
	while (nl && *nl && k < 4) { char *e = strchr(nl, '\n'); if (e) *e = 0; if (*nl) info(lbl[k], nl); if (e) *e = '\n'; nl = e ? e + 1 : NULL; k++; }
	if (!ai_info[0]) info("Package", "Reading...");
	else if (!strncmp(ai_info, "-", 1)) info("Package", "Part of TouchWiz Next or not installed from a package");
	section("");
	if (row("Open", NULL)) tw_spawn(tw_strdup_printf("gtk-launch '%s'", ai_id));
	if (row("Uninstall", NULL)) uninstall(ai_id, ai_name);
}
static void appinfo_open(const char *id) {
	snprintf(ai_id, sizeof ai_id, "%s", id); snprintf(ai_name, sizeof ai_name, "%s", id); ai_info[0] = 0;
	if (napps < 0) apps_load();
	for (int i = 0; i < napps; i++) if (!strcmp(APPS[i].id, id)) snprintf(ai_name, sizeof ai_name, "%s", APPS[i].name);
	char c[PATH_MAX * 3]; snprintf(c, sizeof c, "p=''; for f in '%s/.local/share/applications/%s.desktop' '/usr/local/share/applications/%s.desktop' '/usr/share/applications/%s.desktop'; do "
		"[ -f \"$f\" ] && { p=$(dpkg -S \"$f\" 2>/dev/null | head -1 | cut -d: -f1); break; }; done; "
		"if [ -n \"$p\" ]; then dpkg-query -W -f='${Package}\\n${Version}\\n${Installed-Size} KB\\n${binary:Summary}\\n' \"$p\"; else echo -; fi", HOME_, id, id, id);
	run_bg(c, ai_got);
}
static void page_apps(void) {
	if (napps < 0) apps_load();
	if (row("Samsung Apps", "Install, update and remove apps")) tw_spawn("goya-store");
	if (row("Running apps", "Open the task manager")) tw_spawn("sh -c 'exec xfce4-taskmanager || exec goya-terminal -e htop'");
	section("Installed apps (tap to uninstall)");
	if (un_busy) info("Uninstalling...", un_name);
	for (int i = 0; i < napps; i++) if (row(APPS[i].name, APPS[i].id)) uninstall(APPS[i].id, APPS[i].name);
}

/* ------------------------------------------------------------------ Language and input */
static const char *KBL[][3] = { { "en", "English(UK)", "us" }, { "ar", "العربية", "ara" }, { "de", "Deutsch", "de" }, { "fr", "Français", "fr" }, { "hu", "Magyar", "hu" },
	{ "es", "Español", "es" }, { "it", "Italiano", "it" }, { "pt", "Português", "pt" }, { "nl", "Nederlands", "nl" }, { "sv", "Svenska", "se" },
	{ "pl", "Polski", "pl" }, { "tr", "Türkçe", "tr" }, { "ru", "Русский", "ru" }, { "uk", "Українська", "ua" }, { "el", "Ελληνικά", "gr" },
	{ "he", "עברית", "il" }, { "fa", "فارسی", "ir" }, { "ckb", "کوردی", "iq" }, { "ur", "اردو", "pk" } };
#define NKBL 5
static void kb_langs_names(char *out, size_t n) {
	char l[200]; snprintf(l, sizeof l, "%s", tw_cfg("kb_langs", "en")); out[0] = 0;
	for (char *t = strtok(l, ","); t; t = strtok(NULL, ",")) for (int i = 0; i < NKBL; i++) if (!strcmp(KBL[i][0], t)) { if (out[0]) strncat(out, ", ", n - strlen(out) - 1); strncat(out, KBL[i][1], n - strlen(out) - 1); }
	if (!out[0]) snprintf(out, n, "English(UK)");
}
static void page_kb_langs(void) {
	char cur_[200]; snprintf(cur_, sizeof cur_, "%s", tw_cfg("kb_langs", "en"));
	bool sys = !strcmp(cur_, "en"); if (check_row("Use system language", NULL, &sys) && sys) { tw_cfg_set("kb_langs", "en"); tw_cfg_set("kb_lang", "0"); tw_cfg_set("xkb_layout", "us"); }
	section("Select language");
	for (int i = 0; i < NKBL; i++) {
		char look[220]; snprintf(look, sizeof look, ",%s,", cur_); char k[10]; snprintf(k, sizeof k, ",%s,", KBL[i][0]);
		bool on = strstr(look, k) != NULL;
		if (check_row(KBL[i][1], NULL, &on)) {
			char sel[200] = "", xkb[200] = "";
			for (int j = 0; j < NKBL; j++) { bool o2 = j == i ? on : strstr(look, (snprintf(k, sizeof k, ",%s,", KBL[j][0]), k)) != NULL; if (!o2) continue; if (sel[0]) { strcat(sel, ","); strcat(xkb, ","); } strcat(sel, KBL[j][0]); strcat(xkb, KBL[j][2]); }
			if (!sel[0]) { strcpy(sel, "en"); strcpy(xkb, "us"); }
			char x2[220]; if (!strstr(xkb, "us")) { snprintf(x2, sizeof x2, "us,%s", xkb); } else snprintf(x2, sizeof x2, "%s", xkb);
			tw_cfg_set("kb_langs", sel); tw_cfg_set("kb_lang", "0"); tw_cfg_set("xkb_layout", x2);
		}
	}
}
static void kb_reset(void) { tw_cfg_set("kb_langs", "en"); tw_cfg_set("kb_lang", "0"); tw_cfg_set("kb_autocap", "1"); tw_cfg_set("kb_autopunct", "0"); tw_cfg_set("kb_preview", "1"); tw_cfg_set("kb_sound", "1"); tw_cfg_set("xkb_layout", "us"); }
static void page_samsung_kb(void) {
	char n[200]; kb_langs_names(n, sizeof n);
	if (row("Input language", n)) { sub_page = page_kb_langs; snprintf(sub_title, sizeof sub_title, "Input languages"); tw_scroll_to(tw_id("right", 0), 0); }
	dim_row("Predictive text", "Not available on TouchWiz Next");
	dim_row("Continuous input", "Enter text by sliding finger across keyboard (not available on TouchWiz Next)");
	dim_row("Voice input", "Show voice entry button on keyboard (not available on TouchWiz Next)");
	cfg_check("Auto capitalisation", "Automatically capitalise first letter of sentence", "kb_autocap", "1");
	cfg_check("Auto-punctuate", "Automatically insert a full stop by tapping the space bar twice when using Qwerty keyboard", "kb_autopunct", "0");
	cfg_check("Character preview", "Show the pressed character in a bubble", "kb_preview", "1");
	cfg_check("Key-tap sound", NULL, "kb_sound", "1");
	cfg_check("PC keys", "A row with Esc, Tab, Ctrl, Shift, Alt, Del and arrows; Fn shows F1 to F12", "kb_pckeys", "0");
	section("More settings");
	if (row("Reset settings", "Back to English(UK)")) kb_reset();
}
/* the display language: ~/.config/goya/language; the session reads it at the next log in (LANG for every program,
 * TABWIZ_LANG for TouchWiz Next's own apps; Arabic mirrors their layout) */
static char lang_now[16];
static void lang_logout(void) { tw_spawn("sh -c 'loginctl terminate-session \"$XDG_SESSION_ID\"'"); }
static void lang_set(const char *code) {
	char p[PATH_MAX]; snprintf(p, sizeof p, "%s/.config/goya", HOME_); mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/.config/goya/language", HOME_);
	FILE *f = fopen(p, "w"); if (f) { fprintf(f, "%s\n", code); fclose(f); }
	snprintf(lang_now, sizeof lang_now, "%s", code);
	ask(!strcmp(code, "ar") ? "اللغة: العربية" : "Language: English",
		!strcmp(code, "ar") ? "تُطبَّق اللغة بعد تسجيل الخروج والدخول من جديد." : "The language is used after you log out and in again.",
		!strcmp(code, "ar") ? "تسجيل الخروج الآن" : "Log out now", lang_logout);
}
static void page_language(void) {
	if (!lang_now[0]) {
		char p[PATH_MAX]; snprintf(p, sizeof p, "%s/.config/goya/language", HOME_);
		FILE *f = fopen(p, "r"); if (f) { if (fgets(lang_now, sizeof lang_now, f)) lang_now[strcspn(lang_now, "\n")] = 0; fclose(f); }
		if (!lang_now[0]) snprintf(lang_now, sizeof lang_now, "en");
	}
	section("Language");
	bool en = strcmp(lang_now, "ar") != 0, ar = !en;
	if (check_row("English", NULL, &en) && en) lang_set("en");
	if (check_row("العربية", "Arabic - right to left", &ar) && ar) lang_set("ar");
	section("Keyboards and input methods");
	info("Default", "Samsung keyboard");
	char n[200]; kb_langs_names(n, sizeof n);
	if (row("Samsung keyboard", n)) { sub_page = page_samsung_kb; snprintf(sub_title, sizeof sub_title, "Samsung keyboard settings"); tw_scroll_to(tw_id("right", 0), 0); }
	section("Speech");
	dim_row("Voice search", "Not available on TouchWiz Next"); dim_row("Text-to-speech output", "Not available on TouchWiz Next");
	section("Mouse/trackpad");
	info("Pointer speed", "For a mouse or trackpad connected by USB or Bluetooth");
}

/* ------------------------------------------------------------------ Memory */
static long meminfo(const char *k) { FILE *f = fopen("/proc/meminfo", "r"); char l[200]; long v = 0; size_t n = strlen(k); while (f && fgets(l, sizeof l, f)) if (!strncmp(l, k, n) && l[n] == ':') { v = atol(l + n + 1); break; } if (f) fclose(f); return v; }
static void mem_tick(void *u) { (void)u; if (cur == cat_of("memory")) tw_redraw(); }
/* zram: /etc/tabwiz/zram.conf, written by tabwiz-sys (sudo) */
static const char *ZS[] = { "100 % of the RAM", "150 % of the RAM", "200 % of the RAM", "300 % of the RAM (default)", "400 % of the RAM (the most apps, slower when full)" };
static const char *ZV[] = { "100", "150", "200", "300", "400" };
static const char *ZA[] = { "zstd: packs the most (default)", "lz4: the fastest", "lzo: the oldest" };
static const char *ZAV[] = { "zstd", "lz4", "lzo" };
static int zram_pct = 3, zram_alg = 0, zram_kind;
static void zram_load(void) {
	char pct[8] = "300", alg[8] = "zstd", l[80];
	FILE *f = fopen("/etc/tabwiz/zram.conf", "r");
	while (f && fgets(l, sizeof l, f)) { if (!strncmp(l, "ZRAM_PCT=", 9)) sscanf(l + 9, "%7s", pct); else if (!strncmp(l, "ZRAM_ALGO=", 10)) sscanf(l + 10, "%7s", alg); }
	if (f) fclose(f);
	zram_pct = 3; zram_alg = 0;
	for (int i = 0; i < 5; i++) if (!strcmp(pct, ZV[i])) zram_pct = i;
	for (int i = 0; i < 3; i++) if (!strcmp(alg, ZAV[i])) zram_alg = i;
}
static char *zram_out;
static void zram_work(void *d) { (void)d; zram_out = tw_sh_out("sudo -n /usr/local/sbin/tabwiz-sys zram %s %s 2>&1", ZV[zram_pct], ZAV[zram_alg]); }
static void zram_done(void *d) {
	(void)d; const char *o = zram_out ? zram_out : "";
	tw_toast(!strncmp(o, "now", 3) ? "Compressed swap changed" : !strncmp(o, "boot", 4) ? "Changed: used from the next start" : "Could not change the compressed swap");
	free(zram_out); zram_out = NULL; tw_redraw();
}
static void zram_set(int i) {   /* swapoff can take seconds: in a thread */
	if (zram_kind == 0) zram_pct = i; else zram_alg = i;
	tw_toast("Changing the compressed swap…"); tw_thread(zram_work, zram_done, NULL);
}
static void page_memory(void) {
	section("Memory");
	char t[120]; snprintf(t, sizeof t, "%ld of %ld MB used", (meminfo("MemTotal") - meminfo("MemAvailable")) / 1024, meminfo("MemTotal") / 1024); value_row("RAM", t);
	snprintf(t, sizeof t, "%ld of %ld MB used", (meminfo("SwapTotal") - meminfo("SwapFree")) / 1024, meminfo("SwapTotal") / 1024); value_row("Compressed swap (zram)", t);
	/* alpha5: the compressed swap: the processor is mostly idle, so more of the memory can be packed */
	section("Compressed swap (zram)");
	zram_load();
	if (row("Size", ZS[zram_pct])) { zram_kind = 0; choose("Compressed swap size", ZS, 5, zram_pct, zram_set); }
	if (row("Compression", ZA[zram_alg])) { zram_kind = 1; choose("Compression", ZA, 3, zram_alg, zram_set); }
	section("Background apps");
	int mm = atoi(tw_cfg("mem_min_mb", "60"));
	idx("Close old apps below (MB free)", NULL);
	if (visible(64)) {
		tw_text(CR, "Close old apps below (MB free)", tw_r(RX + 12, RY + 8, RW - 180, 24), 16.5, 0x1e1e1e, 0);
		tw_text(CR, "The oldest background app is closed when free memory drops below this", tw_r(RX + 12, RY + 34, RW - 180, 26), 12.5, 0x7c7c7c, TW_WRAP);
		int v = mm / 10; if (tw_numpick(tw_id("memmin", 0), CR, tw_r(RX + RW - 150, RY + 6, 130, 52), &v, 3, 30, "%d0") && v * 10 != mm) { snprintf(t, sizeof t, "%d", v * 10); tw_cfg_set("mem_min_mb", t); }
		tw_fill_rect(CR, tw_r(RX, RY + 69, RW, 1), 0xe1e1e1);
	}
	RY += 70;
	section("Apps that use a lot of memory");
	cfg_check("Warn me", "Ask whether to close an app that uses more memory than the limit", "ram_warn", "1");
	if (cfg_on("ram_warn", "1")) {
		int lim = atoi(tw_cfg("ram_warn_mb", "300"));
		idx("Limit (MB)", "Memory warning");
		if (visible(64)) {
			tw_text(CR, "Limit (MB)", tw_r(RX + 12, RY + 8, RW - 180, 24), 16.5, 0x1e1e1e, 0);
			tw_text(CR, "300 MB suits the 1 GB of the tablet", tw_r(RX + 12, RY + 34, RW - 180, 24), 12.5, 0x7c7c7c, 0);
			int v = lim / 10; if (tw_numpick(tw_id("ramlim", 0), CR, tw_r(RX + RW - 150, RY + 6, 130, 52), &v, 10, 80, "%d0") && v * 10 != lim) { char t2[16]; snprintf(t2, sizeof t2, "%d", v * 10); tw_cfg_set("ram_warn_mb", t2); }
			tw_fill_rect(CR, tw_r(RX, RY + 69, RW, 1), 0xe1e1e1);
		}
		RY += 70;
		para("Apps that get the warning (a cleared box is the same as \"Don't ask again for this app\"):");
		if (napps < 0) apps_load();
		for (int i = 0; i < napps; i++) {
			bool on = !in_list(tw_cfg("ram_warn_skip", ""), APPS[i].id);
			if (check_row(APPS[i].name, NULL, &on)) list_toggle("ram_warn_skip", APPS[i].id, !on, 0);
		}
	}
	static unsigned mem_timer; if (!mem_timer) mem_timer = tw_timer(2000, true, mem_tick, NULL);   /* the numbers move */
}

/* ------------------------------------------------------------------ Date and time */
static char tz[100], ntp[10];
static void tz_got(char *o) { char *n = strchr(o, '\n'); if (n) { *n = 0; snprintf(ntp, sizeof ntp, "%.9s", n + 1); ntp[strcspn(ntp, "\n")] = 0; } snprintf(tz, sizeof tz, "%s", o[0] ? o : "UTC"); free(o); }
static void page_date(void) {
	if (!tz[0]) { snprintf(tz, sizeof tz, "..."); run_bg("timedatectl show -p Timezone --value; timedatectl show -p NTPSynchronized --value", tz_got); }
	char t[100]; time_t now = time(NULL); strftime(t, sizeof t, "%A, %d %B %Y  %H:%M", localtime(&now));
	info("Date and time", t);
	row_ex("Automatic time", !strcmp(ntp, "yes") ? "Synchronised with the internet" : "Not synchronised yet (needs Wi-Fi)", "On", false, 0x1e1e1e, 60);
	info("Time zone", tz);
	cfg_check("Use 24-hour format", "13:00", "clock24", "1");
	cfg_check("Screen-off fade", "The screen fades to black before it turns off, as on the P3110", "off_fade", "1");
}

/* ------------------------------------------------------------------ About */
static int egg_taps; static double egg_t;
static void page_about(void) {
	if (row("Software update", "Check for and install system updates")) tw_spawn("goya-store --updates");
	/* alpha5: everything at once: Debian (system, desktops, programs) and TouchWiz Next from its repository */
	if (row("Update everything", "Debian and TouchWiz Next (asks for your password; Wi-Fi, a few minutes)"))
		tw_spawn("x-terminal-emulator -e sh -c 'sudo tabwiz-update; echo; echo \"Finished. You can close this window.\"; sleep 3600'");
	char cap[16], st[200], ip[64] = ""; readf("/sys/class/power_supply/battery/capacity", cap, sizeof cap);
	static char ipc[64]; static double ip_t = -1e9;   /* asked every 10 s, not at every frame */
	if (!COLLECT && tw_now() - ip_t > 10000) { ip_t = tw_now(); char *o = tw_sh_out("ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | head -1"); ipc[0] = 0; if (o) { snprintf(ipc, sizeof ipc, "%s", o); ipc[strcspn(ipc, "\n")] = 0; free(o); } }
	snprintf(ip, sizeof ip, "%s", ipc);
	snprintf(st, sizeof st, "Battery %s%s  -  IP address %s", cap[0] ? cap : "unknown", cap[0] ? "%" : "", ip[0] ? ip : "none");
	info("Status", st);
	section("Device");
	char model[100], osr[2000], pretty[200] = "Debian"; readf("/proc/device-tree/model", model, sizeof model); if (!model[0]) snprintf(model, sizeof model, "Galaxy Tab 3 Lite");
	readf("/etc/os-release", osr, sizeof osr); char *pp = strstr(osr, "PRETTY_NAME=\""); if (pp) { pp += 13; snprintf(pretty, sizeof pretty, "%.*s", (int)strcspn(pp, "\""), pp); }
	struct utsname u; uname(&u); char kv[400]; snprintf(kv, sizeof kv, "%s\n%s", u.release, u.version);
	char mem[40]; snprintf(mem, sizeof mem, "%ld MB", meminfo("MemTotal") / 1024);
	char cpu[200] = "ARMv7", ci[8192]; readf("/proc/cpuinfo", ci, sizeof ci); char *h = strstr(ci, "Hardware"); if (!h) h = strstr(ci, "model name");
	if (h) { h = strchr(h, ':'); if (h) { h += 2; snprintf(cpu, sizeof cpu, "%.*s", (int)strcspn(h, "\n"), h); } }
	char cpus[260]; snprintf(cpus, sizeof cpus, "%s x %ld", cpu, sysconf(_SC_NPROCESSORS_CONF));
	info("Model number", model);
	if (row("System version", pretty)) {   /* three taps: the easter egg */
		double t = tw_now(); if (t - egg_t > 2000) egg_taps = 0; egg_t = t;
		if (++egg_taps >= 3) { egg_taps = 0; tw_spawn("goya-easter"); }
	}
	info("Kernel version", kv); info("Build number", "TouchWiz Next 1.0 alpha 6"); info("Memory", mem); info("Processor", cpus);
}

/* ------------------------------------------------------------------ log out */
static void do_logout(void) {
	char p[PATH_MAX], t[32]; snprintf(p, sizeof p, "%s/goya-desktop.pid", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp");
	if (readf(p, t, sizeof t) && atoi(t) > 1) kill(atoi(t), SIGTERM);
}

static const struct { const char *key; void (*fn)(void); } PAGE_FN[] = {
	{ "wifi", page_wifi }, { "bt", page_bt }, { "sound", page_sound }, { "display", page_display }, { "navigation", page_navigation },
	{ "wallpaper", page_wallpaper }, { "lockscreen", page_lockscreen }, { "home", page_home }, { "clocks", page_clocks }, { "theme", page_theme },
	{ "battery", page_battery }, { "storage", page_storage }, { "apps", page_apps }, { "language", page_language }, { "memory", page_memory },
	{ "date", page_date }, { "about", page_about } };
static void (*page_fn(int c))(void) {
	if (c < 0 || c >= NCATS || !CATS[c].key) return NULL;
	for (size_t i = 0; i < sizeof PAGE_FN / sizeof PAGE_FN[0]; i++) if (!strcmp(PAGE_FN[i].key, CATS[c].key)) return PAGE_FN[i].fn;
	return NULL;
}

/* ------------------------------------------------------------------ drawing */
static void select_cat(int i) {
	if (!CATS[i].key) return;
	if (!strcmp(CATS[i].key, "logout")) { ask("Log out of TouchWiz Next?", "Open apps are closed.", "Log out", do_logout); return; }
	cur = i; sub_page = NULL; list_shown = false; tw_scroll_to(tw_id("right", 0), 0); tw_redraw();
}
static double right_h = 800;
static void left_list(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, 0xdfe4e8);
	double h = 0; for (int i = 0; i < NCATS; i++) h += CATS[i].key ? 56 : 30;
	double off = tw_scroll_begin(cr, tw_id("left", 0), r, h), y = r.y - off;
	for (int i = 0; i < NCATS; i++) {
		const cat *c = &CATS[i];
		if (!c->key) {
			tw_rect s = tw_r(r.x, y, r.w, 30);
			if (!tw_9(cr, "ics-framework/tw_preference_list_section_divider_holo_light", s)) tw_fill_rect(cr, s, 0x5a6670);
			tw_text(cr, c->title, tw_r(r.x + 14, y, r.w - 20, 30), 14, 0xffffff, TW_MIDDLE); y += 30; continue;
		}
		tw_rect rr = tw_r(r.x, y, r.w, 56); bool sel = i == cur && !narrow;
		if (sel && !tw_9(cr, "ics-framework/tw_preference_header_list_arrow_pressed_holo_light", rr)) tw_fill_rect(cr, rr, 0xc8d8e6);
		if (tw_row(tw_id("cat", i), cr, rr)) select_cat(i);
		tw_pic_fit(cr, c->icon, tw_r(r.x + 14, y + 10, 36, 36));
		double tr = !strcmp(c->key, "wifi") || !strcmp(c->key, "bt") ? 96 : 0;
		tw_text(cr, c->title, tw_r(r.x + 64, y, r.w - 70 - tr, 56), 17, sel ? 0x1b7dc4 : 0x262626, TW_MIDDLE);
		if (tr) {   /* the switches in the list, like the tablet */
			bool on = !strcmp(c->key, "wifi") ? wifi_on : rfkill_on("bluetooth") == 1, old = on;
			tw_switch(tw_id("hsw", i), cr, tw_r(r.x + r.w - 112, y + 12, 84, 32), &on);
			if (on != old) { if (!strcmp(c->key, "wifi")) { wifi_on = on; bg_cmd(on ? "nmcli radio wifi on" : "nmcli radio wifi off"); nnets = -1; } else bg_cmd(on ? BT_ON : BT_OFF); }
		}
		tw_fill_rect(cr, tw_r(r.x, y + 55, r.w - (sel ? 27 : 0), 1), 0xc9d0d6);
		y += 56;
	}
	tw_scroll_end(cr);
}
static void right_pane(cairo_t *cr, tw_rect r) {
	if (!tw_9(cr, "ics-framework/tw_preference_contents_bg_holo_light", r)) tw_fill_rect(cr, r, 0xf8f8f8);
	double off = tw_scroll_begin(cr, tw_id("right", 0), r, right_h);
	CR = cr; RX = r.x + 18; RW = r.w - 36; RY = r.y - off; CLIP_Y = r.y; CLIP_H = r.h; RID = 0;
	double y0 = RY;
	const char *title = sub_page ? sub_title : CATS[cur].title;
	if (visible(48)) {
		if (sub_page && tw_icon_button(tw_id("subback", 0), cr, tw_r(RX - 10, RY + 4, 40, 40), "ics-framework/ic_ab_back_holo_light")) { sub_page = NULL; tw_redraw(); }
		tw_text(cr, title, tw_r(RX + (sub_page ? 34 : 4), RY + 8, RW, 36), 18, 0x1b7dc4, TW_MIDDLE);
		tw_fill_rect(cr, tw_r(RX, RY + 47, RW, 1), 0xc9d2db);
	}
	RY += 50;
	if (sub_page) sub_page(); else if (page_fn(cur)) page_fn(cur)();
	right_h = RY - y0 + 30;
	tw_scroll_end(cr);
}
static void pattern_pad(cairo_t *cr, int w, int h) {
	tw_layer_push(tw_r(0, 0, w, h));
	cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
	double dw = fmin(380, w - 20), dh = fmin(h - 20, 470), dx = (w - dw) / 2, dy = (h - dh) / 2;
	tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0x1f2124);
	tw_text(cr, pat_title, tw_r(dx + 16, dy, dw - 32, 50), 18, 0x33b5e5, TW_MIDDLE);
	double sz = fmin(dw - 40, dh - 150), st = sz / 3, ox = dx + (dw - sz) / 2, oy = dy + 56;
	double px[9], py[9]; for (int i = 0; i < 9; i++) { px[i] = ox + st * (i % 3) + st / 2; py[i] = oy + st * (i / 3) + st / 2; }
	double fx, fy; tw_rect pr = tw_r(ox, oy, sz, sz);
	bool held = tw_drag(tw_id("pat", 0), pr, NULL, NULL);
	if (held && tw_pointer(&fx, &fy)) {
		if (!pat_down) { pat_down = true; pat_n = 0; pat_err[0] = 0; }
		pat_x = fx; pat_y = fy;
		for (int i = 0; i < 9; i++) if (hypot(fx - px[i], fy - py[i]) < st * 0.35) { bool in = false; for (int k = 0; k < pat_n; k++) in |= pat_path[k] == '1' + i; if (!in && pat_n < 9) pat_path[pat_n++] = '1' + i; }
		tw_redraw();
	} else if (pat_down) {
		pat_down = false; pat_path[pat_n] = 0;
		if (pat_n) { char s[12]; snprintf(s, sizeof s, "%s", pat_path); pat_open = false; if (!pat_cb(s)) pat_open = true; pat_n = 0; }
	}
	if (pat_n) {
		cairo_set_source_rgba(cr, 0.2, 0.71, 0.9, 0.8); cairo_set_line_width(cr, 8);
		for (int k = 0; k < pat_n; k++) { int i = pat_path[k] - '1'; if (k) cairo_line_to(cr, px[i], py[i]); else cairo_move_to(cr, px[i], py[i]); }
		if (pat_down) cairo_line_to(cr, pat_x, pat_y);
		cairo_stroke(cr);
	}
	for (int i = 0; i < 9; i++) { bool in = false; for (int k = 0; k < pat_n; k++) in |= pat_path[k] == '1' + i; cairo_arc(cr, px[i], py[i], in ? 9 : 6, 0, 2 * M_PI); if (in) cairo_set_source_rgb(cr, 0.2, 0.71, 0.9); else cairo_set_source_rgba(cr, 1, 1, 1, 0.8); cairo_fill(cr); }
	tw_text(cr, pat_err, tw_r(dx + 16, oy + sz + 4, dw - 32, 24), 14, 0xff8a80, TW_CENTER);
	if (tw_button(tw_id("patcancel", 0), cr, tw_r(dx + dw - 140, dy + dh - 54, 124, 44), "Cancel")) pat_open = false;
	tw_layer_pop();
}
static void text_dialog(cairo_t *cr, int w, int h) {
	tw_layer_push(tw_r(0, 0, w, h));
	cairo_set_source_rgba(cr, 0, 0, 0, 0.6); cairo_paint(cr);
	double dw = fmin(460, w - 30), dh = 230, dx = (w - dw) / 2, dy = fmax(10, fmin((h - dh) / 2, h - dh - 10));
	if (!tw_9(cr, "ics-framework/dialog_full_holo_light", tw_r(dx - 12, dy - 12, dw + 24, dh + 24))) tw_fill_rect(cr, tw_r(dx, dy, dw, dh), 0xffffff);
	tw_text(cr, tx_title, tw_r(dx + 20, dy, dw - 40, 56), 19, 0x33b5e5, TW_MIDDLE);
	tw_fill_rect(cr, tw_r(dx, dy + 56, dw, 2), 0x33b5e5);
	if (tx_pw && !tx_show) tw_entry_password();
	bool enter = tw_entry(tw_id("tx", 0), tw_r(dx + 20, dy + 70, dw - 40, 42), tx_buf, sizeof tx_buf, tx_hint, 17);
	if (tx_pw) { tw_check(tw_id("txshow", 0), cr, tw_r(dx + 14, dy + 116, 40, 40), &tx_show); tw_text(cr, "Show password", tw_r(dx + 56, dy + 116, 200, 40), 14, 0x333333, TW_MIDDLE); }
	tw_text(cr, tx_err, tw_r(dx + 220, dy + 116, dw - 240, 40), 13, 0xd23b2b, TW_MIDDLE | TW_RIGHT);
	bool cancel = tw_button(tw_id("txc", 0), cr, tw_r(dx + 10, dy + dh - 56, dw / 2 - 15, 46), "Cancel");
	bool ok = tw_button(tw_id("txo", 0), cr, tw_r(dx + dw / 2 + 5, dy + dh - 56, dw / 2 - 15, 46), "OK") || enter;
	tw_layer_pop();
	if (cancel) { tx_open = false; tw_focus(0); tw_keyboard_show(false); }
	else if (ok) { char v[200]; snprintf(v, sizeof v, "%s", tx_buf); tx_open = false; tw_focus(0); tw_keyboard_show(false); if (!tx_cb(v)) { tx_open = true; tx_buf[0] = 0; tw_focus(tw_id("tx", 0)); tw_keyboard_show(true); } }
}
/* ------------------------------------------------------------------ search */
static bool srch; static char sq[100];
static void build_index(double width) {
	nhits = 0; COLLECT = true;
	cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4); cairo_t *cr = cairo_create(cs);
	double sRX = RX, sRW = RW, sRY = RY, sCY = CLIP_Y, sCH = CLIP_H; cairo_t *sCR = CR; int sRID = RID, scur = cur;
	CR = cr; RX = 18; RW = width - 36; CLIP_Y = -1e9; CLIP_H = -1e9;   /* nothing is visible: nothing is drawn */
	for (int c = 0; c < NCATS; c++) {
		void (*f)(void) = page_fn(c); if (!f) continue;
		cur = c; COL_CAT = c; COL_SUB = NULL; COL_SUBT = NULL; snprintf(COL_SEC, sizeof COL_SEC, "%s", CATS[c].title);
		RY = 0; COL_Y0 = 0; RID = 0; RY += 50; f();
	}
	struct { void (*f)(void); const char *t; } SUBS[] = { { page_samsung_kb, "Samsung keyboard settings" }, { page_kb_langs, "Input languages" } };
	for (int k = 0; k < 2; k++) { cur = cat_of("language"); COL_CAT = cur; COL_SUB = SUBS[k].f; COL_SUBT = SUBS[k].t; snprintf(COL_SEC, sizeof COL_SEC, "%s", SUBS[k].t); RY = 50; RID = 0; SUBS[k].f(); }
	COLLECT = false; cur = scur; CR = sCR; RX = sRX; RW = sRW; RY = sRY; CLIP_Y = sCY; CLIP_H = sCH; RID = sRID;
	cairo_destroy(cr); cairo_surface_destroy(cs);
}
static void search_results(cairo_t *cr, tw_rect r) {
	tw_fill_rect(cr, r, 0xf8f8f8);
	int idxs[400], n = 0;
	if (sq[0]) for (int i = 0; i < nhits && n < 400; i++) if (strcasestr(HITS[i].title, sq) || strcasestr(HITS[i].where, sq) || strcasestr(CATS[HITS[i].cat].title, sq)) idxs[n++] = i;
	if (!sq[0]) { tw_text(cr, "Type what you are looking for, for example: gestures, password, keyboard, cache", tw_r(r.x + 20, r.y + 20, r.w - 40, 60), 15, 0x7c7c7c, TW_WRAP); return; }
	if (!n) { tw_text(cr, "No settings found", tw_r(r.x + 20, r.y + 20, r.w - 40, 30), 15, 0x7c7c7c, 0); return; }
	double off = tw_scroll_begin(cr, tw_id("srch", 0), r, n * 64.0);
	for (int k = 0; k < n; k++) {
		double y = r.y + k * 64 - off; if (y + 64 < r.y || y > r.y + r.h) continue;
		hit *h = &HITS[idxs[k]]; tw_rect rr = tw_r(r.x, y, r.w, 64);
		bool tap = tw_row(tw_id("hit", k), cr, rr);
		tw_pic_fit(cr, CATS[h->cat].icon, tw_r(r.x + 14, y + 14, 36, 36));
		tw_text(cr, h->title, tw_r(r.x + 64, y + 8, r.w - 80, 26), 16.5, 0x1e1e1e, 0);
		char wh[300]; snprintf(wh, sizeof wh, "%s%s%s", CATS[h->cat].title, h->subt ? "  >  " : "", h->subt ? h->subt : "");
		tw_text(cr, wh, tw_r(r.x + 64, y + 36, r.w - 80, 20), 12.5, 0x1b7dc4, 0);
		tw_fill_rect(cr, tw_r(r.x, y + 63, r.w, 1), 0xe1e1e1);
		if (tap) {
			cur = h->cat; sub_page = h->sub; if (h->subt) snprintf(sub_title, sizeof sub_title, "%s", h->subt);
			srch = false; sq[0] = 0; tw_focus(0); list_shown = false;
			tw_scroll_to(tw_id("right", 0), fmax(0, h->y - 60)); tw_redraw();
		}
	}
	tw_scroll_end(cr);
}
static void frame(cairo_t *cr, int w, int h) {
	tw_set_dark(false);
	narrow = w < 700;   /* portrait (600 px): one pane at a time, the list first */
	double bh = 44;
	/* the header */
	if (!tw_9(cr, "ics-framework/ab_solid_light_holo", tw_r(0, 0, w, bh))) tw_fill_rect(cr, tw_r(0, 0, w, bh), 0xeeeeee);
	double x = 6;
	if (narrow && !list_shown && tw_icon_button(tw_id("back", 0), cr, tw_r(0, 0, 44, bh), "ics-framework/ic_ab_back_holo_light")) list_shown = true;
	if (narrow && !list_shown) x = 46;
	tw_pic_fit(cr, "app-icons/goya-settings", tw_r(x, 6, 32, 32));
	tw_rect body = tw_r(0, bh, w, h - bh);
	if (srch) {
		tw_rect er = tw_r(x + 40, 6, w - x - 100, 32);
		tw_fill_rect(cr, tw_r(er.x, er.y + er.h - 2, er.w, 2), 0x33b5e5);
		tw_entry(tw_id("sq", 0), er, sq, sizeof sq, "Search settings", 16);
		if (tw_icon_button(tw_id("sqx", 0), cr, tw_r(w - 52, 0, 44, bh), "ics-framework/ic_menu_close_clear_cancel")) { srch = false; sq[0] = 0; tw_focus(0); }
		search_results(cr, body);
		goto dialogs;
	}
	tw_text(cr, "Settings", tw_r(x + 40, 0, 300, bh), 18, 0x333333, TW_MIDDLE);
	if (tw_icon_button(tw_id("sbtn", 0), cr, tw_r(w - 52, 0, 44, bh), "ics-framework/ic_menu_search_holo_light")) {
		build_index(narrow ? w : w - (w >= 900 ? 370 : fmax(220, w * 0.42)));
		srch = true; sq[0] = 0; tw_focus(tw_id("sq", 0)); tw_scroll_to(tw_id("srch", 0), 0);
	}
	if (narrow) { if (list_shown) left_list(cr, body); else right_pane(cr, body); }
	else { double lw = w >= 900 ? 370 : fmax(220, w * 0.42); left_list(cr, tw_r(0, bh, lw, body.h)); right_pane(cr, tw_r(lw, bh, w - lw, body.h)); }
	/* dialogs */
dialogs:
	if (ch_open) { int c = tw_dialog_list(cr, &ch_open, ch_title, ch_items, ch_n, ch_sel); if (c >= 0 && ch_cb) { void (*cb)(int) = ch_cb; cb(c); } }
	if (net_menu) {
		const char *b3[3]; int nb = 0, act[3];
		if (!cur_net.used) { b3[nb] = "Connect"; act[nb++] = 3; }
		b3[nb] = "Forget"; act[nb++] = 1; if (cur_net.used) { b3[nb] = "Disconnect"; act[nb++] = 2; }
		int c = tw_dialog(cr, &net_menu, cur_net.ssid, cur_net.used ? "Connected" : "Saved network", b3, nb);
		if (c >= 0) {
			char *s = tw_shq(cur_net.ssid), *cmd = NULL;
			if (act[c] == 1) cmd = tw_strdup_printf("nmcli connection delete id %s 2>&1", s);
			else if (act[c] == 2) cmd = tw_strdup_printf("nmcli dev disconnect $(nmcli -t -f DEVICE,TYPE dev | grep :wifi | cut -d: -f1 | head -1) 2>&1");
			else cmd = tw_strdup_printf("nmcli connection up id %s 2>&1", s);
			wifi_busy = true; run_bg(cmd, after_connect); free(s); free(cmd);
		}
	}
	if (ask_open) { const char *b[] = { "Cancel", ask_yes }; if (tw_dialog(cr, &ask_open, ask_title, ask_text, b, 2) == 1 && ask_cb) ask_cb(); }
	{ const char *ok[] = { "OK" }; tw_dialog(cr, &msg_open, msg_title, msg_text, ok, 1); }
	if (tx_open) text_dialog(cr, w, h);
	if (pat_open) pattern_pad(cr, w, h);
	tw_toast_draw(cr);
}
static bool on_back(void) {
	if (tx_open) { tx_open = false; tw_focus(0); tw_keyboard_show(false); return true; }
	if (pat_open || ch_open || ask_open || msg_open || net_menu) { pat_open = ch_open = ask_open = msg_open = net_menu = false; return true; }
	if (srch) { srch = false; sq[0] = 0; tw_focus(0); return true; }
	if (sub_page) { sub_page = NULL; return true; }
	if (narrow && !list_shown) { list_shown = true; return true; }
	return false;
}
static void start_uninstall(void *u) { uninstall(un_id, un_name); }
int main(int argc, char **argv) {
	snprintf(HOME_, sizeof HOME_, "%s", getenv("HOME") ? getenv("HOME") : "/tmp");
	snprintf(lockconf, sizeof lockconf, "%s/.config/goya/lock.conf", HOME_);
	if (!tw_init(argc, argv, "goya-settings", "Settings")) return 1;
	tw_on_back(on_back);
	run_bg("nmcli -t -f WIFI radio 2>/dev/null", radio_got);
	const char *first = argc > 1 ? argv[1] : "wifi";
	if (argc > 2 && !strcmp(argv[1], "uninstall")) {
		cur = cat_of("apps"); apps_load(); snprintf(un_id, sizeof un_id, "%s", argv[2]); snprintf(un_name, sizeof un_name, "%s", argv[2]);
		for (int i = 0; i < napps; i++) if (!strcmp(APPS[i].id, argv[2])) snprintf(un_name, sizeof un_name, "%s", APPS[i].name);
		tw_timer(300, false, start_uninstall, NULL);
	} else if (argc > 2 && !strcmp(argv[1], "appinfo")) {
		cur = cat_of("apps"); appinfo_open(argv[2]); sub_page = page_appinfo; snprintf(sub_title, sizeof sub_title, "App info");
	} else if (!strcmp(first, "samsung-keyboard")) { cur = cat_of("language"); sub_page = page_samsung_kb; snprintf(sub_title, sizeof sub_title, "Samsung keyboard settings"); }
	else for (int i = 0; i < NCATS; i++) if (CATS[i].key && !strcmp(CATS[i].key, first)) cur = i;
	list_shown = argc < 2;
	tw_run(frame);
	return 0;
}
