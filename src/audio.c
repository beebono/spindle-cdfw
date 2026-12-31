// SPDX-License-Identifier: GPL-2.0-or-later
#include <alsa/asoundlib.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#include "audio.h"
#include "music.h"

#define RATE	48000
#define LEVEL	2160		/* frames kept waiting: 45 ms */

static pthread_mutex_t lock;		/* for all of this */
static snd_pcm_t *pcm;
static int channels, playing, gaps, music_gaps;
static int in_game;			/* it does the writing */
static snd_pcm_uframes_t size = 8192;	/* of the buffer; as asked, then as given */
static int retry;			/* writes until the next try to open */
static double step = 44100. / RATE;	/* input frames an output frame */
static double fill = LEVEL;		/* smoothed */
static float at;			/* between hist[1] and hist[2] */
static float hist[4][2];
static float now_level;
static _Atomic float want_level;

/* the music */
static struct {
	float hist[4][2], at;
	int16_t in[256][2];
	int n, next;
	float fade, to, slew;		/* 0..1 */
	float level, want_level;
} music = { .slew = .001f };

/* A USB DAC if there is one, else the speaker, which takes one channel. */
static int open_pcm(void)
{
	static const struct { const char *name; int ch; } dev[] = {
		{ "plughw:1,0", 2 }, { "hw:0,0", 1 } };

	for (int i = 0; i < 2; i++) {
		snd_pcm_hw_params_t *hw;
		snd_pcm_sw_params_t *sw;
		snd_pcm_uframes_t period = 480;
		unsigned int rate = RATE;

		if (!i && access("/proc/asound/card1", F_OK))
			continue;
		if (snd_pcm_open(&pcm, dev[i].name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK))
			continue;
		channels = dev[i].ch;
		snd_pcm_hw_params_alloca(&hw);
		snd_pcm_sw_params_alloca(&sw);
		if (!snd_pcm_hw_params_any(pcm, hw) &&
		    !snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) &&
		    !snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) &&
		    !snd_pcm_hw_params_set_channels(pcm, hw, channels) &&
		    !snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, NULL) && rate == RATE &&
		    !snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, NULL) &&
		    !snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &size) &&
		    !snd_pcm_hw_params(pcm, hw) &&
		    !snd_pcm_sw_params_current(pcm, sw) &&
		    !snd_pcm_sw_params_set_start_threshold(pcm, sw, LEVEL) &&
		    !snd_pcm_sw_params(pcm, sw)) {
			fprintf(stderr, "sound: %s, %lu frames of room, %lu a period\n",
				dev[i].name, size, period);
			return 0;
		}
		fprintf(stderr, "sound: %s does not take our format\n", dev[i].name);
		snd_pcm_close(pcm);
	}
	pcm = NULL;
	return -1;
}

static void push(const int16_t *s, int n)
{
	while (n > 0) {
		snd_pcm_sframes_t r = snd_pcm_writei(pcm, s, n);

		if (r == -EAGAIN)
			return;			/* full: drop the rest */
		if (r == -EPIPE || r == -ESTRPIPE) {
			*(in_game ? &gaps : &music_gaps) += playing;
			playing = 0;
			if (snd_pcm_prepare(pcm))
				r = -ENODEV;
			else
				continue;
		}
		if (r < 0) {			/* the DAC was pulled out */
			fprintf(stderr, "sound: %s\n", snd_strerror(r));
			snd_pcm_close(pcm);
			pcm = NULL;
			playing = 0;
			return;
		}
		s += r * channels;
		n -= r;
	}
}

/* Hermite, through b and d */
static inline float between(float at, float a, float b, float d, float e)
{
	return b + .5f * at * (d - a + at * (2 * a - 5 * b + 4 * d - e + at * (3 * (b - d) + e - a)));
}

/* Adds the music's next frame to V. */
static void add_music(float *v)
{
	if (music.fade == 0 && music.to == 0)
		return;
	for (music.at += 44100.f / RATE; music.at >= 1; music.at -= 1) {
		if (music.next == music.n) {
			music.n = music_read(music.in[0], 256);
			music.next = 0;
			if (music.n < 0)	/* over, in silence by now */
				music.n = music.fade = music.to = 0;
		}
		memmove(music.hist, music.hist + 1, sizeof(music.hist) - sizeof(music.hist[0]));
		for (int c = 0; c < 2; c++)
			music.hist[3][c] = music.n ? music.in[music.next][c] : 0;
		music.next += music.n > 0;
	}
	music.fade += fmaxf(-music.slew, fminf(music.slew, music.to - music.fade));
	music.level += fmaxf(-.002f, fminf(.002f, music.want_level - music.level));
	for (int c = 0; c < 2; c++)
		v[c] += music.fade * music.level *
			between(music.at, music.hist[0][c], music.hist[1][c], music.hist[2][c], music.hist[3][c]);
}

/* One frame to OUT; how many samples. */
static int put(int16_t *out, const float *v)
{
	float l = fmaxf(-32767, fminf(32767, v[0])), r = fmaxf(-32767, fminf(32767, v[1]));

	if (channels == 1) {
		out[0] = lrintf((l + r) / 2);
		return 1;
	}
	out[0] = lrintf(l);
	out[1] = lrintf(r);
	return 2;
}

/* Get going, with the level's worth of silence ahead. */
static void begin(void)
{
	static const int16_t quiet[LEVEL * 2];

	snd_pcm_drop(pcm);
	if (snd_pcm_prepare(pcm))
		return;
	push(quiet, LEVEL);
	fill = LEVEL;
	playing = pcm != NULL;
}

void audio_open(void)
{
	pthread_mutexattr_t a;

	pthread_mutexattr_init(&a);
	pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&lock, &a);
	if (!pcm)
		open_pcm();
}

void audio_rate(double in_hz)
{
	step = in_hz / RATE;
}

static void write_game(const int16_t *lr, int frames)
{
	int16_t out[4096];
	float up = atomic_load_explicit(&want_level, memory_order_relaxed);
	snd_pcm_sframes_t room;
	double speed;
	int n = 0;

	if (!pcm && (retry-- > 0 || open_pcm())) {
		if (retry <= 0)
			retry = 60;
		return;
	}
	if (!in_game) {
		in_game = 1;
		gaps = 0;
		fill = LEVEL;
	}
	if (!playing)
		begin();
	if (!pcm)
		return;
	room = snd_pcm_avail(pcm);
	if (room >= 0)
		fill += (((double)size - room) - fill) * .05;
	/* at most half a percent, a twelfth of a semitone */
	speed = step * (1 + fmax(-.005, fmin(.005, (fill - LEVEL) / LEVEL * .02)));

	for (int i = 0; i < frames; i++) {
		memmove(hist, hist + 1, sizeof(hist) - sizeof(hist[0]));
		hist[3][0] = lr[i * 2];
		hist[3][1] = lr[i * 2 + 1];
		for (; at < 1; at += speed) {
			float v[2];

			for (int c = 0; c < 2; c++) {
				v[c] = between(at, hist[0][c], hist[1][c], hist[2][c], hist[3][c]);
				v[c] = fmaxf(-32767, fminf(32767, v[c] * now_level));
			}
			add_music(v);
			now_level += fmaxf(-.002f, fminf(.002f, up - now_level));
			n += put(out + n, v);
			if (n >= 4094) {
				push(out, n / channels);
				n = 0;
				if (!pcm)
					return;
			}
		}
		at -= 1;
	}
	push(out, n / channels);
}

void audio_write(const int16_t *lr, int frames)
{
	pthread_mutex_lock(&lock);
	write_game(lr, frames);
	pthread_mutex_unlock(&lock);
}

int audio_hungry(void)
{
	snd_pcm_sframes_t room;
	int r = 1;

	pthread_mutex_lock(&lock);
	if (pcm && playing) {
		room = snd_pcm_avail(pcm);
		r = room < 0 || (long)size - room < LEVEL;
	}
	pthread_mutex_unlock(&lock);
	return r;
}

static int musical(void)
{
	return music.fade > 0 || music.to > 0;
}

/* The end of what is there. */
static void finish(void)
{
	if (pcm)
		snd_pcm_drain(pcm);	/* does not wait, as it was opened */
	playing = 0;
}

int audio_feed(void)
{
	int16_t out[LEVEL * 2];
	snd_pcm_sframes_t room;
	int on, n = 0;

	pthread_mutex_lock(&lock);
	on = musical();
	if (in_game || (!on && !playing)) {
		pthread_mutex_unlock(&lock);
		return on;
	}
	if (!on) {
		finish();
	} else if (pcm || (retry-- <= 0 && !open_pcm())) {
		if (!playing)
			begin();
		room = pcm ? snd_pcm_avail(pcm) : 0;
		if (room < 0)		/* it ran dry: push() sees to that */
			room = size;
		for (long k = LEVEL - ((long)size - room); pcm && k > 0; k--) {
			float v[2] = { 0, 0 };

			add_music(v);
			n += put(out + n, v);
		}
		if (n)
			push(out, n / channels);
	} else if (retry <= 0) {
		retry = 200;
	}
	pthread_mutex_unlock(&lock);
	return 1;
}

void audio_music(int on, int fade_ms)
{
	pthread_mutex_lock(&lock);
	if (music.to != on) {
		music.to = on;
		music.slew = 1.f / (48 * (fade_ms > 5 ? fade_ms : 5));
	}
	pthread_mutex_unlock(&lock);
}

void audio_music_level(float level)
{
	pthread_mutex_lock(&lock);
	music.want_level = level;
	pthread_mutex_unlock(&lock);
}

static void end_game(void)
{
	int16_t tail[480 * 2];
	int n = 0;

	if (!in_game)
		return;
	in_game = 0;
	if (!pcm || !playing)
		return;
	/* from the last value down to nothing, so that it does not click */
	for (int i = 0; i < 480; i++) {
		float k = now_level * (1 - i / 480.f), v[2] = { hist[2][0] * k, hist[2][1] * k };

		add_music(v);
		n += put(tail + n, v);
	}
	push(tail, 480);
	if (!musical())
		finish();
	memset(hist, 0, sizeof(hist));
	now_level = 0;
}

void audio_pause(void)
{
	pthread_mutex_lock(&lock);
	end_game();
	pthread_mutex_unlock(&lock);
}

void audio_level(float level)
{
	atomic_store_explicit(&want_level, level, memory_order_relaxed);
}

int audio_gaps(void)
{
	int n;

	pthread_mutex_lock(&lock);
	n = gaps;
	gaps = 0;
	pthread_mutex_unlock(&lock);
	return n;
}

int audio_music_gaps(void)
{
	int n;

	pthread_mutex_lock(&lock);
	n = music_gaps;
	music_gaps = 0;
	pthread_mutex_unlock(&lock);
	return n;
}
