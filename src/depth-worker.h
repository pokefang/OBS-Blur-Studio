/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/*
 * Runs the depth model on its own thread so the OBS render thread never
 * waits for it. The render thread hands over the newest small frame and
 * picks up the newest finished depth map; frames that arrive while the model
 * is busy replace each other, so the worker always works on the latest one.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "depth-model.h"
#include "depth-post.h"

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

void pb_depth_worker_set_params(struct pb_depth_worker *w, float smoothing, enum pb_focus_mode mode);

/* Copies a BGRA frame of the model input size for the worker. Cheap. */
void pb_depth_worker_submit(struct pb_depth_worker *w, const uint8_t *bgra, uint32_t linesize);

/* If a depth map newer than `*seq` is ready, copies it as 16 bit (0 near,
 * 65535 far), stores the auto focus depth (-1 for manual) and returns true. */
bool pb_depth_worker_fetch(struct pb_depth_worker *w, uint64_t *seq, uint16_t *depth, float *focus);

/* Average model time of recent frames, in milliseconds. */
float pb_depth_worker_ms(struct pb_depth_worker *w);

#ifdef __cplusplus
}
#endif
