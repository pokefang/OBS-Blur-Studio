/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "depth-input.h"

#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

void pb_depth_input_init(struct pb_depth_input *in, gs_effect_t *effect)
{
	memset(in, 0, sizeof(*in));
	in->effect = effect;
	in->p_image = gs_effect_get_param_by_name(effect, "image");
	in->p_texel = gs_effect_get_param_by_name(effect, "texel");
	in->model = PB_MODEL_DA2_SMALL;
	in->smoothing = 0.6f;
	pthread_mutex_init(&in->mutex, NULL);
}

static void destroy_depth_resources(struct pb_depth_input *in)
{
	for (size_t i = 0; i < PB_DEPTH_RING; i++) {
		gs_stagesurface_destroy(in->stage[i]);
		in->stage[i] = NULL;
		in->staged[i] = false;
	}
	gs_texture_destroy(in->depth_tex);
	in->depth_tex = NULL;
	bfree(in->depth_buf);
	in->depth_buf = NULL;
	in->dw = in->dh = 0;
	in->have_depth = false;
	in->seq = 0;
}

void pb_depth_input_free(struct pb_depth_input *in)
{
	pb_depth_share_release(in->share, true);
	in->share = NULL;

	obs_enter_graphics();
	destroy_depth_resources(in);
	gs_texrender_destroy(in->prep_tr);
	in->prep_tr = NULL;
	obs_leave_graphics();

	pthread_mutex_destroy(&in->mutex);
}

void pb_depth_input_configure(struct pb_depth_input *in, enum pb_compute_units units, float smoothing,
			      enum pb_focus_mode mode)
{
	pthread_mutex_lock(&in->mutex);
	in->units = units;
	in->smoothing = smoothing;
	in->mode = mode;
	if (in->share)
		pb_depth_worker_set_params(pb_depth_share_worker(in->share), pb_depth_share_consumer(in->share),
					   smoothing, mode);
	pthread_mutex_unlock(&in->mutex);
}

static bool ensure_depth_resources(struct pb_depth_input *in, uint32_t dw, uint32_t dh)
{
	if (in->depth_tex && in->dw == dw && in->dh == dh)
		return true;

	destroy_depth_resources(in);
	for (size_t i = 0; i < PB_DEPTH_RING; i++)
		in->stage[i] = gs_stagesurface_create(dw, dh, GS_BGRA);
	in->depth_tex = gs_texture_create(dw, dh, GS_R16, 1, NULL, GS_DYNAMIC);
	in->depth_buf = bzalloc((size_t)dw * dh * sizeof(uint16_t));
	in->dw = dw;
	in->dh = dh;
	for (size_t i = 0; i < PB_DEPTH_RING; i++)
		if (!in->stage[i])
			return false;
	return in->depth_tex != NULL;
}

bool pb_depth_input_ready(struct pb_depth_input *in, const void *key)
{
	struct pb_depth_share *old = NULL;

	pthread_mutex_lock(&in->mutex);
	if (!in->share || in->key != key || in->share_units != in->units) {
		old = in->share;
		in->share = pb_depth_share_acquire(key, in->model, in->units);
		in->key = key;
		in->share_units = in->units;
		pb_depth_worker_set_params(pb_depth_share_worker(in->share), pb_depth_share_consumer(in->share),
					   in->smoothing, in->mode);
		/* A new consumer counts its depth maps from zero again. */
		in->seq = 0;
		in->have_depth = false;
	}
	struct pb_depth_worker *worker = pb_depth_share_worker(in->share);
	pthread_mutex_unlock(&in->mutex);

	/* Never wait here: a worker that is still loading is stopped on a
	 * helper thread. */
	pb_depth_share_release(old, false);

	uint32_t dw = 0, dh = 0;
	if (pb_depth_share_consumer(in->share) < 0 || pb_depth_worker_state(worker) != PB_DEPTH_READY)
		return false;
	pb_depth_worker_size(worker, &dw, &dh);
	if (!dw || !dh)
		return false;

	if (!in->prep_tr)
		in->prep_tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	return in->prep_tr && ensure_depth_resources(in, dw, dh);
}

/* Scales `frame` to the model input. Sets its own parameters, since libobs
 * clears them all when a technique ends. */
static gs_texture_t *prep(struct pb_depth_input *in, gs_texture_t *frame)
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

void pb_depth_input_exchange(struct pb_depth_input *in, gs_texture_t *frame)
{
	struct pb_depth_worker *worker = pb_depth_share_worker(in->share);
	const int id = pb_depth_share_consumer(in->share);

	/* Every filter refreshes its small frame, which guides edge
	 * refinement. Only the first one on the source to render this frame
	 * reads it back and feeds the model. */
	gs_texture_t *small = prep(in, frame);
	if (small && pb_depth_worker_claim_frame(worker, obs_get_video_frame_time())) {
		const int slot = in->stage_next;
		if (in->staged[slot]) {
			uint8_t *data;
			uint32_t linesize;
			if (gs_stagesurface_map(in->stage[slot], &data, &linesize)) {
				pb_depth_worker_submit(worker, data, linesize);
				gs_stagesurface_unmap(in->stage[slot]);
			}
		}
		gs_stage_texture(in->stage[slot], small);
		in->staged[slot] = true;
		in->stage_next = (slot + 1) % PB_DEPTH_RING;
	}

	float focus;
	if (pb_depth_worker_fetch(worker, id, &in->seq, in->depth_buf, &focus)) {
		gs_texture_set_image(in->depth_tex, (const uint8_t *)in->depth_buf, in->dw * sizeof(uint16_t), false);
		in->have_depth = true;
		if (focus >= 0.0f)
			in->auto_focus = focus;
	}
}

gs_texture_t *pb_depth_input_guide(struct pb_depth_input *in)
{
	return in->prep_tr ? gs_texrender_get_texture(in->prep_tr) : NULL;
}

struct pb_depth_status pb_depth_input_status(struct pb_depth_input *in)
{
	struct pb_depth_status st = {.state = PB_DEPTH_LOADING};
	pthread_mutex_lock(&in->mutex);
	if (in->share) {
		struct pb_depth_worker *w = pb_depth_share_worker(in->share);
		st.state = pb_depth_worker_state(w);
		st.ms = pb_depth_worker_ms(w);
		st.users = pb_depth_share_users(in->share);
	}
	pthread_mutex_unlock(&in->mutex);
	return st;
}

void pb_depth_status_text(char *buf, size_t size, const struct pb_depth_status *st)
{
	if (st->state == PB_DEPTH_FAILED)
		snprintf(buf, size, "%s", obs_module_text("DepthBlur.Status.Failed"));
	else if (st->state == PB_DEPTH_LOADING)
		snprintf(buf, size, "%s", obs_module_text("DepthBlur.Status.Loading"));
	else if (st->ms > 0.0f)
		snprintf(buf, size, obs_module_text("DepthBlur.Status.Running"), st->ms);
	else
		snprintf(buf, size, "%s", obs_module_text("DepthBlur.Status.Ready"));

	if (st->users > 1) {
		const size_t used = strlen(buf);
		snprintf(buf + used, size - used, " %s", obs_module_text("DepthBlur.Status.Shared"));
	}
}

/* Renders the filter's input to a texture. */
gs_texture_t *pb_depth_render_input(obs_source_t *context, gs_texrender_t *tr, uint32_t w, uint32_t h,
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
