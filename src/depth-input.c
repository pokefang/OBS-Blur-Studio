/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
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
	gs_texture_destroy(in->frame_tex);
	in->frame_tex = NULL;
	bfree(in->frame_buf);
	in->frame_buf = NULL;
	in->have_frame = false;
	for (size_t i = 0; i < PB_DEPTH_HISTORY; i++) {
		gs_texture_destroy(in->past[i].depth);
		gs_texture_destroy(in->past[i].frame);
		memset(&in->past[i], 0, sizeof(in->past[i]));
	}
	in->past_next = 0;
	in->dw = in->dh = 0;
	in->have_depth = false;
	in->seq = 0;
}

void pb_depth_input_free(struct pb_depth_input *in)
{
	pb_depth_share_release(in->pending, true);
	in->pending = NULL;
	pb_depth_share_release(in->share, true);
	in->share = NULL;

	obs_enter_graphics();
	destroy_depth_resources(in);
	gs_texrender_destroy(in->prep_tr);
	in->prep_tr = NULL;
	obs_leave_graphics();

	pthread_mutex_destroy(&in->mutex);
}

static void set_params(struct pb_depth_input *in, struct pb_depth_share *share)
{
	if (!share)
		return;
	struct pb_depth_worker *w = pb_depth_share_worker(share);
	const int id = pb_depth_share_consumer(share);
	pb_depth_worker_set_params(w, id, in->smoothing, in->mode);
	pb_depth_worker_set_matte(w, id, &in->lock, in->want_frame || in->history);
}

/* Forgets past results: they belong to another source or have gone stale. */
static void clear_past(struct pb_depth_input *in)
{
	for (size_t i = 0; i < PB_DEPTH_HISTORY; i++)
		in->past[i].time = 0;
}

void pb_depth_input_keep_history(struct pb_depth_input *in, bool keep)
{
	pthread_mutex_lock(&in->mutex);
	in->history = keep;
	set_params(in, in->share);
	set_params(in, in->pending);
	pthread_mutex_unlock(&in->mutex);
}

const struct pb_depth_past *pb_depth_input_past(struct pb_depth_input *in, uint64_t time)
{
	const struct pb_depth_past *best = NULL;
	const uint64_t slack = 16000000ULL; /* half a frame at 30 fps */
	for (size_t i = 0; i < PB_DEPTH_HISTORY; i++) {
		const struct pb_depth_past *p = &in->past[i];
		if (p->time && p->time <= time + slack && (!best || p->time > best->time))
			best = p;
	}
	return best;
}

void pb_depth_input_configure(struct pb_depth_input *in, enum pb_depth_model_id model, enum pb_compute_units units,
			      float smoothing, enum pb_focus_mode mode)
{
	/* Standard missing is reported by its worker failing, as before. */
	const bool missing = model != PB_MODEL_DA2_SMALL && !pb_depth_model_installed(model);
	/* Missing Stable falls back to Standard. A missing person model has no
	 * stand-in: its worker fails and the filter passes the picture. */
	if (missing && model == PB_MODEL_VDA_SMALL)
		model = PB_MODEL_DA2_SMALL;

	pthread_mutex_lock(&in->mutex);
	in->model = model;
	in->model_missing = missing;
	in->units = pb_depth_model_units(model, units);
	in->smoothing = smoothing;
	in->mode = mode;
	set_params(in, in->share);
	set_params(in, in->pending);
	pthread_mutex_unlock(&in->mutex);
}

void pb_depth_input_configure_matte(struct pb_depth_input *in, const struct pb_lock_params *lock, bool want_frame)
{
	pthread_mutex_lock(&in->mutex);
	in->lock = *lock;
	in->want_frame = want_frame;
	set_params(in, in->share);
	set_params(in, in->pending);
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
	in->frame_tex = gs_texture_create(dw, dh, GS_BGRA, 1, NULL, GS_DYNAMIC);
	in->frame_buf = bzalloc((size_t)dw * dh * 4);
	in->dw = dw;
	in->dh = dh;
	for (size_t i = 0; i < PB_DEPTH_RING; i++)
		if (!in->stage[i])
			return false;
	return in->depth_tex != NULL && in->frame_tex != NULL;
}

bool pb_depth_input_ready(struct pb_depth_input *in, const void *key)
{
	struct pb_depth_share *old = NULL, *old_pending = NULL;

	pthread_mutex_lock(&in->mutex);
	if (!in->share || in->key != key) {
		/* New source: start over at once. */
		old = in->share;
		old_pending = in->pending;
		in->pending = NULL;
		in->share = pb_depth_share_acquire(key, in->model, in->units);
		in->share_model = in->model;
		in->share_units = in->units;
		in->key = key;
		set_params(in, in->share);
		/* A new consumer counts its depth maps from zero again. */
		in->seq = 0;
		in->have_depth = false;
		clear_past(in);
	} else if (in->share_model != in->model || in->share_units != in->units) {
		/* New model or compute units: load the new worker beside the
		 * old one, which keeps the depth coming meanwhile. */
		if (in->pending && (in->pending_model != in->model || in->pending_units != in->units)) {
			old_pending = in->pending;
			in->pending = NULL;
		}
		if (!in->pending) {
			in->pending = pb_depth_share_acquire(key, in->model, in->units);
			in->pending_model = in->model;
			in->pending_units = in->units;
			set_params(in, in->pending);
		}
		struct pb_depth_worker *pw = pb_depth_share_worker(in->pending);
		const enum pb_depth_state ps = pb_depth_worker_state(pw);
		uint32_t pw_w = 0, pw_h = 0;
		if (ps == PB_DEPTH_READY)
			pb_depth_worker_size(pw, &pw_w, &pw_h);
		const bool fed = pw_w == in->dw && pw_h == in->dh;
		/* Hand over at the new worker's second depth map: it gets
		 * frames once loaded (see exchange), and its first map can be
		 * of an old frame, since a streaming model's first step is
		 * slow. Meanwhile the old worker keeps the depth moving. */
		if (ps == PB_DEPTH_FAILED ||
		    (ps == PB_DEPTH_READY &&
		     (!fed || pb_depth_worker_maps(pw, pb_depth_share_consumer(in->pending)) >= 2))) {
			blog(LOG_INFO, "[depth] Switched to the %s model%s",
			     in->pending_model == PB_MODEL_VDA_SMALL ? "Stable"
			     : in->pending_model == PB_MODEL_PERSON ? "person"
								     : "Standard",
			     ps == PB_DEPTH_FAILED ? ", which failed to load" : "");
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
	struct pb_depth_worker *worker = pb_depth_share_worker(in->share);
	pthread_mutex_unlock(&in->mutex);

	/* Never wait here: a worker that is still loading or running is
	 * stopped on a helper thread. */
	pb_depth_share_release(old, false);
	pb_depth_share_release(old_pending, false);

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

void pb_depth_input_leave(struct pb_depth_input *in)
{
	pthread_mutex_lock(&in->mutex);
	struct pb_depth_share *old = in->share, *old_pending = in->pending;
	in->share = NULL;
	in->pending = NULL;
	in->key = NULL;
	in->seq = 0;
	in->have_depth = false;
	in->have_frame = false;
	in->centre_valid = false;
	clear_past(in);
	/* A frame staged before leaving is long stale when the next worker
	 * starts: drop it, so the new model's first frame is a fresh one. */
	for (size_t i = 0; i < PB_DEPTH_RING; i++)
		in->staged[i] = false;
	in->stage_next = 0;
	pthread_mutex_unlock(&in->mutex);
	pb_depth_share_release(old, false);
	pb_depth_share_release(old_pending, false);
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
	const uint64_t frame_time = obs_get_video_frame_time();
	const bool feed = small && pb_depth_worker_claim_frame(worker, frame_time);
	/* A newly chosen model that has loaded gets the frames too, so it has
	 * depth ready when it takes over. Only this thread changes `pending`.
	 * (Different input sizes hand over at load instead.) */
	struct pb_depth_worker *next = in->pending ? pb_depth_share_worker(in->pending) : NULL;
	uint32_t nw = 0, nh = 0;
	if (next && pb_depth_worker_state(next) == PB_DEPTH_READY)
		pb_depth_worker_size(next, &nw, &nh);
	/* Same input size only, since the frames are staged at ours. */
	const bool feed_next = small && nw == in->dw && nh == in->dh && pb_depth_worker_claim_frame(next, frame_time);
	if (feed || feed_next) {
		const int slot = in->stage_next;
		if (in->staged[slot]) {
			uint8_t *data;
			uint32_t linesize;
			if (gs_stagesurface_map(in->stage[slot], &data, &linesize)) {
				if (feed)
					pb_depth_worker_submit(worker, data, linesize, in->stage_time[slot]);
				if (feed_next)
					pb_depth_worker_submit(next, data, linesize, in->stage_time[slot]);
				gs_stagesurface_unmap(in->stage[slot]);
			}
		}
		gs_stage_texture(in->stage[slot], small);
		in->stage_time[slot] = frame_time;
		in->staged[slot] = true;
		in->stage_next = (slot + 1) % PB_DEPTH_RING;
	}

	float focus;
	struct pb_depth_extra extra = {.frame = in->want_frame || in->history ? in->frame_buf : NULL};
	if (pb_depth_worker_fetch(worker, id, &in->seq, in->depth_buf, &focus, &in->depth_time, &extra)) {
		gs_texture_set_image(in->depth_tex, (const uint8_t *)in->depth_buf, in->dw * sizeof(uint16_t), false);
		in->have_depth = true;
		if (focus >= 0.0f)
			in->auto_focus = focus;
		if (extra.got_frame)
			gs_texture_set_image(in->frame_tex, in->frame_buf, in->dw * 4, false);
		in->have_frame = extra.got_frame;
		if (in->history) {
			struct pb_depth_past *p = &in->past[in->past_next];
			if (!p->depth)
				p->depth = gs_texture_create(in->dw, in->dh, GS_R16, 1, NULL, GS_DYNAMIC);
			if (!p->frame)
				p->frame = gs_texture_create(in->dw, in->dh, GS_BGRA, 1, NULL, GS_DYNAMIC);
			if (p->depth && p->frame) {
				gs_texture_set_image(p->depth, (const uint8_t *)in->depth_buf, in->dw * sizeof(uint16_t),
						     false);
				if (extra.got_frame)
					gs_texture_set_image(p->frame, in->frame_buf, in->dw * 4, false);
				p->has_frame = extra.got_frame;
				p->time = in->depth_time;
				in->past_next = (in->past_next + 1) % PB_DEPTH_HISTORY;
			}
		}
		in->centre_valid = extra.centre_valid;
		in->cx = extra.cx;
		in->cy = extra.cy;
	}

	/* How far the depth on screen trails the picture: readback ring,
	 * waiting for the model, the model itself, and waiting to be drawn. */
	if (in->have_depth && in->depth_time && frame_time > in->depth_time) {
		const float behind = (float)(frame_time - in->depth_time) / 1e6f;
		const float avg = (float)os_atomic_load_long(&in->behind_x100) / 100.0f;
		os_atomic_set_long(&in->behind_x100, (long)((avg > 0.0f ? avg + (behind - avg) * 0.05f : behind) * 100.0f));
		if (frame_time - in->timing_logged > 5000000000ULL) {
			in->timing_logged = frame_time;
			blog(LOG_DEBUG,
			     "[depth] timing: frame %.0f ms old when the model starts, model %.0f ms, "
			     "depth shown %.0f ms behind",
			     pb_depth_worker_start_age_ms(worker), pb_depth_worker_ms(worker), behind);
		}
	}
}

gs_texture_t *pb_depth_input_guide(struct pb_depth_input *in)
{
	return in->prep_tr ? gs_texrender_get_texture(in->prep_tr) : NULL;
}

struct pb_depth_status pb_depth_input_status(struct pb_depth_input *in)
{
	pthread_mutex_lock(&in->mutex);
	struct pb_depth_status st = {
		.state = PB_DEPTH_LOADING,
		.model = in->model,
		.units = in->units,
		.model_missing = in->model_missing,
	};
	if (in->pending) {
		/* Loading the newly chosen model. */
		st.model = in->pending_model;
		st.units = in->pending_units;
	} else if (in->share) {
		struct pb_depth_worker *w = pb_depth_share_worker(in->share);
		st.state = pb_depth_worker_state(w);
		st.model = in->share_model;
		st.units = in->share_units;
		st.ms = pb_depth_worker_ms(w);
		st.behind_ms = (float)os_atomic_load_long(&in->behind_x100) / 100.0f;
		st.users = pb_depth_share_users(in->share);
	}
	pthread_mutex_unlock(&in->mutex);
	return st;
}

static const char *units_name(enum pb_compute_units units)
{
	switch (units) {
	case PB_COMPUTE_GPU:
		return obs_module_text("DepthBlur.Compute.GPU");
	case PB_COMPUTE_ALL:
		return obs_module_text("DepthBlur.Compute.Auto");
	case PB_COMPUTE_CPU:
		return "CPU";
	case PB_COMPUTE_NEURAL_ENGINE:
	default:
		return obs_module_text("DepthBlur.Compute.NeuralEngine");
	}
}

static const char *model_name(enum pb_depth_model_id model)
{
	return obs_module_text(model == PB_MODEL_VDA_SMALL ? "DepthBlur.Model.Stable" : "DepthBlur.Model.Standard");
}

static void person_status_text(char *buf, size_t size, const struct pb_depth_status *st)
{
	if (st->model_missing)
		snprintf(buf, size, "%s", obs_module_text("PersonKey.Status.Missing"));
	else if (st->state == PB_DEPTH_FAILED)
		snprintf(buf, size, "%s", obs_module_text("PersonKey.Status.Failed"));
	else if (st->state == PB_DEPTH_LOADING)
		snprintf(buf, size, "%s", obs_module_text("PersonKey.Status.Loading"));
	else if (st->ms > 0.0f)
		snprintf(buf, size, obs_module_text("PersonKey.Status.Running"), units_name(st->units), st->ms,
			 st->behind_ms);
	else
		snprintf(buf, size, obs_module_text("PersonKey.Status.Ready"), units_name(st->units));
	if (st->users > 1) {
		const size_t used = strlen(buf);
		snprintf(buf + used, size - used, " %s", obs_module_text("PersonKey.Status.Shared"));
	}
}

void pb_depth_status_text(char *buf, size_t size, const struct pb_depth_status *st)
{
	if (st->model == PB_MODEL_PERSON) {
		person_status_text(buf, size, st);
		return;
	}
	const char *name = model_name(st->model);
	if (st->state == PB_DEPTH_FAILED)
		snprintf(buf, size, "%s", obs_module_text("DepthBlur.Status.Failed"));
	else if (st->state == PB_DEPTH_LOADING)
		snprintf(buf, size, obs_module_text("DepthBlur.Status.Loading"), name);
	else if (st->ms > 0.0f)
		snprintf(buf, size, obs_module_text("DepthBlur.Status.Running"), name, units_name(st->units), st->ms,
			 st->behind_ms);
	else
		snprintf(buf, size, obs_module_text("DepthBlur.Status.Ready"), name, units_name(st->units));

	const char *extra[] = {
		st->model_missing ? obs_module_text("DepthBlur.Status.StableMissing") : NULL,
		st->users > 1 ? obs_module_text("DepthBlur.Status.Shared") : NULL,
	};
	for (size_t i = 0; i < OBS_COUNTOF(extra); i++) {
		if (!extra[i])
			continue;
		const size_t used = strlen(buf);
		snprintf(buf + used, size - used, " %s", extra[i]);
	}
}

static bool model_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const enum pb_depth_model_id model = (enum pb_depth_model_id)obs_data_get_int(settings, PB_S_MODEL);
	/* The Stable model always runs on the GPU, so the choice would do
	 * nothing. When it is missing, Standard runs and the choice counts. */
	const bool fixed = model == PB_MODEL_VDA_SMALL && pb_depth_model_installed(model);
	obs_property_set_visible(obs_properties_get(props, PB_S_COMPUTE), !fixed);
	return true;
}

void pb_depth_add_model_properties(obs_properties_t *props, const char *compute_description)
{
	obs_property_t *p = obs_properties_add_list(props, PB_S_MODEL, obs_module_text("DepthBlur.Model"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("DepthBlur.Model.Standard"), PB_MODEL_DA2_SMALL);
	const bool stable = pb_depth_model_installed(PB_MODEL_VDA_SMALL);
	const size_t item =
		obs_property_list_add_int(p,
					  obs_module_text(stable ? "DepthBlur.Model.StableGPU"
								 : "DepthBlur.Model.StableMissing"),
					  PB_MODEL_VDA_SMALL);
	obs_property_list_item_disable(p, item, !stable);
	obs_property_set_long_description(p, obs_module_text("DepthBlur.Model.Description"));
	obs_property_set_modified_callback(p, model_modified);

	p = obs_properties_add_list(props, PB_S_COMPUTE, obs_module_text("DepthBlur.Compute"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("DepthBlur.Compute.NeuralEngine"), PB_COMPUTE_NEURAL_ENGINE);
	obs_property_list_add_int(p, obs_module_text("DepthBlur.Compute.GPU"), PB_COMPUTE_GPU);
	obs_property_list_add_int(p, obs_module_text("DepthBlur.Compute.Auto"), PB_COMPUTE_ALL);
	obs_property_set_long_description(p, compute_description);
}

void pb_depth_model_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, PB_S_MODEL, PB_MODEL_DA2_SMALL);
	obs_data_set_default_int(settings, PB_S_COMPUTE, PB_COMPUTE_NEURAL_ENGINE);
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
