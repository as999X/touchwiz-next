/* Game Hub touch controls (see controls.c) */
#pragma once
#include "tw.h"
#include <stdbool.h>
#include <stddef.h>

void ctl_init(const char *conf_dir);
void ctl_note_size(int w, int h);   /* Game Hub's window size: the games open at the same size */
/* writes <conf>/overlay/<sys>.cfg for a console (game_key: the game's own layout if it has one, or NULL) */
bool ctl_write_overlay(const char *sys, const char *game_key, char *out, size_t outn, double *opacity);
bool ctl_game_has_own(const char *game_key);
void ctl_game_forget(const char *game_key);
/* the editor: full window */
bool ctl_edit_open(const char *sys, const char *game_key, const char *title);
bool ctl_edit_active(void);
void ctl_edit_draw(cairo_t *cr, int w, int h);
bool ctl_edit_back(void);
