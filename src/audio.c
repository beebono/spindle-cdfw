// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include "audio.h"
#include "imu.h"
#include "music.h"

#define RATE	48000
#define LEVEL	2160		/* frames kept waiting: 45 ms */

static pthread_mutex_t lock;		/* for all of this */
static snd_pcm_t *pcm;
static int phones;			/* what is open is a USB card */
static int unplugged;
static int channels, playing, gaps, music_gaps;
static int in_game;			/* it does the writing */
static int drowsy, resting;
static snd_pcm_uframes_t size = 8192;	/* of the buffer; as asked, then as given */
static snd_pcm_t *old;			/* to be closed */
static double step = 44100. / RATE;	/* input frames an output frame */
static double fill = LEVEL;		/* smoothed */
static float at;			/* between hist[1] and hist[2] */
static float hist[4][2];
static float now_level;
static float want_level;

/* the music */
static struct {
	float hist[4][2], at;
	int16_t in[256][2];
	int n, next;
	float fade, to, slew;		/* 0..1 */
	float level, want_level;
} music = { .slew = .001f };

/* The USB sound card that can play, or -1. */
static int usb_card(void)
{
	for (int i = 0; i < 8; i++) {
		char id[40], play[40];

		snprintf(id, sizeof(id), "/proc/asound/card%d/usbid", i);
		snprintf(play, sizeof(play), "/dev/snd/pcmC%dD0p", i);
		if (!access(id, F_OK) && !access(play, F_OK))
			return i;
	}
	return -1;
}

/* Its own volume all the way up, as ours does the rest. */
static void open_up(int card)
{
	snd_mixer_t *m;
	char name[16];

	snprintf(name, sizeof(name), "hw:%d", card);
	if (snd_mixer_open(&m, 0))
		return;
	if (!snd_mixer_attach(m, name) && !snd_mixer_selem_register(m, NULL, NULL) &&
	    !snd_mixer_load(m))
		for (snd_mixer_elem_t *e = snd_mixer_first_elem(m); e; e = snd_mixer_elem_next(e)) {
			const char *what = snd_mixer_selem_get_name(e);
			long least, most;

			if (strcasestr(what, "mic"))	/* not one's own voice */
				continue;
			if (snd_mixer_selem_has_playback_switch(e))
				snd_mixer_selem_set_playback_switch_all(e, 1);
			if (!snd_mixer_selem_has_playback_volume(e))
				continue;
			if (snd_mixer_selem_set_playback_dB_all(e, 0, 0) &&
			    !snd_mixer_selem_get_playback_volume_range(e, &least, &most))
				snd_mixer_selem_set_playback_volume_all(e, most);
			fprintf(stderr, "sound: the headphones' own volume, %s, is up\n", what);
		}
	snd_mixer_close(m);
}

/* The headphones on CARD, or else the speaker, which takes one channel. That can take a
 * quarter of a second, so it is done without the lock, by one thread at a time. */
static void open_pcm(int card)
{
	const int64_t began = now_us();
	char usb[24];
	const struct { const char *name; int ch; } dev[] = { { usb, 2 }, { "hw:0,0", 1 } };

	snprintf(usb, sizeof(usb), "plughw:%d,0", card);
	for (int i = card < 0; i < 2; i++) {
		snd_pcm_t *p;
		snd_pcm_hw_params_t *hw;
		snd_pcm_sw_params_t *sw;
		snd_pcm_uframes_t period = 480, room = 8192;
		unsigned int rate = RATE;

		if (snd_pcm_open(&p, dev[i].name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK))
			continue;
		snd_pcm_hw_params_alloca(&hw);
		snd_pcm_sw_params_alloca(&sw);
		if (snd_pcm_hw_params_any(p, hw) < 0 ||
		    snd_pcm_hw_params_set_access(p, hw, SND_PCM_ACCESS_RW_INTERLEAVED) ||
		    snd_pcm_hw_params_set_format(p, hw, SND_PCM_FORMAT_S16_LE) ||
		    snd_pcm_hw_params_set_channels(p, hw, dev[i].ch) ||
		    snd_pcm_hw_params_set_rate_near(p, hw, &rate, NULL) || rate != RATE ||
		    snd_pcm_hw_params_set_period_size_near(p, hw, &period, NULL) ||
		    snd_pcm_hw_params_set_buffer_size_near(p, hw, &room) ||
		    snd_pcm_hw_params(p, hw) ||
		    snd_pcm_sw_params_current(p, sw) ||
		    snd_pcm_sw_params_set_start_threshold(p, sw, LEVEL) ||
		    snd_pcm_sw_params(p, sw)) {
			fprintf(stderr, "sound: %s does not take our format\n", dev[i].name);
			snd_pcm_close(p);
			continue;
		}
		if (!i)
			open_up(card);
		pthread_mutex_lock(&lock);
		if (resting) {
			pthread_mutex_unlock(&lock);
			snd_pcm_close(p);
			return;
		}
		pcm = p;
		size = room;
		channels = dev[i].ch;
		phones = !i;
		playing = 0;
		want_level = now_level = music.want_level = music.level = 0;
		pthread_mutex_unlock(&lock);
		fprintf(stderr, "sound: %s, %lu frames of room, %lu a period; took %.0f ms\n",
			dev[i].name, room, period, (now_us() - began) / 1e3);
		return;
	}
}

/* With the lock held. It is closed by watch(), as that takes a while too. */
static void shut(void)
{
	old = pcm;
	pcm = NULL;
	playing = 0;
	if (phones) {
		/* what was for the ears only does not go on out loud */
		music.to = music.fade = 0;
		unplugged = 1;
	}
	phones = 0;
}

/* Goes over to headphones that come, and back when they go. */
static void *watch(void *arg)
{
	int refused = -1;		/* one that would not open: not again and again */

	(void)arg;
	for (;;) {
		int card = usb_card(), missing;
		snd_pcm_t *done;

		if (card < 0)
			refused = -1;
		pthread_mutex_lock(&lock);
		if (pcm && phones != (card >= 0) && card != refused) {
			fprintf(stderr, "sound: headphones %s\n", card >= 0 ? "plugged in" : "gone");
			shut();
		}
		done = old;
		old = NULL;
		missing = !pcm && !resting;
		pthread_mutex_unlock(&lock);
		if (done) {
			snd_pcm_drop(done);
			snd_pcm_close(done);
		}
		if (missing) {
			open_pcm(card);
			if (card >= 0 && !audio_phones())
				refused = card;
		}
		usleep(300000);
	}
	return NULL;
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
			shut();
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

/* Before main(): several threads use it from the start. */
static void __attribute__((constructor)) make_lock(void)
{
	pthread_mutexattr_t a;

	pthread_mutexattr_init(&a);
	pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&lock, &a);
}

void audio_open(void)
{
	pthread_t th;

	open_pcm(usb_card());
	pthread_create(&th, NULL, watch, NULL);
}

void audio_rate(double in_hz)
{
	step = in_hz / RATE;
}

static void write_game(const int16_t *lr, int frames)
{
	int16_t out[4096];
	float up;
	snd_pcm_sframes_t room;
	double speed;
	int n = 0;

	if (!pcm)
		return;
	if (!in_game) {
		in_game = 1;
		gaps = 0;
		fill = LEVEL;
	}
	up = want_level;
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
	static int64_t last;
	int r = 1;

	pthread_mutex_lock(&lock);
	if (!pcm) {			/* between two: by the clock, 50 a second */
		r = now_us() - last >= 20000;
		if (r)
			last = now_us();
	} else if (playing) {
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

void audio_rest(int on)
{
	snd_pcm_t *was = NULL;

	pthread_mutex_lock(&lock);
	resting = on;
	if (on) {
		was = pcm;
		pcm = NULL;
		playing = in_game = phones = 0;
	}
	pthread_mutex_unlock(&lock);
	if (was) {
		snd_pcm_drop(was);
		snd_pcm_close(was);
	}
}

void audio_drowsy(int on)
{
	pthread_mutex_lock(&lock);
	drowsy = on;
	pthread_mutex_unlock(&lock);
}

int audio_feed(void)
{
	static int16_t out[8192 * 2];
	snd_pcm_sframes_t room;
	int on, n = 0, again = 5;

	pthread_mutex_lock(&lock);
	on = musical();
	if (in_game || (!on && !playing)) {
		pthread_mutex_unlock(&lock);
		return on ? again : 0;
	}
	if (!on) {
		finish();
	} else if (pcm) {
		if (!playing)
			begin();
		room = pcm ? snd_pcm_avail(pcm) : 0;
		if (room < 0)		/* it ran dry: push() sees to that */
			room = size;
		/* all but a little: the level only matters to a game's timing */
		for (long k = (drowsy ? (long)(size < 8192 ? size : 8192) - 480 : LEVEL) -
			      ((long)size - room); pcm && k > 0; k--) {
			float v[2] = { 0, 0 };

			add_music(v);
			n += put(out + n, v);
		}
		if (n)
			push(out, n / channels);
		if (drowsy)
			again = 110;
	}
	pthread_mutex_unlock(&lock);
	return again;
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

void audio_music_level(float level, int for_phones)
{
	pthread_mutex_lock(&lock);
	if (for_phones == phones)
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

void audio_level(float level, int for_phones)
{
	pthread_mutex_lock(&lock);
	if (for_phones == phones)
		want_level = level;
	pthread_mutex_unlock(&lock);
}

int audio_phones(void)
{
	int r;

	pthread_mutex_lock(&lock);
	r = phones;
	pthread_mutex_unlock(&lock);
	return r;
}

int audio_unplugged(void)
{
	int r;

	pthread_mutex_lock(&lock);
	r = unplugged;
	unplugged = 0;
	pthread_mutex_unlock(&lock);
	return r;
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
