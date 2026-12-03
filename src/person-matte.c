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

#include "person-matte.h"

#include <graphics/vec2.h>
#include <graphics/vec4.h>

/* Guided filter window radius at the model's resolution (512 wide: about
 * 12 px at 1280), and its regularisation for sRGB encoded colour. Tuned on
 * webcam stills (tools/person-model). */
#define GF_RADIUS 5.0f
#define GF_EPS 0.0001f

void pb_person_matte_init(struct pb_person_matte *pm, gs_effect_t *effect)
{
	memset(pm, 0, sizeof(*pm));
	pm->effect = effect;
	pm->p_image = gs_effect_get_param_by_name(effect, "image");
	pm->p_person_tex = gs_effect_get_param_by_name(effect, "person_tex");
	pm->p_gf_guide = gs_effect_get_param_by_name(effect, "gf_guide");
	pm->p_gf_s[0] = gs_effect_get_param_by_name(effect, "gf_s0");
	pm->p_gf_s[1] = gs_effect_get_param_by_name(effect, "gf_s1");
	pm->p_gf_s[2] = gs_effect_get_param_by_name(effect, "gf_s2");
	pm->p_gf_s[3] = gs_effect_get_param_by_name(effect, "gf_s3");
	pm->p_gf_coef = gs_effect_get_param_by_name(effect, "gf_coef");
	pm->p_gf_group = gs_effect_get_param_by_name(effect, "gf_group");
	pm->p_gf_radius = gs_effect_get_param_by_name(effect, "gf_radius");
	pm->p_gf_eps = gs_effect_get_param_by_name(effect, "gf_eps");
	pm->p_gf_amount = gs_effect_get_param_by_name(effect, "gf_amount");
	pm->p_box_on = gs_effect_get_param_by_name(effect, "box_on");
	pm->p_blur_dir = gs_effect_get_param_by_name(effect, "blur_dir");
	pb_window_params_init(&pm->p_window, effect);
}

void pb_person_matte_free(struct pb_person_matte *pm)
{
	gs_texrender_destroy(pm->row);
	for (int i = 0; i < 4; i++)
		gs_texrender_destroy(pm->stats[i]);
	gs_texrender_destroy(pm->coef);
	gs_texrender_destroy(pm->matte);
	pm->row = pm->coef = pm->matte = NULL;
	for (int i = 0; i < 4; i++)
		pm->stats[i] = NULL;
}

/* Everything a pass reads. libobs clears every effect parameter when a
 * technique ends, so each pass sets all of them right before it runs. */
struct gf_pass {
	gs_texture_t *image;
	gs_texture_t *person;
	gs_texture_t *guide;
	gs_texture_t *stats[4];
	gs_texture_t *coef;
	int group;
	struct vec2 dir;
	float amount;
	const struct pb_window *box;
	float dx, dy;
	uint32_t w, h; /* full output size, for the box */
};

static void set_params(struct pb_person_matte *pm, const struct gf_pass *gp)
{
	gs_effect_set_texture_srgb(pm->p_image, gp->image);
	gs_effect_set_texture(pm->p_person_tex, gp->person);
	gs_effect_set_texture_srgb(pm->p_gf_guide, gp->guide);
	for (int i = 0; i < 4; i++)
		gs_effect_set_texture(pm->p_gf_s[i], gp->stats[i] ? gp->stats[i] : gp->person);
	gs_effect_set_texture(pm->p_gf_coef, gp->coef ? gp->coef : gp->person);
	gs_effect_set_int(pm->p_gf_group, gp->group);
	gs_effect_set_float(pm->p_gf_radius, GF_RADIUS);
	gs_effect_set_float(pm->p_gf_eps, GF_EPS);
	gs_effect_set_float(pm->p_gf_amount, gp->amount);
	gs_effect_set_vec2(pm->p_blur_dir, &gp->dir);
	/* The window is set even when off, so no parameter is left unset. */
	static const struct pb_window none = {0};
	gs_effect_set_int(pm->p_box_on, gp->box ? 1 : 0);
	pb_window_set(&pm->p_window, gp->box ? gp->box : &none, gp->w, gp->h, gp->dx, gp->dy);
}

static gs_texture_t *run(struct pb_person_matte *pm, gs_texrender_t **tr, enum gs_color_format format, uint32_t cx,
			 uint32_t cy, const char *tech, const struct gf_pass *gp)
{
	if (!*tr)
		*tr = gs_texrender_create(format, GS_ZS_NONE);
	gs_texrender_reset(*tr);
	if (!gs_texrender_begin_with_color_space(*tr, cx, cy, GS_CS_SRGB))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	set_params(pm, gp);
	while (gs_effect_loop(pm->effect, tech))
		gs_draw_sprite(gp->person, 0, cx, cy);
	gs_enable_framebuffer_srgb(previous);

	gs_texrender_end(*tr);
	return gs_texrender_get_texture(*tr);
}

gs_texture_t *pb_person_matte_render(struct pb_person_matte *pm, struct pb_model_input *person, gs_texture_t *input,
				     uint32_t w, uint32_t h, float amount, bool snap, const struct pb_window *box,
				     float dx, float dy)
{
	if (!person->have_matte || !person->matte_tex)
		return NULL;
	gs_texture_t *guide = snap && person->have_frame ? person->frame_tex : pb_model_input_guide(person);
	if (!guide)
		guide = person->frame_tex;
	return pb_person_matte_render_from(pm, person->matte_tex, guide, person->dw, person->dh, input, w, h, amount,
					   box, dx, dy);
}

gs_texture_t *pb_person_matte_render_from(struct pb_person_matte *pm, gs_texture_t *small, gs_texture_t *guide,
					  uint32_t dw, uint32_t dh, gs_texture_t *input, uint32_t w, uint32_t h,
					  float amount, const struct pb_window *box, float dx, float dy)
{
	if (!small || !guide)
		return NULL;
	struct gf_pass gp = {
		.image = input,
		.person = small,
		.guide = guide,
		.amount = amount,
		.box = box,
		.dx = dx,
		.dy = dy,
		.w = w,
		.h = h,
	};
	const struct vec2 across = {.x = 1.0f / (float)dw, .y = 0.0f};
	const struct vec2 down = {.x = 0.0f, .y = 1.0f / (float)dh};

	gs_texture_t *stats[4] = {0};
	if (amount > 0.0f) {
		/* Box means of the four groups of products. */
		for (int g = 0; g < 4; g++) {
			gp.group = g;
			gp.dir = across;
			gs_texture_t *row = run(pm, &pm->row, GS_RGBA32F, dw, dh, "GfStats", &gp);
			if (!row)
				return NULL;
			struct gf_pass box_pass = gp;
			box_pass.image = row;
			box_pass.dir = down;
			stats[g] = run(pm, &pm->stats[g], GS_RGBA32F, dw, dh, "GfBox", &box_pass);
			if (!stats[g])
				return NULL;
		}
		/* Coefficients, then their box mean. */
		for (int g = 0; g < 4; g++)
			gp.stats[g] = stats[g];
		gs_texture_t *coef = run(pm, &pm->coef, GS_RGBA32F, dw, dh, "GfSolve", &gp);
		if (!coef)
			return NULL;
		struct gf_pass mean = gp;
		mean.image = coef;
		mean.dir = across;
		gs_texture_t *row = run(pm, &pm->row, GS_RGBA32F, dw, dh, "GfBox", &mean);
		if (!row)
			return NULL;
		mean.image = row;
		mean.dir = down;
		gp.coef = run(pm, &pm->coef, GS_RGBA32F, dw, dh, "GfBox", &mean);
		if (!gp.coef)
			return NULL;
	}
	gp.image = input;
	return run(pm, &pm->matte, GS_R16F, w, h, "PersonMatte", &gp);
}
