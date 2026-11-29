/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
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
	bool in_fresh;

	/* Newest depth map for the render thread. */
	pthread_mutex_t out_mutex;
	uint16_t *out_depth;
	float out_focus;
	uint64_t out_seq;

	volatile long smoothing_milli;
	volatile long focus_mode;
	volatile long ms_x100;
};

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
	pthread_mutex_lock(&w->out_mutex);
	w->out_depth = bzalloc(pixels * sizeof(uint16_t));
	pthread_mutex_unlock(&w->out_mutex);

	uint8_t *frame = bmalloc(pixels * 4);
	float *disparity = bmalloc(pixels * sizeof(float));
	struct pb_depth_post post;
	pb_depth_post_init(&post, mw, mh);

	os_atomic_set_long(&w->state, PB_DEPTH_READY);
	blog(LOG_INFO, "[depth-blur] Depth model loaded (%ux%u)", mw, mh);

	float avg_ms = 0.0f;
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
		if (fresh)
			memcpy(frame, w->in_frame, pixels * 4);
		w->in_fresh = false;
		pthread_mutex_unlock(&w->in_mutex);
		if (!fresh)
			continue;
		last_start = start;

		if (!pb_depth_model_run(model, frame, mw * 4, disparity))
			continue;

		const float ms = (float)(os_gettime_ns() - start) / 1e6f;
		avg_ms = avg_ms > 0.0f ? avg_ms + (ms - avg_ms) * 0.1f : ms;
		os_atomic_set_long(&w->ms_x100, (long)(avg_ms * 100.0f));

		const float smoothing = (float)os_atomic_load_long(&w->smoothing_milli) / 1000.0f;
		const enum pb_focus_mode mode = (enum pb_focus_mode)os_atomic_load_long(&w->focus_mode);
		const float focus = pb_depth_post_process(&post, disparity, smoothing, mode);

		pthread_mutex_lock(&w->out_mutex);
		for (size_t i = 0; i < pixels; i++)
			w->out_depth[i] = (uint16_t)(post.depth[i] * 65535.0f + 0.5f);
		w->out_focus = focus;
		w->out_seq++;
		pthread_mutex_unlock(&w->out_mutex);
	}

	pb_depth_post_free(&post);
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
	w->smoothing_milli = 600;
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
	bfree(w->in_frame);
	bfree(w->out_depth);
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

void pb_depth_worker_set_params(struct pb_depth_worker *w, float smoothing, enum pb_focus_mode mode)
{
	os_atomic_set_long(&w->smoothing_milli, (long)(smoothing * 1000.0f));
	os_atomic_set_long(&w->focus_mode, (long)mode);
}

void pb_depth_worker_submit(struct pb_depth_worker *w, const uint8_t *bgra, uint32_t linesize)
{
	pthread_mutex_lock(&w->in_mutex);
	if (w->in_frame) {
		for (uint32_t y = 0; y < w->height; y++)
			memcpy(w->in_frame + (size_t)y * w->width * 4, bgra + (size_t)y * linesize,
			       (size_t)w->width * 4);
		w->in_fresh = true;
	}
	pthread_mutex_unlock(&w->in_mutex);
	os_sem_post(w->wake);
}

bool pb_depth_worker_fetch(struct pb_depth_worker *w, uint64_t *seq, uint16_t *depth, float *focus)
{
	bool got = false;
	pthread_mutex_lock(&w->out_mutex);
	if (w->out_depth && w->out_seq > *seq) {
		memcpy(depth, w->out_depth, (size_t)w->width * w->height * sizeof(uint16_t));
		*focus = w->out_focus;
		*seq = w->out_seq;
		got = true;
	}
	pthread_mutex_unlock(&w->out_mutex);
	return got;
}

float pb_depth_worker_ms(struct pb_depth_worker *w)
{
	return (float)os_atomic_load_long(&w->ms_x100) / 100.0f;
}
