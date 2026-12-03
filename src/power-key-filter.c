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
 * Power Key: removes the background around a person without a green
 * screen, with a person matting model (RobustVideoMatting). It follows
 * the person about two frames behind. The output is premultiplied with
 * real alpha.
 *
 * Each frame, on the render thread:
 *   1. The input is drawn to a texture and handed to model-input.c, which
 *      feeds the shared model worker. The worker runs the model, then this
 *      filter's subject lock (subject-lock.c) with the person tracker, and
 *      hands back the small matte.
 *   2. person-matte.c refines it to full resolution with a colour guided
 *      filter and applies the safety box, if on.
 *   3. Shrink / grow and Softness blur the matte (KeyBlur) and cut it at a
 *      level, and KeyOutput applies the matte, or shows it, or an overlay.
 */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

#include <math.h>

#include "model-input.h"
#include "frame-delay.h"
#include "person-matte.h"
#include "power-window.h"

#define S_STATUS "status"
#define S_VIEW "view"
#define S_LOCK "subject_lock"
#define S_ZONE "subject_zone"
#define S_ROOM "zone_room"
#define S_BOX "safety_box"
#define S_BOX_FOLLOW "box_follow"
#define S_EDGE "edge_refine"
#define S_SNAP "edge_snap"
#define S_CHOKE "choke"
#define S_SOFTNESS "softness"
#define S_ALIGN "line_up"
#define S_ALIGN_FRAMES "line_up_frames"
#define S_ALIGN_STATUS "line_up_status"
/* Only shows or hides the Advanced settings; changes nothing else. */
#define S_ADVANCED "advanced"
#define S_RESET_EDGES "reset_edges"

#define T_(s) obs_module_text(s)

enum view_mode {
	VIEW_RESULT = 0,
	VIEW_MATTE = 1,
	VIEW_OVERLAY = 2,
};

struct power_key {
	obs_source_t *context;
	gs_effect_t *effect;

	gs_eparam_t *p_image;
	gs_eparam_t *p_matte_tex;
	gs_eparam_t *p_blur_dir;
	gs_eparam_t *p_blur_radius;
	gs_eparam_t *p_choke;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_view_mode;

	enum gs_color_format format;
	gs_texrender_t *source_tr;
	gs_texrender_t *blur_tr[2];

	struct pb_model_input person;
	struct pb_person_matte matte;
	/* Line up video with the cutout: the picture held back. */
	struct pb_frame_delay delay;
	bool align;
	int align_frames; /* 0 automatic */
	volatile bool delay_reset; /* set by update, done on the render thread */

	/* Settings */
	enum view_mode view;
	struct pb_lock_params lock;
	bool box;
	bool box_follow;
	struct pb_window win;
	float edge;
	bool snap;
	float choke;
	float softness;

	/* The safety box keeps its place relative to the person as it was
	 * when it was last set up: the person's position then. */
	bool box_ref_wanted;
	float box_ref_x, box_ref_y;
	float box_dx, box_dy;
};

struct pass_params {
	gs_texture_t *image;
	gs_texture_t *matte;
	struct vec2 blur_dir;
	float blur_radius;
};

/* libobs clears every effect parameter when a technique ends, so each pass
 * sets all of them right before it runs. */
static void set_params(struct power_key *f, const struct pass_params *pp)
{
	gs_effect_set_texture_srgb(f->p_image, pp->image);
	/* Never the image as a stand in: a texture bound twice is sampled with
	 * one sRGB setting, so the image would lose its decode. */
	gs_effect_set_texture(f->p_matte_tex, pp->matte ? pp->matte : f->person.matte_tex);
	gs_effect_set_vec2(f->p_blur_dir, &pp->blur_dir);
	gs_effect_set_float(f->p_blur_radius, pp->blur_radius);
	gs_effect_set_float(f->p_choke, f->choke);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_int(f->p_view_mode, (int)f->view);
}

static gs_texture_t *run_pass(struct power_key *f, gs_texrender_t *tr, uint32_t cx, uint32_t cy, const char *tech,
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

static void ensure_texrenders(struct power_key *f, enum gs_color_format format)
{
	if (!f->blur_tr[0]) {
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

static const char *pk_get_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return T_("PowerKey");
}

static bool same_window(const struct pb_window *a, const struct pb_window *b)
{
	return memcmp(a, b, sizeof(*a)) == 0;
}

static void pk_update(void *data, obs_data_t *settings)
{
	struct power_key *f = data;

	f->view = (enum view_mode)obs_data_get_int(settings, S_VIEW);
	f->lock.lock = obs_data_get_bool(settings, S_LOCK);
	f->lock.zone = f->lock.lock && obs_data_get_bool(settings, S_ZONE);
	f->lock.margin = (float)obs_data_get_double(settings, S_ROOM) * 0.01f;
	f->edge = (float)obs_data_get_double(settings, S_EDGE) * 0.01f;
	f->snap = obs_data_get_bool(settings, S_SNAP);
	f->choke = (float)obs_data_get_double(settings, S_CHOKE);
	f->softness = (float)obs_data_get_double(settings, S_SOFTNESS);
	const bool align = obs_data_get_bool(settings, S_ALIGN);
	const int align_frames = (int)obs_data_get_int(settings, S_ALIGN_FRAMES);
	if (align != f->align || align_frames != f->align_frames)
		f->delay_reset = true;
	f->align = align;
	f->align_frames = align_frames;

	struct pb_window win;
	pb_window_read(&win, settings);
	const bool box = obs_data_get_bool(settings, S_BOX);
	const bool follow = obs_data_get_bool(settings, S_BOX_FOLLOW);
	/* Setting up the box places it where it is now, relative to the
	 * person; other settings leave it be. */
	if (!same_window(&win, &f->win) || box != f->box || follow != f->box_follow)
		f->box_ref_wanted = true;
	f->win = win;
	f->box = box;
	f->box_follow = follow;

	/* The worker itself is joined on the next render, never here. */
	const enum pb_compute_units units = pb_model_units(PB_MODEL_PERSON, PB_COMPUTE_NEURAL_ENGINE);
	pb_model_input_configure(&f->person, PB_MODEL_PERSON, units);
	pb_model_input_configure_matte(&f->person, &f->lock, f->snap);
	pb_model_input_keep_history(&f->person, f->align);
}

static void pk_destroy(void *data)
{
	struct power_key *f = data;

	if (f->person.effect)
		pb_model_input_free(&f->person);

	obs_enter_graphics();
	gs_texrender_destroy(f->source_tr);
	gs_texrender_destroy(f->blur_tr[0]);
	gs_texrender_destroy(f->blur_tr[1]);
	pb_person_matte_free(&f->matte);
	pb_delay_free(&f->delay);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f);
}

static void *pk_create(obs_data_t *settings, obs_source_t *context)
{
	struct power_key *f = bzalloc(sizeof(*f));
	f->context = context;

	char *path = obs_module_file("effects/power-key.effect");
	char *errors = NULL;

	obs_enter_graphics();
	f->effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	obs_leave_graphics();

	if (!f->effect) {
		blog(LOG_ERROR, "[fang-effects] Could not load %s: %s", path ? path : "(missing path)",
		     errors ? errors : "unknown error");
		bfree(errors);
		bfree(path);
		pk_destroy(f);
		return NULL;
	}
	bfree(errors);
	bfree(path);

#define GET_PARAM(field, name) f->field = gs_effect_get_param_by_name(f->effect, name)
	GET_PARAM(p_image, "image");
	GET_PARAM(p_matte_tex, "matte_tex");
	GET_PARAM(p_blur_dir, "blur_dir");
	GET_PARAM(p_blur_radius, "blur_radius");
	GET_PARAM(p_choke, "choke");
	GET_PARAM(p_softness, "softness");
	GET_PARAM(p_view_mode, "view_mode");
#undef GET_PARAM

	pb_model_input_init(&f->person, f->effect);
	pb_person_matte_init(&f->matte, f->effect);
	pb_delay_init(&f->delay);
	f->box_ref_wanted = true;
	pk_update(f, settings);
	return f;
}

/* Draws `tex` as is, premultiplied, for the time before the first matte. */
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

/* Where the safety box sits this frame, in percent from its set place. */
static void follow_box(struct power_key *f)
{
	if (!f->box_follow) {
		f->box_dx = f->box_dy = 0.0f;
		return;
	}
	if (!f->person.centre_valid)
		return; /* nobody seen yet, or lost: hold */
	if (f->box_ref_wanted) {
		f->box_ref_x = f->person.cx;
		f->box_ref_y = f->person.cy;
		f->box_ref_wanted = false;
	}
	f->box_dx = (f->person.cx - f->box_ref_x) * 100.0f;
	f->box_dy = (f->person.cy - f->box_ref_y) * 100.0f;
}

static void pk_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct power_key *f = data;

	obs_source_t *target = obs_filter_get_target(f->context);
	obs_source_t *parent = obs_filter_get_parent(f->context);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const uint32_t w = obs_source_get_base_width(target);
	const uint32_t h = obs_source_get_base_height(target);

	/* Until the model is loaded, or when it is missing, pass through. */
	if (!w || !h || !pb_model_input_ready(&f->person, parent)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const enum gs_color_space space =
		obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
	const enum gs_color_format format = gs_get_format_from_space(space);
	ensure_texrenders(f, format);

	gs_texture_t *input = pb_model_render_input(f->context, f->source_tr, w, h, format, space);
	if (!input)
		return;

	gs_blend_state_push();
	gs_enable_blending(false);

	pb_model_input_exchange(&f->person, input);
	follow_box(f);

	gs_texture_t *matte = NULL;
	if (f->align) {
		/* Show the frame the matte was made from: the picture is held
		 * back, and the matte and the small frame its edge is fit on
		 * are both that frame's own. */
		if (f->delay_reset) {
			f->delay_reset = false;
			pb_delay_reset(&f->delay, f->align_frames);
		}
		const uint64_t t = obs_get_video_frame_time();
		uint64_t shown = t;
		gs_texture_t *held = pb_delay_push(&f->delay, input, w, h, format, t, &shown);
		if (held)
			input = held;
		const struct pb_model_past *p = pb_model_input_past(&f->person, shown);
		pb_delay_observe(&f->delay, t, f->person.have_matte ? f->person.matte_time : 0, shown, p ? p->time : 0);
		if (p && p->has_frame)
			matte = pb_person_matte_render_from(&f->matte, p->matte, p->frame, f->person.dw, f->person.dh,
							    input, w, h, f->edge, f->box ? &f->win : NULL, f->box_dx,
							    f->box_dy);
	} else {
		matte = pb_person_matte_render(&f->matte, &f->person, input, w, h, f->edge, f->snap,
					       f->box ? &f->win : NULL, f->box_dx, f->box_dy);
	}
	float radius = 0.0f;
	if (matte && (f->choke != 0.0f || f->softness > 0.0f)) {
		/* The box ramp must be wide enough to move the edge by the choke
		 * and still hold the feather. */
		struct pass_params pp = {.image = input, .matte = matte};
		radius = fabsf(f->choke) + 0.5f * f->softness + 1.0f;
		pp.blur_radius = radius;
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

	gs_blend_state_pop();

	if (!matte) {
		/* First matte not back yet: show the input as is. */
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

static enum gs_color_space pk_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct power_key *f = data;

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
	const bool lock = obs_data_get_bool(settings, S_LOCK);
	const bool box = obs_data_get_bool(settings, S_BOX);
	const bool align = obs_data_get_bool(settings, S_ALIGN);
	const bool adv = obs_data_get_bool(settings, S_ADVANCED);

	/* A group's settings show only while it is on. */
	obs_property_set_visible(obs_properties_get(props, S_ZONE), lock);
	obs_property_set_visible(obs_properties_get(props, S_ROOM), lock && obs_data_get_bool(settings, S_ZONE));
	obs_property_set_visible(obs_properties_get(props, S_BOX_FOLLOW), box);

	/* The box's shape: the everyday part in the box, the rest (rotation,
	 * roundness, inner feather) in Advanced. */
	pb_window_refresh(props, settings, box);
	obs_property_set_visible(obs_properties_get(props, PB_S_ROTATION), box && adv);
	obs_property_set_visible(obs_properties_get(props, PB_S_FEATHER_IN), box && adv);
	if (!adv)
		obs_property_set_visible(obs_properties_get(props, PB_S_ROUNDNESS), false);

	obs_property_set_visible(obs_properties_get(props, S_EDGE), adv);
	/* Faster edges has no use while the picture is lined up. */
	obs_property_set_visible(obs_properties_get(props, S_SNAP), adv && !align);
	pb_delay_refresh(props, settings, S_ALIGN, S_ALIGN_FRAMES, S_ALIGN_STATUS, adv);
	return true;
}

/* Softness, Shrink / grow, Edge refine and Faster edges back to their
 * defaults. */
static bool reset_edges_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	struct power_key *f = data;
	if (!f)
		return false;
	obs_data_t *settings = obs_source_get_settings(f->context);
	obs_data_unset_user_value(settings, S_SOFTNESS);
	obs_data_unset_user_value(settings, S_CHOKE);
	obs_data_unset_user_value(settings, S_EDGE);
	obs_data_unset_user_value(settings, S_SNAP);
	refresh_visibility(props, NULL, settings);
	obs_source_update(f->context, NULL);
	obs_data_release(settings);
	return true;
}

static obs_properties_t *pk_properties(void *data)
{
	struct power_key *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	/* Model status, as of when the settings opened. */
	char status[384];
	struct pb_model_status st = {.state = PB_MODEL_LOADING, .model = PB_MODEL_PERSON};
	if (f)
		st = pb_model_input_status(&f->person);
	pb_model_status_text(status, sizeof(status), &st);
	p = obs_properties_add_text(props, S_STATUS, status, OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, st.state == PB_MODEL_FAILED || st.model_missing ? OBS_TEXT_INFO_ERROR
											     : OBS_TEXT_INFO_NORMAL);

	p = obs_properties_add_list(props, S_VIEW, T_("PowerKey.View"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("PowerKey.View.Result"), VIEW_RESULT);
	obs_property_list_add_int(p, T_("PowerKey.View.Matte"), VIEW_MATTE);
	obs_property_list_add_int(p, T_("PowerKey.View.Overlay"), VIEW_OVERLAY);
	obs_property_set_long_description(p, T_("PowerKey.View.Description"));

	/* The edge, which most setups touch. */
	p = obs_properties_add_float_slider(props, S_SOFTNESS, T_("PowerKey.Softness"), 0.0, 32.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, T_("PowerKey.Softness.Description"));
	p = obs_properties_add_float_slider(props, S_CHOKE, T_("PowerKey.Choke"), -32.0, 32.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, T_("PowerKey.Choke.Description"));

	/* Subject lock, a checkable group, on by default. */
	obs_properties_t *lock = obs_properties_create();
	p = obs_properties_add_bool(lock, S_ZONE, T_("PowerKey.Zone"));
	obs_property_set_long_description(p, T_("PowerKey.Zone.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);
	p = obs_properties_add_float_slider(lock, S_ROOM, T_("PowerKey.Room"), 25.0, 300.0, 5.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("PowerKey.Room.Description"));
	p = obs_properties_add_group(props, S_LOCK, T_("PowerKey.Lock"), OBS_GROUP_CHECKABLE, lock);
	obs_property_set_long_description(p, T_("PowerKey.Lock.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	/* Safety box, a checkable group, off by default. */
	obs_properties_t *box = obs_properties_create();
	pb_window_add_properties(box);
	obs_property_set_modified_callback(obs_properties_get(box, PB_S_SHAPE), refresh_visibility);
	p = obs_properties_add_bool(box, S_BOX_FOLLOW, T_("PowerKey.Box.Follow"));
	obs_property_set_long_description(p, T_("PowerKey.Box.Follow.Description"));
	p = obs_properties_add_group(props, S_BOX, T_("PowerKey.Box"), OBS_GROUP_CHECKABLE, box);
	obs_property_set_long_description(p, T_("PowerKey.Box.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	/* Advanced, a checkable group that only shows or hides what is in it:
	 * the settings keep working either way. Hold back goes in it too. */
	obs_properties_t *adv = obs_properties_create();
	p = obs_properties_add_float_slider(adv, S_EDGE, T_("PowerKey.Edge"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("PowerKey.Edge.Description"));
	p = obs_properties_add_bool(adv, S_SNAP, T_("PowerKey.Snap"));
	obs_property_set_long_description(p, T_("PowerKey.Snap.Description"));

	pb_delay_add_properties(props, adv, f ? &f->delay : NULL, S_ALIGN, S_ALIGN_FRAMES, S_ALIGN_STATUS,
				refresh_visibility);

	pb_window_add_advanced(adv);
	p = obs_properties_add_group(props, S_ADVANCED, T_("Advanced"), OBS_GROUP_CHECKABLE, adv);
	obs_property_set_long_description(p, T_("Advanced.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_button2(props, S_RESET_EDGES, T_("PowerKey.ResetEdges"), reset_edges_clicked, f);
	obs_property_set_long_description(p, T_("PowerKey.ResetEdges.Description"));

	return props;
}

static void pk_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_VIEW, VIEW_RESULT);
	obs_data_set_default_bool(settings, S_LOCK, true);
	obs_data_set_default_bool(settings, S_ZONE, true);
	obs_data_set_default_double(settings, S_ROOM, 100.0);
	obs_data_set_default_bool(settings, S_BOX, false);
	obs_data_set_default_bool(settings, S_BOX_FOLLOW, false);
	obs_data_set_default_int(settings, PB_S_SHAPE, PB_SHAPE_RECTANGLE);
	obs_data_set_default_double(settings, PB_S_CENTER_X, 50.0);
	obs_data_set_default_double(settings, PB_S_CENTER_Y, 50.0);
	obs_data_set_default_double(settings, PB_S_WIDTH, 60.0);
	obs_data_set_default_double(settings, PB_S_HEIGHT, 100.0);
	obs_data_set_default_double(settings, PB_S_ROTATION, 0.0);
	obs_data_set_default_double(settings, PB_S_ROUNDNESS, 20.0);
	obs_data_set_default_double(settings, PB_S_FEATHER_IN, 0.0);
	obs_data_set_default_double(settings, PB_S_FEATHER_OUT, 5.0);
	obs_data_set_default_double(settings, S_SOFTNESS, 1.5);
	obs_data_set_default_double(settings, S_CHOKE, 0.0);
	obs_data_set_default_double(settings, S_EDGE, 100.0);
	obs_data_set_default_bool(settings, S_SNAP, false);
	obs_data_set_default_bool(settings, S_ALIGN, false);
	obs_data_set_default_int(settings, S_ALIGN_FRAMES, 0);
	obs_data_set_default_bool(settings, S_ADVANCED, false);
}

/* Compatibility: shown as "Power Key", but the id stays "person_key_filter"
 * (its first name was Person Key) and no setting key changes. OBS saves a
 * filter by its id and its settings by key, so renaming either would make
 * scenes saved with earlier versions lose the filter or its settings. */
struct obs_source_info power_key_filter = {
	.id = "person_key_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = pk_get_name,
	.create = pk_create,
	.destroy = pk_destroy,
	.update = pk_update,
	.video_render = pk_render,
	.get_properties = pk_properties,
	.get_defaults = pk_defaults,
	.video_get_color_space = pk_get_color_space,
};
