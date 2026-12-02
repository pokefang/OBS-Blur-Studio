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
 * Turns raw model output into a steady depth map: 0 is the nearest thing in
 * the frame, 1 the farthest. No libobs dependency.
 *
 * - The range is normalized per frame between low and high percentiles,
 *   and those move slowly, so one bright or dark object does not make the
 *   whole map jump.
 * - Each pixel is smoothed over time against flicker, but follows quickly
 *   when it changes a lot, so moving people do not leave trails.
 * - All of it is set in time, not in depth maps, so a slower model (fewer
 *   maps a second) settles in the same time instead of lagging behind.
 * - Auto focus picks a depth from the centre or from the nearest subject.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pb_focus_mode {
	PB_FOCUS_MANUAL = 0,
	PB_FOCUS_CENTER = 1,
	PB_FOCUS_NEAREST = 2,
};

struct pb_depth_post {
	uint32_t width;
	uint32_t height;
	float *depth;   /* smoothed, 0 near to 1 far */
	float *samples; /* scratch for percentiles */
	float lo, hi;   /* smoothed disparity range */
	float focus;    /* smoothed auto focus depth */
	bool primed;
	bool focus_primed;
};

void pb_depth_post_init(struct pb_depth_post *p, uint32_t width, uint32_t height);
void pb_depth_post_free(struct pb_depth_post *p);

/* `disparity` is width * height model output (larger is nearer).
 * `smoothing` is 0 (none) to 1 (heavy). `seconds` is the time between the
 * frames this map and the previous one were made from. Returns the auto
 * focus depth for `mode`, or -1 for manual. */
float pb_depth_post_process(struct pb_depth_post *p, const float *disparity, float smoothing, enum pb_focus_mode mode,
			    float seconds);

#ifdef __cplusplus
}
#endif
