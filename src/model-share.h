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
 * One model worker per source, model and compute units, shared by every
 * Power Key on that source, so two of them on one camera run the model
 * once per frame instead of twice.
 *
 * The model choice sits here too: each pb_model_id is a file name in
 * the plugin's data and the compute units it may run on.
 */

#pragma once

#include "model-worker.h"

#ifdef __cplusplus
extern "C" {
#endif

enum pb_model_id {
	/* 0 and 1 were depth models in earlier versions, now removed. */
	PB_MODEL_PERSON = 2, /* Power Key: RobustVideoMatting MobileNetV3, a matte, fp16 */
};

/* True when the model's compiled file is in the plugin's data. The person
 * model is built by tools/fetch-person-model.sh, so a build may lack it. */
bool pb_model_installed(enum pb_model_id model);

/* The compute units `model` actually runs on when `wanted` is asked for.
 * The person model runs on the Neural Engine (3 to 5 ms a frame) on Apple
 * silicon, and wherever Core ML picks on a Mac without one. */
enum pb_compute_units pb_model_units(enum pb_model_id model, enum pb_compute_units wanted);

struct pb_model_share;

/* Joins (or starts) the worker for `key` (the filter's parent source),
 * `model` and `units`. Never waits for the model to load. */
struct pb_model_share *pb_model_share_acquire(const void *key, enum pb_model_id model,
					      enum pb_compute_units units);
/* Leaves the worker. The last one out stops it. With `wait` false that
 * happens on a helper thread, since the model may still be loading, so it
 * is safe on the render thread. Filter destroy waits, so no thread outlives
 * the module when OBS quits. */
void pb_model_share_release(struct pb_model_share *s, bool wait);

/* Waits for every worker still stopping on its own thread. From module
 * unload. */
void pb_model_share_shutdown(void);

struct pb_model_worker *pb_model_share_worker(const struct pb_model_share *s);
/* This filter's consumer id in the worker, or -1 when the worker is full. */
int pb_model_share_consumer(const struct pb_model_share *s);
/* How many filters use this worker. */
int pb_model_share_users(const struct pb_model_share *s);

#ifdef __cplusplus
}
#endif
