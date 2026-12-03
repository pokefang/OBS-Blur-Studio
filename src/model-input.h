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
 * The render thread side of the person model, for the Power Key:
 *   - joins the model worker for the filter's source and model
 *     (model-share.c); on a change of model or compute units it keeps the
 *     old worker until the new one has loaded and made two mattes, so the
 *     matte never stands still or jumps back, then hands over and lets the
 *     old one stop on its own thread,
 *   - scales each frame to the model input (the effect's Prep technique),
 *     copies it into a staging surface and hands the one staged on the
 *     previous frame to the worker, so mapping does not wait for the GPU
 *     to finish this frame's copy. PB_MODEL_RING is how many frames back
 *     that is; each adds a frame of lag,
 *   - uploads the newest finished matte as a 16 bit texture (65535 is the
 *     person), and can also bring the model's own input frame (for the
 *     guided filter) and where the person is.
 */

#pragma once

#include <obs-module.h>
#include <util/threading.h>

#include "model-share.h"

#define PB_MODEL_RING 1

/* With history on, the last this many mattes are kept as
 * textures with the frame each was made from, so a held back picture can
 * be shown with the result made from it (frame-delay.h). */
#define PB_MODEL_HISTORY 8

struct pb_model_past {
	gs_texture_t *matte; /* R16, as matte_tex */
	gs_texture_t *frame; /* BGRA, the model's input frame */
	uint64_t time;       /* video frame time it was made from, 0 for none */
	bool has_frame;
};

struct pb_model_input {
	gs_effect_t *effect; /* has a Prep technique, `image` and `texel` */
	gs_eparam_t *p_image;
	gs_eparam_t *p_texel;
	gs_texrender_t *prep_tr;

	/* Model input readback and matte upload, sized to the model. */
	uint32_t dw, dh;
	gs_stagesurf_t *stage[PB_MODEL_RING];
	bool staged[PB_MODEL_RING];
	uint64_t stage_time[PB_MODEL_RING]; /* video frame time of each staged frame */
	int stage_next;
	gs_texture_t *matte_tex;
	uint16_t *matte_buf;
	uint64_t seq;
	bool have_matte;
	uint64_t matte_time;       /* video frame time the shown matte was made from */
	/* Matte models: the model's input frame for the shown matte, if
	 * asked for, and where the person is (0..1 of the frame). */
	gs_texture_t *frame_tex;
	uint8_t *frame_buf;
	bool have_frame;
	bool centre_valid;
	float cx, cy;
	/* Past results, when `history` is on. */
	bool history;
	struct pb_model_past past[PB_MODEL_HISTORY];
	int past_next;
	volatile long behind_x100; /* how far the shown matte trails the picture, ms */
	uint64_t timing_logged;

	/* The render thread swaps the share when the source, the model or the
	 * compute units change; the properties view reads it under this lock.
	 * `pending` is the new worker while it loads. */
	pthread_mutex_t mutex;
	struct pb_model_share *share;
	enum pb_model_id share_model;
	enum pb_compute_units share_units;
	struct pb_model_share *pending;
	enum pb_model_id pending_model;
	enum pb_compute_units pending_units;
	const void *key;
	enum pb_model_id model; /* to run */
	enum pb_compute_units units;  /* to run on */
	bool model_missing;           /* the person model is not installed */
	struct pb_lock_params lock;
	bool want_frame;
};

struct pb_model_status {
	enum pb_model_state state;
	enum pb_model_id model;
	enum pb_compute_units units;
	bool model_missing; /* the person model is not installed */
	float ms;  /* average model time, 0 until known */
	float behind_ms; /* how far the shown matte trails the picture */
	int users; /* filters sharing the model on this source */
};

void pb_model_input_init(struct pb_model_input *in, gs_effect_t *effect);
/* Leaves the worker (waiting for it if it was the last user) and frees the
 * graphics resources. */
void pb_model_input_free(struct pb_model_input *in);

/* From update. Never waits. */
void pb_model_input_configure(struct pb_model_input *in, enum pb_model_id model, enum pb_compute_units units);

/* From update. Never waits. */
void pb_model_input_configure_matte(struct pb_model_input *in, const struct pb_lock_params *lock, bool want_frame);

/* From update. Keeps past results with their frames (and asks the worker
 * for the frames) for a held back picture. Never waits. */
void pb_model_input_keep_history(struct pb_model_input *in, bool keep);

/* Render thread. The newest kept result made from a frame no later than
 * `time` (within half a frame), or NULL when there is none. */
const struct pb_model_past *pb_model_input_past(struct pb_model_input *in, uint64_t time);


/* Render thread. Joins the worker for `key` (the parent source) if needed
 * and returns true once the model is loaded and the matte resources exist. */
bool pb_model_input_ready(struct pb_model_input *in, const void *key);

/* Render thread, blending off. Sends `frame` towards the model (once per
 * video frame across all filters sharing the worker) and uploads the new matte. */
void pb_model_input_exchange(struct pb_model_input *in, gs_texture_t *frame);

/* The small frame the model input is made from; guides edge refinement. */
gs_texture_t *pb_model_input_guide(struct pb_model_input *in);

struct pb_model_status pb_model_input_status(struct pb_model_input *in);
/* The status line the filter shows at the top of its settings. */
void pb_model_status_text(char *buf, size_t size, const struct pb_model_status *st);

/* Renders the filter's input (the source and the filters before this one)
 * into `tr`, premultiplied, blending off. NULL when there is nothing. */
gs_texture_t *pb_model_render_input(obs_source_t *context, gs_texrender_t *tr, uint32_t w, uint32_t h,
				    enum gs_color_format format, enum gs_color_space space);
