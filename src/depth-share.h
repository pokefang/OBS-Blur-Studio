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
 * One depth worker per source, model and compute units, shared by every
 * depth filter on that source. Depth Blur and Depth Key on one camera then
 * run the model once per frame instead of twice.
 *
 * The model choice sits here too: each pb_depth_model_id is a file name in
 * the plugin's data and the compute units it may run on.
 */

#pragma once

#include "depth-worker.h"

#ifdef __cplusplus
extern "C" {
#endif

enum pb_depth_model_id {
	PB_MODEL_DA2_SMALL = 0, /* "Standard": Depth Anything V2 Small, Apple Core ML fp16 */
	PB_MODEL_VDA_SMALL = 1, /* "Stable": Video Depth Anything Small, streaming, fp16 */
	PB_MODEL_PERSON = 2,    /* Person Key: RobustVideoMatting MobileNetV3, a matte, fp16 */
};

/* True when the model's compiled file is in the plugin's data. The Stable
 * and person models are optional (tools/fetch-stable-model.sh,
 * tools/fetch-person-model.sh), so a build may lack them. */
bool pb_depth_model_installed(enum pb_depth_model_id model);

/* The compute units `model` actually runs on when `wanted` is asked for.
 * The Stable model runs on the GPU only: on the Neural Engine its first
 * load takes most of an hour and it then runs at under 2 maps a second.
 * The person model runs on the Neural Engine (3 to 5 ms a frame) on Apple
 * silicon, and wherever Core ML picks on a Mac without one. */
enum pb_compute_units pb_depth_model_units(enum pb_depth_model_id model, enum pb_compute_units wanted);

struct pb_depth_share;

/* Joins (or starts) the worker for `key` (the filter's parent source),
 * `model` and `units`. Never waits for the model to load. */
struct pb_depth_share *pb_depth_share_acquire(const void *key, enum pb_depth_model_id model,
					      enum pb_compute_units units);
/* Leaves the worker. The last one out stops it. With `wait` false that
 * happens on a helper thread, since the model may still be loading, so it
 * is safe on the render thread. Filter destroy waits, so no thread outlives
 * the module when OBS quits. */
void pb_depth_share_release(struct pb_depth_share *s, bool wait);

/* Waits for every worker still stopping on its own thread. From module
 * unload. */
void pb_depth_share_shutdown(void);

struct pb_depth_worker *pb_depth_share_worker(const struct pb_depth_share *s);
/* This filter's consumer id in the worker, or -1 when the worker is full. */
int pb_depth_share_consumer(const struct pb_depth_share *s);
/* How many filters use this worker. */
int pb_depth_share_users(const struct pb_depth_share *s);

#ifdef __cplusplus
}
#endif
