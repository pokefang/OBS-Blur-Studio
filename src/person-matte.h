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
 * Turns the person model's small matte into a full resolution one with a
 * colour guided filter (power-key.effect, GfStats to PersonMatte), for
 * the Power Key.
 *
 * The filter is fit at the model's resolution on the current small frame
 * by default. With `snap` it is fit on the frame the matte was made from
 * instead and applied to the current picture, which moves the edge to
 * where the person is now (about a frame less lag), but a fast edge can
 * look see-through.
 */

#pragma once

#include "model-input.h"
#include "power-window.h"

struct pb_person_matte {
	gs_effect_t *effect;
	gs_eparam_t *p_image;
	gs_eparam_t *p_person_tex;
	gs_eparam_t *p_gf_guide;
	gs_eparam_t *p_gf_s[4];
	gs_eparam_t *p_gf_coef;
	gs_eparam_t *p_gf_group;
	gs_eparam_t *p_gf_radius;
	gs_eparam_t *p_gf_eps;
	gs_eparam_t *p_gf_amount;
	gs_eparam_t *p_box_on;
	gs_eparam_t *p_blur_dir;
	struct pb_window_params p_window;

	gs_texrender_t *row;      /* one axis of a box mean, low resolution */
	gs_texrender_t *stats[4]; /* box means of the products */
	gs_texrender_t *coef;     /* a and b, then their box mean */
	gs_texrender_t *matte;    /* full resolution, R16F */
};

/* `effect` is power-key.effect. Graphics context. */
void pb_person_matte_init(struct pb_person_matte *pm, gs_effect_t *effect);
void pb_person_matte_free(struct pb_person_matte *pm);

/* The full resolution matte (r, 1 is the person) for `input` (w x h,
 * premultiplied), from the newest matte in `person`. `amount` mixes a plain
 * upsample (0) with the guided result (1). `box`, if not NULL, is the safety
 * box, moved by (dx, dy) percent. Render thread, blending off. NULL when
 * there is no matte yet. */
gs_texture_t *pb_person_matte_render(struct pb_person_matte *pm, struct pb_model_input *person, gs_texture_t *input,
				     uint32_t w, uint32_t h, float amount, bool snap, const struct pb_window *box,
				     float dx, float dy);

/* The same from a given small matte and the small frame to fit the guided
 * filter on (dw x dh), for a held back picture and the matte made from it. */
gs_texture_t *pb_person_matte_render_from(struct pb_person_matte *pm, gs_texture_t *small, gs_texture_t *guide,
					  uint32_t dw, uint32_t dh, gs_texture_t *input, uint32_t w, uint32_t h,
					  float amount, const struct pb_window *box, float dx, float dy);
