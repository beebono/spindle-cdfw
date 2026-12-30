/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RUMBLE_H
#define RUMBLE_H
int rumble_start(void);		/* 0, or -1 without a motor */
void rumble_set(float strength);	/* 0 off, to 1 */
#endif
