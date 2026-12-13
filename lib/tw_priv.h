/* libtw internals shared between its files */
#pragma once
#include "tw.h"
#include <locale.h>
#include "tw_aosp_scroll.h"

#define TW_SLOP 14.0            /* finger travel (px) before a touch becomes a drag, same as the desktop */

struct tw_blk { tw_rect r; int depth; };

struct tw_state {
	const char *app;
	/* pointer this frame */
	bool down, pressed, released, cancelled, moved_frame, slop_out, lp_fired;
	double x, y, px, py, prev_x, prev_y, press_t, release_t;
	double hover_x, hover_y, wheel, wheel_x, wheel_y;
	struct aosp_vt vt;          /* Android 4 VelocityTracker of the current touch */
	int active;             /* widget that owns the current press */
	int pend;               /* topmost widget under a new press (becomes active after the frame) */
	int captured;           /* scroll area that took the finger */
	int focus;              /* text field with the keyboard */
	/* keys */
	int kq_pos; bool kq_pos_valid;
	/* layers / clipping */
	int layer;
	struct tw_blk block[16], pblock[16]; int nblock, npblock;
	tw_rect clip[8]; int nclip;
};
extern struct tw_state T;

void tw_pics_orientation(bool land);
bool tw_can_hit(double x, double y);    /* inside the current clip and not under a higher layer */
static inline void setlocale_utf8(void) { setlocale(LC_ALL, ""); }

/* the look (tw_ui.c): night = a light app drawn dark (colours turned, holo_light pictures as holo_dark);
 * adw = the GNOME (Adwaita) look of the widgets, outside TabWizDE when chosen in Settings */
extern bool tw__night, tw__adw;
extern int tw__flavor;                 /* 0 GNOME (Adwaita), 1 Plasma (Breeze) */
uint32_t tw__fgcolor(void);            /* the text colour of the look now */
uint32_t tw__map(uint32_t c);
const char *tw__font(void);
void tw__theme_tick(void);

extern bool tw__rtl;
void tw__i18n_init(const char *app_id);
extern int tw__unflipped;
