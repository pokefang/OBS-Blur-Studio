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
 * The person matting model behind a plain C interface. On macOS it runs
 * RobustVideoMatting through Core ML (depth-model.m): one image in, alpha
 * out, plus four recurrent states that go back in on the next frame. The
 * model keeps its own frame history, so the caller just runs one frame
 * after another. It has no libobs dependency. (The "depth" names are from
 * when the plugin also had depth models.)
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

struct pb_depth_model;

/* `path` is a compiled .mlmodelc folder. On failure returns NULL and writes
 * a reason into `err`. Loading can take seconds the first time. */
struct pb_depth_model *pb_depth_model_create(const char *path, enum pb_compute_units units, char *err,
					     size_t err_size);
void pb_depth_model_destroy(struct pb_depth_model *m);

/* The fixed input size; the output has the same size. */
void pb_depth_model_size(const struct pb_depth_model *m, uint32_t *width, uint32_t *height);

/* Runs the model on a BGRA (8 bit, sRGB) image of exactly the input size.
 * Writes width * height floats of alpha from 0 to 1. Returns false on
 * failure. */
bool pb_depth_model_run(struct pb_depth_model *m, const uint8_t *bgra, uint32_t linesize, float *out);

/* Forgets the frame history, so the next frame starts a new sequence. */
void pb_depth_model_reset(struct pb_depth_model *m);

#ifdef __cplusplus
}
#endif
