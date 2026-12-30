// SPDX-License-Identifier: GPL-2.0-or-later
#include <alsa/asoundlib.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#include "audio.h"

#define RATE	48000
#define LEVEL	2160		/* frames kept waiting: 45 ms */

static snd_pcm_t *pcm;
static int channels, playing, gaps;
static snd_pcm_uframes_t size = 8192;	/* of the buffer; as asked, then as given */
static int retry;			/* writes until the next try to open */
static double step = 44100. / RATE;	/* input frames an output frame */
static double fill = LEVEL;		/* smoothed */
static float at;			/* between hist[1] and hist[2] */
static float hist[4][2];
static float now_level;
static _Atomic float want_level;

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
			gaps += playing;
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
	if (!pcm)
		open_pcm();
}

void audio_rate(double in_hz)
{
	step = in_hz / RATE;
}

void audio_write(const int16_t *lr, int frames)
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
				float a = hist[0][c], b = hist[1][c], d = hist[2][c], e = hist[3][c];

				/* Hermite, through b and d */
				v[c] = b + .5f * at * (d - a + at * (2 * a - 5 * b + 4 * d - e +
					at * (3 * (b - d) + e - a)));
				v[c] = fmaxf(-32767, fminf(32767, v[c] * now_level));
			}
			now_level += fmaxf(-.002f, fminf(.002f, up - now_level));
			if (channels == 1) {
				out[n++] = lrintf((v[0] + v[1]) / 2);
			} else {
				out[n++] = lrintf(v[0]);
				out[n++] = lrintf(v[1]);
			}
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

int audio_hungry(void)
{
	snd_pcm_sframes_t room;

	if (!pcm || !playing)
		return 1;
	room = snd_pcm_avail(pcm);
	return room < 0 || (long)size - room < LEVEL;
}

void audio_pause(void)
{
	int16_t tail[480 * 2];

	if (!pcm || !playing)
		return;
	/* from the last value down to nothing, so that it does not click */
	for (int i = 0; i < 480 * channels; i++) {
		float v = channels == 1 ? (hist[3][0] + hist[3][1]) / 2 : hist[3][i & 1];

		tail[i] = v * now_level * (1 - (float)(i / channels) / 480);
	}
	push(tail, 480);
	if (pcm)
		snd_pcm_drain(pcm);	/* does not wait, as it was opened */
	memset(hist, 0, sizeof(hist));
	now_level = 0;
	playing = 0;
}

void audio_level(float level)
{
	atomic_store_explicit(&want_level, level, memory_order_relaxed);
}

int audio_gaps(void)
{
	int n = gaps;

	gaps = 0;
	return n;
}
