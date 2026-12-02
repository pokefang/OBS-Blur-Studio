/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#include "depth-worker.h"

#include <obs-module.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/threading.h>

#include <string.h>

/* At most this many depth maps per second, so the model does not take more
 * of the Neural Engine (and power) than a live blur needs. */
#define MAX_RATE_NS (1000000000ULL / 30ULL)

/* A streaming model starts a new sequence after a pause this long (the
 * source was hidden, say), so an old scene does not linger in its memory. */
#define STREAM_RESET_NS 2000000000ULL

/* One filter's view of the shared depth. `post` and `out` belong to the
 * worker thread; the render thread only flips the flags and reads `out`
 * under out_mutex. */
struct consumer {
	bool used;    /* taken by a filter */
	bool primed;  /* worker has set up post and out */
	bool removed; /* filter left; worker frees post on its next pass */
	float smoothing;
	enum pb_focus_mode mode;
	struct pb_depth_post post;
	uint64_t post_time; /* frame time of the last map through `post` */
	uint16_t *out;
	float out_focus;
	uint64_t out_seq;
	uint64_t out_time; /* video frame time of the frame `out` was made from */
};

struct pb_depth_worker {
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

	/* Consumers and their newest depth maps. */
	pthread_mutex_t out_mutex;
	struct consumer consumers[PB_DEPTH_MAX_CONSUMERS];

	volatile long ms_x100;
	volatile long start_age_x100; /* frame age when the model starts on it */
};

static void free_consumer(struct consumer *c)
{
	if (c->primed)
		pb_depth_post_free(&c->post);
	bfree(c->out);
	memset(c, 0, sizeof(*c));
}

/* Runs each consumer's post processing on one model result. The slow part
 * (percentiles, smoothing) runs without the lock, on state only this thread
 * touches. */
static void post_consumers(struct pb_depth_worker *w, const float *disparity, uint32_t mw, uint32_t mh,
			   uint64_t frame_time)
{
	const size_t pixels = (size_t)mw * mh;
	bool active[PB_DEPTH_MAX_CONSUMERS] = {0};
	float smoothing[PB_DEPTH_MAX_CONSUMERS];
	enum pb_focus_mode mode[PB_DEPTH_MAX_CONSUMERS];

	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_DEPTH_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		if (c->removed)
			free_consumer(c);
		if (!c->used)
			continue;
		if (!c->primed) {
			pb_depth_post_init(&c->post, mw, mh);
			c->out = bzalloc(pixels * sizeof(uint16_t));
			c->primed = true;
		}
		active[i] = true;
		smoothing[i] = c->smoothing;
		mode[i] = c->mode;
	}
	pthread_mutex_unlock(&w->out_mutex);

	float focus[PB_DEPTH_MAX_CONSUMERS];
	for (int i = 0; i < PB_DEPTH_MAX_CONSUMERS; i++) {
		if (!active[i])
			continue;
		struct consumer *c = &w->consumers[i];
		const float seconds = c->post_time && frame_time > c->post_time
					      ? (float)(frame_time - c->post_time) / 1e9f
					      : 1.0f / 30.0f;
		c->post_time = frame_time;
		focus[i] = pb_depth_post_process(&c->post, disparity, smoothing[i], mode[i], seconds);
	}

	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_DEPTH_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		if (!active[i] || c->removed)
			continue;
		for (size_t p = 0; p < pixels; p++)
			c->out[p] = (uint16_t)(c->post.depth[p] * 65535.0f + 0.5f);
		c->out_focus = focus[i];
		c->out_time = frame_time;
		c->out_seq++;
	}
	pthread_mutex_unlock(&w->out_mutex);
}

static void *worker_thread(void *data)
{
	struct pb_depth_worker *w = data;
	os_set_thread_name("power-blur: depth");

	char err[512] = {0};
	struct pb_depth_model *model =
		w->model_path ? pb_depth_model_create(w->model_path, w->units, err, sizeof(err)) : NULL;
	if (!model) {
		blog(LOG_WARNING, "[depth-blur] Could not load the depth model %s: %s",
		     w->model_path ? w->model_path : "(not installed)", w->model_path ? err : "run tools/fetch-depth-model.sh and rebuild");
		os_atomic_set_long(&w->state, PB_DEPTH_FAILED);
		return NULL;
	}

	uint32_t mw, mh;
	pb_depth_model_size(model, &mw, &mh);
	const size_t pixels = (size_t)mw * mh;

	pthread_mutex_lock(&w->in_mutex);
	w->width = mw;
	w->height = mh;
	w->in_frame = bzalloc(pixels * 4);
	pthread_mutex_unlock(&w->in_mutex);

	uint8_t *frame = bmalloc(pixels * 4);
	float *disparity = bmalloc(pixels * sizeof(float));

	os_atomic_set_long(&w->state, PB_DEPTH_READY);
	const char *name = strrchr(w->model_path, '/');
	const char *units = "automatic";
	if (w->units == PB_COMPUTE_GPU)
		units = "GPU";
	else if (w->units == PB_COMPUTE_NEURAL_ENGINE)
		units = "Neural Engine";
	blog(LOG_INFO, "[depth-blur] Depth model %s loaded (%ux%u, %s)", name ? name + 1 : w->model_path, mw, mh, units);
	const bool streaming = pb_depth_model_is_streaming(model);

	float avg_ms = 0.0f, avg_age = -1.0f;
	uint64_t last_start = 0;

	while (!w->stop) {
		os_sem_wait(w->wake);
		if (w->stop)
			break;

		/* Wait out the rate limit first, then take the newest frame. */
		uint64_t start = os_gettime_ns();
		if (last_start && start - last_start < MAX_RATE_NS) {
			os_sleepto_ns(last_start + MAX_RATE_NS);
			start = os_gettime_ns();
		}

		pthread_mutex_lock(&w->in_mutex);
		const bool fresh = w->in_fresh;
		const uint64_t frame_time = w->in_time;
		if (fresh)
			memcpy(frame, w->in_frame, pixels * 4);
		w->in_fresh = false;
		pthread_mutex_unlock(&w->in_mutex);
		if (!fresh)
			continue;
		if (streaming && last_start && start - last_start > STREAM_RESET_NS)
			pb_depth_model_reset(model);
		last_start = start;
		if (frame_time && start > frame_time) {
			const float age = (float)(start - frame_time) / 1e6f;
			avg_age = avg_age >= 0.0f ? avg_age + (age - avg_age) * 0.1f : age;
			os_atomic_set_long(&w->start_age_x100, (long)(avg_age * 100.0f));
		}

		if (!pb_depth_model_run(model, frame, mw * 4, disparity))
			continue;

		const float ms = (float)(os_gettime_ns() - start) / 1e6f;
		avg_ms = avg_ms > 0.0f ? avg_ms + (ms - avg_ms) * 0.1f : ms;
		os_atomic_set_long(&w->ms_x100, (long)(avg_ms * 100.0f));

		post_consumers(w, disparity, mw, mh, frame_time);
	}

	bfree(frame);
	bfree(disparity);
	pb_depth_model_destroy(model);
	return NULL;
}

struct pb_depth_worker *pb_depth_worker_create(const char *model_path, enum pb_compute_units units)
{
	struct pb_depth_worker *w = bzalloc(sizeof(*w));
	w->model_path = model_path ? bstrdup(model_path) : NULL;
	w->units = units;
	pthread_mutex_init(&w->in_mutex, NULL);
	pthread_mutex_init(&w->out_mutex, NULL);
	os_sem_init(&w->wake, 0);

	if (pthread_create(&w->thread, NULL, worker_thread, w) == 0)
		w->thread_started = true;
	else
		w->state = PB_DEPTH_FAILED;
	return w;
}

void pb_depth_worker_destroy(struct pb_depth_worker *w)
{
	if (!w)
		return;
	if (w->thread_started) {
		w->stop = true;
		os_sem_post(w->wake);
		pthread_join(w->thread, NULL);
	}
	os_sem_destroy(w->wake);
	pthread_mutex_destroy(&w->in_mutex);
	pthread_mutex_destroy(&w->out_mutex);
	for (int i = 0; i < PB_DEPTH_MAX_CONSUMERS; i++)
		free_consumer(&w->consumers[i]);
	bfree(w->in_frame);
	bfree(w->model_path);
	bfree(w);
}

enum pb_depth_state pb_depth_worker_state(struct pb_depth_worker *w)
{
	return (enum pb_depth_state)os_atomic_load_long(&w->state);
}

void pb_depth_worker_size(struct pb_depth_worker *w, uint32_t *width, uint32_t *height)
{
	pthread_mutex_lock(&w->in_mutex);
	*width = w->width;
	*height = w->height;
	pthread_mutex_unlock(&w->in_mutex);
}

int pb_depth_worker_add_consumer(struct pb_depth_worker *w)
{
	int id = -1;
	pthread_mutex_lock(&w->out_mutex);
	for (int i = 0; i < PB_DEPTH_MAX_CONSUMERS; i++) {
		struct consumer *c = &w->consumers[i];
		/* A slot the worker has not freed yet is still busy. */
		if (!c->used && !c->removed) {
			c->used = true;
			c->smoothing = 0.6f;
			c->mode = PB_FOCUS_MANUAL;
			id = i;
			break;
		}
	}
	pthread_mutex_unlock(&w->out_mutex);
	return id;
}

void pb_depth_worker_remove_consumer(struct pb_depth_worker *w, int id)
{
	if (id < 0 || id >= PB_DEPTH_MAX_CONSUMERS)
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

void pb_depth_worker_set_params(struct pb_depth_worker *w, int id, float smoothing, enum pb_focus_mode mode)
{
	if (id < 0 || id >= PB_DEPTH_MAX_CONSUMERS)
		return;
	pthread_mutex_lock(&w->out_mutex);
	w->consumers[id].smoothing = smoothing;
	w->consumers[id].mode = mode;
	pthread_mutex_unlock(&w->out_mutex);
}

bool pb_depth_worker_claim_frame(struct pb_depth_worker *w, uint64_t frame_time)
{
	pthread_mutex_lock(&w->in_mutex);
	const bool first = w->claimed_frame != frame_time;
	w->claimed_frame = frame_time;
	pthread_mutex_unlock(&w->in_mutex);
	return first;
}

void pb_depth_worker_submit(struct pb_depth_worker *w, const uint8_t *bgra, uint32_t linesize, uint64_t frame_time)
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

bool pb_depth_worker_fetch(struct pb_depth_worker *w, int id, uint64_t *seq, uint16_t *depth, float *focus,
			   uint64_t *frame_time)
{
	if (id < 0 || id >= PB_DEPTH_MAX_CONSUMERS)
		return false;
	bool got = false;
	pthread_mutex_lock(&w->out_mutex);
	struct consumer *c = &w->consumers[id];
	if (c->used && c->primed && c->out_seq > *seq) {
		memcpy(depth, c->out, (size_t)c->post.width * c->post.height * sizeof(uint16_t));
		*focus = c->out_focus;
		*frame_time = c->out_time;
		*seq = c->out_seq;
		got = true;
	}
	pthread_mutex_unlock(&w->out_mutex);
	return got;
}

uint64_t pb_depth_worker_maps(struct pb_depth_worker *w, int id)
{
	if (id < 0 || id >= PB_DEPTH_MAX_CONSUMERS)
		return 0;
	pthread_mutex_lock(&w->out_mutex);
	const uint64_t maps = w->consumers[id].used ? w->consumers[id].out_seq : 0;
	pthread_mutex_unlock(&w->out_mutex);
	return maps;
}

float pb_depth_worker_ms(struct pb_depth_worker *w)
{
	return (float)os_atomic_load_long(&w->ms_x100) / 100.0f;
}

float pb_depth_worker_start_age_ms(struct pb_depth_worker *w)
{
	return (float)os_atomic_load_long(&w->start_age_x100) / 100.0f;
}
