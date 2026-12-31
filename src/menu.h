/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MENU_H
#define MENU_H
#include <stdint.h>

#include "scene.h"

/*
 * The menu over the covers or the game. Up, down, left and right by the
 * D-pad; or L1, R1, L2 and R2, which are in reach with the lid closed; or by
 * touch. Cross can be held for a restart too, and Circle closes it. With "developer 1" in the settings it lists every one of them.
 */
int menu_shown(void);
void menu_toggle(void);
void menu_shut(void);
void menu_key(int code, int down, int64_t t);
/* A finger, from the middle of the screen as the menu is held. */
void menu_touch(float u, float v, int down, int64_t t);
/* Once a frame. GAME: there is one to restart; CLOSED: the lid is; JUKE: music is what
 * is listed; PHONES: headphones play. 1 when the game is to be restarted. */
int menu_step(int game, int closed, int juke, int phones, int64_t t);
int menu_busy(void);		/* something is held: keep calling menu_step */
float menu_buzz(int64_t t);	/* the motor's strength, to feel a setting by */
/* QUARTER turns clockwise, as the covers are. */
void menu_draw(uint32_t *px, int stride, int quarter);

/* The caller's: sets it within its limits, and has it kept. */
void conf_change(const struct param *p, float v);
#endif
