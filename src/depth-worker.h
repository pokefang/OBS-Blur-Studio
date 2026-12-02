/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

/*
 * Runs the depth model on its own thread so the OBS render thread never
 * waits for it. The render thread hands over the newest small frame and
 * picks up the newest finished depth map; frames that arrive while the model
 * is busy replace each other, so the worker always works on the latest one.
 *
 * Several filters on one source share a worker (depth-share.c), so the model
 * runs once per frame. Each filter is a consumer with its own smoothing,
 * auto focus and output, worked out from the same model run.
 *
 * A matte model (the person model) works the same way, but each consumer
 * gets the matte through its own subject lock (subject-lock.h) instead of
 * depth smoothing. The worker then also runs the person tracker
 * (person-track.h) on a thread of its own, in parallel with the model, and
 * starts a new matte sequence on a scene cut or after a pause.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "depth-model.h"
#include "depth-post.h"
#include "subject-lock.h"

#ifdef __cplusplus
extern "C" {
#endif

enum pb_depth_state {
	PB_DEPTH_LOADING = 0,
	PB_DEPTH_READY = 1,
	PB_DEPTH_FAILED = 2,
};

struct pb_depth_worker;

/* Starts the thread, which loads the model from `model_path` (may be NULL
 * when the model is missing, which fails at once). */
struct pb_depth_worker *pb_depth_worker_create(const char *model_path, enum pb_compute_units units);
/* Stops the thread and waits for it. */
void pb_depth_worker_destroy(struct pb_depth_worker *w);

enum pb_depth_state pb_depth_worker_state(struct pb_depth_worker *w);
/* The model input size, once the state is ready. */
void pb_depth_worker_size(struct pb_depth_worker *w, uint32_t *width, uint32_t *height);
/* What the model makes, once the state is ready. */
enum pb_model_output pb_depth_worker_output(struct pb_depth_worker *w);

/* Most filters that can share one worker. */
#define PB_DEPTH_MAX_CONSUMERS 8

/* Adds a consumer and returns its id, or -1 when all are taken. Never waits
 * for the model. */
int pb_depth_worker_add_consumer(struct pb_depth_worker *w);
void pb_depth_worker_remove_consumer(struct pb_depth_worker *w, int id);

void pb_depth_worker_set_params(struct pb_depth_worker *w, int id, float smoothing, enum pb_focus_mode mode);
/* Matte models: the consumer's subject lock. Any model: whether it wants
 * the model's own input frame with each result (for the guided filter, and
 * to line a held back picture up with it). */
void pb_depth_worker_set_matte(struct pb_depth_worker *w, int id, const struct pb_lock_params *lock, bool want_frame);

/* True the first time it is called for a given video frame time, so only
 * one of the filters sharing the worker sends each frame. */
bool pb_depth_worker_claim_frame(struct pb_depth_worker *w, uint64_t frame_time);

/* Copies a BGRA frame of the model input size for the worker. Cheap.
 * `frame_time` is the video frame time it was taken from. */
void pb_depth_worker_submit(struct pb_depth_worker *w, const uint8_t *bgra, uint32_t linesize, uint64_t frame_time);

/* What a matte comes with. */
struct pb_depth_extra {
	/* In: room for the model's input frame (BGRA, model size), or NULL.
	 * Out: whether it was filled. */
	uint8_t *frame;
	bool got_frame;
	/* Out: where the person is, 0..1 of the frame. */
	bool centre_valid;
	float cx, cy;
};

/* If a depth map newer than `*seq` is ready for consumer `id`, copies it as
 * 16 bit (0 near, 65535 far; for a matte model 0 clear, 65535 person),
 * stores the auto focus depth (-1 for manual) and the video frame time of
 * the frame it was made from, fills `extra` if not NULL, and returns
 * true. */
bool pb_depth_worker_fetch(struct pb_depth_worker *w, int id, uint64_t *seq, uint16_t *depth, float *focus,
			   uint64_t *frame_time, struct pb_depth_extra *extra);

/* How many depth maps consumer `id` has been given so far. */
uint64_t pb_depth_worker_maps(struct pb_depth_worker *w, int id);

/* Average model time of recent frames, in milliseconds. */
float pb_depth_worker_ms(struct pb_depth_worker *w);
/* Average age of a frame when the model starts on it (readback ring plus
 * waiting for the model), in milliseconds. */
float pb_depth_worker_start_age_ms(struct pb_depth_worker *w);

#ifdef __cplusplus
}
#endif
