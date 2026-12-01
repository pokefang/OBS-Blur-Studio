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
 * Depth Key: removes the background without a green screen by keeping what
 * is nearer than a chosen depth. The output is premultiplied with real
 * alpha, so it composites over the layers beneath it in a scene.
 *
 * Each frame, on the render thread:
 *   1. The input is drawn to a texture and handed to depth-input.c, which
 *      feeds the depth worker (shared with Depth Blur on the same source)
 *      and uploads the newest depth map.
 *   2. KeyMatte works out alpha at full resolution from the depth map,
 *      upsampled with the picture as a guide so the matte follows edges.
 *   3. When Shrink / grow or Softness is set, KeyBlur box blurs the matte on
 *      each axis, and the output cuts that ramp at the level that moves the
 *      edge by the chosen pixels, over the chosen feather width.
 *   4. KeyOutput multiplies the input by the alpha, or shows the matte or an
 *      overlay of what is removed.
 */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

#include "depth-input.h"

#define S_STATUS "status"
#define S_VIEW "view"
#define S_AUTO "auto_cutoff"
#define S_CUTOFF "cutoff"
#define S_BEHIND "behind_subject"
#define S_SOFTNESS "softness"
#define S_CHOKE "choke"
#define S_EDGE "edge_refine"
#define S_INVERT "invert"
#define S_SMOOTHING "smoothing"
#define S_COMPUTE "compute_units"

#define T_(s) obs_module_text(s)

enum view_mode {
	VIEW_RESULT = 0,
	VIEW_MATTE = 1,
	VIEW_OVERLAY = 2,
};

/* Colour weight of the edge refinement at 100%. Depth Blur uses 60. */
#define EDGE_WEIGHT_MAX 160.0f

struct depth_key {
	obs_source_t *context;
	gs_effect_t *effect;

	gs_eparam_t *p_image;
	gs_eparam_t *p_depth_tex;
	gs_eparam_t *p_guide_tex;
	gs_eparam_t *p_matte_tex;
	gs_eparam_t *p_depth_texel;
	gs_eparam_t *p_cutoff;
	gs_eparam_t *p_edge_weight;
	gs_eparam_t *p_invert;
	gs_eparam_t *p_blur_dir;
	gs_eparam_t *p_blur_radius;
	gs_eparam_t *p_choke;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_view_mode;

	enum gs_color_format format;
	gs_texrender_t *source_tr;
	gs_texrender_t *matte_tr;
	gs_texrender_t *blur_tr[2];

	struct pb_depth_input depth;

	/* Settings */
	enum view_mode view;
	bool auto_cutoff;
	float cutoff;
	float behind;
	float softness;
	float choke;
	float edge;
	bool invert;
	float smoothing;
};

/* Everything a pass reads. libobs clears every effect parameter when a
 * technique ends, so each pass sets all of them right before it runs. */
struct pass_params {
	gs_texture_t *image;
	gs_texture_t *matte;
	struct vec2 blur_dir;
	float blur_radius;
};

static float current_cutoff(const struct depth_key *f)
{
	float c = f->auto_cutoff ? f->depth.auto_focus + f->behind : f->cutoff;
	return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
}

static void set_params(struct depth_key *f, const struct pass_params *pp)
{
	struct vec2 dt;
	vec2_set(&dt, 1.0f / (float)f->depth.dw, 1.0f / (float)f->depth.dh);
	gs_texture_t *guide = pb_depth_input_guide(&f->depth);

	gs_effect_set_texture_srgb(f->p_image, pp->image);
	gs_effect_set_texture(f->p_depth_tex, f->depth.depth_tex);
	gs_effect_set_texture_srgb(f->p_guide_tex, guide ? guide : pp->image);
	gs_effect_set_texture(f->p_matte_tex, pp->matte ? pp->matte : pp->image);
	gs_effect_set_vec2(f->p_depth_texel, &dt);
	gs_effect_set_float(f->p_cutoff, current_cutoff(f));
	gs_effect_set_float(f->p_edge_weight, f->edge * EDGE_WEIGHT_MAX);
	gs_effect_set_float(f->p_invert, f->invert ? 1.0f : 0.0f);
	gs_effect_set_vec2(f->p_blur_dir, &pp->blur_dir);
	gs_effect_set_float(f->p_blur_radius, pp->blur_radius);
	gs_effect_set_float(f->p_choke, f->choke);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_int(f->p_view_mode, (int)f->view);
}

/* One full screen data pass of `tech` into `tr` (no sRGB). Blending must be
 * off. */
static gs_texture_t *run_pass(struct depth_key *f, gs_texrender_t *tr, uint32_t cx, uint32_t cy, const char *tech,
			      const struct pass_params *pp)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin_with_color_space(tr, cx, cy, GS_CS_SRGB))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	set_params(f, pp);
	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(pp->image, 0, cx, cy);
	gs_enable_framebuffer_srgb(previous);

	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

static void destroy_texrenders(struct depth_key *f)
{
	gs_texrender_destroy(f->source_tr);
	gs_texrender_destroy(f->matte_tr);
	gs_texrender_destroy(f->blur_tr[0]);
	gs_texrender_destroy(f->blur_tr[1]);
	f->source_tr = f->matte_tr = f->blur_tr[0] = f->blur_tr[1] = NULL;
}

static void ensure_texrenders(struct depth_key *f, enum gs_color_format format)
{
	if (!f->matte_tr) {
		f->matte_tr = gs_texrender_create(GS_R16F, GS_ZS_NONE);
		f->blur_tr[0] = gs_texrender_create(GS_R16F, GS_ZS_NONE);
		f->blur_tr[1] = gs_texrender_create(GS_R16F, GS_ZS_NONE);
	}
	if (f->source_tr && f->format == format)
		return;
	gs_texrender_destroy(f->source_tr);
	f->format = format;
	f->source_tr = gs_texrender_create(format, GS_ZS_NONE);
}

static const enum gs_color_space supported_spaces[] = {
	GS_CS_SRGB,
	GS_CS_SRGB_16F,
	GS_CS_709_EXTENDED,
};

/* ------------------------------------------------------------------------- */
/* obs_source_info callbacks                                                  */

static const char *dk_get_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return T_("DepthKey");
}

static void dk_update(void *data, obs_data_t *settings)
{
	struct depth_key *f = data;

	f->view = (enum view_mode)obs_data_get_int(settings, S_VIEW);
	f->auto_cutoff = obs_data_get_bool(settings, S_AUTO);
	f->cutoff = (float)obs_data_get_double(settings, S_CUTOFF) * 0.01f;
	f->behind = (float)obs_data_get_double(settings, S_BEHIND) * 0.01f;
	f->softness = (float)obs_data_get_double(settings, S_SOFTNESS);
	f->choke = (float)obs_data_get_double(settings, S_CHOKE);
	f->edge = (float)obs_data_get_double(settings, S_EDGE) * 0.01f;
	f->invert = obs_data_get_bool(settings, S_INVERT);
	f->smoothing = (float)obs_data_get_double(settings, S_SMOOTHING) * 0.01f;

	/* The worker itself is joined on the next render, never here. */
	const enum pb_compute_units units = (enum pb_compute_units)obs_data_get_int(settings, S_COMPUTE);
	pb_depth_input_configure(&f->depth, units, f->smoothing, f->auto_cutoff ? PB_FOCUS_NEAREST : PB_FOCUS_MANUAL);
}

static void dk_destroy(void *data)
{
	struct depth_key *f = data;

	if (f->depth.effect)
		pb_depth_input_free(&f->depth);

	obs_enter_graphics();
	destroy_texrenders(f);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f);
}

static void *dk_create(obs_data_t *settings, obs_source_t *context)
{
	struct depth_key *f = bzalloc(sizeof(*f));
	f->context = context;

	char *path = obs_module_file("effects/depth.effect");
	char *errors = NULL;

	obs_enter_graphics();
	f->effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	obs_leave_graphics();

	if (!f->effect) {
		blog(LOG_ERROR, "[depth-key] Could not load %s: %s", path ? path : "(missing path)",
		     errors ? errors : "unknown error");
		bfree(errors);
		bfree(path);
		dk_destroy(f);
		return NULL;
	}
	bfree(errors);
	bfree(path);

#define GET_PARAM(field, name) f->field = gs_effect_get_param_by_name(f->effect, name)
	GET_PARAM(p_image, "image");
	GET_PARAM(p_depth_tex, "depth_tex");
	GET_PARAM(p_guide_tex, "guide_tex");
	GET_PARAM(p_matte_tex, "matte_tex");
	GET_PARAM(p_depth_texel, "depth_texel");
	GET_PARAM(p_cutoff, "cutoff");
	GET_PARAM(p_edge_weight, "edge_weight");
	GET_PARAM(p_invert, "invert");
	GET_PARAM(p_blur_dir, "blur_dir");
	GET_PARAM(p_blur_radius, "blur_radius");
	GET_PARAM(p_choke, "choke");
	GET_PARAM(p_softness, "softness");
	GET_PARAM(p_view_mode, "view_mode");
#undef GET_PARAM

	pb_depth_input_init(&f->depth, f->effect);
	dk_update(f, settings);
	return f;
}

/* Draws `tex` as is, premultiplied, for the time before the first depth map. */
static void draw_plain(gs_texture_t *tex, uint32_t w, uint32_t h)
{
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(def, "image"), tex);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_enable_framebuffer_srgb(previous);
	gs_blend_state_pop();
}

static void dk_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct depth_key *f = data;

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

	gs_texture_t *input = pb_depth_render_input(f->context, f->source_tr, w, h, format, space);
	if (!input)
		return;

	gs_blend_state_push();
	gs_enable_blending(false);

	pb_depth_input_exchange(&f->depth, input);

	gs_texture_t *matte = NULL;
	float radius = 0.0f;
	if (f->depth.have_depth) {
		struct pass_params pp = {.image = input};
		matte = run_pass(f, f->matte_tr, w, h, "KeyMatte", &pp);

		/* The box ramp must be wide enough to move the edge by the choke
		 * and still hold the feather. */
		if (matte && (f->choke != 0.0f || f->softness > 0.0f)) {
			radius = fabsf(f->choke) + 0.5f * f->softness + 1.0f;
			pp.blur_radius = radius;
			pp.matte = matte;
			vec2_set(&pp.blur_dir, 1.0f / (float)w, 0.0f);
			gs_texture_t *hpass = run_pass(f, f->blur_tr[0], w, h, "KeyBlur", &pp);
			pp.matte = hpass;
			vec2_set(&pp.blur_dir, 0.0f, 1.0f / (float)h);
			gs_texture_t *vpass = hpass ? run_pass(f, f->blur_tr[1], w, h, "KeyBlur", &pp) : NULL;
			if (vpass)
				matte = vpass;
			else
				radius = 0.0f;
		}
	}

	gs_blend_state_pop();

	if (!matte) {
		/* First depth map not back yet: show the input as is. */
		draw_plain(input, w, h);
		return;
	}

	struct pass_params out = {.image = input, .matte = matte, .blur_radius = radius};

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	set_params(f, &out);
	while (gs_effect_loop(f->effect, "KeyOutput"))
		gs_draw_sprite(input, 0, w, h);
	gs_enable_framebuffer_srgb(previous);
	gs_blend_state_pop();
}

static enum gs_color_space dk_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct depth_key *f = data;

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
	const bool automatic = obs_data_get_bool(settings, S_AUTO);
	obs_property_set_visible(obs_properties_get(props, S_CUTOFF), !automatic);
	obs_property_set_visible(obs_properties_get(props, S_BEHIND), automatic);
	return true;
}

static obs_properties_t *dk_properties(void *data)
{
	struct depth_key *f = data;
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

	p = obs_properties_add_list(props, S_VIEW, T_("DepthKey.View"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("DepthKey.View.Result"), VIEW_RESULT);
	obs_property_list_add_int(p, T_("DepthKey.View.Matte"), VIEW_MATTE);
	obs_property_list_add_int(p, T_("DepthKey.View.Overlay"), VIEW_OVERLAY);
	obs_property_set_long_description(p, T_("DepthKey.View.Description"));

	p = obs_properties_add_bool(props, S_AUTO, T_("DepthKey.Auto"));
	obs_property_set_long_description(p, T_("DepthKey.Auto.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_float_slider(props, S_CUTOFF, T_("DepthKey.Cutoff"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthKey.Cutoff.Description"));
	p = obs_properties_add_float_slider(props, S_BEHIND, T_("DepthKey.Behind"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthKey.Behind.Description"));

	p = obs_properties_add_float_slider(props, S_SOFTNESS, T_("DepthKey.Softness"), 0.0, 32.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, T_("DepthKey.Softness.Description"));
	p = obs_properties_add_float_slider(props, S_CHOKE, T_("DepthKey.Choke"), -32.0, 32.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, T_("DepthKey.Choke.Description"));
	p = obs_properties_add_float_slider(props, S_EDGE, T_("DepthKey.Edge"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthKey.Edge.Description"));
	p = obs_properties_add_bool(props, S_INVERT, T_("DepthKey.Invert"));

	p = obs_properties_add_float_slider(props, S_SMOOTHING, T_("DepthBlur.Smoothing"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("DepthBlur.Smoothing.Description"));

	p = obs_properties_add_list(props, S_COMPUTE, T_("DepthBlur.Compute"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.NeuralEngine"), PB_COMPUTE_NEURAL_ENGINE);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.GPU"), PB_COMPUTE_GPU);
	obs_property_list_add_int(p, T_("DepthBlur.Compute.Auto"), PB_COMPUTE_ALL);
	obs_property_set_long_description(p, T_("DepthKey.Compute.Description"));

	return props;
}

static void dk_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_VIEW, VIEW_RESULT);
	obs_data_set_default_bool(settings, S_AUTO, true);
	obs_data_set_default_double(settings, S_CUTOFF, 30.0);
	obs_data_set_default_double(settings, S_BEHIND, 15.0);
	obs_data_set_default_double(settings, S_SOFTNESS, 2.0);
	obs_data_set_default_double(settings, S_CHOKE, 0.0);
	obs_data_set_default_double(settings, S_EDGE, 50.0);
	obs_data_set_default_bool(settings, S_INVERT, false);
	obs_data_set_default_double(settings, S_SMOOTHING, 60.0);
	obs_data_set_default_int(settings, S_COMPUTE, PB_COMPUTE_NEURAL_ENGINE);
}

struct obs_source_info depth_key_filter = {
	.id = "depth_key_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = dk_get_name,
	.create = dk_create,
	.destroy = dk_destroy,
	.update = dk_update,
	.video_render = dk_render,
	.get_properties = dk_properties,
	.get_defaults = dk_defaults,
	.video_get_color_space = dk_get_color_space,
};
