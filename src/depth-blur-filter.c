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
 * Depth Blur: fake depth of field from a depth model.
 *
 * Each frame, on the render thread:
 *   1. The input is drawn to a texture and handed to depth-input.c, which
 *      feeds the depth worker (shared with other depth filters on the same
 *      source) through a readback ring.
 *   2. The newest finished depth map, already range normalized and smoothed
 *      over time by the worker, is uploaded as a 16 bit texture.
 *   3. The input is halved to a level that suits the largest blur, a blur
 *      radius per pixel is worked out there from depth (Coc), and a disc is
 *      gathered with that radius (Gather).
 *   4. The output mixes sharp and blurred by the radius worked out again at
 *      full resolution, with the depth upsampled edge aware (Composite).
 *
 * With "Keep the person sharp" the person model (as in the Person Key) runs
 * too, and its matte, refined to full resolution, sets the blur radius to 0
 * on the person in steps 3 and 4. Depth then only shapes the background
 * blur, and the person's outline follows the matte, which trails the
 * picture less and does not bleed into what is right behind them.
 */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <util/threading.h>

#include "depth-input.h"
#include "frame-delay.h"
#include "person-matte.h"

#define S_STATUS "status"
#define S_VIEW "view"
#define S_FOCUS_MODE "focus_mode"
#define S_FOCUS "focus_distance"
#define S_RANGE "focus_range"
#define S_FALLOFF "falloff"
#define S_MAX_BLUR "max_blur"
#define S_SMOOTHING "smoothing"
#define S_PERSON "person_sharp"
#define S_PERSON_STATUS "person_status"
#define S_ALIGN "line_up"
#define S_ALIGN_FRAMES "line_up_frames"
#define S_ALIGN_STATUS "line_up_status"

#define T_(s) obs_module_text(s)

enum view_mode {
	VIEW_RESULT = 0,
	VIEW_DEPTH = 1,
	VIEW_ZONES = 2,
};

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
	gs_eparam_t *p_person_matte;
	gs_eparam_t *p_use_person;

	enum gs_color_format format;
	gs_texrender_t *source_tr;
	gs_texrender_t *down[MAX_LEVELS + 1];
	gs_texrender_t *coc_tr;
	gs_texrender_t *gather_tr;

	struct pb_depth_input depth;
	/* The person model, for "Keep the person sharp". */
	struct pb_depth_input person;
	struct pb_person_matte matte;
	bool person_joined;
	gs_texture_t *person_now; /* this frame's full resolution person matte */
	/* Line up video with the person: the picture held back, and the depth
	 * and its guide frame that go with it this frame. */
	struct pb_frame_delay delay;
	bool align;
	int align_frames;
	volatile bool delay_reset;
	gs_texture_t *depth_now;
	gs_texture_t *guide_now;

	/* Settings */
	enum view_mode view;
	enum pb_focus_mode focus_mode;
	float focus;
	float range;
	float falloff;
	float max_blur;
	float smoothing;
	bool person_sharp;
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
	vec2_set(&dt, 1.0f / (float)f->depth.dw, 1.0f / (float)f->depth.dh);

	/* Nearest subject: everything from the nearest depth (0) to the
	 * subject plus the focus range stays sharp, so nothing in front of
	 * the subject blurs. */
	float focus = f->focus;
	float range = f->range;
	if (f->focus_mode == PB_FOCUS_CENTER) {
		focus = f->depth.auto_focus;
	} else if (f->focus_mode == PB_FOCUS_NEAREST) {
		range = 0.5f * (f->depth.auto_focus + f->range);
		focus = range;
	}
	gs_texture_t *guide = f->guide_now ? f->guide_now : pb_depth_input_guide(&f->depth);
	gs_texture_t *depth = f->depth_now ? f->depth_now : f->depth.depth_tex;

	gs_effect_set_texture_srgb(f->p_image, pp->image);
	gs_effect_set_texture_srgb(f->p_blurred, pp->blurred ? pp->blurred : pp->image);
	gs_effect_set_texture(f->p_depth_tex, depth);
	gs_effect_set_texture_srgb(f->p_guide_tex, guide ? guide : pp->image);
	gs_effect_set_texture(f->p_coc_tex, pp->coc ? pp->coc : pp->image);
	gs_effect_set_vec2(f->p_texel, &pp->texel);
	gs_effect_set_vec2(f->p_depth_texel, &dt);
	gs_effect_set_float(f->p_focus, focus);
	gs_effect_set_float(f->p_focus_range, range);
	gs_effect_set_float(f->p_falloff, f->falloff);
	gs_effect_set_float(f->p_max_coc, pp->max_coc);
	gs_effect_set_int(f->p_view_mode, (int)f->view);
	/* Never the image as a stand in: a texture bound twice is sampled with
	 * one sRGB setting, so the image would lose its decode. */
	gs_effect_set_texture(f->p_person_matte, f->person_now ? f->person_now : f->depth.depth_tex);
	gs_effect_set_int(f->p_use_person, f->person_now ? 1 : 0);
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

	/* The worker itself is joined on the next render, never here. */
	const enum pb_depth_model_id model = (enum pb_depth_model_id)obs_data_get_int(settings, PB_S_MODEL);
	const enum pb_compute_units units = (enum pb_compute_units)obs_data_get_int(settings, PB_S_COMPUTE);
	pb_depth_input_configure(&f->depth, model, units, f->smoothing, f->focus_mode);

	/* The person model with the Person Key's default subject lock. */
	f->person_sharp = obs_data_get_bool(settings, S_PERSON);
	const struct pb_lock_params lock = {.lock = true, .zone = true, .margin = 1.0f};
	pb_depth_input_configure(&f->person, PB_MODEL_PERSON,
				 pb_depth_model_units(PB_MODEL_PERSON, PB_COMPUTE_NEURAL_ENGINE), 0.0f,
				 PB_FOCUS_MANUAL);
	pb_depth_input_configure_matte(&f->person, &lock, false);

	/* Lining up only applies with the person outline: it holds the
	 * picture back to the person matte. */
	const bool align = f->person_sharp && obs_data_get_bool(settings, S_ALIGN);
	const int align_frames = (int)obs_data_get_int(settings, S_ALIGN_FRAMES);
	if (align != f->align || align_frames != f->align_frames)
		f->delay_reset = true;
	f->align = align;
	f->align_frames = align_frames;
	pb_depth_input_keep_history(&f->person, align);
	pb_depth_input_keep_history(&f->depth, align);
}

static void db_destroy(void *data)
{
	struct depth_blur *f = data;

	if (f->depth.effect)
		pb_depth_input_free(&f->depth);
	if (f->person.effect)
		pb_depth_input_free(&f->person);

	obs_enter_graphics();
	destroy_texrenders(f);
	pb_person_matte_free(&f->matte);
	pb_delay_free(&f->delay);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f);
}

static void *db_create(obs_data_t *settings, obs_source_t *context)
{
	struct depth_blur *f = bzalloc(sizeof(*f));
	f->context = context;

	char *path = obs_module_file("effects/depth.effect");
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
	GET_PARAM(p_person_matte, "person_matte");
	GET_PARAM(p_use_person, "use_person");
#undef GET_PARAM

	pb_depth_input_init(&f->depth, f->effect);
	pb_depth_input_init(&f->person, f->effect);
	pb_person_matte_init(&f->matte, f->effect);
	pb_delay_init(&f->delay);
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

	const uint32_t w = obs_source_get_base_width(target);
	const uint32_t h = obs_source_get_base_height(target);

	/* Until the model is loaded, or when it is missing, pass through. */
	if (!w || !h || !pb_depth_input_ready(&f->depth, parent)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const enum gs_color_space space =
		obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
	const enum gs_color_format format = gs_get_format_from_space(space);
	ensure_texrenders(f, format);

	gs_texture_t *sharp = pb_depth_render_input(f->context, f->source_tr, w, h, format, space);
	if (!sharp)
		return;

	gs_blend_state_push();
	gs_enable_blending(false);

	pb_depth_input_exchange(&f->depth, sharp);

	/* The person matte, once the person model runs. Turning the option
	 * off lets the person model go (on its own thread, never waiting). */
	f->person_now = NULL;
	f->depth_now = NULL;
	f->guide_now = NULL;
	if (f->person_sharp) {
		f->person_joined = true;
		if (pb_depth_input_ready(&f->person, parent)) {
			pb_depth_input_exchange(&f->person, sharp);
			if (f->align) {
				/* Show the frame the person matte was made from,
				 * with that matte and the newest depth made no
				 * later, each refined on its own small frame. */
				if (f->delay_reset) {
					f->delay_reset = false;
					pb_delay_reset(&f->delay, f->align_frames);
				}
				const uint64_t t = obs_get_video_frame_time();
				uint64_t shown = t;
				gs_texture_t *held = pb_delay_push(&f->delay, sharp, w, h, format, t, &shown);
				if (held)
					sharp = held;
				const struct pb_depth_past *pp = pb_depth_input_past(&f->person, shown);
				pb_delay_observe(&f->delay, t, f->person.have_depth ? f->person.depth_time : 0, shown,
						 pp ? pp->time : 0);
				if (pp && pp->has_frame)
					f->person_now = pb_person_matte_render_from(&f->matte, pp->depth, pp->frame,
										    f->person.dw, f->person.dh, sharp,
										    w, h, 1.0f, NULL, 0.0f, 0.0f);
				const struct pb_depth_past *dp = pb_depth_input_past(&f->depth, shown);
				if (dp && dp->has_frame) {
					f->depth_now = dp->depth;
					f->guide_now = dp->frame;
				}
			} else {
				f->person_now = pb_person_matte_render(&f->matte, &f->person, sharp, w, h, 1.0f, false,
								       NULL, 0.0f, 0.0f);
			}
		}
	} else if (f->person_joined) {
		pb_depth_input_leave(&f->person);
		f->person_joined = false;
	}

	gs_texture_t *soft = NULL;
	if (f->depth.have_depth && f->view == VIEW_RESULT && f->max_blur >= 0.5f) {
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

	if (!f->depth.have_depth) {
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
	const bool person = obs_data_get_bool(settings, S_PERSON);
	obs_property_set_visible(obs_properties_get(props, S_PERSON_STATUS), person);
	pb_delay_refresh(props, settings, S_ALIGN, S_ALIGN_FRAMES, S_ALIGN_STATUS);
	if (!person) {
		obs_property_set_visible(obs_properties_get(props, S_ALIGN), false);
		obs_property_set_visible(obs_properties_get(props, S_ALIGN_FRAMES), false);
		obs_property_set_visible(obs_properties_get(props, S_ALIGN_STATUS), false);
	}
	return true;
}

static obs_properties_t *db_properties(void *data)
{
	struct depth_blur *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	/* Model status, as of when the settings opened. */
	char status[384];
	struct pb_depth_status st = {.state = PB_DEPTH_LOADING};
	if (f)
		st = pb_depth_input_status(&f->depth);
	pb_depth_status_text(status, sizeof(status), &st);
	p = obs_properties_add_text(props, S_STATUS, status, OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, st.state == PB_DEPTH_FAILED ? OBS_TEXT_INFO_ERROR : OBS_TEXT_INFO_NORMAL);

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

	pb_depth_add_model_properties(props, T_("DepthBlur.Compute.Description"));

	p = obs_properties_add_bool(props, S_PERSON, T_("DepthBlur.Person"));
	obs_property_set_long_description(p, T_("DepthBlur.Person.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);
	pb_delay_add_properties(props, f ? &f->delay : NULL, S_ALIGN, S_ALIGN_FRAMES, S_ALIGN_STATUS,
				refresh_visibility);
	struct pb_depth_status pst = {.state = PB_DEPTH_LOADING, .model = PB_MODEL_PERSON};
	if (f)
		pst = pb_depth_input_status(&f->person);
	pb_depth_status_text(status, sizeof(status), &pst);
	p = obs_properties_add_text(props, S_PERSON_STATUS, status, OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, pst.model_missing ? OBS_TEXT_INFO_ERROR : OBS_TEXT_INFO_NORMAL);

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
	obs_data_set_default_bool(settings, S_PERSON, false);
	obs_data_set_default_bool(settings, S_ALIGN, false);
	obs_data_set_default_int(settings, S_ALIGN_FRAMES, 0);
	pb_depth_model_defaults(settings);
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
