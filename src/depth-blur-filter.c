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
 * Depth Blur: fake depth of field from a depth model.
 *
 * Each frame, on the render thread:
 *   1. The input is drawn to a texture and scaled down to the model input
 *      (Prep), then copied into a ring of staging surfaces. The surface read
 *      back is the one staged DEPTH_RING frames ago, so mapping never waits
 *      for the GPU. The pixels go to the worker thread (depth-worker.c).
 *   2. The newest finished depth map, already range normalized and smoothed
 *      over time by the worker, is uploaded as a 16 bit texture.
 *   3. The input is halved to a level that suits the largest blur, a blur
 *      radius per pixel is worked out there from depth (Coc), and a disc is
 *      gathered with that radius (Gather).
 *   4. The output mixes sharp and blurred by the radius worked out again at
 *      full resolution, with the depth upsampled edge aware (Composite).
 */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <util/threading.h>

#include "depth-worker.h"

#define S_STATUS "status"
#define S_VIEW "view"
#define S_FOCUS_MODE "focus_mode"
#define S_FOCUS "focus_distance"
#define S_RANGE "focus_range"
#define S_FALLOFF "falloff"
#define S_MAX_BLUR "max_blur"
#define S_SMOOTHING "smoothing"
#define S_COMPUTE "compute_units"

#define T_(s) obs_module_text(s)

#define MODEL_FILE "models/DepthAnythingV2SmallF16.mlmodelc"

enum view_mode {
	VIEW_RESULT = 0,
	VIEW_DEPTH = 1,
	VIEW_ZONES = 2,
};

/* Staging surfaces in the readback ring. */
#define DEPTH_RING 3
/* Gather at the first level where the largest radius is at most this many
 * texels, so 48 taps stay dense enough. */
#define GATHER_MAX_RADIUS 12.0f
#define MAX_LEVELS 3

struct depth_blur {
	obs_source_t *context;
	gs_effect_t *effect;

	gs_eparam_t *p_image;
	gs_eparam_t *p_blurred;
	gs_eparam_t *p_depth_tex;
	gs_eparam_t *p_guide_tex;
	gs_eparam_t *p_coc_tex;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_depth_texel;
	gs_eparam_t *p_focus;
	gs_eparam_t *p_focus_range;
	gs_eparam_t *p_falloff;
	gs_eparam_t *p_max_coc;
	gs_eparam_t *p_view_mode;

	enum gs_color_format format;
	gs_texrender_t *source_tr;
	gs_texrender_t *down[MAX_LEVELS + 1];
	gs_texrender_t *coc_tr;
	gs_texrender_t *gather_tr;
	gs_texrender_t *prep_tr;

	/* Model input readback and depth upload, sized to the model. */
	uint32_t dw, dh;
	gs_stagesurf_t *stage[DEPTH_RING];
	bool staged[DEPTH_RING];
	int stage_next;
	gs_texture_t *depth_tex;
	uint16_t *depth_buf;
	uint64_t depth_seq;
	bool have_depth;
	float auto_focus;

	/* The worker is swapped when the compute units change, so the render
	 * thread holds this while it uses the worker. */
	pthread_mutex_t worker_mutex;
	struct pb_depth_worker *worker;
	enum pb_compute_units units;

	/* Settings */
	enum view_mode view;
	enum pb_focus_mode focus_mode;
	float focus;
	float range;
	float falloff;
	float max_blur;
	float smoothing;
};

/* Everything a pass reads. libobs clears every effect parameter when a
 * technique ends, so each pass sets all of them right before it runs. */
struct pass_params {
	gs_texture_t *image;
	gs_texture_t *blurred;
	gs_texture_t *coc;
	struct vec2 texel;
	float max_coc;
};

static void set_params(struct depth_blur *f, const struct pass_params *pp)
{
	struct vec2 dt;
	vec2_set(&dt, 1.0f / (float)f->dw, 1.0f / (float)f->dh);

	/* Nearest subject: everything from the nearest depth (0) to the
	 * subject plus the focus range stays sharp, so nothing in front of
	 * the subject blurs. */
	float focus = f->focus;
	float range = f->range;
	if (f->focus_mode == PB_FOCUS_CENTER) {
		focus = f->auto_focus;
	} else if (f->focus_mode == PB_FOCUS_NEAREST) {
		range = 0.5f * (f->auto_focus + f->range);
		focus = range;
	}
	gs_texture_t *guide = gs_texrender_get_texture(f->prep_tr);

	gs_effect_set_texture_srgb(f->p_image, pp->image);
	gs_effect_set_texture_srgb(f->p_blurred, pp->blurred ? pp->blurred : pp->image);
	gs_effect_set_texture(f->p_depth_tex, f->depth_tex);
	gs_effect_set_texture_srgb(f->p_guide_tex, guide ? guide : pp->image);
	gs_effect_set_texture(f->p_coc_tex, pp->coc ? pp->coc : pp->image);
	gs_effect_set_vec2(f->p_texel, &pp->texel);
	gs_effect_set_vec2(f->p_depth_texel, &dt);
	gs_effect_set_float(f->p_focus, focus);
	gs_effect_set_float(f->p_focus_range, range);
	gs_effect_set_float(f->p_falloff, f->falloff);
	gs_effect_set_float(f->p_max_coc, pp->max_coc);
	gs_effect_set_int(f->p_view_mode, (int)f->view);
}

/* One full screen pass of `tech` into `tr`. Blending must be off. */
static gs_texture_t *run_pass(struct depth_blur *f, gs_texrender_t *tr, uint32_t cx, uint32_t cy, const char *tech,
			      enum gs_color_space space, bool srgb, const struct pass_params *pp)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin_with_color_space(tr, cx, cy, space))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(srgb);
	set_params(f, pp);
	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(pp->image, 0, cx, cy);
	gs_enable_framebuffer_srgb(previous);

	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

static inline uint32_t level_size(uint32_t size, int level)
{
	uint32_t s = size >> level;
	return s ? s : 1;
}

static void destroy_texrenders(struct depth_blur *f)
{
	gs_texrender_destroy(f->source_tr);
	gs_texrender_destroy(f->coc_tr);
	gs_texrender_destroy(f->gather_tr);
	f->source_tr = f->coc_tr = f->gather_tr = NULL;
	for (size_t i = 0; i <= MAX_LEVELS; i++) {
		gs_texrender_destroy(f->down[i]);
		f->down[i] = NULL;
	}
}

static void ensure_texrenders(struct depth_blur *f, enum gs_color_format format)
{
	if (!f->prep_tr)
		f->prep_tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (f->source_tr && f->format == format)
		return;

	destroy_texrenders(f);
	f->format = format;
	f->source_tr = gs_texrender_create(format, GS_ZS_NONE);
	f->gather_tr = gs_texrender_create(format, GS_ZS_NONE);
	f->coc_tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	for (size_t i = 1; i <= MAX_LEVELS; i++)
		f->down[i] = gs_texrender_create(format, GS_ZS_NONE);
}

static void destroy_depth_resources(struct depth_blur *f)
{
	for (size_t i = 0; i < DEPTH_RING; i++) {
		gs_stagesurface_destroy(f->stage[i]);
		f->stage[i] = NULL;
		f->staged[i] = false;
	}
	gs_texture_destroy(f->depth_tex);
	f->depth_tex = NULL;
	bfree(f->depth_buf);
	f->depth_buf = NULL;
	f->dw = f->dh = 0;
	f->have_depth = false;
	f->depth_seq = 0;
}

static bool ensure_depth_resources(struct depth_blur *f, uint32_t dw, uint32_t dh)
{
	if (f->depth_tex && f->dw == dw && f->dh == dh)
		return true;

	destroy_depth_resources(f);
	for (size_t i = 0; i < DEPTH_RING; i++)
		f->stage[i] = gs_stagesurface_create(dw, dh, GS_BGRA);
	f->depth_tex = gs_texture_create(dw, dh, GS_R16, 1, NULL, GS_DYNAMIC);
	f->depth_buf = bzalloc((size_t)dw * dh * sizeof(uint16_t));
	f->dw = dw;
	f->dh = dh;
	return f->depth_tex && f->stage[0] && f->stage[1] && f->stage[2];
}

/* Renders the filter's input to a texture. */
static gs_texture_t *render_input(struct depth_blur *f, uint32_t w, uint32_t h, enum gs_color_format format,
				  enum gs_color_space space)
{
	if (!obs_source_process_filter_begin_with_color_space(f->context, format, space, OBS_NO_DIRECT_RENDERING))
		return NULL;

	gs_texrender_reset(f->source_tr);
	if (!gs_texrender_begin_with_color_space(f->source_tr, w, h, space))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	gs_blend_state_push();
	gs_enable_blending(false);
	obs_source_process_filter_end(f->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), w, h);
	gs_blend_state_pop();

	gs_texrender_end(f->source_tr);
	return gs_texrender_get_texture(f->source_tr);
}

/* Scales the frame to the model input, hands the frame staged
 * DEPTH_RING frames ago to the worker, and picks up new depth. */
static void exchange_depth(struct depth_blur *f, struct pb_depth_worker *worker, gs_texture_t *sharp)
{
	struct pass_params pp = {.image = sharp};
	vec2_set(&pp.texel, 1.0f / (float)f->dw, 1.0f / (float)f->dh);
	gs_texture_t *prep = run_pass(f, f->prep_tr, f->dw, f->dh, "Prep", GS_CS_SRGB, true, &pp);
	if (!prep)
		return;

	const int slot = f->stage_next;
	if (f->staged[slot]) {
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(f->stage[slot], &data, &linesize)) {
			pb_depth_worker_submit(worker, data, linesize);
			gs_stagesurface_unmap(f->stage[slot]);
		}
	}
	gs_stage_texture(f->stage[slot], prep);
	f->staged[slot] = true;
	f->stage_next = (slot + 1) % DEPTH_RING;

	float focus;
	if (pb_depth_worker_fetch(worker, &f->depth_seq, f->depth_buf, &focus)) {
		gs_texture_set_image(f->depth_tex, (const uint8_t *)f->depth_buf, f->dw * sizeof(uint16_t), false);
		f->have_depth = true;
		if (focus >= 0.0f)
			f->auto_focus = focus;
	}
}

static const enum gs_color_space supported_spaces[] = {
	GS_CS_SRGB,
	GS_CS_SRGB_16F,
	GS_CS_709_EXTENDED,
};

/* ------------------------------------------------------------------------- */
/* obs_source_info callbacks                                                  */

static const char *db_get_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return T_("DepthBlur");
}

static struct pb_depth_worker *start_worker(enum pb_compute_units units)
{
	char *path = obs_module_file(MODEL_FILE);
	struct pb_depth_worker *w = pb_depth_worker_create(path, units);
	bfree(path);
	return w;
}

/* Winds an old worker down off the render thread: it may still be loading
 * its model, which can take seconds. */
static void *wind_down_worker(void *param)
{
	os_set_thread_name("depth-blur: wind down");
	pb_depth_worker_destroy(param);
	return NULL;
}

static void release_worker_async(struct pb_depth_worker *w)
{
	if (!w)
		return;
	pthread_t thread;
	if (pthread_create(&thread, NULL, wind_down_worker, w) == 0)
		pthread_detach(thread);
	else
		pb_depth_worker_destroy(w);
}

static void db_update(void *data, obs_data_t *settings)
{
	struct depth_blur *f = data;

	f->view = (enum view_mode)obs_data_get_int(settings, S_VIEW);
	f->focus_mode = (enum pb_focus_mode)obs_data_get_int(settings, S_FOCUS_MODE);
	f->focus = (float)obs_data_get_double(settings, S_FOCUS) * 0.01f;
	f->range = (float)obs_data_get_double(settings, S_RANGE) * 0.01f;
	f->falloff = (float)obs_data_get_double(settings, S_FALLOFF) * 0.01f;
	f->max_blur = (float)obs_data_get_double(settings, S_MAX_BLUR);
	f->smoothing = (float)obs_data_get_double(settings, S_SMOOTHING) * 0.01f;

	const enum pb_compute_units units = (enum pb_compute_units)obs_data_get_int(settings, S_COMPUTE);
	struct pb_depth_worker *old = NULL;

	pthread_mutex_lock(&f->worker_mutex);
	if (!f->worker || units != f->units) {
		old = f->worker;
		f->worker = start_worker(units);
		f->units = units;
		/* The new worker counts its maps from zero again. */
		f->depth_seq = 0;
	}
	pb_depth_worker_set_params(f->worker, f->smoothing, f->focus_mode);
	pthread_mutex_unlock(&f->worker_mutex);

	/* OBS calls update on its render thread, so never wait here. */
	release_worker_async(old);
}

static void db_destroy(void *data)
{
	struct depth_blur *f = data;

	pb_depth_worker_destroy(f->worker);

	obs_enter_graphics();
	destroy_texrenders(f);
	gs_texrender_destroy(f->prep_tr);
	destroy_depth_resources(f);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	pthread_mutex_destroy(&f->worker_mutex);
	bfree(f);
}

static void *db_create(obs_data_t *settings, obs_source_t *context)
{
	struct depth_blur *f = bzalloc(sizeof(*f));
	f->context = context;
	f->auto_focus = 0.0f;
	pthread_mutex_init(&f->worker_mutex, NULL);

	char *path = obs_module_file("effects/depth-blur.effect");
	char *errors = NULL;

	obs_enter_graphics();
	f->effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	obs_leave_graphics();

	if (!f->effect) {
		blog(LOG_ERROR, "[depth-blur] Could not load %s: %s", path ? path : "(missing path)",
		     errors ? errors : "unknown error");
		bfree(errors);
		bfree(path);
		db_destroy(f);
		return NULL;
	}
	bfree(errors);
	bfree(path);

#define GET_PARAM(field, name) f->field = gs_effect_get_param_by_name(f->effect, name)
	GET_PARAM(p_image, "image");
	GET_PARAM(p_blurred, "blurred");
	GET_PARAM(p_depth_tex, "depth_tex");
	GET_PARAM(p_guide_tex, "guide_tex");
	GET_PARAM(p_coc_tex, "coc_tex");
	GET_PARAM(p_texel, "texel");
	GET_PARAM(p_depth_texel, "depth_texel");
	GET_PARAM(p_focus, "focus");
	GET_PARAM(p_focus_range, "focus_range");
	GET_PARAM(p_falloff, "falloff");
	GET_PARAM(p_max_coc, "max_coc");
	GET_PARAM(p_view_mode, "view_mode");
#undef GET_PARAM

	db_update(f, settings);
	return f;
}

static void db_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct depth_blur *f = data;

	obs_source_t *target = obs_filter_get_target(f->context);
	obs_source_t *parent = obs_filter_get_parent(f->context);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	pthread_mutex_lock(&f->worker_mutex);
	struct pb_depth_worker *worker = f->worker;
	uint32_t dw = 0, dh = 0;
	if (worker && pb_depth_worker_state(worker) == PB_DEPTH_READY)
		pb_depth_worker_size(worker, &dw, &dh);

	const uint32_t w = obs_source_get_base_width(target);
	const uint32_t h = obs_source_get_base_height(target);

	/* Until the model is loaded, or when it is missing, pass through. */
	if (!dw || !dh || !w || !h) {
		pthread_mutex_unlock(&f->worker_mutex);
		obs_source_skip_video_filter(f->context);
		return;
	}

	const enum gs_color_space space =
		obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
	const enum gs_color_format format = gs_get_format_from_space(space);
	ensure_texrenders(f, format);
	if (!ensure_depth_resources(f, dw, dh)) {
		pthread_mutex_unlock(&f->worker_mutex);
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_texture_t *sharp = render_input(f, w, h, format, space);
	if (!sharp) {
		pthread_mutex_unlock(&f->worker_mutex);
		return;
	}

	gs_blend_state_push();
	gs_enable_blending(false);

	exchange_depth(f, worker, sharp);
	pthread_mutex_unlock(&f->worker_mutex);

	gs_texture_t *soft = NULL;
	if (f->have_depth && f->view == VIEW_RESULT && f->max_blur >= 0.5f) {
		int levels = 1;
		while (levels < MAX_LEVELS && f->max_blur / (float)(1 << levels) > GATHER_MAX_RADIUS &&
		       level_size(w, levels + 1) >= 8 && level_size(h, levels + 1) >= 8)
			levels++;

		struct pass_params pp = {0};
		gs_texture_t *tex = sharp;
		for (int l = 1; l <= levels && tex; l++) {
			pp.image = tex;
			vec2_set(&pp.texel, 1.0f / (float)level_size(w, l - 1), 1.0f / (float)level_size(h, l - 1));
			tex = run_pass(f, f->down[l], level_size(w, l), level_size(h, l), "Down", space, true, &pp);
		}

		const uint32_t lw = level_size(w, levels), lh = level_size(h, levels);
		if (tex) {
			pp.image = tex;
			pp.max_coc = f->max_blur / (float)(1 << levels);
			vec2_set(&pp.texel, 1.0f / (float)lw, 1.0f / (float)lh);
			pp.coc = run_pass(f, f->coc_tr, lw, lh, "Coc", GS_CS_SRGB_16F, false, &pp);
		}
		if (tex && pp.coc)
			soft = run_pass(f, f->gather_tr, lw, lh, "Gather", space, true, &pp);
	}

	gs_blend_state_pop();

	if (!f->have_depth) {
		/* First depth map not back yet: show the input as is. */
		gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(def, "image"), sharp);
		while (gs_effect_loop(def, "Draw"))
			gs_draw_sprite(sharp, 0, w, h);
		gs_enable_framebuffer_srgb(previous);
		gs_blend_state_pop();
		return;
	}

	struct pass_params out = {.image = sharp, .blurred = soft, .max_coc = f->max_blur};
	vec2_set(&out.texel, 1.0f / (float)w, 1.0f / (float)h);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	set_params(f, &out);
	while (gs_effect_loop(f->effect, "Composite"))
		gs_draw_sprite(sharp, 0, w, h);
	gs_enable_framebuffer_srgb(previous);
	gs_blend_state_pop();
}

static enum gs_color_space db_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct depth_blur *f = data;

	obs_source_t *target = obs_filter_get_target(f->context);
	if (!target)
		return GS_CS_SRGB;
	return obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
}

/* ------------------------------------------------------------------------- */
/* Properties                                                                 */

static bool refresh_visibility(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, S_FOCUS),
				 obs_data_get_int(settings, S_FOCUS_MODE) == PB_FOCUS_MANUAL);
	return true;
}

static obs_properties_t *db_properties(void *data)
{
	struct depth_blur *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	/* Model status, as of when the settings opened. */
	char status[256];
	enum pb_depth_state state = PB_DEPTH_LOADING;
	float ms = 0.0f;
	if (f) {
		pthread_mutex_lock(&f->worker_mutex);
		if (f->worker) {
			state = pb_depth_worker_state(f->worker);
			ms = pb_depth_worker_ms(f->worker);
		}
		pthread_mutex_unlock(&f->worker_mutex);
	}
	if (state == PB_DEPTH_FAILED)
		snprintf(status, sizeof(status), "%s", T_("DepthBlur.Status.Failed"));
	else if (state == PB_DEPTH_LOADING)
		snprintf(status, sizeof(status), "%s", T_("DepthBlur.Status.Loading"));
	else if (ms > 0.0f)
		snprintf(status, sizeof(status), T_("DepthBlur.Status.Running"), ms);
	else
		snprintf(status, sizeof(status), "%s", T_("DepthBlur.Status.Ready"));
	p = obs_properties_add_text(props, S_STATUS, status, OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, state == PB_DEPTH_FAILED ? OBS_TEXT_INFO_ERROR : OBS_TEXT_INFO_NORMAL);

	p = obs_properties_add_list(props, S_VIEW, T_("DepthBlur.View"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("DepthBlur.View.Result"), VIEW_RESULT);
	obs_property_list_add_int(p, T_("DepthBlur.View.Depth"), VIEW_DEPTH);
	obs_property_list_add_int(p, T_("DepthBlur.View.Zones"), VIEW_ZONES);
	obs_property_set_long_description(p, T_("DepthBlur.View.Description"));

	p = obs_properties_add_list(props, S_FOCUS_MODE, T_("DepthBlur.FocusMode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("DepthBlur.FocusMode.Manual"), PB_FOCUS_MANUAL);
	obs_property_list_add_int(p, T_("DepthBlur.FocusMode.Center"), PB_FOCUS_CENTER);
	obs_property_list_add_int(p, T_("DepthBlur.FocusMode.Nearest"), PB_FOCUS_NEAREST);
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_float_slider(props, S_FOCUS, T_("DepthBlur.Focus"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthBlur.Focus.Description"));
	p = obs_properties_add_float_slider(props, S_RANGE, T_("DepthBlur.Range"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthBlur.Range.Description"));
	p = obs_properties_add_float_slider(props, S_FALLOFF, T_("DepthBlur.Falloff"), 1.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthBlur.Falloff.Description"));
	p = obs_properties_add_float_slider(props, S_MAX_BLUR, T_("DepthBlur.MaxBlur"), 0.0, 64.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, S_SMOOTHING, T_("DepthBlur.Smoothing"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthBlur.Smoothing.Description"));

	p = obs_properties_add_list(props, S_COMPUTE, T_("DepthBlur.Compute"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.NeuralEngine"), PB_COMPUTE_NEURAL_ENGINE);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.GPU"), PB_COMPUTE_GPU);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.Auto"), PB_COMPUTE_ALL);
	obs_property_set_long_description(p, T_("DepthBlur.Compute.Description"));

	return props;
}

static void db_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_VIEW, VIEW_RESULT);
	obs_data_set_default_int(settings, S_FOCUS_MODE, PB_FOCUS_NEAREST);
	obs_data_set_default_double(settings, S_FOCUS, 10.0);
	obs_data_set_default_double(settings, S_RANGE, 8.0);
	obs_data_set_default_double(settings, S_FALLOFF, 25.0);
	obs_data_set_default_double(settings, S_MAX_BLUR, 16.0);
	obs_data_set_default_double(settings, S_SMOOTHING, 60.0);
	obs_data_set_default_int(settings, S_COMPUTE, PB_COMPUTE_NEURAL_ENGINE);
}

struct obs_source_info depth_blur_filter = {
	.id = "depth_blur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = db_get_name,
	.create = db_create,
	.destroy = db_destroy,
	.update = db_update,
	.video_render = db_render,
	.get_properties = db_properties,
	.get_defaults = db_defaults,
	.video_get_color_space = db_get_color_space,
};
