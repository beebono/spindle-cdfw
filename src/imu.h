/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef IMU_H
#define IMU_H
#include <stdint.h>

/* Raw counts: gyro 16.4 per deg/s (+-2000), accelerometer 4096 per g (+-8 g).
 * Z is the screen's normal; opening the lid is +Z. */
#define GYRO_LSB	16.4f
enum { GYRO_X, GYRO_Y, GYRO_Z, ACCEL_X, ACCEL_Y, ACCEL_Z };

int64_t now_us(void);		/* CLOCK_MONOTONIC */

int imu_start(void);		/* 0, or -1 and says why on stderr */
void imu_stop(void);
/* COUNT axes from FIRST on; t is half way between asking and the answer.
 * 4 retries: the value may be torn. */
int imu_sample(int first, int count, int16_t *v, int64_t *t, int *retries);

/* The hall switch's input device (events on CLOCK_MONOTONIC), or -1. */
int hall_open(int *closed);
#endif
