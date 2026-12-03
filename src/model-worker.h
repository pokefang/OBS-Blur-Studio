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

/*
 * Runs the person model on its own thread so the OBS render thread never
 * waits for it. The render thread hands over the newest small frame and
 * picks up the newest finished matte; frames that arrive while the model is
 * busy replace each other, so the worker always works on the latest one.
 *
 * Several filters on one source share a worker (model-share.c), so the model
 * runs once per frame. Each filter is a consumer that gets the matte through
 * its own subject lock (subject-lock.h). The worker also runs the person
 * tracker (person-track.h) on a thread of its own, in parallel with the
 * model, and starts a new matte sequence on a scene cut or after a pause.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "matte-model.h"
#include "subject-lock.h"

#ifdef __cplusplus
extern "C" {
#endif

enum pb_model_state {
	PB_MODEL_LOADING = 0,
	PB_MODEL_READY = 1,
	PB_MODEL_FAILED = 2,
};

struct pb_model_worker;

/* Starts the thread, which loads the model from `model_path` (may be NULL
 * when the model is missing, which fails at once). */
struct pb_model_worker *pb_model_worker_create(const char *model_path, enum pb_compute_units units);
/* Stops the thread and waits for it. */
void pb_model_worker_destroy(struct pb_model_worker *w);

enum pb_model_state pb_model_worker_state(struct pb_model_worker *w);
/* The model input size, once the state is ready. */
void pb_model_worker_size(struct pb_model_worker *w, uint32_t *width, uint32_t *height);
/* Most filters that can share one worker. */
#define PB_MODEL_MAX_CONSUMERS 8

/* Adds a consumer and returns its id, or -1 when all are taken. Never waits
 * for the model. */
int pb_model_worker_add_consumer(struct pb_model_worker *w);
void pb_model_worker_remove_consumer(struct pb_model_worker *w, int id);

/* The consumer's subject lock, and whether it wants the model's own input
 * frame with each result (for the guided filter, and to line a held back
 * picture up with it). */
void pb_model_worker_set_matte(struct pb_model_worker *w, int id, const struct pb_lock_params *lock, bool want_frame);

/* True the first time it is called for a given video frame time, so only
 * one of the filters sharing the worker sends each frame. */
bool pb_model_worker_claim_frame(struct pb_model_worker *w, uint64_t frame_time);

/* Copies a BGRA frame of the model input size for the worker. Cheap.
 * `frame_time` is the video frame time it was taken from. */
void pb_model_worker_submit(struct pb_model_worker *w, const uint8_t *bgra, uint32_t linesize, uint64_t frame_time);

/* What a matte comes with. */
struct pb_model_extra {
	/* In: room for the model's input frame (BGRA, model size), or NULL.
	 * Out: whether it was filled. */
	uint8_t *frame;
	bool got_frame;
	/* Out: where the person is, 0..1 of the frame. */
	bool centre_valid;
	float cx, cy;
};

/* If a matte newer than `*seq` is ready for consumer `id`, copies it as
 * 16 bit (0 clear, 65535 person), stores the video frame time of the frame
 * it was made from, fills `extra` if not NULL, and returns true. */
bool pb_model_worker_fetch(struct pb_model_worker *w, int id, uint64_t *seq, uint16_t *matte, uint64_t *frame_time,
			   struct pb_model_extra *extra);

/* How many mattes consumer `id` has been given so far. */
uint64_t pb_model_worker_maps(struct pb_model_worker *w, int id);

/* Average model time of recent frames, in milliseconds. */
float pb_model_worker_ms(struct pb_model_worker *w);
/* Average age of a frame when the model starts on it (readback ring plus
 * waiting for the model), in milliseconds. */
float pb_model_worker_start_age_ms(struct pb_model_worker *w);

#ifdef __cplusplus
}
#endif
