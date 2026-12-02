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
 * The render thread side of depth, shared by Depth Blur and Depth Key:
 *   - joins the depth worker for the filter's source and model
 *     (depth-share.c); on a change of model or compute units it keeps
 *     the old worker until the new one has loaded and made two depth
 *     maps, so the depth never stands still or jumps back, then hands
 *     over and lets the old one stop on its own thread,
 *   - scales each frame to the model input (the effect's Prep technique),
 *     copies it into a staging surface and hands the one staged on the
 *     previous frame to the worker, so mapping does not wait for the GPU
 *     to finish this frame's copy. PB_DEPTH_RING is how many frames back
 *     that is; each adds a frame of lag. One measured about 70 ms less
 *     than three, with no render stalls even with a second GPU model
 *     running (tools/depth-e2e/lag-e2e.m, model-e2e.m),
 *   - uploads the newest finished depth map as a 16 bit texture.
 *
 * The Person Key and Depth Blur's person outline use it the same way with
 * the person model: the "depth map" is then the person matte (65535 is the
 * person), and it can also bring the model's own input frame (for the
 * guided filter) and where the person is.
 */

#pragma once

#include <obs-module.h>
#include <util/threading.h>

#include "depth-share.h"

#define PB_DEPTH_RING 1

/* With history on, the last this many depth maps or mattes are kept as
 * textures with the frame each was made from, so a held back picture can
 * be shown with the result made from it (frame-delay.h). */
#define PB_DEPTH_HISTORY 8

struct pb_depth_past {
	gs_texture_t *depth; /* R16, as depth_tex */
	gs_texture_t *frame; /* BGRA, the model's input frame */
	uint64_t time;       /* video frame time it was made from, 0 for none */
	bool has_frame;
};

struct pb_depth_input {
	gs_effect_t *effect; /* has a Prep technique, `image` and `texel` */
	gs_eparam_t *p_image;
	gs_eparam_t *p_texel;
	gs_texrender_t *prep_tr;

	/* Model input readback and depth upload, sized to the model. */
	uint32_t dw, dh;
	gs_stagesurf_t *stage[PB_DEPTH_RING];
	bool staged[PB_DEPTH_RING];
	uint64_t stage_time[PB_DEPTH_RING]; /* video frame time of each staged frame */
	int stage_next;
	gs_texture_t *depth_tex;
	uint16_t *depth_buf;
	uint64_t seq;
	bool have_depth;
	float auto_focus;
	uint64_t depth_time;       /* video frame time the shown depth was made from */
	/* Matte models: the model's input frame for the shown matte, if
	 * asked for, and where the person is (0..1 of the frame). */
	gs_texture_t *frame_tex;
	uint8_t *frame_buf;
	bool have_frame;
	bool centre_valid;
	float cx, cy;
	/* Past results, when `history` is on. */
	bool history;
	struct pb_depth_past past[PB_DEPTH_HISTORY];
	int past_next;
	volatile long behind_x100; /* how far the shown depth trails the picture, ms */
	uint64_t timing_logged;

	/* The render thread swaps the share when the source, the model or the
	 * compute units change; the properties view reads it under this lock.
	 * `pending` is the new worker while it loads. */
	pthread_mutex_t mutex;
	struct pb_depth_share *share;
	enum pb_depth_model_id share_model;
	enum pb_compute_units share_units;
	struct pb_depth_share *pending;
	enum pb_depth_model_id pending_model;
	enum pb_compute_units pending_units;
	const void *key;
	enum pb_depth_model_id model; /* to run: Standard when Stable is missing */
	enum pb_compute_units units;  /* to run on */
	bool model_missing;           /* Stable or the person model is not installed */
	float smoothing;
	enum pb_focus_mode mode;
	struct pb_lock_params lock;
	bool want_frame;
};

struct pb_depth_status {
	enum pb_depth_state state;
	enum pb_depth_model_id model;
	enum pb_compute_units units;
	bool model_missing; /* Stable or the person model is not installed */
	float ms;  /* average model time, 0 until known */
	float behind_ms; /* how far the shown depth trails the picture */
	int users; /* depth filters sharing the model on this source */
};

void pb_depth_input_init(struct pb_depth_input *in, gs_effect_t *effect);
/* Leaves the worker (waiting for it if it was the last user) and frees the
 * graphics resources. */
void pb_depth_input_free(struct pb_depth_input *in);

/* From update. Never waits. */
void pb_depth_input_configure(struct pb_depth_input *in, enum pb_depth_model_id model, enum pb_compute_units units,
			      float smoothing, enum pb_focus_mode mode);

/* From update, for the person model. Never waits. */
void pb_depth_input_configure_matte(struct pb_depth_input *in, const struct pb_lock_params *lock, bool want_frame);

/* From update. Keeps past results with their frames (and asks the worker
 * for the frames) for a held back picture. Never waits. */
void pb_depth_input_keep_history(struct pb_depth_input *in, bool keep);

/* Render thread. The newest kept result made from a frame no later than
 * `time` (within half a frame), or NULL when there is none. */
const struct pb_depth_past *pb_depth_input_past(struct pb_depth_input *in, uint64_t time);

/* Render thread. Leaves the worker without waiting (it stops on its own
 * thread if this was the last user); the next ready() joins again. */
void pb_depth_input_leave(struct pb_depth_input *in);

/* Render thread. Joins the worker for `key` (the parent source) if needed
 * and returns true once the model is loaded and the depth resources exist. */
bool pb_depth_input_ready(struct pb_depth_input *in, const void *key);

/* Render thread, blending off. Sends `frame` towards the model (once per
 * video frame across all filters sharing the worker) and uploads new depth. */
void pb_depth_input_exchange(struct pb_depth_input *in, gs_texture_t *frame);

/* The small frame the model input is made from; guides edge refinement. */
gs_texture_t *pb_depth_input_guide(struct pb_depth_input *in);

struct pb_depth_status pb_depth_input_status(struct pb_depth_input *in);
/* The status line both filters show at the top of their settings. */
void pb_depth_status_text(char *buf, size_t size, const struct pb_depth_status *st);

/* The "Depth model" and "Run the model on" settings, the same in both
 * filters. The model list hides the compute units for Stable, which runs on
 * the GPU only, and greys Stable out when this build does not have it. */
#define PB_S_MODEL "depth_model"
#define PB_S_COMPUTE "compute_units"
void pb_depth_add_model_properties(obs_properties_t *props, const char *compute_description);
void pb_depth_model_defaults(obs_data_t *settings);

/* Renders the filter's input (the source and the filters before this one)
 * into `tr`, premultiplied, blending off. NULL when there is nothing. */
gs_texture_t *pb_depth_render_input(obs_source_t *context, gs_texrender_t *tr, uint32_t w, uint32_t h,
				    enum gs_color_format format, enum gs_color_space space);
