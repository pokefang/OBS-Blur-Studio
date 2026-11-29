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
 * A monocular depth model behind a plain C interface. On macOS it runs
 * Depth Anything V2 Small through Core ML (depth-model.m). It has no libobs
 * dependency, so the latency bench and the headless test can use it too.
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
 * Writes width * height floats of relative inverse depth: larger is nearer,
 * with no fixed scale. Returns false on failure. */
bool pb_depth_model_run(struct pb_depth_model *m, const uint8_t *bgra, uint32_t linesize, float *out);

#ifdef __cplusplus
}
#endif
