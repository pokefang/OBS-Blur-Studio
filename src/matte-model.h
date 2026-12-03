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
 * The person matting model behind a plain C interface. On macOS it runs
 * RobustVideoMatting through Core ML (matte-model.m): one image in, alpha
 * out, plus four recurrent states that go back in on the next frame. The
 * model keeps its own frame history, so the caller just runs one frame
 * after another. It has no libobs dependency.
 *
 * Not thread safe: create, run and destroy one model on one thread.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pb_compute_units {
	PB_COMPUTE_NEURAL_ENGINE = 0, /* CPU and Neural Engine */
	PB_COMPUTE_GPU = 1,           /* CPU and GPU */
	PB_COMPUTE_ALL = 2,           /* Core ML picks */
	PB_COMPUTE_CPU = 3,
};

struct pb_matte_model;

/* `path` is a compiled .mlmodelc folder. On failure returns NULL and writes
 * a reason into `err`. Loading can take seconds the first time. */
struct pb_matte_model *pb_matte_model_create(const char *path, enum pb_compute_units units, char *err,
					     size_t err_size);
void pb_matte_model_destroy(struct pb_matte_model *m);

/* The fixed input size; the output has the same size. */
void pb_matte_model_size(const struct pb_matte_model *m, uint32_t *width, uint32_t *height);

/* Runs the model on a BGRA (8 bit, sRGB) image of exactly the input size.
 * Writes width * height floats of alpha from 0 to 1. Returns false on
 * failure. */
bool pb_matte_model_run(struct pb_matte_model *m, const uint8_t *bgra, uint32_t linesize, float *out);

/* Forgets the frame history, so the next frame starts a new sequence. */
void pb_matte_model_reset(struct pb_matte_model *m);

#ifdef __cplusplus
}
#endif
