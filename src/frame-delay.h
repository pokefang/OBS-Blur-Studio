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
 * Holds the picture back by a fixed number of frames, so it can be shown
 * with the matte made from that very frame instead of a newer
 * picture with a mask that trails it. The filter's input is copied into a
 * small ring of full resolution textures each video frame.
 *
 * The delay is a whole number of frames and does not wander: set by hand,
 * or picked automatically from how old the newest matte is when it is
 * shown. Automatic starts at 2 frames, settles on the age the matte
 * reaches nearly every frame (watched over a second, after a second to
 * warm up), and from then on only goes up, one frame at a time, when the
 * matte for the held back frame keeps missing. It starts
 * over when the delay setting changes, the picture changes size or format,
 * or the filter loses its model.
 */

#pragma once

#include <obs-module.h>

#define PB_DELAY_MAX 5
#define PB_DELAY_RING (PB_DELAY_MAX + 2)

struct pb_frame_delay {
	gs_texture_t *tex[PB_DELAY_RING];
	uint64_t time[PB_DELAY_RING]; /* video frame time, 0 for empty */
	int next;
	uint32_t w, h;
	enum gs_color_format format;
	uint64_t interval; /* one video frame, ns */

	int manual;    /* frames, 0 for automatic */
	int frames;    /* the delay in use */
	int seen;      /* ages watched while settling */
	int ages[64];  /* matte age in frames, while settling */
	int window;    /* frames watched since the last change */
	int misses;    /* of them, how many had no matte for the held frame */
};

void pb_delay_init(struct pb_frame_delay *d);
/* Graphics context. */
void pb_delay_free(struct pb_frame_delay *d);
/* Starts over: empties the ring and, for automatic, settles again. */
void pb_delay_reset(struct pb_frame_delay *d, int manual_frames);

/* Render thread, blending off. Copies `input` for video frame time `t`
 * (once per frame time), then returns the frame to show: the one taken the
 * delay before `t`, or the oldest one there is while the ring fills. Its
 * frame time is in `*time`. NULL when there is nothing yet. */
gs_texture_t *pb_delay_push(struct pb_frame_delay *d, gs_texture_t *input, uint32_t w, uint32_t h,
			    enum gs_color_format format, uint64_t t, uint64_t *time);

/* After each push: `matte_time` is the frame time of the newest matte (0
 * for none yet) and `found_time` that of the one shown with the held back
 * frame. Feeds the automatic delay. */
void pb_delay_observe(struct pb_frame_delay *d, uint64_t t, uint64_t matte_time, uint64_t shown_time,
		      uint64_t found_time);

/* The delay in frames and in milliseconds. */
int pb_delay_frames(const struct pb_frame_delay *d);
float pb_delay_ms(const struct pb_frame_delay *d);

/* The "Line up video with ..." checkbox and a status line with the delay
 * and the Sync Offset to set in `props`, and the "Hold back" choice in
 * `frames_props` (an Advanced group, or `props` again), under the given
 * keys. `d` may be NULL (no filter yet). `modified` refreshes visibility
 * and should call pb_delay_refresh. */
void pb_delay_add_properties(obs_properties_t *props, obs_properties_t *frames_props, const struct pb_frame_delay *d,
			     const char *key_on, const char *key_frames, const char *key_status,
			     obs_property_modified_t modified);
/* Shows the status while lined up, and Hold back while lined up and
 * `show_frames`. */
void pb_delay_refresh(obs_properties_t *props, obs_data_t *settings, const char *key_on, const char *key_frames,
		      const char *key_status, bool show_frames);
