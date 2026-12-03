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

#include "model-input.h"

#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

void pb_model_input_init(struct pb_model_input *in, gs_effect_t *effect)
{
	memset(in, 0, sizeof(*in));
	in->effect = effect;
	in->p_image = gs_effect_get_param_by_name(effect, "image");
	in->p_texel = gs_effect_get_param_by_name(effect, "texel");
	in->model = PB_MODEL_PERSON;
	pthread_mutex_init(&in->mutex, NULL);
}

static void destroy_matte_resources(struct pb_model_input *in)
{
	for (size_t i = 0; i < PB_MODEL_RING; i++) {
		gs_stagesurface_destroy(in->stage[i]);
		in->stage[i] = NULL;
		in->staged[i] = false;
	}
	gs_texture_destroy(in->matte_tex);
	in->matte_tex = NULL;
	bfree(in->matte_buf);
	in->matte_buf = NULL;
	gs_texture_destroy(in->frame_tex);
	in->frame_tex = NULL;
	bfree(in->frame_buf);
	in->frame_buf = NULL;
	in->have_frame = false;
	for (size_t i = 0; i < PB_MODEL_HISTORY; i++) {
		gs_texture_destroy(in->past[i].matte);
		gs_texture_destroy(in->past[i].frame);
		memset(&in->past[i], 0, sizeof(in->past[i]));
	}
	in->past_next = 0;
	in->dw = in->dh = 0;
	in->have_matte = false;
	in->seq = 0;
}

void pb_model_input_free(struct pb_model_input *in)
{
	pb_model_share_release(in->pending, true);
	in->pending = NULL;
	pb_model_share_release(in->share, true);
	in->share = NULL;

	obs_enter_graphics();
	destroy_matte_resources(in);
	gs_texrender_destroy(in->prep_tr);
	in->prep_tr = NULL;
	obs_leave_graphics();

	pthread_mutex_destroy(&in->mutex);
}

static void set_params(struct pb_model_input *in, struct pb_model_share *share)
{
	if (!share)
		return;
	struct pb_model_worker *w = pb_model_share_worker(share);
	const int id = pb_model_share_consumer(share);
	pb_model_worker_set_matte(w, id, &in->lock, in->want_frame || in->history);
}

/* Forgets past results: they belong to another source or have gone stale. */
static void clear_past(struct pb_model_input *in)
{
	for (size_t i = 0; i < PB_MODEL_HISTORY; i++)
		in->past[i].time = 0;
}

void pb_model_input_keep_history(struct pb_model_input *in, bool keep)
{
	pthread_mutex_lock(&in->mutex);
	in->history = keep;
	set_params(in, in->share);
	set_params(in, in->pending);
	pthread_mutex_unlock(&in->mutex);
}

const struct pb_model_past *pb_model_input_past(struct pb_model_input *in, uint64_t time)
{
	const struct pb_model_past *best = NULL;
	const uint64_t slack = 16000000ULL; /* half a frame at 30 fps */
	for (size_t i = 0; i < PB_MODEL_HISTORY; i++) {
		const struct pb_model_past *p = &in->past[i];
		if (p->time && p->time <= time + slack && (!best || p->time > best->time))
			best = p;
	}
	return best;
}

void pb_model_input_configure(struct pb_model_input *in, enum pb_model_id model, enum pb_compute_units units)
{
	/* A missing model has no stand-in: its worker fails and the filter
	 * passes the picture. */
	const bool missing = !pb_model_installed(model);

	pthread_mutex_lock(&in->mutex);
	in->model = model;
	in->model_missing = missing;
	in->units = pb_model_units(model, units);
	set_params(in, in->share);
	set_params(in, in->pending);
	pthread_mutex_unlock(&in->mutex);
}

void pb_model_input_configure_matte(struct pb_model_input *in, const struct pb_lock_params *lock, bool want_frame)
{
	pthread_mutex_lock(&in->mutex);
	in->lock = *lock;
	in->want_frame = want_frame;
	set_params(in, in->share);
	set_params(in, in->pending);
	pthread_mutex_unlock(&in->mutex);
}

static bool ensure_matte_resources(struct pb_model_input *in, uint32_t dw, uint32_t dh)
{
	if (in->matte_tex && in->dw == dw && in->dh == dh)
		return true;

	destroy_matte_resources(in);
	for (size_t i = 0; i < PB_MODEL_RING; i++)
		in->stage[i] = gs_stagesurface_create(dw, dh, GS_BGRA);
	in->matte_tex = gs_texture_create(dw, dh, GS_R16, 1, NULL, GS_DYNAMIC);
	in->matte_buf = bzalloc((size_t)dw * dh * sizeof(uint16_t));
	in->frame_tex = gs_texture_create(dw, dh, GS_BGRA, 1, NULL, GS_DYNAMIC);
	in->frame_buf = bzalloc((size_t)dw * dh * 4);
	in->dw = dw;
	in->dh = dh;
	for (size_t i = 0; i < PB_MODEL_RING; i++)
		if (!in->stage[i])
			return false;
	return in->matte_tex != NULL && in->frame_tex != NULL;
}

bool pb_model_input_ready(struct pb_model_input *in, const void *key)
{
	struct pb_model_share *old = NULL, *old_pending = NULL;

	pthread_mutex_lock(&in->mutex);
	if (!in->share || in->key != key) {
		/* New source: start over at once. */
		old = in->share;
		old_pending = in->pending;
		in->pending = NULL;
		in->share = pb_model_share_acquire(key, in->model, in->units);
		in->share_model = in->model;
		in->share_units = in->units;
		in->key = key;
		set_params(in, in->share);
		/* A new consumer counts its mattes from zero again. */
		in->seq = 0;
		in->have_matte = false;
		clear_past(in);
	} else if (in->share_model != in->model || in->share_units != in->units) {
		/* New model or compute units: load the new worker beside the
		 * old one, which keeps the mattes coming meanwhile. */
		if (in->pending && (in->pending_model != in->model || in->pending_units != in->units)) {
			old_pending = in->pending;
			in->pending = NULL;
		}
		if (!in->pending) {
			in->pending = pb_model_share_acquire(key, in->model, in->units);
			in->pending_model = in->model;
			in->pending_units = in->units;
			set_params(in, in->pending);
		}
		struct pb_model_worker *pw = pb_model_share_worker(in->pending);
		const enum pb_model_state ps = pb_model_worker_state(pw);
		uint32_t pw_w = 0, pw_h = 0;
		if (ps == PB_MODEL_READY)
			pb_model_worker_size(pw, &pw_w, &pw_h);
		const bool fed = pw_w == in->dw && pw_h == in->dh;
		/* Hand over at the new worker's second matte: it gets
		 * frames once loaded (see exchange), and its first map can be
		 * of an old frame, since a streaming model's first step is
		 * slow. Meanwhile the old worker keeps the matte moving. */
		if (ps == PB_MODEL_FAILED ||
		    (ps == PB_MODEL_READY &&
		     (!fed || pb_model_worker_maps(pw, pb_model_share_consumer(in->pending)) >= 2))) {
			blog(LOG_INFO, "[fang-effects] Switched to the new model%s",
			     ps == PB_MODEL_FAILED ? ", which failed to load" : "");
			old = in->share;
			in->share = in->pending;
			in->share_model = in->pending_model;
			in->share_units = in->pending_units;
			in->pending = NULL;
			in->seq = 0;
		}
	} else if (in->pending) {
		/* Switched back before the new one loaded. */
		old_pending = in->pending;
		in->pending = NULL;
	}
	struct pb_model_worker *worker = pb_model_share_worker(in->share);
	pthread_mutex_unlock(&in->mutex);

	/* Never wait here: a worker that is still loading or running is
	 * stopped on a helper thread. */
	pb_model_share_release(old, false);
	pb_model_share_release(old_pending, false);

	uint32_t dw = 0, dh = 0;
	if (pb_model_share_consumer(in->share) < 0 || pb_model_worker_state(worker) != PB_MODEL_READY)
		return false;
	pb_model_worker_size(worker, &dw, &dh);
	if (!dw || !dh)
		return false;

	if (!in->prep_tr)
		in->prep_tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	return in->prep_tr && ensure_matte_resources(in, dw, dh);
}

/* Scales `frame` to the model input. Sets its own parameters, since libobs
 * clears them all when a technique ends. */
static gs_texture_t *prep(struct pb_model_input *in, gs_texture_t *frame)
{
	gs_texrender_reset(in->prep_tr);
	if (!gs_texrender_begin_with_color_space(in->prep_tr, in->dw, in->dh, GS_CS_SRGB))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)in->dw, 0.0f, (float)in->dh, -100.0f, 100.0f);

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)in->dw, 1.0f / (float)in->dh);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(in->p_image, frame);
	gs_effect_set_vec2(in->p_texel, &texel);
	while (gs_effect_loop(in->effect, "Prep"))
		gs_draw_sprite(frame, 0, in->dw, in->dh);
	gs_enable_framebuffer_srgb(previous);

	gs_texrender_end(in->prep_tr);
	return gs_texrender_get_texture(in->prep_tr);
}

void pb_model_input_exchange(struct pb_model_input *in, gs_texture_t *frame)
{
	struct pb_model_worker *worker = pb_model_share_worker(in->share);
	const int id = pb_model_share_consumer(in->share);

	/* Every filter refreshes its small frame, which guides edge
	 * refinement. Only the first one on the source to render this frame
	 * reads it back and feeds the model. */
	gs_texture_t *small = prep(in, frame);
	const uint64_t frame_time = obs_get_video_frame_time();
	const bool feed = small && pb_model_worker_claim_frame(worker, frame_time);
	/* A newly chosen model that has loaded gets the frames too, so it has
	 * a matte ready when it takes over. Only this thread changes `pending`.
	 * (Different input sizes hand over at load instead.) */
	struct pb_model_worker *next = in->pending ? pb_model_share_worker(in->pending) : NULL;
	uint32_t nw = 0, nh = 0;
	if (next && pb_model_worker_state(next) == PB_MODEL_READY)
		pb_model_worker_size(next, &nw, &nh);
	/* Same input size only, since the frames are staged at ours. */
	const bool feed_next = small && nw == in->dw && nh == in->dh && pb_model_worker_claim_frame(next, frame_time);
	if (feed || feed_next) {
		const int slot = in->stage_next;
		if (in->staged[slot]) {
			uint8_t *data;
			uint32_t linesize;
			if (gs_stagesurface_map(in->stage[slot], &data, &linesize)) {
				if (feed)
					pb_model_worker_submit(worker, data, linesize, in->stage_time[slot]);
				if (feed_next)
					pb_model_worker_submit(next, data, linesize, in->stage_time[slot]);
				gs_stagesurface_unmap(in->stage[slot]);
			}
		}
		gs_stage_texture(in->stage[slot], small);
		in->stage_time[slot] = frame_time;
		in->staged[slot] = true;
		in->stage_next = (slot + 1) % PB_MODEL_RING;
	}

	struct pb_model_extra extra = {.frame = in->want_frame || in->history ? in->frame_buf : NULL};
	if (pb_model_worker_fetch(worker, id, &in->seq, in->matte_buf, &in->matte_time, &extra)) {
		gs_texture_set_image(in->matte_tex, (const uint8_t *)in->matte_buf, in->dw * sizeof(uint16_t), false);
		in->have_matte = true;
		if (extra.got_frame)
			gs_texture_set_image(in->frame_tex, in->frame_buf, in->dw * 4, false);
		in->have_frame = extra.got_frame;
		if (in->history) {
			struct pb_model_past *p = &in->past[in->past_next];
			if (!p->matte)
				p->matte = gs_texture_create(in->dw, in->dh, GS_R16, 1, NULL, GS_DYNAMIC);
			if (!p->frame)
				p->frame = gs_texture_create(in->dw, in->dh, GS_BGRA, 1, NULL, GS_DYNAMIC);
			if (p->matte && p->frame) {
				gs_texture_set_image(p->matte, (const uint8_t *)in->matte_buf, in->dw * sizeof(uint16_t),
						     false);
				if (extra.got_frame)
					gs_texture_set_image(p->frame, in->frame_buf, in->dw * 4, false);
				p->has_frame = extra.got_frame;
				p->time = in->matte_time;
				in->past_next = (in->past_next + 1) % PB_MODEL_HISTORY;
			}
		}
		in->centre_valid = extra.centre_valid;
		in->cx = extra.cx;
		in->cy = extra.cy;
	}

	/* How far the matte on screen trails the picture: readback ring,
	 * waiting for the model, the model itself, and waiting to be drawn. */
	if (in->have_matte && in->matte_time && frame_time > in->matte_time) {
		const float behind = (float)(frame_time - in->matte_time) / 1e6f;
		const float avg = (float)os_atomic_load_long(&in->behind_x100) / 100.0f;
		os_atomic_set_long(&in->behind_x100, (long)((avg > 0.0f ? avg + (behind - avg) * 0.05f : behind) * 100.0f));
		if (frame_time - in->timing_logged > 5000000000ULL) {
			in->timing_logged = frame_time;
			blog(LOG_DEBUG,
			     "[fang-effects] timing: frame %.0f ms old when the model starts, model %.0f ms, "
			     "matte shown %.0f ms behind",
			     pb_model_worker_start_age_ms(worker), pb_model_worker_ms(worker), behind);
		}
	}
}

gs_texture_t *pb_model_input_guide(struct pb_model_input *in)
{
	return in->prep_tr ? gs_texrender_get_texture(in->prep_tr) : NULL;
}

struct pb_model_status pb_model_input_status(struct pb_model_input *in)
{
	pthread_mutex_lock(&in->mutex);
	struct pb_model_status st = {
		.state = PB_MODEL_LOADING,
		.model = in->model,
		.units = in->units,
		.model_missing = in->model_missing,
	};
	if (in->pending) {
		/* Loading the newly chosen model. */
		st.model = in->pending_model;
		st.units = in->pending_units;
	} else if (in->share) {
		struct pb_model_worker *w = pb_model_share_worker(in->share);
		st.state = pb_model_worker_state(w);
		st.model = in->share_model;
		st.units = in->share_units;
		st.ms = pb_model_worker_ms(w);
		st.behind_ms = (float)os_atomic_load_long(&in->behind_x100) / 100.0f;
		st.users = pb_model_share_users(in->share);
	}
	pthread_mutex_unlock(&in->mutex);
	return st;
}

static const char *units_name(enum pb_compute_units units)
{
	switch (units) {
	case PB_COMPUTE_GPU:
		return obs_module_text("Compute.GPU");
	case PB_COMPUTE_ALL:
		return obs_module_text("Compute.Auto");
	case PB_COMPUTE_CPU:
		return "CPU";
	case PB_COMPUTE_NEURAL_ENGINE:
	default:
		return obs_module_text("Compute.NeuralEngine");
	}
}

void pb_model_status_text(char *buf, size_t size, const struct pb_model_status *st)
{
	if (st->model_missing)
		snprintf(buf, size, "%s", obs_module_text("PowerKey.Status.Missing"));
	else if (st->state == PB_MODEL_FAILED)
		snprintf(buf, size, "%s", obs_module_text("PowerKey.Status.Failed"));
	else if (st->state == PB_MODEL_LOADING)
		snprintf(buf, size, "%s", obs_module_text("PowerKey.Status.Loading"));
	else if (st->ms > 0.0f)
		snprintf(buf, size, obs_module_text("PowerKey.Status.Running"), units_name(st->units), st->ms,
			 st->behind_ms);
	else
		snprintf(buf, size, obs_module_text("PowerKey.Status.Ready"), units_name(st->units));
	if (st->users > 1) {
		const size_t used = strlen(buf);
		snprintf(buf + used, size - used, " %s", obs_module_text("PowerKey.Status.Shared"));
	}
}

/* Renders the filter's input to a texture. */
gs_texture_t *pb_model_render_input(obs_source_t *context, gs_texrender_t *tr, uint32_t w, uint32_t h,
				    enum gs_color_format format, enum gs_color_space space)
{
	if (!obs_source_process_filter_begin_with_color_space(context, format, space, OBS_NO_DIRECT_RENDERING))
		return NULL;

	gs_texrender_reset(tr);
	if (!gs_texrender_begin_with_color_space(tr, w, h, space))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	gs_blend_state_push();
	gs_enable_blending(false);
	obs_source_process_filter_end(context, obs_get_base_effect(OBS_EFFECT_DEFAULT), w, h);
	gs_blend_state_pop();

	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}
