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
 * Subject lock: keeps a person matte on the person, so things off to the
 * side that the model takes for part of a person (a curtain, a drawer, a
 * chair back) do not pop through. Works on the small matte, on the model
 * worker's thread, after every model run. No libobs dependency.
 *
 *   Zone: from the newest tracker result (person-track.h) it picks the main
 *   person (the biggest, and the same one as before when it can) and draws
 *   a soft zone around head, shoulders, torso and arms, open to the bottom
 *   of the frame. The matte fades out away from it. When the tracker loses
 *   the person (turned away, covered) the zone is held for a moment, then
 *   relaxes to the whole frame, so nothing is cut off for long.
 *
 *   Connected parts: the matte is split into connected regions, and only
 *   the regions that hold the person stay: one with a face, chest or joint
 *   point from the tracker, or, for a short while, one that was kept
 *   before and sits in the zone (a hand the pose missed). That grace runs
 *   out after about a second without a tracker point, so something that
 *   touched the person and moved off again goes. Without the tracker the
 *   biggest region stays. Islands go. Kept regions keep their soft edges.
 *
 *   No popping: matte that was already there and is newly kept (something
 *   that joins the person) fades in, and a region that is dropped fades out
 *   as a whole, even while it moves, each over a few frames. Matte that is new this frame (the person's own
 *   edge moving) is kept at once, so the lock adds no lag.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "person-track.h"

#ifdef __cplusplus
extern "C" {
#endif

struct pb_lock_params {
	bool lock;    /* keep only the regions that hold the person */
	bool zone;    /* fade the matte out away from the person */
	float margin; /* room around the person in the zone, 1 is the default */
};

struct pb_subject_lock {
	uint32_t w, h;
	float *keep;    /* smoothed keep weight, 0..1 */
	float *zone;    /* this frame's zone, 0..1 */
	float *target;  /* this frame's keep target */
	float *scratch; /* box filter rows and columns */
	double *sums;
	float *support; /* per pixel: how sure the region kept there is, 0..1 */
	float *prev_alpha; /* last frame's matte before the lock */
	uint8_t *bin, *near;
	int32_t *labels;
	int32_t *parent;
	int32_t *area;
	float *support_sum; /* per region: support it had last frame */
	float *held;        /* per pixel: keep weight held as part of a region */
	float *keep_sum;    /* per region: weight it held last frame, */
	int32_t *keep_hits; /* over this many pixels that held some */
	float *zone_sum;    /* per region: zone weight */
	float *region_support;
	uint8_t *kept;
	bool primed;

	/* The main person, in matte pixels. */
	bool have_main;
	float bx0, by0, bx1, by1; /* upper body box, head included */
	bool have_face;
	float fx0, fy0, fx1, fy1;
	int joints;
	float jx[PB_TRACK_MAX_JOINTS], jy[PB_TRACK_MAX_JOINTS];
	int jid[PB_TRACK_MAX_JOINTS];
	uint64_t seen_time; /* frame time the main person was last seen */
	uint64_t track_used; /* frame time of the tracker result last read */
	/* After a reset (a scene cut), tracker results from frames before
	 * this one show the old scene and are ignored. */
	bool reset_pending;
	uint64_t track_floor;

	/* Where the person is, 0..1 of the frame, smoothed: the head when it
	 * is known, else the middle of the kept matte. */
	bool centre_valid;
	float cx, cy;
};

void pb_lock_init(struct pb_subject_lock *l, uint32_t width, uint32_t height);
void pb_lock_free(struct pb_subject_lock *l);
/* Forgets everything, for a scene cut: the next frame starts fresh, and
 * tracker results from before it are ignored. */
void pb_lock_reset(struct pb_subject_lock *l);

/* Applies the lock to `alpha` (width * height, 0..1) in place. `track` is
 * the newest tracker result, made from the frame at `track_time` (NULL when
 * there is none). `frame_time` is the time of the frame the matte was made
 * from, and `seconds` the time since the previous one. */
void pb_lock_process(struct pb_subject_lock *l, float *alpha, const struct pb_lock_params *p,
		     const struct pb_track_result *track, uint64_t track_time, uint64_t frame_time, float seconds);

#ifdef __cplusplus
}
#endif
