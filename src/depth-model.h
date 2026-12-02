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
 * A per-frame image model behind a plain C interface. On macOS it runs a
 * Core ML model (depth-model.m), one of:
 *   - Depth Anything V2 Small: one image in, one depth image out,
 *   - the Video Depth Anything Small streaming step, which also takes
 *     temporal caches,
 *   - RobustVideoMatting (a person matte): one image in, alpha out, plus
 *     four recurrent states that go back in on the next frame.
 * The video models keep their own frame history, so the caller just runs
 * one frame after another either way. It has no libobs dependency, so the
 * latency bench and the headless test can use it too.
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

/* What a model's output means. */
enum pb_model_output {
	PB_OUTPUT_DEPTH = 0, /* relative inverse depth: larger is nearer */
	PB_OUTPUT_MATTE = 1, /* person alpha, 0 to 1 */
};

/* `path` is a compiled .mlmodelc folder. On failure returns NULL and writes
 * a reason into `err`. Loading can take seconds the first time. */
struct pb_depth_model *pb_depth_model_create(const char *path, enum pb_compute_units units, char *err,
					     size_t err_size);
void pb_depth_model_destroy(struct pb_depth_model *m);

/* The fixed input size; the output has the same size. */
void pb_depth_model_size(const struct pb_depth_model *m, uint32_t *width, uint32_t *height);

/* Runs the model on a BGRA (8 bit, sRGB) image of exactly the input size.
 * Writes width * height floats: for a depth model relative inverse depth
 * (larger is nearer, with no fixed scale), for a matte model alpha from 0
 * to 1. Returns false on failure. */
bool pb_depth_model_run(struct pb_depth_model *m, const uint8_t *bgra, uint32_t linesize, float *out);

enum pb_model_output pb_depth_model_output(const struct pb_depth_model *m);

/* True for a video model (streaming depth or the recurrent matte), whose
 * output depends on the frames before. */
bool pb_depth_model_is_streaming(const struct pb_depth_model *m);
/* Forgets the frame history of a video model, so the next frame starts a
 * new sequence. Does nothing for a still image model. */
void pb_depth_model_reset(struct pb_depth_model *m);

#ifdef __cplusplus
}
#endif
