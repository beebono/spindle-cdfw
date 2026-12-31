/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef BATTERY_H
#define BATTERY_H
#include <stdint.h>

#define BATTERY_WIDE	66	/* the meter */
#define BATTERY_TALL	30
#define BOLT_W		7	/* times its scale */
#define BOLT_H		11

/* Looks now and then. 1 when there is something else to show. */
int battery_step(int64_t t);
int battery_level(void);	/* 0 (nearly empty) to 4, or -1: not known */
int battery_plugged(void);	/* on the cable, still charging or full */

/* The meter, and the bolt, on a picture STRIDE wide */
void battery_draw(uint32_t *px, int stride, int x, int y);
void battery_bolt(uint32_t *px, int stride, int x, int y, int scale);
/* The bolt in the corner of the covers, QUARTER turns clockwise, by A of 256 */
void battery_corner(uint32_t *px, int stride, int quarter, int a);
#endif
