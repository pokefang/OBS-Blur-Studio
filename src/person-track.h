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
 * Finds people in a small frame with Apple Vision (a system framework, no
 * download): upper body boxes, faces and body pose joints, each as its own
 * list. subject-lock.c works out which belong to the main person. On macOS
 * only (person-track.m). No libobs dependency.
 *
 * Not thread safe: create, run and destroy one tracker on one thread.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PB_TRACK_MAX 4
#define PB_TRACK_MAX_JOINTS 19

/* Boxes are x0, y0, x1, y1 in 0..1 of the frame, top left origin. */
struct pb_track_box {
	float x0, y0, x1, y1;
};

struct pb_track_pose {
	int count;
	float x[PB_TRACK_MAX_JOINTS], y[PB_TRACK_MAX_JOINTS]; /* 0..1, top left origin */
	int joint[PB_TRACK_MAX_JOINTS];                        /* enum pb_joint */
};

/* The joints subject-lock.c draws limbs between. */
enum pb_joint {
	PB_JOINT_NOSE,
	PB_JOINT_NECK,
	PB_JOINT_L_SHOULDER,
	PB_JOINT_R_SHOULDER,
	PB_JOINT_L_ELBOW,
	PB_JOINT_R_ELBOW,
	PB_JOINT_L_WRIST,
	PB_JOINT_R_WRIST,
	PB_JOINT_L_HIP,
	PB_JOINT_R_HIP,
	PB_JOINT_ROOT,
	PB_JOINT_COUNT,
};

struct pb_track_result {
	int bodies, faces, poses;
	struct pb_track_box body[PB_TRACK_MAX]; /* upper body, head included */
	struct pb_track_box face[PB_TRACK_MAX];
	struct pb_track_pose pose[PB_TRACK_MAX];
};

struct pb_tracker;

struct pb_tracker *pb_tracker_create(void);
void pb_tracker_destroy(struct pb_tracker *t);

/* Runs on a BGRA (8 bit, sRGB) frame. Returns false when Vision failed;
 * finding nobody is a success with empty lists. */
bool pb_tracker_run(struct pb_tracker *t, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t linesize,
		    struct pb_track_result *out);

#ifdef __cplusplus
}
#endif
