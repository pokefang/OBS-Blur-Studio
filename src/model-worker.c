/*
 * OBS Fang Effects
 * Copyright (C) 2026 Design Buff LLC
 * https://github.com/pokefang/OBS-Fang-Effects
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version, with the additional terms under its section 7 in the
 * file ADDITIONAL-TERMS (keep this notice and the attribution, and give a
 * modified version a different name).
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See COPYING for the full license.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "model-worker.h"
#include "person-track.h"

#include <obs-module.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/threading.h>

#include <math.h>
#include <string.h>

/* There is no rate limit: the model gets at most one frame per video frame
 * anyway, and a limit of exactly one frame period locks in whatever delay
 * it once added, so a 5 ms model would show its matte one frame late at
 * random. */

/* The model starts a new sequence after a pause this long (the
 * source was hidden, say), so an old scene does not linger in its memory. */
#define STREAM_RESET_NS 2000000000ULL

/* It also starts a new sequence on a scene cut: when the mean
 * change of a small grey thumbnail from one model frame to the next is over
 * CUT_LEVEL (0..1). A person moving, even quickly, stays well under it. */
#define THUMB_W 32
#define THUMB_H 18
#define CUT_LEVEL 0.10f

/* The person tracker runs at most this often. */
#define TRACK_RATE_NS (1000000000ULL / 30ULL)

/* One filter's view of the shared matte. `lk`, `alpha` and `out` belong to
 * the worker thread; the render thread only flips the flags and reads `out`
 * under out_mutex. */
struct consumer {
	bool used;    /* taken by a filter */
	bool primed;  /* worker has set up lk, alpha and out */
	bool removed; /* filter left; worker frees it on its next pass */
	uint64_t post_time; /* frame time of the last matte through `lk` */
	uint16_t *out;
	uint64_t out_seq;
	uint64_t out_time; /* video frame time of the frame `out` was made from */

	struct pb_lock_params lock;
	bool want_frame;
	struct pb_subject_lock lk;
	float *alpha;
	uint8_t *out_frame; /* the model's input frame for `out`, if wanted */
	bool out_frame_valid;
	bool out_centre_valid;
	float out_cx, out_cy;
};

struct pb_model_worker {
	pthread_t thread;
	bool thread_started;
	os_sem_t *wake;
	volatile bool stop;

	char *model_path;
	enum pb_compute_units units;
	volatile long state;
	uint32_t width, height;

	/* Newest frame from the render thread. */
	pthread_mutex_t in_mutex;
	uint8_t *in_frame;
	uint64_t in_time;
	bool in_fresh;
	uint64_t claimed_frame;

	/* Consumers and their newest mattes. */
	pthread_mutex_t out_mutex;
	struct consumer consumers[PB_MODEL_MAX_CONSUMERS];

	volatile long ms_x100;
	volatile long start_age_x100; /* frame age when the model starts on it */

	/* Person tracker. The worker hands it each frame it
	 * runs the model on; it keeps the newest result. */
	pthread_t track_thread;
	bool track_started;
	os_sem_t *track_wake;
	pthread_mutex_t track_mutex;
	uint8_t *track_frame;
	uint64_t track_frame_time;
	bool track_fresh;
	struct pb_track_result track_result;
	uint64_t track_time; /* frame time of track_result, 0 for none */
};

static void free_consumer(struct consumer *c)
{
	if (c->primed)
		pb_lock_free(&c->lk);
	bfree(c->alpha);
	bfree(c->out_frame);
	bfree(c->out);
	memset(c, 0, sizeof(*c));
}

/* The newest tracker result, if there is one. */
static uint64_t latest_track(struct pb_model_worker *w, struct pb_track_result *r)
{
	pthread_mutex_lock(&w->track_mutex);
	const uint64_t t = w->track_time;
	if (t)
		*r = w->track_result;
	pthread_mutex_unlock(&w->track_mutex);
	return t;
}

/* Runs each consumer's subject lock on one model result. The slow part runs
 * without the lock, on state only this thread touches. `cut` starts every
 * subject lock over. */
static void post_consumers(struct pb_model_worker *w, const float *result, const uint8_t *frame, uint32_t mw,
			   uint32_t mh, uint64_t frame_time, bool cut)
{
	const size_t pixels = (size_t)mw * mh;
	bool active[PB_MODEL_MAX_CONSUMERS] = {0};
	struct pb_lock_params lock[PB_MODEL_MAX_CONSUMERS];
	bool want_frame[PB_MODEL_MAX_CONSUMERS];

	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		if (c->removed)
			free_consumer(c);
		if (!c->used)
			continue;
		if (!c->primed) {
			c->out = bzalloc(pixels * sizeof(uint16_t));
			pb_lock_init(&c->lk, mw, mh);
			c->alpha = bmalloc(pixels * sizeof(float));
			c->primed = true;
		}
		if (c->want_frame && !c->out_frame)
			c->out_frame = bmalloc(pixels * 4);
		active[i] = true;
		lock[i] = c->lock;
		want_frame[i] = c->want_frame;
	}
	pthread_mutex_unlock(&w->out_mutex);

	struct pb_track_result track;
	const uint64_t track_time = latest_track(w, &track);

	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++) {
		if (!active[i])
			continue;
		struct consumer *c = &w->consumers[i];
		const float seconds = c->post_time && frame_time > c->post_time
					      ? (float)(frame_time - c->post_time) / 1e9f
					      : 1.0f / 30.0f;
		c->post_time = frame_time;
		if (cut)
			pb_lock_reset(&c->lk);
		memcpy(c->alpha, result, pixels * sizeof(float));
		pb_lock_process(&c->lk, c->alpha, &lock[i], track_time ? &track : NULL, track_time, frame_time,
				seconds);
	}

	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		if (!active[i] || c->removed)
			continue;
		for (size_t p = 0; p < pixels; p++) {
			const float a = c->alpha[p];
			c->out[p] = (uint16_t)((a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a)) * 65535.0f + 0.5f);
		}
		c->out_centre_valid = c->lk.centre_valid;
		c->out_cx = c->lk.cx;
		c->out_cy = c->lk.cy;
		c->out_frame_valid = want_frame[i] && c->out_frame;
		if (c->out_frame_valid)
			memcpy(c->out_frame, frame, pixels * 4);
		c->out_time = frame_time;
		c->out_seq++;
	}
	pthread_mutex_unlock(&w->out_mutex);
}

/* Whether any consumer needs the person tracker. */
static bool tracking_wanted(struct pb_model_worker *w)
{
	bool want = false;
	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++) {
		const struct consumer *c = &w->consumers[i];
		if (c->used && (c->lock.lock || c->lock.zone))
			want = true;
	}
	pthread_mutex_unlock(&w->out_mutex);
	return want;
}

static void *track_thread(void *data)
{
	struct pb_model_worker *w = data;
	os_set_thread_name("fang-effects: person tracker");

	struct pb_tracker *tracker = pb_tracker_create();
	const size_t bytes = (size_t)w->width * w->height * 4;
	uint8_t *frame = bmalloc(bytes);
	struct pb_track_result result;
	uint64_t last = 0;

	while (tracker) {
		os_sem_wait(w->track_wake);
		if (w->stop)
			break;
		uint64_t now = os_gettime_ns();
		if (last && now - last < TRACK_RATE_NS)
			os_sleepto_ns(last + TRACK_RATE_NS);
		last = os_gettime_ns();

		pthread_mutex_lock(&w->track_mutex);
		const bool fresh = w->track_fresh;
		const uint64_t frame_time = w->track_frame_time;
		if (fresh)
			memcpy(frame, w->track_frame, bytes);
		w->track_fresh = false;
		pthread_mutex_unlock(&w->track_mutex);
		if (!fresh)
			continue;

		if (!pb_tracker_run(tracker, frame, w->width, w->height, w->width * 4, &result))
			continue;
		pthread_mutex_lock(&w->track_mutex);
		w->track_result = result;
		w->track_time = frame_time ? frame_time : 1;
		pthread_mutex_unlock(&w->track_mutex);
	}

	bfree(frame);
	pb_tracker_destroy(tracker);
	return NULL;
}

/* Hands a frame to the tracker thread, which works on the newest one. */
static void track_submit(struct pb_model_worker *w, const uint8_t *frame, uint64_t frame_time)
{
	pthread_mutex_lock(&w->track_mutex);
	memcpy(w->track_frame, frame, (size_t)w->width * w->height * 4);
	w->track_frame_time = frame_time;
	w->track_fresh = true;
	pthread_mutex_unlock(&w->track_mutex);
	os_sem_post(w->track_wake);
}

/* Small grey thumbnail of a BGRA frame, for spotting scene cuts. */
static void thumbnail(const uint8_t *bgra, uint32_t w, uint32_t h, float *thumb)
{
	for (int ty = 0; ty < THUMB_H; ty++) {
		for (int tx = 0; tx < THUMB_W; tx++) {
			const uint32_t x0 = (uint32_t)tx * w / THUMB_W, x1 = (uint32_t)(tx + 1) * w / THUMB_W;
			const uint32_t y0 = (uint32_t)ty * h / THUMB_H, y1 = (uint32_t)(ty + 1) * h / THUMB_H;
			uint32_t sum = 0, count = 0;
			for (uint32_t y = y0; y < y1; y += 2)
				for (uint32_t x = x0; x < x1; x += 2) {
					const uint8_t *p = bgra + ((size_t)y * w + x) * 4;
					sum += (uint32_t)p[0] + 2u * p[1] + p[2];
					count++;
				}
			thumb[ty * THUMB_W + tx] = count ? (float)sum / (float)(count * 4u * 255u) : 0.0f;
		}
	}
}

static void *worker_thread(void *data)
{
	struct pb_model_worker *w = data;
	os_set_thread_name("fang-effects: model");

	char err[512] = {0};
	struct pb_matte_model *model =
		w->model_path ? pb_matte_model_create(w->model_path, w->units, err, sizeof(err)) : NULL;
	if (!model) {
		blog(LOG_WARNING, "[fang-effects] Could not load the model %s: %s",
		     w->model_path ? w->model_path : "(not installed)",
		     w->model_path ? err : "run its fetch script in tools/ and rebuild");
		os_atomic_set_long(&w->state, PB_MODEL_FAILED);
		return NULL;
	}

	uint32_t mw, mh;
	pb_matte_model_size(model, &mw, &mh);
	const size_t pixels = (size_t)mw * mh;

	pthread_mutex_lock(&w->in_mutex);
	w->width = mw;
	w->height = mh;
	w->in_frame = bzalloc(pixels * 4);
	pthread_mutex_unlock(&w->in_mutex);

	uint8_t *frame = bmalloc(pixels * 4);
	float *alpha = bmalloc(pixels * sizeof(float));

	w->track_frame = bzalloc(pixels * 4);
	if (pthread_create(&w->track_thread, NULL, track_thread, w) == 0)
		w->track_started = true;
	float thumb[2][THUMB_W * THUMB_H];
	int thumb_cur = 0;
	bool have_thumb = false;

	os_atomic_set_long(&w->state, PB_MODEL_READY);
	const char *name = strrchr(w->model_path, '/');
	const char *units = "automatic";
	if (w->units == PB_COMPUTE_GPU)
		units = "GPU";
	else if (w->units == PB_COMPUTE_NEURAL_ENGINE)
		units = "Neural Engine";
	blog(LOG_INFO, "[fang-effects] Model %s loaded (%ux%u, %s)", name ? name + 1 : w->model_path, mw, mh, units);

	float avg_ms = 0.0f, avg_age = -1.0f;
	uint64_t last_start = 0;

	while (!w->stop) {
		os_sem_wait(w->wake);
		if (w->stop)
			break;

		/* Take the newest frame and start at once. */
		const uint64_t start = os_gettime_ns();

		pthread_mutex_lock(&w->in_mutex);
		const bool fresh = w->in_fresh;
		const uint64_t frame_time = w->in_time;
		if (fresh)
			memcpy(frame, w->in_frame, pixels * 4);
		w->in_fresh = false;
		pthread_mutex_unlock(&w->in_mutex);
		if (!fresh)
			continue;
		bool cut = false;
		if (last_start && start - last_start > STREAM_RESET_NS) {
			pb_matte_model_reset(model);
			cut = true;
		}
		/* A scene cut starts a new matte sequence, so the old scene does
		 * not linger in the model's memory. */
		thumb_cur ^= 1;
		thumbnail(frame, mw, mh, thumb[thumb_cur]);
		if (have_thumb && !cut) {
			float diff = 0.0f;
			for (int i = 0; i < THUMB_W * THUMB_H; i++)
				diff += fabsf(thumb[thumb_cur][i] - thumb[thumb_cur ^ 1][i]);
			if (diff / (THUMB_W * THUMB_H) > CUT_LEVEL) {
				pb_matte_model_reset(model);
				cut = true;
				blog(LOG_DEBUG, "[fang-effects] Scene cut (change %.3f): new matte sequence",
				     diff / (THUMB_W * THUMB_H));
			}
		}
		have_thumb = true;
		if (tracking_wanted(w))
			track_submit(w, frame, frame_time);
		last_start = start;
		if (frame_time && start > frame_time) {
			const float age = (float)(start - frame_time) / 1e6f;
			avg_age = avg_age >= 0.0f ? avg_age + (age - avg_age) * 0.1f : age;
			os_atomic_set_long(&w->start_age_x100, (long)(avg_age * 100.0f));
		}

		if (!pb_matte_model_run(model, frame, mw * 4, alpha))
			continue;

		const float ms = (float)(os_gettime_ns() - start) / 1e6f;
		avg_ms = avg_ms > 0.0f ? avg_ms + (ms - avg_ms) * 0.1f : ms;
		os_atomic_set_long(&w->ms_x100, (long)(avg_ms * 100.0f));

		post_consumers(w, alpha, frame, mw, mh, frame_time, cut);
	}

	if (w->track_started) {
		os_sem_post(w->track_wake);
		pthread_join(w->track_thread, NULL);
	}
	bfree(frame);
	bfree(alpha);
	pb_matte_model_destroy(model);
	return NULL;
}

struct pb_model_worker *pb_model_worker_create(const char *model_path, enum pb_compute_units units)
{
	struct pb_model_worker *w = bzalloc(sizeof(*w));
	w->model_path = model_path ? bstrdup(model_path) : NULL;
	w->units = units;
	pthread_mutex_init(&w->in_mutex, NULL);
	pthread_mutex_init(&w->out_mutex, NULL);
	pthread_mutex_init(&w->track_mutex, NULL);
	os_sem_init(&w->wake, 0);
	os_sem_init(&w->track_wake, 0);

	if (pthread_create(&w->thread, NULL, worker_thread, w) == 0)
		w->thread_started = true;
	else
		w->state = PB_MODEL_FAILED;
	return w;
}

void pb_model_worker_destroy(struct pb_model_worker *w)
{
	if (!w)
		return;
	if (w->thread_started) {
		w->stop = true;
		os_sem_post(w->wake);
		pthread_join(w->thread, NULL);
	}
	os_sem_destroy(w->wake);
	os_sem_destroy(w->track_wake);
	pthread_mutex_destroy(&w->in_mutex);
	pthread_mutex_destroy(&w->out_mutex);
	pthread_mutex_destroy(&w->track_mutex);
	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++)
		free_consumer(&w->consumers[i]);
	bfree(w->in_frame);
	bfree(w->track_frame);
	bfree(w->model_path);
	bfree(w);
}

enum pb_model_state pb_model_worker_state(struct pb_model_worker *w)
{
	return (enum pb_model_state)os_atomic_load_long(&w->state);
}

void pb_model_worker_size(struct pb_model_worker *w, uint32_t *width, uint32_t *height)
{
	pthread_mutex_lock(&w->in_mutex);
	*width = w->width;
	*height = w->height;
	pthread_mutex_unlock(&w->in_mutex);
}

int pb_model_worker_add_consumer(struct pb_model_worker *w)
{
	int id = -1;
	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_MODEL_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		/* A slot the worker has not freed yet is still busy. */
		if (!c->used && !c->removed) {
			c->used = true;
			id = i;
			break;
		}
	}
	pthread_mutex_unlock(&w->out_mutex);
	return id;
}

void pb_model_worker_remove_consumer(struct pb_model_worker *w, int id)
{
	if (id < 0 || id >= PB_MODEL_MAX_CONSUMERS)
		return;
	pthread_mutex_lock(&w->out_mutex);
	struct consumer *c = &w->consumers[id];
	if (c->used) {
		c->used = false;
		if (c->primed)
			c->removed = true;
	}
	pthread_mutex_unlock(&w->out_mutex);
}

void pb_model_worker_set_matte(struct pb_model_worker *w, int id, const struct pb_lock_params *lock, bool want_frame)
{
	if (id < 0 || id >= PB_MODEL_MAX_CONSUMERS)
		return;
	pthread_mutex_lock(&w->out_mutex);
	w->consumers[id].lock = *lock;
	w->consumers[id].want_frame = want_frame;
	pthread_mutex_unlock(&w->out_mutex);
}

bool pb_model_worker_claim_frame(struct pb_model_worker *w, uint64_t frame_time)
{
	pthread_mutex_lock(&w->in_mutex);
	const bool first = w->claimed_frame != frame_time;
	w->claimed_frame = frame_time;
	pthread_mutex_unlock(&w->in_mutex);
	return first;
}

void pb_model_worker_submit(struct pb_model_worker *w, const uint8_t *bgra, uint32_t linesize, uint64_t frame_time)
{
	pthread_mutex_lock(&w->in_mutex);
	if (w->in_frame) {
		for (uint32_t y = 0; y < w->height; y++)
			memcpy(w->in_frame + (size_t)y * w->width * 4, bgra + (size_t)y * linesize,
			       (size_t)w->width * 4);
		w->in_time = frame_time;
		w->in_fresh = true;
	}
	pthread_mutex_unlock(&w->in_mutex);
	os_sem_post(w->wake);
}

bool pb_model_worker_fetch(struct pb_model_worker *w, int id, uint64_t *seq, uint16_t *matte, uint64_t *frame_time,
			   struct pb_model_extra *extra)
{
	if (id < 0 || id >= PB_MODEL_MAX_CONSUMERS)
		return false;
	bool got = false;
	pthread_mutex_lock(&w->out_mutex);
	struct consumer *c = &w->consumers[id];
	if (c->used && c->primed && c->out_seq > *seq) {
		/* The size is set before the state is ready, and never changes. */
		const size_t pixels = (size_t)w->width * w->height;
		memcpy(matte, c->out, pixels * sizeof(uint16_t));
		*frame_time = c->out_time;
		*seq = c->out_seq;
		if (extra) {
			extra->got_frame = extra->frame && c->out_frame_valid;
			if (extra->got_frame)
				memcpy(extra->frame, c->out_frame, pixels * 4);
			extra->centre_valid = c->out_centre_valid;
			extra->cx = c->out_cx;
			extra->cy = c->out_cy;
		}
		got = true;
	}
	pthread_mutex_unlock(&w->out_mutex);
	return got;
}

uint64_t pb_model_worker_maps(struct pb_model_worker *w, int id)
{
	if (id < 0 || id >= PB_MODEL_MAX_CONSUMERS)
		return 0;
	pthread_mutex_lock(&w->out_mutex);
	const uint64_t maps = w->consumers[id].used ? w->consumers[id].out_seq : 0;
	pthread_mutex_unlock(&w->out_mutex);
	return maps;
}

float pb_model_worker_ms(struct pb_model_worker *w)
{
	return (float)os_atomic_load_long(&w->ms_x100) / 100.0f;
}

float pb_model_worker_start_age_ms(struct pb_model_worker *w)
{
	return (float)os_atomic_load_long(&w->start_age_x100) / 100.0f;
}
